#!/usr/bin/env python3
"""Local dashboard for the trips and charges the receiver stored. Standard library only.

  python dashboard.py --data C:\\AA-Bridge\\data          then open http://127.0.0.1:8098/
  python dashboard.py --data ... --places cities15000.txt   names the trips' towns (a GeoNames city list, looked up locally)
  python dashboard.py --data ... --map osm                  draws the trips' routes over OpenStreetMap (the browser downloads the map pictures)

One page (dashboard.html): the totals and two graphs, then the trips (from home and back: legs and the charges on the way, grouped by journeys.py) and the
charges not on a trip, by month; a trip opens its own view (?trip=<id>). It reads <data>/trip/*.json and <data>/charge/*.json (what receiver.py writes)
and never changes them. Screenshots from the truck's screen (<data>/screenshot/*.png, what receiver.py stores) have their own view (?shots), where any
number of them can be downloaded together (one zip) or deleted; deleting them there is the only change it makes to what the receiver stored. Otherwise it writes only <data>/journeys.json (a charge's cost or price set on the page, the base home; the old file kept as
journeys.json.bak) and the sample trip's folder. It listens on 127.0.0.1 by default: the documents are your driving history, so do not put this behind
the public proxy. The list reloads the data every minute.
"""
import argparse, glob, io, json, math, os, re, sys, threading, time, zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, quote

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # journeys.py sits beside this file (also when run with python -I)
import journeys
import lightning_dc

CABLES = ("cooled", "uncooled", "cooled+adapter", "uncooled+adapter")


def predict(q):
    """The charge predictor (?predict): a DC fast charge as the Lightning model (lightning_dc) has it, from the page's settings. q: the query's values
    (strings). Returns (200, result) or (400, message). Temperatures in C. Nothing is read or written: it only computes."""
    def num(k, lo, hi, default=None):
        v = (q.get(k) or [""])[0].strip()
        if v == "":
            if default is None:
                raise ValueError("%s is missing" % k)
            return default
        x = float(v)
        if not (lo <= x <= hi):
            raise ValueError("%s must be %g to %g" % (k, lo, hi))
        return x
    try:
        start, end = num("start", 0, 99), num("end", 1, 100)
        if end <= start:
            raise ValueError("the stop % must be above the start %")
        out, pack = num("out", -30, 50), num("pack", -20, 45)
        kw, amps = num("kw", 1, 1000, 0) or None, num("amps", 10, 1000, 0) or None
    except ValueError as e:
        return 400, str(e)
    cable = (q.get("cable") or ["cooled"])[0]
    if cable not in CABLES:
        return 400, "cable must be one of " + ", ".join(CABLES)
    R = lightning_dc.run(start, end, pack, out, cable, kw=kw, amps=amps)
    pts = [[round(r["t"] * 60), round(r["kw"], 1), round(r["s"], 2), round(r["e"], 2), round(r["pack"], 1), round(r["pin"], 1), round(r["lim"], 1), r["why"]]
           for i, r in enumerate(R) if i % 3 == 0 or i == len(R) - 1]
    why = {}                                                            # what set the current, minutes each
    for a, b in zip(R, R[1:]):
        why[a["why"]] = why.get(a["why"], 0) + (b["t"] - a["t"])
    bands, lo = [], math.floor(start / 10) * 10                          # minutes for each 10 % (the first and last part ones)
    while lo < end:
        hi = min(lo + 10, end)
        inb = [r["t"] for r in R if max(lo, start) <= r["s"] <= hi]
        if len(inb) > 1:
            bands.append([max(lo, start), hi, round(inb[-1] - inb[0], 1)])
        lo += 10
    z = R[-1]
    return 200, {"minutes": round(z["t"], 1), "kwh": round(z["e"], 2), "soc_end": round(z["s"], 1), "peak_kw": round(max(r["kw"] for r in R), 1),
                 "avg_kw": round(z["e"] / (z["t"] / 60), 1) if z["t"] > 0 else None, "pack_max_c": round(max(r["pack"] for r in R), 1),
                 "pin_max_c": round(max(r["pin"] for r in R), 1), "why": {k: round(v, 1) for k, v in why.items()}, "bands": bands, "points": pts}


def load(data_dir):
    out = []
    files = [(f, False) for kind in ("trip", "charge") for f in glob.glob(os.path.join(data_dir, kind, "*.json"))]
    files += [(f, True) for f in glob.glob(os.path.join(journeys.sample_path(data_dir), "sample-*.json"))]   # the sample trip, when added
    for f, sample in files:
            try:
                with open(f, "rb") as fh:
                    d = json.load(fh)
                if isinstance(d, dict) and d.get("kind") in ("trip", "charge") and bool(d.get("sample")) == sample:
                    out.append(d)
            except (OSError, ValueError) as e:
                sys.stderr.write("skipping %s: %s\n" % (f, e))
    out.sort(key=lambda d: (d.get("wall_start") or 0, d.get("seq") or 0))
    return out


def lv_history(data_dir, days=7.0, now=None):
    """The 12 V history (the uploader's "lv" batches, and the sample's when it is added), oldest first, one reading per second at most:
    [wall_s, volts, amps or None, 12 V battery % or None, source (0 = the truck's reading, 1 = the OBD adapter's at the port while the truck was silent), sample].
    days: the last so many days before the newest reading (0 = all)."""
    pts = {}
    files = [(f, False) for f in glob.glob(os.path.join(data_dir, "lv", "*.json"))] + [(os.path.join(journeys.sample_path(data_dir), "sample-lv.json"), True)]
    for f, sample in files:
        try:
            with open(f, "rb") as fh:
                d = json.load(fh)
        except FileNotFoundError:
            continue
        except (OSError, ValueError) as e:
            sys.stderr.write("skipping %s: %s\n" % (f, e))
            continue
        if not isinstance(d, dict) or d.get("kind") != "lv" or not isinstance(d.get("points"), list):
            continue
        cols = d.get("columns") or ["wall_s", "v", "a", "soc", "src"]
        ix = {c: cols.index(c) for c in ("wall_s", "v", "a", "soc", "src") if c in cols}
        if "wall_s" not in ix or "v" not in ix:
            continue
        for p in d["points"]:
            try:
                w, v = int(p[ix["wall_s"]]), float(p[ix["v"]])
            except (TypeError, ValueError, IndexError):
                continue
            g = lambda k: p[ix[k]] if k in ix and ix[k] < len(p) and isinstance(p[ix[k]], (int, float)) else None
            if 5 < v < 20:
                pts[(w, sample)] = [w, round(v, 2), g("a"), g("soc"), int(g("src") or 0), sample]
    out = sorted(pts.values())
    if out and days and days > 0:
        cut = (now if now is not None else out[-1][0]) - days * 86400
        out = [p for p in out if p[0] >= cut]
    return out


SHOT_NAME = re.compile(r"^shot-(\d{4})(\d\d)(\d\d)-(\d\d)(\d\d)(\d\d)(-\d{1,2})?\.png$")


def shots(data_dir):
    """The stored screenshots, newest first: name, when (the Pi's local time, from the name: "2026-12-27 16:16:04") and size."""
    d = os.path.join(data_dir, "screenshot")
    out = []
    try:
        names = os.listdir(d)
    except OSError:
        return out
    for n in names:
        m = SHOT_NAME.match(n)
        if m:
            try:
                size = os.path.getsize(os.path.join(d, n))
            except OSError:
                continue
            out.append({"name": n, "when": "%s-%s-%s %s:%s:%s" % m.groups()[:6], "bytes": size, "_k": (m.groups()[:6], int((m.group(7) or "-1")[1:]))})
    out.sort(key=lambda x: x.pop("_k"), reverse=True)               # two in one second: -2 is the later one
    return out


MAX_SHOTS = 1000   # the most screenshots one download or delete names


def shot_names(v):
    """The screenshot names a download or a delete asks for (a list, or a comma-separated string), each one the receiver could have stored, no
    repeats; None when any is not such a name, there are none, or more than MAX_SHOTS."""
    if isinstance(v, str):
        v = v.split(",")
    if not isinstance(v, list) or not 0 < len(v) <= MAX_SHOTS or not all(isinstance(n, str) and SHOT_NAME.match(n) for n in v):
        return None
    return list(dict.fromkeys(v))


def shots_zip(data_dir, names):
    """A zip of the named screenshots (stored, not compressed again: a PNG already is), and the names that were not there."""
    buf, missing = io.BytesIO(), []
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_STORED) as z:
        for n in names:
            try:
                z.write(os.path.join(data_dir, "screenshot", n), n)
            except OSError:
                missing.append(n)
    return buf.getvalue(), missing


OSM_TILES = "https://tile.openstreetmap.org/{z}/{x}/{y}.png"


def tile_url(choice):
    """--map: "osm", or a tile URL with {z}, {x} and {y} (https only). None = no map background."""
    if not choice:
        return None
    if choice.lower() == "osm":
        return OSM_TILES
    if choice.startswith("https://") and all(k in choice for k in ("{z}", "{x}", "{y}")):
        return choice
    raise ValueError("--map takes osm or an https tile URL with {z}, {x} and {y}")


def page(tiles=None):
    """The page (dashboard.html), with the map tile URL when --map was given."""
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "dashboard.html"), encoding="utf-8") as f:
        text = f.read()
    return text.replace("/*TILES*/null", json.dumps(tiles).replace("<", "\\u003c") if tiles else "null")


def make_handler(data_dir, places=None, tiles=None):
    places = places or journeys.Places()

    def everything():
        return journeys.build(load(data_dir), journeys.load_overrides(data_dir), places)

    class Handler(BaseHTTPRequestHandler):
        server_version = "aa-bridge-dashboard/1"

        def log_message(self, fmt, *args):
            pass

        def _send(self, code, ctype, body, filename=None):
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            if filename:                                 # a download: the browser saves it under this name
                self.send_header("Content-Disposition", 'attachment; filename="%s"' % filename)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            path = self.path.split("?", 1)[0]
            if path in ("/", "/index.html"):
                self._send(200, "text/html; charset=utf-8", page(tiles).encode())
            elif path in ("/journeys", "/journeys.html"):              # the long trips page that was: its trips are on the main page now
                q = parse_qs(self.path.split("?", 1)[1]) if "?" in self.path else {}
                self.send_response(301)
                self.send_header("Location", "./" + ("?trip=" + quote(q["id"][0]) if q.get("id") else ""))
                self.send_header("Content-Length", "0")
                self.end_headers()
            elif path == "/api/predict":
                code, res = predict(parse_qs(self.path.split("?", 1)[1]) if "?" in self.path else {})
                if code == 200:
                    self._send(200, "application/json", json.dumps(res).encode())
                else:
                    self._send(code, "text/plain; charset=utf-8", (res + "\n").encode())
            elif path == "/api/shots":
                self._send(200, "application/json", json.dumps(shots(data_dir)).encode())
            elif path == "/api/shots.zip":               # ?names=a.png,b.png: those screenshots in one zip
                names = shot_names((parse_qs(self.path.split("?", 1)[1]) if "?" in self.path else {}).get("names", [""])[0])
                if names is None:
                    self._send(400, "text/plain", b"names: screenshot file names, comma-separated\n")
                    return
                body, missing = shots_zip(data_dir, names)
                if len(missing) == len(names):
                    self._send(404, "text/plain", b"no such screenshots\n")
                    return
                days = sorted(n[5:13] for n in names if n not in missing)
                self._send(200, "application/zip", body, "screenshots-%s%s.zip" % (days[0], "" if days[0] == days[-1] else "-" + days[-1]))
            elif path.startswith("/shots/") and SHOT_NAME.match(path[7:]):   # only names the receiver could have stored: no path tricks
                try:
                    with open(os.path.join(data_dir, "screenshot", path[7:]), "rb") as f:
                        body = f.read()
                except OSError:
                    self._send(404, "text/plain", b"no such screenshot\n")
                    return
                self._send(200, "image/png", body)
            elif path == "/api/lv":                      # ?days=7 (0 = all): the 12 V history
                try:
                    days = float((parse_qs(self.path.split("?", 1)[1]) if "?" in self.path else {}).get("days", ["7"])[0])
                except ValueError:
                    days = -1
                if not 0 <= days <= 3660:
                    self._send(400, "text/plain", b"days: 0 (all) to 3660\n")
                    return
                self._send(200, "application/json", json.dumps(lv_history(data_dir, days)).encode())
            elif path == "/api/records":
                self._send(200, "application/json", json.dumps(load(data_dir)).encode())
            elif path == "/api/settings":
                self._send(200, "application/json", json.dumps({"base_home": journeys.num(journeys.load_overrides(data_dir).get("base_home")) or 1}).encode())
            elif path == "/api/trips":
                self._send(200, "application/json", json.dumps([journeys.summary(j) for j in everything()]).encode())
            elif path == "/api/trip":
                want = (parse_qs(self.path.split("?", 1)[1]) if "?" in self.path else {}).get("id", [""])[0]
                j = next((j for j in everything() if j["kind"] == "trip" and j["id"] == want), None)
                if j:
                    self._send(200, "application/json", json.dumps(j).encode())
                else:
                    self._send(404, "text/plain", b"no such trip\n")
            else:
                self._send(404, "text/plain", b"not found\n")

        def do_POST(self):
            # The only writes: the sample trip (<data>/sample/ only), and a charge's cost or the base home in <data>/journeys.json. A custom header is
            # required: a page on another site cannot send one without the browser asking this server first (which it does not answer), so only this
            # dashboard's own pages can do these.
            path = self.path.split("?", 1)[0]
            try:                                         # read the (small) body first, even to refuse: closing with it unread can reset the connection (Windows)
                raw = self.rfile.read(max(0, min(int(self.headers.get("Content-Length") or 0), 64000)))   # room for a delete of many screenshots
            except ValueError:
                raw = b""
            if path not in ("/api/sample", "/api/charge", "/api/settings", "/api/shot-delete") or self.headers.get("X-Dashboard") != "1":
                self._send(403, "text/plain", b"refused\n")
                return
            try:
                body = json.loads(raw or b"{}")
            except ValueError:
                body = {}
            if not isinstance(body, dict):
                body = {}
            if path == "/api/shot-delete":               # {"name": one} or {"names": [several]}; nothing is deleted when any name is not a screenshot's
                one = "names" not in body
                names = shot_names([body.get("name")] if one else body.get("names"))
                if names is None:
                    self._send(400, "text/plain", b"name: a screenshot's file name, or names: a list of them\n")
                    return
                deleted, missing = [], []
                for n in names:
                    try:
                        os.remove(os.path.join(data_dir, "screenshot", n))
                        deleted.append(n)
                    except OSError:
                        missing.append(n)
                if one and missing:
                    self._send(404, "text/plain", b"no such screenshot\n")
                    return
                self._send(200, "application/json", json.dumps({"ok": True, "deleted": deleted, "missing": missing}).encode())
                return
            if path != "/api/sample":
                self._edit(path, body)
                return
            action = body.get("action")
            if action == "add":
                journeys.add_sample(data_dir, time.time())
                self._send(200, "application/json", b'{"ok": true}')
            elif action == "remove":
                self._send(200, "application/json", json.dumps({"ok": True, "removed": journeys.remove_sample(data_dir)}).encode())
            else:
                self._send(400, "text/plain", b"action: add or remove\n")

        def _edit(self, path, body):
            def money(v):                                     # null clears; else a number from 0 to 10000
                if v is None:
                    return None
                if isinstance(v, bool) or not isinstance(v, (int, float)) or not 0 <= v <= 10000:
                    raise ValueError("not an amount")
                return float(v)
            try:
                with EDIT_LOCK:
                    if path == "/api/charge":
                        cid = body.get("id")
                        if not isinstance(cid, str) or not any(r.get("id") == cid and r.get("kind") == "charge" for r in load(data_dir)):
                            self._send(404, "text/plain", b"no such charge\n")
                            return
                        journeys.set_charge_price(data_dir, cid, money(body.get("cost")), money(body.get("price_kwh")), money(body.get("kwh_billed")))
                    else:
                        n = body.get("base_home")
                        if isinstance(n, bool) or not isinstance(n, int) or not 1 <= n <= 9:
                            raise ValueError("base_home: 1 to 9")
                        journeys.set_base_home(data_dir, n)
            except ValueError as e:
                self._send(400, "text/plain", ("could not save: %s\n" % e).encode())
                return
            self._send(200, "application/json", b'{"ok": true}')

    return Handler


EDIT_LOCK = threading.Lock()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--data", default="./telemetry-data", help="the receiver's --data directory")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8098)
    ap.add_argument("--places", help="a GeoNames city list (cities15000.txt), to name the towns of trips; looked up locally")
    ap.add_argument("--map", help="osm: draw the trips' routes over OpenStreetMap (the browser downloads the map pictures, so the map server sees the area "
                                  "shown); or an https tile URL with {z}/{x}/{y}. Default: no map background, nothing downloaded")
    a = ap.parse_args()
    try:
        tiles = tile_url(a.map)
    except ValueError as e:
        sys.exit(str(e))
    if not os.path.isdir(a.data):
        sys.exit("no such directory: %s" % a.data)
    srv = ThreadingHTTPServer((a.host, a.port), make_handler(a.data, journeys.Places(a.places) if a.places else None, tiles))
    print("dashboard on http://%s:%d/ (reading %s)" % (a.host, a.port, os.path.abspath(a.data)), file=sys.stderr)
    srv.serve_forever()


if __name__ == "__main__":
    main()
