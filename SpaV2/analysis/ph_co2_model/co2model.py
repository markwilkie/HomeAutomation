"""Fit the CO2-loss model to the run-end pH history and print forecasts. See README.md."""
from model_lib import *
# equilibrium pH table
print('equilibrium pH with air (420 ppm CO2) at 102F:')
for ta in (60,80,100,120,150):
    print('  TA',ta,'->',round(eqpH(ta/50000,0,4.2e-4),2), ' with 50 ppm B:',round(eqpH(ta/50000,50/10811,4.2e-4),2), ' headspace 2000 ppm CO2:',round(eqpH(ta/50000,0,2e-3),2))
R=json.load(open('runs.json'))
t0=dt.datetime(2026,11,22,16,45,tzinfo=dt.timezone(dt.timedelta(hours=-8)))
day=lambda s:(dt.datetime.fromisoformat(s)-t0).total_seconds()/86400
C=[(day(b),v) for b,L,v,T in R if '2026-11-26T14'<=b<'2026-12-05T08']
tc=np.array([c[0] for c in C]); yc=np.array([c[1] for c in C])
# segment A (no borate): 11-22 16:45 6.56 -> 11-23 17:00 7.43 -> 11-25 ~20:00 7.93 (PLAN.md)
A_t=np.array([0,day('2026-11-23T17:00:00-08:00'),day('2026-11-25T20:00:00-08:00')]); A_y=np.array([6.56,7.43,7.93])
B_t=np.array([day('2026-11-25T20:45:00-08:00'),day('2026-11-26T05:14:00-08:00')]); B_y=np.array([7.0,7.31])
res={}
for TA in (80,100,120):
    ta=TA/50000
    # fit k on segment A alone (Bt=0, air)
    fA=least_squares(lambda x:(simulate(A_y[0],ta,0,10**x[0],4.2e-4,A_t)-A_y)[1:],[-1]); kA=10**fA.x[0]
    fB=least_squares(lambda x:(simulate(B_y[0],ta,0,10**x[0],4.2e-4,B_t)-B_y)[1:],[-1]); kB=10**fB.x[0]
    # segment C: fit Bt (ppm B) and k, air
    def rc(x): return simulate(yc[0],ta,x[1]/10811,10**x[0],4.2e-4,tc)-yc
    fC=least_squares(rc,[-1,30],bounds=([-4,0],[2,300])); kC=10**fC.x[0]; r=rc(fC.x)
    # C with k fixed to kA: best Bt
    fC2=least_squares(lambda x:simulate(yc[0],ta,x[0]/10811,kA,4.2e-4,tc)-yc,[30],bounds=([0],[1000])); r2=simulate(yc[0],ta,fC2.x[0]/10811,kA,4.2e-4,tc)-yc
    print(f"TA {TA}: k from A {kA:.3g}, from B {kB:.3g} (ppm*day)^-1 | C fit: k {kC:.3g}, B {fC.x[1]:.0f} ppm, rms {r.std():.3f} | C with k=kA: B {fC2.x[0]:.0f} ppm, rms {np.sqrt((r2**2).mean()):.3f}")
    res[TA]=(kA,kB,kC,fC.x[1])
# prediction from now with TA 100 fit
TA=80; kA,kB,kC,Bf=res[TA]; fut=np.array([0,7,14,30,60]); 
print(f'forecast from 7.95 (TA {TA}, fitted C):',np.round(simulate(7.95,TA/50000,Bf/10811,kC,4.2e-4,fut),2), 'eq',round(eqpH(TA/50000,Bf/10811,4.2e-4),2))
for ta in (50,70):
    print(f' if TA lowered to {ta} at pH 7.5:', np.round(simulate(7.5,ta/50000,Bf/10811,kC,4.2e-4,fut),2),'eq',round(eqpH(ta/50000,Bf/10811,4.2e-4),2))
