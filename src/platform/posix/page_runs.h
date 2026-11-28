#pragma once
// The committed pages of one VirtualAlloc reservation (win32_system.cpp) as disjoint, coalesced runs of page indices.
// VirtualQuery reports the run of pages that share the queried page's state; a page bitmap scanned to the run's end
// made each query O(pages), and Z_VirtualCommit / Z_VirtualDecommit (com_memory.cpp) query every 4 KB page of the
// range they touch, so each of those calls was quadratic: on the console's PGO profile (2026-11-28) the scan was the
// most executed code of the whole game, about seven times the sound mixer. Here a query is a map lookup.

#include <cstddef>
#include <iterator>
#include <map>

class PageRuns
{
  public:
    PageRuns(size_t pages, bool committed) : m_pages(pages)
    {
        if (committed && pages)
            m_runs[0] = pages;
    }

    size_t Pages() const
    {
        return m_pages;
    }

    // Commits (or decommits) the pages [first, last), clamped to the reservation.
    void Set(size_t first, size_t last, bool committed)
    {
        if (last > m_pages)
            last = m_pages;
        if (first >= last)
            return;
        // Every run that overlaps [first, last), or touches it when committing (to merge), starts before last (or
        // at it) and ends after first (or at it).
        auto it = m_runs.upper_bound(first);
        if (it != m_runs.begin())
        {
            auto prev = std::prev(it);
            if (prev->second > first || (committed && prev->second == first))
                it = prev;
        }
        size_t newFirst = first, newLast = last;
        while (it != m_runs.end() && (it->first < last || (committed && it->first == last)))
        {
            const size_t runFirst = it->first, runLast = it->second;
            it = m_runs.erase(it);
            if (committed)
            {
                if (runFirst < newFirst)
                    newFirst = runFirst;
                if (runLast > newLast)
                    newLast = runLast;
            }
            else
            {
                if (runFirst < first)
                    m_runs[runFirst] = first;
                if (runLast > last)
                    m_runs[last] = runLast;
            }
        }
        if (committed)
            m_runs[newFirst] = newLast;
    }

    // The state of page `index` and the number of pages from it to the end of its run.
    bool Query(size_t index, size_t *runPages) const
    {
        auto next = m_runs.upper_bound(index);
        if (next != m_runs.begin())
        {
            auto prev = std::prev(next);
            if (prev->second > index)
            {
                *runPages = prev->second - index;
                return true;
            }
        }
        *runPages = (next == m_runs.end() ? m_pages : next->first) - index;
        return false;
    }

  private:
    size_t m_pages;
    std::map<size_t, size_t> m_runs; // first page -> one past the last page
};
