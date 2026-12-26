#!/usr/bin/env python3
"""Names the charge stops of long trips: looks up the charging station nearest each DC charge and saves it in <data>/journeys.json. Standard library only.

  python name_stations.py --data C:\\AA-Bridge\\data                    look up and save
  python name_stations.py --data C:\\AA-Bridge\\data --dry-run          only show what it would look up and find

Where it looks:
  1. The Alternative Fuel Stations API of the National Laboratory of the Rockies (formerly NREL; US and Canada): the network, the station's name and
     address, the number of DC plugs. Needs an API key (free: https://developer.nlr.gov/signup/), given as --key, in the NLR_API_KEY environment variable,
     or in a file named with --key-file. Without one it uses DEMO_KEY, which allows only a few lookups an hour.
  2. OpenStreetMap (the Overpass API, no key) when the first finds nothing within --radius-m: the operator or network as mapped there.

What is sent: for each charge looked up, its position (the charge's own, or else where the drive before it ended), to those services, once. Home and work
charges (the place the bridge recorded) are never looked up, nor plugged-in conditioning, nor the sample. A charge already named (a station in journeys.json
within its radius, or a "charges" entry with a name) is skipped, and so is a spot that was looked up before and had nothing (kept as "station_misses").

What is written: a "stations" entry per station found (network, name "City, ST", the station's own position, a 300 m radius, and source / title / address
for reference), so every later visit is named too. journeys.json is written whole (the old one kept as journeys.json.bak); your own entries stay as they were.
"""
import argparse, json, math, os, sys, time, urllib.error, urllib.parse, urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import journeys  # noqa: E402

NLR_URL = "https://developer.nlr.gov/api/alt-fuel-stations/v1/nearest.json"
OVERPASS_URL = "https://overpass-api.de/api/interpreter"
USER_AGENT = "aa-bridge-station-lookup/1"
STATES = {"Alabama": "AL", "Alaska": "AK", "Arizona": "AZ", "Arkansas": "AR", "California": "CA", "Colorado": "CO", "Connecticut": "CT", "Delaware": "DE",
          "Florida": "FL", "Georgia": "GA", "Hawaii": "HI", "Idaho": "ID", "Illinois": "IL", "Indiana": "IN", "Iowa": "IA", "Kansas": "KS", "Kentucky": "KY",
          "Louisiana": "LA", "Maine": "ME", "Maryland": "MD", "Massachusetts": "MA", "Michigan": "MI", "Minnesota": "MN", "Mississippi": "MS", "Missouri": "MO",
          "Montana": "MT", "Nebraska": "NE", "Nevada": "NV", "New Hampshire": "NH", "New Jersey": "NJ", "New Mexico": "NM", "New York": "NY",
          "North Carolina": "NC", "North Dakota": "ND", "Ohio": "OH", "Oklahoma": "OK", "Oregon": "OR", "Pennsylvania": "PA", "Rhode Island": "RI",
          "South Carolina": "SC", "South Dakota": "SD", "Tennessee": "TN", "Texas": "TX", "Utah": "UT", "Vermont": "VT", "Virginia": "VA", "Washington": "WA",
          "West Virginia": "WV", "Wisconsin": "WI", "Wyoming": "WY", "District of Columbia": "DC"}


def http_get(url, data=None, timeout=30):
    req = urllib.request.Request(url, data=data, headers={"User-Agent": USER_AGENT, "Accept": "application/json"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8"))


NETWORKS = {"EVGO_NETWORK": "EVgo", "ELECTRIFY_AMERICA": "Electrify America", "ELECTRIFY_CANADA": "Electrify Canada", "TESLA": "Tesla",
            "TESLA_DESTINATION": "Tesla", "SUPERCHARGER": "Tesla", "TESLA SUPERCHARGER": "Tesla", "CHARGEPOINT_NETWORK": "ChargePoint", "BLINK_NETWORK": "Blink", "IONNA": "IONNA", "RIVIAN_ADVENTURE": "Rivian",
            "RIVIAN_WAYPOINTS": "Rivian Waypoints", "BP_PULSE": "bp pulse", "SHELL_RECHARGE": "Shell Recharge", "MERCEDES_BENZ": "Mercedes-Benz",
            "CIRCLE_K": "Circle K", "EV_CONNECT": "EV Connect", "EVGATEWAY": "EVgateway", "FLO": "FLO", "FPLEV": "FPL EVolution", "FCN": "Francis Energy",
            "AMPUP": "AmpUp", "LOOP": "Loop", "NOODOE": "Noodoe", "POWERFLEX": "PowerFlex", "SWTCH": "SWTCH", "WAWA": "Wawa", "SHEETZ": "Sheetz",
            "PILOT_FLYING_J": "Pilot Flying J", "GM_ENERGY": "GM Energy", "UNIVERSAL": "Universal", "ZEFNET": "ZEF", "PETROCAN": "Petro-Canada",
            "7CHARGE": "7Charge", "RED_E": "Red E", "LIVINGSTON": "Livingston", "CHARGELAB": "ChargeLab", "EVRANGE": "EV Range"}


def tidy_network(n):
    """A network as a person would say it: NLR's codes ("EVGO_NETWORK") and OpenStreetMap's names ("EVgo Network") -> "EVgo"; "Non-Networked" -> None."""
    if not n or n.lower().replace("_", "-").startswith("non-network"):
        return None
    if n.upper() in NETWORKS:
        return NETWORKS[n.upper()]
    if n.isupper() and "_" in n:                             # a code not in the list: EXAMPLE_CO_NETWORK -> Example Co
        n = " ".join(w.capitalize() for w in n.split("_") if w != "NETWORK")
    for suffix in (" Network", " network"):
        if n.endswith(suffix):
            n = n[: -len(suffix)]
    return n


def nlr_lookup(pos, key, radius_m, get=http_get):
    """The nearest DC fast station within radius_m, from the NLR API, or None."""
    q = urllib.parse.urlencode({"api_key": key, "latitude": "%.5f" % pos[0], "longitude": "%.5f" % pos[1], "radius": "%.2f" % (radius_m / 1609.344),
                                "fuel_type": "ELEC", "ev_charging_level": "dc_fast", "limit": 3})
    ans = get(NLR_URL + "?" + q)
    for s in ans.get("fuel_stations") or []:
        try:
            spos = (float(s["latitude"]), float(s["longitude"]))
        except (KeyError, TypeError, ValueError):
            continue
        if journeys.haversine_km(pos, spos) * 1000 > radius_m:
            continue
        city, state = s.get("city"), s.get("state")
        return {"network": tidy_network(s.get("ev_network")), "name": ", ".join(x for x in (city, state) if x) or s.get("station_name"),
                "lat": round(spos[0], 5), "lon": round(spos[1], 5), "source": "nlr", "title": s.get("station_name"),
                "address": ", ".join(x for x in (s.get("street_address"), city, state) if x), "dc_plugs": s.get("ev_dc_fast_num")}
    return None


def osm_lookup(pos, radius_m, places, get=http_get):
    """The nearest charging station mapped in OpenStreetMap within radius_m, or None."""
    query = '[out:json][timeout:25];nwr(around:%d,%.5f,%.5f)["amenity"="charging_station"];out center tags;' % (radius_m, pos[0], pos[1])
    ans = get(OVERPASS_URL, data=urllib.parse.urlencode({"data": query}).encode())
    best, bd = None, None
    for e in ans.get("elements") or []:
        c = e if "lat" in e else e.get("center") or {}
        try:
            spos = (float(c["lat"]), float(c["lon"]))
        except (KeyError, TypeError, ValueError):
            continue
        d = journeys.haversine_km(pos, spos)
        if bd is None or d < bd:
            best, bd = (e.get("tags") or {}, spos), d
    if not best:
        return None
    tags, spos = best
    city, state = tags.get("addr:city"), tags.get("addr:state")
    state = STATES.get(state, state)
    name = ", ".join(x for x in (city, state) if x) or places.name(spos) or tags.get("name")
    return {"network": tidy_network(tags.get("network") or tags.get("operator") or tags.get("brand")), "name": name,
            "lat": round(spos[0], 5), "lon": round(spos[1], 5), "source": "osm", "title": tags.get("name")}


def charge_positions(records):
    """(record, position) for each charge, its position its own or else where the drive just before it ended (within 2 h)."""
    recs = sorted((d for d in records if d.get("wall_start")), key=lambda d: d["wall_start"])
    last_end, last_t = None, 0
    for d in recs:
        x = d.get("data") or {}
        if d.get("kind") == "trip":
            tr = journeys.track_of(d)
            if tr:
                last_end, last_t = (tr[-1][1], tr[-1][2]), journeys.end_of(d)
            else:
                last_end = None
            continue
        if d.get("kind") != "charge":
            continue
        pos = None
        if journeys.num(x.get("lat")) is not None and journeys.num(x.get("lon")) is not None:
            pos = (x["lat"], x["lon"])
        elif last_end and d["wall_start"] - last_t <= journeys.MAX_GAP_S:
            pos = last_end
        yield d, pos


def named(ov, rid, pos):
    if ((ov.get("charges") or {}).get(rid) or {}).get("name"):
        return True
    for st in ov.get("stations") or []:
        try:
            if journeys.haversine_km(pos, (float(st["lat"]), float(st["lon"]))) * 1000 <= float(st.get("radius_m", 400)):
                return True
        except (KeyError, TypeError, ValueError):
            continue
    return False


def missed(ov, pos, radius_m):
    return any(journeys.haversine_km(pos, (m[0], m[1])) * 1000 <= radius_m for m in ov.get("station_misses") or [] if isinstance(m, list) and len(m) == 2)


def wanted(d, include_ac):
    x = d.get("data") or {}
    if d.get("sample") or d.get("source") == "log" or journeys.num(x.get("session")) == 1:
        return False
    if journeys.num(x.get("place")) in (1, 2):                 # home or work: never sent anywhere
        return False
    return journeys.num(x.get("is_dc")) == 1 or include_ac


def save(path, ov):
    if os.path.exists(path):
        with open(path, "rb") as f, open(path + ".bak", "wb") as b:
            b.write(f.read())
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(ov, f, indent=1)
    os.replace(tmp, path)


def run(data_dir, key, radius_m=300, include_ac=False, dry_run=False, places=None, nlr=nlr_lookup, osm=osm_lookup, records=None, log=print, pause_s=1.0):
    """Looks up the unnamed charges; returns how many stations were added."""
    import dashboard
    places = places or journeys.Places()
    path = os.path.join(data_dir, "journeys.json")
    ov = journeys.load_overrides(data_dir)
    if os.path.exists(path) and not ov:
        try:
            with open(path, encoding="utf-8") as f:
                json.load(f)
        except ValueError as e:
            log("journeys.json is not valid JSON (%s): fix it first; nothing was looked up" % e)
            return 0
    records = dashboard.load(data_dir) if records is None else records
    added, looked, no_pos, would = 0, 0, 0, 0
    for d, pos in charge_positions(records):
        if not wanted(d, include_ac):
            continue
        when = time.strftime("%b %d %H:%M", time.localtime(d["wall_start"]))
        if pos is None:
            no_pos += 1
            continue
        if named(ov, d["id"], pos) or missed(ov, pos, radius_m):
            continue
        if dry_run:
            would += 1
            log("%s  %s charge: would look it up" % (when, "DC" if journeys.num((d.get("data") or {}).get("is_dc")) == 1 else "AC"))
            continue
        if looked:
            time.sleep(pause_s)                                  # gentle on free services
        looked += 1
        found, why, failed = None, [], False
        try:
            found = nlr(pos, key, radius_m)
            if not found:
                why.append("NLR: no DC station within %d m" % radius_m)
        except urllib.error.HTTPError as e:
            failed = True; why.append("NLR: HTTP %d%s" % (e.code, " (API key refused or over its limit)" if e.code in (401, 403, 429) else ""))
        except (urllib.error.URLError, OSError, ValueError) as e:
            failed = True; why.append("NLR: %s" % getattr(e, "reason", e))
        if not found:
            try:
                found = osm(pos, radius_m, places)
                if not found:
                    why.append("OpenStreetMap: nothing mapped within %d m" % radius_m)
            except (urllib.error.URLError, OSError, ValueError) as e:
                failed = True; why.append("OpenStreetMap: %s" % getattr(e, "reason", e))
        if found:
            st = {k: v for k, v in dict(found, radius_m=300).items() if v is not None}
            ov.setdefault("stations", []).append(st)
            added += 1
            log("%s  %s \u00b7 %s  (%s%s)" % (when, st.get("network") or "unknown network", st.get("name"), st["source"], ", " + st["title"] if st.get("title") else ""))
        else:
            log("%s  not found: %s" % (when, "; ".join(why)))
            if not failed:                                       # both answered, and nothing is there: not asked again
                ov.setdefault("station_misses", []).append([round(pos[0], 4), round(pos[1], 4)])
    if no_pos:
        log("%d charge%s without a position (recorded before the bridge kept one, or with include_track=0): name %s by hand in journeys.json"
            % (no_pos, "s" if no_pos > 1 else "", "them" if no_pos > 1 else "it"))
    if not dry_run and (added or ov.get("station_misses")):
        save(path, ov)
    if not looked and not would:
        log("nothing to look up: no DC charge away from home and work without a name" + (" (with --ac: no AC one either)" if include_ac else ""))
    return added


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--data", required=True, help="the receiver's --data directory (where journeys.json is kept)")
    ap.add_argument("--key", help="NLR API key (or set NLR_API_KEY, or use --key-file); default DEMO_KEY")
    ap.add_argument("--key-file", help="a file holding the NLR API key")
    ap.add_argument("--radius-m", type=int, default=300, help="how far from the charge a station may be (default 300 m)")
    ap.add_argument("--ac", action="store_true", help="also AC charges away from home and work")
    ap.add_argument("--places", help="the GeoNames city list, for OpenStreetMap results without an address")
    ap.add_argument("--dry-run", action="store_true", help="only show what would be looked up; nothing is sent or written")
    a = ap.parse_args()
    key = a.key or os.environ.get("NLR_API_KEY")
    if not key and a.key_file:
        with open(a.key_file, encoding="utf-8") as f:
            key = f.read().strip()
    if not key:
        key = "DEMO_KEY"
        print("no API key given: using DEMO_KEY (a few lookups an hour). A free key: https://developer.nlr.gov/signup/", file=sys.stderr)
    if not os.path.isdir(a.data):
        sys.exit("no such directory: %s" % a.data)
    run(a.data, key, a.radius_m, a.ac, a.dry_run, journeys.Places(a.places) if a.places else None)


if __name__ == "__main__":
    main()
