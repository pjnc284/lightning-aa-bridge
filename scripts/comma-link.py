#!/usr/bin/env python3
"""The comma 3X side of the comma link (src/obd/CommaLink.h).

The bridge runs this ON THE COMMA over SSH, with the program itself on stdin:

    ssh comma@<comma> 'cd /data/openpilot && PYTHONPATH=/data/openpilot exec nice -n 19 /usr/local/venv/bin/python -u -' < comma-link.py

so nothing is installed on the comma and nothing starts there by itself. It only LISTENS: it reads openpilot's `can` socket (the frames
pandad already receives on bus 0) and sends nothing to the truck. Once a second it prints one line on stdout, which SSH carries back to the
bridge. When the SSH session goes away, the next print fails and the program ends.

Line format (space separated key=value; a key is left out when its message has not been seen for 5 s):
    CL n=<frames this second> v=<pack V, mean> a=<pack A, mean, + = discharge> amin= amax= kw=<mean of V x A / 1000>
       soc=<displayed %> soc2=<pack %> kwh=<energy remaining> cst=<HV charger status code> cav=<charger input power available kW>
       dcmax=<DC current limit requested, A> tmin= tmax=<cell temperature C> mmin=<lowest module V> clt=<battery coolant C> cpu=<this program, % of one core>

Signal layouts: opendbc ford_lincoln_base_pt.dbc (0x7A voltage, 0x24B coolant, 0x24C pack SOC) and opendbc PR #4108 (the rest), each
checked there against the OBD PID it stands for. Checked on this truck 2026-12-31 against the bridge's own OBD readings (parked on, and on AC).
"""
import sys
import time

STALE_S = 5.0

# id -> [(key, start bit (DBC, Motorola), length, signed, scale, offset)]
SIGNALS = {
    0x7A:  [("v", 17, 10, False, 0.5, 0)],
    0x7B:  [("a", 4, 14, True, 0.1, 0)],
    0x24B: [("clt", 41, 8, False, 0.5, -60)],
    0x24C: [("soc2", 29, 14, False, 0.01, 0), ("soc", 55, 8, False, 0.5, 0), ("cst", 58, 3, False, 1, 0)],
    0x2EC: [("cav", 19, 12, False, 0.05, 0)],
    0x444: [("tmin", 15, 8, False, 1, -40), ("tmax", 23, 8, False, 1, -40), ("mmin", 30, 13, False, 0.001, 0)],
    0x449: [("dcmax", 23, 16, False, 0.025, 0)],
    0x458: [("kwh", 31, 12, False, 0.05, 0)],
}
ORDER = ["v", "a", "amin", "amax", "kw", "soc", "soc2", "kwh", "cst", "cav", "dcmax", "tmin", "tmax", "mmin", "clt"]
DIGITS = {"v": 1, "a": 2, "amin": 1, "amax": 1, "kw": 3, "soc": 1, "soc2": 2, "kwh": 2, "cst": 0, "cav": 2, "dcmax": 1,
          "tmin": 0, "tmax": 0, "mmin": 3, "clt": 1}


def signal(data, start, length, signed=False, scale=1.0, offset=0.0):
    """One DBC big-endian (Motorola) signal from up to 8 bytes."""
    raw = int.from_bytes(bytes(data).ljust(8, b"\0")[:8], "big")
    msb = (start // 8) * 8 + (7 - start % 8)
    v = (raw >> (64 - (msb + length))) & ((1 << length) - 1)
    if signed and v & (1 << (length - 1)):
        v -= 1 << length
    return v * scale + offset


class Second:
    """Collects one second of frames and turns them into a line."""

    def __init__(self):
        self.last = {}      # key -> (value, time seen)
        self.reset()

    def reset(self):
        self.n = 0
        self.vs, self.as_, self.kws = [], [], []

    def frame(self, t, addr, data):
        sigs = SIGNALS.get(addr)
        if sigs is None:
            return
        self.n += 1
        for key, *a in sigs:
            val = signal(data, *a)
            self.last[key] = (val, t)
            if key == "v":
                self.vs.append(val)
            elif key == "a":
                self.as_.append(val)
                v = self.last.get("v")
                if v is not None and t - v[1] < 1.0:
                    self.kws.append(v[0] * val / 1000.0)

    def line(self, now, cpu=None):
        out = {}
        for key, (val, t) in self.last.items():
            if now - t <= STALE_S:
                out[key] = val
        if self.vs:
            out["v"] = sum(self.vs) / len(self.vs)
        if self.as_:
            out["a"] = sum(self.as_) / len(self.as_)
            out["amin"], out["amax"] = min(self.as_), max(self.as_)
        if self.kws:
            out["kw"] = sum(self.kws) / len(self.kws)
        parts = ["CL", "n=%d" % self.n]
        for k in ORDER:
            if k in out:
                parts.append("%s=%.*f" % (k, DIGITS[k], out[k]))
        if cpu is not None:
            parts.append("cpu=%.1f" % cpu)
        self.reset()
        return " ".join(parts)


def main():
    import openpilot.cereal.messaging as messaging   # only on the comma; the tests import this file without it
    sock = messaging.sub_sock("can", conflate=False, timeout=100)
    sec = Second()
    wanted = set(SIGNALS)
    next_t = time.monotonic() + 1.0
    cpu0, wall0 = time.process_time(), time.monotonic()
    print("CL hello", flush=True)
    while True:
        msgs = messaging.drain_sock(sock, wait_for_one=True)
        t = time.monotonic()   # arrival time, in the clock staleness is judged in (logMonoTime may be CLOCK_BOOTTIME)
        for m in msgs:
            for c in m.can:
                if c.src == 0 and c.address in wanted:
                    sec.frame(t, c.address, c.dat)
        now = time.monotonic()
        if now >= next_t:
            cpu = 100.0 * (time.process_time() - cpu0) / max(1e-6, now - wall0)
            cpu0, wall0 = time.process_time(), now
            print(sec.line(now, cpu), flush=True)   # fails (BrokenPipeError) once the bridge's SSH session is gone
            next_t = max(next_t + 1.0, now + 0.5)


if __name__ == "__main__":
    try:
        main()
    except (BrokenPipeError, KeyboardInterrupt):
        sys.exit(0)
