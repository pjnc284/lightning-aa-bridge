#!/usr/bin/env python3
"""Long trips: the receiver's trips and charges grouped into journeys (drive, charge, drive ... arrive). Standard library only.

Nothing here changes the stored records: a journey is worked out from them each time, so a better rule, or a correction in the overrides file, applies to
every journey at once.

Grouping. Records in time order belong to one journey while each starts within MAX_GAP_S of the end of the one before (a charge stop sits between two legs;
a lunch stop without charging is usually already one trip, the bridge merges those). An overnight stop, or a charge at home, ends it. A group is a long trip
when its drives add up to at least MIN_KM, or to MIN_KM_DC with a DC fast charge in it. Plugged-in conditioning (session 1) is not part of a journey.

Legs are the drives of at least SHORT_KM; shorter ones (around town at the destination) are counted as short drives.

Overrides: <data>/journeys.json, all optional, keys are record ids:
  {"names":   {"<first record id of the journey>": "Holiday at the beach"},
   "split_before": ["<id>"],          a journey starts at this record
   "join_before":  ["<id>"],          this record continues the journey before it, whatever the gap
   "exclude":      ["<id>"],          left out of journeys
   "charges":  {"<charge id>": {"network": "IONNA", "name": "South Hill, VA", "cost": 30.65}},
   "stations": [{"network": "EVgo", "name": "Graham, NC", "lat": 36.07, "lon": -79.4, "radius_m": 400}]}
A station matches a charge within its radius (the charge's own position, or else where the drive before it ended), so a station named once names every
later visit.

Place names: with a GeoNames city list (cities15000.txt or cities5000.txt from https://download.geonames.org/export/dump/, unzipped) the start, the end and
the legs are named after the nearest town, looked up here: no position is sent anywhere.
"""
import json, math, os

MAX_GAP_S = 2 * 3600          # a longer stop without charging ends the journey
MIN_KM = 240.0                # about 150 mi of driving: a long trip
MIN_KM_DC = 80.0              # ... or 50 mi with a DC fast charge on the way
SHORT_KM = 16.0               # drives under 10 mi are "short drives", not legs
KM = 0.621371


def num(v):
    return v if isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v) else None


def known(v, none):
    v = num(v)
    return None if v is None or v <= none else v


def haversine_km(a, b):
    r = math.pi / 180
    dlat, dlon = (b[0] - a[0]) * r, (b[1] - a[1]) * r
    h = math.sin(dlat / 2) ** 2 + math.cos(a[0] * r) * math.cos(b[0] * r) * math.sin(dlon / 2) ** 2
    return 12742.0 * math.asin(min(1.0, math.sqrt(h)))


class Places:
    """Nearest town from a GeoNames file (tab separated: name in column 1, lat 4, lon 5, feature class 6, country 8, admin1 10). Empty when there is no file."""
    def __init__(self, path=None, max_km=40.0):
        self.cells, self.max_km = {}, max_km
        if not path:
            return
        with open(path, encoding="utf-8") as f:
            for line in f:
                c = line.rstrip("\n").split("\t")
                if len(c) < 11 or (c[6] and c[6] != "P"):              # towns only (feature class P): the country files also list streams, churches ...
                    continue
                try:
                    lat, lon = float(c[4]), float(c[5])
                except ValueError:
                    continue
                name = c[1] + (", " + c[10] if c[8] == "US" and c[10] else ", " + c[8] if c[8] else "")
                self.cells.setdefault((int(math.floor(lat)), int(math.floor(lon))), []).append((lat, lon, name))

    def name(self, pos):
        if not pos or not self.cells:
            return None
        best, bd = None, self.max_km
        ci, cj = int(math.floor(pos[0])), int(math.floor(pos[1]))
        for i in (ci - 1, ci, ci + 1):
            for j in (cj - 1, cj, cj + 1):
                for lat, lon, n in self.cells.get((i, j), ()):
                    d = haversine_km(pos, (lat, lon))
                    if d < bd:
                        best, bd = n, d
        return best


def load_overrides(data_dir):
    p = os.path.join(data_dir, "journeys.json")
    try:
        with open(p, encoding="utf-8") as f:
            o = json.load(f)
        return o if isinstance(o, dict) else {}
    except (OSError, ValueError):
        return {}


def columns(curve):
    """A record's curve as a list of dicts (missing columns are None)."""
    if not isinstance(curve, dict):
        return []
    cols, out = curve.get("columns") or [], []
    for p in curve.get("points") or []:
        out.append({c: (p[i] if i < len(p) else None) for i, c in enumerate(cols)})
    return out


def track_of(d):
    t = (d.get("data") or {}).get("track")
    if not isinstance(t, dict):
        return []
    cols = t.get("columns") or []
    try:
        it, ilat, ilon = cols.index("t_s"), cols.index("lat"), cols.index("lon")
    except ValueError:
        return []
    return [(p[it], p[ilat], p[ilon]) for p in t.get("points") or [] if num(p[ilat]) is not None and num(p[ilon]) is not None]


def end_of(d):
    return d.get("wall_end") or ((d.get("wall_start") or 0) + (d.get("duration_s") or 0))


def is_trip(d):
    return d.get("kind") == "trip"


def is_cond(d):
    return d.get("kind") == "charge" and num((d.get("data") or {}).get("session")) == 1


def group(records, ov):
    """Records -> lists of records, one list per candidate journey (not yet filtered by length)."""
    excl, split, join = set(ov.get("exclude") or []), set(ov.get("split_before") or []), set(ov.get("join_before") or [])
    recs = [d for d in records if d.get("wall_start") and d.get("id") not in excl and not is_cond(d) and d.get("source") != "log"]
    recs.sort(key=lambda d: d["wall_start"])
    groups, cur, cur_end = [], [], 0
    for d in recs:
        x = d.get("data") or {}
        home_charge = d.get("kind") == "charge" and num(x.get("place")) == 1
        if cur and (d["id"] in join or (d["id"] not in split and d["wall_start"] - cur_end <= MAX_GAP_S)):
            cur.append(d)
            cur_end = max(cur_end, end_of(d))
        else:
            if cur:
                groups.append(cur)
            cur, cur_end = [d], end_of(d)
        if home_charge and d["id"] not in join:              # plugged in at home: the journey ends with this charge
            groups.append(cur)
            cur = []
    if cur:
        groups.append(cur)
    return groups


def is_long(g):
    km = sum(num((d.get("data") or {}).get("distance_km")) or 0 for d in g if is_trip(d))
    dc = any(num((d.get("data") or {}).get("is_dc")) == 1 for d in g if d.get("kind") == "charge")
    return km >= MIN_KM or (dc and km >= MIN_KM_DC)


def efficiency_series(d, window_s=120):
    """mi/kWh along a drive: distance over energy in a sliding window, so a single regen or hill point does not spike. [(t_s, mi_per_kwh)]."""
    P = [p for p in columns((d.get("data") or {}).get("curve")) if num(p.get("t_s")) is not None and num(p.get("kw")) is not None]
    if not P or "kph" not in P[0]:
        return []
    out, prev_t = [], 0
    seg = []
    for p in P:
        dt = p["t_s"] - prev_t
        prev_t = p["t_s"]
        if dt <= 0 or dt > 120 or num(p.get("kph")) is None:
            seg = []
            continue
        seg.append((p["t_s"], p["kph"] * dt / 3600.0, p["kw"] * dt / 3600.0))
        while seg and p["t_s"] - seg[0][0] > window_s:
            seg.pop(0)
        km, kwh = sum(s[1] for s in seg), sum(s[2] for s in seg)
        if kwh > 0.03 and km > 0.05:
            out.append((p["t_s"], round(min(6.0, km * KM / kwh), 2)))
    return out


def thin(pts, n):
    if len(pts) <= n:
        return pts
    step = len(pts) / float(n)
    return [pts[int(i * step)] for i in range(n)] + [pts[-1]]


def leg_detail(d, x):
    """What a leg's panel shows beyond its row: the drive over time (seconds in, kW (+ drawn, - regen), km/h, altitude m, outside C, heater kW, the share of
    the step the battery's mode was HEAT / cooling, battery %, pack C, estimated) and its other readings; unknown values are None."""
    pts = []
    for p in columns(x.get("curve")):
        t, kw = num(p.get("t_s")), num(p.get("kw"))
        if t is None or kw is None:
            continue
        pts.append([t, round(kw, 2), known(p.get("kph"), -0.5), known(p.get("alt_m"), -900), known(p.get("t_ext_c"), -900), known(p.get("heater_kw"), -0.5),
                    known(p.get("heat_f"), -0.5), known(p.get("cool_f"), -0.5), known(p.get("soc"), -0.5), known(p.get("t_pack_c"), -900), 1 if p.get("est") else 0])
    out = {"series": thin(pts, 500), "wall_est": bool(d.get("wall_est")), "end_reason": d.get("end_reason")}
    for k, none in (("moving_s", -0.5), ("fast_s", -0.5), ("kwh_out", -0.5), ("kwh_stopped", -0.5), ("peak_kw", -1e9), ("peak_regen_kw", -1e9),
                    ("descent_m", -0.5), ("t_pack_start_c", -900), ("t_pack_end_c", -900), ("t_pack_max_c", -900), ("t_ext_end_c", -900),
                    ("kwh_remaining_start", -0.5), ("kwh_remaining_end", -0.5), ("odo_start_km", -0.5), ("odo_end_km", -0.5),
                    ("range_start_km", -0.5), ("range_end_km", -0.5), ("heat_s", -0.5), ("cool_s", -0.5), ("precond_s", -0.5)):
        out[k] = known(x.get(k), none)
    return out


def charge_detail(d, x, info):
    """What a charge stop's panel shows beyond the stop line: the session over time (seconds in, kW into the pack, battery %, pack temperature) and its
    other readings; unknown values are None."""
    pts = []
    for p in columns(x.get("curve")):
        t, kw = num(p.get("t_s")), num(p.get("kw"))
        if t is None or kw is None:
            continue
        pts.append([t, round(kw, 2), known(p.get("soc"), -0.5), known(p.get("t_pack_c"), -900), 1 if p.get("est") else 0])
    out = {"series": thin(pts, 400), "wall_est": bool(d.get("wall_est"))}
    for k, none in (("taper_soc", -0.5), ("t_pack_start_c", -900), ("t_pack_end_c", -900), ("t_pack_max_c", -900), ("t_ext_start_c", -900),
                    ("t_ext_end_c", -900), ("chargers", -0.5), ("evse_v_avg", 0), ("evse_a_avg", 0), ("evse_a_max", 0), ("kwh_heater", -0.5),
                    ("heat_s", -0.5), ("cool_s", -0.5), ("place", -0.5), ("place_n", -0.5), ("kwh_remaining_start", -0.5), ("kwh_remaining_end", -0.5),
                    ("soc_target", 0), ("target_reached_s", -0.5), ("precond_s", -0.5), ("evse_offer_a", 0)):
        out[k] = known(x.get(k), none)
    for k in ("title", "address", "dc_plugs"):
        out[k] = info.get(k)
    return out


def build(records, ov, places):
    trips_by_id = {}
    out = []
    real, sample = [r for r in records if not r.get("sample")], [r for r in records if r.get("sample")]
    for g in group(real, ov) + group(sample, ov):   # the sample never joins a real journey
        if not is_long(g):
            continue
        jid = g[0]["id"]
        legs, charges, shorts, timeline, spans, route = [], [], [], [], [], []
        last_pos = None
        for d in g:
            x = d.get("data") or {}
            t0 = d["wall_start"]
            pts = []
            for p in columns(x.get("curve")):
                ts = num(p.get("t_s"))
                if ts is not None:
                    pts.append([t0 + ts, known(p.get("soc"), -0.5), known(p.get("t_pack_c"), -900)])
            if not any(q[2] is not None for q in pts):            # no pack temperature along the record (from before the bridge kept it): its start and end
                pts.append([t0, known(x.get("soc_start"), -0.5), known(x.get("t_pack_start_c"), -900)])
                pts.append([end_of(d), known(x.get("soc_end"), -0.5), known(x.get("t_pack_end_c"), -900)])
            timeline += [q for q in pts if q[1] is not None or q[2] is not None]
            if is_trip(d):
                km = num(x.get("distance_km")) or 0
                tr = track_of(d)
                start = (tr[0][1], tr[0][2]) if tr else None
                end = (tr[-1][1], tr[-1][2]) if tr else None
                if end:
                    last_pos = end
                if km < SHORT_KM:
                    shorts.append({"id": d["id"], "km": km})
                    if tr:
                        route.append({"leg": None, "pts": [[round(a, 5), round(b, 5)] for _, a, b in thin(tr, 60)]})
                    continue
                net = (num(x.get("kwh_out")) or 0) - (num(x.get("kwh_regen")) or 0)
                drive_s = num(x.get("moving_s")) or d.get("duration_s") or 0
                leg = {"id": d["id"], "start": t0, "end": end_of(d), "km": km, "drive_s": drive_s, "duration_s": d.get("duration_s"),
                       "kwh_net": round(net, 3), "kwh_regen": num(x.get("kwh_regen")), "kwh_heater": known(x.get("kwh_heater"), -0.5),
                       "soc_start": known(x.get("soc_start"), -0.5), "soc_end": known(x.get("soc_end"), -0.5),
                       "t_ext_avg_c": known(x.get("t_ext_avg_c"), -900), "t_ext_start_c": known(x.get("t_ext_start_c"), -900),
                       "climb_m": known(x.get("climb_m"), -0.5), "max_kph": num(x.get("max_kph")),
                       "from": places.name(start) or (x.get("from_name") if d.get("sample") else None),
                       "to": places.name(end) or (x.get("to_name") if d.get("sample") else None), "eff": thin(efficiency_series(d), 240),
                       "detail": leg_detail(d, x)}
                legs.append(leg)
                if tr:
                    route.append({"leg": len(legs) - 1, "pts": [[round(a, 5), round(b, 5)] for _, a, b in thin(tr, 400)]})
            else:
                pos = (x["lat"], x["lon"]) if num(x.get("lat")) is not None and num(x.get("lon")) is not None else last_pos
                info = dict((ov.get("charges") or {}).get(d["id"]) or {})
                if d.get("sample"):                                 # the sample names its own stations and prices
                    for k, v in (("network", x.get("network")), ("name", x.get("station")), ("cost", x.get("cost_usd"))):
                        if v is not None:
                            info.setdefault(k, v)
                if pos and not info.get("name"):
                    for st in ov.get("stations") or []:
                        try:
                            if haversine_km(pos, (float(st["lat"]), float(st["lon"]))) * 1000 <= float(st.get("radius_m", 400)):
                                info.setdefault("network", st.get("network")); info["name"] = st.get("name")
                                for k in ("title", "address", "dc_plugs"):          # what name_stations.py found out about the station
                                    if st.get(k) is not None:
                                        info.setdefault(k, st.get(k))
                                break
                        except (KeyError, TypeError, ValueError):
                            continue
                if not info.get("name"):
                    info["name"] = places.name(pos)
                curve = [[p.get("soc"), p.get("kw")] for p in columns(x.get("curve")) if known(p.get("soc"), -0.5) is not None and num(p.get("kw")) is not None]
                c = {"id": d["id"], "start": t0, "end": end_of(d), "duration_s": d.get("duration_s"), "dc": num(x.get("is_dc")),
                     "soc_start": known(x.get("soc_start"), -0.5), "soc_end": known(x.get("soc_end"), -0.5),
                     "kwh_pack": num(x.get("kwh_pack")), "kwh_wall": known(x.get("kwh_wall"), -0.5), "peak_kw": num(x.get("peak_kw")),
                     "avg_kw": num(x.get("avg_kw")), "charge_s": num(x.get("charge_s")), "end_reason": d.get("end_reason"),
                     "network": info.get("network"), "name": info.get("name"), "cost": num(info.get("cost")),
                     "pos": [round(pos[0], 4), round(pos[1], 4)] if pos else None, "curve": thin(curve, 200),
                     "detail": charge_detail(d, x, info)}
                charges.append(c)
                spans.append([t0, end_of(d)])
        if not legs:
            continue
        timeline.sort(key=lambda r: r[0])
        km = sum(l["km"] for l in legs) + sum(s["km"] for s in shorts)
        drive = sum(l["drive_s"] or 0 for l in legs)
        net = sum(l["kwh_net"] for l in legs)
        dcs = [c for c in charges if c["dc"] == 1]
        out.append({
            "id": jid, "name": (ov.get("names") or {}).get(jid), "sample": bool(g[0].get("sample")), "start": g[0]["wall_start"], "end": max(end_of(d) for d in g),
            "from": legs[0]["from"], "to": legs[-1]["to"], "km": round(km, 2), "drive_s": drive, "kwh_net": round(net, 2),
            "km_legs": round(sum(l["km"] for l in legs), 2), "kwh_legs": round(net, 2),
            "fast_charges": len(dcs), "fast_s": sum(c["duration_s"] or 0 for c in dcs), "cost": round(sum(c["cost"] or 0 for c in charges), 2) if any(c["cost"] for c in charges) else None,
            "legs": legs, "charges": charges, "short_drives": len(shorts), "short_km": round(sum(s["km"] for s in shorts), 2),
            "order": [("leg" if is_trip(d) and (num((d.get("data") or {}).get("distance_km")) or 0) >= SHORT_KM else "charge" if d.get("kind") == "charge" else "short", d["id"]) for d in g],
            "timeline": thin(timeline, 1500), "charging": spans, "route": route,
        })
    out.sort(key=lambda j: j["start"], reverse=True)
    return out


def summary(j):
    """The list's view of a journey: no series."""
    return dict({k: v for k, v in j.items() if k not in ("legs", "charges", "timeline", "route", "order")}, legs_n=len(j["legs"]), charges_n=len(j["charges"]))


# ---- the sample long trip -------------------------------------------------------------------------------------------------------------------------------
# A made-up road trip (four legs, three DC fast charges, an AC charge at the destination) in the receiver's own format, to show the long-trip page before a
# real one is recorded. Its records are marked "sample": true and live in <data>/sample/, apart from the received ones, so removing it touches nothing else.
# The towns, the networks and the prices are invented; the route is a smooth line between made-up points.
SAMPLE_DIR = "sample"
SAMPLE_TOWNS = [("Oakridge", 39.10, -94.60), ("Millbrook", 38.85, -97.60), ("Prairie View", 39.40, -101.05), ("Ridgefield", 39.25, -103.70), ("Summit City", 39.74, -104.98)]
SAMPLE_LEGS_KM = [290, 310, 230, 120]
SAMPLE_DC = [("VoltStop", 85, 188, 0.48), ("ChargeLine", 80, 180, 0.42), ("PlugPoint", 70, 176, 0.45)]   # network, charged to %, peak kW, $/kWh (from where the leg left it)


def make_sample(now_s):
    """The sample long trip's records (a list of receiver documents), starting two days before now_s at 12:00 UTC."""
    import random
    rnd = random.Random(7)
    t = int(now_s // 86400) * 86400 - 2 * 86400 + 12 * 3600
    soc, tpack, out, n = 100.0, 14.0, [], 0
    usable = 131.0

    def doc(kind, idn, start, dur, reason, data):
        return {"v": 1, "id": "sample-%s" % idn, "kind": kind, "sample": True, "device": "sample", "boot_id": "sample", "units": "si",
                "wall_start": start, "wall_end": start + dur, "duration_s": dur, "wall_est": False, "truncated": False, "sign_suspect": False,
                "flags": 0, "end_reason": reason, "data": data}

    for i, km in enumerate(SAMPLE_LEGS_KM):
        a, b = SAMPLE_TOWNS[i], SAMPLE_TOWNS[i + 1]
        dur = int(km / 106.0 * 3600)
        pts, cur, used, regen, heater, climb, alt_prev = [], [], 0.0, 0.0, 0.0, 0.0, None
        soc0, tp0, text = soc, tpack, 4.0 + i * 1.5
        for s in range(10, dur + 1, 10):
            f = s / dur
            lat = a[1] + (b[1] - a[1]) * f + 0.06 * math.sin(f * 8 + i)
            lon = a[2] + (b[2] - a[2]) * f + 0.04 * math.cos(f * 6 + i)
            alt = 300 + i * 350 + 250 * f + 40 * math.sin(f * 11)
            kph = min(122, 108 + 9 * math.sin(s / 420.0) + rnd.uniform(-7, 7)) if 120 < s < dur - 120 else 45 + rnd.uniform(-5, 5)
            kw = kph * 0.30 + (alt - alt_prev) * 0.9 if alt_prev is not None else kph * 0.30
            kw += rnd.uniform(-6, 6)
            if rnd.random() < 0.06:                                   # braking and downhill stretches: regen
                kw = -rnd.uniform(20, 45)
            htr = 4.0 if (i == 0 and s < 1500) else 0.0
            heat = 1.0 if (i == 0 and s < 1500) else 0.0
            if alt_prev is not None and alt > alt_prev:
                climb += alt - alt_prev
            alt_prev = alt
            e = kw * 10 / 3600.0
            used += max(0.0, e); regen += max(0.0, -e); heater += htr * 10 / 3600.0
            soc = soc0 - (used - regen) / usable * 100
            tpack = tp0 + (22 - tp0) * (1 - math.exp(-s / 2400.0)) if i == 0 else tp0 - 0.0004 * s
            if s % 20 == 0:
                pts.append([s, round(lat, 6), round(lon, 6), round(alt, 1), round(kph, 1), 0])
            cur.append([s, round(kw, 2), round(soc, 1), round(used - regen, 3), 0, round(kph, 1), round(alt, 1), text, round(htr, 2), heat, 0.0, round(tpack, 1)])
        n += 1
        out.append(doc("trip", "t%d" % n, t, dur, "parked", {
            "distance_km": km, "kwh_out": round(used, 3), "kwh_regen": round(regen, 3), "soc_start": round(soc0, 1), "soc_end": round(soc, 1),
            "moving_s": dur - 240, "t_ext_start_c": text, "t_ext_end_c": text + 1, "t_ext_avg_c": text + 0.5, "t_pack_start_c": round(tp0, 1), "t_pack_end_c": round(tpack, 1),
            "t_pack_max_c": round(max(tp0, tpack), 1), "kwh_heater": round(heater, 3), "heat_s": 1500 if i == 0 else 0, "cool_s": 0, "precond_s": 1500 if i == 0 else 0,
            "max_kph": 122, "climb_m": round(climb), "descent_m": round(climb * 0.6), "from_name": a[0], "to_name": b[0],
            "track": {"columns": ["t_s", "lat", "lon", "alt_m", "kph", "heading"], "points": pts},
            "curve": {"columns": ["t_s", "kw", "soc", "kwh", "est", "kph", "alt_m", "t_ext_c", "heater_kw", "heat_f", "cool_f", "t_pack_c"], "points": cur}}))
        t += dur + 300
        if i < len(SAMPLE_DC):
            net, s1, peak, price = SAMPLE_DC[i]
            s0 = round(soc)
            soc, s, e, cur, tp0 = float(s0), 0, 0.0, [], tpack
            while soc < s1:
                kw = peak if soc < 50 else max(55.0, peak - (soc - 50) * 4.0)
                kw += rnd.uniform(-2, 2)
                e += kw * 30 / 3600.0; soc += kw * 30 / 3600.0 / usable * 100; s += 30
                tpack = min(38.0, tp0 + s / 110.0)
                cur.append([s, round(kw, 1), round(soc, 1), round(e, 2), 0, round(tpack, 1)])
            n += 1
            out.append(doc("charge", "c%d" % n, t, s + 60, "unplugged", {
                "is_dc": 1, "session": 0, "place": 0, "soc_start": s0, "soc_end": round(soc), "kwh_pack": round(e, 2), "kwh_by_counter": round(e * 0.98, 2),
                "peak_kw": round(max(p[1] for p in cur), 1), "avg_kw": round(e / (s / 3600.0), 1), "charge_s": s, "soc_target": 100,
                "t_pack_start_c": round(tp0, 1), "t_pack_end_c": round(tpack, 1), "t_pack_max_c": round(tpack, 1), "lat": b[1], "lon": b[2],
                "network": net, "station": b[0], "cost_usd": round(e * 1.06 * price, 2),
                "curve": {"columns": ["t_s", "kw", "soc", "kwh", "est", "t_pack_c"], "points": cur}}))
            t += s + 60 + 240
    # the destination: plugged in at a level-2 station for the evening
    t += 1500
    pts = [[k * 600, 5.6, round(soc + (60 - soc) * k / 18, 1), round(0.93 * k, 2), 0, round(tpack - 0.4 * k, 1)] for k in range(1, 19)]
    n += 1
    out.append(doc("charge", "c%d" % n, t, 18 * 600 + 120, "unplugged", {
        "is_dc": 0, "session": 0, "place": 0, "soc_start": round(soc), "soc_end": 60, "kwh_pack": 16.7, "kwh_wall": 18.5, "peak_kw": 6.4, "avg_kw": 5.6,
        "charge_s": 18 * 600, "evse_v_avg": 240, "evse_a_max": 32, "chargers": 1, "soc_target": 80, "lat": SAMPLE_TOWNS[-1][1], "lon": SAMPLE_TOWNS[-1][2],
        "t_pack_start_c": round(tpack, 1), "t_pack_end_c": round(tpack - 7, 1), "network": "Hotel", "station": SAMPLE_TOWNS[-1][0], "cost_usd": 0.0,
        "curve": {"columns": ["t_s", "kw", "soc", "kwh", "est", "t_pack_c"], "points": pts}}))
    return out


def sample_path(data_dir):
    return os.path.join(data_dir, SAMPLE_DIR)


def add_sample(data_dir, now_s):
    d = sample_path(data_dir)
    os.makedirs(d, exist_ok=True)
    for r in make_sample(now_s):
        with open(os.path.join(d, r["id"] + ".json"), "w", encoding="utf-8") as f:
            json.dump(r, f)


def remove_sample(data_dir):
    """Deletes the sample's files (sample-*.json in <data>/sample/, nothing else) and the folder when it is then empty. Returns how many went."""
    d, n = sample_path(data_dir), 0
    if not os.path.isdir(d):
        return 0
    for name in os.listdir(d):
        if name.startswith("sample-") and name.endswith(".json"):
            os.remove(os.path.join(d, name)); n += 1
    try:
        os.rmdir(d)
    except OSError:
        pass
    return n
