/* engine.c — backend selection and dispatch.
 *
 * Selection is deliberately boring: by name, with a language-aware fallback so
 * that asking for Japanese gets Whisper instead of silence. The one thing it
 * must NOT do is silently produce nothing.
 */
#include "engine.h"
#include "lang.h"
#include "util.h"

#include <string.h>

static int lang_covered(const olas_engine_ops *ops, const char *filter) {
    if (!filter || !*filter) return 1;
    const char *p = filter;
    while (*p) {
        while (*p == ' ' || *p == ',') ++p;
        const char *start = p;
        while (*p && *p != ',') ++p;
        const char *end = p;
        while (end > start && end[-1] == ' ') --end;
        if (end > start) {
            char item[8];
            const size_t n = (size_t)(end - start);
            if (n < sizeof item) {
                memcpy(item, start, n);
                item[n] = '\0';
                if (!(ops->supports && ops->supports(item))) return 0;
            }
        }
    }
    return 1;
}

const olas_engine_ops *olas_engine_pick(const char *name, const char *lang_filter,
                                        char *err, size_t err_sz) {
    const olas_engine_ops *para = &olas_engine_ops_parakeet;
#if OLAS2_WITH_WHISPER
    const olas_engine_ops *whis = &olas_engine_ops_whisper;
#else
    const olas_engine_ops *whis = NULL;
#endif

    const int want_para = !name || !*name || olas_str_ieq(name, "parakeet");
    const int want_whis = name && olas_str_ieq(name, "whisper");

    if (want_para) {
        if (lang_covered(para, lang_filter)) return para;
        if (whis) {
            fprintf(stderr,
                    "olas2: requested language(s) not in Parakeet's 25 "
                    "(Europe-only) set; using Whisper for this run. Pass "
                    "--engine whisper to silence this.\n");
            if (lang_covered(whis, lang_filter)) return whis;
        }
        fprintf(stderr,
                "olas2: warning: language filter '%s' is not supported by any "
                "compiled-in engine. Segments may come back empty.\n",
                lang_filter ? lang_filter : "");
        return para;   /* best effort rather than refusing to start */
    }

    if (want_whis) {
        if (whis) return whis;
        if (err && err_sz)
            olas_strlcpy(err, "Whisper backend not compiled in "
                              "(build with WITH_WHISPER=1)", err_sz);
        return NULL;
    }

    if (err && err_sz) {
        char m[128];
        snprintf(m, sizeof m, "unknown engine '%s' (try parakeet or whisper)", name);
        olas_strlcpy(err, m, err_sz);
    }
    return NULL;
}

int olas_engine_open(olas_engine **e, const olas_engine_ops *ops,
                     const olas_engine_cfg *cfg, char *err, size_t err_sz) {
    if (!e || !ops || !ops->init) {
        if (err && err_sz) olas_strlcpy(err, "no engine", err_sz);
        return -1;
    }
    return ops->init(e, cfg, err, err_sz);
}

int olas_engine_run(olas_engine *e, const olas_engine_ops *ops,
                    const int16_t *pcm, size_t n, olas_result *res,
                    char *err, size_t err_sz,
                    void (*on_partial)(void *ud, const char *text), void *ud) {
    if (!e || !ops || !ops->transcribe) {
        if (err && err_sz) olas_strlcpy(err, "no engine", err_sz);
        return -1;
    }
    return ops->transcribe(e, pcm, n, res, err, err_sz, on_partial, ud);
}

void olas_engine_close(olas_engine *e, const olas_engine_ops *ops) {
    if (e && ops && ops->destroy) ops->destroy(e);
}
