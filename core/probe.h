/* probe.h — what hardware is actually here, asked of the runtime.
 *
 * Design rule R3 from the assessment: GPU capability comes from the ggml
 * device registry, never from a card name table or a --gpu flag. If no GPU
 * backend is registered, the plan is CPU-only and the program behaves exactly
 * like a CPU-only Olas should.
 *
 * CPU topology comes from the OS, with one refinement that matters on modern
 * AMD parts: physical core ids are grouped by "cache domain" so a plan can
 * prefer distinct physical cores over SMT siblings. On a 5600X that is
 * trivially 6 cores x 2 threads; on a dual-CCD part it keeps the primary
 * model off the CCD that a game is using.
 */
#ifndef OLAS2_PROBE_H
#define OLAS2_PROBE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* extern "C": keeps symbols unmangled for the Win32 C++ front end. */
#ifdef __cplusplus
extern "C" {
#endif


#define OLAS_MAX_DEV 8

typedef struct {
    char     name[64];        /* "Vulkan0", "CUDA0" ... */
    char     desc[128];       /* human description from ggml */
    int      is_gpu;          /* 1 GPU, 2 iGPU, 0 other */
    uint64_t total_bytes;     /* device memory, 0 if unknown */
    uint64_t free_bytes;      /* 0 if unknown */
} olas_dev_info;

typedef struct {
    /* CPU */
    char     model[96];
    int      logical;         /* online hardware threads */
    int      physical;        /* distinct physical cores */
    int      has_smt;
    int      has_avx2;
    int      has_avx512;
    uint64_t mem_total_mb;
    uint64_t mem_avail_mb;

    /* ggml devices, reported for diagnostics only. Olas2 runs on the CPU;
     * this list exists so --diagnose can show what is present and why none of
     * it is used. */
    int           n_dev;
    olas_dev_info dev[OLAS_MAX_DEV];
} olas_hw;

/* Fill hw. Never fails; a probe that cannot read a value leaves it 0.
 * Call AFTER any threading setup, because it queries the ggml registry (which
 * is a lazy static and does not require a model). */
void olas_probe(olas_hw *hw);

/* Human-readable dump, one line per field, to `out`. Used by --diagnose. */
void olas_probe_print(const olas_hw *hw, FILE *out);

/* Short one-line summary for the startup banner. */
void olas_probe_summary(const olas_hw *hw, char *out, size_t out_sz);


#ifdef __cplusplus
}
#endif
#endif /* OLAS2_PROBE_H */
