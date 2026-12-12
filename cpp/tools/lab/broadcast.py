"""Independent data services and optional high-cost recovery."""
import sys, re, contextlib, datetime, os
from collections import Counter
from pathlib import Path
import numpy as np
from gisfeed import idl, feed, pages, packed, cli
from gisfeed.wst import HAM84
import videodat_decoder as vd

HAM=np.array([v[0] for v in HAM84])
def inspect_packets(packets,out):
    hits=Counter()
    clocks=[]
    gis=[]
    for frame,row,p in packets:
        n=[HAM84[b][0] for b in p[:4]]
        if n==[10,15,4,0]:
            digits=[HAM84[b][0] for b in p[5:18]]
            if min(digits)<0:continue
            for reverse in (False,True):
                s=''.join(format(v,'x') for v in digits)
                if reverse:s=''.join(s[i:i+2][::-1] for i in range(0,12,2))+s[12]
                if s[:2]=='db' and s[4:6]=='32':
                    clocks.append((frame,int(s[6:],16),p[4]))
                    break
        elif n in ([8,15,12,6],[11,15,12,1]):
            raw=b'\x55\x55\x27'+bytes(p)
            part=idl.parse(raw)
            if part is None:continue
            if part.channel==8 and part.crc_ok and part.spa==0x777777:
                if part.data in (b'TIDXX\r\n',b'TIXXX\r\n'):
                    hits['ZDF · TIDXX' if part.data[2]==68 else 'ARD · TIXXX']+=1
            if part.channel==11 and part.spa==7:
                if not part.crc_ok:part=idl.correct(raw)
                if part and part.crc_ok:gis.append((frame,row,part))
    if clocks:
        good=[b for a,b in zip(clocks,clocks[1:]) if b[1]-a[1]==1 and (b[2]-a[2])%256==1]
        if good:
            origin=datetime.datetime(1992,1,1)
            hits['RTL M2/31 · '+str(origin+datetime.timedelta(seconds=good[0][1]-1))+' (zone unknown)']=len(clocks)
    if gis:
        result=out/'GIS'
        result.mkdir(exist_ok=True)
        hits['GIS · IDL 11/7 CRC OK']=len(gis)
        (result/'packets.t42').write_bytes(b''.join(p.raw[3:] for _,_,p in gis))
        streams=feed.group_streams(gis,min_packets=1)
        records,_=feed.records_from_streams(streams)
        store=pages.PageStore()
        quotes=[]
        with (result/'records.txt').open('w',encoding='utf8') as f:
            for rec in records:
                title,txt=store.apply(rec)
                print(rec.frame,title,txt or '',sep='\n',file=f)
                if rec.rtype==0x5030:quotes.extend((rec.frame,s) for s in packed.parse_record(rec.payload))
        if quotes:cli.write_securities(str(result),quotes)
        for code,pg in store.pages.items():
            (result/('Reuters_'+re.sub('[^a-zA-Z0-9_-]','_',str(code))+'.txt')).write_text(pg.text(),encoding='utf8')
        for code,txt in store.gis.items():
            (result/('GIS_'+re.sub('[^a-zA-Z0-9_-]','_',str(code))+'.txt')).write_text(txt,encoding='utf8')
        hits['GIS · records']=len(records)
    return dict(hits)

def t42(file):
    with file.open('rb') as f:
        pos=0
        while data:=f.read(42*8192):
            a=np.frombuffer(data[:len(data)//42*42],np.uint8).reshape(-1,42)
            for i in np.flatnonzero((HAM[a[:,1]]==15)&np.isin(HAM[a[:,0]],[8,10,11])):
                yield int(pos+i),0,a[i].tobytes()
            pos+=len(a)

def video_probe(rows,fmt):
    for variant in ('1993','1990'):
        config=fmt.with_variant(variant)
        hits=[]
        for line in rows:
            ph=vd.line_phase(line,config)
            if ph and vd.framing(line,ph,config)>=config.frame_min:
                hits.append(vd.slice_line(line,config,ph=ph)[0])
        if len(hits)>=max(4,len(rows)*(.85 if variant=='1990' else .6)) and len(set(hits))>=3:
            return variant

def recovery(path,out,video,gis,stop=None):
    # In-process, no shell. No automatic execution of recovered material.
    def run(name,fn,opts):
        old=sys.argv
        sys.argv=[name,*map(str,opts)]
        try:
            with (out/(name+'.log')).open('w',encoding='utf8') as log, contextlib.redirect_stdout(log), contextlib.redirect_stderr(log):
                try:fn()
                except SystemExit as e:
                    if e.code:raise RuntimeError(f'{name}: {e.code}')
        finally:sys.argv=old
    results={}
    if video:
        target=out/'VideoDat'
        run('videodat',vd.main,[path,'-o',target,'--partial'])
        results['VideoDat · output files']=sum(f.is_file() for f in target.rglob('*'))
        log=(out/'videodat.log').read_text(encoding='utf8')
        if (var:=re.search('Variante (1990|1993)',log)):results['VideoDat variant']=var[1]
        valid=re.findall(r'(\d+) Pruefsumme ok',log)
        if valid:results['VideoDat valid packets']=sum(map(int,valid))
        for i,v in enumerate(f for f in target.rglob('*') if f.suffix.lower()=='.vdb'):
            import vdb_extract
            run('vdb_'+str(i),vdb_extract.main,[v,'-o',target/f'journal_{i}'])
    if gis:
        target=out/'GIS_raw'
        run('gisfeed',cli.main,['decode',path,'-o',target,'--workers',1]+(['--stop',stop] if stop else []))
        text=(target/'summary.txt').read_text(encoding='utf8')
        (target/'summary.txt').unlink()
        if (m:=re.search('CRC ok: ([0-9]+)',text)) and int(m[1]):
            results['GIS · raw CRC OK']=int(m[1])
    return results

def pay_events(folder,out):
    """Use timestamps of observed, unique blocks, not inferred state changes in gaps."""
    entries=[]
    syster=folder/'syster.txt'
    if syster.is_file():
        with syster.open(encoding='utf8',errors='replace') as f:
            for line in f:
                match=re.match(r'(\d+):(\d+):(\d+\.\d+)\s+message 1 ([A-F0-9]{2})',line)
                if match:
                    h,m,s,b=match.groups()
                    flag=int(b,16)
                    entries.append((3600*int(h)+60*int(m)+float(s),'Syster' if flag&2 else 'Discret 11',
                                    'scrambled' if flag&32 else 'clear',b))
    vc=folder/'videocrypt.txt'
    if vc.is_file():
        with vc.open(encoding='utf8',errors='replace') as f:
            system='VideoCrypt'
            for line in f:
                if line.startswith('VideoCrypt I'):system=line.split(':')[0]
                match=re.match(r'\s*(\d+)\s+[0-9A-F]{2}\s+[0-9A-F]{2}\s+([0-9A-F]{2})\s+([0-9A-F]{2}) ',line)
                if match:
                    frame,mode,kind=match.groups()
                    state={'C':'soft','D':'soft','E':'card','F':'card'}.get(kind[0],'other')
                    entries.append((int(frame)/25,system,state,mode))
    if not entries:return {}
    states=Counter()
    first=[]
    prior={}
    for t,sys,state,code in sorted(entries):
        states[f'{sys} \u00b7 {state}']+=1
        if prior.get(sys)!=(state,code) and len(first)<100:
            first.append(f'{t:.2f} s  {sys}  {state}  0x{code}')
        prior[sys]=(state,code)
    return {**states,'observed flag changes':'\n'.join(first),'timing':'Distinct messages only. Gaps are not evidence of clear video.'}

