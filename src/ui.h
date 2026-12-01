// Shared drawing helpers (GDI+) for the BD DPI app and its setup.
// Fonts: Bahnschrift (headings / numbers), Segoe UI (body),
//        Segoe MDL2 Assets (vector icon font) - all built into Windows 10/11.
#pragma once
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#pragma comment(lib, "gdiplus.lib")
using namespace Gdiplus;

// palette (black theme)
#define COL_BG      0x000000
#define COL_PANEL   0x0A0A0C
#define COL_CARD    0x111114
#define COL_CARD2   0x19191E
#define COL_LINE    0x202026
#define COL_TEXT    0xF2F2F5
#define COL_DIM     0x8A8A96
#define COL_DIM2    0x4E4E58
#define COL_ACCENT  0x00D1FF
#define COL_RED     0xFF3B4E
#define COL_GREEN   0x2BE88A

#define F_HEAD  L"Bahnschrift SemiBold"
#define F_NUM   L"Bahnschrift"
#define F_BODY  L"Segoe UI"
#define F_ICON  L"Segoe MDL2 Assets"

// icon glyphs (Segoe MDL2 Assets)
#define IC_CLOSE    L"\xE8BB"
#define IC_MIN      L"\xE921"
#define IC_POWER    L"\xE7E8"
#define IC_LINK     L"\xE71B"
#define IC_MOUSE    L"\xE962"
#define IC_GAUGE    L"\xEC4A"
#define IC_TARGET   L"\xE962"
#define IC_KEYBOARD L"\xE765"
#define IC_PLUS     L"\xE710"
#define IC_MINUS    L"\xE738"
#define IC_CHECK    L"\xE8FB"
#define IC_DELETE   L"\xE74D"
#define IC_DOWNLOAD L"\xE896"
#define IC_FOLDER   L"\xE8B7"
#define IC_ROCKET   L"\xE945"
#define IC_MOVE     L"\xE759"
#define IC_INFO     L"\xE946"
#define IC_GAME     L"\xE7FC"

static inline Color C(DWORD rgb, BYTE a = 255)
{
    return Color(a, (BYTE)(rgb >> 16), (BYTE)(rgb >> 8), (BYTE)rgb);
}

struct Box { REAL x, y, w, h; };
static inline bool In(const Box &b, REAL x, REAL y)
{
    return x >= b.x && y >= b.y && x < b.x + b.w && y < b.y + b.h;
}

static void RRPath(GraphicsPath &p, REAL x, REAL y, REAL w, REAL h, REAL r)
{
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    p.Reset();
    if (r <= 0.5f) { p.AddRectangle(RectF(x, y, w, h)); return; }
    REAL d = r * 2;
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
}

static void FillRR(Graphics &g, Color c, REAL x, REAL y, REAL w, REAL h, REAL r)
{
    GraphicsPath p; RRPath(p, x, y, w, h, r);
    SolidBrush b(c); g.FillPath(&b, &p);
}

static void LineRR(Graphics &g, Color c, REAL x, REAL y, REAL w, REAL h, REAL r, REAL pw = 1)
{
    GraphicsPath p; RRPath(p, x, y, w, h, r);
    Pen pen(c, pw); g.DrawPath(&pen, &p);
}

enum { AL_L = 0, AL_C = 1, AL_R = 2 };

static void Txt(Graphics &g, const WCHAR *s, REAL x, REAL y, REAL w, REAL h,
                REAL size, Color c, int align = AL_L, const WCHAR *face = F_BODY, int style = FontStyleRegular)
{
    FontFamily ff(face);
    Font f(ff.IsAvailable() ? &ff : FontFamily::GenericSansSerif(), size, style, UnitPixel);
    StringFormat sf;
    sf.SetAlignment(align == AL_L ? StringAlignmentNear : align == AL_C ? StringAlignmentCenter : StringAlignmentFar);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    sf.SetTrimming(StringTrimmingEllipsisPath);
    SolidBrush b(c);
    g.DrawString(s, -1, &f, RectF(x, y, w, h), &sf, &b);
}

// vector icon centered in the box
static void Icon(Graphics &g, const WCHAR *glyph, REAL x, REAL y, REAL w, REAL h, REAL size, Color c)
{
    Txt(g, glyph, x, y, w, h, size, c, AL_C, F_ICON);
}

static void Toggle(Graphics &g, REAL x, REAL y, bool on, bool hover, DWORD accent = COL_ACCENT)
{
    FillRR(g, on ? C(accent) : C(hover ? 0x34343C : 0x24242A), x, y, 40, 22, 11);
    SolidBrush k(on ? C(0x000000) : C(hover ? 0xC8C8D0 : 0x9A9AA4));
    g.FillEllipse(&k, on ? x + 21 : x + 3, y + 3, 16.0f, 16.0f);
}

static void Button(Graphics &g, const Box &b, const WCHAR *icon, const WCHAR *label,
                   DWORD fill, DWORD text, bool hover, bool outline = false)
{
    if (outline) {
        FillRR(g, C(hover ? COL_CARD2 : COL_CARD), b.x, b.y, b.w, b.h, 8);
        LineRR(g, C(hover ? 0x4A4A54 : COL_LINE), b.x + .5f, b.y + .5f, b.w - 1, b.h - 1, 8);
    } else {
        FillRR(g, C(fill, hover ? 255 : 220), b.x, b.y, b.w, b.h, 8);
    }
    if (icon) {
        // icon + label as one centered group
        FontFamily ff(F_HEAD);
        Font f(ff.IsAvailable() ? &ff : FontFamily::GenericSansSerif(), 14, FontStyleRegular, UnitPixel);
        RectF m; g.MeasureString(label, -1, &f, PointF(0, 0), &m);
        REAL total = 22 + m.Width, sx = b.x + (b.w - total) / 2;
        Icon(g, icon, sx, b.y, 16, b.h, 13, C(text));
        Txt(g, label, sx + 22, b.y, m.Width + 4, b.h, 14, C(text), AL_L, F_HEAD);
    } else {
        Txt(g, label, b.x, b.y, b.w, b.h, 14, C(text), AL_C, F_HEAD);
    }
}

// the BD DPI mark: rounded mouse with a glowing scroll wheel
static void Logo(Graphics &g, REAL x, REAL y, REAL s, DWORD col)
{
    REAL w = s * 0.64f, ox = x + (s - w) / 2;
    Pen p(C(col), s > 30 ? s * 0.07f : 1.7f);
    GraphicsPath path; RRPath(path, ox, y, w, s, w / 2);
    g.DrawPath(&p, &path);
    g.DrawLine(&p, ox + w * 0.08f, y + s * 0.42f, ox + w * 0.92f, y + s * 0.42f);
    g.DrawLine(&p, ox + w / 2, y + s * 0.02f, ox + w / 2, y + s * 0.42f);
    SolidBrush b(C(col));
    FillRR(g, C(col), ox + w / 2 - s * 0.055f, y + s * 0.13f, s * 0.11f, s * 0.20f, s * 0.055f);
}

// title bar: close at (W-46), minimize at (W-92). hover: 1=min 2=close
static void TitleBar(Graphics &g, REAL W, const WCHAR *title, const WCHAR *sub, int hover, bool showMin)
{
    SolidBrush bg(C(COL_BG));
    g.FillRectangle(&bg, 0.0f, 0.0f, W, 44.0f);
    Logo(g, 16, 12, 20, COL_ACCENT);
    Txt(g, title, 44, 0, 120, 44, 15, C(COL_TEXT), AL_L, F_HEAD);
    if (sub) Txt(g, sub, 112, 1, 260, 44, 12, C(COL_DIM2), AL_L, F_NUM);
    if (hover == 2) { SolidBrush r(C(0xE81123)); g.FillRectangle(&r, W - 46, 0.0f, 46.0f, 44.0f); }
    Icon(g, IC_CLOSE, W - 46, 0, 46, 44, 10, C(hover == 2 ? 0xFFFFFF : COL_DIM));
    if (showMin) {
        if (hover == 1) { SolidBrush h(C(0x1C1C22)); g.FillRectangle(&h, W - 92, 0.0f, 46.0f, 44.0f); }
        Icon(g, IC_MIN, W - 92, 0, 46, 44, 10, C(hover == 1 ? 0xFFFFFF : COL_DIM));
    }
    Pen sep(C(COL_LINE), 1);
    g.DrawLine(&sep, 0.0f, 43.5f, W, 43.5f);
}

// Win11 rounded corners + dark border; ignored on Win10
static void NiceFrame(HWND h)
{
    typedef HRESULT(WINAPI * DSWA)(HWND, DWORD, LPCVOID, DWORD);
    HMODULE m = LoadLibraryW(L"dwmapi.dll");
    if (!m) return;
    DSWA f = (DSWA)GetProcAddress(m, "DwmSetWindowAttribute");
    if (f) {
        int round = 2; COLORREF border = RGB(34, 34, 42);
        f(h, 33, &round, sizeof round);
        f(h, 34, &border, sizeof border);
    }
}

// double-buffered paint: calls draw(g) in 96-dpi logical units
template <class F>
static void PaintBuffered(HWND h, double scale, F draw)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT rc; GetClientRect(h, &rc);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    HGDIOBJ old = SelectObject(mem, bmp);
    {
        Graphics g(mem);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.ScaleTransform((REAL)scale, (REAL)scale);
        g.Clear(C(COL_BG));
        draw(g);
    }
    BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(h, &ps);
}
