#!/usr/bin/env python3
"""aa-bridge-upload -- send the queued trip and charge records (trips.db) to the user's server. Separate from the bridge on purpose: the bridge has no network code,
the Pi is powered off with the truck at any moment, and an upload that fails must never touch Android Auto.

Runs from a systemd timer and from the NetworkManager dispatcher (when the USB Wi-Fi adapter connects). It does nothing unless ALL of these hold:
  * /etc/aa-bridge/telemetry.conf exists, has url= and token=, and does not say pause=1
  * the adapter (iface=, default wlan1) is connected to an SSID listed in ssids= (an allowlist: empty/missing means "never")
  * no Android Auto session is running (the phone is connected), unless upload_during_session=1
Per record (trips.db rows with up=0, oldest first): POST <url>/v1/ingest with Authorization: Bearer <token> and Idempotency-Key: <the record id>.
  2xx or 409 (already stored) -> up=1 (the GPS track stays: the truck screen's trip map needs it).  400 or 422 (the server says THIS document is bad) -> up=2 (kept, never retried) and carry on.
  Anything else (401, 404, 5xx, redirects, no network, TLS failure ...) -> keep every file and stop; the next timer run retries.
  A wrong URL or token therefore never strands data. TLS verification is never disabled, redirects are never followed (the token would go along).
The URL must be https:// (plain http only for 127.0.0.1/localhost/::1, for testing). The token is never logged.
Screenshots (the pill's camera button; the bridge writes shot-YYYYMMDD-HHMMSS.png into screenshot_dir of aa-bridge.conf, default /var/lib/aa-bridge/screenshots) go
after the records, through the same gates: POST <url>/v1/screenshot, Content-Type image/png, X-Name: <file name>. 2xx or 409 -> the file moves to uploaded/ (the newest
SHOTS_KEEP are kept there, older ones deleted); 400/413/415/422 -> rejected/ (kept, never retried); anything else stops, the next run retries. telemetry.conf screenshots=0
keeps them on the Pi.

"aa-bridge-upload live" is the position sender (run by aa-bridge-live.service, a loop): every 10 s it sends the rows of the `points` table (one position per 5 s, written by the
bridge only while telemetry.conf has live_url=) to a Traccar server using its OsmAnd protocol (an HTTP POST of id, lat, lon, timestamp, speed in knots, bearing, altitude, batt = the truck's battery %,
plus kwh as an attribute). Same gates as above (allowlisted SSID, https, pause=1, include_track=0), except that it also runs during a phone session: that is the point of it.
telemetry.conf: live_url= (the OsmAnd endpoint, https) and live_id= (the Traccar device identifier: the only secret that protocol has, keep it long and random).
The connection is kept open between positions (a new TLS handshake every 5 s costs mobile data) but never trusted: short timeouts, dropped after 30 s idle and whenever the
SSID changes (a handoff kills it silently), and a request that fails on a REUSED connection is retried once on a fresh one.
A row is deleted once the server answered 2xx; any other answer keeps it and stops (retry in 10 s). The Pi has no clock battery: only a wall time stored by the bridge is used
(it fills in the rows of the same boot once its clock has been set from the truck or NTP, TripStore::setClockAnchor); a row without one is kept and not sent. The same goes for trips and charges.
Tests redirect paths and nmcli: AA_TELEMETRY_CONF AA_MAIN_CONF AA_DB AA_STATUS_FILE AA_LOG AA_NMCLI (and AA_NOW, and AA_BOOT_ID for the live mode).
"""
import http.client, json, os, sqlite3, ssl, subprocess, sys, time, urllib.error, urllib.parse, urllib.request

CONF = os.environ.get("AA_TELEMETRY_CONF", "/etc/aa-bridge/telemetry.conf")
MAIN_CONF = os.environ.get("AA_MAIN_CONF", "/etc/aa-bridge/aa-bridge.conf")
HOLD_S = 14400
STATUS = os.environ.get("AA_STATUS_FILE", "/run/aa-bridge/status.json")
LOG = os.environ.get("AA_LOG", "/var/log/aa-bridge-upload.log")
NMCLI = os.environ.get("AA_NMCLI", "nmcli")
LOOPBACK = {"127.0.0.1", "localhost", "::1"}
SHOTS_KEEP = 50


def log(msg):
    try:
        with open(LOG, "a") as f:
            f.write("%s %s\n" % (time.strftime("%F %T"), msg))
    except OSError:
        pass


def readconf(path):
    out = {}
    try:
        for line in open(path):
            k, eq, v = line.strip().partition("=")
            if eq and not k.lstrip().startswith("#"):
                out.setdefault(k.strip(), v.strip())
    except OSError:
        pass
    return out


def nm(*args):
    try:
        return subprocess.run([NMCLI, *args], capture_output=True, text=True, timeout=10).stdout
    except (OSError, subprocess.SubprocessError):
        return ""


def current_ssid(iface):
    for line in nm("-t", "-f", "DEVICE,STATE,CONNECTION", "device").splitlines():
        dev, _, rest = line.partition(":")
        state, _, conn = rest.partition(":")
        if dev == iface:
            if state != "connected":
                return None
            out = nm("-g", "802-11-wireless.ssid", "connection", "show", conn.replace("\\:", ":").replace("\\\\", "\\")).splitlines()
            return out[0] if out else ""
    return None


def phone_connected():
    try:
        return json.load(open(STATUS)).get("phone") is True
    except (OSError, ValueError, AttributeError):
        return False


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *a, **k):
        return None


COMMON = ["coverage", "soc_start", "soc_end", "kwh_remaining_start", "kwh_remaining_end", "odo_start_km", "odo_end_km", "t_ext_start_c", "t_ext_end_c"]
HEALTH = ["t_pack_min_c", "t_ext_avg_c", "cell_v_min", "cell_delta_max_mv", "soc_spread_end", "lv_v_min",
          "t_max_start_c", "t_max_end_c", "kwh_heater", "heat_s", "cool_s", "kwh_cool",
          "cap_ah", "cap_spread_ah", "throughput_ah", "bal_s"]   # added later: older rows hold null; kwh_cool: the A/C compressor (estimated)
FIELDS = {"trip": COMMON + ["distance_km", "kwh_out", "kwh_regen", "max_kph", "t_pack_max_c", "track_points",
                            "t_pack_start_c", "t_pack_end_c", "moving_s", "fast_s", "kwh_stopped", "peak_kw", "peak_regen_kw",
                            "range_start_km", "range_end_km", "climb_m", "descent_m", "precond_s",
                            "session", "kwh_warmup", "warmup_s", "warmup_heater_kwh", "warmup_cool_kwh"] + HEALTH,   # session: 0 a drive, 1 parked with the truck on (never driven); warmup: the truck on and parked just before the drive
          "charge": COMMON + ["kwh_pack", "kwh_by_counter", "peak_kw", "avg_kw", "charge_s", "precond_s", "soc_target", "evse_v_avg", "evse_a_max", "t_pack_start_c", "t_pack_end_c",
                              "t_pack_max_c", "is_dc", "chargers", "kwh_wall", "evse_a_avg", "evse_offer_a", "target_reached_s", "taper_soc", "place", "place_n", "session", "lat", "lon",
                              "kwh_req", "kwh_dcdc", "pin_max_c"] + HEALTH}   # session: 0 charging, 1 plugged-in conditioning


def document(db, r, device, with_track):
    """The protocol-v1 JSON for one trips.db row. SI units; NULL (unknown) stays null, never a made-up number."""
    cols = r.keys()
    data = {k: r[k] for k in FIELDS[r["kind"]] if k in cols}       # a database not yet migrated by the bridge lacks the newer columns
    if not with_track:                                             # a charge's position goes with the tracks: not sent with include_track=0
        data.pop("lat", None); data.pop("lon", None)
    for k in ("lat", "lon"):
        if data.get(k) is not None:
            data[k] = round(data[k], 5)
    if r["kind"] == "trip" and with_track:
        pts = db.execute("SELECT t_s,lat,lon,alt_m,kph,heading FROM track WHERE seq=? ORDER BY i", (r["seq"],)).fetchall()
        if pts:
            data["track"] = {"columns": ["t_s", "lat", "lon", "alt_m", "kph", "heading"],
                             "points": [[p[0], round(p[1], 7), round(p[2], 7), round(p[3], 1), round(p[4], 1), round(p[5])] for p in pts]}
    # a charge's curve, a trip's profile (no position: sent whatever include_track says, except the GPS altitude, which is left out with include_track=0).
    # kw: a charge + = into the pack; a trip + = drawn from it, - = regen. kwh: into the pack / net used so far. A database from before the profile lacks the later columns.
    cur = None
    for cols in (["t_s", "kw", "soc", "kwh", "est", "kph", "alt_m", "t_ext_c", "heater_kw", "heat_f", "cool_f", "t_pack_c", "pin_c", "lim_kw", "ac_kw", "lv_v"],
                 ["t_s", "kw", "soc", "kwh", "est", "kph", "alt_m", "t_ext_c", "heater_kw", "heat_f", "cool_f", "t_pack_c", "pin_c", "lim_kw", "ac_kw"],
                 ["t_s", "kw", "soc", "kwh", "est", "kph", "alt_m", "t_ext_c", "heater_kw", "heat_f", "cool_f", "t_pack_c", "pin_c", "lim_kw"],
                 ["t_s", "kw", "soc", "kwh", "est", "kph", "alt_m", "t_ext_c", "heater_kw", "heat_f", "cool_f", "t_pack_c"],
                 ["t_s", "kw", "soc", "kwh", "est", "kph", "alt_m", "t_ext_c", "heater_kw", "heat_f", "cool_f"], ["t_s", "kw", "soc", "kwh", "est", "kph", "alt_m", "t_ext_c", "heater_kw"],
                 ["t_s", "kw", "soc", "kwh", "est"]):
        try:
            pts = db.execute("SELECT %s FROM curve WHERE seq=? ORDER BY i" % ",".join(cols), (r["seq"],)).fetchall()
            cur = cols
            break
        except sqlite3.OperationalError:
            pts = []
    if pts:
        nd = {"kw": 2, "soc": 1, "kwh": 3, "kph": 1, "alt_m": 1, "t_ext_c": 1, "heater_kw": 2, "heat_f": 2, "cool_f": 2, "t_pack_c": 1, "pin_c": 1, "lim_kw": 1, "ac_kw": 2, "lv_v": 2}
        keep = [i for i, c in enumerate(cur) if not (c == "alt_m" and not with_track) and not (r["kind"] == "charge" and c in ("kph", "alt_m"))
                and (i < 5 or any(p[i] is not None for p in pts))]           # a later column with nothing in it is left out (a charge's curve reads as before)
        data["curve"] = {"columns": [cur[i] for i in keep],
                         "points": [[p[i] if p[i] is None or cur[i] not in nd else round(p[i], nd[cur[i]]) for i in keep] for p in pts]}
    return {"v": 1, "id": r["id"], "kind": r["kind"], "device": device, "boot_id": r["boot_id"], "seq": r["seq"], "units": "si",
            "start_mono_s": r["start_mono_ms"] // 1000, "duration_s": round((r["end_mono_ms"] - r["start_mono_ms"]) / 1000),
            "wall_start": r["wall_start"], "wall_end": r["wall_end"], "wall_est": bool(r["wall_est"]), "truncated": bool(r["flags"] & 2),
            "sign_suspect": bool(r["flags"] & 1), "flags": r["flags"], "end_reason": r["end_reason"], "data": data}


LV_BATCH = 2000                    # 12 V history rows per document (about a week of the Pi being up)


def lv_batches(db, device):
    """The 12 V history not yet sent, dated rows only (a boot whose clock was never set stays queued), as documents of kind "lv": (doc, [seq, ...])."""
    if db is None or not db.execute("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'lv'").fetchone():
        return []
    rows = db.execute("SELECT seq, wall_s, v, a, soc, src FROM lv WHERE up = 0 AND wall_s IS NOT NULL ORDER BY seq LIMIT ?", (LV_BATCH * 20,)).fetchall()
    out = []
    for i in range(0, len(rows), LV_BATCH):
        b = rows[i:i + LV_BATCH]
        out.append(({"v": 1, "id": "lv-%d-%d-%d" % (b[0]["wall_s"], b[0]["seq"], b[-1]["seq"]), "kind": "lv", "device": device, "units": "si",
                     "wall_start": b[0]["wall_s"], "wall_end": b[-1]["wall_s"], "columns": ["wall_s", "v", "a", "soc", "src"],
                     "points": [[r["wall_s"], r["v"], r["a"], r["soc"], r["src"]] for r in b]}, [r["seq"] for r in b]))
    return out


def send(opener, url, token, doc):
    """Returns the HTTP status, or None when there was no answer (network, TLS, timeout)."""
    req = urllib.request.Request(url + "/v1/ingest", data=json.dumps(doc).encode(), method="POST", headers={
        "Authorization": "Bearer " + token, "Idempotency-Key": doc["id"], "Content-Type": "application/json"})
    try:
        with opener.open(req, timeout=30) as r:
            return r.status
    except urllib.error.HTTPError as e:
        return e.code
    except (urllib.error.URLError, OSError, ValueError) as e:       # the exception text has no token: the URL is not logged with headers
        log("no answer: %s" % getattr(e, "reason", e))
        return None


def send_shot(opener, url, token, path):
    """Returns the HTTP status, or None when there was no answer."""
    with open(path, "rb") as f:
        body = f.read()
    req = urllib.request.Request(url + "/v1/screenshot", data=body, method="POST", headers={
        "Authorization": "Bearer " + token, "X-Name": os.path.basename(path), "Content-Type": "image/png"})
    try:
        with opener.open(req, timeout=60) as r:
            return r.status
    except urllib.error.HTTPError as e:
        return e.code
    except (urllib.error.URLError, OSError, ValueError) as e:
        log("no answer: %s" % getattr(e, "reason", e))
        return None


def shots_dir():
    return os.environ.get("AA_SHOTS") or readconf(MAIN_CONF).get("screenshot_dir") or "/var/lib/aa-bridge/screenshots"


def pending_shots(c):
    """The screenshots still to send, oldest first ([] when screenshots=0 or there are none)."""
    if c.get("screenshots") == "0":
        return []
    d = shots_dir()
    try:
        names = sorted(n for n in os.listdir(d) if n.startswith("shot-") and n.endswith(".png"))   # never the .part the bridge is still writing
    except OSError:
        return []
    return [os.path.join(d, n) for n in names if os.path.isfile(os.path.join(d, n))]


def file_away(path, sub, keep=None):
    """Move a sent (or refused) screenshot into <dir>/<sub>/; with keep, only the newest `keep` stay there."""
    d = os.path.join(os.path.dirname(path), sub)
    os.makedirs(d, exist_ok=True)
    os.replace(path, os.path.join(d, os.path.basename(path)))
    if keep is not None:
        old = sorted(n for n in os.listdir(d) if n.endswith(".png"))
        for n in old[:max(0, len(old) - keep)]:
            try:
                os.remove(os.path.join(d, n))
            except OSError:
                pass


def upload_shots(opener, url, token, shots):
    sent = bad = 0
    stopped = ""
    for p in shots:
        code = send_shot(opener, url, token, p)
        if code is not None and (200 <= code < 300 or code == 409):
            file_away(p, "uploaded", SHOTS_KEEP)
            sent += 1
        elif code in (400, 413, 415, 422):
            file_away(p, "rejected")
            bad += 1
            log("HTTP %d: rejected %s" % (code, os.path.basename(p)))
        else:
            stopped = "HTTP %d on %s" % (code, os.path.basename(p)) if code else "no answer"
            break
    log("screenshots: sent %d, rejected %d%s" % (sent, bad, ", stopped: " + stopped if stopped else ""))


def dbpath():
    return os.environ.get("AA_DB") or os.path.join(readconf(MAIN_CONF).get("trip_log_dir") or "/var/lib/aa-bridge", "trips.db")


def https_ok(url):
    u = urllib.parse.urlparse(url)
    return u.scheme == "https" or (u.scheme == "http" and u.hostname in LOOPBACK)


def wall_clock():
    return float(os.environ.get("AA_NOW") or time.time())


def boot_id():
    try:
        return os.environ.get("AA_BOOT_ID") or open("/proc/sys/kernel/random/boot_id").read().strip().replace("-", "")
    except OSError:
        return ""


_last = [""]


def once(msg):
    """Log a message only when it differs from the last one (the live loop runs every 10 s)."""
    if msg != _last[0]:
        _last[0] = msg
        log(msg)


class Link:
    """One kept-open connection to the live endpoint. Aggressive on purpose: a phone hotspot hands the Pi over between towers and the old socket then dies without a FIN."""
    TIMEOUT_S, IDLE_S = 8, 30

    def __init__(self):
        self.conn, self.key, self.used, self.ssid = None, None, 0.0, None

    def close(self):
        if self.conn:
            try:
                self.conn.close()
            except OSError:
                pass
        self.conn = None

    def post(self, url, cafile, body):
        """POST and return the HTTP status (redirects are never followed). Raises OSError / HTTPException when there is no answer."""
        u = urllib.parse.urlsplit(url)
        key = (u.scheme, u.hostname, u.port, cafile)
        if self.conn and (key != self.key or time.monotonic() - self.used > self.IDLE_S):
            self.close()
        path = (u.path or "/") + ("?" + u.query if u.query else "")
        for _ in range(2):
            fresh = self.conn is None
            if fresh:
                if u.scheme == "https":
                    self.conn = http.client.HTTPSConnection(u.hostname, u.port, timeout=self.TIMEOUT_S, context=ssl.create_default_context(cafile=cafile or None))
                else:                                                   # plain http only for loopback tests (https_ok)
                    self.conn = http.client.HTTPConnection(u.hostname, u.port, timeout=self.TIMEOUT_S)
                self.key = key
            try:
                self.conn.request("POST", path, body, {"Content-Type": "application/x-www-form-urlencoded"})
                resp = self.conn.getresponse()
                resp.read()
                self.used = time.monotonic()
                if resp.will_close:
                    self.close()
                return resp.status
            except (OSError, http.client.HTTPException):
                self.close()
                if fresh:
                    raise
                # a reused connection was dead (idle timeout, handoff): try again once on a new one; the worst case is a duplicate position, which Traccar tolerates
        raise OSError("unreachable")


link = Link()


def live_pass():
    c = readconf(CONF)
    if not os.path.exists(CONF) or c.get("pause") == "1" or c.get("include_track") == "0":
        return
    url, ident, ssids = c.get("live_url", ""), c.get("live_id", ""), [s.strip() for s in c.get("ssids", "").split(",") if s.strip()]
    if not url or not ident:
        return
    if not https_ok(url):
        return once("live: refusing a non-https live_url")
    if not ssids:
        return once("live: ssids= is empty: no network is allowed")
    dbfile = dbpath()
    if not os.path.exists(dbfile):
        return
    ssid = current_ssid(c.get("iface", "wlan1"))
    if ssid is None:
        return
    if ssid not in ssids:
        return once("live: connected to '%s', not in the allowlist: not sending" % ssid)
    if ssid != link.ssid:                                           # a different network (or the first pass): whatever socket there was is dead or wrong
        link.close(); link.ssid = ssid
    db = sqlite3.connect(dbfile, timeout=30)
    db.row_factory = sqlite3.Row
    # Only dated points are read: undated ones stay on the Pi, possibly for good (an earlier boot whose clock was never set), and must not use up the LIMIT.
    rows = db.execute("SELECT * FROM points WHERE wall_s IS NOT NULL ORDER BY seq LIMIT 200").fetchall()
    undated = db.execute("SELECT boot_id FROM points WHERE wall_s IS NULL ORDER BY seq DESC LIMIT 1").fetchone()
    if not rows and not undated:
        return
    done, stopped = [], ""
    if undated:
        stopped = "waiting for the clock" if undated["boot_id"] == boot_id() else "waiting for a clock anchor for an earlier boot"
    for r in rows:
        f = {"id": ident, "lat": "%.7f" % r["lat"], "lon": "%.7f" % r["lon"], "timestamp": str(int(r["wall_s"]))}
        for k, v, fmt in (("speed", None if r["kph"] is None else r["kph"] / 1.852, "%.1f"), ("bearing", r["bearing"], "%.0f"), ("altitude", r["alt_m"], "%.1f"),
                          ("batt", r["soc"], "%.1f"), ("kwh", r["kwh"], "%.2f")):
            if v is not None:
                f[k] = fmt % v
        try:
            code = link.post(url, c.get("cacert"), urllib.parse.urlencode(f).encode())
        except (OSError, http.client.HTTPException, ValueError) as e:
            stopped = "no answer: %s" % e; break
        if not 200 <= code < 300:
            stopped = "HTTP %d" % code; break
        done.append(r["seq"])
    if done:
        with db:
            db.executemany("DELETE FROM points WHERE seq = ?", [(q,) for q in done])
    if stopped:
        once("live: sent %d; %s" % (len(done), stopped))
    else:
        _last[0] = ""


def live(run_once):
    while True:
        try:
            live_pass()
        except (sqlite3.Error, OSError) as e:                       # a busy or missing database must not end the service
            once("live: %s" % e)
        if run_once:
            return
        time.sleep(10)


def main():
    if not os.path.exists(CONF):
        return                                                      # telemetry was never configured: stay silent
    c = readconf(CONF)
    if c.get("pause") == "1":
        return log("paused (pause=1)")
    url, token = c.get("url", "").rstrip("/"), c.get("token", "")
    if not url or not token:
        return log("telemetry.conf needs url= and token=")
    if not https_ok(url):
        return log("refusing to upload to a non-https url")
    ssids = [s.strip() for s in c.get("ssids", "").split(",") if s.strip()]
    if not ssids:
        return log("ssids= is empty: no network is allowed (set it to the home network name)")

    shots = pending_shots(c)
    dbfile = dbpath()
    db = None
    if os.path.exists(dbfile):                                      # connect() would create it
        db = sqlite3.connect(dbfile, timeout=30)
        db.row_factory = sqlite3.Row
    elif not shots:
        return
    # The newest record is held back until it can no longer be merged with the next one (the bridge folds a trip or charge that starts within trip_merge_gap_s of the
    # previous one into it, and the server keeps the first copy of an id): sent once a newer record exists, or it ended more than hold_s ago (telemetry.conf, default
    # 4 h = the bridge's default).
    try:
        hold = max(0, int(c.get("hold_s", HOLD_S)))
    except ValueError:
        hold = HOLD_S
    if "--now" in sys.argv:                                         # aa-bridge-close: the records were just closed by hand, send them without waiting
        hold = 0
    # Only dated records may be uploaded. Undated records remain queued until
    # the bridge reconstructs their timestamps using a saved clock anchor.
    # A newer undated record must not release the upload hold on an older one.
    rows = [] if db is None else db.execute(
        "SELECT * FROM records r "
        "WHERE up = 0 AND wall_end IS NOT NULL "
        "AND (EXISTS (SELECT 1 FROM records n "
        "             WHERE n.seq > r.seq AND n.wall_end IS NOT NULL) "
        "     OR wall_end + ? <= ?) "
        "ORDER BY seq",
        (hold, int(wall_clock()))
    ).fetchall()
    lvs = lv_batches(db, c.get("device", "aa-bridge"))
    if not rows and not shots and not lvs:
        return

    ssid = current_ssid(c.get("iface", "wlan1"))
    if ssid is None:
        return                                                      # adapter not connected
    if ssid not in ssids:
        return log("connected to '%s', not in the allowlist: not uploading" % ssid)
    if c.get("upload_during_session") != "1" and phone_connected():
        return                                                      # do not compete with a running Android Auto session

    ctx = ssl.create_default_context(cafile=c.get("cacert") or None)
    opener = urllib.request.build_opener(NoRedirect, urllib.request.HTTPSHandler(context=ctx))
    sent = bad = 0
    stopped = ""
    for r in rows:
        code = send(opener, url, token, document(db, r, c.get("device", "aa-bridge"), c.get("include_track") != "0"))
        if code is not None and (200 <= code < 300 or code == 409):
            up = 1
        elif code in (400, 422):
            up = 2
            log("HTTP %d: rejected %s" % (code, r["id"]))
        else:
            stopped = "HTTP %d on %s" % (code, r["id"]) if code else "no answer"
            break
        with db:                                                    # the status only: the GPS track stays for the trip's map on the truck screen (the bridge keeps it within a size cap)
            db.execute("UPDATE records SET up = ? WHERE seq = ?", (up, r["seq"]))
        sent, bad = sent + (up == 1), bad + (up == 2)
    if rows:
        log("sent %d, rejected %d%s" % (sent, bad, ", stopped: " + stopped if stopped else ""))
    n_lv = 0
    for doc, seqs in ([] if stopped else lvs):                    # the 12 V history, after the records
        code = send(opener, url, token, doc)
        if code is None or not (200 <= code < 300 or code in (409, 400, 422)):
            stopped = "HTTP %d on %s" % (code, doc["id"]) if code else "no answer"
            log("12 V history: stopped: " + stopped)
            break
        if code in (400, 422):
            log("HTTP %d: rejected %s (an older receiver without the 12 V history?)" % (code, doc["id"]))
            break                                                   # left queued: sent once the receiver takes it
        with db:
            db.executemany("UPDATE lv SET up = 1 WHERE seq = ?", [(q,) for q in seqs])
        n_lv += len(seqs)
    if n_lv:
        log("12 V history: sent %d readings" % n_lv)
    if shots and not stopped:                                       # the server did not answer the records: it will not answer these either
        upload_shots(opener, url, token, shots)


if __name__ == "__main__":
    if sys.argv[1:2] == ["live"]:
        live("--once" in sys.argv)
    else:
        main()
