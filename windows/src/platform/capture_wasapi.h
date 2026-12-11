/* capture_wasapi.h — the WASAPI backend's own entry points.
 *
 * Not part of capture.h on purpose. capture.h describes the CONTRACT (open,
 * read, close, name, list) that every platform implements; this header is the
 * Windows-specific set that capture.c dispatches to. Keeping them apart is what
 * lets src/platform/capture.c be a two-page dispatcher instead of a platform
 * #ifdef nest.
 *
 * Everything here runs on the thread that calls it, except the audio callback
 * inside miniaudio, which never leaves that file.
 */
#ifndef OLAS2_CAPTURE_WASAPI_H
#define OLAS2_CAPTURE_WASAPI_H

#include "capture.h"

#include <stddef.h>
#include <stdint.h>

/* C++ consumers (main_win.cpp, win32_ui.cpp) include this header and
 * link against the archive built from C sources. Without this guard every
 * function here gets a C++ mangled name, the linker looks for
 * ?olas_foo@@..., and the plain C symbol in the archive never matches. */
#ifdef __cplusplus
extern "C" {
#endif

/* Open the default render endpoint in loopback (is_mic == 0) or the default
 * capture endpoint (is_mic == 1). Returns NULL with err set on failure. */
olas_capture *olas_capture_open_wasapi(const olas_capture_cfg *cfg, int is_mic,
                                       char *err, size_t err_sz);

/* Read exactly `samples` int16 mono samples at OLAS_SAMPLE_RATE.
 *   0  success
 *  -1  the device stalled or failed (err filled)
 *  -2  the stream was stopped with samples still owed (the tail is silenced)
 */
int    olas_capture_wasapi_read(void *impl, int16_t *dst, size_t samples,
                                char *err, size_t err_sz);

size_t olas_capture_wasapi_chunk_samples(const void *impl);
const char *olas_capture_wasapi_source_name(const void *impl);
void   olas_capture_wasapi_close(void *impl);

/* Both directions, labelled, for --list-devices and the Options > Audio menu. */
int olas_capture_list_devices_wasapi(char *out, size_t out_sz);

/* True if the microphone is listed at all. A machine with no input device is
 * common (a desktop with no headset), and the Options menu should say so rather
 * than offering a source that will fail when selected. */
int olas_capture_has_microphone(void);


#ifdef __cplusplus
}
#endif

#endif /* OLAS2_CAPTURE_WASAPI_H */
