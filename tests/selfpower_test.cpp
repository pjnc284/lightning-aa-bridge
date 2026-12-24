// g++ -std=c++17 -O1 -Isrc tests/selfpower_test.cpp src/obd/Obd.cpp -o selfpower-test -lpthread -lutil && ./selfpower-test
// power_self: the 12 V reading, the low-voltage power-off and the "truck in use again" restart rule (obd/SelfPower.h).
#include "obd/SelfPower.h"
#include <cmath>
#include <iostream>

static int fails = 0;
#define CHK(c, m) do { if (!(c)) { std::cout << "FAIL: " << m << std::endl; ++fails; } else std::cout << "ok:   " << m << std::endl; } while (0)

static void set(obd::Field& f, double v, int64_t at) { f.v = v; f.at_ms = at; f.ok = true; }

int main() {
    using power::LowVoltageOff;
    const int64_t T = 1000000;

    // which reading is the truck's 12 V
    { obd::Snapshot s; s.now_ms = T; CHK(std::isnan(power::truckVolts(s)), "volts: no reading -> NaN");
      set(s.port_v, 12.6, T - 60000); CHK(std::fabs(power::truckVolts(s) - 12.6) < 1e-9, "volts: the port reading while the truck is silent");
      set(s.lv_v, 14.3, T - 2000); CHK(std::fabs(power::truckVolts(s) - 14.3) < 1e-9, "volts: the 12 V battery reading wins while modules answer");
      set(s.lv_v, 14.3, T - 20000); CHK(std::fabs(power::truckVolts(s) - 12.6) < 1e-9, "volts: a stale battery reading falls back to the port");
      set(s.port_v, 12.6, T - 200000); CHK(std::isnan(power::truckVolts(s)), "volts: both stale -> NaN"); }

    // power off after 120 s below 13.0 V, standing
    { LowVoltageOff p(13.0, 120);
      CHK(p.tick(T, 14.6, false) == LowVoltageOff::NONE, "off: charging (14.6 V) does nothing");
      CHK(p.tick(T + 1000, 12.7, false) == LowVoltageOff::STARTED, "off: the charge ends (12.7 V): wait starts");
      CHK(p.tick(T + 60000, 12.7, false) == LowVoltageOff::NONE, "off: 59 s in: still waiting");
      CHK(p.tick(T + 61000, 13.6, false) == LowVoltageOff::CANCELLED, "off: the 12 V comes back (truck switched on): cancelled");
      CHK(p.tick(T + 62000, 12.7, false) == LowVoltageOff::STARTED, "off: low again: the wait starts over");
      CHK(p.tick(T + 62000 + 119000, 12.7, false) == LowVoltageOff::NONE, "off: 119 s: not yet");
      CHK(p.tick(T + 62000 + 120000, 12.7, false) == LowVoltageOff::POWER_OFF, "off: 120 s below 13.0 V: power off");
      CHK(p.tick(T + 62000 + 121000, 12.7, false) == LowVoltageOff::NONE, "off: only once"); }
    { LowVoltageOff p(13.0, 120);
      CHK(p.tick(T, 12.5, true) == LowVoltageOff::NONE, "off: never while moving");
      CHK(p.tick(T + 1000, std::nan(""), false) == LowVoltageOff::NONE, "off: no reading is never a reason");
      p.tick(T + 2000, 12.5, false); CHK(p.tick(T + 3000, 12.5, true) == LowVoltageOff::CANCELLED, "off: moving cancels the wait");
      CHK(p.tick(T + 400000, 12.5, true) == LowVoltageOff::NONE, "off: still moving: nothing"); }
    { LowVoltageOff p(0, 120); CHK(p.tick(T, 11.0, false) == LowVoltageOff::NONE && p.tick(T + 999000, 11.0, false) == LowVoltageOff::NONE, "off: power_off_below_v=0 never powers off"); }

    // what the truck is doing
    { obd::Snapshot s; s.now_ms = T;
      CHK(power::truckUse(s) == 0, "use: silent -> 0");
      s.vehicle_awake = true; CHK(power::truckUse(s) == 1, "use: awake, unplugged -> 1");
      set(s.prox_status, 1, T - 1000); CHK(power::truckUse(s) == 0, "use: awake but plugged in -> 0");
      set(s.speed_mps, 8.0, T - 1000); CHK(power::truckUse(s) == 2, "use: moving -> 2"); }

    // restart only once the truck is in use AGAIN
    { power::InUseAgain a;
      CHK(!a.tick(1) && !a.tick(1), "again: just switched off, door open (awake, unplugged): stay up");
      CHK(!a.tick(0), "again: plugged in / asleep: stay up");
      CHK(a.tick(1), "again: awake and unplugged after that (unplugged, or switched on): restart"); }
    { power::InUseAgain a; CHK(!a.tick(1) && a.tick(2), "again: driving off without the truck sleeping: restart"); }

    std::cout << (fails ? "SELFPOWER TEST FAILED" : "SELFPOWER TEST PASSED") << std::endl;
    return fails ? 1 : 0;
}
