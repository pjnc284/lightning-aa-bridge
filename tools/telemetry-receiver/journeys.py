#!/usr/bin/env python3
"""Trips: the receiver's trips and charges grouped into trips from home and back (drive, charge, drive ... home). Standard library only.

Nothing here changes the stored records: a trip is worked out from them each time, so a better rule, or a correction in the overrides file, applies to
every trip at once. (The receiver calls each drive a "trip"; here a drive is a leg, and a trip is the legs from leaving home to getting back.)

Grouping. A trip leaves home and comes back: one or more legs, and any charges on the way (AC or DC). Home is the base home: home 1 (the first home= in
the Pi's config), or "base_home" in the overrides. A charge at another home (Home 2) is part of the trip, and the truck counts as away until it is back
home, so a weekend there with its drives and charges is one trip. It ends
  - at a charge at home; that charge is listed on its own, not as part of the trip,
  - at a drive whose GPS track ends at home: within HOME_M of where the truck charged at home (or where the drive before such a charge ended),
  - or, where it is not known where the truck stopped, at a stop of more than MAX_GAP_S. A stop known to be away from home (a charge away, a track that
    ended away) does not end it, and neither does the stop after a move of under MOVE_KM from such a stop (charging at work, then parking elsewhere in the lot).
Charges not on a trip (at home, plugged-in conditioning (session 1), the charge log's sessions) are single charges. A trip is also a "long trip" when its
legs add up to at least MIN_KM, or to MIN_KM_DC with a DC fast charge in it.

Overrides: <data>/journeys.json, all optional, keys are record ids:
  {"names":   {"<first record id of the trip>": "Holiday at the beach"},
   "split_before": ["<id>"],          a trip starts at this record
   "join_before":  ["<id>"],          this record continues the trip before it, whatever the gap or the place
   "exclude":      ["<id>"],          left out
   "base_home":    1,                 which home trips start from and end at (1: the first home= in the Pi's config)
   "charges":  {"<charge id>": {"network": "IONNA", "name": "South Hill, VA", "cost": 30.65}, "<charge id>": {"price_kwh": 0.48, "kwh_billed": 61.2}},
                                      cost / price_kwh can be set from the dashboard (Set price on a charge), and base_home (Trips from)
   "stations": [{"network": "EVgo", "name": "Graham, NC", "lat": 36.07, "lon": -79.4, "radius_m": 400}]}
A station matches a charge within its radius (the charge's own position, or else where the drive before it ended), so a station named once names every
later visit.

Place names: with a GeoNames city list (cities15000.txt or cities5000.txt from https://download.geonames.org/export/dump/, unzipped) the start, the end and
the legs are named after the nearest town, looked up here: no position is sent anywhere.
"""
import json, math, os

MAX_GAP_S = 2 * 3600          # where the truck stopped is not known: a longer stop ends the trip
MIN_KM = 240.0                # about 150 mi of driving: a long trip
MIN_KM_DC = 80.0              # ... or 50 mi with a DC fast charge on the way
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


def edit_overrides(data_dir, change):
    """Reads journeys.json, applies change(ov) and writes it whole (the old file kept as journeys.json.bak, written through a .tmp so a crash leaves
    the old one). A file that does not parse is left alone (ValueError): it is yours, and the dashboard will not replace what it cannot read."""
    p = os.path.join(data_dir, "journeys.json")
    ov = {}
    if os.path.exists(p):
        with open(p, encoding="utf-8") as f:
            text = f.read()
        ov = json.loads(text) if text.strip() else {}
        if not isinstance(ov, dict):
            raise ValueError("journeys.json is not an object")
        with open(p + ".bak", "w", encoding="utf-8") as b:
            b.write(text)
    change(ov)
    with open(p + ".tmp", "w", encoding="utf-8") as f:
        json.dump(ov, f, indent=1)
    os.replace(p + ".tmp", p)
    return ov


def set_charge_price(data_dir, cid, cost=None, price_kwh=None, kwh_billed=None):
    """A charge's cost (dollars), or its price ($/kWh), and the kWh the station billed, in journeys.json under charges; all None clears them (the rate
    boxes price it again). The kWh billed is the station's meter: on DC more than went into the pack (charging losses, and what heating or cooling the
    battery drew), and the truck cannot measure it."""
    def change(ov):
        ch = ov.setdefault("charges", {})
        e = dict(ch.get(cid) or {})
        for k in ("cost", "price_kwh", "kwh_billed"):
            e.pop(k, None)
        if cost is not None:
            e["cost"] = round(cost, 2)
        elif price_kwh is not None:
            e["price_kwh"] = round(price_kwh, 4)
        if kwh_billed is not None:
            e["kwh_billed"] = round(kwh_billed, 3)
        if e:
            ch[cid] = e
        else:
            ch.pop(cid, None)
        if not ch:
            ov.pop("charges")
    return edit_overrides(data_dir, change)


def set_base_home(data_dir, n):
    def change(ov):
        if n == 1:
            ov.pop("base_home", None)
        else:
            ov["base_home"] = n
    return edit_overrides(data_dir, change)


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
    """A drive (a trip record that is not parked-with-the-truck-on)."""
    return d.get("kind") == "trip" and num((d.get("data") or {}).get("session")) != 1


def is_idle(d):
    """Parked with the truck on and never driven (a trip record with session 1): a warm-up, pre-cooling or remote start on its own."""
    return d.get("kind") == "trip" and num((d.get("data") or {}).get("session")) == 1


def is_cond(d):
    return d.get("kind") == "charge" and num((d.get("data") or {}).get("session")) == 1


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
    the step the battery's mode was HEAT / cooling, battery %, pack C, estimated, kWh used so far, A/C compressor kW, the 12 V battery V) and its other readings; unknown values
    are None."""
    pts = []
    for p in columns(x.get("curve")):
        t, kw = num(p.get("t_s")), num(p.get("kw"))
        if t is None or kw is None:
            continue
        pts.append([t, round(kw, 2), known(p.get("kph"), -0.5), known(p.get("alt_m"), -900), known(p.get("t_ext_c"), -900), known(p.get("heater_kw"), -0.5),
                    known(p.get("heat_f"), -0.5), known(p.get("cool_f"), -0.5), known(p.get("soc"), -0.5), known(p.get("t_pack_c"), -900), 1 if p.get("est") else 0,
                    num(p.get("kwh")), known(p.get("ac_kw"), -0.5), known(p.get("lv_v"), 5)])
    out = {"series": thin(pts, 500), "wall_est": bool(d.get("wall_est")), "end_reason": d.get("end_reason")}
    for k, none in (("moving_s", -0.5), ("fast_s", -0.5), ("kwh_out", -0.5), ("kwh_stopped", -0.5), ("peak_kw", -1e9), ("peak_regen_kw", -1e9),
                    ("descent_m", -0.5), ("t_pack_start_c", -900), ("t_pack_end_c", -900), ("t_pack_max_c", -900), ("t_ext_end_c", -900),
                    ("kwh_remaining_start", -0.5), ("kwh_remaining_end", -0.5), ("odo_start_km", -0.5), ("odo_end_km", -0.5),
                    ("range_start_km", -0.5), ("range_end_km", -0.5), ("heat_s", -0.5), ("cool_s", -0.5), ("precond_s", -0.5),
                    ("t_pack_min_c", -900), ("cell_v_min", 0), ("cell_delta_max_mv", -0.5), ("soc_spread_end", -0.5), ("lv_v_min", 0), ("coverage", -0.5),
                    ("cap_ah", -0.5), ("cap_spread_ah", -0.5), ("throughput_ah", -0.5), ("bal_s", -0.5)):
        out[k] = known(x.get(k), none)
    return out


def charge_detail(d, x, info):
    """What a charge's panel shows beyond its line: the session over time (seconds in, kW into the pack, battery %, pack temperature, estimated, kWh into
    the pack so far, heater kW, the inlet's pin temperature, the kW the pack allowed, the A/C compressor's kW, the 12 V battery's volts) and its other
    readings; unknown values are None."""
    pts = []
    for p in columns(x.get("curve")):
        t, kw = num(p.get("t_s")), num(p.get("kw"))
        if t is None or kw is None:
            continue
        pts.append([t, round(kw, 2), known(p.get("soc"), -0.5), known(p.get("t_pack_c"), -900), 1 if p.get("est") else 0, num(p.get("kwh")),
                    known(p.get("heater_kw"), -0.5), known(p.get("pin_c"), -900), known(p.get("lim_kw"), -0.5),
                    known(p.get("ac_kw"), -0.5), known(p.get("lv_v"), 5)])
    out = {"series": thin(pts, 400), "wall_est": bool(d.get("wall_est"))}
    for k, none in (("taper_soc", -0.5), ("t_pack_start_c", -900), ("t_pack_end_c", -900), ("t_pack_max_c", -900), ("t_ext_start_c", -900),
                    ("t_ext_end_c", -900), ("chargers", -0.5), ("evse_v_avg", 0), ("evse_a_avg", 0), ("evse_a_max", 0), ("kwh_heater", -0.5), ("kwh_cool", -0.5), ("pin_max_c", -900),
                    ("heat_s", -0.5), ("cool_s", -0.5), ("place", -0.5), ("place_n", -0.5), ("kwh_remaining_start", -0.5), ("kwh_remaining_end", -0.5),
                    ("soc_target", 0), ("target_reached_s", -0.5), ("precond_s", -0.5), ("evse_offer_a", 0), ("kwh_by_counter", -1e9),
                    ("cell_v_min", 0), ("soc_spread_end", -0.5), ("lv_v_min", 0), ("coverage", -0.5), ("kwh_billed", -0.5), ("price_kwh", -0.5),
                    ("odo_start_km", 0), ("session", -0.5), ("cap_ah", -0.5), ("cap_spread_ah", -0.5), ("throughput_ah", -0.5), ("bal_s", -0.5)):
        out[k] = known(x.get(k), none)
    for k in ("title", "address", "dc_plugs"):
        out[k] = info.get(k)
    out["pred"] = dc_prediction(x, pts, info)
    return out


_DC = None


def dc_model():
    """lightning_dc.py beside this file (the DC fast-charge model), loaded once."""
    global _DC
    if _DC is None:
        import importlib.util
        spec = importlib.util.spec_from_file_location("lightning_dc", os.path.join(os.path.dirname(os.path.abspath(__file__)), "lightning_dc.py"))
        _DC = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(_DC)
    return _DC


def dc_prediction(x, pts, info):
    """A DC charge: what the fast-charge model predicted at plug-in, from the battery % it started and ended at, the warmest module (else the pack) and the
    outside temperature at the start, and the cable (a Tesla station: the cooled cable with the NACS adapter). Its time axis starts where the charge began
    to draw power (the first curve point above 1 kW, from the point before it). None when not a DC charge or a reading it needs is missing.
    Returns minutes (predicted), took (minutes, the charge's own, from that start to the last point that drew power), and the predicted curve
    [[seconds since the record began, kW, battery %], ...]."""
    if num(x.get("is_dc")) != 1 or num(x.get("session")) == 1 or len(pts) < 3:
        return None
    s0, s1 = known(x.get("soc_start"), -0.5), known(x.get("soc_end"), -0.5)
    pack = known(x.get("t_max_start_c"), -900)
    if pack is None:
        pack = known(x.get("t_pack_start_c"), -900)
    if s0 is None or s1 is None or pack is None or s1 < s0 + 2:
        return None
    out_c = known(x.get("t_ext_start_c"), -900)
    out_c = 15.0 if out_c is None else out_c
    tesla = "tesla" in str(info.get("network") or x.get("network") or "").lower()
    cable = "cooled+adapter" if tesla else "cooled"
    on = next((i for i, p in enumerate(pts) if p[1] > 1), None)
    if on is None:
        return None
    t_on = pts[on - 1][0] if on > 0 else pts[on][0]
    last = max(p[0] for p in pts if p[1] > 1)
    try:
        R = dc_model().run(s0, s1, pack, out_c, cable)
    except Exception:
        return None
    if not R:
        return None
    curve = [[round(t_on + q["t"] * 60), round(q["kw"], 1), round(q["s"], 1)] for j, q in enumerate(R) if j % 3 == 0 or j == len(R) - 1]
    return {"minutes": round(R[-1]["t"] + 1 / 6.0, 1), "took": round((last - t_on) / 60.0, 1), "pack_c": pack, "out_c": out_c, "cable": cable,
            "start": s0, "end": s1, "series": curve}


def leg_of(d, x, places, tr):
    start = (tr[0][1], tr[0][2]) if tr else None
    end = (tr[-1][1], tr[-1][2]) if tr else None
    km = num(x.get("distance_km")) or 0
    net = (num(x.get("kwh_out")) or 0) - (num(x.get("kwh_regen")) or 0)
    return {"id": d["id"], "start": d["wall_start"], "end": end_of(d), "km": km, "drive_s": num(x.get("moving_s")) or d.get("duration_s") or 0,
            "duration_s": d.get("duration_s"), "kwh_net": round(net, 3), "kwh_out": num(x.get("kwh_out")), "kwh_regen": num(x.get("kwh_regen")),
            "kwh_heater": known(x.get("kwh_heater"), -0.5), "kwh_cool": known(x.get("kwh_cool"), -0.5), "soc_start": known(x.get("soc_start"), -0.5), "soc_end": known(x.get("soc_end"), -0.5),
            "t_ext_avg_c": known(x.get("t_ext_avg_c"), -900), "t_ext_start_c": known(x.get("t_ext_start_c"), -900),
            "climb_m": known(x.get("climb_m"), -0.5), "max_kph": num(x.get("max_kph")),
            "from": places.name(start) or (x.get("from_name") if d.get("sample") else None),
            "to": places.name(end) or (x.get("to_name") if d.get("sample") else None), "eff": thin(efficiency_series(d), 240),
            "flags": d.get("flags") or 0, "truncated": bool(d.get("truncated")), "warmup": warmup_of(x), "detail": leg_detail(d, x)}


def warmup_of(x):
    """A drive's warm-up (the truck on and parked just before it moved): seconds, net kWh, heater and A/C kWh; None when there was none."""
    kwh = known(x.get("kwh_warmup"), -0.5)
    if kwh is None:
        return None
    return {"s": known(x.get("warmup_s"), -0.5) or 0, "kwh": round(kwh, 3), "heater": known(x.get("warmup_heater_kwh"), -0.5), "ac": known(x.get("warmup_cool_kwh"), -0.5)}


def idle_of(d, x):
    """Parked with the truck on, never driven: its energy (net kWh drawn, the heater's and the A/C's) and the readings over time (leg_detail's series)."""
    net = (num(x.get("kwh_out")) or 0) - (num(x.get("kwh_regen")) or 0)
    return {"id": d["id"], "start": d["wall_start"], "end": end_of(d), "duration_s": d.get("duration_s"), "kwh_net": round(net, 3),
            "kwh_heater": known(x.get("kwh_heater"), -0.5), "kwh_cool": known(x.get("kwh_cool"), -0.5), "soc_start": known(x.get("soc_start"), -0.5),
            "soc_end": known(x.get("soc_end"), -0.5), "t_ext_start_c": known(x.get("t_ext_start_c"), -900), "end_reason": d.get("end_reason"),
            "flags": d.get("flags") or 0, "truncated": bool(d.get("truncated")), "sample": bool(d.get("sample")), "detail": leg_detail(d, x)}


DCDC_EFF = 0.92               # the DC/DC converter: its 12 V output over what it draws from the HV bus (a typical figure, not measured)


def station_estimate(x):
    """DC: what the station must have sent, from the truck's own readings: into the pack, plus the coolant heater, the A/C compressor (itself an
    estimate, from 99AB) and the DC/DC (all on the HV bus the station feeds). Only for records that read the DC/DC (newer bridges); records from
    before the compressor was read (no kwh_cool) are low when the battery was chilled. req: the pack voltage times the amps the pack asked for, a ceiling (a station gives that or less). None when not DC or not known."""
    if num(x.get("is_dc")) != 1 or num(x.get("session")) == 1:
        return None
    pack, dcdc = known(x.get("kwh_pack"), 0), known(x.get("kwh_dcdc"), -0.5)
    if pack is None or dcdc is None:
        return None
    heater = known(x.get("kwh_heater"), -0.5) or 0.0
    ac = known(x.get("kwh_cool"), -0.5)
    dcdc_in = dcdc / DCDC_EFF
    return {"kwh": round(pack + heater + (ac or 0.0) + dcdc_in, 2), "pack": round(pack, 2), "heater": round(heater, 2), "ac": None if ac is None else round(ac, 2),
            "dcdc": round(dcdc_in, 2), "req": known(x.get("kwh_req"), 0.05), "cool": ac is None and (known(x.get("cool_s"), 0) or 0) > 60}


def charge_of(d, x, ov, places, last_pos):
    pos = (x["lat"], x["lon"]) if known(x.get("lat"), -900) is not None and num(x.get("lon")) is not None else last_pos
    info = dict((ov.get("charges") or {}).get(d["id"]) or {})
    if d.get("sample"):                                 # the sample names its own stations and prices
        priced = ((ov.get("charges") or {}).get(d["id"]) or {}).get("price_kwh") is not None
        for k, v in (("network", x.get("network")), ("name", x.get("station")), ("cost", None if priced else x.get("cost_usd")),
                     ("title", x.get("title")), ("address", x.get("address")), ("dc_plugs", x.get("dc_plugs"))):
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
    log = d.get("source") == "log"
    if log and x.get("station"):
        info.setdefault("name", x.get("station"))
    if not info.get("name") and num(x.get("place")) != 1:   # at home: named Home (Home 2 ...) on the page, not after the town
        info["name"] = places.name(pos)
    set_ = (ov.get("charges") or {}).get(d["id"]) or {}
    src = "set" if num(set_.get("cost")) is not None else None
    # the kWh the station billed: set here (its receipt or app), the charge log's, or on AC what the truck measured at the charger's input. On DC the truck
    # only knows what went into the pack, less than the station delivered (losses, heating or cooling the battery): no billed kWh then.
    billed = known(set_.get("kwh_billed"), 0) or known(x.get("kwh_billed"), 0) or (known(x.get("kwh_wall"), 0.05) if num(x.get("is_dc")) != 1 else None)
    est = station_estimate(x)
    if info.get("cost") is None and num(set_.get("price_kwh")) is not None:   # a price per kWh set for this charge
        kwh = billed or (est or {}).get("kwh") or num(x.get("kwh_pack")) or 0
        info["cost"], src = round(set_["price_kwh"] * kwh, 2), "price"
    if info.get("cost") is None and num(x.get("cost_usd")) is not None:   # what the charge log says it cost
        info["cost"], src = x.get("cost_usd"), "log"
    if info.get("cost") is not None and src is None:
        src = "sample" if d.get("sample") else "set"
    curve = [[p.get("soc"), p.get("kw")] for p in columns(x.get("curve")) if known(p.get("soc"), -0.5) is not None and num(p.get("kw")) is not None]
    place = num(x.get("place")) if num(x.get("place")) is not None else num(x.get("at_home"))
    return {"id": d["id"], "start": d["wall_start"], "end": end_of(d), "duration_s": d.get("duration_s"), "dc": num(x.get("is_dc")),
            "soc_start": known(x.get("soc_start"), -0.5), "soc_end": known(x.get("soc_end"), -0.5),
            "kwh_pack": num(x.get("kwh_pack")), "kwh_wall": known(x.get("kwh_wall"), -0.5), "peak_kw": num(x.get("peak_kw")),
            "avg_kw": num(x.get("avg_kw")), "charge_s": num(x.get("charge_s")), "end_reason": d.get("end_reason"),
            "place": place, "place_n": known(x.get("place_n"), -0.5), "cond": num(x.get("session")) == 1, "log": log, "sample": bool(d.get("sample")),
            "network": info.get("network"), "name": info.get("name"), "cost": num(info.get("cost")), "cost_src": src, "price_kwh": num(set_.get("price_kwh")), "kwh_billed": billed,
            "billed_set": known(set_.get("kwh_billed"), 0) is not None,
            "kwh_est": est["kwh"] if est else None, "est": est,
            "flags": d.get("flags") or 0, "truncated": bool(d.get("truncated")),
            "pos": [round(pos[0], 4), round(pos[1], 4)] if pos else None, "curve": thin(curve, 200),
            "detail": charge_detail(d, x, info)}


HOME_M = 300.0                 # a drive that ends this close to where the truck charged at home ended at home
MAX_AWAY_S = 14 * 86400        # a trip kept open by "still away" ends after this long all the same
MOVE_KM = 1.6                  # a drive shorter than this (1 mi) moves the truck within a place: if the stop before it was away, so is the one after


def is_base(x, base):
    """A charge at the base home: place 1 (a home) and that home's number (a record without place_n: home 1)."""
    return num(x.get("place")) == 1 and (known(x.get("place_n"), 0) or 1) == base


def home_spots(recs, base=1):
    """Where the truck is at the base home: the positions of charges there, and where the drive just before such a charge ended. Only used here, never sent."""
    spots, last = [], None
    for d in recs:
        x = d.get("data") or {}
        if is_trip(d):
            tr = track_of(d)
            last = (d, (tr[-1][1], tr[-1][2]) if tr else None)
        elif is_base(x, base):
            if known(x.get("lat"), -900) is not None and num(x.get("lon")) is not None:
                spots.append((x["lat"], x["lon"]))
            elif last and last[1] and d["wall_start"] - end_of(last[0]) <= 1800:
                spots.append(last[1])
    return spots


def at_home(pos, spots):
    """True / False when the position and the home spots are known, else None."""
    if not pos or not spots:
        return None
    return any(haversine_km(pos, s) * 1000 <= HOME_M for s in spots)


def group(records, ov):
    """Records -> (trips, singles). A trip leaves home (the base home: home 1, or "base_home" in the overrides) and comes back: its drives (the legs) and the
    charges on the way. It ends at a charge at home, at a drive whose GPS track ends at home, or (when where the truck stopped is not known) at a stop of
    more than MAX_GAP_S without charging away from home. A charge at another home (Home 2) is part of the trip, and from then on the truck is away until
    it is back home: a weekend there, with its drives and charges, is one trip.
    singles: the charges that are not part of a trip (at home, plugged-in conditioning, the charge log's sessions), and the times parked with the truck on that
    are not part of one (a warm-up never driven at home). Parked with the truck on while a trip is open (away) is part of that trip."""
    excl, split, join = set(ov.get("exclude") or []), set(ov.get("split_before") or []), set(ov.get("join_before") or [])
    recs = sorted([d for d in records if d.get("wall_start") and d.get("id") not in excl], key=lambda d: d["wall_start"])
    singles = [d for d in recs if d.get("kind") == "charge" and (is_cond(d) or d.get("source") == "log")]
    recs = [d for d in recs if d.get("kind") in ("trip", "charge") and not (is_cond(d) or d.get("source") == "log")]   # (parked with the truck on stays: see below)
    base = num(ov.get("base_home")) or 1
    spots = home_spots(recs, base)
    trips, cur, cur_end, away, ended_home = [], None, 0, False, False   # away: this stop is known to be away from home (a charge away during it, or the drive before ended away)
    other_home = False                                   # charged at another home: away until back home, through any drive and stop

    def close():
        nonlocal cur, away, other_home
        if cur and any(is_trip(d) for d in cur):
            trips.append(cur)
        elif cur:
            singles.extend(cur)
        cur, away, other_home = None, False, False

    for d in recs:
        x = d.get("data") or {}
        gap = d["wall_start"] - cur_end
        if d["id"] in split or (ended_home and d["id"] not in join):
            close()
        ended_home = False
        if is_idle(d):                                   # parked with the truck on: part of the open trip (away), else on its own; it never opens or ends a trip
            if cur is not None and any(is_trip(e) for e in cur):
                cur.append(d)
                cur_end = max(cur_end, end_of(d))
            else:
                singles.append(d)
            continue
        if is_trip(d):
            tr = track_of(d)
            starts_home = at_home((tr[0][1], tr[0][2]) if tr else None, spots)
            if cur is not None and d["id"] not in join and (starts_home or gap > (MAX_AWAY_S if away or other_home else MAX_GAP_S)):
                close()
            if cur is None:
                cur = []
            cur.append(d)
            cur_end = end_of(d)
            home = at_home((tr[-1][1], tr[-1][2]) if tr else None, spots)
            if home is not None:
                away = not home                          # the stop after this drive: away if its track ended away (or a charge away during it, below)
            elif (num(x.get("distance_km")) or 0) >= MOVE_KM:
                away = False
            # else a move within the same place (another spot in the lot after charging at work): the stop keeps what was known of it
            ended_home = bool(home)                      # closed at the next record, unless that one is joined on
        else:
            place = num(x.get("place"))
            if is_base(x, base) and d["id"] not in join:    # charging at home: the trip (if any) is over, and this charge is not part of it
                close()
                singles.append(d)
                cur_end = end_of(d)
                continue
            if place == 1 and cur is None:                 # at another home with no trip open (the records start there): it opens one
                cur = []
            if cur is not None and (d["id"] in join or away or other_home or place == 1 or gap <= MAX_GAP_S):
                cur.append(d)
                cur_end = max(cur_end, end_of(d))
                if place is not None:
                    away = True
                    other_home = other_home or place == 1
            else:
                close()
                singles.append(d)
                cur_end = end_of(d)
    if cur and any(is_trip(d) for d in cur) and (away or other_home):
        cur[0] = dict(cur[0], _open=True)               # the records end with the truck away: not back home yet
    close()
    return trips, singles


def is_long(g):
    km = sum(num((d.get("data") or {}).get("distance_km")) or 0 for d in g if is_trip(d))
    dc = any(num((d.get("data") or {}).get("is_dc")) == 1 for d in g if d.get("kind") == "charge")
    return km >= MIN_KM or (dc and km >= MIN_KM_DC)


def trip_of(g, ov, places):
    legs, charges, timeline, spans, route, idles = [], [], [], [], [], []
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
        if is_idle(d):
            idles.append(idle_of(d, x))
        elif is_trip(d):
            tr = track_of(d)
            if tr:
                last_pos = (tr[-1][1], tr[-1][2])
            legs.append(leg_of(d, x, places, tr))
            if tr:
                route.append({"leg": len(legs) - 1, "pts": [[round(a, 5), round(b, 5)] for _, a, b in thin(tr, 400)]})
        else:
            charges.append(charge_of(d, x, ov, places, last_pos))
            spans.append([t0, end_of(d)])
    timeline.sort(key=lambda r: r[0])
    jid = g[0]["id"]
    km = sum(l["km"] for l in legs)
    net = sum(l["kwh_net"] for l in legs)
    dcs = [c for c in charges if c["dc"] == 1]
    tw = [(l["km"], l["t_ext_avg_c"] if l["t_ext_avg_c"] is not None else l["t_ext_start_c"]) for l in legs]
    tw = [(k, t) for k, t in tw if t is not None and k > 0]
    parked = sum((l["warmup"] or {}).get("kwh") or 0 for l in legs) + sum(p["kwh_net"] for p in idles)   # the truck on and parked: the legs' warm-ups and the times never driven
    return {
        "kind": "trip", "id": jid, "open": bool(g[0].get("_open")), "name": (ov.get("names") or {}).get(jid) or ((g[0].get("data") or {}).get("trip_name") if g[0].get("sample") else None), "sample": bool(g[0].get("sample")), "start": g[0]["wall_start"],
        "end": max(end_of(d) for d in g), "from": legs[0]["from"], "to": legs[-1]["to"],
        "towns": [l["to"] for l in legs[:-1] if l["to"]] or ([legs[0]["to"]] if legs[0]["to"] and len(legs) == 1 else []),
        "km": round(km, 2), "drive_s": sum(l["drive_s"] or 0 for l in legs), "duration_s": sum(l["duration_s"] or 0 for l in legs), "kwh_net": round(net, 2),
        "km_legs": round(km, 2), "kwh_legs": round(net, 2),
        "kwh_out": round(sum(l["kwh_out"] or 0 for l in legs), 3), "kwh_regen": round(sum(l["kwh_regen"] or 0 for l in legs), 3),
        "t_ext_c": round(sum(k * t for k, t in tw) / sum(k for k, _ in tw), 1) if tw else None,
        "soc_start": legs[0]["soc_start"], "soc_end": legs[-1]["soc_end"], "climb_m": sum(l["climb_m"] or 0 for l in legs) if any(l["climb_m"] is not None for l in legs) else None,
        "long": is_long(g), "fast_charges": len(dcs), "fast_s": sum(c["duration_s"] or 0 for c in dcs),
        "cost": round(sum(c["cost"] or 0 for c in charges), 2) if any(c["cost"] for c in charges) else None,
        "legs": legs, "charges": charges, "idles": idles, "flags": [l["flags"] for l in legs], "truncated": any(l["truncated"] for l in legs),
        "kwh_parked": round(parked, 3), "parked_n": sum(1 for l in legs if l["warmup"]) + len(idles),
        "order": [("idle" if is_idle(d) else "leg" if is_trip(d) else "charge", d["id"]) for d in g],
        "timeline": thin(timeline, 1500), "charging": spans, "route": route,
    }


def build(records, ov, places):
    """Every record, worked into trips (home to home: legs and the charges on the way) and single charges (not on a trip), newest first.
    A trip: {"kind": "trip", legs, charges, ...}; a single charge: {"kind": "charge", "charge": {...}, start, end, id}."""
    out = []
    real, sample = [r for r in records if not r.get("sample")], [r for r in records if r.get("sample")]
    for part in (real, sample):                      # the sample never joins a real trip
        trips, singles = group(part, ov)
        out += [trip_of(g, ov, places) for g in trips]
        for d in singles:
            if is_idle(d):
                p = idle_of(d, d.get("data") or {})
                out.append({"kind": "idle", "id": d["id"], "start": p["start"], "end": p["end"], "sample": p["sample"], "idle": p})
                continue
            c = charge_of(d, d.get("data") or {}, ov, places, None)
            out.append({"kind": "charge", "id": d["id"], "start": c["start"], "end": c["end"], "sample": c["sample"], "charge": c})
    out.sort(key=lambda j: j["start"], reverse=True)
    return out


def lite(c):
    """A charge without its curves: what the list's totals and costs need."""
    return {k: c.get(k) for k in ("id", "start", "dc", "kwh_pack", "kwh_wall", "kwh_billed", "kwh_est", "place", "place_n", "cost", "cost_src", "cond", "log", "network", "name", "soc_start",
                                  "soc_end", "duration_s")}


def summary(j):
    """The list's view of a trip: no series; a single charge whole (its panel opens in the list)."""
    if j["kind"] != "trip":
        return j
    return dict({k: v for k, v in j.items() if k not in ("legs", "charges", "idles", "timeline", "route", "order")}, legs_n=len(j["legs"]),
                charges_n=len(j["charges"]), stops=[lite(c) for c in j["charges"]])


# ---- the sample long trip -------------------------------------------------------------------------------------------------------------------------------
# A road trip in the receiver's own format, to show the trip page before a real one is recorded: Wilmington, NC to Key West and back, a night at a hotel in
# Jacksonville each way (10 kW overnight), five days in Key West on a 48 A level-2 station with a short drive each day. Its records are marked
# "sample": true and live in <data>/sample/, apart from the received ones, so removing it touches nothing else.
# Real: the roads (OpenStreetMap, routed by OSRM) and the Tesla Superchargers on the way that take other makes (sample_trip.json says where they came from).
# Simulated: the speeds (from the roads' own), the energy (a 2022 Lightning ER's road load, heating, A/C, climbs, regen), the DC charge curves (lightning_dc,
# a port of the "Lightning fast charge simulator"), the weather (a December day by latitude and hour) and the prices (typical, not the stations' own).
SAMPLE_DIR = "sample"
SAMPLE_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "sample_trip.json")
SAMPLE_USABLE = 131.0            # kWh, the extended range pack
SAMPLE_TZ_S = 5 * 3600           # the trip's clock: Eastern time (UTC-5)
SAMPLE_PRICE = {"manning": 0.52, "richmond": 0.56, "melbourne": 0.50, "hollywood": 0.58, "marathon": 0.59}   # $/kWh
SAMPLE_LOOPS = {"kw_loop": "Stock Island", "kw_old": "Old Town", "kw_bahia": "Bahia Honda Key", "kw_sugar": "Sugarloaf Key", "kw_bigpine": "Big Pine Key"}
# day, hour (local) of each departure; ("dc", station): charged to what the next leg needs plus a margin; ("ac", place, target %, hour plugged in or None)
SAMPLE_PLAN = [
    ("ac", "home", 100, 0, 20.5),
    ("go", 1, 8.0), ("drive", "wil_jax", "start", "manning"), ("dc", "manning"), ("drive", "wil_jax", "manning", "richmond"), ("dc", "richmond"),
    ("drive", "wil_jax", "richmond", "end"), ("ac", "hotel", 100, None, None),
    ("go", 2, 7.5), ("drive", "jax_kw", "start", "melbourne"), ("dc", "melbourne"), ("drive", "jax_kw", "melbourne", "hollywood"), ("dc", "hollywood"),
    ("drive", "jax_kw", "hollywood", "marathon"), ("dc", "marathon"), ("drive", "jax_kw", "marathon", "end"), ("ac", "rental", 80, None, None),
    ("go", 3, 10.0), ("drive", "kw_loop", "start", "end"),
    ("go", 4, 9.5), ("drive", "kw_bahia", "start", "end"), ("go", 4, 15.5), ("drive", "-kw_bahia", "start", "end"), ("ac", "rental", 80, None, None),
    ("go", 5, 11.0), ("drive", "kw_sugar", "start", "end"), ("go", 5, 14.0), ("drive", "-kw_sugar", "start", "end"),
    ("go", 6, 9.0), ("drive", "kw_bigpine", "start", "end"), ("idle", 6, 12.75, 26), ("go", 6, 13.5), ("drive", "-kw_bigpine", "start", "end"), ("ac", "rental", 80, None, None),
    ("go", 7, 10.5), ("drive", "kw_old", "start", "end"), ("ac", "rental", 100, 7, 18.5),
    ("go", 8, 7.0), ("drive", "-jax_kw", "start", "hollywood"), ("dc", "hollywood"), ("drive", "-jax_kw", "hollywood", "melbourne"), ("dc", "melbourne"),
    ("drive", "-jax_kw", "melbourne", "end"), ("ac", "hotel", 100, None, None),
    ("go", 9, 7.5), ("drive", "-wil_jax", "start", "richmond"), ("dc", "richmond"), ("drive", "-wil_jax", "richmond", "manning"), ("dc", "manning"),
    ("drive", "-wil_jax", "manning", "end"), ("ac", "home", 80, 9, 19.0),
]


def sample_weather(lat, t_s):
    """Outside C on a December day: warmer to the south, coolest at dawn, warmest mid-afternoon (local time)."""
    hour = ((t_s - SAMPLE_TZ_S) % 86400) / 3600.0
    return 21.0 - (lat - 24.5) * 1.3 + 5.0 * math.cos(2 * math.pi * (hour - 15) / 24)


def sample_road_kw(mph, wind):
    """Battery kW at a steady speed on the flat with no heating or A/C: fitted to a Lightning ER's usual 3.1 mi/kWh at 25 mph, 2.6 at 45, 2.15 at 60,
    1.9 at 70 and 1.75 at 75."""
    return 0.8 + 0.26205 * mph - 0.00015537 * mph * mph + 5.4735e-05 * mph ** 3 * wind


def _sample_geom(D, route, a, b):
    rev = route.startswith("-")
    P = D["routes"][route.lstrip("-")]
    P = [list(p) for p in (P[::-1] if rev else P)]

    def idx(k, first):
        if k == "start":
            return 0
        if k == "end":
            return len(P) - 1
        s = D["stations"][k]
        return min(range(len(P)), key=lambda i: haversine_km((s["lat"], s["lon"]), (P[i][0], P[i][1])))
    i0, i1 = idx(a, True), idx(b, False)
    G = P[i0:i1 + 1]
    if a in D["stations"]:
        s = D["stations"][a]; G = [[s["lat"], s["lon"], 30]] + G
    if b in D["stations"]:
        s = D["stations"][b]; G = G + [[s["lat"], s["lon"], 30]]
    return G


def _sample_drive(G, t0, soc0, tp0, rnd, precond):
    """One drive along G ([lat, lon, road km/h]): a 1-second simulation, kept every 10 s (the curve) and 20 s (the track)."""
    cum = [0.0]
    for i in range(1, len(G)):
        cum.append(cum[-1] + haversine_km(G[i - 1][:2], G[i][:2]) * 1000)
    total = cum[-1]
    wind = 1 + rnd.uniform(-0.07, 0.09)
    m, k, pos, v, t = 3250.0, 0, 0.0, 0.0, 0
    tp, used, regen, htr_e, cool_e, climb, desc = tp0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0
    heat_s = cool_s = pre_s = moving = 0
    walk, stop_left, slow_left, next_light = 0.0, 0, 0, rnd.uniform(800, 3000)
    phase = rnd.uniform(0, 6.28)
    alt_prev, pts, cur, acc_kw, acc_n = None, [], [], 0.0, 0
    max_kph = 0.0
    while pos < total and t < 8 * 3600:
        while k < len(G) - 2 and cum[k + 1] <= pos:
            k += 1
        f = (pos - cum[k]) / max(1e-6, cum[k + 1] - cum[k])
        lat = G[k][0] + (G[k + 1][0] - G[k][0]) * f
        lon = G[k][1] + (G[k + 1][1] - G[k][1]) * f
        road = G[k][2]
        km = pos / 1000.0
        base = 3 + max(0.0, lat - 29) * 8
        alt = base + (1 + max(0.0, lat - 29) * 3) * (math.sin(km / 7.3 + phase) + 0.6 * math.sin(km / 2.9 + 1) + 0.3 * math.sin(km / 1.1 + 2))
        walk += rnd.gauss(0, 0.35) - walk * 0.01
        if road >= 85:
            target = 112 + 3 * math.sin(km / 23 + phase) + walk
        elif road >= 70:
            target = min(105, road * 1.2) + walk * 0.6
        elif road >= 45:
            target = min(90, road * 1.3) + walk * 0.5
        else:
            target = max(15, road * 1.2) + walk * 0.3
        if road >= 85 and slow_left == 0 and rnd.random() < 0.00012:
            slow_left = rnd.randint(90, 300)
        if slow_left:
            slow_left -= 1; target = min(target, 55 + walk)
        if road < 70 and pos > next_light:                             # a light or a stop sign
            next_light = pos + rnd.uniform(700, 3500)
            if rnd.random() < 0.55:
                stop_left = rnd.randint(10, 70)
        if total - pos < 160 or (stop_left and v < 0.5):
            target = 0 if total - pos < 25 or stop_left else min(target, 20)
        if stop_left and v < 0.5:
            stop_left -= 1
        elif stop_left:
            target = 0
        tv = max(0.0, target) / 3.6
        amax = 1.8 if v < 14 else 1.0
        a = max(-2.5, min(amax, tv - v))
        if total - pos < 25 and v < 1:
            v, a = 0.0, 0.0
            pos = total
        v = max(0.0, v + a)
        if v < 0.3 and target > 0 and not stop_left:
            v = 1.0
        pos += v
        t += 1
        if v > 0.5:
            moving += 1
        max_kph = max(max_kph, v * 3.6)
        dh = 0.0 if alt_prev is None else alt - alt_prev
        alt_prev = alt
        climb += max(0.0, dh); desc += max(0.0, -dh)
        out_c = sample_weather(lat, t0 + t)
        extra = m * 9.81 * dh / 1000 + m * a * v / 1000                      # kW to climb and to speed up (below 0: what regen can take back)
        p = sample_road_kw(v * 2.23694, wind) if v > 0.2 else 0.8
        p += extra / 0.88 if extra > 0 else extra * 0.65
        heater = max(0.0, min(4.0, 0.2 * (17 - out_c))) * (1.5 if t < 900 else 1.0)
        cool = max(0.0, 0.45 + 0.16 * (out_c - 22)) if out_c > 22 else 0.0
        heat_f = cool_f = 0.0
        if precond and total - pos < v * 1500 + 200:                           # navigating to a fast charger: the pack warmed (or cooled) on the way
            if tp < 20:
                heat_f, heater = 1.0, heater + 5.0
            elif tp > 35:
                cool_f, cool = 1.0, cool + 2.0
            pre_s += 1
        p += heater + cool
        p += rnd.gauss(0, 0.6)
        e = p / 3600.0
        used += max(0.0, e); regen += max(0.0, -e); htr_e += heater / 3600.0; cool_e += cool / 3600.0
        heat_s += 1 if heat_f else 0
        cool_s += 1 if cool_f else 0
        goal = max(out_c + 3, 17 + 0.16 * max(0.0, p)) + (6 if heat_f else 0) - (5 if cool_f else 0)
        tp += (min(36.0, goal) - tp) * (1 - math.exp(-1 / 2600.0))
        acc_kw += p; acc_n += 1
        if t % 10 == 0:
            kw = acc_kw / acc_n; acc_kw, acc_n = 0.0, 0
            net = used - regen
            cur.append([t, round(kw, 2), round(soc0 - net / SAMPLE_USABLE * 100, 1), round(net, 3), 0, round(v * 3.6, 1), round(alt, 1), round(out_c, 1),
                        round(heater, 2), heat_f, cool_f, round(tp, 1), round(cool, 2), round(15.08 - 0.05 * (heater > 0) - 0.03 * (cool > 1) + rnd.uniform(-0.03, 0.03), 2)])   # the 12 V: the DC/DC holds ~15 V
        if t % 20 == 0:
            j = min(k + 1, len(G) - 1)
            hd = (math.degrees(math.atan2(G[j][1] - G[k][1], G[j][0] - G[k][0])) + 360) % 360
            pts.append([t, round(lat, 6), round(lon, 6), round(alt, 1), round(v * 3.6, 1), round(hd)])
    net = used - regen
    return {"t": t, "km": total / 1000.0, "used": used, "regen": regen, "net": net, "soc": soc0 - net / SAMPLE_USABLE * 100, "tp": tp, "heater": htr_e,
            "cool": cool_e, "heat_s": heat_s, "cool_s": cool_s, "pre_s": pre_s, "moving": moving, "max_kph": max_kph, "climb": climb, "desc": desc,
            "cur": cur, "pts": pts}


SAMPLE_PACK_OFF = 3.0        # a sample DC charge: its hottest module, above the recorded pack temperature (C)


def make_sample(now_s):
    """The sample trip's records (a list of receiver documents), ending about a day before now_s."""
    import importlib.util, random
    spec = importlib.util.spec_from_file_location("lightning_dc", os.path.join(os.path.dirname(os.path.abspath(__file__)), "lightning_dc.py"))
    lightning_dc = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(lightning_dc)
    with open(SAMPLE_FILE, encoding="utf-8") as f:
        D = json.load(f)
    rnd = random.Random(7)
    odo = [41873.0]   # the truck's odometer, km: it moves with each sample drive
    day0 = int(now_s // 86400) * 86400 - 11 * 86400 + SAMPLE_TZ_S        # local midnight, eleven days back

    def at_local(day, hour):
        return int(day0 + day * 86400 + hour * 3600)

    out, n, soc, tp, t, last_end, last_pos = [], 0, 55.0, 12.0, 0, None, None
    n_dc = 0

    def doc(kind, start, dur, reason, data):
        nonlocal n
        n += 1
        # the pack's health readings (read hourly by the bridge): capacity and its spread drift slowly, throughput follows the odometer; charges balance a while
        data.setdefault("cap_ah", round(399.3 - 0.02 * n, 1)); data.setdefault("cap_spread_ah", round(1.9 + 0.01 * n, 1))
        data.setdefault("throughput_ah", round(data.get("odo_start_km", odo[0]) * 0.6, -1)); data.setdefault("bal_s", 1200.0 if kind == "charge" else 0.0)
        return {"v": 1, "id": "sample-%s%d" % ("t" if kind == "trip" else "c", n), "kind": kind, "sample": True, "device": "sample", "boot_id": "sample", "units": "si",
                "wall_start": int(start), "wall_end": int(start + dur), "duration_s": int(dur), "wall_est": False, "truncated": False, "sign_suspect": False,
                "flags": 0, "end_reason": reason, "data": data}

    def settle(now):                                                  # the pack drifts to the outside temperature while parked
        nonlocal tp
        if last_end is not None and last_pos is not None:
            amb = sample_weather(last_pos[0], now)
            tp = amb + (tp - amb) * math.exp(-max(0, now - last_end) / (9 * 3600.0))

    def name_of(k, route):
        if k in D["stations"]:
            return D["stations"][k]["name"]
        r = route.lstrip("-")
        if r in SAMPLE_LOOPS:
            return "Key West, FL" if (k == "start") != route.startswith("-") or r in ("kw_loop", "kw_old") else SAMPLE_LOOPS[r]
        ends = {"wil_jax": ("home", "hotel"), "jax_kw": ("hotel", "rental")}[r]
        if route.startswith("-"):
            ends = ends[::-1]
        return D["places"][ends[0] if k == "start" else ends[1]]["name"]

    plan = SAMPLE_PLAN
    for i, step in enumerate(plan):
        if step[0] == "go":
            t = max(t, at_local(step[1], step[2]))
        elif step[0] == "drive":
            _, route, a, b = step
            G = _sample_geom(D, route, a, b)
            settle(t)
            warm = None
            if i > 0 and plan[i - 1][0] == "go" and plan[i - 1][1] in (1, 2):   # cold mornings up north: the truck warmed up in the driveway first
                ws = 720 if plan[i - 1][1] == 1 else 540
                warm = {"kwh_warmup": round(ws / 3600.0 * 6.1, 3), "warmup_s": ws, "warmup_heater_kwh": round(ws / 3600.0 * 4.6, 3), "warmup_cool_kwh": 0.0}
                soc -= warm["kwh_warmup"] / SAMPLE_USABLE * 100
                tp += 0.4
            nxt = plan[i + 1] if i + 1 < len(plan) else None
            r = _sample_drive(G, t, soc, tp, rnd, precond=bool(nxt and nxt[0] == "dc"))
            t_ext0, t_ext1 = sample_weather(G[0][0], t), sample_weather(G[-1][0], t + r["t"])
            out.append(doc("trip", t, r["t"], "parked", dict({"trip_name": "Wilmington to Key West and back"} if not any(o["kind"] == "trip" for o in out) else {}, **{
                "distance_km": round(r["km"], 3), "odo_start_km": round(odo[0]), "odo_end_km": round(odo[0] + r["km"]), "kwh_out": round(r["used"], 3), "kwh_regen": round(r["regen"], 3), "soc_start": round(soc, 1), "soc_end": round(r["soc"], 1),
                "moving_s": r["moving"], "t_ext_start_c": round(t_ext0, 1), "t_ext_end_c": round(t_ext1, 1),
                "t_ext_avg_c": round(sum(p[7] for p in r["cur"]) / max(1, len(r["cur"])), 1),
                "t_pack_start_c": round(tp, 1), "t_pack_end_c": round(r["tp"], 1), "t_pack_max_c": round(max([tp] + [p[11] for p in r["cur"]]), 1),
                "t_pack_min_c": round(min([tp] + [p[11] for p in r["cur"]]), 1), "kwh_heater": round(r["heater"], 3), "kwh_cool": round(r["cool"], 3),
                "heat_s": r["heat_s"], "cool_s": r["cool_s"], "precond_s": r["pre_s"], "max_kph": round(r["max_kph"], 1), "climb_m": round(r["climb"]),
                "descent_m": round(r["desc"]), "from_name": name_of(a, route), "to_name": name_of(b, route),
                "track": {"columns": ["t_s", "lat", "lon", "alt_m", "kph", "heading"], "points": r["pts"]},
                "curve": {"columns": ["t_s", "kw", "soc", "kwh", "est", "kph", "alt_m", "t_ext_c", "heater_kw", "heat_f", "cool_f", "t_pack_c", "ac_kw", "lv_v"], "points": r["cur"]}})))
            if warm:
                out[-1]["data"].update(warm)
            soc, tp, t = r["soc"], r["tp"], t + r["t"]
            last_end, last_pos = t, (G[-1][0], G[-1][1])
            odo[0] += r["km"]
        elif step[0] == "idle":                                      # parked with the truck on and the A/C running, never driven (a session-1 record)
            t = max(t, at_local(step[1], step[2]))
            settle(t)
            dur, out_c = step[3] * 60, sample_weather(last_pos[0], t)
            cur, e, s0 = [], 0.0, soc
            for k in range(0, dur + 1, 60):
                ac_kw = round(2.6 + 0.5 * math.sin(k / 400.0), 2) if k else 0.0
                kw = round(ac_kw + 0.55, 2) if k else 0.0
                e += kw / 60.0
                cur.append([k, kw, round(soc - e / SAMPLE_USABLE * 100, 1), round(e, 3), 0, 0.0, 2.0, round(out_c, 1), 0.0, 0, 0, round(tp, 1), ac_kw, round(15.02 - 0.04 * (ac_kw > 1) + 0.01 * (k % 7 - 3), 2)])
            soc -= e / SAMPLE_USABLE * 100
            out.append(doc("trip", t, dur, "off", {"session": 1, "distance_km": 0.0, "odo_start_km": round(odo[0]), "odo_end_km": round(odo[0]), "kwh_out": round(e, 3), "kwh_regen": 0.0, "soc_start": round(s0, 1),
                "soc_end": round(soc, 1), "moving_s": 0, "t_ext_start_c": round(out_c, 1), "t_ext_end_c": round(out_c, 1), "t_ext_avg_c": round(out_c, 1),
                "t_pack_start_c": round(tp, 1), "t_pack_end_c": round(tp, 1), "kwh_heater": 0.0, "kwh_cool": round(sum(p[12] for p in cur) / 60.0, 3),
                "heat_s": 0, "cool_s": 0, "lat": last_pos[0], "lon": last_pos[1],
                "curve": {"columns": ["t_s", "kw", "soc", "kwh", "est", "kph", "alt_m", "t_ext_c", "heater_kw", "heat_f", "cool_f", "t_pack_c", "ac_kw", "lv_v"], "points": cur}}))
            t += dur
            last_end = t
        elif step[0] == "dc":
            st = D["stations"][step[1]]
            nxt = next(s for s in plan[i + 1:] if s[0] == "drive")
            G = _sample_geom(D, *nxt[1:])
            need = sum(haversine_km(G[j - 1][:2], G[j][:2]) for j in range(1, len(G))) * 0.34 / SAMPLE_USABLE * 100   # the next leg at about 1.9 mi/kWh
            target = min(95, max(50, 5 * math.ceil((need + 16) / 5)))
            out_c = sample_weather(st["lat"], t)
            t0 = t + rnd.randint(120, 300)                                   # parked and plugged in
            n_dc += 1                                                        # every third stop: the stall shares its cabinet with a busy neighbour (110 kW at most)
            R = lightning_dc.run(soc, target, tp + SAMPLE_PACK_OFF, out_c, "cooled+adapter", kw=110 if n_dc % 3 == 2 else None)   # and the hottest module runs warmer than the pack reading
            htr = lambda q: 5.5 if q["pack"] < 18 else 0.0                    # a cold pack warmed by the coolant heater
            ac = lambda q: round(min(4.5, max(0.0, (q["pack"] - 31) * 0.55)) + (0.6 if out_c > 24 else 0.0), 2)   # a warm one chilled; the cabin A/C on a hot day
            lv = lambda q: round(14.05 + 0.2 * min(1.0, q["t"] / 6.0) - 0.04 * (htr(q) > 0) - 0.03 * (ac(q) > 1), 2)   # the DC/DC holds the 12 V battery a little over 14 V; a heater or compressor load pulls it down a touch
            cur = [[int(round(q["t"] * 60)), round(q["kw"], 1), round(q["s"], 1), round(q["e"], 2), 0, round(q["pack"], 1), round(q["pin"], 1), round(q["lim"], 1),
                    htr(q), ac(q), lv(q)] for j, q in enumerate(R) if j % 3 == 0 or j == len(R) - 1]
            dt_h = [(R[j]["t"] - R[j - 1]["t"]) / 60.0 for j in range(1, len(R))]
            kwh_htr, kwh_ac = sum(htr(R[j]) * dt_h[j - 1] for j in range(1, len(R))), sum(ac(R[j]) * dt_h[j - 1] for j in range(1, len(R)))
            e, ch_s = R[-1]["e"], int(round(R[-1]["t"] * 60))
            dcdc = 0.35 * ch_s / 3600.0
            out.append(doc("charge", t0, ch_s + 60, "unplugged", {
                "is_dc": 1, "session": 0, "place": 0, "odo_start_km": round(odo[0]), "odo_end_km": round(odo[0]), "soc_start": round(soc, 1), "soc_end": round(R[-1]["s"], 1), "kwh_pack": round(e, 2), "kwh_by_counter": round(e * 0.985, 2),
                "kwh_dcdc": round(dcdc, 3), "kwh_heater": round(kwh_htr, 3), "kwh_cool": round(kwh_ac, 3), "peak_kw": round(max(q["kw"] for q in R), 1), "avg_kw": round(e / (ch_s / 3600.0), 1), "charge_s": ch_s,
                "soc_target": 100, "t_pack_start_c": round(tp, 1), "t_pack_end_c": round(R[-1]["pack"], 1), "t_pack_max_c": round(max(q["pack"] for q in R), 1),
                "pin_max_c": round(max(q["pin"] for q in R), 1), "t_ext_start_c": round(out_c, 1), "t_ext_end_c": round(out_c, 1), "lat": st["lat"], "lon": st["lon"],
                "network": "Tesla", "station": st["name"], "title": st["title"], "address": st["address"], "dc_plugs": st["dc_plugs"],
                "cost_usd": round(SAMPLE_PRICE[step[1]] * (e * 1.02 + (dcdc + kwh_htr + kwh_ac) / 0.92), 2),
                "curve": {"columns": ["t_s", "kw", "soc", "kwh", "est", "t_pack_c", "pin_c", "lim_kw", "heater_kw", "ac_kw", "lv_v"], "points": cur}}))
            soc, tp, t = R[-1]["s"], R[-1]["pack"], t0 + ch_s + 60 + rnd.randint(120, 420)
            last_end, last_pos = t, (st["lat"], st["lon"])
        else:                                                              # ("ac", place, target %, day, hour): level 2 at home, at the hotel, at the rental
            _, where, target, day, hour = step
            if day is not None:
                t = max(t, at_local(day, hour))
            settle(t)
            P = D["places"][where]
            pos = last_pos or ((D["routes"]["wil_jax"][0][0], D["routes"]["wil_jax"][0][1]) if where == "home" else (P["lat"], P["lon"]))
            volts, amps, offer = {"home": (228.0, 78.0, 80), "hotel": (240.0, 41.7, 42), "rental": (240.0, 48.0, 48)}[where]
            wall = volts * amps / 1000.0
            t0 = t + rnd.randint(300, 900)
            s, e, ew, sec, cur, reached = soc, 0.0, 0.0, 0, [], None
            while s < target - 1e-6 and sec < 20 * 3600:
                taper = max(0.35, 1 - (s - 97) * 0.22) if s > 97 else 1.0
                pk = (wall * 0.925 - 0.25) * taper + rnd.gauss(0, 0.05)
                s += pk * 60 / 3600.0 / SAMPLE_USABLE * 100
                e += pk / 60.0; ew += (pk + 0.25) / 0.925 / 60.0; sec += 60
                tp += (sample_weather(pos[0], t0 + sec) + 2 - tp) * (1 - math.exp(-60 / 7200.0))
                cur.append([sec, round(pk, 2), round(min(s, target), 1), round(e, 2), 0, round(tp, 1), round(13.95 + 0.25 * min(1.0, sec / 900.0), 2)])
            reached = sec
            at_home = where == "home"
            data = {"is_dc": 0, "session": 0, "place": 1 if at_home else 0, "odo_start_km": round(odo[0]), "odo_end_km": round(odo[0]), "soc_start": round(soc, 1), "soc_end": round(min(s, target), 1), "kwh_pack": round(e, 2),
                    "kwh_by_counter": round(e * 0.985, 2), "kwh_wall": round(ew, 2), "peak_kw": round(max(q[1] for q in cur), 1), "avg_kw": round(e / (sec / 3600.0), 1),
                    "charge_s": sec, "evse_v_avg": volts, "evse_a_avg": amps, "evse_a_max": amps, "evse_offer_a": offer, "soc_target": target,
                    "target_reached_s": reached, "t_pack_start_c": cur[0][5], "t_pack_end_c": cur[-1][5], "lat": pos[0], "lon": pos[1],
                    "curve": {"columns": ["t_s", "kw", "soc", "kwh", "est", "t_pack_c", "lv_v"], "points": cur}}
            if at_home:
                data.update(place_n=1, chargers=2)
            else:
                data.update(network="Hotel" if where == "hotel" else "Rental", station=P["name"], cost_usd=0.0)
            out.append(doc("charge", t0, sec, "complete", data))
            soc, t = min(s, target), t0 + sec
            last_end, last_pos = t, pos
    return out


def sample_path(data_dir):
    return os.path.join(data_dir, SAMPLE_DIR)


def sample_lv(recs):
    """The sample's 12 V history (a document of kind "lv"): the Pi up only while the truck is on (its own supply, cut when the truck switches off). Driving
    and parked on: the DC/DC at ~15 V; charging: ~14.1 V, and once the truck goes quiet (locked, ~15 min in) the adapter's reading at the port; a few
    minutes after each: the battery resting at ~12.6 V."""
    import random
    rnd, pts = random.Random(12), []
    for r in sorted(recs, key=lambda r: r["wall_start"]):
        a, b, chg = r["wall_start"], r["wall_end"], r["kind"] == "charge"
        for t in range(a, b, 300):
            if chg and t - a > 900:
                pts.append([t, round(14.5 + rnd.uniform(-0.1, 0.1), 2), None, None, 1])
            elif chg:
                pts.append([t, round(14.15 + rnd.uniform(-0.08, 0.08), 2), round(rnd.uniform(8, 14), 0), 86, 0])
            else:
                pts.append([t, round(15.05 + rnd.uniform(-0.06, 0.06), 2), round(rnd.uniform(12, 26), 0), 88, 0])
        pts += [[b + 30, 12.85, -6.0, 87, 0], [b + 150, round(12.62 + rnd.uniform(-0.04, 0.04), 2), -2.0, 87, 0]]
    return {"v": 1, "id": "sample-lv", "kind": "lv", "sample": True, "device": "sample", "units": "si", "columns": ["wall_s", "v", "a", "soc", "src"], "points": pts}


def add_sample(data_dir, now_s):
    d = sample_path(data_dir)
    os.makedirs(d, exist_ok=True)
    recs = make_sample(now_s)
    for r in recs + [sample_lv(recs)]:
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
