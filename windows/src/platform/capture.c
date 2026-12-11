/* capture.c — backend dispatch for the capture layer (Windows).
 *
 * This is the exact counterpart of the Linux file of the same name: main and
 * the pipeline never learn which backend a handle is, the choice is made here
 * from the device string and from what was compiled in.
 *
 * Backends on Windows:
 *   CAP_WASAPI  capture_wasapi.c — WASAPI loopback (system audio) or microphone
 *   CAP_FILE    capture_file.c   — a 16-bit WAV on disk, for --wav
 *
 * The device string grammar is the same as Linux, because the config file and
 * the command line are shared:
 *
 *   ""  / "auto" / "system"   default output device, loopback   (the default)
 *   "mic" / "input"           default capture device
 *   "file:<path>"             read a WAV
 *
 * The Linux version's "auto" means "the default sink monitor". On Windows the
 * equivalent is WASAPI loopback of the default render endpoint, which is what
 * "auto" selects here, so a config file carried between the two platforms means
 * the same thing on both.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "capture.h"
#include "capture_wasapi.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { CAP_NONE = 0, CAP_WASAPI, CAP_FILE } cap_kind;

struct olas_capture {
    cap_kind kind;
    int      is_mic;      /* only meaningful for CAP_WASAPI */
    void    *impl;
};

static int dev_wants_mic(const char *dev) {
    if (!dev) return 0;
    return olas_str_ieq(dev, "mic") || olas_str_ieq(dev, "input") ||
           olas_str_ieq(dev, "microphone");
}

olas_capture *olas_capture_open(const olas_capture_cfg *cfg, char *err, size_t err_sz) {
    if (!cfg) return NULL;

    const int chunk_ms = cfg->chunk_ms > 0 ? cfg->chunk_ms : 50;
    const char *dev = cfg->device;

    if (dev && !strncmp(dev, "file:", 5)) {
        olas_capture *h = calloc(1, sizeof *h);
        if (!h) {
            if (err) olas_strlcpy(err, "out of memory", err_sz);
            return NULL;
        }
        void *impl = olas_capture_open_file(dev + 5, chunk_ms, err, err_sz);
        if (!impl) { free(h); return NULL; }
        h->kind = CAP_FILE;
        h->impl = impl;
        return h;
    }

    olas_capture *h = calloc(1, sizeof *h);
    if (!h) {
        if (err) olas_strlcpy(err, "out of memory", err_sz);
        return NULL;
    }
    const int is_mic = dev_wants_mic(dev);
    void *impl = olas_capture_open_wasapi(cfg, is_mic, err, err_sz);
    if (!impl) { free(h); return NULL; }
    h->kind   = CAP_WASAPI;
    h->is_mic = is_mic;
    h->impl   = impl;
    return h;
}

size_t olas_capture_chunk_samples(const olas_capture *c) {
    if (!c) return 0;
    switch (c->kind) {
        case CAP_FILE:   return olas_capture_file_chunk_samples((struct olas_file_capture *)c->impl);
        case CAP_WASAPI: return olas_capture_wasapi_chunk_samples(c->impl);
        default:         return 0;
    }
}

int olas_capture_read(olas_capture *c, int16_t *dst, size_t samples,
                      char *err, size_t err_sz) {
    if (!c) return -1;
    switch (c->kind) {
        case CAP_FILE:   return olas_capture_file_read((struct olas_file_capture *)c->impl,
                                                       dst, samples, err, err_sz);
        case CAP_WASAPI: return olas_capture_wasapi_read(c->impl, dst, samples, err, err_sz);
        default:         return -1;
    }
}

void olas_capture_close(olas_capture *c) {
    if (!c) return;
    switch (c->kind) {
        case CAP_FILE:   olas_capture_file_close((struct olas_file_capture *)c->impl); break;
        case CAP_WASAPI: olas_capture_wasapi_close(c->impl); break;
        default: break;
    }
    free(c);
}

const char *olas_capture_source_name(const olas_capture *c) {
    if (!c) return "";
    switch (c->kind) {
        case CAP_WASAPI: return olas_capture_wasapi_source_name(c->impl);
        case CAP_FILE:   return "(file)";
        default:         return "";
    }
}

/* Same contract as the Linux and macOS files of this name: non-zero when the
 * source is a microphone rather than an output monitor. engine/pipeline.c calls
 * this unconditionally, so the Windows layer has to define it or the shared
 * engine does not link here. The answer is already known at open time and stored
 * in is_mic, so no WASAPI call is needed. */
int olas_capture_is_input(const olas_capture *c) {
    if (!c) return 0;
    switch (c->kind) {
        case CAP_WASAPI: return c->is_mic;
        case CAP_FILE:   return 0;
        default:         return 0;
    }
}

int olas_capture_list_devices(char *out, size_t out_sz) {
    if (out && out_sz) out[0] = '\0';
    return olas_capture_list_devices_wasapi(out, out_sz);
}
