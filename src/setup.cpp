/*
 * BD DPI Setup / Uninstall (single exe, BDDpi.exe embedded as RCDATA 100).
 *   Setup.exe                -> installer UI
 *   Setup.exe /silent        -> silent install
 *   uninstall.exe            -> uninstaller UI (copy of this exe in the install dir)
 *   uninstall.exe /silent    -> silent uninstall
 * Per-user install (no admin): %LOCALAPPDATA%\Programs\BD DPI
 * Uninstall removes: program files, shortcuts, startup entry, uninstall entry,
 * and every setting (%APPDATA%\BD DPI). Windows settings are restored first.
 */
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#include "ui.h"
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
static int  g_state;            /* 0 = ready, 1 = done, 2 = failed */
static int  g_hover;
static WCHAR g_dir[MAX_PATH], g_appExe[MAX_PATH], g_self[MAX_PATH], g_err[128];

enum { H_NONE, H_CLOSE, H_DESK, H_START, H_MAIN, H_CANCEL };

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

/* close a running BD DPI so it restores Windows settings and unlocks files */
static void CloseApp(void)
{
    for (int tries = 0; tries < 3; tries++) {
        HWND w = FindWindowW(L"BDDpiMain", NULL);
        if (!w) return;
        DWORD pid = 0; GetWindowThreadProcessId(w, &pid);
        HANDLE p = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
        PostMessageW(w, WM_APP + 2, 0, 0);
        if (p) {
            if (WaitForSingleObject(p, 4000) == WAIT_TIMEOUT) TerminateProcess(p, 0);
            CloseHandle(p);
        }
        Sleep(200);
    }
}

static void RegStr(HKEY k, const WCHAR *name, const WCHAR *v)
{
    RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)v, (DWORD)(wcslen(v) + 1) * 2);
}

/* ============================================================ install */
static bool Install(void)
{
    WCHAR b[MAX_PATH * 2], lnk[MAX_PATH];
    CloseApp();
    SHCreateDirectoryExW(NULL, g_dir, NULL);

    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(100), RT_RCDATA);
    if (!r) { wcscpy_s(g_err, L"Setup package is damaged."); return false; }
    DWORD sz = SizeofResource(NULL, r);
    void *data = LockResource(LoadResource(NULL, r));
    HANDLE f = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 20 && f == INVALID_HANDLE_VALUE; i++) {
        f = CreateFileW(g_appExe, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE) Sleep(150);
    }
    if (f == INVALID_HANDLE_VALUE) { wcscpy_s(g_err, L"Could not write BDDpi.exe (is it running?)"); return false; }
    DWORD wr = 0;
    WriteFile(f, data, sz, &wr, NULL);
    CloseHandle(f);
    if (wr != sz) { wcscpy_s(g_err, L"Could not write program files."); return false; }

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
    CloseApp();                                  /* restores Windows settings */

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
    case H_CLOSE:  return {W - 46, 0, 46, 44};
    case H_DESK:   return {32, 196, W - 64, 30};
    case H_START:  return {32, 232, W - 64, 30};
    case H_MAIN:   return g_uninstall && g_state == 0 ? Box{W / 2 + 6, 274, W / 2 - 38, 40} : Box{32, 274, W - 64, 40};
    case H_CANCEL: return {32, 274, W / 2 - 38, 40};
    }
    return {0, 0, 0, 0};
}

static int HitTest(REAL x, REAL y)
{
    int ids[] = {H_CLOSE, H_DESK, H_START, H_MAIN, H_CANCEL};
    for (int id : ids) {
        if ((id == H_DESK || id == H_START) && (g_uninstall || g_state)) continue;
        if (id == H_CANCEL && !(g_uninstall && g_state == 0)) continue;
        if (In(HitBox(id), x, y)) return id;
    }
    return H_NONE;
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
    if (!g_uninstall && g_state == 0) {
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
        Txt(g, L"\x2022  Program files and shortcuts", 76, 190, 340, 18, 12, C(COL_DIM));
        Txt(g, L"\x2022  Startup and uninstall entries", 76, 208, 340, 18, 12, C(COL_DIM));
        Txt(g, L"\x2022  All saved settings (Windows defaults restored)", 76, 226, 360, 18, 12, C(COL_DIM));
        Button(g, HitBox(H_CANCEL), NULL, L"CANCEL", 0, COL_TEXT, g_hover == H_CANCEL, true);
        Button(g, HitBox(H_MAIN), IC_DELETE, L"UNINSTALL", COL_RED, 0xFFFFFF, g_hover == H_MAIN);
    } else {
        bool ok = g_state == 1;
        FillRR(g, C(ok ? 0x0B1A12 : 0x1A0D10), 32, 150, W - 64, 104, 10);
        Icon(g, ok ? IC_CHECK : IC_INFO, 32, 150, 60, 104, 26, C(ok ? COL_GREEN : COL_RED));
        if (ok && !g_uninstall) {
            Txt(g, L"Installed successfully", 92, 168, 320, 30, 18, C(COL_TEXT), AL_L, F_HEAD);
            Txt(g, L"Find BD DPI in the Start menu and the tray.", 92, 198, 330, 20, 12, C(COL_DIM));
            Txt(g, L"Remove it any time from Settings > Apps.", 92, 216, 330, 20, 12, C(COL_DIM));
        } else if (ok) {
            Txt(g, L"BD DPI has been removed", 92, 168, 320, 30, 18, C(COL_TEXT), AL_L, F_HEAD);
            Txt(g, L"All files, settings and entries were deleted.", 92, 198, 330, 20, 12, C(COL_DIM));
            Txt(g, L"Your Windows mouse settings are restored.", 92, 216, 330, 20, 12, C(COL_DIM));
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
}

static void Finish(void)
{
    if (g_uninstall && g_state == 1) SelfDelete();
    DestroyWindow(g_wnd);
}

static void Click(int id)
{
    if (id == H_CLOSE) { Finish(); return; }
    if (id == H_CANCEL) { DestroyWindow(g_wnd); return; }
    if (id == H_DESK) g_desk = !g_desk;
    if (id == H_START) g_start = !g_start;
    if (id == H_MAIN) {
        if (g_state == 0) {
            SetCursor(LoadCursorW(NULL, IDC_WAIT));
            g_state = (g_uninstall ? Uninstall() : Install()) ? 1 : 2;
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
        /* /run: start BD DPI after a silent install (used by the in-app updater) */
        if (ok && !g_uninstall && cmd && wcsstr(cmd, L"/run"))
            ShellExecuteW(NULL, L"open", g_appExe, NULL, g_dir, SW_SHOWNORMAL);
        if (g_uninstall && ok) SelfDelete();
        CoUninitialize();
        return ok ? 0 : 1;
    }

    HANDLE mtx = CreateMutexW(NULL, TRUE, L"BDDPI_setup_instance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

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
