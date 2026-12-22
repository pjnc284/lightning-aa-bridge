#!/usr/bin/env python3
"""Turn a hand-kept charge log (a spreadsheet pasted as tab-separated text) into charge records the dashboard shows.

  python import_charge_log.py --log charge-log.tsv --data C:\\AA-Bridge\\data --home "Casey's" --home "Mom/Dad" --home Truist

Columns, in this order (a header line, or any line not starting with a date, is skipped):
  Date  Location  Odometer(mi)  Start %  End %  % Added  Time  kWh  Cost/kWh  Cost  DCFC Cost  To Battery(kWh)
Time is hours (3.25) or h:mm (4:20). kWh is what the station metered; To Battery is the energy into the pack.

--home names a home location (the first is Home 1, in the order given), --work a workplace; every other location is a
public DC fast charger unless named with --ac (a public AC station). Records go to <data>/charge/log-<date>-<n>.json with
"source": "log"; running again rewrites the same files, and --clean first removes every earlier log-*.json. The log has
dates but no times of day, so each record starts at noon local time (the second that day at 13:00, and so on) and is
marked wall_est. What was paid is kept as cost_usd, which the dashboard uses in place of its rate boxes.
"""
import argparse, datetime, glob, json, os, re, sys

KM = 1.609344


def num(s):
    s = (s or "").strip().replace("$", "").replace("%", "").replace(",", "")
    if s in ("", "-"):
        return None
    try:
        return float(s)
    except ValueError:
        return None


def hours(s):
    s = (s or "").strip()
    m = re.fullmatch(r"(\d+):(\d{1,2})", s)
    return int(m.group(1)) + int(m.group(2)) / 60 if m else num(s)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--log", required=True, help="the tab-separated log")
    ap.add_argument("--data", required=True, help="the receiver's --data directory")
    ap.add_argument("--home", action="append", default=[], help="a home location's name, Home 1 first")
    ap.add_argument("--work", action="append", default=[], help="a workplace's name")
    ap.add_argument("--ac", action="append", default=[], help="a public AC (Level 2) station's name")
    ap.add_argument("--clean", action="store_true", help="remove earlier log-*.json first")
    a = ap.parse_args()

    out_dir = os.path.join(a.data, "charge")
    os.makedirs(out_dir, exist_ok=True)
    if a.clean:
        for f in glob.glob(os.path.join(out_dir, "log-*.json")):
            os.remove(f)

    per_day, n, skipped = {}, 0, 0
    with open(a.log, encoding="utf-8") as fh:
        for line_no, line in enumerate(fh, 1):
            c = line.rstrip("\r\n").split("\t")
            m = re.fullmatch(r"(\d{1,2})/(\d{1,2})/(\d{4})", c[0].strip())
            if not m:
                continue
            c += [""] * (12 - len(c))
            day = datetime.date(int(m.group(3)), int(m.group(1)), int(m.group(2)))
            name = c[1].strip()
            k = per_day[day] = per_day.get(day, 0) + 1
            odo, s0, s1, h, billed, price, cost, dc_cost, pack = (num(c[2]), num(c[3]), num(c[4]), hours(c[6]), num(c[7]),
                                                                    num(c[8]), num(c[9]), num(c[10]), num(c[11]))
            if billed is None:
                skipped += 1
                sys.stderr.write("line %d: no kWh, skipped\n" % line_no)
                continue
            if name in a.home:
                place, place_n, dc = 1, a.home.index(name) + 1, 0
            elif name in a.work:
                place, place_n, dc = 2, a.work.index(name) + 1, 0
            else:
                place, place_n, dc = 0, -1, 0 if name in a.ac else 1
            paid = dc_cost if dc_cost is not None else cost      # DC rows put the bill in "DCFC Cost"
            start = datetime.datetime.combine(day, datetime.time(11 + k)).timestamp()
            dur = round(h * 3600) if h else 0
            doc = {"v": 1, "id": "log-%s-%d" % (day.isoformat(), k), "kind": "charge", "device": "charge-log", "source": "log",
                   "seq": n, "units": "si", "duration_s": dur, "wall_start": int(start), "wall_end": int(start) + dur, "wall_est": True,
                   "truncated": False, "sign_suspect": False, "flags": 0, "end_reason": "",
                   "data": {"station": name, "soc_start": s0 if s0 is not None else -1, "soc_end": s1 if s1 is not None else -1,
                            "odo_start_km": odo * KM if odo else -1, "odo_end_km": odo * KM if odo else -1,
                            "kwh_pack": pack or 0.0, "kwh_billed": billed, "kwh_wall": billed if dc == 0 else None,
                            "avg_kw": billed / h if h else None, "charge_s": dur, "is_dc": dc, "place": place, "place_n": place_n,
                            "cost_usd": paid, "price_kwh": price}}
            with open(os.path.join(out_dir, doc["id"] + ".json"), "w", encoding="utf-8") as f:
                json.dump(doc, f)
            n += 1
    print("wrote %d charge records to %s%s" % (n, out_dir, ", skipped %d" % skipped if skipped else ""))


if __name__ == "__main__":
    main()
