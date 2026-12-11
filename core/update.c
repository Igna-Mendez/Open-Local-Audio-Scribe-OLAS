/* update.c — "is there a newer release?" for every platform.
 *
 * The transport (an HTTPS GET) is the only platform-specific piece; it is
 * provided by update_http_<platform>.c and declared at the bottom of this
 * file. Everything that has ever misbehaved about update checks — the version
 * comparison, the "stay quiet" rules, the dismiss state — lives here, in one
 * place, so all three builds cannot drift apart on it.
 *
 * The three failure modes this is built around are described in update.h.
 * The short version: never prompt unless a release is strictly newer, never
 * prompt twice for the same release, and never let a failure look like a
 * prompt.
 */
#include "update.h"
#include "config.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Baked in by the build (-DOLAS2_VERSION="x.y.z" and -DOLAS2_UPDATE_REPO).
 * Defaults keep a plain `cc core/update.c` build compiling and silent. */
#ifndef OLAS2_VERSION
#  define OLAS2_VERSION "0.0.0"
#endif
#ifndef OLAS2_UPDATE_REPO
#  define OLAS2_UPDATE_REPO ""
#endif

const char *olas_update_local_version(void) { return OLAS2_VERSION; }
const char *olas_update_repo(void)          { return OLAS2_UPDATE_REPO; }

/* ------------------------------------------------------ version compare -- */

int olas_update_parse_version(const char *s, int *out, int cap) {
    if (!s || !out || cap <= 0) return 0;

    int n = 0;
    const char *p = s;
    while (*p && n < cap) {
        if (*p >= '0' && *p <= '9') {
            long v = 0;
            while (*p >= '0' && *p <= '9') {
                v = v * 10 + (*p - '0');
                if (v > 1000000) v = 1000000;   /* clamp: no overflow games */
                ++p;
            }
            out[n++] = (int)v;
            /* Consume one separator so "2.1" is two numbers, not "21". */
            if (*p == '.' || *p == '-' || *p == '_') ++p;
        } else {
            /* Skips "v", "release-", trailing "-beta" and anything else. */
            ++p;
        }
    }
    return n;
}

int olas_update_version_is_newer(const int *a, int na, const int *b, int nb) {
    const int n = na > nb ? na : nb;
    for (int k = 0; k < n; ++k) {
        const int av = k < na ? a[k] : 0;   /* missing == 0, so 2.0 == 2.0.0 */
        const int bv = k < nb ? b[k] : 0;
        if (av != bv) return av > bv;
    }
    return 0;                                /* equal is NOT newer          */
}

int olas_update_is_newer_str(const char *published, const char *local) {
    if (!published || !local) return 0;

    int pv[8], lv[8];
    const int np = olas_update_parse_version(published, pv, 8);
    const int nl = olas_update_parse_version(local,     lv, 8);

    /* No digits in either side: we cannot tell, so stay quiet. Guessing here
     * is what produces phantom "update available" dialogs. */
    if (np == 0 || nl == 0) return 0;

    return olas_update_version_is_newer(pv, np, lv, nl);
}

/* ------------------------------------------------------- JSON scraping -- */

/* Pull the first "key": "value" string out of the release JSON.
 *
 * A real JSON parser would be more correct, and is 400 lines of dependency
 * for one field. This walks to the key, then to the next quoted string,
 * honouring backslash escapes so a URL containing \" survives intact. It is
 * only ever fed GitHub's release object, which has a fixed shape. */
static int json_string(const char *json, const char *key, char *out, size_t cap) {
    if (!json || !key || !out || cap == 0) return 0;
    out[0] = '\0';

    char needle[64];
    if (snprintf(needle, sizeof needle, "\"%s\"", key) >= (int)sizeof needle)
        return 0;

    const char *p = strstr(json, needle);
    if (!p) return 0;
    p += strlen(needle);

    while (*p && *p != ':') ++p;
    if (!*p) return 0;
    ++p;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    if (*p != '"') return 0;                 /* null or a number: not a string */
    ++p;

    size_t n = 0;
    while (*p && *p != '"' && n + 1 < cap) {
        if (*p == '\\' && p[1]) {            /* \" \\ \/ etc. */
            ++p;
            out[n++] = *p++;
        } else {
            out[n++] = *p++;
        }
    }
    out[n] = '\0';
    return *p == '"' ? 1 : 0;
}

/* ----------------------------------------------------------------- check -- */

olas_update_info olas_update_check(int timeout_ms) {
    olas_update_info info;
    memset(&info, 0, sizeof info);

    const char *repo = olas_update_repo();
    if (!repo || !repo[0]) {
        /* Not configured: this is not an error worth telling the user about,
         * it just means this build does not do update checks. */
        olas_strlcpy(info.error, "update check disabled in this build",
                     sizeof info.error);
        return info;
    }

    char body[8192];
    int rc = olas_update_http_get_json("api.github.com",
                                       repo, body, sizeof body, timeout_ms);
    if (rc != 0) {
        /* Network down, rate limited, no DNS... Silent by design: see rule 2
         * in update.h. The caller only prompts when outdated is set. */
        snprintf(info.error, sizeof info.error,
                 rc == -1 ? "could not reach api.github.com"
                          : "unexpected response from GitHub");
        return info;
    }
    info.completed = 1;

    char tag[64];
    if (!json_string(body, "tag_name", tag, sizeof tag)) {
        snprintf(info.error, sizeof info.error,
                 "no tag_name in the release response");
        return info;
    }
    olas_strlcpy(info.tag, tag, sizeof info.tag);

    olas_strlcpy(info.url, "https://github.com/", sizeof info.url);
    {
        const size_t have = strlen(info.url);
        olas_strlcpy(info.url + have, repo, sizeof info.url - have);
    }
    {
        const size_t have = strlen(info.url);
        olas_strlcpy(info.url + have, "/releases/latest",
                     sizeof info.url - have);
    }

    /* The whole point: only a STRICTLY newer release counts. */
    info.outdated = olas_update_is_newer_str(tag, OLAS2_VERSION);
    return info;
}

/* ------------------------------------------------------------- dismiss -- */

/* The dismissal lives in olas2.conf under `update_dismissed_tag`, which the
 * config parser reads (see config.c). Writing it back by hand rather than
 * serialising the whole config: the options bar owns that file's layout, and a
 * second writer rewriting every key risks losing settings on a version skew.
 * Instead only the one line is touched: replace it if present, append it if
 * not. */
static void set_dismissed_in_file(const char *path, const char *tag) {
    if (!path || !path[0] || !tag || !tag[0]) return;

    /* Read the file into memory. A missing file is fine: start empty. */
    char *buf = NULL;
    size_t len = 0, cap = 0;
    FILE *f = fopen(path, "rb");
    if (f) {
        char chunk[4096];
        size_t got;
        while ((got = fread(chunk, 1, sizeof chunk, f)) > 0) {
            if (len + got + 1 > cap) {
                size_t want = (len + got + 1) * 2 + 1024;
                char *nb = realloc(buf, want);
                if (!nb) { free(buf); fclose(f); return; }
                buf = nb; cap = want;
            }
            memcpy(buf + len, chunk, got);
            len += got;
        }
        fclose(f);
    }
    if (!buf) { buf = calloc(1, 1); if (!buf) return; cap = 1; }
    buf[len] = '\0';

    /* Rebuild line by line, dropping any previous update_dismissed_tag. */
    size_t out_cap = len + 128;
    char *out = malloc(out_cap);
    if (!out) { free(buf); return; }
    size_t o = 0;

    const char *p = buf;
    int replaced = 0;
    while (*p) {
        const char *nl = strchr(p, '\n');
        const size_t line_len = nl ? (size_t)(nl - p) + 1 : strlen(p);

        const int is_key = (line_len > 20 && !strncmp(p, "update_dismissed_tag", 20));
        if (!is_key) {
            if (o + line_len + 1 > out_cap) {
                out_cap = (o + line_len + 1) * 2;
                char *no = realloc(out, out_cap);
                if (!no) { free(out); free(buf); return; }
                out = no;
            }
            memcpy(out + o, p, line_len);
            o += line_len;
        } else {
            replaced = 1;   /* skip it; re-added below in one place */
        }
        p += line_len;
    }

    /* Always append, whether replacing or adding, so the key ends up in a
     * predictable spot rather than wherever it happened to be. */
    if (o > 0 && out[o - 1] != '\n') out[o++] = '\n';
    const int n = snprintf(out + o, out_cap - o, "update_dismissed_tag = %s\n", tag);
    if (n > 0) o += (size_t)n;
    (void)replaced;

    f = fopen(path, "wb");
    if (f) {
        fwrite(out, 1, o, f);
        fclose(f);
    }
    free(out);
    free(buf);
}

int olas_update_dismissed(const char *tag) {
    if (!tag || !tag[0]) return 0;

    /* Re-read the config rather than trust a struct the caller may have:
     * dismissing happens once and has to survive a restart. */
    char path[512];
    if (!olas_update_config_path(path, sizeof path)) return 0;

    olas_config cfg;
    olas_config_defaults(&cfg);
    olas_config_load(&cfg, path);

    /* Case-insensitive: a tag round-tripped through a file should not start
     * prompting again over capitalisation. */
    return olas_str_ieq(cfg.update_dismissed_tag, tag);
}

void olas_update_dismiss(const char *cfg_path, const char *tag) {
    if (!tag || !tag[0]) return;

    char path[512];
    if (cfg_path && cfg_path[0]) olas_strlcpy(path, cfg_path, sizeof path);
    else if (!olas_update_config_path(path, sizeof path)) return;

    set_dismissed_in_file(path, tag);
}
