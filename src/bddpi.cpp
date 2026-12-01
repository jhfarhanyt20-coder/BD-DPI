/*
 * BD DPI - software DPI stages, separate X/Y sensitivity and input-latency
 * tuning for any mouse / keyboard. Pure Win32 + GDI+, no dependencies.
 *
 * Mouse engine: a low-level mouse hook catches each real move, swallows it,
 * scales it by (stage DPI / native DPI) * X% / Y% with sub-pixel carry, and
 * re-sends it with SendInput. While active, Windows pointer speed is 10/20
 * (1:1) and "Enhance pointer precision" is off so the numbers are exact.
 * Every Windows setting the app touches is changed for this session only and
 * restored on disable / exit / uninstall.
 */
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#include "ui.h"
#include "update.h"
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

#define NSTAGE      4
#define WM_TRAY     (WM_APP + 1)
#define WM_APPQUIT  (WM_APP + 2)
#define WM_UPDCHECK (WM_APP + 3)            /* wParam 1 = the release list was read */
#define WM_UPDDONE  (WM_APP + 4)            /* wParam 1 = installer downloaded      */
#define TM_UPDATE   77
#define UPD_EVERY   (6 * 60 * 60 * 1000)    /* look for updates every 6 hours */
#define INJECT_TAG  0xBDD1u
#define DPI_MIN     100
#define DPI_MAX     8000
#define RUN_KEY     L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"

static const REAL W = 840, H = 510, RX = 304, RR = 812;
static const DWORD STAGE_COL[NSTAGE] = {0x00D1FF, 0x2BE88A, 0xFFC400, 0xFF3DCB};

/* ------------------------------------------------------------ settings */
static int  g_base = 1000;
static int  g_dpi[NSTAGE] = {400, 800, 1600, 3200};
static int  g_cur = 1;
static int  g_xs = 100, g_ys = 100;
static bool g_link = true, g_on = true;
static bool g_lowlat = false, g_nofk = false;
static int  g_kd = -1, g_kr = -1;           /* -1 = leave Windows value      */
static int  g_tab = 0;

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
static volatile LONG   g_active = 0;
static double g_accx, g_accy;
static HHOOK  g_hook;
static DWORD  g_hookTid;
static HANDLE g_hookThread;

/* ------------------------------------------------------------ restore */
static int  o_speed = 10, o_accel[3];  static bool o_ptr = false;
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
    H_NONE, H_MIN, H_CLOSE, H_TAB0, H_TAB1, H_TAB2, H_ENGINE, H_STARTUP,
    H_TRACK, H_CHIP0, H_CHIP1, H_CHIP2, H_CHIP3, H_NMINUS, H_NPLUS,
    H_XS, H_YS, H_LINK, H_LL, H_KD, H_KR, H_FK, H_PRESET, H_UPDATE, H_CHECK
};
enum { ID_SHOW = 200, ID_TOGGLE, ID_EXIT, HK_NEXT = 1, HK_PREV, HK_TOGGLE, HK_P0 = 10 };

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
                    g_accx += dx * g_sx;
                    g_accy += dy * g_sy;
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

static DWORD WINAPI HookThread(LPVOID)
{
    MSG msg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    g_hook = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(NULL), 0);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {}
    if (g_hook) UnhookWindowsHookEx(g_hook);
    return 0;
}

/* ====================================================== windows tuning */
static void PointerRaw(bool raw)
{
    if (raw && !o_ptr) {
        int flat[3] = {0, 0, 0};
        SystemParametersInfoW(SPI_GETMOUSESPEED, 0, &o_speed, 0);
        SystemParametersInfoW(SPI_GETMOUSE, 0, o_accel, 0);
        o_ptr = true;
        SystemParametersInfoW(SPI_SETMOUSESPEED, 0, (PVOID)(INT_PTR)10, 0);
        SystemParametersInfoW(SPI_SETMOUSE, 0, flat, 0);
    } else if (!raw && o_ptr) {
        SystemParametersInfoW(SPI_SETMOUSESPEED, 0, (PVOID)(INT_PTR)o_speed, 0);
        SystemParametersInfoW(SPI_SETMOUSE, 0, o_accel, 0);
        o_ptr = false;
    }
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

static void RestoreAll(void)
{
    InterlockedExchange(&g_active, 0);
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
        g_dpi[i] = Clamp(GetI(k, g_dpi[i]), DPI_MIN, DPI_MAX);
    }
    g_cur    = Clamp(GetI(L"Stage", 2) - 1, 0, NSTAGE - 1);
    g_xs     = Clamp(GetI(L"XSens", 100), 10, 400);
    g_ys     = Clamp(GetI(L"YSens", 100), 10, 400);
    g_link   = GetI(L"LinkXY", 1) != 0;
    g_on     = GetI(L"Enabled", 1) != 0;
    g_lowlat = GetI(L"LowLatency", 0) != 0;
    g_nofk   = GetI(L"NoFilterKeys", 0) != 0;
    g_kd     = Clamp(GetI(L"KeyDelay", -1), -1, 3);
    g_kr     = Clamp(GetI(L"KeyRate", -1), -1, 31);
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
    PutI(L"XSens", g_xs);  PutI(L"YSens", g_ys);
    PutI(L"LinkXY", g_link); PutI(L"Enabled", g_on);
    PutI(L"LowLatency", g_lowlat); PutI(L"NoFilterKeys", g_nofk);
    PutI(L"KeyDelay", g_kd); PutI(L"KeyRate", g_kr);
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

static void UpdateEngine(void)
{
    double f = (double)g_dpi[g_cur] / g_base;
    g_sx = f * g_xs / 100.0;
    g_sy = f * g_ys / 100.0;
    /* two missed updates: the engine stays off until BD DPI is updated */
    bool live = g_on && !UpdBlocked();
    PointerRaw(live);
    InterlockedExchange(&g_active, live ? 1 : 0);
    if (UpdBlocked())
        swprintf(g_nid.szTip, 128, L"BD DPI  |  Update required");
    else
        swprintf(g_nid.szTip, 128, L"BD DPI  |  %s  |  %d DPI  |  X %d%%  Y %d%%",
                 g_on ? L"ON" : L"OFF", g_dpi[g_cur], g_xs, g_ys);
    g_nid.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
    SaveSettings();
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
    if (g_on) {
        swprintf(b, 32, L"%d", g_dpi[g_cur]);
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

static void ShowOsd(void)
{
    RECT wa;
    int w = (int)(230 * g_ui), hh = (int)(64 * g_ui);
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    SetWindowRgn(g_osd, CreateRoundRectRgn(0, 0, w + 1, hh + 1, (int)(24 * g_ui), (int)(24 * g_ui)), FALSE);
    SetWindowPos(g_osd, HWND_TOPMOST, (wa.left + wa.right - w) / 2, wa.bottom - hh - (int)(90 * g_ui),
                 w, hh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_osd, NULL, FALSE);
    SetTimer(g_osd, 1, 1100, NULL);
}

static void SelectStage(int i, bool osd)
{
    g_cur = (i % NSTAGE + NSTAGE) % NSTAGE;
    UpdateEngine();
    if (osd) ShowOsd();
}

static void Toggle(void) { g_on = !g_on; UpdateEngine(); ShowOsd(); }

/* ============================================================== layout */
static const REAL TX0 = RX + 14, TX1 = RR - 14, TRACK_Y = 190;
static const REAL CHIP_W = (RR - RX - 36) / 4;
static const REAL SL0 = RX + 96, SL1 = RR - 86;            /* axis sliders  */
static const REAL KS0 = RX + 250, KS1 = RR - 96;           /* latency sliders */
static const REAL LAT_Y[4] = {160, 222, 284, 346};

static Box HitBox(int id)
{
    switch (id) {
    case H_MIN:     return {W - 92, 0, 46, 44};
    case H_CLOSE:   return {W - 46, 0, 46, 44};
    case H_TAB0: case H_TAB1: case H_TAB2:
                    return {RX + (id - H_TAB0) * 132.0f, 60, 124, 36};
    case H_ENGINE:  return {20, 438, 244, 54};
    case H_STARTUP: return {RX, 460, 230, 32};
    case H_TRACK:   return {TX0 - 12, TRACK_Y - 20, TX1 - TX0 + 24, 40};
    case H_CHIP0: case H_CHIP1: case H_CHIP2: case H_CHIP3:
                    return {RX + (id - H_CHIP0) * (CHIP_W + 12), 232, CHIP_W, 66};
    case H_NMINUS:  return {RR - 168, 332, 36, 36};
    case H_NPLUS:   return {RR - 36, 332, 36, 36};
    case H_XS:      return {SL0 - 12, 168, SL1 - SL0 + 24, 36};
    case H_YS:      return {SL0 - 12, 234, SL1 - SL0 + 24, 36};
    case H_LINK:    return {RR - 170, 112, 170, 34};
    case H_LL:      return {RX, LAT_Y[0], RR - RX, 54};
    case H_KD:      return {KS0 - 12, LAT_Y[1], KS1 - KS0 + 24, 54};
    case H_KR:      return {KS0 - 12, LAT_Y[2], KS1 - KS0 + 24, 54};
    case H_FK:      return {RX, LAT_Y[3], RR - RX, 54};
    case H_PRESET:  return {RX, 410, RR - RX, 38};
    case H_UPDATE:  return UpdBlocked() ? Box{W / 2 - 120, 318, 240, 46} : Box{W - 92 - 140, 8, 132, 28};
    case H_CHECK:   return {RR - 186, 462, 186, 30};
    }
    return {0, 0, 0, 0};
}

static int HitTest(REAL x, REAL y)
{
    static const int common[] = {H_MIN, H_CLOSE, H_TAB0, H_TAB1, H_TAB2, H_ENGINE, H_STARTUP, H_CHECK};
    static const int tab0[] = {H_TRACK, H_CHIP0, H_CHIP1, H_CHIP2, H_CHIP3, H_NMINUS, H_NPLUS};
    static const int tab1[] = {H_XS, H_YS, H_LINK};
    static const int tab2[] = {H_LL, H_KD, H_KR, H_FK, H_PRESET};
    /* blocked by two missed updates: only Update now, minimize and close work */
    if (UpdBlocked()) {
        static const int only[] = {H_MIN, H_CLOSE, H_UPDATE};
        for (int id : only) if (In(HitBox(id), x, y)) return id;
        return H_NONE;
    }
    if (g_updBehind > 0 && In(HitBox(H_UPDATE), x, y)) return H_UPDATE;
    for (int id : common) if (In(HitBox(id), x, y)) return id;
    const int *t = g_tab == 0 ? tab0 : g_tab == 1 ? tab1 : tab2;
    int n = g_tab == 0 ? 7 : g_tab == 1 ? 3 : 5;
    for (int i = 0; i < n; i++) if (In(HitBox(t[i]), x, y)) return t[i];
    return H_NONE;
}

/* ============================================================= drawing */
static REAL DpiToX(int v) { return TX0 + (TX1 - TX0) * (v - DPI_MIN) / (REAL)(DPI_MAX - DPI_MIN); }
static int XToDpi(REAL x)
{
    REAL f = (x - TX0) / (TX1 - TX0);
    int v = DPI_MIN + (int)floorf(f * (DPI_MAX - DPI_MIN) / 50 + 0.5f) * 50;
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
        g.FillEllipse(&d, cx - 27 + i * 16.0f, y0 + 104, 6.0f, 6.0f);
    }
    /* bottom light bar */
    Pen bar(C(col, g_on ? 230 : 70), 3.0f);
    bar.SetStartCap(LineCapRound); bar.SetEndCap(LineCapRound);
    g.DrawArc(&bar, x0 + 14, y0 + bh - 96, bw - 28, 84.0f, 55, 70);
}

static void PaintMain(Graphics &g)
{
    WCHAR b[96];
    DWORD scol = g_on ? STAGE_COL[g_cur] : 0x3A3A44;

    TitleBar(g, W, L"BD DPI", L"Input Engine", g_hover == H_MIN ? 1 : g_hover == H_CLOSE ? 2 : 0, true);

    /* ---------- left panel */
    SolidBrush pan(C(COL_PANEL));
    g.FillRectangle(&pan, 0.0f, 44.0f, 280.0f, H - 44);
    Pen sep(C(COL_LINE), 1);
    g.DrawLine(&sep, 279.5f, 44.0f, 279.5f, H);
    DrawMouse(g, scol);
    swprintf(b, 96, L"%d", g_dpi[g_cur]);
    Txt(g, b, 0, 310, 280, 56, 52, C(g_on ? COL_TEXT : COL_DIM2), AL_C, F_NUM, FontStyleBold);
    swprintf(b, 96, L"DPI   \x00B7   STAGE %d", g_cur + 1);
    Txt(g, b, 0, 364, 280, 20, 12, C(COL_DIM), AL_C, F_NUM);
    {   /* status pill */
        const WCHAR *st = g_on ? L"ACTIVE" : L"DISABLED";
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
    static const WCHAR *tn[] = {L"DPI", L"AXIS", L"LATENCY"};
    static const WCHAR *ti[] = {IC_GAUGE, IC_MOVE, IC_ROCKET};
    for (int i = 0; i < 3; i++) {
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
        Txt(g, L"Drag a marker or scroll to tune", RR - 260, 116, 260, 24, 12, C(COL_DIM2), AL_R);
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
                REAL x = DpiToX(g_dpi[i]), r = sel ? 9.0f : 6.0f;
                if (sel) {
                    SolidBrush gl(C(STAGE_COL[i], 45)); g.FillEllipse(&gl, x - 16, TRACK_Y - 16, 32.0f, 32.0f);
                    swprintf(b, 96, L"%d", g_dpi[i]);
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
            SolidBrush d(C(STAGE_COL[i])); g.FillEllipse(&d, c.x + 14, c.y + 15, 8.0f, 8.0f);
            swprintf(b, 96, L"STAGE %d", i + 1);
            Txt(g, b, c.x + 28, c.y + 8, c.w - 32, 22, 11, C(COL_DIM), AL_L, F_HEAD);
            swprintf(b, 96, L"%d", g_dpi[i]);
            Txt(g, b, c.x + 12, c.y + 28, c.w - 16, 32, 24, C(sel ? COL_TEXT : 0xB8B8C2), AL_L, F_NUM, FontStyleBold);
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
        FillRR(g, C(COL_CARD), m.x + 42, m.y, 84, 36, 8);
        swprintf(b, 96, L"%d", g_base);
        Txt(g, b, m.x + 42, m.y, 84, 36, 18, C(COL_TEXT), AL_C, F_NUM, FontStyleBold);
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
        FillRR(g, C(0x0D1A1F), RX, 300, RR - RX, 62, 10);
        Icon(g, IC_INFO, RX + 10, 300, 30, 62, 14, C(COL_ACCENT));
        Txt(g, L"X / Y scale on top of the DPI stage. Unlink to set a different", RX + 44, 308, RR - RX - 52, 22, 12, C(COL_DIM));
        Txt(g, L"horizontal and vertical speed, like on a gaming mouse.", RX + 44, 330, RR - RX - 52, 22, 12, C(COL_DIM));
        swprintf(b, 96, L"Effective speed   X \x00D7%.3f    Y \x00D7%.3f", (double)g_sx, (double)g_sy);
        Txt(g, b, RX, 384, RR - RX, 22, 12, C(COL_DIM), AL_L, F_NUM);
    } else {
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
    }

    /* ---------- footer */
    g.DrawLine(&sep, RX, 454.5f, RR, 454.5f);
    Box s = HitBox(H_STARTUP);
    Toggle(g, s.x, s.y + 5, StartupOn(), g_hover == H_STARTUP);
    Txt(g, L"Start with Windows", s.x + 50, s.y, 170, s.h, 13, C(COL_DIM));
    /* hotkeys live in the title bar now; the footer's right side is about updates */
    Icon(g, IC_KEYBOARD, 230, 0, 20, 44, 12, C(COL_DIM2));
    Txt(g, L"Ctrl+Alt+\x2191/\x2193 stage   1-4 select   0 engine", 254, 0, 300, 44, 11, C(COL_DIM2), AL_L, F_NUM);

    /* ---------- updates */
    WCHAR latest[40] = L"";
    MultiByteToWideChar(CP_UTF8, 0, g_updLatest, -1, latest, 40);
    {   /* version, update state, and the check / update button */
        WCHAR st[96];
        if (g_updState == 1) swprintf(st, 96, L"Downloading %s\x2026", latest);
        else if (g_updState == 2) swprintf(st, 96, L"Download failed, try again");
        else if (g_updChecking) swprintf(st, 96, L"v%s  \x00B7  Checking\x2026", BDDPI_VERSION_W);
        else if (g_updBehind > 0) swprintf(st, 96, L"v%s  \x00B7  %s is available", BDDPI_VERSION_W, latest);
        else if (g_updCheckFailed) swprintf(st, 96, L"v%s  \x00B7  Could not reach GitHub", BDDPI_VERSION_W);
        else if (g_updChecked) swprintf(st, 96, L"v%s  \x00B7  Up to date", BDDPI_VERSION_W);
        else swprintf(st, 96, L"Version %s", BDDPI_VERSION_W);
        Box cb = HitBox(H_CHECK);
        Txt(g, st, RX + 240, cb.y, cb.x - RX - 252, cb.h, 12, C(g_updBehind > 0 ? COL_ACCENT : COL_DIM), AL_R, F_NUM);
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
    if (id == H_TRACK) { g_dpi[g_cur] = XToDpi(x); UpdateEngine(); }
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

static void Click(int id, REAL x, REAL y)
{
    switch (id) {
    case H_UPDATE: StartUpdate(); break;
    case H_CHECK:
        if (g_updBehind > 0) StartUpdate();
        else if (!g_updChecking) { g_updChecking = true; Redraw(); CheckForUpdates(); }
        break;
    case H_MIN: ShowWindow(g_wnd, SW_MINIMIZE); break;
    case H_CLOSE: ShowWindow(g_wnd, SW_HIDE); break;
    case H_TAB0: case H_TAB1: case H_TAB2: g_tab = id - H_TAB0; Redraw(); break;
    case H_ENGINE: Toggle(); break;
    case H_STARTUP: SetStartup(!StartupOn()); Redraw(); break;
    case H_CHIP0: case H_CHIP1: case H_CHIP2: case H_CHIP3: SelectStage(id - H_CHIP0, false); break;
    case H_NMINUS: g_base = Clamp(g_base - 50, 100, 20000); UpdateEngine(); break;
    case H_NPLUS:  g_base = Clamp(g_base + 50, 100, 20000); UpdateEngine(); break;
    case H_LINK: g_link = !g_link; if (g_link) g_ys = g_xs; UpdateEngine(); break;
    case H_LL: g_lowlat = !g_lowlat; ApplyTuning(); SaveSettings(); Redraw(); break;
    case H_FK: g_nofk = !g_nofk; ApplyTuning(); SaveSettings(); Redraw(); break;
    case H_PRESET:
        g_lowlat = true; g_nofk = true; g_kd = 0; g_kr = 31;
        ApplyTuning(); SaveSettings(); Redraw(); break;
    case H_TRACK: {
        /* grab the nearest marker, else move the selected one */
        int best = -1; REAL bd = 14;
        for (int i = 0; i < NSTAGE; i++) {
            REAL d = fabsf(DpiToX(g_dpi[i]) - x);
            if (d < bd || (d == bd && i == g_cur)) { bd = d; best = i; }
        }
        if (best >= 0 && best != g_cur) { g_cur = best; UpdateEngine(); }
        else DragTo(H_TRACK, x);
        g_drag = H_TRACK; SetCapture(g_wnd);
        break;
    }
    case H_XS: case H_YS: case H_KD: case H_KR:
        g_drag = id; SetCapture(g_wnd); DragTo(id, x); break;
    }
    (void)y;
}

static void Wheel(int id, int dir)
{
    if (id == H_TRACK) { g_dpi[g_cur] = Clamp(g_dpi[g_cur] + dir * 50, DPI_MIN, DPI_MAX); UpdateEngine(); }
    else if (id >= H_CHIP0 && id <= H_CHIP3) {
        int i = id - H_CHIP0;
        g_dpi[i] = Clamp(g_dpi[i] + dir * 50, DPI_MIN, DPI_MAX); UpdateEngine();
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
        return 0;
    case WM_TIMER:
        if (wp == TM_UPDATE) { SetTimer(h, TM_UPDATE, UPD_EVERY, NULL); CheckForUpdates(); }
        return 0;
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
        if (wp == HK_NEXT) SelectStage(g_cur + 1, true);
        else if (wp == HK_PREV) SelectStage(g_cur - 1, true);
        else if (wp == HK_TOGGLE) Toggle();
        else if (wp >= HK_P0 && wp < HK_P0 + NSTAGE) SelectStage((int)wp - HK_P0, true);
        return 0;
    case WM_TRAY:
        if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) ShowMain();
        else if (lp == WM_RBUTTONUP) TrayMenu();
        return 0;
    case WM_APPQUIT: DestroyWindow(h); return 0;
    case WM_CLOSE: ShowWindow(h, SW_HIDE); return 0;
    case WM_ENDSESSION: if (wp) RestoreAll(); return 0;
    case WM_DESTROY:
        RestoreAll();
        SaveSettings();
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostThreadMessageW(g_hookTid, WM_QUIT, 0, 0);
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

    HDC dc = GetDC(NULL);
    g_ui = GetDeviceCaps(dc, LOGPIXELSY) / 96.0;
    ReleaseDC(NULL, dc);

    g_icon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
    g_iconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                 GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    if (!g_icon) g_icon = g_iconSm = LoadIconW(NULL, IDI_APPLICATION);

    WNDCLASSEXW wc = {sizeof wc};
    wc.style = CS_DROPSHADOW;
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
    RegisterHotKey(g_wnd, HK_TOGGLE, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '0');
    for (int i = 0; i < NSTAGE; i++)
        RegisterHotKey(g_wnd, HK_P0 + i, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, '1' + i);

    g_hookThread = CreateThread(NULL, 0, HookThread, NULL, 0, &g_hookTid);
    ApplyTuning();
    UpdateEngine();

    if (cmd && wcsstr(cmd, L"/tray") && !UpdBlocked()) show = SW_HIDE;
    ShowWindow(g_wnd, show);
    /* look for updates a few seconds after start, then every 6 hours */
    SetTimer(g_wnd, TM_UPDATE, 4000, NULL);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    RestoreAll();
    if (g_hookThread) { WaitForSingleObject(g_hookThread, 1000); CloseHandle(g_hookThread); }
    GdiplusShutdown(g_gdip);
    if (mtx) CloseHandle(mtx);
    return 0;
}
