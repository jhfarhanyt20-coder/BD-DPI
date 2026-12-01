// Checks the game-mode driver code without a driver: the sensitivity math, the
// version rule, the write layout, and - through Raw Accel's own modifier code
// from the vendored headers - that a written profile really moves the mouse by
// stage / native x X% and Y/X.
// Build + run: test.bat (exit code 0 = all passed). Needs /std:c++17.
#include "../src/game_driver.cpp"
#include <math.h>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static bool Near(double a, double b) { return fabs(a - b) < 1e-9; }

/* run one move through the same code the driver runs per packet */
static vec2d Move(GdPacket &p, double x, double y)
{
    ra::modifier m(p.mod);
    ra::speed_processor sp;
    sp.init(p.mod.prof.speed_processor_args);
    vec2d in = {x, y};
    m.modify(in, sp, p.mod, 1.0 /* device dpi 0 -> factor 1 */, 1.0 /* ms */);
    return in;
}

static GdPacket pk;

int main(void)
{
    /* layout: io_base is 3 bools + 2 ints + 2 doubles (32) + 2 unsigned = 40 bytes */
    CHECK(sizeof(ra::io_base) == 40);
    CHECK(alignof(ra::io_base) == alignof(ra::modifier_settings));
    CHECK(sizeof(GdPacket) == sizeof(ra::io_base) + sizeof(ra::modifier_settings));

    /* sensitivity: output DPI = 1000 x stage / native x X% */
    CHECK(Near(GdOutputDpi(1600, 800, 100), 2000));
    CHECK(Near(GdOutputDpi(800, 800, 100), 1000));
    CHECK(Near(GdOutputDpi(400, 1000, 50), 200));
    CHECK(Near(GdOutputDpi(3200, 1600, 150), 3000));
    CHECK(Near(GdYxRatio(100, 50), 0.5));
    CHECK(Near(GdYxRatio(80, 120), 1.5));
    CHECK(Near(GdYxRatio(0, 100), 1));

    /* version: exactly the driver these headers describe */
    CHECK(GdVersionOk(1, 7, 0));
    CHECK(!GdVersionOk(1, 7, 1));
    CHECK(!GdVersionOk(1, 6, 1));
    CHECK(!GdVersionOk(0, 0, 0));
    CHECK(!GdVersionOk(2, 0, 0));

    /* the packet the writer sends */
    CHECK(GdBuild(pk, GdOutputDpi(1600, 800, 100), GdYxRatio(100, 50)));
    CHECK(pk.base.modifier_data_size == 1 && pk.base.device_data_size == 0);
    CHECK(!pk.base.default_dev_cfg.disable && pk.base.default_dev_cfg.dpi == 0);
    CHECK(wcscmp(pk.mod.prof.name, L"default") == 0);
    CHECK(pk.mod.prof.accel_x.mode == ra::accel_mode::noaccel);
    CHECK(pk.mod.prof.accel_y.mode == ra::accel_mode::noaccel);
    CHECK(!pk.mod.data.flags.apply_rotate && !pk.mod.data.flags.clamp_speed);

    /* what the driver does with it: X x2, Y x2 x0.5, at any speed (no acceleration) */
    vec2d o = Move(pk, 10, -6);
    CHECK(Near(o.x, 20) && Near(o.y, -6));
    o = Move(pk, 300, 40);
    CHECK(Near(o.x, 600) && Near(o.y, 40));

    /* stage = native, 100 / 100: one count stays one count */
    CHECK(GdBuild(pk, GdOutputDpi(800, 800, 100), GdYxRatio(100, 100)));
    o = Move(pk, 7, 3);
    CHECK(Near(o.x, 7) && Near(o.y, 3));

    /* invalid values are never written */
    CHECK(!GdBuild(pk, 0, 1));
    CHECK(!GdBuild(pk, 1000, 0));

    if (fails) { printf("%d check(s) failed\n", fails); return 1; }
    printf("PASS game driver: math, version %d.%d.%d only, write of %u bytes, driver output\n",
           RA_VER_MAJOR, RA_VER_MINOR, RA_VER_PATCH, (unsigned)sizeof(GdPacket));
    return 0;
}
