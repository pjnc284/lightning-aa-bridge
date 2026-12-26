#!/usr/bin/env python3
"""Tests for tools/telemetry-receiver/name_stations.py, with both services faked: nothing is sent anywhere.

    python3 tests/name_stations_test.py
"""
import json, os, sys, tempfile, unittest, urllib.error

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools", "telemetry-receiver"))
import name_stations as ns  # noqa: E402

T0 = 1798200000


def trip(i, start, end_pos):
    return {"id": "t%d" % i, "kind": "trip", "wall_start": start, "wall_end": start + 3600, "duration_s": 3600,
            "data": {"distance_km": 150, "track": {"columns": ["t_s", "lat", "lon", "alt_m", "kph", "heading"], "points": [[0, 35.0, -80.0, 0, 0, 0], [3600, end_pos[0], end_pos[1], 0, 0, 0]]}}}


def charge(i, start, dc=1, place=0, pos=None, session=0):
    d = {"is_dc": dc, "place": place, "session": session}
    if pos:
        d["lat"], d["lon"] = pos
    return {"id": "c%d" % i, "kind": "charge", "wall_start": start, "wall_end": start + 1800, "duration_s": 1800, "data": d}


NLR_ANSWER = {"fuel_stations": [{"station_name": "Sheetz 123", "ev_network": "EVgo Network", "street_address": "1 Main St", "city": "Graham", "state": "NC",
                                 "latitude": 36.0703, "longitude": -79.4005, "ev_dc_fast_num": 4}]}
OSM_ANSWER = {"elements": [{"type": "node", "lat": 36.7265, "lon": -78.129, "tags": {"amenity": "charging_station", "operator": "IONNA", "addr:city": "South Hill",
                                                                                     "addr:state": "Virginia", "name": "IONNA Rechargery"}}]}


class Lookups(unittest.TestCase):
    def test_nlr_answer(self):
        urls = []
        r = ns.nlr_lookup((36.0701, -79.4002), "KEY", 300, get=lambda u, data=None: urls.append(u) or NLR_ANSWER)
        self.assertEqual((r["network"], r["name"], r["source"], r["title"], r["dc_plugs"]), ("EVgo", "Graham, NC", "nlr", "Sheetz 123", 4))
        self.assertIn("developer.nlr.gov/api/alt-fuel-stations/v1/nearest.json?", urls[0])
        self.assertIn("ev_charging_level=dc_fast", urls[0]); self.assertIn("api_key=KEY", urls[0])
        self.assertIsNone(ns.nlr_lookup((36.2, -79.4), "KEY", 300, get=lambda u, data=None: NLR_ANSWER))   # the answer's station is 14 km away: not this one

    def test_osm_answer(self):
        sent = []
        r = ns.osm_lookup((36.7266, -78.1291), 300, ns.journeys.Places(), get=lambda u, data=None: sent.append(data) or OSM_ANSWER)
        self.assertEqual((r["network"], r["name"], r["source"]), ("IONNA", "South Hill, VA", "osm"))
        self.assertIn(b"charging_station", sent[0])
        self.assertIsNone(ns.osm_lookup((36.7, -78.1), 300, ns.journeys.Places(), get=lambda u, data=None: {"elements": []}))

    def test_network_names(self):
        self.assertEqual([ns.tidy_network(n) for n in ("EVgo Network", "Non-Networked", "Tesla", "ChargePoint Network", None)], ["EVgo", None, "Tesla", "ChargePoint", None])
        self.assertEqual([ns.tidy_network(n) for n in ("EVGO_NETWORK", "RIVIAN_ADVENTURE", "IONNA", "NON_NETWORKED", "SOME_NEW_CO_NETWORK")],
                         ["EVgo", "Rivian", "IONNA", None, "Some New Co"])                 # NLR's codes
        self.assertEqual([ns.tidy_network(n) for n in ("Supercharger", "Tesla Supercharger")], ["Tesla", "Tesla"])   # OpenStreetMap's name for Tesla's network


class Run(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.d = self.tmp.name
        self.calls = []

    def tearDown(self):
        self.tmp.cleanup()

    def nlr(self, answer):
        def f(pos, key, radius_m):
            self.calls.append(("nlr", pos))
            if isinstance(answer, Exception):
                raise answer
            return answer
        return f

    def osm(self, answer):
        def f(pos, radius_m, places):
            self.calls.append(("osm", pos))
            return answer
        return f

    def go(self, records, nlr, osm, **kw):
        out = []
        n = ns.run(self.d, "KEY", records=records, nlr=nlr, osm=osm, log=out.append, pause_s=0, **kw)
        return n, out

    def ov(self):
        with open(os.path.join(self.d, "journeys.json"), encoding="utf-8") as f:
            return json.load(f)

    def test_names_a_dc_charge_from_the_drive_before_it(self):
        recs = [trip(1, T0, (36.0701, -79.4002)), charge(2, T0 + 3900)]
        found = {"network": "EVgo", "name": "Graham, NC", "lat": 36.0703, "lon": -79.4005, "source": "nlr", "title": "Sheetz 123"}
        n, out = self.go(recs, self.nlr(found), self.osm(None))
        self.assertEqual(n, 1)
        self.assertEqual(self.calls, [("nlr", (36.0701, -79.4002))])
        st = self.ov()["stations"]
        self.assertEqual((st[0]["network"], st[0]["name"], st[0]["radius_m"]), ("EVgo", "Graham, NC", 300))
        self.calls.clear()
        n, out = self.go(recs, self.nlr(found), self.osm(None))           # named now: not looked up again
        self.assertEqual((n, self.calls), (0, []))

    def test_home_work_ac_conditioning_sample_and_no_position_are_never_sent(self):
        recs = [trip(1, T0, (36.0, -79.0)), charge(2, T0 + 3700, place=1), charge(3, T0 + 6000, place=2), charge(4, T0 + 9000, dc=0),
                charge(5, T0 + 12000, session=1), dict(charge(6, T0 + 15000), sample=True), charge(7, T0 + 90000)]
        n, out = self.go(recs, self.nlr({"name": "x", "lat": 1, "lon": 1, "source": "nlr"}), self.osm(None))
        self.assertEqual((n, self.calls), (0, []))
        self.assertTrue(any("without a position" in line for line in out))
        n, out = self.go(recs, self.nlr({"name": "x", "lat": 36.0, "lon": -79.0, "source": "nlr"}), self.osm(None), include_ac=True)
        self.assertEqual(len(self.calls), 1)                              # --ac: the AC charge away from home, nothing else

    def test_falls_back_to_openstreetmap(self):
        recs = [charge(2, T0, pos=(36.7266, -78.1291))]
        osm_found = {"network": "IONNA", "name": "South Hill, VA", "lat": 36.7265, "lon": -78.129, "source": "osm"}
        n, out = self.go(recs, self.nlr(None), self.osm(osm_found))
        self.assertEqual(([c[0] for c in self.calls], n, self.ov()["stations"][0]["source"]), (["nlr", "osm"], 1, "osm"))
        self.tearDown(); self.setUp()
        n, out = self.go(recs, self.nlr(urllib.error.HTTPError("u", 403, "Forbidden", None, None)), self.osm(osm_found))   # a refused key: still found
        self.assertEqual(n, 1)
        self.assertTrue(any("osm" in line for line in out))

    def test_a_miss_is_remembered_but_an_error_is_not(self):
        recs = [charge(2, T0, pos=(40.0, -100.0))]
        n, out = self.go(recs, self.nlr(None), self.osm(None))
        self.assertEqual(self.ov()["station_misses"], [[40.0, -100.0]])
        self.calls.clear()
        self.go(recs, self.nlr(None), self.osm(None))
        self.assertEqual(self.calls, [])                                  # not asked again
        self.tearDown(); self.setUp()
        self.go(recs, self.nlr(urllib.error.URLError("no network")), self.osm(None))
        self.assertFalse(os.path.exists(os.path.join(self.d, "journeys.json")))   # nothing learned: nothing written, asked again next time

    def test_keeps_the_users_own_entries_and_a_backup(self):
        path = os.path.join(self.d, "journeys.json")
        mine = {"names": {"t1": "Christmas"}, "charges": {"c9": {"cost": 12.5}}, "stations": [{"network": "Mine", "name": "Here", "lat": 10, "lon": 10}]}
        with open(path, "w", encoding="utf-8") as f:
            json.dump(mine, f)
        self.go([charge(2, T0, pos=(36.0, -79.0))], self.nlr({"network": "EVgo", "name": "Graham, NC", "lat": 36.0, "lon": -79.0, "source": "nlr"}), self.osm(None))
        ov = self.ov()
        self.assertEqual((ov["names"], ov["charges"], ov["stations"][0]), (mine["names"], mine["charges"], mine["stations"][0]))
        self.assertEqual(len(ov["stations"]), 2)
        with open(path + ".bak", encoding="utf-8") as f:
            self.assertEqual(json.load(f), mine)

    def test_a_broken_journeys_json_is_left_alone(self):
        path = os.path.join(self.d, "journeys.json")
        with open(path, "w", encoding="utf-8") as f:
            f.write("{oops")
        n, out = self.go([charge(2, T0, pos=(36.0, -79.0))], self.nlr({"name": "x", "lat": 36.0, "lon": -79.0, "source": "nlr"}), self.osm(None))
        self.assertEqual((n, self.calls), (0, []))
        with open(path, encoding="utf-8") as f:
            self.assertEqual(f.read(), "{oops")

    def test_dry_run_sends_and_writes_nothing(self):
        n, out = self.go([charge(2, T0, pos=(36.0, -79.0))], self.nlr(None), self.osm(None), dry_run=True)
        self.assertEqual((n, self.calls), (0, []))
        self.assertTrue(any("would look it up" in line for line in out))
        self.assertFalse(os.path.exists(os.path.join(self.d, "journeys.json")))


if __name__ == "__main__":
    r = unittest.main(exit=False).result
    print("NAME STATIONS ALL PASSED" if r.wasSuccessful() else "NAME STATIONS FAILED")
    sys.exit(0 if r.wasSuccessful() else 1)
