/* BD DPI - small rules without Windows calls, so test.bat can check them:
 * how far an arrow key moves the DPI, and which stage a saved number means. */
#pragma once

/* one key press: the next multiple of `step` in that direction (1200 -> 1250
   -> 1300; 1234 -> 1250 up, 1200 down), kept inside lo..hi */
static inline int StepDpi(int v, int dir, int step, int lo, int hi)
{
    int n = dir > 0 ? (v / step + 1) * step : ((v + step - 1) / step - 1) * step;
    return n < lo ? lo : n > hi ? hi : n;
}

/* arrows 50, with Shift 10, with Ctrl 5 */
static inline int ArrowStep(bool shift, bool ctrl) { return ctrl ? 5 : shift ? 10 : 50; }

/* The stage number (1..) saved by a build that had `savedCount` stages, as the
   DPI it meant; 0 = this build's own list. 4 stages: up to 0.0.6. 6: 0.0.7. */
static inline int SavedStageDpi(int savedCount, int stage)
{
    static const int four[4] = {800, 1600, 3200, 6400};
    static const int six[6] = {800, 1000, 1600, 2200, 3200, 6400};
    int i = stage - 1;
    if (i < 0) i = 0;
    if (savedCount == 4) return four[i > 3 ? 3 : i];
    if (savedCount == 6) return six[i > 5 ? 5 : i];
    return 0;
}
