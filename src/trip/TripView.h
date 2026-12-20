#pragma once
// What the UI needs to show the Trips tab: the live trip/charge and the newest finished records (light, no tracks). Produced once a second by main from
// TripLog/TripStore, consumed by UiController::setTripView.
#include <vector>
#include "TripLog.h"

namespace trip {
struct TripView {
    bool have = false;                      // the trip log is running (obd_enable); false = "starting"
    bool trip_open = false, charge_open = false;
    Record cur_trip, cur_charge;            // statistics so far (no track)
    std::vector<Record> recent;             // finished, newest first
    bool counters = false;                  // Trip A / Trip B are shown (TripCounters::view; ids "@A", "@B")
    Record counter[2]; int counter_trips[2] = {0, 0};
};
}  // namespace trip
