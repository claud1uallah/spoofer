#include "usermode.h"
#include <tbs.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "tbs.lib")

/* TPM identity.
 *
 * The EK private key and the endorsement certificate live in the TPM itself;
 * user mode cannot regenerate them, and pretending otherwise would be a lie
 * printed into the console. What is user mode writable is the identity Windows
 * and the anti-cheat keep on top of the TPM:
 *
 *   Services\TPM\PlatformQuoteKeys   the EAC quote key pair, per machine
 *   Services\TPM\WMI\Endorsement     EK certificate store + cached EK public
 *   Services\TPM\KeyAttestationKeys  AIK material
 *   Services\TPM\ClearInfo           history of every TPM clear
 *
 * Removing them forces a re-provision on the next game launch: a new quote key
 * is generated and the attestation identity no longer matches the one the
 * machine was flagged under. The TPM keeps working - BitLocker and Hello are
 * untouched - because nothing sealed to the SRK is deleted. Every subtree is
 * journaled first, so Restore puts the original key material back. */

namespace {

constexpr wchar_t kTpmRoot[]  = L"SYSTEM\\CurrentControlSet\\Services\\TPM";
constexpr wchar_t kTpmWmi[]   = L"SYSTEM\\CurrentControlSet\\Services\\TPM\\WMI";

constexpr wchar_t kQuoteKeys[] = L"SYSTEM\\CurrentControlSet\\Services\\TPM\\PlatformQuoteKeys";
constexpr wchar_t kEndorsement[] = L"SYSTEM\\CurrentControlSet\\Services\\TPM\\WMI\\Endorsement";
constexpr wchar_t kAikKeys[]  = L"SYSTEM\\CurrentControlSet\\Services\\TPM\\KeyAttestationKeys";
constexpr wchar_t kClearInfo[] = L"SYSTEM\\CurrentControlSet\\Services\\TPM\\ClearInfo";
constexpr wchar_t kProvision[] = L"SYSTEM\\CurrentControlSet\\Services\\TPM\\ProvisionInfo";

constexpr wchar_t kJournalQuote[] = L"tpm_quote.dat";
constexpr wchar_t kJournalEk[]    = L"tpm_ek.dat";
constexpr wchar_t kJournalAik[]   = L"tpm_aik.dat";
constexpr wchar_t kJournalClear[] = L"tpm_clear.dat";

bool SetValue(const wchar_t *sub, const wchar_t *name, DWORD type,
              const void *data, DWORD size)
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, sub, 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &k, nullptr) != ERROR_SUCCESS)
        return false;

    LSTATUS st = RegSetValueExW(k, name, 0, type,
                                static_cast<const BYTE *>(data), size);
    RegCloseKey(k);
    return st == ERROR_SUCCESS;
}

bool SetDword(const wchar_t *sub, const wchar_t *name, DWORD value)
{
    return SetValue(sub, name, REG_DWORD, &value, sizeof(value));
}

bool SetText(const wchar_t *sub, const wchar_t *name, const std::wstring &text)
{
    return SetValue(sub, name, REG_SZ, text.c_str(),
                    static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t)));
}

bool TpmPresent(void)
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kTpmRoot, 0, KEY_READ, &k) != ERROR_SUCCESS)
        return false;
    RegCloseKey(k);
    return true;
}

/* The EAC quote key lives in TPM NVRAM as a persistent object at 0x810EAC00.
 * Clearing the registry copy is not enough - the handle survives, and it is the
 * one value EAC reads straight out of the chip. Evicting it with TPM2_EvictControl
 * removes it; the next launch creates a fresh key pair, which is exactly the
 * identity change the registry clear is meant to produce.
 *
 * Only that handle is touched. 0x81000001 is the storage root key: evicting it
 * would orphan every BitLocker and Windows Hello secret sealed to it. */
constexpr uint32_t kEacHandle = 0x810EAC00u;

void Put16(BYTE *p, uint16_t v) { p[0] = BYTE(v); p[1] = BYTE(v >> 8); }
void Put32(BYTE *p, uint32_t v)
{
    p[0] = BYTE(v); p[1] = BYTE(v >> 8); p[2] = BYTE(v >> 16); p[3] = BYTE(v >> 24);
}
uint32_t Get32(const BYTE *p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) |
           (uint32_t(p[3]) << 24);
}

bool TbsSubmit(const BYTE *cmd, UINT32 cmdLen, BYTE *out, UINT32 &outLen)
{
    TBS_CONTEXT_PARAMS2 params{};
    params.version = TBS_CONTEXT_VERSION_TWO;
    params.includeTpm12 = 0;
    params.includeTpm20 = 1;

    TBS_HCONTEXT ctx = 0;
    if (Tbsi_Context_Create(reinterpret_cast<PCTBS_CONTEXT_PARAMS>(&params), &ctx) != TBS_SUCCESS)
        return false;

    outLen = 64;
    const TBS_RESULT rc = Tbsip_Submit_Command(
        ctx, TBS_COMMAND_LOCALITY_ZERO, TBS_COMMAND_PRIORITY_NORMAL,
        cmd, cmdLen, out, &outLen);
    Tbsip_Context_Close(ctx);
    return rc == TBS_SUCCESS && outLen >= 10;
}

} // namespace

bool TpmEacKeyPresent(void)
{
    // TPM2_ReadPublic, no sessions: tag 0x8001, size, code, handle.
    BYTE cmd[14];
    Put16(cmd, 0x8001);
    Put32(cmd + 2, sizeof(cmd));
    Put32(cmd + 6, 0x00000173); // TPM_CC_ReadPublic
    Put32(cmd + 10, kEacHandle);

    BYTE out[64]{};
    UINT32 outLen = 0;
    if (!TbsSubmit(cmd, static_cast<UINT32>(sizeof(cmd)), out, outLen))
        return false;
    return Get32(out + 6) == 0;
}

bool TpmEvictEacKey(std::wstring &detail)
{
    if (!TpmEacKeyPresent()) {
        detail = L"EAC handle already absent from NVRAM";
        return true;
    }

    // TPM2_EvictControl with an empty owner password session. Owner auth is
    // blank on a Windows-provisioned TPM, which is what makes this possible
    // from user mode; a machine that set one returns TPM_RC_AUTH_FAIL and the
    // console says so instead of pretending the key is gone.
    BYTE cmd[32];
    Put16(cmd, 0x8002);                 // TPM_ST_SESSIONS
    Put32(cmd + 2, sizeof(cmd));
    Put32(cmd + 6, 0x00000120);         // TPM_CC_EvictControl
    Put32(cmd + 10, 0x40000001);        // TPM_RH_OWNER
    Put32(cmd + 14, kEacHandle);        // objectHandle
    Put32(cmd + 18, kEacHandle);        // persistentHandle
    Put32(cmd + 22, 9);                 // authArea size
    Put16(cmd + 26, 0x4009);            // TPM_RS_PW
    cmd[28] = 0;                        // nonce size
    cmd[29] = 0;                        // attributes
    Put16(cmd + 30, 0);                 // hmac size

    BYTE out[64]{};
    UINT32 outLen = 0;
    if (!TbsSubmit(cmd, static_cast<UINT32>(sizeof(cmd)), out, outLen)) {
        detail = L"TBS refused the command - TPM busy, close the game and retry";
        return false;
    }

    const uint32_t rc = Get32(out + 6);
    if (rc == 0) {
        detail = L"EAC persistent key 0x810EAC00 evicted - re-provisions on next launch";
        return true;
    }

    wchar_t buf[96];
    swprintf_s(buf, L"EAC key eviction returned TPM rc 0x%03X", rc);
    detail = buf;
    return false;
}

bool TpmIdentityApply(const std::wstring &seed, std::wstring &detail)
{
    if (!TpmPresent()) {
        detail = L"no TPM driver key on this machine - nothing to clear";
        return false;
    }

    // Journal only what exists. A key that is already gone has nothing to
    // preserve, and calling that a failure turns a clean second run into a
    // console full of errors for work that is already done.
    int present = 0;
    int cleared = 0;
    bool journalFailed = false;
    bool ok = true;

    auto clearOne = [&](const wchar_t *sub, const wchar_t *journal) {
        HKEY k = nullptr;
        const bool exists =
            RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub, 0, KEY_READ, &k) == ERROR_SUCCESS;
        if (k)
            RegCloseKey(k);
        if (!exists)
            return;

        present++;

        if (!JournalExists(journal)) {
            std::wstring jerr;
            if (!JournalSaveRegistry(HKEY_LOCAL_MACHINE, sub, journal, jerr))
                journalFailed = true;
        }
        if (RegDeleteTreeW(HKEY_LOCAL_MACHINE, sub) == ERROR_SUCCESS)
            cleared++;
    };

    clearOne(kQuoteKeys, kJournalQuote);
    clearOne(kEndorsement, kJournalEk);
    clearOne(kAikKeys, kJournalAik);
    clearOne(kClearInfo, kJournalClear);

    // Values the service rewrites on its own; no journal needed, and a stale
    // value here is what makes the next provision look like the old machine.
    BYTE aik[32];
    for (int i = 0; i < 4; i++) {
        const uint64_t v = IdentityMix(seed, 0xA1C0F00DULL + static_cast<uint64_t>(i));
        memcpy(aik + i * 8, &v, 8);
    }
    ok &= SetValue(kTpmWmi, L"WindowsAIKHash", REG_BINARY, aik, sizeof(aik));

    static const DWORD kVendors[] = { 0x494E5443u /* INTC */, 0x49465800u /* IFX */,
                                      0x53544D00u /* STM  */, 0x4E545A00u /* NTZ  */ };
    const uint64_t pick = IdentityMix(seed, 0x54504D49ULL); // 'TPMI'
    ok &= SetDword(kTpmWmi, L"TaskManufacturerId",
                   kVendors[(pick >> 7) % (sizeof(kVendors) / sizeof(kVendors[0]))]);

    wchar_t fw[24];
    swprintf_s(fw, L"%u.%u.0.0",
               static_cast<unsigned>(400u + (pick >> 11) % 300u),
               static_cast<unsigned>((pick >> 19) % 40u));
    ok &= SetText(kTpmWmi, L"FirmwareVersionAtLastProvision", fw);
    ok &= SetText(kTpmWmi, L"TaskFirmwareVersion", fw);

    ok &= SetDword(kProvision, L"TotalTPMProvisioningCount", 0);
    ok &= SetDword(kProvision, L"LastTPMProvisionedBootId", 0);

    if (journalFailed)
        detail = L"cleared " + std::to_wstring(cleared) +
                 L" keys, original material not journaled - Restore will be partial";
    else if (!present)
        detail = L"already clear - quote key, EK store, AIK keys all absent";
    else
        detail = L"quote key, EK store, AIK keys cleared, AIK hash regenerated";

    return ok;
}

bool TpmIdentityRestore(std::wstring &err)
{
    static const struct { const wchar_t *journal; } kItems[] = {
        { kJournalQuote },
        { kJournalEk    },
        { kJournalAik   },
        { kJournalClear },
    };

    int restored = 0;
    bool any = false;

    for (const auto &item : kItems) {
        if (!JournalExists(item.journal))
            continue;
        any = true;

        std::wstring e;
        if (JournalRestoreRegistry(HKEY_LOCAL_MACHINE, item.journal, e))
            restored++;
        else if (err.empty())
            err = e;
    }

    if (!any) {
        err = L"no TPM journal";
        return false;
    }
    if (restored == 0) {
        err = L"TPM key material restored partially - run as administrator";
        return false;
    }
    return true;
}
