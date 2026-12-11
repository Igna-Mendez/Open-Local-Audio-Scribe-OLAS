/* capture.c — backend dispatch for the capture layer.
 *
 * Keeps main_cli.c free of any knowledge about which capture backend exists.
 * The choice is made here from the device string, so the same main() works for
 * live audio and for WAV files.
 *
 * THIS IS THE macOS TREE. The only live backend is Core Audio (capture_mac.m).
 * There is no PulseAudio code here: it never compiled on macOS, and carrying it
 * would mean shipping hundreds of lines that nothing in this build can exercise.
 * The Linux tree keeps its own capture_pulse.c.
 */
#define _DARWIN_C_SOURCE 1

#include "capture.h"
#include "util.h"

#ifdef __APPLE__
#include "capture_mac.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Which backend is this handle using? Needed for dispatch, because the read
 * call is not virtualised. One byte per capture handle; simpler and faster than
 * a vtable for two implementations. */
typedef enum { CAP_NONE = 0, CAP_FILE, CAP_MAC } cap_kind;

struct olas_capture {
    cap_kind kind;
    void    *impl;
};

olas_capture *olas_capture_open(const olas_capture_cfg *cfg, char *err, size_t err_sz) {
    if (!cfg) return NULL;

    const int chunk_ms = cfg->chunk_ms > 0 ? cfg->chunk_ms : 50;
    const char *dev = cfg->device;

    /* Explicit file source. */
    if (dev && !strncmp(dev, "file:", 5)) {
        olas_capture *h = calloc(1, sizeof *h);
        if (!h) return NULL;
        void *impl = olas_capture_open_file(dev + 5, chunk_ms, err, err_sz);
        if (!impl) { free(h); return NULL; }
        h->kind = CAP_FILE;
        h->impl = impl;
        return h;
    }

#if defined(__APPLE__)
    {
        olas_capture *h = calloc(1, sizeof *h);
        if (!h) return NULL;
        olas_mac_t *impl = olas_capture_open_mac(cfg, err, err_sz);
        if (!impl) { free(h); return NULL; }
        h->kind = CAP_MAC;
        h->impl = impl;
        return h;
    }
#else
    /* No live backend in this build. Only reachable if someone compiles
     * capture.c on a non-Apple host, which the Makefile does not do. */
    (void)chunk_ms;
    if (err && err_sz)
        olas_strlcpy(err,
                     "this build has no live audio capture: the macOS port "
                     "targets Core Audio only. Use --wav <file.wav> to "
                     "transcribe a file.",
                     err_sz);
    return NULL;
#endif
}

size_t olas_capture_chunk_samples(const olas_capture *c) {
    if (!c) return 0;
    switch (c->kind) {
        case CAP_FILE:  return olas_capture_file_chunk_samples(c->impl);
#if defined(__APPLE__)
        case CAP_MAC:   return olas_capture_mac_chunk_samples((olas_mac_t *)c->impl);
#endif
        default:        return 0;
    }
}

int olas_capture_read(olas_capture *c, int16_t *dst, size_t samples,
                      char *err, size_t err_sz) {
    if (!c) return -1;
    switch (c->kind) {
        case CAP_FILE:  return olas_capture_file_read(c->impl, dst, samples, err, err_sz);
#if defined(__APPLE__)
        case CAP_MAC:   return olas_capture_mac_read((olas_mac_t *)c->impl, dst, samples, err, err_sz);
#endif
        default:        return -1;
    }
}

void olas_capture_close(olas_capture *c) {
    if (!c) return;
    switch (c->kind) {
        case CAP_FILE:  olas_capture_file_close(c->impl); break;
#if defined(__APPLE__)
        case CAP_MAC:   olas_capture_mac_close((olas_mac_t *)c->impl); break;
#endif
        default: break;
    }
    free(c);
}

const char *olas_capture_source_name(const olas_capture *c) {
    if (!c) return "";
    switch (c->kind) {
#if defined(__APPLE__)
        case CAP_MAC:   return olas_capture_mac_source_name((olas_mac_t *)c->impl);
#endif
        case CAP_FILE:  return "(file)";
        default:        return "";
    }
}

int olas_capture_is_input(const olas_capture *c) {
    if (!c) return 0;
    switch (c->kind) {
#if defined(__APPLE__)
        case CAP_MAC:   return olas_capture_mac_is_input((olas_mac_t *)c->impl);
#endif
        case CAP_FILE:  return 0;
        default:        return 0;
    }
}

int olas_capture_list_devices(char *out, size_t out_sz) {
    if (out && out_sz) out[0] = '\0';
#if defined(__APPLE__)
    return olas_capture_list_devices_mac(out, out_sz);
#else
    if (out && out_sz)
        olas_strlcpy(out, "(no live capture in this build)\n", out_sz);
    return 0;
#endif
}
