#pragma once
// The Pi on its own 12 V supply (power_self): when to power it off, and when the truck is in use again. Pure logic, no I/O: tests/selfpower_test.cpp.
#include "Obd.h"
#include <cmath>
#include <cstdint>

namespace power {

// The truck's 12 V from one OBD snapshot: the 12 V battery reading (402A) while modules answer, else the adapter's own reading of the port (ATRV), which the
// poller takes once a minute while the truck is silent. NaN = no recent reading (adapter not connected): never a reason to power off.
inline double truckVolts(const obd::Snapshot& s) {
    const int64_t n = s.now_ms;
    if (s.lv_v.fresh(n, 15000) && s.lv_v.v > 5) return s.lv_v.v;
    if (s.port_v.fresh(n, 180000) && s.port_v.v > 5) return s.port_v.v;
    return std::nan("");
}

inline bool moving(const obd::Snapshot& s) { return s.speed_mps.fresh(s.now_ms, 5000) && s.speed_mps.v >= 1.0; }

// What the truck is doing, for a bridge that stayed up after Sync went away: 0 = asleep or plugged in (nobody needs Android Auto), 1 = awake and unplugged
// (just parked, or just switched on: cannot tell which), 2 = moving.
inline int truckUse(const obd::Snapshot& s) {
    if (moving(s)) return 2;
    return s.vehicle_awake && !s.plugged() ? 1 : 0;
}

// Powers the Pi off after the 12 V has stayed below `below_v` for `after_s` with the truck standing. Moving, a reading at or above the limit, or no reading
// starts the wait over.
class LowVoltageOff {
public:
    enum Step { NONE, STARTED, CANCELLED, POWER_OFF };
    LowVoltageOff(double below_v, int after_s) : below_v_(below_v), after_ms_((int64_t)after_s * 1000) {}
    Step tick(int64_t now_ms, double volts, bool is_moving) {
        if (done_ || below_v_ <= 0) return NONE;
        const bool low = !std::isnan(volts) && volts < below_v_ && !is_moving;
        if (!low) { if (since_ms_) { since_ms_ = 0; return CANCELLED; } return NONE; }
        if (!since_ms_) { since_ms_ = now_ms; return STARTED; }
        if (now_ms - since_ms_ >= after_ms_) { done_ = true; return POWER_OFF; }
        return NONE;
    }
    int64_t lowSinceMs() const { return since_ms_; }
private:
    double below_v_; int64_t after_ms_; int64_t since_ms_ = 0; bool done_ = false;
};

// For a stuck USB reader after Sync went away: restart the bridge (to re-enumerate USB) only once the truck is in use again. "Again" means it was asleep or
// plugged in at some point since, or it moves: switching off and opening the door leaves it awake and unplugged for a while, which must not count.
class InUseAgain {
public:
    bool tick(int use) {
        if (use == 2) return true;
        if (use == 0) idle_seen_ = true;
        return use == 1 && idle_seen_;
    }
private:
    bool idle_seen_ = false;
};

}  // namespace power
