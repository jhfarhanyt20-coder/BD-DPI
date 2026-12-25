/*
 * BD DPI - software DPI stages, separate X/Y sensitivity and input-latency
 * tuning for any mouse / keyboard. Pure Win32 + GDI+, no dependencies.
 *
 * Mouse engine: a low-level mouse hook catches each real move, swallows it,
 * scales it by (stage DPI / native DPI) * X% / Y% with sub-pixel carry, and
 * re-sends it with SendInput. While active, Windows pointer speed is 10/20
 * (1:1) and "Enhance pointer precision" is off so the numbers are exact.
 * "Exact aim" (pointer.h, on by default) keeps it off in game mode too, puts
 * it back off if anything turns it on, and saves the user's own values in
 * settings.ini so a crash cannot leave them changed.
 * Every Windows setting the app touches is changed for this session only and
 * restored on disable / exit / uninstall.
 *
 * Game mode: games and emulators read Raw Input, which the hook cannot change.
 * When the game driver (game_driver.h) is running, the same numbers go to the
 * driver instead and the hook stops scaling, so movement is never scaled twice.
 * The driver is set back to "off" when the engine turns off and on exit.
 */
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#include "ui.h"
#include "update.h"
#include "game_driver.h"
#include "pointer.h"
#include "steps.h"
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <wchar.h>
#include <math.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "winmm.lib")      /* PlaySound: the stage sounds */
#include <mmsystem.h>

#define NSTAGE      7
#define WM_TRAY     (WM_APP + 1)
#define WM_APPQUIT  (WM_APP + 2)
#define WM_UPDCHECK (WM_APP + 3)            /* wParam 1 = the release list was read */
#define WM_UPDDONE  (WM_APP + 4)            /* wParam 1 = installer downloaded      */
#define WM_GAMEDRV  (WM_APP + 5)            /* wParam 1 = driver write ok, lParam 1 = on */
#define WM_GAMETOOL (WM_APP + 6)            /* wParam = GD_RC_* of install / remove */
#define TM_UPDATE   77
#define TM_PTR      78                      /* exact aim: keeps acceleration off */
#define TM_SAVE     79                      /* write settings.ini once a change settles */
#define UPD_EVERY   (6 * 60 * 60 * 1000)    /* look for updates every 6 hours */
#define INJECT_TAG  0xBDD1u
#define DPI_MIN     100
#define DPI_MAX     8000
#define RUN_KEY     L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"

static const REAL W = 840, H = 510, RX = 304, RR = 812;
static const DWORD STAGE_COL[NSTAGE] = {0x00D1FF, 0x7C8CFF, 0xB6F03C, 0x2BE88A, 0xFF8A3D, 0xFFC400, 0xFF3DCB};

/* ------------------------------------------------------------ settings */
static int  g_base = 1000;
/* fixed DPI stages, like a gaming mouse: they never change; you only pick one */
static const int STAGE_DPI[NSTAGE] = {800, 1000, 1200, 1600, 2200, 3200, 6400};
static int  g_dpi[NSTAGE] = {800, 1000, 1200, 1600, 2200, 3200, 6400};
/* A stage may carry its own feel on top of its DPI: an acceleration curve
   that works as a filter over stage DPI / native DPI. 1600 keeps its 1600 DPI
   speed and adds the user's Raw Accel curve: Linear, Gain off, Acceleration
   0.3, Cap Output 1.033, no offset (Y/X 1, no rotation).
   sens 0 = the stage's own speed (stage DPI / native DPI); a fixed sens > 0
   would replace it. */
struct StageFeel { double sens; GdCurve curve; };
static const StageFeel STAGE_FEEL[NSTAGE] = {
    {0, {false, 0, 1, 0}},
    {0, {false, 0, 1, 0}},
    {0, {false, 0, 1, 0}},
    {0, {true, 0.3, 1.033, 0, GD_CURVE_LINEAR}},
    {0, {false, 0, 1, 0}},
    {0, {false, 0, 1, 0}},
    {0, {false, 0, 1, 0}},
};
/* the DPI in use now: a stage sets it to that stage's value, the slider and the
   arrow keys / wheel fine-tune it (see steps.h) without changing the stages */
static int  g_live = 1600;
/* the 1600 filter, switched with Ctrl+Alt+F or the tray menu: 0 Off, else
   GD_CURVE_* + 1. Every shape has the same ceiling, so only the feel changes. */
#define NFILTER (GD_CURVE_COUNT + 1)
static int  g_filter = 1;
static const WCHAR *FILTER_NAME[NFILTER] = {L"Off", L"Linear", L"Classic", L"Natural", L"Jump", L"Synchronous"};
static bool g_osdFilter = false;            /* the popup shows the filter, not the stage */
static int  g_cur = 3;
static int  g_xs = 100, g_ys = 100;
static bool g_link = true, g_on = true;
static bool g_lowlat = false, g_nofk = false;
static int  g_kd = -1, g_kr = -1;           /* -1 = leave Windows value      */
static int  g_tab = 0;
static bool g_game = true;                  /* use the game driver when it runs */
static bool g_exact = true;                 /* exact aim: pointer acceleration off */

/* ------------------------------------------------------------ game mode */
static GdStatus g_gd;                        /* last driver status            */
static bool  g_gdStarted = false;            /* write worker running          */
static bool  g_drvLive = false;              /* the driver confirmed "on"     */
static bool  g_gameDirty = false;            /* our values may be in the driver */
static bool  g_gdErr = false;                /* a write was refused: use the hook */
static int   g_tool = 0;                     /* 1 installing, 2 removing      */
static int   g_toolRc = -1;                  /* last GD_RC_* result           */
static WCHAR g_drvDir[MAX_PATH];             /* <install>\driver              */

/* ------------------------------------------------------------ updates */
static char  g_updTags[UPD_MAX_TAGS * 16];  /* last known release list        */
static char  g_updFetched[UPD_MAX_TAGS * 16];
static char  g_updLatest[40];
static int   g_updBehind = 0;               /* releases newer than this build  */
static int   g_updState = 0;                /* 0 idle, 1 downloading, 2 failed */
static WCHAR g_updFile[MAX_PATH];
static bool  g_updNotified = false;
static bool  g_updChecking = false;          /* a check is running            */
static bool  g_updChecked = false;           /* the list was read this session */
static bool  g_updCheckFailed = false;       /* the last check could not connect */
static bool  UpdBlocked(void) { return g_updBehind >= UPD_BLOCK_AT; }

/* ------------------------------------------------------------ engine */
static volatile double g_sx = 1.0, g_sy = 1.0;
/* the stage's curve for the hook (outside game mode); set before g_hookCurveOn */
static GdCurve g_hookCurve = {false, 0, 1, 0};
static volatile LONG g_hookCurveOn = 0;
static DWORD g_lastMoveMs = 0;
static volatile LONG   g_active = 0;
static double g_accx, g_accy;
static HHOOK  g_hook;
static DWORD  g_hookTid;
static HANDLE g_hookThread;

/* ------------------------------------------------------------ restore */
static PtrVals o_ptrv = {10, {6, 10, 1}}; static bool o_ptr = false;
static int  o_kd, o_kr;                static bool o_kb = false;
static FILTERKEYS o_fk = {sizeof(FILTERKEYS)}; static bool o_fkSaved = false;
static bool o_timer = false;

/* ------------------------------------------------------------ ui */
static HINSTANCE g_inst;
static HWND g_wnd, g_osd;
static HICON g_icon, g_iconSm;
static NOTIFYICONDATAW g_nid;
static WCHAR g_ini[MAX_PATH], g_exe[MAX_PATH];
static double g_ui = 1.0;
static int g_hover = 0, g_drag = 0;
static ULONG_PTR g_gdip;

enum {
    H_NONE, H_MIN, H_CLOSE, H_TAB0, H_TAB1, H_TAB2, H_TAB3, H_ENGINE, H_STARTUP,
    H_TRACK, H_CHIP0, H_CHIP1, H_CHIP2, H_CHIP3, H_CHIP4, H_CHIP5, H_CHIP6, H_NMINUS, H_NPLUS,
    H_XS, H_YS, H_LINK, H_LL, H_KD, H_KR, H_FK, H_PRESET, H_UPDATE, H_CHECK,
    H_GAME, H_GINSTALL, H_GREMOVE, H_NVAL, H_EXACT
};
#define NTAB 4
enum { ID_SHOW = 200, ID_TOGGLE, ID_EXIT, HK_NEXT = 1, HK_PREV, HK_TOGGLE, HK_ANEXT, HK_APREV, HK_FILTER, HK_UP, HK_DOWN, HK_P0 = 10, ID_FILTER0 = 230 };

static int Clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ================================================================ hook */
static LRESULT CALLBACK MouseProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && wp == WM_MOUSEMOVE && g_active) {
        MSLLHOOKSTRUCT *m = (MSLLHOOKSTRUCT *)lp;
        if (!(m->flags & (LLMHF_INJECTED | LLMHF_LOWER_IL_INJECTED))) {
            POINT cur;
            if (GetCursorPos(&cur)) {
                int dx = m->pt.x - cur.x, dy = m->pt.y - cur.y;
                if (dx || dy) {
                    double k = 1;
                    if (g_hookCurveOn) {
                        /* speed in counts per ms, the way the curve is defined */
                        DWORD dt = m->time - g_lastMoveMs;
                        if (dt < 1) dt = 1; else if (dt > 100) dt = 100;
                        k = GdCurveScale(&g_hookCurve, sqrt((double)dx * dx + (double)dy * dy) / dt);
                    }
                    g_lastMoveMs = m->time;
                    g_accx += dx * g_sx * k;
                    g_accy += dy * g_sy * k;
                    int ix = (int)g_accx; g_accx -= ix;
                    int iy = (int)g_accy; g_accy -= iy;
                    if (ix || iy) {
                        INPUT in = {};
                        in.type = INPUT_MOUSE;
                        in.mi.dx = ix;
                        in.mi.dy = iy;
                        in.mi.dwFlags = MOUSEEVENTF_MOVE;
                        in.mi.dwExtraInfo = INJECT_TAG;
                        SendInput(1, &in, sizeof in);
                    }
                    return 1;
                }
            }
        }
    }
    return CallNextHookEx(g_hook, code, wp, lp);
}

static DWORD WINAPI HookThread(LPVOID ready)
{
    MSG msg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    PeekMessageW(&msg, NULL, 0, 0, PM_NOREMOVE);   /* message queue first, so WM_QUIT can arrive */
    g_hook = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(NULL), 0);
    SetEvent((HANDLE)ready);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {}
    if (g_hook) UnhookWindowsHookEx(g_hook);
    g_hook = NULL;
    return 0;
}

/* The low-level hook sits in front of EVERY mouse move, raw input for games
   included: Windows waits for this thread before the move goes on. So it is
   installed only while it really scales. In game mode the driver scales and no
   hook is installed at all: the mouse goes straight to the game. */
static void HookRun(bool on)
{
    if (on && !g_hookThread) {
        HANDLE ready = CreateEventW(NULL, TRUE, FALSE, NULL);
        g_accx = g_accy = 0;
        g_hookThread = CreateThread(NULL, 0, HookThread, ready, 0, &g_hookTid);
        if (g_hookThread && ready) WaitForSingleObject(ready, 1000);
        if (ready) CloseHandle(ready);
    } else if (!on && g_hookThread) {
        PostThreadMessageW(g_hookTid, WM_QUIT, 0, 0);
        WaitForSingleObject(g_hookThread, 1000);
        CloseHandle(g_hookThread);
        g_hookThread = NULL;
        g_hookTid = 0;
    }
}

/* ====================================================== windows tuning */
static PtrVals PtrRead(void)
{
    PtrVals v = {10, {0, 0, 0}};
    SystemParametersInfoW(SPI_GETMOUSESPEED, 0, &v.speed, 0);
    SystemParametersInfoW(SPI_GETMOUSE, 0, v.accel, 0);
    return v;
}

/* session only (no ini / registry write): a Windows restart always brings the
   user's own values back; settings.ini covers a crash inside the session */
static void PtrWrite(const PtrVals &v)
{
    int a[3] = {v.accel[0], v.accel[1], v.accel[2]};
    SystemParametersInfoW(SPI_SETMOUSESPEED, 0, (PVOID)(INT_PTR)v.speed, 0);
    SystemParametersInfoW(SPI_SETMOUSE, 0, a, 0);
}

static void PointerRaw(bool raw)
{
    static const PtrVals flat = {10, {0, 0, 0}};
    if (raw && !o_ptr) {
        WCHAR b[48];
        o_ptrv = PtrRead();
        PtrFormat(o_ptrv, b, 48);
        WritePrivateProfileStringW(L"Pointer", L"Original", b, g_ini);
        o_ptr = true;
        PtrWrite(flat);
    } else if (!raw && o_ptr) {
        PtrWrite(o_ptrv);
        o_ptr = false;
        WritePrivateProfileStringW(L"Pointer", L"Original", NULL, g_ini);
    }
}

/* something (a game, a mouse tool, Control Panel) turned acceleration back on
   while exact aim holds it off: switch it off again at once */
static void PointerKeepFlat(void)
{
    static const PtrVals flat = {10, {0, 0, 0}};
    if (o_ptr && !PtrIsFlat(PtrRead())) PtrWrite(flat);
}

/* start: the last run ended without restoring (crash / killed): put the user's
   own Windows values back first */
static void PointerRecover(void)
{
    WCHAR b[48];
    PtrVals v;
    GetPrivateProfileStringW(L"Pointer", L"Original", L"", b, 48, g_ini);
    if (!b[0]) return;
    if (PtrParse(b, &v)) PtrWrite(v);
    WritePrivateProfileStringW(L"Pointer", L"Original", NULL, g_ini);
}

typedef LONG(NTAPI *NtSetTimerResolution_t)(ULONG, BOOLEAN, PULONG);
static void TimerRes(bool on)
{
    static NtSetTimerResolution_t f = (NtSetTimerResolution_t)
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSetTimerResolution");
    ULONG cur;
    if (!f || on == o_timer) return;
    f(5000, on, &cur);                       /* 0.5 ms */
    o_timer = on;
}

static void ApplyTuning(void)
{
    TimerRes(g_lowlat);
    SetPriorityClass(GetCurrentProcess(), g_lowlat ? HIGH_PRIORITY_CLASS : ABOVE_NORMAL_PRIORITY_CLASS);
    if (g_kd >= 0 || g_kr >= 0) {
        if (!o_kb) {
            SystemParametersInfoW(SPI_GETKEYBOARDDELAY, 0, &o_kd, 0);
            SystemParametersInfoW(SPI_GETKEYBOARDSPEED, 0, &o_kr, 0);
            o_kb = true;
        }
        if (g_kd >= 0) SystemParametersInfoW(SPI_SETKEYBOARDDELAY, g_kd, NULL, 0);
        if (g_kr >= 0) SystemParametersInfoW(SPI_SETKEYBOARDSPEED, g_kr, NULL, 0);
    }
    if (g_nofk && !o_fkSaved) {
        SystemParametersInfoW(SPI_GETFILTERKEYS, sizeof o_fk, &o_fk, 0);
        o_fkSaved = true;
        if (o_fk.dwFlags & FKF_FILTERKEYSON) {
            FILTERKEYS fk = o_fk;
            fk.dwFlags &= ~FKF_FILTERKEYSON;
            SystemParametersInfoW(SPI_SETFILTERKEYS, sizeof fk, &fk, 0);
        }
    } else if (!g_nofk && o_fkSaved) {
        SystemParametersInfoW(SPI_SETFILTERKEYS, sizeof o_fk, &o_fk, 0);
        o_fkSaved = false;
    }
}

static void PutI(const WCHAR *k, int v);
/* exit: the driver goes back to "off" (pass-through) before Windows settings */
static void GameDriverOff(void)
{
    if (!g_gdStarted) return;
    g_gdStarted = false;
    if (GdStop(g_drvLive || g_gameDirty)) g_gameDirty = false;
    g_drvLive = false;
    PutI(L"GameWritten", g_gameDirty);
}

static void RestoreAll(void)
{
    InterlockedExchange(&g_active, 0);
    HookRun(false);
    GameDriverOff();
    PointerRaw(false);
    TimerRes(false);
    if (o_kb) {
        SystemParametersInfoW(SPI_SETKEYBOARDDELAY, o_kd, NULL, 0);
        SystemParametersInfoW(SPI_SETKEYBOARDSPEED, o_kr, NULL, 0);
        o_kb = false;
    }
    if (o_fkSaved) { SystemParametersInfoW(SPI_SETFILTERKEYS, sizeof o_fk, &o_fk, 0); o_fkSaved = false; }
}

/* ============================================================ settings */
static int GetI(const WCHAR *k, int d) { return (int)GetPrivateProfileIntW(L"BDDPI", k, d, g_ini); }
static void PutI(const WCHAR *k, int v)
{
    WCHAR b[16]; swprintf(b, 16, L"%d", v);
    WritePrivateProfileStringW(L"BDDPI", k, b, g_ini);
}

static void LoadSettings(void)
{
    WCHAR k[16];
    g_base = Clamp(GetI(L"NativeDPI", 1000), 100, 20000);
    for (int i = 0; i < NSTAGE; i++) {
        swprintf(k, 16, L"Stage%d", i + 1);
        g_dpi[i] = STAGE_DPI[i];          /* fixed: older saved stage values are not used */
        (void)k;
    }
    g_cur    = Clamp(GetI(L"Stage", 4) - 1, 0, NSTAGE - 1);
    /* saved by an older build with fewer stages: keep the same DPI */
    int set = GetI(L"StageSet", 4);
    if (int old = SavedStageDpi(set, GetI(L"Stage", set == 4 ? 2 : 3)))
        for (int i = 0; i < NSTAGE; i++) if (STAGE_DPI[i] == old) g_cur = i;
    g_live   = Clamp(GetI(L"LiveDPI", STAGE_DPI[g_cur]), DPI_MIN, DPI_MAX);
    g_xs     = Clamp(GetI(L"XSens", 100), 10, 400);
    g_ys     = Clamp(GetI(L"YSens", 100), 10, 400);
    g_link   = GetI(L"LinkXY", 1) != 0;
    g_on     = GetI(L"Enabled", 1) != 0;
    g_lowlat = GetI(L"LowLatency", 0) != 0;
    g_nofk   = GetI(L"NoFilterKeys", 0) != 0;
    g_kd     = Clamp(GetI(L"KeyDelay", -1), -1, 3);
    g_kr     = Clamp(GetI(L"KeyRate", -1), -1, 31);
    g_game   = GetI(L"GameMode", 1) != 0;
    g_gameDirty = GetI(L"GameWritten", 0) != 0;
    g_exact  = GetI(L"ExactAim", 1) != 0;
    g_filter = Clamp(GetI(L"Filter1600", 1), 0, NFILTER - 1);
    /* the last release list seen online decides offline too */
    WCHAR w[UPD_MAX_TAGS * 16];
    GetPrivateProfileStringW(L"Update", L"Releases", L"", w, UPD_MAX_TAGS * 16, g_ini);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, g_updTags, (int)sizeof g_updTags, NULL, NULL);
    g_updBehind = UpdBehind(g_updTags, g_updLatest, sizeof g_updLatest);
}

static void SaveUpdateList(void)
{
    WCHAR w[UPD_MAX_TAGS * 16];
    MultiByteToWideChar(CP_UTF8, 0, g_updTags, -1, w, UPD_MAX_TAGS * 16);
    WritePrivateProfileStringW(L"Update", L"Releases", w, g_ini);
}

static void SaveSettings(void)
{
    WCHAR k[16];
    PutI(L"NativeDPI", g_base);
    for (int i = 0; i < NSTAGE; i++) { swprintf(k, 16, L"Stage%d", i + 1); PutI(k, g_dpi[i]); }
    PutI(L"Stage", g_cur + 1);
    PutI(L"StageSet", NSTAGE);
    PutI(L"Filter1600", g_filter);
    PutI(L"LiveDPI", g_live);
    PutI(L"XSens", g_xs);  PutI(L"YSens", g_ys);
    PutI(L"LinkXY", g_link); PutI(L"Enabled", g_on);
    PutI(L"LowLatency", g_lowlat); PutI(L"NoFilterKeys", g_nofk);
    PutI(L"KeyDelay", g_kd); PutI(L"KeyRate", g_kr);
    PutI(L"GameMode", g_game); PutI(L"GameWritten", g_gameDirty);
    PutI(L"ExactAim", g_exact);
}

static bool StartupOn(void)
{
    HKEY k; bool on = false;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        on = RegQueryValueExW(k, L"BD DPI", NULL, NULL, NULL, NULL) == ERROR_SUCCESS;
        RegCloseKey(k);
    }
    return on;
}

static void SetStartup(bool on)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    if (on) {
        WCHAR v[MAX_PATH + 16];
        swprintf(v, MAX_PATH + 16, L"\"%s\" /tray", g_exe);
        RegSetValueExW(k, L"BD DPI", 0, REG_SZ, (BYTE *)v, (DWORD)(wcslen(v) + 1) * 2);
    } else {
        RegDeleteValueW(k, L"BD DPI");
    }
    RegCloseKey(k);
}

/* =============================================================== state */
static void Redraw(void) { InvalidateRect(g_wnd, NULL, FALSE); }

/* the driver scales instead of the hook: engine on, game mode on, driver running */
static bool UseDriver(void)
{
    return g_on && !UpdBlocked() && g_game && !g_gdErr && g_gd.state == GD_ACTIVE;
}

/* the hook scales only when the driver neither should nor still does */
static void SetHook(void)
{
    bool live = g_on && !UpdBlocked();
    bool hook = live && !UseDriver() && !g_drvLive;
    InterlockedExchange(&g_active, hook ? 1 : 0);
    HookRun(hook);
    /* exact aim: Windows acceleration off, so fast and slow moves scale the same */
    PointerRaw(PtrWantFlat(live, g_exact, hook));
}

/* the stage's own feel applies while its DPI is in use (not fine-tuned);
   a stage with a filter uses the filter picked now (Off = no curve) */
static const StageFeel *CurrentFeel(void)
{
    static StageFeel now;
    const StageFeel *s = &STAGE_FEEL[g_cur];
    if (g_live != g_dpi[g_cur]) return NULL;
    now = *s;
    if (now.curve.on) {
        if (g_filter <= 0) now.curve.on = false;
        else now.curve.mode = g_filter - 1;
    }
    return now.sens > 0 || now.curve.on ? &now : NULL;
}

static void UpdateEngine(void)
{
    const StageFeel *feel = CurrentFeel();
    double f = feel && feel->sens > 0 ? feel->sens : (double)g_live / g_base;
    g_sx = f * g_xs / 100.0;
    g_sy = f * g_ys / 100.0;
    InterlockedExchange(&g_hookCurveOn, 0);
    if (feel && feel->curve.on) { g_hookCurve = feel->curve; InterlockedExchange(&g_hookCurveOn, 1); }
    /* two missed updates: the engine stays off until BD DPI is updated */
    bool live = g_on && !UpdBlocked();
    /* game driver: latest value wins, the worker writes at most once per second */
    if (g_gdStarted) {
        if (UseDriver())
            GdApplyCurve(true, feel && feel->sens > 0 ? 1000.0 * feel->sens * g_xs / 100.0 : GdOutputDpi(g_live, g_base, g_xs),
                         GdYxRatio(g_xs, g_ys), feel ? &feel->curve : NULL);
        else if (g_drvLive || g_gameDirty)
            GdApply(false, 1000, 1);
    }
    SetHook();
    if (UpdBlocked())
        swprintf(g_nid.szTip, 128, L"BD DPI  |  Update required");
    else
        swprintf(g_nid.szTip, 128, L"BD DPI  |  %s%s  |  %d DPI  |  X %d%%  Y %d%%",
                 g_on ? L"ON" : L"OFF", UseDriver() ? L"  |  GAME" : L"", g_live, g_xs, g_ys);
    g_nid.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
    /* held keys and drags change this many times a second: save when it settles */
    SetTimer(g_wnd, TM_SAVE, 300, NULL);
    Redraw();
}

/* ================================================================= OSD */
static void PaintOsd(Graphics &g)
{
    DWORD col = g_on ? STAGE_COL[g_cur] : COL_DIM2;
    WCHAR b[32];
    FillRR(g, C(0x0A0A0C), 0, 0, 230, 64, 12);
    LineRR(g, C(col, 160), .5f, .5f, 229, 63, 12, 1.2f);
    SolidBrush dot(C(col));
    g.FillEllipse(&dot, 20.0f, 26.0f, 12.0f, 12.0f);
    if (g_osdFilter) {
        Txt(g, FILTER_NAME[g_filter], 44, 6, 180, 40, 26, C(COL_TEXT), AL_L, F_NUM, FontStyleBold);
        Txt(g, L"1600 FILTER  \x00B7  Ctrl+Alt+F", 44, 36, 180, 20, 11, C(COL_DIM), AL_L, F_NUM);
    } else if (g_on) {
        swprintf(b, 32, L"%d", g_live);
        Txt(g, b, 44, 6, 120, 40, 30, C(COL_TEXT), AL_L, F_NUM, FontStyleBold);
        swprintf(b, 32, L"DPI  \x00B7  STAGE %d", g_cur + 1);
        Txt(g, b, 44, 36, 180, 20, 11, C(COL_DIM), AL_L, F_NUM);
    } else {
        Txt(g, L"BD DPI  OFF", 44, 0, 180, 64, 20, C(COL_DIM), AL_L, F_HEAD);
    }
}

static LRESULT CALLBACK OsdProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_PAINT) { PaintBuffered(h, g_ui, PaintOsd); return 0; }
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_TIMER) { KillTimer(h, 1); ShowWindow(h, SW_HIDE); return 0; }
    return DefWindowProcW(h, msg, wp, lp);
}

static void ShowOsd(bool sound = true)
{
    g_osdFilter = false;
    RECT wa;
    int w = (int)(230 * g_ui), hh = (int)(64 * g_ui);
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    SetWindowRgn(g_osd, CreateRoundRectRgn(0, 0, w + 1, hh + 1, (int)(24 * g_ui), (int)(24 * g_ui)), FALSE);
    SetWindowPos(g_osd, HWND_TOPMOST, (wa.left + wa.right - w) / 2, wa.bottom - hh - (int)(90 * g_ui),
                 w, hh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_osd, NULL, FALSE);
    /* about one and a half seconds, then it goes away by itself */
    SetTimer(g_osd, 1, 1500, NULL);
    /* BD DPI's own sound: a higher stage sounds higher; engine off falls */
    if (sound) PlaySoundW(MAKEINTRESOURCEW(g_on ? 201 + g_cur : 210), g_inst, SND_RESOURCE | SND_ASYNC | SND_NODEFAULT);
}

static void SelectStage(int i, bool osd)
{
    g_cur = (i % NSTAGE + NSTAGE) % NSTAGE;
    g_live = g_dpi[g_cur];                     /* a stage puts its own value back */
    UpdateEngine();
    if (osd) ShowOsd();
}

/* arrow keys: one step up / down from the DPI in use; the stages stay as they are */
static void NudgeDpi(int dir, int step, bool osd)
{
    int v = StepDpi(g_live, dir, step, DPI_MIN, DPI_MAX);
    if (v != g_live) { g_live = v; UpdateEngine(); }
    if (osd) ShowOsd(false);                   /* no sound: a held key repeats */
}

static void Toggle(void) { g_on = !g_on; UpdateEngine(); ShowOsd(); }

/* next 1600 filter (Off, Linear, Classic, Natural, Jump, Synchronous); the
   popup names it. It works at once when the 1600 stage is in use. */
static void SetFilter(int f, bool osd)
{
    g_filter = (f % NFILTER + NFILTER) % NFILTER;
    UpdateEngine();
    if (osd) { ShowOsd(); g_osdFilter = true; InvalidateRect(g_osd, NULL, FALSE); }
}

/* ============================================================== layout */
static const REAL TX0 = RX + 14, TX1 = RR - 14, TRACK_Y = 190;
static const REAL CHIP_GAP = 8, CHIP_W = (RR - RX - CHIP_GAP * (NSTAGE - 1)) / NSTAGE;
static const REAL SL0 = RX + 96, SL1 = RR - 86;            /* axis sliders  */
static const REAL KS0 = RX + 250, KS1 = RR - 96;           /* latency sliders */
static const REAL LAT_Y[4] = {160, 222, 284, 346};

static Box HitBox(int id)
{
    switch (id) {
    case H_MIN:     return {W - 92, 0, 46, 44};
    case H_CLOSE:   return {W - 46, 0, 46, 44};
    case H_TAB0: case H_TAB1: case H_TAB2: case H_TAB3:
                    return {RX + (id - H_TAB0) * 128.0f, 60, 124, 36};
    case H_ENGINE:  return {20, 438, 244, 54};
    case H_STARTUP: return {RX, 460, 230, 32};
    case H_TRACK:   return {TX0 - 12, TRACK_Y - 20, TX1 - TX0 + 24, 40};
    case H_CHIP0: case H_CHIP1: case H_CHIP2: case H_CHIP3: case H_CHIP4: case H_CHIP5: case H_CHIP6:
                    return {RX + (id - H_CHIP0) * (CHIP_W + CHIP_GAP), 232, CHIP_W, 66};
    case H_NMINUS:  return {RR - 168, 332, 36, 36};
    case H_NPLUS:   return {RR - 36, 332, 36, 36};
    case H_NVAL:    return {RR - 126, 332, 84, 36};        /* the number between - and +: click to type */
    case H_XS:      return {SL0 - 12, 168, SL1 - SL0 + 24, 36};
    case H_YS:      return {SL0 - 12, 234, SL1 - SL0 + 24, 36};
    case H_LINK:    return {RR - 170, 112, 170, 34};
    case H_EXACT:   return {RX, 300, RR - RX, 62};
    case H_LL:      return {RX, LAT_Y[0], RR - RX, 54};
    case H_KD:      return {KS0 - 12, LAT_Y[1], KS1 - KS0 + 24, 54};
    case H_KR:      return {KS0 - 12, LAT_Y[2], KS1 - KS0 + 24, 54};
    case H_FK:      return {RX, LAT_Y[3], RR - RX, 54};
    case H_PRESET:  return {RX, 410, RR - RX, 38};
    case H_UPDATE:  return UpdBlocked() ? Box{W / 2 - 120, 318, 240, 46} : Box{W - 92 - 140, 8, 132, 28};
    case H_CHECK:   return {RR - 186, 462, 186, 30};
    case H_GAME:    return {RX, 258, RR - RX, 54};
    case H_GINSTALL:
        if (g_tool || !(g_gd.state == GD_NOT_INSTALLED || g_gd.state == GD_MISMATCH)) break;
        return {RR - 212, 156 + 25, 196, 38};
    case H_GREMOVE:
        if (g_tool || !(g_gd.state == GD_ACTIVE || g_gd.state == GD_MISMATCH || g_gd.state == GD_RESTART)) break;
        return {RX, 410, RR - RX, 38};
    }
    return {0, 0, 0, 0};
}

static int HitTest(REAL x, REAL y)
{
    static const int common[] = {H_MIN, H_CLOSE, H_TAB0, H_TAB1, H_TAB2, H_TAB3, H_ENGINE, H_STARTUP, H_CHECK};
    static const int tab0[] = {H_TRACK, H_CHIP0, H_CHIP1, H_CHIP2, H_CHIP3, H_CHIP4, H_CHIP5, H_CHIP6, H_NMINUS, H_NPLUS, H_NVAL};
    static const int tab1[] = {H_XS, H_YS, H_LINK, H_EXACT};
    static const int tab2[] = {H_LL, H_KD, H_KR, H_FK, H_PRESET};
    static const int tab3[] = {H_GINSTALL, H_GAME, H_GREMOVE};
    /* blocked by two missed updates: only Update now, minimize and close work */
    if (UpdBlocked()) {
        static const int only[] = {H_MIN, H_CLOSE, H_UPDATE};
        for (int id : only) if (In(HitBox(id), x, y)) return id;
        return H_NONE;
    }
    if (g_updBehind > 0 && In(HitBox(H_UPDATE), x, y)) return H_UPDATE;
    for (int id : common) if (In(HitBox(id), x, y)) return id;
    const int *t = g_tab == 0 ? tab0 : g_tab == 1 ? tab1 : g_tab == 2 ? tab2 : tab3;
    int n = g_tab == 0 ? ARRAYSIZE(tab0) : g_tab == 1 ? ARRAYSIZE(tab1) : g_tab == 2 ? ARRAYSIZE(tab2) : ARRAYSIZE(tab3);
    for (int i = 0; i < n; i++) if (In(HitBox(t[i]), x, y)) return t[i];
    return H_NONE;
}

/* ============================================================= drawing */
static REAL DpiToX(int v) { return TX0 + (TX1 - TX0) * (v - DPI_MIN) / (REAL)(DPI_MAX - DPI_MIN); }
static int XToDpi(REAL x)
{
    REAL f = (x - TX0) / (TX1 - TX0);
    int v = DPI_MIN + (int)floorf(f * (DPI_MAX - DPI_MIN) / 10 + 0.5f) * 10;
    return Clamp(v, DPI_MIN, DPI_MAX);
}

static void Section(Graphics &g, const WCHAR *icon, const WCHAR *title, REAL y)
{
    Icon(g, icon, RX, y, 18, 24, 13, C(COL_ACCENT));
    Txt(g, title, RX + 26, y, 300, 24, 13, C(COL_DIM), AL_L, F_HEAD);
}

static void Slider(Graphics &g, REAL x0, REAL x1, REAL cy, REAL f, bool hot, DWORD col = COL_ACCENT)
{
    if (f < 0) f = 0; if (f > 1) f = 1;
    REAL kx = x0 + (x1 - x0) * f;
    FillRR(g, C(0x24242A), x0, cy - 2, x1 - x0, 4, 2);
    FillRR(g, C(col), x0, cy - 2, kx - x0, 4, 2);
    if (hot) { SolidBrush gl(C(col, 50)); g.FillEllipse(&gl, kx - 14, cy - 14, 28.0f, 28.0f); }
    SolidBrush k(C(0xFFFFFF));
    g.FillEllipse(&k, kx - 8, cy - 8, 16.0f, 16.0f);
    Pen ring(C(col), 2.5f);
    g.DrawEllipse(&ring, kx - 8, cy - 8, 16.0f, 16.0f);
}

static void DrawMouse(Graphics &g, DWORD col)
{
    const REAL cx = 140, y0 = 86, bw = 118, bh = 206, x0 = cx - bw / 2;
    /* glow */
    GraphicsPath gp; gp.AddEllipse(cx - 135, y0 + bh / 2 - 135, 270.0f, 270.0f);
    PathGradientBrush pb(&gp);
    pb.SetCenterColor(C(col, g_on ? 70 : 25));
    Color sc[] = {C(col, 0)}; int n = 1;
    pb.SetSurroundColors(sc, &n);
    g.FillPath(&pb, &gp);
    /* body */
    GraphicsPath body;
    body.AddArc(x0, y0, bw, 128.0f, 180, 180);
    body.AddArc(x0, y0 + bh - 110, bw, 110.0f, 0, 180);
    body.CloseFigure();
    LinearGradientBrush lg(PointF(0, y0), PointF(0, y0 + bh), C(0x2A2A31), C(0x0E0E11));
    g.FillPath(&lg, &body);
    Pen edge(C(0x3C3C45), 1.4f);
    g.DrawPath(&edge, &body);
    /* buttons split */
    Pen seam(C(0x050507), 2.0f);
    g.DrawLine(&seam, cx, y0 + 2, cx, y0 + 78);
    g.DrawBezier(&seam, x0 + 3, y0 + 74, cx - 24, y0 + 86, cx + 24, y0 + 86, x0 + bw - 3, y0 + 74);
    /* wheel */
    FillRR(g, C(0x060608), cx - 8, y0 + 20, 16, 38, 8);
    FillRR(g, C(col, g_on ? 255 : 90), cx - 2.5f, y0 + 26, 5, 26, 2.5f);
    /* stage LEDs */
    for (int i = 0; i < NSTAGE; i++) {
        bool lit = i == g_cur && g_on;
        SolidBrush d(lit ? C(STAGE_COL[i]) : C(0x26262C));
        g.FillEllipse(&d, cx - 3 - (NSTAGE - 1) * 6.5f + i * 13.0f, y0 + 104, 6.0f, 6.0f);
    }
    /* bottom light bar */
    Pen bar(C(col, g_on ? 230 : 70), 3.0f);
    bar.SetStartCap(LineCapRound); bar.SetEndCap(LineCapRound);
    g.DrawArc(&bar, x0 + 14, y0 + bh - 96, bw - 28, 84.0f, 55, 70);
}

/* GAME tab: driver status, use toggle, notes, remove */
static void PaintGame(Graphics &g)
{
    WCHAR b[96];
    Section(g, IC_GAME, L"GAME MODE", 116);
    Txt(g, L"For games and Android emulators", RR - 260, 116, 260, 24, 12, C(COL_DIM2), AL_R);

    const WCHAR *title, *l1, *l2;
    DWORD col = COL_DIM, l2col = COL_DIM2;
    if (g_tool) {
        title = g_tool == 1 ? L"Installing the game driver\x2026" : L"Removing the game driver\x2026";
        l1 = L"Allow the Windows admin prompt.";
        l2 = L"Your mouse pauses for a moment.";
        col = COL_ACCENT;
    } else switch (g_gd.state) {
    case GD_RESTART:
        title = L"Restart Windows to finish"; col = 0xFFC400;
        l1 = L"The game driver is installed.";
        l2 = L"Game mode turns on after the restart.";
        break;
    case GD_REMOVE_RESTART:
        title = L"Restart Windows to finish removing"; col = 0xFFC400;
        l1 = L"The game driver is removed.";
        l2 = L"BD DPI uses the desktop engine now.";
        break;
    case GD_MISMATCH:
        title = L"Game driver version mismatch"; col = COL_RED;
        swprintf(b, 96, L"Installed: %d.%d.%d. BD DPI needs " GD_NEED_W L".", g_gd.major, g_gd.minor, g_gd.patch);
        l1 = b;
        l2 = L"Reinstall it to use game mode.";
        break;
    case GD_ACTIVE:
        if (g_gdErr) {
            title = L"The game driver refused the settings"; col = COL_RED;
            l1 = L"BD DPI uses the desktop engine instead.";
            l2 = L"Turn game mode off and on to try again.";
        } else if (!g_game) {
            title = L"Game mode off";
            l1 = L"Only the desktop engine is used.";
            l2 = L"Games are not scaled.";
        } else if (!g_on || UpdBlocked()) {
            title = L"Game mode ready";
            l1 = L"Turn the engine on to use it.";
            l2 = L"";
        } else if (!g_drvLive) {
            title = L"Turning on game mode\x2026"; col = COL_ACCENT;
            l1 = L"A change takes about 1 second.";
            l2 = L"";
        } else {
            title = L"Game mode active"; col = COL_GREEN;
            l1 = L"Stages and X / Y work in games too.";
            l2 = L"A stage change takes about 1 second.";
        }
        break;
    default:
        title = L"Game driver not installed";
        l1 = L"Games read raw mouse input.";
        l2 = L"Admin once. Mouse pauses briefly.";
        break;
    }
    if (!g_tool && g_toolRc == GD_RC_CANCELED) { l2 = L"The admin prompt was declined."; l2col = COL_RED; }
    else if (!g_tool && g_toolRc == GD_RC_FAILED) { l2 = L"The last driver step did not finish."; l2col = COL_RED; }
    else if (!g_tool && g_toolRc == GD_RC_FILES) { l2 = L"Files missing: reinstall BD DPI."; l2col = COL_RED; }

    /* status card */
    Box ib = HitBox(H_GINSTALL);
    REAL tw = (ib.w > 0 ? ib.x - 12 : RR - 16) - (RX + 48);
    FillRR(g, C(COL_CARD), RX, 156, RR - RX, 88, 10);
    Icon(g, IC_GAME, RX + 8, 156, 34, 54, 16, C(col));
    Txt(g, title, RX + 48, 166, tw, 24, 16, C(col == COL_DIM ? COL_TEXT : col), AL_L, F_HEAD);
    Txt(g, l1, RX + 48, 194, tw, 18, 12, C(COL_DIM));
    Txt(g, l2, RX + 48, 214, tw, 18, 12, C(l2col));
    if (ib.w > 0)
        Button(g, ib, IC_DOWNLOAD, g_gd.state == GD_MISMATCH ? L"REINSTALL DRIVER" : L"INSTALL GAME DRIVER",
               COL_ACCENT, 0x000000, g_hover == H_GINSTALL);

    /* use toggle */
    FillRR(g, C(COL_CARD), RX, 258, RR - RX, 54, 10);
    Icon(g, IC_POWER, RX + 8, 258, 34, 54, 15, C(COL_ACCENT));
    Txt(g, L"Use game mode", RX + 44, 266, 300, 20, 14, C(COL_TEXT), AL_L, F_HEAD);
    Txt(g, L"Send DPI stages and X / Y to the game driver", RX + 44, 286, 380, 18, 11, C(COL_DIM2));
    Toggle(g, RR - 56, 258 + 16, g_game, g_hover == H_GAME);

    /* notes */
    FillRR(g, C(0x0D1A1F), RX, 324, RR - RX, 72, 10);
    Icon(g, IC_INFO, RX + 10, 324, 30, 72, 14, C(COL_ACCENT));
    Txt(g, L"Uses the signed Raw Accel driver (MIT license). It replaces any", RX + 44, 330, RR - RX - 52, 20, 12, C(COL_DIM));
    Txt(g, L"Raw Accel settings while on. Anti-cheat in some games may block", RX + 44, 350, RR - RX - 52, 20, 12, C(COL_DIM));
    Txt(g, L"it. Without the driver, BD DPI still works on the desktop.", RX + 44, 370, RR - RX - 52, 20, 12, C(COL_DIM));

    Box rb = HitBox(H_GREMOVE);
    if (rb.w > 0) Button(g, rb, IC_DELETE, L"REMOVE GAME DRIVER", 0, COL_TEXT, g_hover == H_GREMOVE, true);
}

static void PaintMain(Graphics &g)
{
    WCHAR b[96];
    DWORD scol = g_on ? STAGE_COL[g_cur] : 0x3A3A44;

    /* the installed version, always visible next to the name */
    TitleBar(g, W, L"BD DPI", L"v" BDDPI_VERSION_W, g_hover == H_MIN ? 1 : g_hover == H_CLOSE ? 2 : 0, true);

    /* ---------- left panel */
    SolidBrush pan(C(COL_PANEL));
    g.FillRectangle(&pan, 0.0f, 44.0f, 280.0f, H - 44);
    Pen sep(C(COL_LINE), 1);
    g.DrawLine(&sep, 279.5f, 44.0f, 279.5f, H);
    DrawMouse(g, scol);
    swprintf(b, 96, L"%d", g_live);
    Txt(g, b, 0, 302, 280, 72, 52, C(g_on ? COL_TEXT : COL_DIM2), AL_C, F_NUM, FontStyleBold);
    swprintf(b, 96, L"DPI   \x00B7   STAGE %d", g_cur + 1);
    Txt(g, b, 0, 364, 280, 20, 12, C(COL_DIM), AL_C, F_NUM);
    {   /* status pill */
        const WCHAR *st = !g_on ? L"DISABLED" : UseDriver() && g_drvLive ? L"GAME MODE" : L"ACTIVE";
        DWORD sc2 = g_on ? COL_GREEN : COL_DIM2;
        FillRR(g, C(sc2, 28), 140 - 52, 394, 104, 24, 12);
        SolidBrush d(C(sc2)); g.FillEllipse(&d, 140 - 40.0f, 403.0f, 6.0f, 6.0f);
        Txt(g, st, 140 - 30, 394, 78, 24, 11, C(sc2), AL_L, F_HEAD);
    }
    {   /* engine card */
        Box e = HitBox(H_ENGINE);
        FillRR(g, C(g_hover == H_ENGINE ? COL_CARD2 : COL_CARD), e.x, e.y, e.w, e.h, 10);
        Icon(g, IC_POWER, e.x + 10, e.y, 30, e.h, 16, C(g_on ? COL_ACCENT : COL_DIM));
        Txt(g, L"ENGINE", e.x + 44, e.y + 8, 120, 20, 13, C(COL_TEXT), AL_L, F_HEAD);
        Txt(g, L"Ctrl + Alt + 0", e.x + 44, e.y + 27, 120, 18, 11, C(COL_DIM), AL_L, F_NUM);
        Toggle(g, e.x + e.w - 54, e.y + 16, g_on, g_hover == H_ENGINE);
    }

    /* ---------- tabs */
    static const WCHAR *tn[] = {L"DPI", L"AXIS", L"LATENCY", L"GAME"};
    static const WCHAR *ti[] = {IC_GAUGE, IC_MOVE, IC_ROCKET, IC_GAME};
    for (int i = 0; i < NTAB; i++) {
        Box t = HitBox(H_TAB0 + i);
        bool sel = g_tab == i, hov = g_hover == H_TAB0 + i;
        if (sel) FillRR(g, C(COL_CARD2), t.x, t.y, t.w, t.h, 8);
        else if (hov) FillRR(g, C(COL_CARD), t.x, t.y, t.w, t.h, 8);
        Icon(g, ti[i], t.x + 14, t.y, 18, t.h, 13, C(sel ? COL_ACCENT : COL_DIM));
        Txt(g, tn[i], t.x + 40, t.y, t.w - 44, t.h, 14, C(sel ? COL_TEXT : COL_DIM), AL_L, F_HEAD);
        if (sel) FillRR(g, C(COL_ACCENT), t.x + 14, t.y + t.h - 3, t.w - 28, 3, 1.5f);
    }
    g.DrawLine(&sep, RX, 104.5f, RR, 104.5f);

    /* ---------- tab content */
    if (g_tab == 0) {
        Section(g, IC_GAUGE, L"DPI STAGES", 116);
        Txt(g, L"Arrow keys \x00B1" L"50   Shift \x00B1" L"10   Ctrl \x00B1" L"5   Scroll \x00B1" L"50", RR - 380, 116, 380, 24, 12, C(COL_DIM2), AL_R);
        /* track */
        FillRR(g, C(0x1E1E24), TX0, TRACK_Y - 2, TX1 - TX0, 4, 2);
        for (int v = 1000; v < DPI_MAX; v += 1000) {
            REAL x = DpiToX(v);
            SolidBrush tk(C(0x34343C)); g.FillRectangle(&tk, x - .5f, TRACK_Y + 6, 1.0f, 5.0f);
        }
        Txt(g, L"100", TX0 - 10, TRACK_Y + 10, 60, 18, 11, C(COL_DIM2), AL_L, F_NUM);
        Txt(g, L"8000", TX1 - 50, TRACK_Y + 10, 60, 18, 11, C(COL_DIM2), AL_R, F_NUM);
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < NSTAGE; i++) {
                bool sel = i == g_cur;
                if (sel != (pass == 1)) continue;
                /* the stages stay where they are; the big handle is the DPI in use now */
                REAL x = DpiToX(sel ? g_live : g_dpi[i]), r = sel ? 9.0f : 6.0f;
                if (sel) {
                    SolidBrush gl(C(STAGE_COL[i], 45)); g.FillEllipse(&gl, x - 16, TRACK_Y - 16, 32.0f, 32.0f);
                    swprintf(b, 96, L"%d", g_live);
                    FillRR(g, C(STAGE_COL[i]), x - 30, TRACK_Y - 44, 60, 22, 6);
                    Txt(g, b, x - 30, TRACK_Y - 44, 60, 22, 13, C(0x000000), AL_C, F_NUM, FontStyleBold);
                }
                SolidBrush d(C(STAGE_COL[i], sel ? 255 : 170));
                g.FillEllipse(&d, x - r, TRACK_Y - r, r * 2, r * 2);
                if (sel) { Pen pr(C(0xFFFFFF), 2); g.DrawEllipse(&pr, x - r, TRACK_Y - r, r * 2, r * 2); }
            }
        /* chips */
        for (int i = 0; i < NSTAGE; i++) {
            Box c = HitBox(H_CHIP0 + i);
            bool sel = i == g_cur, hov = g_hover == H_CHIP0 + i;
            FillRR(g, C(sel ? COL_CARD2 : hov ? 0x151519 : COL_CARD), c.x, c.y, c.w, c.h, 10);
            LineRR(g, sel ? C(STAGE_COL[i]) : C(COL_LINE), c.x + .5f, c.y + .5f, c.w - 1, c.h - 1, 10, sel ? 1.6f : 1);
            SolidBrush d(C(STAGE_COL[i])); g.FillEllipse(&d, c.x + 9, c.y + 15, 7.0f, 7.0f);
            bool filt = STAGE_FEEL[i].curve.on && g_filter > 0;
            swprintf(b, 96, filt ? L"FILTER" : L"STAGE %d", i + 1);
            Txt(g, b, c.x + 19, c.y + 8, c.w - 20, 22, 10, C(filt ? STAGE_COL[i] : COL_DIM), AL_L, F_HEAD);
            swprintf(b, 96, L"%d", g_dpi[i]);
            Txt(g, b, c.x + 8, c.y + 28, c.w - 9, 32, 20, C(sel ? COL_TEXT : 0xB8B8C2), AL_L, F_NUM, FontStyleBold);
        }
        g.DrawLine(&sep, RX, 314.5f, RR, 314.5f);
        /* native dpi */
        Section(g, IC_TARGET, L"NATIVE MOUSE DPI", 326);
        Txt(g, L"Your mouse's real DPI (office mice: 800 - 1600)", RX, 352, 330, 20, 12, C(COL_DIM2));
        Box m = HitBox(H_NMINUS), p = HitBox(H_NPLUS);
        FillRR(g, C(g_hover == H_NMINUS ? 0x24242A : COL_CARD2), m.x, m.y, m.w, m.h, 8);
        FillRR(g, C(g_hover == H_NPLUS ? 0x24242A : COL_CARD2), p.x, p.y, p.w, p.h, 8);
        Icon(g, IC_MINUS, m.x, m.y, m.w, m.h, 12, C(COL_TEXT));
        Icon(g, IC_PLUS, p.x, p.y, p.w, p.h, 12, C(COL_TEXT));
        FillRR(g, C(g_hover == H_NVAL ? COL_CARD2 : COL_CARD), m.x + 42, m.y, 84, 36, 8);
        if (g_hover == H_NVAL) LineRR(g, C(COL_ACCENT, 140), m.x + 42.5f, m.y + .5f, 83, 35, 8);
        swprintf(b, 96, L"%d", g_base);
        Txt(g, b, m.x + 42, m.y, 84, 36, 18, C(COL_TEXT), AL_C, F_NUM, FontStyleBold);
        if (const StageFeel *fe = CurrentFeel())
            swprintf(b, 96, L"Speed multiplier   X \x00D7%.2f    Y \x00D7%.2f    %s filter, up to \x00D7%.4g  (Ctrl+Alt+F)",
                     (double)g_sx, (double)g_sy, FILTER_NAME[g_filter], fe->curve.capOut);
        else
            swprintf(b, 96, L"Speed multiplier   X \x00D7%.2f    Y \x00D7%.2f", (double)g_sx, (double)g_sy);
        Txt(g, b, RX, 384, RR - RX, 22, 12, C(COL_DIM), AL_L, F_NUM);
    } else if (g_tab == 1) {
        Section(g, IC_MOVE, L"AXIS SENSITIVITY", 116);
        Box lk = HitBox(H_LINK);
        Icon(g, IC_LINK, lk.x + 6, lk.y, 18, lk.h, 13, C(g_link ? COL_ACCENT : COL_DIM));
        Txt(g, L"LINK X / Y", lk.x + 30, lk.y, 90, lk.h, 12, C(COL_DIM), AL_L, F_HEAD);
        Toggle(g, RR - 40, lk.y + 6, g_link, g_hover == H_LINK);
        const WCHAR *ax[2] = {L"X  AXIS", L"Y  AXIS"};
        int val[2] = {g_xs, g_ys};
        REAL cy[2] = {186, 252};
        for (int i = 0; i < 2; i++) {
            FillRR(g, C(COL_CARD), RX, cy[i] - 27, RR - RX, 54, 10);
            Txt(g, ax[i], RX + 16, cy[i] - 12, 80, 24, 13, C(COL_TEXT), AL_L, F_HEAD);
            Slider(g, SL0, SL1, cy[i], (val[i] - 10) / 390.0f, g_hover == H_XS + i || g_drag == H_XS + i);
            swprintf(b, 96, L"%d%%", val[i]);
            Txt(g, b, SL1 + 14, cy[i] - 14, RR - SL1 - 28, 28, 18, C(COL_TEXT), AL_R, F_NUM, FontStyleBold);
        }
        /* exact aim: no pointer acceleration, so fast and slow moves match */
        FillRR(g, C(g_hover == H_EXACT ? COL_CARD2 : COL_CARD), RX, 300, RR - RX, 62, 10);
        Icon(g, IC_TARGET, RX + 8, 300, 34, 62, 15, C(COL_ACCENT));
        Txt(g, L"Exact aim  (no acceleration)", RX + 44, 308, 360, 22, 14, C(COL_TEXT), AL_L, F_HEAD);
        Txt(g, L"Fast or slow, same speed. Windows setting back on exit.", RX + 44, 332, RR - RX - 120, 20, 11, C(COL_DIM2));
        Toggle(g, RR - 56, 300 + 20, g_exact, g_hover == H_EXACT);
        swprintf(b, 96, L"Effective speed   X \x00D7%.3f    Y \x00D7%.3f", (double)g_sx, (double)g_sy);
        Txt(g, b, RX, 384, RR - RX, 22, 12, C(COL_DIM), AL_L, F_NUM);
    } else if (g_tab == 2) {
        Section(g, IC_ROCKET, L"LOW LATENCY", 116);
        Txt(g, L"Session only. Restored on exit.", RR - 260, 116, 260, 24, 12, C(COL_DIM2), AL_R);
        static const WCHAR *tt[4] = {L"Low latency mode", L"Key repeat delay", L"Key repeat rate", L"Instant keys"};
        static const WCHAR *dd[4] = {L"0.5 ms system timer + high priority input",
                                     L"Wait before a held key repeats",
                                     L"Repeats per second when held",
                                     L"Turn off Filter Keys input delay"};
        static const WCHAR *ii[4] = {IC_ROCKET, IC_KEYBOARD, IC_KEYBOARD, IC_CHECK};
        for (int i = 0; i < 4; i++) {
            REAL y = LAT_Y[i];
            FillRR(g, C(COL_CARD), RX, y, RR - RX, 54, 10);
            Icon(g, ii[i], RX + 8, y, 34, 54, 15, C(COL_ACCENT));
            Txt(g, tt[i], RX + 44, y + 8, 200, 20, 14, C(COL_TEXT), AL_L, F_HEAD);
            Txt(g, dd[i], RX + 44, y + 28, (i == 0 || i == 3) ? 380.0f : 196.0f, 18, 11, C(COL_DIM2));
        }
        Toggle(g, RR - 56, LAT_Y[0] + 16, g_lowlat, g_hover == H_LL);
        Toggle(g, RR - 56, LAT_Y[3] + 16, g_nofk, g_hover == H_FK);
        int kd = g_kd, kr = g_kr;
        if (kd < 0) SystemParametersInfoW(SPI_GETKEYBOARDDELAY, 0, &kd, 0);
        if (kr < 0) SystemParametersInfoW(SPI_GETKEYBOARDSPEED, 0, &kr, 0);
        Slider(g, KS0, KS1, LAT_Y[1] + 27, kd / 3.0f, g_hover == H_KD || g_drag == H_KD);
        Slider(g, KS0, KS1, LAT_Y[2] + 27, kr / 31.0f, g_hover == H_KR || g_drag == H_KR);
        swprintf(b, 96, L"%d ms", 250 + kd * 250);
        Txt(g, b, KS1 + 10, LAT_Y[1], RR - KS1 - 22, 54, 16, C(COL_TEXT), AL_R, F_NUM, FontStyleBold);
        swprintf(b, 96, L"%.0f /s", 2.5 + kr * (27.5 / 31.0));
        Txt(g, b, KS1 + 10, LAT_Y[2], RR - KS1 - 22, 54, 16, C(COL_TEXT), AL_R, F_NUM, FontStyleBold);
        Button(g, HitBox(H_PRESET), IC_ROCKET, L"APPLY GAMING PRESET", COL_ACCENT, 0x000000, g_hover == H_PRESET);
    } else {
        PaintGame(g);
    }

    /* ---------- footer */
    g.DrawLine(&sep, RX, 454.5f, RR, 454.5f);
    Box s = HitBox(H_STARTUP);
    Toggle(g, s.x, s.y + 5, StartupOn(), g_hover == H_STARTUP);
    Txt(g, L"Start with Windows", s.x + 50, s.y, 170, s.h, 13, C(COL_DIM));
    /* hotkeys live in the title bar now; the footer's right side is about updates */
    Icon(g, IC_KEYBOARD, 230, 0, 20, 44, 12, C(COL_DIM2));
    Txt(g, L"Alt+\x2191/\x2193 stage   Ctrl+Alt+\x2190/\x2192 DPI \x00B1" L"50   Ctrl+Alt+1-7 select", 254, 0, 330, 44, 11, C(COL_DIM2), AL_L, F_NUM);

    /* ---------- updates */
    WCHAR latest[40] = L"";
    MultiByteToWideChar(CP_UTF8, 0, g_updLatest, -1, latest, 40);
    {   /* version, update state, and the check / update button */
        WCHAR st[96];
        /* short words: the footer only has room for a few (the version is in the title bar) */
        if (g_updState == 1) swprintf(st, 96, L"Downloading\x2026");
        else if (g_updState == 2) swprintf(st, 96, L"Download failed");
        else if (g_updChecking) swprintf(st, 96, L"Checking\x2026");
        else if (g_updBehind > 0) swprintf(st, 96, L"%s ready", latest);
        else if (g_updCheckFailed) swprintf(st, 96, L"No internet");
        else if (g_updChecked) swprintf(st, 96, L"Up to date");
        else swprintf(st, 96, L"v%s", BDDPI_VERSION_W);
        Box cb = HitBox(H_CHECK);
        Txt(g, st, RX + 220, cb.y, cb.x - RX - 230, cb.h, 12, C(g_updBehind > 0 ? COL_ACCENT : g_updChecked && !g_updCheckFailed ? COL_GREEN : COL_DIM), AL_R, F_NUM);
        Button(g, cb, IC_DOWNLOAD, g_updBehind > 0 ? L"UPDATE NOW" : L"CHECK FOR UPDATES",
               g_updBehind > 0 ? COL_ACCENT : 0, g_updBehind > 0 ? 0x000000 : COL_TEXT, g_hover == H_CHECK, g_updBehind == 0);
    }
    const WCHAR *label = g_updState == 1 ? L"DOWNLOADING\x2026" : g_updState == 2 ? L"TRY AGAIN" : NULL;
    if (UpdBlocked()) {
        SolidBrush dim(C(COL_BG, 225));
        g.FillRectangle(&dim, 0.0f, 44.0f, W, H - 44);
        REAL cx = W / 2 - 230, cy = 130;
        FillRR(g, C(COL_CARD), cx, cy, 460, 254, 14);
        LineRR(g, C(COL_LINE), cx + .5f, cy + .5f, 459, 253, 14);
        Icon(g, IC_DOWNLOAD, cx, cy + 22, 460, 40, 26, C(COL_ACCENT));
        Txt(g, L"Update required", cx, cy + 66, 460, 30, 20, C(COL_TEXT), AL_C, F_HEAD);
        swprintf(b, 96, L"You missed %d updates. BD DPI %s is paused", g_updBehind, BDDPI_VERSION_W);
        Txt(g, b, cx + 20, cy + 102, 420, 20, 13, C(COL_DIM), AL_C);
        swprintf(b, 96, L"until you update to %s.", latest);
        Txt(g, b, cx + 20, cy + 122, 420, 20, 13, C(COL_DIM), AL_C);
        Button(g, HitBox(H_UPDATE), IC_DOWNLOAD, label ? label : L"UPDATE NOW", COL_ACCENT, 0x000000, g_hover == H_UPDATE);
        if (g_updState == 2)
            Txt(g, L"Download failed. Check the internet and try again.", cx, cy + 218, 460, 20, 11, C(COL_RED), AL_C);
    } else if (g_updBehind > 0) {
        swprintf(b, 96, L"UPDATE %s", latest);
        Button(g, HitBox(H_UPDATE), IC_DOWNLOAD, label ? label : b, COL_ACCENT, 0x000000, g_hover == H_UPDATE);
    }
}

/* ========================================================= interaction */
static void DragTo(int id, REAL x)
{
    if (id == H_TRACK) { int v = XToDpi(x); if (v != g_live) { g_live = v; UpdateEngine(); } }
    else if (id == H_XS || id == H_YS) {
        REAL f = (x - SL0) / (SL1 - SL0);
        int v = Clamp(10 + (int)floorf(f * 390 + 0.5f), 10, 400);
        if (id == H_XS || g_link) g_xs = v;
        if (id == H_YS || g_link) g_ys = v;
        UpdateEngine();
    } else if (id == H_KD || id == H_KR) {
        REAL f = (x - KS0) / (KS1 - KS0);
        if (id == H_KD) g_kd = Clamp((int)floorf(f * 3 + 0.5f), 0, 3);
        else g_kr = Clamp((int)floorf(f * 31 + 0.5f), 0, 31);
        ApplyTuning(); SaveSettings(); Redraw();
    }
}

/* ===================================================== typing a number */
/* A small edit box over the native DPI value or a stage card: Enter or
   clicking elsewhere keeps the number (clamped to the allowed range), Esc
   cancels. */
#define WM_EDITDONE (WM_APP + 9)            /* wParam 1 = keep the typed value */
static HWND    g_edit = NULL;
static int     g_editId = 0;
static WNDPROC g_editOld = NULL;
static HFONT   g_editFont = NULL;

static LRESULT CALLBACK EditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_KEYDOWN && (wp == VK_RETURN || wp == VK_ESCAPE)) {
        PostMessageW(g_wnd, WM_EDITDONE, wp == VK_RETURN, 0);
        return 0;
    }
    if (msg == WM_CHAR && (wp == '\r' || wp == 27)) return 0;          /* no beep */
    if (msg == WM_KILLFOCUS) PostMessageW(g_wnd, WM_EDITDONE, 1, 0);
    return CallWindowProcW(g_editOld, h, msg, wp, lp);
}

static void BeginEdit(int id)
{
    if (g_edit) return;
    Box b = HitBox(id);
    int value = id == H_NVAL ? g_base : g_dpi[id - H_CHIP0];
    /* a stage card: the box covers its number line only */
    if (id != H_NVAL) { b.y += 30; b.h = 32; b.x += 10; b.w -= 20; }
    int x = (int)(b.x * g_ui), y = (int)(b.y * g_ui), w = (int)(b.w * g_ui), hh = (int)(b.h * g_ui);
    g_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_NUMBER | ES_CENTER | ES_AUTOHSCROLL,
                             x, y + (hh - (int)(24 * g_ui)) / 2, w, (int)(24 * g_ui), g_wnd, NULL, g_inst, NULL);
    if (!g_edit) return;
    g_editId = id;
    if (!g_editFont)
        g_editFont = CreateFontW(-(int)(18 * g_ui), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                 CLEARTYPE_QUALITY, 0, L"Bahnschrift");
    SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_editFont, TRUE);
    SendMessageW(g_edit, EM_SETLIMITTEXT, 5, 0);
    WCHAR t[16]; swprintf(t, 16, L"%d", value);
    SetWindowTextW(g_edit, t);
    g_editOld = (WNDPROC)SetWindowLongPtrW(g_edit, GWLP_WNDPROC, (LONG_PTR)EditProc);
    SetFocus(g_edit);
    SendMessageW(g_edit, EM_SETSEL, 0, -1);                              /* type over it */
}

static void EndEdit(bool keep)
{
    if (!g_edit) return;
    HWND e = g_edit; g_edit = NULL;
    if (keep) {
        WCHAR t[16] = L""; GetWindowTextW(e, t, 16);
        int v = _wtoi(t);
        if (t[0]) {
            if (g_editId == H_NVAL) g_base = Clamp(v, 100, 20000);
            else g_dpi[g_editId - H_CHIP0] = Clamp(v, DPI_MIN, DPI_MAX);
            if (g_editId != H_NVAL) g_cur = g_editId - H_CHIP0;
            UpdateEngine();
        }
    }
    DestroyWindow(e);
    SetFocus(g_wnd);
    Redraw();
}

/* ============================================================ updates */
static DWORD WINAPI UpdCheckThread(LPVOID)
{
    bool ok = UpdFetchTags(g_updFetched, sizeof g_updFetched);
    PostMessageW(g_wnd, WM_UPDCHECK, ok ? 1 : 0, 0);
    return 0;
}
static void CheckForUpdates(void)
{
    HANDLE t = CreateThread(NULL, 0, UpdCheckThread, NULL, 0, NULL);
    if (t) CloseHandle(t);
}
static DWORD WINAPI UpdDownloadThread(LPVOID)
{
    bool ok = g_updLatest[0] && UpdDownload(g_updLatest, g_updFile, MAX_PATH);
    PostMessageW(g_wnd, WM_UPDDONE, ok ? 1 : 0, 0);
    return 0;
}
static void StartUpdate(void)
{
    if (g_updState == 1 || !g_updLatest[0]) return;
    g_updState = 1; Redraw();
    HANDLE t = CreateThread(NULL, 0, UpdDownloadThread, NULL, 0, NULL);
    if (t) CloseHandle(t); else { g_updState = 2; Redraw(); }
}
static void ShowMain(void);
/* a fresh release list arrived: recount, save, and react */
static void OnUpdateList(void)
{
    bool wasBlocked = UpdBlocked();
    strncpy_s(g_updTags, g_updFetched, _TRUNCATE);
    SaveUpdateList();
    g_updBehind = UpdBehind(g_updTags, g_updLatest, sizeof g_updLatest);
    if (UpdBlocked() != wasBlocked) UpdateEngine();
    if (UpdBlocked()) ShowMain();
    else if (g_updBehind > 0 && !g_updNotified) {
        g_updNotified = true;
        NOTIFYICONDATAW n = g_nid;
        n.uFlags = NIF_INFO;
        WCHAR latest[40]; MultiByteToWideChar(CP_UTF8, 0, g_updLatest, -1, latest, 40);
        swprintf(n.szInfoTitle, 64, L"BD DPI %s is available", latest);
        wcscpy_s(n.szInfo, L"Open BD DPI and click UPDATE. If you skip two updates, BD DPI pauses until you update.");
        n.dwInfoFlags = NIIF_INFO;
        Shell_NotifyIconW(NIM_MODIFY, &n);
    }
    Redraw();
}

/* ========================================================== game driver */
static DWORD WINAPI GameToolThread(LPVOID p)
{
    int rc = GdWaitElevated((HANDLE)p);
    PostMessageW(g_wnd, WM_GAMETOOL, (WPARAM)rc, 0);
    return 0;
}

/* install / remove in one elevated step (BDDpi.exe /install-game-driver) */
static void RunGameTool(bool install)
{
    if (g_tool) return;
    g_toolRc = -1;
    if (!GdFilesOk(g_drvDir)) { g_toolRc = GD_RC_FILES; Redraw(); return; }
    if (!install && (g_drvLive || g_gameDirty)) GdApply(false, 1000, 1);
    bool canceled = false;
    HANDLE h = GdRunElevated(g_wnd, g_exe, install, &canceled);
    if (!h) { g_toolRc = canceled ? GD_RC_CANCELED : GD_RC_FAILED; Redraw(); return; }
    g_tool = install ? 1 : 2;
    HANDLE t = CreateThread(NULL, 0, GameToolThread, h, 0, NULL);
    if (t) CloseHandle(t);
    else { CloseHandle(h); g_tool = 0; g_toolRc = GD_RC_FAILED; }
    Redraw();
}

static void Click(int id, REAL x, REAL y)
{
    switch (id) {
    case H_GAME: g_game = !g_game; g_gdErr = false; g_gd = GdQuery(); UpdateEngine(); break;
    case H_GINSTALL: RunGameTool(true); break;
    case H_GREMOVE: RunGameTool(false); break;
    case H_TAB3: g_tab = 3; if (!g_tool) g_gd = GdQuery(); UpdateEngine(); break;
    case H_UPDATE: StartUpdate(); break;
    case H_NVAL: BeginEdit(H_NVAL); break;
    case H_CHECK:
        if (g_updBehind > 0) StartUpdate();
        else if (!g_updChecking) { g_updChecking = true; Redraw(); CheckForUpdates(); }
        break;
    case H_MIN: ShowWindow(g_wnd, SW_MINIMIZE); break;
    case H_CLOSE: ShowWindow(g_wnd, SW_HIDE); break;
    case H_TAB0: case H_TAB1: case H_TAB2: g_tab = id - H_TAB0; Redraw(); break;
    case H_ENGINE: Toggle(); break;
    case H_STARTUP: SetStartup(!StartupOn()); Redraw(); break;
    case H_CHIP0: case H_CHIP1: case H_CHIP2: case H_CHIP3: case H_CHIP4: case H_CHIP5: case H_CHIP6:
        SelectStage(id - H_CHIP0, true);   /* popup + sound; also puts a fine-tuned DPI back to the stage */
        break;
    case H_NMINUS: g_base = Clamp(g_base - 50, 100, 20000); UpdateEngine(); break;
    case H_NPLUS:  g_base = Clamp(g_base + 50, 100, 20000); UpdateEngine(); break;
    case H_LINK: g_link = !g_link; if (g_link) g_ys = g_xs; UpdateEngine(); break;
    case H_EXACT: g_exact = !g_exact; UpdateEngine(); break;
    case H_LL: g_lowlat = !g_lowlat; ApplyTuning(); SaveSettings(); Redraw(); break;
    case H_FK: g_nofk = !g_nofk; ApplyTuning(); SaveSettings(); Redraw(); break;
    case H_PRESET:
        g_lowlat = true; g_nofk = true; g_kd = 0; g_kr = 31;
        ApplyTuning(); SaveSettings(); Redraw(); break;
    case H_TRACK:
        /* the slider: grab it anywhere and drag; the stages stay as they are */
        DragTo(H_TRACK, x);
        g_drag = H_TRACK; SetCapture(g_wnd);
        break;
    case H_XS: case H_YS: case H_KD: case H_KR:
        g_drag = id; SetCapture(g_wnd); DragTo(id, x); break;
    }
    (void)y;
}

static void Wheel(int id, int dir)
{
    /* over the stages the wheel moves to the next / previous stage (their DPI is fixed) */
    if (id == H_TRACK) {
        int step = (GetKeyState(VK_SHIFT) & 0x8000) ? 1 : 50;
        int v = Clamp(g_live + dir * step, DPI_MIN, DPI_MAX);
        if (v != g_live) { g_live = v; UpdateEngine(); }
    } else if (id >= H_CHIP0 && id <= H_CHIP6) {
        int i = Clamp(g_cur + dir, 0, NSTAGE - 1);
        if (i != g_cur) SelectStage(i, true);
    } else if (id == H_NMINUS || id == H_NPLUS) { g_base = Clamp(g_base + dir * 50, 100, 20000); UpdateEngine(); }
    else if (id == H_XS || id == H_YS) {
        if (id == H_XS || g_link) g_xs = Clamp(g_xs + dir * 5, 10, 400);
        if (id == H_YS || g_link) g_ys = Clamp(g_ys + dir * 5, 10, 400);
        UpdateEngine();
    }
}

static void TrayMenu(void)
{
    POINT p;
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, ID_SHOW, L"Open BD DPI");
    AppendMenuW(m, MF_STRING | (g_on ? MF_CHECKED : 0), ID_TOGGLE, L"Engine enabled");
    HMENU fm = CreatePopupMenu();
    for (int i = 0; i < NFILTER; i++)
        AppendMenuW(fm, MF_STRING | (i == g_filter ? MF_CHECKED : 0), ID_FILTER0 + i, FILTER_NAME[i]);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)fm, L"1600 filter  (Ctrl+Alt+F)");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ID_EXIT, L"Exit");
    GetCursorPos(&p);
    SetForegroundWindow(g_wnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, p.x, p.y, 0, g_wnd, NULL);
    DestroyMenu(m);
}

static void ShowMain(void)
{
    ShowWindow(g_wnd, SW_SHOW);
    if (IsIconic(g_wnd)) ShowWindow(g_wnd, SW_RESTORE);
    SetForegroundWindow(g_wnd);
}

static LRESULT CALLBACK MainProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: PaintBuffered(h, g_ui, PaintMain); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST: {
        POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(h, &p);
        REAL x = (REAL)(p.x / g_ui), y = (REAL)(p.y / g_ui);
        if (y < 44 && x < W - 92) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_MOUSEMOVE: {
        REAL x = (REAL)(GET_X_LPARAM(lp) / g_ui), y = (REAL)(GET_Y_LPARAM(lp) / g_ui);
        if (g_drag) { DragTo(g_drag, x); return 0; }
        int hv = HitTest(x, y);
        if (hv != g_hover) {
            TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, h, 0};
            TrackMouseEvent(&t);
            g_hover = hv; Redraw();
        }
        return 0;
    }
    case WM_MOUSELEAVE: if (g_hover) { g_hover = 0; Redraw(); } return 0;
    case WM_LBUTTONDOWN: {
        REAL x = (REAL)(GET_X_LPARAM(lp) / g_ui), y = (REAL)(GET_Y_LPARAM(lp) / g_ui);
        Click(HitTest(x, y), x, y);
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        /* double-click a stage card to type its DPI */
        REAL x = (REAL)(GET_X_LPARAM(lp) / g_ui), y = (REAL)(GET_Y_LPARAM(lp) / g_ui);
        int id = HitTest(x, y);
        Click(id, x, y);                 /* stages are fixed: no typing there */
        return 0;
    }
    case WM_KEYDOWN: {
        /* arrows on the DPI tab: 50 at a time, Shift 10, Ctrl 5; hold to keep going */
        int dir = wp == VK_RIGHT || wp == VK_UP ? 1 : wp == VK_LEFT || wp == VK_DOWN ? -1 : 0;
        if (!dir || g_tab != 0 || g_drag || UpdBlocked()) break;
        NudgeDpi(dir, ArrowStep((GetKeyState(VK_SHIFT) & 0x8000) != 0, (GetKeyState(VK_CONTROL) & 0x8000) != 0), false);
        return 0;
    }
    case WM_CTLCOLOREDIT:
        if ((HWND)lp == g_edit) {
            static HBRUSH br = CreateSolidBrush(RGB(0x19, 0x19, 0x1E));
            SetTextColor((HDC)wp, RGB(0xF2, 0xF2, 0xF5));
            SetBkColor((HDC)wp, RGB(0x19, 0x19, 0x1E));
            return (LRESULT)br;
        }
        break;
    case WM_EDITDONE: EndEdit(wp != 0); return 0;
    case WM_LBUTTONUP: if (g_drag) { g_drag = 0; ReleaseCapture(); Redraw(); } return 0;
    case WM_MOUSEWHEEL: {
        POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(h, &p);
        Wheel(HitTest((REAL)(p.x / g_ui), (REAL)(p.y / g_ui)), GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1 : -1);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && g_hover > H_CLOSE) { SetCursor(LoadCursorW(NULL, IDC_HAND)); return TRUE; }
        break;
    case WM_COMMAND:
        if (LOWORD(wp) == ID_SHOW) ShowMain();
        else if (LOWORD(wp) == ID_TOGGLE) Toggle();
        else if (LOWORD(wp) == ID_EXIT) DestroyWindow(h);
        else if (LOWORD(wp) >= ID_FILTER0 && LOWORD(wp) < ID_FILTER0 + NFILTER) SetFilter(LOWORD(wp) - ID_FILTER0, true);
        return 0;
    case WM_TIMER:
        if (wp == TM_UPDATE) { SetTimer(h, TM_UPDATE, UPD_EVERY, NULL); CheckForUpdates(); }
        else if (wp == TM_PTR) PointerKeepFlat();
        else if (wp == TM_SAVE) { KillTimer(h, TM_SAVE); SaveSettings(); }
        return 0;
    case WM_SETTINGCHANGE:
        if (wp == SPI_SETMOUSE || wp == SPI_SETMOUSESPEED) PointerKeepFlat();
        break;
    case WM_UPDCHECK:
        g_updChecking = false;
        g_updCheckFailed = !wp;
        if (wp) { g_updChecked = true; OnUpdateList(); }
        Redraw();
        return 0;
    case WM_UPDDONE:
        if (wp) {
            /* the installer closes this app, installs, and starts the new version */
            if ((INT_PTR)ShellExecuteW(NULL, L"open", g_updFile, L"/silent /run", NULL, SW_SHOWNORMAL) > 32) return 0;
        }
        g_updState = 2; Redraw();
        return 0;
    case WM_HOTKEY:
        if (UpdBlocked()) { ShowMain(); return 0; }
        if (wp == HK_NEXT || wp == HK_ANEXT) SelectStage(g_cur + 1, true);
        else if (wp == HK_PREV || wp == HK_APREV) SelectStage(g_cur - 1, true);
        else if (wp == HK_TOGGLE) Toggle();
        else if (wp == HK_FILTER) SetFilter(g_filter + 1, true);
        else if (wp == HK_UP || wp == HK_DOWN) NudgeDpi(wp == HK_UP ? 1 : -1, 50, true);
        else if (wp >= HK_P0 && wp < HK_P0 + NSTAGE) SelectStage((int)wp - HK_P0, true);
        return 0;
    case WM_TRAY:
        if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) ShowMain();
        else if (lp == WM_RBUTTONUP) TrayMenu();
        return 0;
    case WM_GAMEDRV:
        if (wp) {
            g_drvLive = lp != 0;
            g_gameDirty = lp != 0;
        } else {
            /* refused: fall back to the hook; nothing to clean if the driver is gone */
            g_drvLive = false;
            if (lp) g_gdErr = true;
            g_gd = GdQuery();
            if (g_gd.state != GD_ACTIVE) g_gameDirty = false;
        }
        SetHook();
        PutI(L"GameWritten", g_gameDirty);
        Redraw();
        return 0;
    case WM_GAMETOOL:
        g_tool = 0;
        g_toolRc = (int)wp;
        g_gdErr = false;
        g_gd = GdQuery();
        UpdateEngine();
        return 0;
    case WM_APPQUIT: DestroyWindow(h); return 0;
    case WM_CLOSE: ShowWindow(h, SW_HIDE); return 0;
    case WM_ENDSESSION: if (wp) { RestoreAll(); SaveSettings(); } return 0;
    case WM_DESTROY:
        RestoreAll();
        SaveSettings();
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        HookRun(false);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* ================================================================ main */
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmd, int show)
{
    if (cmd && wcsstr(cmd, L"/exit")) {           /* used by the uninstaller */
        HWND w = FindWindowW(L"BDDpiMain", NULL);
        if (w) {
            DWORD pid = 0; GetWindowThreadProcessId(w, &pid);
            HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid);
            PostMessageW(w, WM_APPQUIT, 0, 0);
            if (p) { WaitForSingleObject(p, 5000); CloseHandle(p); }
        }
        return 0;
    }

    /* elevated helper: install / remove the game driver, then exit with GD_RC_* */
    if (cmd && (wcsstr(cmd, GD_ARG_INSTALL) || wcsstr(cmd, GD_ARG_REMOVE))) {
        WCHAR d[MAX_PATH];
        GetModuleFileNameW(NULL, d, MAX_PATH);
        WCHAR *s = wcsrchr(d, L'\\');
        if (s) *s = 0;
        wcscat_s(d, L"\\driver");
        return GdElevatedMain(d, wcsstr(cmd, GD_ARG_INSTALL) != NULL);
    }

    HANDLE mtx = CreateMutexW(NULL, TRUE, L"BDDPI_single_instance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND w = FindWindowW(L"BDDpiMain", NULL);
        if (w) PostMessageW(w, WM_TRAY, 0, WM_LBUTTONUP);
        return 0;
    }

    g_inst = inst;
    SetProcessDPIAware();
    GdiplusStartupInput gsi;
    GdiplusStartup(&g_gdip, &gsi, NULL);

    GetModuleFileNameW(NULL, g_exe, MAX_PATH);
    WCHAR dir[MAX_PATH];
    SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, dir);
    wcscat_s(dir, L"\\BD DPI");
    CreateDirectoryW(dir, NULL);
    swprintf(g_ini, MAX_PATH, L"%s\\settings.ini", dir);
    LoadSettings();
    PointerRecover();

    HDC dc = GetDC(NULL);
    g_ui = GetDeviceCaps(dc, LOGPIXELSY) / 96.0;
    ReleaseDC(NULL, dc);

    g_icon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
    g_iconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                 GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    if (!g_icon) g_icon = g_iconSm = LoadIconW(NULL, IDI_APPLICATION);

    WNDCLASSEXW wc = {sizeof wc};
    wc.style = CS_DROPSHADOW | CS_DBLCLKS;     /* double-click a stage to type it */
    wc.lpfnWndProc = MainProc;
    wc.hInstance = inst;
    wc.hIcon = g_icon;
    wc.hIconSm = g_iconSm;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"BDDpiMain";
    RegisterClassExW(&wc);
    wc.style = 0;
    wc.lpfnWndProc = OsdProc;
    wc.lpszClassName = L"BDDpiOSD";
    RegisterClassExW(&wc);

    int ww = (int)(W * g_ui), wh = (int)(H * g_ui);
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    g_wnd = CreateWindowExW(WS_EX_APPWINDOW, L"BDDpiMain", L"BD DPI",
                            WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX,
                            (wa.left + wa.right - ww) / 2, (wa.top + wa.bottom - wh) / 2, ww, wh,
                            NULL, NULL, inst, NULL);
    NiceFrame(g_wnd);
    g_osd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
                            L"BDDpiOSD", L"", WS_POPUP, 0, 0, 10, 10, NULL, NULL, inst, NULL);
    SetLayeredWindowAttributes(g_osd, 0, 240, LWA_ALPHA);

    g_nid.cbSize = sizeof g_nid;
    g_nid.hWnd = g_wnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = g_iconSm;
    wcscpy_s(g_nid.szTip, L"BD DPI");
    Shell_NotifyIconW(NIM_ADD, &g_nid);

    RegisterHotKey(g_wnd, HK_NEXT, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_UP);
    RegisterHotKey(g_wnd, HK_PREV, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_DOWN);
    /* the short ones: Alt + Up / Down (while BD DPI runs they belong to it everywhere) */
    RegisterHotKey(g_wnd, HK_ANEXT, MOD_ALT | MOD_NOREPEAT, VK_UP);
    RegisterHotKey(g_wnd, HK_APREV, MOD_ALT | MOD_NOREPEAT, VK_DOWN);
    RegisterHotKey(g_wnd, HK_TOGGLE, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '0');
    RegisterHotKey(g_wnd, HK_FILTER, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'F');
    /* fine-tune from anywhere, also inside a game; these repeat while held */
    RegisterHotKey(g_wnd, HK_UP, MOD_CONTROL | MOD_ALT, VK_RIGHT);
    RegisterHotKey(g_wnd, HK_DOWN, MOD_CONTROL | MOD_ALT, VK_LEFT);
    for (int i = 0; i < NSTAGE; i++)
        RegisterHotKey(g_wnd, HK_P0 + i, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '1' + i);

    /* game driver: status now, writes on their own thread */
    wcscpy_s(g_drvDir, g_exe);
    if (WCHAR *s = wcsrchr(g_drvDir, L'\\')) *s = 0;
    wcscat_s(g_drvDir, L"\\driver");
    g_gd = GdQuery();
    g_gdStarted = GdStart(g_wnd, WM_GAMEDRV);
    ApplyTuning();
    UpdateEngine();

    if (cmd && wcsstr(cmd, L"/tray") && !UpdBlocked()) show = SW_HIDE;
    ShowWindow(g_wnd, show);
    /* look for updates a few seconds after start, then every 6 hours */
    SetTimer(g_wnd, TM_UPDATE, 4000, NULL);
    SetTimer(g_wnd, TM_PTR, 1000, NULL);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    RestoreAll();
    HookRun(false);
    GdiplusShutdown(g_gdip);
    if (mtx) CloseHandle(mtx);
    return 0;
}
