"""Teletext clock and low bit-rate audio (EN 300 706 and EN 300 708)."""
from collections import Counter,defaultdict
from datetime import datetime,timedelta,date
from contextlib import ExitStack
import re
import numpy as np
from gisfeed.wst import HAM84

HAM=np.array([v[0] for v in HAM84])
ODD=np.array([i.bit_count()%2 for i in range(256)])
MONTHS={s:i for i,names in enumerate(('jan gen ene','feb fev','mar mrz','apr avr abr',
    'may mai mag','jun giu','jul lug','aug ago aou','sep set','oct okt ott','nov','dec dez dic'),1) for s in names.split()}
YMD=re.compile(r'(?<!\d)((?:19|20)\d{2})[./-](\d{1,2})[./-](\d{1,2})(?!\d)')
DMY=re.compile(r'(?<!\d)(\d{1,2})[./-](\d{1,2})[./-]((?:19|20)?\d{2})(?!\d)')
NAMED=re.compile(r'(?<!\d)(\d{1,2})[ .-]*('+'|'.join(MONTHS)+r')\b',re.I)
PART=re.compile(r'(?<!\d)(\d{1,2})\.(\d{2})\.?(?!\d)')
CLOCK=re.compile(r'(?<!\d)([012]?\d)[: ]([0-5]\d)[:./]([0-5]\d)\s*$')

def header(p):
    b=bytes(v&127 if (v&127)>=32 else 32 for v in p[10:42])
    s=b.decode('ascii').strip()
    clock=CLOCK.search(s)
    if clock:s=s[:clock.start()]
    try:
        if m:=YMD.search(s):return date(*map(int,m.groups())).isoformat()
        if m:=DMY.search(s):
            d,mo,y=map(int,m.groups())
            if y<100:y+=1900 if y>=70 else 2000
            return date(y,mo,d).isoformat()
        if m:=NAMED.search(s):mo,d=MONTHS[m[2].lower()],int(m[1])
        elif m:=PART.search(s):d,mo=map(int,m.groups())
        else:return
        return date(2000,mo,d).strftime('--%m-%d')
    except ValueError:return

def packet_clock(p):
    digits=[p[12]&15]
    for b in p[13:18]:digits.extend((b>>4,b&15))
    if min(digits)<1 or max(digits)>10:return
    s=''.join(str(i-1) for i in digits)
    mjd=int(s[:5])
    if not 40000<=mjd<=80000:return
    try:
        utc=datetime(1858,11,17)+timedelta(days=mjd)
        utc=utc.replace(hour=int(s[5:7]),minute=int(s[7:9]),second=int(s[9:]))
    except ValueError:return
    offset=((p[11]>>1)&31)*(-30 if p[11]&64 else 30)
    if abs(offset)>840:return
    return utc,offset

def inspect(path,meta,out,live=False):
    headers=Counter()
    clocks=defaultdict(list)
    audio=Counter()
    fades=Counter()
    pending=defaultdict(list)
    writers={}
    seen=0
    with ExitStack() as stack:
        if path and path.is_file():
            src=stack.enter_context(path.open('rb'))
            while buf:=src.read(42*8192):
                a=np.frombuffer(buf[:len(buf)//42*42],np.uint8).reshape(-1,42)
                seen+=len(a)
                b,c=HAM[a[:,0]],HAM[a[:,1]]
                head=(c==0)&(b>=0)&(b<8)&(ODD[a[:,10:]].sum(1)>=28)
                for row in a[head]:
                    day=header(row.tobytes())
                    if day:headers[day]+=1
                for row in a[(b==0)&(c==15)&np.isin(HAM[a[:,2]],[0,1])]:
                    value=packet_clock(row.tobytes())
                    if value:
                        utc,offset=value
                        local=utc+timedelta(minutes=offset)
                        clocks[(local.date().isoformat(),offset)].append(utc)
                for row in a[(c==15)&np.isin(b,[4,12])]:
                    p=row.tobytes()
                    channel,_,sb,cb=[HAM84[i][0] for i in p[:4]]
                    if sb<0 or (channel==4 and (sb!=0 or cb<0)):continue
                    # Require exact address and service code to suppress random matches.
                    if any(HAM84[i][1] for i in p[:3]):continue
                    if channel==4:
                        name='audetel'
                        fades[(0,4,8,12,18,24,30,0)[cb&7],bool(cb&8)]+=1
                    elif sb<4:name='audio12_single'
                    elif sb<8:name='audio12_dual'
                    else:continue
                    audio[name]+=1
                    if live:continue
                    if name not in writers:
                        pending[name].append(p)
                        if audio[name]<3:continue
                        writers[name]=stack.enter_context((out/(name+'.bin')).open('wb'))
                        writers[name].write(b''.join(q[4:] for q in pending[name]))
                    else:writers[name].write(p[4:])
    evidence=[]
    for (day,offset),times in sorted(clocks.items(),key=lambda x:-len(x[1]))[:6]:
        steps=sum(0<(b-a).total_seconds()<=120 for a,b in zip(times,times[1:]))
        stamp=f'{times[0]:%H:%M:%S} - {times[-1]:%H:%M:%S} UTC, offset {offset:+d} min'
        evidence.append((3 if steps else 1,len(times),day,'8/30 UTC',stamp))
    for day,n in headers.most_common(6):
        if n>=3 and n>=.1*sum(headers.values()):
            evidence.append((2 if not day.startswith('--') else 0,n,day,'Page headers',''))
    for h,m,mo,d,y in re.findall(r'time of day (\d+):(\d+) UTC, (\d+)/(\d+)/(\d{4})',meta):
        try:dt=datetime(*map(int,(y,mo,d,h,m)))
        except ValueError:continue
        evidence.append((2,1,str(dt.date()),'XDS UTC',dt.strftime('%H:%M UTC')))
    evidence.sort(reverse=True)
    dates={'Date':'Unknown','Source':'No reliable clock'}
    if evidence:
        rank,n,day,source,stamp=evidence[0]
        dates={'Date':day,'Source':source,'Observations':n,'Status':('Partial','Unverified','Repeated' if n>1 else 'Candidate','Clock advances')[rank]}
        if day.startswith('--'):dates['Year']='Not transmitted in header'
        dates['Evidence']=[f'{d}  {s}  x{count}  {t}' for _,count,d,s,t in evidence[:10]]
        if len({d for _,_,d,_,_ in evidence if not d.startswith('--')})>1:
            dates['Warning']='Different dates present. Check local time, midnight and recording cuts.'
    sound={'Teletext packets':seen,'Status':'No repeated audio packets' if seen else 'No teletext packets available'}
    for name,n in audio.items():
        if n<3:continue
        sound['Status']='Audio payload found'
        sound[name]=f'{n} packets, {38*n} bytes'+('' if live else f' / {name}.bin')
        if name=='audetel':
            sound['AUDETEL fade']=[f'{db} dB, speech {"muted" if mute else "on"}: {n}' for (db,mute),n in fades.most_common()]
    if writers:sound['Encoding']='Encoded payloads in reception order, 38 bytes per packet. No PCM conversion.'
    return dates,sound

