#pragma once
// Trip and charge-session statistics computed from the live OBD samples (1 Hz) and the truck's sensor channel. Pure logic: no files, no threads, no clock of
// its own (time is Snapshot::now_ms, the wall clock is handed in and may be "unknown"). TripStore does the files.
//
// Recording is independent of wall-clock synchronization. Sessions use monotonic
// timestamps and are saved even when wall_s is 0. Wall timestamps are optional
// and can be reconstructed only when a trustworthy clock anchor exists for that boot.
// Trip: starts after a few seconds of movement while not plugged in, ends when plugged in or after the truck goes to sleep.
// Charge: starts when charging has held for 10 s, ends when unplugged, done, at its target (the battery % reached the charge target and charging stopped, for 60 s),
// faulted, or stopped (plugged in, not charging, for 5 min). The two never overlap.
// Parked with the truck on (a trip record with session = 1): unplugged, not moving, and the truck on (the 12 V above 13.5 V: the DC/DC only runs while the truck
// is on or charging). A remote start or a warm-up before leaving. When the truck then drives, it is no record of its own: the trip that starts gets its
// energy, time, heater and A/C as its warm-up (kwh_warmup ...), and the trip's efficiency stays the driving alone. When it never drives, it is a record of its own
// (at least 2 min long): ends when switched off (30 s), plugged in (5 s), asleep (60 s), or when the relay cuts the Pi's power (finished at the next start).
// Conditioning (a charge record with session = 1, kept apart from charging): plugged in, not charging, and power coming from the station (or the truck in its
// PRE_COND charge state) for 30 s - keeping a cold pack warm, or departure-time warming of the battery and cabin. Ends when unplugged, when charging starts, after
// 5 min with no power drawn, or when the truck goes to sleep. Never merged with a charge.
// The truck stops answering about 15 min after it is locked, even while it charges (2026-12-23, two adapters). After 10 min of silence an open charge is HELD, not
// finished: when the truck next answers (in this boot or after a power loss) the charge carries on if it still charges, or is finished with the end values read then.
// Either way the energy over the quiet stretch is the rise of the truck's energy reading, and the record is flagged F_FILLED.
// Energy is the integral of pack power over NEW samples only (Field::at_ms advances), split into discharge and regen; an OBD dropout is a gap, not a guess.
// Distance is the integral of speed (the odometer is whole km and is only a cross-check). The pack-power sign is the unverified one: ev_pack_sign flips it and a
// session whose numbers look backwards is flagged F_SIGN_SUSPECT instead of being trusted.
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>
#include "../obd/Obd.h"
#include "../vehicle/VehicleSnapshot.h"

namespace trip {

struct PlaceDef { int kind = 1; double lat = 0, lon = 0, radius_m = 150; };   // kind: 1 home, 2 work

struct Point { int t_s = 0; double lat = 0, lon = 0, alt_m = 0, kph = 0, hdg = 0; };
// One point of a charge's curve or a trip's profile: seconds since the record began, the average pack power over the interval before it (kW; a charge:
// + = into the pack, a trip: + = drawn from the pack, - = regen), the battery % (-1 unknown) and the energy so far (kWh; a charge: into the pack, a trip:
// net used). est: 0 measured, 1 estimated (the stretch the truck was quiet, at the rate before it). Also, over the same interval: the average speed
// (km/h; trips only), the GPS altitude at the point (m; trips only), the outside temperature (C), the coolant heater's average power (kW), and the share of the
// interval the battery's thermal mode was HEAT (heat_f) or one of the coolant (cooling) modes (cool_f), 0..1, and the A/C compressor's average power (kW,
// estimated from its current: obd::Snapshot::ac_kw).
// Unknown: kph < 0, alt_m <= ALT_NONE, t_ext_c <= -900, heater_kw < 0, heat_f / cool_f < 0, ac_kw < 0. No position: a profile is kept and sent whatever include_track says.
constexpr double ALT_NONE = -1e8;
struct CurvePoint { int t_s = 0; double kw = 0, soc = -1, kwh = 0; int est = 0; double kph = -1, alt_m = ALT_NONE, t_ext_c = -999, heater_kw = -1, heat_f = -1, cool_f = -1, t_pack_c = -999;
                    double pin_c = -999, lim_kw = -1, ac_kw = -1;      // charges: the inlet's pin temperature (DC pins on DC, the AC coupler on AC), the kW the pack allowed (48FB)
                    double lv_v = -1; };                                // the 12 V battery's voltage at the point (V; -1 unknown; drives from 2026-12-31 on)

enum Flag : unsigned { F_SIGN_SUSPECT = 1, F_POWER_LOSS = 2, F_DIST_MISMATCH = 4, F_TRACK_CUT = 8, F_LOW_COVERAGE = 16,
                      F_FILLED = 32 };   // a charge the truck went quiet on: its end (or the energy over the quiet stretch) comes from the truck's readings when it next answered

struct Record {
    enum Kind { TRIP = 0, CHARGE = 1 } kind = TRIP;
    int64_t seq = 0;                    // global order across boots (assigned by TripStore); 0 until stored
    std::string id;                     // "<boot8>-<n>": unique, the idempotency key for the server
    std::string boot_id;
    int64_t start_mono_ms = 0, end_mono_ms = 0;   // steady clock of the boot it happened in
    int64_t start_wall_s = 0, end_wall_s = 0;     // 0 = unknown (the Pi has no RTC); wall_est = start derived from the end
    bool wall_est = false;
    double dist_km = 0, odo_start_km = -1, odo_end_km = -1;
    double kwh_out = 0, kwh_regen = 0;            // trip: discharge and regen (kWh, positive numbers)
    double kwh_pack = 0, kwh_by_soc = 0;          // charge: energy into the pack (integral) and the change of the truck's energy_kwh counter
    double soc_start = -1, soc_end = -1, soc_target = -1;
    double kwh_rem_start = -1, kwh_rem_end = -1;
    double max_kph = 0, peak_kw = 0, avg_kw = 0, charge_s = 0, precond_s = 0;   // precond_s: a charge: the pack conditioned while not charging; a trip: the pack heated or cooled while driving
    double evse_v_avg = 0, evse_a_max = 0;
    double t_ext_start_c = -999, t_ext_end_c = -999, t_pack_start_c = -999, t_pack_end_c = -999, t_pack_max_c = -999;
    // Trip detail (-1 / -999 = never measured; uploaded as null). Totals only: nothing here is a location.
    double moving_s = 0, fast_s = 0;              // time above 1 m/s; time at 60 mph (96.6 km/h) or more
    double kwh_stopped = 0;                       // net energy out while standing still (climate, accessories, a parked truck left on)
    double peak_regen_kw = 0;                     // (trips use peak_kw for the highest discharge)
    double t_pack_min_c = -999, t_ext_avg_c = -999;   // coldest pack reading; outside temperature averaged over the time it was read
    double cell_v_min = -1, cell_delta_max_mv = -1;   // lowest module voltage, widest gap between the average and the lowest module (mV)
    double soc_spread_end = -1, lv_v_min = -1;        // module SOC spread at the end (%), lowest 12 V reading
    double range_start_km = -1, range_end_km = -1;    // the truck's own range estimate
    double climb_m = -1, descent_m = -1;              // from the GPS altitude while moving, with a 5 m dead band against its noise
    // Charge detail
    double is_dc = -1;                            // 1 DC fast charge, 0 AC, -1 unknown
    double chargers = 0;                          // AC: onboard chargers that drew current (a 2023 Lightning ER has two)
    double kwh_wall = -1;                         // AC: energy from the station (volts x amps, both chargers), -1 = not measured
    double evse_a_avg = 0, evse_offer_a = 0;      // AC: average amps drawn while charging; the most the station offered (pilot signal)
    double target_reached_s = -1;                 // charging time until the battery reached the target, -1 = never reached
    double taper_soc = -1;                        // DC: battery % where power fell below 80 % of the session's peak (for 30 s)
    double lat = -999, lon = -999;                // a charge: where it happened (the first position read during it); -999 = not known. Uploaded only with include_track=1
    double place = -1;                            // where a charge happened: 1 home, 2 work (within its radius), 0 elsewhere, -1 unknown (no places set, or no position)
    // Winter detail (trips and charges)
    double t_max_start_c = -999, t_max_end_c = -999;   // the warmest battery module (4808, the "Pack max" reading) at the start and the end
    double kwh_heater = -1;                            // energy the coolant heater drew (48DE), -1 = never read
    double pin_max_c = -999;                           // a charge: the warmest inlet pin reading (DC: 4897 / 48A4, AC: 4888)
    double kwh_cool = -1;                              // energy the A/C compressor drew (cabin and battery cooling), estimated from 99AB (obd::Snapshot::ac_kw), -1 = never read
    double kwh_req = -1;                               // a charge: pack volts x the amps the pack asked the charger for (4842), while charging: the most a DC station can have sent. -1 = never read
    double kwh_dcdc = -1;                              // a charge: the DC/DC converter's 12 V output (4836 x 402A) while charging, -1 = never read. On DC the station feeds it too
    double heat_s = -1, cool_s = -1;                   // time the battery's thermal mode was HEAT / a coolant (cooling) mode, -1 = never read
    double session = 0;                                // a charge record: 0 charging, 1 conditioning while plugged in (not charging: keeping the pack warm, departure warming);
                                                       // a trip record: 0 a drive, 1 parked with the truck on and never driven (a warm-up or remote start on its own)
    // A drive's warm-up: the truck on and parked (unplugged) just before it moved. Not part of the trip's energy or efficiency. -1 = none, or not read.
    double kwh_warmup = -1, warmup_s = -1, warmup_heater_kwh = -1, warmup_cool_kwh = -1;
    // The pack's slow health readings, the latest during the record (read hourly; -1 = not read): capacity (485C), the capacity spread between modules (486E),
    // lifetime throughput (485D). bal_s: time the BMS reported cell balancing (4818 = 1), -1 = never read.
    double cap_ah = -1, cap_spread_ah = -1, throughput_ah = -1, bal_s = -1;   // net kWh drawn, seconds, the coolant heater's and the A/C compressor's kWh
    double place_n = -1;                          // which home or work: 1 = the first of that kind in the config, 2 = the second ...; -1 when place is not home or work
    double coverage = 0;                          // fraction of the time with fresh pack power (a charge: of the time until it last charged)
    unsigned flags = 0;
    std::string end_reason;                       // trip: plugged | asleep | power-off | ended | power-loss; charge: complete | unplugged | stopped | fault | power-loss
    std::vector<Point> track;                     // trips: about one point per track_interval_s
    std::vector<CurvePoint> curve;                // charges: the charge curve, one point per curve interval (30 s, doubled each time it reaches max_curve_points); trips: the profile (10 s)
    double duration_s() const { return (end_mono_ms - start_mono_ms) / 1000.0; }
    double net_kwh() const { return kwh_out - kwh_regen; }
    double mi_per_kwh() const;                    // 0 when it cannot be computed (no net energy)
};

class TripLog {
public:
    struct Cfg {
        int min_trip_m = 200;           // shorter trips are discarded
        double pack_sign = 1.0;         // +1: pack_a positive = discharge (assumed)
        int track_interval_s = 2;
        int max_gap_ms = 5000;          // longer gaps between power samples are not integrated
        size_t max_track_points = 20000;
        int curve_interval_s = 30;      // a charge curve point every 30 s...
        size_t max_curve_points = 1500; // ...thinned to every 60 s, 120 s ... past this (12.5 h at 30 s)
        int trip_curve_interval_s = 10; // a trip profile point every 10 s (thinned the same way: past 4 h it is every 20 s)
        std::string boot_id;            // identifies this boot (record ids, and which checkpoint belongs to whom)
        std::vector<PlaceDef> places;   // home and work locations, for a charge's place (none = unknown)
    };
    explicit TripLog(Cfg c);

    // Call once per second with ONE snapshot. v may be null. wall_s is the wall clock, 0 if it cannot be trusted.
    void tick(const obd::Snapshot& s, const vehicle::Snapshot* v, int64_t wall_s);

    std::vector<Record> drain();                // finished records since the last call (oldest first)
    bool tripOpen() const { return trip_.active; }
    bool chargeOpen() const { return charge_.active; }
    bool condOpen() const { return cond_.active; }   // a plugged-in conditioning session is open
    Record currentTrip() const;                 // live statistics (a copy without the track); only meaningful while tripOpen()
    Record currentCharge() const;
    static double pinTemp(const obd::Snapshot& s, double is_dc);   // the inlet pin temperature, C (-999 = not read): is_dc 1 the DC pins, 0 the AC coupler

    std::string checkpoint() const;             // text form of whatever is open ("" if nothing)
    // A trip checkpointed while the truck stood still (stopped=1) ended when the truck was switched off and cut the Pi's power: it is finished as
    // "power-off", the normal end of a drive in the truck, without F_POWER_LOSS.
    // Any other open record from before a power loss is finished as POWER_LOSS and queued for drain(); true if there was one. A record from THIS boot whose checkpoint is at
    // most resume_ms old (now_ms: the same steady clock as the snapshots) was cut short by a service restart, not a power loss: it is opened again and carries on,
    // the seconds in between simply not counted (coverage shows them). *resumed (if given) = how many records were reopened.
    bool restore(const std::string& text, int64_t now_ms = 0, int64_t resume_ms = 0, int* resumed = nullptr);
    void flush(int64_t wall_s);                 // clean shutdown: finish an open trip; an open charge stays open (in the checkpoint) for the next start
    bool endTrip(int64_t wall_s);               // the driver's "End drive": finish the open trip now ("ended"); false if none was open
    bool endCharge(int64_t wall_s);             // the "close" command (aa-bridge-close): finish the open charge now ("closed", or "complete" at its target), held or not; false if none was open
    bool tripStanding() const { return (trip_.active && trip_.standing) || idle_.active; }   // a trip is open and the truck is stopped, or parked with the truck on: checkpoint more often (the relay cuts the Pi's power at switch-off)
    bool idleOpen() const { return idle_.active; }   // parked with the truck on (a warm-up that may still become a drive's)
    bool chargeHeld() const { return charge_.active && charge_.held; }      // a charge waits for the truck's next answer (it went quiet, or the Pi rebooted or lost power)
    // A charge near its end: within 1.5 % of its target, or it stopped charging, or the truck says it is done. The DC/DC stops with the charge and the relay then
    // cuts the Pi within seconds, so the checkpoint is written every 5 s from here on, and at once when chargeEnded() first turns true.
    bool chargeNearEnd() const;
    bool chargeEnded() const { return charge_.active && !charge_.held && (done_since_ || target_since_); }   // the truck says done, or it reached its target and stopped: the checkpoint marks it "ended"

private:
    struct Open {
        bool active = false; Record r;
        int64_t last_pack_at = 0, last_tick_ms = 0, covered_ms = 0, last_point_ms = 0, chg_ms = 0, pre_ms = 0;
        double last_kw = 0, dist_m = 0, net_kwh_in = 0, evse_v_sum = 0; int64_t evse_v_n = 0;
        double t_ext_sum = 0, t_ext_ms = 0, alt_ref = NAN, evse_a_sum = 0, evse_a_ms = 0; int64_t taper_ms = 0; bool standing = false;
        // held: the truck went quiet on this charge. mark = when the silence began (this boot's clock; 0 = before a power loss: any reading of this boot is newer)
        bool held = false, held_other_boot = false; int64_t held_mark_ms = 0, wake_since_ms = 0; int wake_move_ticks = 0;
        // while silent: the adapter's port voltage (obd::Snapshot::port_v) says whether it still charges. pv_hi = the last reading >= 13.5 V,
        // pv_lo = the first reading below it after that (0 = none)
        double last_wall_kw = 0; int64_t pv_seen_at = 0, pv_hi_ms = 0, pv_lo_ms = 0;
        // the charge curve: energy into the pack and the time it covers since the last point (only intervals with pack power data count)
        int64_t curve_at_ms = 0, curve_cov_ms = 0; double curve_kwh = 0; int curve_every_s = 0;
        double curve_dist_m = 0, curve_htr_kwh = 0; int64_t curve_htr_ms = 0;   // ... and over the same interval: distance (trips), the coolant heater's energy and the time it was read
        double curve_ac_kwh = 0; int64_t curve_ac_ms = 0;                         // ... the A/C compressor's energy and the time it was read
        int64_t curve_heat_ms = 0, curve_cool_ms = 0, curve_thm_ms = 0;           // ... the time in HEAT, in a cooling mode, and the time the thermal mode was read
        int64_t last_chg_ms = 0;                                                  // a charge: the last tick it was charging (this boot; 0 = not known)
        int64_t chg_cov_ms = 0;                                                   // a charge: covered_ms at that tick (its coverage counts up to there, not the plugged-in time after)
        int64_t draw_ms = 0;                                                      // conditioning: the last tick power came from the station
    };
    Cfg cfg_;
    Open trip_, charge_, cond_, idle_;
    int64_t idle_off_since_ = 0, idle_plug_since_ = 0, idle_asleep_since_ = 0;
    double idle_held_kwh_ = -1;                                              // a held parked record: the truck's kWh-remaining reading when it went silent   // parked with the truck on: switched off, plugged in, asleep
    static bool truckOn(const obd::Snapshot& s);                 // the 12 V says the DC/DC runs (above 13.5 V): the truck is on (or charging)
    void startIdle(const obd::Snapshot& s, int64_t wall_s);
    bool idleFill(const obd::Snapshot& s);
    void idleTick(const obd::Snapshot& s, const vehicle::Snapshot* v, int64_t wall_s, int64_t dt, bool awake, bool plugged);
    std::vector<Record> done_;
    int64_t last_now_ = 0, wall_valid_start_ = 0;
    // start candidates (debounce)
    int move_ticks_ = 0; int64_t chg_cand_since_ = 0; bool chg_cand_ = false;
    double cand_soc_ = -1, cand_kwh_ = -1, cand_tpack_ = -999, cand_odo_ = -1, cand_text_ = -999; int64_t cand_wall_ = 0;
    int64_t plug_since_ = 0, unplug_since_ = 0, done_since_ = 0, fault_since_ = 0, asleep_since_ = 0, stop_since_ = 0, target_since_ = 0;
    // Where the truck was last seen (Sync sends no position while the truck is off, e.g. charging after it was parked), with the odometer then: a charge with
    // no position of its own takes this one while the odometer has not moved. Kept in the checkpoint (only on the Pi): the Pi loses power with the truck.
    double park_lat_ = -999, park_lon_ = -999, park_odo_ = -1; int64_t park_ms_ = 0; bool park_other_boot_ = false;
    bool chargePos(const obd::Snapshot& s, const vehicle::Snapshot* v, double& lat, double& lon) const;
    int64_t cond_cand_since_ = 0, cond_unplug_since_ = 0, cond_asleep_since_ = 0;   // conditioning: start candidate, unplugged, asleep
    // a held charge and the truck answers: 0 = keep waiting, 1 = it charges again (carry on with this tick), 2 = finished
    void trackPortV(Open& o, const obd::Snapshot& s);
    void curveTick(Open& o, const obd::Snapshot& s, const vehicle::Snapshot* v = nullptr);   // a charge curve or trip profile point once per interval
    int wakeHeld(Open& o, const obd::Snapshot& s, int64_t wall_s, bool awake, bool plugged, bool charging, bool moving, bool state_ok);

    Record live(const Open& o, bool with_track) const;          // the record as it stands now, derived fields filled in
    Open reopen(const Record& r, int64_t now_ms) const;          // live() backwards: the running sums from a checkpointed record
    void startTrip(const obd::Snapshot& s, int64_t wall_s);
    void startCharge(const obd::Snapshot& s, int64_t wall_s);
    void startCond(const obd::Snapshot& s, int64_t wall_s);
    void condTick(const obd::Snapshot& s, const vehicle::Snapshot* v, int64_t wall_s, int64_t dt, bool awake, bool plugged, bool charging);
    static double wallKw(const obd::Snapshot& s);                // AC power from the station now (kW, onboard chargers), 0 when not read
    void feed(Open& o, const obd::Snapshot& s, bool charge, int64_t dt);
    void chargeDetail(Open& o, const obd::Snapshot& s, const vehicle::Snapshot* v, bool charging, int64_t dt);
    void finish(Open& o, const obd::Snapshot* s, int64_t wall_s, const char* reason, int64_t end_mono_ms);
    // Unique across service restarts within one boot: the start time (monotonic ms since boot) cannot repeat. A per-run counter did repeat: after a restart the next trip was
    // "<boot>-1" again, the unique id in trips.db refused it and the whole trip was silently lost.
    std::string newId(char kind, int64_t start_mono_ms) { return cfg_.boot_id.substr(0, 8) + "-" + kind + std::to_string(start_mono_ms); }
};

// Consecutive records of one kind that are close in time are one record ("from start", like a car's trip counter): canMerge says whether `b` (the newer) continues `a`
// when its start is at most gap_s after the end of `a` on the wall clock (both must be known), and for charges only if the odometer did not move in between and they are not one AC and one DC; mergeRecords sums the energies and distances, keeps a's start and b's end,
// shifts b's GPS track onto a's timeline, and recomputes the flags that depend on the totals.
bool canMerge(const Record& a, const Record& b, int gap_s);
Record mergeRecords(const Record& a, const Record& b);

std::string serializeRecord(const Record& r);                // key=value lines (the checkpoint format)
bool parseRecord(const std::string& text, Record& r);

}  // namespace trip
