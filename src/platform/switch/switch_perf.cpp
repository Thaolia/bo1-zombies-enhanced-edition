// Per-thread CPU use and the CPU/GPU/memory clocks on the console: a "perf:" line in the boot log every 5 s
// (switch_perf.h).
#include <switch.h>

#include "switch_perf.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <new>

extern "C" void Switch_BootLogWrite(const char *text);
extern "C" void Switch_BootLogTakeStats(unsigned *worstCallUs, unsigned *worstSyncUs); // switch_main.cpp
extern const char *s_threadNames[15]; // qcommon/threads.cpp, indexed by the thread context

namespace
{
// svcGetInfo's thread tick count: type 25 since 13.0.0, 0xF0000002 before; the handle it wants is tried once
struct TickQuery
{
    u32 type;
    Handle handle;
};
const TickQuery kTickQueries[] = {
    {InfoType_ThreadTickCount, CUR_THREAD_HANDLE},
    {InfoType_ThreadTickCount, INVALID_HANDLE},
    {InfoType_ThreadTickCountDeprecated, CUR_THREAD_HANDLE},
    {InfoType_ThreadTickCountDeprecated, INVALID_HANDLE},
};
const int kTickQueryCount = sizeof(kTickQueries) / sizeof(kTickQueries[0]);
std::atomic<int> s_tickQuery{-1}; // index into kTickQueries, kTickQueryCount when none works
Result s_tickFailure = 0;

const double kWindowSeconds = 5.0;

// The CPU, GPU and memory (EMC) clocks, read at each perf line: they change with the dock, the system's performance
// mode and overclocking tools, and a frame rate means little without them. clkrst since 8.0.0, pcv before.
const PcvModuleId kClockIds[3] = {PcvModuleId_CpuBus, PcvModuleId_GPU, PcvModuleId_EMC};
const PcvModule kClockModules[3] = {PcvModule_CpuBus, PcvModule_GPU, PcvModule_EMC};
ClkrstSession s_clockSessions[3];
bool s_clocksTried = false;
bool s_clocksOpen = false;
bool s_clocksClkrst = false;

void ClocksExit()
{
    if (!s_clocksOpen)
        return;
    s_clocksOpen = false;
    if (s_clocksClkrst)
    {
        for (ClkrstSession &session : s_clockSessions)
            clkrstCloseSession(&session);
        clkrstExit();
    }
    else
        pcvExit();
}

void ClocksOpen()
{
    s_clocksTried = true;
    s_clocksClkrst = hosversionAtLeast(8, 0, 0);
    Result rc = s_clocksClkrst ? clkrstInitialize() : pcvInitialize();
    int opened = 0;
    if (R_SUCCEEDED(rc) && s_clocksClkrst)
    {
        for (; opened < 3; ++opened)
        {
            rc = clkrstOpenSession(&s_clockSessions[opened], kClockIds[opened], 3);
            if (R_FAILED(rc))
                break;
        }
        if (R_FAILED(rc))
        {
            while (opened > 0)
                clkrstCloseSession(&s_clockSessions[--opened]);
            clkrstExit();
        }
    }
    char note[128];
    if (R_FAILED(rc))
    {
        snprintf(note, sizeof(note), "perf: no clock rates (%s: 0x%X)\n", s_clocksClkrst ? "clkrst" : "pcv",
                 (unsigned)rc);
        Switch_BootLogWrite(note);
        return;
    }
    s_clocksOpen = true;
    std::atexit(ClocksExit);
    snprintf(note, sizeof(note), "perf: clock rates from %s\n", s_clocksClkrst ? "clkrst" : "pcv");
    Switch_BootLogWrite(note);
}

// " cpu 1020 gpu 384 emc 1600 MHz, handheld" (a rate that cannot be read shows as ?)
int ClocksFormat(char *out, int size)
{
    if (!s_clocksTried)
        ClocksOpen();
    int used = 0;
    if (s_clocksOpen)
    {
        static const char *const names[3] = {"cpu", "gpu", "emc"};
        for (int i = 0; i < 3; ++i)
        {
            u32 hz = 0;
            const Result rc = s_clocksClkrst ? clkrstGetClockRate(&s_clockSessions[i], &hz)
                                             : pcvGetClockRate(kClockModules[i], &hz);
            if (R_SUCCEEDED(rc))
                used += snprintf(out + used, size - used, " %s %u", names[i], (unsigned)(hz / 1000000));
            else
                used += snprintf(out + used, size - used, " %s ?", names[i]);
        }
        used += snprintf(out + used, size - used, " MHz,");
    }
    const AppletOperationMode mode = appletGetOperationMode();
    used += snprintf(out + used, size - used, " %s", mode == AppletOperationMode_Console ? "docked" : "handheld");
    return used;
}
} // namespace

// Every C++ allocation, counted for the perf line: whether a small-block allocator in front of newlib's malloc (one
// lock for the whole process, switch-homebrew.md) could pay off is a question of how many the game makes a frame. The
// other forms (nothrow, arrays) end here in libstdc++; delete stays libstdc++'s, which frees what malloc gave.
// For one 5 s window, once the game has run for kCallerSampleAfter, each allocation also counts its caller and the
// caller's caller (the frame-record chain, as diagAbortWithResult walks it), and the perf line names the busiest ones
// as ELF offsets (addr2line on the .elf), so the code that allocates every frame can be found from one run.
extern "C" char _start[];

namespace
{
std::atomic<unsigned long long> s_news{0}, s_smallNews{0};
std::atomic<bool> s_callerSampling{false};
const double kCallerSampleAfter = 90.0;
const int kCallerSlots = 1024;
struct CallerSlot
{
    std::atomic<uintptr_t> key; // the caller's return address; 0 free
    std::atomic<uintptr_t> outer;
    std::atomic<unsigned> count;
};
CallerSlot s_callers[kCallerSlots];

void CountCaller(uintptr_t caller, uintptr_t outer)
{
    const uintptr_t key = caller ^ (outer << 1);
    for (unsigned i = unsigned((key >> 2) * 2654435761u) % kCallerSlots, n = 0; n < kCallerSlots;
         ++n, i = (i + 1) % kCallerSlots)
    {
        uintptr_t seen = s_callers[i].key.load(std::memory_order_relaxed);
        if (seen == 0 && s_callers[i].key.compare_exchange_strong(seen, key, std::memory_order_relaxed))
        {
            s_callers[i].outer.store(outer, std::memory_order_relaxed);
            seen = key;
        }
        if (seen == key)
        {
            s_callers[i].count.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}
} // namespace

void *operator new(std::size_t size)
{
    s_news.fetch_add(1, std::memory_order_relaxed);
    if (size <= 512)
        s_smallNews.fetch_add(1, std::memory_order_relaxed);
    if (s_callerSampling.load(std::memory_order_relaxed))
    {
        const uintptr_t *fp = static_cast<const uintptr_t *>(__builtin_frame_address(0));
        const uintptr_t caller = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
        const uintptr_t *up = fp ? reinterpret_cast<const uintptr_t *>(fp[0]) : nullptr;
        const uintptr_t outer = up && !(reinterpret_cast<uintptr_t>(up) & 15) && up > fp ? up[1] : 0;
        CountCaller(caller, outer);
    }
    if (void *p = std::malloc(size ? size : 1))
        return p;
    throw std::bad_alloc();
}

extern "C" unsigned long long Switch_ThreadTicks(void)
{
    u64 ticks = 0;
    const int known = s_tickQuery.load();
    if (known >= 0)
    {
        if (known < kTickQueryCount)
            svcGetInfo(&ticks, kTickQueries[known].type, kTickQueries[known].handle, UINT64_MAX);
        return ticks;
    }
    for (int i = 0; i < kTickQueryCount; ++i)
    {
        const Result rc = svcGetInfo(&ticks, kTickQueries[i].type, kTickQueries[i].handle, UINT64_MAX);
        if (R_SUCCEEDED(rc))
        {
            s_tickQuery.store(i);
            return ticks;
        }
        s_tickFailure = rc;
    }
    s_tickQuery.store(kTickQueryCount);
    return 0;
}

extern "C" int Switch_CurrentCore(void)
{
    return (int)svcGetCurrentProcessorNumber();
}

extern "C" void Switch_PerfFrame(void)
{
    static u64 windowStart = 0;
    static unsigned frames = 0;
    static std::map<unsigned, unsigned long long> previous;
    static bool reported = false;

    Bo1_SampleCurrentThread();
    const u64 now = armGetSystemTick();
    Bo1ThreadPerf threads[32];
    if (!windowStart)
    {
        windowStart = now;
        const int count = Bo1_ThreadPerfSnapshot(threads, 32);
        for (int i = 0; i < count; ++i)
            previous[threads[i].id] = threads[i].ticks;
        return;
    }
    ++frames;
    const double freq = (double)armGetSystemTickFreq();
    const double seconds = (double)(now - windowStart) / freq;
    if (seconds < kWindowSeconds)
        return;

    if (!reported)
    {
        reported = true;
        char note[160];
        const int query = s_tickQuery.load();
        if (query >= 0 && query < kTickQueryCount)
            snprintf(note, sizeof(note), "perf: thread CPU ticks from svcGetInfo(0x%X, handle 0x%X)\n",
                     (unsigned)kTickQueries[query].type, (unsigned)kTickQueries[query].handle);
        else
            snprintf(note, sizeof(note), "perf: no thread CPU ticks (svcGetInfo 0x%X): the CPU %% below read 0\n",
                     (unsigned)s_tickFailure);
        Switch_BootLogWrite(note);
    }

    // one line: the window's frame rate, then each thread: name, CPU % of one core over the window, last core seen
    char line[1024];
    int used = snprintf(line, sizeof(line), "perf: %.1f s, %.1f fps,", seconds, frames / seconds);
    used += ClocksFormat(line + used, (int)sizeof(line) - used);
    // the worst wait a log line cost its caller, and the worst SD commit of the log thread, over the window
    unsigned logCallUs, logSyncUs;
    Switch_BootLogTakeStats(&logCallUs, &logSyncUs);
    used += snprintf(line + used, sizeof(line) - used, " log %.2f/%.1f ms,", logCallUs / 1000.0, logSyncUs / 1000.0);
    // C++ allocations a frame over the window, and those of 512 bytes or less
    used += snprintf(line + used, sizeof(line) - used, " new %.0f/%.0f a frame |", s_news.exchange(0) / double(frames),
                     s_smallNews.exchange(0) / double(frames));
    const int count = Bo1_ThreadPerfSnapshot(threads, 32);
    std::map<unsigned, unsigned long long> current;
    for (int i = 0; i < count && used < (int)sizeof(line) - 48; ++i)
    {
        const Bo1ThreadPerf &t = threads[i];
        current[t.id] = t.ticks;
        auto it = previous.find(t.id);
        const unsigned long long before = it != previous.end() ? it->second : t.ticks;
        const double percent = t.ticks >= before ? 100.0 * (double)(t.ticks - before) / (seconds * freq) : 0.0;
        char name[24];
        if (t.self)
            snprintf(name, sizeof(name), "Main");
        else if (t.created && t.param < 15)
            snprintf(name, sizeof(name), "%s", s_threadNames[t.param]);
        else
            snprintf(name, sizeof(name), "other%u", t.id & 0xFFFF);
        used += snprintf(line + used, sizeof(line) - used, " %s %.0f%% c%d", name, percent, t.core);
    }
    snprintf(line + used, sizeof(line) - used, "\n");
    Switch_BootLogWrite(line);

    static double elapsed = 0.0;
    static int callerState = 0; // 0 waiting, 1 sampling this window, 2 reported
    elapsed += seconds;
    if (callerState == 1)
    {
        s_callerSampling.store(false);
        callerState = 2;
        const uintptr_t base = reinterpret_cast<uintptr_t>(_start);
        int order[kCallerSlots], slots = 0;
        for (int i = 0; i < kCallerSlots; ++i)
            if (s_callers[i].count.load())
                order[slots++] = i;
        std::sort(order, order + slots,
                  [](int a, int b) { return s_callers[a].count.load() > s_callers[b].count.load(); });
        char report[1024];
        int n = snprintf(report, sizeof(report), "perf: allocations over %.1f s by caller (ELF offsets, caller < its caller):",
                         seconds);
        for (int k = 0; k < slots && k < 12 && n < (int)sizeof(report) - 48; ++k)
        {
            const CallerSlot &c = s_callers[order[k]];
            const uintptr_t key = c.key.load(), outer = c.outer.load();
            const uintptr_t caller = key ^ (outer << 1);
            n += snprintf(report + n, sizeof(report) - n, " %u 0x%lx<0x%lx", c.count.load(),
                          (unsigned long)(caller - base), (unsigned long)(outer ? outer - base : 0));
        }
        snprintf(report + n, sizeof(report) - n, "\n");
        Switch_BootLogWrite(report);
    }
    else if (callerState == 0 && elapsed >= kCallerSampleAfter)
    {
        s_callerSampling.store(true);
        callerState = 1;
    }

    previous.swap(current);
    windowStart = now;
    frames = 0;
}
