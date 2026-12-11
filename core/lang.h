/* lang.h — language identity, display tags and pane matching.
 *
 * OLAS 2 shows ONE pane, and Parakeet auto-detects the language per segment.
 * So this module answers three questions and nothing else:
 *
 *   1. given a detected Whisper/Parakeet language id or code, what is the
 *      canonical 2-letter code? ("es", "en", ...)
 *   2. what tag do we print? ISO 639-2/B three-letter ("spa", "eng") because
 *      that is what the user asked for, with the 2-letter form available.
 *   3. does a segment's language match the user's filter?
 */
#ifndef OLAS2_LANG_H
#define OLAS2_LANG_H

#include <stddef.h>
#include <stdint.h>

/* extern "C": keeps symbols unmangled for the Win32 C++ front end. */
#ifdef __cplusplus
extern "C" {
#endif


#define OLAS_LANG_CODE_MAX 8

/* Canonical record for one language. */
typedef struct {
    const char *iso1;   /* "es"   */
    const char *iso2b;  /* "spa"  (bibliographic 639-2, the printed tag) */
    const char *iso2t;  /* "spa"  (terminological; differs for ~20 langs) */
    const char *name;   /* "Spanish" */
} olas_lang_info;

/* Look up by any of iso1 / iso2b / iso2t / English name, case-insensitive.
 * Returns NULL if unknown. */
const olas_lang_info *olas_lang_find(const char *code_or_name);

/* Canonicalise an arbitrary code to its iso1 form. Writes into out (size
 * OLAS_LANG_CODE_MAX). Returns 0 on success, -1 if unknown (out gets the
 * lowercased input, truncated, so nothing downstream sees NULL). */
int olas_lang_canon(const char *code_or_name, char out[OLAS_LANG_CODE_MAX]);

/* The tag to print for a segment: iso2b if known ("spa"), otherwise the
 * canonical code, otherwise "??". Never returns NULL. */
const char *olas_lang_tag(const char *code_or_name);

/* Map a Whisper language id to iso1. Whisper's ids are positional into its
 * own 99-entry table; we resolve through whisper_lang_str() at the call site
 * and only need the string form here, so this takes a code, not an id. */
int olas_lang_equals(const char *a, const char *b);

/* True if `code` is in the comma-separated allow-list `filter`.
 * An empty or NULL filter means "accept everything". */
int olas_lang_allowed(const char *filter, const char *code);

/* Is this language in Parakeet v3's set of 25 European languages?
 * Used by the planner to decide whether the Whisper fallback is needed for a
 * requested language, so we never silently produce empty output. */
int olas_lang_parakeet_supported(const char *code);

/* Iterate the full table (for --list-languages). Returns count. */
size_t olas_lang_count(void);
const olas_lang_info *olas_lang_at(size_t i);


#ifdef __cplusplus
}
#endif
#endif /* OLAS2_LANG_H */
