// The pill's screenshot button: the Menu side (button, intent, no pill while busy) and, with a running pipeline (a white test picture as the phone),
// a tap -> a PNG of the frame that went to the encoder, the right size, the phone's picture in it and NOT the pill; the command "screenshot" too.
// Built by CMake as screenshot-test.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <gst/gst.h>
#include "../src/Config.h"
#include "../src/compositor/Compositor.h"
#include "../src/ui/UiController.h"
#include "../src/ui/Image.h"
using namespace ui;
namespace fs = std::filesystem;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)
static void wait(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
static std::vector<std::string> pngs(const std::string& dir) {
    std::vector<std::string> v; std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec)) if (e.path().extension() == ".png") v.push_back(e.path().string());
    return v;
}
static bool whiteish(const Bitmap& b, int x, int y) { const uint8_t* p = b.rgba.data() + ((size_t)y * b.w + x) * 4; return p[0] > 200 && p[1] > 200 && p[2] > 200; }

int main(int argc, char** argv) {
    gst_init(&argc, &argv);
    {   // ---- Menu: the button sits in the pill, a tap asks for a screenshot and puts the pill to sleep; while busy there is no pill at all
        const int W = 1280, H = 720; Menu mn(W, H); Canvas c(W, H); Prefs p;
        Model m; m.mode = Mode::FullAA; m.phone = true; m.camera_enabled = false; m.layout = compute(Mode::FullAA, p, W, H, 640, 480, true, false);
        mn.noteActivity(1000); mn.render(c, m, 1000);
        bool has = false; for (const auto& b : mn.buttons()) if (b.id == ID_SHOT) has = true;
        CHECK(!has);                                                          // off: not there
        m.shot_shown = true; mn.render(c, m, 1000);
        Rect r{}; for (const auto& b : mn.buttons()) if (b.id == ID_SHOT) r = b.rect;
        const Rect hr = handleRect(W, H);
        CHECK(r.w > 0 && r.x >= hr.x && r.y >= hr.y && r.y + r.h <= hr.y + hr.h);   // inside the strip
        const uint8_t* bg = c.data() + ((size_t)(r.y + 2) * W + r.x + r.w / 2) * 4;   // the button's own fill, near its top edge
        int lit = 0; for (int y = r.y; y < r.y + r.h; ++y) for (int x = r.x; x < r.x + r.w; ++x) { const uint8_t* q = c.data() + ((size_t)y * W + x) * 4; if (std::abs(q[0] - bg[0]) + std::abs(q[1] - bg[1]) + std::abs(q[2] - bg[2]) > 120) ++lit; }
        CHECK(lit > r.w * r.h / 20);                                          // the icon is drawn
        if (FILE* f = std::fopen("/tmp/screenshot-test-pill.ppm", "wb")) {   // the strip, for a look
            std::fprintf(f, "P6 %d %d 255\n", hr.w, hr.h);
            for (int y = hr.y; y < hr.y + hr.h; ++y) for (int x = hr.x; x < hr.x + hr.w; ++x) { const uint8_t* q = c.data() + ((size_t)y * W + x) * 4; const int a = q[3];
                for (int k = 0; k < 3; ++k) std::fputc((q[k] * a + 40 * (255 - a)) / 255, f); }
            std::fclose(f);
        }
        const Intent it = mn.activate(ID_SHOT, m);
        CHECK(it.kind == Intent::Screenshot && mn.screen() == Screen::Hidden);
        mn.render(c, m, 1100); has = false; for (const auto& b : mn.buttons()) if (b.id == ID_SHOT) has = true;
        CHECK(!has);                                                          // asleep: the pill does not come back by itself
        mn.noteActivity(1200); m.shot_busy = true; mn.render(c, m, 1200);
        CHECK(mn.buttons().empty() || std::none_of(mn.buttons().begin(), mn.buttons().end(), [](const UiButton& b) { return b.id == ID_MODE_AA; }));   // busy: no pill even when awake
    }
    {   // ---- the real thing: pipeline running, tap the button, a PNG appears
        setenv("AA_PHONE_PATTERN", "white", 1);
        const std::string dir = "/tmp/screenshot-test-shots"; std::error_code ec; fs::remove_all(dir, ec);
        Config s; s.phone_test = true; s.camera_enable = false; s.obd_enable = false; s.video_width = 640; s.video_height = 360; s.video_fps = 10; s.video_bitrate = 1000000;
        s.prefs_path = "/tmp/screenshot-test-prefs.conf"; s.control_fifo = "/tmp/screenshot-test-fifo"; s.status_path = "/tmp/screenshot-test-status.json"; std::remove(s.prefs_path.c_str());
        s.screenshot_dir = dir;
        auto comp = std::make_shared<Compositor>(s); UiController ctl(s, comp);
        comp->setOutputCallback([](const uint8_t*, size_t, uint64_t) {});
        comp->start(); ctl.start(); ctl.setTouchGeometry(640, 360);
        wait(2500); ctl.command("mode aa"); wait(600);                          // a mode change wakes the pill
        const Rect b = ctl.buttonRect(ID_SHOT);
        CHECK(b.w > 0);
        if (b.w > 0) {
            const int bx = b.x + b.w / 2, by = b.y + b.h / 2;
            ctl.onTouch(bx, by, 0); ctl.onTouch(bx, by, 1);
            CHECK(ctl.modelSnapshot().shot_busy);
            std::vector<std::string> v; for (int t = 0; t < 60 && v.empty(); ++t) { wait(200); v = pngs(dir); }
            CHECK(v.size() == 1);
            if (v.size() == 1) {
                std::ifstream f(v[0], std::ios::binary); std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(f)), {});
                const Bitmap bm = decodeImage(bytes.data(), bytes.size());
                CHECK(bm.w == 640 && bm.h == 360);
                if (bm.w == 640 && bm.h == 360) {
                    CHECK(whiteish(bm, 320, 180));                                // the phone's (white) picture
                    CHECK(whiteish(bm, bx, by));                                  // ... also where the pill's button was: the pill is not in the picture
                }
                std::printf("saved %s (%zu bytes)\n", v[0].c_str(), bytes.size());
            }
            wait(300); const Model m = ctl.modelSnapshot();
            CHECK(!m.shot_busy && m.toast_on && m.toast_text == "Screenshot saved");
        }
        wait(1500); ctl.command("screenshot");                                  // the command does the same
        std::vector<std::string> v; for (int t = 0; t < 60 && v.size() < 2; ++t) { wait(200); v = pngs(dir); }
        CHECK(v.size() == 2);
        bool part = false; for (const auto& e : fs::directory_iterator(dir, ec)) if (e.path().extension() == ".part") part = true;
        CHECK(!part);                                                           // nothing half-written left behind
        ctl.stop(); comp->stop();
        fs::remove_all(dir, ec);
    }
    std::printf(fails ? "SCREENSHOT TEST FAILED (%d)\n" : "SCREENSHOT TEST PASSED (ALL PASSED)\n", fails);
    return fails ? 1 : 0;
}
