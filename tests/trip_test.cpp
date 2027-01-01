// trip::TripLog: trips, charge sessions, energy integration (new samples only, gaps not guessed), distance, flags, GPS track, wall-clock handling and the
// power-loss checkpoint. Pure logic fed one synthetic snapshot per second.
#include <clocale>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include "../src/trip/Consumption.h"
#include "../src/trip/TripLog.h"
#include "../src/trip/TripCounters.h"

using namespace trip;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

static bool near(double a, double b, double tol) {
    return std::fabs(a - b) <= tol;
}

struct In {
    double speed = 0, kw = 0, soc = 60, kwh = 70, odo = 1000;
    double tpack = 25, text = 15, soc_target = 80, evse_v = 240, evse_a = 32;
    int chg = obd::CHG_NOT_READY, thermal = 0;
    bool awake = true, pack_fresh = true, new_pack = true, cable = false;
    double cell_min = NAN, cell_avg = NAN, spread = NAN, lv = NAN, evse_a2 = NAN, pilot = NAN, dc = NAN, port_v = NAN, heater = NAN, a_req = NAN, pack_v = NAN, dcdc_a = NAN, comp = NAN, pin1 = NAN, pin3 = NAN, pin_ac = NAN, lim = NAN, cap = NAN, cap_spread = NAN, thr = NAN, bal = NAN;   // the detail inputs: unset (NaN) = not answered
};

struct Sim {
    TripLog log;
    int64_t t = 5000000, last_pack = 0;
    int64_t wall = 1700000000;
    vehicle::Snapshot veh;
    bool use_veh = false;
    std::vector<Record> done;

    explicit Sim(TripLog::Cfg c = TripLog::Cfg()) : log(fix(c)) {}

    static TripLog::Cfg fix(TripLog::Cfg c) {
        if (c.boot_id.empty()) c.boot_id = "abcdef0123456789";
        return c;
    }

    void step(const In& in) {
        t += 1000;
        if (wall) wall += 1;

        obd::Snapshot s;
        s.now_ms = t;
        s.vehicle_awake = in.awake;
        s.port_present = s.adapter_ok = true;

        auto set = [&](obd::Field& f, double v) {
            f.v = v;
            f.at_ms = t;
            f.ok = true;
        };

        set(s.speed_mps, in.speed);
        set(s.soc, in.soc);
        set(s.energy_kwh, in.kwh);
        set(s.odo_km, in.odo);
        set(s.t_pack, in.tpack);
        set(s.t_ext, in.text);

        set(s.chg_state, in.chg);
        if (in.cable || in.chg == obd::CHG_READY ||
            in.chg == obd::CHG_CHARGING || in.chg == obd::CHG_WAIT ||
            in.chg == obd::CHG_DONE) {
            set(s.prox_status, 1);
        }

        set(s.soc_target, in.soc_target);
        set(s.evse_v, in.evse_v);
        set(s.evse_a, in.evse_a);
        set(s.thermal_mode, in.thermal);
        auto opt = [&](obd::Field& f, double v) { if (!std::isnan(v)) set(f, v); };
        opt(s.mod_v_min, in.cell_min); opt(s.mod_v_avg, in.cell_avg); opt(s.soc_spread, in.spread); opt(s.lv_v, in.lv);
        opt(s.evse_a2, in.evse_a2); opt(s.pilot_duty, in.pilot); opt(s.dc_status, in.dc); opt(s.port_v, in.port_v); opt(s.heater_kw, in.heater);
        opt(s.chg_a_req, in.a_req); opt(s.pack_v, in.pack_v); opt(s.dcdc_out_a, in.dcdc_a); opt(s.comp_a, in.comp);
        opt(s.coupler_dc1_c, in.pin1); opt(s.coupler_dc3_c, in.pin3); opt(s.coupler_ac_c, in.pin_ac); opt(s.chg_power_limit_kw, in.lim);
        opt(s.cap_ah, in.cap); opt(s.cap_spread_ah, in.cap_spread); opt(s.throughput_ah, in.thr); opt(s.bal_state, in.bal);

        if (in.new_pack) last_pack = t;

        if (in.pack_fresh) {
            s.pack_kw.v = in.kw;
            s.pack_kw.at_ms = last_pack;
            s.pack_kw.ok = true;
        }

        log.tick(s, use_veh ? &veh : nullptr, wall);

        auto d = log.drain();
        done.insert(done.end(), d.begin(), d.end());
    }

    void go(const In& in, int secs) {
        for (int i = 0; i < secs; ++i) step(in);
    }
};

static In driving(double kph, double kw) {
    In i;
    i.speed = kph / 3.6;
    i.kw = kw;
    return i;
}

static In sleeping() {
    In i;
    i.awake = false;
    i.pack_fresh = false;
    return i;
}

int main() {
    {
        // Wh/mi history: 20 m/s (~44.7 mph) for 10 minutes at 80 kW = 12 km = 7.46 mi
        trip::Consumption c;
        int64_t t = 1000;
        c.tick(t, 20, 80);

        for (int i = 0; i < 600; ++i) {
            t += 1000;
            c.tick(t, 20, 80);
        }

        const auto v = c.view();
        const double expect = 80000.0 / (20 * 3600 / 1609.344);

        CHECK(v.have && v.bars.size() == 14 &&
              near(v.inst, expect, 1) &&
              near(v.avg5, expect, 1) &&
              near(v.avg30, expect, 1));

        for (int i = 0; i < 120; ++i) {
            t += 1000;
            c.tick(t, 0, 3);
        }

        CHECK(near(c.view().avg5, expect, 1) && std::isnan(c.view().inst));

        trip::Consumption e;
        t = 1000;
        e.tick(t, 15, NAN);

        for (int i = 0; i < 300; ++i) {
            t += 1000;
            e.tick(t, 15, NAN);
        }

        CHECK(!e.view().have && e.view().bars.empty() &&
              std::isnan(e.view().inst) && std::isnan(e.view().avg15));

        trip::Consumption r;
        t = 1000;
        r.tick(t, 20, -30);

        for (int i = 0; i < 200; ++i) {
            t += 1000;
            r.tick(t, 20, -30);
        }

        CHECK(r.view().inst < 0 && !r.view().bars.empty() &&
              r.view().bars.back() < 0);
    }

    {
        // ---- A simple drive: distance, energy, efficiency, sleep ending
        Sim s;
        In d = driving(72, 18.0);

        s.go(In(), 3);
        CHECK(!s.log.tripOpen());

        s.go(d, 2);
        CHECK(!s.log.tripOpen());

        s.go(d, 1);
        CHECK(s.log.tripOpen());

        s.go(d, 600);

        Record c = s.log.currentTrip();
        CHECK(near(c.dist_km, 12.0, 0.25));
        CHECK(near(c.kwh_out, 18.0 * 603 / 3600.0, 0.05));
        CHECK(c.kwh_regen == 0);

        // An extended ordinary stop must not end the trip.
        s.go(In(), 300);
        CHECK(s.log.tripOpen() && s.done.empty());

        // Resuming driving continues the same trip.
        s.go(d, 10);
        CHECK(s.log.tripOpen() && s.done.empty());

        // Sleep ends the trip after 60 continuous seconds.
        In asleep = sleeping();
        s.go(asleep, 61);
        CHECK(!s.log.tripOpen() && s.done.size() == 1);

        const Record& r = s.done[0];
        CHECK(r.kind == Record::TRIP && r.end_reason == "asleep");
        CHECK(near(r.dist_km, 12.2, 0.3));
        CHECK(near(r.kwh_out, 18.0 * 613 / 3600.0, 0.1));
        CHECK(r.kwh_regen == 0);

        CHECK(near(r.mi_per_kwh(),
                   r.dist_km * 0.621371 / r.net_kwh(), 1e-9));
        CHECK(r.mi_per_kwh() > 2.4 && r.mi_per_kwh() < 2.7);
        CHECK(r.max_kph > 71 && r.max_kph < 73);
        CHECK(r.coverage > 0.95 && r.flags == 0);

        {
            // A service restart inside one boot must not reuse an ID.
            Sim s2;
            s2.t = 9000000;
            s2.go(In(), 3);
            s2.go(d, 1);
            s2.go(d, 600);
            In asleep2 = sleeping();
            s2.go(asleep2, 61);

            CHECK(s2.done.size() == 1 &&
                  s2.done[0].id != r.id &&
                  s2.done[0].boot_id == r.boot_id);
        }

        CHECK(r.id.rfind("abcdef01-t", 0) == 0);
        CHECK(r.boot_id == "abcdef0123456789");
        CHECK(r.start_wall_s > 0 && r.end_wall_s > r.start_wall_s);
        CHECK(r.soc_start == 60 && r.odo_start_km == 1000 &&
              r.t_ext_start_c == 15);
    }

    {
        // ---- No OBD adapter: vehicle sensor data is enough for a trip.
        TripLog::Cfg c;
        c.boot_id = "abcdef0123456789";
        TripLog log(c);
        std::vector<Record> done;
        int64_t t = 5000000;
        vehicle::Snapshot v;

        auto step = [&](double mps, double wh, bool awake = true) {
            t += 1000;

            obd::Snapshot o;
            o.now_ms = t;
            o.vehicle_awake = awake;
            o.port_present = true;
            o.adapter_ok = true;
            v.now_ms = t;
            v.speed_mps.set(mps, t);
            v.batt_wh.set(wh, t);
            v.batt_cap_wh.set(93645, t);
            v.batt_pct.set(100.0 * wh / 93645, t);
            v.ext_temp_c.set(13.5, t);

            log.tick(o, &v, 1700000000 + t / 1000);

            auto d = log.drain();
            done.insert(done.end(), d.begin(), d.end());
        };

        for (int i = 0; i < 3; ++i) step(0, 89430);

        for (int i = 0; i < 600; ++i) {
            step(20, 89430 - i * 5.0);
        }

        CHECK(log.tripOpen());

        // Ordinary stopped time does not end the trip.
        for (int i = 0; i < 125; ++i) step(0, 86430, true);
        CHECK(log.tripOpen() && done.empty());

        // Sleep ends the trip after 60 seconds.
        for (int i = 0; i < 61; ++i) step(0, 86430, false);
        CHECK(done.size() == 1);

        const Record& r = done[0];
        CHECK(near(r.dist_km, 12.0, 0.3));
        CHECK(near(r.soc_start, 95.5, 0.1));
        CHECK(near(r.kwh_rem_start, 89.43, 0.05));
        CHECK(near(r.kwh_out, 3.0, 0.1));
        CHECK(r.kwh_regen == 0);
        CHECK(near(r.t_ext_start_c, 13.5, 0.01));
        CHECK(r.coverage < 0.1 && (r.flags & F_LOW_COVERAGE));
    }

    {
        // ---- Regen is counted separately; net = out - regen
        Sim s;
        In up = driving(60, 30.0);
        In down = driving(60, -20.0);

        s.go(up, 100);
        s.go(down, 100);
        s.go(sleeping(), 61);

        CHECK(s.done.size() == 1);

        const Record& r = s.done[0];
        CHECK(near(r.kwh_out, 30.0 * 100 / 3600.0, 0.1));
        CHECK(near(r.kwh_regen, 20.0 * 100 / 3600.0, 0.1));
        CHECK(near(r.net_kwh(), (30.0 - 20.0) * 100 / 3600.0, 0.15));
        CHECK(r.flags == 0);
    }

    {
        // ---- NEW samples only: stale readings are not counted again.
        Sim a;
        In d = driving(72, 36.0);
        d.new_pack = true;
        a.go(d, 3);
        a.go(d, 100);
        Record full = a.log.currentTrip();

        Sim b;
        In stuck = d;
        b.go(d, 3);
        b.go(d, 20);
        stuck.new_pack = false;
        b.go(stuck, 40);
        d.new_pack = true;
        b.go(d, 40);

        Record cut = b.log.currentTrip();

        CHECK(cut.kwh_out < 36.0 * 100 / 3600.0 * 0.75);
        CHECK(cut.coverage < 0.75 && cut.coverage > 0.35);
        CHECK(near(cut.dist_km, full.dist_km * 1.0, 0.25));

        Sim c;
        In nofresh = d;
        nofresh.pack_fresh = false;
        c.go(nofresh, 100);
        CHECK(c.log.currentTrip().kwh_out == 0 &&
              c.log.currentTrip().coverage == 0);

        Sim dup;
        In x = driving(72, 10.0);
        dup.go(x, 5);

        obd::Snapshot snap;
        snap.now_ms = 42;
        snap.vehicle_awake = true;
        dup.log.tick(snap, nullptr, 0);
        dup.log.tick(snap, nullptr, 0);
        CHECK(true);
    }

    {
        // ---- Short moves are not saved, even after a confirmed sleep
        Sim s;
        s.go(driving(20, 5.0), 10);
        s.go(In(), 130);
        CHECK(s.done.empty() && s.log.tripOpen());

        s.go(sleeping(), 61);
        CHECK(s.done.empty() && !s.log.tripOpen());
    }

    {
        // ---- A charge session
        Sim s;
        In plug;
        plug.chg = obd::CHG_READY;
        plug.soc = 50;
        s.go(plug, 20);
        CHECK(!s.log.chargeOpen());

        In chg = plug;
        chg.chg = obd::CHG_CHARGING;
        chg.kw = -30.0;

        s.go(chg, 9);
        CHECK(!s.log.chargeOpen());

        s.go(chg, 2);
        CHECK(s.log.chargeOpen() && !s.log.tripOpen());

        for (int i = 0; i < 1200; ++i) {
            chg.soc = 50 + i * 30.0 / 1200;
            chg.kwh = 70 + i * 0.01;
            s.step(chg);
        }

        Record c = s.log.currentCharge();
        CHECK(near(c.kwh_pack, 30.0 * 1211 / 3600.0, 0.3));
        CHECK(near(c.peak_kw, 30.0, 0.01));
        CHECK(near(c.avg_kw, 30.0, 0.7));
        CHECK(c.soc_start == 50 && c.soc_end > 79 &&
              c.soc_target == 80 && near(c.evse_a_max, 32, 0.01));

        In done = chg;
        done.chg = obd::CHG_DONE;
        done.kw = 0;
        done.soc = 80;
        s.go(done, 25);

        CHECK(!s.log.chargeOpen() && s.done.size() == 1);

        const Record& r = s.done[0];
        CHECK(r.kind == Record::CHARGE && r.end_reason == "complete");
        CHECK(near(r.kwh_pack, 10.1, 0.4));
        CHECK(near(r.charge_s, 1211, 15));
        CHECK(r.flags == 0);
        CHECK(near(r.evse_v_avg, 240, 0.01));
        CHECK(near(r.kwh_by_soc, 12.0, 0.2));
    }

    {
        // ---- Plugged in for a while after it finished, nothing read (the modules asleep): the coverage is of the charging time, so it stays full
        Sim s;
        In chg; chg.chg = obd::CHG_CHARGING; chg.kw = -16.0; chg.soc = 72; chg.soc_target = 80;
        s.go(chg, 600);
        In idle = chg; idle.chg = obd::CHG_READY; idle.kw = 0; idle.soc = 76; idle.pack_fresh = false;   // well below the target: neither the at-target end nor "complete"
        s.go(idle, 240);
        In out; out.soc = 76; out.pack_fresh = false;
        s.go(out, 12);
        CHECK(s.done.size() == 1);
        if (s.done.size() == 1) {
            const Record& r = s.done[0];
            CHECK(r.end_reason == "unplugged" && r.duration_s() > 800 && near(r.charge_s, 600, 10));
            CHECK(r.coverage > 0.97 && !(r.flags & F_LOW_COVERAGE));
        }
        // ... while a stretch without pack power WHILE it charges still lowers it
        Sim g;
        g.go(chg, 300);
        In blind = chg; blind.new_pack = false; g.go(blind, 200);
        g.go(chg, 100);
        CHECK(g.log.currentCharge().coverage < 0.7 && g.log.currentCharge().coverage > 0.55);
    }

    {
        // ---- Unplugged mid-charge; a charge that never held 10 s is nothing
        Sim s;
        In chg;
        chg.chg = obd::CHG_CHARGING;
        chg.kw = -20.0;
        chg.soc = 40;
        chg.soc_target = 90;
        s.go(chg, 300);

        In off;
        off.soc = 45;
        s.go(off, 9);
        CHECK(s.log.chargeOpen());

        s.go(off, 3);
        CHECK(!s.log.chargeOpen() && s.done.size() == 1 &&
              s.done[0].end_reason == "unplugged");

        Sim b;
        In blip = chg;
        b.go(blip, 6);
        b.go(In(), 30);
        CHECK(b.done.empty() && !b.log.chargeOpen());

        Sim c;
        c.go(chg, 100);
        In f = chg;
        f.chg = obd::CHG_FAULT;
        f.kw = 0;
        f.cable = true;
        c.go(f, 40);
        CHECK(c.done.size() == 1 && c.done[0].end_reason == "fault");
    }

    {
        // ---- Ordinary stops do not end a trip; resumed driving stays in the same trip
        Sim s;

        s.go(driving(60, 20.0), 120);
        CHECK(s.log.tripOpen());

        // A long ordinary stop must not end the trip.
        s.go(In(), 300);
        CHECK(s.log.tripOpen() && s.done.empty());

        // Driving again continues the same trip.
        s.go(driving(60, 20.0), 60);
        CHECK(s.log.tripOpen() && s.done.empty());

        // A brief sleep must not end the trip.
        s.go(sleeping(), 30);
        CHECK(s.log.tripOpen() && s.done.empty());

        // Waking resets the sleep timer.
        s.go(In(), 30);
        CHECK(s.log.tripOpen() && s.done.empty());

        // A continuous sleep period ends the trip.
        s.go(sleeping(), 61);
        CHECK(!s.log.tripOpen());
        CHECK(s.done.size() == 1);
        CHECK(s.done[0].end_reason == "asleep");
    }

    {
        // ---- Plugging in while moving ends a trip after 5 seconds
        Sim s;
        s.go(driving(60, 20.0), 120);
        CHECK(s.log.tripOpen());

        In plugged_while_moving = driving(30, 10.0);
        plugged_while_moving.chg = obd::CHG_READY;

        s.go(plugged_while_moving, 5);
        CHECK(s.log.tripOpen() && s.done.empty());

        s.go(plugged_while_moving, 1);
        CHECK(!s.log.tripOpen());
        CHECK(s.done.size() == 1);
        CHECK(s.done[0].end_reason == "plugged");
    }

    {
        // ---- A trip ends when the cable goes in; trip and charge never overlap
        Sim s;
        s.go(driving(60, 20.0), 120);
        CHECK(s.log.tripOpen());

        In p = driving(0, 0);
        p.chg = obd::CHG_READY;
        s.go(p, 6);

        CHECK(!s.log.tripOpen() && s.done.size() == 1 &&
              s.done[0].end_reason == "plugged");

        In chg = p;
        chg.chg = obd::CHG_CHARGING;
        chg.kw = -10;
        s.go(chg, 20);
        CHECK(s.log.chargeOpen() && !s.log.tripOpen());

        Sim a;
        In plugged = driving(60, 20.0);
        plugged.chg = obd::CHG_CHARGING;
        a.go(plugged, 30);
        CHECK(!a.log.tripOpen());

        Sim z;
        z.go(driving(60, 20.0), 120);
        z.go(sleeping(), 61);
        CHECK(z.done.size() == 1 && z.done[0].end_reason == "asleep");
    }

    {
        // ---- Pack sign: backwards numbers are flagged; ev_pack_sign flips them
        Sim s;
        s.go(driving(60, -25.0), 200);
        s.go(sleeping(), 61);

        CHECK(s.done.size() == 1 &&
              (s.done[0].flags & F_SIGN_SUSPECT) &&
              s.done[0].kwh_out < 0.01);

        TripLog::Cfg c;
        c.pack_sign = -1.0;
        Sim f(c);
        f.go(driving(60, -25.0), 200);
        f.go(sleeping(), 61);

        CHECK(f.done.size() == 1 &&
              !(f.done[0].flags & F_SIGN_SUSPECT) &&
              near(f.done[0].kwh_out, 25.0 * 203 / 3600.0, 0.15));

        Sim ch;
        In chg;
        chg.chg = obd::CHG_CHARGING;
        chg.kw = +30.0;
        chg.kwh = 70;
        ch.go(chg, 15);

        for (int i = 0; i < 300; ++i) {
            chg.kwh = 70 + i * 0.05;
            ch.step(chg);
        }

        In off = chg;
        off.chg = obd::CHG_NOT_READY;
        off.kw = 0;
        ch.go(off, 15);

        CHECK(ch.done.size() == 1 &&
              (ch.done[0].flags & F_SIGN_SUSPECT));
    }

    {
        // ---- Odometer cross-check
        Sim s;
        In d = driving(72, 18.0);
        d.odo = 1000;
        s.go(d, 3);

        for (int i = 0; i < 700; ++i) {
            d.odo = 1000 + i * 0.001;
            s.step(d);
        }

        In stop = d;
        stop.speed = 0;
        stop.kw = 0;
        s.go(stop, 130);
        CHECK(s.log.tripOpen());

        In asleep = sleeping();
        asleep.odo = stop.odo;
        s.go(asleep, 61);

        CHECK(s.done.size() == 1 &&
              (s.done[0].flags & F_DIST_MISMATCH));

        Sim ok;
        In e = driving(72, 18.0);
        ok.go(e, 3);

        for (int i = 0; i < 700; ++i) {
            e.odo = 1000 + i * 0.02;
            ok.step(e);
        }

        In stop2 = e;
        stop2.speed = 0;
        stop2.kw = 0;
        ok.go(stop2, 130);
        CHECK(ok.log.tripOpen());

        In asleep2 = sleeping();
        asleep2.odo = stop2.odo;
        ok.go(asleep2, 61);

        CHECK(ok.done.size() == 1 &&
              !(ok.done[0].flags & F_DIST_MISMATCH));
    }

    {
        // ---- GPS track: one point per track_interval_s, only with a fresh fix, capped
        TripLog::Cfg c;
        c.track_interval_s = 2;
        c.max_track_points = 50;
        Sim s(c);
        s.use_veh = true;

        In d = driving(72, 18.0);
        s.go(d, 3);

        for (int i = 0; i < 200; ++i) {
            s.veh.lat.set(37.0 + i * 1e-4, s.t);
            s.veh.lon.set(-122.0, s.t);
            s.veh.alt_m.set(10, s.t);
            s.veh.bearing_deg.set(90, s.t);
            s.step(d);
        }

        CHECK(s.log.tripOpen());
        s.go(sleeping(), 61);
        CHECK(s.done.size() == 1);

        const Record& r = s.done[0];
        CHECK(r.track.size() == 50 && (r.flags & F_TRACK_CUT));
        CHECK(near(r.track[1].t_s - r.track[0].t_s, 2, 1));
        CHECK(near(r.track[0].lat, 37.0, 0.01));
        CHECK(near(r.track[0].kph, 72, 0.5));
        CHECK(near(r.track[0].hdg, 90, 0.5));

        TripLog::Cfg c2;
        c2.track_interval_s = 2;
        Sim nf(c2);
        nf.use_veh = true;
        nf.go(d, 80);
        CHECK(nf.log.tripOpen() && nf.log.currentTrip().track.empty());

        Sim stale(c2);
        stale.use_veh = true;
        stale.veh.lat.set(37, stale.t - 60000);
        stale.veh.lon.set(-122, stale.t - 60000);
        stale.go(d, 80);

        Sim ns(c2);
        ns.use_veh = false;
        ns.go(d, 80);
        CHECK(ns.log.currentTrip().track.empty());
    }

    {
        // ---- Wall clock: nothing is recorded while unknown; once known, trips have real times
        Sim s;
        s.wall = 1700000000;
        s.go(driving(60, 20.0), 300);
        s.go(sleeping(), 61);

        CHECK(s.done.size() == 1 &&
              s.done[0].start_wall_s > 1699999990 &&
              s.done[0].end_wall_s > s.done[0].start_wall_s &&
              !s.done[0].wall_est);

        Sim u;
        u.wall = 0;
        u.go(driving(60, 20.0), 300);
        CHECK(!u.log.tripOpen() && u.done.empty());

        u.wall = 1700001000;
        u.go(driving(60, 20.0), 10);
        CHECK(u.log.tripOpen());

        u.go(driving(60, 20.0), 100);
        u.go(sleeping(), 61);

        CHECK(u.done.size() == 1 &&
              u.done[0].start_wall_s >= 1700001000 - 5 &&
              u.done[0].dist_km > 1.5 &&
              u.done[0].dist_km < 2.2);

        Sim c;
        c.wall = 0;
        In chg;
        chg.chg = obd::CHG_CHARGING;
        chg.kw = -20;
        c.go(chg, 100);
        CHECK(!c.log.chargeOpen());

        c.wall = 1700002000;
        c.go(chg, 15);
        CHECK(c.log.chargeOpen());
    }

    {   // ---- switched off at the end of a drive: the checkpoint says "stopped", the next boot ends the trip as power-off (no power-loss flag)
        Sim s; s.go(driving(60, 15), 120); s.go(driving(0, 0.5), 8);
        CHECK(s.log.tripStanding());
        const std::string ck = s.log.checkpoint();
        CHECK(ck.find("stopped=1\n") != std::string::npos);
        TripLog::Cfg c2; c2.boot_id = "feedface00000000"; TripLog r(c2);
        CHECK(r.restore(ck));
        auto rec = r.drain();
        CHECK(rec.size() == 1 && rec[0].end_reason == "power-off" && !(rec[0].flags & F_POWER_LOSS) && near(rec[0].dist_km, 2.0, 0.05));
        // still rolling when the checkpoint was written: that is a power LOSS, as before
        Sim m; m.go(driving(60, 15), 120);
        CHECK(!m.log.tripStanding() && m.log.checkpoint().find("stopped=1") == std::string::npos);
        TripLog r2(c2); CHECK(r2.restore(m.log.checkpoint()));
        auto rec2 = r2.drain(); CHECK(rec2.size() == 1 && rec2[0].end_reason == "power-loss" && (rec2[0].flags & F_POWER_LOSS));
    }
    {   // ---- the driver's End drive button: the open trip is finished at once as "ended"; driving on starts a new one
        Sim s; s.go(driving(60, 15), 120);
        CHECK(s.log.endTrip(s.wall) && !s.log.tripOpen());
        auto rec = s.log.drain();
        CHECK(rec.size() == 1 && rec[0].end_reason == "ended" && rec[0].flags == 0 && near(rec[0].dist_km, 2.0, 0.05));
        CHECK(!s.log.endTrip(s.wall));                                   // nothing open: nothing to end
        s.go(driving(60, 15), 5);
        CHECK(s.log.tripOpen());
    }
    {
        // ---- Checkpoint / restore: serialize round trip, power-loss recovery
        setlocale(LC_ALL, "de_DE.UTF-8");

        TripLog::Cfg c;
        c.track_interval_s = 2;
        Sim s(c);
        s.use_veh = true;

        In d = driving(72, 18.0);
        s.go(d, 3);

        for (int i = 0; i < 400; ++i) {
            s.veh.lat.set(37.123456 + i * 1e-5, s.t);
            s.veh.lon.set(-122.654321, s.t);
            s.veh.alt_m.set(12.5, s.t);
            s.veh.bearing_deg.set(180, s.t);
            s.step(d);
        }

        const std::string ck = s.log.checkpoint();
        CHECK(!ck.empty() && ck.find("kind=trip") != std::string::npos &&
              ck.find(',') != std::string::npos);

        CHECK(ck.find("dist_km=") != std::string::npos &&
              ck.find("dist_km=5,") == std::string::npos);

        const double dist = s.log.currentTrip().dist_km;
        const double kwh = s.log.currentTrip().kwh_out;

        TripLog::Cfg c2;
        c2.boot_id = "feedface00000000";
        TripLog r(c2);

        CHECK(r.restore(ck));
        auto rec = r.drain();

        CHECK(rec.size() == 1 &&
              rec[0].end_reason == "power-loss" &&
              (rec[0].flags & F_POWER_LOSS) &&
              rec[0].boot_id == "abcdef0123456789");

        CHECK(near(rec[0].dist_km, dist, 1e-6));
        CHECK(near(rec[0].kwh_out, kwh, 1e-6));
        CHECK(rec[0].track.size() >= 150 &&
              rec[0].track.size() <= 210);
        CHECK(near(rec[0].track[0].lat, 37.123456, 1e-6));
        CHECK(near(rec[0].track[0].lon, -122.654321, 1e-6));

        CHECK(!r.restore("garbage\nkind=\n") && r.drain().empty());
        CHECK(!r.restore("[record]\nkind=trip\ndist_km=0.01\n[end]\n") &&
              r.drain().empty());

        Record x = rec[0];
        Record y;
        CHECK(parseRecord(serializeRecord(x), y) &&
              y.id == x.id &&
              near(y.kwh_out, x.kwh_out, 1e-6) &&
              y.track.size() == x.track.size() &&
              y.flags == x.flags);

        Sim chg;
        In cc;
        cc.chg = obd::CHG_CHARGING;
        cc.kw = -20;
        chg.go(cc, 200);

        const std::string cck = chg.log.checkpoint();
        {   // another boot: the charge waits for the truck; driven in between (the odometer moved), it ends as a power loss with what was known before
            Sim r2(c2); r2.t = 20000; r2.wall = chg.wall + 7200; int k = -1;
            CHECK(!r2.log.restore(cck, r2.t, 300000, &k) && k == 1 && r2.log.chargeHeld());
            In moved; moved.odo = 1030; moved.pack_fresh = false; moved.kwh = 40; moved.soc = 30; r2.go(moved, 3);
            CHECK(r2.done.size() == 1);
            if (r2.done.size() == 1) {
                const Record& cr = r2.done[0];
                CHECK(cr.kind == Record::CHARGE && cr.end_reason == "power-loss" && (cr.flags & F_POWER_LOSS) && !(cr.flags & F_FILLED) && cr.kwh_pack > 0.5);
                CHECK(cr.soc_end == chg.log.currentCharge().soc_end && cr.end_wall_s == chg.log.currentCharge().end_wall_s);   // not the readings after the drive
            }
        }
        {   // a clean shutdown keeps an open charge open: flush finishes nothing, the checkpoint still holds it
            Sim f; f.go(cc, 200); f.log.flush(f.wall);
            CHECK(f.log.drain().empty() && f.log.chargeOpen() && f.log.checkpoint().find("kind=charge") != std::string::npos);
        }

        {
            // ---- A service restart (same boot, a moment ago) carries the charge on as the same record
            Sim a;                                                       // the same boot id as chg
            const int64_t gap = 40000;
            a.t = chg.t + gap; a.wall = chg.wall + gap / 1000;
            int n = -1;
            CHECK(!a.log.restore(cck, a.t, 300000, &n) && n == 1 && a.log.chargeOpen() && a.log.drain().empty());
            const Record before = chg.log.currentCharge();
            CHECK(a.log.currentCharge().id == before.id && near(a.log.currentCharge().kwh_pack, before.kwh_pack, 1e-6) && near(a.log.currentCharge().charge_s, before.charge_s, 1e-3));
            a.go(cc, 200);                                               // 200 s more at 20 kW
            In unplug; unplug.chg = obd::CHG_NOT_READY;
            a.go(unplug, 15);
            CHECK(a.done.size() == 1);
            if (a.done.size() == 1) {
                const Record& m = a.done[0];
                CHECK(m.id == before.id && m.start_mono_ms == before.start_mono_ms && m.end_reason == "unplugged" && !(m.flags & F_POWER_LOSS));
                CHECK(near(m.charge_s, before.charge_s + 200, 3));       // the gap is not counted as charging
                CHECK(near(m.kwh_pack, before.kwh_pack + 20.0 * 200 / 3600, 0.08));
                CHECK(m.coverage < 0.95 && m.coverage > 0.8);           // ... and it shows as a gap in the coverage
                CHECK(near(m.evse_v_avg, 240, 0.5) && near(m.evse_a_avg, before.evse_a_avg, 0.5));
            }
            // too long ago (the service was down a while): it waits for the truck, then ends with the readings of that answer
            Sim old; old.t = chg.t + 400000; old.wall = chg.wall + 400; int n2 = -1;
            CHECK(!old.log.restore(cck, old.t, 300000, &n2) && n2 == 1 && old.log.chargeHeld());
            In un2; un2.pack_fresh = false; un2.kwh = 75; un2.soc = 66; old.go(un2, 3);
            CHECK(old.done.size() == 1 && old.done[0].end_reason == "unplugged" && (old.done[0].flags & F_FILLED) && old.done[0].soc_end == 66);
            TripLog other(c2); int n3 = -1;
            CHECK(!other.restore(cck, chg.t + gap, 300000, &n3) && n3 == 1 && other.chargeHeld());
            // a resumed trip keeps its distance and track and adds to them
            Sim d1; d1.go(driving(72, 18.0), 120);
            const std::string tck = d1.log.checkpoint(); const Record tb = d1.log.currentTrip();
            Sim d2; d2.t = d1.t + 30000; d2.wall = d1.wall + 30; int n4 = -1;
            CHECK(!d2.log.restore(tck, d2.t, 300000, &n4) && n4 == 1 && d2.log.tripOpen());
            d2.go(driving(72, 18.0), 120);
            CHECK(d2.log.currentTrip().id == tb.id && near(d2.log.currentTrip().dist_km, tb.dist_km + 2.4, 0.05) && d2.log.currentTrip().kwh_out > tb.kwh_out + 0.5);
        }

        Sim idle;
        idle.go(In(), 10);
        CHECK(idle.log.checkpoint().empty());

        setlocale(LC_ALL, "C");
    }

    {
        // ---- Flush finishes whatever is open
        Sim s;
        s.go(driving(60, 20.0), 200);
        s.log.flush(0);

        auto d = s.log.drain();
        CHECK(d.size() == 1 &&
              d[0].end_reason == "shutdown" &&
              !s.log.tripOpen());
    }

    {
        // ---- Merging consecutive records (canMerge / mergeRecords)
        TripLog::Cfg c;
        c.track_interval_s = 2;
        Sim s(c);
        s.use_veh = true;

        In d = driving(72, 18.0);
        In slow = driving(36, 9.0);

        auto leg = [&](const In& in, int secs, double lat0) {
            for (int i = 0; i < secs; ++i) {
                s.veh.lat.set(lat0 + i * 1e-5, s.t);
                s.veh.lon.set(-122.0, s.t);
                s.step(in);
            }
        };

        s.go(In(), 3);
        leg(d, 300, 37.0);
        s.go(sleeping(), 61);
        CHECK(s.done.size() == 1);

        // A long ordinary stop between drives does not itself close a trip.
        // The first trip has already ended through sleep above.
        s.go(In(), 1800);
        leg(slow, 200, 37.1);
        s.go(sleeping(), 61);
        CHECK(s.done.size() == 2);

        const Record a = s.done[0];
        const Record b = s.done[1];

        CHECK(canMerge(a, b, 14400));
        CHECK(!canMerge(a, b, 600));
        CHECK(!canMerge(a, b, 0));
        CHECK(!canMerge(b, a, 14400));

        const Record m = mergeRecords(a, b);

        CHECK(m.id == a.id);
        CHECK(m.start_wall_s == a.start_wall_s);
        CHECK(m.end_wall_s == b.end_wall_s);
        CHECK(m.end_reason == "asleep");

        CHECK(near(m.dist_km, a.dist_km + b.dist_km, 1e-9));
        CHECK(near(m.kwh_out, a.kwh_out + b.kwh_out, 1e-9));
        CHECK(near(m.max_kph, std::max(a.max_kph, b.max_kph), 1e-9));
        CHECK(near(m.duration_s(), a.duration_s() + b.duration_s(), 1e-6));

        CHECK(m.soc_start == a.soc_start);
        CHECK(m.soc_end == b.soc_end);
        CHECK(m.odo_start_km == a.odo_start_km);
        CHECK(m.odo_end_km == b.odo_end_km);

        CHECK(m.track.size() == a.track.size() + b.track.size());
        CHECK(m.track[a.track.size()].t_s >=
              (int)(b.start_wall_s - a.start_wall_s) - 1);

        CHECK(m.coverage > 0.9 && !(m.flags & F_LOW_COVERAGE));

        s.go(In(), 20000);
        leg(d, 300, 37.2);
        s.go(sleeping(), 61);
        CHECK(s.done.size() == 3);

        CHECK(!canMerge(s.done[1], s.done[2], 14400));
        CHECK(canMerge(s.done[1], s.done[2], 86400));

        Record unknown = a;
        unknown.end_wall_s = 0;
        CHECK(!canMerge(unknown, b, 14400));

        Record ch = a;
        ch.kind = Record::CHARGE;
        CHECK(!canMerge(ch, b, 14400));

        // Charge sessions split by a restart: the numbers add up.
        Sim cs;
        In chg;
        chg.chg = obd::CHG_CHARGING;
        chg.kw = -30;
        chg.soc = 50;
        chg.kwh = 70;

        In off;
        cs.go(chg, 400);
        cs.go(off, 15);                                                  // unplugged (a clean shutdown no longer ends a charge)

        {
            auto d1 = cs.log.drain();
            cs.done.insert(cs.done.end(), d1.begin(), d1.end());
        }

        cs.go(In(), 5);
        chg.soc = 55;
        chg.kwh = 74;
        cs.go(chg, 400);
        cs.go(off, 15);

        {
            auto d2 = cs.log.drain();
            cs.done.insert(cs.done.end(), d2.begin(), d2.end());
        }

        CHECK(cs.done.size() == 2 &&
              canMerge(cs.done[0], cs.done[1], 14400));

        {   // a drive between the two plug-ins (seen on the odometer, even if not recorded) keeps them apart; an unknown reading does not
            Record c0 = cs.done[0], c1 = cs.done[1];
            c0.odo_end_km = 55030; c1.odo_start_km = 55030;
            CHECK(canMerge(c0, c1, 14400));
            c1.odo_start_km = 55042;
            CHECK(!canMerge(c0, c1, 14400));
            c1.odo_start_km = -1;
            CHECK(canMerge(c0, c1, 14400));
        }
        {   // AC and DC are never one charge, in either order; a part of unknown type merges and the known type is kept
            Record ac = cs.done[0], dc = cs.done[1];
            ac.is_dc = 0; dc.is_dc = 1;
            CHECK(!canMerge(ac, dc, 14400));
            Record ac2 = cs.done[1]; ac2.is_dc = 0;
            Record dc0 = cs.done[0]; dc0.is_dc = 1;
            CHECK(!canMerge(dc0, ac2, 14400));
            CHECK(canMerge(ac, ac2, 14400));
            Record dc2 = cs.done[1]; dc2.is_dc = 1;
            CHECK(canMerge(dc0, dc2, 14400));
            Record unk = cs.done[1]; unk.is_dc = -1;
            CHECK(canMerge(ac, unk, 14400) && mergeRecords(ac, unk).is_dc == 0);
            CHECK(canMerge(dc0, unk, 14400) && mergeRecords(dc0, unk).is_dc == 1);
        }

        const Record cm = mergeRecords(cs.done[0], cs.done[1]);

        CHECK(near(cm.kwh_pack,
                   cs.done[0].kwh_pack + cs.done[1].kwh_pack, 1e-9));
        CHECK(near(cm.charge_s,
                   cs.done[0].charge_s + cs.done[1].charge_s, 1e-9));
        CHECK(cm.soc_start == 50);
        CHECK(cm.soc_end == cs.done[1].soc_end);
        CHECK(near(cm.avg_kw, cm.kwh_pack / (cm.charge_s / 3600.0), 1e-9));
        CHECK(near(cm.peak_kw, 30, 0.01));
        CHECK(cm.flags == (cs.done[0].flags | cs.done[1].flags));
    }

    {   // Trip A / Trip B: sum finished trips until reset by hand; a reset mid-trip counts only the rest; no double counting; text round trip
        auto mk = [](const char* id, double km, double out, double regen, double s) {
            Record r; r.kind = Record::TRIP; r.id = id; r.dist_km = km; r.kwh_out = out; r.kwh_regen = regen; r.start_mono_ms = 1000; r.end_mono_ms = 1000 + (int64_t)(s * 1000); return r; };
        TripCounters c;
        int n = -1; Record a = c.view(0, nullptr, &n);
        CHECK(a.id == "@A" && a.end_reason == "counter" && a.dist_km == 0 && n == 0 && a.start_wall_s == 0 && TripCounters::isViewId(a.id) && !TripCounters::isViewId("b1-t5"));
        CHECK(c.add(mk("t1", 10, 3, 0.5, 600)) && c.add(mk("t2", 20, 5, 1, 1200)));
        CHECK(!c.add(mk("t2", 20, 5, 1, 1200)));                                       // the same trip again (power-loss replay): ignored
        Record ch; ch.kind = Record::CHARGE; ch.id = "c1"; ch.kwh_pack = 30; CHECK(!c.add(ch));   // charges are not counted
        a = c.view(0, nullptr, &n); Record b = c.view(1, nullptr);
        CHECK(near(a.dist_km, 30, 1e-9) && near(a.kwh_out, 8, 1e-9) && near(a.kwh_regen, 1.5, 1e-9) && near(a.duration_s(), 1800, 1e-6) && n == 2 && near(b.dist_km, 30, 1e-9));
        CHECK(a.mi_per_kwh() > 0 && near(a.mi_per_kwh(), 30 * 0.621371 / 6.5, 1e-9));
        // the live trip is added to the view while it is open
        Record live = mk("t3", 4, 1, 0, 300);
        a = c.view(0, &live, &n); CHECK(near(a.dist_km, 34, 1e-9) && n == 3);
        // reset A during t3: A counts only what t3 adds after the reset; B is untouched
        c.reset(0, 1766000000, &live);
        a = c.view(0, &live, &n); CHECK(near(a.dist_km, 0, 1e-9) && n == 1 && a.start_wall_s == 1766000000 && c.counter(0).reset_ever);
        live = mk("t3", 9, 2.5, 0.2, 700);
        a = c.view(0, &live); CHECK(near(a.dist_km, 5, 1e-9) && near(a.kwh_out, 1.5, 1e-9) && near(a.kwh_regen, 0.2, 1e-9) && near(a.duration_s(), 400, 1e-6));
        b = c.view(1, &live); CHECK(near(b.dist_km, 39, 1e-9));
        // round trip through the text form while the baseline is pending (the power-loss case: the bridge restarts, t3 comes back as a recovered record)
        TripCounters c2; CHECK(c2.parse(c.serialize()));
        CHECK(c2.serialize() == c.serialize() && c2.counter(0).base_id == "t3");
        CHECK(c2.add(live));
        a = c2.view(0, nullptr, &n); CHECK(near(a.dist_km, 5, 1e-9) && n == 1 && c2.counter(0).base_id.empty());
        b = c2.view(1, nullptr, &n); CHECK(near(b.dist_km, 39, 1e-9) && n == 3);
        CHECK(!c2.add(mk("t1", 10, 3, 0.5, 600)));                                    // still remembered after the round trip
        // reset with nothing open; the reset before the clock was set keeps no date
        c2.reset(1, 0, nullptr); b = c2.view(1, nullptr, &n); CHECK(b.dist_km == 0 && n == 0 && b.start_wall_s == 0 && c2.counter(1).reset_ever);
        CHECK(c2.add(mk("t4", 2, 0.5, 0, 120))); b = c2.view(1, nullptr, &n); CHECK(near(b.dist_km, 2, 1e-9) && n == 1);
        TripCounters c3; CHECK(!c3.parse("") && !c3.parse("garbage\n"));
        // only the last few ids are kept
        TripCounters c4; for (int i = 0; i < 40; ++i) c4.add(mk(("x" + std::to_string(i)).c_str(), 1, 0.3, 0, 60));
        CHECK(c4.view(0, nullptr, &n).dist_km > 39.9 && n == 40 && c4.add(mk("x0", 1, 0.3, 0, 60)) && !c4.add(mk("x39", 1, 0.3, 0, 60)));
    }


    {   // ---- trip detail: moving / stopped time and energy, time at 60+ mph, peaks, the coldest pack, the health readings, the truck's range, climb and descent
        Sim s; s.use_veh = true;
        double alt = 100;
        auto stepv = [&](const In& in, int secs, double climb_per_s, double range_km) {
            for (int i = 0; i < secs; ++i) {
                alt += climb_per_s;
                s.veh.alt_m.set(alt, s.t); s.veh.range_m.set(range_km * 1000.0, s.t); s.veh.speed_mps.set(in.speed, s.t);
                s.step(in);
            }
        };
        In d = driving(72, 20); d.cell_min = 3.70; d.cell_avg = 3.71; d.spread = 0.5; d.lv = 13.9; d.tpack = 20; d.text = 10;
        stepv(d, 300, 0.2, 300);                                         // 300 s at 45 mph, climbing 60 m
        In st = d; st.speed = 0; st.kw = 3; st.text = 20; st.lv = 13.2;
        stepv(st, 120, 0, 299);                                          // 2 min standing with the heat on
        In fast = driving(110, 40); fast.cell_min = 3.60; fast.cell_avg = 3.64; fast.spread = 0.7; fast.lv = 14.1; fast.tpack = 18; fast.text = 10;
        stepv(fast, 100, -0.5, 290);                                     // 100 s at 68 mph, 50 m down
        In rg = fast; rg.kw = -50; stepv(rg, 10, 0, 290);               // a regen burst
        s.go(sleeping(), 70);
        CHECK(s.done.size() == 1);
        if (!s.done.empty()) {
            const Record& r = s.done[0];
            CHECK(near(r.moving_s, 410, 5) && near(r.fast_s, 110, 3));
            CHECK(near(r.kwh_stopped, 3.0 * 120 / 3600, 0.01));
            CHECK(near(r.peak_kw, 40, 0.01) && near(r.peak_regen_kw, 50, 0.01));
            CHECK(near(r.t_pack_min_c, 18, 1e-9) && near(r.t_pack_start_c, 20, 1e-9));
            CHECK(near(r.t_ext_avg_c, (10.0 * 297 + 20.0 * 120 + 10.0 * 110 + 15.0 * 61) / 588, 0.3));   // (the 60 s asleep before the trip ends read 15 C)
            CHECK(near(r.cell_v_min, 3.60, 1e-9) && near(r.cell_delta_max_mv, 40, 0.01) && near(r.soc_spread_end, 0.7, 1e-9) && near(r.lv_v_min, 13.2, 1e-9));
            CHECK(near(r.range_start_km, 300, 1e-9) && near(r.range_end_km, 290, 1e-9));
            CHECK(near(r.climb_m, 60, 6) && near(r.descent_m, 50, 6));
            // the checkpoint keeps all of it
            Record back; CHECK(parseRecord(serializeRecord(r), back) && near(back.moving_s, r.moving_s, 1e-6) && near(back.climb_m, r.climb_m, 1e-6) && near(back.lv_v_min, 13.2, 1e-9) && back.place == -1);
            // two parts merged: sums, the lowest, the first start and the last end
            Record m = mergeRecords(r, r);
            CHECK(near(m.moving_s, 2 * r.moving_s, 1e-6) && near(m.climb_m, 2 * r.climb_m, 1e-6) && near(m.kwh_stopped, 2 * r.kwh_stopped, 1e-9) && near(m.cell_v_min, 3.60, 1e-9) && near(m.range_end_km, 290, 1e-9));
        }
    }
    {   // ---- a trip with no truck sensor data and no health readings: those stay unknown, never 0
        Sim s; s.go(driving(50, 15), 200); s.go(sleeping(), 70);
        CHECK(s.done.size() == 1 && s.done[0].climb_m == -1 && s.done[0].range_start_km == -1 && s.done[0].cell_v_min == -1 && s.done[0].lv_v_min == -1);
    }
    {   // ---- AC charge on both onboard chargers at home: energy from the wall, average amps, the station's offer, time to the target
        TripLog::Cfg c; c.places = {{1, 37.0, -122.0, 150}};
        Sim s(c); s.use_veh = true; s.veh.lat.set(37.0005, s.t); s.veh.lon.set(-122.0, s.t);        // ~55 m from home
        In ch; ch.chg = obd::CHG_CHARGING; ch.kw = -17; ch.evse_v = 240; ch.evse_a = 40; ch.evse_a2 = 40; ch.pilot = 80; ch.soc = 79; ch.soc_target = 80;
        ch.dc = 5;                                                       // 489E is not 0 on AC either (2026-12-22): AC input must still win
        for (int i = 0; i < 600; ++i) { s.veh.lat.set(37.0005, s.t); s.veh.lon.set(-122.0, s.t); if (i == 400) ch.soc = 80; s.step(ch); }
        In un; un.chg = obd::CHG_NOT_READY; un.pack_fresh = false; s.go(un, 15);
        CHECK(s.done.size() == 1);
        if (!s.done.empty()) {
            const Record& r = s.done[0];
            CHECK(r.is_dc == 0 && r.chargers == 2 && r.place == 1);
            CHECK(near(r.kwh_wall, 240.0 * 80 * 600 / 3.6e6, 0.15) && near(r.evse_a_avg, 80, 0.01) && near(r.evse_offer_a, 48, 0.01));
            CHECK(near(r.target_reached_s, 400, 12) && r.taper_soc == -1 && near(r.evse_a_max, 80, 1e-9));
        }
    }
    {   // ---- DC fast charge away from home: DC, no wall energy, the SOC where the power tapered
        TripLog::Cfg c; c.places = {{1, 37.0, -122.0, 150}};
        Sim s(c); s.use_veh = true;
        In ch; ch.chg = obd::CHG_CHARGING; ch.kw = -150; ch.dc = 1; ch.evse_v = 0; ch.evse_a = 0; ch.soc = 30; ch.soc_target = 90;
        for (int i = 0; i < 300; ++i) { s.veh.lat.set(38.0, s.t); s.veh.lon.set(-121.0, s.t); ch.soc = 30 + i * 0.1; if (i >= 200) ch.kw = -100; s.step(ch); }
        In un; un.chg = obd::CHG_NOT_READY; un.pack_fresh = false; s.go(un, 15);
        CHECK(s.done.size() == 1);
        if (!s.done.empty()) {
            const Record& r = s.done[0];
            CHECK(r.is_dc == 1 && r.place == 0 && r.kwh_wall == -1 && r.chargers == 0 && r.target_reached_s == -1);
            CHECK(near(r.taper_soc, 30 + 230 * 0.1, 0.25));                // 30 s after the drop at 200 s
            CHECK(r.kwh_req == -1 && r.kwh_dcdc == -1 && r.kwh_cool == -1);  // not read: unknown, not zero
            CHECK(!r.curve.empty() && r.curve[0].ac_kw < 0);                // ... and on the curve
        }
    }
    {   // ---- DC: the inlet's pin temperature (the warmer DC pin; the AC coupler is not the one in use) and the pack's limit at each curve point
        Sim s;
        In ch; ch.chg = obd::CHG_CHARGING; ch.kw = -150; ch.dc = 1; ch.evse_v = 0; ch.evse_a = 0; ch.soc = 20; ch.pin_ac = 10; ch.lim = 180;
        for (int i = 0; i < 300; ++i) { ch.pin1 = 30 + i * 0.1; ch.pin3 = 28 + i * 0.1; if (i >= 200) { ch.lim = 90; ch.kw = -88; } s.step(ch); }
        In un; un.chg = obd::CHG_NOT_READY; un.pack_fresh = false; s.go(un, 15);
        CHECK(s.done.size() == 1);
        if (!s.done.empty()) {
            const Record& r = s.done[0];
            CHECK(r.is_dc == 1 && near(r.pin_max_c, 30 + 299 * 0.1, 0.11) && r.curve.size() >= 9);
            if (r.curve.size() >= 9) {
                const CurvePoint& a = r.curve[0]; const CurvePoint& b = r.curve[6];                     // ~30 s and ~210 s in (the limit dropped at 200 s)
                CHECK(a.pin_c > 30 && a.pin_c < 36 && b.pin_c > a.pin_c + 15 && near(a.lim_kw, 180, 1e-9) && near(b.lim_kw, 90, 1e-9));
            }
            Record back; CHECK(parseRecord(serializeRecord(r), back) && back.curve.size() == r.curve.size() && near(back.curve[0].pin_c, r.curve[0].pin_c, 0.06) && near(back.pin_max_c, r.pin_max_c, 1e-6));
            Record o12; CHECK(parseRecord("kind=charge\nq=10,20.000,60.0,0.0556,0,-1.0,-100000000.0,15.0,5.000,1.000,0.000,21.0\n", o12) && o12.curve.size() == 1 && o12.curve[0].pin_c < -900 && o12.curve[0].lim_kw < 0);   // a 12-field checkpoint
        }
        {   // AC: the AC coupler
            Sim a; In ac; ac.chg = obd::CHG_CHARGING; ac.kw = -11; ac.pin_ac = 35; ac.pin1 = 12; ac.pin3 = 12;
            a.go(ac, 120); In u2; u2.chg = obd::CHG_NOT_READY; u2.pack_fresh = false; a.go(u2, 15);
            CHECK(a.done.size() == 1 && a.done[0].is_dc == 0 && near(a.done[0].pin_max_c, 35, 1e-9) && !a.done[0].curve.empty() && near(a.done[0].curve[0].pin_c, 35, 1e-9));
        }
    }
    {   // ---- DC: the energy asked of the station and the DC/DC's, the pieces of what the station sent
        Sim s;
        In ch; ch.chg = obd::CHG_CHARGING; ch.kw = -100; ch.dc = 1; ch.evse_v = 0; ch.evse_a = 0; ch.soc = 30;
        ch.a_req = 300; ch.pack_v = 400; ch.dcdc_a = 50; ch.lv = 14; ch.heater = 3; ch.comp = 8.5;   // the battery chilled: 99AB 8.5 A = 5.24 pack A at 400 V
        s.go(ch, 360);
        In un; un.chg = obd::CHG_NOT_READY; un.pack_fresh = false; s.go(un, 15);
        CHECK(s.done.size() == 1);
        if (!s.done.empty()) {
            const Record& r = s.done[0];
            CHECK(r.is_dc == 1 && near(r.kwh_req, 120.0 * 360 / 3600, 0.4) && near(r.kwh_dcdc, 0.7 * 360 / 3600, 0.01) && near(r.kwh_heater, 3.0 * 360 / 3600, 0.02));
            CHECK(near(r.kwh_cool, 5.24 * 0.4 * 360 / 3600, 0.01));
            Record b = r; const Record m = mergeRecords(r, b);
            CHECK(near(m.kwh_req, 2 * r.kwh_req, 1e-9) && near(m.kwh_dcdc, 2 * r.kwh_dcdc, 1e-9) && near(m.kwh_cool, 2 * r.kwh_cool, 1e-9));
            Record back; CHECK(parseRecord(serializeRecord(r), back) && near(back.kwh_req, r.kwh_req, 1e-6) && near(back.kwh_dcdc, r.kwh_dcdc, 1e-6) && near(back.kwh_cool, r.kwh_cool, 1e-6));
            CHECK(r.pin_max_c == -999 && !r.curve.empty() && r.curve[0].pin_c < -900 && r.curve[0].lim_kw < 0);   // the pins not read: unknown
            // each curve point: the A/C compressor's and the heater's average power over its interval
            bool ac = !r.curve.empty(); for (const CurvePoint& p : r.curve) ac = ac && near(p.ac_kw, 5.24 * 0.4, 0.01) && near(p.heater_kw, 3.0, 0.01); CHECK(ac);
            CHECK(!back.curve.empty() && near(back.curve[0].ac_kw, r.curve[0].ac_kw, 0.001));
            // ... and the 12 V battery's voltage at each point, through the checkpoint; a checkpoint from before it has none
            bool lv = r.curve.size() > 2; for (size_t i = 0; i + 1 < r.curve.size(); ++i) lv = lv && near(r.curve[i].lv_v, 14.0, 1e-9); CHECK(lv);   // the last point, after the unplug, may find the reading stale: unknown
            CHECK(!back.curve.empty() && near(back.curve[0].lv_v, 14.0, 0.005));
            Record o15; CHECK(parseRecord("kind=charge\nq=10,20.000,60.0,0.0556,0,-1.0,-100000000.0,15.0,5.000,1.000,0.000,21.0,40.0,150.0,2.000\n", o15) && o15.curve.size() == 1 && o15.curve[0].lv_v < 0 && near(o15.curve[0].ac_kw, 2, 1e-9));   // a 15-field checkpoint
            Record o14; CHECK(parseRecord("kind=charge\nq=10,20.000,60.0,0.0556,0,-1.0,-100000000.0,15.0,5.000,1.000,0.000,21.0,40.0,150.0\n", o14) && o14.curve.size() == 1 && o14.curve[0].ac_kw < 0 && near(o14.curve[0].lim_kw, 150, 1e-9));   // a 14-field checkpoint
        }
    }
    {   // ---- no home configured: a charge's place stays unknown
        Sim s; s.use_veh = true; s.veh.lat.set(37.0, s.t); s.veh.lon.set(-122.0, s.t);
        In ch; ch.chg = obd::CHG_CHARGING; ch.kw = -7; for (int i = 0; i < 120; ++i) { s.veh.lat.set(37.0, s.t); s.veh.lon.set(-122.0, s.t); s.step(ch); }
        In un; un.chg = obd::CHG_NOT_READY; un.pack_fresh = false; s.go(un, 15);
        CHECK(s.done.size() == 1 && s.done[0].place == -1);
    }
    {   // ---- home and work: a charge at work is work; where the two circles overlap, the nearer one; only work set and elsewhere = away
        auto place = [](TripLog::Cfg c, double lat, double lon) {
            Sim s(c); s.use_veh = true;
            In ch; ch.chg = obd::CHG_CHARGING; ch.kw = -7;
            for (int i = 0; i < 120; ++i) { s.veh.lat.set(lat, s.t); s.veh.lon.set(lon, s.t); s.step(ch); }
            In un; un.chg = obd::CHG_NOT_READY; un.pack_fresh = false; s.go(un, 15);
            return s.done.size() == 1 ? s.done[0].place * 10 + std::max(0.0, s.done[0].place_n) : -9.0;   // e.g. 12 = the second home, 21 = work
        };
        TripLog::Cfg c; c.places = {{1, 37.0, -122.0, 150}, {2, 37.1, -122.1, 300}, {1, 36.0, -121.0, 150}};   // two homes and work
        CHECK(place(c, 37.1010, -122.1) == 21);                          // ~110 m from work
        CHECK(place(c, 37.0002, -122.0) == 11);
        CHECK(place(c, 36.0003, -121.0) == 12);                         // the second home                          // ~22 m from home
        CHECK(place(c, 37.5, -122.5) == 0);                             // neither
        TripLog::Cfg o; o.places = {{1, 37.0, -122.0, 500}, {2, 37.004, -122.0, 500}};   // ~445 m apart: they overlap
        CHECK(place(o, 37.0035, -122.0) == 21 && place(o, 37.0010, -122.0) == 11);
        TripLog::Cfg w; w.places = {{2, 37.1, -122.1, 150}};
        CHECK(place(w, 37.1, -122.1) == 21 && place(w, 37.0, -122.0) == 0);
        Record m1, m2; m1.kind = m2.kind = Record::CHARGE; m1.place = -1; m2.place = 1; m2.place_n = 2; CHECK(mergeRecords(m1, m2).place == 1 && mergeRecords(m1, m2).place_n == 2);
    }
    {   // ---- parked and switched off, then charging with no position from Sync (it is asleep): the place where it was parked, if the odometer has not moved
        TripLog::Cfg c; c.places = {{1, 37.0, -122.0, 150}, {1, 36.0, -121.0, 150}};   // two homes
        Sim d(c); d.use_veh = true;
        In dr = driving(30, 10); dr.odo = 2000;
        for (int i = 0; i < 60; ++i) { d.veh.lat.set(36.0003, d.t); d.veh.lon.set(-121.0, d.t); d.step(dr); }
        In st; st.odo = 2000.4; for (int i = 0; i < 10; ++i) { d.veh.lat.set(36.0003, d.t); d.veh.lon.set(-121.0, d.t); d.step(st); }
        const std::string ck = d.log.checkpoint();
        CHECK(ck.find("lastpos=36.000300,-121.000000,2000.40") != std::string::npos);
        auto charge_after = [&](double odo) {                          // the Pi starts again with the truck: no position at all, only the checkpoint
            Sim s(c); s.use_veh = true; s.log.restore(ck, s.t, 0, nullptr);
            In ch; ch.chg = obd::CHG_CHARGING; ch.kw = -7; ch.odo = odo; s.go(ch, 120);
            In un; un.chg = obd::CHG_NOT_READY; un.pack_fresh = false; un.odo = odo; s.go(un, 15);
            for (const Record& q : s.done) if (q.kind == Record::CHARGE) return q;   // (the drive that was open when the power went is finished first, as power-off)
            return Record();
        };
        Record r = charge_after(2000.4);
        CHECK(r.kind == Record::CHARGE && r.place == 1 && r.place_n == 2 && near(r.lat, 36.0003, 1e-6));   // the second home
        r = charge_after(2012);                                        // driven since: not where it was parked
        CHECK(r.kind == Record::CHARGE && r.place == -1 && r.lat < -900);
    }

    {   // ---- the truck goes quiet during a charge (about 15 min after lock): the charge is held, then carried on or finished from the next readings
        auto charging = [](double kwh) { In c; c.chg = obd::CHG_CHARGING; c.kw = -10; c.kwh = kwh; c.soc = 60; return c; };
        auto quiet = [](double kwh) { In q; q.awake = false; q.pack_fresh = false; q.cable = true; q.kwh = kwh; q.soc = 60; return q; };   // (the sim still hands in readings: the last ones; no "charging")
        {   // still charging when it answers: one charge, the quiet stretch from the energy reading
            Sim s; s.go(charging(70), 120); s.go(quiet(70), 900);
            CHECK(s.done.empty() && s.log.chargeOpen() && s.log.chargeHeld());
            CHECK(s.log.checkpoint().find("held=") != std::string::npos);
            s.log.flush(s.wall); CHECK(s.log.drain().empty() && s.log.chargeHeld());          // a clean restart keeps it waiting
            In w = charging(75); w.soc = 64; s.go(w, 30);
            CHECK(s.done.empty() && s.log.chargeOpen() && !s.log.chargeHeld());
            In un; un.pack_fresh = false; un.kwh = 75.3; s.go(un, 15);
            CHECK(s.done.size() == 1);
            if (s.done.size() == 1) {
                const Record& r = s.done[0];
                CHECK(r.end_reason == "unplugged" && (r.flags & F_FILLED));
                CHECK(near(r.kwh_pack, 10.0 * 150 / 3600.0 + 5.0, 0.15));                     // measured on both sides of the gap, plus the 5 kWh the reading rose by
                CHECK(near(r.charge_s, 150, 3));                                               // the quiet stretch is not counted as measured charging time
                CHECK(r.kwh_rem_end > 75.0);
            }
        }
        {   // finished while quiet: ended at the first answer, with the end values read then
            Sim s; s.go(charging(70), 120); s.go(quiet(70), 900);
            const int64_t wake_wall = s.wall + 1;
            In un; un.pack_fresh = false; un.kwh = 78; un.soc = 70; s.go(un, 3);
            CHECK(s.done.size() == 1);
            if (s.done.size() == 1) {
                const Record& r = s.done[0];
                CHECK(r.end_reason == "unplugged" && (r.flags & F_FILLED));
                CHECK(near(r.kwh_pack, 10.0 * 120 / 3600.0 + 8.0, 0.15) && r.soc_end == 70 && r.kwh_rem_end == 78);
                CHECK(r.end_wall_s == wake_wall);
            }
        }
        {   // the target reached while quiet: "complete"
            Sim s; s.go(charging(70), 120); s.go(quiet(70), 900);
            In d; d.chg = obd::CHG_DONE; d.pack_fresh = false; d.kwh = 90; d.soc = 80; s.go(d, 3);
            CHECK(s.done.size() == 1 && s.done[0].end_reason == "complete");
        }
        {   // at the target: the battery % reached the charge target and charging stopped for 60 s -> "complete", ended when it stopped charging
            Sim s; In c = charging(70); c.soc = 79.5; c.soc_target = 80; s.go(c, 300);
            In d; d.chg = obd::CHG_READY; d.cable = true; d.kw = 0; d.soc = 80; d.soc_target = 80; d.evse_a = 0; s.go(d, 59);
            CHECK(s.done.empty() && s.log.chargeOpen());
            const int64_t stop_wall = s.wall - 59;
            s.go(d, 3);
            CHECK(s.done.size() == 1 && !s.log.chargeOpen());
            if (s.done.size() == 1) { const Record& r = s.done[0]; CHECK(r.end_reason == "complete" && r.session == 0 && std::llabs(r.end_wall_s - stop_wall) <= 1 && near(r.charge_s, 300, 3)); }
            // ... then the truck warms the pack from the station, plugged in and not charging: a conditioning session of its own
            In e = d; e.evse_a = 20; e.thermal = obd::THM_HEAT; e.heater = 4.5; s.go(e, 29);
            CHECK(!s.log.condOpen()); s.go(e, 2); CHECK(s.log.condOpen() && !s.log.chargeOpen());
            s.go(e, 600);
            CHECK(s.log.checkpoint().find("session=1") != std::string::npos);
            In f = d; f.thermal = 0; f.heater = 0; s.go(f, 299); CHECK(s.log.condOpen());
            s.go(f, 2); CHECK(!s.log.condOpen() && s.done.size() == 2);
            if (s.done.size() == 2) {
                const Record& k = s.done[1];
                CHECK(k.kind == Record::CHARGE && k.session == 1 && k.end_reason == "done" && k.id.find("-p") != std::string::npos);
                CHECK(near(k.kwh_wall, 240.0 * 20 / 1000 * 600 / 3600, 0.02) && near(k.kwh_heater, 4.5 * 600 / 3600, 0.02) && near(k.heat_s, 600, 3));
                CHECK(near(k.duration_s(), 630, 3));                                                   // from the start of the 30 s candidate to the last draw
                Record a = s.done[0]; a.start_wall_s = 1; a.end_wall_s = 2; Record b = k; b.start_wall_s = 3;
                CHECK(!canMerge(a, b, 14400));                                                         // never merged with the charge before it
                Record b2 = k; b2.start_wall_s = k.end_wall_s + 60; Record a2 = k; CHECK(canMerge(a2, b2, 14400));   // two conditioning sessions do merge
            }
        }
        {   // conditioning ends when charging starts again (a charge record takes over), and when unplugged
            Sim s; In d; d.chg = obd::CHG_READY; d.cable = true; d.evse_a = 20; d.heater = 4.5; s.go(d, 300);
            CHECK(s.log.condOpen() && !s.log.chargeOpen());
            s.go(charging(70), 15);
            CHECK(!s.log.condOpen() && s.log.chargeOpen() && s.done.size() == 1 && s.done[0].end_reason == "charging" && s.done[0].session == 1);
            Sim u; u.go(d, 300); In un; un.evse_a = 0; u.go(un, 12);
            CHECK(!u.log.condOpen() && u.done.size() == 1 && u.done[0].end_reason == "unplugged");
            Sim q; q.go(d, 45); In w = d; w.evse_a = 0; w.heater = 0; q.go(w, 310);                    // too little to keep (under 2 min of drawing... and little energy)
            CHECK(!q.log.condOpen());
        }
        {   // the "close" command (aa-bridge-close): an open charge is finished at once as "closed"; a held one ends when the truck went quiet; at its target "complete"
            Sim s; s.go(charging(70), 300);
            CHECK(s.log.endCharge(s.wall) && !s.log.chargeOpen());
            auto rec = s.log.drain(); CHECK(rec.size() == 1 && rec[0].end_reason == "closed" && near(rec[0].kwh_pack, 10.0 * 300 / 3600.0, 0.1));
            CHECK(!s.log.endCharge(s.wall));                                                   // nothing open: nothing to close
            Sim q; q.go(charging(70), 120); q.go(quiet(70), 900);
            const int64_t quiet_end = q.log.currentCharge().end_wall_s;
            CHECK(q.log.chargeHeld() && q.log.endCharge(q.wall) && !q.log.chargeOpen() && !q.log.chargeHeld());
            rec = q.log.drain(); CHECK(rec.size() == 1 && rec[0].end_reason == "closed" && rec[0].end_wall_s == quiet_end && rec[0].end_wall_s < q.wall - 800);
            Sim t; In c = charging(70); c.soc = 80; c.soc_target = 80; t.go(c, 120);
            CHECK(t.log.endCharge(t.wall)); rec = t.log.drain(); CHECK(rec.size() == 1 && rec[0].end_reason == "complete");
            Sim w; w.go(charging(70), 300); In st; st.chg = obd::CHG_READY; st.cable = true; st.kw = 0; st.soc = 60; st.evse_a = 0; w.go(st, 120);   // stopped 2 min ago, target not reached
            const int64_t w_stop = w.wall - 120;
            CHECK(w.log.endCharge(w.wall)); rec = w.log.drain(); CHECK(rec.size() == 1 && rec[0].end_reason == "closed" && std::llabs(rec[0].end_wall_s - w_stop) <= 1);
        }
        {   // the Pi lost power while the truck was quiet: the next boot waits for the truck's answer, then finishes it on the wall clock
            Sim s; s.go(charging(70), 120); s.go(quiet(70), 900);
            const std::string ck = s.log.checkpoint();
            const int64_t start_wall = s.log.currentCharge().start_wall_s;
            TripLog::Cfg c2; c2.boot_id = "fedcba9876543210"; Sim n(c2); n.wall = s.wall + 3600; n.t = 20000;
            int k = 0;
            CHECK(!n.log.restore(ck, n.t, 300000, &k) && k == 1 && n.log.chargeHeld() && n.log.drain().empty());
            In q = quiet(70); n.go(q, 30); CHECK(n.done.empty());                              // asleep after the boot: still waiting
            In un; un.pack_fresh = false; un.kwh = 82; un.soc = 72; n.go(un, 3);
            CHECK(n.done.size() == 1);
            if (n.done.size() == 1) {
                const Record& r = n.done[0];
                CHECK(r.end_reason == "unplugged" && (r.flags & F_FILLED) && !(r.flags & F_POWER_LOSS));
                CHECK(near(r.kwh_pack, 10.0 * 120 / 3600.0 + 12.0, 0.15) && r.soc_end == 72);
                CHECK(r.end_wall_s > s.wall + 3600 && near(r.duration_s(), (double)(r.end_wall_s - start_wall), 1.0));
                CHECK(r.id == s.log.currentCharge().id);
            }
        }
        {   // nothing new when it answers (no fresh reading within 60 s): the old end, as before
            Sim s; s.go(charging(70), 120); s.go(quiet(70), 900);
            In w; w.awake = true; w.pack_fresh = false; w.chg = obd::CHG_CHARGING; w.kwh = 70;
            // the sim always hands in fresh readings, so this case is the old-boot one without a clock: it waits, then gives up after 60 s
            const std::string ck = s.log.checkpoint();
            TripLog::Cfg c2; c2.boot_id = "fedcba9876543210"; Sim n(c2); n.wall = 0; n.t = 20000;
            int k = 0; n.log.restore(ck, n.t, 300000, &k);
            n.go(w, 59); CHECK(n.done.empty());
            n.go(w, 3); CHECK(n.done.size() == 1 && n.done[0].end_reason == "power-loss" && (n.done[0].flags & F_POWER_LOSS));
        }
        {   // the truck says done and the relay cuts the Pi within seconds (the DC/DC stops with the charge): the checkpoint says "ended", the next boot finishes it
            // as complete at that moment, without waiting for the truck
            Sim f; f.go(charging(70), 60); CHECK(!f.log.chargeNearEnd());                  // 60 % of 80 %: the usual 30 s checkpoint
            Sim s; In c = charging(70); c.soc_target = 70; c.soc = 69; s.go(c, 120);
            CHECK(s.log.chargeNearEnd() && !s.log.chargeEnded());                           // within 1.5 % of the target: every 5 s
            In d; d.chg = obd::CHG_DONE; d.kw = 0; d.soc = 70; d.soc_target = 70; d.kwh = 71; d.evse_a = 0;
            const int64_t done_wall = s.wall + 1; s.go(d, 3);
            CHECK(s.done.empty() && s.log.chargeEnded() && s.log.chargeNearEnd());           // not yet confirmed (20 s), but marked
            const std::string ck = s.log.checkpoint(); CHECK(ck.find("\nended=") != std::string::npos);
            TripLog::Cfg c2; c2.boot_id = "fedcba9876543210"; Sim n(c2); n.wall = s.wall + 36000; n.t = 20000;
            int k = 0; CHECK(n.log.restore(ck, n.t, 300000, &k) && k == 0 && !n.log.chargeOpen());
            auto rec = n.log.drain();
            CHECK(rec.size() == 1 && rec[0].end_reason == "complete" && std::llabs(rec[0].end_wall_s - done_wall) <= 1 && !(rec[0].flags & F_POWER_LOSS) && rec[0].soc_end == 70);
            // a quick restart of the service in the same boot carries on with it as before (the 20 s confirmation then finishes it)
            Sim q; q.t = s.t + 3000; q.wall = s.wall + 3; int k2 = 0; q.log.restore(ck, q.t, 300000, &k2);
            CHECK(k2 == 1 && q.log.chargeOpen() && !q.log.chargeHeld());
            q.go(d, 25); CHECK(q.done.size() == 1 && q.done[0].end_reason == "complete");
        }
        {   // cut before the truck said done (69.5 % of 70 %, still charging at the last checkpoint): held; when the truck answers (the next morning) at its target
            // and done, it ends at the last reading before the cut, not at the answer (2026-12-31: the end came out as the next day's noon)
            Sim s; In c = charging(70); c.soc_target = 70; c.soc = 69.5; s.go(c, 120);
            const std::string ck = s.log.checkpoint(); const int64_t cut_wall = s.log.currentCharge().end_wall_s;
            CHECK(ck.find("\nended=") == std::string::npos);
            TripLog::Cfg c2; c2.boot_id = "fedcba9876543210"; Sim n(c2); n.wall = s.wall + 60000; n.t = 20000;
            int k = 0; CHECK(!n.log.restore(ck, n.t, 300000, &k) && k == 1 && n.log.chargeHeld());
            In d; d.chg = obd::CHG_DONE; d.kw = 0; d.soc = 70; d.soc_target = 70; d.kwh = 70.6; d.evse_a = 0; n.go(d, 3);
            CHECK(n.done.size() == 1);
            if (n.done.size() == 1) {
                const Record& r = n.done[0];
                CHECK(r.end_reason == "complete" && r.end_wall_s == cut_wall && r.soc_end == 70 && (r.flags & F_FILLED) && !(r.flags & F_POWER_LOSS));
                CHECK(near(r.kwh_pack, 10.0 * 120 / 3600.0 + 0.6, 0.15));                   // the last bit from the rise of the energy reading
            }
        }
        {   // the port voltage while silent says how long it went on charging: the gap is filled at the rate before the silence (the energy reading did not rise)
            Sim s; s.go(charging(70), 120);
            const double before = s.log.currentCharge().kwh_pack, chg_before = s.log.currentCharge().charge_s;
            In hi = quiet(70); hi.port_v = 14.6; s.go(hi, 900);
            CHECK(s.log.chargeHeld());
            In lo = quiet(70); lo.port_v = 12.7; s.go(lo, 120);
            In un; un.pack_fresh = false; un.kwh = 70; s.go(un, 3);
            CHECK(s.done.size() == 1);
            if (s.done.size() == 1) {
                const Record& r = s.done[0];
                CHECK((r.flags & F_FILLED) && r.end_reason == "unplugged");
                CHECK(near(r.kwh_pack, before + 10.0 * 900 / 3600.0, 0.1));   // 900 s more at 10 kW (the stop: between the last 14.6 V and the first 12.7 V)
                CHECK(near(r.charge_s, chg_before + 900, 5));
                CHECK(near(r.kwh_wall, 240.0 * 32 / 1000 * (120 + 900) / 3600.0, 0.1));
                // the curve: measured points at 10 kW every 30 s, then the quiet stretch as two estimated points at the same rate, ending at the full energy
                int meas = 0, est = 0; for (const CurvePoint& p : r.curve) { if (p.est) ++est; else { ++meas; CHECK(near(p.kw, 10, 0.01)); } }
                CHECK(meas >= 3 && meas <= 5 && est == 2);
                if (r.curve.size() >= 2) {
                    const CurvePoint& a = r.curve[r.curve.size() - 2], &b = r.curve.back();
                    CHECK(a.est && b.est && near(b.t_s - a.t_s, 900, 5) && near(b.kw, 10, 0.01) && near(b.kwh, r.kwh_pack, 0.01) && near(a.kwh, before, 0.05));
                    for (size_t i = 1; i < r.curve.size(); ++i) CHECK(r.curve[i].t_s > r.curve[i - 1].t_s && r.curve[i].kwh >= r.curve[i - 1].kwh);
                }
            }
            // a restart while held keeps the rate (checkpoint): the same fill-in
            Sim t; t.go(charging(70), 120); t.go(hi, 900);
            const std::string ck = t.log.checkpoint(); CHECK(ck.find("held_kw=-10") != std::string::npos);
            Sim u; u.t = t.t + 5000; u.wall = t.wall + 5; int k = 0; u.log.restore(ck, u.t, 300000, &k);
            CHECK(u.log.chargeHeld());
            u.go(lo, 120); u.go(un, 3);
            CHECK(u.done.size() == 1 && near(u.done[0].kwh_pack, before + 10.0 * 900 / 3600.0, 0.15));
            if (u.done.size() == 1) { int meas = 0, est = 0; for (const CurvePoint& p : u.done[0].curve) (p.est ? est : meas)++; CHECK(meas >= 3 && est == 2); }   // the measured points came through the checkpoint
        }
        {   // stopped from the app: the cable still in, nothing going in for 5 min; a short pause is no end
            Sim s; s.go(charging(70), 120);
            In p; p.chg = obd::CHG_READY; p.kw = 0; s.go(p, 100); s.go(charging(71), 60);
            CHECK(s.done.empty() && s.log.chargeOpen());
            const int64_t stop_wall = s.wall + 1; s.go(p, 305);
            CHECK(s.done.size() == 1 && s.done[0].end_reason == "stopped" && near((double)s.done[0].end_wall_s, (double)stop_wall, 1.0));
        }
    }
    {   // ---- merging two charges keeps the charger count and adds the energy from the wall
        Record a, b; a.kind = b.kind = Record::CHARGE; a.chargers = 2; b.chargers = 1; a.kwh_wall = 3; b.kwh_wall = 4;
        const Record m = mergeRecords(a, b); CHECK(m.chargers == 2 && near(m.kwh_wall, 7, 1e-9));
        {   // a charge reads them: the latest kept, 5 min of balancing counted (4818 = 1), the rest not
            Sim s; In c; c.chg = obd::CHG_CHARGING; c.kw = -10; c.cap = 399.3; c.cap_spread = 2.0; c.thr = 52870; c.bal = 0; s.go(c, 120);
            c.bal = 1; s.go(c, 300); c.bal = 2; s.go(c, 60);
            const Record r = s.log.currentCharge(); CHECK(near(r.cap_ah, 399.3, 1e-9) && near(r.cap_spread_ah, 2.0, 1e-9) && near(r.throughput_ah, 52870, 1e-9) && near(r.bal_s, 300, 2));
            Sim u; In d = c; d.bal = NAN; d.cap = NAN; u.go(d, 120); CHECK(u.log.currentCharge().bal_s == -1 && u.log.currentCharge().cap_ah == -1);
        }
        {   // the pack's health readings: the later part's (or the one known), the balancing time added; through the checkpoint text too
            Record p = a, q = b; p.cap_ah = 399.5; p.cap_spread_ah = 1.9; p.throughput_ah = 52860; p.bal_s = 300; q.cap_ah = 399.3; q.bal_s = 600;
            const Record pm = mergeRecords(p, q); CHECK(near(pm.cap_ah, 399.3, 1e-9) && near(pm.cap_spread_ah, 1.9, 1e-9) && near(pm.throughput_ah, 52860, 1e-9) && near(pm.bal_s, 900, 1e-9));
            Record back; CHECK(parseRecord(serializeRecord(pm), back) && near(back.cap_ah, 399.3, 1e-9) && near(back.bal_s, 900, 1e-9) && near(back.throughput_ah, 52860, 1e-9));
            Record none = a; CHECK(none.cap_ah == -1 && none.bal_s == -1);                   // never read: unknown (null in the upload)
        }
        // the curves: b's after a's on the wall clock, its energy counted on from a's
        Record c = a, d = b; c.start_wall_s = 1000; d.start_wall_s = 4600; c.kwh_pack = 5;
        CurvePoint p; p.t_s = 30; p.kw = 7; p.kwh = 0.06; c.curve = {p}; p.kwh = 5; p.t_s = 2400; c.curve.push_back(p);
        p.t_s = 30; p.kwh = 0.06; d.curve = {p};
        const Record mc = mergeRecords(c, d);
        CHECK(mc.curve.size() == 3 && mc.curve[2].t_s == 3630 && near(mc.curve[2].kwh, 5.06, 1e-9));
    }
    {   // ---- a long charge: the curve is thinned (two points become one) and the interval doubles, so it stays under the cap
        TripLog::Cfg cf; cf.max_curve_points = 20; Sim s(cf);
        In c; c.chg = obd::CHG_CHARGING; c.kw = -10; s.go(c, 30 * 60);   // 30 min at 30 s = 60 points without the cap
        const Record r = s.log.currentCharge();
        CHECK(r.curve.size() <= 21 && r.curve.size() >= 10);
        for (size_t i = 1; i < r.curve.size(); ++i) CHECK(r.curve[i].t_s > r.curve[i - 1].t_s);
        CHECK(near(r.curve.back().kwh, r.kwh_pack, 10.0 * 125 / 3600) && near(r.curve.back().kw, 10, 0.01));   // within one (doubled) interval
        const std::string ck = serializeRecord(r); Record back; CHECK(parseRecord(ck, back) && back.curve.size() == r.curve.size() && back.curve.back().t_s == r.curve.back().t_s);
    }

    {   // ---- a trip's profile: a point every 10 s with the power, speed, outside temperature and heater over the interval; the battery heating time
        Sim s; In a = driving(60, 20); a.thermal = obd::THM_HEAT; a.heater = 5; s.go(a, 120);
        In b = driving(90, -10); b.heater = 0; b.text = 5; s.go(b, 60);
        const Record r = s.log.currentTrip();
        CHECK(r.curve.size() >= 16 && r.curve.size() <= 18);
        CHECK(near(r.precond_s, 120, 3));                                                             // thermal mode HEAT while driving
        CHECK(near(r.kwh_heater, 5.0 * 120 / 3600, 0.01));
        CHECK(near(r.heat_s, 120, 3) && near(r.cool_s, 0, 1e-9));                                     // the thermal mode's time: HEAT, no cooling
        if (r.curve.size() >= 16) {
            CHECK(near(r.curve[3].heat_f, 1, 1e-9) && near(r.curve[3].cool_f, 0, 1e-9) && near(r.curve.back().heat_f, 0, 1e-9));   // the profile: the share of each interval in HEAT
            CHECK(r.curve[3].t_pack_c > -900);                                                                                     // the pack temperature at each point
            { const std::string ck2 = serializeRecord(r); Record b2; CHECK(parseRecord(ck2, b2) && near(b2.curve[3].heat_f, 1, 1e-3) && near(b2.heat_s, r.heat_s, 1e-6) && near(b2.curve[3].t_pack_c, r.curve[3].t_pack_c, 0.06)); }
            { Record o11; CHECK(parseRecord("kind=trip\nq=10,20.000,60.0,0.0556,0,60.0,-100000000.0,15.0,5.000,1.000,0.000\n", o11) && o11.curve.size() == 1 && o11.curve[0].t_pack_c < -900 && near(o11.curve[0].heat_f, 1, 1e-9)); }   // an 11-field checkpoint
            { Record cp; cp.kind = Record::CHARGE; cp.lat = 37.5; cp.lon = -122.25; Record cb; CHECK(parseRecord(serializeRecord(cp), cb) && near(cb.lat, 37.5, 1e-9) && near(cb.lon, -122.25, 1e-9)); }   // a charge's position survives a restart
            { Record o9; CHECK(parseRecord("kind=trip\nq=10,20.000,60.0,0.0556,0,60.0,-100000000.0,15.0,5.000\n", o9) && o9.curve.size() == 1 && o9.curve[0].heat_f < 0 && near(o9.curve[0].heater_kw, 5, 1e-9)); }   // a 9-field checkpoint
            const CurvePoint& p = r.curve[3]; const CurvePoint& q = r.curve.back();
            CHECK(near(p.kw, 20, 0.01) && near(p.kph, 60, 0.5) && near(p.heater_kw, 5, 0.01) && near(p.t_ext_c, 15, 1e-9) && p.alt_m <= ALT_NONE && p.est == 0);
            CHECK(near(q.kw, -10, 0.01) && near(q.kph, 90, 0.5) && near(q.heater_kw, 0, 1e-9) && near(q.t_ext_c, 5, 1e-9));   // regen: below zero
            CHECK(near(q.kwh, r.kwh_out - r.kwh_regen, 20.0 * 10 / 3600));                                // net used so far, within one interval
            for (size_t i = 1; i < r.curve.size(); ++i) CHECK(r.curve[i].t_s - r.curve[i - 1].t_s == 10);
            const std::string ck = serializeRecord(r); Record back;                                     // the checkpoint keeps it all
            CHECK(parseRecord(ck, back) && back.curve.size() == r.curve.size() && near(back.curve[3].kph, 60, 0.1) && near(back.curve[3].heater_kw, 5, 0.001) && back.curve[3].alt_m <= ALT_NONE && near(back.precond_s, r.precond_s, 1e-6));
            Record old; CHECK(parseRecord("kind=trip\nq=10,20.000,60.0,0.0556,0\n", old) && old.curve.size() == 1 && old.curve[0].kph < 0 && old.curve[0].heater_kw < 0);   // an older checkpoint's 5 fields
            Record m2 = r; m2.start_wall_s = r.start_wall_s + 600; const Record m = mergeRecords(r, m2);                               // merged trips: b's profile after a's, energy counted on
            CHECK(m.curve.size() == 2 * r.curve.size() && m.curve[r.curve.size()].t_s == r.curve[0].t_s + 600 && near(m.curve.back().kwh, q.kwh + r.net_kwh(), 1e-9) && near(m.precond_s, 2 * r.precond_s, 1e-9));
        }
        In c = driving(60, 20); c.thermal = 0; s.go(c, 30);                                                  // no heating: the time stops growing
        CHECK(near(s.log.currentTrip().precond_s, r.precond_s, 1e-9));
    }

    {
        // ---- Warm-up: the truck on and parked (12 V over 13.5 V) before it moves is the drive's warm-up, not a record of its own
        Sim s; In on; on.lv = 14.6; on.kw = 6.0; on.heater = 4.0;
        s.go(In(), 5); CHECK(!s.log.idleOpen());                                   // awake, 12 V unknown: not on
        s.go(on, 600);
        CHECK(s.log.idleOpen() && s.log.tripStanding() && !s.log.tripOpen() && s.done.empty());
        CHECK(s.log.checkpoint().find("session=1") != std::string::npos);
        In d = driving(72, 18.0); d.lv = 14.6; s.go(d, 600);
        CHECK(s.log.tripOpen() && !s.log.idleOpen());
        In off = In(); off.lv = 12.1; s.go(off, 30); s.go(sleeping(), 61);
        CHECK(s.done.size() == 1);
        if (s.done.size() == 1) {
            const Record& r = s.done[0];
            CHECK(r.kind == Record::TRIP && r.session == 0 && near(r.warmup_s, 600, 4) && near(r.kwh_warmup, 6.0 * 600 / 3600, 0.05) && near(r.warmup_heater_kwh, 4.0 * 600 / 3600, 0.05));
            CHECK(r.warmup_cool_kwh < 0);                                          // the compressor never read: unknown
            CHECK(near(r.kwh_out, 18.0 * 600 / 3600, 0.1));                         // the drive's own energy leaves the warm-up out
            CHECK(r.curve.size() > 10 && near(r.curve[2].lv_v, 14.6, 1e-9));       // the 12 V at each point of a drive too
            { Record b; CHECK(parseRecord(serializeRecord(r), b) && near(b.curve[2].lv_v, 14.6, 0.005)); }
            Record back; CHECK(parseRecord(serializeRecord(r), back) && near(back.kwh_warmup, r.kwh_warmup, 1e-3) && near(back.warmup_s, r.warmup_s, 1e-3) && near(back.warmup_heater_kwh, r.warmup_heater_kwh, 1e-3));
            Record b2 = r; b2.start_wall_s = r.end_wall_s + 60; b2.kwh_warmup = 0.5; b2.warmup_s = 100;
            const Record m = mergeRecords(r, b2); CHECK(near(m.kwh_warmup, r.kwh_warmup + 0.5, 1e-9) && near(m.warmup_s, r.warmup_s + 100, 1e-9));
            Record none = r; none.kwh_warmup = -1; none.warmup_s = -1; Record b3 = none; b3.start_wall_s = r.end_wall_s + 60;
            CHECK(mergeRecords(none, b3).kwh_warmup < 0);                          // neither had one: still unknown
        }
    }
    {
        // ---- Parked with the truck on, never driven: a record of its own (session 1), ended by switching off, sleep or a plug
        Sim s; In on; on.lv = 14.6; on.kw = 3.0; on.comp = 8.0;
        s.go(on, 900);
        In off = In(); off.lv = 12.1; s.go(off, 29); CHECK(s.done.empty() && s.log.idleOpen());
        s.go(off, 2);
        CHECK(s.done.size() == 1 && !s.log.idleOpen());
        if (s.done.size() == 1) {
            const Record& r = s.done[0];
            CHECK(r.kind == Record::TRIP && r.session == 1 && r.end_reason == "off" && r.id.find("-w") != std::string::npos);
            CHECK(near(r.duration_s(), 900, 3) && r.dist_km == 0 && near(r.kwh_out, 3.0 * 900 / 3600, 0.05) && r.kwh_warmup < 0);
            CHECK(!r.curve.empty() && near(r.curve[0].lv_v, 14.6, 1e-9));
            TripCounters c; CHECK(!c.add(r));                                     // Trip A / B count drives only
            Record b = r; b.start_wall_s = r.end_wall_s + 60; CHECK(!canMerge(r, b, 14400));   // never merged into a neighbour
            Record d = r; d.session = 0; d.start_wall_s = r.end_wall_s + 60; CHECK(!canMerge(r, d, 14400));
        }
        s.go(off, 300); CHECK(s.done.size() == 1 && !s.log.idleOpen());            // off: nothing more
    }
    {
        // A short one (a minute on) is dropped; sleep ends one
        Sim s; In on; on.lv = 14.6; on.kw = 2.0;
        s.go(on, 60); In off = In(); off.lv = 12.1; s.go(off, 40);
        CHECK(s.done.empty() && !s.log.idleOpen());
        s.go(on, 300); s.go(sleeping(), 61);
        CHECK(s.done.size() == 1 && s.done[0].session == 1 && s.done[0].end_reason == "asleep");
    }
    {
        // Plugged in while on: the parked record ends and the charge takes over
        Sim s; In on; on.lv = 14.6; on.kw = 2.0;
        s.go(on, 300);
        In ch = on; ch.chg = obd::CHG_CHARGING; ch.kw = -7.0; ch.cable = true; s.go(ch, 30);
        CHECK(!s.log.idleOpen() && s.done.size() == 1 && s.done[0].session == 1 && s.done[0].end_reason == "plugged");
    }
    {
        // A remote start, locked: the truck stops answering after a few minutes while the port still reads ~14.6 V. Held open; when it answers
        // again the silent stretch's energy is the drop in its kWh-remaining reading
        Sim s; In on; on.lv = 14.6; on.kw = 3.0; on.kwh = 64.6;
        s.go(on, 400);
        In quiet = sleeping(); quiet.port_v = 14.6; quiet.kwh = 64.6; s.go(quiet, 900);
        CHECK(s.log.idleOpen() && s.done.empty());                                // not "asleep": still on
        In back = on; back.kwh = 63.1; s.go(back, 5);                              // unlocked and got in: 1.5 kWh less
        CHECK(s.log.idleOpen() && s.done.empty());
        In off = In(); off.lv = 12.1; off.kwh = 63.1; s.go(off, 31);
        CHECK(s.done.size() == 1);
        if (s.done.size() == 1) {
            const Record& r = s.done[0];
            CHECK(r.session == 1 && r.end_reason == "off" && (r.flags & F_FILLED) && near(r.duration_s(), 1305, 3));
            CHECK(near(r.kwh_out, 3.0 * 405 / 3600 + 1.5, 0.05));
        }
    }
    {
        // ... the remote start times out while silent (the port falls under 13.5 V): it ends then, once the truck next answers with its reading
        Sim s; In on; on.lv = 14.6; on.kw = 3.0; on.kwh = 64.6;
        s.go(on, 400);
        In quiet = sleeping(); quiet.port_v = 14.6; quiet.kwh = 64.6; s.go(quiet, 300);
        quiet.port_v = 12.4; s.go(quiet, 3600);
        CHECK(s.log.idleOpen() && s.done.empty());                                // waiting for the truck's reading
        In wake = In(); wake.lv = 12.3; wake.kwh = 64.0; s.go(wake, 3);
        CHECK(s.done.size() == 1 && !s.log.idleOpen());
        if (s.done.size() == 1) {
            const Record& r = s.done[0];
            CHECK(r.end_reason == "off" && (r.flags & F_FILLED) && near(r.duration_s(), 700, 3) && near(r.kwh_out, 3.0 * 400 / 3600 + 0.6, 0.05));
        }
    }
    {
        // ... and driven off after it: the whole of it, the silent stretch too, is the drive's warm-up
        Sim s; In on; on.lv = 14.6; on.kw = 3.0; on.kwh = 64.6;
        s.go(on, 400);
        In quiet = sleeping(); quiet.port_v = 14.6; quiet.kwh = 64.6; s.go(quiet, 600);
        In d = driving(72, 18.0); d.lv = 14.6; d.kwh = 63.6; s.go(d, 300);
        In off = In(); off.lv = 12.1; s.go(off, 30); s.go(sleeping(), 61);
        CHECK(s.done.size() == 1);
        if (s.done.size() == 1) CHECK(s.done[0].session == 0 && near(s.done[0].kwh_warmup, 3.0 * 400 / 3600 + 1.0, 0.05) && near(s.done[0].warmup_s, 1000, 4));
    }
    {
        // Silent and the port at 12 V: asleep, as before
        Sim s; In on; on.lv = 14.6; on.kw = 3.0;
        s.go(on, 400);
        In quiet = sleeping(); quiet.port_v = 12.4; s.go(quiet, 61);
        CHECK(s.done.size() == 1 && s.done[0].end_reason == "asleep" && !(s.done[0].flags & F_FILLED));
    }
    {
        // A power cut while parked on: restored as a finished parked record ("power-off", not a power loss); a service restart carries on with it
        Sim s; In on; on.lv = 14.6; on.kw = 3.0;
        s.go(on, 400);
        const std::string ck = s.log.checkpoint();
        TripLog::Cfg c2; c2.boot_id = "feedface00000000"; TripLog r(c2);
        CHECK(r.restore(ck));
        auto rec = r.drain();
        CHECK(rec.size() == 1 && rec[0].session == 1 && rec[0].end_reason == "power-off" && !(rec[0].flags & F_POWER_LOSS) && !r.idleOpen());
        TripLog::Cfg c3; c3.boot_id = "abcdef0123456789"; TripLog q(c3);
        int res = 0; q.restore(ck, s.t + 2000, 60000, &res); CHECK(res == 1 && q.drain().empty() && q.idleOpen());
    }

    std::printf(fails ? "TRIP TEST FAILED (%d)\n" :
                        "TRIP TEST PASSED (ALL PASSED)\n", fails);

    return fails ? 1 : 0;
}
