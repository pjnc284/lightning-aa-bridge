#pragma once
// Writes one packed I420 frame (w*h*3/2 bytes, as Compositor::captureNextFrame hands it over) to a PNG file with GStreamer's own converter and
// encoder (appsrc ! videoconvert ! pngenc ! filesink): no image library of our own. gst_init() must have run. Blocking (about a second for 1080p on
// the Pi 4): call it from a worker thread. Writes <path>.part and renames it, so a half-written file never has the final name.
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace still {

inline bool savePng(const std::string& path, const std::vector<uint8_t>& i420, int w, int h, std::string* err = nullptr) {
    auto fail = [&](const std::string& e) { if (err) *err = e; return false; };
    if (w <= 0 || h <= 0 || (w & 1) || (h & 1) || i420.size() != (size_t)w * h * 3 / 2) return fail("no picture");
    GError* ge = nullptr;
    GstElement* pl = gst_parse_launch("appsrc name=src format=time ! videoconvert ! video/x-raw,format=RGB ! pngenc compression-level=3 ! filesink name=out", &ge);
    if (!pl) { const std::string e = ge ? ge->message : "pipeline"; if (ge) g_error_free(ge); return fail(e); }
    if (ge) g_error_free(ge);
    const std::string part = path + ".part";
    GstElement* src = gst_bin_get_by_name(GST_BIN(pl), "src");
    GstElement* out = gst_bin_get_by_name(GST_BIN(pl), "out");
    g_object_set(out, "location", part.c_str(), nullptr);
    GstCaps* caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "I420", "width", G_TYPE_INT, w, "height", G_TYPE_INT, h,
                                        "framerate", GST_TYPE_FRACTION, 0, 1, nullptr);
    gst_app_src_set_caps(GST_APP_SRC(src), caps); gst_caps_unref(caps);
    bool ok = gst_element_set_state(pl, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
    std::string e;
    if (ok) {
        GstBuffer* b = gst_buffer_new_allocate(nullptr, i420.size(), nullptr);
        gst_buffer_fill(b, 0, i420.data(), i420.size());
        GST_BUFFER_PTS(b) = 0; GST_BUFFER_DURATION(b) = GST_SECOND;
        ok = gst_app_src_push_buffer(GST_APP_SRC(src), b) == GST_FLOW_OK && gst_app_src_end_of_stream(GST_APP_SRC(src)) == GST_FLOW_OK;
        if (!ok) e = "push";
    } else e = "start";
    if (ok) {
        GstBus* bus = gst_element_get_bus(pl);
        GstMessage* m = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, (GstMessageType)(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
        if (!m) { ok = false; e = "timed out"; }
        else {
            if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) { GError* me = nullptr; gst_message_parse_error(m, &me, nullptr); e = me ? me->message : "error"; if (me) g_error_free(me); ok = false; }
            gst_message_unref(m);
        }
        gst_object_unref(bus);
    }
    gst_element_set_state(pl, GST_STATE_NULL);
    gst_object_unref(src); gst_object_unref(out); gst_object_unref(pl);
    if (ok && std::rename(part.c_str(), path.c_str()) != 0) { ok = false; e = std::string("rename: ") + std::strerror(errno); }
    if (!ok) { std::remove(part.c_str()); return fail(e); }
    return true;
}

}  // namespace still
