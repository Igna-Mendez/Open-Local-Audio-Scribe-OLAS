#include "update_check.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include <cstdio>
#include <cstring>
#include <vector>

namespace olas {

/* ---- build-time constants (from CMake) ---- */

#ifndef OLAS_GIT_SHA
#define OLAS_GIT_SHA "unknown"
#endif
#if defined(OLAS2_GIT_SHA) && !defined(OLAS_GIT_SHA_IS_SET)
#  undef OLAS_GIT_SHA
#  define OLAS_GIT_SHA OLAS2_GIT_SHA
#  define OLAS_GIT_SHA_IS_SET 1
#endif
#ifndef OLAS_GIT_BRANCH
#define OLAS_GIT_BRANCH "unknown"
#endif
#if defined(OLAS2_GIT_BRANCH) && !defined(OLAS_GIT_BRANCH_IS_SET)
#  undef OLAS_GIT_BRANCH
#  define OLAS_GIT_BRANCH OLAS2_GIT_BRANCH
#  define OLAS_GIT_BRANCH_IS_SET 1
#endif
#ifndef OLAS_BUILD_DATE
#define OLAS_BUILD_DATE "unknown"
#endif
#if defined(OLAS2_BUILD_DATE) && !defined(OLAS_BUILD_DATE_IS_SET)
#  undef OLAS_BUILD_DATE
#  define OLAS_BUILD_DATE OLAS2_BUILD_DATE
#  define OLAS_BUILD_DATE_IS_SET 1
#endif
#ifndef OLAS_UPDATE_REPO
#define OLAS_UPDATE_REPO ""
#endif
#ifndef OLAS_VERSION
#define OLAS_VERSION ""
#endif

/* ALIASES FOR THE OLAS2 MACRO NAMES.
 *
 * This file came over from Olas-Win 1.6, where CMake passed OLAS_VERSION and
 * OLAS_UPDATE_REPO. The Olas2 CMakeLists deliberately uses the OLAS2_ prefix
 * for every definition so the two projects can never collide if they are ever
 * built in the same tree.
 *
 * Without these mappings the #ifndef fallbacks above win, OLAS_VERSION becomes
 * "" and OLAS_UPDATE_REPO becomes "" -- and the update check silently never
 * runs, while build_version() reports an empty string in the prompt. A silent
 * "feature never happens" is exactly the kind of bug that survives a release,
 * so the mapping is explicit rather than a rename in one file. */
#if defined(OLAS2_VERSION) && !defined(OLAS_VERSION_IS_SET)
#  undef OLAS_VERSION
#  define OLAS_VERSION OLAS2_VERSION
#  define OLAS_VERSION_IS_SET 1
#endif
#if defined(OLAS2_UPDATE_REPO) && !defined(OLAS_UPDATE_REPO_IS_SET)
#  undef OLAS_UPDATE_REPO
#  define OLAS_UPDATE_REPO OLAS2_UPDATE_REPO
#  define OLAS_UPDATE_REPO_IS_SET 1
#endif

const char* build_commit_sha(void) { return OLAS_GIT_SHA; }
const char* build_git_branch(void) { return OLAS_GIT_BRANCH; }
const char* build_timestamp(void)  { return OLAS_BUILD_DATE; }
const char* build_version(void)    { return OLAS_VERSION; }

/* ---- UTF-8 <-> UTF-16 ---- */

static std::wstring u8_to_w(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

/* ---- WinHTTP GET ---- */
/* Returns the response body on HTTP 200, or an empty string on any failure.
 * The error string (if `err_out` is non-null) is populated with a short
 * human-readable description. */

static std::string winhttp_get(const std::wstring& host,
                               const std::wstring& path,
                               int timeout_ms,
                               std::string* err_out)
{
    auto fail = [&](const char* msg) -> std::string {
        if (err_out) *err_out = msg;
        return {};
    };

    HINTERNET session = WinHttpOpen(
        L"OLAS-UpdateCheck/1.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return fail("WinHttpOpen failed");

    WinHttpSetTimeouts(session, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

    HINTERNET conn = WinHttpConnect(session, host.c_str(),
                                    INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!conn) {
        WinHttpCloseHandle(session);
        return fail("WinHttpConnect failed");
    }

    HINTERNET req = WinHttpOpenRequest(conn, L"GET", path.c_str(),
                                       nullptr, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES,
                                       WINHTTP_FLAG_SECURE);
    if (!req) {
        WinHttpCloseHandle(conn);
        WinHttpCloseHandle(session);
        return fail("WinHttpOpenRequest failed");
    }

    /* GitHub API requires a User-Agent; WinHTTP sends one by default, but
     * we set it explicitly so we control what shows up in their logs. */
    WinHttpAddRequestHeaders(req, L"User-Agent: OLAS-UpdateCheck/1.0\r\n",
                             (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD);
    /* Ask for the classic REST v3 API. */
    WinHttpAddRequestHeaders(req,
        L"Accept: application/vnd.github+json\r\n", (DWORD)-1L,
        WINHTTP_ADDREQ_FLAG_ADD);

    std::string result;
    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        WinHttpCloseHandle(req);
        WinHttpCloseHandle(conn);
        WinHttpCloseHandle(session);
        return fail("WinHttpSendRequest failed");
    }

    if (!WinHttpReceiveResponse(req, nullptr)) {
        WinHttpCloseHandle(req);
        WinHttpCloseHandle(conn);
        WinHttpCloseHandle(session);
        return fail("WinHttpReceiveResponse failed");
    }

    DWORD status = 0, status_sz = sizeof(status);
    WinHttpQueryHeaders(req,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz,
        WINHTTP_NO_HEADER_INDEX);

    if (status == 404) {
        WinHttpCloseHandle(req);
        WinHttpCloseHandle(conn);
        WinHttpCloseHandle(session);
        return fail("repo not found or not public");
    }
    if (status != 200) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "HTTP %lu", (unsigned long)status);
        WinHttpCloseHandle(req);
        WinHttpCloseHandle(conn);
        WinHttpCloseHandle(session);
        return fail(buf);
    }

    /* Read body in chunks. */
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
        std::vector<char> buf(avail);
        DWORD got = 0;
        if (!WinHttpReadData(req, buf.data(), avail, &got) || got == 0) break;
        result.append(buf.data(), got);
        if (result.size() > 1u * 1024 * 1024) break; /* sanity cap: 1 MB */
    }

    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);

    if (err_out) err_out->clear();
    return result;
}

/* ---- Minimal JSON string extraction ---- */
/* Looks for the first "key":"value" and returns value.  Sufficient for
 * GitHub's commits API where `sha` appears once at the top level before any
 * nested occurrences. */

static std::vector<int> parse_version(const std::string& s)
{
    std::vector<int> parts;
    size_t i = 0;

    /* Skip anything that is not a digit, so a leading "v", a leading
     * "release", or a trailing "Release" does not matter. Examples:
     *   "v1.1.0"    -> {1,1,0}
     *   "1.1Release" -> {1,1}
     *   "release0.6" -> {0,6}
     * Anything with no digits at all yields an empty vector. */
    while (i < s.size()) {
        if (s[i] >= '0' && s[i] <= '9') {
            long val = 0;
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
                val = val * 10 + (s[i] - '0');
                if (val > 1000000) val = 1000000; /* clamp, avoid overflow */
                ++i;
            }
            parts.push_back((int)val);
            /* Skip a single separator so "1.1" counts as two numbers, not
             * one run of digits. */
            if (i < s.size() && (s[i] == '.' || s[i] == '-' || s[i] == '_'))
                ++i;
        } else {
            ++i;
        }
    }
    return parts;
}

/* True when release version `a` is strictly newer than build version `b`.
 * Missing trailing components count as zero, so 1.1 == 1.1.0 and 1.1.1
 * (a local build ahead of the last release) is NOT newer. */
static bool version_is_newer(const std::vector<int>& a,
                             const std::vector<int>& b)
{
    size_t n = a.size() > b.size() ? a.size() : b.size();
    for (size_t k = 0; k < n; ++k) {
        int av = k < a.size() ? a[k] : 0;
        int bv = k < b.size() ? b[k] : 0;
        if (av != bv) return av > bv;
    }
    return false;
}

static std::string json_first_string(const std::string& json,
                                     const std::string& key)
{
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return {};

    pos += needle.size();
    while (pos < json.size() &&
           (json[pos] == ' ' || json[pos] == '\t' ||
            json[pos] == '\r' || json[pos] == '\n')) ++pos;
    if (pos >= json.size() || json[pos] != ':') return {};
    ++pos;
    while (pos < json.size() &&
           (json[pos] == ' ' || json[pos] == '\t' ||
            json[pos] == '\r' || json[pos] == '\n')) ++pos;
    if (pos >= json.size() || json[pos] != '"') return {};
    ++pos;

    size_t end = pos;
    while (end < json.size() && json[end] != '"') {
        if (json[end] == '\\' && end + 1 < json.size()) end += 2;
        else ++end;
    }
    if (end >= json.size()) return {};
    return json.substr(pos, end - pos);
}

/* ---- public API ---- */

std::string repo_web_url(const std::string& owner_repo) {
    return "https://github.com/" + owner_repo;
}

UpdateInfo check_for_updates(const std::string& owner_repo, int timeout_ms) {
    UpdateInfo info;

    /* No repo configured -> silently skip. */
    if (owner_repo.empty()) {
        info.error = "update check disabled (no repo configured)";
        return info;
    }

    /* Ask for the latest *release*, not a branch tip.  A branch tip moves on
     * every commit, so comparing against it reports an update for work that
     * was never published as a build. */
    std::wstring host = L"api.github.com";
    std::string path_utf8 = "/repos/" + owner_repo + "/releases/latest";
    std::wstring path = u8_to_w(path_utf8);

    std::string err;
    std::string body = winhttp_get(host, path, timeout_ms, &err);
    if (body.empty()) {
        info.error = err.empty() ? "empty response" : err;
        return info;
    }

    /* GitHub answers 404 with {"message":"Not Found"} when a repository has
     * no published releases.  That is not an error worth reporting. */
    if (body.find("\"message\"") != std::string::npos &&
        body.find("\"tag_name\"") == std::string::npos) {
        info.error = "no releases published";
        return info;
    }

    const std::string tag = json_first_string(body, "tag_name");
    if (tag.empty()) {
        info.error = "could not parse 'tag_name' from response";
        return info;
    }

    info.completed    = true;
    info.tag_name     = tag;
    info.release_name = json_first_string(body, "name");
    info.html_url     = json_first_string(body, "html_url");
    if (info.html_url.empty())
        info.html_url = repo_web_url(owner_repo) + "/releases";

    /* Outdated only when the published release is genuinely NEWER than this
     * build. The version comes from the project() declaration in CMakeLists,
     * not from git: comparing against the branch name was wrong, since a clone
     * of the default branch reports "main", which never equals a release tag,
     * so every build was told an update was available.
     *
     * The comparison must also be numeric, not textual. Release tags in this
     * repo are hand-written and inconsistent -- "1.1Release", "release0.6",
     * "release" -- so a string inequality (tag != version) both mis-fires on
     * the newest tag and would nag forever. parse_version() pulls the numbers
     * out and version_is_newer() compares them, so a build whose version is
     * equal to or higher than the latest release stays quiet. A build with no
     * version baked in, or a tag with no parseable number, is treated as up
     * to date rather than nagging. */
    const std::string local = build_version();
    if (local.empty()) {
        info.outdated = false;
        return info;
    }

    const std::vector<int> local_ver = parse_version(local);
    const std::vector<int> tag_ver   = parse_version(tag);
    if (local_ver.empty() || tag_ver.empty()) {
        info.outdated = false;
        return info;
    }

    info.outdated = version_is_newer(tag_ver, local_ver);

    return info;
}

} // namespace olas