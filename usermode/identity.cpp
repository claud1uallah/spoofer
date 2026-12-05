#include "usermode.h"
#include <random>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace {

const char kUpper[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
const char kHex[]   = "0123456789ABCDEF";

void FillAscii(char *dst, size_t cap, const char *alphabet, size_t alphaLen,
               std::mt19937_64 &rng, size_t count)
{
    if (count >= cap)
        count = cap - 1;
    for (size_t i = 0; i < count; i++)
        dst[i] = alphabet[rng() % alphaLen];
    dst[count] = 0;
}

void MakeDiskSerial(char *dst, size_t cap, std::mt19937_64 &rng)
{
    static const char *prefixes[] = {
        "WD-WCC", "WD-WMC", "S3Z", "Z1D", "2FGH", "50026B72", "ST", "CT"
    };
    const size_t prefixCount = sizeof(prefixes) / sizeof(prefixes[0]);
    const char *prefix = prefixes[rng() % prefixCount];
    size_t prefixLen = strlen(prefix);
    size_t total = prefixLen + 8 + (rng() % 5);

    if (total >= cap)
        total = cap - 1;

    memcpy(dst, prefix, prefixLen);
    FillAscii(dst + prefixLen, cap - prefixLen, kUpper, sizeof(kUpper) - 1,
              rng, total - prefixLen);
}

void MakeSmbiosSerial(char *dst, size_t cap, std::mt19937_64 &rng)
{
    FillAscii(dst, cap, kUpper, sizeof(kUpper) - 1, rng, 10 + (rng() % 4));
}

void WidenAscii(const char *src, wchar_t *dst, size_t cap)
{
    size_t i = 0;
    while (src[i] && (i + 1) < cap) {
        dst[i] = static_cast<wchar_t>(static_cast<unsigned char>(src[i]));
        i++;
    }
    dst[i] = 0;
}

/* A spoofed identity is generated once per machine and reused. Regenerating
 * it on every launch hands the anti-cheat a device whose serials change
 * between sessions - the anomaly a spoofer is supposed to avoid. */
bool LoadOrCreateSeed(std::mt19937_64 &rng)
{
    wchar_t local[MAX_PATH]{};
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH))
        return false;
    std::wstring dir = std::wstring(local) + L"\\RobRunSpoof";
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring file = dir + L"\\identity.seed";

    uint64_t seed = 0;
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD got = 0;
        ReadFile(h, &seed, sizeof(seed), &got, nullptr);
        CloseHandle(h);
        if (got == sizeof(seed) && seed) {
            rng.seed(seed);
            return true;
        }
    }

    std::random_device rd;
    seed = (static_cast<uint64_t>(rd()) << 32) ^ rd() ^ GetTickCount64();
    if (!seed)
        seed = 0x9E3779B97F4A7C15ULL;
    h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;
        WriteFile(h, &seed, sizeof(seed), &wrote, nullptr);
        CloseHandle(h);
    }
    rng.seed(seed);
    return true;
}

} // namespace

std::wstring GuidToString(const GUID &g)
{
    wchar_t buf[40];
    swprintf_s(buf, L"%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
               g.Data1, g.Data2, g.Data3,
               g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
               g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    return std::wstring(buf);
}

uint64_t IdentityMix(const std::wstring &text, uint64_t salt)
{
    // FNV-1a over UTF-16 units, then a splitmix64 finaliser. Deterministic for
    // one machine identity, so every derived surface moves together and a
    // regenerated identity moves all of them at once.
    uint64_t h = 0xCBF29CE484222325ULL ^ salt;
    for (wchar_t c : text) {
        h ^= static_cast<uint64_t>(static_cast<unsigned short>(c));
        h *= 0x100000001B3ULL;
        h ^= h >> 29;
    }

    h += 0x9E3779B97F4A7C15ULL;
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ULL;
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBULL;
    return h ^ (h >> 31);
}

void IdentityGuidBytes(const wchar_t *tag, const std::wstring &seed, BYTE out[16])
{
    const std::wstring salted = std::wstring(tag) + L"|" + seed;
    const uint64_t a = IdentityMix(salted, 0x51ED2701ULL);
    const uint64_t b = IdentityMix(salted, 0xA17E5D3BULL);

    GUID g{};
    g.Data1 = static_cast<unsigned long>(a >> 32);
    g.Data2 = static_cast<unsigned short>(a >> 16);
    g.Data3 = static_cast<unsigned short>((a & 0x0FFF) | 0x4000); // version 4
    for (int i = 0; i < 8; i++)
        g.Data4[i] = static_cast<unsigned char>(b >> (8 * i));
    g.Data4[0] = static_cast<unsigned char>((g.Data4[0] & 0x3F) | 0x80); // RFC variant

    memcpy(out, &g, 16);
}

std::wstring IdentityGuid(const wchar_t *tag, const std::wstring &seed)
{
    GUID g{};
    IdentityGuidBytes(tag, seed, reinterpret_cast<BYTE *>(&g));
    return GuidToString(g);
}

void MakeFirmwareIds(std::wstring &uuid, std::wstring &cpuSerial)
{
    std::random_device rd;
    std::mt19937_64 rng((static_cast<uint64_t>(rd()) << 32) ^ rd());

    GUID g{};
    g.Data1 = static_cast<unsigned long>(rng());
    g.Data2 = static_cast<unsigned short>(rng());
    g.Data3 = static_cast<unsigned short>((rng() & 0x0FFF) | 0x4000);
    for (int i = 0; i < 8; i++)
        g.Data4[i] = static_cast<unsigned char>(rng());
    g.Data4[0] = static_cast<unsigned char>((g.Data4[0] & 0x3F) | 0x80);

    uuid = GuidToString(g);

    wchar_t buf[24];
    uint64_t v = rng() ^ (rng() << 17);
    swprintf_s(buf, L"%016llX", static_cast<unsigned long long>(v));
    cpuSerial = buf;
}

void MakeProfile(SPOOF_PROFILE &p)
{
    std::mt19937_64 rng(0x51F0A3ULL);
    if (!LoadOrCreateSeed(rng)) {
        std::random_device rd;
        rng.seed((static_cast<uint64_t>(rd()) << 32) ^ rd());
    }

    memset(&p, 0, sizeof(p));

    MakeDiskSerial(p.DiskSerial, sizeof(p.DiskSerial), rng);
    MakeSmbiosSerial(p.SmbiosSystemSerial, sizeof(p.SmbiosSystemSerial), rng);
    MakeSmbiosSerial(p.SmbiosBaseboardSerial, sizeof(p.SmbiosBaseboardSerial), rng);
    MakeSmbiosSerial(p.SmbiosChassisSerial, sizeof(p.SmbiosChassisSerial), rng);

    GUID guid{};
    guid.Data1 = static_cast<unsigned long>(rng());
    guid.Data2 = static_cast<unsigned short>(rng());
    guid.Data3 = static_cast<unsigned short>((rng() & 0x0FFF) | 0x4000);
    for (int i = 0; i < 8; i++)
        guid.Data4[i] = static_cast<unsigned char>(rng());
    guid.Data4[0] = static_cast<unsigned char>((guid.Data4[0] & 0x3F) | 0x80);

    std::wstring g = GuidToString(guid);
    wcsncpy_s(p.MachineGuid, g.c_str(), _TRUNCATE);

    wchar_t productId[40];
    swprintf_s(productId, L"%05u-%05u-%05u-AA%03u",
               static_cast<unsigned>(rng() % 100000),
               static_cast<unsigned>(rng() % 100000),
               static_cast<unsigned>(rng() % 100000),
               static_cast<unsigned>(rng() % 1000));
    wcsncpy_s(p.ProductId, productId, _TRUNCATE);

    unsigned serial = static_cast<unsigned>(rng() & 0xFFFFFFFFu);
    swprintf_s(p.VolumeSerial, L"%08X", serial);

    p.Mac[0] = 0x02;
    p.Mac[1] = static_cast<UCHAR>(rng());
    p.Mac[2] = static_cast<UCHAR>(rng());
    p.Mac[3] = static_cast<UCHAR>(rng());
    p.Mac[4] = static_cast<UCHAR>(rng());
    p.Mac[5] = static_cast<UCHAR>(rng());
    p.MacValid = 1;
    p.Active = 1;
}
