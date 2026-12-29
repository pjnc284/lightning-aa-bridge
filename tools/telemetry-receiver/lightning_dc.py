"""How a 2022 F-150 Lightning (extended range) limits a DC fast charge: a Python port of the "Lightning fast charge simulator" page's model.js (run()),
used for the sample trip's charge curves. Standard library only. Keep it the same as that model: same constants, same 10-second steps.

run(start, end, pack, tmin=None, pin=None, out, cable, frozen=False, kw=None, amps=None, t0=0, boost0=0, chill0=0, a0=None)
    -> [{t (min), s (%), kw (into the pack), e (kWh), a, why, pack, pin, lim}]
  pack: the hottest module (C), tmin: the coldest (default pack - 1), pin: the charge port pins (default out + 9), out: outside (C),
  cable: "cooled", "uncooled", "cooled+adapter" (a Supercharger with the NACS adapter) or "uncooled+adapter"; kw / amps: the station's limits.
  lim (added here): the current the truck itself allows at that step (everything but the station and the pins), as kW.
  t0, boost0, chill0, a0 (added here): resume a charge already under way, for a prediction made during it: the seconds it has charged, the minutes of boost it
  has used and that the cold pack was the limit (progress() from its curve so far), and the amps now. t0 = 0: from the start, as the simulator does.
"""
import math

K = {"AH_PCT": 3.515, "VOLT": [331.2, 0.215, 0.008845, -4.539e-05, 0.0318], "MAX_A": 489, "BOOST_MIN": 7.4, "HOLD_A": 314, "HOLD_WARM_A": 350,
     "FALL": [[25, 4.0], [36, 2.1]], "FALL_N": 1.18, "RAMP": [[0, 0], [0.17, 110], [0.33, 230], [0.5, 420], [0.75, 488]], "LAG": {"pack": 0.2, "pin": 0.7},
     "LAG_UP": 0.4, "CURVE": [[59, 500], [60, 461], [61, 424], [62, 390], [63, 364], [64, 341], [65, 328], [66, 316], [67, 309], [68, 302], [80, 302]],
     "LEDGE": 80, "LEDGE_A": 120, "LEDGE_T": 20, "LEDGE_SLOPE": 1.85, "TOP": [[85, 200], [85.01, 136], [85.5, 132], [86, 126], [87, 118], [87.7, 112]],
     "TOP_SOC": 100, "HEAT": [4.2e-06, 3.55e-06], "COOL": [0.035, 0.0139], "PACK_C": 45.0, "PIN_C": 81.0,
     "PACK_A": [[0, 250], [1, 237], [2, 232], [3, 226], [4, 217], [5, 209], [6, 201], [8, 186], [10, 171], [12, 158], [14, 147], [16, 140], [18, 134], [20, 130], [24, 126]],
     "PACK_UP_A": 228, "PACK_UP": 75, "PACK_COOL": [28, 32], "COOLANT": [[5, 22], [12, 26], [27, 33.5], [36, 36.5]], "PIN_HEAT": 1.88e-05, "PIN_COOL": 0.087,
     "PIN_SOAK": [3.2, 12], "CABLE": {"cooled": [26, 0.85, 50], "uncooled": [42, 0.6, 66], "cooled+adapter": [32.5, 0.85, 60], "uncooled+adapter": [48.5, 0.6, 72]},
     "COLD_SOC": 65, "COLD_LO": 14, "COLD_HI": 20, "COLD_A": 135,
     "COLD_MID": [[0, 200], [10, 356], [14, 374], [15, 386], [16, 408], [17, 438], [18, 460], [19, 478], [20, 500]], "COLD_SHIFT": [[17, 2.5], [40, 0]],
     "COLD_MIX": [48, 65], "COLD_SPENT": 7.0, "COLD_FALL": 2.6, "HEATER": [4.2e-06, 0.03], "SHOULDER_A": 443, "SHOULDER": [[27, 5.6], [33, 3.5], [36, 2.8], [39, 1.0]],
     "DIP": 1.0, "HOLD_T": [33.8, 35.8], "PACK_UP_MIN": 8, "PACK_UP_MAX": 24, "AH_TOP": [[85, 3.515], [85.01, 3.43], [99, 3.43], [99.01, 7.8]],
     "STEPS": [[87.7, 89], [89.2, 71], [90.6, 56.5], [92.5, 44.5], [94.7, 35.3], [97.2, 27.3], [99, 20.5], [99.55, 16]]}


def at(T, x):
    if x <= T[0][0]:
        return T[0][1]
    for i in range(1, len(T)):
        if x <= T[i][0]:
            a, b = T[i - 1]
            c, d = T[i]
            return b + (d - b) * (x - a) / (c - a)
    return T[-1][1]


def clamp(x, a, b):
    return max(a, min(b, x))


def volts(s, a):
    V = K["VOLT"]
    return V[0] + s * (V[1] + s * (V[2] + s * V[3])) + V[4] * a


def cold_limit(s, tmin):
    """The amps that a cold pack takes (500 = no limit)."""
    if tmin >= K["COLD_HI"] or s >= K["LEDGE"]:
        return 500
    mid = at(K["COLD_MID"], tmin + at(K["COLD_SHIFT"], s))
    high = K["COLD_A"] + (302 - K["COLD_A"]) * max(0, tmin - K["COLD_LO"]) / (K["COLD_HI"] - K["COLD_LO"])
    return at([[K["COLD_MIX"][0], mid], [K["COLD_MIX"][1], min(mid, high)]], s)


def use(a, cold):
    top = K["MAX_A"] if cold >= 500 else min(K["MAX_A"], max(cold - 12, K["HOLD_A"] + 10))
    return clamp((a * a - K["HOLD_A"] ** 2) / (top ** 2 - K["HOLD_A"] ** 2), 0, 1)


def hold(t):
    return K["HOLD_A"] + (K["HOLD_WARM_A"] - K["HOLD_A"]) * clamp((t - K["HOLD_T"][0]) / (K["HOLD_T"][1] - K["HOLD_T"][0]), 0, 1)


def after_boost(f, hot, top, chill):
    """f minutes after the boost: a step down, the shoulder, then the fall to what the truck holds. chill = minutes that the cold pack was the limit."""
    w = min(1, chill / K["COLD_SPENT"])
    T = at(K["FALL"], hot)
    h = hold(hot)
    f1 = f - at(K["SHOULDER"], hot) * (1 - w)
    a = K["SHOULDER_A"] + (top - K["SHOULDER_A"]) * math.exp(-f / K["DIP"])
    if f1 <= 0:
        return a
    return min(a, h + (K["SHOULDER_A"] - h) * math.exp(-((f1 / (T * (1 - w) + min(K["COLD_FALL"], T) * w)) ** K["FALL_N"])))


def since(a, hot, top, chill):
    b, d = 0, 1e9
    for k in range(300):
        x = abs(after_boost(k / 10, hot, top, chill) - a) + k / 1000
        if x < d:
            d, b = x, k / 10
    return b


def soc_limit(s, tmin):
    if s >= K["LEDGE"]:
        st = [q for q in K["STEPS"] if s >= q[0]]
        cap = st[-1][1] if st else at(K["TOP"], s)
        return min(K["LEDGE_A"] + K["LEDGE_SLOPE"] * (clamp(tmin, 10, 35) - K["LEDGE_T"]), cap)
    return min(at(K["CURVE"], s), cold_limit(s, tmin))


def run(start, end, pack, out, cable="cooled+adapter", tmin=None, pin=None, frozen=False, kw=None, amps=None, t0=0, boost0=0, chill0=0, a0=None):
    s, tx = float(start), float(pack)
    tn = pack - 1 if tmin is None else tmin
    pin = out + 9 if pin is None else pin
    t, e, boost, chill, fall, hot, pk, prev, soak, up = 0, 0.0, 0.0, 0.0, None, 0.0, None, None, None, None
    if t0 > 0:                                                             # resumed: past the ramp, the boost used so far, at the current now
        t, boost, chill = int(t0 // 10 * 10), float(boost0), float(chill0)
        prev = a0
    t_end = t + 6 * 3600
    cl = min(30, max(out, 20))
    step = 10
    dt = step / 60
    C = K["CABLE"][cable]
    env0 = min(C[2], C[0] + C[1] * out)
    R = []
    if frozen:
        pin = min(pin, 30)
    hit = pin > K["PIN_C"] - 1.5
    while s < end and t < t_end:
        env = env0 - (17 * math.exp(-t / 600) if frozen else 0)
        if soak is None and pin >= K["PIN_C"] and cable.startswith("uncooled"):
            soak = 0
        if soak is not None:
            env -= K["PIN_SOAK"][0] * math.exp(-soak / K["PIN_SOAK"][1])
            soak += dt
        L = {"full": at(K["RAMP"], t / 60 + dt / 2) if t < 45 else K["MAX_A"]}
        if boost >= K["BOOST_MIN"]:
            if fall is None:
                hot = tx
                fall = 0 if prev is None or prev >= K["SHOULDER_A"] else since(prev, hot, K["MAX_A"], chill)
            L["boost"] = after_boost(fall, hot, K["MAX_A"], chill)
            fall += dt
        l = soc_limit(s, tn)
        L["ledge" if s >= K["LEDGE"] else "cold" if tn < K["COLD_HI"] and l < at(K["CURVE"], s) - 1 else "soc"] = l
        if tn < 18:
            cl += (36 - cl) * min(1, dt / 4)
        else:
            g = at(K["COOLANT"], out)
            cl += (g - cl) * min(1, dt / (4 if g < cl else 12))
        w = clamp((cl - 24) / 8, 0, 1)
        heater = tn < 18 and cl > tn
        hk = K["HEATER"][0] if heater else K["HEAT"][0] + (K["HEAT"][1] - K["HEAT"][0]) * w
        ck = K["HEATER"][1] if heater else K["COOL"][0] + (K["COOL"][1] - K["COOL"][0]) * w
        if pk is None and tx >= K["PACK_C"] - .1:
            pk = 0
        if pk is not None:
            p = K["PACK_UP_A"] if (s >= K["PACK_UP"] and pk >= K["PACK_UP_MIN"]) or pk >= K["PACK_UP_MAX"] else at(K["PACK_A"], pk)
            eq = math.sqrt(ck * max(0, K["PACK_C"] - cl) / hk)
            L["pack"] = p + max(0, eq - p) * clamp((K["PACK_COOL"][1] - cl) / (K["PACK_COOL"][1] - K["PACK_COOL"][0]), 0, 1)
            pk += dt
        hit = hit or pin >= K["PIN_C"]
        if hit and pin > K["PIN_C"] - 1.5:
            L["pin"] = max(100, math.sqrt(max(0, K["PIN_COOL"] * (K["PIN_C"] - env) / K["PIN_HEAT"])) * (1 - max(0, pin - K["PIN_C"]) * .05))
        if amps:
            L["station"] = amps
        if kw:
            L["station"] = min(L.get("station", 1e9), kw * 1000 / volts(s, 300))
        why = "full"
        for k in L:
            if L[k] < L[why]:
                why = k
        a = L[why]
        if prev is not None and t >= 45:
            lag = K["LAG_UP"] if a > prev else K["LAG"].get(why, 0)
            if lag:
                a += (prev - a) * math.exp(-dt / lag)
        prev = a
        own = min(v for k, v in L.items() if k not in ("station", "pin"))
        kw_ = a * volts(s, a) / 1000
        R.append({"t": t / 60, "s": s, "kw": kw_, "e": e, "a": a, "why": why, "pack": tx, "pin": pin, "lim": own * volts(s, own) / 1000})
        t += step
        s += a * dt / 60 / at(K["AH_TOP"], s)
        e += kw_ * dt / 60
        boost += use(a, cold_limit(s, tn)) * dt
        if why == "cold" and boost < K["BOOST_MIN"]:
            chill += dt
        tx = min(K["PACK_C"], tx + (hk * a * a + ck * (cl - tx)) * dt)
        tn += .92 * (hk * a * a + ck * (cl - tn)) * dt
        pin += (K["PIN_HEAT"] * a * a + K["PIN_COOL"] * (env - pin)) * dt
    if R:
        z = dict(R[-1])
        z.update(t=t / 60, s=min(s, end), e=e, pack=tx, pin=pin)
        R.append(z)
    return R


def amps_of(kw, s):
    """The pack current (A) that puts kw into the pack at s % (the model's own volts)."""
    a = kw * 1000 / volts(s, 300)
    for _ in range(3):
        a = kw * 1000 / volts(s, a)
    return a


def progress(points, tmin):
    """How far a charge under way has got, from its curve so far: points = [(minutes since it began charging, battery %, kW into the pack)], oldest first;
    tmin: the coldest module (C). Returns (boost, chill): the minutes of boost it has used and the minutes the cold pack was the limit while boosting."""
    boost = chill = 0.0
    for i in range(1, len(points)):
        t0_, s0, k0 = points[i - 1]
        t1, s1, k1 = points[i]
        dt = t1 - t0_
        if dt <= 0 or dt > 3:                                              # a gap (the truck quiet): not counted
            continue
        a = amps_of((k0 + k1) / 2, (s0 + s1) / 2)
        boost += use(a, cold_limit(s1, tmin)) * dt
        if boost < K["BOOST_MIN"] and tmin < K["COLD_HI"] and soc_limit(s1, tmin) < at(K["CURVE"], s1) - 1 and a >= soc_limit(s1, tmin) - 15:
            chill += dt
    return boost, chill
