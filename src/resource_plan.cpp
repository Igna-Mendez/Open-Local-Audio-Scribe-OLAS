#include "resource_plan.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace olas {

namespace {

// Mirrors the ARCH_* constants in moonshine_engine.h.
constexpr int ARCH_SMALL_STREAMING  = 4;
constexpr int ARCH_MEDIUM_STREAMING = 5;

// Total cores the process may use, by machine size. An affinity budget, not
// a thread count: ONNX Runtime sizes its own pool from the cores it can see.
int total_affinity_cores(int logical_cores) {
    if (logical_cores <= 2)  return 1;
    if (logical_cores <= 4)  return 2;
    if (logical_cores <= 8)  return 3;
    return 4;
}

// The fixed core budget for a model set, independent of machine size.
//
// These are product rules, not measurements: the numbers are chosen so the
// split is predictable and matches what the modes promise. Kept in one place
// so the rule and its documentation cannot drift.
//
//   1 Small            1        a lone light model stays light
//   2 Small            1 + 1    "Potato": lightest, one core each
//   1 Medium           3        a lone heavy model; 3 is ample
//   Medium + Small     3 + 1    medium gets the remainder, small one core
//   2 Medium           2 + 2    even split; the budget is 4
//
// Anything else falls back to one core each, which is what the old
// all-light rule did.
constexpr int HEAVY_CORES = 3;

std::vector<int> product_core_split(const std::vector<int> &archs) {
    std::vector<int> out(archs.size(), 1);
    const int n = (int)archs.size();

    // "Heavy" means more parameters than Small Streaming (123M), i.e. only
    // Medium Streaming (245M). The ARCH_* constants are enum ordinals, NOT a
    // size ranking: ARCH_BASE is 1 and ARCH_SMALL_STREAMING is 4, but Base is
    // 58M params against Small's 123M, so Base is the lighter model. Compare
    // against ARCH_MEDIUM_STREAMING directly rather than using the ordinal
    // ordering, which is how this gets written wrong.
    auto is_heavy = [](int a) { return a == ARCH_MEDIUM_STREAMING; };

    int heavy = 0;
    for (int a : archs) if (is_heavy(a)) ++heavy;

    if (n == 1) {
        out[0] = is_heavy(archs[0]) ? HEAVY_CORES : 1;
        return out;
    }
    if (n == 2) {
        if (heavy == 0) { out[0] = out[1] = 1; return out; }   // 1 + 1
        if (heavy == 2) { out[0] = out[1] = 2; return out; }   // 2 + 2
        // exactly one heavy: it gets HEAVY_CORES, the light one gets 1.
        out[0] = is_heavy(archs[0]) ? HEAVY_CORES : 1;
        out[1] = is_heavy(archs[1]) ? HEAVY_CORES : 1;
        return out;
    }
    // More than two models is not a supported configuration; one each is the
    // safest answer and keeps the totals bounded.
    return out;
}

// (The old arch-driven split_cores() was removed: the split is now the fixed
// product rule in product_core_split(), capped by the machine budget in
// plan_resources(). Keeping both would mean two sources of truth for how
// many cores each model gets.)

int logical_cpu_count() {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors > 0 ? (int)si.dwNumberOfProcessors : 1;
}

} // namespace

bool pin_current_thread(int first, int count) {
    if (count <= 0) return true;
    DWORD_PTR mask = 0;
    const int n = logical_cpu_count();
    for (int i = first; i < first + count && i < n; ++i)
        mask |= ((DWORD_PTR)1 << i);
    if (!mask) return false;
    return SetThreadAffinityMask(GetCurrentThread(), mask) != 0;
}

bool pin_thread(HANDLE thread, int first, int count) {
    if (count <= 0 || !thread) return true;
    DWORD_PTR mask = 0;
    const int n = logical_cpu_count();
    for (int i = first; i < first + count && i < n; ++i)
        mask |= ((DWORD_PTR)1 << i);
    if (!mask) return false;
    return SetThreadAffinityMask(thread, mask) != 0;
}

// Clear the affinity restriction on the calling thread only.
//
// This deliberately does NOT use SetProcessAffinityMask. That call rewrites
// the mask of every thread in the process, including the ONNX Runtime worker
// threads each transcriber just created, which collapses the per-model split
// back into one shared set and makes the two models contend. Linux has no
// equivalent problem because sched_setaffinity affects only the calling
// thread.
bool unpin_current_thread() {
    DWORD_PTR process_mask = 0, system_mask = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &process_mask,
                                &system_mask))
        return false;
    return SetThreadAffinityMask(GetCurrentThread(), process_mask) != 0;
}

ResourcePlan plan_resources(int models,
                            const std::vector<int> &archs,
                            int force_threads,
                            int force_cores) {
    ResourcePlan p;
    p.models = std::max(1, models);

    const int logical = logical_cpu_count();
    p.force_single_thread = (force_threads >= 1);

    // The split is a product rule, not a machine-size calculation. See
    // product_core_split() for the table. The machine-size budget only caps
    // it afterwards, so a 2-core laptop running Medium + Small asks for 3 + 1
    // and is then held to what the machine actually has.
    p.model_cores = product_core_split(archs);

    int want = 0;
    for (int c : p.model_cores) want += c;
    const int budget = total_affinity_cores(logical);
    if (want > budget) {
        // Not enough cores for the ideal split. Give one to each model first
        // (every model must be able to run), then hand the rest out in the
        // order the table lists them, so the heavier model keeps priority.
        for (size_t i = 0; i < p.model_cores.size(); ++i) p.model_cores[i] = 1;
        int left = budget - (int)p.model_cores.size();
        for (size_t i = 0; i < p.model_cores.size() && left > 0; ++i) {
            // hand out the remainder to the heaviest first
            if (archs[i] > ARCH_SMALL_STREAMING) { ++p.model_cores[i]; --left; }
        }
        for (size_t i = 0; i < p.model_cores.size() && left > 0; ++i) {
            ++p.model_cores[i]; --left;
        }
    }
    p.total_cores = 0;
    for (int c : p.model_cores) p.total_cores += c;

    if (force_cores == 0) {
        p.pin_affinity = false;
        p.total_cores = 0;
    } else if (force_cores > 0) {
        p.total_cores = std::min(force_cores, logical);
    }

    std::ostringstream os;
    os << logical << " logical cores; " << p.models << " model(s); "
       << (p.force_single_thread ? "single-threaded (OLAS_THREADS)"
                                 : "ORT-managed threads");
    if (p.pin_affinity && !p.model_cores.empty()) {
        os << "; cores";
        for (size_t i = 0; i < p.model_cores.size(); ++i)
            os << (i ? "+" : " ") << p.model_cores[i];
    } else if (p.pin_affinity) {
        os << "; affinity " << p.total_cores << " core(s)";
    } else {
        os << "; affinity disabled";
    }
    p.rationale = os.str();

    return p;
}

} // namespace olas
