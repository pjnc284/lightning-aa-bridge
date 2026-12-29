#pragma once
// How a 2022-23 F-150 Lightning (extended range) limits a DC fast charge: the "Lightning fast charge simulator" model, the same as
// tools/telemetry-receiver/lightning_dc.py (keep the two the same: same constants, same 10-second steps; tests/dcmodel_test.cpp checks it against numbers
// from the Python one). Used for the Charging tab's prediction while DC charging (DcForecast).
#include <string>
#include <utility>
#include <vector>

namespace trip::dc {

struct In {
    double start = 10, end = 80;        // battery %
    double pack = 25;                   // the hottest module, C
    double out = 15;                    // outside, C
    std::string cable = "cooled+adapter";   // "cooled", "uncooled", "cooled+adapter" (a Supercharger with the NACS adapter), "uncooled+adapter"
    double tmin = -999;                 // the coldest module, C (-999: pack - 1)
    double pin = -999;                  // the charge port's pins, C (-999: out + 9)
    double kw = 0, amps = 0;            // the station's limits (0: none)
    // resume a charge under way (t0 = 0: from the start): seconds it has charged, minutes of boost used and that the cold pack was the limit (progress()), the amps now
    double t0 = 0, boost0 = 0, chill0 = 0, a0 = -1;
};

struct Step { double t = 0, s = 0, kw = 0, e = 0, a = 0, pack = 0, pin = 0, lim = 0; std::string why; };   // t minutes, s %, kw into the pack, e kWh so far, lim the truck's own limit (kW)

std::vector<Step> run(const In& in);

// a charge under way: points = (minutes since it began charging, battery %, kW into the pack), oldest first; tmin the coldest module (C). Returns (boost, chill) minutes.
std::pair<double, double> progress(const std::vector<std::pair<double, std::pair<double, double>>>& points, double tmin);

double volts(double s, double a);       // the pack's volts at s % and a amps (the model's)
double ampsOf(double kw, double s);     // the amps that put kw into the pack at s %

}  // namespace trip::dc
