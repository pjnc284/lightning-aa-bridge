// g++ -std=c++17 -O1 -Isrc tests/commalink_test.cpp src/obd/Obd.cpp -o commalink-test -lpthread -lutil && ./commalink-test
// The comma link's bridge side (obd/CommaLink.h): the line parser, the side-by-side log line, and a session against a fake ssh.
#include "obd/CommaLink.h"
#include <fstream>
#include <iostream>
#include <sys/stat.h>

static int fails = 0;
#define CHK(c, m) do { if (!(c)) { std::cout << "FAIL: " << m << std::endl; ++fails; } else std::cout << "ok:   " << m << std::endl; } while (0)
static bool near(double a, double b, double t = 1e-9) { return std::fabs(a - b) <= t; }

static std::string writeFile(const std::string& path, const std::string& body, bool exec) {
    { std::ofstream f(path); f << body; } if (exec) ::chmod(path.c_str(), 0755); return path;
}

int main() {
    const int64_t T = 5000000;
    // parsing (a line from the parked capture)
    { comma::Values v;
      CHK(comma::parseLine("CL n=243 v=359.0 a=0.98 amin=0.9 amax=1.1 kw=0.353 soc=56.0 soc2=53.21 kwh=62.85 cst=0 cav=0.00 dcmax=1638.3 tmin=3 tmax=5 mmin=3.742 clt=5.0 cpu=9.8", T, v), "parse: a full line");
      CHK(v.line_ms == T && v.frames == 243 && near(v.cpu_pct, 9.8), "parse: time, frames, cpu");
      CHK(near(v.pack_v.v, 359.0) && near(v.pack_a.v, 0.98) && near(v.pack_kw.v, 0.353) && near(v.soc.v, 56.0) && near(v.energy_kwh.v, 62.85), "parse: V, A, kW, soc, kWh");
      CHK(near(v.cell_min_c.v, 3) && near(v.cell_max_c.v, 5) && near(v.mod_v_min.v, 3.742) && near(v.coolant_c.v, 5.0) && near(v.soc_pack.v, 53.21), "parse: cells, module V, coolant, pack soc");
      CHK(v.pack_v.fresh(T, 1000) && v.chg_status.ok && near(v.dc_max_a.v, 1638.3), "parse: fields stamped");
      // a later line without the energy: the energy keeps its old time and goes stale
      CHK(comma::parseLine("CL n=240 v=359.5 a=1.0 newkey=7 cpu=9.0", T + 6000, v), "parse: an unknown key is skipped");
      CHK(v.pack_v.at_ms == T + 6000 && v.energy_kwh.at_ms == T && !v.energy_kwh.fresh(T + 6000, 5000), "parse: a left-out field goes stale");
      CHK(v.fresh(T + 6000) && !v.fresh(T + 12000), "parse: the link is fresh for 5 s after a line");
      comma::Values w;
      CHK(!comma::parseLine("CL hello", T, w) && w.line_ms == 0, "parse: the hello line is not data");
      CHK(!comma::parseLine("Traceback (most recent call last):", T, w), "parse: a traceback is not data");
      CHK(!comma::parseLine("CL n=1 v=abc", T, w) && !comma::parseLine("CL n=1 v=", T, w) && !comma::parseLine("CL n=1 v=nan", T, w), "parse: bad numbers rejected");
      CHK(!comma::parseLine("", T, w) && !comma::parseLine("XL n=1", T, w), "parse: empty / other lines rejected"); }

    // the side-by-side line
    { comma::Values c; comma::parseLine("CL n=243 v=360.5 a=-22.7 amin=-22.8 amax=-22.5 kw=-8.182 soc=56.5 kwh=63.15 cst=3 cav=16.60 dcmax=1638.3 tmin=3 tmax=5 mmin=3.759 clt=23.5 cpu=10.2", T, c);
      obd::Snapshot o; o.now_ms = T;
      auto set = [](obd::Field& f, double v, int64_t at) { f.v = v; f.at_ms = at; f.ok = true; };
      set(o.pack_kw, -8.0, T - 1000); set(o.pack_v, 360, T - 1000); set(o.pack_a, -22.2, T - 1000); set(o.soc, 56.0, T - 5000); set(o.energy_kwh, 63.0, T - 5000); set(o.chg_state, 5, T - 5000);
      const std::string s = comma::sideBySide(c, &o, T);
      std::cout << "      " << s << std::endl;
      CHK(s.find("comma: kW -8.18 (V 360.5 A -22.70 [-22.8..-22.5])") == 0, "side: the comma part first");
      CHK(s.find("avail 16.6kW") != std::string::npos && s.find("coolant 23.5C") != std::string::npos && s.find("chg 3") != std::string::npos, "side: charger power, coolant, status");
      CHK(s.find("dcmax") == std::string::npos, "side: the not-DC-charging 1638 A is left out");
      CHK(s.find("| obd: kW -8.00 (V 360 A -22.20) soc 56.0% kWh 63.00") != std::string::npos, "side: the OBD part");
      CHK(s.find("cells -..-C") != std::string::npos, "side: an OBD reading that is not fresh is a dash");
      CHK(s.find("evse -V -A pin -C heater -kW") != std::string::npos, "side: the OBD-only readings, dashes when not read");
      set(o.evse_v, 241, T - 4000); set(o.evse_a, 34.4, T - 4000); set(o.evse_a2, 34.6, T - 4000); set(o.coupler_ac_c, 21, T - 20000); set(o.heater_kw, 4.2, T - 3000);
      const std::string s2 = comma::sideBySide(c, &o, T); std::cout << "      " << s2 << std::endl;
      CHK(s2.find("evse 241V 69.0A pin 21C heater 4.20kW") != std::string::npos, "side: wall volts, both chargers' amps, pin, heater");
      CHK(comma::sideBySide(c, nullptr, T).find("| obd") == std::string::npos, "side: no OBD, no OBD part");
      comma::Values d; comma::parseLine("CL n=5 dcmax=180.0", T, d);
      CHK(comma::sideBySide(d, nullptr, T).find("dcmax 180A") != std::string::npos, "side: a real DC limit is shown"); }

    // a session against a fake ssh: it prints the program it was given on stdin as proof, then data lines, then a traceback line, then ends
    { const std::string dir = "/tmp/commalink-test." + std::to_string(::getpid()); ::mkdir(dir.c_str(), 0700);
      const std::string script = writeFile(dir + "/prog.py", "PROGRAM-ON-STDIN\n", false);
      const std::string args = dir + "/args";
      const std::string fake = writeFile(dir + "/ssh", "#!/bin/sh\necho \"$@\" > " + args + "\nread first; echo \"got $first\"\necho 'CL hello'\n"
          "for i in 1 2 3; do echo \"CL n=243 v=359.$i a=1.0 kwh=62.85 cpu=9.0\"; sleep 0.2; done\necho 'Traceback: boom' >&2\nsleep 0.3\nexit 1\n", true);
      std::vector<std::string> logs; std::mutex lm;
      comma::Link::Options o; o.host = "192.0.2.7"; o.key = dir + "/key"; o.known_hosts = dir + "/kh"; o.script = script; o.ssh = fake;
      o.log = [&](const std::string& s) { std::lock_guard<std::mutex> l(lm); logs.push_back(s); std::cout << "      [Comma] " << s << std::endl; };
      comma::Link link(o); link.start();
      bool seen = false; for (int i = 0; i < 30 && !seen; ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(100)); seen = link.latest().frames == 243; }
      CHK(seen && link.connected(), "session: data arrives and the link says connected");
      std::this_thread::sleep_for(std::chrono::milliseconds(1500));
      const comma::Values v = link.latest();
      CHK(near(v.pack_v.v, 359.3) && near(v.energy_kwh.v, 62.85), "session: the last line's values (359.3 V)");
      CHK(!link.connected(), "session: the fake ended: disconnected");
      link.stop();
      std::string a; { std::ifstream f(args); std::getline(f, a); }
      CHK(a.find("-i " + dir + "/key") != std::string::npos && a.find("BatchMode=yes") != std::string::npos && a.find("comma@192.0.2.7") != std::string::npos, "session: ssh got the key, batch mode and comma@host");
      CHK(a.find("StrictHostKeyChecking=accept-new") != std::string::npos && a.find("UserKnownHostsFile=" + dir + "/kh") != std::string::npos, "session: its own known-hosts file");
      CHK(a.find("exec nice -n 19 /usr/local/venv/bin/python -u -") != std::string::npos, "session: the remote command runs python on stdin, niced");
      std::string all; { std::lock_guard<std::mutex> l(lm); for (auto& s : logs) all += s + "\n"; }
      CHK(all.find("comma says: got PROGRAM-ON-STDIN") != std::string::npos, "session: the program went to the comma on stdin");
      CHK(all.find("comma says: Traceback: boom") != std::string::npos, "session: stderr is logged");
      CHK(all.find("connected to 192.0.2.7") != std::string::npos && all.find("disconnected") != std::string::npos && all.find("3 data lines") != std::string::npos, "session: connected, disconnected, 3 lines");

      // silence: one line, then nothing -> the session is ended after silence_s
      writeFile(fake, "#!/bin/sh\necho 'CL n=1 v=359.0'\nexec sleep 30\n", true);
      logs.clear(); o.silence_s = 1;
      comma::Link quiet(o); quiet.start();
      bool ended = false; for (int i = 0; i < 40 && !ended; ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(100)); std::lock_guard<std::mutex> l(lm); for (auto& s : logs) ended |= s.find("no data for 1 s") != std::string::npos; }
      CHK(ended, "silence: a session that goes quiet is ended");
      const auto t0 = std::chrono::steady_clock::now(); quiet.stop();
      CHK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3), "silence: stop() returns promptly during the pause");

      // the comma away: ssh fails at once every time; its error is logged on the 1st and 3rd try only
      writeFile(fake, "#!/bin/sh\necho 'ssh: connect to host 192.0.2.7 port 22: No route to host'\nexit 255\n", true);
      logs.clear(); o.silence_s = 15;
      { comma::Link away(o); away.start(); std::this_thread::sleep_for(std::chrono::milliseconds(23000)); away.stop(); }   // tries at 0, 10, 20 s, then not before 80 s
      { std::lock_guard<std::mutex> l(lm); int said = 0, ended = 0; for (auto& s : logs) { said += s.find("No route to host") != std::string::npos; ended += s.find("session ended") != std::string::npos; }
        CHK(said == 2 && ended == 2, "away: 3 tries in 23 s, the error logged on the 1st and 3rd only, 2 session-ended lines (" + std::to_string(said) + ", " + std::to_string(ended) + ")"); }
      // the program file missing: logged, no crash, stop() is prompt
      logs.clear(); o.script = dir + "/missing.py";
      comma::Link none(o); none.start(); std::this_thread::sleep_for(std::chrono::milliseconds(300)); none.stop();
      { std::lock_guard<std::mutex> l(lm); bool f = false; for (auto& s : logs) f |= s.find("cannot open") != std::string::npos; CHK(f, "missing program: logged"); }
      (void)::system(("rm -r " + dir).c_str()); }

    std::cout << (fails ? std::to_string(fails) + " FAILED" : std::string("COMMALINK ALL PASSED")) << std::endl;
    return fails ? 1 : 0;
}
