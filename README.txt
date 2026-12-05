FAV Spoofer 1.08
================

Identity layer for Rob Run (Kefir, Steam AppID 4262460) and the hardware
identifiers Easy Anti-Cheat reads. Changes the values, not the game files.


QUICK CHECKLIST - do these in order
-----------------------------------
1. Right click RobRunSpoofer.exe -> Run as administrator.
   Without elevation the registry writes fail.
2. Press Start Spoofer. That one button elevates, adds the Defender
   exclusion, writes every enabled vector, tries the driver and cleans the
   traces. Each step prints in the CONSOLE.
3. Fully close Rob Run, then launch it again. Alt-tab is not enough.
4. Read the CONSOLE. Any line that did not work says why and what to do.
5. Cleaner page: tick the targets you want, press Start Clean Selected.
   Preview shows what is present without deleting anything.
6. For the two values Windows cannot change from user mode (SMBIOS UUID and
   CPU serial), use Settings > Firmware IDs with DMIEDIT as described below.
7. One Steam account stays one identity. A banned account stays banned.
8. Add this folder to Defender exclusions if files keep disappearing.

Test signing is never touched by this build. There is no option for it and no
BCD change anywhere in the code.


REQUIREMENTS
------------
- Windows 10 / 11, x64
- Administrator (registry, boot sector, BCD)
- Task Scheduler service running, only if you use the SYSTEM worker later
- PowerShell 5.1 for adapter restarts and the WMI refresh
- Plug and Play restarts allowed: the NIC vector drops the link for 2-5 seconds
- IMPORTANT: this build never enables test signing and never writes the BCD.
  Driver Signature Enforcement stays on. The unsigned kernel filter is simply
  skipped when Windows refuses it (error 577); every identity vector is user
  mode and does not need a driver.
- BitLocker: the volume serial IS the volume id. Suspend BitLocker on that
  volume before writing it, or expect a recovery prompt. Disk serial and model
  changes do not touch BitLocker.


FILES
-----
  RobRunSpoofer.exe    the only file people need to run
  cleanpc.ps1          optional standalone cleanup, not required


FIRST RUN
---------
1. Right-click RobRunSpoofer.exe -> Run as administrator
2. Press Start Spoofer - it regenerates the identity, applies every vector and
   prints each step in the CONSOLE panel at the bottom of the window.

No .sys, no .ps1 and no install.bat need to travel with the exe. The
driver binary is written into it at build time by make_blob.ps1.


INTERFACE
---------
The window is a real web page hosted inside the exe (WebView2), not a drawn
GDI form. Three pages on the left:

  Products   the seven identity vectors, the chain indicator and the one
             Start Spoofer button
  Cleaner    every trace target with its own toggle, Preview, Start Clean
             Selected, Restore reg
  Settings   boot volume, driver auto start, game path, firmware IDs,
             Diagnose, Restore everything

Keys 1, 2 and 3 switch pages. Ctrl+Enter runs Start Spoofer from anywhere.
The page lives in the exe as a resource; the exe extracts it to
%LOCALAPPDATA%\FavSpoofer\ui on first run, and the WebView2 profile lives in
%LOCALAPPDATA%\FavSpoofer\WebView2.

The window is 1000x700 and lays itself out again by width: under 880 px the
sidebar drops its labels, under 820 px the two-column split becomes one, under
640 px the vector rows stack. Nothing scrolls inside a panel - the trace list
grows to fit instead. The icon and the logo come out of the same resource
block as the page, so a single exe carries all of it.

Opening is not a wait: the frame is on screen in about a tenth of a second and
the page is live in about half a second. The frame is painted before the browser
is even asked to start, and the browser is told to skip the parts this page
never uses (component updates, sync, breakpad, background networking, the Edge
first-run pages). Run with --timing to see the milestones in
%TEMP%\fav-timing.txt.

Every switch, field and button prints a line in the CONSOLE, and every failure
prints the cause and the fix on the same line. Switching pages is silent on
purpose. On boot the console answers two questions before you touch anything:
which MachineGuid and disk serial this machine will get, and whether Rob Run
was found on disk.

  --classic   draw the old GDI window instead of the page
  --auto      open, then press Start Spoofer once the page is ready
  --timing    write the launch timeline to %TEMP%\fav-timing.txt

If the WebView2 runtime is missing, the exe falls back to the GDI window by
itself, so it still runs on a clean Windows install.


BUTTONS
-------
  Start Spoofer  one button: elevation, Defender exclusion, every enabled
                 vector, the driver attempt, the trace pass
  Reset options  every toggle back on, identity regenerated
  Cleaner page   per-target toggles, Preview, Start Clean Selected,
                 Restore reg
  Settings       boot volume, driver auto start, game path, firmware IDs,
                 Diagnose


WHAT IT CHANGES
---------------
  Disk serial        filtered on IOCTL_STORAGE_QUERY_PROPERTY, live
  SMBIOS serials     system / baseboard / chassis, registry level
  MachineGuid        HKLM\SOFTWARE\Microsoft\Cryptography
  ProductId          HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion
  InstallDate/Time   same key, moved into the last 30-330 days
  SQM MachineId      HKLM\SOFTWARE\Microsoft\SQMClient, fresh GUID
  Volume serial      boot sector, applies on remount
  MAC address        NetworkAddress override per physical adapter
  WMI hardware       BIOS strings, Control\SystemInformation, hardware GUIDs
  Read surfaces      CPU strings, machine name, BuildGUID, EAC error reporter
  TPM identity       quote key, EK cert store, AIK keys, clear history
  Sentry ids         installation id seeded from the identity after a clean

Every registry value is journaled before the write. Restore reads the journal
and writes the original back; a second Apply never overwrites the true
originals with spoofed ones. Journals live in
%ProgramData%\FavSpoofer\journal and survive reboots.

Not covered, and not coverable from ring0 without a hypervisor:
  - CPUID (Win32_Processor.ProcessorId)
  - the SMBIOS UUID served by the mssmbios driver (registry mirror only)
  - the TPM endorsement key itself; what is cleared is the identity Windows
    and EAC keep on top of it, so a new quote key is provisioned on the next
    launch. BitLocker and Windows Hello keep working - nothing sealed to the
    storage root key is touched.


WHERE THE GAME KEEPS ITS TRACES
-------------------------------
The Cleaner page lists every target with its own toggle. Everything is on the
first time the exe runs; untick what you want to keep.

  %USERPROFILE%\AppData\LocalLow\Kefir       DevToDev database, keeps the
                                             previous device id as well
  %USERPROFILE%\AppData\LocalLow\Unity       player cache, logs, analytics
  HKCU\Software\Kefir                        Unity PlayerPrefs
  HKCU\Software\Unity\UnityGraphicsQuality   Unity device quality key
  %WINDIR%\Prefetch\*.pf                     launch traces
  %TEMP%                                     Unity temp files
  %LOCALAPPDATA%\Temp                        Unity temp files
  %WINDIR%\Temp                              crash dumps and temp
  %APPDATA%\Sentry                           crash reporter installation id
  %LOCALAPPDATA%\Sentry                      crash reporter local cache
  %LOCALAPPDATA%\EpicOnlineServices          EOS SDK storage
  %LOCALAPPDATA%\Unity\Analytics             Unity analytics
  %LOCALAPPDATA%\Kefir, %APPDATA%\Kefir      leftovers
  %LOCALAPPDATA%\CrashDumps                  module paths and stack frames
  <steam>\userdata\<id>\4262460              Steam cloud cache

Preview runs the same engine without deleting and reports what is present.
Clean selected runs only the ticked rows. Restore reg reads the registry
journals and puts HKCU\Software\Kefir back exactly.

The DevToDev SQLite database is the critical one: it keeps the previous
device id beside the current one. Wiping it is what stops an old identity
linking to a new one.

EAC runs as a kernel driver and matches known driver binaries and
mapping methods. Any third-party kernel driver carries that risk;
it is separate from the identity vectors this tool changes.


VECTOR STATUS
-------------
  vector                     state in this build
  disk serial                filtered only if the unsigned driver loads
                             (DSE blocks it on a stock machine)
  disk model / firmware      not yet - needs the descriptor fields
  SMBIOS table patch         registry mirrors only; DMIEDIT for the table
  system UUID (type 1)       generated, manual DMIEDIT write
  CPU + memory (type 4/17)   generated, manual DMIEDIT write
  NIC current + permanent    NetworkAddress override per adapter
  GPU name / class strings   not yet
  monitor EDID override      not yet
  Windows identity           applied and journaled
  volume serial              boot sector, journaled value only
  machine SID                not yet
  trace cleaner              full table, per-target, journaled registry
  WMI registry surface       applied and journaled
  CPU + machine name         applied and journaled
  TPM identity cache         cleared, re-provisions on next launch
  Sentry installation id     seeded from the machine identity


FINDING THE INSTALL
-------------------
The Game folder button reads Steam's own library list
(steamapps\libraryfolders.vdf and config\libraryfolders.vdf), then
appmanifest_4262460.acf for the real folder name. If that fails it opens a
folder picker and saves the choice to rob_run_path.txt next to the exe.


UNINSTALL
---------
  sc stop HwidSpoofer
  sc delete HwidSpoofer
  del %SystemRoot%\System32\drivers\HwidSpoofer.sys

This build never writes the BCD and never asks for test signing, so there is
no boot configuration to undo. The volume serial is permanent until you write
the original value back; record it before the first Start.


WHAT THE CLIENT SENDS (from public RE of the 11/25 build)
----------------------------------------------------------
Unity computes device_unique_identifier from five WMI values:
  Win32_BaseBoard.SerialNumber, Win32_BIOS.SerialNumber,
  Win32_Processor.ProcessorId, Win32_DiskDrive.SerialNumber,
  Win32_OperatingSystem.SerialNumber.
The hash is built inside UnityPlayer.dll, not GameAssembly.dll. One ID is
attached to DeviceInfoPerformanceRequest and about 14 other request types,
which is why the getter fires many times per session. tpm_ek_status travels
in the same payload but nothing enforces on it.

Bans are server authoritative: login returns ban_end_ts and ban_reason into
BanModel, then UserBanCheckUpdater shows the ban screen. Client patches do
not change that. The account itself remains a separate vector from the HWID.


OPTIONAL FIRMWARE-LEVEL SPOOF
-----------------------------
The Settings page generates a System UUID and a CPU serial. Those two are
not reachable from ring0: CPUID is read live and the SMBIOS UUID is served
from the mssmbios cache. To make them permanent, use DMIEDIT with the
generated values:

  BIOS first: disable Secure Boot, clear its keys, enable CSM, disable Fast Boot.

  DMIEDIT / Type 001 - System Information
    UUID:           paste the generated System UUID, apply with the lightning bolt
    Serial Number:  paste a fresh serial
  DMIEDIT / Type 002 - Baseboard
    Serial Number:  paste the baseboard serial shown on the Products page
  DMIEDIT / Type 004 - Processor
    Serial Number:  paste the generated CPU serial

Then set the MAC, write the volume serial, clean the traces and reboot.
Do this only if the BIOS menu exposes DMIEDIT; a wrong write to the SMBIOS
table can stop the machine posting. Write down every original value first.


READ SURFACES - WHY ONE PATH IS NOT ENOUGH
------------------------------------------
Every identifier has more than one read path. Writing one and leaving the
other does not hide the machine; it makes the mismatch the fingerprint. Each
vector therefore writes every path it can reach, and Diagnose prints a check
per path so a half-covered surface says so instead of reporting success.

  CPU name        HARDWARE\DESCRIPTION\System\CentralProcessor\0
                  ProcessorNameString and ~MHz. VendorIdentifier and the
                  identifier string are left as the architecture reports them:
                  an Intel identifier with an Intel vendor is coherent, a
                  spoofed AMD name against a real Intel CPUID is not.
  machine name    Control\ComputerName\ComputerName + ActiveComputerName +
                  Tcpip\Parameters Hostname / NV Hostname. Environment.MachineName
                  itself is a kernel call, so it changes on the next boot while
                  every registry reader sees the new name immediately.
  install id      CurrentVersion\BuildGUID and UBR.
  EAC reporter    WOW6432Node\EasyAntiCheat_EOS ErrRpt_* values, which keep the
                  product and deployment id of the last run.

Named blockers, stated here rather than papered over:

  GPU name        read five ways: the display class key, its Control\Video
                  mirror, DeviceMap\VIDEO, Win32_VideoController and DXGI. The
                  last two come from the driver, not the registry, so a
                  registry-only rewrite leaves three paths agreeing and two
                  contradicting them. This build does not write the GPU name at
                  all, so nothing contradicts anything.
  SMBIOS UUID     served by mssmbios from firmware. The registry mirrors are
                  rewritten; the class value is not.
  CPUID           an instruction. Only a hypervisor can change what it returns.
  TPM EK          the endorsement key is burned into the chip. What is cleared
                  is the identity Windows and EAC keep on top of it, including
                  the persistent EAC key at 0x810EAC00, which is evicted from
                  NVRAM so the next launch provisions a fresh one.
  SRK 0x81000001  left alone on purpose: evicting it orphans every BitLocker
                  and Windows Hello secret sealed to it.
  systeminfo      Unity's deviceUniqueIdentifier is a hash of the components.
                  The components are spoofed, so the hash moves with them; the
                  getter itself is inside the game and is not hooked.

Journal rule - first write wins
-------------------------------
Every value is captured once, before it is first overwritten, and that capture
is never replaced. Pressing Start a second time while the machine is already
spoofed therefore does not record the spoofed string as the original - the
journal still holds the value the machine had before the first press, and
Restore returns exactly that. Journals are deleted only after a restore that
succeeded, so the next Start captures a fresh baseline.

TROUBLESHOOTING - cause and fix
-------------------------------
577 - unsigned driver
  Cause: Windows refuses to load a kernel driver without a signature, and
  Driver Signature Enforcement is on by design in this build.
  Effect: only the live disk-serial filter is skipped. Every other vector is
  user mode and still applies with no reboot. Start prints a note and moves on.
  There is no test-signing path and no BCD change to make it load.

The disk serial still looks real
  Cause: the filter is a kernel driver and DSE blocks it on a stock machine.
  Fix options: none inside this tool. A signed or mapped driver is a separate
  project; without it the serial is read from the drive itself.

Banned again after a clean
  Cause: the ban is tied to the values the game hashes at login, and cleaning
  files does not change a hardware value that was not spoofed. Cleaning stops
  an old identity from linking to a new one; it does not change the current one.
  Also, bans are server authoritative - login returns ban_end_ts regardless of
  what the client shows.

Files disappear after extraction
  Cause: the antivirus quarantined the unsigned binary.
  Fix: add the folder to Defender exclusions before unpacking.

Volume serial looks unchanged
  Cause: on the running system disk Windows write-protects the boot sector, so
  the lock and the raw write are refused (the reader sees the old value). This
  is an OS boundary, not a missing feature.
  Fix: the write works on a data volume, or on the system volume when the exe is
  run from another Windows install or WinPE. Everything else in the chain still
  applies.

MAC address reverted
  Cause: that adapter ignores the NetworkAddress override.
  Fix: verify with "getmac /v" after the adapter restart.

Game path not found
  Cause: Steam library list unreadable, or the game is not installed.
  Fix: Settings > Saved game path > Set.

Locked files during cleanup
  Cause: a running process still holds them open.
  Fix: close Rob Run and EAC, then press Start Clean Selected again. Files
  that stay locked are queued for delete at the next reboot.


ملاحظات بالعربي
---------------
- شغّل البرنامج كمسؤول (Run as administrator).
- ما في test signing نهائياً بهذا البناء — البرنامج ما بيلمس الـ BCD أبداً.
- الترتيب: Start Spoofer -> اقرأ الكونسول -> أقفل اللعبة وشغّلها من جديد.
- زر Game folder بيلاقي مسار اللعبة من قائمة مكتبات ستيم، وإذا ما لقى بيفتح
  مستكشف وتختار المجلد مرة وحدة وبينحفظ.
- سيريال الهارد ديسك بينحفظ بالبوت سكتور — سجّل القيمة الأصلية قبل أول Start.
- صفحة Cleaner فيها كل الأهداف بأسطر منفصلة: Preview يعرض بدون حذف،
  Start Clean Selected يحذف المحدد فقط، و Restore reg يرجّع الريجستري من الجورنال.
- تنظيف الملفات بيمنع ربط الهوية القديمة بالجديدة، بس ما بيغيّر HWID حقيقي
  لسّا ما انعمل له spoof. الباند من السيرفر، مو من الملفات.
- البرنامج ما بيلمس ملفات اللعبة، بس بيغيّر معرّفات الجهاز.


بالعربي
-------
- شغّل الأداة كمسؤول (Run as administrator).
- لا test signing ولا أي تعديل على BCD — الأداة لا تلمسهما أبداً.
- الترتيب: Start Spoofer، ثم أغلق اللعبة تماماً، ثم شغّلها من جديد.
- سبعة مفاتيح: سيريال الدسك، حذف الآثار، MachineGuid، SMBIOS + WMI، الماك، سيريال الفوليوم، وهوية TPM.
- TPM: يمسح مفتاح EAC والـ EK والـ AIK والـ AIK hash، فيُعاد التسجيل عند أول تشغيل للعبة. البيتلوكر وويندوز هيلو ما ينلمسون.
- WMI: يكتب BIOS و SystemInformation و ComputerHardwareIds — القيم اللي تقرأها اللعبة من الريجستري.
- Sentry: بعد التنظيف يكتب installation id ثابت مشتق من الهوية، بدل ما يتولّد عشوائي كل مرة.
- Cleaner: كل الأهداف مفعّلة. Preview يعرض بدون حذف، و Start Clean Selected ينفّذ.
- Restore reg يرجّع مفاتيح الريجستري من الجورنال، و Restore everything يرجّع الهوية كاملة.

all rights for ad0m
