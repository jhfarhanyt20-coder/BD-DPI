// Checks the "Exact aim" rules (src/pointer.h): when Windows acceleration is
// switched off, and that the user's own values survive the settings.ini round trip.
// Build + run: test.bat (exit code 0 = all passed).
#include "../src/pointer.h"

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void)
{
    /* flat = speed 10 and acceleration 0, thresholds do not matter */
    PtrVals winDefault = {10, {6, 10, 1}};
    PtrVals flat = {10, {0, 0, 0}};
    PtrVals slowNoAcc = {6, {0, 0, 0}};
    CHECK(PtrIsFlat(flat));
    CHECK(!PtrIsFlat(winDefault));           /* "Enhance pointer precision" on */
    CHECK(!PtrIsFlat(slowNoAcc));            /* speed not 1:1 */

    /* when to hold Windows flat */
    CHECK(PtrWantFlat(true, true, false));   /* game mode + exact aim (default) */
    CHECK(PtrWantFlat(true, true, true));
    CHECK(PtrWantFlat(true, false, true));   /* the hook always needs 1:1 */
    CHECK(!PtrWantFlat(true, false, false)); /* game mode, exact aim off: leave Windows alone */
    CHECK(!PtrWantFlat(false, true, true));  /* engine off: user's own values */
    CHECK(!PtrWantFlat(false, true, false));

    /* the saved original round-trips exactly */
    WCHAR b[48];
    PtrVals v = {0, {0, 0, 0}};
    PtrFormat(winDefault, b, 48);
    CHECK(wcscmp(b, L"10,6,10,1") == 0);
    CHECK(PtrParse(b, &v));
    CHECK(v.speed == 10 && v.accel[0] == 6 && v.accel[1] == 10 && v.accel[2] == 1);
    PtrVals odd = {14, {4, 12, 2}};
    PtrFormat(odd, b, 48);
    CHECK(PtrParse(b, &v) && v.speed == 14 && v.accel[0] == 4 && v.accel[1] == 12 && v.accel[2] == 2);

    /* broken or empty values are never written back to Windows */
    PtrVals keep = {7, {1, 2, 1}};
    v = keep;
    CHECK(!PtrParse(L"", &v));
    CHECK(!PtrParse(NULL, &v));
    CHECK(!PtrParse(L"10,6,10", &v));
    CHECK(!PtrParse(L"10,6,10,1,5", &v));
    CHECK(!PtrParse(L"0,6,10,1", &v));
    CHECK(!PtrParse(L"21,6,10,1", &v));
    CHECK(!PtrParse(L"10,6,10,3", &v));
    CHECK(!PtrParse(L"10,-1,10,1", &v));
    CHECK(!PtrParse(L"abc", &v));
    CHECK(v.speed == 7 && v.accel[2] == 1);   /* untouched on failure */

    if (fails) { printf("%d check(s) failed\n", fails); return 1; }
    printf("PASS exact aim: flat rule, when to hold it, original saved and restored\n");
    return 0;
}
