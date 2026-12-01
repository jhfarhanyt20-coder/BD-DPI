/*
 * BD DPI mouse driver: what the app and the driver share.
 * The driver (driver/bddpi-mouse) scales every relative mouse move at the
 * driver level, so games and emulators that read raw input see it too.
 * The app opens \\.\BDDpiMouse and sends one small packet; it takes effect at
 * once (no delay), and the driver keeps it until the next packet or a restart.
 */
#pragma once
#ifdef _KERNEL_MODE
#include <ntddk.h>
#else
#include <windows.h>
#include <winioctl.h>
#endif

#define BDDPI_DRIVER_MAJOR 1
#define BDDPI_DRIVER_MINOR 0

#define BDDPI_DEVICE_NAME   L"\\Device\\BDDpiMouse"
#define BDDPI_DOS_NAME      L"\\DosDevices\\BDDpiMouse"
#define BDDPI_USER_PATH     L"\\\\.\\BDDpiMouse"

#define BDDPI_IOCTL_TYPE    0xBDD
#define IOCTL_BDDPI_GET_VERSION CTL_CODE(BDDPI_IOCTL_TYPE, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BDDPI_SET_SCALE   CTL_CODE(BDDPI_IOCTL_TYPE, 0x802, METHOD_BUFFERED, FILE_WRITE_ACCESS)

/* scale factors in 16.16 fixed point: 65536 = 1.0 (no change) */
#define BDDPI_ONE        65536L
#define BDDPI_SCALE_MIN  (BDDPI_ONE / 20)   /* 0.05x */
#define BDDPI_SCALE_MAX  (BDDPI_ONE * 20)   /* 20x   */

#define BDDPI_FLAG_ENABLED 0x1u

typedef struct _BDDPI_VERSION {
    unsigned long Major;
    unsigned long Minor;
} BDDPI_VERSION;

typedef struct _BDDPI_SCALE {
    long ScaleX;            /* 16.16 */
    long ScaleY;            /* 16.16 */
    unsigned long Flags;    /* BDDPI_FLAG_ENABLED, else moves pass through unchanged */
} BDDPI_SCALE;

#ifndef _KERNEL_MODE
/* stage DPI / native DPI x X% (and Y%) -> the packet the driver expects */
static inline BDDPI_SCALE BdDpiScaleFor(int stageDpi, int nativeDpi, int xPercent, int yPercent, bool on)
{
    BDDPI_SCALE s;
    double f = nativeDpi > 0 ? (double)stageDpi / nativeDpi : 1.0;
    double x = f * xPercent / 100.0, y = f * yPercent / 100.0;
    long lx = (long)(x * BDDPI_ONE + 0.5), ly = (long)(y * BDDPI_ONE + 0.5);
    if (lx < BDDPI_SCALE_MIN) lx = BDDPI_SCALE_MIN;
    if (lx > BDDPI_SCALE_MAX) lx = BDDPI_SCALE_MAX;
    if (ly < BDDPI_SCALE_MIN) ly = BDDPI_SCALE_MIN;
    if (ly > BDDPI_SCALE_MAX) ly = BDDPI_SCALE_MAX;
    s.ScaleX = lx; s.ScaleY = ly; s.Flags = on ? BDDPI_FLAG_ENABLED : 0;
    return s;
}

/* true when our driver is loaded and speaks this version */
static inline bool BdDpiDriverReady(void)
{
    HANDLE h = CreateFileW(BDDPI_USER_PATH, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    BDDPI_VERSION v = {0, 0}; DWORD got = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_BDDPI_GET_VERSION, NULL, 0, &v, sizeof v, &got, NULL);
    CloseHandle(h);
    return ok && got == sizeof v && v.Major == BDDPI_DRIVER_MAJOR;
}

/* send the scale; applies immediately */
static inline bool BdDpiDriverSet(const BDDPI_SCALE *s)
{
    HANDLE h = CreateFileW(BDDPI_USER_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD got = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_BDDPI_SET_SCALE, (LPVOID)s, sizeof *s, NULL, 0, &got, NULL);
    CloseHandle(h);
    return ok != FALSE;
}
#endif
