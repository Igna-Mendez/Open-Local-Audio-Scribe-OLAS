/* update_http_win.c — HTTPS transport for the update check, Windows.
 *
 * Uses WinHTTP, which ships with Windows: no libcurl, no OpenSSL, no extra
 * DLL to distribute. The project is already Win32-only on this side, so this
 * adds no new dependency.
 *
 * Fails quietly on any error (see rule 2 in update.h): a failed check must
 * never produce a prompt.
 */
#define WIN32_LEAN_AND_MEAN

#include "update.h"
#include "util.h"

#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <string.h>

/* Wide-string helper: WinHTTP is natively UTF-16. */
static void to_wide(const char *src, wchar_t *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = L'\0';
    if (!src) return;
    MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, (int)cap);
}

int olas_update_config_path(char *out, size_t cap) {
    if (!out || cap < 2) return 0;

    /* %APPDATA%\olas2\olas2.conf — the same file the options bar writes. */
    char appdata[MAX_PATH];
    const DWORD n = GetEnvironmentVariableA("APPDATA", appdata, sizeof appdata);
    if (n == 0 || n >= sizeof appdata) return 0;

    const int w = snprintf(out, cap, "%s\\olas2\\olas2.conf", appdata);
    if (w <= 0 || (size_t)w >= cap) return 0;

    /* Ensure the directory exists; CreateFile does not. */
    char dir[MAX_PATH];
    snprintf(dir, sizeof dir, "%s\\olas2", appdata);
    CreateDirectoryA(dir, NULL);
    return 1;
}

int olas_update_http_get_json(const char *host, const char *owner_repo,
                              char *body, size_t cap, int timeout_ms) {
    if (!host || !owner_repo || !body || cap == 0) return -1;
    body[0] = '\0';

    wchar_t whost[256], wpath[768];
    to_wide(host, whost, 256);
    {
        char path[768];
        const int n = snprintf(path, sizeof path, "/repos/%s/releases/latest",
                               owner_repo);
        if (n <= 0 || (size_t)n >= sizeof path) return -1;
        to_wide(path, wpath, 768);
    }

    const int to = timeout_ms > 0 ? timeout_ms : 5000;
    int result = -1;

    HINTERNET session = WinHttpOpen(L"olas2-update-check/2.0",
                                    WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return -1;

    WinHttpSetTimeouts(session, to, to, to, to);

    HINTERNET conn = WinHttpConnect(session, whost,
                                    INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!conn) { WinHttpCloseHandle(session); return -1; }

    /* GitHub returns 404 when there are no releases yet; that is "nothing to
     * report", not an error the user should see. WINHTTP_FLAG_SECURE is
     * mandatory here: the API is HTTPS-only. */
    HINTERNET req = WinHttpOpenRequest(conn, L"GET", wpath, NULL,
                                       WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES,
                                       WINHTTP_FLAG_SECURE);
    if (!req) {
        WinHttpCloseHandle(conn);
        WinHttpCloseHandle(session);
        return -1;
    }

    /* GitHub rejects requests with no User-Agent. */
    WinHttpAddRequestHeaders(req, L"Accept: application/vnd.github+json",
                             (DWORD)-1L,
                             WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);

    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, NULL)) {
        goto done;
    }

    DWORD status = 0, len = sizeof status;
    if (!WinHttpQueryHeaders(req,
                             WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &len,
                             WINHTTP_NO_HEADER_INDEX)) {
        goto done;
    }
    if (status != 200) { result = -2; goto done; }

    size_t got = 0;
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;

        size_t room = cap - 1 - got;
        if (room == 0) break;
        DWORD take = (avail < room) ? avail : (DWORD)room;

        DWORD read = 0;
        if (!WinHttpReadData(req, body + got, take, &read) || read == 0) break;
        got += read;
    }
    body[got] = '\0';
    result = (got > 0) ? 0 : -2;

done:
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return result;
}
