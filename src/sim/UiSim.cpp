// ui-sim: the bridge's real on-screen UI (UiController, Menu, the renderer) driven by a simulated truck, shown in a web browser.
//
//   build/ui-sim [--port 8090] [--bind 0.0.0.0] [--config /etc/aa-bridge/aa-bridge.conf] [--set key=value ...] [--fresh] [--speed N]
//   (--speed N: N simulated seconds per real second, for a whole charge in a few minutes)
//   then open http://<pi>:8090 on the PC.
//
// What is real: everything that decides what the truck screen shows (layout, pages, tabs, the Trips tab with Trip A / B, toasts, Settings, Debug) is the bridge's
// own code, drawn by its own renderer, at the truck's own window size (read from window.conf). The overlay is sent to the browser as a PNG; where it is transparent
// the browser draws a mock Android Auto picture. Mouse / touch in the browser goes to UiController::onTouch exactly like the truck's touch screen.
// What is simulated: the truck. A 1 Hz model (speed, gear, pack power from speed and acceleration, state of charge, AC / DC charging to the target, temperatures,
// 12 V, GPS; a DC fast charge follows the DcModel, run a little warmer than the truck reports so the Charging tab's prediction is not exactly right) feeds the same inputs main does (setEnergy, setVehicleSnapshot, setTruckSensor, the trip log, the event detector, the efficiency history).
//
// Safe to run on the Pi beside the bridge: it never opens the USB gadget, Bluetooth, the OBD adapter or the door service, and everything it writes (prefs,
// trips.db, status, control fifo) is under its own directory (/tmp/aa-ui-sim). Debug > Restart / Reboot / Shutdown only log (Config::ui_sim).
// The config is only read: with sudo it can read the root-only /etc/aa-bridge/aa-bridge.conf and show your exact setup; without, it uses defaults (OBD on).
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <gst/gst.h>
#include "../Config.h"
#include "../compositor/Compositor.h"
#include "../trip/Consumption.h"
#include "../trip/DcModel.h"
#include "../trip/EventDetector.h"
#include "../trip/TripCounters.h"
#include "../trip/TripLog.h"
#include "../trip/TripStore.h"
#include "../trip/TripView.h"
#include "../ui/UiController.h"
#include "UiSimPage.h"

namespace {

std::atomic<bool> g_run{true};
int64_t nowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// ---- PNG (RGBA8, straight alpha) -----------------------------------------------------------------------------------------------------------------------
void be32(std::string& o, uint32_t v) { o += (char)(v >> 24); o += (char)(v >> 16); o += (char)(v >> 8); o += (char)v; }
void chunk(std::string& o, const char* type, const std::string& data) {
    be32(o, (uint32_t)data.size()); const std::string td = std::string(type, 4) + data; o += td;
    be32(o, (uint32_t)crc32(0, (const Bytef*)td.data(), (uInt)td.size()));
}
std::string png(const std::vector<uint8_t>& rgba, int w, int h) {
    std::string raw; raw.reserve((size_t)(w * 4 + 1) * h);
    for (int y = 0; y < h; ++y) { raw += '\0'; raw.append((const char*)rgba.data() + (size_t)y * w * 4, (size_t)w * 4); }
    uLongf n = compressBound((uLong)raw.size()); std::string z(n, '\0');
    if (compress2((Bytef*)&z[0], &n, (const Bytef*)raw.data(), (uLong)raw.size(), 2) != Z_OK) return "";
    z.resize(n);
    std::string ihdr; be32(ihdr, (uint32_t)w); be32(ihdr, (uint32_t)h); ihdr += (char)8; ihdr += (char)6; ihdr += '\0'; ihdr += '\0'; ihdr += '\0';
    std::string o("\x89PNG\r\n\x1a\n", 8); chunk(o, "IHDR", ihdr); chunk(o, "IDAT", z); chunk(o, "IEND", "");
    return o;
}

// ---- the simulated truck --------------------------------------------------------------------------------------------------------------------------------
enum class Scene { Park, Drive, ChargeAc, ChargeDc, Asleep };
const char* sceneName(Scene s) { return s == Scene::Drive ? "drive" : s == Scene::ChargeAc ? "charge_ac" : s == Scene::ChargeDc ? "charge_dc" : s == Scene::Asleep ? "asleep" : "park"; }

struct Truck {
    Scene scene = Scene::Park;
    int gear = 101;                          // 100 drive, 101 park, 102 reverse, 0 neutral (the sensor channel's codes)
    double target_mph = 45, mph = 0, kw = 0;
    double soc = 72, soc_target = 90;        // displayed SOC (%), charge target
    double cap_kwh = 131;                    // usable pack energy at 100 % displayed (extended range)
    double ac_kw = 11.5, dc_kw = 150;        // charger power offered
    double deliver = 100, ask_kw = 0;        // % of what the pack asks for that the charger actually gives (below 90: "charger-limited"); what the pack asks for (kW)
    double out_f = 60, pack_c = 24, lv_v = 13.9;
    bool night = false, phone = true, precond = false;
    double lat = 37.4220, lon = -122.0841, hdg = 90, odo_km = 12000;
    int chg_s = 0;                           // seconds since plugged in
    std::vector<trip::dc::Step> dc_run; int dc_s = 0; double dc_pin = -999;   // a DC charge: the model's run from where it began charging, seconds into it, the pins (C)
    std::string trip_state = "none";
};

double energyKwh(const Truck& t) { return t.soc / 100.0 * t.cap_kwh; }

std::string jstr(const std::string& s) {
    std::string o = "\""; for (char c : s) { if (c == '"' || c == '\\') o += '\\'; if ((unsigned char)c >= 0x20) o += c; } return o + "\""; }

std::string stateJson(const Truck& t, int win_w, int win_h) {
    char b[1024];
    std::snprintf(b, sizeof b,
        "{\"scene\":%s,\"gear\":%d,\"target_mph\":%.1f,\"mph\":%.1f,\"kw\":%.1f,\"soc\":%.1f,\"soc_target\":%.0f,\"ac_kw\":%.1f,\"dc_kw\":%.0f,"
        "\"deliver\":%.0f,\"out_f\":%.0f,\"pack_c\":%.1f,\"lv_v\":%.2f,\"night\":%s,\"phone\":%s,\"precond\":%s,\"trip\":%s,\"win_w\":%d,\"win_h\":%d}",
        jstr(sceneName(t.scene)).c_str(), t.gear, t.target_mph, t.mph, t.kw, t.soc, t.soc_target, t.ac_kw, t.dc_kw, t.deliver, t.out_f, t.pack_c, t.lv_v,
        t.night ? "true" : "false", t.phone ? "true" : "false", t.precond ? "true" : "false", jstr(t.trip_state).c_str(), win_w, win_h);
    return b;
}

// one second of the truck: speed toward the target, power from speed and acceleration, charge, temperatures, position
void step(Truck& t) {
    const double prev = t.mph;
    const bool drive = t.scene == Scene::Drive, charging = t.scene == Scene::ChargeAc || t.scene == Scene::ChargeDc;
    if (drive) {
        if (t.gear == 101) t.gear = 100;
        const double want = t.gear == 102 ? std::min(5.0, t.target_mph) : t.gear == 0 ? 0 : t.target_mph;
        t.mph += std::clamp(want - t.mph, -7.0, 4.0);
    } else { t.mph = std::max(0.0, t.mph - 10); if (t.mph == 0 && t.scene != Scene::Drive) t.gear = 101; }
    const double v = t.mph * 0.44704, a = (t.mph - prev) * 0.44704;                                  // m/s, m/s^2 over the second
    if (charging) {
        t.chg_s++;
        const bool full = t.soc >= t.soc_target;
        if (t.scene == Scene::ChargeDc && t.chg_s >= 4 && !full) {                                    // DC: the fast-charge model, a little warmer than the truck says
            if (t.dc_run.empty()) {
                trip::dc::In in; in.start = t.soc; in.end = t.soc_target; in.pack = t.pack_c + 1 + 3; in.tmin = t.pack_c - 1 + 2; in.out = (t.out_f - 32) * 5 / 9;
                if (t.dc_kw < 150) in.kw = t.dc_kw;
                t.dc_run = trip::dc::run(in); t.dc_s = 0;
            }
            const double ts = t.dc_s++; const size_t i = (size_t)(ts / 10); const double f = (ts - i * 10.0) / 10.0;
            if (t.dc_run.empty() || i + 1 >= t.dc_run.size()) { t.ask_kw = 0; t.kw = 0; t.soc = std::max(t.soc, t.soc_target); }
            else {
                const auto& a = t.dc_run[i]; const auto& b = t.dc_run[i + 1];
                const double p = a.kw + (b.kw - a.kw) * f;
                t.ask_kw = p; t.kw = -p * t.deliver / 100.0;
                t.soc = std::min(100.0, t.soc + (b.s - a.s) / 10.0 * t.deliver / 100.0);
                t.pack_c = a.pack - 3 - 1 + (b.pack - a.pack) * f; t.dc_pin = a.pin + (b.pin - a.pin) * f;
            }
        } else {
        double p = t.scene == Scene::ChargeAc ? t.ac_kw : 0;
        if (t.chg_s < 4 || full) p = 0;                                                              // the handshake, then done
        t.ask_kw = p; p *= t.deliver / 100.0;                                                        // the pack asks for p; a weak charger gives less
        t.kw = -p; t.soc = std::min(100.0, t.soc + p / 3600.0 / t.cap_kwh * 100.0);
        }
    } else {
        t.chg_s = 0; t.dc_run.clear(); t.dc_pin = -999;
        double p = t.scene == Scene::Asleep ? 0 : 0.8 + (t.precond ? 6.0 : 0);                     // accessories (and the heater while preconditioning)
        if (v > 0.2) p += 0.6 + 0.16 * t.mph + 0.0032 * t.mph * t.mph;                              // rolling + aero, ~2.3 mi/kWh at 70 mph
        p += 3000.0 * a * v / 1000.0 * (a < 0 ? 0.7 : 1.1);                                          // accelerating costs, braking regenerates (70 %)
        t.kw = std::max(-120.0, p);
        t.soc = std::max(0.0, t.soc - t.kw / 3600.0 / t.cap_kwh * 100.0);
    }
    if (!(t.scene == Scene::ChargeDc && !t.dc_run.empty())) t.pack_c += std::fabs(t.kw) * 0.0004 + (t.precond ? 0.01 : 0) - (t.pack_c - (t.out_f - 32) * 5 / 9 - 8) * 0.0005;   // ~1 C per 10 min at highway power, slowly back toward outside + 8
    t.lv_v = t.scene == Scene::Asleep ? std::max(12.4, t.lv_v - 0.002) : 13.9;
    if (v > 0) {                                                                                   // drive a lazy loop
        t.hdg = std::fmod(t.hdg + (t.gear == 102 ? 0 : 2.0) + 360.0, 360.0);
        const double d = (t.gear == 102 ? -v : v), r = t.hdg * M_PI / 180.0;
        t.lat += d * std::cos(r) / 111320.0; t.lon += d * std::sin(r) / (111320.0 * std::cos(t.lat * M_PI / 180.0));
        t.odo_km += std::fabs(d) / 1000.0;
    }
}

void fillObd(const Truck& t, obd::Snapshot& s, int64_t now) {
    s = obd::Snapshot(); s.now_ms = now; s.port = "simulated";
    const bool awake = t.scene != Scene::Asleep;
    s.port_present = s.adapter_ok = true; s.vehicle_awake = awake;
    if (!awake) return;                                                                            // a sleeping truck answers nothing
    auto set = [&](obd::Field& f, double v) { f.v = v; f.at_ms = now; f.ok = true; };
    const double pv = 330 + t.soc * 0.9;
    set(s.pack_v, pv); set(s.pack_a, t.kw * 1000.0 / pv); set(s.pack_kw, t.kw);
    set(s.soc, std::round(t.soc * 2) / 2); set(s.soc_hvb, 4 + t.soc * 0.92); set(s.energy_kwh, energyKwh(t));
    set(s.soh, 98.5); set(s.cap_ah, 228.4); set(s.mod_v_min, 3.70 + t.soc * 0.0045); set(s.mod_v_avg, 3.71 + t.soc * 0.0045); set(s.soc_spread, 0.4);
    set(s.t_pack, t.pack_c); set(s.t_max, t.pack_c + 1); set(s.t_min, t.pack_c - 1); set(s.t_avg, t.pack_c); set(s.t_range, 2); set(s.t_coolant_in, t.pack_c - 2);
    const bool plugged = t.scene == Scene::ChargeAc || t.scene == Scene::ChargeDc;
    int cs = obd::CHG_NOT_READY;
    if (plugged) cs = t.chg_s < 4 ? obd::CHG_READY : t.soc >= t.soc_target ? obd::CHG_DONE : obd::CHG_CHARGING;
    else if (t.precond) cs = obd::CHG_PRE_COND;
    set(s.chg_state, cs); set(s.prox_status, plugged ? 1 : 0); set(s.soc_target, t.soc_target);
    set(s.thermal_mode, t.precond ? obd::THM_HEAT : std::fabs(t.kw) > 60 ? obd::THM_COOLANT_FAN : obd::THM_OFF);
    if (t.precond) set(s.heater_kw, 5.8);
    if (plugged) {
        set(s.chg_power_limit_kw, t.scene == Scene::ChargeDc ? 155 : 19.2);
        if (t.scene == Scene::ChargeAc) { set(s.evse_v, 241); set(s.evse_a, -t.kw * 500 / 241); set(s.evse_a2, -t.kw * 500 / 241); set(s.evse_hz, 60); set(s.pilot_duty, 80); set(s.chg_out_v, pv); set(s.chg_out_a, -t.kw * 1000 / pv); }
        set(s.chg_a_req, t.ask_kw * 1000 / pv); set(s.chg_v_req, pv + 10);
        set(s.dc_status, t.scene == Scene::ChargeDc ? 1 : 0);
        if (t.scene == Scene::ChargeDc) { const double pin = t.dc_pin > -900 ? t.dc_pin : (t.out_f - 32) * 5 / 9 + 9; set(s.coupler_dc1_c, pin); set(s.coupler_dc3_c, pin - 1.5); }
    }
    set(s.motor_coil_c, t.pack_c + t.mph * 0.3); set(s.inverter_c, t.pack_c + t.mph * 0.2);
    set(s.lv_v, t.lv_v); set(s.lv_a, t.scene == Scene::Asleep ? -0.3 : 25); set(s.lv_soc, 88); set(s.dcdc_out_a, 45);
    set(s.t_ext, (t.out_f - 32) * 5 / 9); set(s.t_int, 21); set(s.odo_km, std::floor(t.odo_km));
    set(s.speed_mps, t.mph * 0.44704);
}

void fillVehicle(const Truck& t, vehicle::Snapshot& v, int64_t now) {
    v.now_ms = now;
    if (t.scene == Scene::Asleep) return;                                                          // the sensor channel goes quiet: the old values go stale
    v.speed_mps.set(t.mph * 0.44704, now); v.gear.set(t.gear, now); v.parking_brake.set(t.gear == 101, now); v.night.set(t.night, now);
    v.driving_status.set(t.mph > 1 ? 26 : 0, now); v.cruise_engaged.set(false, now);
    v.lat.set(t.lat, now); v.lon.set(t.lon, now); v.alt_m.set(42, now); v.accuracy_m.set(4, now); v.loc_speed_mps.set(t.mph * 0.44704, now); v.bearing_deg.set(t.hdg, now);
    v.sats_in_use.set(9, now); v.sats_in_view.set(14, now);
    v.batt_wh.set(energyKwh(t) * 1000, now); v.batt_cap_wh.set(t.cap_kwh * 1000, now); v.batt_pct.set(t.soc, now);
    v.range_m.set(energyKwh(t) * 2.4 * 1609.344, now); v.ext_temp_c.set((t.out_f - 32) * 5 / 9, now);
}

// a few finished records so the Trips tab is not empty on the first start
void seed(trip::TripStore& st) {
    if (!st.recent(1).empty()) return;
    const int64_t now = (int64_t)time(nullptr);
    auto trip = [&](int n, double mi, double out, double regen, int64_t ago_s, double s0, double s1) {
        trip::Record r; r.kind = trip::Record::TRIP; r.id = "sim-t" + std::to_string(n); r.boot_id = "sim";
        r.start_wall_s = now - ago_s; r.end_wall_s = r.start_wall_s + (int64_t)(mi / 38 * 3600); r.start_mono_ms = 1000; r.end_mono_ms = 1000 + (r.end_wall_s - r.start_wall_s) * 1000;
        r.dist_km = mi * 1.609344; r.kwh_out = out; r.kwh_regen = regen; r.soc_start = s0; r.soc_end = s1; r.kwh_rem_start = s0 * 1.31; r.kwh_rem_end = s1 * 1.31;
        r.max_kph = 110; r.t_ext_start_c = 14; r.t_ext_end_c = 16; r.t_pack_start_c = r.t_pack_end_c = 24; r.t_pack_max_c = 27; r.coverage = 0.98; r.end_reason = "asleep";
        st.append(r);
    };
    trip(1, 23.4, 11.2, 1.4, 3 * 86400, 88, 80);
    trip(2, 8.1, 3.9, 0.6, 2 * 86400 + 7200, 80, 77);
    trip::Record c; c.kind = trip::Record::CHARGE; c.id = "sim-c1"; c.boot_id = "sim"; c.start_wall_s = now - 2 * 86400; c.end_wall_s = c.start_wall_s + 14400;
    c.start_mono_ms = 1000; c.end_mono_ms = 1000 + 14400000; c.kwh_pack = 18.2; c.kwh_by_soc = 18.0; c.charge_s = 5700; c.avg_kw = 11.5; c.peak_kw = 11.6; c.soc_start = 77; c.soc_end = 90; c.soc_target = 90;
    c.evse_v_avg = 241; c.evse_a_max = 48; c.t_pack_start_c = 20; c.t_pack_end_c = 26; c.coverage = 0.99; c.end_reason = "complete"; st.append(c);
    trip(3, 41.7, 17.9, 2.2, 86400, 90, 76);
    trip(4, 5.2, 2.6, 0.5, 5 * 3600, 76, 74);
}

// ---- HTTP ---------------------------------------------------------------------------------------------------------------------------------------------
std::string urlDecode(const std::string& s) {
    std::string o; for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') o += ' ';
        else if (s[i] == '%' && i + 2 < s.size()) { o += (char)std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16); i += 2; }
        else o += s[i]; }
    return o;
}
std::map<std::string, std::string> query(const std::string& q) {
    std::map<std::string, std::string> m; std::stringstream ss(q); std::string kv;
    while (std::getline(ss, kv, '&')) { const size_t e = kv.find('='); if (e == std::string::npos) m[urlDecode(kv)] = ""; else m[urlDecode(kv.substr(0, e))] = urlDecode(kv.substr(e + 1)); }
    return m;
}
void reply(int fd, int code, const char* type, const std::string& body, const std::string& extra = "") {
    char h[512]; std::snprintf(h, sizeof h, "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\nConnection: close\r\n%s\r\n",
                               code, code == 200 ? "OK" : code == 204 ? "No Content" : code == 404 ? "Not Found" : "Bad Request", type, body.size(), extra.c_str());
    std::string o = h; o += body; size_t off = 0;
    while (off < o.size()) { const ssize_t n = ::send(fd, o.data() + off, o.size() - off, MSG_NOSIGNAL); if (n <= 0) break; off += (size_t)n; }
}

}  // namespace

int main(int argc, char** argv) {
    int port = 8090; std::string bind_addr = "0.0.0.0", conf_path = "/etc/aa-bridge/aa-bridge.conf", dir = "/tmp/aa-ui-sim"; bool fresh = false; int speed = 1;
    std::vector<std::string> sets;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--port") port = std::atoi(next().c_str());
        else if (a == "--bind") bind_addr = next();
        else if (a == "--config") conf_path = next();
        else if (a == "--dir") dir = next();
        else if (a == "--set") sets.push_back(next());
        else if (a == "--fresh") fresh = true;
        else if (a == "--speed") speed = std::clamp(std::atoi(next().c_str()), 1, 60);
        else { std::printf("usage: ui-sim [--port 8090] [--bind 0.0.0.0] [--config file] [--dir /tmp/aa-ui-sim] [--set key=value]... [--fresh] [--speed N]\n"); return a == "--help" || a == "-h" ? 0 : 2; }
    }
    signal(SIGINT, [](int) { g_run = false; }); signal(SIGTERM, [](int) { g_run = false; }); signal(SIGPIPE, SIG_IGN);
    gst_init(&argc, &argv);
    if (fresh) (void)::system(("rm -rf '" + dir + "'").c_str());
    ::mkdir(dir.c_str(), 0755);

    // the bridge's config (read only), with every path that could reach the running bridge or the Pi pointed at the simulator's own directory
    std::string text;                                                                          // the config file (if readable) plus the --set lines, through the real parser
    { std::ifstream f(conf_path);
      if (f.is_open()) { std::stringstream ss; ss << f.rdbuf(); text = ss.str(); std::cout << "[Sim] config: " << conf_path << std::endl; }
      else { text = "camera_enable=0\nobd_enable=1\n"; std::cout << "[Sim] cannot read " << conf_path << " (root only: run with sudo for your exact setup); using defaults with OBD on, no camera" << std::endl; } }
    for (const auto& s : sets) text += "\n" + s;
    Config cfg;
    { const std::string tmp = dir + "/config.tmp"; const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
      if (fd >= 0) { (void)!::write(fd, text.data(), text.size()); ::close(fd); cfg = Config::load(tmp); ::unlink(tmp.c_str()); } }
    const std::string real_prefs = cfg.prefs_path, real_window = cfg.window_cache_path.empty() ? "/etc/aa-bridge/window.conf" : cfg.window_cache_path;
    cfg.ui_sim = true; cfg.calib = false; cfg.phone_test = true;
    cfg.prefs_path = dir + "/prefs.conf"; cfg.control_fifo = dir + "/control"; cfg.status_path = dir + "/status.json";
    cfg.door_socket_path = ""; cfg.door_widget = false; cfg.window_cache_path = ""; cfg.sensor_cache_path = ""; cfg.sdreq_file = "";
    cfg.viz_dir = dir + "/none"; cfg.gallery_dir = dir + "/none"; cfg.uniqlock_dir = dir + "/none";
    cfg.trip_log_dir = dir; cfg.telemetry_conf = dir + "/telemetry.conf.absent";
    { std::ifstream have(cfg.prefs_path); std::ifstream src(real_prefs); if (!have.is_open() && src.is_open()) { std::ofstream d(cfg.prefs_path); d << src.rdbuf(); std::cout << "[Sim] prefs copied from " << real_prefs << std::endl; } }

    int wx = 0, wy = 0, ww = 0, wh = 0;                                                        // the truck's window, as the bridge cached it
    { std::ifstream f(real_window); if (!(f >> wx >> wy >> ww >> wh) || ww <= 0 || wh <= 0) ww = wh = 0; }
    if (ww > 0 && (wx + ww > cfg.video_width || wy + wh > cfg.video_height)) {                // the window was announced for a bigger frame (no readable config): the smallest Sync 4 size that holds it
        for (const auto& sz : {std::make_pair(800, 480), std::make_pair(1280, 720), std::make_pair(1920, 1080)})
            if (wx + ww <= sz.first && wy + wh <= sz.second) { cfg.video_width = sz.first; cfg.video_height = sz.second; break; }
        std::cout << "[Sim] video size " << cfg.video_width << "x" << cfg.video_height << " (to hold the cached window)" << std::endl;
    }
    auto comp = std::make_shared<Compositor>(cfg);                                              // never started: no pipeline, no USB
    auto ui = std::make_shared<ui::UiController>(cfg, comp);
    if (ww > 0) { ui->setVisibleWindow(wx, wy, ww, wh); std::cout << "[Sim] truck window " << ww << "x" << wh << " at " << wx << "," << wy << " (from " << real_window << ")" << std::endl; }
    ui->start();

    std::mutex tm; Truck truck;
    std::atomic<unsigned> counter_reset{0};
    ui->setPreconditionSink([&](bool on) { std::lock_guard<std::mutex> l(tm); truck.precond = on; });
    ui->setTripCounterReset([&](int w) { if (w == 0 || w == 1) counter_reset.fetch_or(1u << w); });

    // the trip log, the store, Trip A / B, the event toasts and the efficiency history: the bridge's own classes
    trip::TripStore store(cfg.trip_log_dir, cfg.telemetry_conf); store.setMergeGap(cfg.trip_merge_gap_s);
    if (!store.init()) std::cout << "[Sim] trip store in " << dir << " not usable" << std::endl;
    seed(store);
    trip::TripLog::Cfg tc; tc.pack_sign = 1.0; tc.boot_id = "simulator0"; trip::TripLog tlog(tc);
    trip::TripCounters counters; counters.parse(store.readCounters());
    trip::EventDetector events(trip::EventConfig::from(cfg));
    trip::Consumption cons;
    ui->setTrackLookup([&store](const std::string& id, std::vector<trip::Point>& out) { return store.track(id, out); });

    std::thread sim([&] {
        bool phone_was = false; int64_t next = nowMs(); const int64_t real0 = next; int64_t vnow = next; const int64_t wall0 = (int64_t)time(nullptr);
        while (g_run) {
            next += 1000 / speed; std::this_thread::sleep_until(std::chrono::steady_clock::time_point(std::chrono::milliseconds(next)));
            vnow += 1000; const int64_t now = speed == 1 ? nowMs() : vnow; Truck t;   // --speed: the truck's clock runs N times faster
            { std::lock_guard<std::mutex> l(tm); step(truck); t = truck; }
            if (t.phone != phone_was) { ui->setPhonePresent(t.phone); phone_was = t.phone; }
            obd::Snapshot s; fillObd(t, s, now); vehicle::Snapshot v; fillVehicle(t, v, now);
            const bool awake = t.scene != Scene::Asleep;
            if (awake) {
                ui->setVehicleSnapshot(v);
                ui->setTruckSensor(1, t.gear == 102); ui->setTruckSensor(2, t.mph > 1); ui->setTruckSensor(3, t.gear); ui->setTruckSensor(4, t.gear == 101);
                ui->setTruckSensor(5, (int)(t.mph * 447.04)); ui->setTruckSensor(7, t.night);
            }
            ui->setEnergy(s);
            for (const trip::Event& e : events.tick(s)) { std::cout << "[Event] " << e.text << std::endl; if (cfg.toast_enable) ui->pushToast(e.text, e.severity, e.icon); }
            cons.tick(now, t.mph * 0.44704, awake ? t.kw : NAN); ui->setConsumption(cons.view());
            const int64_t wall = speed == 1 ? (int64_t)time(nullptr) : wall0 + (vnow - real0) / 1000;
            tlog.tick(s, awake ? &v : nullptr, wall);
            bool cc = false;
            for (const trip::Record& r : tlog.drain()) { std::cout << "[Sim] finished " << (r.kind == trip::Record::TRIP ? "trip " : "charge ") << r.id << " (" << r.end_reason << ")" << std::endl; store.append(r); cc |= counters.add(r); }
            const trip::Record open = tlog.tripOpen() ? tlog.currentTrip() : trip::Record();
            if (const unsigned req = counter_reset.exchange(0)) for (int i = 0; i < 2; ++i) if (req & (1u << i)) { counters.reset(i, wall, tlog.tripOpen() ? &open : nullptr); cc = true; std::cout << "[Sim] " << trip::TripCounters::name(i) << " reset" << std::endl; }
            if (cc) store.writeCounters(counters.serialize());
            trip::TripView tv; tv.have = true; tv.trip_open = tlog.tripOpen(); tv.charge_open = tlog.chargeOpen();
            if (tv.trip_open) tv.cur_trip = open;
            if (tv.charge_open) tv.cur_charge = tlog.currentCharge();
            tv.counters = true; for (int i = 0; i < 2; ++i) tv.counter[i] = counters.view(i, tv.trip_open ? &open : nullptr, &tv.counter_trips[i]);
            tv.recent = store.recent(40); ui->setTripView(tv);
            { std::lock_guard<std::mutex> l(tm); truck.trip_state = tlog.tripOpen() ? "trip open" : tlog.chargeOpen() ? "charge open" : "none"; }
        }
        tlog.flush((int64_t)time(nullptr));
        for (const trip::Record& r : tlog.drain()) { store.append(r); if (counters.add(r)) store.writeCounters(counters.serialize()); }
    });

    // ---- the web server (one request per connection; the page polls) ----
    const int ls = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0); int one = 1; ::setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port);
    if (::inet_pton(AF_INET, bind_addr.c_str(), &a.sin_addr) != 1 || ::bind(ls, (sockaddr*)&a, sizeof a) != 0 || ::listen(ls, 16) != 0) {
        std::cerr << "[Sim] cannot listen on " << bind_addr << ":" << port << ": " << std::strerror(errno) << std::endl; g_run = false; sim.join(); ui->stop(); return 1; }
    char host[256] = {0}; ::gethostname(host, sizeof host - 1);
    std::cout << "[Sim] open http://" << host << ".local:" << port << "/ in a browser (Ctrl+C stops)" << std::endl;
    std::string png_cache; unsigned png_seq = ~0u; int win_w = 0, win_h = 0;
    while (g_run) {
        fd_set rs; FD_ZERO(&rs); FD_SET(ls, &rs); timeval tvl{0, 300000};
        if (::select(ls + 1, &rs, nullptr, nullptr, &tvl) <= 0) continue;
        const int fd = ::accept4(ls, nullptr, nullptr, SOCK_CLOEXEC); if (fd < 0) continue;
        timeval to{2, 0}; ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof to);
        std::string req; char buf[4096];
        while (req.find("\r\n\r\n") == std::string::npos && req.size() < 16384) { const ssize_t n = ::recv(fd, buf, sizeof buf, 0); if (n <= 0) break; req.append(buf, (size_t)n); }
        const size_t sp1 = req.find(' '), sp2 = req.find(' ', sp1 + 1);
        if (sp1 == std::string::npos || sp2 == std::string::npos) { ::close(fd); continue; }
        const std::string method = req.substr(0, sp1), target = req.substr(sp1 + 1, sp2 - sp1 - 1);
        const size_t qm = target.find('?'); const std::string path = target.substr(0, qm); const auto q = query(qm == std::string::npos ? "" : target.substr(qm + 1));
        auto qd = [&](const char* k, double d) { auto it = q.find(k); return it == q.end() || it->second.empty() ? d : std::atof(it->second.c_str()); };
        if (path == "/" || path == "/index.html") reply(fd, 200, "text/html; charset=utf-8", kUiSimPage);
        else if (path == "/frame") {
            std::vector<uint8_t> px; int w = 0, h = 0; const unsigned seq = ui->overlayCopy(px, w, h);
            const auto it = q.find("since");
            if (it != q.end() && !it->second.empty() && (unsigned)std::strtoul(it->second.c_str(), nullptr, 10) == seq && w == win_w && h == win_h) reply(fd, 204, "text/plain", "", "X-Seq: " + std::to_string(seq) + "\r\n");
            else {
                if (seq != png_seq || w != win_w || h != win_h) { png_cache = png(px, w, h); png_seq = seq; win_w = w; win_h = h; }
                reply(fd, 200, "image/png", png_cache, "X-Seq: " + std::to_string(seq) + "\r\nAccess-Control-Expose-Headers: X-Seq\r\n");
            }
        } else if (path == "/state") { std::string j; { std::lock_guard<std::mutex> l(tm); j = stateJson(truck, win_w, win_h); } reply(fd, 200, "application/json", j); }
        else if (path == "/touch") { ui->onTouch((int)qd("x", 0), (int)qd("y", 0), (int)qd("a", 0)); reply(fd, 200, "text/plain", "ok"); }
        else if (path == "/cmd") { auto it = q.find("line"); if (it != q.end()) { std::cout << "[Sim] command: " << it->second << std::endl; ui->command(it->second); } reply(fd, 200, "text/plain", "ok"); }
        else if (path == "/toast") { auto it = q.find("text"); ui->pushToast(it != q.end() ? it->second : "Test toast", (int)qd("level", 0), (int)qd("icon", 0)); reply(fd, 200, "text/plain", "ok"); }
        else if (path == "/set") {
            std::lock_guard<std::mutex> l(tm); Truck& t = truck;
            for (const auto& kv : q) {
                const std::string& k = kv.first; const double d = std::atof(kv.second.c_str());
                if (k == "scene") {
                    const std::string& v = kv.second;
                    t.scene = v == "drive" ? Scene::Drive : v == "charge_ac" ? Scene::ChargeAc : v == "charge_dc" ? Scene::ChargeDc : v == "asleep" ? Scene::Asleep : Scene::Park;
                    if (t.scene == Scene::Drive && t.gear == 101) t.gear = 100;
                    if (t.scene != Scene::Drive) { t.target_mph = std::max(0.0, t.target_mph); }
                }
                else if (k == "gear") t.gear = (int)d;
                else if (k == "target_mph") t.target_mph = std::clamp(d, 0.0, 100.0);
                else if (k == "soc") { t.soc = std::clamp(d, 0.0, 100.0); t.dc_run.clear(); }
                else if (k == "soc_target") { t.soc_target = std::clamp(d, 50.0, 100.0); t.dc_run.clear(); }
                else if (k == "ac_kw") t.ac_kw = std::clamp(d, 1.0, 19.2);
                else if (k == "dc_kw") t.dc_kw = std::clamp(d, 10.0, 155.0);
                else if (k == "deliver") t.deliver = std::clamp(d, 10.0, 100.0);
                else if (k == "out_f") t.out_f = std::clamp(d, -20.0, 120.0);
                else if (k == "pack_c") { t.pack_c = std::clamp(d, -20.0, 60.0); t.dc_run.clear(); }
                else if (k == "lv_v") t.lv_v = std::clamp(d, 10.0, 15.0);
                else if (k == "night") t.night = d != 0;
                else if (k == "phone") t.phone = d != 0;
            }
            reply(fd, 200, "application/json", stateJson(t, win_w, win_h));
        }
        else reply(fd, 404, "text/plain", "not found");
        ::close(fd);
    }
    ::close(ls);
    sim.join();
    ui->stop();
    std::cout << "[Sim] stopped" << std::endl;
    return 0;
}
