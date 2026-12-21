// obd::TruckClock: the Pi's clock from the truck's DD00 count. No truck, no clock changes: only the decisions.
// The readings are real ones from 2026-12-21 (BECM 7E4, Pi NTP-synced).
#include <cmath>
#include <cstdio>
#include "../src/obd/TruckClock.h"

static int fails = 0;
#define CHECK(c, m) do { if (c) std::printf("ok: %s\n", m); else { std::printf("FAIL: %s\n", m); ++fails; } } while (0)

int main() {
    using obd::TruckClock;
    const double real = 1797870429.852; const uint32_t dd = 950186051;   // 11:27:09 EST, and what the BECM said then

    {   // the default epoch reproduces the real time from the real reading
        TruckClock c; CHECK(std::fabs(c.epoch + dd / 10.0 - real) < 2, "default epoch: DD00 950186051 is 2026-12-21 16:27:09 UTC within 2 s");
    }
    {   // Pi clock 201 s slow (seen at boot): one reading is not enough, the second (30 s later, agreeing) sets it
        TruckClock c; const double slow = real - 201;
        auto r1 = c.onReading(dd, slow, false, 1000);
        CHECK(r1.act == TruckClock::None, "a single reading does not touch the clock");
        auto r2 = c.onReading(dd + 300, slow + 30, false, 31000);
        CHECK(r2.act == TruckClock::SetClock && std::fabs(r2.target - (real + 30)) < 2, "the second agreeing reading sets the clock to the truck's time");
        auto r3 = c.onReading(dd + 600, real + 60, false, 61000);
        CHECK(r3.act == TruckClock::None, "set once per boot");
    }
    {   // already right: trusted, not stepped
        TruckClock c; c.onReading(dd, real, false, 1000); auto r = c.onReading(dd + 300, real + 30.5, false, 31000);
        CHECK(r.act == TruckClock::Trust, "a clock within 2 s is trusted, not stepped");
    }
    {   // two readings that disagree (a module answering garbage) do nothing
        TruckClock c; c.onReading(dd, real - 500, false, 1000); auto r = c.onReading(dd + 5000, real - 470, false, 31000);
        CHECK(r.act == TruckClock::None && !c.done, "readings that disagree by more than 5 s do not set the clock");
    }
    {   // the count restarted (12 V disconnect): the time it gives is before 2025 -> ignored until NTP re-measures the epoch
        TruckClock c; c.onReading(1000, real, false, 1000); auto r = c.onReading(1300, real + 30, false, 31000);
        CHECK(r.act == TruckClock::None, "a time before 2025 is never set");
        auto k = c.onReading(1600, real + 60, true, 61000);
        CHECK(k.act == TruckClock::Calibrated && std::fabs(c.epoch - (real + 60 - 160)) < 0.01, "with NTP the epoch is re-measured");
    }
    {   // NTP and the truck agree: nothing to re-measure
        TruckClock c; auto r = c.onReading(dd, real, true, 1000);
        CHECK(r.act == TruckClock::None, "NTP within 5 s of the truck: the epoch is kept");
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("ALL PASSED\n");
    return 0;
}
