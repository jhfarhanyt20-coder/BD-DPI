/*
 * BD DPI updates (WinHTTP, no dependencies).
 *
 * The app reads the public GitHub release list of BD DPI and counts how many
 * releases are newer than itself:
 *   0      up to date
 *   1      an update is available: an UPDATE button shows in the title bar
 *   2+     two updates were missed: the engine stops and only "Update now" works
 * The last known list is kept in settings.ini, so the rule also holds offline.
 * "Update now" downloads that release's BD-DPI-Setup.exe and runs it with
 * /silent /run: the installer closes this app, installs, and starts the new one.
 */
#pragma once
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "version.h"
#pragma comment(lib, "winhttp.lib")

#define UPD_REPO      L"jhfarhanyt20-coder/BD-DPI"
#define UPD_ASSET     L"BD-DPI-Setup.exe"
#define UPD_BLOCK_AT  2                      /* missed releases that stop the app */
#define UPD_MAX_TAGS  60

/* "v1.2.3" / "1.2.3" -> comparable number, -1 when it is not a version */
static long long UpdVer(const char *s)
{
    if (!s) return -1;
    if (*s == 'v' || *s == 'V') s++;
    long long part[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++) {
        if (*s < '0' || *s > '9') return -1;
        long long v = 0;
        while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); if (v > 999999) return -1; s++; }
        part[i] = v;
        if (i < 2) { if (*s != '.') return -1; s++; }
    }
    if (*s) return -1;   /* nothing may follow the version */
    return part[0] * 1000000000000LL + part[1] * 1000000LL + part[2];
}
static long long UpdSelf(void) { return UpdVer(BDDPI_VERSION_STR); }

/* tags in "a,b,c" -> how many are newer than this build, and the newest one */
static int UpdBehind(const char *list, char *newest, size_t newestSize)
{
    int n = 0; long long self = UpdSelf(), best = self;
    if (newest && newestSize) newest[0] = 0;
    char tag[40];
    for (const char *p = list; p && *p;) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len < sizeof tag) {
            memcpy(tag, p, len); tag[len] = 0;
            long long v = UpdVer(tag);
            if (v > self) {
                n++;
                if (v > best && newest) { best = v; strncpy_s(newest, newestSize, tag, _TRUNCATE); }
            }
        }
        p = e ? e + 1 : NULL;
    }
    return n;
}

/* every "tag_name":"..." of a release list (JSON), joined with commas */
static void UpdTagsFromJson(const char *json, char *out, size_t outSize)
{
    out[0] = 0;
    int count = 0;
    const char *p = json;
    while (p && count < UPD_MAX_TAGS && (p = strstr(p, "\"tag_name\"")) != NULL) {
        p += 10;
        while (*p == ' ' || *p == ':' || *p == '\t') p++;
        if (*p != '"') continue;
        const char *s = ++p, *e = strchr(s, '"');
        if (!e || e - s >= 40) { p = e; continue; }
        char tag[40]; memcpy(tag, s, e - s); tag[e - s] = 0;
        if (UpdVer(tag) >= 0) {
            if (out[0]) strncat_s(out, outSize, ",", _TRUNCATE);
            strncat_s(out, outSize, tag, _TRUNCATE);
            count++;
        }
        p = e + 1;
    }
}

/* HTTPS GET into memory (follows redirects). Caller frees *out. */
static bool UpdHttpGet(const WCHAR *host, const WCHAR *path, char **out, DWORD *outLen, DWORD maxLen, const WCHAR *headers)
{
    *out = NULL; *outLen = 0;
    bool ok = false;
    HINTERNET s = WinHttpOpen(L"BD-DPI/" BDDPI_VERSION_W, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) s = WinHttpOpen(L"BD-DPI/" BDDPI_VERSION_W, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return false;
    WinHttpSetTimeouts(s, 10000, 15000, 20000, 60000);
    HINTERNET c = WinHttpConnect(s, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : NULL;
    if (r && WinHttpSendRequest(r, headers ? headers : WINHTTP_NO_ADDITIONAL_HEADERS, headers ? (DWORD)-1L : 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, NULL)) {
        DWORD status = 0, sz = sizeof status;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
        if (status == 200) {
            DWORD cap = 64 * 1024, len = 0;
            char *buf = (char *)malloc(cap + 1);
            for (;;) {
                DWORD avail = 0;
                if (!buf || !WinHttpQueryDataAvailable(r, &avail)) { len = 0; break; }
                if (!avail) { ok = true; break; }
                if (len + avail > maxLen) { len = 0; break; }
                if (len + avail > cap) {
                    while (len + avail > cap) cap *= 2;
                    char *nb = (char *)realloc(buf, cap + 1);
                    if (!nb) { len = 0; break; }
                    buf = nb;
                }
                DWORD got = 0;
                if (!WinHttpReadData(r, buf + len, avail, &got)) { len = 0; break; }
                len += got;
            }
            if (ok && buf) { buf[len] = 0; *out = buf; *outLen = len; }
            else { free(buf); ok = false; }
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return ok;
}

/* every ".../releases/tag/<tag>" link of GitHub's releases feed (Atom), joined with commas */
static void UpdTagsFromAtom(const char *xml, char *out, size_t outSize)
{
    out[0] = 0;
    int count = 0;
    const char *p = xml;
    while (p && count < UPD_MAX_TAGS && (p = strstr(p, "/releases/tag/")) != NULL) {
        const char *s = p + 14, *e = s;
        while (*e && *e != '"' && *e != '<' && *e != '\'' && *e != '&' && *e != ' ' && *e != '\n' && *e != '\r' && *e != '\t' && e - s < 39) e++;
        char tag[40]; memcpy(tag, s, e - s); tag[e - s] = 0;
        p = e;
        if (UpdVer(tag) < 0) continue;
        bool seen = false;   /* each entry links its tag more than once */
        for (const char *q = out; *q;) {
            const char *c = strchr(q, ',');
            size_t len = c ? (size_t)(c - q) : strlen(q);
            if (len == strlen(tag) && strncmp(q, tag, len) == 0) { seen = true; break; }
            q = c ? c + 1 : q + len;
        }
        if (seen) continue;
        if (out[0]) strncat_s(out, outSize, ",", _TRUNCATE);
        strncat_s(out, outSize, tag, _TRUNCATE);
        count++;
    }
}

/*
 * The release list now: "v0.0.3,v0.0.2,..." (false when GitHub could not be reached).
 * The releases feed comes first: unlike GitHub's API it has no 60-an-hour limit
 * per internet address, which many users behind one ISP address would share.
 */
static bool UpdFetchTags(char *out, size_t outSize)
{
    char *body = NULL; DWORD len = 0;
    out[0] = 0;
    if (UpdHttpGet(L"github.com", L"/" UPD_REPO L"/releases.atom", &body, &len, 4 * 1024 * 1024, NULL)) {
        UpdTagsFromAtom(body, out, outSize);
        free(body);
        if (out[0]) return true;
    }
    if (!UpdHttpGet(L"api.github.com", L"/repos/" UPD_REPO L"/releases?per_page=50", &body, &len, 4 * 1024 * 1024, L"Accept: application/vnd.github+json\r\n")) return false;
    UpdTagsFromJson(body, out, outSize);
    free(body);
    return out[0] != 0;
}

/* Download the installer of one release to %TEMP%. */
static bool UpdDownload(const char *tag, WCHAR *file, size_t fileLen)
{
    WCHAR wtag[40], path[256], tmp[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, tag, -1, wtag, 40);
    swprintf(path, 256, L"/" UPD_REPO L"/releases/download/%s/" UPD_ASSET, wtag);
    char *data = NULL; DWORD len = 0;
    if (!UpdHttpGet(L"github.com", path, &data, &len, 64 * 1024 * 1024, NULL)) return false;
    bool ok = len > 64 * 1024 && data[0] == 'M' && data[1] == 'Z';   /* a real Windows program */
    if (ok) {
        GetTempPathW(MAX_PATH, tmp);
        swprintf(file, fileLen, L"%sBD-DPI-Setup-%s.exe", tmp, wtag);
        HANDLE f = CreateFileW(file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        DWORD wr = 0;
        ok = f != INVALID_HANDLE_VALUE && WriteFile(f, data, len, &wr, NULL) && wr == len;
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    }
    free(data);
    return ok;
}
