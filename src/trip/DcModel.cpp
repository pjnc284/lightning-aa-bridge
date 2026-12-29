// The Lightning DC charge model: a line-by-line copy of tools/telemetry-receiver/lightning_dc.py (run(), progress()). Keep the two the same.
#include "trip/DcModel.h"

#include <algorithm>
#include <cmath>

namespace trip::dc {
namespace {

using Tab = std::vector<std::pair<double, double>>;

const double VOLT[] = {331.2, 0.215, 0.008845, -4.539e-05, 0.0318};
const double MAX_A = 489, BOOST_MIN = 7.4, HOLD_A = 314, HOLD_WARM_A = 350;
const Tab FALL = {{25, 4.0}, {36, 2.1}};
const double FALL_N = 1.18;
const Tab RAMP = {{0, 0}, {0.17, 110}, {0.33, 230}, {0.5, 420}, {0.75, 488}};
const double LAG_PACK = 0.2, LAG_PIN = 0.7, LAG_UP = 0.4;
const Tab CURVE = {{59, 500}, {60, 461}, {61, 424}, {62, 390}, {63, 364}, {64, 341}, {65, 328}, {66, 316}, {67, 309}, {68, 302}, {80, 302}};
const double LEDGE = 80, LEDGE_A = 120, LEDGE_T = 20, LEDGE_SLOPE = 1.85;
const Tab TOP = {{85, 200}, {85.01, 136}, {85.5, 132}, {86, 126}, {87, 118}, {87.7, 112}};
const double HEAT[] = {4.2e-06, 3.55e-06}, COOL[] = {0.035, 0.0139}, PACK_C = 45.0, PIN_C = 81.0;
const Tab PACK_A = {{0, 250}, {1, 237}, {2, 232}, {3, 226}, {4, 217}, {5, 209}, {6, 201}, {8, 186}, {10, 171}, {12, 158}, {14, 147}, {16, 140}, {18, 134}, {20, 130}, {24, 126}};
const double PACK_UP_A = 228, PACK_UP = 75, PACK_COOL[] = {28, 32};
const Tab COOLANT = {{5, 22}, {12, 26}, {27, 33.5}, {36, 36.5}};
const double PIN_HEAT = 1.88e-05, PIN_COOL = 0.087, PIN_SOAK[] = {3.2, 12};
const double COLD_LO = 14, COLD_HI = 20, COLD_A = 135;
const Tab COLD_MID = {{0, 200}, {10, 356}, {14, 374}, {15, 386}, {16, 408}, {17, 438}, {18, 460}, {19, 478}, {20, 500}};
const Tab COLD_SHIFT = {{17, 2.5}, {40, 0}};
const double COLD_MIX[] = {48, 65}, COLD_SPENT = 7.0, COLD_FALL = 2.6, HEATER[] = {4.2e-06, 0.03}, SHOULDER_A = 443;
const Tab SHOULDER = {{27, 5.6}, {33, 3.5}, {36, 2.8}, {39, 1.0}};
const double DIP = 1.0, HOLD_T[] = {33.8, 35.8}, PACK_UP_MIN = 8, PACK_UP_MAX = 24;
const Tab AH_TOP = {{85, 3.515}, {85.01, 3.43}, {99, 3.43}, {99.01, 7.8}};
const Tab STEPS = {{87.7, 89}, {89.2, 71}, {90.6, 56.5}, {92.5, 44.5}, {94.7, 35.3}, {97.2, 27.3}, {99, 20.5}, {99.55, 16}};

struct Cable { double base, slope, cap; };
Cable cableOf(const std::string& c) {
    if (c == "cooled") return {26, 0.85, 50};
    if (c == "uncooled") return {42, 0.6, 66};
    if (c == "uncooled+adapter") return {48.5, 0.6, 72};
    return {32.5, 0.85, 60};                                                    // cooled+adapter (and anything else)
}

double at(const Tab& T, double x) {
    if (x <= T[0].first) return T[0].second;
    for (size_t i = 1; i < T.size(); ++i)
        if (x <= T[i].first) { const auto& [a, b] = T[i - 1]; const auto& [c, d] = T[i]; return b + (d - b) * (x - a) / (c - a); }
    return T.back().second;
}
double clamp(double x, double a, double b) { return std::max(a, std::min(b, x)); }

double coldLimit(double s, double tmin) {
    if (tmin >= COLD_HI || s >= LEDGE) return 500;
    const double mid = at(COLD_MID, tmin + at(COLD_SHIFT, s));
    const double high = COLD_A + (302 - COLD_A) * std::max(0.0, tmin - COLD_LO) / (COLD_HI - COLD_LO);
    return at({{COLD_MIX[0], mid}, {COLD_MIX[1], std::min(mid, high)}}, s);
}
double use(double a, double cold) {
    const double top = cold >= 500 ? MAX_A : std::min(MAX_A, std::max(cold - 12, HOLD_A + 10));
    return clamp((a * a - HOLD_A * HOLD_A) / (top * top - HOLD_A * HOLD_A), 0, 1);
}
double hold(double t) { return HOLD_A + (HOLD_WARM_A - HOLD_A) * clamp((t - HOLD_T[0]) / (HOLD_T[1] - HOLD_T[0]), 0, 1); }
double afterBoost(double f, double hot, double top, double chill) {
    const double w = std::min(1.0, chill / COLD_SPENT), T = at(FALL, hot), h = hold(hot);
    const double f1 = f - at(SHOULDER, hot) * (1 - w);
    const double a = SHOULDER_A + (top - SHOULDER_A) * std::exp(-f / DIP);
    if (f1 <= 0) return a;
    return std::min(a, h + (SHOULDER_A - h) * std::exp(-std::pow(f1 / (T * (1 - w) + std::min(COLD_FALL, T) * w), FALL_N)));
}
double since(double a, double hot, double top, double chill) {
    double b = 0, d = 1e9;
    for (int k = 0; k < 300; ++k) { const double x = std::fabs(afterBoost(k / 10.0, hot, top, chill) - a) + k / 1000.0; if (x < d) { d = x; b = k / 10.0; } }
    return b;
}
double socLimit(double s, double tmin) {
    if (s >= LEDGE) {
        double cap = -1; for (const auto& q : STEPS) if (s >= q.first) cap = q.second;
        if (cap < 0) cap = at(TOP, s);
        return std::min(LEDGE_A + LEDGE_SLOPE * (clamp(tmin, 10, 35) - LEDGE_T), cap);
    }
    return std::min(at(CURVE, s), coldLimit(s, tmin));
}

}  // namespace

double volts(double s, double a) { return VOLT[0] + s * (VOLT[1] + s * (VOLT[2] + s * VOLT[3])) + VOLT[4] * a; }

double ampsOf(double kw, double s) { double a = kw * 1000 / volts(s, 300); for (int i = 0; i < 3; ++i) a = kw * 1000 / volts(s, a); return a; }

std::vector<Step> run(const In& in) {
    double s = in.start, tx = in.pack;
    double tn = in.tmin > -900 ? in.tmin : in.pack - 1;
    double pin = in.pin > -900 ? in.pin : in.out + 9;
    double t = 0, e = 0, boost = 0, chill = 0, fall = 0, hot = 0, pk = 0, prev = 0, soak = 0;
    bool have_fall = false, have_pk = false, have_prev = false, have_soak = false;
    if (in.t0 > 0) {                                                            // resumed: past the ramp, the boost used so far, at the current now
        t = std::floor(in.t0 / 10) * 10; boost = in.boost0; chill = in.chill0;
        if (in.a0 >= 0) { prev = in.a0; have_prev = true; }
    }
    const double t_end = t + 6 * 3600;
    double cl = std::min(30.0, std::max(in.out, 20.0));
    const double step = 10, dt = step / 60;
    const Cable C = cableOf(in.cable);
    const bool uncooled = in.cable.rfind("uncooled", 0) == 0;
    const double env0 = std::min(C.cap, C.base + C.slope * in.out);
    std::vector<Step> R;
    bool hit = pin > PIN_C - 1.5;
    while (s < in.end && t < t_end) {
        double env = env0;
        if (!have_soak && pin >= PIN_C && uncooled) { soak = 0; have_soak = true; }
        if (have_soak) { env -= PIN_SOAK[0] * std::exp(-soak / PIN_SOAK[1]); soak += dt; }
        std::vector<std::pair<std::string, double>> L;                          // in the Python dict's order: the first of the lowest names the limit
        L.push_back({"full", t < 45 ? at(RAMP, t / 60 + dt / 2) : MAX_A});
        if (boost >= BOOST_MIN) {
            if (!have_fall) { hot = tx; fall = !have_prev || prev >= SHOULDER_A ? 0 : since(prev, hot, MAX_A, chill); have_fall = true; }
            L.push_back({"boost", afterBoost(fall, hot, MAX_A, chill)});
            fall += dt;
        }
        const double l = socLimit(s, tn);
        L.push_back({s >= LEDGE ? "ledge" : tn < COLD_HI && l < at(CURVE, s) - 1 ? "cold" : "soc", l});
        if (tn < 18) cl += (36 - cl) * std::min(1.0, dt / 4);
        else { const double g = at(COOLANT, in.out); cl += (g - cl) * std::min(1.0, dt / (g < cl ? 4 : 12)); }
        const double w = clamp((cl - 24) / 8, 0, 1);
        const bool heater = tn < 18 && cl > tn;
        const double hk = heater ? HEATER[0] : HEAT[0] + (HEAT[1] - HEAT[0]) * w;
        const double ck = heater ? HEATER[1] : COOL[0] + (COOL[1] - COOL[0]) * w;
        if (!have_pk && tx >= PACK_C - .1) { pk = 0; have_pk = true; }
        if (have_pk) {
            const double p = (s >= PACK_UP && pk >= PACK_UP_MIN) || pk >= PACK_UP_MAX ? PACK_UP_A : at(PACK_A, pk);
            const double eq = std::sqrt(ck * std::max(0.0, PACK_C - cl) / hk);
            L.push_back({"pack", p + std::max(0.0, eq - p) * clamp((PACK_COOL[1] - cl) / (PACK_COOL[1] - PACK_COOL[0]), 0, 1)});
            pk += dt;
        }
        hit = hit || pin >= PIN_C;
        if (hit && pin > PIN_C - 1.5) L.push_back({"pin", std::max(100.0, std::sqrt(std::max(0.0, PIN_COOL * (PIN_C - env) / PIN_HEAT)) * (1 - std::max(0.0, pin - PIN_C) * .05))});
        if (in.amps > 0) L.push_back({"station", in.amps});
        if (in.kw > 0) {
            const double v = in.kw * 1000 / volts(s, 300);
            bool found = false; for (auto& q : L) if (q.first == "station") { q.second = std::min(q.second, v); found = true; }
            if (!found) L.push_back({"station", v});
        }
        size_t wi = 0; for (size_t k = 0; k < L.size(); ++k) if (L[k].second < L[wi].second) wi = k;
        const std::string why = L[wi].first;
        double a = L[wi].second;
        if (have_prev && t >= 45) {
            const double lag = a > prev ? LAG_UP : why == "pack" ? LAG_PACK : why == "pin" ? LAG_PIN : 0;
            if (lag) a += (prev - a) * std::exp(-dt / lag);
        }
        prev = a; have_prev = true;
        double own = 1e18; for (const auto& q : L) if (q.first != "station" && q.first != "pin") own = std::min(own, q.second);
        const double kw = a * volts(s, a) / 1000;
        R.push_back({t / 60, s, kw, e, a, tx, pin, own * volts(s, own) / 1000, why});
        t += step;
        s += a * dt / 60 / at(AH_TOP, s);
        e += kw * dt / 60;
        boost += use(a, coldLimit(s, tn)) * dt;
        if (why == "cold" && boost < BOOST_MIN) chill += dt;
        tx = std::min(PACK_C, tx + (hk * a * a + ck * (cl - tx)) * dt);
        tn += .92 * (hk * a * a + ck * (cl - tn)) * dt;
        pin += (PIN_HEAT * a * a + PIN_COOL * (env - pin)) * dt;
    }
    if (!R.empty()) { Step z = R.back(); z.t = t / 60; z.s = std::min(s, in.end); z.e = e; z.pack = tx; z.pin = pin; R.push_back(z); }
    return R;
}

std::pair<double, double> progress(const std::vector<std::pair<double, std::pair<double, double>>>& points, double tmin) {
    double boost = 0, chill = 0;
    for (size_t i = 1; i < points.size(); ++i) {
        const double t0 = points[i - 1].first, s0 = points[i - 1].second.first, k0 = points[i - 1].second.second;
        const double t1 = points[i].first, s1 = points[i].second.first, k1 = points[i].second.second;
        const double dt = t1 - t0;
        if (dt <= 0 || dt > 3) continue;                                        // a gap (the truck quiet): not counted
        const double a = ampsOf((k0 + k1) / 2, (s0 + s1) / 2);
        boost += use(a, coldLimit(s1, tmin)) * dt;
        if (boost < BOOST_MIN && tmin < COLD_HI && socLimit(s1, tmin) < at(CURVE, s1) - 1 && a >= socLimit(s1, tmin) - 15) chill += dt;
    }
    return {boost, chill};
}

}  // namespace trip::dc
