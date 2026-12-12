"""Line measurements. Times in microseconds, values in original ADC units."""
import numpy as np
from collections import Counter
from binascii import crc_hqx
from math import log10

def dff(y, fs):
    # Match the complete biphase templates in both polarities, including the
    # fixed payload. A regular 1 MHz clock alone is insufficient evidence.
    candidates = []
    for n in (1, 2):
        for old in (False, True):
            b = [255,160,0 if old else 255,255, (128 if n==1 else 64) | (0 if old else 31)]
            if not old:
                b.append(255)
            bits = np.unpackbits(np.uint8(b)).astype(float)*2-1
            template = np.repeat(bits,2)*np.tile([1,-1],len(bits))
            k = np.arange(int(len(bits)*fs))
            t = template[(k*2/fs).astype(int)]
            if len(t)>=len(y):
                continue
            t -= t.mean()
            m = min(len(y),len(t)+int(18*fs))
            z = y[:m].astype(float)
            p = np.insert(z.cumsum(),0,0)
            q = np.insert((z*z).cumsum(),0,0)
            w = len(t)
            power = q[w:]-q[:-w]-(p[w:]-p[:-w])**2/w
            score = np.abs(np.correlate(z,t,'valid'))/np.sqrt(np.maximum(power,1)*np.dot(t,t))
            candidates.append((score.max(),n,len(bits)))
    if not candidates: return
    candidates.sort(reverse=True)
    top = candidates[0]
    if top[0]>.68 and top[0]-candidates[1][0]>.028:
        return f'DDR / DFF {top[1]} · {top[2]} bit'

def echoes(y,fs):
    # Blind estimate. Autocorrelation cannot separate pre- and post-echo.
    a = y - np.median(y)
    m = len(a)
    z = np.fft.rfft(a,2*m)
    c = np.fft.irfft(z*z.conjugate(),2*m)[:m//2]
    c /= max(c[0],1)
    peaks = np.where((abs(c[1:-1])>abs(c[:-2])) & (abs(c[1:-1])>=abs(c[2:])))[0]+1
    found = []
    for j in sorted(peaks,key=lambda j:-abs(c[j])):
        if j/fs<1 or abs(c[j])<.06 or any(abs(j/fs-k[0])<.6 for k in found): continue
        found.append([round(j/fs,3),round(20*log10(abs(c[j])),2)])
        if len(found)>=6: break
    return found,c

def phasor(y,fs,f,a,b):
    i=np.arange(max(0,round(a*fs)),min(len(y),round(b*fs)))
    if len(i)<8: return 0j
    v=y[i].astype(float)
    return 4*np.mean((v-v.mean())*np.exp(-2j*np.pi*f*i/fs))

def vir(y,fs):
    # Search relative to h-sync. Cards often crop the leading porch.
    def region(a,b):return y[max(0,round(a*fs)):max(0,round(b*fs))]
    best=None
    for shift in np.arange(-11,4,.25):
        if 59+shift>len(y)/fs:continue
        a,b,c=[region(i+shift,j+shift) for i,j in [(13,35),(37,47),(49,59)]]
        levels=[v.mean() for v in (a,b,c)]
        unit=(levels[1]-levels[2])/42.5
        if unit<=0 or 42.5*unit<np.ptp(y)*.32:continue
        ref=phasor(y,fs,3.579545,13+shift,35+shift)
        clean=max(b.std(),c.std())/unit
        err=abs((levels[0]-levels[2])/unit-62.5)+clean
        if err>9 or clean>4 or not 15<abs(ref)/unit<65:continue
        burst=phasor(y,fs,3.579545,5.5+shift,7.7+shift) if shift>=-5 else 0j
        phase=round(float(np.angle(ref/burst,deg=True)),2) if abs(burst)>unit*12 else None
        if best is None or err<best[0]:
            best=err,{'black ADC':round(levels[2],2),'luma ADC':round(levels[1],2),
                 'chroma IRE pp':round(abs(ref)/unit,2),'saturation %':round(abs(ref)/unit*2.5,1),
                 'phase vs burst deg':phase}
    if best:return best[1]

def measure(rows,fs,pal):
    y=np.median(rows,axis=0)
    n=len(y)
    w=max(6,int(2*fs))
    # Noise on the flattest repeatable plateau within the active part.
    starts=np.arange(int(n*.2),int(n*.9)-w,w//2)
    cuts=np.stack([rows[:,j:j+w] for j in starts])
    idx=np.argmin(np.median(cuts.std(axis=2),axis=1))
    noise=np.median(cuts[idx].std(axis=1))
    lo,hi=np.percentile(y[int(n*.2):],[2,98])
    info={'low ADC':round(lo,2),'high ADC':round(hi,2),'noise RMS ADC':round(noise,3)}
    if noise>0 and hi>lo:info['plateau SNR dB (est.)']=round(20*log10((hi-lo)/noise),2)
    # Short-time Fourier peaks. Reject a single colour carrier.
    width=int(4*fs)
    amps={}
    for i in range(int(n*.12),n-width,width//4):
        block=rows[:,i:i+width]
        win=np.hanning(width)
        mag=np.median(abs(np.fft.rfft((block-block.mean(axis=1,keepdims=True))*win,n=512)),axis=0)
        k=int(mag.argmax())
        if k<2 or mag[k]<max(hi-lo,1)*width*.012:continue
        f=k*fs/512
        options=[.5,1,1.3,2,2.3,4,4.2,4.8,5.8] if pal else [.5,1.25,2,3,3.58,4.1]
        freq=min(options,key=lambda v:abs(f-v))
        if abs(freq-f)<.095:amps[freq]=max(amps.get(freq,0),mag[k])
    if len(amps)>=3 and .5 in amps:
        info['multiburst MHz / dB']=[[f,round(20*log10(a/amps[.5]),2)] for f,a in sorted(amps.items())]
    # Modulated staircase: same subcarrier on >=4 distinct luma steps.
    if not pal and hi>lo:
        vals=[]
        for i in np.arange(n/fs*.45,n/fs-2.5,2.5):
            v=phasor(rows[0],fs,3.579545,i,i+2.5)
            level=y[int(i*fs):int((i+2.5)*fs)].mean()
            if abs(v)>.1*(hi-lo) and (not vals or level>vals[-1][0]+.08*(hi-lo)):vals.append((level,v))
        if len(vals)>=4:
            z=np.array([v for l,v in vals])
            info['DG % (est.)']=round(100*np.ptp(abs(z))/max(abs(z)),2)
            info['DP deg (est.)']=round(float(np.ptp(np.unwrap(np.angle(z)))*180/np.pi),2)
    return info

def protocol(rows,fs):
    # Edge phases modulo one symbol. Search a continuous baud grid and
    # estimate Manchester from complementary half cells across many frames.
    y=rows.astype(float)
    lo,hi=np.percentile(y,[10,90],axis=1)
    sw=hi-lo
    if np.median(sw)<max(1,.12*np.ptp(y)):return
    bit=y>((hi+lo)/2)[:,None]
    edges=np.diff(bit.astype(int),axis=1)!=0
    if np.median(edges.sum(axis=1))<9:return
    power=np.mean(abs(np.fft.rfft(edges,n=4096,axis=1)),axis=0)
    f=np.arange(len(power))*fs/4096
    band=power*((f>=.25)&(f<=min(14,fs*.48)))
    # The first harmonic can tie the fundamental on a sharp digital edge.
    k=int(np.flatnonzero(band>=.985*band.max())[0])
    strength=power[k]/max(power[0],1)
    if strength<.34:return
    period=4096/k
    grid=np.arange(int((y.shape[1]-2)/period)-1)
    if len(grid)<10:return
    phase=(-np.angle(np.fft.rfft(edges,n=4096,axis=1)[:,k])/(2*np.pi)+.5)%1
    samples=np.rint((grid[None,:]+phase[:,None])*period+.5).astype(int)
    data=bit[np.arange(len(rows))[:,None],samples]
    pairs=[data[:,i:i+2*((len(grid)-i)//2)].reshape(len(rows),-1,2) for i in (0,1)]
    pair=max(pairs,key=lambda a:np.mean(a[:,:,0]!=a[:,:,1]))
    man=np.mean(pair[:,:,0]!=pair[:,:,1])>.89
    if man:data=pair[:,:,0]
    width=data.shape[1]//8
    if width<1:return
    hypothesis=packet_hypotheses(data)
    packed=hypothesis[1] if hypothesis else np.packbits(data[:,:width*8],axis=1)
    width=packed.shape[1]
    raw=list(map(bytes,packed))
    mask=np.bitwise_or.reduce(np.frombuffer(b''.join(raw),np.uint8).reshape(-1,width)^np.frombuffer(raw[0],np.uint8),axis=0)
    details={'coding candidate':'Manchester' if man else 'NRZ','Mbit/s':round(float(f[k])/(2 if man else 1),4),
             'edge coherence':round(strength,3),'variable bits (hex)':mask.tobytes().hex(' '),
             'unique / samples':f'{len(set(raw))} / {len(raw)}'}
    if hypothesis:details['checksum candidate']=hypothesis[2]
    if len(set(raw))>=3:
        changes=np.count_nonzero(packed[1:]!=packed[:-1],axis=0)
        details['byte changes per offset']=changes.tolist()
        details['stable byte template']=' '.join('??' if change else f'{v:02X}' for change,v in zip(changes,packed[0]))
        for period in range(2,min(17,len(raw)//3+1)):
            if np.mean(np.all(packed[period:]==packed[:-period],axis=1))>.9:
                details['packet repetition (sampled rows)']=period
                break
        cnt=[i for i in range(width) if np.mean([((b[i]-a[i])&255)==1 for a,b in zip(raw,raw[1:])])>.65]
        if cnt:details['counter offsets']=cnt
    common=Counter(p[:min(3,width)] for p in raw).most_common(1)[0]
    if common[1]>=len(raw)*.6 and len(set(raw))>1:details['repeated prefix']=common[0].hex()
    details['samples']= [p.hex(' ')+'   '+''.join(chr(c) if 32<=c<=126 else '.' for c in p) for p in raw[:12]]
    return details

def pay(samples,fs,full):
    matches={}
    def search(line,rate,codes,order):
        if line not in samples:return 0
        patterns=np.unpackbits(np.array([list(bytes.fromhex(s)) for s in codes],np.uint8),axis=1,bitorder=order)
        n=patterns.shape[1]
        t=np.arange(n)*fs/rate
        y=samples[line].astype(float)
        starts=np.arange(0,min(len(y[0])-t[-1]-1,fs*32),max(1,fs/rate/4))
        if len(starts)==0:return 0
        x=y[:,np.rint(starts[:,None]+t).astype(int)]
        b=x>(x.max(axis=2,keepdims=True)+x.min(axis=2,keepdims=True))*.5
        ok=np.zeros(b.shape[:2],bool)
        for p in patterns:ok|=np.sum(b!=p,axis=2)<=1
        return int(np.count_nonzero(ok.any(axis=1)))
    for line in (318,319):
        k=search(line,1.28125,['76412940','dad3b200','252ed680','dad6d680','252bb200','dad12940','25292940','7646d680'],'big')
        if k>=3:matches[f'CableCrypt · L{line} sync hits']=k
    k=search(4,5.75,['cccc3233ab'],'little')
    if k>=3:matches['LuxCrypt · L4 sync hits']=k
    if full:
        matches.update(vcs_scan(samples,fs))
        for title,lines,start,rate,count in [('VideoCrypt-S',list(range(24,28))+list(range(336,340)),211/17.734475,17.734475/22,40),
                                              ('Discret 14',[24,310,336,622],14.55,1/5.90656,8)]:
            found=[]
            for line in lines:
                if line not in samples:continue
                y=samples[line].astype(float)
                s=np.rint((start+(np.arange(count)[:,None]+np.array([.28,.5,.72]))/rate)*fs).astype(int)
                if s.max()>=y.shape[1]:continue
                v=y[:,s]
                span=np.ptp(v[:,:,1],axis=1)
                b=v[:,:,1]>v[:,:,1].mean(axis=1,keepdims=True)
                transitions=(np.diff(b,axis=1)!=0).sum(axis=1)
                ok=(np.median(np.ptp(v,axis=2),axis=1)<.18*span)&(transitions>=count*.22)&(span>.35*np.ptp(y,axis=1))
                if ok.mean()>.6 and np.std(b.astype(float),axis=0).mean()>.1:found.append(line)
            if title=='VideoCrypt-S' and any(k.startswith('VideoCrypt-S /') for k in matches):continue
            if len(found)>=len(lines)*.75: matches[title+' · timing candidate only']=found
    return matches

def pulses(rows,fs):
    y=np.median(rows,axis=0)
    top=np.percentile(y,99)
    base=np.percentile(y,10)
    if top<=base:return {}
    edges=np.diff(np.r_[0,(y>base+.70*(top-base)).astype(int),0])
    bars=[(a,b) for a,b in zip(np.flatnonzero(edges==1),np.flatnonzero(edges==-1)) if 4<(b-a)/fs<16]
    if not bars:return {}
    a,b=bars[0]
    amp=np.median(y[a:b])-base
    result={'bar ADC':round(amp,2)}
    if b+int(7*fs)>=len(y):return result
    j=b+round(.75*fs)
    k=j+np.argmax(y[j:b+round(6*fs)])
    if y[k]-base<.4*amp:return result
    threshold=base+(y[k]-base)/2
    l=r=k
    while l and y[l]>threshold:l-=1
    while r+1<len(y) and y[r]>threshold:r+=1
    if (r-l)/fs>.85:return result
    result.update({'2T %':round(100*(y[k]-base)/amp,2),'2T width ns':round((r-l-1)*1000/fs)})
    tail=y[r+round(.5*fs):r+round(12*fs)]-base
    if len(tail)<fs*5:return result
    w=round(fs*.5)
    env=np.convolve(tail,np.ones(w)/w,'same')
    pk=int(env.argmax())
    if .2*amp<env[pk]<.8*amp and 1<np.sum(env>env[pk]/2)/fs<5:
        chroma=np.convolve(abs(tail-env),np.ones(w)/w,'same')
        result['wide pulse Y %']=round(100*env[pk]/amp,2)
        result['wide pulse C pp % (est.)']=round(100*np.pi*chroma.max()/amp,2)
        if chroma.max()>.05*amp:result['C minus Y ns (est.)']=round((int(chroma.argmax())-pk)*1000/fs)
    return result


def mac_packets(frame,fs):
    """D2-MAC aligned full-raster input only. Require recurrent line sync
    before applying spectrum de-shaping and deinterleaving packet headers."""
    if frame.shape[0]<623 or fs<16:return []
    lines=frame[:623].astype(float)
    lo,hi=np.percentile(lines,[1,99])
    if hi<=lo:return []
    active=(abs(lines-(lo+hi)/2)>(hi-lo)/5).astype(np.uint8)
    step=fs/10.125
    best=0
    for phase in (0,.33,.66):
        idx=np.rint((np.arange(6)+phase)*step).astype(int)
        stop=lines.shape[1]-round(step*106)
        if stop<=0:return []
        word=np.zeros((80,stop),np.uint8)
        for j,k in enumerate(idx):
            word |= active[:80,k:k+stop]<<j
        hits=np.sum((word==52)|(word==11),axis=0)
        if hits.max()>best:
            best=hits.max()
            offset=hits.argmax()+phase*step
    if best<68:return []
    idx=np.rint(offset+np.arange(105)*step).astype(int)
    bits=active[:,idx]
    if np.mean(np.isin(bits[:,:6]@(1<<np.arange(6)),[52,11]))<.8:return []
    x=32767
    seq=[]
    for i in range(623*648):
        bit=(x^(x>>14))&1
        if i%648<99:seq.append(bit)
        x=(x>>1)|(bit<<14)
    raw=bits[:,6:].flatten()^np.uint8(seq)
    packets=[]
    for start in range(0,len(raw)-750,751):
        b=np.r_[raw[start:start+751],np.uint8(0)].reshape(94,8).T.flatten()
        addr=int(b[:10]@(1<<np.arange(10)))
        packets.append([addr,int(b[10]+2*b[11]),{0:'SI',224:'audio',1023:'dummy'}.get(addr,'data')])
    return packets


def response(y,reference,fs):
    # Regularized inverse filtering against a user-supplied, clean reference
    # of the same standard and sample rate. Ignore unexcited frequencies.
    if len(reference)!=len(y) or not np.isfinite(reference).all():
        raise ValueError('reference length or values')
    r=np.fft.rfft(reference-reference.mean(),2*len(y))
    z=np.fft.rfft(y-y.mean(),2*len(y))
    power=abs(r)**2
    if power.max()==0:raise ValueError('reference is flat')
    impulse=np.fft.irfft(z*r.conj()/(power+.001*power.max()),2*len(y))
    peak=np.argmax(abs(impulse))
    impulse=np.roll(impulse,-peak)[:len(y)//2]
    impulse/=max(abs(impulse[0]),1e-12)
    candidates=[]
    for i in np.argsort(-abs(impulse)):
        if abs(impulse[i])<.025 or len(candidates)>=8:break
        if i/fs>.6 and all(abs(i/fs-p[0])>.45 for p in candidates):
            candidates.append([round(float(i/fs),3),round(20*log10(abs(impulse[i])),2)])
    return candidates,impulse


def packet_hypotheses(bits):
    """Try polarity, bit phase and bit order. Score distinct packets only."""
    import zlib
    best=None
    for offset in range(8):
        n=(bits.shape[1]-offset)//8
        if n<3:continue
        for order in ('big','little'):
            packed=np.packbits(bits[:,offset:offset+8*n],axis=1,bitorder=order)
            for invert in (False,True):
                rows=packed^255 if invert else packed
                packets=list(dict.fromkeys(map(bytes,rows)))
                if len(packets)<3:continue
                hits=Counter()
                for p in packets:
                    if sum(p)%256==0:hits['sum8 = 0']+=1
                    if sum(p[:-1])%256==p[-1]:hits['sum8']+=1
                    for endian in ('little','big'):
                        if n>=6 and zlib.crc32(p[:-4])==int.from_bytes(p[-4:],endian):
                            hits['CRC-32 '+endian]+=1
                        for init in (0,65535):
                            if n>=4 and crc_hqx(p[:-2],init)==int.from_bytes(p[-2:],endian):
                                hits[f'CRC-16 1021 init {init:04X} {endian}']+=1
                for check,count in hits.items():
                    crc=check.startswith('CRC')
                    if count<(3 if crc else 5) or count<.8*len(packets):continue
                    score=(crc,count,-offset)
                    if not best or score>best[0]:
                        best=(score,rows,f'{check}, {count}/{len(packets)} distinct, bit +{offset}, {order} bit order, inverted={invert}')
    return best

def vcs_checks(bits):
    # Undo overlapping 8x8 transpositions in reverse order, then check both fields.
    blocks=bits.reshape(-1,40,8).copy()
    for offset in (32,26,20,12,6,0):
        v=blocks[:,offset:offset+8]
        v[:]=v.transpose(0,2,1)[:,:,::-1].copy()
        v[:,[0,7]]=v[:,[0,7],::-1]
    words=np.packbits(blocks,axis=2,bitorder='little')
    codes=np.array([0x15,2,73,94,100,115,56,47,208,199,140,155,161,182,253,234],np.uint8)
    distance=np.unpackbits((words^codes)[...,None],axis=-1).sum(axis=-1)
    digits=distance.argmin(axis=2)
    msg=(digits[:,::2]*16+digits[:,1::2]).reshape(-1,2,10)
    good=(distance.min(axis=2)<=1).reshape(-1,2,20).all(axis=2)
    return good & (msg[:,:,:9].sum(axis=2)%256==msg[:,:,9])

def vcs_scan(samples,fs):
    lines=[24,25,26,27,336,337,338,339]
    if not all(i in samples for i in lines):return {}
    y=np.stack([samples[i] for i in lines],axis=1)
    best=0
    for phase in range(-10,12,2):
        t=np.rint((211+phase+(np.arange(40)+.5)*22)*fs/17.734475).astype(int)
        if t[-1]>=y.shape[2]:continue
        x=y[:,:,t]
        b=x>(x.min(2,keepdims=True)+x.max(2,keepdims=True))/2
        valid=np.ptp(x,axis=2)>.25*np.ptp(y,axis=2)
        for polarity in (b,~b):
            ok=vcs_checks(polarity).all(axis=1)&valid.all(axis=1)
            best=max(best,int(ok.sum()))
    return {'VideoCrypt-S / both field checksums + Hamming':f'{best}/{len(y)} frames'} if best>=3 else {}

def _crc6_iec61880(bits14):
    """CRC-6 (x^6 + x + 1, init all-1s) over 14 LSB-first bits (IEC 61880 / CGMS-A)."""
    reg=0x3F
    for b in bits14:
        fb=(reg&1)^int(b)
        reg>>=1
        if fb:reg^=0x30
    return [(reg>>i)&1 for i in range(6)]

def video_index_line(rows,fs,pal,tv_line):
    """Decode analog IEC 61880 / CGMS-A (NTSC L20/283) or SMPTE RP 186 Video Index (NTSC L14/277, PAL L11/324)."""
    y=np.median(rows,axis=0)
    n=len(y)
    lo,hi=np.percentile(y[n//10:],5),np.percentile(y[n//10:],95)
    if hi-lo<20:return None
    thr=(lo+hi)/2
    # 1) IEC 61880 / EIAJ CPR-1204 / CGMS-A on NTSC Line 20 / 283 (20 bits @ 28.6 * fH = 0.450 MHz, 2.235 us/bit)
    if not pal and tv_line in (20,283):
        spb=fs*2.235 # ~30.17 samples/bit @ 13.5 MHz
        if spb>=4:
            # Find start reference pulse (first rising edge after horizontal blanking)
            start_min,start_max=int(n*0.04),int(n*0.35)
            edges=np.flatnonzero((y[start_min:start_max-1]<thr)&(y[start_min+1:start_max]>=thr))
            for e in edges[:4]:
                pos=start_min+int(e)
                # Reference bit = 1, then 20 data bits (bits 0..13 payload + bits 14..19 CRC-6)
                idx=np.rint(pos+(np.arange(21)+0.5)*spb).astype(int)
                if idx[-1]>=n:continue
                bits=(y[idx]>=thr).astype(int)
                if bits[0]!=1:continue
                payload=bits[1:15]
                crc=bits[15:21].tolist()
                if crc==_crc6_iec61880(payload):
                    w0=int(payload[0])|(int(payload[1])<<1)
                    w1=int(payload[2])|(int(payload[3])<<1)|(int(payload[4])<<2)|(int(payload[5])<<3)
                    w2=sum(int(payload[6+i])<<i for i in range(8))
                    ar={0:'4:3 Normal',1:'16:9 Anamorphic',2:'4:3 Letterbox',3:'Reserved'}.get(w0,'Unknown')
                    cgms={0:'Copy freely',1:'No more copies',2:'Copy once',3:'Copy never'}.get((w2>>2)&3,'Unknown')
                    aps={0:'None',1:'PSP only',2:'PSP + 2-line Colorstripe',3:'PSP + 4-line Colorstripe'}.get(w2&3,'Unknown')
                    return {'Standard':'IEC 61880 / CGMS-A (Video ID)',
                            'Line':f'L{tv_line}',
                            'Aspect ratio':ar,
                            'CGMS-A':cgms,
                            'Macrovision / APS':aps,
                            'Word0 / Word1 / Word2':f'{w0:02b} / 0x{w1:X} / 0x{w2:02X}',
                            'CRC-6':'Valid'}
    # 2) SMPTE RP 186 Video Index on NTSC Line 14/277 or PAL Line 11/324
    if (not pal and tv_line in (14,277)) or (pal and tv_line in (11,324)):
        # Look for 72-bit (9-byte) RP 186 NRZ burst (Class 1.1..3.1, bit rate ~1.5..6.75 Mbit/s)
        active=np.flatnonzero(y[int(n*0.05):int(n*0.95)]>=thr)
        if len(active)<16:return None
        a0=int(n*0.05)+int(active[0])
        a1=int(n*0.05)+int(active[-1])
        span=a1-a0
        if span<72:return None
        # Check for 24-bit (Class 1.1) or 72-bit (Class 1.1..3.1) synchronous block
        spb=span/72.0
        idx=np.rint(a0+(np.arange(72)+0.5)*spb).astype(int)
        if idx[-1]>=n:return None
        bits=(y[idx]>=thr).astype(int)
        octets=[sum(int(bits[k*8+b])<<b for b in range(8)) for k in range(9)]
        # Reject all-0 / all-FF / trivial periodic test patterns
        if len(set(octets))<=1 or all(o in (0,255) for o in octets):return None
        import vanc
        info=vanc.decode_rp186(octets)
        if info:
            info['Line']=f'L{tv_line}'
            info['Bit span']=f'{span/fs:.2f} us ({72/(span/fs):.2f} Mbit/s)'
            return info
    return None


