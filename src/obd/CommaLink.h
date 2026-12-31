// The comma link: battery readings from the comma 3X (openpilot / BluePilot), which sees the truck's CAN broadcasts the OBD port's gateway hides.
//
// The bridge starts scripts/comma-link.py ON THE COMMA over SSH, sending the program itself on the SSH session's stdin (nothing is installed on the
// comma and nothing starts there by itself), and reads one line a second back on the same session's stdout. The comma side only listens to the
// CAN frames openpilot already receives; nothing is sent to the truck. When the session ends (comma off, out of Wi-Fi, truck off) the bridge
// starts it again after a pause.
//
// Step 2 of the plan: the readings are only LOGGED, next to the bridge's own OBD readings, once a minute. Nothing uses them yet.
#pragma once
#include "obd/Obd.h"
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <mutex>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace comma {

// One line's readings; a Field is ok only when the line carried it. Units as in obd::Snapshot; pack_a positive = discharge (as the bridge's 48F9).
struct Values {
    int64_t line_ms = 0;       // steady clock of the last good line; 0 = none yet
    int frames = 0;            // decoded frames in that second
    double cpu_pct = -1;       // the comma program's own CPU, % of one core
    obd::Field pack_v, pack_a, pack_a_min, pack_a_max, pack_kw, soc, soc_pack, energy_kwh, chg_status, chg_in_kw_avail, dc_max_a,
               cell_min_c, cell_max_c, mod_v_min, coolant_c;
    bool fresh(int64_t now_ms, int max_age_ms = 5000) const { return line_ms > 0 && now_ms - line_ms <= max_age_ms; }
};

// "CL n=243 v=359.0 a=0.98 ..." -> v. Returns false for anything that is not a data line ("CL hello", a Python traceback, ...).
// Every field the line carries is stamped now_ms; the ones it leaves out keep their old value and time (and so go stale).
inline bool parseLine(const std::string& line, int64_t now_ms, Values& v) {
    std::istringstream ss(line); std::string tok;
    if (!(ss >> tok) || tok != "CL") return false;
    bool any = false;
    while (ss >> tok) {
        const size_t eq = tok.find('=');
        if (eq == std::string::npos || eq == 0) return false;
        const std::string k = tok.substr(0, eq), s = tok.substr(eq + 1);
        char* end = nullptr; errno = 0; const double x = std::strtod(s.c_str(), &end);
        if (s.empty() || *end != '\0' || errno || !std::isfinite(x)) return false;
        obd::Field* f = nullptr;
        if (k == "n") { v.frames = (int)x; any = true; continue; }
        if (k == "cpu") { v.cpu_pct = x; continue; }
        if (k == "v") f = &v.pack_v; else if (k == "a") f = &v.pack_a; else if (k == "amin") f = &v.pack_a_min; else if (k == "amax") f = &v.pack_a_max;
        else if (k == "kw") f = &v.pack_kw; else if (k == "soc") f = &v.soc; else if (k == "soc2") f = &v.soc_pack; else if (k == "kwh") f = &v.energy_kwh;
        else if (k == "cst") f = &v.chg_status; else if (k == "cav") f = &v.chg_in_kw_avail; else if (k == "dcmax") f = &v.dc_max_a;
        else if (k == "tmin") f = &v.cell_min_c; else if (k == "tmax") f = &v.cell_max_c; else if (k == "mmin") f = &v.mod_v_min; else if (k == "clt") f = &v.coolant_c;
        if (f) { f->v = x; f->at_ms = now_ms; f->ok = true; }   // an unknown key (a newer comma program) is skipped
    }
    if (any) v.line_ms = now_ms;
    return any;
}

// The once-a-minute log line: the comma's readings, then the bridge's own OBD readings of the same things ("-" = not fresh).
inline std::string sideBySide(const Values& c, const obd::Snapshot* o, int64_t now_ms) {
    auto f = [now_ms](const obd::Field& x, int age_ms, const char* fmt) { if (!x.fresh(now_ms, age_ms)) return std::string("-"); char b[32]; snprintf(b, sizeof b, fmt, x.v); return std::string(b); };
    std::string s = "comma: kW " + f(c.pack_kw, 5000, "%.2f") + " (V " + f(c.pack_v, 5000, "%.1f") + " A " + f(c.pack_a, 5000, "%.2f") + " [" + f(c.pack_a_min, 5000, "%.1f") + ".." + f(c.pack_a_max, 5000, "%.1f") + "])"
        + " soc " + f(c.soc, 5000, "%.1f") + "% kWh " + f(c.energy_kwh, 5000, "%.2f") + " cells " + f(c.cell_min_c, 5000, "%.0f") + ".." + f(c.cell_max_c, 5000, "%.0f") + "C"
        + " modmin " + f(c.mod_v_min, 5000, "%.3f") + "V coolant " + f(c.coolant_c, 5000, "%.1f") + "C chg " + f(c.chg_status, 5000, "%.0f") + " avail " + f(c.chg_in_kw_avail, 5000, "%.1f") + "kW";
    if (c.dc_max_a.fresh(now_ms, 5000) && c.dc_max_a.v < 1600) s += " dcmax " + f(c.dc_max_a, 5000, "%.0f") + "A";   // 1638.3 (all ones) = not DC charging
    { char b[48]; snprintf(b, sizeof b, " (%d frames/s, cpu %.1f%%)", c.frames, c.cpu_pct); s += b; }
    if (o) s += " | obd: kW " + f(o->pack_kw, 3000, "%.2f") + " (V " + f(o->pack_v, 5000, "%.0f") + " A " + f(o->pack_a, 3000, "%.2f") + ") soc " + f(o->soc, 30000, "%.1f") + "% kWh " + f(o->energy_kwh, 30000, "%.2f")
        + " cells " + f(o->t_min, 60000, "%.0f") + ".." + f(o->t_max, 60000, "%.0f") + "C modmin " + f(o->mod_v_min, 60000, "%.3f") + "V chg " + f(o->chg_state, 30000, "%.0f") + " avail " + f(o->chg_in_kw_avail, 30000, "%.1f") + "kW"
        // what only OBD has so far, logged here so each charge leaves a record to look for them in the comma's frames
        + " evse " + f(o->evse_v, 30000, "%.0f") + "V " + (o->evse_a.fresh(now_ms, 30000) ? f(obd::Field{o->evse_a_total(now_ms), now_ms, true}, 1, "%.1f") : std::string("-")) + "A"
        + " pin " + f(o->coupler_ac_c, 60000, "%.0f") + "C heater " + f(o->heater_kw, 30000, "%.2f") + "kW coolant_in " + f(o->t_coolant_in, 60000, "%.0f") + "C";
    return s;
}

class Link {
public:
    struct Options {
        std::string host;                                    // the comma's address on the Pi's Wi-Fi
        std::string user = "comma";
        std::string key = "/etc/aa-bridge/comma_ed25519";
        std::string known_hosts = "/etc/aa-bridge/comma_known_hosts";
        std::string script = "/usr/local/share/aa-bridge/comma-link.py";
        std::string ssh = "/usr/bin/ssh";
        int silence_s = 15;                                  // no data line for this long: end the session and start again
        std::function<void(const std::string&)> log = [](const std::string& s) { std::cout << "[Comma] " << s << std::endl; };
    };
    explicit Link(Options o) : o_(std::move(o)) {}
    ~Link() { stop(); }
    void start() { if (!th_.joinable()) { run_ = true; th_ = std::thread([this] { loop(); }); } }
    void stop() {
        run_ = false;
        { std::lock_guard<std::mutex> l(m_); if (pid_ > 0) ::kill(pid_, SIGTERM); }
        if (th_.joinable()) th_.join();
    }
    Values latest() const { std::lock_guard<std::mutex> l(m_); return v_; }
    bool connected() const { return up_; }

    // The command run on the comma; the program arrives on stdin.
    static std::string remoteCommand() { return "cd /data/openpilot && PYTHONPATH=/data/openpilot exec nice -n 19 /usr/local/venv/bin/python -u -"; }

private:
    static int64_t nowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

    void loop() {
        int fails = 0;
        while (run_) {
            const int64_t t0 = nowMs();
            const int lines = session(fails == 0 || fails == 2);   // the comma's own words (ssh errors) only on the 1st and 3rd failed try in a row: away from the truck it fails every minute
            if (!run_) break;
            fails = lines > 0 ? 0 : fails + 1;
            // the comma is often simply away (truck off, another place): after a few failures, try once a minute
            const int wait_s = lines > 0 ? 5 : fails < 3 ? 10 : 60;
            if (lines > 0 || fails == 1 || fails == 3) o_.log("session ended after " + std::to_string((nowMs() - t0) / 1000) + " s (" + std::to_string(lines) + " data lines); again in " + std::to_string(wait_s) + " s" + (fails >= 3 ? " (quiet until it connects)" : ""));
            for (int i = 0; i < wait_s * 10 && run_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    // One SSH session. Returns the number of data lines read.
    int session(bool say_errors = true) {
        const int in = ::open(o_.script.c_str(), O_RDONLY | O_CLOEXEC);
        if (in < 0) { o_.log("cannot open " + o_.script + ": " + std::strerror(errno)); return 0; }
        int out[2]; if (::pipe2(out, O_CLOEXEC) != 0) { ::close(in); return 0; }
        const std::string dest = o_.user + "@" + o_.host, kh = "UserKnownHostsFile=" + o_.known_hosts, cmd = remoteCommand();
        std::vector<const char*> argv = { o_.ssh.c_str(), "-T", "-i", o_.key.c_str(), "-o", "BatchMode=yes", "-o", "IdentitiesOnly=yes", "-o", "ConnectTimeout=10",
            "-o", "ServerAliveInterval=5", "-o", "ServerAliveCountMax=3", "-o", "StrictHostKeyChecking=accept-new", "-o", kh.c_str(), dest.c_str(), cmd.c_str(), nullptr };
        const pid_t pid = ::fork();
        if (pid == 0) {
            ::dup2(in, 0); ::dup2(out[1], 1); ::dup2(out[1], 2);
            ::execv(argv[0], const_cast<char* const*>(argv.data()));
            ::_exit(127);
        }
        ::close(in); ::close(out[1]);
        if (pid < 0) { ::close(out[0]); return 0; }
        { std::lock_guard<std::mutex> l(m_); pid_ = pid; }
        int lines = 0, other = 0; int64_t last_ms = nowMs(); std::string buf;
        while (run_) {
            pollfd p{out[0], POLLIN, 0};
            const int r = ::poll(&p, 1, 500);
            if (r < 0 && errno != EINTR) break;
            if (r > 0) {
                char b[1024]; const ssize_t n = ::read(out[0], b, sizeof b);
                if (n <= 0) break;                                                    // the session ended
                buf.append(b, (size_t)n);
                for (size_t nl; (nl = buf.find('\n')) != std::string::npos; buf.erase(0, nl + 1)) {
                    std::string ln = buf.substr(0, nl); if (!ln.empty() && ln.back() == '\r') ln.pop_back();
                    const int64_t t = nowMs(); bool ok;
                    { std::lock_guard<std::mutex> l(m_); ok = parseLine(ln, t, v_); }
                    if (ok) {
                        if (++lines == 1) { up_ = true; o_.log("connected to " + o_.host + ": reading the truck's battery broadcasts"); }
                        last_ms = t;
                    } else if (!ln.empty() && ln != "CL hello" && (say_errors || lines > 0) && ++other <= 20) o_.log("comma says: " + ln.substr(0, 300));   // ssh errors, a Python traceback
                }
                if (buf.size() > 8192) buf.clear();
            }
            if (nowMs() - last_ms > o_.silence_s * 1000) { o_.log("no data for " + std::to_string(o_.silence_s) + " s: ending the session"); break; }
        }
        ::kill(pid, SIGTERM);
        for (int i = 0; i < 30 && ::waitpid(pid, nullptr, WNOHANG) == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (::waitpid(pid, nullptr, WNOHANG) == 0) { ::kill(pid, SIGKILL); ::waitpid(pid, nullptr, 0); }
        { std::lock_guard<std::mutex> l(m_); pid_ = -1; }
        ::close(out[0]);
        if (up_.exchange(false)) o_.log("disconnected");
        return lines;
    }

    Options o_;
    std::atomic<bool> run_{false}, up_{false};
    std::thread th_;
    mutable std::mutex m_;
    pid_t pid_ = -1;
    Values v_;
};

}  // namespace comma
