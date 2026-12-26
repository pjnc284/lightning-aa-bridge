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
    """Nearest town from a GeoNames cities file (tab separated: name in column 1, lat 4, lon 5, country 8, admin1 10). Empty when there is no file."""
    def __init__(self, path=None, max_km=40.0):
        self.cells, self.max_km = {}, max_km
        if not path:
            return
        with open(path, encoding="utf-8") as f:
            for line in f:
                c = line.rstrip("\n").split("\t")
                if len(c) < 11:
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


def build(records, ov, places):
    trips_by_id = {}
    out = []
    for g in group(records, ov):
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
                       "from": places.name(start), "to": places.name(end), "eff": thin(efficiency_series(d), 240)}
                legs.append(leg)
                if tr:
                    route.append({"leg": len(legs) - 1, "pts": [[round(a, 5), round(b, 5)] for _, a, b in thin(tr, 400)]})
            else:
                pos = (x["lat"], x["lon"]) if num(x.get("lat")) is not None and num(x.get("lon")) is not None else last_pos
                info = dict((ov.get("charges") or {}).get(d["id"]) or {})
                if pos and not info.get("name"):
                    for st in ov.get("stations") or []:
                        try:
                            if haversine_km(pos, (float(st["lat"]), float(st["lon"]))) * 1000 <= float(st.get("radius_m", 400)):
                                info.setdefault("network", st.get("network")); info["name"] = st.get("name"); break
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
                     "pos": [round(pos[0], 4), round(pos[1], 4)] if pos else None, "curve": thin(curve, 200)}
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
            "id": jid, "name": (ov.get("names") or {}).get(jid), "start": g[0]["wall_start"], "end": max(end_of(d) for d in g),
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
