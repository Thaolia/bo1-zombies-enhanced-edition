// The Switch entry (libnx). It mounts romfs for the game data, refuses applet mode (which gets a fraction of the RAM
// and cannot run the engine, switch-homebrew.md), shows the start menu (switch_launcher.cpp), then hands the engine's
// WinMain the same start as every platform.
// The Win32 shims and the minidump flag are shared with posix; only the entry and romfs differ, so this file stands
// in for posix_main.cpp on the switch build.

// libnx first: the Win32 shim's <windows.h> does `#define interface struct`, which breaks libnx headers that use
// `interface` as an identifier, so <switch.h> must be parsed before it.
#include <switch.h>

#include <win32/win_main.h>

#include "launcher_config.h"
#include "switch_launcher.h"
#include "switch_net.h"
#include "switch_pgo.h"

#include <platform/launch_cfg.h>
#include <platform/netlog.h>

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

extern "C" void Switch_BootLogWrite(const char *text);
extern "C" void Switch_BootLogFlush(void);

namespace
{
bool s_miniDumpStarted;
}

// As on posix: win_mini_dumper.cpp is Windows-only and writes nothing here, so starting the minidump is just the flag
// assertive.cpp reads.
void __cdecl Sys_StartMiniDump(bool)
{
    s_miniDumpStarted = true;
}

bool __cdecl Sys_IsMiniDumpStarted()
{
    return s_miniDumpStarted;
}

namespace
{
const char *const kDataDir = "sdmc:/switch/bo1zm";
const char *const kBootLogPath = "sdmc:/switch/bo1zm/boot.log";
// The console has no command line: the engine's start-up arguments live in a text file on the SD card, which the start
// menu writes (e.g. "+set bo1_zombies 1 ... +devmap zombie_cosmodrome") and a skip_menu boot reads as it is. Absent or
// empty there, the default boots solo zombies into the game's own front end.
const char *const kLaunchConfigPath = "sdmc:/switch/bo1zm/launch.cfg";
// Presence-only bring-up override: with this file on the SD card the engine runs even outside application mode, so a
// directly-loaded NRO (as an emulator loads it) can be exercised past the refusal screen. Hardware behaviour without
// the file is unchanged: applet mode is refused.
const char *const kAllowAppletPath = "sdmc:/switch/bo1zm/allow_applet";
// Presence-only: boot without the start menu (switch_launcher.cpp), on launch.cfg and gfx.cfg as they are on the SD.
// An emulator or a scripted run has no one to press Start.
const char *const kSkipMenuPath = "sdmc:/switch/bo1zm/skip_menu";
const char *const kGfxConfigPath = "sdmc:/switch/bo1zm/gfx.cfg";
const char *const kMenuConfigPath = "sdmc:/switch/bo1zm/menu.cfg";
const char *const kDefaultArgs = "+set bo1_zombies 1";
char s_commandLine[BO1_COMMAND_LINE_SIZE];

// Append one line to the SD boot log and echo it to stdout (an emulator captures stdout to its own log).
void BootLog(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    std::printf("[bo1zm] %s\n", line);
    std::fflush(stdout);
    char out[sizeof(line) + 1];
    std::snprintf(out, sizeof(out), "%s\n", line);
    Switch_BootLogWrite(out);
}

const char *AppletTypeName(AppletType t)
{
    switch (t)
    {
    case AppletType_None:
        return "None";
    case AppletType_Default:
        return "Default";
    case AppletType_Application:
        return "Application";
    case AppletType_SystemApplet:
        return "SystemApplet";
    case AppletType_LibraryApplet:
        return "LibraryApplet";
    case AppletType_OverlayApplet:
        return "OverlayApplet";
    case AppletType_SystemApplication:
        return "SystemApplication";
    default:
        return "?";
    }
}

bool FileExists(const char *path)
{
    FILE *f = std::fopen(path, "rb");
    if (!f)
        return false;
    std::fclose(f);
    return true;
}

void LoadLaunchArgs()
{
    FILE *f = std::fopen(kLaunchConfigPath, "rb");
    size_t n = 0;
    if (f)
    {
        n = std::fread(s_commandLine, 1, sizeof(s_commandLine) - 1, f);
        std::fclose(f);
    }
    s_commandLine[n] = '\0';
    n = LaunchCfg_Normalize(s_commandLine, n);
    if (n == 0)
        std::snprintf(s_commandLine, sizeof(s_commandLine), "%s", kDefaultArgs);
}

// gfx.cfg holds the graphics backend ("deko3d", "gl" or "null"); "" when the file is absent or empty.
void LoadBackendConfig(char *backend, size_t size)
{
    backend[0] = '\0';
    if (FILE *gf = std::fopen(kGfxConfigPath, "rb"))
    {
        const size_t n = std::fread(backend, 1, size - 1, gf);
        std::fclose(gf);
        backend[n] = '\0';
        for (size_t i = 0; i < n; ++i)
            if (backend[i] == '\r' || backend[i] == '\n' || backend[i] == ' ')
                backend[i] = '\0';
    }
}

// The start menu's settings (menu.cfg, launcher_config.h), in every boot: the menu wrote them as it closed, and a
// skip_menu boot keeps the last ones chosen. No file: the defaults.
LauncherSettings LoadMenuSettings()
{
    std::string text;
    if (FILE *f = std::fopen(kMenuConfigPath, "rb"))
    {
        char buf[4096];
        text.assign(buf, std::fread(buf, 1, sizeof(buf), f));
        std::fclose(f);
    }
    return Launcher_ParseSettings(text);
}

// The pad layout for the controller layer. A menu.cfg without pad lines: the game's own.
void ApplyPadLayout(const LauncherSettings &settings)
{
    if (!Bo1_SetGamepadRemap(settings.pad))
    {
        BootLog("pad layout refused (not a permutation) -> the game's own");
        return;
    }
    if (Bo1_PadRemapIsIdentity(settings.pad))
    {
        BootLog("pad layout: the game's own");
        return;
    }
    std::string changed;
    for (int i = 0; i < BO1_PAD_COUNT; ++i)
        if (settings.pad.source[i] != i)
            changed += std::string(changed.empty() ? "" : ", ") + Launcher_PadButtonLabel(i) + " <- " +
                       Launcher_PadButtonLabel(settings.pad.source[i]);
    BootLog("pad layout: %s", changed.c_str());
}

// The renderer's upscaler, FSR 1.0 or Arm ASR (posix_d3d9host.cpp reads the variables at the device's creation).
void ApplyUpscale(const LauncherSettings &settings)
{
    const std::vector<std::string> environment = Launcher_UpscaleEnvironment(settings);
    for (const std::string &assignment : environment)
    {
        const size_t equals = assignment.find('=');
        setenv(assignment.substr(0, equals).c_str(), assignment.c_str() + equals + 1, 1);
        BootLog("upscale -> %s", assignment.c_str());
    }
    if (environment.empty())
        BootLog("upscale: none (%dp%s)", settings.height, settings.upscaler ? ", upscalers only below 720p" : "");
}

// The dispatcher reads BO1_GFX_BACKEND; without it the default applies (GL when it gets a context).
void ApplyBackend(const char *backend)
{
    if (!backend[0])
        return;
    setenv("BO1_GFX_BACKEND", backend, 1);
    BootLog("gfx backend -> BO1_GFX_BACKEND=%s", backend);
    // deko3d drives the console window (nwindowGetDefault) itself; SDL must not also grab it for an EGL/GL context, or
    // dkSwapchainCreate fails. The dummy video driver gives the engine its window object without touching nwindow. GL
    // path is unaffected (this only fires for deko3d).
    if (!std::strcmp(backend, "deko3d"))
    {
        setenv("SDL_VIDEODRIVER", "dummy", 1);
        BootLog("deko3d backend -> SDL_VIDEODRIVER=dummy (deko3d owns nwindowGetDefault)");
    }
}

// Application mode gives the process the console's memory; applet mode (album, overlay) gives a fraction and cannot
// run the engine. Refuse it cleanly with an on-screen message instead of crashing later (switch-homebrew.md).
bool InApplicationMode()
{
    const AppletType type = appletGetAppletType();
    return type == AppletType_Application || type == AppletType_SystemApplication;
}

void ShowAppletModeMessage()
{
    consoleInit(nullptr);
    std::printf("\n  BO1 Zombies needs application mode.\n");
    std::printf("  Launch it over a game (title takeover): hold R while starting a game.\n\n");
    std::printf("  Press + to exit.\n");
    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    while (appletMainLoop())
    {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus)
            break;
        consoleUpdate(nullptr);
    }
    consoleExit(nullptr);
}
} // namespace

// The one writer of the SD boot log, for switch_main, the engine (Switch_DebugLog) and the deko3d backend. Horizon's
// FS lets a single handle write a file: while the engine held its own "ab" handle, every other fopen of boot.log
// failed, so the backend's lines never reached the SD. fflush only hands the bytes to the FS service, which commits
// them on fsFileFlush or close: a console run that ended in a crash kept its log only up to a minute before it (no
// line of the lag or the crash), so the file is committed at most a second after its last write.
// Each fflush is an FS IPC and each commit an SD write, which the logging thread (Backend, Main) used to wait for:
// callers copy their line into a ring and a thread of its own writes it (bo2-360-nx measured +1 % and a worst frame
// five times shorter for the same change). A line that does not fit is written by its caller after the ring, so no
// line is lost and the order holds. Lock order: s_ringLock, then s_fileLock.
namespace
{
constexpr size_t kLogRingSize = 256 * 1024;
char s_logRing[kLogRingSize];
u64 s_logHead, s_logTail; // bytes ever queued / taken by the writer; the ring holds [tail, head)
std::mutex s_ringLock, s_fileLock;
std::condition_variable s_logWake;
bool s_logThreadRunning, s_logStop;
Thread s_logThread;
FILE *s_logFile;
bool s_logOpened;
u64 s_logLastCommit;
bool s_logUncommitted;
std::atomic<u64> s_logWorstCallTicks{0}, s_logWorstSyncTicks{0};

void AtomicMax(std::atomic<u64> &worst, u64 value)
{
    u64 seen = worst.load(std::memory_order_relaxed);
    while (value > seen && !worst.compare_exchange_weak(seen, value, std::memory_order_relaxed))
    {
    }
}

// Under s_fileLock.
void LogFileWrite(const char *data, size_t size)
{
    if (!s_logOpened)
    {
        s_logOpened = true;
        s_logFile = std::fopen(kBootLogPath, "ab");
    }
    if (!s_logFile || !size)
        return;
    std::fwrite(data, 1, size, s_logFile);
    std::fflush(s_logFile);
    s_logUncommitted = true;
}

// Under s_fileLock.
void LogFileCommit()
{
    if (!s_logFile || !s_logUncommitted)
        return;
    const u64 start = armGetSystemTick();
    fsync(fileno(s_logFile));
    s_logLastCommit = armGetSystemTick();
    s_logUncommitted = false;
    AtomicMax(s_logWorstSyncTicks, s_logLastCommit - start);
}

// Under s_ringLock and s_fileLock: the ring's bytes to the file, oldest first.
void LogDrainRingLocked()
{
    while (s_logTail != s_logHead)
    {
        const size_t at = size_t(s_logTail % kLogRingSize);
        const size_t run = std::min(size_t(s_logHead - s_logTail), kLogRingSize - at);
        LogFileWrite(s_logRing + at, run);
        s_logTail += run;
    }
}

void LogThreadMain(void *)
{
    static char chunk[64 * 1024];
    const u64 second = armGetSystemTickFreq();
    std::unique_lock<std::mutex> ring(s_ringLock);
    for (;;)
    {
        if (s_logTail == s_logHead)
        {
            if (s_logStop)
                break;
            bool commitDue;
            {
                const std::lock_guard<std::mutex> file(s_fileLock);
                commitDue = s_logUncommitted;
            }
            if (commitDue)
                s_logWake.wait_for(ring, std::chrono::milliseconds(1000));
            else
                s_logWake.wait(ring);
        }
        size_t taken = 0;
        while (s_logTail != s_logHead && taken < sizeof(chunk))
        {
            const size_t at = size_t(s_logTail % kLogRingSize);
            const size_t run = std::min({size_t(s_logHead - s_logTail), kLogRingSize - at, sizeof(chunk) - taken});
            std::memcpy(chunk + taken, s_logRing + at, run);
            s_logTail += run;
            taken += run;
        }
        // The file lock is taken before the ring is let go, so a caller that writes past a full ring waits for this
        // chunk to reach the file first.
        std::unique_lock<std::mutex> file(s_fileLock);
        ring.unlock();
        LogFileWrite(chunk, taken);
        if (s_logUncommitted && armGetSystemTick() - s_logLastCommit >= second)
            LogFileCommit();
        file.unlock();
        ring.lock();
    }
}
} // namespace

extern "C" void Switch_BootLogWrite(const char *text)
{
    NetLog_Print(text); // phase 8: the whole boot log to the server it joins (src/platform/netlog.cpp)
    const u64 start = armGetSystemTick();
    const size_t size = std::strlen(text);
    {
        std::unique_lock<std::mutex> ring(s_ringLock);
        if (s_logThreadRunning && size <= kLogRingSize - size_t(s_logHead - s_logTail))
        {
            for (size_t done = 0; done < size;)
            {
                const size_t at = size_t(s_logHead % kLogRingSize);
                const size_t run = std::min(size - done, kLogRingSize - at);
                std::memcpy(s_logRing + at, text + done, run);
                s_logHead += run;
                done += run;
            }
            ring.unlock();
            s_logWake.notify_one();
        }
        else
        {
            const std::lock_guard<std::mutex> file(s_fileLock);
            LogDrainRingLocked();
            LogFileWrite(text, size);
            if (!s_logThreadRunning || armGetSystemTick() - s_logLastCommit >= armGetSystemTickFreq())
                LogFileCommit();
        }
    }
    AtomicMax(s_logWorstCallTicks, armGetSystemTick() - start);
}

// Everything queued, on the SD and committed, from the calling thread: before an abort's break, and at exit.
extern "C" void Switch_BootLogFlush(void)
{
    const std::lock_guard<std::mutex> ring(s_ringLock);
    const std::lock_guard<std::mutex> file(s_fileLock);
    LogDrainRingLocked();
    LogFileCommit();
}

// The worst time a caller spent in Switch_BootLogWrite and the worst commit since the last call, in microseconds.
extern "C" void Switch_BootLogTakeStats(unsigned *worstCallUs, unsigned *worstSyncUs)
{
    *worstCallUs = unsigned(armTicksToNs(s_logWorstCallTicks.exchange(0)) / 1000);
    *worstSyncUs = unsigned(armTicksToNs(s_logWorstSyncTicks.exchange(0)) / 1000);
}

namespace
{
// Core 1: of the three the application gets, the one the console's perf lines show least loaded (Main runs on 0,
// Backend mostly on 2). Until it runs, and after it stops, callers write their lines themselves.
void StartLogThread()
{
    const Result rc = threadCreate(&s_logThread, LogThreadMain, nullptr, nullptr, 0x8000, 0x2C, 1);
    if (R_SUCCEEDED(rc) && R_SUCCEEDED(threadStart(&s_logThread)))
    {
        const std::lock_guard<std::mutex> ring(s_ringLock);
        s_logThreadRunning = true;
        return;
    }
    if (R_SUCCEEDED(rc))
        threadClose(&s_logThread);
    char line[96];
    std::snprintf(line, sizeof(line), "log thread not started (0x%x): callers write the log\n", rc);
    Switch_BootLogWrite(line);
}

void StopLogThread()
{
    {
        const std::lock_guard<std::mutex> ring(s_ringLock);
        if (!s_logThreadRunning)
            return;
        s_logStop = true;
    }
    s_logWake.notify_one();
    threadWaitForExit(&s_logThread);
    threadClose(&s_logThread);
    {
        const std::lock_guard<std::mutex> ring(s_ringLock);
        s_logThreadRunning = false;
    }
    Switch_BootLogFlush();
}
} // namespace

extern "C" char _start[]; // libnx's crt0 entry, the module's first byte: ELF address 0

// libnx's diagAbortWithResult is weak; this one logs, then breaks as libnx's does. The release libdeko3d aborts
// through it on any error (its RaiseError: a failed block allocation, a swapchain acquire or present that fails, a
// queue flushed after a GPU fault), so without it the console's log just stops. The frames are the return addresses
// of the frame-record chain as ELF offsets (addr2line on the .elf, minus 4 for the call).
extern "C" NX_NORETURN void diagAbortWithResult(Result res)
{
    char line[512];
    int n = std::snprintf(line, sizeof(line), "*** abort: result 0x%x (module %u, description %u), frames:", res,
                          unsigned(R_MODULE(res)), unsigned(R_DESCRIPTION(res)));
    const uintptr_t base = reinterpret_cast<uintptr_t>(_start);
    const uintptr_t *fp = static_cast<const uintptr_t *>(__builtin_frame_address(0));
    for (int i = 0; i < 10 && fp && !(reinterpret_cast<uintptr_t>(fp) & 15) && n < int(sizeof(line)) - 24; ++i)
    {
        n += std::snprintf(line + n, sizeof(line) - n, " 0x%lx", static_cast<unsigned long>(fp[1] - base));
        const uintptr_t *next = reinterpret_cast<const uintptr_t *>(fp[0]);
        if (next <= fp || reinterpret_cast<uintptr_t>(next) - reinterpret_cast<uintptr_t>(fp) > (1u << 20))
            break;
        fp = next;
    }
    std::snprintf(line + n, sizeof(line) - n, "\n");
    Switch_BootLogWrite(line);
    Switch_BootLogFlush(); // the lines just before the abort explain it: on the SD before the break
    svcOutputDebugString(line, std::strlen(line)); // an emulator dies on the break and loses its unflushed SD writes
    svcBreak(BreakReason_Panic, reinterpret_cast<uintptr_t>(&res), sizeof(res));
    __builtin_unreachable();
}

namespace
{
bool s_psmTried = false, s_psmUp = false;
} // namespace

// The battery charge for the on-screen counter (cl_scrn_mp.cpp), or -1 without the psm service. Each query is an IPC
// call, so the value is refreshed every 5 s rather than every frame.
extern "C" int Bo1_StopThreadsForExit(unsigned timeoutMs); // win32_threads.cpp

// atexit, from the engine's exit() (Sys_Quit): hbloader takes the process back, so the engine's threads must be gone
// first (Bo1_StopThreadsForExit). One that does not stop within a second ends the whole process instead, back to the
// HOME menu rather than hbmenu, but never into unmapped code.
static void StopEngineThreadsAtExit()
{
    const int left = Bo1_StopThreadsForExit(1000);
    if (left)
    {
        BootLog("exit: %d engine thread(s) still running after 1 s, ending the process", left);
        Switch_PgoStop();
        Switch_BootLogFlush();
        svcExitProcess();
    }
    Switch_PgoStop(); // the training build's last dump, once nothing runs the game code any more
    BootLog("exit: engine threads stopped. Shutdown complete");
    StopLogThread(); // after its last line: it flushes and commits them all
}

extern "C" int Switch_BatteryPercent()
{
    static int percent = -1;
    static u64 lastTick = 0;
    if (!s_psmTried)
    {
        s_psmTried = true;
        const Result rc = psmInitialize();
        s_psmUp = R_SUCCEEDED(rc);
        BootLog("psmInitialize -> 0x%x", rc);
    }
    if (!s_psmUp)
        return -1;
    const u64 now = armGetSystemTick();
    if (percent < 0 || armTicksToNs(now - lastTick) >= 5000000000ull)
    {
        u32 charge = 0;
        if (R_SUCCEEDED(psmGetBatteryChargePercentage(&charge)))
            percent = int(charge);
        lastTick = now;
    }
    return percent;
}

int main(int, char **)
{
    // Make the data dir so even a first boot on a fresh SD can leave its log (EEXIST is fine).
    mkdir("sdmc:/switch", 0777);
    mkdir(kDataDir, 0777);
    // Start each launch with a fresh log instead of appending to every prior run: truncate it once here, before the
    // first BootLog opens the shared writer.
    if (FILE *fresh = std::fopen(kBootLogPath, "wb"))
        std::fclose(fresh);
    StartLogThread();
    BootLog("=== BO1 Zombies (Switch) boot ===");
    Switch_PgoStart();

    // The desktop builds run with the working directory set to the install folder, and the engine depends on it: it
    // opens a few files before the filesystem is up (localization.txt in Win_InitLocalization, read with a path
    // relative to the cwd via FileWrapper_Open), and fs_basepath defaults to Sys_Cwd(). There is no launcher to set
    // the cwd on the console, so set it to the data dir here; without it the language never resolves (the zone path
    // becomes zone\(null)\...) and fs_basepath comes out empty (the search path is //main).
    const int cdrc = chdir(kDataDir);
    char cwdbuf[256];
    BootLog("chdir(%s) -> %d; cwd = %s", kDataDir, cdrc, getcwd(cwdbuf, sizeof(cwdbuf)) ? cwdbuf : "(getcwd failed)");

    const AppletType at = appletGetAppletType();
    BootLog("applet type = %d (%s)", (int)at, AppletTypeName(at));

    const bool allowApplet = FileExists(kAllowAppletPath);
    if (!InApplicationMode() && !allowApplet)
    {
        BootLog("not application mode and no allow_applet sentinel -> refusal screen");
        ShowAppletModeMessage();
        return 0;
    }
    if (!InApplicationMode())
        BootLog("applet mode, but allow_applet present -> continuing (bring-up)");

    const Result rrc = romfsInit(); // romfs:/ holds no data here (data stays on the SD card); log whether it mounted
    BootLog("romfsInit -> 0x%x%s", rrc, R_SUCCEEDED(rrc) ? " (mounted)" : " (none; data from SD)");
    // Which NRO wrote this log: the link time the build packs into romfs (CMakeLists.txt), not a compile-time
    // __DATE__, which only changes when this file recompiles.
    char stamp[64] = "(no romfs:/build.txt)";
    if (FILE *bf = std::fopen("romfs:/build.txt", "rb"))
    {
        const size_t n = std::fread(stamp, 1, sizeof(stamp) - 1, bf);
        std::fclose(bf);
        stamp[n && stamp[n - 1] == '\n' ? n - 1 : n] = '\0';
    }
    BootLog("build %s", stamp);
    // Before the menu, which shows the console's address, and in every boot: the engine's UDP needs the sockets even
    // for the menu's own local server.
    SwitchNet_Init();

    // The start menu writes launch.cfg and gfx.cfg and hands back what it wrote; skip_menu boots on the files as they
    // are (hand-edited, or left by the last Start).
    char backend[16];
    char *const args = s_commandLine;
    if (FileExists(kSkipMenuPath))
    {
        BootLog("skip_menu present -> launch.cfg and gfx.cfg as they are");
        LoadBackendConfig(backend, sizeof(backend));
        LoadLaunchArgs();
    }
    else if (Launcher_Run(stamp, s_commandLine, sizeof(s_commandLine), backend, sizeof(backend)) == LAUNCHER_QUIT)
    {
        BootLog("start menu closed -> exit without the engine");
        if (s_psmUp)
            psmExit();
        if (R_SUCCEEDED(rrc))
            romfsExit();
        return 0;
    }
    ApplyBackend(backend);
    const LauncherSettings menuSettings = LoadMenuSettings();
    ApplyPadLayout(menuSettings);
    ApplyUpscale(menuSettings);
    BootLog("launch args = \"%s\"", args);
    Bo1_SetCommandLine(args);
    BootLog("module base %p (ELF address 0: crash report addresses minus this go to addr2line)", (void *)_start);
    std::atexit(StopEngineThreadsAtExit);
    BootLog("entering WinMain");
    const int rc = WinMain(GetModuleHandleA(nullptr), nullptr, args, 10 /* SW_SHOWDEFAULT */);
    BootLog("WinMain returned %d", rc);

    if (s_psmUp)
        psmExit();
    if (R_SUCCEEDED(rrc))
        romfsExit();
    return rc;
}
