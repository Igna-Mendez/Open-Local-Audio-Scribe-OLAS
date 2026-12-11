/* update_http_posix.c — HTTPS transport for the update check, Linux (and any
 * POSIX host with curl).
 *
 * Shells out to curl rather than linking libcurl: the update check is one GET,
 * one time, on a worker thread, and adding a library dependency to a
 * self-contained build for it is a poor trade. curl is present on every
 * desktop distribution.
 *
 * If curl is missing the check simply fails quietly — see rule 2 in update.h:
 * a failed check must never look like a prompt.
 */
#define _POSIX_C_SOURCE 200809L

#include "update.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int olas_update_config_path(char *out, size_t cap) {
    if (!out || cap < 2) return 0;

    /* XDG first, then the historical dotfile location. Same file the options
     * bar writes, so a dismissal is picked up by the running build. */
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (!home || !home[0]) return 0;

    int n;
    if (xdg && xdg[0])
        n = snprintf(out, cap, "%s/olas2/olas2.conf", xdg);
    else
        n = snprintf(out, cap, "%s/.config/olas2/olas2.conf", home);

    if (n <= 0 || (size_t)n >= cap) return 0;
    return 1;
}

int olas_update_http_get_json(const char *host, const char *owner_repo,
                              char *body, size_t cap, int timeout_ms) {
    if (!host || !owner_repo || !body || cap == 0) return -1;
    body[0] = '\0';

    /* `--max-time` bounds the WHOLE transfer, not just connect: a stalled TLS
     * handshake or a slow trickle must not pin the worker thread. `-f` turns
     * any HTTP >= 400 into a non-zero exit instead of writing an error page
     * into `body`, where the JSON scraper would then read garbage. */
    char cmd[1024];
    const int t = timeout_ms > 0 ? (timeout_ms / 1000) : 5;
    const int n = snprintf(cmd, sizeof cmd,
        "curl -sS -f --max-time %d -H 'User-Agent: olas2-update-check' "
        "-H 'Accept: application/vnd.github+json' "
        "'https://%s/repos/%s/releases/latest' 2>/dev/null",
        t > 0 ? t : 5, host, owner_repo);
    if (n <= 0 || (size_t)n >= sizeof cmd) return -1;

    FILE *p = popen(cmd, "r");
    if (!p) return -1;

    size_t got = 0;
    while (got + 1 < cap) {
        const size_t r = fread(body + got, 1, cap - 1 - got, p);
        if (r == 0) break;
        got += r;
    }
    body[got] = '\0';

    const int status = pclose(p);
    if (status != 0) return -1;          /* curl failed, or HTTP error with -f */
    if (got == 0) return -2;             /* empty body is not a release       */

    return 0;
}
