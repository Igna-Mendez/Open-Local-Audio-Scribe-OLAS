#include "lang.h"
#include "util.h"

#include <string.h>

/* ISO 639-1 <- 639-2/B. The 639-2/B code is what the user asked to see in the
 * tag ("[spa]", "[eng]"). Where B and T are identical (most languages) iso2t
 * repeats iso2b; the few that differ are listed with their real T form. */
static const olas_lang_info k_langs[] = {
    /* Parakeet v3's 25, which is also OLAS 2's primary set. */
    {"bg", "bul", "bul", "Bulgarian"},
    {"hr", "hrv", "hrv", "Croatian"},
    {"cs", "cze", "ces", "Czech"},
    {"da", "dan", "dan", "Danish"},
    {"nl", "dut", "nld", "Dutch"},
    {"en", "eng", "eng", "English"},
    {"et", "est", "est", "Estonian"},
    {"fi", "fin", "fin", "Finnish"},
    {"fr", "fre", "fra", "French"},
    {"de", "ger", "deu", "German"},
    {"el", "gre", "ell", "Greek"},
    {"hu", "hun", "hun", "Hungarian"},
    {"it", "ita", "ita", "Italian"},
    {"lv", "lav", "lav", "Latvian"},
    {"lt", "lit", "lit", "Lithuanian"},
    {"mt", "mlt", "mlt", "Maltese"},
    {"pl", "pol", "pol", "Polish"},
    {"pt", "por", "por", "Portuguese"},
    {"ro", "rum", "ron", "Romanian"},
    {"ru", "rus", "rus", "Russian"},
    {"sk", "slo", "slk", "Slovak"},
    {"sl", "slv", "slv", "Slovenian"},
    {"es", "spa", "spa", "Spanish"},
    {"sv", "swe", "swe", "Swedish"},
    {"uk", "ukr", "ukr", "Ukrainian"},

    /* Common Whisper-only languages. Present so the tag still prints nicely
     * when the Whisper fallback engine handles them. */
    {"ar", "ara", "ara", "Arabic"},
    {"ca", "cat", "cat", "Catalan"},
    {"zh", "chi", "zho", "Chinese"},
    {"ja", "jpn", "jpn", "Japanese"},
    {"ko", "kor", "kor", "Korean"},
    {"hi", "hin", "hin", "Hindi"},
    {"tr", "tur", "tur", "Turkish"},
    {"vi", "vie", "vie", "Vietnamese"},
    {"id", "ind", "ind", "Indonesian"},
    {"fa", "per", "fas", "Persian"},
    {"he", "heb", "heb", "Hebrew"},
    {"th", "tha", "tha", "Thai"},
    {"nn", "nno", "nno", "Norwegian Nynorsk"},
    {"no", "nor", "nor", "Norwegian"},
};

static const size_t k_lang_count = sizeof(k_langs) / sizeof(k_langs[0]);

/* Indices [0, k_parakeet_n) are exactly Parakeet v3's set, by construction of
 * the table above. Keeping it as a count rather than a second list means the
 * two can never drift apart. */
static const size_t k_parakeet_n = 25;

size_t olas_lang_count(void) { return k_lang_count; }

const olas_lang_info *olas_lang_at(size_t i) {
    return i < k_lang_count ? &k_langs[i] : NULL;
}

const olas_lang_info *olas_lang_find(const char *code_or_name) {
    if (!code_or_name || !*code_or_name) return NULL;
    for (size_t i = 0; i < k_lang_count; ++i) {
        if (olas_str_ieq(code_or_name, k_langs[i].iso1) ||
            olas_str_ieq(code_or_name, k_langs[i].iso2b) ||
            olas_str_ieq(code_or_name, k_langs[i].iso2t) ||
            olas_str_ieq(code_or_name, k_langs[i].name))
            return &k_langs[i];
    }
    return NULL;
}

int olas_lang_canon(const char *code_or_name, char out[OLAS_LANG_CODE_MAX]) {
    if (!out) return -1;
    out[0] = '\0';
    const olas_lang_info *li = olas_lang_find(code_or_name);
    if (li) {
        olas_strlcpy(out, li->iso1, OLAS_LANG_CODE_MAX);
        return 0;
    }
    /* Unknown: lowercase and truncate rather than failing, so that a model
     * emitting a code we don't know still renders as *something*. The return
     * value still reports failure, so callers that care can warn once. */
    if (code_or_name) {
        size_t j = 0;
        for (; code_or_name[j] && j + 1 < OLAS_LANG_CODE_MAX; ++j) {
            char c = code_or_name[j];
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            out[j] = c;
        }
        out[j] = '\0';
    }
    return -1;
}

const char *olas_lang_tag(const char *code_or_name) {
    const olas_lang_info *li = olas_lang_find(code_or_name);
    if (li) return li->iso2b;
    if (code_or_name && *code_or_name) return code_or_name;
    return "??";
}

int olas_lang_equals(const char *a, const char *b) {
    const olas_lang_info *la = olas_lang_find(a);
    const olas_lang_info *lb = olas_lang_find(b);
    if (la && lb) return la == lb;
    return olas_str_ieq(a, b);
}

int olas_lang_allowed(const char *filter, const char *code) {
    if (!filter || !*filter) return 1;   /* no filter = everything */
    const char *p = filter;
    while (*p) {
        while (*p == ' ' || *p == ',') ++p;
        const char *start = p;
        while (*p && *p != ',') ++p;
        const char *end = p;
        while (end > start && end[-1] == ' ') --end;
        if (end > start) {
            char item[OLAS_LANG_CODE_MAX];
            const size_t n = (size_t)(end - start);
            if (n < sizeof item) {
                memcpy(item, start, n);
                item[n] = '\0';
                if (olas_lang_equals(item, code)) return 1;
            }
        }
    }
    return 0;
}

int olas_lang_parakeet_supported(const char *code) {
    const olas_lang_info *li = olas_lang_find(code);
    if (!li) return 0;
    return (size_t)(li - k_langs) < k_parakeet_n;
}
