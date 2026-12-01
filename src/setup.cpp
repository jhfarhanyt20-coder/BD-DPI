/*
 * BD DPI Setup / Uninstall (single exe, BDDpi.exe embedded as RCDATA 100).
 *   Setup.exe                    -> installer UI (app, then the game driver)
 *   Setup.exe /silent            -> silent install of the app only (used by the
 *                                   in-app updater with /run): never asks anything
 *   Setup.exe /silent /gamedriver-> silent install, then the game driver too
 *   uninstall.exe                -> uninstaller UI (copy of this exe in the install dir)
 *   uninstall.exe /silent        -> silent uninstall (the game driver is kept)
 * Per-user install (no admin): %LOCALAPPDATA%\Programs\BD DPI
 * The game driver (Raw Accel's signed files, RCDATA 101-103) is written to
 * <install>\driver and installed in one elevated step by BDDpi.exe
 * /install-game-driver (see game_driver.h). Saying No to the admin prompt
 * keeps BD DPI installed in desktop mode.
 * Uninstall removes: program files, shortcuts, startup entry, uninstall entry,
 * and every setting (%APPDATA%\BD DPI). Windows settings are restored first.
 * The game driver is removed only when the user picks that option, because it
 * may also be used by other software.
 */
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#include "ui.h"
#include "game_driver.h"
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdio.h>
#include <wchar.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")

#include "version.h"
#define VERSION    BDDPI_VERSION_W
#define UNINST_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\BDDPI"
#define RUN_KEY    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"

static const REAL W = 480, H = 330;
static HWND g_wnd;
static double g_ui = 1.0;
static bool g_uninstall, g_silent;
static bool g_desk = true, g_start = true;
static int  g_state;            /* 0 = ready, 1 = done, 2 = failed, 3 = game driver step */
static int  g_hover;
static WCHAR g_dir[MAX_PATH], g_appExe[MAX_PATH], g_self[MAX_PATH], g_err[128];

/* game driver */
enum { DRV_NONE = -1, DRV_ALREADY = 10 };
static int  g_drv = DRV_NONE;   /* GD_RC_* of the driver step, DRV_ALREADY, or none */
static bool g_popup;            /* "Restart Windows to turn on Game mode"          */
static bool g_drvPresent;       /* uninstall: a game driver is installed            */
static bool g_drvRemove;        /* uninstall: the user chose to remove it too       */

enum { H_NONE, H_CLOSE, H_DESK, H_START, H_MAIN, H_CANCEL, H_DRVRM, H_RESTART, H_LATER };

/* ============================================================= paths */
static void Paths(void)
{
    WCHAR la[MAX_PATH];
    SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, la);
    swprintf(g_dir, MAX_PATH, L"%s\\Programs\\BD DPI", la);
    swprintf(g_appExe, MAX_PATH, L"%s\\BDDpi.exe", g_dir);
    GetModuleFileNameW(NULL, g_self, MAX_PATH);
}

static void LinkPath(int csidl, WCHAR *out)
{
    WCHAR d[MAX_PATH];
    SHGetFolderPathW(NULL, csidl, NULL, 0, d);
    swprintf(out, MAX_PATH, L"%s\\BD DPI.lnk", d);
}

static bool MakeLink(const WCHAR *target, const WCHAR *lnk)
{
    IShellLinkW *sl;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void **)&sl))) {
        IPersistFile *pf;
        sl->SetPath(target);
        sl->SetWorkingDirectory(g_dir);
        sl->SetIconLocation(target, 0);
        sl->SetDescription(L"BD DPI - software DPI & sensitivity");
        if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, (void **)&pf))) {
            ok = SUCCEEDED(pf->Save(lnk, TRUE));
            pf->Release();
        }
        sl->Release();
    }
    return ok;
}

/* close a running BD DPI so it restores Windows settings and unlocks files.
   It also sets the game driver back to "off", which takes about a second. */
static void CloseApp(void)
{
    for (int tries = 0; tries < 3; tries++) {
        HWND w = FindWindowW(L"BDDpiMain", NULL);
        if (!w) return;
        DWORD pid = 0; GetWindowThreadProcessId(w, &pid);
        HANDLE p = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
        PostMessageW(w, WM_APP + 2, 0, 0);
        if (p) {
            if (WaitForSingleObject(p, 6000) == WAIT_TIMEOUT) TerminateProcess(p, 0);
            CloseHandle(p);
        }
        Sleep(200);
    }
}

static void RegStr(HKEY k, const WCHAR *name, const WCHAR *v)
{
    RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)v, (DWORD)(wcslen(v) + 1) * 2);
}

/* writes embedded RCDATA <id> to path (retries while a file is still locked) */
static bool WriteRes(int id, const WCHAR *path, DWORD *size)
{
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!r) return false;
    DWORD sz = SizeofResource(NULL, r);
    void *data = LockResource(LoadResource(NULL, r));
    if (!data) return false;
    HANDLE f = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 20 && f == INVALID_HANDLE_VALUE; i++) {
        f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE) Sleep(150);
    }
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    WriteFile(f, data, sz, &wr, NULL);
    CloseHandle(f);
    if (size) *size += sz;
    return wr == sz;
}

/* ============================================================ install */
static bool Install(void)
{
    WCHAR b[MAX_PATH * 2], lnk[MAX_PATH];
    CloseApp();
    SHCreateDirectoryExW(NULL, g_dir, NULL);

    if (!FindResourceW(NULL, MAKEINTRESOURCEW(100), RT_RCDATA)) { wcscpy_s(g_err, L"Setup package is damaged."); return false; }
    DWORD sz = 0;
    if (!WriteRes(100, g_appExe, &sz)) { wcscpy_s(g_err, L"Could not write BDDpi.exe (is it running?)"); return false; }

    /* game driver files (Raw Accel's installer reads driver\rawaccel.sys next to it)
       and the third-party notices. Not fatal: without them only game mode is missing. */
    swprintf(b, MAX_PATH * 2, L"%s\\driver\\driver", g_dir);
    SHCreateDirectoryExW(NULL, b, NULL);
    swprintf(b, MAX_PATH * 2, L"%s\\driver\\installer.exe", g_dir);          WriteRes(101, b, &sz);
    swprintf(b, MAX_PATH * 2, L"%s\\driver\\uninstaller.exe", g_dir);        WriteRes(102, b, &sz);
    swprintf(b, MAX_PATH * 2, L"%s\\driver\\driver\\rawaccel.sys", g_dir);   WriteRes(103, b, &sz);
    swprintf(b, MAX_PATH * 2, L"%s\\THIRD-PARTY-NOTICES.txt", g_dir);        WriteRes(104, b, &sz);

    swprintf(b, MAX_PATH * 2, L"%s\\uninstall.exe", g_dir);
    if (_wcsicmp(b, g_self) != 0) CopyFileW(g_self, b, FALSE);

    LinkPath(CSIDL_PROGRAMS, lnk);
    MakeLink(g_appExe, lnk);
    LinkPath(CSIDL_DESKTOPDIRECTORY, lnk);
    if (g_desk) MakeLink(g_appExe, lnk); else DeleteFileW(lnk);

    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, UNINST_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) == ERROR_SUCCESS) {
        RegStr(k, L"DisplayName", L"BD DPI");
        RegStr(k, L"DisplayVersion", VERSION);
        RegStr(k, L"Publisher", L"BD DPI");
        RegStr(k, L"InstallLocation", g_dir);
        swprintf(b, MAX_PATH * 2, L"%s,0", g_appExe);
        RegStr(k, L"DisplayIcon", b);
        swprintf(b, MAX_PATH * 2, L"\"%s\\uninstall.exe\"", g_dir);
        RegStr(k, L"UninstallString", b);
        swprintf(b, MAX_PATH * 2, L"\"%s\\uninstall.exe\" /silent", g_dir);
        RegStr(k, L"QuietUninstallString", b);
        DWORD one = 1, kb = (sz * 2) / 1024 + 1;
        RegSetValueExW(k, L"NoModify", 0, REG_DWORD, (BYTE *)&one, 4);
        RegSetValueExW(k, L"NoRepair", 0, REG_DWORD, (BYTE *)&one, 4);
        RegSetValueExW(k, L"EstimatedSize", 0, REG_DWORD, (BYTE *)&kb, 4);
        RegCloseKey(k);
    }
    if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) == ERROR_SUCCESS) {
        if (g_start) { swprintf(b, MAX_PATH * 2, L"\"%s\" /tray", g_appExe); RegStr(k, L"BD DPI", b); }
        else RegDeleteValueW(k, L"BD DPI");
        RegCloseKey(k);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return true;
}

/* ===================================================== game driver step
 * The one place Setup installs / removes the game driver. Today it starts
 * BDDpi.exe elevated with the game-driver argument (Raw Accel's installer,
 * then a mouse restart so no Windows restart is needed when possible).
 * Returns GD_RC_*, or DRV_ALREADY when the right driver already runs. */
static int GameDriverStep(bool install)
{
    if (install && GdQuery().state == GD_ACTIVE) return DRV_ALREADY;
    if (g_wnd) { g_state = 3; InvalidateRect(g_wnd, NULL, FALSE); UpdateWindow(g_wnd); }
    bool canceled = false;
    HANDLE h = GdRunElevated(g_wnd, g_appExe, install, &canceled);
    int rc = h ? GdWaitElevated(h) : canceled ? GD_RC_CANCELED : GD_RC_FAILED;
    return rc;
}

/* Restart now: needs the shutdown privilege; shutdown.exe if that fails */
static void RestartWindows(void)
{
    HANDLE tok;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
        TOKEN_PRIVILEGES tp = {};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        if (LookupPrivilegeValueW(NULL, SE_SHUTDOWN_NAME, &tp.Privileges[0].Luid))
            AdjustTokenPrivileges(tok, FALSE, &tp, 0, NULL, NULL);
        CloseHandle(tok);
    }
    if (ExitWindowsEx(EWX_REBOOT | EWX_RESTARTAPPS,
                      SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_MINOR_INSTALLATION | SHTDN_REASON_FLAG_PLANNED))
        return;
    WCHAR cmd[] = L"shutdown.exe /r /t 0";
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

/* ========================================================== uninstall */
static void DeleteTree(const WCHAR *dir)
{
    WCHAR from[MAX_PATH + 2] = {0};
    wcscpy_s(from, MAX_PATH, dir);              /* double-null terminated */
    SHFILEOPSTRUCTW op = {};
    op.wFunc = FO_DELETE;
    op.pFrom = from;
    op.fFlags = FOF_NO_UI;
    SHFileOperationW(&op);
}

static bool Uninstall(void)
{
    WCHAR b[MAX_PATH], lnk[MAX_PATH];
    CloseApp();                                  /* restores Windows settings, driver off */

    /* only when chosen: the driver may be used by other software too */
    if (g_drvRemove) g_drv = GameDriverStep(false);

    DeleteFileW(g_appExe);
    LinkPath(CSIDL_PROGRAMS, lnk);         DeleteFileW(lnk);
    LinkPath(CSIDL_DESKTOPDIRECTORY, lnk); DeleteFileW(lnk);

    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_WRITE, &k) == ERROR_SUCCESS) {
        RegDeleteValueW(k, L"BD DPI");
        RegCloseKey(k);
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, UNINST_KEY);
    RegDeleteKeyW(HKEY_CURRENT_USER, UNINST_KEY);
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\BD DPI");
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\BD DPI");

    SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, b);       /* settings */
    wcscat_s(b, L"\\BD DPI");
    DeleteTree(b);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return true;
}

/* the running uninstall.exe and its folder are removed after we exit */
static void SelfDelete(void)
{
    WCHAR cmd[MAX_PATH * 3], tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    swprintf(cmd, MAX_PATH * 3,
             L"cmd.exe /c ping 127.0.0.1 -n 3 >nul & del /f /q \"%s\\uninstall.exe\" & rmdir /s /q \"%s\"",
             g_dir, g_dir);
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, tmp, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

/* ================================================================= UI */
static Box HitBox(int id)
{
    switch (id) {
    case H_CLOSE:   return {W - 46, 0, 46, 44};
    case H_DESK:    return {32, 196, W - 64, 30};
    case H_START:   return {32, 232, W - 64, 30};
    case H_MAIN:    return g_uninstall && g_state == 0 ? Box{W / 2 + 6, 274, W / 2 - 38, 40} : Box{32, 274, W - 64, 40};
    case H_CANCEL:  return {32, 274, W / 2 - 38, 40};
    case H_DRVRM:   return {44, 228, W - 88, 24};
    case H_LATER:   return {60, 226, 170, 40};
    case H_RESTART: return {W - 230, 226, 170, 40};
    }
    return {0, 0, 0, 0};
}

static int HitTest(REAL x, REAL y)
{
    if (g_state == 3) return H_NONE;                 /* waiting for the driver step */
    if (g_popup) {
        static const int pop[] = {H_LATER, H_RESTART};
        for (int id : pop) if (In(HitBox(id), x, y)) return id;
        return H_NONE;
    }
    int ids[] = {H_CLOSE, H_DESK, H_START, H_MAIN, H_CANCEL, H_DRVRM};
    for (int id : ids) {
        if ((id == H_DESK || id == H_START) && (g_uninstall || g_state)) continue;
        if (id == H_CANCEL && !(g_uninstall && g_state == 0)) continue;
        if (id == H_DRVRM && !(g_uninstall && g_state == 0 && g_drvPresent)) continue;
        if (In(HitBox(id), x, y)) return id;
    }
    return H_NONE;
}

/* one line about game mode on the done screen */
static const WCHAR *DriverLine(void)
{
    if (!g_uninstall) {
        switch (g_drv) {
        case DRV_ALREADY: case GD_RC_DONE: return L"Game mode is on: it works in games too.";
        case GD_RC_RESTART: return L"Game mode turns on after a Windows restart.";
        case GD_RC_CANCELED: case GD_RC_FAILED: case GD_RC_FILES:
            return L"Game mode: install the driver later in the GAME tab.";
        }
        return NULL;
    }
    if (!g_drvRemove) return g_drvPresent ? L"The game driver was kept (it may serve other apps)." : NULL;
    switch (g_drv) {
    case GD_RC_DONE: return L"The game driver was removed.";
    case GD_RC_RESTART: return L"Restart Windows to finish removing the game driver.";
    }
    return L"The game driver could not be removed.";
}

static void Paint(Graphics &g)
{
    TitleBar(g, W, g_uninstall ? L"BD DPI" : L"BD DPI", g_uninstall ? L"Uninstall" : L"Setup",
             g_hover == H_CLOSE ? 2 : 0, false);

    /* hero */
    GraphicsPath gp; gp.AddEllipse(-10.0f, 30.0f, 150.0f, 150.0f);
    PathGradientBrush pb(&gp);
    DWORD hc = g_uninstall ? COL_RED : COL_ACCENT;
    pb.SetCenterColor(C(hc, 55));
    Color sc[] = {C(hc, 0)}; int n = 1;
    pb.SetSurroundColors(sc, &n);
    g.FillPath(&pb, &gp);
    FillRR(g, C(COL_CARD), 32, 70, 64, 64, 16);
    LineRR(g, C(COL_LINE), 32.5f, 70.5f, 63, 63, 16);
    Logo(g, 44, 80, 40, COL_ACCENT);
    Txt(g, L"BD DPI", 112, 70, 300, 36, 28, C(COL_TEXT), AL_L, F_HEAD);
    Txt(g, L"Software DPI, X/Y sensitivity & low latency", 112, 104, 340, 22, 13, C(COL_DIM));
    Txt(g, L"v" VERSION, W - 92, 70, 60, 36, 12, C(COL_DIM2), AL_R, F_NUM);

    WCHAR b[MAX_PATH + 32];
    if (g_state == 3) {
        FillRR(g, C(COL_CARD), 32, 150, W - 64, 104, 10);
        Icon(g, IC_GAME, 32, 150, 60, 104, 26, C(COL_ACCENT));
        Txt(g, g_uninstall ? L"Removing the game driver\x2026" : L"Installing the game driver\x2026",
            92, 168, 340, 30, 18, C(COL_TEXT), AL_L, F_HEAD);
        Txt(g, L"Allow the Windows admin prompt.", 92, 198, 330, 20, 12, C(COL_DIM));
        Txt(g, L"Your mouse pauses for a moment.", 92, 216, 330, 20, 12, C(COL_DIM));
    } else if (!g_uninstall && g_state == 0) {
        Icon(g, IC_FOLDER, 32, 148, 18, 36, 13, C(COL_DIM));
        Txt(g, L"Install location", 58, 148, 200, 18, 12, C(COL_DIM2));
        Txt(g, g_dir, 58, 166, W - 90, 18, 12, C(COL_DIM));
        Box d = HitBox(H_DESK), s = HitBox(H_START);
        Toggle(g, d.x, d.y + 4, g_desk, g_hover == H_DESK);
        Txt(g, L"Create desktop shortcut", d.x + 52, d.y, 300, d.h, 13, C(COL_TEXT));
        Toggle(g, s.x, s.y + 4, g_start, g_hover == H_START);
        Txt(g, L"Start with Windows (runs in tray)", s.x + 52, s.y, 300, s.h, 13, C(COL_TEXT));
        Button(g, HitBox(H_MAIN), IC_DOWNLOAD, L"INSTALL", COL_ACCENT, 0x000000, g_hover == H_MAIN);
    } else if (g_uninstall && g_state == 0) {
        FillRR(g, C(0x1A0D10), 32, 150, W - 64, 104, 10);
        Icon(g, IC_DELETE, 44, 160, 24, 28, 15, C(COL_RED));
        Txt(g, L"This removes BD DPI completely:", 76, 160, 340, 28, 14, C(COL_TEXT), AL_L, F_HEAD);
        if (g_drvPresent) {
            Txt(g, L"\x2022  Program files, shortcuts, startup and uninstall entries", 76, 186, 370, 18, 12, C(COL_DIM));
            Txt(g, L"\x2022  All saved settings (Windows defaults restored)", 76, 204, 360, 18, 12, C(COL_DIM));
            Box r = HitBox(H_DRVRM);
            Toggle(g, r.x + 32, r.y + 1, g_drvRemove, g_hover == H_DRVRM, COL_RED);
            Txt(g, L"Also remove the game driver (admin)", r.x + 82, r.y, 320, r.h, 12, C(COL_TEXT));
        } else {
            Txt(g, L"\x2022  Program files and shortcuts", 76, 190, 340, 18, 12, C(COL_DIM));
            Txt(g, L"\x2022  Startup and uninstall entries", 76, 208, 340, 18, 12, C(COL_DIM));
            Txt(g, L"\x2022  All saved settings (Windows defaults restored)", 76, 226, 360, 18, 12, C(COL_DIM));
        }
        Button(g, HitBox(H_CANCEL), NULL, L"CANCEL", 0, COL_TEXT, g_hover == H_CANCEL, true);
        Button(g, HitBox(H_MAIN), IC_DELETE, L"UNINSTALL", COL_RED, 0xFFFFFF, g_hover == H_MAIN);
    } else {
        bool ok = g_state == 1;
        const WCHAR *dl = DriverLine();
        FillRR(g, C(ok ? 0x0B1A12 : 0x1A0D10), 32, 150, W - 64, 104, 10);
        Icon(g, ok ? IC_CHECK : IC_INFO, 32, 150, 60, 104, 26, C(ok ? COL_GREEN : COL_RED));
        if (ok && !g_uninstall) {
            Txt(g, L"Installed successfully", 92, 168, 320, 30, 18, C(COL_TEXT), AL_L, F_HEAD);
            Txt(g, L"Find BD DPI in the Start menu and the tray.", 92, 198, 330, 20, 12, C(COL_DIM));
            Txt(g, dl ? dl : L"Remove it any time from Settings > Apps.", 92, 216, 340, 20, 12, C(COL_DIM));
        } else if (ok) {
            Txt(g, L"BD DPI has been removed", 92, 168, 320, 30, 18, C(COL_TEXT), AL_L, F_HEAD);
            Txt(g, L"All files, settings and entries were deleted.", 92, 198, 330, 20, 12, C(COL_DIM));
            Txt(g, dl ? dl : L"Your Windows mouse settings are restored.", 92, 216, 340, 20, 12, C(COL_DIM));
        } else {
            Txt(g, L"Something went wrong", 92, 168, 320, 30, 18, C(COL_TEXT), AL_L, F_HEAD);
            swprintf(b, MAX_PATH + 32, L"%s", g_err);
            Txt(g, b, 92, 198, 330, 20, 12, C(COL_DIM));
        }
        if (ok && !g_uninstall)
            Button(g, HitBox(H_MAIN), IC_ROCKET, L"LAUNCH BD DPI", COL_ACCENT, 0x000000, g_hover == H_MAIN);
        else
            Button(g, HitBox(H_MAIN), NULL, L"CLOSE", 0, COL_TEXT, g_hover == H_MAIN, true);
    }

    if (g_popup) {   /* restart prompt, same card style as the rest of Setup */
        SolidBrush dim(C(COL_BG, 225));
        g.FillRectangle(&dim, 0.0f, 44.0f, W, H - 44);
        FillRR(g, C(COL_CARD), 40, 70, W - 80, 214, 14);
        LineRR(g, C(COL_LINE), 40.5f, 70.5f, W - 81, 213, 14);
        Icon(g, IC_GAME, 40, 84, W - 80, 40, 26, C(COL_ACCENT));
        Txt(g, L"Restart Windows to turn on Game mode", 40, 128, W - 80, 30, 17, C(COL_TEXT), AL_C, F_HEAD);
        Txt(g, L"The game driver is installed. Your mouse needs a restart", 52, 162, W - 104, 20, 12, C(COL_DIM), AL_C);
        Txt(g, L"to use it. BD DPI already works on the desktop.", 52, 180, W - 104, 20, 12, C(COL_DIM), AL_C);
        Txt(g, L"Save your work before restarting.", 52, 198, W - 104, 20, 12, C(COL_DIM2), AL_C);
        Button(g, HitBox(H_LATER), NULL, L"LATER", 0, COL_TEXT, g_hover == H_LATER, true);
        Button(g, HitBox(H_RESTART), IC_ROCKET, L"RESTART NOW", COL_ACCENT, 0x000000, g_hover == H_RESTART);
    }
}

static void Finish(void)
{
    if (g_state == 3) return;                        /* the driver step is still running */
    if (g_uninstall && g_state == 1) SelfDelete();
    DestroyWindow(g_wnd);
}

static void Click(int id)
{
    if (id == H_RESTART) { g_popup = false; RestartWindows(); Finish(); return; }
    if (id == H_LATER) { g_popup = false; InvalidateRect(g_wnd, NULL, FALSE); return; }
    if (id == H_CLOSE) { Finish(); return; }
    if (id == H_CANCEL) { DestroyWindow(g_wnd); return; }
    if (id == H_DESK) g_desk = !g_desk;
    if (id == H_START) g_start = !g_start;
    if (id == H_DRVRM) g_drvRemove = !g_drvRemove;
    if (id == H_MAIN) {
        if (g_state == 0) {
            SetCursor(LoadCursorW(NULL, IDC_WAIT));
            bool ok = g_uninstall ? Uninstall() : Install();
            if (ok && !g_uninstall) {
                /* the app is installed; now the game driver in the same run.
                   No / failure keeps BD DPI in desktop mode. */
                g_drv = GameDriverStep(true);
                g_popup = g_drv == GD_RC_RESTART;
            }
            g_state = ok ? 1 : 2;
        } else if (g_state == 1 && !g_uninstall) {
            ShellExecuteW(NULL, L"open", g_appExe, NULL, g_dir, SW_SHOWNORMAL);
            Finish(); return;
        } else { Finish(); return; }
    }
    InvalidateRect(g_wnd, NULL, FALSE);
}

static LRESULT CALLBACK Proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: PaintBuffered(h, g_ui, Paint); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST: {
        POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(h, &p);
        if (p.y / g_ui < 44 && p.x / g_ui < W - 46) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_MOUSEMOVE: {
        int hv = HitTest((REAL)(GET_X_LPARAM(lp) / g_ui), (REAL)(GET_Y_LPARAM(lp) / g_ui));
        if (hv != g_hover) {
            TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, h, 0};
            TrackMouseEvent(&t);
            g_hover = hv; InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE: g_hover = 0; InvalidateRect(h, NULL, FALSE); return 0;
    case WM_LBUTTONUP:
        Click(HitTest((REAL)(GET_X_LPARAM(lp) / g_ui), (REAL)(GET_Y_LPARAM(lp) / g_ui)));
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && g_hover > H_CLOSE) { SetCursor(LoadCursorW(NULL, IDC_HAND)); return TRUE; }
        break;
    case WM_KEYDOWN:
        if (g_state == 3) return 0;
        if (g_popup) { if (wp == VK_ESCAPE) Click(H_LATER); return 0; }
        if (wp == VK_RETURN) Click(H_MAIN);
        else if (wp == VK_ESCAPE) Finish();
        return 0;
    case WM_CLOSE: Finish(); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmd, int show)
{
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    Paths();
    const WCHAR *base = wcsrchr(g_self, L'\\');
    WCHAR lower[MAX_PATH];
    wcscpy_s(lower, base ? base + 1 : g_self);
    _wcslwr_s(lower);
    g_uninstall = wcsstr(lower, L"uninstall") != NULL || (cmd && wcsstr(cmd, L"/uninstall"));
    g_silent = cmd && wcsstr(cmd, L"/silent");

    if (g_silent) {
        if (!g_uninstall) {
            /* an update keeps the user's choices: desktop shortcut and start with Windows
               stay as they are when BD DPI is already installed */
            if (GetFileAttributesW(g_appExe) != INVALID_FILE_ATTRIBUTES) {
                WCHAR lnk[MAX_PATH];
                LinkPath(CSIDL_DESKTOPDIRECTORY, lnk);
                g_desk = GetFileAttributesW(lnk) != INVALID_FILE_ATTRIBUTES;
                HKEY k; g_start = false;
                if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ, &k) == ERROR_SUCCESS) {
                    g_start = RegQueryValueExW(k, L"BD DPI", NULL, NULL, NULL, NULL) == ERROR_SUCCESS;
                    RegCloseKey(k);
                }
            }
        }
        bool ok = g_uninstall ? Uninstall() : Install();
        /* the game driver only on request: an update (/silent /run) never asks anything */
        if (ok && !g_uninstall && cmd && wcsstr(cmd, L"/gamedriver")) GameDriverStep(true);
        /* /run: start BD DPI after a silent install (used by the in-app updater) */
        if (ok && !g_uninstall && cmd && wcsstr(cmd, L"/run"))
            ShellExecuteW(NULL, L"open", g_appExe, NULL, g_dir, SW_SHOWNORMAL);
        if (g_uninstall && ok) SelfDelete();
        CoUninitialize();
        return ok ? 0 : 1;
    }

    HANDLE mtx = CreateMutexW(NULL, TRUE, L"BDDPI_setup_instance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    if (g_uninstall) g_drvPresent = GdQuery().state != GD_NOT_INSTALLED;

    SetProcessDPIAware();
    ULONG_PTR tok; GdiplusStartupInput gsi;
    GdiplusStartup(&tok, &gsi, NULL);
    HDC dc = GetDC(NULL);
    g_ui = GetDeviceCaps(dc, LOGPIXELSY) / 96.0;
    ReleaseDC(NULL, dc);

    WNDCLASSEXW wc = {sizeof wc};
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = Proc;
    wc.hInstance = inst;
    wc.hIcon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"BDDpiSetup";
    RegisterClassExW(&wc);

    int ww = (int)(W * g_ui), wh = (int)(H * g_ui);
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    g_wnd = CreateWindowExW(WS_EX_APPWINDOW, L"BDDpiSetup", g_uninstall ? L"Uninstall BD DPI" : L"BD DPI Setup",
                            WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX,
                            (wa.left + wa.right - ww) / 2, (wa.top + wa.bottom - wh) / 2, ww, wh,
                            NULL, NULL, inst, NULL);
    NiceFrame(g_wnd);
    ShowWindow(g_wnd, show);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    GdiplusShutdown(tok);
    CoUninitialize();
    if (mtx) CloseHandle(mtx);
    return 0;
}
