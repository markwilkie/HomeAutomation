"""Turn HA history (hall.json) into run-end pH readings (runs.json). See README.md."""
import sys,json,datetime as dt,statistics as st
H={s[0]['entity_id']:s for s in json.load(open(sys.argv[1] if len(sys.argv)>1 else 'hall.json'))}
def ts(x): return dt.datetime.fromisoformat(x.replace('Z','+00:00')).astimezone(dt.timezone(dt.timedelta(hours=-8)))
def num(e):
    o=[]
    for x in H[e]:
        try:o.append((ts(x['last_changed']),float(x['state'])))
        except:pass
    return o
ph=num('sensor.spa_ph'); tw=num('sensor.spa_water_temperature')
p=[(ts(x['last_changed']),x['state']) for x in H['binary_sensor.spa_pump_running'] if x['state'] in('on','off')]
gen=[(ts(x['last_changed']),x['state']) for x in H['binary_sensor.smarterspa_generating'] if x['state'] in('on','off')]
runs=[];on=None
for t,v in p:
    if v=='on' and on is None: on=t
    elif v=='off' and on is not None: runs.append((on,t)); on=None
out=[]
for a,b in runs:
    L=(b-a).total_seconds()/60
    v=[y for t,y in ph if b-dt.timedelta(minutes=10)<=t<=b]
    T=[y for t,y in tw if b-dt.timedelta(minutes=10)<=t<=b]
    if L>=40 and v: out.append((b,L,st.median(v),st.median(T) if T else None))
for b,L,v,T in out: print(f"{b:%m-%d %H:%M} len {L:4.0f} pH {v:.2f} T {T}")
json.dump([(b.isoformat(),L,v,T) for b,L,v,T in out],open('runs.json','w'))
print('gen on periods:', [(f"{t:%m-%d %H:%M}") for t,v in gen if v=='on'])
