#!/usr/bin/env python3
"""Tests for tools/telemetry-receiver/journeys.py: trips and charges grouped into long trips. Standard library only.

    python3 tests/journeys_test.py
"""
import os, sys, tempfile, unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools", "telemetry-receiver"))
import journeys  # noqa: E402

T0 = 1798200000


def trip(i, start, dur, km, track=None, curve=None):
    d = {"distance_km": km, "kwh_out": km * 0.4, "kwh_regen": km * 0.03, "soc_start": 90, "soc_end": 40, "moving_s": dur}
    if track:
        d["track"] = {"columns": ["t_s", "lat", "lon", "alt_m", "kph", "heading"], "points": track}
    if curve:
        d["curve"] = curve
    return {"id": "t%d" % i, "kind": "trip", "wall_start": start, "wall_end": start + dur, "duration_s": dur, "data": d}


def charge(i, start, dur, dc=1, place=0, session=0, lat=None, lon=None):
    d = {"is_dc": dc, "soc_start": 20, "soc_end": 80, "kwh_pack": 70, "peak_kw": 180, "place": place, "session": session,
         "curve": {"columns": ["t_s", "kw", "soc", "kwh", "est", "t_pack_c"], "points": [[30, 150, 21, 1.2, 0, 25], [60, 160, 23, 2.5, 0, 26]]}}
    if lat is not None:
        d["lat"], d["lon"] = lat, lon
    return {"id": "c%d" % i, "kind": "charge", "wall_start": start, "wall_end": start + dur, "duration_s": dur, "data": d}


def road():
    """Drive 200 km, fast charge, drive 200 km, short drive at the destination; the next morning a drive home and a charge at home."""
    t = T0
    a = trip(1, t, 7200, 200, track=[[0, 35.0, -80.0, 0, 100, 0], [7200, 36.0, -79.0, 0, 100, 0]]); t += 7200 + 300
    b = charge(2, t, 2400); t += 2400 + 200
    c = trip(3, t, 7200, 200, track=[[0, 36.0, -79.0, 0, 100, 0], [7200, 37.0, -78.0, 0, 100, 0]]); t += 7200 + 1800
    d = trip(4, t, 900, 8); t += 900
    e = trip(5, t + 12 * 3600, 3600, 60); f = charge(6, t + 13 * 3600 + 600, 20000, dc=0, place=1)
    return [a, b, c, d, e, f]


class Grouping(unittest.TestCase):
    def build(self, recs, ov=None, places=None):
        return journeys.build(recs, ov or {}, places or journeys.Places())

    def test_a_road_trip(self):
        J = self.build(road())
        self.assertEqual(len(J), 1)                              # the next morning's drive home is a journey of its own, too short to be a long trip
        j = J[0]
        self.assertEqual([l["id"] for l in j["legs"]], ["t1", "t3"])
        self.assertEqual([c["id"] for c in j["charges"]], ["c2"])
        self.assertEqual((j["short_drives"], j["fast_charges"], j["fast_s"]), (1, 1, 2400))
        self.assertAlmostEqual(j["km"], 408)
        self.assertEqual([k for k, _ in j["order"]], ["leg", "charge", "leg", "short"])
        self.assertEqual(j["charges"][0]["pos"], [36.0, -79.0])     # no position of its own: where the drive before it ended
        self.assertEqual(j["charging"], [[j["charges"][0]["start"], j["charges"][0]["end"]]])

    def test_overnight_stop_splits(self):
        r = road()
        late = trip(9, r[3]["wall_end"] + 9 * 3600, 9000, 260)
        J = self.build(r + [late])
        self.assertEqual(sorted(j["id"] for j in J), ["t1", "t9"])

    def test_charge_at_home_ends_the_journey(self):
        t = T0
        recs = [trip(1, t, 9000, 260), charge(2, t + 9300, 30000, dc=0, place=1), trip(3, t + 9300 + 30000 + 600, 9000, 260)]
        J = self.build(recs)
        self.assertEqual(len(J), 2)
        self.assertEqual([c["id"] for c in J[1]["charges"]], ["c2"])     # the first journey (listed last: newest first) ends with the home charge

    def test_short_with_a_fast_charge_counts(self):
        t = T0
        J = self.build([trip(1, t, 3600, 90), charge(2, t + 3700, 1200), trip(3, t + 5000, 600, 15)])
        self.assertEqual(len(J), 1)
        J = self.build([trip(1, t, 3600, 90), charge(2, t + 3700, 1200, dc=0)])
        self.assertEqual(J, [])

    def test_conditioning_and_undated_records_are_left_out(self):
        r = road()
        r.insert(2, charge(7, r[1]["wall_start"] + 100, 600, session=1))
        r.append(dict(trip(8, 0, 100, 300), wall_start=None))
        j = self.build(r)[0]
        self.assertEqual([c["id"] for c in j["charges"]], ["c2"])

    def test_overrides(self):
        r = road()
        ov = {"names": {"t1": "To the coast"}, "charges": {"c2": {"cost": 30.65}},
              "stations": [{"network": "IONNA", "name": "South Hill, VA", "lat": 36.0005, "lon": -79.0, "radius_m": 300}]}
        j = self.build(r, ov)[0]
        self.assertEqual((j["name"], j["cost"]), ("To the coast", 30.65))
        self.assertEqual((j["charges"][0]["network"], j["charges"][0]["name"]), ("IONNA", "South Hill, VA"))
        J = self.build(r, {"split_before": ["t3"]})                   # split at the second leg: the first half still has its fast charge, the second has none
        self.assertEqual([[l["id"] for l in j["legs"]] for j in J], [["t1"]])
        J = self.build(r, {"exclude": ["c2"], "join_before": ["t5"]})    # the drive home joins it, whatever the gap
        self.assertEqual([l["id"] for l in J[0]["legs"]], ["t1", "t3", "t5"])

    def test_place_names(self):
        with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False, encoding="utf-8") as f:
            for i, (n, la, lo, a1) in enumerate([("Startville", 35.01, -80.0, "NC"), ("Midtown", 36.0, -79.02, "NC"), ("Endburg", 37.0, -78.0, "VA")]):
                f.write("\t".join([str(i), n, n, "", str(la), str(lo), "P", "PPL", "US", "", a1] + [""] * 8) + "\n")
            f.write("\t".join(["9", "Old Mill Cemetery", "x", "", "36.0001", "-79.0", "S", "CMTY", "US", "", "NC"] + [""] * 8) + "\n")   # not a town: never a name
        try:
            j = self.build(road(), places=journeys.Places(f.name))[0]
        finally:
            os.unlink(f.name)
        self.assertEqual((j["from"], j["to"]), ("Startville, NC", "Endburg, VA"))
        self.assertEqual(j["charges"][0]["name"], "Midtown, NC")
        self.assertEqual((j["legs"][1]["from"], j["legs"][1]["to"]), ("Midtown, NC", "Endburg, VA"))

    def test_efficiency_along_a_leg(self):
        pts = [[10 * k, 30.0, 80, 0, 0, 100.0] for k in range(1, 40)]    # 100 km/h at 30 kW: 3.33 km/kWh = 2.07 mi/kWh
        d = trip(1, T0, 400, 11, curve={"columns": ["t_s", "kw", "soc", "kwh", "est", "kph"], "points": pts})
        e = journeys.efficiency_series(d)
        self.assertTrue(e)
        self.assertAlmostEqual(e[-1][1], 100 / 30 * journeys.KM, places=1)
        self.assertEqual(journeys.efficiency_series(trip(2, T0, 10, 1)), [])   # no profile

    def test_summary_has_no_series(self):
        s = journeys.summary(self.build(road())[0])
        self.assertNotIn("timeline", s)
        self.assertEqual((s["legs_n"], s["charges_n"]), (2, 1))


class Sample(unittest.TestCase):
    def test_the_sample_is_one_long_trip(self):
        R = journeys.make_sample(T0 + 3 * 86400)
        self.assertTrue(all(r["sample"] and r["id"].startswith("sample-") for r in R))
        J = journeys.build(R, {}, journeys.Places())
        self.assertEqual(len(J), 1)
        j = J[0]
        self.assertTrue(j["sample"])
        self.assertEqual((len(j["legs"]), len(j["charges"]), j["fast_charges"]), (4, 4, 3))
        self.assertEqual((j["from"], j["to"]), ("Oakridge", "Summit City"))
        self.assertEqual([c["network"] for c in j["charges"]], ["VoltStop", "ChargeLine", "PlugPoint", "Hotel"])
        self.assertGreater(j["cost"], 50)
        for leg, c in zip(j["legs"], j["charges"]):                       # each stop starts where the leg before it left the battery
            self.assertLessEqual(abs(leg["soc_end"] - c["soc_start"]), 0.5)
        self.assertTrue(all(len(l["eff"]) > 50 for l in j["legs"]) and len(j["timeline"]) > 100 and len(j["route"]) == 4)

    def test_a_charge_stop_carries_its_session(self):
        J = journeys.build(journeys.make_sample(T0 + 3 * 86400), {"stations": []}, journeys.Places())
        dc, ac = J[0]["charges"][0], J[0]["charges"][3]
        D = dc["detail"]
        self.assertGreater(len(D["series"]), 20)                           # [seconds in, kW, battery %, pack C, estimated]
        t, kw, soc, tp, est = D["series"][-1]
        self.assertTrue(t > 0 and kw > 0 and 0 < soc <= 100 and tp is not None and est in (0, 1))
        self.assertEqual([p[0] for p in D["series"]], sorted(p[0] for p in D["series"]))
        self.assertIsNotNone(D["t_pack_start_c"]); self.assertEqual(D["soc_target"], 100)
        self.assertEqual((ac["detail"]["chargers"], ac["detail"]["evse_a_max"]), (1, 32))
        self.assertIsNone(ac["detail"]["taper_soc"])

    def test_a_leg_carries_its_drive(self):
        J = journeys.build(journeys.make_sample(T0 + 3 * 86400), {}, journeys.Places())
        D = J[0]["legs"][0]["detail"]
        self.assertGreater(len(D["series"]), 100)                          # [t, kW, km/h, alt m, outside C, heater kW, heat share, cool share, %, pack C, est]
        self.assertTrue(all(len(p) == 11 for p in D["series"]))
        self.assertTrue(any(p[1] < 0 for p in D["series"]) and any(p[6] and p[6] >= 0.5 for p in D["series"]))   # regen, and the pack heating at the start
        self.assertEqual((D["heat_s"], D["cool_s"]), (1500, 0))
        self.assertIsNotNone(D["t_pack_end_c"]); self.assertGreater(D["kwh_out"], J[0]["legs"][0]["kwh_net"])

    def test_a_station_found_by_name_stations_gives_its_address(self):
        R = journeys.make_sample(T0 + 3 * 86400)
        c = next(r for r in R if r["id"] == "sample-c2"); c["data"].pop("station", None); c["data"].pop("network", None)
        c["data"]["lat"], c["data"]["lon"] = 35.6, -78.5
        st = {"network": "IONNA", "name": "Garner, NC", "lat": 35.6001, "lon": -78.5001, "radius_m": 300, "title": "Garner Rechargery", "address": "1 Main St", "dc_plugs": 10}
        j = journeys.build(R, {"stations": [st]}, journeys.Places())[0]
        D = next(x for x in j["charges"] if x["id"] == "sample-c2")["detail"]
        self.assertEqual((D["title"], D["address"], D["dc_plugs"]), ("Garner Rechargery", "1 Main St", 10))

    def test_the_sample_never_joins_real_records(self):
        R = journeys.make_sample(T0 + 3 * 86400)
        real = road()
        shift = R[0]["wall_start"] - real[0]["wall_start"] + 600         # real records in the middle of the sample's day
        for r in real:
            r["wall_start"] += shift; r["wall_end"] += shift
        J = journeys.build(R + real, {}, journeys.Places())
        self.assertEqual(sorted((j["sample"], len(j["legs"])) for j in J), [(False, 2), (True, 4)])

    def test_add_and_remove_touch_only_the_sample(self):
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, "trip"))
            mine = os.path.join(d, "trip", "abc-1.json")
            open(mine, "w").write("{}")
            journeys.add_sample(d, T0)
            self.assertEqual(len(os.listdir(journeys.sample_path(d))), 8)
            other = os.path.join(journeys.sample_path(d), "notes.txt")     # something else put in the folder stays
            open(other, "w").write("x")
            self.assertEqual(journeys.remove_sample(d), 8)
            self.assertTrue(os.path.exists(mine) and os.path.exists(other))
            os.remove(other)
            journeys.add_sample(d, T0); journeys.remove_sample(d)
            self.assertFalse(os.path.exists(journeys.sample_path(d)))          # the empty folder goes too
            self.assertEqual(journeys.remove_sample(d), 0)

    def test_dashboard_endpoint(self):
        import json, threading, urllib.request, urllib.error
        from http.server import ThreadingHTTPServer
        import dashboard
        with tempfile.TemporaryDirectory() as d:
            srv = ThreadingHTTPServer(("127.0.0.1", 0), dashboard.make_handler(d))
            threading.Thread(target=srv.serve_forever, daemon=True).start()
            url = "http://127.0.0.1:%d" % srv.server_port

            def post(action, header=True):
                h = {"Content-Type": "application/json"}
                if header:
                    h["X-Dashboard"] = "1"
                req = urllib.request.Request(url + "/api/sample", data=json.dumps({"action": action}).encode(), headers=h, method="POST")
                try:
                    with urllib.request.urlopen(req, timeout=10) as r:
                        return r.status
                except urllib.error.HTTPError as e:
                    return e.code
            try:
                self.assertEqual(post("add", header=False), 403)               # another site's page cannot send the header without asking first
                self.assertFalse(os.path.exists(journeys.sample_path(d)))
                self.assertEqual(post("add"), 200)
                recs = json.load(urllib.request.urlopen(url + "/api/records", timeout=10))
                self.assertEqual(sum(1 for r in recs if r.get("sample")), 8)
                J = json.load(urllib.request.urlopen(url + "/api/journeys", timeout=10))
                self.assertEqual([j["sample"] for j in J], [True])
                self.assertEqual(post("remove"), 200)
                self.assertEqual(json.load(urllib.request.urlopen(url + "/api/records", timeout=10)), [])
                self.assertEqual(post("nonsense"), 400)
            finally:
                srv.shutdown()


class MapOption(unittest.TestCase):
    def test_tile_url(self):
        import dashboard
        self.assertIsNone(dashboard.tile_url(None))
        self.assertEqual(dashboard.tile_url("osm"), "https://tile.openstreetmap.org/{z}/{x}/{y}.png")
        self.assertEqual(dashboard.tile_url("https://tiles.example/{z}/{x}/{y}.png"), "https://tiles.example/{z}/{x}/{y}.png")
        for bad in ("http://tiles.example/{z}/{x}/{y}.png", "https://tiles.example/{z}/{x}.png", "google"):
            self.assertRaises(ValueError, dashboard.tile_url, bad)

    def test_the_page_gets_the_tiles_only_when_asked(self):
        import dashboard
        self.assertIn("const TILES=null;", dashboard.journeys_page())
        self.assertIn('const TILES="https://tile.openstreetmap.org/{z}/{x}/{y}.png";', dashboard.journeys_page(dashboard.tile_url("osm")))
        page = dashboard.journeys_page("https://x.example/{z}/{x}/{y}</script><b>")
        self.assertIn('const TILES="https://x.example/{z}/{x}/{y}\\u003c/script>\\u003cb>";', page)            # cannot end the script early
        self.assertEqual(page.count("</script>"), 1)


if __name__ == "__main__":
    r = unittest.main(exit=False).result
    print("JOURNEYS ALL PASSED" if r.wasSuccessful() else "JOURNEYS FAILED")
    sys.exit(0 if r.wasSuccessful() else 1)
