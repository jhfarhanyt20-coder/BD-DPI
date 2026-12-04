/*
 * BD DPI "Exact aim": Windows pointer acceleration ("Enhance pointer precision")
 * off while the engine runs, so a fast flick moves exactly as far per count as
 * a slow one. The user's own Windows values are kept in settings.ini while they
 * are changed, so even after a crash the next start puts them back.
 *
 * Pure parts only (no Windows calls) so tests/pointer_test.cpp can check them.
 */
#pragma once
#include <windows.h>
#include <wchar.h>
#include <stdio.h>

struct PtrVals {
    int speed;      /* SPI_GETMOUSESPEED, 1..20, 10 = 1:1                          */
    int accel[3];   /* SPI_GETMOUSE: threshold 1, threshold 2, acceleration (0 = off) */
};

/* 1:1: speed 10 and no acceleration */
static inline bool PtrIsFlat(const PtrVals &v)
{
    return v.speed == 10 && v.accel[2] == 0;
}

/* flat while the engine is live and either the user wants exact aim or the
   hook scales (the hook's numbers are only exact with a flat pointer) */
static inline bool PtrWantFlat(bool live, bool exactAim, bool hookScales)
{
    return live && (exactAim || hookScales);
}

/* "speed,t1,t2,accel" for settings.ini */
static inline void PtrFormat(const PtrVals &v, WCHAR *out, int n)
{
    swprintf(out, n, L"%d,%d,%d,%d", v.speed, v.accel[0], v.accel[1], v.accel[2]);
}

/* false when the text is missing or not a sane Windows value */
static inline bool PtrParse(const WCHAR *s, PtrVals *v)
{
    PtrVals t;
    WCHAR extra;
    if (!s || swscanf(s, L"%d,%d,%d,%d%c", &t.speed, &t.accel[0], &t.accel[1], &t.accel[2], &extra) != 4)
        return false;
    if (t.speed < 1 || t.speed > 20) return false;
    if (t.accel[0] < 0 || t.accel[1] < 0 || t.accel[2] < 0 || t.accel[2] > 2) return false;
    *v = t;
    return true;
}
