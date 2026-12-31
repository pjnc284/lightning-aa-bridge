// LogStamp: the time at the start of every line of the bridge's log; the time since boot until the clock is trusted.
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <regex>
#include <sstream>
#include <thread>
#include <vector>
#include "../src/LogStamp.h"

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

int main() {
    setenv("TZ", "America/New_York", 1); tzset();
    CHECK(LogStamp::stamp(true, 1798726548, 0) == "2026-12-31 09:15:48 ");
    CHECK(LogStamp::stamp(false, 0, 12.34) == "[boot +12.3 s] ");
    {   // every line stamped, a line written in pieces once, a line that ends later finished without a second stamp
        std::stringbuf sink; bool t = false;
        LogStamp ls(&sink, [&] { return t; });
        std::ostream o(&ls);
        o << "[Obd] a" << ' ' << 42 << std::endl << "[Trip] b\n[Trip] c" << std::flush;
        o << " more\n";
        const std::string s = sink.str();
        const std::regex boot(R"(^\[boot \+\d+\.\d s\] \[Obd\] a 42\n\[boot \+\d+\.\d s\] \[Trip\] b\n\[boot \+\d+\.\d s\] \[Trip\] c more\n$)");
        CHECK(std::regex_match(s, boot));
        t = true;                                    // asked at most once a second: a later line shows the wall time
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        o << "[Obd] d\n";
        const std::string s2 = sink.str().substr(s.size());
        CHECK(std::regex_match(s2, std::regex(R"(^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d \[Obd\] d\n$)")));
        t = false; o << "x\n";                       // trusted once: kept
        CHECK(std::regex_match(sink.str().substr(s.size() + s2.size()), std::regex(R"(^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d x\n$)")));
    }
    {   // threads writing whole lines: no line cut into another
        std::stringbuf sink; LogStamp ls(&sink, [] { return true; }); std::ostream o(&ls);
        std::vector<std::thread> th;
        for (int k = 0; k < 4; ++k) th.emplace_back([&, k] { for (int i = 0; i < 200; ++i) { std::string line = "[T" + std::to_string(k) + "] line " + std::to_string(i) + "\n"; o.write(line.data(), (std::streamsize)line.size()); } });
        for (auto& x : th) x.join();
        std::istringstream in(sink.str()); std::string line; int n = 0; bool ok = true;
        const std::regex one(R"(^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d \[T\d\] line \d+$)");
        while (std::getline(in, line)) { ++n; ok = ok && std::regex_match(line, one); }
        CHECK(n == 800 && ok);
    }
    std::printf(fails ? "LOGSTAMP TEST FAILED (%d)\n" : "LOGSTAMP TEST PASSED (ALL PASSED)\n", fails);
    return fails ? 1 : 0;
}
