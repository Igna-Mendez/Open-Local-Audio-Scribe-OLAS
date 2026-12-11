/* update.h — "is there a newer release?" check, shared by every platform.
 *
 * WHAT THIS IS FOR
 * ----------------
 * Compare the version this binary was built with against the newest published
 * GitHub *release*, and tell the user where to download it. Deliberately not
 * against a branch tip: a branch moves on every commit, so comparing to it
 * reports an update for work that was never published.
 *
 * THE THREE WAYS THIS GLITCHES, AND WHAT IS DONE ABOUT EACH
 * ---------------------------------------------------------
 *  1. Nagging on the current version. A tag such as "v2.0.0" is never equal to
 *     the string "2.0.0", so naive string comparison fires on the newest build
 *     and nags forever. Hence numeric comparison, with missing components
 *     treated as zero: 2.0 == 2.0.0, and 2.1 (a local build ahead of the last
 *     release) is NOT older.
 *
 *  2. Prompting when there is nothing to say. A failed request must stay
 *     silent, not pop a dialog about the network. Only an unambiguous
 *     "release is newer" sets outdated.
 *
 *  3. Prompting again after the user dismissed it. "Don't remind me" is
 *     recorded in the config against the exact version that was offered, so a
 *     LATER release still prompts. Storing a bare "don't ask" flag would
 *     silently disable update checks forever, which is worse than nagging.
 */
#ifndef OLAS2_UPDATE_H
#define OLAS2_UPDATE_H

/* C++ consumers include this header too — main_win.cpp and win32_ui.cpp are
 * C++ and call olas_update_dismissed() / olas_update_dismiss() directly. Every
 * other header in core/ and engine/ already carries this guard; this one did
 * not, so a C++ translation unit asked the linker for
 * ?olas_update_dismiss@@YAXPEBD0@Z while update.c exported the plain C symbol
 * olas_update_dismiss. GCC/Clang report that as "undefined reference"; MSVC
 * reports LNK2019 unresolved external symbol "void __cdecl
 * olas_update_dismiss(char const *,char const *)".
 *
 * It went unnoticed because it only bites where a C++ file includes this
 * header, which today means the Windows front end only. */
#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>

/* The version this binary was built with ("2.0.0"). Baked in by the build. */
const char *olas_update_local_version(void);

/* Repository to ask, as "owner/repo". Empty disables checking entirely. */
const char *olas_update_repo(void);

typedef struct {
    int  completed;        /* did the request finish at all?               */
    int  outdated;         /* is the release strictly newer?               */
    char tag[64];          /* release tag, e.g. "v2.1.0"                   */
    char url[512];         /* where to send the user                       */
    char error[256];       /* human readable; empty on success             */
} olas_update_info;

/* Blocking network request. Call from a worker thread, never the UI thread,
 * with a timeout in the low seconds. Fills `out` and always returns it:
 * failure is reported through `completed`, not a NULL return. */
olas_update_info olas_update_check(int timeout_ms);

/* Transport hook, implemented per platform in update_http_<os>.c.
 *
 * GET https://<host>/repos/<owner_repo>/releases/latest and copy the body into
 * `body`. Returns 0 on success, -1 on connection/timeout failure, -2 on any
 * other HTTP outcome. Implementations MUST NOT write more than `cap` bytes and
 * MUST always NUL-terminate.
 *
 * Only this one function differs between macOS, Linux and Windows. */
int olas_update_http_get_json(const char *host, const char *owner_repo,
                              char *body, size_t cap, int timeout_ms);

/* --- version comparison, exposed because it is the part that misbehaves --- */

/* Parse "v2.1.0", "2.1", "release-2.1-beta" into numbers. Returns the count
 * written to `out` (never more than `cap`). */
int olas_update_parse_version(const char *s, int *out, int cap);

/* 1 when `a` is strictly newer than `b`. Missing components count as 0. */
int olas_update_version_is_newer(const int *a, int na, const int *b, int nb);

/* Convenience: 1 when tag string `published` is newer than `local`.
 * Either string may be NULL or unparseable, in which case it returns 0
 * (stay quiet rather than guess). */
int olas_update_is_newer_str(const char *published, const char *local);

/* Where olas2.conf lives, for the dismiss state. Platform-specific (see
 * update_http_<platform>.c). Returns 0 if it cannot be determined. */
int olas_update_config_path(char *out, size_t cap);

/* --- dismiss state ------------------------------------------------------- */

/* 1 when the user already chose "don't remind me" for exactly `tag`. */
int olas_update_dismissed(const char *tag);

/* Record "don't remind me" for `tag` in the config file at `cfg_path`. */
void olas_update_dismiss(const char *cfg_path, const char *tag);

#ifdef __cplusplus
}
#endif

#endif /* OLAS2_UPDATE_H */
