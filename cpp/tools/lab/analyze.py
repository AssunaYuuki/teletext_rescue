"""Local VBI Lab worker for Teletext Rescue."""
import os,sys,json,traceback
from pathlib import Path
from collections import Counter
ROOT=Path(__file__).resolve().parent
import site
sys.path.append(site.getusersitepackages())
sys.path[:0]=[str(ROOT),str(ROOT/'deps'),str(ROOT/'deps/videodat')]
os.environ['OPENBLAS_NUM_THREADS']='1'

def graph(y,fs,title,unit='µs'):
    lo=float(min(y));hi=float(max(y))
    trace=''.join(chr(33+round(93*(v-lo)/max(hi-lo,1e-8))) for v in y)
    return [f'{title}   {lo:.3g} ... {hi:.3g}    /    0 ... {(len(y)-1)/fs:.2f} {unit}',trace]

def make_views(data,plots):
    def show(v):
        if isinstance(v,list) and v and isinstance(v[0],str):return '\n'.join(v)
        if isinstance(v,(list,dict)):return json.dumps(v,ensure_ascii=False,allow_nan=False)
        return 'Unavailable' if v is None else str(v)
    views=[]
    for title,info in data.items():
        body='\n\n'.join(f'{k}\n{show(v)}' for k,v in info.items())
        fields=[title,body,*plots.get(title,[])]
        views.append('\x1e'.join(''.join(c if c in "\n\t" or c>=" " else " " for c in s) for s in fields))
    return '\x1f'.join(views)

def analog(path,out,geometry,hints,limit,live,data,notes,packets):
    import numpy as np
    import signal_lab as sl
    import broadcast as bc
    from gisfeed import decode,vbi
    pal,width,n,u16,lines,stored,skip,first,f1,f2,hz=map(int,geometry.split(','))
    fs=hz/1e6
    h=lines//2
    stored=stored or h
    stride=2*stored*width*(1+u16)
    total=path.stat().st_size//stride
    count=min(total,limit or total)
    if not count or not fs:raise ValueError('Empty or unknown sample geometry')
    src=np.memmap(path,mode='r',dtype='<u2' if u16 else 'u1',shape=(count,2,stored,width))
    full=stored>=310 and pal
    # Short consecutive runs keep Manchester and counter transitions intact.
    run=min(count,12)
    picks=np.unique(np.concatenate([np.arange(a,a+run) for a in np.linspace(0,count-run,1 if live else 5,dtype=int)]))
    nums={}
    samples={}
    for j in range(lines):
        field,r=divmod(j,h)
        tv=((f2 if field else f1) or first+field*(313 if pal else 263))+r
        tv=(tv-1)%(625 if pal else 525)+1
        nums[tv]=j
        samples[tv]=src[picks,field,skip+r,:n].astype(float)
    if full:
        for tv in (4,24,25,26,27,310,317,318,319,336,337,338,339,622):
            field=int(tv>313)
            samples[tv]=src[picks,field,tv-1-field*313,:n].astype(float)
    info={'frames':count,'samples per line':n,'MHz':round(fs,5),'frames inspected':len(picks),'TV lines':list(samples)}
    plots={}
    import colour
    if live:
        system,secam,signals=colour.analyse(samples,fs,pal,u16)
        example=samples
    else:
        def read_colour(start,size):
            return {tv:src[start:start+size,j//h,skip+j%h,:n].astype(float) for tv,j in nums.items()}
        system,secam,signals,example=colour.survey(read_colour,count,fs,pal,u16)
    data['Capture']={'Colour':system['Colour'],**info}
    data['TV System']=system
    if secam:data['SECAM Analyzer']=secam
    for name,signal in signals.items():
        title='SECAM Analyzer' if name.startswith(('Db ','Dr ')) else 'TV System'
        plots.setdefault(title,[]).extend(graph(signal,fs,name))
    if secam:
        spectrum=colour.id_spectrum(example,fs,u16)
        if spectrum is not None:
            freq,db=spectrum
            label=f'Field ID spectrum / dB re ADC span   {min(db):.1f} ... {max(db):.1f}    /    {freq[0]:.3f} ... {freq[-1]:.3f} MHz'
            plots.setdefault('SECAM Analyzer',[]).extend([label,graph(db,1,'')[1]])
            secam['Spectrum']='Mean amplitude on ID lines, 26-42 us from sample start. Spectral peaks alone do not establish SECAM.'
    pay=sl.pay(samples,fs,full) if pal else {}
    meta=(out/'decoder.txt').read_text(encoding='utf8',errors='replace') if (out/'decoder.txt').exists() else ''
    import re
    for tv in re.findall(r'(?:on line |test signal, line )(\d+)',meta):
        if int(tv) in nums:hints.setdefault(nums[int(tv)],'T')
    if meta:data['Decoder measurements']={'Decoder':meta[:14000]}
    if pal and not full:pay['Coverage']='Cropped PAL. VideoCrypt-S, Discret 14 and LuxCrypt need extra lines.'
    if not live and ('Syster' in meta or 'VideoCrypt' in meta):
        pay.update(bc.pay_events(out.parent,out))
    if full:
        mac=sl.mac_packets(np.vstack([src[0,0,:313],src[0,1,:312]]),fs)
        if mac:pay['D2-MAC · address / continuity / type (experimental)']=mac
    if pay:data['Pay-TV']=pay
    raw_ok=bool(pal and ((width==2048 and lines==32 and not u16 and abs(fs-35.469)<.1) or full))
    video=False
    raw_protocols={}
    for tv,j in nums.items():
        rows=samples[tv]
        hint=hints.get(j,'')
        y=rows[0]
        low=65535 if u16 else 255
        active=np.ptp(rows[:,n//5:],axis=1)>.07*low
        if not active.any():continue
        if active.mean()<.5:
            if not live and active.sum()>=2 and hint in ('','U'):
                result=sl.protocol(rows[active],fs)
                if result:
                    key=f'Intermittent candidate L{tv}'
                    result['frame indices']=picks[active].tolist()
                    result.pop('counter offsets',None)
                    data[key]=result
                    plots[key]=graph(rows[active][0],fs,'Raw waveform')
                    raw_protocols[f'L{tv}']=rows[active].astype('<u2' if u16 else 'u1')
            continue
        if pal and tv in (16,329):
            votes=Counter(filter(None,(sl.dff(v,fs) for v in rows[:16])))
            if votes and votes.most_common()[0][1]>=3:
                data[f'DFF · L{tv}']=dict(votes)
                continue
        if raw_ok and tv in (10,11,12,13,14,323,324,325,326,327):
            if bc.video_probe(rows[:14],bc.vd.FMT_TBC_PAL if full else bc.vd.FMT_BTTV):video=True
        z=rows[:,n//5:].copy()
        z-=z.mean(axis=1,keepdims=True)
        z/=np.maximum(1,np.linalg.norm(z,axis=1,keepdims=True))
        corr=z@z[0]
        same=np.mean(corr>.8)
        inverse=np.mean(corr<-.75)
        if not pal and tv in (19,282) and hint!='G':
            refs=[s for v in rows[:5] if (s:=sl.vir(v,fs))]
            if len(refs)>=3:
                key=f'VIR · L{tv}'
                data[key]=refs[0]
                plots[key]=graph(y,fs,'Reference · ADC')
                continue
        if (not pal and tv in (14,20,277,283)) or (pal and tv in (11,324)):
            vi=sl.video_index_line(rows[:16],fs,pal,tv)
            if vi:
                key=f"RP 186 / Video ID · L{tv}"
                data[key]=vi
                plots[key]=graph(y,fs,'Video Index · ADC')
                if not pal and tv in (20,283):continue
        if hint=='G' or (tv in ((318,) if pal else (19,282)) and same>.22 and inverse>.22):
            diff=(rows[corr>.8].mean(axis=0)-rows[corr<-.75].mean(axis=0))/2 if inverse and same else y.copy()
            peaks,c=sl.echoes(diff,fs)
            impulse=None
            ref=path.with_name(path.name+f'.L{tv}.gcr.csv')
            if ref.is_file() and ref.stat().st_size<1024*1024:
                try:
                    peaks,impulse=sl.response(diff,np.loadtxt(ref,delimiter=',').flatten(),fs)
                except (ValueError,OSError):
                    notes.append(f'L{tv}: invalid GCR reference. Showing autocorrelation.')
            key=f'GCR · L{tv}'
            data[key]={'echo candidates µs / dB':peaks,'method':'Autocorrelation estimate. Symmetric, includes reference sidelobes.'}
            if impulse is not None:
                data[key]['method']='Regularized impulse response using '+ref.name
            windows=[]
            for v in rows[::run]:
                e,_=sl.echoes(v[n//6:],fs)
                windows.append(e[0][1] if e else None)
            data[key]['sample frames']=picks[::run].tolist()
            data[key]['strongest autocorrelation by sample dB']=windows
            plots[key]=graph(diff,fs,'Reference · ADC')+graph(c,fs,'Normalized autocorrelation')
            if impulse is not None:plots[key]+=graph(impulse,fs,'Estimated impulse response')
        elif hint=='T' or (hint!='K' and same>.85 and tv in (17,18,19,20,21,280,281,282,330,331,332,333)):
            key=f'VITS · L{tv}'
            data[key]=sl.measure(rows,fs,pal)
            data[key].update(sl.pulses(rows,fs))
            plots[key]=graph(y,fs,'Waveform · ADC')
            if 'multiburst MHz / dB' in data[key]:
                values=data[key]['multiburst MHz / dB']
                plots[key]+=graph([np.interp(f,*zip(*values)) for f in np.arange(0,values[-1][0]+.01,.02)],50,'Response · dB (interpolated)','MHz')
        elif hint=='U' or (hint=='' and (same<.5 or live)):
            result=sl.protocol(rows,fs)
            if result:
                key=f'Protocol candidate · L{tv}'
                data[key]=result
                raw_protocols[f'L{tv}']=rows.astype('<u2' if u16 else 'u1')
                plots[key]=graph(y,fs,'Raw waveform · ADC')
    if video and live:data['VideoDat']={'status':'Framing candidate. Decode the complete recording to verify packets.'}
    if raw_protocols:np.savez_compressed(out/'protocols.npz',**raw_protocols)
    if packets and packets.is_file():
        data.update({'IDL · teletext':r} if (r:=bc.inspect_packets(bc.t42(packets),out)) else {})
    if raw_ok and not live and count==total:
        gis=False
        try:
            if not full or Path(str(path)+'.json').exists():
                frames,fmt=vbi.open_capture(str(path))
                rows,_,_=decode.survey(frames,fmt,lines_per_row=10,scan_frames=24)
                gis=bool(rows)
            if video or gis:
                results=bc.recovery(path,out,video,gis)
                if results:data['Raw recovery']=results
        except Exception:
            notes.append('Raw service recovery failed. See recovery_error.txt')
            (out/'recovery_error.txt').write_text(traceback.format_exc(),encoding='utf8')
    inspect_services(packets,meta,out,data,live)
    return plots

def inspect_services(src,meta,out,data,live=False):
    import airtime
    dates,sound=airtime.inspect(src,meta,out,live)
    for key in data.get('IDL \u00b7 teletext',{}):
        if key.startswith('RTL M2/31'):
            stamp=key.split(' \u00b7 ',1)[1]
            dates['RTL clock']=stamp
            if dates['Date']=='Unknown':
                dates.update({'Date':stamp[:10],'Source':'RTL M2/31','Status':'Zone unknown'})
    data['Broadcast Date']=dates
    data['Audio in VBI']=sound
    data['NICAM 728']={'Input':'Separate carrier','How to open':'Open a demodulated .nicam file (packed bytes, MSB first). VBI lines do not contain the NICAM RF carrier.'}

def main(args,out):
    path,_,kind,geometry,stream,tags,limit,mode=args
    path=Path(path).resolve()
    data={}
    notes=[]
    plots={}
    if kind=='nicam':
        import nicam
        info,preview=nicam.decode(path,out)
        pkind=info.pop('Preview channel',None)
        data['NICAM 728']=info
        if preview is not None:
            if pkind=='dual':
                plots['NICAM 728']=graph(preview[:,0],32,'Channel A / before de-emphasis','ms')+graph(preview[:,1],32,'Channel B / before de-emphasis','ms')
            elif pkind=='mono':
                plots['NICAM 728']=graph(preview[:,0],32,'Mono / before de-emphasis','ms')
            else:
                plots['NICAM 728']=graph(preview[:,0],32,'Left / before de-emphasis','ms')+graph(preview[:,1],32,'Right / before de-emphasis','ms')
    if kind=='analog':
        hints={int(v.split('=')[0]):v.split('=')[1] for v in tags.split(',') if v}
        plots=analog(path,out,geometry,hints,int(limit),mode=='live',data,notes,Path(stream) if stream else None)
    if kind in ('ts','vanc'):
        import vanc
        title='ST 2038 / VANC' if kind=='ts' else 'SDI / VANC'
        data[title]={}
        data[title]=vanc.extract(path,out,data) or {'Valid packets':0}
    if kind in ('t42','ts'):
        import broadcast as bc
        src=path if kind=='t42' else Path(stream)
        if src.is_file():data['IDL · teletext']=bc.inspect_packets(bc.t42(src),out) or {'Recognized services':0}
        inspect_services(src,'',out,data)
    (out/'error.txt').unlink(missing_ok=True)
    if notes:data['Diagnostics']={'Notes':notes}
    if (out/'GIS/records.txt').exists() and 'IDL · teletext' in data:
        with (out/'GIS/records.txt').open(encoding='utf8') as f:
            data['GIS · terminal preview']={'Records':f.read(5000)}
    (out/'views.tmp').write_text(make_views(data,plots),encoding='utf8',newline='')

if __name__=='__main__':
    out=Path(sys.argv[2]).resolve()
    out.mkdir(parents=True,exist_ok=True)
    try:main(sys.argv[1:],out)
    except Exception:
        (out/'error.txt').write_text(traceback.format_exc(),encoding='utf8')
        raise
