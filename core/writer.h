/* writer.h — text post-processing for transcript lines.
 *
 * Deliberately tiny and rule-based. The temptation is to "clean up" ASR output
 * aggressively; every transformation risks changing words, and OLAS's stated
 * design goal is accuracy ("where a trade-off exists between staying current
 * and keeping every word, this program keeps the word"). So:
 *
 *   * trim, collapse runs of whitespace
 *   * drop a leading space before punctuation
 *   * fix the space-before-punctuation artefact BPE tokenizers emit
 *   * do NOT "correct" capitalisation, numbers, or spelling
 */
#ifndef OLAS2_WRITER_H
#define OLAS2_WRITER_H

#include <stddef.h>

/* extern "C": keeps symbols unmangled for the Win32 C++ front end. */
#ifdef __cplusplus
extern "C" {
#endif


/* Normalise into dst (capacity cap). Returns strlen(dst). Safe to pass the
 * same buffer as src (operates in place when dst == src). */
size_t olas_writer_normalize(const char *src, char *dst, size_t cap);

/* True if the text is worth emitting: non-empty after normalisation and not a
 * known non-speech annotation the model emits for silence/music.
 *
 * Parakeet was trained with 36,000 h of non-speech audio mapped to the empty
 * string specifically to suppress this, but a bracketed annotation ("[Música]"
 * in Spanish, "[Music]" in English) still escapes occasionally, and OLAS 1.1's
 * own logs show exactly that artefact. Filtering it is cheaper than teaching
 * users to ignore it. */
int olas_writer_is_meaningful(const char *text);

/* Rewrite spelled-out numbers as numerals.
 *
 *   "six nine two"          -> "692"      (digit strings, leading zeros kept)
 *   "twenty five"           -> "25"       (number words)
 *   "one hundred and twenty five" -> "125"
 *   "mil doscientos"        -> "1200"     (Spanish hundreds)
 *   "noventa y seis"        -> "96"
 *   "ese 1000 doscientos"   -> "ese 1200" (ASR mixing digits and words)
 *   "twenty first"          -> "21st"     (ordinals)
 *   "cuarenta seis, cinco"  -> "46563"    (a code read with commas)
 *
 * Everything else is copied through byte for byte. A run must be at least two
 * tokens: a lone "one" is a word, and turning it into "1" would mangle normal
 * speech. English and Spanish are both supported; other languages may see
 * their numbers left as words, which is the intended failure mode.
 *
 * Writes into dst (capacity cap). Returns strlen(dst). */
size_t olas_writer_digits(const char *src, char *dst, size_t cap);

/* Same as olas_writer_digits, but also treats the Spanish article "un"/"una"
 * as a non-number in front of a scale word, so "un millón de personas" stays
 * words. Use it when the line is known to be Spanish. */
size_t olas_writer_digits_keep_un(const char *src, char *dst, size_t cap);



#ifdef __cplusplus
}
#endif
#endif /* OLAS2_WRITER_H */
