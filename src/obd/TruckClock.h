#pragma once
// The Pi's clock from the truck. The Pi has no clock battery and the truck gives it no internet, so after a boot its clock is the time it was last switched off
// and the trip log refuses to timestamp anything. Ford's DID DD00 ("global real time"), which the PCM (7E0), BECM (7E4) and BCM (726) of this 2023 Lightning all
// answer, counts tenths of a second since a fixed moment: 2023-12-17 22:23:44 UTC, when the truck was built (measured 2026-12-21: 1144 readings over 3 hours,
// every one within 1.7 s of NTP time, the three modules in step). So real time = epoch + DD00 / 10.
//  - Pi NTP-synced: re-measure the epoch; if it moved more than 5 s (a 12 V disconnect could restart the count) the new one is kept and saved.
//  - Pi not synced: two readings in a row that agree within 5 s and fall between 2025 and 2040 set the clock (when it is more than 2 s off) and make it trusted.
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <sys/timex.h>
#include <unistd.h>

namespace obd {

constexpr const char* kTruckClockFlag = "/run/aa-bridge-clock-from-truck";   // tmpfs: exists for the rest of this boot once the truck set (or confirmed) the clock

inline bool ntpSynced() {
    struct timex tx; std::memset(&tx, 0, sizeof tx);
    return ::access("/run/systemd/timesync/synchronized", F_OK) == 0 || (::adjtimex(&tx) != TIME_ERROR && !(tx.status & STA_UNSYNC));
}
inline bool clockFromTruck() { return ::access(kTruckClockFlag, F_OK) == 0; }
inline bool wallClockTrusted() { return ntpSynced() || clockFromTruck(); }

struct TruckClock {
    static constexpr double kDefaultEpoch = 1702851824.5;   // 2023-12-17 22:23:44.5 UTC
    static constexpr double kMinWall = 1735689600;           // 2025-01-01
    static constexpr double kMaxWall = 2208988800;           // 2040-01-01
    static constexpr double kAgreeS = 5, kStepS = 2, kRecalS = 5;

    enum Act { None, SetClock, Trust, Calibrated };
    struct Result { Act act = None; double target = 0; };

    double epoch = kDefaultEpoch;
    bool done = false;                                       // the clock was set or confirmed this boot
    double last_pred = 0; int64_t last_steady_ms = 0;

    static bool plausibleEpoch(double e) { return e > 1600000000 && e < 1900000000; }

    // dd00: the raw count (tenths of a second); wall_s: the Pi's clock now; ntp: that clock is NTP-synced; steady_ms: a monotonic clock.
    Result onReading(uint32_t dd00, double wall_s, bool ntp, int64_t steady_ms) {
        Result r; const double since = dd00 / 10.0;
        if (ntp) {
            const double obs = wall_s - since;
            if (plausibleEpoch(obs) && std::fabs(obs - epoch) > kRecalS) { epoch = obs; r.act = Calibrated; r.target = obs; }
            return r;
        }
        if (done) return r;
        const double pred = epoch + since;
        const bool agrees = last_steady_ms != 0 && std::fabs(pred - (last_pred + (steady_ms - last_steady_ms) / 1000.0)) < kAgreeS;
        last_pred = pred; last_steady_ms = steady_ms;
        if (!agrees || pred < kMinWall || pred > kMaxWall) return r;
        done = true; r.target = pred;
        r.act = std::fabs(pred - wall_s) > kStepS ? SetClock : Trust;
        return r;
    }
};

}  // namespace obd
