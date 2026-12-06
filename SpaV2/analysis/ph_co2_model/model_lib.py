"""Carbonate + borate chemistry at 102 F and Wojtowicz second-order CO2-loss kinetics. See README.md."""
import json, math, datetime as dt, numpy as np
from scipy.optimize import brentq, least_squares
T=273.15+38.9; lT=math.log10(T)
logK1=-356.3094-0.06091964*T+21834.37/T+126.8339*lT-1684915/T**2
logK2=-107.8871-0.03252849*T+5151.79/T+38.92561*lT-563713.9/T**2
logKH=108.3865+0.01985076*T-6919.53/T-40.45154*lT+669365/T**2
pKB=2291.90/T+0.01756*T-3.6850
logKw=-(4470.99/T-6.0875+0.01706*T)
I=0.04; A=0.53; g1=10**(-A*(math.sqrt(I)/(1+math.sqrt(I))-0.3*I)); g2=g1**4
K1=10**logK1/g1; K2=10**logK2*g1/g2; KB=10**-pKB/g1; Kw=10**logKw/g1; KH=10**logKH
print(f"39C: pK1 {-logK1:.3f} pK2 {-logK2:.3f} logKH {logKH:.3f} pKB {pKB:.3f}  (conditional pK1' {-math.log10(K1):.2f} pKB' {-math.log10(KB):.2f})")
def spec(pH,DIC,Bt):
    h=10**-pH; d=h*h+K1*h+K1*K2
    co2=DIC*h*h/d; hco3=DIC*K1*h/d; co3=DIC*K1*K2/d; b=Bt*KB/(KB+h)
    return co2,hco3,co3,b,Kw/h-h
def TA_of(pH,DIC,Bt):
    co2,hco3,co3,b,w=spec(pH,DIC,Bt); return hco3+2*co3+b+w
def pH_of(TA,DIC,Bt): return brentq(lambda p:TA_of(p,DIC,Bt)-TA,4,11)
def DIC_of(pH,TA,Bt):
    h=10**-pH; d=h*h+K1*h+K1*K2; b=Bt*KB/(KB+h); w=Kw/h-h
    return (TA-b-w)/((K1*h+2*K1*K2)/d)
ppm=lambda m:m*44010  # mol/L CO2 -> ppm
def eqpH(TA,Bt,pco2):
    co2eq=KH*pco2; return brentq(lambda p:DIC_of(p,TA,Bt)*(10**(-2*p))/(10**(-2*p)+K1*10**-p+K1*K2)-co2eq,6,10)
def simulate(pH0,TA,Bt,k,pco2,times):
    DIC=DIC_of(pH0,TA,Bt); co2eq=ppm(KH*pco2); out=[pH0]; t=times[0]; i=1; dtd=1/1440
    while i<len(times):
        p=pH_of(TA,DIC,Bt); co2=ppm(spec(p,DIC,Bt)[0]); ex=max(co2-co2eq,0)
        DIC-=k*ex*ex*dtd/44010
        t+=dtd
        if t>=times[i]: out.append(pH_of(TA,DIC,Bt)); i+=1
    return np.array(out)
R=json.load(open('runs.json'))
t0=dt.datetime(2026,11,22,16,45,tzinfo=dt.timezone(dt.timedelta(hours=-8)))
day=lambda s:(dt.datetime.fromisoformat(s)-t0).total_seconds()/86400
C=[(day(b),v) for b,L,v,T in R if '2026-11-26T14'<=b<'2026-12-05T08']
tc=np.array([c[0] for c in C]); yc=np.array([c[1] for c in C])
# segment A (no borate): 11-22 16:45 6.56 -> 11-23 17:00 7.43 -> 11-25 ~20:00 7.93 (PLAN.md)
A_t=np.array([0,day('2026-11-23T17:00:00-08:00'),day('2026-11-25T20:00:00-08:00')]); A_y=np.array([6.56,7.43,7.93])
B_t=np.array([day('2026-11-25T20:45:00-08:00'),day('2026-11-26T05:14:00-08:00')]); B_y=np.array([7.0,7.31])
