/* Feature-test macros.
 *
 * Linux needs _POSIX_C_SOURCE for sysconf(). On macOS the same define is
 * actively harmful: it puts <sys/types.h> into strict POSIX mode, which HIDES
 * the BSD typedefs u_int / u_char / u_short. <sys/sysctl.h> drags in
 * sys/ucred.h and sys/proc.h, which use exactly those types, so the SDK's own
 * headers fail with "unknown type name 'u_int'".
 *
 * macOS therefore gets _DARWIN_C_SOURCE, which exposes the BSD namespace
 * sysctl() lives in. These must precede EVERY system header. */
#ifdef __APPLE__
#  define _DARWIN_C_SOURCE 1
#else
#  define _POSIX_C_SOURCE 200809L
#  define _DEFAULT_SOURCE
#endif

#include "probe.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#  include <unistd.h>
#endif

#ifdef __APPLE__
#  include <sys/types.h>
#  include <sys/sysctl.h>
#endif

#include "ggml-backend.h"

/* ---------------------------------------------------------------- CPU ---- */

static void read_cpuinfo(olas_hw *hw) {
    hw->logical = 0;
    hw->physical = 0;
    hw->has_smt = 0;

#ifdef _WIN32
    /* The Windows port fills topology in platform/probe_win.c via
     * GetLogicalProcessorInformationEx before calling the shared probe. Guard
     * against zeros here, because every downstream calculation subtracts or
     * divides by these. */
    if (hw->logical <= 0) hw->logical = 1;
    if (hw->physical <= 0) hw->physical = hw->logical;
    hw->has_smt = hw->logical > hw->physical;
#else
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (!f) {
        const long n = sysconf(_SC_NPROCESSORS_ONLN);
        hw->logical = n > 0 ? (int)n : 1;
        hw->physical = hw->logical;
        return;
    }

    char line[4096];
    int n_logical = 0;
    int phys_id = -1, core_id = -1;

    /* Bitmask of seen cores: bit (phys_id * 32 + core_id). A single uint64
     * covers one socket of up to 32 cores, which is every consumer part. SMT
     * siblings share a (physical id, core id) pair, so this counts REAL cores
     * and is what distinguishes 6C/12T from 12C — the number the whole thread
     * budget is derived from. */
    uint64_t core_bits = 0;
    int overflow_cores = 0;

    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "processor", 9)) {
            ++n_logical;
            phys_id = core_id = -1;
        } else if (!strncmp(line, "model name", 10)) {
            if (!hw->model[0]) {
                const char *c = strchr(line, ':');
                if (c) {
                    char *v = olas_trim((char *)c + 1);
                    olas_strlcpy(hw->model, v, sizeof hw->model);
                }
            }
        } else if (!strncmp(line, "physical id", 11)) {
            const char *c = strchr(line, ':');
            phys_id = c ? atoi(c + 1) : 0;
        } else if (!strncmp(line, "core id", 7)) {
            const char *c = strchr(line, ':');
            core_id = c ? atoi(c + 1) : 0;
        } else if (!strncmp(line, "flags", 5)) {
            /* Only look for the leading-space form so "avx2" cannot match a
             * longer flag that merely contains it. */
            if (strstr(line, " avx512f")) hw->has_avx512 = 1;
            if (strstr(line, " avx2"))    hw->has_avx2 = 1;
        } else if (line[0] == '\n' && phys_id >= 0 && core_id >= 0) {
            const int bit = phys_id * 32 + core_id;
            if (bit >= 0 && bit < 64) {
                core_bits |= (uint64_t)1 << bit;
            } else {
                ++overflow_cores;
            }
        }
    }
    fclose(f);

    hw->logical = n_logical > 0 ? n_logical : 1;

    int cores = 0;
    for (int i = 0; i < 64; ++i) if (core_bits & ((uint64_t)1 << i)) ++cores;
    cores += overflow_cores;
    if (cores > 0 && cores <= hw->logical) hw->physical = cores;
    if (hw->physical <= 0) hw->physical = hw->logical;
    hw->has_smt = hw->logical > hw->physical;
#endif
}

/* Only Linux parses /proc/meminfo, so this helper exists only there. Defining
 * it unconditionally would be an unused-function warning under -Wall on the
 * other two platforms. */
#if !defined(_WIN32) && !defined(__APPLE__)
static uint64_t parse_mb_after(const char *line, const char *key) {
    const char *p = strstr(line, key);
    if (!p) return 0;
    p += strlen(key);
    while (*p == ' ') ++p;
    return (uint64_t)strtoull(p, NULL, 10) / 1024;
}
#endif

static void read_meminfo(olas_hw *hw) {
#if defined(_WIN32)
    /* Filled in by platform/probe_win.c (GlobalMemoryStatusEx) before the
     * shared probe runs. Nothing to do here. */
    (void)hw;

#elif defined(__APPLE__)
    /* No /proc on macOS, and no cheap single "available" figure either:
     * free memory is expressed as a page count via vm_stat rather than one
     * number. Total memory is what the plan needs for the model-residency
     * check, so that is what gets reported. */
    {
        uint64_t bytes = 0;
        size_t len = sizeof bytes;
        int mib[2] = { CTL_HW, HW_MEMSIZE };
        if (sysctl(mib, 2, &bytes, &len, NULL, 0) == 0 && bytes > 0) {
            const uint64_t mb = bytes / (1024u * 1024u);
            hw->mem_total_mb = mb;
            hw->mem_avail_mb = mb;
        }
    }

#else
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "MemTotal:", 9))
            hw->mem_total_mb = parse_mb_after(line, "MemTotal:");
        else if (!strncmp(line, "MemAvailable:", 13))
            hw->mem_avail_mb = parse_mb_after(line, "MemAvailable:");
    }
    fclose(f);
#endif
}

/* ---------------------------------------------------------------- GPU ---- */

/* The ONLY source of GPU truth.
 *
 * ggml's backend registry is a lazy static populated on first access, so this
 * is valid before any model is loaded — which is what lets us decide the plan
 * before paying to load a 600 MB checkpoint. This is the mechanism OLAS 1.1
 * could not use, because libmoonshine.so hid the registry behind its own API
 * and silently ignored provider names. */
static void probe_ggml_devices(olas_hw *hw) {
    hw->n_dev = 0;

    const size_t n = ggml_backend_dev_count();
    for (size_t i = 0; i < n && hw->n_dev < OLAS_MAX_DEV; ++i) {
        ggml_backend_dev_t d = ggml_backend_dev_get(i);
        if (!d) continue;
        const enum ggml_backend_dev_type t = ggml_backend_dev_type(d);

        olas_dev_info *di = &hw->dev[hw->n_dev];
        memset(di, 0, sizeof *di);
        olas_strlcpy(di->name, ggml_backend_dev_name(d), sizeof di->name);
        olas_strlcpy(di->desc, ggml_backend_dev_description(d), sizeof di->desc);

        if (t == GGML_BACKEND_DEVICE_TYPE_GPU)        di->is_gpu = 1;
        else if (t == GGML_BACKEND_DEVICE_TYPE_IGPU)  di->is_gpu = 2;
        else                                          di->is_gpu = 0;

        size_t free_b = 0, total_b = 0;
        ggml_backend_dev_memory(d, &free_b, &total_b);
        di->free_bytes = (uint64_t)free_b;
        di->total_bytes = (uint64_t)total_b;

        ++hw->n_dev;
    }
}

void olas_probe(olas_hw *hw) {
    if (!hw) return;
    memset(hw, 0, sizeof *hw);
    read_cpuinfo(hw);
    read_meminfo(hw);
    probe_ggml_devices(hw);
}

void olas_probe_summary(const olas_hw *hw, char *out, size_t out_sz) {
    if (!hw || !out || out_sz == 0) return;
    snprintf(out, out_sz, "%dC/%dT%s  %s  %llu MiB free",
             hw->physical, hw->logical,
             hw->has_avx512 ? " avx512" : (hw->has_avx2 ? " avx2" : ""),
             hw->model[0] ? hw->model : "cpu",
             (unsigned long long)hw->mem_avail_mb);
}

void olas_probe_print(const olas_hw *hw, FILE *out) {
    if (!hw || !out) return;
    fprintf(out, "hardware probe\n");
    fprintf(out, "  cpu            : %s\n", hw->model[0] ? hw->model : "(unknown)");
    fprintf(out, "  physical cores : %d\n", hw->physical);
    fprintf(out, "  logical cpus   : %d%s\n", hw->logical,
            hw->has_smt ? " (SMT)" : "");
    fprintf(out, "  isa            : avx2=%d avx512=%d\n", hw->has_avx2, hw->has_avx512);
    fprintf(out, "  memory         : %llu MiB total, %llu MiB available\n",
            (unsigned long long)hw->mem_total_mb,
            (unsigned long long)hw->mem_avail_mb);
    fprintf(out, "  ggml devices   : %d\n", hw->n_dev);
    for (int i = 0; i < hw->n_dev; ++i) {
        const olas_dev_info *d = &hw->dev[i];
        const char *kind = d->is_gpu == 1 ? "GPU" : (d->is_gpu == 2 ? "IGPU" : "other");
        if (d->total_bytes)
            fprintf(out, "    [%d] %-12s %-5s %7.1f GiB free / %7.1f GiB total  %s\n",
                    i, d->name, kind, (double)d->free_bytes / 1073741824.0,
                    (double)d->total_bytes / 1073741824.0, d->desc);
        else
            fprintf(out, "    [%d] %-12s %-5s (memory unknown)  %s\n",
                    i, d->name, kind, d->desc);
    }
    if (hw->n_dev <= 1)
        fprintf(out, "  accelerators   : none registered (CPU only, as designed)\n");
    else
        fprintf(out, "  accelerators   : %d registered, unused by design (CPU only)\n",
                hw->n_dev - 1);
}
