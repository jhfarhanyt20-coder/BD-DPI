/* Arrow-key steps and the move from 4 / 6 saved stages to 7. */
#include "../src/steps.h"
#include <stdio.h>
static int fails;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)
int main(void)
{
    CHECK(StepDpi(1200, 1, 50, 100, 8000) == 1250);
    CHECK(StepDpi(1250, 1, 50, 100, 8000) == 1300);
    CHECK(StepDpi(1300, -1, 50, 100, 8000) == 1250);
    CHECK(StepDpi(1234, 1, 50, 100, 8000) == 1250);
    CHECK(StepDpi(1234, -1, 50, 100, 8000) == 1200);
    CHECK(StepDpi(1200, 1, 10, 100, 8000) == 1210);
    CHECK(StepDpi(1200, -1, 5, 100, 8000) == 1195);
    CHECK(StepDpi(8000, 1, 50, 100, 8000) == 8000);
    CHECK(StepDpi(100, -1, 50, 100, 8000) == 100);
    CHECK(ArrowStep(false, false) == 50 && ArrowStep(true, false) == 10 && ArrowStep(false, true) == 5);
    CHECK(SavedStageDpi(6, 3) == 1600 && SavedStageDpi(6, 6) == 6400 && SavedStageDpi(6, 2) == 1000);
    CHECK(SavedStageDpi(4, 2) == 1600 && SavedStageDpi(4, 9) == 6400 && SavedStageDpi(7, 3) == 0);
    printf(fails ? "steps: %d failed\n" : "steps: ok\n", fails);
    return fails != 0;
}
