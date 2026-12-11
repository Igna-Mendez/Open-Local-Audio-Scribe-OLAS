/* util.h — small shared helpers. No allocation policy, no globals.
 *
 * Everything here is C11 and portable to MSVC (via the mingw cross-compiler
 * used for the Windows port). Avoid: strdup, getline, clock_gettime in the
 * public API, ssize_t. */
#ifndef OLAS2_UTIL_H
#define OLAS2_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif


/* Monotonic seconds. Portable wrapper: CLOCK_MONOTONIC on POSIX,
 * QueryPerformanceCounter on Windows. Returns 0 rather than failing. */
double olas_now_s(void);

/* Wall-clock local time as HH:MM:SS into out[9]. */
void olas_wall_hms(char out[9]);

/* Milliseconds since a start value from olas_now_s(). */
int64_t olas_ms_since(double start);

/* Strict-ish integer/float parsing for the config loader. Return 0 on
 * success, -1 on failure. These reject trailing garbage, which is how a
 * config file ends up silently mis-parsed. */
int olas_parse_int(const char *s, int *out);
int olas_parse_double(const char *s, double *out);
int olas_parse_bool(const char *s, int *out);

/* Trim leading/trailing ASCII whitespace in place; returns the new start.
 * The original pointer remains valid. */
char *olas_trim(char *s);

/* Copy at most dst_sz-1 bytes and always NUL-terminate. */
void olas_strlcpy(char *dst, const char *src, size_t dst_sz);

/* Portable string duplicate. Returns NULL on OOM. Caller frees. */
char *olas_strdup(const char *s);

/* Case-insensitive equality for language codes ("EN" == "en"). */
int olas_str_ieq(const char *a, const char *b);

/* Case-insensitive substring test: 1 if `hay` contains `needle`, else 0.
 * An empty needle matches. Used to recognise audio device names, where the
 * capitalisation is whatever the user or the driver vendor chose
 * ("BlackHole 2ch", "blackhole 16ch", "BlackHole2"). */
int olas_str_istr(const char *hay, const char *needle);

/* Resolve a repo-relative asset (a model file) that may be addressed from a
 * platform subdirectory. Returns `buf` if a readable candidate was found,
 * otherwise `path` unchanged. See util.c for the search order. */
const char *olas_resolve_asset(const char *path, char *buf, size_t cap);


#ifdef __cplusplus
}
#endif
#endif /* OLAS2_UTIL_H */
