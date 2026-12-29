#include "DcForecast.h"
#include <algorithm>
#include <cmath>
#include "DcModel.h"

namespace trip {

DcForecast forecastDc(const obd::Snapshot& s, const Record& cur, const std::string& cable) {
    DcForecast f;
    const int64_t now = s.now_ms;
    if (!s.charging() || !s.soc.fresh(now, 20000) || !s.soc_target.fresh(now, 120000)) return f;
    if (!(s.dc_status.fresh(now, 30000) && s.dc_status.v != 0) && cur.is_dc != 1) return f;
    const double soc = s.soc.v, end = s.soc_target.v;
    if (end <= soc + 0.4) return f;
    dc::In in;
    if (s.t_max.fresh(now, 120000)) in.pack = s.t_max.v;
    else if (s.t_pack.fresh(now, 120000)) in.pack = s.t_pack.v;
    else return f;
    if (s.t_min.fresh(now, 120000)) in.tmin = s.t_min.v;
    in.out = s.t_ext.fresh(now, 600000) ? s.t_ext.v : 15;
    const double pin = TripLog::pinTemp(s, 1);
    if (pin > -900) in.pin = pin;
    in.cable = cable.empty() ? "cooled+adapter" : cable;
    in.start = soc; in.end = end;

    const double kw_now = s.pack_kw.fresh(now, 20000) ? std::max(0.0, -s.pack_kw.v) : 0;
    // a station giving less than the pack asks for is the limit (a shared or derated cabinet): hold it at the amps it gives now
    if (s.chg_a_req.fresh(now, 30000) && s.pack_a.fresh(now, 20000) && s.chg_a_req.v > 50) {
        const double got = -s.pack_a.v;
        if (got > 5 && got < 0.85 * s.chg_a_req.v) in.amps = got;
    }

    // when it began charging: the start of the first curve interval that charged
    const double now_t = (now - cur.start_mono_ms) / 1000.0;
    double start_t = -1, prev_t = 0;
    for (const auto& p : cur.curve) { if (p.kw > 2) { start_t = prev_t; break; } prev_t = p.t_s; }
    if (start_t < 0) start_t = now_t;
    const double elapsed = now_t - start_t;
    if (elapsed >= 60) {
        std::vector<std::pair<double, std::pair<double, double>>> pts;
        for (const auto& p : cur.curve)
            if (p.t_s > start_t && p.soc >= 0 && p.est == 0) pts.push_back({(p.t_s - start_t) / 60.0, {p.soc, p.kw}});
        if (kw_now > 0) pts.push_back({elapsed / 60.0, {soc, kw_now}});
        const auto bc = dc::progress(pts, in.tmin > -900 ? in.tmin : in.pack - 1);
        in.t0 = elapsed; in.boost0 = bc.first; in.chill0 = bc.second;
        if (kw_now > 1) in.a0 = dc::ampsOf(kw_now, soc);
    }
    const auto R = dc::run(in);
    if (R.empty()) return f;
    const double t0m = std::floor(in.t0 / 10) * 10 / 60.0;   // the model's own now (10 s steps)
    const double step_m = 10.0 / 60;
    f.ok = true;
    f.now_t_s = now_t;
    f.minutes_left = std::max(0.0, R.back().t + step_m - t0m);
    f.kwh_left = R.back().e + R.back().kw * step_m / 60;
    f.why = R.front().why;
    for (size_t i = 0; i < R.size(); i += 3)                  // every 30 s, and the last step
        f.pts.push_back({now_t + (R[i].t - t0m) * 60, R[i].kw});
    if ((R.size() - 1) % 3) f.pts.push_back({now_t + (R.back().t - t0m) * 60, R.back().kw});
    f.pts.push_back({now_t + f.minutes_left * 60, R.back().kw});
    return f;
}

}  // namespace trip
