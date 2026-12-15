/*
 * BD DPI game mode, driver side: talks to the Raw Accel filter driver.
 *
 * The settings layout is NOT re-typed here. src/rawaccel/ holds Raw Accel's own
 * MIT-licensed common headers, copied byte for byte from
 *     https://github.com/RawAccelOfficial/rawaccel  tag v1.7.1
 *     (commit 53a721345617a1e29f3a16750cbdf807040cf44e), folder common/
 * so io_base / modifier_settings are exactly what the driver was built with.
 * What is ours: the device handling below mirrors common/rawaccel-io.hpp
 * (open \\.\rawaccel, DeviceIoControl READ / WRITE / GET_VERSION) without C++
 * exceptions, and the writer mirrors wrapper/wrapper.cpp (init_data() on every
 * modifier_settings before the write).
 *
 * Driver facts (driver/driver.cpp at the same tag):
 *   - GET_VERSION returns ra::version, which is 1.7.0 in this release.
 *   - WRITE sleeps ra::WRITE_DELAY (1000 ms) before applying, then accepts the
 *     buffer only if its length is exactly io_base + n * modifier_settings +
 *     m * device_settings.
 *   - modifier_data_size == 0 clears every setting: all mice pass through.
 *   - With device dpi 0 the normalization factor is 1, so a noaccel profile
 *     moves each count by output_dpi / 1000 on X and by that times
 *     yx_output_dpi_ratio on Y.
 */
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <bcrypt.h>
#include <setupapi.h>
#include <initguid.h>
#include <devguid.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "rawaccel/rawaccel-io-def.h"
#include "rawaccel/rawaccel-version.h"
#include "rawaccel/rawaccel.hpp"
namespace ra = rawaccel;              /* rawaccel-validate.hpp refers to ra:: */
#include "rawaccel/rawaccel-validate.hpp"

#include "game_driver.h"

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")

/* ================================================================ layout */
/* one write = io_base followed by one modifier_settings (no device entries) */
struct GdPacket {
    ra::io_base base;
    ra::modifier_settings mod;
};
static_assert(offsetof(GdPacket, mod) == sizeof(ra::io_base),
              "modifier_settings must follow io_base with no gap, as the driver reads it");
static_assert(sizeof(GdPacket) == sizeof(ra::io_base) + sizeof(ra::modifier_settings),
              "write size must be io_base + one modifier_settings");

static const ra::version_t GD_NEED = {1, 7, 0};
static_assert(RA_VER_MAJOR == 1 && RA_VER_MINOR == 7 && RA_VER_PATCH == 0,
              "vendored Raw Accel headers changed: re-check the driver version BD DPI expects");

/* ================================================================== pure */
double GdOutputDpi(int stageDpi, int nativeDpi, int xPct)
{
    if (nativeDpi <= 0) nativeDpi = 1;
    return ra::NORMALIZED_DPI * (double)stageDpi / nativeDpi * xPct / 100.0;
}

double GdYxRatio(int xPct, int yPct)
{
    if (xPct <= 0) return 1;
    return (double)yPct / xPct;
}

bool GdVersionOk(int major, int minor, int patch)
{
    return major == GD_NEED.major && minor == GD_NEED.minor && patch == GD_NEED.patch;
}

/* Raw Accel's "Linear" (classic, exponent 2) with Gain off, capped on output */
static ra::accel_args GdCurveArgs(const GdCurve &c)
{
    ra::accel_args a{};
    a.gain = ra::LEGACY;
    a.input_offset = c.offset;
    switch (c.mode) {
    case GD_CURVE_CLASSIC:          /* classic, exponent 3, capped on output */
        a.mode = ra::accel_mode::classic;
        a.exponent_classic = 3;
        a.acceleration = c.accel;
        a.cap_mode = ra::cap_mode::out;
        a.cap = {15, c.capOut};
        break;
    case GD_CURVE_NATURAL:          /* limit = the cap, eased in */
        a.mode = ra::accel_mode::natural;
        a.decay_rate = 0.1;
        a.limit = c.capOut;
        break;
    case GD_CURVE_JUMP:             /* step to the cap at 1 count/ms, smoothed */
        a.mode = ra::accel_mode::jump;
        a.smooth = 0.5;
        a.cap = {1, c.capOut};
        break;
    case GD_CURVE_SYNC:             /* 1/cap .. cap around 1 count/ms */
        a.mode = ra::accel_mode::synchronous;
        a.motivity = c.capOut;
        a.gamma = 1;
        a.sync_speed = 1;
        a.smooth = 0.5;
        break;
    default:                        /* Linear: classic, exponent 2, capped on output */
        a.mode = ra::accel_mode::classic;
        a.exponent_classic = 2;
        a.acceleration = c.accel;
        a.cap_mode = ra::cap_mode::out;
        a.cap = {15, c.capOut};
        break;
    }
    return a;
}

static bool SameCurve(const GdCurve &a, const GdCurve &b)
{
    return a.on == b.on && (!a.on || (a.accel == b.accel && a.capOut == b.capOut && a.offset == b.offset && a.mode == b.mode));
}

/* the hook calls this for every move: the curve is built once and kept */
double GdCurveScale(const GdCurve *c, double speed)
{
    static GdCurve key = {false, 0, 0, 0, -1};
    static ra::modifier_settings ms;        /* the driver's own holder for a curve */
    if (!c || !c->on || !(speed > 0)) return 1;
    if (!SameCurve(key, *c) || key.mode != c->mode) {
        ms = ra::modifier_settings{};
        ms.prof.accel_x = GdCurveArgs(*c);
        ms.prof.accel_y = ms.prof.accel_x;
        ra::init_data(ms);
        key = *c;
    }
    const ra::accel_args &args = ms.prof.accel_x;
    double s = ms.data.accel_x.visit([&](auto &impl) { return impl(speed, args); }, args);
    return s > 0 ? s : 1;
}

/* fills a packet the way Raw Accel's writer does; false if the profile is invalid */
static bool GdBuild(GdPacket &p, double outputDpi, double yxRatio, const GdCurve *curve = NULL)
{
    p.base = ra::io_base{};
    p.base.modifier_data_size = 1;
    p.base.device_data_size = 0;
    p.mod = ra::modifier_settings{};              /* name "default", noaccel on X and Y */
    p.mod.prof.accel_x.mode = ra::accel_mode::noaccel;
    p.mod.prof.accel_y.mode = ra::accel_mode::noaccel;
    if (curve && curve->on) {                     /* one curve for the whole move (X and Y) */
        p.mod.prof.accel_x = GdCurveArgs(*curve);
        p.mod.prof.accel_y = p.mod.prof.accel_x;
    }
    p.mod.prof.output_dpi = outputDpi;
    p.mod.prof.yx_output_dpi_ratio = yxRatio;
    if (!(outputDpi > 0) || !(yxRatio > 0)) return false;
    if (!ra::valid(p.mod.prof)) return false;
    ra::init_data(p.mod);
    return true;
}

/* ================================================================ device */
static HANDLE GdOpen(void)
{
    return CreateFileW(L"\\\\.\\rawaccel", 0, 0, 0, OPEN_EXISTING, 0, 0);
}

static bool GdVersion(HANDLE h, ra::version_t &v)
{
    DWORD got = 0;
    v = {0, 0, 0};
    if (!DeviceIoControl(h, ra::GET_VERSION, NULL, 0, &v, sizeof v, &got, NULL)) {
        v = {0, 0, 0};                    /* drivers older than 1.3 have no version call */
        return false;
    }
    return true;
}

static GdPacket g_packet;                 /* used by the worker only */

/* one blocking write (about 1 s inside the driver); false = not written */
static bool GdWrite(bool on, double outputDpi, double yxRatio, const GdCurve *curve = NULL)
{
    HANDLE h = GdOpen();
    if (h == INVALID_HANDLE_VALUE) return false;
    ra::version_t v;
    GdVersion(h, v);
    bool ok = false;
    if (GdVersionOk(v.major, v.minor, v.patch)) {     /* never write to another layout */
        DWORD got = 0;
        if (!on) {
            ra::io_base off{};                         /* clears every setting */
            ok = DeviceIoControl(h, ra::WRITE, &off, sizeof off, NULL, 0, &got, NULL) != 0;
        } else if (GdBuild(g_packet, outputDpi, yxRatio, curve)) {
            ok = DeviceIoControl(h, ra::WRITE, &g_packet, (DWORD)sizeof g_packet, NULL, 0, &got, NULL) != 0;
        }
    }
    CloseHandle(h);
    return ok;
}

/* ================================================================ status */
static bool GdFilterRegistered(void)
{
    /* the mouse class UpperFilters list (what Raw Accel's installer edits) */
    WCHAR buf[1024];
    DWORD sz = sizeof buf - 2 * sizeof(WCHAR), type = 0;
    HKEY k;
    bool found = false;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e96f-e325-11ce-bfc1-08002be10318}",
                      0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    memset(buf, 0, sizeof buf);
    if (RegQueryValueExW(k, L"UpperFilters", NULL, &type, (BYTE *)buf, &sz) == ERROR_SUCCESS &&
        type == REG_MULTI_SZ) {
        for (const WCHAR *s = buf; *s && s < buf + 1022; s += wcslen(s) + 1)
            if (_wcsicmp(s, L"rawaccel") == 0) { found = true; break; }
    }
    RegCloseKey(k);
    return found;
}

static bool GdSysFilePresent(void)
{
    WCHAR p[MAX_PATH];
    if (!ExpandEnvironmentStringsW(L"%SystemRoot%\\System32\\drivers\\rawaccel.sys", p, MAX_PATH)) return false;
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

GdStatus GdQuery(void)
{
    GdStatus s = {GD_NOT_INSTALLED, 0, 0, 0};
    bool filter = GdFilterRegistered();
    HANDLE h = GdOpen();
    if (h != INVALID_HANDLE_VALUE) {
        ra::version_t v;
        GdVersion(h, v);
        CloseHandle(h);
        s.major = v.major; s.minor = v.minor; s.patch = v.patch;
        if (!filter) s.state = GD_REMOVE_RESTART;
        else s.state = GdVersionOk(v.major, v.minor, v.patch) ? GD_ACTIVE : GD_MISMATCH;
    } else if (filter && GdSysFilePresent()) {
        s.state = GD_RESTART;
    }
    return s;
}

/* ================================================================ worker */
static CRITICAL_SECTION g_cs;
static HANDLE g_event, g_thread;
static HWND   g_notify;
static UINT   g_msg;
static bool   g_pending, g_pOn, g_quit;
static double g_pDpi = 1000, g_pYx = 1;
static GdCurve g_pCurve, g_sCurve;          /* pending / accepted curve       */
static bool   g_sent, g_sOn;                /* last value the driver accepted */
static double g_sDpi, g_sYx;


static DWORD WINAPI GdWorker(LPVOID)
{
    for (;;) {
        WaitForSingleObject(g_event, INFINITE);
        for (;;) {
            EnterCriticalSection(&g_cs);
            if (!g_pending) {
                bool q = g_quit;
                LeaveCriticalSection(&g_cs);
                if (q) return 0;
                break;
            }
            bool on = g_pOn; double dpi = g_pDpi, yx = g_pYx; GdCurve cv = g_pCurve;
            g_pending = false;
            LeaveCriticalSection(&g_cs);

            if (g_sent && on == g_sOn && (!on || (dpi == g_sDpi && yx == g_sYx && SameCurve(cv, g_sCurve)))) continue;
            bool ok = GdWrite(on, dpi, yx, &cv);
            if (ok) { g_sent = true; g_sOn = on; g_sDpi = dpi; g_sYx = yx; g_sCurve = cv; }
            if (g_notify) PostMessageW(g_notify, g_msg, ok ? 1 : 0, on ? 1 : 0);
        }
    }
}

bool GdStart(HWND notify, UINT msg)
{
    if (g_thread) return true;
    InitializeCriticalSection(&g_cs);
    g_notify = notify; g_msg = msg;
    g_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!g_event) return false;
    g_thread = CreateThread(NULL, 0, GdWorker, NULL, 0, NULL);
    return g_thread != NULL;
}

void GdApplyCurve(bool on, double outputDpi, double yxRatio, const GdCurve *curve)
{
    if (!g_thread) return;
    EnterCriticalSection(&g_cs);
    g_pending = true; g_pOn = on; g_pDpi = outputDpi; g_pYx = yxRatio;
    g_pCurve = curve ? *curve : GdCurve{false, 0, 1, 0, 0};
    LeaveCriticalSection(&g_cs);
    SetEvent(g_event);
}

void GdApply(bool on, double outputDpi, double yxRatio) { GdApplyCurve(on, outputDpi, yxRatio, NULL); }

bool GdStop(bool writeOff)
{
    if (!g_thread) {
        if (!writeOff) return false;
        bool ok = GdWrite(false, 1000, 1);
        if (ok) { g_sent = true; g_sOn = false; }
        return ok;
    }
    EnterCriticalSection(&g_cs);
    if (writeOff) { g_pending = true; g_pOn = false; }
    g_quit = true;
    g_notify = NULL;                         /* the window is going away */
    LeaveCriticalSection(&g_cs);
    SetEvent(g_event);
    /* at most one write in flight plus the off write: about 2 s */
    bool done = WaitForSingleObject(g_thread, 4000) == WAIT_OBJECT_0;
    CloseHandle(g_thread); g_thread = NULL;
    if (done) { CloseHandle(g_event); g_event = NULL; }   /* a stuck worker keeps its event */
    return done && g_sent && !g_sOn;
}

/* ============================================================ the tools */
/* SHA-256 of the official signed x64 files at tag v1.7.1, folder signed/x64/ */
static const struct { const WCHAR *path; const char *sha256; } GD_FILES[] = {
    {L"installer.exe",          "a102090ca005f5db8bb042b0ac84ddd1901fd021b03bc6e23289149fccf73114"},
    {L"uninstaller.exe",        "32013a0b17355c680f573d30d6dc5f34acbdfbbb0aa0568052ca283b53625e7a"},
    {L"driver\\rawaccel.sys",   "8a62c4deef2774b43a7363b352eda79897533a1080c9c26ffeff0559e43358d7"},
};

static bool GdSha256File(const WCHAR *path, char hex[65])
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hh = NULL;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0 &&
        BCryptCreateHash(alg, &hh, NULL, 0, NULL, 0, 0) == 0) {
        static BYTE buf[64 * 1024];
        DWORD n = 0;
        ok = true;
        while (ReadFile(f, buf, sizeof buf, &n, NULL) && n) {
            if (BCryptHashData(hh, buf, n, 0) != 0) { ok = false; break; }
        }
        BYTE dig[32];
        if (ok && BCryptFinishHash(hh, dig, 32, 0) == 0) {
            for (int i = 0; i < 32; i++) sprintf_s(hex + i * 2, 3, "%02x", dig[i]);
        } else ok = false;
    }
    if (hh) BCryptDestroyHash(hh);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(f);
    return ok;
}

bool GdFilesOk(const WCHAR *dir)
{
    for (const auto &e : GD_FILES) {
        WCHAR p[MAX_PATH]; char hex[65] = "";
        swprintf(p, MAX_PATH, L"%s\\%s", dir, e.path);
        if (!GdSha256File(p, hex) || strcmp(hex, e.sha256) != 0) return false;
    }
    return true;
}

/* --------------------------------------------------------- elevated side */
/* Runs Raw Accel's console installer / uninstaller hidden. Both end with
 * "Press any key to close this window" (_getwch), so one Enter key is put in
 * their console input; their work is finished before that prompt. */
static void GdRunConsoleTool(const WCHAR *dir, const WCHAR *exe)
{
    WCHAR path[MAX_PATH], cmd[MAX_PATH + 4];
    swprintf(path, MAX_PATH, L"%s\\%s", dir, exe);
    swprintf(cmd, MAX_PATH + 4, L"\"%s\"", path);
    STARTUPINFOW si = {sizeof si};
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi;
    /* current directory = dir: the installer opens driver\rawaccel.sys relative to it */
    if (!CreateProcessW(path, cmd, NULL, NULL, FALSE, CREATE_NEW_CONSOLE, NULL, dir, &si, &pi)) return;
    bool pressed = false;
    for (int i = 0; i < 200 && !pressed; i++) {
        if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) break;
        if (!AttachConsole(pi.dwProcessId)) continue;
        HANDLE in = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                NULL, OPEN_EXISTING, 0, NULL);
        if (in != INVALID_HANDLE_VALUE) {
            INPUT_RECORD r[2] = {};
            r[0].EventType = KEY_EVENT;
            r[0].Event.KeyEvent.bKeyDown = TRUE;
            r[0].Event.KeyEvent.wRepeatCount = 1;
            r[0].Event.KeyEvent.wVirtualKeyCode = VK_RETURN;
            r[0].Event.KeyEvent.uChar.UnicodeChar = L'\r';
            r[1] = r[0];
            r[1].Event.KeyEvent.bKeyDown = FALSE;
            DWORD n = 0;
            pressed = WriteConsoleInputW(in, r, 2, &n) && n == 2;
            CloseHandle(in);
        }
        FreeConsole();
    }
    /* the key normally closes it at once; never hang the elevated step */
    if (WaitForSingleObject(pi.hProcess, 60000) == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

/* Restarts every present mouse so its stack is rebuilt with (or without) the
 * class upper filter. Mouse input pauses for about a second. */
static void GdRestartMice(bool &needReboot)
{
    HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVCLASS_MOUSE, NULL, NULL, DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) { needReboot = true; return; }
    SP_DEVINFO_DATA d = {sizeof d};
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &d); i++) {
        SP_PROPCHANGE_PARAMS p = {};
        p.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
        p.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
        p.StateChange = DICS_PROPCHANGE;
        p.Scope = DICS_FLAG_CONFIGSPECIFIC;
        p.HwProfile = 0;
        if (SetupDiSetClassInstallParamsW(set, &d, &p.ClassInstallHeader, sizeof p) &&
            SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, set, &d)) {
            SP_DEVINSTALL_PARAMS_W ip = {sizeof ip};
            if (SetupDiGetDeviceInstallParamsW(set, &d, &ip) && (ip.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART)))
                needReboot = true;
        } else {
            needReboot = true;                 /* e.g. a PS/2 mouse that cannot restart */
        }
    }
    SetupDiDestroyDeviceInfoList(set);
}

static bool GdAnswers(void)
{
    HANDLE h = GdOpen();
    if (h == INVALID_HANDLE_VALUE) return false;
    ra::version_t v;
    GdVersion(h, v);
    CloseHandle(h);
    return GdVersionOk(v.major, v.minor, v.patch);
}

int GdElevatedMain(const WCHAR *dir, bool install)
{
    if (!GdFilesOk(dir)) return GD_RC_FILES;
    GdRunConsoleTool(dir, install ? L"installer.exe" : L"uninstaller.exe");
    bool filter = GdFilterRegistered();
    if (install ? !(filter && GdSysFilePresent()) : filter) return GD_RC_FAILED;

    bool needReboot = false;
    GdRestartMice(needReboot);

    if (install) {
        for (int i = 0; i < 20; i++) {         /* up to about 3 s for the stacks to come back */
            if (GdAnswers()) return GD_RC_DONE;
            Sleep(150);
        }
        return GD_RC_RESTART;
    }
    /* removed: the driver may stay loaded until a restart */
    HANDLE h = GdOpen();
    if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); return GD_RC_RESTART; }
    return needReboot ? GD_RC_RESTART : GD_RC_DONE;
}

/* ----------------------------------------------------------- caller side */
HANDLE GdRunElevated(HWND owner, const WCHAR *appExe, bool install, bool *canceled)
{
    if (canceled) *canceled = false;
    WCHAR dir[MAX_PATH];
    wcscpy_s(dir, appExe);
    WCHAR *slash = wcsrchr(dir, L'\\');
    if (slash) *slash = 0;
    SHELLEXECUTEINFOW sei = {sizeof sei};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.hwnd = owner;
    sei.lpVerb = L"runas";
    sei.lpFile = appExe;
    sei.lpParameters = install ? GD_ARG_INSTALL : GD_ARG_REMOVE;
    sei.lpDirectory = dir;
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) {
        if (canceled) *canceled = GetLastError() == ERROR_CANCELLED;
        return NULL;
    }
    return sei.hProcess;
}

int GdWaitElevated(HANDLE proc)
{
    if (!proc) return GD_RC_FAILED;
    for (;;) {
        DWORD r = MsgWaitForMultipleObjects(1, &proc, FALSE, INFINITE, QS_ALLINPUT);
        if (r == WAIT_OBJECT_0) break;
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    DWORD code = GD_RC_FAILED;
    if (!GetExitCodeProcess(proc, &code)) code = GD_RC_FAILED;
    CloseHandle(proc);
    return code <= GD_RC_FILES ? (int)code : GD_RC_FAILED;
}
