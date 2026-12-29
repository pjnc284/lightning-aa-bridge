// The DC charge model's C++ copy (src/trip/DcModel.cpp) against numbers from tools/telemetry-receiver/lightning_dc.py (the simulator's model). If this fails after
// a change to one of them, change the other to match, then regenerate these numbers from the Python one.
#include "trip/DcForecast.h"
#include "trip/DcModel.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)
static bool near(double a, double b, double tol) { return std::fabs(a - b) <= tol; }

struct Pt { int i; double kw, s; const char* why; };
struct Case { trip::dc::In in; size_t n; double t, e, peak; std::vector<Pt> pts; };

int main() {
    using trip::dc::In;
    auto mk = [](double start, double end, double pack, double out, const char* cable, double tmin, double pin, double kw, double amps, double t0, double boost0, double chill0, double a0) {
        In in; in.start = start; in.end = end; in.pack = pack; in.out = out; in.cable = cable; in.tmin = tmin; in.pin = pin; in.kw = kw; in.amps = amps;
        in.t0 = t0; in.boost0 = boost0; in.chill0 = chill0; in.a0 = a0; return in; };
    const std::vector<Case> cases = {
        {mk(10.0,80.0,25.0,15.0,"cooled+adapter",-999.0,-999.0,0.0,0.0,0.0,0.0,0.0,-1.0),  244, 40.5, 90.81563421141269, 175.3453267960698, {{1,57.733911324056905,10.04261227171444,"full"},{5,171.00296745191451,11.170737300768263,"full"},{81,146.27161537771812,39.46613008967074,"boost"},{122,117.65112695626812,50.66837384095526,"boost"},{162,118.32422043897385,60.64055145416938,"boost"},{242,118.19160774680017,79.98816394871633,"soc"}}},
        {mk(5.0,95.0,5.0,-5.0,"cooled",-999.0,-999.0,0.0,0.0,0.0,0.0,0.0,-1.0),  527, 87.66666666666667, 116.36305671164784, 140.39599018427413, {{1,57.44457278934404,5.042612271714439,"full"},{5,105.99670283073243,5.903295272822558,"cold"},{175,115.8321862820971,50.68010489752744,"boost"},{263,116.40345754603915,72.31638295593969,"soc"},{351,48.927798814120294,86.07932361474302,"ledge"},{525,13.895836554554094,94.9885204352064,"ledge"}}},
        {mk(20.0,90.0,38.0,32.0,"uncooled+adapter",-999.0,-999.0,0.0,0.0,0.0,0.0,0.0,-1.0),  410, 68.16666666666667, 91.3048183499618, 178.51149550787, {{1,58.49747735440012,20.04261227171444,"full"},{5,173.2704221132612,21.170737300768263,"full"},{136,81.35333132284708,56.501358652270675,"pack"},{205,53.62221295944528,66.18126027644497,"pack"},{273,87.67251060638108,74.3505697931244,"pack"},{408,27.785933137746955,89.9832158794305,"ledge"}}},
        {mk(30.0,80.0,25.0,15.0,"cooled",-999.0,-999.0,50.0,0.0,0.0,0.0,0.0,-1.0),  473, 78.66666666666667, 64.54318454042381, 49.30019271911459, {{1,49.28692785921187,30.04261227171444,"station"},{5,49.28699015041708,30.489018305421723,"station"},{157,49.29013826650913,47.180935515171925,"station"},{236,49.29232632953671,55.641000799988156,"station"},{315,49.29480581715351,63.95444006906422,"station"},{471,49.30019271911459,79.96339410701624,"station"}}},
        {mk(10.0,80.0,25.0,15.0,"uncooled",-999.0,-999.0,0.0,300.0,0.0,0.0,0.0,-1.0),  298, 49.5, 90.01761857340081, 117.3647720822881, {{1,57.733911324056905,10.04261227171444,"full"},{5,103.22129119477218,10.888194696244232,"station"},{99,106.78473112414129,33.17363803431914,"station"},{149,109.26307672204156,45.02759725669958,"station"},{198,111.91470034666244,56.64447729463241,"station"},{296,117.3647720822881,79.87823737049807,"station"}}},
        {mk(10.0,100.0,12.0,2.0,"cooled+adapter",9.0,8.0,0.0,0.0,0.0,0.0,0.0,-1.0),  809, 134.66666666666666, 118.89413546394536, 168.82220033156048, {{1,57.733911324056905,10.04261227171444,"full"},{5,126.28537592508619,11.010957361196878,"cold"},{269,52.87938778939293,80.31918610158833,"ledge"},{404,22.145369755453064,91.50461218020004,"ledge"},{539,13.92404437631043,96.19614117274956,"ledge"},{807,6.340252016042644,99.9951006222184,"ledge"}}},
        {mk(32.19187867682647,80.0,32.277554107053376,15.0,"cooled+adapter",-999.0,64.90354171239241,0.0,0.0,600.0,9.177937272741726,0.0,449.22542302888417),  180, 39.833333333333336, 63.20184491693474, 170.35426515608745, {{1,169.3886600982854,32.55759622290803,"boost"},{5,167.46479471580943,34.04202794514853,"boost"},{60,119.42701866791988,51.1221925757142,"boost"},{90,118.0207387971641,58.64810496169797,"boost"},{120,119.62701237151761,66.09779540322631,"boost"},{178,118.19090479632717,79.9850962727031,"soc"}}},
    };
    for (size_t k = 0; k < cases.size(); ++k) {
        const Case& c = cases[k];
        const auto R = trip::dc::run(c.in);
        double peak = 0; for (const auto& r : R) peak = std::max(peak, r.kw);
        const bool ok = R.size() == c.n && near(R.back().t, c.t, 1e-6) && near(R.back().e, c.e, 1e-6) && near(peak, c.peak, 1e-6);
        if (!ok) std::printf("case %zu: %zu steps (want %zu), t %.6f (%.6f), e %.6f (%.6f), peak %.6f (%.6f)\n", k, R.size(), c.n, R.back().t, c.t, R.back().e, c.e, peak, c.peak);
        CHECK(ok);
        for (const Pt& p : c.pts) {
            const bool pk = (size_t)p.i < R.size() && near(R[p.i].kw, p.kw, 1e-6) && near(R[p.i].s, p.s, 1e-6) && R[p.i].why == p.why;
            if (!pk && (size_t)p.i < R.size()) std::printf("case %zu step %d: kw %.6f (%.6f) s %.6f (%.6f) why %s (%s)\n", k, p.i, R[p.i].kw, p.kw, R[p.i].s, p.s, R[p.i].why.c_str(), p.why);
            CHECK(pk);
        }
    }
    {   // progress(): the boost used and the cold-limited minutes, from a curve so far
        const std::vector<std::pair<double, std::pair<double, double>>> P = {{0.0,{5.0,18.020866315960205}},{0.8333333333333334,{5.97015117504897,116.957839084613}},{1.6666666666666667,{7.328172138338528,120.45814795352807}},{2.5,{8.724401347395407,123.28565130926417}},{3.3333333333333335,{10.143187765804102,125.02495482637627}},{4.166666666666667,{11.578448852646357,126.67923857302962}},{5.0,{13.029757744875631,128.36355084882013}},{5.833333333333333,{14.497583343237302,130.47893078714864}},{6.666666666666667,{15.994588778582017,134.75185835100618}},{7.5,{17.548840913339863,141.91518512923014}},{8.333333333333334,{19.152086418405723,138.0912404840728}},{9.166666666666666,{20.668090527684686,129.76432157586754}},{10.0,{22.100090958359907,123.64224169719579}},{10.833333333333334,{23.470743904184424,119.34595210476908}},{11.666666666666666,{24.79816679787784,116.43977985666766}},{12.5,{26.09589214490323,114.54360027148932}},{13.333333333333334,{27.37361696105253,113.35866860226895}},{14.166666666666666,{28.638089730076157,112.66326958878135}},{15.0,{29.89390290787745,112.2989251048128}},{15.833333333333334,{31.14412557527429,112.15541815287285}},{16.666666666666668,{32.3907777445609,112.15771270232048}},{17.5,{33.635171576059044,112.25560000548306}},{18.333333333333332,{34.878149603492716,112.41596341632882}},{19.166666666666668,{36.12024723449661,112.61722122557333}},{20.0,{37.361801525084346,112.84544810211044}},{20.833333333333332,{38.603022846373804,113.09172887651431}},{21.666666666666668,{39.84404146258465,113.35038636111148}},{22.5,{41.08493744250721,113.61781299370377}},{23.333333333333332,{42.32575966373297,113.89171094311924}},{24.166666666666668,{43.566537770907004,114.17060374056466}}};
        const auto [b, c] = trip::dc::progress(P, 6);
        if (!near(b, 13.71603805366288, 1e-6) || !near(c, 6.666666666666666, 1e-6)) std::printf("progress %.9f %.9f\n", b, c);
        CHECK(near(b, 13.71603805366288, 1e-6) && near(c, 6.666666666666666, 1e-6));
    }
    {   // resuming mid-charge lands near the uninterrupted run's finish (the forecast's use)
        In in; in.start = 10; in.end = 80; in.pack = 25; in.out = 15;
        const auto R = trip::dc::run(in);
        std::vector<std::pair<double, std::pair<double, double>>> P;
        for (const auto& r : R) { if (r.t > 20) break; P.push_back({r.t, {r.s, r.kw}}); }
        const auto& q = R[P.size() - 1]; const auto [b, ch] = trip::dc::progress(P, 24);
        In r2 = in; r2.start = q.s; r2.pack = q.pack; r2.pin = q.pin; r2.t0 = q.t * 60; r2.boost0 = b; r2.chill0 = ch; r2.a0 = q.a;
        const auto R2 = trip::dc::run(r2);
        CHECK(near(R2.back().t, R.back().t, 1.5) && R2.front().t >= 19.9);
    }
    {   // DcForecast: the Charging tab's prediction from a snapshot and the open charge record
        In in; in.start = 10; in.end = 80; in.pack = 25; in.out = 15; in.tmin = 24; in.cable = "cooled+adapter";
        const auto R = trip::dc::run(in);
        const int64_t t0 = 1000000;                                  // the record began 30 s before it drew power
        trip::Record cur; cur.kind = trip::Record::CHARGE; cur.is_dc = 1; cur.start_mono_ms = t0;
        cur.curve.push_back({}); cur.curve.back().t_s = 30; cur.curve.back().kw = 0.3; cur.curve.back().soc = 10;
        size_t k = 0;
        for (; k < R.size() && R[k].t <= 15; k += 3) { trip::CurvePoint p; p.t_s = 30 + (int)std::lround(R[k].t * 60); p.kw = R[k].kw; p.soc = R[k].s; cur.curve.push_back(p); }
        const auto& q = R[k - 3];
        auto snap = [&](const trip::dc::Step& q, int64_t now) {
            obd::Snapshot s; s.now_ms = now;
            auto set = [&](obd::Field& f, double v) { f.v = v; f.at_ms = now; f.ok = true; };
            set(s.chg_state, obd::CHG_CHARGING); set(s.dc_status, 1); set(s.soc, q.s); set(s.soc_target, 80);
            set(s.t_max, q.pack); set(s.t_min, q.pack - 1); set(s.t_ext, 15); set(s.coupler_dc1_c, q.pin);
            set(s.pack_kw, -q.kw); set(s.pack_v, trip::dc::volts(q.s, q.a)); set(s.pack_a, -q.a); set(s.chg_a_req, q.a);
            return s;
        };
        const int64_t now = t0 + 30000 + (int64_t)std::lround(q.t * 60000);
        const auto f = trip::forecastDc(snap(q, now), cur, "cooled+adapter");
        CHECK(f.ok);
        const double left = R.back().t + 10.0 / 60 - q.t;               // the uninterrupted run's own time still to go
        if (!near(f.minutes_left, left, 1.5)) std::printf("forecast %.2f min left, the run says %.2f\n", f.minutes_left, left);
        CHECK(near(f.minutes_left, left, 1.5));
        CHECK(f.kwh_left > 10 && f.pts.size() >= 2 && near(f.pts.front().first, (now - t0) / 1000.0, 10));
        CHECK(near(f.pts.back().first, (now - t0) / 1000.0 + f.minutes_left * 60, 1));
        // a station that gives 60 % of what the pack asks for: held at that, and slower
        obd::Snapshot s2 = snap(q, now); s2.pack_a.v = -0.6 * q.a; s2.pack_kw.v = -0.6 * q.kw;
        const auto slow = trip::forecastDc(s2, cur, "cooled+adapter");
        CHECK(slow.ok && slow.minutes_left > f.minutes_left + 2);
        // not a DC charge, at the target, or nothing to go by: no forecast
        obd::Snapshot ac = snap(q, now); ac.dc_status.v = 0; trip::Record curac = cur; curac.is_dc = 0;
        CHECK(!trip::forecastDc(ac, curac, "cooled").ok);
        obd::Snapshot done = snap(q, now); done.soc_target.v = q.s;
        CHECK(!trip::forecastDc(done, cur, "cooled").ok);
        obd::Snapshot nopack = snap(q, now); nopack.t_max.ok = false;
        CHECK(!trip::forecastDc(nopack, cur, "cooled").ok);
        // just plugged in (under a minute): a fresh run from now
        trip::Record fresh = cur; fresh.curve.resize(1);
        const auto f0 = trip::forecastDc(snap(R[0], t0 + 40000), fresh, "cooled+adapter");
        CHECK(f0.ok && near(f0.minutes_left, R.back().t + 10.0 / 60, 0.5));
    }
    std::printf(fails ? "DCMODEL TEST FAILED (%d)\n" : "DCMODEL TEST PASSED (ALL PASSED)\n", fails);
    return fails ? 1 : 0;
}
