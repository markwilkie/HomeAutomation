from model_lib import *
import collections
ta=80/50000; Bt=13/10811; k=0.267  # TA 80: drop test 2026-12-09; B and k: C fit at TA 80
rows=[x for x in R if '2026-11-26T14'<=x[0]<'2026-12-05T08']
m=simulate(yc[0],ta,Bt,k,4.2e-4,tc); r=yc-m
hrs=collections.defaultdict(list)
for x,rr in zip(rows,r): hrs[int(x[0][11:13])//3*3].append(rr)
print('residual by time of day:',{h:(round(float(np.mean(v)),3),len(v)) for h,v in sorted(hrs.items())})
z=sorted(zip(np.round(r,3),[x[0][5:16] for x in rows])); print('lowest',z[:5]); print('highest',z[-4:])
for p in (7.83,7.95): print('model rise/day from',p,':',round(simulate(p,ta,Bt,k,4.2e-4,np.array([0,1]))[1]-p,3))
g=[rr for x,rr in zip(rows,r) if '2026-11-28'<=x[0]<'2026-12-01T14']; n=[rr for x,rr in zip(rows,r) if '2026-12-01T14'<=x[0]<'2026-12-05T08']
print('mean resid while chlorinator cycling (11-28..12-01): %.3f n=%d | no cycles (12-01 pm..12-05): %.3f n=%d'%(np.mean(g),len(g),np.mean(n),len(n)))
# CO2(aq) now and effect of adding 0.5/1.0 ppm CO2
p=7.95; D=DIC_of(p,ta,Bt); co2=ppm(spec(p,D,Bt)[0]); print('CO2(aq) at 7.95: %.2f ppm; eq with air %.2f ppm'%(co2,ppm(KH*4.2e-4)))
for add in (0.3,0.6,1.2): print(' +%.1f ppm CO2 -> pH %.2f'%(add,pH_of(ta,D+add/44010,Bt)))
for acid in (1,3,5): print(' acid = %d ppm TA lost -> pH %.2f'%(acid,pH_of(ta-acid/50000,D,Bt)))
