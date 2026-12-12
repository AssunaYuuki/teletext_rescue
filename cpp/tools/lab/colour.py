"""BT.470 colour evidence in sampled composite lines. fs in MHz.
The decoder's pal flag describes raster timing only. Cropped VBI may
contain neither back porch nor any chroma reference.
"""
import numpy as np

PAL,NTSC=4.43361875,3.579545
DB,DR=4.25,4.40625
BLUE,RED=3.90,4.75625

def tone(rows,fs,centre,floor):
    """Phase slope between two half-window phasors, then check tone purity."""
    n=rows.shape[-1]//2
    t=np.arange(n*2)/fs
    x=rows[...,:n*2]
    x=x-x.mean(-1,keepdims=True)
    # Fit sine, cosine and DC together. A short burst can contain a
    # non-integer number of cycles, biasing a simple Fourier coefficient.
    phase=2*np.pi*centre*t[:n]
    basis=np.stack((np.cos(phase),np.sin(phase),np.ones(n)),axis=1)
    re,im,_=np.linalg.pinv(basis)
    z=(x.reshape(*x.shape[:-1],2,n)*(.5*(re-1j*im))).sum(-1)
    z[...,1]*=np.exp(-2j*np.pi*centre*n/fs)
    freq=centre+np.angle(z[...,1]*z[...,0].conjugate())*fs/(2*np.pi*n)
    amp=2*np.abs(z).mean(-1)
    power=(x*x).mean(-1)
    clean=(amp>floor)&(amp**2>1.40*power)&(abs(z).min(-1)>.24*amp)
    return freq,clean

def pairs(numbers,flags):
    adjacent=np.diff(numbers)[:,None]==1
    return ((flags[1:]*flags[:-1]<0)&adjacent).sum(axis=0)

def analyse(samples,fs,pal,u16=False):
    numbers=np.array(sorted(samples))
    target=PAL if pal else NTSC
    raster='625/50' if pal else '525/59.94'
    info={'Colour':'Unknown','Raster':raster}
    sec={'Field ID':'Not detected','Line ID':'Not detected'}
    traces={}
    if len(numbers)==0 or fs<10 or min(samples[k].shape[1] for k in numbers)<fs*12:
        info['Evidence']='Insufficient sample rate or line length'
        return info,{},traces
    rows=np.stack([samples[k] for k in numbers])
    count=rows.shape[1]
    required=max(3,int(np.ceil(count*.15)))
    floor=3.5*(257 if u16 else 1)
    bottle=False
    line_id=False
    if pal:
        mask=((7<=numbers)&(numbers<=15))|((320<=numbers)&(numbers<=328))
        ids=numbers[mask]
        sec['Field ID lines available']=ids.tolist()
        if len(ids) and rows.shape[2]>=fs*42:
            # A sustained plateau on alternating lines, not just energy in
            # the SECAM band. The four-field sequence can swap parity.
            y=rows[mask,:,round(26*fs):round(42*fs)]
            flags=np.zeros(y.shape[:2],dtype=int)
            measured=np.zeros(y.shape[:2])
            for sign,centre in [(-1,BLUE),(1,RED)]:
                f,ok=tone(y,fs,centre,floor)
                ok&=abs(f-centre)<.046
                flags[ok]=sign
                measured[ok]=f[ok]
            hits=pairs(ids,flags)>=2
            sec['Frames with alternating plateaus']=int(hits.sum())
            if hits.sum()>=required:
                bottle=True
                sec['Field ID']='Detected'
                for sign,key in [(-1,'Db'),(1,'Dr')]:
                    ok=(flags==sign)&hits
                    sec[key+' plateau MHz']=round(float(np.median(measured[ok])),5)
                    i,j=np.argwhere(ok)[0]
                    traces[key+' field ID / L'+str(ids[i])]=rows[mask][i,j]
                sec['Confirmed ID lines']=ids[(flags[:,hits]!=0).sum(1)>=required].tolist()
    # Short porch windows. A cropped capture often starts inside or after
    # the burst. Require several lines per frame, many frames and a precise
    # frequency, never classify on a single stationary line.
    best=best_sec=0
    evidence=None
    for start in (0,.55,1.3,2.1,3.2,4.4,5.6,6.1):
        a=round(start*fs)
        y=rows[:,:,a:a+round(2.0*fs)]
        f,ok=tone(y,fs,target,floor)
        # Require the carrier to end after the porch, excluding a
        # continuous oscillator. Reject a lone SECAM Dr reference.
        tail=rows[:,:,a+round(3.2*fs):a+round(4.7*fs)]
        leak=2*abs((tail*np.exp(-2j*np.pi*target*np.arange(tail.shape[-1])/fs)).mean(-1))
        good=ok&(abs(f-target)<.016)&(leak<.65*y.std(-1))
        hits=good.sum(0)>=4
        if hits.sum()>best and abs(np.median(f[ok&hits])-target)<.012:
            best=int(hits.sum())
            evidence=(start,good&hits,f)
        if pal:
            f,ok=tone(y,fs,(DB+DR)/2,floor)
            flags=(ok&(abs(f-DR)<.035)).astype(int)-(ok&(abs(f-DB)<.035)).astype(int)
            hits=pairs(numbers,flags)>=3
            if hits.sum()>best_sec:
                best_sec=int(hits.sum())
                sec_details=(start,flags,hits,f)
    if best_sec>=required:
        line_id=True
        start,flags,hits,f=sec_details
        sec.update({'Line ID':'Detected','Alternating frames':best_sec,'Reference offset us':start})
        for sign,key in [(-1,'Db'),(1,'Dr')]:
            ok=(flags==sign)&hits
            sec[key+' reference MHz']=round(float(np.median(f[ok])),5)
            i,j=np.argwhere(ok)[0]
            traces[key+' reference / L'+str(numbers[i])]=rows[i,j,:round(fs*10)]
    # Look for sustained colour on VITS where the back porch was stripped.
    # These tones are supporting evidence only, not proof of modulation.
    chunk=round(4*fs)
    n=max(1,(rows.shape[-1]-chunk)//chunk)
    windows=rows[:,:,chunk:chunk*(n+1)].reshape(len(rows),count,n,chunk)
    f,ok=tone(windows,fs,target,floor)
    matches=ok&(abs(f-target)<.014)
    steady=matches.sum(-1)>=2
    lines=numbers[steady.sum(1)>=required]
    label='PAL' if pal else 'NTSC'
    if len(lines):
        info['Carrier frames']=int(steady[steady.sum(1)>=required].any(axis=0).sum())
    if bottle or line_id:
        info['Colour']='SECAM'
        info['Evidence']=' + '.join(s for s,on in [('Field identification',bottle),('Line identification',line_id)] if on)
        if best>=required:info['Other evidence']='Conflicting '+label+' carrier. Check for mixed sources.'
    elif best>=required:
        start,good,freq=evidence
        info.update({'Colour':label,'Carrier MHz':round(float(np.median(freq[good])),5),
                     'Frames matched':best,'Evidence':'Repeated reference on multiple lines','Reference offset us':start})
        i,j=np.argwhere(good)[0]
        traces['Reference / L'+str(numbers[i])]=rows[i,j,:round(fs*10)]
    elif len(lines):
        use=matches&steady[:,:,None]&(steady.sum(1)>=required)[:,None,None]
        info.update({'Colour':label+' likely','Carrier MHz':round(float(np.median(f[use])),5),
                     'Evidence':'Sustained in-line carrier only. No reliable burst.',
                     'Supporting lines':lines.tolist()})
        i,j,_=np.argwhere(use)[0]
        traces['Carrier / L'+str(numbers[i])]=rows[i,j]
    else:
        info['Evidence']='No reliable colour reference. Burst may be cropped, blanked or filtered.'
    info['Frames inspected']=count
    if pal:sec['Method']='Db / Dr alternation on adjacent lines. Field ID checks lines 7-15 and 320-328.'
    return info,sec if pal else {},traces


def id_spectrum(samples,fs,u16):
    """Mean of per-line amplitude spectra over the plateau interval."""
    lines=[v for i,v in samples.items() if 7<=i<=15 or 320<=i<=328]
    if not lines or fs<10 or lines[0].shape[-1]<42*fs:return
    nfft=2048
    bins=np.fft.rfftfreq(nfft,1/fs)
    band=(bins>=3.65)&(bins<=4.95)
    total=np.zeros(band.sum())
    for v in lines:
        x=v[:,round(26*fs):round(42*fs)]
        window=np.hanning(x.shape[1])
        spectrum=np.fft.rfft((x-x.mean(1,keepdims=True))*window,nfft)
        total+=np.abs(spectrum[:,band]).mean(0)*2/window.sum()
    amplitude=total/len(lines)/(65535 if u16 else 255)
    return bins[band],20*np.log10(np.maximum(amplitude,1e-6))


def survey(read,count,fs,pal,u16):
    """Inspect distributed runs without keeping a whole recording in RAM."""
    from collections import Counter
    run=min(count,12)
    starts=np.unique(np.linspace(0,count-run,min(25,max(1,count//run)),dtype=int))
    votes=Counter()
    examples={}
    for start in starts:
        sample=read(int(start),run)
        info,sec,traces=analyse(sample,fs,pal,u16)
        name=info['Colour']
        votes[name]+=1
        if name not in examples:
            examples[name]=(info,sec,traces,int(start))
    # Never hide a conflicting colour reference behind a majority vote.
    known=[k for k in votes if k!='Unknown']
    winner=max(known or ['Unknown'],key=lambda k:votes[k])
    info,sec,traces,start=examples[winner]
    if len({k.split()[0] for k in known})>1:
        info['Colour']='Mixed'
        info['Warning']='Conflicting colour evidence across the recording'
    info['Windows']=', '.join(f'{k} {v}/{len(starts)}' for k,v in votes.items())
    info['Example frames (zero-based)']=f'{start} - {start+run-1}'
    info['Frames inspected']=len(starts)*run
    if 'Frames matched' in info:info['Example frames matched']=info.pop('Frames matched')
    if 'Carrier frames' in info:info['Example carrier frames']=info.pop('Carrier frames')
    if sec:
        sec_start=examples.get('SECAM',examples[winner])[3]
        sec=examples.get('SECAM',examples[winner])[1]
        sec['SECAM windows']=f"{votes['SECAM']} / {len(starts)}"
        sec['Example frames (zero-based)']=f'{sec_start} - {sec_start+run-1}'
        if 'SECAM' in examples:traces.update(examples['SECAM'][2])
        start=sec_start
    return info,sec,traces,read(start,run)

