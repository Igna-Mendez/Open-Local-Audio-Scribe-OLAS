/* stub_update_http.c — the network transport, stubbed out for the test suite.
 *
 * The model-free tests must run with no network, no model and no sound card.
 * core/update.c references olas_update_http_get_json() and
 * olas_update_config_path(); linking the real transport would drag in curl or
 * WinHTTP for a test binary that only exercises the version comparison.
 *
 * This stub is also more honest than a silent mock: it returns "no network",
 * which is exactly what the update check must treat as "say nothing". If a
 * future test ever proves the check can prompt on a failed request, it will be
 * this file that exposes it.
 */
#include "update.h"

int olas_update_http_get_json(const char *host, const char *owner_repo,
                              char *body, size_t cap, int timeout_ms) {
    (void)host;
    (void)owner_repo;
    (void)timeout_ms;
    if (body && cap) body[0] = '\0';
    return -1;                       /* always "could not reach" */
}

int olas_update_config_path(char *out, size_t cap) {
    /* Point at a path that will not exist, so olas_update_dismissed() reads
     * defaults and never touches the developer's real config. */
    (void)out;
    (void)cap;
    return 0;
}
