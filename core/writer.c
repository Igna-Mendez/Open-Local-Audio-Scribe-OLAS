#include "writer.h"
#include "util.h"

#include <ctype.h>
#include <string.h>

/* Whitespace normalisation.
 *
 * Contract: src and dst may be the same buffer or different. When they are the
 * same, the result is always written starting at dst[0] and is never longer
 * than the input, so the copy is safe left-to-right.
 *
 * Rules, kept deliberately minimal: collapse whitespace runs to one space, no
 * leading/trailing space, no space before closing punctuation, no space after
 * an opening bracket. Nothing that could change a word. */
size_t olas_writer_normalize(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0) return 0;
    /* Clearing dst first would destroy src when the two alias, which is a
     * supported call (the CLI normalises its own buffer in place). Skip the
     * clear in that case; the final NUL below is enough. */
    if (src != dst) dst[0] = '\0';
    if (!src) { dst[0] = '\0'; return 0; }

    size_t o = 0;
    int pending_space = 0;
    int wrote_any = 0;

    for (const char *p = src; *p; ++p) {
        const unsigned char c = (unsigned char)*p;

        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (wrote_any) pending_space = 1;
            continue;
        }

        if (pending_space) {
            const int before_punct =
                (c == '.' || c == ',' || c == ';' || c == ':' || c == '!' ||
                 c == '?' || c == ')' || c == ']' || c == '}' || c == '"' ||
                 c == '\'' || c == '%');
            if (!before_punct && o + 1 < cap) dst[o++] = ' ';
            pending_space = 0;
        }

        if (o + 1 < cap) {
            dst[o++] = (char)c;
            wrote_any = 1;
        } else {
            break;
        }
    }
    dst[o] = '\0';
    return o;
}

/* Annotations the model emits instead of a transcript. Compared case-
 * insensitively after the delimiters are stripped, so "[Música]", "(music)"
 * and "[ MUSIC ]" all match. */
static const char *k_noise[] = {
    "music", "musica", "música", "applause", "aplausos", "aplauso",
    "laughter", "risas", "risa", "silence", "silencio", "noise", "ruido",
    "inaudible", "indistinct", "breathing", "respiracion", "respiración",
    "coughing", "static", "background noise",
    "subtitle", "subtitulos", "subtítulos", "subtitulado por amara org",
    "gracias por ver el video", "thanks for watching",
};

int olas_writer_is_meaningful(const char *text) {
    if (!text) return 0;

    char buf[512];
    olas_strlcpy(buf, text, sizeof buf);
    char *t = olas_trim(buf);
    if (!*t) return 0;

    size_t n = strlen(t);
    if (n < 2) return 0;

    /* Strip a matched pair of surrounding delimiters. If the closing
     * delimiter is missing this is probably real text, not an annotation. */
    size_t a = 0, b = n;
    const char open_c = t[0];
    char close_c = '\0';
    if      (open_c == '[') close_c = ']';
    else if (open_c == '(') close_c = ')';
    else if (open_c == '{') close_c = '}';
    else if (open_c == '"') close_c = '"';
    else if (open_c == '*') close_c = '*';

    if (close_c) {
        if (n >= 2 && t[n - 1] == close_c) {
            a = 1;
            b = n - 1;
        } else {
            return 1;
        }
    }

    char inner[512];
    const size_t m = b > a ? b - a : 0;
    if (m == 0) return 0;
    if (m >= sizeof inner) return 1;
    memcpy(inner, t + a, m);
    inner[m] = '\0';

    char *ti = olas_trim(inner);
    if (!*ti) return 0;

    for (size_t i = 0; i < sizeof k_noise / sizeof k_noise[0]; ++i)
        if (olas_str_ieq(ti, k_noise[i])) return 0;

    /* A line with no letters or digits is punctuation/symbols only. */
    int has_alnum = 0;
    for (const char *p = ti; *p; ++p) {
        if (isalnum((unsigned char)*p)) { has_alnum = 1; break; }
    }
    return has_alnum;
}

/* ==========================================================================
 * Spoken numbers -> numerals
 * ==========================================================================
 *
 * Two shapes get converted, and they combine differently:
 *
 *   DIGIT STRING  every word is a bare digit ("six nine two", "cero siete").
 *                 Concatenated, and leading zeros are kept: 692, 07.
 *
 *   NUMBER        a teen, tens or scale word appears ("twenty five",
 *                 "cuarenta seis", "one hundred twenty five"). Accumulated
 *                 arithmetically: 25, 46, 125.
 *
 * A digit following a NUMBER word is ambiguous. "cuarenta seis" is 46 (a
 * number), but in "cuarenta, seis, cinco, seis, tres" the speaker is reading a
 * postcode digit by digit and means 46563. The distinguisher is the COMMA: a
 * number word followed by a comma and more digits is a list of digits, so the
 * rest of the run is concatenated. Without the comma it is a number.
 *
 * That rule was added after a real transcript read "Ah, 40 seis, cinco, seis,
 * tres." for the Spanish zip code 46563.
 */

typedef struct { const char *word; char digit; } digit_word;

static const digit_word k_digits[] = {
    /* English */
    {"zero", '0'}, {"one", '1'}, {"two", '2'}, {"three", '3'}, {"four", '4'},
    {"five", '5'}, {"six", '6'}, {"seven", '7'}, {"eight", '8'}, {"nine", '9'},
    {"oh", '0'}, {"o", '0'},
    /* Spanish */
    {"cero", '0'}, {"uno", '1'}, {"dos", '2'}, {"tres", '3'}, {"cuatro", '4'},
    {"cinco", '5'}, {"seis", '6'}, {"siete", '7'}, {"ocho", '8'}, {"nueve", '9'},
};

typedef struct { const char *word; int value; int is_scale; } num_word;

/* ------------------------------------------------------------- ordinals ---
 *
 * "fourth" -> "4th", "twenty first" -> "21st", "cuarto" -> "4.º".
 *
 * Deliberately a SUFFIX rule plus a short irregular table, not a full ordinal
 * word list. English ordinals are regular above "third": take the cardinal and
 * add -th (four->fourth, six->sixth, twenty->twentieth). Spanish has only
 * first..tenth as single words and then reuses the cardinal (décimo primero),
 * so a table of ten covers it.
 *
 * The irregular English set is first/second/third, which are stored with their
 * cardinal value so "twenty first" composes: the run totals 21, then the
 * ordinal flag turns it into 21st.
 */
typedef struct { const char *word; int value; char suffix[4]; } ord_word;

static const ord_word k_ordinals[] = {
    /* English irregulars: cardinal value + the suffix to print. */
    {"first",   1, "st"}, {"second",  2, "nd"}, {"third",   3, "rd"},
    {"fifth",   5, "th"}, {"eighth",  8, "th"}, {"ninth",   9, "th"},
    {"twelfth", 12, "th"},
    /* Spanish: only 1-10 are single words; beyond that Spanish uses the
     * cardinal (décimo primero), so ten entries is the whole language. */
    {"primero",  1, ".\xc2\xba"}, {"primera",  1, ".\xc2\xba"},
    {"segundo",  2, ".\xc2\xba"}, {"segunda",  2, ".\xc2\xba"},
    {"tercero",  3, ".\xc2\xba"}, {"tercera",  3, ".\xc2\xba"},
    {"cuarto",   4, ".\xc2\xba"}, {"cuarta",   4, ".\xc2\xba"},
    {"quinto",   5, ".\xc2\xba"}, {"quinta",   5, ".\xc2\xba"},
    {"sexto",    6, ".\xc2\xba"}, {"sexta",    6, ".\xc2\xba"},
    {"septimo",  7, ".\xc2\xba"}, {"s\xc3\xa9" "ptimo",  7, ".\xc2\xba"},
    {"s\xc3\xa9" "ptima", 7, ".\xc2\xba"},
    {"octavo",   8, ".\xc2\xba"}, {"octava",   8, ".\xc2\xba"},
    {"noveno",   9, ".\xc2\xba"}, {"novena",   9, ".\xc2\xba"},
    {"decimo",  10, ".\xc2\xba"}, {"d\xc3\xa9" "cimo",  10, ".\xc2\xba"},
    {"d\xc3\xa9" "cima", 10, ".\xc2\xba"},
};

/* English ordinal SUFFIX: "-th" on a cardinal (fourth, sixth, twentieth).
 * Returns the cardinal length (the ordinal is the cardinal + "th"), or 0 if
 * this word does not look like one. Only used when the run already found a
 * number, so "health" and "month" are never considered. */
static size_t cardinal_from_th_suffix(const char *w, size_t len) {
    if (len < 3) return 0;
    if (w[len - 2] != 't' || w[len - 1] != 'h') return 0;
    return len - 2;
}

static const num_word k_numbers[] = {
    /* English teens and tens */
    {"ten", 10, 0}, {"eleven", 11, 0}, {"twelve", 12, 0}, {"thirteen", 13, 0},
    {"fourteen", 14, 0}, {"fifteen", 15, 0}, {"sixteen", 16, 0},
    {"seventeen", 17, 0}, {"eighteen", 18, 0}, {"nineteen", 19, 0},
    {"twenty", 20, 0}, {"thirty", 30, 0}, {"forty", 40, 0}, {"fifty", 50, 0},
    {"sixty", 60, 0}, {"seventy", 70, 0}, {"eighty", 80, 0}, {"ninety", 90, 0},
    {"hundred", 100, 1}, {"thousand", 1000, 1}, {"million", 1000000, 1},
    /* "one hundred and twenty five" ("and" is idiomatic British/Commonwealth
     * and common in ASR output). Value 0 + scale 1 makes it a no-op in the
     * accumulator, so it joins the run without changing the total. */
    {"and", 0, 1},
    /* Spanish teens, tens and scales */
    {"diez", 10, 0}, {"once", 11, 0}, {"doce", 12, 0}, {"trece", 13, 0},
    {"catorce", 14, 0}, {"quince", 15, 0}, {"dieciseis", 16, 0},
    {"dieciséis", 16, 0}, {"diecisiete", 17, 0}, {"dieciocho", 18, 0},
    {"diecinueve", 19, 0}, {"veinte", 20, 0}, {"veintiuno", 21, 0},
    {"veintidos", 22, 0}, {"veintidós", 22, 0}, {"veintitres", 23, 0},
    {"veintitrés", 23, 0}, {"veinticuatro", 24, 0}, {"veinticinco", 25, 0},
    {"veintiseis", 26, 0}, {"veintiséis", 26, 0}, {"veintisiete", 27, 0},
    {"veintiocho", 28, 0}, {"veintinueve", 29, 0},
    {"treinta", 30, 0}, {"cuarenta", 40, 0}, {"cincuenta", 50, 0},
    {"sesenta", 60, 0}, {"setenta", 70, 0}, {"ochenta", 80, 0},
    {"noventa", 90, 0}, {"cien", 100, 1}, {"ciento", 100, 1},
    /* Spanish hundreds are single words and never take a following unit:
     * "doscientos" is 200, "doscientos treinta" is 230. They are values
     * (kind 2), not scales. Without these "mil doscientos" printed
     * "1000 doscientos" and "mil quinientos" printed "1000 quinientos". */
    {"doscientos", 200, 0}, {"doscientas", 200, 0},
    {"trescientos", 300, 0}, {"trescientas", 300, 0},
    {"cuatrocientos", 400, 0}, {"cuatrocientas", 400, 0},
    {"quinientos", 500, 0}, {"quinientas", 500, 0},
    {"seiscientos", 600, 0}, {"seiscientas", 600, 0},
    {"setecientos", 700, 0}, {"setecientas", 700, 0},
    {"ochocientos", 800, 0}, {"ochocientas", 800, 0},
    {"novecientos", 900, 0}, {"novecientas", 900, 0},
    {"mil", 1000, 1}, {"millon", 1000000, 1}, {"millón", 1000000, 1},
};

static int word_eq(const char *w, size_t len, const char *lit) {
    const size_t n = strlen(lit);
    if (n != len) return 0;
    for (size_t i = 0; i < len; ++i) {
        char a = w[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (a != lit[i]) return 0;
    }
    return 1;
}

/* Kind: 0 = not a number word, 1 = bare digit, 2 = teen/tens, 3 = scale. */
/* Returns the ordinal suffix ("st"/"nd"/"rd"/"th"/".\xc2\xba") when the word is
 * an ordinal, or NULL. `*val`/`*kind` are filled for the cardinal value so the
 * run accumulates normally ("twenty first" totals 21), and the caller appends
 * the suffix at emit time. */
static const char *try_ordinal(const char *w, size_t len, int *val, int *kind) {
    for (size_t i = 0; i < sizeof k_ordinals / sizeof k_ordinals[0]; ++i) {
        if (word_eq(w, len, k_ordinals[i].word)) {
            *val  = k_ordinals[i].value;
            *kind = (k_ordinals[i].value < 10) ? 1 : 2;
            return k_ordinals[i].suffix;
        }
    }
    /* Regular English "-th": fourth, sixth, seventh, tenth, thirteenth,
     * twentieth, hundredth. The stem must itself be a cardinal, which is what
     * rejects "health", "month" and "earth". */
    const size_t stem = cardinal_from_th_suffix(w, len);
    if (stem >= 3) {
        int v = 0, k = 0;
        for (size_t i = 0; i < sizeof k_numbers / sizeof k_numbers[0]; ++i) {
            if (word_eq(w, stem, k_numbers[i].word)) {
                v = k_numbers[i].value;
                k = k_numbers[i].is_scale ? 3 : 2;
                break;
            }
        }
        if (k == 0) {
            for (size_t i = 0; i < sizeof k_digits / sizeof k_digits[0]; ++i) {
                if (word_eq(w, stem, k_digits[i].word)) {
                    v = k_digits[i].digit - '0';
                    k = 1;
                    break;
                }
            }
        }
        if (k != 0) { *val = v; *kind = k; return "th"; }
    }
    return NULL;
}

/* `ord_suffix`, when non-NULL, is set to an allocated-safe static suffix if
 * this word is an ordinal. */
static void try_number(const char *w, size_t len, int *val, int *kind,
                       const char **ord_suffix) {
    *kind = 0;
    /* *val must be cleared too: every caller reuses one `v` across words, and
     * "mil y doscientos" read "doscientos" with v still 1000 from "mil",
     * which made the article guard and the gap rules fire on the wrong word. */
    *val = 0;
    if (ord_suffix) *ord_suffix = NULL;
    if (len == 0 || len > 16) return;

    if (ord_suffix) {
        const char *sfx = try_ordinal(w, len, val, kind);
        if (sfx) { *ord_suffix = sfx; return; }
    }

    /* A LITERAL digit run ("1000", "2025"). The ASR mixes numerals and words
     * in one breath, so these have to be tokens or they split the run. */
    {
        int all_digit = 1;
        for (size_t i = 0; i < len; ++i)
            if (w[i] < '0' || w[i] > '9') { all_digit = 0; break; }
        if (all_digit) {
            /* Leading zeros are the whole value of a phone code ("007"), so
             * remember them: the count is how "cero cero siete" -> 007 but
             * "35 007" -> 35007. */
            int zeros = 0;
            while (zeros < (int)len && w[zeros] == '0') ++zeros;
            if (zeros == (int)len) zeros = (int)len;   /* "000" itself */
            long long v = 0;
            for (size_t i = 0; i < len; ++i) {
                v = v * 10 + (w[i] - '0');
                if (v > 2000000000LL) { v = 2000000000LL; break; }
            }
            *val  = (int)v;
            if (zeros > 0) *kind = 5;                  /* literal with leading zeros */
            else           *kind = 4;
            return;
        }
    }

    for (size_t i = 0; i < sizeof k_digits / sizeof k_digits[0]; ++i) {
        if (word_eq(w, len, k_digits[i].word)) { *val = k_digits[i].digit - '0'; *kind = 1; return; }
    }
    for (size_t i = 0; i < sizeof k_numbers / sizeof k_numbers[0]; ++i) {
        if (word_eq(w, len, k_numbers[i].word)) {
            *val = k_numbers[i].value;
            *kind = k_numbers[i].is_scale ? 3 : 2;
            return;
        }
    }
}

static int is_word_char(unsigned char c) {
    return (c == 0x5F) || (c >= 0x30 && c <= 0x39) ||
           (c >= 0x41 && c <= 0x5A) || (c >= 0x61 && c <= 0x7A) ||
           (c >= 0x80);
}

/* ---------------------------------------------------------------------------
 * Spoken numbers -> numerals
 * ---------------------------------------------------------------------------
 *
 * Three previous versions tried to decide the shape of a number WHILE scanning
 * it, and each one traded one bug for another: "twenty five" -> 205,
 * "cuarenta y cinco" -> "40y cinco", "noventa y nueve y seis" -> 105, then a
 * lost "y", then a lost space. The lesson is in the ordering, so this version
 * does it in three separate passes:
 *
 *   1. TOKENISE  a flat list of number words, each carrying the separator text
 *                that appeared before it.
 *   2. DECIDE    the shape from the whole list, never from partial state.
 *   3. EMIT      the number, then RESUME AT A RECORDED SOURCE OFFSET.
 *
 * Pass 3 is the one that kept breaking. After copying a number, resuming at a
 * pointer derived from already-moved scans meant the separator that ended the
 * run was either invented, dropped, or glued onto the next word. Recording the
 * exact offset of the separator and resuming there makes every character that
 * is NOT part of a number get copied through byte-for-byte.
 */

/* kind: 0 unused, 1 bare digit word, 2 teen/tens, 3 scale, 4 LITERAL digits.
 *
 * Kind 4 exists because the ASR does not always spell numbers out: a real
 * transcript contains "ese 1000 doscientos dólares", where the thousand was
 * emitted as digits and the hundreds as words. Treating a literal digit run as
 * a real token lets it join the same run, which is what makes
 * "1000 doscientos" -> 1200 and "1000 y doscientos" -> 1200, exactly as
 * "one thousand and two hundred" -> 1200 in English. */
/* gap_y:     an "y" was consumed between this token and the previous one.
 * gap_plus:  this token is ADDED to the previous total rather than
 *            multiplying into it - "dos mil doscientos" (2400, a spoken
 *            number) versus "mil y doscientos" (1200, an addition, and in
 *            "mil y un intentos" literally "a thousand and one"). Written as
 *            one flag because the second token in either shape is a value,
 *            never a scale. */
typedef struct {
    int kind, value, gap_comma, gap_y, gap_plus;
    int digit_len;            /* width of a LITERAL digit run, else 0 */
    const char *ord;
} num_tok;

/* The TAIL of a Spanish hundreds word, with the multiplier lost.
 *
 * When the segmenter cuts mid-number-phrase the decoder can start a segment on
 * "cientos" - the remains of "novecientos"/"doscientos". That is not a number
 * (it carries no multiplier) but it IS half of one, so a run must not start
 * after it: converting only the tail produced "cientos 93" for "cientos
 * noventa y tres", which is worse than leaving the words alone because it
 * turns a legible phrase into a mangled one. The written form a human would
 * want ("novecientos noventa y tres") is unrecoverable - the "nove" is in the
 * PREVIOUS segment - so the honest output is to convert nothing.
 *
 * Deliberately a handful of exact spells plus the regular "ientos" ending:
 * "ciento"/"cien" the real words are NOT blockers, they are valid numbers. */
static int is_orphan_hundreds_tail(const char *w, size_t len) {
    static const char *const tails[] = { "cientos", "cientas" };
    for (size_t i = 0; i < sizeof tails / sizeof tails[0]; ++i)
        if (word_eq(w, len, tails[i])) return 1;
    return 0;
}

/* Spanish units, deliberately NOT in k_numbers.
 *
 * "dos", "seis", "un" are ordinary words ("un momento", "dos veces", "seis
 * personas") and putting them in the global table turned "un momento" into
 * "1 momento". They are only numbers when a tens word precedes them, which is
 * where Spanish writes a value with "y" - one word or two: "noventa y seis",
 * "treinta y dos". The values are identical to k_digits; the point of a
 * separate table is that nothing outside that context can see them. */
static int try_spanish_unit(const char *w, size_t len) {
    /* Values, not ASCII digits - digit_word's field holds '0'..'9'. */
    static const num_word units[] = {
        {"un", 1, 0}, {"uno", 1, 0}, {"una", 1, 0},
        {"dos", 2, 0}, {"tres", 3, 0}, {"cuatro", 4, 0}, {"cinco", 5, 0},
        {"seis", 6, 0}, {"siete", 7, 0}, {"ocho", 8, 0}, {"nueve", 9, 0},
    };
    for (size_t i = 0; i < sizeof units / sizeof units[0]; ++i)
        if (word_eq(w, len, units[i].word)) return units[i].value;
    return -1;
}

/* Advance over spaces/commas/hyphens and, when a number word follows, a Spanish
 * "y". Returns the offset of the next word character.
 *
 * The "y" is consumed except after a DECIMAL SCALE, which is where it flips
 * meaning: "mil y doscientos" is 1000 PLUS 200 ("mil y un intentos"), not
 * 1000 times something. The y is left in place there and the accumulate branch
 * adds the second number to the total. */
static size_t scan_gap(const char *s, size_t i, int *comma, int *y) {
    *comma = 0;
    *y = 0;

    for (;;) {
        while (s[i] == ' ' || s[i] == ',' || s[i] == '-') {
            if (s[i] == ',') *comma = 1;
            ++i;
        }
        /* "cuarenta y cinco": the y joins tens to units, and after a decimal
         * scale it means PLUS ("mil y doscientos"). Either way it is part of
         * the number, so it is consumed; what it MEANS is recorded separately
         * so the accumulate step can add instead of multiply. Only consume it
         * when a number word follows, so "tu y yo" survives. */
        /* `pos` is the offset just past the last word, so the gap usually
         * STARTS on the separator: "mil |y| doscientos". Requiring i > start
         * meant a y in the first gap position was never consumed, so
         * "mil y doscientos" ended the run at "mil". */
        if (s[i] == 'y' || s[i] == 'Y') {
            size_t j = i + 1;
            while (s[j] == ' ') ++j;
            size_t k = j;
            while (is_word_char((unsigned char)s[k])) ++k;
            int v = 0, kind = 0;
            const char *ord = NULL;
            if (k > j) try_number(s + j, k - j, &v, &kind, &ord);
            /* "noventa y seis": the unit after "y" is only a number because
             * of the y, so it is not visible to try_number. */
            if (kind == 0 && k > j && try_spanish_unit(s + j, k - j) >= 0)
                kind = 1;
            if (kind != 0) { *y = 1; i = j; continue; }
        }
        break;
    }
    return i;
}

/* Is the last accepted token a DECIMAL scale (1000+)? That is the only
 * construct where a following "y" means PLUS rather than joins-units. */
static int last_is_decimal_scale(const num_tok *t, int nt) {
    return nt > 0 && t[nt - 1].kind == 3 && t[nt - 1].value >= 1000;
}

/* Hand the word immediately before offset `ws` to `pred`. Returns 0 when there
 * is no preceding word (start of line). */
static int word_before(const char *src, size_t ws,
                       int (*pred)(const char *, size_t)) {
    size_t b = ws;
    while (b > 0 && (src[b - 1] == ' ' || src[b - 1] == '\t')) --b;
    size_t e = b;
    while (e > 0 && is_word_char((unsigned char)src[e - 1])) --e;
    if (e >= b) return 0;
    return pred(src + e, b - e);
}

static int is_article(const char *w, size_t len) {
    return word_eq(w, len, "a") || word_eq(w, len, "an");
}

static int is_spanish_article(const char *w, size_t len) {
    return word_eq(w, len, "un") || word_eq(w, len, "una");
}

/* True when the word immediately before offset `ws` is the English article
 * "a"/"an" or, when keep_un is set, the Spanish "un"/"una". A scale word
 * preceded by an article is idiom, not a quantity: "a thousand times",
 * "un millón de personas". "uno" is NOT an article - it always counts. */
static int article_before_a_scale(const char *src, size_t ws, int keep_un) {
    if (word_before(src, ws, is_article)) return 1;
    return keep_un && word_before(src, ws, is_spanish_article);
}

static size_t olas_writer_digits_env(const char *src, char *dst, size_t cap,
                                     int keep_un) {
    if (!dst || cap == 0) return 0;
    dst[0] = '\0';
    if (!src) return 0;

    const size_t n = strlen(src);
    size_t o = 0, i = 0;

    while (i < n) {
        /* Only begin a number at a word boundary. */
        if (!is_word_char((unsigned char)src[i]) ||
            (i > 0 && is_word_char((unsigned char)src[i - 1]))) {
            if (o + 1 < cap) dst[o++] = src[i];
            ++i;
            continue;
        }

        /* --- 1. tokenise ------------------------------------------------- */
        num_tok t[32];
        int     nt = 0;
        size_t  pos = i;

        for (;;) {
            int comma = 0, y = 0;
            /* Is the last accepted token a decimal scale (1000+)? In that
             * position a consumed "y" means PLUS: "mil y doscientos". */
            int after_scale = last_is_decimal_scale(t, nt);
            const size_t ws = (pos == i) ? pos
                                         : scan_gap(src, pos, &comma, &y);
            size_t we = ws;
            while (we < n && is_word_char((unsigned char)src[we])) ++we;
            if (we == ws) break;

            int v = 0, kind = 0;
            const char *ord = NULL;
            try_number(src + ws, we - ws, &v, &kind, &ord);

            /* A LITERAL digit run only joins a run that is otherwise made of
             * number WORDS ("1000 doscientos" is 1200). Two literals side by
             * side are two numbers: "007 1200" must not become 0071200, and
             * finishing on a literal ("dos mil 2025") is two quantities, not
             * one. "dos mil y un intentos" proves the addition case is the
             * y-connected one only. */
            if ((kind == 4 || kind == 5) && nt > 0) {
                int words_only = 1;
                for (int k = 0; k < nt; ++k)
                    if (t[k].kind == 4 || t[k].kind == 5) words_only = 0;
                if (!words_only) break;
            }

            if (kind == 0 && nt > 0) {
                /* A Spanish unit continues a tens word ("noventa seis" is the
                 * same 96 as "noventa y seis") or a decimal scale after "y"
                 * ("mil y un intentos" is 1001). Nothing else makes a unit a
                 * number, which is what keeps "un momento" a phrase. */
                const int prev_tens = (t[nt - 1].kind == 2) &&
                                      (t[nt - 1].value >= 20) &&
                                      (t[nt - 1].value % 10 == 0);
                if (prev_tens || (y && after_scale)) {
                    const int u = try_spanish_unit(src + ws, we - ws);
                    if (u >= 0) {
                        v = u; kind = 1;
                        /* "mil y UN intentos" is 1001: the connector must
                         * reach the gap_plus flag, so this token is added to
                         * the thousand instead of multiplying into it. */
                        if (y) after_scale = 1;
                    }
                }
            }
            if (kind == 0) break;

            /* An ORPHANED hundreds tail must not start a run.
             *
             * "cientos noventa y tres" (a segment cut mid-number) would
             * otherwise convert its tail to "cientos 93" - legible input made
             * worse. The word before the run's first token decides: if it is
             * "cientos"/"cientas" the phrase belongs to a number whose
             * multiplier is in the PREVIOUS segment, so leave all of it as
             * words. Only checked at nt==0 because inside a run the token
             * stream is already number words.
             *
             * Measured: "cientos 93" was the reported bug from a real
             * transcript, where "novecientos" had been split across two
             * segments by the 2.5 s force-cut. */
            if (nt == 0 && word_before(src, ws, is_orphan_hundreds_tail))
                break;

            const int digit_len = (kind == 4 || kind == 5) ? (int)(we - ws) : 0;

            /* A "y" only continues the number between tens and units.
             * "noventa y nueve y seis" is 99 and 6, not 105.
             *
             * When it does NOT continue, the run still ends here - but the
             * digit after the y is a number in its own right and must be
             * converted on the next outer iteration. That happens because we
             * resume at `pos`, which is the offset just past the last word we
             * accepted, leaving " y seis" for the outer loop. */
            if (y && nt > 0) {
                const int prev_tens = (t[nt - 1].kind == 2) &&
                                      (t[nt - 1].value >= 20) &&
                                      (t[nt - 1].value % 10 == 0);
                /* A scale plus a value joined by "y" is an addition only for
                 * DECIMAL scales (1000, 1000000): "dos mil y quinientos" is
                 * 2500. "cien y veinte" is idiomatic for 120, so the normal
                 * multiply applies there (a 200-token check would also stop
                 * "doscientos y pico" from becoming 900). */
                const int prev_decimal_scale = (t[nt - 1].kind == 3) &&
                                               (t[nt - 1].value >= 1000);
                if (!((prev_tens && kind == 1) ||
                      (prev_decimal_scale &&
                       (kind == 1 || kind == 2 || kind == 3)))) break;
            }
            if (nt >= (int)(sizeof t / sizeof t[0])) break;

            /* "a hundred", "a thousand": the "a" is an article, not the
             * number 1, so a run must not START on a scale word preceded by
             * "a"/"an". Leaving it unconverted is right — "a hundred percent"
             * reads better than "a 100 percent". */
            /* Measured before this guard: "un millón" -> "un 1000000". */
            const int a_or_an = (nt == 0 && kind == 3 && v >= 100 &&
                                 article_before_a_scale(src, ws, keep_un));
            if (a_or_an) break;

            /* "and" only joins after a SCALE word. "one hundred and twenty
             * five" is 125; "between five and six" is two numbers and must
             * not collapse to 56. Same shape of rule as "y": a connector
             * continues a number only where the grammar allows one. */
            const int add_only = (kind == 3 && v == 0);
            if (add_only) {
                int has_scale = 0;
                for (int k = 0; k < nt; ++k)
                    if (t[k].kind == 3 && t[k].value >= 100) { has_scale = 1; break; }
                if (!has_scale) break;      /* leave "and ..." to the outer loop */
            }

            /* A completed NUMBER ends when an ORDINAL follows it. A number
             * is a standalone quantity (a year, a street number, a price); an
             * ordinal after it is a different number, not a continuation.
             *
             * Measured failures without this:
             *   "two zero one nine fifteenth avenue south" -> "27th avenue"
             *   "two thousand nineteen fifteenth avenue"   -> "2034th avenue"
             *     (2019 + 15 summed into 2034)
             * Both should read "2019 15th avenue south".
             *
             * Deliberately narrow: only an ORDINAL breaks. "twenty first"
             * (tens + ordinal) must still compose into 21st, and
             * "one hundred and twenty five" must still accumulate. */
            /* ...but "twenty first" MUST compose into 21st: a tens/hundred
             * word followed by an ordinal is one ordinal number. Only break
             * when the run is already a COMPLETE quantity that an ordinal
             * cannot extend - a digit run (2+ bare digits), or a scale
             * expression that already reached a value ("two thousand
             * nineteen" -> 2019). A lone tens word is not complete. */
            if (nt >= 1 && ord) {
                int digits_only = 1, has_scale = 0;
                for (int k = 0; k < nt; ++k) {
                    if (t[k].kind != 1) digits_only = 0;
                    if (t[k].kind == 3 && t[k].value >= 100) has_scale = 1;
                }
                /* compose when: one tens word (kind 2) and nothing else */
                const int lone_tens = (nt == 1 && t[0].kind == 2);
                if (!lone_tens && (digits_only || has_scale || nt >= 2)) break;
            }

            t[nt].kind      = kind;
            t[nt].value     = v;
            t[nt].ord       = ord;
            t[nt].digit_len = digit_len;
            t[nt].gap_comma = (nt == 0) ? 0 : comma;
            t[nt].gap_y     = (nt == 0) ? 0 : y;
            /* after_scale is "the previous token was a decimal scale and no
             * connector intervened", i.e. "dos mil doscientos". */
            t[nt].gap_plus  = (nt == 0) ? 0 : after_scale;
            ++nt;
            pos = we;

            /* An ordinal ends the run when more number words follow it:
             * "fourth twenty twenty five" is the 4th of 2025, not one number.
             * "twenty first" has nothing after it, so it stays a single run
             * and composes into 21st. */
            if (ord) {
                int c2 = 0, y2 = 0;
                const size_t w2 = scan_gap(src, pos, &c2, &y2);
                size_t e2 = w2;
                while (e2 < n && is_word_char((unsigned char)src[e2])) ++e2;
                if (e2 > w2) {
                    int v2 = 0, k2 = 0; const char *o2 = NULL;
                    try_number(src + w2, e2 - w2, &v2, &k2, &o2);
                    if (k2 != 0) break;
                }
            }
        }

        /* --- 2. decide --------------------------------------------------- */
        /* Drop no-op joiners ("and") before deciding the shape: they carry
         * value 0 and only exist to keep a run together ("one hundred and
         * twenty five"). Removing them here keeps every downstream branch -
         * digit-concat, comma-list, accumulate - working on real numbers. */
        {
            int w = 0;
            for (int k = 0; k < nt; ++k) {
                if (t[k].kind == 3 && t[k].value == 0) continue;   /* "and" */
                t[w++] = t[k];
            }
            nt = w;
        }

        int has_number_word = 0, comma_list = 0;
        for (int k = 0; k < nt; ++k) {
            /* kind 4/5 are a LITERAL digit run ("1000", "007"). They are
             * digits, not number words - counting them as words sent
             * "007 1000 doscientos" down the accumulate branch, which summed
             * all three tokens. */
            if (t[k].kind != 1 && t[k].kind != 4 && t[k].kind != 5)
                has_number_word = 1;
            if (t[k].gap_comma) comma_list = 1;
        }

        char   num[64];
        size_t num_len = 0;
        int    emit = 0;

        if (nt > 0) {
            if (!has_number_word) {
                /* All bare digits: concatenate, keeping leading zeros. A
                 * literal digit run is copied back with its own width
                 * ("007" stays 007) rather than shrunk to its value. */
                for (int k = 0; k < nt && num_len + 2 < sizeof num; ++k) {
                    if (t[k].kind == 5 || t[k].kind == 4) {
                        char lit[16];
                        const size_t m = (size_t)snprintf(lit, sizeof lit, "%0*d",
                                                          t[k].digit_len, t[k].value);
                        for (size_t q = 0; q < m && num_len + 1 < sizeof num; ++q)
                            num[num_len++] = lit[q];
                    } else {
                        num[num_len++] = (char)('0' + (t[k].value % 10));
                    }
                }
                /* An ordinal 1-9 is kind==1 (it IS a digit), so it arrives
                 * here rather than in the accumulate branch. "fourth" must
                 * emit 4th while "one moment" stays a word, which is why
                 * value >= 4 - first/second/third are also ordinary words. */
                const int lone_ordinal = (nt == 1 && t[0].ord && t[0].value >= 4);
                emit = (nt >= 2) || lone_ordinal;
            } else if (comma_list && nt >= 3) {
                /* A code read digit by digit. A tens word contributes only its
                 * leading digit: "cuarenta" is the 4 of 46563. */
                for (int k = 0; k < nt && num_len + 1 < sizeof num; ++k) {
                    if (t[k].kind == 1)      num[num_len++] = (char)('0' + (t[k].value % 10));
                    else if (t[k].kind == 2) num[num_len++] = (char)('0' + (t[k].value / 10));
                }
                emit = 1;
            } else {
                /* Accumulate. "one hundred twenty five" -> 125,
                 * "cuarenta y cinco" -> 45, "nineteen eighty four" -> 1984. */
                long long total = 0, cur = 0;
                int prev_scale_not_add = 0;   /* last token was 100/1000/1e6
                                               * WITHOUT a connector before
                                               * this one */
                for (int k = 0; k < nt; ++k) {
                    const int v = t[k].value;
                    if (t[k].kind == 1) {
                        /* "one oh five": a bare zero after a unit is the
                         * leading zero of the next group (105, not 16). */
                        if (v == 0 && prev_scale_not_add && cur != 0) cur *= 10;
                        else cur = (cur == 0) ? v : cur + v;
                    } else if (t[k].kind == 2) {
                        /* YEAR STYLE: two number words that each denote a
                         * group of digits are read as a year, not summed.
                         *
                         *   "nineteen eighty four" -> 1984   (19*100 + 84)
                         *   "twenty twenty five"   -> 2025   (20*100 + 25)
                         *
                         * The old rule only matched a TEEN followed by a tens
                         * word, so "twenty twenty five" came out as 45. Any
                         * first token in 10..99 followed by a second number
                         * token is year-shaped, which covers both cases. The
                         * guard nt>=2 and k==0 keeps it out of ordinary
                         * additive runs ("twenty five" -> 25 stays additive
                         * because the SECOND token is a unit, kind 1). */
                        /* YEAR STYLE: a tens word followed by a second group
                         * of digits is a year, not a sum - "nineteen eighty
                         * four" (1984), "twenty twenty five" (2025). A bare
                         * zero is the only digit that can start the second
                         * group ("twelve oh five", 12:05): "sixty five" is
                         * the unit of sixty and must stay additive. */
                        const int year = (k == 0 && v >= 10 && v < 100 && nt > 1 &&
                                          (t[1].kind == 2 ||
                                           (t[1].kind == 1 && t[1].value == 0)));
                        if (year) cur = (long long)v * 100;
                        /* A TENS word is the remainder of a preceding number,
                         * never a multiplier: "mil doscientos" is 1200 and
                         * "mil y doscientos" is 1200 too. Multiplying here is
                         * what printed "1000 doscientos" for "mil doscientos".
                         * The connector only changes what follows it ("mil y un
                         * intentos" is 1001), which gap_plus carries. At k==0
                         * there is nothing to be a remainder of, so a tens word
                         * starts the number ("twenty five", "twenty first"). */
                        else      cur += v;
                    } else {
                        prev_scale_not_add = (k > 0 && !t[k].gap_plus);
                        if (cur == 0) cur = 1;
                        if (v >= 1000) { total += cur * v; cur = 0; }
                        else           { cur *= v; }
                    }
                }
                const long long value = total + cur;
                num_len = (size_t)snprintf(num, sizeof num, "%lld", value);
                /* A lone bare digit is usually a word, not a number
                 * ("one moment"). It IS a number when it is the unit of a
                 * tens word that a "y" joined - but that case is already one
                 * token run, so here nt==1 with a bare digit stays a word. */
                emit = (nt >= 2) || (nt == 1 && t[0].kind != 1);
            }
        }

        /* --- 2b. ordinal suffix ------------------------------------------ */
        /* The FINAL token decides: "twenty first" ends in an ordinal, so the
         * whole run prints as 21st, while "first twenty" is not an ordinal
         * phrase. Only English needs a numeric suffix; the Spanish table
         * already carries its own ("4.\xc2\xba"). */
        if (emit && nt > 0 && t[nt - 1].ord) {
            const char *sfx = t[nt - 1].ord;
            while (*sfx && num_len + 1 < sizeof num) num[num_len++] = *sfx++;
        }

        /* --- 3. emit and resume ------------------------------------------ */
        if (emit && num_len > 0) {
            for (size_t k = 0; k < num_len && o + 1 < cap; ++k) dst[o++] = num[k];
            /* Resume at the exact source offset just past the last converted
             * word. Everything after that - the separator, the next word - is
             * copied by the outer loop, byte for byte. */
            i = pos;
            continue;
        }

        /* Not a number: copy this one word through untouched. */
        while (i < n && is_word_char((unsigned char)src[i])) {
            if (o + 1 < cap) dst[o++] = src[i];
            ++i;
        }
    }

    dst[o] = '\0';
    return o;
}

/* Public entry points. `keep_un` additionally treats the Spanish "un"/"una"
 * as an article that blocks a scale word, which is right when the caller
 * knows the line is Spanish; the default stays conservative so "un millón de
 * personas" is never turned into "un 1000000 de personas" by accident. */
size_t olas_writer_digits(const char *src, char *dst, size_t cap) {
    return olas_writer_digits_env(src, dst, cap, 0);
}

size_t olas_writer_digits_keep_un(const char *src, char *dst, size_t cap) {
    return olas_writer_digits_env(src, dst, cap, 1);
}
