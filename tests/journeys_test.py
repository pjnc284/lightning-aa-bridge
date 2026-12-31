#!/usr/bin/env python3
"""Tests for tools/telemetry-receiver/journeys.py: drives and charges grouped into trips from home and back; and the dashboard's endpoints. Standard library only.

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
    """Drive 200 km, fast charge, drive 200 km, a short drive at the destination; the next morning a drive home and a charge at home."""
    t = T0
    a = trip(1, t, 7200, 200, track=[[0, 35.0, -80.0, 0, 100, 0], [7200, 36.0, -79.0, 0, 100, 0]]); t += 7200 + 300
    b = charge(2, t, 2400); t += 2400 + 200
    c = trip(3, t, 7200, 200, track=[[0, 36.0, -79.0, 0, 100, 0], [7200, 37.0, -78.0, 0, 100, 0]]); t += 7200 + 1800
    d = trip(4, t, 900, 8); t += 900
    e = trip(5, t + 12 * 3600, 3600, 60); f = charge(6, t + 13 * 3600 + 600, 20000, dc=0, place=1)
    return [a, b, c, d, e, f]


def trips(J):
    return [j for j in J if j["kind"] == "trip"]


def singles(J):
    return [j["charge"]["id"] for j in J if j["kind"] == "charge"]


class Grouping(unittest.TestCase):
    def build(self, recs, ov=None, places=None):
        return journeys.build(recs, ov or {}, places or journeys.Places())

    def test_a_road_trip(self):
        J = self.build(road())
        T = trips(J)
        self.assertEqual(len(T), 2)                              # no positions: the night away (a stop over 2 h) ends the first; the drive home is the second
        j = T[1]
        self.assertEqual([l["id"] for l in j["legs"]], ["t1", "t3", "t4"])   # every drive is a leg, the short one too
        self.assertEqual([c["id"] for c in j["charges"]], ["c2"])
        self.assertEqual((j["fast_charges"], j["fast_s"], j["long"]), (1, 2400, True))
        self.assertAlmostEqual(j["km"], 408)
        self.assertEqual([k for k, _ in j["order"]], ["leg", "charge", "leg", "leg"])
        self.assertEqual(j["charges"][0]["pos"], [36.0, -79.0])     # no position of its own: where the drive before it ended
        self.assertEqual(j["charging"], [[j["charges"][0]["start"], j["charges"][0]["end"]]])
        self.assertEqual(([l["id"] for l in T[0]["legs"]], T[0]["charges"], T[0]["long"]), (["t5"], [], False))
        self.assertEqual(singles(J), ["c6"])                         # the charge at home is not part of a trip

    def test_warm_ups_and_parked_with_the_truck_on(self):
        """A drive's warm-up stays on its leg; parked with the truck on mid-trip joins the trip; on its own, with no trip open, it is a record of its own."""
        r = road()
        r[0]["data"].update({"kwh_warmup": 1.2, "warmup_s": 720, "warmup_heater_kwh": 0.9, "warmup_cool_kwh": -1})
        idle = trip(9, r[2]["wall_end"] + 300, 1200, 0)
        idle["data"].update({"session": 1, "kwh_out": 1.5, "kwh_regen": 0, "kwh_cool": 1.1})
        lone = trip(10, r[5]["wall_end"] + 3 * 86400, 900, 0)
        lone["data"].update({"session": 1, "kwh_out": 0.8, "kwh_regen": 0})
        J = self.build(r + [idle, lone])
        T = trips(J)
        j = T[1]
        self.assertEqual([l["id"] for l in j["legs"]], ["t1", "t3", "t4"])          # parked: not a leg, not counted in km or the drive's energy
        self.assertEqual(j["legs"][0]["warmup"], {"s": 720, "kwh": 1.2, "heater": 0.9, "ac": None})
        self.assertIsNone(j["legs"][1]["warmup"])
        self.assertEqual([i["id"] for i in j["idles"]], ["t9"])
        self.assertEqual((j["parked_n"], j["kwh_parked"]), (2, 2.7))                   # the warm-up and the parked record
        self.assertAlmostEqual(j["km"], 408)
        self.assertEqual([k for k, _ in j["order"]], ["leg", "charge", "leg", "idle", "leg"])
        self.assertEqual(j["idles"][0]["kwh_net"], 1.5)
        lone_items = [x for x in J if x["kind"] == "idle"]
        self.assertEqual([(x["id"], x["idle"]["kwh_net"]) for x in lone_items], [("t10", 0.8)])
        self.assertNotIn("t10", [l["id"] for t in T for l in t["legs"]])

    def test_a_charge_away_keeps_the_trip_going_overnight(self):
        r = road()
        hotel = charge(7, r[3]["wall_end"] + 600, 30000, dc=0, place=0)
        T = trips(self.build(r + [hotel]))
        self.assertEqual([[l["id"] for l in j["legs"]] for j in T], [["t1", "t3", "t4", "t5"]])
        self.assertEqual([c["id"] for c in T[0]["charges"]], ["c2", "c7"])

    def test_a_workday(self):
        """Drive to work, charge there 5 h, move to another spot, work 2.5 h more, drive home and plug in: one trip."""
        t = T0
        recs = [trip(1, t, 1800, 30), charge(2, t + 2100, 5 * 3600, dc=0, place=2)]
        t += 2100 + 5 * 3600 + 300
        recs += [trip(3, t, 300, 0.4), trip(4, t + 300 + int(2.5 * 3600), 1800, 30)]
        recs.append(charge(5, t + 300 + int(2.5 * 3600) + 2100, 4 * 3600, dc=0, place=1))
        J = self.build(recs)
        self.assertEqual([([l["id"] for l in j["legs"]], [c["id"] for c in j["charges"]]) for j in trips(J)], [(["t1", "t3", "t4"], ["c2"])])
        self.assertEqual(singles(J), ["c5"])
        recs[2] = trip(3, t, 900, 12)                                # a real drive away (12 km) and 2.5 h somewhere unknown: the trip ends there
        self.assertEqual(len(trips(self.build(recs))), 2)

    def test_a_weekend_at_home_2(self):
        """Friday to Home 2 and charge; Saturday drives (one with a 3 h stop) and another charge there; Sunday back to Home 1 and charge: one trip."""
        def home(i, start, dur, n):
            c = charge(i, start, dur, dc=0, place=1); c["data"]["place_n"] = n
            return c
        H, t = 3600, T0
        recs = [trip(1, t, 2 * H, 180), home(2, t + 2 * H + 600, 5 * H, 2),
                trip(3, t + 20 * H, 900, 10), trip(4, t + 21 * H, 900, 10), home(5, t + 21.5 * H, 3 * H, 2),
                trip(6, t + 27 * H, 1200, 15), trip(7, t + 30 * H, 1200, 15),
                trip(8, t + 44 * H, 2 * H, 180), home(9, t + 46.2 * H, 8 * H, 1), trip(10, t + 60 * H, 900, 10)]
        J = self.build(recs)
        T = trips(J)
        self.assertEqual([[l["id"] for l in j["legs"]] for j in T], [["t10"], ["t1", "t3", "t4", "t6", "t7", "t8"]])
        self.assertEqual([c["id"] for c in T[1]["charges"]], ["c2", "c5"])
        self.assertEqual(singles(J), ["c9"])                                 # back at Home 1: that charge is not part of the trip
        self.assertEqual((T[1]["open"], T[0]["open"]), (False, False))
        J = self.build(recs[:7])                                             # the records stop on Saturday: the trip is not back home yet
        self.assertEqual([j["open"] for j in trips(J)], [True])
        J = self.build(recs, {"base_home": 2})                               # Home 2 as the base instead
        self.assertEqual(sorted(singles(J)), ["c2", "c5"])

    def test_tracks_tell_home(self):
        home, shop = (35.0, -80.0), (35.05, -80.05)
        t = T0
        recs = [charge(1, t, 3600, dc=0, place=1, lat=home[0], lon=home[1]),
                trip(2, t + 4000, 900, 8, track=[[0, home[0], home[1], 0, 50, 0], [900, shop[0], shop[1], 0, 50, 0]]),
                trip(3, t + 4000 + 900 + 3 * 3600, 900, 8, track=[[0, shop[0], shop[1], 0, 50, 0], [900, home[0], home[1], 0, 50, 0]]),   # 3 h at the shop: still one trip
                trip(4, t + 4000 + 2 * 900 + 3 * 3600 + 1200, 600, 5, track=[[0, home[0], home[1], 0, 50, 0], [600, home[0] + 0.0005, home[1], 0, 50, 0]])]
        T = trips(self.build(recs))
        self.assertEqual(sorted([l["id"] for l in j["legs"]] for j in T), [["t2", "t3"], ["t4"]])   # back home ended the first: 20 min later is a new trip
        T = trips(self.build(recs, {"join_before": ["t4"]}))
        self.assertEqual([[l["id"] for l in j["legs"]] for j in T], [["t2", "t3", "t4"]])

    def test_charge_at_home_ends_the_trip(self):
        t = T0
        recs = [trip(1, t, 9000, 260), charge(2, t + 9300, 30000, dc=0, place=1), trip(3, t + 9300 + 30000 + 600, 9000, 260)]
        J = self.build(recs)
        self.assertEqual([[l["id"] for l in j["legs"]] for j in trips(J)], [["t3"], ["t1"]])
        self.assertEqual(singles(J), ["c2"])

    def test_conditioning_log_and_undated(self):
        r = road()
        r.insert(2, charge(7, r[1]["wall_start"] + 100, 600, session=1))
        r.append(dict(trip(8, 0, 100, 300), wall_start=None))
        r.append(dict(charge(9, T0 - 86400, 3600, dc=0, place=2), source="log"))
        J = self.build(r)
        self.assertEqual([c["id"] for c in trips(J)[1]["charges"]], ["c2"])
        self.assertEqual(sorted(singles(J)), ["c6", "c7", "c9"])
        c7 = next(j["charge"] for j in J if j["id"] == "c7")
        self.assertTrue(c7["cond"] and not c7["log"])
        self.assertTrue(next(j["charge"] for j in J if j["id"] == "c9")["log"])

    def test_overrides(self):
        r = road()
        ov = {"names": {"t1": "To the coast"}, "charges": {"c2": {"cost": 30.65}},
              "stations": [{"network": "IONNA", "name": "South Hill, VA", "lat": 36.0005, "lon": -79.0, "radius_m": 300}]}
        j = trips(self.build(r, ov))[1]
        self.assertEqual((j["name"], j["cost"]), ("To the coast", 30.65))
        self.assertEqual((j["charges"][0]["network"], j["charges"][0]["name"]), ("IONNA", "South Hill, VA"))
        T = trips(self.build(r, {"split_before": ["t3"]}))
        self.assertEqual([[l["id"] for l in j["legs"]] for j in T], [["t5"], ["t3", "t4"], ["t1"]])
        T = trips(self.build(r, {"exclude": ["c2"], "join_before": ["t5"]}))    # the drive home joins it, whatever the gap
        self.assertEqual([[l["id"] for l in j["legs"]] for j in T], [["t1", "t3", "t4", "t5"]])

    def test_place_names(self):
        with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False, encoding="utf-8") as f:
            for i, (n, la, lo, a1) in enumerate([("Startville", 35.01, -80.0, "NC"), ("Midtown", 36.0, -79.02, "NC"), ("Endburg", 37.0, -78.0, "VA")]):
                f.write("\t".join([str(i), n, n, "", str(la), str(lo), "P", "PPL", "US", "", a1] + [""] * 8) + "\n")
            f.write("\t".join(["9", "Old Mill Cemetery", "x", "", "36.0001", "-79.0", "S", "CMTY", "US", "", "NC"] + [""] * 8) + "\n")   # not a town: never a name
        try:
            j = trips(self.build(road(), places=journeys.Places(f.name)))[1]
        finally:
            os.unlink(f.name)
        self.assertEqual(j["from"], "Startville, NC")
        self.assertEqual(j["towns"], ["Midtown, NC", "Endburg, VA"])
        self.assertEqual(j["charges"][0]["name"], "Midtown, NC")
        self.assertEqual((j["legs"][1]["from"], j["legs"][1]["to"]), ("Midtown, NC", "Endburg, VA"))

    def test_efficiency_along_a_leg(self):
        pts = [[10 * k, 30.0, 80, 0, 0, 100.0] for k in range(1, 40)]    # 100 km/h at 30 kW: 3.33 km/kWh = 2.07 mi/kWh
        d = trip(1, T0, 400, 11, curve={"columns": ["t_s", "kw", "soc", "kwh", "est", "kph"], "points": pts})
        e = journeys.efficiency_series(d)
        self.assertTrue(e)
        self.assertAlmostEqual(e[-1][1], 100 / 30 * journeys.KM, places=1)
        self.assertEqual(journeys.efficiency_series(trip(2, T0, 10, 1)), [])   # no profile

    def test_summary(self):
        J = self.build(road())
        s = journeys.summary(trips(J)[1])
        self.assertNotIn("timeline", s); self.assertNotIn("legs", s)
        self.assertEqual((s["legs_n"], s["charges_n"]), (3, 1))
        self.assertEqual([c["id"] for c in s["stops"]], ["c2"]); self.assertNotIn("detail", s["stops"][0])
        c = next(j for j in J if j["kind"] == "charge")
        self.assertIs(journeys.summary(c), c)                          # a single charge goes whole: its panel opens in the list


class Sample(unittest.TestCase):
    def test_the_sample_is_one_trip_from_home_and_back(self):
        R = journeys.make_sample(T0 + 3 * 86400)
        self.assertTrue(all(r["sample"] and r["id"].startswith("sample-") for r in R))
        J = journeys.build(R, {}, journeys.Places())
        T = [j for j in J if j["kind"] == "trip"]
        self.assertEqual(len(T), 1)
        self.assertEqual(sorted(j["charge"]["place"] for j in J if j["kind"] == "charge"), [1, 1])   # charged at home the night before and the night after
        j = T[0]
        self.assertTrue(j["sample"] and j["long"] and not j["open"])                          # back home: the last drive ends where it charged at home
        self.assertEqual((len(j["legs"]), len(j["charges"]), j["fast_charges"]), (21, 15, 9))
        self.assertEqual((j["name"], j["from"], j["to"]), ("Wilmington to Key West and back", "Wilmington, NC", "Wilmington, NC"))
        self.assertEqual([c["network"] for c in j["charges"]].count("Tesla"), 9)
        self.assertEqual([c["name"] for c in j["charges"] if c["network"] == "Hotel"], ["Jacksonville, FL"] * 2)
        self.assertEqual([c["network"] for c in j["charges"]].count("Rental"), 4)
        self.assertTrue(200 < j["cost"] < 500)
        mi = j["km"] / 1.609344
        self.assertTrue(1900 < mi < 2300 and 1.7 < mi / j["kwh_legs"] < 2.1)                   # about 2,100 mi at a Lightning's usual highway 1.9 mi/kWh
        for leg in j["legs"]:
            self.assertGreaterEqual(leg["soc_end"], 10)                                         # never arrives nearly empty
        recs = sorted(R, key=lambda r: r["wall_start"])
        for x, y in zip(recs, recs[1:]):
            self.assertLessEqual(x["wall_end"], y["wall_start"])                                # one thing at a time
            if x["kind"] == "trip" and y["kind"] == "charge":                                   # each charge starts where the drive left the battery
                self.assertLessEqual(abs(x["data"]["soc_end"] - y["data"]["soc_start"]), 0.5)
        self.assertTrue(all(len(l["eff"]) > 10 for l in j["legs"]) and len(j["timeline"]) > 100 and len(j["route"]) == 21)

    def test_the_charge_model_is_the_simulators(self):
        import lightning_dc
        R = lightning_dc.run(10, 80, 25, 15, "cooled+adapter")                  # the simulator page's model.js, run in a browser: 40.5 min, 90.8 kWh, 175 kW peak
        self.assertAlmostEqual(R[-1]["t"], 40.5, delta=0.1)
        self.assertAlmostEqual(R[-1]["e"], 90.8, delta=0.1)
        self.assertAlmostEqual(max(q["kw"] for q in R), 175.3, delta=0.5)
        R = lightning_dc.run(20, 100, 35, 30, "uncooled+adapter")               # ... a hot day on an uncooled adapter: 130.5 min, 106.7 kWh
        self.assertAlmostEqual(R[-1]["t"], 130.5, delta=0.1)
        self.assertAlmostEqual(R[-1]["e"], 106.7, delta=0.1)
        self.assertIn("pin", {q["why"] for q in R})

    def test_a_charge_stop_carries_its_session(self):
        J = journeys.build(journeys.make_sample(T0 + 3 * 86400), {"stations": []}, journeys.Places())
        j = next(x for x in J if x["kind"] == "trip")
        dc = next(c for c in j["charges"] if c["dc"] == 1)
        D = dc["detail"]
        self.assertGreater(len(D["series"]), 20)                           # [seconds in, kW, battery %, pack C, estimated, kWh so far, heater kW, pin C, the pack's limit kW, A/C kW, 12 V]
        t, kw, soc, tp, est, kwh, htr, pin, lim, ac, lv = D["series"][-1]
        self.assertTrue(all(q[10] is not None and 13.5 < q[10] < 14.6 for q in D["series"]))   # the 12 V battery, held a little over 14 V by the DC/DC
        # the pack warms as it charges and the A/C compressor chills it: its power follows the pack temperature, and its energy is the charge's kwh_cool
        S = D["series"]
        self.assertTrue(all(q[6] is not None and q[9] is not None for q in S))
        self.assertGreater(max(q[9] for q in S), 1)
        hot, cool = max(S, key=lambda q: q[3]), min(S, key=lambda q: q[3])
        self.assertGreater(hot[9], cool[9])
        self.assertAlmostEqual(D["kwh_cool"], sum(S[i][9] * (S[i][0] - S[i - 1][0]) / 3600 for i in range(1, len(S))), delta=0.25)
        self.assertTrue(20 < max(q[7] for q in D["series"]) < 81 and all(q[8] >= q[1] - 3 for q in D["series"]))   # a cooled cable: the power follows what the pack allows
        self.assertTrue(165 < dc["peak_kw"] < 195 and 25 * 60 < dc["charge_s"] < 40 * 60)    # a Lightning at a Supercharger: about 180 kW at first, 28 -> 80 % in half an hour
        self.assertTrue(t > 0 and kw > 0 and 0 < soc <= 100 and tp is not None and est in (0, 1) and kwh > 50)
        self.assertEqual([p[0] for p in D["series"]], sorted(p[0] for p in D["series"]))
        self.assertEqual((dc["network"], dc["name"]), ("Tesla", "Manning, SC"))
        self.assertEqual((D["title"], D["address"], D["dc_plugs"]), ("Manning, SC - Tesla Supercharger", "2742 Paxville Highway, Manning, SC", 60))
        self.assertIsNotNone(D["t_pack_start_c"]); self.assertEqual(D["soc_target"], 100)
        hotel = next(c for c in j["charges"] if c["network"] == "Hotel")
        self.assertEqual((hotel["detail"]["evse_a_max"], hotel["soc_end"]), (41.7, 100))
        self.assertTrue(hotel["kwh_wall"] > hotel["kwh_pack"] and 8.5 < hotel["avg_kw"] < 9.5)        # 10 kW from the wall
        rental = next(c for c in j["charges"] if c["network"] == "Rental")
        self.assertEqual(rental["detail"]["evse_a_max"], 48)
        self.assertIsNone(hotel["detail"]["taper_soc"])

    def test_a_leg_carries_its_drive(self):
        J = journeys.build(journeys.make_sample(T0 + 3 * 86400), {}, journeys.Places())
        j = next(x for x in J if x["kind"] == "trip")
        L = j["legs"][0]
        D = L["detail"]
        self.assertGreater(len(D["series"]), 100)                          # [t, kW, km/h, alt m, outside C, heater kW, heat share, cool share, %, pack C, est, kWh, A/C kW, 12 V]
        self.assertTrue(all(len(p) == 14 for p in D["series"]))
        self.assertTrue(all(14.8 < p[13] < 15.3 for p in D["series"]))       # the DC/DC holds the 12 V at ~15 V while driving
        self.assertAlmostEqual(D["series"][-1][11], L["kwh_net"], delta=0.5)
        self.assertTrue(any(p[1] < 0 for p in D["series"]) and any((p[5] or 0) > 0 for p in D["series"]))   # regen, and the heater on a December morning in NC
        self.assertTrue(105 < max(p[2] for p in D["series"]) < 130)        # 65-80 mph on I-95
        # the odometer: each leg starts where the last ended, moves by its distance, and the charges read the reading they were plugged in at
        legs = j["legs"]
        self.assertAlmostEqual(D["odo_end_km"] - D["odo_start_km"], L["km"], delta=1)
        self.assertTrue(all(abs(b["detail"]["odo_start_km"] - a["detail"]["odo_end_km"]) <= 1 for a, b in zip(legs, legs[1:])))
        self.assertTrue(all(c["detail"]["odo_start_km"] > 0 for c in j["charges"]))
        self.assertIsNotNone(D["t_pack_end_c"]); self.assertGreater(D["kwh_out"], L["kwh_net"])
        keys = [l for l in j["legs"] if l["km"] < 70]                         # the Key West days: 30-60 min out and back
        warm = [p for l in keys for p in l["detail"]["series"]]                # ... where the A/C runs: its kW over the drive adds up to the leg's kwh_cool
        self.assertGreater(max(p[12] for p in warm), 0.4)
        k0 = keys[0]["detail"]["series"]
        self.assertAlmostEqual(sum(k0[i][12] * (k0[i][0] - k0[i - 1][0]) / 3600 for i in range(1, len(k0))), keys[0]["kwh_cool"], delta=0.05 + 0.1 * keys[0]["kwh_cool"])
        self.assertEqual(len(keys), 8)
        self.assertTrue(all(20 * 60 <= l["drive_s"] <= 62 * 60 for l in keys))

    def test_a_station_found_by_name_stations_gives_its_address(self):
        R = journeys.make_sample(T0 + 3 * 86400)
        c = next(r for r in R if r["data"].get("is_dc") == 1)
        for k in ("station", "network", "title", "address", "dc_plugs"):
            c["data"].pop(k, None)
        c["data"]["lat"], c["data"]["lon"] = 35.6, -78.5
        st = {"network": "IONNA", "name": "Garner, NC", "lat": 35.6001, "lon": -78.5001, "radius_m": 300, "title": "Garner Rechargery", "address": "1 Main St", "dc_plugs": 10}
        j = next(x for x in journeys.build(R, {"stations": [st]}, journeys.Places()) if x["kind"] == "trip")
        D = next(x for x in j["charges"] if x["id"] == c["id"])["detail"]
        self.assertEqual((D["title"], D["address"], D["dc_plugs"]), ("Garner Rechargery", "1 Main St", 10))

    def test_the_sample_never_joins_real_records(self):
        R = journeys.make_sample(T0 + 3 * 86400)
        real = road()
        shift = R[0]["wall_start"] - real[0]["wall_start"] + 600         # real records in the middle of the sample's day
        for r in real:
            r["wall_start"] += shift; r["wall_end"] += shift
        J = journeys.build(R + real, {}, journeys.Places())
        self.assertEqual(sorted((j["sample"], len(j["legs"])) for j in trips(J)), [(False, 1), (False, 3), (True, 21)])

    def test_add_and_remove_touch_only_the_sample(self):
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, "trip"))
            mine = os.path.join(d, "trip", "abc-1.json")
            open(mine, "w").write("{}")
            journeys.add_sample(d, T0)
            N = len(journeys.make_sample(T0)) + 1                           # and its 12 V history (sample-lv.json)
            self.assertEqual(len(os.listdir(journeys.sample_path(d))), N)
            other = os.path.join(journeys.sample_path(d), "notes.txt")     # something else put in the folder stays
            open(other, "w").write("x")
            self.assertEqual(journeys.remove_sample(d), N)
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
                self.assertEqual(sum(1 for r in recs if r.get("sample")), len(journeys.make_sample(T0)))
                J = json.load(urllib.request.urlopen(url + "/api/trips", timeout=10))
                self.assertEqual([j["sample"] for j in J], [True, True, True])          # the trip and the two charges at home
                j = json.load(urllib.request.urlopen(url + "/api/trip?id=sample-t2", timeout=10))
                self.assertEqual(len(j["legs"]), 21)
                self.assertIn(b"F-150 Lightning: trips and charges", urllib.request.urlopen(url + "/", timeout=10).read())
                r = urllib.request.urlopen(url + "/journeys?id=sample-t2", timeout=10)     # the old long trips page sends you on
                self.assertTrue(r.geturl().endswith("/?trip=sample-t2"))
                self.assertEqual(post("remove"), 200)
                self.assertEqual(json.load(urllib.request.urlopen(url + "/api/records", timeout=10)), [])
                self.assertEqual(post("nonsense"), 400)
            finally:
                srv.shutdown()

    def test_the_12v_history(self):
        import json, threading, urllib.request, urllib.error
        from http.server import ThreadingHTTPServer
        import dashboard
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, "lv"))
            day = 86400
            b1 = {"v": 1, "id": "lv-a", "kind": "lv", "columns": ["wall_s", "v", "a", "soc", "src"],
                  "points": [[T0, 15.05, 20.0, 88.0, 0], [T0 + 300, 14.5, None, None, 1], [T0 + 600, 99, None, None, 0], ["x", 12.6, None, None, 0]]}
            b2 = {"v": 1, "id": "lv-b", "kind": "lv", "columns": ["wall_s", "v", "src"], "points": [[T0 + 300, 14.5, 1], [T0 + 10 * day, 12.61, 0]]}   # a batch sent twice overlaps; columns may differ
            for b in (b1, b2, {"v": 1, "id": "x", "kind": "trip", "points": [[T0, 13.0]]}):
                with open(os.path.join(d, "lv", b["id"] + ".json"), "w") as f:
                    json.dump(b, f)
            with open(os.path.join(d, "lv", "broken.json"), "w") as f:
                f.write("{")
            L = dashboard.lv_history(d, 0)
            self.assertEqual(L, [[T0, 15.05, 20.0, 88.0, 0, False], [T0 + 300, 14.5, None, None, 1, False], [T0 + 10 * day, 12.61, None, None, 0, False]])
            self.assertEqual([p[0] for p in dashboard.lv_history(d, 7)], [T0 + 10 * day])          # the last 7 days before the newest reading
            srv = ThreadingHTTPServer(("127.0.0.1", 0), dashboard.make_handler(d))
            threading.Thread(target=srv.serve_forever, daemon=True).start()
            url = "http://127.0.0.1:%d" % srv.server_port
            try:
                self.assertEqual(len(json.load(urllib.request.urlopen(url + "/api/lv?days=0", timeout=10))), 3)
                with self.assertRaises(urllib.error.HTTPError) as e:
                    urllib.request.urlopen(url + "/api/lv?days=x", timeout=10)
                self.assertEqual(e.exception.code, 400)
                journeys.add_sample(d, T0)                                                        # the sample brings its own, marked
                S = [p for p in dashboard.lv_history(d, 0) if p[5]]
                self.assertTrue(len(S) > 200 and all(11 < p[1] < 16 for p in S) and {p[4] for p in S} == {0, 1})
                self.assertEqual(journeys.remove_sample(d), len(journeys.make_sample(T0)) + 1)
                self.assertFalse(any(p[5] for p in dashboard.lv_history(d, 0)))
            finally:
                srv.shutdown()

    def test_dashboard_screenshots(self):
        import json, threading, urllib.request, urllib.error
        from http.server import ThreadingHTTPServer
        import dashboard
        png = b"\x89PNG\r\n\x1a\n" + b"x" * 100
        with tempfile.TemporaryDirectory() as d:
            srv = ThreadingHTTPServer(("127.0.0.1", 0), dashboard.make_handler(d))
            threading.Thread(target=srv.serve_forever, daemon=True).start()
            url = "http://127.0.0.1:%d" % srv.server_port

            def code(path, body=None, header=True):
                h = {"Content-Type": "application/json"}
                if header:
                    h["X-Dashboard"] = "1"
                req = urllib.request.Request(url + path, data=json.dumps(body).encode() if body is not None else None, headers=h, method="POST" if body is not None else "GET")
                try:
                    with urllib.request.urlopen(req, timeout=10) as r:
                        return r.status, r.read(), r.headers.get("Content-Type")
                except urllib.error.HTTPError as e:
                    return e.code, b"", None
            try:
                self.assertEqual(json.load(urllib.request.urlopen(url + "/api/shots", timeout=10)), [])     # no folder yet
                os.makedirs(os.path.join(d, "screenshot"))
                for n in ("shot-20261227-161604.png", "shot-20261228-090000.png", "shot-20261228-090000-2.png", "notes.txt"):
                    open(os.path.join(d, "screenshot", n), "wb").write(png)
                open(os.path.join(d, "secret.txt"), "w").write("no")
                L = json.load(urllib.request.urlopen(url + "/api/shots", timeout=10))
                self.assertEqual([x["name"] for x in L], ["shot-20261228-090000-2.png", "shot-20261228-090000.png", "shot-20261227-161604.png"])   # newest first; notes.txt is not one
                self.assertEqual((L[-1]["when"], L[-1]["bytes"]), ("2026-12-27 16:16:04", len(png)))
                st, body, ct = code("/shots/shot-20261227-161604.png")
                self.assertEqual((st, body, ct), (200, png, "image/png"))
                self.assertEqual(code("/shots/notes.txt")[0], 404)
                self.assertEqual(code("/shots/..%2Fsecret.txt")[0], 404)
                self.assertEqual(code("/shots/../secret.txt")[0], 404)
                self.assertEqual(code("/shots/shot-20990101-000000.png")[0], 404)   # a good name that is not there
                self.assertEqual(code("/api/shot-delete", {"name": "shot-20261227-161604.png"}, header=False)[0], 403)
                self.assertEqual(code("/api/shot-delete", {"name": "../secret.txt"})[0], 400)
                self.assertEqual(code("/api/shot-delete", {"name": "shot-20261227-161604.png"})[0], 200)
                self.assertFalse(os.path.exists(os.path.join(d, "screenshot", "shot-20261227-161604.png")))
                self.assertEqual(code("/api/shot-delete", {"name": "shot-20261227-161604.png"})[0], 404)
                self.assertTrue(os.path.exists(os.path.join(d, "secret.txt")))
                self.assertEqual(len(json.load(urllib.request.urlopen(url + "/api/shots", timeout=10))), 2)
                # several at once: a zip to download, and a delete of a list
                import io, zipfile
                st, body, ct = code("/api/shots.zip?names=shot-20261228-090000.png,shot-20261228-090000-2.png,shot-20261227-161604.png")
                self.assertEqual((st, ct), (200, "application/zip"))
                z = zipfile.ZipFile(io.BytesIO(body))
                self.assertEqual(sorted(z.namelist()), ["shot-20261228-090000-2.png", "shot-20261228-090000.png"])   # the deleted one is left out
                self.assertEqual(z.read("shot-20261228-090000.png"), png)
                with urllib.request.urlopen(url + "/api/shots.zip?names=shot-20261228-090000.png", timeout=10) as r:
                    self.assertEqual(r.headers.get("Content-Disposition"), 'attachment; filename="screenshots-20261228.zip"')
                self.assertEqual(code("/api/shots.zip?names=shot-20261228-090000.png,../secret.txt")[0], 400)
                self.assertEqual(code("/api/shots.zip?names=")[0], 400)
                self.assertEqual(code("/api/shots.zip?names=shot-20261227-161604.png")[0], 404)
                both = ["shot-20261228-090000.png", "shot-20261228-090000-2.png"]
                self.assertEqual(code("/api/shot-delete", {"names": both}, header=False)[0], 403)
                self.assertEqual(code("/api/shot-delete", {"names": both + ["notes.txt"]})[0], 400)       # one bad name: none deleted
                self.assertEqual(code("/api/shot-delete", {"names": []})[0], 400)
                self.assertEqual(len(json.load(urllib.request.urlopen(url + "/api/shots", timeout=10))), 2)
                st, body, _ = code("/api/shot-delete", {"names": both + ["shot-20261227-161604.png"]})
                self.assertEqual((st, json.loads(body)), (200, {"ok": True, "deleted": both, "missing": ["shot-20261227-161604.png"]}))
                self.assertEqual(json.load(urllib.request.urlopen(url + "/api/shots", timeout=10)), [])
                self.assertTrue(os.path.exists(os.path.join(d, "screenshot", "notes.txt")))
            finally:
                srv.shutdown()


class Editing(unittest.TestCase):
    def test_a_price_set_for_one_charge(self):
        with tempfile.TemporaryDirectory() as d:
            open(os.path.join(d, "journeys.json"), "w").write('{"stations": [{"name": "Mine", "lat": 1, "lon": 2}]}')
            journeys.set_charge_price(d, "c2", price_kwh=0.48, kwh_billed=76.5)
            ov = journeys.load_overrides(d)
            self.assertEqual((ov["charges"], ov["stations"][0]["name"]), ({"c2": {"price_kwh": 0.48, "kwh_billed": 76.5}}, "Mine"))   # what was there stays
            self.assertTrue(os.path.exists(os.path.join(d, "journeys.json.bak")))
            c = trips(journeys.build(road(), ov, journeys.Places()))[1]["charges"][0]
            self.assertEqual((c["cost"], c["cost_src"], c["kwh_billed"], c["billed_set"]), (round(0.48 * 76.5, 2), "price", 76.5, True))   # DC: what the station billed, not the pack's 70
            journeys.set_charge_price(d, "c2", price_kwh=0.48)            # no kWh billed: no billed figure is made up (the page marks the cost "at least")
            c = trips(journeys.build(road(), journeys.load_overrides(d), journeys.Places()))[1]["charges"][0]
            self.assertEqual((c["kwh_billed"], c["cost"]), (None, round(0.48 * 70, 2)))
            ac = charge(7, T0, 3600, dc=0); ac["data"]["kwh_wall"] = 80.0
            journeys.set_charge_price(d, "c7", price_kwh=0.30)            # AC: the truck measured what came from the station
            c = journeys.build([ac], journeys.load_overrides(d), journeys.Places())[0]["charge"]
            self.assertEqual((c["kwh_billed"], c["cost"]), (80.0, 24.0))
            journeys.set_charge_price(d, "c7")
            journeys.set_charge_price(d, "c2", cost=31.5)
            self.assertEqual(journeys.load_overrides(d)["charges"], {"c2": {"cost": 31.5}})
            journeys.set_charge_price(d, "c2")                            # cleared: the rate boxes price it again
            self.assertNotIn("charges", journeys.load_overrides(d))
            journeys.set_base_home(d, 2)
            self.assertEqual(journeys.load_overrides(d)["base_home"], 2)
            journeys.set_base_home(d, 1)
            self.assertNotIn("base_home", journeys.load_overrides(d))

    def test_the_station_estimate_on_dc(self):
        dc = charge(8, T0, 1800, dc=1); dc["data"].update({"kwh_pack": 60.0, "kwh_heater": 1.5, "kwh_dcdc": 0.46, "kwh_req": 66.0, "kwh_cool": 1.0, "cool_s": 900})
        c = journeys.build([dc], {}, journeys.Places())[0]["charge"]
        self.assertEqual((c["kwh_est"], c["est"]["dcdc"], c["est"]["ac"], c["est"]["cool"], c["est"]["req"], c["kwh_billed"]),
                         (63.0, 0.5, 1.0, False, 66.0, None))                 # 60 + 1.5 heater + 1.0 A/C + 0.46 / 0.92; the A/C read: no "low" note
        self.assertEqual(c["detail"]["kwh_cool"], 1.0)
        c = journeys.build([dc], {"charges": {"c8": {"price_kwh": 0.5}}}, journeys.Places())[0]["charge"]
        self.assertEqual(c["cost"], 31.5)                                 # a price alone: the estimate, not the pack's 60
        del dc["data"]["kwh_cool"]                                        # a record from before the compressor was read: chilled, so the estimate is low
        self.assertTrue(journeys.build([dc], {}, journeys.Places())[0]["charge"]["est"]["cool"])
        c = journeys.build([dc], {"charges": {"c8": {"price_kwh": 0.5, "kwh_billed": 64.0}}}, journeys.Places())[0]["charge"]
        self.assertEqual(c["cost"], 32.0)                                 # the bill wins
        old = charge(9, T0, 1800, dc=1); old["data"]["kwh_pack"] = 60.0   # an older record: no DC/DC reading, no estimate
        self.assertIsNone(journeys.build([old], {}, journeys.Places())[0]["charge"]["kwh_est"])
        ac = charge(10, T0, 1800, dc=0); ac["data"].update({"kwh_pack": 10.0, "kwh_dcdc": 0.2})
        self.assertIsNone(journeys.build([ac], {}, journeys.Places())[0]["charge"]["kwh_est"])

    def test_a_broken_file_is_not_replaced(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "journeys.json")
            open(p, "w").write('{"stations": [')                        # being edited by hand, say
            self.assertRaises(ValueError, journeys.set_charge_price, d, "c2", 1.0)
            self.assertEqual(open(p).read(), '{"stations": [')

    def test_the_endpoints(self):
        import json, threading, urllib.request, urllib.error
        from http.server import ThreadingHTTPServer
        import dashboard
        with tempfile.TemporaryDirectory() as d:
            journeys.add_sample(d, T0)
            srv = ThreadingHTTPServer(("127.0.0.1", 0), dashboard.make_handler(d))
            threading.Thread(target=srv.serve_forever, daemon=True).start()
            url = "http://127.0.0.1:%d" % srv.server_port

            def post(path, body, header=True):
                h = {"Content-Type": "application/json"}
                if header:
                    h["X-Dashboard"] = "1"
                req = urllib.request.Request(url + path, data=json.dumps(body).encode(), headers=h, method="POST")
                try:
                    with urllib.request.urlopen(req, timeout=10) as r:
                        return r.status
                except urllib.error.HTTPError as e:
                    return e.code
            try:
                self.assertEqual(post("/api/charge", {"id": "sample-c3", "cost": 12.0}, header=False), 403)
                self.assertFalse(os.path.exists(os.path.join(d, "journeys.json")))
                self.assertEqual(post("/api/charge", {"id": "nope", "cost": 12.0}), 404)
                self.assertEqual(post("/api/charge", {"id": "sample-c3", "cost": -1}), 400)
                self.assertEqual(post("/api/charge", {"id": "sample-c3", "cost": "12"}), 400)
                self.assertEqual(post("/api/charge", {"id": "sample-c3", "price_kwh": 0.5}), 200)
                self.assertEqual(journeys.load_overrides(d)["charges"], {"sample-c3": {"price_kwh": 0.5}})
                self.assertEqual(post("/api/settings", {"base_home": 0}), 400)
                self.assertEqual(post("/api/settings", {"base_home": 2}), 200)
                self.assertEqual(json.load(urllib.request.urlopen(url + "/api/settings", timeout=10)), {"base_home": 2})
            finally:
                srv.shutdown()


class Predictor(unittest.TestCase):
    def test_it_is_the_simulators_charge(self):
        import dashboard
        q = lambda **k: {a: [str(b)] for a, b in k.items()}
        code, r = dashboard.predict(q(start=10, end=80, out=15, pack=25))
        self.assertEqual(code, 200)
        self.assertAlmostEqual(r["minutes"], 40.5, delta=0.3)
        self.assertAlmostEqual(r["kwh"], 90.8, delta=0.3)
        self.assertAlmostEqual(r["peak_kw"], 175.3, delta=0.3)
        self.assertAlmostEqual(sum(r["why"].values()), r["minutes"], delta=0.3)
        self.assertEqual([b[:2] for b in r["bands"]], [[10, 20], [20, 30], [30, 40], [40, 50], [50, 60], [60, 70], [70, 80]])
        self.assertGreaterEqual(r["points"][-1][2], 79.9)
        # a station that tops out at 50 kW sets the current, and the charge takes longer
        code, slow = dashboard.predict(q(start=10, end=80, out=15, pack=25, kw=50))
        self.assertEqual(code, 200)
        self.assertLessEqual(slow["peak_kw"], 50)
        self.assertGreater(slow["minutes"], 80)

    def test_a_dc_charge_carries_what_was_predicted_at_plug_in(self):
        import lightning_dc
        R = lightning_dc.run(20, 80, 25, 15, "cooled")
        pts = [[60 + int(round(q["t"] * 60)), round(q["kw"], 1), round(q["s"], 1), round(q["e"], 2), 0] for j, q in enumerate(R) if j % 3 == 0 or j == len(R) - 1]
        pts.insert(0, [30, 0.2, 20.0, 0.0, 0])                                  # plugged in, not drawing yet
        x = {"is_dc": 1, "session": 0, "soc_start": 20, "soc_end": 80, "t_pack_start_c": 25, "t_ext_start_c": 15,
             "curve": {"columns": ["t_s", "kw", "soc", "kwh", "est"], "points": pts}}
        p = journeys.charge_detail({"id": "c1"}, x, {"network": "EVgo"})["pred"]
        self.assertEqual(p["cable"], "cooled")
        self.assertAlmostEqual(p["minutes"], R[-1]["t"] + 1 / 6.0, delta=0.05)
        self.assertAlmostEqual(p["took"], p["minutes"], delta=1.0)
        self.assertEqual(p["series"][0][0], 30)                                 # from the point before it began to draw power
        self.assertGreaterEqual(p["series"][-1][2], 79.9)
        self.assertEqual(journeys.charge_detail({"id": "c1"}, x, {"network": "Tesla"})["pred"]["cable"], "cooled+adapter")
        warm = journeys.charge_detail({"id": "c1"}, dict(x, t_max_start_c=38), {})["pred"]   # the warmest module, when it was read
        self.assertEqual(warm["pack_c"], 38)
        self.assertGreater(warm["minutes"], p["minutes"])
        for bad in (dict(is_dc=0), dict(session=1), dict(soc_end=None), dict(t_pack_start_c=None)):
            self.assertIsNone(journeys.charge_detail({"id": "c1"}, dict(x, **bad), {})["pred"], bad)

    def test_a_charge_under_way_resumes(self):
        import lightning_dc
        full = lightning_dc.run(10, 80, 8, 0, "cooled+adapter", tmin=6)
        for cut in (10, 20):
            k = next(i for i, q in enumerate(full) if q["t"] >= cut)
            pts = [(q["t"], q["s"], q["kw"]) for q in full[:k + 1:3]]
            boost, chill = lightning_dc.progress(pts, 6)
            q = full[k]
            R = lightning_dc.run(q["s"], 80, q["pack"], 0, "cooled+adapter", tmin=6, pin=q["pin"], t0=q["t"] * 60, boost0=boost, chill0=chill,
                                 a0=lightning_dc.amps_of(q["kw"], q["s"]))
            self.assertAlmostEqual(R[-1]["t"], full[-1]["t"], delta=1.0, msg=cut)

    def test_the_sample_shows_a_stop_slower_than_predicted(self):
        import time
        took = []
        for d in journeys.make_sample(time.time()):
            if d["kind"] == "charge" and d["data"].get("is_dc") == 1:
                p = journeys.charge_detail(d, d["data"], {"network": "Tesla"})["pred"]
                self.assertIsNotNone(p)
                took.append(p["took"] - p["minutes"])
        self.assertTrue(any(v > 3 for v in took))                               # a stall sharing its cabinet
        self.assertTrue(any(abs(v) < 1 for v in took))

    def test_bad_settings_are_refused(self):
        import dashboard
        q = lambda **k: {a: [str(b)] for a, b in k.items()}
        ok = dict(start=10, end=80, out=15, pack=25)
        for bad in (dict(end=10), dict(end=5), dict(start=-1), dict(end=101), dict(out=60), dict(pack="x"),
                    dict(pack="nan"), dict(kw=0), dict(amps=5), dict(cable="garden hose")):
            code, msg = dashboard.predict(q(**dict(ok, **bad)))
            self.assertEqual(code, 400, bad)
            self.assertIsInstance(msg, str)
        self.assertEqual(dashboard.predict({})[0], 400)

    def test_the_endpoint(self):
        import json, threading, urllib.request, urllib.error
        from http.server import ThreadingHTTPServer
        import dashboard
        with tempfile.TemporaryDirectory() as d:
            srv = ThreadingHTTPServer(("127.0.0.1", 0), dashboard.make_handler(d))
            threading.Thread(target=srv.serve_forever, daemon=True).start()
            url = "http://127.0.0.1:%d/api/predict" % srv.server_port
            try:
                r = json.load(urllib.request.urlopen(url + "?start=10&end=80&out=15&pack=25&cable=cooled", timeout=10))
                self.assertAlmostEqual(r["minutes"], 40.5, delta=0.3)
                with self.assertRaises(urllib.error.HTTPError) as e:
                    urllib.request.urlopen(url + "?start=80&end=10&out=15&pack=25", timeout=10)
                self.assertEqual(e.exception.code, 400)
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
        self.assertIn("const TILES=null;", dashboard.page())
        self.assertIn('const TILES="https://tile.openstreetmap.org/{z}/{x}/{y}.png";', dashboard.page(dashboard.tile_url("osm")))
        page = dashboard.page("https://x.example/{z}/{x}/{y}</script><b>")
        self.assertIn('const TILES="https://x.example/{z}/{x}/{y}\\u003c/script>\\u003cb>";', page)            # cannot end the script early
        self.assertEqual(page.count("</script>"), 1)


if __name__ == "__main__":
    r = unittest.main(exit=False).result
    print("JOURNEYS ALL PASSED" if r.wasSuccessful() else "JOURNEYS FAILED")
    sys.exit(0 if r.wasSuccessful() else 1)
