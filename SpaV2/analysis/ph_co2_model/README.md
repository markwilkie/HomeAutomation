# Spa pH: CO2-loss model

Fits Wojtowicz's measured CO2-loss rate law (second order in excess CO2) in a carbonate + borate chemistry model at 102 °F to this tub's pH history. Findings, open questions and the plan are in [../../PLAN.md](../../PLAN.md) §5.

| File | What it does |
|---|---|
| `fetch_history.sh` | Pulls HA history from wyse into `hall.json` (token stays on wyse) |
| `runs.py` | `hall.json` → `runs.json`: median pH of the last 10 min of each pump run ≥ 40 min |
| `runs.json` | Run-end readings 11-26 → 12-05 (kept because HA purges after ~10 days) |
| `model_lib.py` | Chemistry constants (Plummer–Busenberg, borate pKa), speciation, `simulate()`, data loading |
| `co2model.py` | Fits k per stretch (A, B pre-borate from PLAN.md; C post-borate) at TA 80/100/120; equilibrium table; forecasts |
| `resid.py` | Residuals by time of day, chlorinator on/off, effect of added CO2 or acid |

Run from this folder (needs `numpy`, `scipy`): `python co2model.py`, `python resid.py`.

TA is 80 from a drop test (2026-12-09). Assumptions still to replace with measurements: borate (fitted, ~13–15 ppm boron at TA 80), CO2 above the water = outdoor air (420 ppm), ionic strength 0.04. Once a borate reading exists, fix it in `co2model.py` / `resid.py` and refit k alone.
