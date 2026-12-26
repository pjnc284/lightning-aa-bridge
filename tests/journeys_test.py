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


if __name__ == "__main__":
    r = unittest.main(exit=False).result
    print("JOURNEYS ALL PASSED" if r.wasSuccessful() else "JOURNEYS FAILED")
    sys.exit(0 if r.wasSuccessful() else 1)
