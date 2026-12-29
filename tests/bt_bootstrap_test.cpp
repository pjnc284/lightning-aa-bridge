// Offline test of the wireless-AA Bluetooth bootstrap exchange: Pi (HU side) vs a scripted fake phone over a socketpair.
#include "../src/headunit/BtBootstrap.h"
#include <sys/socket.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)
static bool rd(int fd, std::string& body, uint16_t& id) {
    unsigned char h[4]; if (::read(fd, h, 4) != 4) return false; size_t len = (h[0] << 8) | h[1]; id = (h[2] << 8) | h[3];
    body.assign(len, 0); size_t g = 0; while (g < len) { ssize_t k = ::read(fd, &body[g], len - g); if (k <= 0) return false; g += k; } return true;
}
static void wr(int fd, uint16_t id, const std::string& b) { std::string p; p.push_back(b.size() >> 8); p.push_back(b.size()); p.push_back(id >> 8); p.push_back(id); p += b; (void)!::write(fd, p.data(), p.size()); }
int main() {
    btboot::WifiParams p; p.ip = "192.168.50.1"; p.port = 5277; p.ssid = "AABridge"; p.key = "secretkey12"; p.bssid = "dc:a6:32:00:11:22";
    // byte-exact protobuf encodings
    std::string s = btboot::encodeWifiStartRequest(p);
    CHECK(s == std::string("\x0a\x0c" "192.168.50.1" "\x10\x9d\x29", 17) );   // port 5277 = 0x149d -> varint 9d 29
    std::string i = btboot::encodeWifiInfoResponse(p);
    CHECK(i.find(std::string("\x20\x08\x28\x01", 4)) == i.size() - 4);       // security=8 (WPA2 wire value), ap_type=1 DYNAMIC
    CHECK(i.find("AABridge") != std::string::npos && i.find("secretkey12") != std::string::npos && i.find("dc:a6:32:00:11:22") != std::string::npos);

    int sv[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    std::string gotInfo; bool phone_ok = true;
    std::thread phone([&] {
        std::string b; uint16_t id;
        phone_ok &= rd(sv[1], b, id) && id == 1 && b == s;     // WifiStartRequest
        wr(sv[1], 2, "");                                      // WifiInfoRequest
        phone_ok &= rd(sv[1], gotInfo, id) && id == 3;         // WifiInfoResponse
        wr(sv[1], 7, std::string("\x08\x00", 2));              // WifiStartResponse
        wr(sv[1], 6, std::string("\x08\x00", 2));              // WifiConnectStatus
    });
    bool ok = btboot::runWifiBootstrap(sv[0], p, [](const std::string& l) { printf("  %s\n", l.c_str()); }, 2000);
    phone.join();
    CHECK(ok); CHECK(phone_ok); CHECK(gotInfo == i);
    // phone that never answers -> clean failure
    int sw[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sw);
    bool ok2 = btboot::runWifiBootstrap(sw[0], p, [](const std::string&) {}, 300);
    CHECK(!ok2);
    {   // phone adapter recovery: which kernel log lines mean the phone adapter died
        CHECK(btboot::kmsgHardwareError("3,4711,8123456,-;Bluetooth: hci2: hardware error 0x00", "hci2"));
        CHECK(btboot::kmsgHardwareError("Bluetooth: hci2: Opcode 0x0c03 failed: -110", "hci2"));
        CHECK(!btboot::kmsgHardwareError("3,4711,8123456,-;Bluetooth: hci1: hardware error 0x00", "hci2"));     // another adapter (the vehicle's)
        CHECK(!btboot::kmsgHardwareError("3,4711,8123456,-;Bluetooth: hci2: ACL packet for unknown connection handle 12", "hci2"));
        CHECK(!btboot::kmsgHardwareError("4,1,2,-;Bluetooth: Unexpected continuation frame (len 0)", "hci2"));
        CHECK(!btboot::kmsgHardwareError("3,1,2,-;Bluetooth: hci2: hardware error 0x00", ""));
        CHECK(!btboot::kmsgHardwareError("3,1,2,-;Bluetooth: hci21: hardware error 0x00", "hci2"));
    }
    {   // re-attach: unbind then bind with the device's name, on a fake /sys
        char tmpl[] = "/tmp/btrecXXXXXX"; const std::string root = mkdtemp(tmpl);
        auto sh = [](const std::string& c) { return system(c.c_str()); };
        sh("mkdir -p " + root + "/sys/devices/serial0/serial0-0 " + root + "/sys/bus/serial/drivers/hci_uart_bcm " + root + "/sys/class/bluetooth/hci2");
        sh("ln -s " + root + "/sys/bus/serial/drivers/hci_uart_bcm " + root + "/sys/devices/serial0/serial0-0/driver");
        sh("ln -s " + root + "/sys/devices/serial0/serial0-0 " + root + "/sys/class/bluetooth/hci2/device");
        sh("touch " + root + "/sys/bus/serial/drivers/hci_uart_bcm/bind " + root + "/sys/bus/serial/drivers/hci_uart_bcm/unbind");
        std::string what;
        CHECK(btboot::rebindAdapter(root, "hci2", what, 10));
        printf("rebind: %s\n", what.c_str());
        auto rd = [&](const char* f) { FILE* fp = fopen((root + "/sys/bus/serial/drivers/hci_uart_bcm/" + f).c_str(), "r"); char b[64] = {0}; if (fp) { if (!fgets(b, sizeof b, fp)) b[0] = 0; fclose(fp); } return std::string(b); };
        CHECK(rd("unbind") == "serial0-0" && rd("bind") == "serial0-0");
        CHECK(what.find("hci_uart_bcm") != std::string::npos);
        std::string w2; CHECK(!btboot::rebindAdapter(root, "hci9", w2, 10));     // no such adapter: nothing written
        sh("rm -rf " + root);
    }
    printf(fails ? "FAILED (%d)\n" : "ALL PASSED\n", fails);
    return fails ? 1 : 0;
}
