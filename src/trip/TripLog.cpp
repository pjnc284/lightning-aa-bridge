#include "TripLog.h"
#include "../vehicle/Merge.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>

namespace trip {

double Record::mi_per_kwh() const {
    const double net = net_kwh();
    return net > 0.05 && dist_km > 0 ? dist_km * 0.621371 / net : 0.0;
}

TripLog::TripLog(Cfg c) : cfg_(std::move(c)) {
    if (cfg_.boot_id.size() < 8) cfg_.boot_id += std::string(8 - cfg_.boot_id.size(), '0');
}

// ---- helpers -----------------------------------------------------------------------------------------------------------------------------------------
static double valOr(const obd::Field& f, int64_t now, int max_age, double dflt) { return f.fresh(now, max_age) ? f.v : dflt; }

Record TripLog::live(const Open& o, bool with_track) const {
    Record r = o.r;
    if (r.kind == Record::TRIP) {
        r.dist_km = o.dist_m / 1000.0; r.precond_s = o.pre_ms / 1000.0;
    } else {
        r.kwh_pack = o.net_kwh_in;
        r.charge_s = o.chg_ms / 1000.0; r.precond_s = o.pre_ms / 1000.0;
        r.avg_kw = r.charge_s > 0 ? r.kwh_pack / (r.charge_s / 3600.0) : 0;
        r.evse_v_avg = o.evse_v_n ? o.evse_v_sum / (double)o.evse_v_n : 0;
        r.kwh_by_soc = (r.kwh_rem_start >= 0 && r.kwh_rem_end >= 0) ? r.kwh_rem_end - r.kwh_rem_start : 0;
        r.evse_a_avg = o.evse_a_ms > 0 ? o.evse_a_sum / o.evse_a_ms : 0;
    }
    if (o.t_ext_ms > 0) r.t_ext_avg_c = o.t_ext_sum / o.t_ext_ms;
    const int64_t elapsed = std::max<int64_t>(1, r.end_mono_ms - r.start_mono_ms);
    r.coverage = std::min(1.0, (double)o.covered_ms / (double)elapsed);
    // a charge: of the time from the start until it last charged. The plugged-in time after it finished (the modules asleep, nothing read) is not missing data;
    // a gap while it charged (a restart, the locked-truck silence filled in at the next answer) still counts against it
    if (r.kind == Record::CHARGE && r.session < 0.5 && o.last_chg_ms > r.start_mono_ms && o.last_chg_ms <= r.end_mono_ms)
        r.coverage = std::min(1.0, (double)o.chg_cov_ms / (double)(o.last_chg_ms - r.start_mono_ms));
    if (!with_track) r.track.clear();
    return r;
}

Record TripLog::currentTrip() const { return live(trip_, false); }
Record TripLog::currentCharge() const { return live(charge_, false); }

std::vector<Record> TripLog::drain() { std::vector<Record> v; v.swap(done_); return v; }

// ---- start / feed / finish -----------------------------------------------------------------------------------------------------------------------------
void TripLog::startTrip(const obd::Snapshot& s, int64_t wall_s) {
    const int64_t now = s.now_ms; Open o; o.active = true; Record& r = o.r;
    r.kind = Record::TRIP; r.boot_id = cfg_.boot_id;
    r.start_mono_ms = r.end_mono_ms = now - 3000;                        // movement had to hold for 3 s
    r.id = newId('t', r.start_mono_ms);
    r.start_wall_s = wall_s > 0 ? wall_s - 3 : 0; r.end_wall_s = wall_s;
    r.soc_start = r.soc_end = valOr(s.soc, now, 10000, -1);
    r.kwh_rem_start = r.kwh_rem_end = valOr(s.energy_kwh, now, 60000, -1);
    r.odo_start_km = r.odo_end_km = valOr(s.odo_km, now, 60000, -1);
    r.t_ext_start_c = r.t_ext_end_c = valOr(s.t_ext, now, 300000, -999);
    r.t_pack_start_c = r.t_pack_end_c = r.t_pack_max_c = r.t_pack_min_c = valOr(s.t_pack, now, 60000, -999);
    r.t_max_start_c = r.t_max_end_c = valOr(s.t_max, now, 60000, -999);
    o.last_tick_ms = now; o.last_point_ms = now - 1000LL * cfg_.track_interval_s;
    o.curve_at_ms = now; o.curve_every_s = cfg_.trip_curve_interval_s;
    o.dist_m = 3.0 * (s.speed_mps.fresh(now, 5000) ? s.speed_mps.v : 0.0);
    if (idle_.active) {                                                  // the truck was on and parked before it moved: that is this drive's warm-up, not a record of its own
        if (idle_.held) { if (!idle_.wake_since_ms) idle_.wake_since_ms = s.now_ms - 60000; idleFill(s); idle_.held = false; }
        const Record w = live(idle_, false);
        r.kwh_warmup = std::max(0.0, w.net_kwh()); r.warmup_s = std::max<int64_t>(0, r.start_mono_ms - w.start_mono_ms) / 1000.0;
        r.warmup_heater_kwh = w.kwh_heater; r.warmup_cool_kwh = w.kwh_cool;   // -1 when never read
        idle_.active = false; idle_off_since_ = idle_plug_since_ = idle_asleep_since_ = 0;
    }
    trip_ = o; asleep_since_ = plug_since_ = 0;
}

bool TripLog::truckOn(const obd::Snapshot& s) { return s.vehicle_awake && s.lv_v.fresh(s.now_ms, 15000) && s.lv_v.v >= 13.5; }

// Parked with the truck on (no trip, charge or conditioning open): a remote start, or a warm-up before leaving
void TripLog::startIdle(const obd::Snapshot& s, int64_t wall_s) {
    const int64_t now = s.now_ms; Open o; o.active = true; o.standing = true; Record& r = o.r;
    r.kind = Record::TRIP; r.session = 1; r.boot_id = cfg_.boot_id;
    r.start_mono_ms = r.end_mono_ms = now;
    r.id = newId('w', now);
    r.start_wall_s = r.end_wall_s = wall_s;
    r.soc_start = r.soc_end = valOr(s.soc, now, 10000, -1);
    r.kwh_rem_start = r.kwh_rem_end = valOr(s.energy_kwh, now, 60000, -1);
    r.odo_start_km = r.odo_end_km = valOr(s.odo_km, now, 60000, -1);
    r.t_ext_start_c = r.t_ext_end_c = valOr(s.t_ext, now, 300000, -999);
    r.t_pack_start_c = r.t_pack_end_c = r.t_pack_max_c = r.t_pack_min_c = valOr(s.t_pack, now, 60000, -999);
    r.t_max_start_c = r.t_max_end_c = valOr(s.t_max, now, 60000, -999);
    o.last_tick_ms = now; o.curve_at_ms = now; o.curve_every_s = cfg_.trip_curve_interval_s;
    idle_ = o; idle_off_since_ = idle_plug_since_ = idle_asleep_since_ = 0;
}

void TripLog::idleTick(const obd::Snapshot& s, const vehicle::Snapshot* v, int64_t wall_s, int64_t dt, bool awake, bool plugged) {
    const int64_t now = s.now_ms;
    if (!idle_.active) {
        if (wall_s > 0 && !plugged && truckOn(s)) startIdle(s, wall_s);   // (movement starts a trip, which takes this as its warm-up)
        return;
    }
    Open& o = idle_; o.standing = true;
    feed(o, s, false, dt);
    if (dt > 0 && dt <= cfg_.max_gap_ms && s.preconditioning()) o.pre_ms += dt;
    curveTick(o, s, v);
    o.r.end_mono_ms = now; if (wall_s > 0) o.r.end_wall_s = wall_s;
    // Silent but still on: a remote start, locked, stops answering after a few minutes while the adapter still reads the DC/DC's ~14.5 V at the port.
    // Held open: the stretch's energy comes from the truck's own kWh-remaining reading when it next answers (F_FILLED); switched off meanwhile
    // (the port under 13.5 V), it ends then, once that reading is in.
    const bool pv = s.port_v.fresh(now, 150000), pv_on = pv && s.port_v.v >= 13.5;
    idle_asleep_since_ = awake ? 0 : (idle_asleep_since_ ? idle_asleep_since_ : now);
    if (!awake) {
        if (!o.held && pv_on) { o.held = true; o.held_mark_ms = idle_asleep_since_; o.pv_lo_ms = 0; o.wake_since_ms = 0; idle_held_kwh_ = o.r.kwh_rem_end; }
        if (o.held) {
            if (pv && !pv_on && !o.pv_lo_ms) o.pv_lo_ms = now;
            if (pv_on) o.pv_lo_ms = 0;                                       // (a dip that came back)
            o.wake_since_ms = 0;
            if (now - o.held_mark_ms >= 12LL * 3600 * 1000) finish(o, nullptr, wall_s, o.pv_lo_ms ? "off" : "asleep", o.pv_lo_ms ? o.pv_lo_ms : o.held_mark_ms);   // never heard again: no fill
            else if (!o.pv_lo_ms) o.r.end_mono_ms = now;
            return;
        }
    } else if (o.held) {
        if (!o.wake_since_ms) o.wake_since_ms = now;
        if (!idleFill(s) && now - o.wake_since_ms < 60000) return;         // waiting for its energy reading
        o.held = false;
        if (o.pv_lo_ms) { const int64_t at = o.pv_lo_ms; o.pv_lo_ms = 0; finish(o, &s, wall_s, "off", at); return; }
        idle_off_since_ = 0;
    }
    const bool off = awake && s.lv_v.fresh(now, 15000) && s.lv_v.v < 13.5;   // switched off: the DC/DC stopped (the 12 V falls to ~12 V at once)
    idle_off_since_ = off ? (idle_off_since_ ? idle_off_since_ : now) : 0;
    idle_plug_since_ = plugged ? (idle_plug_since_ ? idle_plug_since_ : now) : 0;
    if (idle_plug_since_ && now - idle_plug_since_ >= 5000) finish(o, &s, wall_s, "plugged", idle_plug_since_);
    else if (idle_off_since_ && now - idle_off_since_ >= 30000) finish(o, &s, wall_s, "off", idle_off_since_);
    else if (idle_asleep_since_ && now - idle_asleep_since_ >= 60000) finish(o, nullptr, wall_s, "asleep", idle_asleep_since_);
}

// A held parked record, the truck answering again: the silent stretch's energy is the drop in the truck's kWh-remaining reading (a reading taken
// since it woke). False while there is none yet.
bool TripLog::idleFill(const obd::Snapshot& s) {
    Open& o = idle_;
    if (!o.held || !s.energy_kwh.fresh(s.now_ms, 60000) || s.energy_kwh.at_ms < o.wake_since_ms) return false;
    if (idle_held_kwh_ >= 0) { const double d = idle_held_kwh_ - s.energy_kwh.v; if (d > 0) { o.r.kwh_out += d; o.r.kwh_stopped += d; } o.r.flags |= F_FILLED; }
    o.r.kwh_rem_end = s.energy_kwh.v; idle_held_kwh_ = -1;
    return true;
}

void TripLog::startCharge(const obd::Snapshot& s, int64_t wall_s) {
    const int64_t now = s.now_ms; Open o; o.active = true; Record& r = o.r;
    r.kind = Record::CHARGE; r.boot_id = cfg_.boot_id;
    r.start_mono_ms = chg_cand_since_; r.end_mono_ms = now;
    r.id = newId('c', r.start_mono_ms);
    r.start_wall_s = cand_wall_; r.end_wall_s = wall_s;
    r.soc_start = cand_soc_; r.soc_end = valOr(s.soc, now, 10000, cand_soc_);
    r.kwh_rem_start = cand_kwh_; r.kwh_rem_end = valOr(s.energy_kwh, now, 60000, cand_kwh_);
    r.t_pack_start_c = cand_tpack_; r.t_pack_end_c = valOr(s.t_pack, now, 60000, cand_tpack_); r.t_pack_max_c = std::max(cand_tpack_, r.t_pack_end_c);
    r.t_pack_min_c = cand_tpack_ > -900 ? (r.t_pack_end_c > -900 ? std::min(cand_tpack_, r.t_pack_end_c) : cand_tpack_) : r.t_pack_end_c;
    r.t_ext_start_c = r.t_ext_end_c = valOr(s.t_ext, now, 300000, -999);
    r.t_max_start_c = r.t_max_end_c = valOr(s.t_max, now, 60000, -999);
    r.odo_start_km = r.odo_end_km = valOr(s.odo_km, now, 60000, -1);
    o.curve_at_ms = now; o.curve_every_s = cfg_.curve_interval_s;
    o.last_tick_ms = now; o.chg_ms = now - chg_cand_since_;             // the 10 s that held count as charging
    o.last_chg_ms = now;
    charge_ = o; unplug_since_ = done_since_ = fault_since_ = asleep_since_ = target_since_ = 0;
}

// AC power from the station: the onboard chargers' input volts x amps (both chargers on a two-charger truck); 0 when not read or nothing flows
double TripLog::wallKw(const obd::Snapshot& s) {
    const int64_t now = s.now_ms; const double a = s.evse_a_total(now);
    return s.evse_v.fresh(now, 30000) && s.evse_v.v > 80 && a > 1 ? s.evse_v.v * a / 1000.0 : 0.0;
}

void TripLog::startCond(const obd::Snapshot& s, int64_t wall_s) {
    const int64_t now = s.now_ms; Open o; o.active = true; Record& r = o.r;
    r.kind = Record::CHARGE; r.session = 1; r.boot_id = cfg_.boot_id;
    r.start_mono_ms = cond_cand_since_; r.end_mono_ms = now;
    r.id = newId('p', r.start_mono_ms);
    r.start_wall_s = wall_s > 0 ? wall_s - (now - cond_cand_since_) / 1000 : 0; r.end_wall_s = wall_s;
    r.soc_start = r.soc_end = valOr(s.soc, now, 10000, -1);
    r.kwh_rem_start = r.kwh_rem_end = valOr(s.energy_kwh, now, 60000, -1);
    r.t_pack_start_c = r.t_pack_end_c = r.t_pack_max_c = r.t_pack_min_c = valOr(s.t_pack, now, 60000, -999);
    r.t_ext_start_c = r.t_ext_end_c = valOr(s.t_ext, now, 300000, -999);
    r.t_max_start_c = r.t_max_end_c = valOr(s.t_max, now, 60000, -999);
    r.odo_start_km = r.odo_end_km = valOr(s.odo_km, now, 60000, -1);
    o.curve_at_ms = now; o.curve_every_s = cfg_.curve_interval_s; o.last_tick_ms = now; o.draw_ms = now;
    cond_ = o; cond_unplug_since_ = cond_asleep_since_ = 0;
}

// An open conditioning session, once a second
void TripLog::condTick(const obd::Snapshot& s, const vehicle::Snapshot* v, int64_t wall_s, int64_t dt, bool awake, bool plugged, bool charging) {
    Open& o = cond_; const int64_t now = s.now_ms; const bool step = dt > 0 && dt <= cfg_.max_gap_ms;
    const bool state_ok = s.chg_state.fresh(now, 30000);
    feed(o, s, true, dt);
    curveTick(o, s, v);
    const double wkw = wallKw(s);
    if (step && wkw > 0) { if (o.r.kwh_wall < 0) o.r.kwh_wall = 0; o.r.kwh_wall += wkw * (double)dt / 3600000.0; o.r.peak_kw = std::max(o.r.peak_kw, wkw); }
    if (step && s.preconditioning()) o.pre_ms += dt;
    if (wkw > 0.3 || (state_ok && (int)s.chg_state.v == obd::CHG_PRE_COND)) o.draw_ms = now;
    if (s.evse_v.fresh(now, 30000)) { o.evse_v_sum += s.evse_v.v; ++o.evse_v_n; }
    o.r.end_mono_ms = now; if (wall_s > 0) o.r.end_wall_s = wall_s;
    cond_unplug_since_ = (!plugged && state_ok) ? (cond_unplug_since_ ? cond_unplug_since_ : now) : 0;
    cond_asleep_since_ = awake ? 0 : (cond_asleep_since_ ? cond_asleep_since_ : now);
    if (charging && plugged) finish(o, &s, wall_s, "charging", now);                                   // charging again: a charge record takes over
    else if (cond_unplug_since_ && now - cond_unplug_since_ >= 10000) finish(o, &s, wall_s, "unplugged", cond_unplug_since_);
    else if (cond_asleep_since_ && now - cond_asleep_since_ >= 120000) finish(o, nullptr, wall_s, "asleep", cond_asleep_since_);
    else if (now - o.draw_ms >= 300000) finish(o, &s, wall_s, "done", o.draw_ms);                    // nothing drawn for 5 min: it ended at the last draw
}

void TripLog::feed(Open& o, const obd::Snapshot& s, bool charge, int64_t dt) {
    const int64_t now = s.now_ms; Record& r = o.r;
    // slow values: keep the latest as the "end" values
    if (s.soc.fresh(now, 10000)) r.soc_end = s.soc.v;
    if (s.energy_kwh.fresh(now, 60000)) r.kwh_rem_end = s.energy_kwh.v;
    if (s.t_ext.fresh(now, 300000)) r.t_ext_end_c = s.t_ext.v;
    if (s.t_pack.fresh(now, 60000)) { r.t_pack_end_c = s.t_pack.v; r.t_pack_max_c = std::max(r.t_pack_max_c, s.t_pack.v); r.t_pack_min_c = r.t_pack_min_c > -900 ? std::min(r.t_pack_min_c, s.t_pack.v) : s.t_pack.v; }
    const bool step = dt > 0 && dt <= cfg_.max_gap_ms;
    if (step && s.t_ext.fresh(now, 300000)) { o.t_ext_sum += s.t_ext.v * (double)dt; o.t_ext_ms += (double)dt; }
    // the warmest module: the first reading is the start (the truck may answer a little after the trip began), the latest the end
    if (s.t_max.fresh(now, 60000)) { r.t_max_end_c = s.t_max.v; if (r.t_max_start_c <= -900) r.t_max_start_c = s.t_max.v; }
    // the coolant heater's energy: its power held over the step, only while it is read (every 5 s)
    if (step && s.heater_kw.fresh(now, 15000)) {
        const double e = std::max(0.0, s.heater_kw.v) * (double)dt / 3600000.0;
        r.kwh_heater = std::max(0.0, r.kwh_heater) + e; o.curve_htr_kwh += e; o.curve_htr_ms += dt;
    }
    // the A/C compressor's energy, the same way (an estimate: see obd::Snapshot::ac_kw)
    if (step) { const double kw = s.ac_kw(now);
        if (kw >= 0) { const double e = kw * (double)dt / 3600000.0; r.kwh_cool = std::max(0.0, r.kwh_cool) + e; o.curve_ac_kwh += e; o.curve_ac_ms += dt; } }
    // the battery's thermal mode: time heating (HEAT) and cooling (the coolant modes), for the record and the curve point
    if (step && s.thermal_mode.fresh(now, 20000)) {
        const int tm = (int)s.thermal_mode.v; const bool heat = tm == obd::THM_HEAT, cool = tm >= obd::THM_COOLANT_FLOW && tm <= obd::THM_COOLANT_MAX;
        r.heat_s = std::max(0.0, r.heat_s) + (heat ? dt / 1000.0 : 0.0); r.cool_s = std::max(0.0, r.cool_s) + (cool ? dt / 1000.0 : 0.0);
        o.curve_thm_ms += dt; if (heat) o.curve_heat_ms += dt; if (cool) o.curve_cool_ms += dt;
    }
    // the pack's health: the worst seen, the spread at the end
    if (s.mod_v_min.fresh(now, 40000) && s.mod_v_min.v > 1) {
        r.cell_v_min = r.cell_v_min > 0 ? std::min(r.cell_v_min, s.mod_v_min.v) : s.mod_v_min.v;
        if (s.mod_v_avg.fresh(now, 40000) && s.mod_v_avg.v > 1) r.cell_delta_max_mv = std::max(r.cell_delta_max_mv, (s.mod_v_avg.v - s.mod_v_min.v) * 1000.0);
    }
    if (s.soc_spread.fresh(now, 240000)) r.soc_spread_end = s.soc_spread.v;
    if (s.cap_ah.fresh(now, 7200000) && s.cap_ah.v > 0) r.cap_ah = s.cap_ah.v;
    if (s.cap_spread_ah.fresh(now, 7200000)) r.cap_spread_ah = s.cap_spread_ah.v;
    if (s.throughput_ah.fresh(now, 7200000) && s.throughput_ah.v > 0) r.throughput_ah = s.throughput_ah.v;
    if (s.bal_state.fresh(now, 120000)) r.bal_s = std::max(0.0, r.bal_s) + (step && (int)s.bal_state.v == 1 ? dt / 1000.0 : 0.0);
    if (s.lv_v.fresh(now, 30000) && s.lv_v.v > 5) r.lv_v_min = r.lv_v_min > 0 ? std::min(r.lv_v_min, s.lv_v.v) : s.lv_v.v;
    if (s.odo_km.fresh(now, 60000)) r.odo_end_km = s.odo_km.v;
    if (charge && s.soc_target.fresh(now, 120000)) r.soc_target = s.soc_target.v;
    // pack power: only NEW samples; a gap longer than max_gap_ms is not integrated at all (coverage drops instead)
    if (s.pack_kw.ok && s.pack_kw.at_ms > o.last_pack_at) {
        const double p = s.pack_kw.v * cfg_.pack_sign;                  // + = discharge
        if (o.last_pack_at > 0) {
            const int64_t delta = s.pack_kw.at_ms - o.last_pack_at;
            if (delta <= cfg_.max_gap_ms) {
                const double pm = (o.last_kw + p) / 2.0, h = (double)delta / 3600000.0;
                if (!charge) { if (pm > 0) r.kwh_out += pm * h; else r.kwh_regen += -pm * h; if (o.standing) r.kwh_stopped += pm * h; o.curve_kwh += pm * h; o.curve_cov_ms += delta; }
                else { o.net_kwh_in += -pm * h; o.curve_kwh += -pm * h; o.curve_cov_ms += delta; }
                o.covered_ms += delta;
            }
        }
        o.last_kw = p; o.last_pack_at = s.pack_kw.at_ms;
        if (charge) r.peak_kw = std::max(r.peak_kw, -p);
        else { r.peak_kw = std::max(r.peak_kw, p); r.peak_regen_kw = std::max(r.peak_regen_kw, -p); }
    }
}

void TripLog::finish(Open& o, const obd::Snapshot*, int64_t wall_s, const char* reason, int64_t end_mono_ms) {
    if (!o.active) return;
    o.r.end_mono_ms = std::max(end_mono_ms, o.r.start_mono_ms);
    o.r.end_reason = reason;
    if (wall_s > 0) o.r.end_wall_s = wall_s - std::max<int64_t>(0, (last_now_ - o.r.end_mono_ms) / 1000);
    Record r = live(o, true);
    o.active = false;
    if (r.start_wall_s == 0 && r.end_wall_s > 0) { r.start_wall_s = r.end_wall_s - (int64_t)r.duration_s(); r.wall_est = true; }
    if (r.kind == Record::TRIP) {
        if (r.session > 0.5) {                                           // parked with the truck on and never driven: a record from 2 min on
            if (r.duration_s() < 120) return;
            r.dist_km = 0;
        } else {
            if (r.dist_km * 1000.0 < cfg_.min_trip_m) return;            // a move of the truck, not a trip
            if (r.odo_start_km >= 0 && r.odo_end_km >= 0 && r.dist_km > 5.0) {
                const double diff = r.odo_end_km - r.odo_start_km;
                if (diff > 0 && std::fabs(diff - r.dist_km) / std::max(diff, r.dist_km) > 0.15) r.flags |= F_DIST_MISMATCH;
            }
        }
        if (r.kwh_regen > r.kwh_out && r.kwh_regen > 0.1) r.flags |= F_SIGN_SUSPECT;              // "net energy gained while driving": the sign is probably backwards
        if (r.coverage < 0.1 && r.kwh_rem_start >= 0 && r.kwh_rem_end >= 0) {                       // no pack power (no OBD adapter): the net energy is the change of the truck's own energy reading
            const double net = r.kwh_rem_start - r.kwh_rem_end; r.kwh_out = std::max(0.0, net); r.kwh_regen = std::max(0.0, -net);
        }
    } else if (r.session > 0.5) {                                        // conditioning while plugged in: something must have been drawn
        if (r.duration_s() < 120 || (r.kwh_wall < 0.05 && r.kwh_heater < 0.05)) return;
        r.coverage = std::max(r.coverage, 0.0);
    } else {
        if (r.charge_s < 60) return;
        if (r.kwh_by_soc > 1.0 && r.kwh_pack < 0.2 * r.kwh_by_soc) r.flags |= F_SIGN_SUSPECT;     // the counter says energy went in, the integral says it did not
        if (r.soc_end >= 0 && r.soc_target > 0 && r.soc_end >= r.soc_target - 1.0 && (!strcmp(reason, "unplugged") || !strcmp(reason, "closed"))) r.end_reason = "complete";
    }
    if (r.coverage < 0.5) r.flags |= F_LOW_COVERAGE;
    done_.push_back(std::move(r));
}

// The charge's own detail, once per tick while a session is open.
// A charge's position: Sync's, while it sends one; else where the truck was last seen, if the odometer still reads the same (the truck has not moved), or,
// with no odometer reading, if that was in this boot and at most 10 minutes ago.
bool TripLog::chargePos(const obd::Snapshot& s, const vehicle::Snapshot* v, double& lat, double& lon) const {
    const int64_t now = s.now_ms;
    if (v && v->lat.fresh(now, 60000) && v->lon.fresh(now, 60000)) { lat = v->lat.v; lon = v->lon.v; return true; }
    if (park_lat_ < -900) return false;
    const bool odo = s.odo_km.fresh(now, 60000);
    if (odo ? !(park_odo_ >= 0 && std::fabs(s.odo_km.v - park_odo_) < 0.5) : (park_other_boot_ || now - park_ms_ > 600000)) return false;
    lat = park_lat_; lon = park_lon_; return true;
}

// The charge inlet's pin temperature: the warmer DC pin on a DC charge, the AC coupler on AC; not known yet whether DC or AC: the DC pins if read, else the AC.
double TripLog::pinTemp(const obd::Snapshot& s, double is_dc) {
    const int64_t now = s.now_ms; double dc = -999;
    if (s.coupler_dc1_c.fresh(now, 30000)) dc = s.coupler_dc1_c.v;
    if (s.coupler_dc3_c.fresh(now, 30000)) dc = std::max(dc, s.coupler_dc3_c.v);
    const double ac = s.coupler_ac_c.fresh(now, 30000) ? s.coupler_ac_c.v : -999;
    return is_dc == 1 ? dc : is_dc == 0 ? ac : dc > -900 ? dc : ac;
}

void TripLog::chargeDetail(Open& o, const obd::Snapshot& s, const vehicle::Snapshot* v, bool charging, int64_t dt) {
    const int64_t now = s.now_ms; Record& r = o.r; const bool step = dt > 0 && dt <= cfg_.max_gap_ms;
    if (charging) { const double pc = pinTemp(s, r.is_dc); if (pc > -900) r.pin_max_c = std::max(r.pin_max_c, pc); }
    // AC or DC: AC input on the onboard chargers says AC, and AC wins: 489E was not 0 during a two-charger AC charge on 2026-12-22,
    // so it is no DC-only signal. A non-zero 489E counts as DC only while no AC input shows and nothing was decided yet; AC seen later still wins.
    const double amps = s.evse_a_total(now);
    const bool ac_in = charging && s.evse_v.fresh(now, 30000) && s.evse_v.v > 80 && amps > 1;   // only while energy goes in: not the seconds around plugging in or out
    if (ac_in) r.is_dc = 0;
    else if (charging && r.is_dc < 0 && s.dc_status.fresh(now, 30000) && s.dc_status.v != 0 && !(s.evse_v.fresh(now, 30000) && s.evse_v.v > 80)) r.is_dc = 1;
    if (ac_in) o.last_wall_kw = s.evse_v.v * amps / 1000.0;
    else if (!charging && s.vehicle_awake) o.last_wall_kw = 0;          // (not while silent: the rate at the silence is what fills the gap)
    if (ac_in) {
        const int n = (s.evse_a.fresh(now, 30000) && s.evse_a.v > 1 ? 1 : 0) + (s.evse_a2.fresh(now, 30000) && s.evse_a2.v > 1 ? 1 : 0);
        r.chargers = std::max(r.chargers, (double)n);
        if (step) {
            if (r.kwh_wall < 0) r.kwh_wall = 0;
            r.kwh_wall += s.evse_v.v * amps * ((double)dt / 3600000.0) / 1000.0;
            o.evse_a_sum += amps * (double)dt; o.evse_a_ms += (double)dt;
        }
    }
    // What the station must have sent on DC: the pack's current plus the loads on the HV bus. The record keeps the pieces the bridge can read: the amps the pack
    // asked for (a ceiling: a station gives that or less) and the DC/DC's output (the heater is kwh_heater, the A/C compressor kwh_cool).
    if (step && charging) {
        if (s.chg_a_req.fresh(now, 15000) && s.pack_v.fresh(now, 15000) && s.pack_v.v > 100) {
            if (r.kwh_req < 0) r.kwh_req = 0;
            r.kwh_req += std::max(0.0, s.chg_a_req.v) * s.pack_v.v * ((double)dt / 3600000.0) / 1000.0;
        }
        if (s.dcdc_out_a.fresh(now, 15000) && s.lv_v.fresh(now, 15000)) {
            if (r.kwh_dcdc < 0) r.kwh_dcdc = 0;
            r.kwh_dcdc += std::max(0.0, s.dcdc_out_a.v) * s.lv_v.v * ((double)dt / 3600000.0) / 1000.0;
        }
    }
    if (s.pilot_duty.fresh(now, 30000)) {                              // SAE J1772: 10..85 % duty = duty x 0.6 A, 85..96 % = (duty - 64) x 2.5 A
        const double d = s.pilot_duty.v, a = d >= 10 && d <= 85 ? d * 0.6 : d > 85 && d <= 96 ? (d - 64) * 2.5 : 0;
        r.evse_offer_a = std::max(r.evse_offer_a, a);
    }
    if (r.target_reached_s < 0 && r.soc_target > 0 && s.soc.fresh(now, 10000) && s.soc.v >= r.soc_target - 0.5 && r.soc_start >= 0 && r.soc_start < r.soc_target - 0.5)
        r.target_reached_s = o.chg_ms / 1000.0;
    if (r.is_dc == 1 && r.taper_soc < 0 && charging && s.pack_kw.fresh(now, 5000) && s.soc.fresh(now, 10000)) {   // DC taper: below 80 % of the peak so far, for 30 s
        const double kw = -s.pack_kw.v * cfg_.pack_sign;
        if (r.peak_kw > 20 && kw < 0.8 * r.peak_kw) { o.taper_ms += step ? dt : 0; if (o.taper_ms >= 30000) r.taper_soc = s.soc.v; }
        else o.taper_ms = 0;
    }
    double plat = 0, plon = 0; const bool have_pos = (r.lat < -900 || r.place < 0) && chargePos(s, v, plat, plon);
    if (r.lat < -900 && have_pos) { r.lat = plat; r.lon = plon; }   // a charge's position: the first one read (or where it was parked)
    if (r.place < 0 && !cfg_.places.empty() && have_pos) {          // decided once, from the first position: only the answer is kept
        const double rad = M_PI / 180.0; double best = INFINITY; r.place = 0; r.place_n = -1;
        int count[3] = {0, 0, 0};
        for (const PlaceDef& p : cfg_.places) {
            const int kind = p.kind == 2 ? 2 : 1, n = ++count[kind];
            const double dlat = (plat - p.lat) * rad, dlon = (plon - p.lon) * rad;
            const double a = std::sin(dlat / 2) * std::sin(dlat / 2) + std::cos(p.lat * rad) * std::cos(plat * rad) * std::sin(dlon / 2) * std::sin(dlon / 2);
            const double m = 6371000.0 * 2 * std::atan2(std::sqrt(a), std::sqrt(1 - a));
            if (m <= p.radius_m && m < best) { best = m; r.place = kind; r.place_n = n; }   // circles that overlap: the nearer place
        }
    }
}

// A held charge, once a second. Waits for the truck's first readings of this wake (a reading newer than the silence), then carries on or finishes.
int TripLog::wakeHeld(Open& o, const obd::Snapshot& s, int64_t wall_s, bool awake, bool plugged, bool charging, bool moving, bool state_ok) {
    const int64_t now = s.now_ms; Record& r = o.r;
    const double soc_cut = r.soc_end;                                    // the battery % at the last reading before the silence (feed() below moves it on)
    if (!awake) { o.wake_since_ms = 0; o.wake_move_ticks = 0; return 0; }
    if (!o.wake_since_ms) o.wake_since_ms = now;
    o.wake_move_ticks = moving ? o.wake_move_ticks + 1 : 0;
    auto newer = [&](const obd::Field& f, int max_age) { return f.fresh(now, max_age) && f.at_ms > o.held_mark_ms; };
    if (s.odo_km.fresh(now, 60000) && r.odo_end_km >= 0 && s.odo_km.v - r.odo_end_km >= 1.0) {
        // driven since (the Pi off over a drive): these readings are not the charge's end. Finish it with what was known before the gap, as before.
        o.held = false; asleep_since_ = 0; unplug_since_ = done_since_ = fault_since_ = stop_since_ = target_since_ = 0;
        const char* why = o.held_other_boot ? "power-loss" : "asleep";
        if (o.held_other_boot) r.flags |= F_POWER_LOSS;
        finish(o, nullptr, 0, why, r.end_mono_ms);
        return 2;
    }
    const bool soc_new = newer(s.soc, 10000), kwh_new = newer(s.energy_kwh, 60000);
    const bool waited = now - o.wake_since_ms >= 60000;                 // a reading that never comes does not hold the log up for ever
    const bool clock_ok = !o.held_other_boot || wall_s > 0;              // across a power loss the end is placed by the wall clock (set from the truck within seconds)
    if (o.wake_move_ticks < 3 && !waited && (!soc_new || !kwh_new || !state_ok || !clock_ok)) return 0;
    // The quiet stretch. Best: the charging rate measured just before the silence, for as long as the port voltage says it went on charging (the adapter reads it
    // every minute while the truck is silent). Otherwise: the rise of the truck's energy reading (the last one before the silence is still kwh_rem_end), which on
    // 2026-12-23 even FELL during a 2.4 kW AC charge, so it is only the fallback.
    bool filled = false;
    const double rate = -o.last_kw;                                      // kW into the pack at the silence (last_kw: + = discharge)
    int64_t chg_end = 0;
    if (!o.held_other_boot && o.held_mark_ms > 0 && rate > 0.3) {
        const int64_t mark = o.held_mark_ms;
        if (o.pv_lo_ms > mark) chg_end = (std::max(o.pv_hi_ms, mark) + o.pv_lo_ms) / 2;            // it stopped between the last high reading and the first low one
        else if (o.pv_hi_ms > mark) chg_end = (plugged && charging) ? now : std::min(now, o.pv_hi_ms + 30000);   // still high at the last reading
    }
    if (chg_end > o.held_mark_ms) {
        const double h = (double)(chg_end - o.held_mark_ms) / 3600000.0;
        CurvePoint a; a.t_s = (int)((o.held_mark_ms - r.start_mono_ms) / 1000); a.kw = rate; a.kwh = o.net_kwh_in; a.est = 1;   // the curve: the quiet stretch at the rate before it, marked estimated
        o.net_kwh_in += rate * h; o.chg_ms += chg_end - o.held_mark_ms; o.last_chg_ms = chg_end;   // the quiet stretch charged: it counts in the coverage, with no data
        if (!r.curve.empty()) a.t_s = std::max(a.t_s, r.curve.back().t_s + 1);
        CurvePoint b = a; b.t_s = (int)((chg_end - r.start_mono_ms) / 1000); b.kwh = o.net_kwh_in;
        if (a.t_s >= 0 && b.t_s > a.t_s) { r.curve.push_back(a); r.curve.push_back(b); }
        if (o.last_wall_kw > 0 && r.kwh_wall >= 0) r.kwh_wall += o.last_wall_kw * h;
        filled = true; r.flags |= F_FILLED;
    } else if (kwh_new && r.kwh_rem_end >= 0) { o.net_kwh_in += std::max(0.0, s.energy_kwh.v - r.kwh_rem_end); filled = true; r.flags |= F_FILLED; }
    feed(o, s, true, 0);                                                 // the end values as read now (the pack power is not integrated across the gap)
    o.held = false; asleep_since_ = 0; unplug_since_ = done_since_ = fault_since_ = stop_since_ = target_since_ = 0;
    o.curve_at_ms = now; o.curve_kwh = 0; o.curve_cov_ms = 0;               // the next point covers only what comes after the wake
    if (plugged && charging && !o.held_other_boot) { r.end_mono_ms = now; if (wall_s > 0) r.end_wall_s = wall_s; return 1; }   // still charging: carry on
    const bool done = state_ok && (int)s.chg_state.v == obd::CHG_DONE, fault = state_ok && (int)s.chg_state.v == obd::CHG_FAULT;
    const char* why = !plugged ? "unplugged" : done ? "complete" : fault ? "fault" : charging ? "power-loss" : "stopped";
    if (!filled && !soc_new) why = o.held_other_boot ? "power-loss" : "asleep";   // nothing new was read: the old end, as before
    if (o.held_other_boot) {                                             // another boot's steady clock: the end is the wall time now, the duration follows from the wall times
        // ...unless it was about to reach its target when the power went and now has: the charge stopped there, and the DC/DC stopping with it cut the Pi (the
        // relay), so it ended at the last reading before the cut, not when the truck next answered (the next morning, 2026-12-31).
        const bool at_cut = !charging && r.soc_target > 0 && soc_cut >= r.soc_target - 1.5 && (done || (s.soc.fresh(now, 10000) && s.soc.v >= r.soc_target - 0.5));
        if (at_cut) why = "complete";
        else if (wall_s > 0 && r.start_wall_s > 0 && wall_s >= r.start_wall_s) { r.end_wall_s = wall_s; r.end_mono_ms = r.start_mono_ms + (wall_s - r.start_wall_s) * 1000; }
        if (!strcmp(why, "power-loss")) r.flags |= F_POWER_LOSS;
        finish(o, nullptr, 0, why, r.end_mono_ms);
    } else finish(o, &s, wall_s, why, (filled || soc_new) ? now : o.held_mark_ms);
    return 2;
}

void TripLog::curveTick(Open& o, const obd::Snapshot& s, const vehicle::Snapshot* v) {
    const int64_t now = s.now_ms; Record& r = o.r; const bool trip = r.kind == Record::TRIP;
    if (o.curve_every_s <= 0) o.curve_every_s = trip ? cfg_.trip_curve_interval_s : cfg_.curve_interval_s;
    if (!o.curve_at_ms) o.curve_at_ms = now;
    const int64_t span = now - o.curve_at_ms;
    if (span < 1000LL * o.curve_every_s) return;
    if (o.curve_cov_ms * 3 >= span) {                                    // a third of the interval had pack power: a point (else a gap: the drawing shows "no data")
        CurvePoint p; p.t_s = (int)((std::min(now, std::max(o.last_pack_at, o.curve_at_ms)) - r.start_mono_ms) / 1000);   // at the last reading it covers (the truck may have gone quiet within the interval)
        p.kw = o.curve_kwh / ((double)o.curve_cov_ms / 3600000.0);
        p.soc = valOr(s.soc, now, 10000, -1); p.kwh = trip ? r.kwh_out - r.kwh_regen : o.net_kwh_in;
        if (trip) {
            p.kph = o.curve_dist_m / ((double)span / 1000.0) * 3.6;
            if (v && v->alt_m.fresh(now, 10000)) p.alt_m = v->alt_m.v;
        }
        p.t_ext_c = valOr(s.t_ext, now, 300000, -999);
        p.t_pack_c = valOr(s.t_pack, now, 60000, -999);
        if (!trip) { p.pin_c = pinTemp(s, r.is_dc); p.lim_kw = valOr(s.chg_power_limit_kw, now, 15000, -1); }
        p.lv_v = valOr(s.lv_v, now, 15000, -1); if (p.lv_v <= 5) p.lv_v = -1;   // the 12 V battery: charges, drives and parked with the truck on
        if (o.curve_htr_ms * 3 >= span) p.heater_kw = o.curve_htr_kwh / ((double)o.curve_htr_ms / 3600000.0);
        if (o.curve_ac_ms * 3 >= span) p.ac_kw = o.curve_ac_kwh / ((double)o.curve_ac_ms / 3600000.0);
        if (o.curve_thm_ms * 3 >= span) { p.heat_f = (double)o.curve_heat_ms / (double)o.curve_thm_ms; p.cool_f = (double)o.curve_cool_ms / (double)o.curve_thm_ms; }
        r.curve.push_back(p);
        if (r.curve.size() > cfg_.max_curve_points) {                    // a very long record: every two points become one, and the interval doubles
            std::vector<CurvePoint> t; t.reserve(r.curve.size() / 2 + 1);
            for (size_t i = 0; i < r.curve.size(); i += 2) {
                if (i + 1 < r.curve.size() && r.curve[i].est == r.curve[i + 1].est) {
                    const CurvePoint& a = r.curve[i]; CurvePoint q = r.curve[i + 1];
                    auto avg = [](double x, double y, bool okx, bool oky) { return okx && oky ? (x + y) / 2 : okx ? x : y; };
                    q.kw = (a.kw + q.kw) / 2;
                    q.kph = avg(a.kph, q.kph, a.kph >= 0, q.kph >= 0); q.heater_kw = avg(a.heater_kw, q.heater_kw, a.heater_kw >= 0, q.heater_kw >= 0);
                    q.heat_f = avg(a.heat_f, q.heat_f, a.heat_f >= 0, q.heat_f >= 0); q.cool_f = avg(a.cool_f, q.cool_f, a.cool_f >= 0, q.cool_f >= 0);
                    q.t_pack_c = avg(a.t_pack_c, q.t_pack_c, a.t_pack_c > -900, q.t_pack_c > -900);
                    q.pin_c = avg(a.pin_c, q.pin_c, a.pin_c > -900, q.pin_c > -900); q.lim_kw = avg(a.lim_kw, q.lim_kw, a.lim_kw >= 0, q.lim_kw >= 0);
                    q.ac_kw = avg(a.ac_kw, q.ac_kw, a.ac_kw >= 0, q.ac_kw >= 0); q.lv_v = avg(a.lv_v, q.lv_v, a.lv_v > 0, q.lv_v > 0);
                    t.push_back(q);
                }
                else { t.push_back(r.curve[i]); if (i + 1 < r.curve.size()) t.push_back(r.curve[i + 1]); }
            }
            r.curve.swap(t); o.curve_every_s *= 2;
        }
    }
    o.curve_at_ms = now; o.curve_kwh = 0; o.curve_cov_ms = 0; o.curve_dist_m = 0; o.curve_htr_kwh = 0; o.curve_htr_ms = 0; o.curve_ac_kwh = 0; o.curve_ac_ms = 0;
    o.curve_heat_ms = o.curve_cool_ms = o.curve_thm_ms = 0;
}

void TripLog::trackPortV(Open& o, const obd::Snapshot& s) {
    if (!s.port_v.ok || s.port_v.at_ms <= o.pv_seen_at) return;
    o.pv_seen_at = s.port_v.at_ms;
    if (s.port_v.v >= 13.5) { o.pv_hi_ms = s.port_v.at_ms; o.pv_lo_ms = 0; }
    else if (!o.pv_lo_ms) o.pv_lo_ms = s.port_v.at_ms;
}

bool TripLog::endTrip(int64_t wall_s) {
    if (!trip_.active) return false;
    finish(trip_, nullptr, wall_s, "ended", last_now_);
    move_ticks_ = 0;                                                      // still rolling: a new trip starts after the usual 3 s of movement
    return true;
}

bool TripLog::endCharge(int64_t wall_s) {
    if (!charge_.active) return false;
    // It ends at its last reading: for a held charge (the truck went quiet) that is when the truck went quiet, and its end time was set then (also when it was held
    // in an earlier boot, whose monotonic clock means nothing now), so the wall clock is not used again.
    // When it had stopped charging, it ends at the last moment it charged (the truck may stay awake, or keep waking, for a while after).
    int64_t end = charge_.r.end_mono_ms;
    // A held charge went quiet while still charging, so its end stays when the truck went quiet.
    if (!charge_.held && charge_.last_chg_ms > charge_.r.start_mono_ms && charge_.last_chg_ms < end) end = charge_.last_chg_ms;
    finish(charge_, nullptr, charge_.held ? 0 : wall_s, "closed", end);
    charge_.held = false; unplug_since_ = done_since_ = fault_since_ = asleep_since_ = stop_since_ = target_since_ = 0;
    return true;
}

void TripLog::flush(int64_t wall_s) {
    if (trip_.active) finish(trip_, nullptr, wall_s, "shutdown", last_now_);
    // An open charge is NOT finished: it stays in the checkpoint, and the next start carries on with it (a quick restart) or waits for the truck's next answer to
    // finish it (a reboot, or the Pi off for a while). A reboot during a charge used to end it as "shutdown" with the readings of that moment.
    (void)charge_;
}

// ---- the 1 Hz tick -----------------------------------------------------------------------------------------------------------------------------------
void TripLog::tick(const obd::Snapshot& obd_s, const vehicle::Snapshot* v, int64_t wall_s) {
    const obd::Snapshot s = vehicle::withVehicle(obd_s, v);              // no OBD adapter: battery, energy, outside temperature and "awake" come from the truck's own sensor data
    const int64_t now = s.now_ms;
    if (last_now_ != 0 && now <= last_now_) return;                      // the same snapshot again
    const int64_t dt = last_now_ ? now - last_now_ : 0;
    last_now_ = now;
    if (v && v->lat.fresh(now, 10000) && v->lon.fresh(now, 10000)) {    // where the truck is: remembered for a charge that gets no position of its own
        park_lat_ = v->lat.v; park_lon_ = v->lon.v; park_ms_ = now; park_other_boot_ = false;
        if (s.odo_km.fresh(now, 60000)) park_odo_ = s.odo_km.v;
    }
    double speed = 0;

    if (s.speed_mps.fresh(now, 5000)) {
        speed = s.speed_mps.v;
    } else if (v && v->speed_mps.fresh(now, 5000)) {
        speed = v->speed_mps.v;
    }

    const bool awake = s.vehicle_awake, plugged = s.plugged(), charging = s.charging(), moving = awake && speed > 1.0;

    const bool state_ok = s.chg_state.fresh(now, 30000);

    // ---- start candidates (monotonic time; require a synchronized wall clock)
    if (!trip_.active && !charge_.active) {
        if (wall_s <= 0) {
            move_ticks_ = 0;
            chg_cand_ = false;
        } else {
            move_ticks_ = (moving && !plugged) ? move_ticks_ + 1 : 0;
            if (move_ticks_ >= 3) { startTrip(s, wall_s); move_ticks_ = 0; chg_cand_ = false; }
            else if (plugged && charging) {
                if (!chg_cand_) { chg_cand_ = true; chg_cand_since_ = now; cand_soc_ = valOr(s.soc, now, 10000, -1); cand_kwh_ = valOr(s.energy_kwh, now, 60000, -1); cand_tpack_ = valOr(s.t_pack, now, 60000, -999); cand_wall_ = wall_s; }
                else if (now - chg_cand_since_ >= 10000) { startCharge(s, wall_s); chg_cand_ = false; }
            } else chg_cand_ = false;
        }
    }

    // ---- plugged-in conditioning (no trip or charge open): power from the station while not charging, for 30 s
    if (!trip_.active && !charge_.active && !cond_.active) {
        const bool draw = awake && plugged && !charging && (wallKw(s) > 0.3 || (state_ok && (int)s.chg_state.v == obd::CHG_PRE_COND));
        if (draw && wall_s > 0) { if (!cond_cand_since_) cond_cand_since_ = now; else if (now - cond_cand_since_ >= 30000) { startCond(s, wall_s); cond_cand_since_ = 0; } }
        else cond_cand_since_ = 0;
    }
    if (cond_.active) condTick(s, v, wall_s, dt, awake, plugged, charging);

    // ---- parked with the truck on (no trip, charge or conditioning open)
    if (!trip_.active && !charge_.active && !cond_.active) idleTick(s, v, wall_s, dt, awake, plugged);
    else if (idle_.active && !trip_.active) {
        if (idle_.held) { if (!idle_.wake_since_ms) idle_.wake_since_ms = now - 60000; idleFill(s); idle_.held = false; }
        finish(idle_, &s, wall_s, idle_.pv_lo_ms ? "off" : "plugged", idle_.pv_lo_ms ? idle_.pv_lo_ms : now);
    }   // a charge or conditioning took over (plugged in)

    // ---- an open trip
    if (trip_.active) {
        Open& o = trip_;
        o.standing = speed <= 1.0;
        feed(o, s, false, dt);
        if (dt > 0 && dt <= cfg_.max_gap_ms) {
            o.dist_m += speed * ((double)dt / 1000.0); o.curve_dist_m += speed * ((double)dt / 1000.0);
            if (s.preconditioning()) o.pre_ms += dt;                   // the battery heated or cooled on the way (thermal mode HEAT or coolant conditioning)
            if (speed > 1.0) o.r.moving_s += dt / 1000.0;
            if (speed * 3.6 >= 96.56) o.r.fast_s += dt / 1000.0;
        }
        if (v && v->range_m.fresh(now, 60000) && v->range_m.v > 0) { if (o.r.range_start_km < 0) o.r.range_start_km = v->range_m.v / 1000.0; o.r.range_end_km = v->range_m.v / 1000.0; }
        if (v && v->alt_m.fresh(now, 5000) && speed > 1.0) {            // climb and descent: count a change only once it passes 5 m (GPS altitude wanders by a few metres)
            const double a = v->alt_m.v;
            if (std::isnan(o.alt_ref)) { o.alt_ref = a; if (o.r.climb_m < 0) o.r.climb_m = o.r.descent_m = 0; }
            else if (a - o.alt_ref >= 5) { o.r.climb_m += a - o.alt_ref; o.alt_ref = a; }
            else if (o.alt_ref - a >= 5) { o.r.descent_m += o.alt_ref - a; o.alt_ref = a; }
        }
        o.r.max_kph = std::max(o.r.max_kph, speed * 3.6);
        o.r.end_mono_ms = now; if (wall_s > 0) o.r.end_wall_s = wall_s;
        curveTick(o, s, v);
        if (v && v->lat.fresh(now, 10000) && v->lon.fresh(now, 10000) && now - o.last_point_ms >= 1000LL * cfg_.track_interval_s) {
            if (o.r.track.size() < cfg_.max_track_points) {
                Point p; p.t_s = (int)((now - o.r.start_mono_ms) / 1000); p.lat = v->lat.v; p.lon = v->lon.v;
                p.alt_m = v->alt_m.fresh(now, 10000) ? v->alt_m.v : 0; p.kph = speed * 3.6; p.hdg = v->bearing_deg.fresh(now, 10000) ? v->bearing_deg.v : 0;
                o.r.track.push_back(p); o.last_point_ms = now;
            } else o.r.flags |= F_TRACK_CUT;
        }
        // Track continuous plug-in and sleep conditions.
        // Ordinary stops, including extended stops in Park, do not end a trip.
        asleep_since_ = awake ? 0 : (asleep_since_ ? asleep_since_ : now);
        plug_since_ = plugged ? (plug_since_ ? plug_since_ : now) : 0;

        // Plugging in ends the trip after 5 seconds of confirmation.
        if (plug_since_ && now - plug_since_ >= 5000) {
            finish(o, &s, wall_s, "plugged", now);
        }
        // Sleeping ends the trip after 60 seconds of confirmation.
        // Use the beginning of the sleep period as the trip end time.
        else if (asleep_since_ && now - asleep_since_ >= 60000) {
            finish(o, nullptr, wall_s, "asleep", asleep_since_);
        }
        return;
    }

    // ---- an open charge session
    if (charge_.active) trackPortV(charge_, s);
    if (charge_.active && charge_.held) {
        const int w = wakeHeld(charge_, s, wall_s, awake, plugged, charging, moving, state_ok);
        if (w != 1) return;
    }
    if (charge_.active) {
        Open& o = charge_;
        feed(o, s, true, dt);
        chargeDetail(o, s, v, charging, dt);
        curveTick(o, s, v);
        if (charging) { o.last_chg_ms = now; o.chg_cov_ms = o.covered_ms; }
        if (charging && dt > 0 && dt <= cfg_.max_gap_ms) o.chg_ms += dt;
        else if (!charging && s.preconditioning() && dt > 0 && dt <= cfg_.max_gap_ms) o.pre_ms += dt;
        if (s.evse_v.fresh(now, 30000)) { o.evse_v_sum += s.evse_v.v; ++o.evse_v_n; }
        if (s.evse_a.fresh(now, 30000)) o.r.evse_a_max = std::max(o.r.evse_a_max, s.evse_a_total(now));   // both onboard chargers when there are two
        o.r.end_mono_ms = now; if (wall_s > 0) o.r.end_wall_s = wall_s;
        const bool done = state_ok && (int)s.chg_state.v == obd::CHG_DONE, fault = state_ok && (int)s.chg_state.v == obd::CHG_FAULT;
        unplug_since_ = (!plugged && state_ok) ? (unplug_since_ ? unplug_since_ : now) : 0;
        done_since_ = done ? (done_since_ ? done_since_ : now) : 0;
        fault_since_ = fault ? (fault_since_ ? fault_since_ : now) : 0;
        asleep_since_ = awake ? 0 : (asleep_since_ ? asleep_since_ : now);
        // stopped: the cable still in, nothing going in, not done, not a fault, not warming the pack, for 5 min (the app's "stop", a station that ended the session).
        // A short pause (a station changing its limit) is not an end; a charge that starts again later is a new one, joined to this by the merge.
        const bool stopped = awake && state_ok && plugged && !charging && !done && !fault && !s.preconditioning();
        stop_since_ = stopped ? (stop_since_ ? stop_since_ : now) : 0;
        // at the target: the battery % reached the charge target and charging stopped. What the truck draws after that (keeping the pack warm, departure warming)
        // is a conditioning session of its own, not part of the charge.
        const bool at_target = awake && !charging && o.last_chg_ms > 0 && o.r.soc_target > 0 && s.soc.fresh(now, 10000) && s.soc.v >= o.r.soc_target - 0.5;
        target_since_ = at_target ? (target_since_ ? target_since_ : now) : 0;
        if (unplug_since_ && now - unplug_since_ >= 10000) finish(o, &s, wall_s, "unplugged", unplug_since_);
        else if (done_since_ && now - done_since_ >= 20000) finish(o, &s, wall_s, "complete", done_since_);
        else if (target_since_ && now - target_since_ >= 60000) finish(o, &s, wall_s, "complete", std::max(o.last_chg_ms, o.r.start_mono_ms));
        else if (fault_since_ && now - fault_since_ >= 30000) finish(o, &s, wall_s, "fault", fault_since_);
        else if (stop_since_ && now - stop_since_ >= 300000) finish(o, &s, wall_s, "stopped", stop_since_);
        else if (asleep_since_ && now - asleep_since_ >= 600000) {
            // the truck went quiet: hold the charge until it answers again (no end yet: it may still be charging)
            o.held = true; o.held_other_boot = false; o.held_mark_ms = asleep_since_; o.wake_since_ms = 0; o.wake_move_ticks = 0;
            if (wall_s > 0) o.r.end_wall_s = wall_s - (now - asleep_since_) / 1000;
            o.r.end_mono_ms = asleep_since_;
        }
    }
}

// ---- merging consecutive records -----------------------------------------------------------------------------------------------------------------------
bool canMerge(const Record& a, const Record& b, int gap_s) {
    if (gap_s <= 0 || a.kind != b.kind || a.start_wall_s <= 0 || a.end_wall_s <= 0 || b.start_wall_s <= 0) return false;
    if (std::lround(a.session) != std::lround(b.session)) return false;      // charging and plugged-in conditioning are separate records; so are drives and parked-with-the-truck-on
    if (a.kind == Record::TRIP && a.session > 0.5) return false;             // two times parked with the truck on stay two records
    const int64_t gap = b.start_wall_s - a.end_wall_s;
    if (gap < 0 || gap > gap_s) return false;
    // Charges: one session only if the truck was not driven in between. A recorded drive already sits between them (only the newest record merges); the odometer
    // also catches a drive the bridge did not record (the Pi off, or not yet answering). Unknown readings do not block.
    if (a.kind == Record::CHARGE && a.odo_end_km >= 0 && b.odo_start_km >= 0 && std::fabs(b.odo_start_km - a.odo_end_km) >= 1.0) return false;
    // An AC charge and a DC fast charge are separate sessions, never one record. A part whose type is not known yet does not block (the merge keeps the known one).
    if (a.kind == Record::CHARGE && a.is_dc >= 0 && b.is_dc >= 0 && a.is_dc != b.is_dc) return false;
    return true;
}

Record mergeRecords(const Record& a, const Record& b) {
    auto later = [](double x, double y, double none) { return y > none ? y : x; };           // b's end value when b has one, else a's
    Record m = a;
    const double da = a.duration_s(), db = b.duration_s();
    m.end_mono_ms = a.start_mono_ms + (int64_t)((da + db) * 1000.0);                          // the record's duration is the drives added up: the time parked in between is not driving (the wall times still span it)
    m.end_wall_s = b.end_wall_s; m.end_reason = b.end_reason; m.flags = a.flags | b.flags;
    m.soc_end = later(a.soc_end, b.soc_end, -0.5); m.kwh_rem_end = later(a.kwh_rem_end, b.kwh_rem_end, -0.5); m.odo_end_km = later(a.odo_end_km, b.odo_end_km, -0.5);
    m.t_ext_end_c = later(a.t_ext_end_c, b.t_ext_end_c, -900); m.t_pack_end_c = later(a.t_pack_end_c, b.t_pack_end_c, -900); m.t_pack_max_c = std::max(a.t_pack_max_c, b.t_pack_max_c);
    m.t_max_end_c = later(a.t_max_end_c, b.t_max_end_c, -900); if (m.t_max_start_c <= -900) m.t_max_start_c = b.t_max_start_c;
    m.max_kph = std::max(a.max_kph, b.max_kph); m.peak_kw = std::max(a.peak_kw, b.peak_kw); m.evse_a_max = std::max(a.evse_a_max, b.evse_a_max);
    m.coverage = da + db > 0 ? (a.coverage * da + b.coverage * db) / (da + db) : a.coverage;   // of the time spent on the two parts, not the parked gap
    if (a.kind == Record::CHARGE && a.session < 0.5 && a.charge_s + b.charge_s > 0)                // a charge's coverage is of its charging time: weighed by that
        m.coverage = (a.coverage * a.charge_s + b.coverage * b.charge_s) / (a.charge_s + b.charge_s);
    // the detail: worst / best of the two, sums, or the later value; "unknown" (negative) never wins over a measurement
    auto lowest = [](double x, double y, double none) { return x <= none ? y : y <= none ? x : std::min(x, y); };
    auto known = [](double x, double y, double none) { return x > none ? x : y; };
    auto sum = [](double x, double y) { return x < 0 && y < 0 ? x : std::max(0.0, x) + std::max(0.0, y); };
    m.peak_regen_kw = std::max(a.peak_regen_kw, b.peak_regen_kw);
    m.t_pack_min_c = lowest(a.t_pack_min_c, b.t_pack_min_c, -900);
    m.t_ext_avg_c = a.t_ext_avg_c > -900 && b.t_ext_avg_c > -900 && da + db > 0 ? (a.t_ext_avg_c * da + b.t_ext_avg_c * db) / (da + db) : known(a.t_ext_avg_c, b.t_ext_avg_c, -900);
    m.cell_v_min = lowest(a.cell_v_min, b.cell_v_min, 0); m.cell_delta_max_mv = std::max(a.cell_delta_max_mv, b.cell_delta_max_mv);
    m.soc_spread_end = known(b.soc_spread_end, a.soc_spread_end, -0.5); m.lv_v_min = lowest(a.lv_v_min, b.lv_v_min, 0);
    m.range_start_km = known(a.range_start_km, b.range_start_km, -0.5); m.range_end_km = known(b.range_end_km, a.range_end_km, -0.5);
    if (m.lat < -900) { m.lat = b.lat; m.lon = b.lon; }
    m.place_n = a.place > -0.5 ? a.place_n : b.place_n; m.place = known(a.place, b.place, -0.5);
    m.cap_ah = known(b.cap_ah, a.cap_ah, -0.5); m.cap_spread_ah = known(b.cap_spread_ah, a.cap_spread_ah, -0.5); m.throughput_ah = known(b.throughput_ah, a.throughput_ah, -0.5); m.bal_s = sum(a.bal_s, b.bal_s);
    m.kwh_heater = sum(a.kwh_heater, b.kwh_heater); m.kwh_cool = sum(a.kwh_cool, b.kwh_cool); m.pin_max_c = std::max(a.pin_max_c, b.pin_max_c); m.heat_s = sum(a.heat_s, b.heat_s); m.cool_s = sum(a.cool_s, b.cool_s);
    if (a.kind == Record::TRIP) {
        m.dist_km = a.dist_km + b.dist_km; m.kwh_out = a.kwh_out + b.kwh_out; m.kwh_regen = a.kwh_regen + b.kwh_regen;
        m.moving_s = a.moving_s + b.moving_s; m.fast_s = a.fast_s + b.fast_s; m.kwh_stopped = a.kwh_stopped + b.kwh_stopped;
        m.climb_m = sum(a.climb_m, b.climb_m); m.descent_m = sum(a.descent_m, b.descent_m);
        m.precond_s = a.precond_s + b.precond_s;
        m.kwh_warmup = sum(a.kwh_warmup, b.kwh_warmup); m.warmup_s = sum(a.warmup_s, b.warmup_s);
        m.warmup_heater_kwh = sum(a.warmup_heater_kwh, b.warmup_heater_kwh); m.warmup_cool_kwh = sum(a.warmup_cool_kwh, b.warmup_cool_kwh);
        const int shift = (int)(b.start_wall_s - a.start_wall_s);
        for (Point p : b.track) { p.t_s += shift; m.track.push_back(p); }
        for (CurvePoint p : b.curve) { p.t_s += shift; p.kwh += a.net_kwh(); m.curve.push_back(p); }   // the profile: b's after a's, its energy counted on
    } else {
        m.kwh_pack = a.kwh_pack + b.kwh_pack; m.charge_s = a.charge_s + b.charge_s; m.precond_s = a.precond_s + b.precond_s;
        m.evse_v_avg = m.charge_s > 0 ? (a.evse_v_avg * a.charge_s + b.evse_v_avg * b.charge_s) / m.charge_s : a.evse_v_avg;
        m.avg_kw = m.charge_s > 0 ? m.kwh_pack / (m.charge_s / 3600.0) : 0;
        m.soc_target = b.soc_target > 0 ? b.soc_target : a.soc_target;
        m.is_dc = std::max(a.is_dc, b.is_dc);   // equal, or one unknown (-1): canMerge never joins AC with DC
        m.chargers = std::max(a.chargers, b.chargers); m.kwh_wall = sum(a.kwh_wall, b.kwh_wall);
        m.kwh_req = sum(a.kwh_req, b.kwh_req); m.kwh_dcdc = sum(a.kwh_dcdc, b.kwh_dcdc);
        m.evse_a_avg = m.charge_s > 0 ? (a.evse_a_avg * a.charge_s + b.evse_a_avg * b.charge_s) / m.charge_s : a.evse_a_avg;
        m.evse_offer_a = std::max(a.evse_offer_a, b.evse_offer_a);
        m.target_reached_s = a.target_reached_s >= 0 ? a.target_reached_s : b.target_reached_s >= 0 ? a.charge_s + b.target_reached_s : -1;
        m.taper_soc = known(a.taper_soc, b.taper_soc, -0.5);
        m.kwh_by_soc = (m.kwh_rem_start >= 0 && m.kwh_rem_end >= 0) ? m.kwh_rem_end - m.kwh_rem_start : 0;
        // the curve: b's points after a's, on the wall clock (the pause between them shows as a gap), its energy counted on from a's
        const int shift = a.start_wall_s > 0 && b.start_wall_s >= a.start_wall_s ? (int)(b.start_wall_s - a.start_wall_s) : (int)da;
        for (CurvePoint p : b.curve) { p.t_s += shift; p.kwh += a.kwh_pack; m.curve.push_back(p); }
    }
    m.flags &= ~(F_SIGN_SUSPECT | F_DIST_MISMATCH | F_LOW_COVERAGE);                          // these follow the totals: decided again
    if (m.kind == Record::TRIP) {
        if (m.odo_start_km >= 0 && m.odo_end_km >= 0 && m.dist_km > 5.0) {
            const double diff = m.odo_end_km - m.odo_start_km;
            if (diff > 0 && std::fabs(diff - m.dist_km) / std::max(diff, m.dist_km) > 0.15) m.flags |= F_DIST_MISMATCH;
        }
        if (m.kwh_regen > m.kwh_out && m.kwh_regen > 0.1) m.flags |= F_SIGN_SUSPECT;
    } else if (m.kwh_by_soc > 1.0 && m.kwh_pack < 0.2 * m.kwh_by_soc) m.flags |= F_SIGN_SUSPECT;
    if (m.coverage < 0.5) m.flags |= F_LOW_COVERAGE;
    return m;
}

// ---- serialisation (the checkpoint) -------------------------------------------------------------------------------------------------------------------
// The detail fields, by name (the checkpoint keys; TripStore's columns use the same names)
struct XField { const char* key; double Record::* p; };
static const XField XFIELDS[] = {
    {"moving_s", &Record::moving_s}, {"fast_s", &Record::fast_s}, {"kwh_stopped", &Record::kwh_stopped}, {"peak_regen_kw", &Record::peak_regen_kw},
    {"t_pack_min_c", &Record::t_pack_min_c}, {"t_ext_avg_c", &Record::t_ext_avg_c}, {"cell_v_min", &Record::cell_v_min}, {"cell_delta_max_mv", &Record::cell_delta_max_mv},
    {"soc_spread_end", &Record::soc_spread_end}, {"lv_v_min", &Record::lv_v_min}, {"range_start_km", &Record::range_start_km}, {"range_end_km", &Record::range_end_km},
    {"climb_m", &Record::climb_m}, {"descent_m", &Record::descent_m}, {"is_dc", &Record::is_dc}, {"chargers", &Record::chargers}, {"kwh_wall", &Record::kwh_wall},
    {"evse_a_avg", &Record::evse_a_avg}, {"evse_offer_a", &Record::evse_offer_a}, {"target_reached_s", &Record::target_reached_s}, {"taper_soc", &Record::taper_soc},
    {"place", &Record::place}, {"place_n", &Record::place_n},
    {"t_max_start_c", &Record::t_max_start_c}, {"t_max_end_c", &Record::t_max_end_c}, {"kwh_heater", &Record::kwh_heater},
    {"heat_s", &Record::heat_s}, {"cool_s", &Record::cool_s}, {"session", &Record::session}, {"lat", &Record::lat}, {"lon", &Record::lon},
    {"kwh_req", &Record::kwh_req}, {"kwh_dcdc", &Record::kwh_dcdc}, {"kwh_cool", &Record::kwh_cool}, {"pin_max_c", &Record::pin_max_c},
    {"kwh_warmup", &Record::kwh_warmup}, {"warmup_s", &Record::warmup_s}, {"warmup_heater_kwh", &Record::warmup_heater_kwh}, {"warmup_cool_kwh", &Record::warmup_cool_kwh},
    {"cap_ah", &Record::cap_ah}, {"cap_spread_ah", &Record::cap_spread_ah}, {"throughput_ah", &Record::throughput_ah}, {"bal_s", &Record::bal_s},
};
static std::string g(double x) { char b[40]; std::snprintf(b, sizeof b, "%.9g", x); return b; }

std::string serializeRecord(const Record& r) {
    std::string o;
    auto kv = [&](const char* k, const std::string& v) { o += k; o += '='; o += v; o += '\n'; };
    kv("kind", r.kind == Record::TRIP ? "trip" : "charge"); kv("seq", std::to_string(r.seq)); kv("id", r.id); kv("boot", r.boot_id);
    kv("start_mono_ms", std::to_string(r.start_mono_ms)); kv("end_mono_ms", std::to_string(r.end_mono_ms));
    kv("start_wall_s", std::to_string(r.start_wall_s)); kv("end_wall_s", std::to_string(r.end_wall_s)); kv("wall_est", r.wall_est ? "1" : "0");
    kv("dist_km", g(r.dist_km)); kv("odo_start_km", g(r.odo_start_km)); kv("odo_end_km", g(r.odo_end_km));
    kv("kwh_out", g(r.kwh_out)); kv("kwh_regen", g(r.kwh_regen)); kv("kwh_pack", g(r.kwh_pack)); kv("kwh_by_soc", g(r.kwh_by_soc));
    kv("soc_start", g(r.soc_start)); kv("soc_end", g(r.soc_end)); kv("soc_target", g(r.soc_target));
    kv("kwh_rem_start", g(r.kwh_rem_start)); kv("kwh_rem_end", g(r.kwh_rem_end));
    kv("max_kph", g(r.max_kph)); kv("peak_kw", g(r.peak_kw)); kv("avg_kw", g(r.avg_kw)); kv("charge_s", g(r.charge_s)); kv("precond_s", g(r.precond_s));
    kv("evse_v_avg", g(r.evse_v_avg)); kv("evse_a_max", g(r.evse_a_max));
    kv("t_ext_start_c", g(r.t_ext_start_c)); kv("t_ext_end_c", g(r.t_ext_end_c)); kv("t_pack_start_c", g(r.t_pack_start_c)); kv("t_pack_end_c", g(r.t_pack_end_c)); kv("t_pack_max_c", g(r.t_pack_max_c));
    kv("coverage", g(r.coverage)); kv("flags", std::to_string(r.flags)); kv("end_reason", r.end_reason);
    for (const XField& f : XFIELDS) kv(f.key, g(r.*(f.p)));
    for (const Point& p : r.track) { char b[160]; std::snprintf(b, sizeof b, "p=%d,%.7f,%.7f,%.1f,%.1f,%.0f\n", p.t_s, p.lat, p.lon, p.alt_m, p.kph, p.hdg); o += b; }
    for (const CurvePoint& p : r.curve) { char b[240]; std::snprintf(b, sizeof b, "q=%d,%.3f,%.1f,%.4f,%d,%.1f,%.1f,%.1f,%.3f,%.3f,%.3f,%.1f,%.1f,%.1f,%.3f,%.2f\n", p.t_s, p.kw, p.soc, p.kwh, p.est, p.kph, p.alt_m, p.t_ext_c, p.heater_kw, p.heat_f, p.cool_f, p.t_pack_c, p.pin_c, p.lim_kw, p.ac_kw, p.lv_v); o += b; }
    return o;
}

bool parseRecord(const std::string& text, Record& r) {
    Record out; bool kind = false; std::istringstream in(text); std::string line;
    auto d = [](const std::string& s) { return std::strtod(s.c_str(), nullptr); };
    auto i64 = [](const std::string& s) { return (int64_t)std::strtoll(s.c_str(), nullptr, 10); };
    while (std::getline(in, line)) {
        const size_t eq = line.find('='); if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "kind") { out.kind = v == "charge" ? Record::CHARGE : Record::TRIP; kind = true; }
        else if (k == "seq") out.seq = i64(v); else if (k == "id") out.id = v; else if (k == "boot") out.boot_id = v;
        else if (k == "start_mono_ms") out.start_mono_ms = i64(v); else if (k == "end_mono_ms") out.end_mono_ms = i64(v);
        else if (k == "start_wall_s") out.start_wall_s = i64(v); else if (k == "end_wall_s") out.end_wall_s = i64(v); else if (k == "wall_est") out.wall_est = v == "1";
        else if (k == "dist_km") out.dist_km = d(v); else if (k == "odo_start_km") out.odo_start_km = d(v); else if (k == "odo_end_km") out.odo_end_km = d(v);
        else if (k == "kwh_out") out.kwh_out = d(v); else if (k == "kwh_regen") out.kwh_regen = d(v); else if (k == "kwh_pack") out.kwh_pack = d(v); else if (k == "kwh_by_soc") out.kwh_by_soc = d(v);
        else if (k == "soc_start") out.soc_start = d(v); else if (k == "soc_end") out.soc_end = d(v); else if (k == "soc_target") out.soc_target = d(v);
        else if (k == "kwh_rem_start") out.kwh_rem_start = d(v); else if (k == "kwh_rem_end") out.kwh_rem_end = d(v);
        else if (k == "max_kph") out.max_kph = d(v); else if (k == "peak_kw") out.peak_kw = d(v); else if (k == "avg_kw") out.avg_kw = d(v);
        else if (k == "charge_s") out.charge_s = d(v); else if (k == "precond_s") out.precond_s = d(v);
        else if (k == "evse_v_avg") out.evse_v_avg = d(v); else if (k == "evse_a_max") out.evse_a_max = d(v);
        else if (k == "t_ext_start_c") out.t_ext_start_c = d(v); else if (k == "t_ext_end_c") out.t_ext_end_c = d(v);
        else if (k == "t_pack_start_c") out.t_pack_start_c = d(v); else if (k == "t_pack_end_c") out.t_pack_end_c = d(v); else if (k == "t_pack_max_c") out.t_pack_max_c = d(v);
        else if (k == "coverage") out.coverage = d(v); else if (k == "flags") out.flags = (unsigned)i64(v); else if (k == "end_reason") out.end_reason = v;
        else if ([&] { for (const XField& f : XFIELDS) if (k == f.key) { out.*(f.p) = d(v); return true; } return false; }()) {}
        else if (k == "p") { Point p; if (std::sscanf(v.c_str(), "%d,%lf,%lf,%lf,%lf,%lf", &p.t_s, &p.lat, &p.lon, &p.alt_m, &p.kph, &p.hdg) == 6) out.track.push_back(p); }
        else if (k == "q") { CurvePoint p; const int n = std::sscanf(v.c_str(), "%d,%lf,%lf,%lf,%d,%lf,%lf,%lf,%lf,%lf,%lf,%lf,%lf,%lf,%lf,%lf", &p.t_s, &p.kw, &p.soc, &p.kwh, &p.est, &p.kph, &p.alt_m, &p.t_ext_c, &p.heater_kw, &p.heat_f, &p.cool_f, &p.t_pack_c, &p.pin_c, &p.lim_kw, &p.ac_kw, &p.lv_v);
                             if (n == 9) p.heat_f = p.cool_f = -1;
                             if (n < 12) p.t_pack_c = -999;
                             if (n < 14) { p.pin_c = -999; p.lim_kw = -1; }
                             if (n < 15) p.ac_kw = -1;
                             if (n < 16) p.lv_v = -1;
                             if (n == 5 || n == 9 || n == 11 || n == 12 || n == 14 || n == 15 || n == 16) out.curve.push_back(p); }   // 5, 9, 11, 12, 14, 15: checkpoints from before the profile / thermal fields / pack temperature / inlet pins / A/C / 12 V
    }
    if (!kind) return false;
    r = std::move(out);
    return true;
}

bool TripLog::chargeNearEnd() const {
    if (!charge_.active || charge_.held) return false;
    if (chargeEnded()) return true;
    if (charge_.last_chg_ms > 0 && last_now_ - charge_.last_chg_ms >= 2000) return true;            // it stopped charging (a pause, the end, the app's stop)
    const Record& r = charge_.r;
    return r.soc_target > 0 && r.soc_end >= 0 && r.soc_end >= r.soc_target - 1.5;
}

std::string TripLog::checkpoint() const {
    std::string o;
    if (trip_.active) o += "[record]\n" + serializeRecord(live(trip_, true)) + (trip_.standing ? "stopped=1\n" : "") + "[end]\n";   // stopped: read by restore() only
    // ended: the truck said done (or the charge reached its target and stopped), with the end as finish() would place it. The relay cuts the Pi within seconds of
    // a charge's end (the DC/DC stops with it), before the 20 s / 60 s confirmation: the next boot finishes it as "complete" at once instead of holding it.
    std::string ended;
    if (chargeEnded()) ended = "ended=" + std::to_string(done_since_ ? done_since_ : std::max(charge_.last_chg_ms, charge_.r.start_mono_ms)) + "\n";
    if (charge_.active) o += "[record]\n" + serializeRecord(live(charge_, true)) + ended + (charge_.held ? "held=" + std::to_string(charge_.held_other_boot ? 0 : charge_.held_mark_ms) + "\nheld_kw=" + g(charge_.last_kw) + "\nheld_wall_kw=" + g(charge_.last_wall_kw) + "\nheld_pv_hi=" + std::to_string(charge_.pv_hi_ms) + "\n" : "") + "[end]\n";   // held, ended: read by restore() only
    if (cond_.active) o += "[record]\n" + serializeRecord(live(cond_, true)) + "[end]\n";
    if (idle_.active) o += "[record]\n" + serializeRecord(live(idle_, true)) + "[end]\n";
    if (park_lat_ > -900) { char b[96]; std::snprintf(b, sizeof b, "lastpos=%.6f,%.6f,%.2f\n", park_lat_, park_lon_, park_odo_); o += b; }   // read by restore(): outside the records
    return o;
}

TripLog::Open TripLog::reopen(const Record& r, int64_t now_ms) const {
    Open o; o.active = true; o.r = r; o.r.end_reason.clear();
    const int64_t elapsed = std::max<int64_t>(1, r.end_mono_ms - r.start_mono_ms);
    o.covered_ms = (int64_t)std::llround(std::clamp(r.coverage, 0.0, 1.0) * (double)elapsed);
    o.last_tick_ms = now_ms; o.last_point_ms = r.end_mono_ms;       // last_pack_at stays 0: the first new power sample after the gap starts a fresh integration
    if (r.t_ext_avg_c > -900) { o.t_ext_ms = (double)elapsed; o.t_ext_sum = r.t_ext_avg_c * o.t_ext_ms; }
    o.pre_ms = (int64_t)std::llround(r.precond_s * 1000.0);
    o.draw_ms = now_ms;                                                          // conditioning: the 5 min without power count from now
    if (r.kind == Record::CHARGE && r.session < 0.5 && r.boot_id == cfg_.boot_id) { o.last_chg_ms = r.end_mono_ms; o.chg_cov_ms = o.covered_ms; }   // about when it last charged (the at-target end)
    o.curve_at_ms = now_ms; o.curve_every_s = r.kind == Record::TRIP ? cfg_.trip_curve_interval_s : cfg_.curve_interval_s;   // the interval: doubled for each thinning a long record had (from its spacing)
    if (r.curve.size() >= 3) {                                               // the median spacing (the quiet stretches would inflate an average)
        std::vector<int> d; for (size_t i = 1; i < r.curve.size(); ++i) d.push_back(r.curve[i].t_s - r.curve[i - 1].t_s);
        std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end());
        while (o.curve_every_s * 2 <= d[d.size() / 2] * 5 / 4 && o.curve_every_s * 2 <= d[d.size() / 2] + 5) o.curve_every_s *= 2;
    }
    if (r.kind == Record::TRIP) { o.dist_m = r.dist_km * 1000.0; o.standing = r.session > 0.5; }
    else {
        o.net_kwh_in = r.kwh_pack; o.chg_ms = (int64_t)std::llround(r.charge_s * 1000.0);
        if (r.evse_v_avg > 0) { o.evse_v_n = std::max<int64_t>(1, (int64_t)std::llround(elapsed / 1000.0)); o.evse_v_sum = r.evse_v_avg * (double)o.evse_v_n; }   // one reading a second
        if (r.evse_a_avg > 0 && o.chg_ms > 0) { o.evse_a_ms = (double)o.chg_ms; o.evse_a_sum = r.evse_a_avg * o.evse_a_ms; }
    }
    return o;
}

bool TripLog::restore(const std::string& text, int64_t now_ms, int64_t resume_ms, int* resumed) {
    bool any = false; size_t pos = 0;
    {   // where the truck was last seen, before the power went: trusted only while the odometer reads the same
        const size_t lp = ("\n" + text).find("\nlastpos=");
        double la, lo, od;
        if (lp != std::string::npos && std::sscanf(text.c_str() + lp + 8, "%lf,%lf,%lf", &la, &lo, &od) == 3) { park_lat_ = la; park_lon_ = lo; park_odo_ = od; park_ms_ = 0; park_other_boot_ = true; }
    }
    if (resumed) *resumed = 0;
    while ((pos = text.find("[record]\n", pos)) != std::string::npos) {
        pos += 9; const size_t end = text.find("[end]\n", pos); if (end == std::string::npos) break;
        const std::string block = text.substr(pos, end - pos);
        Record r; if (parseRecord(block, r)) {
            const bool cond = r.kind == Record::CHARGE && r.session > 0.5, idle = r.kind == Record::TRIP && r.session > 0.5;
            Open& slot = idle ? idle_ : r.kind == Record::TRIP ? trip_ : cond ? cond_ : charge_;
            const size_t hp = ("\n" + block).find("\nheld=");
            const bool resumable = resume_ms > 0 && now_ms > 0 && r.boot_id == cfg_.boot_id && now_ms >= r.end_mono_ms && now_ms - r.end_mono_ms <= resume_ms;
            const size_t ep = ("\n" + block).find("\nended=");
            if (r.kind == Record::CHARGE && !cond && hp == std::string::npos && ep != std::string::npos && !resumable) {
                // the truck had said done (or it reached its target and stopped) and the power went before the confirmation: it is complete, at that moment
                const int64_t em = std::strtoll(block.c_str() + ep + 6, nullptr, 10);
                if (em > r.start_mono_ms && em < r.end_mono_ms) { if (r.end_wall_s > 0) r.end_wall_s -= (r.end_mono_ms - em) / 1000; r.end_mono_ms = em; }
                r.end_reason = "complete";
                if (r.charge_s >= 60) { done_.push_back(std::move(r)); any = true; }
                pos = end + 6; continue;
            }
            if (r.kind == Record::CHARGE && !cond && !charge_.active && (hp != std::string::npos || !resumable)) {
                // a charge the truck had gone quiet on, or one cut by a reboot or a power loss: it waits for the truck's next answer, which carries it on or finishes it
                const int64_t mark = hp != std::string::npos ? std::strtoll(block.c_str() + hp + 5, nullptr, 10) : (r.boot_id == cfg_.boot_id ? r.end_mono_ms : 0);
                slot = reopen(r, now_ms); slot.held = true; last_now_ = 0;
                auto num = [&](const char* key) { const size_t p = ("\n" + block).find(std::string("\n") + key + "="); return p == std::string::npos ? 0.0 : std::strtod(block.c_str() + p + std::strlen(key) + 1, nullptr); };
                slot.last_kw = num("held_kw"); slot.last_wall_kw = num("held_wall_kw");   // the rate at the silence, for the fill-in
                if (!slot.held_other_boot) slot.pv_hi_ms = (int64_t)num("held_pv_hi");         // the last reading that said "still charging" (this boot's clock)
                slot.held_other_boot = r.boot_id != cfg_.boot_id || mark <= 0;
                slot.held_mark_ms = slot.held_other_boot ? 0 : mark;
                if (resumed) ++*resumed;
                pos = end + 6; continue;
            }
            if (resumable && (cond ? !cond_.active : idle ? !idle_.active && !trip_.active : !trip_.active && !charge_.active)) {
                slot = reopen(r, now_ms); last_now_ = 0;                // a service restart a moment ago: carry on with it
                if (resumed) ++*resumed;
                pos = end + 6; continue;
            }
            const bool stopped = idle || (r.kind == Record::TRIP && ("\n" + block).find("\nstopped=1\n") != std::string::npos);
            if (stopped) r.end_reason = "power-off";                    // switched off at the end of a drive (or of a warm-up never driven): the Pi's power goes with the truck's
            else { r.end_reason = "power-loss"; r.flags |= F_POWER_LOSS; }
            if (r.kind == Record::TRIP ? (idle ? r.duration_s() >= 120 : r.dist_km * 1000.0 >= cfg_.min_trip_m) : cond ? r.duration_s() >= 120 : r.charge_s >= 60) { done_.push_back(std::move(r)); any = true; }
        }
        pos = end + 6;
    }
    return any;
}

}  // namespace trip
