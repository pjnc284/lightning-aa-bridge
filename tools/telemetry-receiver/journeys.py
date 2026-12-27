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
    return d.get("kind") == "trip"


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
    the step the battery's mode was HEAT / cooling, battery %, pack C, estimated, kWh used so far) and its other readings; unknown values are None."""
    pts = []
    for p in columns(x.get("curve")):
        t, kw = num(p.get("t_s")), num(p.get("kw"))
        if t is None or kw is None:
            continue
        pts.append([t, round(kw, 2), known(p.get("kph"), -0.5), known(p.get("alt_m"), -900), known(p.get("t_ext_c"), -900), known(p.get("heater_kw"), -0.5),
                    known(p.get("heat_f"), -0.5), known(p.get("cool_f"), -0.5), known(p.get("soc"), -0.5), known(p.get("t_pack_c"), -900), 1 if p.get("est") else 0,
                    num(p.get("kwh"))])
    out = {"series": thin(pts, 500), "wall_est": bool(d.get("wall_est")), "end_reason": d.get("end_reason")}
    for k, none in (("moving_s", -0.5), ("fast_s", -0.5), ("kwh_out", -0.5), ("kwh_stopped", -0.5), ("peak_kw", -1e9), ("peak_regen_kw", -1e9),
                    ("descent_m", -0.5), ("t_pack_start_c", -900), ("t_pack_end_c", -900), ("t_pack_max_c", -900), ("t_ext_end_c", -900),
                    ("kwh_remaining_start", -0.5), ("kwh_remaining_end", -0.5), ("odo_start_km", -0.5), ("odo_end_km", -0.5),
                    ("range_start_km", -0.5), ("range_end_km", -0.5), ("heat_s", -0.5), ("cool_s", -0.5), ("precond_s", -0.5),
                    ("t_pack_min_c", -900), ("cell_v_min", 0), ("cell_delta_max_mv", -0.5), ("soc_spread_end", -0.5), ("lv_v_min", 0), ("coverage", -0.5)):
        out[k] = known(x.get(k), none)
    return out


def charge_detail(d, x, info):
    """What a charge's panel shows beyond its line: the session over time (seconds in, kW into the pack, battery %, pack temperature, estimated, kWh into
    the pack so far, heater kW, the inlet's pin temperature, the kW the pack allowed) and its other readings; unknown values are None."""
    pts = []
    for p in columns(x.get("curve")):
        t, kw = num(p.get("t_s")), num(p.get("kw"))
        if t is None or kw is None:
            continue
        pts.append([t, round(kw, 2), known(p.get("soc"), -0.5), known(p.get("t_pack_c"), -900), 1 if p.get("est") else 0, num(p.get("kwh")),
                    known(p.get("heater_kw"), -0.5), known(p.get("pin_c"), -900), known(p.get("lim_kw"), -0.5)])
    out = {"series": thin(pts, 400), "wall_est": bool(d.get("wall_est"))}
    for k, none in (("taper_soc", -0.5), ("t_pack_start_c", -900), ("t_pack_end_c", -900), ("t_pack_max_c", -900), ("t_ext_start_c", -900),
                    ("t_ext_end_c", -900), ("chargers", -0.5), ("evse_v_avg", 0), ("evse_a_avg", 0), ("evse_a_max", 0), ("kwh_heater", -0.5), ("kwh_cool", -0.5), ("pin_max_c", -900),
                    ("heat_s", -0.5), ("cool_s", -0.5), ("place", -0.5), ("place_n", -0.5), ("kwh_remaining_start", -0.5), ("kwh_remaining_end", -0.5),
                    ("soc_target", 0), ("target_reached_s", -0.5), ("precond_s", -0.5), ("evse_offer_a", 0), ("kwh_by_counter", -1e9),
                    ("cell_v_min", 0), ("soc_spread_end", -0.5), ("lv_v_min", 0), ("coverage", -0.5), ("kwh_billed", -0.5), ("price_kwh", -0.5),
                    ("odo_start_km", 0), ("session", -0.5)):
        out[k] = known(x.get(k), none)
    for k in ("title", "address", "dc_plugs"):
        out[k] = info.get(k)
    return out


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
            "flags": d.get("flags") or 0, "truncated": bool(d.get("truncated")), "detail": leg_detail(d, x)}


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
        for k, v in (("network", x.get("network")), ("name", x.get("station")), ("cost", None if priced else x.get("cost_usd"))):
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
    singles: the charges that are not part of a trip (at home, plugged-in conditioning, the charge log's sessions)."""
    excl, split, join = set(ov.get("exclude") or []), set(ov.get("split_before") or []), set(ov.get("join_before") or [])
    recs = sorted([d for d in records if d.get("wall_start") and d.get("id") not in excl], key=lambda d: d["wall_start"])
    singles = [d for d in recs if d.get("kind") == "charge" and (is_cond(d) or d.get("source") == "log")]
    recs = [d for d in recs if d.get("kind") in ("trip", "charge") and not (is_cond(d) or d.get("source") == "log")]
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
    legs, charges, timeline, spans, route = [], [], [], [], []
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
    return {
        "kind": "trip", "id": jid, "open": bool(g[0].get("_open")), "name": (ov.get("names") or {}).get(jid), "sample": bool(g[0].get("sample")), "start": g[0]["wall_start"],
        "end": max(end_of(d) for d in g), "from": legs[0]["from"], "to": legs[-1]["to"],
        "towns": [l["to"] for l in legs[:-1] if l["to"]] or ([legs[0]["to"]] if legs[0]["to"] and len(legs) == 1 else []),
        "km": round(km, 2), "drive_s": sum(l["drive_s"] or 0 for l in legs), "duration_s": sum(l["duration_s"] or 0 for l in legs), "kwh_net": round(net, 2),
        "km_legs": round(km, 2), "kwh_legs": round(net, 2),
        "kwh_out": round(sum(l["kwh_out"] or 0 for l in legs), 3), "kwh_regen": round(sum(l["kwh_regen"] or 0 for l in legs), 3),
        "t_ext_c": round(sum(k * t for k, t in tw) / sum(k for k, _ in tw), 1) if tw else None,
        "soc_start": legs[0]["soc_start"], "soc_end": legs[-1]["soc_end"], "climb_m": sum(l["climb_m"] or 0 for l in legs) if any(l["climb_m"] is not None for l in legs) else None,
        "long": is_long(g), "fast_charges": len(dcs), "fast_s": sum(c["duration_s"] or 0 for c in dcs),
        "cost": round(sum(c["cost"] or 0 for c in charges), 2) if any(c["cost"] for c in charges) else None,
        "legs": legs, "charges": charges, "flags": [l["flags"] for l in legs], "truncated": any(l["truncated"] for l in legs),
        "order": [("leg" if is_trip(d) else "charge", d["id"]) for d in g],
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
    return dict({k: v for k, v in j.items() if k not in ("legs", "charges", "timeline", "route", "order")}, legs_n=len(j["legs"]),
                charges_n=len(j["charges"]), stops=[lite(c) for c in j["charges"]])


# ---- the sample long trip -------------------------------------------------------------------------------------------------------------------------------
# A made-up road trip (four legs, three DC fast charges, an AC charge at the destination) in the receiver's own format, to show the long-trip page before a
# real one is recorded. Its records are marked "sample": true and live in <data>/sample/, apart from the received ones, so removing it touches nothing else.
# The towns, the networks and the prices are invented; the route is a smooth line between made-up points.
SAMPLE_DIR = "sample"
SAMPLE_TOWNS = [("Oakridge", 39.10, -94.60), ("Millbrook", 38.85, -97.60), ("Prairie View", 39.40, -101.05), ("Ridgefield", 39.25, -103.70), ("Summit City", 39.74, -104.98)]
SAMPLE_LEGS_KM = [290, 310, 230, 120]
SAMPLE_DC = [("VoltStop", 85, 188, 0.48), ("ChargeLine", 80, 180, 0.42), ("PlugPoint", 70, 176, 0.45)]   # network, charged to %, peak kW, $/kWh (from where the leg left it)
SAMPLE_DERATED = 1             # this stop's inlet runs hot (a worn connector, say): past 80 C the power is cut while the pack still allows more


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
            amb = 4.0 + i * 1.5 + 2                                   # the inlet starts near the outside temperature
            hot = i == SAMPLE_DERATED
            pin, heat_k = amb + 2, 0.0045 if hot else 0.0012          # how warm the pins run: C above outside per kW squared (a good inlet ~45 C at full power)
            while soc < s1:
                lim = peak if soc < 50 else max(55.0, peak - (soc - 50) * 4.0)   # what the pack allows: the taper
                cap = lim * max(0.45, 1 - (pin - 80) * 0.07) if pin > 80 else lim   # the inlet derate
                kw = min(lim, cap) + rnd.uniform(-2, 2)
                e += kw * 30 / 3600.0; soc += kw * 30 / 3600.0 / usable * 100; s += 30
                tpack = min(38.0, tp0 + s / 110.0)
                pin += (amb + heat_k * kw * kw - pin) * (1 - math.exp(-30 / 420.0))
                cur.append([s, round(kw, 1), round(soc, 1), round(e, 2), 0, round(tpack, 1), round(pin, 1), round(lim + rnd.uniform(-1, 1), 1)])
            n += 1
            out.append(doc("charge", "c%d" % n, t, s + 60, "unplugged", {
                "is_dc": 1, "session": 0, "place": 0, "soc_start": s0, "soc_end": round(soc), "kwh_pack": round(e, 2), "kwh_by_counter": round(e * 0.98, 2),
                "peak_kw": round(max(p[1] for p in cur), 1), "avg_kw": round(e / (s / 3600.0), 1), "charge_s": s, "soc_target": 100,
                "t_pack_start_c": round(tp0, 1), "t_pack_end_c": round(tpack, 1), "t_pack_max_c": round(tpack, 1), "lat": b[1], "lon": b[2],
                "network": net, "station": b[0], "cost_usd": round(e * 1.06 * price, 2), "pin_max_c": max(p[6] for p in cur),
                "curve": {"columns": ["t_s", "kw", "soc", "kwh", "est", "t_pack_c", "pin_c", "lim_kw"], "points": cur}}))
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
