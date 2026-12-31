#pragma once
// The bridge's log (/var/log/aa-bridge.log: its std::cout and std::cerr, appended by systemd) with the time at the start of every line:
//   2026-12-31 09:41:07 [Obd] adapter check (the truck went silent): ATRV -> '15.3V'
// The Pi has no clock battery: until its clock is trusted (NTP, or the truck's own clock: obd/TruckClock.h) a line carries the time since boot instead,
//   [boot +12.3 s] [Power] ...
// as the clock the Pi restores at boot is when it was last switched off. Lines from different threads stay whole when each writes a whole line at once.
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <mutex>
#include <streambuf>
#include <string>
#include "obd/TruckClock.h"

class LogStamp : public std::streambuf {
public:
    // trusted: whether the wall clock can be shown (default: obd::wallClockTrusted(), asked at most once a second and kept once true)
    explicit LogStamp(std::streambuf* out, std::function<bool()> trusted = nullptr) : out_(out), trusted_(std::move(trusted)) {}
    static std::string stamp(bool trusted, time_t wall, double boot_s) {
        char b[48];
        if (trusted) { struct tm lt; localtime_r(&wall, &lt); std::strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S ", &lt); }
        else std::snprintf(b, sizeof b, "[boot +%.1f s] ", boot_s);
        return b;
    }

protected:
    int overflow(int c) override {
        if (c == traits_type::eof()) return out_->pubsync() == 0 ? 0 : traits_type::eof();
        std::lock_guard<std::mutex> l(mtx());
        const char ch = (char)c; write(&ch, 1);
        return c;
    }
    std::streamsize xsputn(const char* s, std::streamsize n) override {
        std::lock_guard<std::mutex> l(mtx());
        write(s, n);
        return n;
    }
    int sync() override { return out_->pubsync(); }

private:
    std::streambuf* out_; std::function<bool()> trusted_; bool bol_ = true;
    bool known_ = false; time_t next_ask_ = 0;
    static std::mutex& mtx() { static std::mutex m; return m; }        // one for cout and cerr: their lines do not cut into each other
    bool trusted(time_t now) {
        if (known_) return true;
        if (now < next_ask_) return false;
        next_ask_ = now + 1;
        known_ = trusted_ ? trusted_() : obd::wallClockTrusted();
        return known_;
    }
    void write(const char* s, std::streamsize n) {
        while (n > 0) {
            if (bol_) {
                struct timespec bt; clock_gettime(CLOCK_BOOTTIME, &bt);
                const time_t now = time(nullptr);
                const std::string st = stamp(trusted(now), now, bt.tv_sec + bt.tv_nsec / 1e9);
                out_->sputn(st.data(), (std::streamsize)st.size()); bol_ = false;
            }
            const char* nl = (const char*)std::memchr(s, '\n', (size_t)n);
            const std::streamsize k = nl ? (std::streamsize)(nl - s) + 1 : n;
            out_->sputn(s, k); s += k; n -= k;
            if (nl) bol_ = true;
        }
    }
};
