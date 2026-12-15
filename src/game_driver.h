/*
 * BD DPI game mode: the one seam between the app and a kernel mouse driver.
 *
 * Games and Android emulators (BlueStacks, MSI App Player) read Raw Input, which
 * the app's low-level hook cannot change. A mouse filter driver changes the raw
 * stream itself. Today the driver behind this interface is the Microsoft-signed
 * Raw Accel 1.7 filter driver (MIT, see THIRD-PARTY-NOTICES.txt); the app only
 * calls the functions below, so another driver can replace it later by
 * rewriting game_driver.cpp alone.
 *
 * Built in its own translation unit (game_driver.cpp, /std:c++17) because the
 * Raw Accel headers need NOMINMAX while GDI+ needs the min/max macros.
 */
#pragma once
#include <windows.h>

enum {
    GD_NOT_INSTALLED = 0,   /* no driver, nothing pending                       */
    GD_RESTART,             /* installed, starts after Windows restarts          */
    GD_ACTIVE,              /* running, right version: game mode can be used      */
    GD_MISMATCH,            /* running, but not the version BD DPI was built for  */
    GD_REMOVE_RESTART       /* removed, still loaded until Windows restarts       */
};

struct GdStatus {
    int state;
    int major, minor, patch;    /* version the running driver reports (0 if none) */
};

/* the driver version BD DPI writes for, shown in messages */
#define GD_NEED_W L"1.7.0"

/* ---------------------------------------------------------------- status */
GdStatus GdQuery(void);

/* ------------------------------------------------------- settings writes
 * Writes run on one worker thread. The driver waits about 1 second inside
 * every write, so only the latest request is kept: rapid stage changes
 * collapse into one write. After each write the worker posts
 * msg(wParam = 1 written / 0 failed, lParam = 1 on / 0 off) to notify. */
bool GdStart(HWND notify, UINT msg);
void GdApply(bool on, double outputDpi, double yxRatio);

/* An optional acceleration curve for one stage, Raw Accel's "Linear" with
 * Gain off: sensitivity = 1 + accel * (speed - offset), at most capOut
 * (speed in counts per ms). on = false means constant sensitivity. */
/* the curve's shape; every shape ends at the same ceiling (capOut), Gain off */
enum {
    GD_CURVE_LINEAR = 0,    /* 1 + accel x speed, straight up to the cap        */
    GD_CURVE_CLASSIC,       /* 1 + (accel x speed)^2: softer start              */
    GD_CURVE_NATURAL,       /* eases up to the cap and stays                    */
    GD_CURVE_JUMP,          /* 1:1 when slow, the cap above 1 count/ms (smooth) */
    GD_CURVE_SYNC,          /* below 1 when slow, above when fast, 1 at 1 c/ms  */
    GD_CURVE_COUNT
};
struct GdCurve {
    bool   on;
    double accel;      /* Acceleration (Linear, Classic) */
    double capOut;     /* Cap: Output / limit (>= 1)     */
    double offset;     /* Input Offset                   */
    int    mode;       /* GD_CURVE_*                     */
};
/* same as GdApply, with the curve (NULL = none) */
void GdApplyCurve(bool on, double outputDpi, double yxRatio, const GdCurve *curve);
/* the curve's multiplier at one speed (counts/ms), for the mouse hook outside
 * game mode, so the stage feels the same there; 1 when the curve is off */
double GdCurveScale(const GdCurve *curve, double speed);
/* optionally writes "off", then stops the worker (bounded wait).
 * Returns true when the last value the driver accepted is "off". */
bool GdStop(bool writeOff);

/* ------------------------------------------------- install / remove
 * dir = the folder that holds installer.exe, uninstaller.exe and
 * driver\rawaccel.sys (BD DPI's install folder + "\driver").
 * GdFilesOk checks every file's SHA-256 against the pinned values.
 *
 * Install and remove run in ONE elevated step: BDDpi.exe started with
 * GD_ARG_INSTALL / GD_ARG_REMOVE ("runas") calls GdElevatedMain, which runs the
 * driver's own installer, then restarts every present mouse so its device
 * stack reloads the class filter without a Windows restart, then checks that
 * the driver answers. The exit code tells the caller what happened. */
#define GD_ARG_INSTALL L"/install-game-driver"
#define GD_ARG_REMOVE  L"/remove-game-driver"
enum {
    GD_RC_DONE = 0,         /* installed and answering / removed: no restart   */
    GD_RC_RESTART = 1,      /* done, Windows must restart to finish            */
    GD_RC_FAILED = 2,       /* the installer did not install / remove it        */
    GD_RC_FILES = 3,        /* bundled files missing or not the pinned ones     */
    GD_RC_CANCELED = 4      /* (caller side) the admin prompt was declined      */
};
bool   GdFilesOk(const WCHAR *dir);
int    GdElevatedMain(const WCHAR *dir, bool install);
/* starts appExe elevated with the install / remove argument; NULL on failure,
 * *canceled = true when the user said No to the admin prompt */
HANDLE GdRunElevated(HWND owner, const WCHAR *appExe, bool install, bool *canceled);
/* waits for that process (keeps the caller's window painting) -> GD_RC_* */
int    GdWaitElevated(HANDLE proc);

/* ------------------------------------------------ pure parts (unit tested) */
/* constant sensitivity: the driver's output DPI for one stage */
double GdOutputDpi(int stageDpi, int nativeDpi, int xPct);
/* Y speed relative to X */
double GdYxRatio(int xPct, int yPct);
bool   GdVersionOk(int major, int minor, int patch);
