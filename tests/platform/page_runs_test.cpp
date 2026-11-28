// PageRuns (src/platform/posix/page_runs.h) against the page bitmap VirtualQuery scanned before: random commits and
// decommits, then every page's state and run length compared. ./page_runs_test in the build folder; exit code 0 on
// success.
#include "platform/posix/page_runs.h"

#include <cstdio>
#include <random>
#include <vector>

namespace
{
int Check(const PageRuns &runs, const std::vector<bool> &bits, int step)
{
    for (size_t i = 0; i < bits.size(); ++i)
    {
        size_t end = i;
        while (end < bits.size() && bits[end] == bits[i])
            ++end;
        size_t got = 0;
        const bool committed = runs.Query(i, &got);
        if (committed != bits[i] || got != end - i)
        {
            std::printf("step %d page %zu: got %d run %zu, expected %d run %zu\n", step, i, int(committed), got,
                        int(bits[i]), end - i);
            return 1;
        }
    }
    return 0;
}
} // namespace

int main()
{
    std::mt19937 rng(1234);
    int failures = 0, cases = 0;
    for (size_t pages : {1u, 2u, 7u, 64u, 300u})
        for (int start = 0; start < 2; ++start)
        {
            PageRuns runs(pages, start != 0);
            std::vector<bool> bits(pages, start != 0);
            failures += Check(runs, bits, -1);
            for (int step = 0; step < 400 && !failures; ++step)
            {
                const size_t a = rng() % (pages + 2), b = rng() % (pages + 2);
                const size_t first = a < b ? a : b, last = a < b ? b : a;
                const bool on = (rng() & 1) != 0;
                runs.Set(first, last, on);
                for (size_t p = first; p < last && p < pages; ++p)
                    bits[p] = on;
                failures += Check(runs, bits, step);
                ++cases;
            }
        }
    std::printf("page_runs_test: %d random commits/decommits, %s\n", cases, failures ? "FAILED" : "all pages match");
    return failures ? 1 : 0;
}
