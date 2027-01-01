// The tabbed Energy page: tab strip geometry and intents (Menu), what each tab shows (Drive / Charging / Trips), and the Charging auto-switch rules
// (UiController). Set ENERGY_TABS_SHOTS=<dir> to also write a PPM screenshot of every tab. Built by CMake as energy-tabs-test.
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <gst/gst.h>
#include "../src/Config.h"
#include "../src/compositor/Compositor.h"
#include "../src/ui/UiController.h"
#include "../src/trip/Consumption.h"
#include "../src/trip/TripView.h"
using namespace ui;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)
static void wait(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
static int64_t steadyMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static void put(const std::string& p, const std::string& s) { std::ofstream f(p, std::ios::binary); f << s; }
static std::string slurp(const std::string& p) { std::ifstream f(p, std::ios::binary); std::stringstream ss; ss << f.rdbuf(); return ss.str(); }
static void tap(UiController& ui, int id) { const Rect r = ui.buttonRect(id); if (r.w <= 0) return; const int x = r.x + r.w / 2, y = r.y + r.h / 2; ui.onTouch(x, y, 0); wait(20); ui.onTouch(x, y, 1); wait(40); }
static void dump(const std::string& path, Canvas& c) { FILE* f = fopen(path.c_str(), "wb"); if (!f) return; fprintf(f, "P6\n%d %d\n255\n", c.w(), c.h()); for (int i = 0; i < c.w() * c.h(); ++i) fwrite(c.data() + i * 4, 1, 3, f); fclose(f); }
static const Model::EnergyRow* row(const Model& m, const std::string& label) { for (const auto& r : m.energy_rows) if (r.label == label) return &r; return nullptr; }
// OBD snapshot, plugged in and charging (or not), stamped now
static obd::Snapshot snap(bool plugged) {
    obd::Snapshot s; s.now_ms = steadyMs(); s.vehicle_awake = true; s.port_present = s.adapter_ok = true;
    auto set = [&](obd::Field& f, double v) { f.v = v; f.at_ms = s.now_ms; f.ok = true; };
    set(s.soc, 54.0); set(s.energy_kwh, 62.0); set(s.t_pack, 24.0); set(s.lv_v, 13.9); set(s.pack_v, 395.0);
    if (plugged) { set(s.chg_state, obd::CHG_CHARGING); set(s.pack_a, -60.0); set(s.pack_kw, -23.7); set(s.soc_target, 80.0); set(s.evse_v, 240.0); set(s.evse_a, 48.0); set(s.pilot_duty, 80.0); set(s.chg_power_limit_kw, 150.0); set(s.chg_out_a, 58.0); }
    if (!plugged) { set(s.chg_state, obd::CHG_NOT_READY); set(s.prox_status, 0); }                // a real adapter answers "not plugged in"
    if (const char* tm = getenv("ENERGY_TABS_THERMAL")) set(s.thermal_mode, atof(tm));          // screenshots with the battery heating (15) / cooling (4) badge
    return s;
}
static void feed(UiController& ui, bool plugged, int ms) { for (int t = 0; t < ms; t += 250) { ui.setEnergy(snap(plugged)); wait(250); } }

int main(int argc, char** argv) {
    gst_init(&argc, &argv);
    const char* shots = getenv("ENERGY_TABS_SHOTS");

    if (shots) {   // the Sync 4's narrow, tall window: the long tile text ("Not plugged in") must fit its tile (look at charging-narrow.ppm)
        Menu mn(700, 720); Canvas c(700, 720);
        Model m; m.mode = Mode::Energy; m.energy_shown = true; m.camera_enabled = false; m.energy_tabs = {"Drive", "Charging", "Trips"}; m.energy_tab = 1;
        m.energy_big_a_label = "Charging"; m.energy_big_a = "Not plugged in"; m.energy_big_b_label = "Battery"; m.energy_big_b = "84%";
        mn.render(c, m, 1000); dump(std::string(shots) + "/charging-narrow.ppm", c);
    }
    if (shots) {   // the Wh/mi graph with its legend in the narrow window (no title, one-line legend; look at efficiency-narrow.ppm)
        Menu mn(700, 720); Canvas c(700, 720);
        Model m; m.mode = Mode::Energy; m.energy_shown = true; m.camera_enabled = false; m.energy_tabs = {"Drive", "Charging", "Trips"}; m.energy_tab = 0;
        m.energy_big_a_label = "Power"; m.energy_big_a = "42.1 kW"; m.energy_big_b_label = "mi/kWh (30 s)"; m.energy_big_b = "2.0";
        for (int i = 0; i < 30; ++i) m.efficiency_bars.push_back(i % 9 == 0 ? -180.f : 380.f + (i * 37) % 260); m.efficiency_avg = 470.0;
        mn.render(c, m, 1000); dump(std::string(shots) + "/efficiency-narrow.ppm", c);
    }
    if (shots) {   // one big spike and a little regen: the zero line is near the bottom, the scale labels must not sit on each other (efficiency-spike.ppm)
        Menu mn(700, 720); Canvas c(700, 720);
        Model m; m.mode = Mode::Energy; m.energy_shown = true; m.camera_enabled = false; m.energy_tabs = {"Drive", "Charging", "Trips"}; m.energy_tab = 0;
        m.energy_big_a_label = "Power"; m.energy_big_a = "42.1 kW"; m.energy_big_b_label = "mi/kWh (30 s)"; m.energy_big_b = "2.0";
        for (int i = 0; i < 12; ++i) m.efficiency_bars.push_back(i == 3 ? 1100.f : i == 8 ? -420.f : 420.f); m.efficiency_avg = 424.0;
        mn.render(c, m, 1000); dump(std::string(shots) + "/efficiency-spike.ppm", c);
    }
    {   // ---- mi/kWh graph: renders on the Energy tab at both sizes (look at the screenshots with ENERGY_TABS_SHOTS=dir)
        for (int W : {1280, 1920}) {
            const int H = W * 9 / 16; Menu mn(W, H); Canvas c(W, H);
            Model m; m.mode = Mode::Energy; m.energy_shown = true; m.camera_enabled = false; m.energy_tabs = {"Drive", "Charging", "Trips"}; m.energy_tab = 0;
            m.energy_big_a_label = "Power"; m.energy_big_a = "42.1 kW"; m.energy_big_b_label = "mi/kWh (30 s)"; m.energy_big_b = "2.0";
            for (int i = 0; i < 44; ++i) m.efficiency_bars.push_back(i % 9 == 0 ? -180.f : 380.f + (i * 37) % 260); m.efficiency_avg = 470.0;
            for (const char* l : {"Average, last 5 mi", "Average, last 15 mi", "Battery", "Energy remaining"}) { Model::EnergyRow r; r.label = l; r.value = "2.1"; r.unit = "mi/kWh"; m.energy_rows.push_back(r); }
            mn.render(c, m, 1000);
            if (shots) dump(std::string(shots) + "/efficiency-" + std::to_string(W) + ".ppm", c);
        }
    }
    // ---- Menu: tab strip geometry and intents (no controller)
    for (int W : {1280, 1920}) {
        const int H = W * 9 / 16;
        Menu mn(W, H); Canvas c(W, H);
        Model m; m.mode = Mode::Energy; m.energy_shown = true; m.camera_enabled = false; m.energy_tabs = {"Drive", "Charging", "Trips"}; m.energy_tab = 1; m.energy_dot_tab = 1;
        mn.render(c, m, 1000);
        const Rect strip = handleRect(W, H);
        int found = 0; Rect prev{};
        for (int i = 0; i < 3; ++i) {
            const UiButton* b = nullptr; for (const auto& x : mn.buttons()) if (x.id == ID_ETAB0 + i) b = &x;
            CHECK(b != nullptr); if (!b) continue; ++found;
            CHECK(b->rect.x >= 0 && b->rect.y >= 0 && b->rect.x + b->rect.w <= strip.x && b->rect.h >= 40);   // inside the page, left of the pill strip, tappable size
            if (i) CHECK(b->rect.x >= prev.x + prev.w);                                                          // in order, not overlapping
            prev = b->rect;
            Intent it = mn.activate(ID_ETAB0 + i, m); CHECK(it.kind == Intent::SetEnergyTab && it.i == i);
            mn.render(c, m, 1000);
        }
        CHECK(found == 3);
        Model other = m; other.mode = Mode::FullAA; mn.render(c, other, 2000);
        bool any = false; for (const auto& x : mn.buttons()) if (x.id >= ID_ETAB0 && x.id < ID_ETAB0 + 5) any = true;
        CHECK(!any);                                                                                              // no tab strip outside the Energy page
        Model none = m; none.energy_tabs.clear(); mn.render(c, none, 3000);
        any = false; for (const auto& x : mn.buttons()) if (x.id >= ID_ETAB0 && x.id < ID_ETAB0 + 5) any = true;
        CHECK(!any);                                                                                              // an empty tab list means no strip
    }

    // ---- UiController: contents of each tab and the auto-switch rules
    const std::string pf = "/tmp/energy-tabs-test-prefs.conf";
    put(pf, "start_mode=aa\n");
    Config cfg; cfg.camera_enable = false; cfg.obd_enable = true; cfg.prefs_path = pf; cfg.charge_switch_s = 1; cfg.unplug_clear_s = 2;
    auto ui = std::make_shared<UiController>(cfg, std::make_shared<Compositor>(cfg));
    ui->start();
    ui->command("mode energy"); wait(300);
    CHECK(ui->mode() == Mode::Energy && ui->energyTab() == 0);
    { ui->setEnergy(snap(false)); wait(200); const Model e0 = ui->modelSnapshot();     // OBD data but no pack-power history yet: the tiles are the battery and the range (a dash until there is a rate to work from); the 30 s figure is stale
      CHECK(e0.energy_big_a_label == "Battery" && e0.energy_big_b_label == "Range" && e0.energy_big_b == "\xe2\x80\x94" && e0.efficiency_bars.empty());
      CHECK(row(e0, "mi/kWh, last 30 s") && row(e0, "mi/kWh, last 30 s")->level == -1 && row(e0, "Power") && !row(e0, "Pack / cell avg") && e0.energy_sub_a2.find(" V") != std::string::npos); }
    CHECK(ui->buttonRect(ID_ETAB0).w > 0 && ui->buttonRect(ID_ETAB0 + 1).w > 0 && ui->buttonRect(ID_ETAB0 + 2).w > 0 && ui->buttonRect(ID_ETAB0 + 3).w > 0 && ui->buttonRect(ID_ETAB0 + 4).w == 0);   // three tabs even before any OBD data
    {   // the 1 Hz live refresh redraws only when what the page shows has changed (a drawing costs ~65 ms of the UI thread on the Pi)
        for (int i = 0; i < 3; ++i) { ui->setEnergy(snap(false)); wait(700); }
        const unsigned r0 = ui->overlayRenders();
        for (int i = 0; i < 6; ++i) { ui->setEnergy(snap(false)); wait(700); }                  // fresh snapshots, identical values: ~4 s
        CHECK(ui->overlayRenders() - r0 <= 1);
        obd::Snapshot ch = snap(false); ch.soc.v = 61.5; ui->setEnergy(ch); const unsigned r1 = ui->overlayRenders(); wait(1800);   // a value changed: it is drawn
        CHECK(ui->overlayRenders() > r1);
    }
    {   // Drive tab: OBD rows plus what the truck's sensor channel adds (speed, cruise, range, GPS); stale values leave their rows out
        vehicle::Snapshot v; v.now_ms = steadyMs();
        auto set = [&](auto& f, auto x, int64_t age = 0) { f.set(x, v.now_ms - age); };
        set(v.speed_mps, 13.4112); set(v.gear, 101); set(v.parking_brake, true); set(v.night, false); set(v.driving_status, 26); set(v.range_m, 312000.0); set(v.low_fuel, false);
        set(v.alt_m, 12.34); set(v.bearing_deg, 90.0); set(v.sats_in_use, 7); set(v.sats_in_view, 11);
        set(v.cruise_engaged, true); set(v.cruise_set_mps, 29.0576);
        ui->setVehicleSnapshot(v);
        tap(*ui, ID_ETAB0); CHECK(ui->energyTab() == 0);
        Model m = ui->modelSnapshot();
        CHECK(m.energy_tab == 0 && m.energy_tabs.size() == 4 && m.energy_tabs[0] == "Drive" && m.energy_tabs[3] == "Battery" && m.energy_big_a_label == "Battery" && m.energy_gear == "P" && m.energy_brake);
        CHECK(m.truck_on && m.truck_gear == 101 && m.truck_brake == 1);                       // gear and parking brake are on the drawing, not repeated as rows
        CHECK(!row(m, "Gear") && !row(m, "Parking brake") && !row(m, "Driving status") && !row(m, "Low battery warning"));
        CHECK(!row(m, "Speed") && !row(m, "Heading") && !row(m, "Cruise control") && !row(m, "Pack / cell avg"));   // the full Drive tab: the graph, this trip's range and the thermal mode
        CHECK(row(m, "Thermal mode"));
        CHECK(m.energy_sub_b2 == "Truck's estimate 194 mi" && m.energy_sub_a2.find(" V") != std::string::npos);   // the truck's estimate and the pack in the tiles
        CHECK(ui->buttonRect(ID_ETAB0 + 3).w > 0 && ui->buttonRect(ID_ETAB0 + 4).w == 0);    // four tabs
        tap(*ui, ID_ETAB0 + 3); CHECK(ui->energyTab() == 3);
        Model b = ui->modelSnapshot();                                                        // the Battery tab: the pack's and the 12 V battery's readings
        CHECK(b.energy_big_a_label == "Battery" && b.energy_big_b_label == "Pack" && row(b, "Cells min / avg") && row(b, "12 V battery") && row(b, "Battery health") && !row(b, "Speed"));
        {   // the capacity spread, full cycles and cell balancing; the low-battery band near empty (2 % showing 5.96 kWh, cells 3.2 V: a real reading)
            obd::Snapshot x = snap(false); auto set = [&](obd::Field& f, double val) { f.v = val; f.at_ms = x.now_ms; f.ok = true; };
            set(x.cap_ah, 399.3); set(x.throughput_ah, 52870); set(x.cap_spread_ah, 2.0); set(x.bal_state, 1);
            auto shot = [&](const char* name) { if (!shots) return; Menu mn(1042, 720); Canvas c(1042, 720); Model sm = ui->modelSnapshot(); mn.render(c, sm, 1000); mn.render(c, sm, 1100); dump(std::string(shots) + "/" + name, c); };
            ui->setEnergy(x); wait(300); Model bn = ui->modelSnapshot(); shot("battery-health.ppm");
            const Model::EnergyRow *fc = row(bn, "Full cycles"), *cs = row(bn, "Capacity spread"), *cb = row(bn, "Cell balancing");
            CHECK(fc && fc->value == "132" && cs && cs->value == "2.0" && cb && cb->value == "balancing" && cb->level == 1 && !row(bn, "LOW BATTERY"));
            set(x.soc, 2.0); set(x.energy_kwh, 5.96); set(x.mod_v_min, 3.2); ui->setEnergy(x); wait(300); Model lo = ui->modelSnapshot();
            const Model::EnergyRow* lw = row(lo, "LOW BATTERY");
            CHECK(lw && lw->level == 2 && lo.energy_sub_a == "~1\xe2\x80\x93" "4 kWh to cut-off"); shot("battery-low.ppm");
            int n = 0; for (const auto& r : lo.energy_rows) n += r.label == "LOW BATTERY"; CHECK(n == 1);
            tap(*ui, ID_ETAB0); Model ld = ui->modelSnapshot(); CHECK(row(ld, "LOW BATTERY") && ld.energy_sub_a == lo.energy_sub_a); shot("drive-low.ppm");
            set(x.soc, 8.0); set(x.energy_kwh, 11.0); set(x.mod_v_min, 3.45); ui->setEnergy(x); wait(300); CHECK(!row(ui->modelSnapshot(), "LOW BATTERY"));   // 8 %, cells fine
            set(x.mod_v_min, 3.25); ui->setEnergy(x); wait(300); CHECK(row(ui->modelSnapshot(), "LOW BATTERY"));                                            // 8 %, weak cells
            // the Drive tab's Battery tile: the actual SOC (4801) beside the displayed one, then the pack voltage
            set(x.soc, 69.5); set(x.soc_hvb, 67.88); set(x.energy_kwh, 84.5); set(x.mod_v_min, 3.7); set(x.mod_v_avg, 3.71); ui->setEnergy(x); wait(300);
            Model da = ui->modelSnapshot(); CHECK(da.energy_tab == 0 && da.energy_corner_a == "actual 67.9%" && da.energy_sub_a2 == "395 V \xc2\xb7 3.71 V \xce\x94 10 mV" && da.energy_sub_a == "84.5 kWh remaining" && !row(da, "LOW BATTERY")); shot("drive-actual-soc.ppm");
            if (shots) { Menu mn(700, 720); Canvas c(700, 720); Model sm = ui->modelSnapshot(); mn.render(c, sm, 1000); mn.render(c, sm, 1100); dump(std::string(shots) + "/drive-actual-soc-narrow.ppm", c); }   // the Sync 4's narrow window: the line must fit its tile
            ui->setEnergy(snap(false)); wait(300); tap(*ui, ID_ETAB0 + 3);
        }
        {   // Settings > Temperature and Efficiency: the units follow the choice and are saved
            const Model::EnergyRow* pt = row(b, "Pack temperature");
            CHECK(pt && pt->unit == "\xc2\xb0" "F");
            ui->command("temp c"); ui->command("eff wh"); ui->setEnergy(snap(false)); wait(300);
            Model bc = ui->modelSnapshot(); const Model::EnergyRow* pc = row(bc, "Pack temperature");
            CHECK(pc && pc->unit == "\xc2\xb0" "C" && pt && pc->value != pt->value);
            const std::string pr = slurp(pf); CHECK(pr.find("temp_c=1") != std::string::npos && pr.find("eff_unit=1") != std::string::npos);
            tap(*ui, ID_ETAB0); Model dw = ui->modelSnapshot();
            CHECK(row(dw, "Wh/mi, last 30 s") && !row(dw, "mi/kWh, last 30 s") && dw.eff_whmi);
            ui->command("temp f"); ui->command("eff mpk"); ui->setEnergy(snap(false)); wait(300);
            Model dm = ui->modelSnapshot(); CHECK(row(dm, "mi/kWh, last 30 s") && !dm.eff_whmi);
            tap(*ui, ID_ETAB0 + 3);
        }
        tap(*ui, ID_ETAB0); CHECK(ui->energyTab() == 0);
        vehicle::Snapshot old = v; old.now_ms = steadyMs();
        old.speed_mps.at_ms -= 30000; old.sats_in_use.at_ms -= 30000; old.gear.at_ms -= 90000;
        ui->setVehicleSnapshot(old); Model ms = ui->modelSnapshot();
        CHECK(!row(ms, "Speed") && !row(ms, "GPS satellites") && ms.truck_gear == -1);       // stale: no row, unknown gear on the drawing
        ui->setVehicleSnapshot(v);
    }
    {   // Charging tab content, unplugged and plugged
        tap(*ui, ID_ETAB0 + 1);
        ui->setEnergy(snap(false)); wait(200); Model m = ui->modelSnapshot();
        CHECK(m.energy_tab == 1 && m.energy_big_a == "Not plugged in" && m.energy_big_b == "54%" && m.energy_dot_tab == -1);
        { obd::Snapshot u = snap(false); u.chg_state = obd::Field(); u.prox_status = obd::Field(); ui->setEnergy(u); wait(200); Model mu = ui->modelSnapshot();      // no charge data at all (no adapter): do not claim "not plugged in"
          CHECK(mu.energy_big_a == "No data" && mu.energy_big_b == "54%" && mu.energy_link.find("OBD: ") == 0 && mu.energy_link.find("replies/s") != std::string::npos && mu.energy_link.find("plugged") == std::string::npos); ui->setEnergy(snap(false)); wait(200); }
        ui->setEnergy(snap(true)); wait(200); m = ui->modelSnapshot();
        CHECK(m.energy_big_a_label.find("Charg") == 0 && row(m, "Charge state") && !row(m, "Pack allows") && m.energy_dot_tab == 1);   // AC: no DC power limit
        CHECK(m.energy_big_a_label == "Charging (AC)" && m.energy_big_b_label.find("54% \xe2\x86\x92 80%") == 0 && m.energy_big_b.find("min") != std::string::npos);   // the time to the target
        CHECK(m.charge_status == 0 && !row(m, "Charger"));                                       // the pack's request is unknown: nothing to compare
        {   // delivered vs requested. AC: the onboard charger's output against the pack's request
            obd::Snapshot q = snap(true); q.chg_a_req = q.chg_out_a; q.chg_a_req.v = 59.0; ui->setEnergy(q); wait(200); Model a = ui->modelSnapshot();
            CHECK(a.charge_status == 1 && a.charge_status_title.find("98% of request") != std::string::npos && row(a, "Charger") && row(a, "Charger")->value == "98%");
            CHECK(a.charge_status_sub.find(" kW asked for") != std::string::npos && a.charge_status_sub.find(" A ") == std::string::npos);   // kW, not battery-side amps next to the station's wall-side amps
            q.pilot_duty = q.chg_a_req; q.pilot_duty.v = 80; ui->setEnergy(q); wait(200); a = ui->modelSnapshot();         // the station offers 48 A at 240 V
            CHECK(a.charge_status_sub.find("station allows 11.5 kW") != std::string::npos);
            // DC: the pack's own current; short of the request, but not for 30 s yet: still blue, the row says how much
            q.dc_status = q.chg_a_req; q.dc_status.v = 1; q.pack_a.v = -150; q.pack_kw.v = -59.3; q.chg_a_req.v = 375; ui->setEnergy(q); wait(200); a = ui->modelSnapshot();
            CHECK(a.energy_big_a_label == "Charging (DC)" && a.charge_status == 1 && row(a, "Charger")->value == "40%" && row(a, "Into the pack") && row(a, "Into the pack")->value == "150 A @ 395 V");
            CHECK(row(a, "Pack allows") && a.charge_status_title.rfind("Charger delivering", 0) == 0);                // DC: the pack's limit matters, and it is the station's charger
            ui->setEnergy(snap(true)); wait(200); m = ui->modelSnapshot();
        }
        {   // one onboard charger: Drawing is its own current, no per-charger row. Two (2023 Lightning ER): the sum, and each one's share
            CHECK(row(m, "Drawing") && row(m, "Drawing")->value == "48 A @ 240 V" && !row(m, "Chargers 1 + 2"));
            obd::Snapshot q = snap(true); q.evse_a.v = 39; q.evse_a2 = q.evse_a; q.evse_a2.v = 41; ui->setEnergy(q); wait(200); Model a = ui->modelSnapshot();
            CHECK(row(a, "Drawing") && row(a, "Drawing")->value == "80 A @ 240 V" && row(a, "Chargers 1 + 2") && row(a, "Chargers 1 + 2")->value == "39 + 41");
            q.chg_a_req = q.chg_out_a; q.chg_a_req.v = 59.0; ui->setEnergy(q); wait(200); a = ui->modelSnapshot();
            CHECK(a.charge_status_title.rfind("Onboard chargers delivering", 0) == 0);                                   // both drawing: plural
            q.evse_a2 = obd::Field(); ui->setEnergy(q); wait(200); a = ui->modelSnapshot();
            CHECK(a.charge_status_title.rfind("Onboard charger delivering", 0) == 0);                                    // one charger
            ui->setEnergy(snap(true)); wait(200); m = ui->modelSnapshot();
        }
        if (shots) {   // screenshots of the three tabs (plugged in) at 1920x1080 and 1280x720
            for (int W : {1920, 1280, 1042}) for (int t = 0; t < 4; ++t) for (int light = 0; light < 2; ++light) {   // 1042 x 1080: the window of the 15.5" portrait screen
                { obd::Snapshot q = snap(true); q.mod_v_min = q.pack_v; q.mod_v_min.v = 3.912; q.mod_v_avg = q.pack_v; q.mod_v_avg.v = 3.919; ui->setEnergy(q); }   // cell voltages for the pictures
                tap(*ui, ID_ETAB0 + t); Model sm = ui->modelSnapshot(); const int H = W == 1042 ? 1080 : W * 9 / 16;
                if (t == 0) { for (int i = 0; i < 24; ++i) sm.efficiency_bars.push_back((float)(380 + 160 * std::sin(i * 0.7) - (i == 17 ? 520 : 0))); sm.efficiency_avg = 395; }   // a sample drive for the graph
                Menu mn(W, H); Canvas c(W, H); sm.build = "aa-bridge test"; sm.light = light; mn.render(c, sm, 5000); mn.render(c, sm, 5100);
                dump(std::string(shots) + "/tab" + std::to_string(t) + "-" + std::to_string(W) + (light ? "-light" : "-dark") + ".ppm", c);
            }
        }
    }
    {   // the 15.5" portrait screen's 1042 x 1080 window has room for one column of rows: the Charging tab pages them (< >) instead of dropping half
        ui->setEnergy(snap(true)); tap(*ui, ID_ETAB0 + 1); Model cm = ui->modelSnapshot();
        auto pager = [&](Menu& mn) { bool p = false, n = false; for (const auto& b : mn.buttons()) { p |= b.id == ID_EROW_PREV; n |= b.id == ID_EROW_NEXT; } return p && n; };
        { Menu mn(1042, 1080); Canvas c(1042, 1080); mn.render(c, cm, 5000); mn.render(c, cm, 5100); CHECK(pager(mn));
          if (shots) dump(std::string(shots) + "/charging-1042-page1.ppm", c);
          mn.activate(ID_EROW_NEXT, cm); mn.render(c, cm, 5200); CHECK(pager(mn));                  // page 2 keeps its < to go back
          if (shots) { mn.render(c, cm, 5250); dump(std::string(shots) + "/charging-1042-page2.ppm", c); }
          cm.energy_tab = 0; mn.render(c, cm, 5300); mn.render(c, cm, 5400); cm.energy_tab = 1; mn.render(c, cm, 5500); mn.render(c, cm, 5600); CHECK(pager(mn)); }
        { Menu mn(1920, 1080); Canvas c(1920, 1080); mn.render(c, cm, 5000); mn.render(c, cm, 5100); CHECK(!pager(mn)); }   // two columns: everything fits, no pager
    }
    {   // auto-switch: the Energy page is open on the Energy tab. A short plug-in blip does nothing; a real plug-in switches once
        tap(*ui, ID_ETAB0); CHECK(ui->energyTab() == 0);                         // (a manual tap counts as the user's choice for this plug-in)
        feed(*ui, false, 3500);                                                  // unplugged longer than unplug_clear_s: re-armed
        feed(*ui, true, 500); feed(*ui, false, 800);                             // blip shorter than charge_switch_s
        CHECK(ui->energyTab() == 0);
        feed(*ui, true, 2500);                                                   // a real plug-in
        CHECK(ui->energyTab() == 1);
        tap(*ui, ID_ETAB0); CHECK(ui->energyTab() == 0);                         // the user goes back...
        feed(*ui, true, 2500); CHECK(ui->energyTab() == 0);                      // ...and we never switch again during this plug-in
        feed(*ui, false, 3500);                                                  // unplug: re-armed
        feed(*ui, true, 2500); CHECK(ui->energyTab() == 1);                      // next plug-in switches again
    }
    {   // the page is not open at plug-in time: no switch, even when it is opened later
        ui->command("mode aa"); tap(*ui, ID_ETAB0);                              // (not on the page: no button, the tap does nothing)
        feed(*ui, false, 3500); ui->command("mode aa");
        // reset the tab to Energy through the page itself
        ui->command("mode energy"); wait(300); tap(*ui, ID_ETAB0); ui->command("mode aa"); wait(200);
        feed(*ui, false, 3500);                                                  // unplugged long enough to re-arm (the manual tap above disarmed it)
        feed(*ui, true, 2500);                                                   // plugged in while Android Auto is full-screen
        ui->command("mode energy"); wait(400);
        CHECK(ui->energyTab() == 0);                                             // not pulled to Charging: that plug-in's one switch was spent while the page was closed
        Model m = ui->modelSnapshot(); CHECK(m.energy_dot_tab == 1);             // the Charging tab carries a dot instead
    }
    {   // the battery's thermal mode as a badge: heating, any of the coolant modes = cooling; equalizing and off = none
        for (const auto& [mode, badge] : std::initializer_list<std::pair<double, int>>{{15, 1}, {4, 2}, {2, 2}, {5, 2}, {1, 0}, {0, 0}}) {
            obd::Snapshot q = snap(false); q.thermal_mode.v = mode; q.thermal_mode.at_ms = q.now_ms; q.thermal_mode.ok = true;
            ui->setEnergy(q); wait(150); CHECK(ui->modelSnapshot().thermal == badge);
        }
        ui->setEnergy(snap(false)); wait(150);
    }
    {   // the Thermal mode row: the heating / cooling pill in place of the words, else "EQ" / "Off"; the Drive tab adds the heater's kW in red; the Battery tab's Heater row is red while it runs
        auto heat = [&](double mode, double kw, double hmode) { obd::Snapshot q = snap(false); auto set = [&](obd::Field& f, double v) { f.v = v; f.at_ms = q.now_ms; f.ok = true; };
                                                                set(q.thermal_mode, mode); set(q.heater_kw, kw); set(q.heater_mode, hmode); return q; };
        ui->command("mode energy"); wait(200); tap(*ui, ID_ETAB0); CHECK(ui->energyTab() == 0);
        ui->setEnergy(heat(15, 6.3, 1)); wait(150);
        { const Model m = ui->modelSnapshot(); const auto* t = row(m, "Thermal mode"); CHECK(t && t->badge == 1 && t->value == "Battery heating" && t->extra == "heater 6.3 kW"); }
        ui->setEnergy(heat(4, 0, 0)); wait(150);
        { const Model m = ui->modelSnapshot(); const auto* t = row(m, "Thermal mode"); CHECK(t && t->badge == 2 && t->value == "Battery cooling" && t->extra.empty()); }
        ui->setEnergy(heat(1, 2.0, 1)); wait(150);                                    // equalizing, the cabin heat on: no pill, the heater still in red
        { const Model m = ui->modelSnapshot(); const auto* t = row(m, "Thermal mode"); CHECK(t && t->badge == 0 && t->value == "EQ" && t->extra == "heater 2.0 kW"); }
        ui->setEnergy(heat(0, 0, 0)); wait(150);
        { const Model m = ui->modelSnapshot(); const auto* t = row(m, "Thermal mode"); CHECK(t && t->badge == 0 && t->value == "Off" && t->extra.empty()); }
        tap(*ui, ID_ETAB0 + 3); CHECK(ui->energyTab() == 3);
        ui->setEnergy(heat(15, 4.1, 1)); wait(150);
        { const Model m = ui->modelSnapshot(); const auto* t = row(m, "Thermal mode"); const auto* h = row(m, "Heater"); CHECK(t && t->badge == 1 && t->extra.empty() && h && h->level == 4); }
        ui->setEnergy(heat(0, 0, 0)); wait(150);
        { const Model m = ui->modelSnapshot(); const auto* h = row(m, "Heater"); CHECK(h && h->level == 0); }
        tap(*ui, ID_ETAB0); CHECK(ui->energyTab() == 0);
        // the slim pane: the heater's kW for the Power cell (only while it runs), the pack temperature from the trip's start
        trip::TripView tv; tv.have = tv.trip_open = true; tv.cur_trip.dist_km = 5; tv.cur_trip.t_pack_start_c = 6.0; ui->setTripView(tv);
        ui->command("mode split"); wait(300);
        ui->setEnergy(heat(15, 6.3, 1)); wait(150);
        { const Model m = ui->modelSnapshot(); const Model::EnergyRow* h = nullptr; const Model::EnergyRow* p = nullptr;
          for (const auto& r : m.energy_rows) { if (r.slot == Model::SLOT_HEATER) h = &r; if (r.slot == Model::SLOT_PACK_TRIP) p = &r; }
          CHECK(h && h->value == "6.3" && h->level == 4 && p && p->value == "43 \xe2\x86\x92 75"); }
        ui->setEnergy(heat(0, 0, 0)); wait(150);
        { const Model m = ui->modelSnapshot(); bool h = false; for (const auto& r : m.energy_rows) if (r.slot == Model::SLOT_HEATER || r.slot == Model::SLOT_AC) h = true; CHECK(!h); }
        {   // the A/C compressor: its estimated kW for the Power cell while it runs (99AB 9.5 A -> 6.70 pack A at 380 V = 2.5 kW)
            obd::Snapshot q = heat(0, 0, 0); q.comp_a.v = 9.5; q.comp_a.at_ms = q.now_ms; q.comp_a.ok = true; q.pack_v.v = 380; q.pack_v.at_ms = q.now_ms; q.pack_v.ok = true;
            CHECK(std::fabs(q.ac_kw(q.now_ms) - 6.70 * 0.38) < 0.01);
            ui->setEnergy(q); wait(150);
            const Model m = ui->modelSnapshot(); const Model::EnergyRow* a = nullptr; for (const auto& r : m.energy_rows) if (r.slot == Model::SLOT_AC) a = &r;
            CHECK(a && a->value == "2.5");
            q.comp_a.v = 0; ui->setEnergy(q); wait(150);
            bool on = false; for (const auto& r : ui->modelSnapshot().energy_rows) if (r.slot == Model::SLOT_AC) on = true; CHECK(!on);
        }
        ui->setTripView(trip::TripView{}); ui->command("mode energy"); wait(300); ui->setEnergy(snap(false)); wait(150);
    }
    ui->stop();
    if (shots) {   // the Drive tab as the controller builds it, in the truck's frame and window: full page (drive-full.ppm) and the split view's slim pane (drive-split-*.ppm)
        const std::string spf = "/tmp/energy-tabs-shots-prefs.conf"; put(spf, "start_mode=energy\npane_content=1\n");
        Config sc = cfg; sc.prefs_path = spf; sc.video_width = 1920; sc.video_height = 1080;   // the truck: a 1920 x 1080 frame, the visible window 1042 wide at x 438
        auto su = std::make_shared<UiController>(sc, std::make_shared<Compositor>(sc)); su->start(); su->setVisibleWindow(438, 0, 1042, 1080); su->command("mode energy"); wait(300);
        trip::Consumption::View v; v.have = true; v.inst = 455;
        const float drive[30] = {410, 455, 520, 610, 580, 470, 390, 120, -160, -240, 60, 380, 430, 445, 470, 520, 690, 760, 640, 500, 430, 410, 395, 280, 150, 330, 460, 500, 480, 455};
        v.bars.assign(drive, drive + 30); double sum = 0; for (float b : drive) sum += b; v.avg15 = sum / 30; v.avg5 = 420; v.avg30 = 470;
        trip::TripView tv; tv.have = tv.trip_open = true; tv.cur_trip.dist_km = 24.1; tv.cur_trip.kwh_out = 7.4; tv.cur_trip.kwh_regen = 0.9; tv.cur_trip.t_pack_start_c = 4.0;
        obd::Snapshot s = snap(false); auto set = [&](obd::Field& f, double x) { f.v = x; f.at_ms = s.now_ms; f.ok = true; };
        set(s.pack_kw, 31.2); set(s.mod_v_min, 3.651); set(s.mod_v_avg, 3.662); set(s.soc_spread, 0.42);
        if (getenv("ENERGY_TABS_HEATER")) { set(s.heater_kw, atof(getenv("ENERGY_TABS_HEATER"))); set(s.heater_mode, 1); set(s.t_min, 4); set(s.t_max, 6); set(s.t_coolant_in, 13); set(s.soh, 100); }   // screenshots with the heater running
        su->setConsumption(v); su->setTripView(tv);
        for (int i = 0; i < 6; ++i) { s.now_ms = steadyMs(); for (obd::Field* f : {&s.soc, &s.energy_kwh, &s.pack_v, &s.pack_kw, &s.mod_v_min, &s.mod_v_avg, &s.soc_spread, &s.lv_v, &s.t_pack, &s.thermal_mode, &s.heater_kw, &s.heater_mode, &s.t_min, &s.t_max, &s.t_coolant_in, &s.soh}) if (f->ok) f->at_ms = s.now_ms; su->setEnergy(s); wait(250); }
        const int W = 1042, H = 1080; Canvas c(W, H);   // the overlay is the window
        { Menu mn(W, H); Model m = su->modelSnapshot(); mn.render(c, m, 1000); mn.render(c, m, 1100); dump(std::string(shots) + "/drive-full.ppm", c); }
        tap(*su, ID_ETAB0 + 3); su->setEnergy(s); wait(300);
        { Menu mn(W, H); Model m = su->modelSnapshot(); Canvas cb(W, H); mn.render(cb, m, 1000); mn.render(cb, m, 1100); dump(std::string(shots) + "/battery-full.ppm", cb); }
        tap(*su, ID_ETAB0); wait(200);
        for (const char* sp : {"0.83", "0.72"}) {   // Split with the Energy pane at two divider positions
            su->command("mode split"); su->command(std::string("split ") + sp); wait(300);
            Menu mn(W, H); Model m = su->modelSnapshot(); Canvas cc(W, H); mn.render(cc, m, 1000); mn.render(cc, m, 1100);
            dump(std::string(shots) + "/drive-split-" + sp + ".ppm", cc);
        }
        su->stop();
    }
    std::printf(fails ? "ENERGY TABS TEST FAILED (%d)\n" : "ENERGY TABS TEST PASSED (ALL PASSED)\n", fails);
    return fails ? 1 : 0;
}
