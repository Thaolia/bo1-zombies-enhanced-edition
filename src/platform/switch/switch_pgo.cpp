// Profile collection of the PGO training NRO (CMake BO1_SWITCH_PGO=generate; docs/PORTING.md, "Switch PGO").
// libgcov's own way, a .gcda file per object written at exit at the build machine's paths, does not fit the console:
// those paths do not exist there, and a session often ends from the HOME menu without an exit. So the build puts each
// object's counters in a section (-fprofile-info-section=gcov_info) and this file streams them all into one file,
// sdmc:/switch/bo1zm/pgo/bo1_pgo_<N>.stream (N: the first number free), every 2 minutes, when the game loses the focus
// and at exit. Each dump holds the whole session so far (counters only grow) and replaces the previous one through a
// .tmp file. On the PC, tools/switch_pgo_merge.py turns the streams into .gcda files (gcov-tool merge-stream) for a
// BO1_SWITCH_PGO=use build. The method is blur-nx's and sa2-nx's (their banjo_pgo.cpp / sa2_pgo.cpp).
#include <switch.h>

#include "switch_pgo.h"

#if defined(BO1_SWITCH_PGO_GENERATE)

extern "C" {
#include <gcov.h> // GCC's; no C++ guard of its own
}

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

extern "C" void Switch_BootLogWrite(const char *text);

// One pointer per instrumented object, in the section the linker brackets with these two symbols.
extern "C" const struct gcov_info *const __start_gcov_info[];
extern "C" const struct gcov_info *const __stop_gcov_info[];

namespace
{
const char *const kPgoDir = "sdmc:/switch/bo1zm/pgo";
const u64 kPeriodNs = 120ull * 1000000000ull;

char s_path[128];
Mutex s_dumpLock; // one dump at a time: the thread, the focus loss, the exit
Thread s_thread;
bool s_threadRunning;
std::atomic<bool> s_stop{false}, s_dumpRequested{false};
AppletHookCookie s_hook;
bool s_hooked;

struct Stream
{
    FILE *file;
    bool ok;
    unsigned long bytes;
};

void StreamWrite(const void *data, unsigned length, void *arg)
{
    Stream *s = static_cast<Stream *>(arg);
    if (s->ok && length && std::fwrite(data, 1, length, s->file) != length)
        s->ok = false;
    s->bytes += length;
}

void StreamFilename(const char *name, void *arg)
{
    __gcov_filename_to_gcfn(name, StreamWrite, arg);
}

// Only value profiles allocate (the build has none, -fno-profile-values); libgcov keeps what it gets, so never freed.
void *StreamAllocate(unsigned length, void *)
{
    return std::calloc(length ? length : 1, 1);
}

void Log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void Log(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    Switch_BootLogWrite(line);
}

void DumpLocked(const char *why)
{
    if (!s_path[0])
        return;
    const u64 start = armGetSystemTick();
    char temporary[sizeof(s_path) + 4];
    std::snprintf(temporary, sizeof(temporary), "%s.tmp", s_path);
    Stream stream = {std::fopen(temporary, "wb"), true, 0};
    if (!stream.file)
    {
        Log("pgo: dump (%s) failed: cannot open %s\n", why, temporary);
        return;
    }
    static char buffer[1 << 20]; // one SD write per MB, not one per record
    std::setvbuf(stream.file, buffer, _IOFBF, sizeof(buffer));
    const gcov_info *const *info = __start_gcov_info;
    const gcov_info *const *const end = __stop_gcov_info;
    __asm__("" : "+r"(info)); // GCC's manual: the compiler must not reason about the linker's two symbols
    unsigned objects = 0;
    for (; info != end && stream.ok; ++info)
        if (*info)
        {
            __gcov_info_to_gcda(*info, StreamFilename, StreamWrite, StreamAllocate, &stream);
            ++objects;
        }
    const bool closed = std::fclose(stream.file) == 0;
    if (!stream.ok || !closed)
    {
        Log("pgo: dump (%s) failed while writing %s: the previous dump stays\n", why, temporary);
        return;
    }
    std::remove(s_path); // the SD's FAT does not replace on rename
    if (std::rename(temporary, s_path) != 0)
    {
        Log("pgo: dump (%s) written but not renamed: %s\n", why, temporary);
        return;
    }
    Log("pgo: dump (%s): %u objects, %lu KB, %llu ms -> %s\n", why, objects, stream.bytes / 1024,
        (unsigned long long)(armTicksToNs(armGetSystemTick() - start) / 1000000), s_path);
}

void Dump(const char *why)
{
    mutexLock(&s_dumpLock);
    DumpLocked(why);
    mutexUnlock(&s_dumpLock);
}

// The applet hooks run on the thread that services appletMainLoop (the game's): it only asks, the thread dumps.
void OnApplet(AppletHookType hook, void *)
{
    if (hook == AppletHookType_OnFocusState && appletGetFocusState() != AppletFocusState_InFocus)
        s_dumpRequested.store(true);
}

void PgoThreadMain(void *)
{
    u64 last = armGetSystemTick();
    while (!s_stop.load())
    {
        svcSleepThread(100000000ll); // 100 ms
        if (s_dumpRequested.exchange(false))
        {
            Dump("focus lost");
            last = armGetSystemTick();
        }
        else if (armTicksToNs(armGetSystemTick() - last) >= kPeriodNs)
        {
            Dump("periodic");
            last = armGetSystemTick();
        }
    }
}
} // namespace

extern "C" void Switch_PgoStart(void)
{
    mutexInit(&s_dumpLock);
    mkdir(kPgoDir, 0777);
    for (int n = 1; n < 10000 && !s_path[0]; ++n)
    {
        char candidate[sizeof(s_path)], temporary[sizeof(s_path) + 4];
        std::snprintf(candidate, sizeof(candidate), "%s/bo1_pgo_%d.stream", kPgoDir, n);
        std::snprintf(temporary, sizeof(temporary), "%s.tmp", candidate);
        struct stat st;
        if (stat(candidate, &st) != 0 && stat(temporary, &st) != 0)
            std::snprintf(s_path, sizeof(s_path), "%s", candidate);
    }
    if (!s_path[0])
    {
        Log("pgo: no free stream name in %s: no profile this session\n", kPgoDir);
        return;
    }
    appletHook(&s_hook, OnApplet, nullptr);
    s_hooked = true;
    const Result rc = threadCreate(&s_thread, PgoThreadMain, nullptr, nullptr, 0x8000, 0x2C, 1);
    s_threadRunning = R_SUCCEEDED(rc) && R_SUCCEEDED(threadStart(&s_thread));
    if (!s_threadRunning && R_SUCCEEDED(rc))
        threadClose(&s_thread);
    Log("pgo: training build, %d objects, counts to %s (every 2 min, at focus loss and at exit)%s\n",
        int(__stop_gcov_info - __start_gcov_info), s_path, s_threadRunning ? "" : "; no dump thread: exit only");
}

extern "C" void Switch_PgoDump(void)
{
    Dump("asked");
}

extern "C" void Switch_PgoStop(void)
{
    if (s_threadRunning)
    {
        s_stop.store(true);
        threadWaitForExit(&s_thread);
        threadClose(&s_thread);
        s_threadRunning = false;
    }
    if (s_hooked)
    {
        appletUnhook(&s_hook);
        s_hooked = false;
    }
    Dump("exit");
}

#else // every build but the training one

extern "C" void Switch_PgoStart(void)
{
}

extern "C" void Switch_PgoDump(void)
{
}

extern "C" void Switch_PgoStop(void)
{
}

#endif
