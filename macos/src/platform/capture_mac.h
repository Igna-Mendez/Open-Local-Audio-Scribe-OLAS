/* capture_mac.h — macOS capture interface (miniaudio/Core Audio) */
#ifndef OLAS2_CAPTURE_MAC_H
#define OLAS2_CAPTURE_MAC_H

#include "capture.h"

typedef struct olas_mac_capture olas_mac_t;

olas_mac_t *olas_capture_open_mac(const olas_capture_cfg *cfg, char *err, size_t err_sz);
int    olas_capture_mac_read(olas_mac_t *c, int16_t *dst, size_t samples,
                              char *err, size_t err_sz);
size_t olas_capture_mac_chunk_samples(const olas_mac_t *c);
void   olas_capture_mac_close(olas_mac_t *c);
const char *olas_capture_mac_source_name(const olas_mac_t *c);

/* Non-zero when the opened device is an INPUT (microphone) rather than an
 * output loopback. Needed because macOS device names carry no "monitor"
 * convention to sniff, and "is this the room or the system audio?" is the one
 * thing the user must never have to guess. */
int    olas_capture_mac_is_input(const olas_mac_t *c);
int    olas_capture_list_devices_mac(char *out, size_t out_sz);

#endif /* OLAS2_CAPTURE_MAC_H */