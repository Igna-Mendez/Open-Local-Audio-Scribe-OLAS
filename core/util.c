#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "util.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* unistd.h is POSIX-only and MSVC does not ship it at all, so including it
 * unconditionally is a hard C1083 on Windows. It is needed for exactly one
 * thing in this file — access()/R_OK in olas_resolve_asset() — and that
 * function is POSIX-only (see its definition below), so gate the include to
 * match rather than carrying a header Windows cannot open. */
#ifndef _WIN32
#  include <unistd.h>
#endif

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
static double g_qpc_freq = 0.0;
double olas_now_s(void) {
    LARGE_INTEGER c;
    if (g_qpc_freq == 0.0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        g_qpc_freq = (double)f.QuadPart;
        if (g_qpc_freq <= 0.0) g_qpc_freq = 1.0;
    }
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / g_qpc_freq;
}
#else
#  include <time.h>
double olas_now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}
#endif

void olas_wall_hms(char out[9]) {
    const time_t t = time(NULL);
    struct tm tm_l;
#ifdef _WIN32
    localtime_s(&tm_l, &t);
#else
    localtime_r(&t, &tm_l);
#endif
    /* snprintf, not strftime: strftime returns 0 and leaves the buffer
     * undefined on some locales, which produced empty timestamps in OLAS. */
    snprintf(out, 9, "%02d:%02d:%02d", tm_l.tm_hour, tm_l.tm_min, tm_l.tm_sec);
}

int64_t olas_ms_since(double start) {
    return (int64_t)((olas_now_s() - start) * 1000.0);
}

char *olas_trim(char *s) {
    if (!s) return s;
    while (*s && isspace((unsigned char)*s)) ++s;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
    return s;
}

int olas_parse_int(const char *s, int *out) {
    if (!s || !*s || !out) return -1;
    char *end = NULL;
    const long v = strtol(s, &end, 10);
    if (end == s) return -1;
    while (*end && isspace((unsigned char)*end)) ++end;
    if (*end) return -1;
    *out = (int)v;
    return 0;
}

int olas_parse_double(const char *s, double *out) {
    if (!s || !*s || !out) return -1;

    /* strtod is locale-sensitive: under de_DE/fr_FR/es_ES it expects "30,0"
     * and stops dead at "30.0". Config files are written by this program and
     * by users, and both may be in either form, so normalise the separator
     * before parsing. Only a comma between two digits is treated as a decimal
     * point, so a list like "es,en" is never mangled. */
    char buf[64];
    size_t n = 0;
    for (size_t i = 0; s[i] && n + 1 < sizeof buf; ++i) {
        char c = s[i];
        /* i > 0 is load-bearing, not defensive noise: without it a value that
         * STARTS with a comma reads s[-1]. That is one byte before the string
         * literal, and AddressSanitizer reports it as a global-buffer-overflow
         * at this line. Reachable from a config file containing
         *     vad_threshold = ,50
         * or a truncated write of "0,50". The read cannot change the result
         * (isdigit of whatever byte precedes the literal), so this was never a
         * wrong-value bug - but it is undefined behaviour and it aborts a
         * sanitizer or hardened build. */
        if (c == 0x2C && i > 0 &&
            isdigit((unsigned char)s[i - 1]) &&
            isdigit((unsigned char)s[i + 1]))
            c = '.';
        buf[n++] = c;
    }
    buf[n] = '\0';

    char *end = NULL;
    const double v = strtod(buf, &end);
    if (end == buf) return -1;
    while (*end && isspace((unsigned char)*end)) ++end;
    if (*end) return -1;
    *out = v;
    return 0;
}

int olas_parse_bool(const char *s, int *out) {
    if (!s || !out) return -1;
    if (olas_str_ieq(s, "1") || olas_str_ieq(s, "yes") ||
        olas_str_ieq(s, "true") || olas_str_ieq(s, "on")) { *out = 1; return 0; }
    if (olas_str_ieq(s, "0") || olas_str_ieq(s, "no") ||
        olas_str_ieq(s, "false") || olas_str_ieq(s, "off")) { *out = 0; return 0; }
    return -1;
}

void olas_strlcpy(char *dst, const char *src, size_t dst_sz) {
    if (!dst || dst_sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    for (; i + 1 < dst_sz && src[i]; ++i) dst[i] = src[i];
    dst[i] = '\0';
}

char *olas_strdup(const char *s) {
    if (!s) return NULL;
    const size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

int olas_str_ieq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        ++a; ++b;
    }
    return *a == *b;
}

int olas_str_istr(const char *hay, const char *needle) {
    if (!hay || !needle) return 0;
    if (!*needle) return 1;

    const size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            ++i;
        if (i == nlen) return 1;
    }
    return 0;
}

/* Resolve a model path that may have been written relative to the repository
 * root while the program runs from a platform directory.
 *
 * The models live at <repo>/models, shared by all three builds, but the docs
 * start the binary from inside macos/ or linux/. A bare "models/x.gguf" then
 * resolves against the wrong place. Try the path as given, then one and two
 * levels up.
 *
 * Returns `buf` when something readable was found, otherwise `path` unchanged
 * so the caller's error message names what the user actually asked for.
 * Absolute paths and --model overrides are always honoured as-is.
 *
 * POSIX ONLY, and deliberately so.
 *
 * The Windows build does not need this: it is started from the repository root
 * (OLAS2.bat, and the shortcuts it creates), so a bare "models/x.gguf" already
 * resolves. Nothing in windows/src/ calls it — see the caller list below — so
 * compiling it there bought nothing and cost a build.
 *
 * build: the original gate was the include alone, which meant the body was
 * still compiled on Windows against access()/R_OK. mingw happens to provide
 * both through <unistd.h> being present, which is why the MinGW cross-build was
 * green; MSVC has no <unistd.h> and no R_OK, so it failed at the include and
 * would have failed again at R_OK had the include been fixed on its own. The
 * function is #if'd out rather than ported because there is no caller to port
 * it for. If Windows ever needs it, the correct form is
 *     #ifdef _WIN32  _access(path, 4)   // 4 is R_OK
 *     #else          access(path, R_OK)
 *     #endif
 * with <io.h> included, and that belongs in a commit that also adds the call.
 *
 * Callers (all POSIX): macos/src/app/main_cli.c, macos/src/app/main_gtk.c,
 * linux/src/app/main_gtk.c.
 */
#ifndef _WIN32
const char *olas_resolve_asset(const char *path, char *buf, size_t cap) {
    if (!path || !buf || cap == 0) return path;
    if (path[0] == '/') return path;
    if (access(path, R_OK) == 0) return path;

    static const char *const prefixes[] = { "../", "../../" };
    for (size_t i = 0; i < sizeof prefixes / sizeof prefixes[0]; ++i) {
        const int n = snprintf(buf, cap, "%s%s", prefixes[i], path);
        if (n > 0 && (size_t)n < cap && access(buf, R_OK) == 0) return buf;
    }
    return path;
}
#endif /* !_WIN32 */
