#pragma once
// Trip A and Trip B: two trip counters the driver resets by hand (Energy page > Trips > Trip A / Trip B > Reset), like a car's trip meters. Unlike the trip log's
// records, which end at a plug-in or when the truck sleeps, a counter sums every trip from its reset until the next reset.
//
// Pure logic, no files: main feeds it the trips TripLog finishes (add) and the live trip (view), and keeps the text form in trips.db (TripStore::writeCounters).
// - A reset during a drive counts only the rest of that drive: the open trip's totals at the reset are kept as a baseline and taken off when that trip is counted.
// - A trip counted once is never counted again (the last few ids are kept): a power cut between saving the counters and clearing the checkpoint brings the same trip
//   back as a power-loss record at the next start.
// - Only trips TripLog keeps are counted (shorter than min_trip_m is a move of the truck, not a trip). Top speed is not kept: a reset mid-trip cannot take it back.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>
#include "TripLog.h"

namespace trip {

class TripCounters {
public:
    static constexpr int kN = 2;                        // Trip A, Trip B
    static constexpr size_t kKeepIds = 16;
    struct Totals { double dist_km = 0, kwh_out = 0, kwh_regen = 0, drive_s = 0; };
    struct Counter {
        int64_t since_wall_s = 0;                       // when it was last reset (0 = unknown: never reset, or the clock was not set then)
        bool reset_ever = false;
        Totals t; int trips = 0;
        std::string base_id; Totals base;               // the trip that was open at the reset and its totals then
    };

    static const char* name(int i) { return i == 0 ? "Trip A" : "Trip B"; }
    static std::string viewId(int i) { return i == 0 ? "@A" : "@B"; }   // the id of a counter's row in the Trips tab ('@' never starts a record id)
    static bool isViewId(const std::string& id) { return id.size() == 2 && id[0] == '@'; }

    const Counter& counter(int i) const { return c_[clampi(i)]; }

    // A finished trip (charges are ignored). Returns false if it was already counted.
    bool add(const Record& r) {
        if (r.kind != Record::TRIP || r.session > 0.5 || r.id.empty()) return false;   // parked with the truck on is no drive (a drive's warm-up is not counted either)
        if (std::find(ids_.begin(), ids_.end(), r.id) != ids_.end()) return false;
        ids_.push_back(r.id); if (ids_.size() > kKeepIds) ids_.erase(ids_.begin());
        const Totals t = of(r);
        for (Counter& c : c_) {
            Totals d = t;
            if (!c.base_id.empty() && c.base_id == r.id) { d = minus(t, c.base); c.base_id.clear(); c.base = Totals(); }
            c.t = plus(c.t, d); ++c.trips;
        }
        return true;
    }

    // Reset one counter. open: the trip in progress (null if none), whose totals so far are not counted.
    void reset(int i, int64_t wall_s, const Record* open) {
        Counter& c = c_[clampi(i)]; c = Counter();
        c.since_wall_s = wall_s > 0 ? wall_s : 0; c.reset_ever = true;
        if (open && open->kind == Record::TRIP && !open->id.empty()) { c.base_id = open->id; c.base = of(*open); }
    }

    // A counter as it stands now, with the trip in progress added, as a Record for the Trips tab: id viewId(i), the distance, energies and driving time
    // (end_mono_ms - start_mono_ms), start_wall_s = the reset time. trips_out: the number of trips counted (the one in progress included).
    Record view(int i, const Record* open, int* trips_out = nullptr) const {
        const Counter& c = c_[clampi(i)];
        Totals t = c.t; int n = c.trips;
        if (open && open->kind == Record::TRIP && std::find(ids_.begin(), ids_.end(), open->id) == ids_.end()) {
            const Totals o = of(*open);
            t = plus(t, !c.base_id.empty() && c.base_id == open->id ? minus(o, c.base) : o); ++n;
        }
        Record r; r.kind = Record::TRIP; r.id = viewId(i); r.end_reason = "counter";
        r.dist_km = t.dist_km; r.kwh_out = t.kwh_out; r.kwh_regen = t.kwh_regen;
        r.start_mono_ms = 0; r.end_mono_ms = (int64_t)(t.drive_s * 1000.0);
        r.start_wall_s = c.since_wall_s; r.coverage = 1;
        if (trips_out) *trips_out = n;
        return r;
    }

    // Text form: key=value lines, like the checkpoint (the bridge never changes the C locale, so %.9g and strtod agree on '.').
    std::string serialize() const {
        std::string o; char b[64];
        auto kv = [&](const std::string& k, const std::string& v) { o += k; o += '='; o += v; o += '\n'; };
        auto g = [&](double x) { std::snprintf(b, sizeof b, "%.9g", x); return std::string(b); };
        for (int i = 0; i < kN; ++i) {
            const Counter& c = c_[i]; const std::string p = i == 0 ? "a." : "b.";
            kv(p + "since", std::to_string(c.since_wall_s)); kv(p + "reset", c.reset_ever ? "1" : "0"); kv(p + "trips", std::to_string(c.trips));
            kv(p + "dist_km", g(c.t.dist_km)); kv(p + "kwh_out", g(c.t.kwh_out)); kv(p + "kwh_regen", g(c.t.kwh_regen)); kv(p + "drive_s", g(c.t.drive_s));
            if (!c.base_id.empty()) {
                kv(p + "base_id", c.base_id); kv(p + "base_dist_km", g(c.base.dist_km)); kv(p + "base_kwh_out", g(c.base.kwh_out));
                kv(p + "base_kwh_regen", g(c.base.kwh_regen)); kv(p + "base_drive_s", g(c.base.drive_s));
            }
        }
        for (const std::string& id : ids_) kv("counted", id);
        return o;
    }
    bool parse(const std::string& text) {
        TripCounters out; bool any = false; std::istringstream in(text); std::string line;
        auto d = [](const std::string& s) { return std::strtod(s.c_str(), nullptr); };
        while (std::getline(in, line)) {
            const size_t eq = line.find('='); if (eq == std::string::npos) continue;
            const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k == "counted") { if (!v.empty()) out.ids_.push_back(v); continue; }
            if (k.size() < 3 || k[1] != '.' || (k[0] != 'a' && k[0] != 'b')) continue;
            Counter& c = out.c_[k[0] == 'a' ? 0 : 1]; const std::string f = k.substr(2); any = true;
            if (f == "since") c.since_wall_s = std::strtoll(v.c_str(), nullptr, 10); else if (f == "reset") c.reset_ever = v == "1"; else if (f == "trips") c.trips = std::atoi(v.c_str());
            else if (f == "dist_km") c.t.dist_km = d(v); else if (f == "kwh_out") c.t.kwh_out = d(v); else if (f == "kwh_regen") c.t.kwh_regen = d(v); else if (f == "drive_s") c.t.drive_s = d(v);
            else if (f == "base_id") c.base_id = v; else if (f == "base_dist_km") c.base.dist_km = d(v); else if (f == "base_kwh_out") c.base.kwh_out = d(v);
            else if (f == "base_kwh_regen") c.base.kwh_regen = d(v); else if (f == "base_drive_s") c.base.drive_s = d(v);
        }
        while (out.ids_.size() > kKeepIds) out.ids_.erase(out.ids_.begin());
        if (!any) return false;
        *this = std::move(out);
        return true;
    }

private:
    Counter c_[kN];
    std::vector<std::string> ids_;                       // the trips counted last (oldest first)
    static int clampi(int i) { return std::clamp(i, 0, kN - 1); }
    static Totals of(const Record& r) { Totals t; t.dist_km = r.dist_km; t.kwh_out = r.kwh_out; t.kwh_regen = r.kwh_regen; t.drive_s = std::max(0.0, r.duration_s()); return t; }
    static Totals plus(Totals a, const Totals& b) { a.dist_km += b.dist_km; a.kwh_out += b.kwh_out; a.kwh_regen += b.kwh_regen; a.drive_s += b.drive_s; return a; }
    static Totals minus(Totals a, const Totals& b) {
        a.dist_km = std::max(0.0, a.dist_km - b.dist_km); a.kwh_out = std::max(0.0, a.kwh_out - b.kwh_out);
        a.kwh_regen = std::max(0.0, a.kwh_regen - b.kwh_regen); a.drive_s = std::max(0.0, a.drive_s - b.drive_s); return a;
    }
};

}  // namespace trip
