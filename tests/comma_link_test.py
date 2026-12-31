#!/usr/bin/env python3
"""The comma side of the comma link (scripts/comma-link.py), replayed over two raw captures taken on the truck 2026-12-31:
parked with the truck on, and the start of an AC charge. Run: python3 tests/comma_link_test.py"""
import gzip
import importlib.util
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("comma_link", os.path.join(HERE, "..", "scripts", "comma-link.py"))
cl = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cl)

fails = 0


def chk(cond, msg):
    global fails
    print(("ok:   " if cond else "FAIL: ") + msg)
    if not cond:
        fails += 1


def near(a, b, tol):
    return a is not None and abs(a - b) <= tol


def replay(name):
    """Frames grouped into seconds the way main() does, by their capture time. Returns the parsed lines."""
    frames = []
    with gzip.open(os.path.join(HERE, "data", "comma", name), "rt") as f:
        for ln in f:
            r = json.loads(ln)
            frames.append((r["t"], r["id"], bytes.fromhex(r["d"])))
    sec, lines, t_next = cl.Second(), [], frames[0][0] + 1.0
    for t, addr, data in frames:
        while t >= t_next:
            lines.append(sec.line(t_next))
            t_next += 1.0
        sec.frame(t, addr, data)
    lines.append(sec.line(t_next))
    return [parse(x) for x in lines]


def parse(line):
    parts = line.split()
    assert parts[0] == "CL", line
    return {k: float(v) for k, v in (p.split("=", 1) for p in parts[1:])}


# signal decoding
chk(cl.signal(bytes.fromhex("8005cb3800000000"), 4, 14, True, 0.1) == 1.1, "current: 8005cb38.. is +1.1 A (parked, from 0x7B)")
chk(near(cl.signal(bytes.fromhex("bfff800000000000"), 4, 14, True, 0.1), -0.1, 1e-9), "current: all ones but the low bit is -0.1 A (signed)")
chk(cl.signal(b"\x00" * 8, 4, 14, True, 0.1) == 0, "current: zero")
chk(cl.signal(bytes.fromhex("00"), 4, 14, True, 0.1) == 0, "a short frame is padded, not an error")

# a frame of an unwanted id is ignored
s = cl.Second(); s.frame(0.0, 0x123, b"\xff" * 8)
chk(s.line(0.5) == "CL n=0", "an id that is not decoded adds nothing")

# parked, truck on (the bridge's OBD at 11:11:10: kW 0.4, V 359, A 1.0, soc 56.0, kWh 62.9, tpack 3C)
p = replay("parked-on-2026-12-31.jsonl.gz")
chk(115 <= len(p) <= 125, "parked: about 120 lines from 2 minutes (%d)" % len(p))
mid = p[60]
chk(near(mid.get("v"), 359, 1), "parked: pack voltage 359 V (%s)" % mid.get("v"))
chk(near(mid.get("a"), 1.0, 0.2), "parked: pack current 1.0 A (%s)" % mid.get("a"))
chk(near(mid.get("kw"), 0.35, 0.08), "parked: 0.35 kW out (%s)" % mid.get("kw"))
chk(mid.get("soc") == 56.0 and near(mid.get("kwh"), 62.85, 0.06), "parked: 56.0 %% displayed, 62.85 kWh (%s, %s)" % (mid.get("soc"), mid.get("kwh")))
chk(mid.get("cst") == 0 and mid.get("cav") == 0, "parked: charger status 0, no charger power available")
chk(mid.get("tmin") == 3 and mid.get("tmax") == 5 and near(mid.get("mmin"), 3.742, 0.003), "parked: cells 3..5 C, lowest module 3.742 V")
chk(220 <= mid.get("n") <= 260, "parked: ~240 decoded frames a second (0x7A, 0x7B at 100/s) (%s)" % mid.get("n"))
chk(all("v" in x and "kwh" in x for x in p[1:-1]), "parked: every full second has the voltage and the energy")

# the start of an AC charge (bridge: kW -6.9 A -19.3 at 11:15:11, kW -8.0 A -22.2 at 11:16:12; chg 5 thm 15)
c = replay("ac-charging-2026-12-31.jsonl.gz")
chk(c[0]["a"] > -12 and c[-2]["a"] < -22, "charging: the current ramps from %.1f A to %.1f A (into the pack)" % (c[0]["a"], c[-2]["a"]))
chk(near(c[-2]["kw"], -8.2, 0.3), "charging: about 8.2 kW in at the end (%s)" % c[-2]["kw"])
chk(all(x.get("cst") == 3 for x in c[:-1]), "charging: charger status 3 throughout")
chk(near(c[-2].get("cav"), 16.6, 0.3), "charging: 16.6 kW of charger power available (%s)" % c[-2].get("cav"))
chk(c[-2]["kwh"] > c[0]["kwh"], "charging: energy remaining rises (%s -> %s)" % (c[0]["kwh"], c[-2]["kwh"]))
chk(c[-2]["clt"] > c[0]["clt"] + 5, "charging: the coolant warms (%s -> %s C): the pack is being heated" % (c[0]["clt"], c[-2]["clt"]))
chk(c[-2]["amin"] <= c[-2]["a"] <= c[-2]["amax"], "charging: min <= mean <= max")

# staleness: a message unseen for over 5 s is left out of the line
s = cl.Second()
s.frame(100.0, 0x458, bytes.fromhex("0000000004ea0000"))
chk("kwh" in parse(s.line(104.0)), "fresh: energy kept 4 s on")
chk("kwh" not in parse(s.line(106.0)), "stale: energy left out after 6 s")
chk("v" not in parse(s.line(106.0)), "nothing seen: no voltage key at all")

print("COMMA LINK ALL PASSED" if fails == 0 else "%d FAILED" % fails)
sys.exit(1 if fails else 0)
