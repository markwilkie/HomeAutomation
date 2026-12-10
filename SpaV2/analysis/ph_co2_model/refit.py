"""Refit after the 2026-12-09 3-point pH calibration (PLAN.md data log 7:16-7:46 pm).

1. Map old probe readings onto the new calibration, from the buffer readings taken just
   before calibrating (pH 7 buffer 6.775, pH 10 buffer 9.745, pH 4 buffer 3.81; buffers at
   room temperature taken as 7.02 / 10.05 / 4.00). Two drift assumptions: the whole error
   was there since the 11-20 calibration ("const"), or it grew linearly from 0 at 11-20 to
   the full value on 12-09 ("linear"). The data can't tell which; both are fitted.
2. Boron from today's three acid additions (sodium bisulfate weighed; drops don't depend on k).
3. k (CO2-loss rate constant) from the run-end history, boron fixed.
4. Forecasts from now.
Run from this folder: python refit.py  (needs runs.json and runs_dec.json)
"""
from model_lib import *

PST = dt.timezone(dt.timedelta(hours=-8))
T_CAL0 = dt.datetime(2026, 11, 20, 15, 39, tzinfo=PST)    # previous calibration (7/4 only)
T_CAL1 = dt.datetime(2026, 12, 9, 19, 21, tzinfo=PST)     # this one
B7, B10, B4 = 7.02, 10.05, 4.00                           # buffers at ~20-22 C
R7, R10, R4 = 6.775, 9.745, 3.81                          # probe readings before calibrating

def full_corr(old):
    if old >= R7: return B7 + (old - R7) * (B10 - B7) / (R10 - R7)
    return B7 - (R7 - old) * (B7 - B4) / (R7 - R4)

def corr(old, when, mode):
    f = 1.0 if mode == 'const' else min(max((when - T_CAL0) / (T_CAL1 - T_CAL0), 0), 1)
    return old + f * (full_corr(old) - old)

print(f"correction: old 7.00 -> {full_corr(7.0):.3f}, 7.76 -> {full_corr(7.76):.3f}, 8.00 -> {full_corr(8.0):.3f} "
      f"(base-side slope x{(B10-B7)/(R10-R7):.3f}, acid side x{(B7-B4)/(R7-R4):.3f})")

GAL = 250 * 3.78541
def bisulfate_ppm_ta(g):                                  # 92 % NaHSO4, ppm as CaCO3
    return g * 0.92 / 120.06 / GAL * 50000

# --- 2. boron from today's acid additions (all near the end of the 12-09 calibration window: f ~ 1)
steps = [  # grams, TA before (ppm), pH before, pH after, already on the new scale?
    (8.5, 80.0, 7.995, 7.88, False),    # 12:24 pm, probe 5-min means
    (7.0, None, 7.89, 7.765, False),    # 6:44 pm
    (10.6, None, 8.01, 7.755, True),    # 7:48 pm, after calibrating
]
ta = 80.0; S = []
for g, ta0, p0, p1, new in steps:
    if ta0: ta = ta0
    a = bisulfate_ppm_ta(g)
    q0, q1 = (p0, p1) if new else (full_corr(p0), full_corr(p1))
    S.append((ta, a, q0, q1)); ta -= a
TA_NOW = ta
def step_drop(Bppm, ta, a, q0):
    Bt = Bppm / 10811; D = DIC_of(q0, ta / 50000, Bt)
    return q0 - pH_of((ta - a) / 50000, D, Bt)
print("acid steps (corrected pH):")
for ta, a, q0, q1 in S:
    print(f"  TA {ta:.1f}, acid {a:.2f} ppm TA, pH {q0:.3f} -> {q1:.3f} (drop {q0-q1:.3f}); model drop at B 0/20/36/50/80: "
          + " / ".join(f"{step_drop(b, ta, a, q0):.3f}" for b in (0, 20, 36, 50, 80)))
fb = least_squares(lambda x: [step_drop(x[0], ta, a, q0) - (q0 - q1) for ta, a, q0, q1 in S], [36], bounds=([0], [300]))
B_FIT = fb.x[0]
print(f"boron fitted from the acid steps: {B_FIT:.0f} ppm (residuals {np.round(fb.fun, 3)}); TA now ~{TA_NOW:.1f}")

# --- 3. k from run-end history
Rd = json.load(open('runs_dec.json'))
ts = lambda s: dt.datetime.fromisoformat(s)
T0 = dt.datetime(2026, 11, 22, 16, 45, tzinfo=PST)
day = lambda t: (t - T0).total_seconds() / 86400

def stretches(mode):
    out = []
    # A, B: before the 11-26 borate (data log values); TA ~64 (80 less the Gentle Spa borax part)
    A = [('2026-11-22T16:45:00-08:00', 6.56), ('2026-11-23T17:00:00-08:00', 7.43), ('2026-11-25T20:00:00-08:00', 7.93)]
    B = [('2026-11-25T20:45:00-08:00', 7.0), ('2026-11-26T05:14:00-08:00', 7.31)]
    for name, pts in (('A', A), ('B', B)):
        out.append((name, 64.0, 0.0, np.array([day(ts(s)) for s, _ in pts]), np.array([corr(v, ts(s), mode) for s, v in pts])))
    # C: 11-26 2 pm -> 12-05 8 am (run ends); D: 12-06 10 am -> 12-09 10:29 am (after the 12-05 soak, before the 12-09 acid)
    for name, rows, lo, hi in (('C', R, '2026-11-26T14', '2026-12-05T08'), ('D', Rd, '2026-12-06T10', '2026-12-09T11')):
        sel = [(ts(b), v) for b, L, v, T in rows if lo <= b < hi]
        out.append((name, 80.0, B_FIT, np.array([day(t) for t, _ in sel]), np.array([corr(v, t, mode) for t, v in sel])))
    return out

def resid(k, st):
    r = []
    for name, ta, Bp, t, y in st:
        r.extend(simulate(y[0], ta / 50000, Bp / 10811, k, 4.2e-4, t)[1:] - y[1:])
    return np.array(r)

fits = {}
for mode in ('const', 'linear'):
    st = stretches(mode)
    f = least_squares(lambda x: resid(10 ** x[0], st), [-0.6]); k = 10 ** f.x[0]
    per = {}
    for s in st:
        fs = least_squares(lambda x: resid(10 ** x[0], [s]), [-0.6]); per[s[0]] = 10 ** fs.x[0]
    rms = {s[0]: float(np.sqrt(np.mean(resid(k, [s]) ** 2))) for s in st}
    fits[mode] = k
    print(f"{mode:6}: one k for A-D = {k:.3f} (ppm*day)^-1, rms {np.sqrt(np.mean(f.fun**2)):.3f} | per stretch k "
          + ", ".join(f"{n} {v:.3f}" for n, v in per.items()) + " | rms " + ", ".join(f"{n} {v:.3f}" for n, v in rms.items()))

# --- 4. forecasts from now (both drift assumptions)
fut = np.array([0, 1, 3, 7, 14, 30, 60])
for mode, k in fits.items():
    print(f"forecast ({mode}, k {k:.3f}, B {B_FIT:.0f}): days {list(fut)}")
    for ta, p0 in ((TA_NOW, 7.755), (60, 7.5), (50, 7.5)):
        sim = simulate(p0, ta / 50000, B_FIT / 10811, k, 4.2e-4, fut)
        print(f"  TA {ta:4.1f} from {p0}: {np.round(sim, 2)}  resting {eqpH(ta/50000, B_FIT/10811, 4.2e-4):.2f}"
              f"  reaches 7.8 in ~{np.interp(7.8, sim, fut) if sim[-1] > 7.8 > sim[0] else float('nan'):.1f} d,"
              f" 8.0 in ~{np.interp(8.0, sim, fut) if sim[-1] > 8.0 else float('nan'):.1f} d")
for ta in (TA_NOW, 60, 50):
    print(f"acid per 0.1 pH near 7.8-7.9 at TA {ta:.0f}, B {B_FIT:.0f}: "
          f"{0.1 / step_drop(B_FIT, ta, bisulfate_ppm_ta(10), 7.9) * 10:.1f} g sodium bisulfate (from 7.9)")
