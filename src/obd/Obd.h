// OBD-II (UDS service 0x22) poller for the Ford F-150 Lightning over an ELM327-compatible adapter: USB serial (vLinker FS) or Bluetooth Classic RFCOMM (port "bt:<address>").
// Own thread, own USB device; never touches the Android Auto path. Values are published as a Snapshot with a timestamp per field;
// a field older than ~3x its poll interval is "stale" and the UI shows a dash, never a frozen number.
// Request table and formulas: skill reference obd2-lightning-pids.md (pelican.clutch.engineering, confirmed on 2022-2025 trucks).
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace obd {

struct Field {
    double v = 0;          // decoded value in the unit named in Snapshot
    int64_t at_ms = 0;     // steady clock (ms) of the last good reply; 0 = never
    bool ok = false;       // true once a reply has decoded at least once
    bool fresh(int64_t now_ms, int max_age_ms) const { return ok && now_ms - at_ms <= max_age_ms; }
};

// Named-state decodes (raw byte kept in Field::v).
enum ChargingState { CHG_NOT_READY = 0, CHG_READY = 1, CHG_FAULT = 2, CHG_WAIT = 3, CHG_PRE_COND = 4, CHG_CHARGING = 5, CHG_DONE = 6, CHG_EXT = 7, CHG_INIT = 8 };
enum ThermalMode { THM_OFF = 0, THM_EQUALIZE = 1, THM_COOLANT_FLOW = 2, THM_COOLANT_FAN = 3, THM_COOLANT_MODERATE = 4, THM_COOLANT_MAX = 5, THM_HEAT = 15 };
const char* chargingStateName(int v);
const char* thermalModeName(int v);
const char* heaterModeName(int v);
const char* balanceName(int v);   // 4818: idle, balancing, done, or why it stopped or was refused

struct Snapshot {
    int64_t now_ms = 0;
    // link
    bool port_present = false;        // the adapter's serial device exists and is open
    bool adapter_ok = false;          // ELM init answered
    bool vehicle_awake = false;       // at least one module answered within the last 10 s
    std::string port;                 // device path in use
    uint32_t requests = 0, replies = 0, errors = 0;
    Field port_v;        // V        the adapter's own reading of the 12 V at the OBD port (ATRV): read while the truck is silent too, so ~14.5 V says it
                         //          still charges (it tops up its 12 V battery while charging) and ~12.7 V that it stopped
    // high-voltage battery (BECM 7E4)
    Field pack_v;        // V        480D
    Field pack_a;        // A        48F9 (fallback 480A if 48F9 never answers); positive = discharge (verify on first drive)
    Field pack_kw;       // kW       derived: pack_v * pack_a / 1000 (same sign as pack_a)
    Field soc;           // %        4845 the DISPLAYED state of charge (0.5 % steps): what the dash and Android Auto show, and what the whole bridge uses
    Field soc_hvb;       // %        4801 the battery's ACTUAL state of charge (0.002 % steps): the pack's own scale, not the usable window the dash shows (Energy page row only)
    Field energy_kwh;    // kWh      4848 energy remaining
    Field soh;           // %        490C
    Field cap_ah;        // Ah       485C
    Field throughput_ah; // Ah       485D lifetime charge throughput
    Field cap_spread_ah; // Ah       486E capacity between the strongest and weakest module (0.1 Ah). 2.0 Ah on 2027-01-01 (about 0.5 % of 485C)
    Field bal_state;     // enum     4818 cell balancing (balanceName). 1 (active) on 2027-01-01, at 69.5 %, the day after a charge
    Field mod_v_min;     // V        4840
    Field mod_v_avg;     // V        4841
    Field soc_spread;    // %        483E
    Field t_pack;        // C        4800
    Field t_max, t_min, t_range, t_avg;   // C   4808 bytes 0..3
    Field t_coolant_in;  // C        4846
    Field chg_state;     // enum     484F
    Field chg_status;    // enum     484D
    Field chg_power_limit_kw; // kW  48FB what the pack allows in right now (why a charger tapers)
    Field soc_target;    // %        05A1 charge target the vehicle is set to
    Field chg_a_req, chg_v_req;   // A (4842 /100), V (4844 x2): what the pack asks of the charger
    Field chg_out_a;     // A        4850 charger output current measured
    // charger (SOBDM 7E2): polled every 5 s while plugged in, every 60 s otherwise
    Field evse_v, evse_a, evse_hz;      // 485E /100 V, 485F A, 4860 /2 Hz: AC input
    Field evse_a2;       // A        485F on 7D2: the SECOND onboard charger's AC input (dual-charger trucks: 2023 Lightning ER, 80 A). Measured 2026-12-21
                         //          on an 80 A station: 7E2 39 A + 7D2 41 A; 7D2's own output (4850) was 24 A of the pack's 48 A. Never fresh on a one-charger truck
    // The A/C compressor's draw from the HV bus, kW, estimated from 99AB by the curve fitted on 2026-12-27 (pack amps above the baseline against 99AB, one
    // session at 55 F, parked; it includes a little blower power). -1 = not read.
    double ac_kw(int64_t now) const;
    double evse_a_total(int64_t now) const { return (evse_a.fresh(now, 30000) ? evse_a.v : 0) + (evse_a2.fresh(now, 30000) ? evse_a2.v : 0); }
    Field pilot_duty;    // %        4861 /2: what the EVSE offers (amps = duty x 0.6 for 10..85 %)
    Field chg_out_v;     // V        484A /100
    Field chg_out_kw_max;// kW       48C4 /20 charger maximum power
    Field chg_in_kw_avail; // kW     484E /200 input power available
    Field coupler_ac_c;  // C        4888 -40
    Field coupler_dc1_c, coupler_dc3_c;   // C  4897 / 48A4 -40
    Field dc_status;     // enum     489E
    Field prox_status;   // enum     4862 (cable proximity)
    Field charger_status;// enum     484D @7E2 (HV charger status)
    // thermal / drive (PCM 7E6)
    Field thermal_mode;  // enum     48E0
    Field heater_mode;   // enum     48DF
    Field heater_kw;     // kW       48DE
    Field motor_coil_c;  // C        481F
    Field inverter_c;    // C        4824
    // 12 V system (BCM 726, DCDC 746)
    Field lv_v;          // V        402A
    Field lv_a;          // A        402B (negative = discharging)
    Field lv_soc;        // %        4028
    Field lv_age_h;      // h        4027
    Field lv_quiescent_ma; // mA     4025
    Field lv_state;      // enum?    420A battery state detection status (raw)
    Field dcdc_out_a;    // A        4836
    // A/C compressor (7C7, reply 7CF): 99AB signed / 32767 x 100. Found 2026-12-27: 0 off, ~27 at the start, ~5 at light load, ~10 at full speed.
    // Not the HV current: at light load it reads ~5 A while the pack's current rises ~1 A, so ac_kw() goes by a curve fitted against the pack.
    Field comp_a;        // A        99AB @7C7
    // environment / distance
    Field t_ext;         // C        DD05 @7E2
    Field t_int;         // C        DD04 @7E2
    Field odo_km;        // km       DD01 @7E0
    Field speed_obd_mps; // m/s      1505 @7E0 (val/128 km/h): fallback speed when the vehicle's AA sensor channel is not up
    // derived efficiency (speed comes from the vehicle's AA sensor channel via setSpeedMps())
    Field mi_per_kwh_30s;  // mi/kWh over a 30 s sliding window; v < 0 means net regen in the window (UI shows "regen")
    Field speed_mps;       // speed used for the window: Sync's sensor channel when fresh (<3 s), else speed_obd_mps
    bool speed_from_obd = false;
    // helpers
    bool preconditioning() const;   // chg_state == PRE_COND, or thermal_mode in {HEAT, COOLANT_*} (pack being actively conditioned)
    bool plugged() const;           // a charging cable is connected (chg_state in READY/WAIT/PRE_COND/CHARGING/DONE/EXT, or prox_status != 0)
    bool charging() const;          // energy going into the pack (chg_state CHARGING/EXT, or pack_a < -2 A while plugged)
    double evse_offer_a() const;    // amps offered by the EVSE from the pilot duty cycle (0 if unknown / DC)
};

class Poller {
public:
    struct Options {
        std::string port;                 // empty = first /dev/serial/by-id/* (or /dev/ttyUSB0, /dev/ttyACM0)
        int baud = 115200;
        bool log_raw = false;             // log every request/reply line (first drive)
        std::string log_prefix = "[Obd]";
        bool truck_clock = true;          // set the Pi's clock from the truck's DD00 count when NTP has not synced it (TruckClock.h)
        std::string truck_clock_epoch_file;   // where a re-measured epoch is kept ("" = not kept)
        int tester_present_ms = 2000;     // while awake and plugged in: UDS tester present (3E 80) to the OBD functional address 7DF this often, 0 = never.
                                          // An experiment: the truck went silent ~15-25 min after lock while still charging, and a phone scan app kept it talking.
        // EXPERIMENT, off unless modules are listed: from the truck's first answer (so before it is locked) and while it is not moving, open a UDS extended diagnostic session (10 03) on each of these modules and keep it
        // open with tester present (3E 00, answered, so a dropped session shows) every keep_session_ms; back to the default session (10 01) while the truck moves. Does an
        // open session keep the truck answering past the ~15 min after lock (2026-12-23: plain reads and 3E 80 to 7DF did not)? Every change is logged.
        std::vector<uint16_t> keep_session_modules;
        int keep_session_ms = 2000;
    };
    explicit Poller(Options o);
    ~Poller();
    void start();
    void stop();
    Snapshot snapshot() const;
    void setPort(const std::string& port);   // switch adapter at runtime ("" = auto-discover again): the current link is closed and the new one opened within ~2 s
    void setSpeedMps(double mps);      // from the AA sensor channel (type 5 speed, m/s)
    std::string debugLine() const;     // one line for the Debug page: port, link state, counters
private:
    struct Impl; std::unique_ptr<Impl> impl_;
};

// Options::port may name a Bluetooth Classic (RFCOMM/SPP) ELM327 instead of a serial device: "bt:AA:BB:CC:DD:EE:FF" or "bt:AA:BB:CC:DD:EE:FF/3"
// (RFCOMM channel, default 1). `addr` receives the six bytes in text order. False if the string is not of that form.
bool parseBluetoothPort(const std::string& port, uint8_t addr[6], int& channel);

// Pure decode helpers (unit-tested without hardware): payload = data bytes AFTER the 0x62 DID DID echo.
// Returns false when the payload is too short.
bool decode(uint16_t module, uint16_t did, const std::vector<uint8_t>& payload, Snapshot& s, int64_t now_ms);

}  // namespace obd
