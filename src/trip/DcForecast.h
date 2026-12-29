#pragma once
// The Charging tab's prediction for a DC fast charge under way: the DcModel run from where the charge is now (its battery %, module and pin temperatures,
// the boost it has used so far from the curve recorded since it began charging) to the charge target. Pure: the caller hands in the snapshot and the open record.
#include <string>
#include <utility>
#include <vector>
#include "../obd/Obd.h"
#include "TripLog.h"

namespace trip {

struct DcForecast {
    bool ok = false;
    double minutes_left = 0;                        // to the target
    double kwh_left = 0;                            // into the pack, to the target
    double now_t_s = 0;                             // seconds since the record began, now
    std::vector<std::pair<double, double>> pts;     // the predicted rest of the charge: (seconds since the record began, kW into the pack), from now
    std::string why;                                // what limits the charge now, in the model ("soc", "boost", "pack", "pin", "cold", "station" ...)
};

// cable: as trip::dc::In::cable. Not ok when it is not a DC charge under way, or the battery %, target or a pack temperature is missing.
DcForecast forecastDc(const obd::Snapshot& s, const Record& cur, const std::string& cable);

}  // namespace trip
