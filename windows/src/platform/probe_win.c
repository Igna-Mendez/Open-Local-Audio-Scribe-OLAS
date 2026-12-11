/* probe_win.c — the Windows half of the hardware probe.
 *
 * probe.c is shared and gets everything it can from the OS in a portable way.
 * Two numbers it cannot get portably, and they are the two that decide the
 * whole thread budget:
 *
 *   physical cores — the plan clamps every thread count to this (plan.h: "12
 *                    threads was 2.7x WORSE than 8, because SMT siblings fight
 *                    for the same execution units"). GetLogicalProcessorInformationEx
 *                    with RelationProcessorCore answers it exactly, including
 *                    hybrid P/E-core parts where WT_GetActiveProcessorCount would
 *                    overcount.
 *   CPU name and RAM — from the registry and GlobalMemoryStatusEx, for
 *                    --diagnose. Cosmetic, but "why did it pick 4 threads on my
 *                    16-core box" is the single most common question a
 *                    thread-planning program gets, and the answer has to be
 *                    printable.
 *
 * Called by olas_probe() before it fills the rest, so anything it leaves at 0
 * is repaired there rather than dividing by zero downstream.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "probe.h"

/* Physical cores, and whether SMT is present.
 *
 * RelationProcessorCore returns one record per physical core. Each record has a
 * GroupMask whose population count is the number of logical processors in that
 * core, so cores with more than one thread are SMT siblings. Summing the masks
 * gives the logical total independently of the OS's own count, which is a useful
 * cross-check on GetActiveProcessorCount (it differs under CPU affinity masks
 * and in some container configurations).
 */
static void read_topology(olas_hw *hw) {
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &len);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || len == 0) return;

    SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *buf = malloc(len);
    if (!buf) return;
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, buf, &len)) {
        free(buf);
        return;
    }

    int cores = 0, logical = 0, smt = 0;
    for (DWORD off = 0; off < len; ) {
        const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e =
            (const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)((const char *)buf + off);
        if (e->Relationship == RelationProcessorCore) {
            ++cores;
            int threads_here = 0;
            for (WORD g = 0; g < e->Processor.GroupCount; ++g) {
                const KAFFINITY m = e->Processor.GroupMask[g].Mask;
                for (int b = 0; b < (int)(sizeof(KAFFINITY) * 8); ++b)
                    if (m & ((KAFFINITY)1 << b)) ++threads_here;
            }
            logical += threads_here;
            if (threads_here > 1) smt = 1;
        }
        off += e->Size;
    }
    free(buf);

    if (cores > 0)   hw->physical = cores;
    if (logical > 0) hw->logical  = logical;
    hw->has_smt = smt;

    /* FALLBACK. If GetLogicalProcessorInformationEx failed or returned nothing
     * we used to leave physical at 0, which mode_thread_target() turns into
     * phys = 1 - so EVERY mode reported "1 thread" and the engine ran on a
     * single core. That is the "why does it still say 1 thread" bug.
     *
     * GetSystemInfo is the oldest and most reliable CPU query on Windows; it
     * reports logical processors and cannot fail. Use it to fill in whatever
     * the topology walk left at zero. It has no notion of physical cores, so
     * logical/core-pairing is assumed only when topology gave us nothing at
     * all: better a sane guess than a hard-coded 1. */
    if (hw->logical <= 0 || hw->physical <= 0) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        const int l = (int)si.dwNumberOfProcessors;
        if (l > 0) {
            if (hw->logical  <= 0) hw->logical  = l;
            if (hw->physical <= 0) hw->physical = l > 2 ? l / 2 : l;
        }
    }
}

/* "AMD Ryzen 5 5600X 6-Core Processor" — the registry value Windows itself shows
 * in System Information. processorNameString is the marketing name, unlike the
 * CPUID brand string which is sometimes truncated or oddly cased. */
static void read_cpu_name(olas_hw *hw) {
    HKEY k;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                      0, KEY_READ, &k) != ERROR_SUCCESS)
        return;

    char val[256];
    DWORD sz = (DWORD)sizeof val, type = 0;
    if (RegQueryValueExA(k, "ProcessorNameString", NULL, &type,
                         (LPBYTE)val, &sz) == ERROR_SUCCESS && type == REG_SZ) {
        val[sizeof val - 1] = '\0';
        /* The registry pads the name with spaces on some builds. */
        char *p = val;
        while (*p == ' ') ++p;
        size_t n = strlen(p);
        while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\n' || p[n - 1] == '\r'))
            p[--n] = '\0';
        snprintf(hw->model, sizeof hw->model, "%s", p);
    }
    RegCloseKey(k);
}

static void read_memory(olas_hw *hw) {
    MEMORYSTATUSEX ms;
    memset(&ms, 0, sizeof ms);
    ms.dwLength = sizeof ms;
    if (!GlobalMemoryStatusEx(&ms)) return;
    hw->mem_total_mb = (uint64_t)(ms.ullTotalPhys / (1024ull * 1024ull));
    hw->mem_avail_mb = (uint64_t)(ms.ullAvailPhys / (1024ull * 1024ull));
}

/* How many logical processors this PROCESS is allowed to run on.
 *
 * This is the number the thread plan has to respect on Windows, not
 * GetSystemInfo's dwNumberOfProcessors: a process started with a restricted
 * affinity mask (an "efficiency" task-manager setting, or a launcher that pins
 * it) would otherwise be handed more threads than it has CPUs, and every one of
 * them lands on the same few cores. Olas-Win learnt this the hard way — see the
 * note in its capture loop about lifting an inherited restriction.
 */
int olas_win_affinity_cpus(void) {
    DWORD_PTR proc = 0, sys = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys)) return 0;
    int n = 0;
    for (int b = 0; b < (int)(sizeof(DWORD_PTR) * 8); ++b)
        if (proc & ((DWORD_PTR)1 << b)) ++n;
    return n;
}

/* Entry point called by the shared olas_probe(). Must be declared in probe.h. */
void olas_probe_platform(olas_hw *hw) {
    if (!hw) return;
    read_topology(hw);
    read_cpu_name(hw);
    read_memory(hw);

    /* Clamp to what this process may actually run on, and say so in the model
     * string when it is narrower than the machine: a transcript that runs at
     * half speed because the plan used cores it did not have is otherwise
     * impossible to diagnose. */
    const int allowed = olas_win_affinity_cpus();
    if (allowed > 0 && allowed < hw->logical) {
        char extra[48];
        snprintf(extra, sizeof extra, " [%d of %d cpus allowed]", allowed, hw->logical);
        const size_t used = strlen(hw->model);
        if (used + strlen(extra) + 1 < sizeof hw->model)
            strncat(hw->model, extra, sizeof hw->model - used - 1);
        hw->logical = allowed;
        if (hw->physical > allowed) hw->physical = allowed;
    }
}
