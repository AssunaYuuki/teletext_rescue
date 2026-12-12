"""ETSI EN 300 163 (NICAM 728) decoder: Stereo, Dual Mono, Mono+Data, Data, AD0..AD10, auto bit-alignment."""
from collections import Counter
import wave
import numpy as np

MODES={0:'Stereo',1:'Stereo (switch)',2:'Dual mono',3:'Dual mono (switch)',
       4:'Mono + data',5:'Mono + data (switch)',6:'Data',7:'Data (switch)'}
BASE_MODE={0:0,1:0,2:2,3:2,4:4,5:4,6:6,7:6}
INDEX=np.arange(704)*16%703
INDEX[-1]=703
SHIFTS=np.array([2,2,2,3,2,4,5,6])
WEIGHTS=1<<np.arange(10)
FAW_BITS=np.array([0,1,0,0,1,1,1,0],dtype=np.uint8) # 0x4E

def prbs():
    state=511
    seq=[]
    for _ in range(720):
        bit=(state^(state>>4))&1
        seq.append(bit)
        state=(state>>1)|(bit<<8)
    return np.packbits(seq)

MASK=prbs()

def _j17_taps():
    # Matched-z approximation to inverse J.17, unity gain at DC.
    pole=np.exp(-3000/32000)
    zero=np.exp(-3000*np.sqrt(75)/32000)
    gain=(1-pole)/(1-zero)
    return np.r_[gain,gain*(pole-zero)*pole**np.arange(100)]

def _score_candidate(bits,pos,inverted):
    """Score a candidate FAW alignment using first up to 8 frames (lower is better)."""
    nf=min(8,(len(bits)-pos)//728)
    if nf<5:
        return 10**9
    seg=bits[pos:pos+nf*728].reshape(nf,728)
    if inverted:
        seg=seg^1
    frames=np.packbits(seg,axis=1)
    clear=frames[:,1:]^MASK
    control=clear[:,0]
    mode=(control>>4)&7
    base=np.array([BASE_MODE[int(m)] for m in mode],dtype=np.uint8)
    mode_penalty=float(np.count_nonzero(base!=base[0]))*20.0
    if base[0]==0:
        _,_,bad=unpack(frames)
        return float(bad.mean())+mode_penalty
    if base[0]==2:
        _,bad=unpack_mono(clear)
        return float(bad.mean())+mode_penalty
    if base[0]==4:
        _,bad=unpack_mono(clear)
        return float(min(bad[0::2].mean(),bad[1::2].mean()))+mode_penalty
    return mode_penalty+2.0

def _find_alignment(prefix):
    """Locate 5 consecutive 91-byte NICAM frames (FAW=0x4E).
    Returns (byte_offset, bit_offset, bitorder, inverted) or None."""
    if len(prefix)<455:
        return None
    buf=np.frombuffer(prefix,dtype=np.uint8)
    best=None
    best_score=10**9
    # Fast path: byte-aligned MSB-first normal polarity.
    for i in range(len(prefix)-364):
        if prefix[i:i+365:91]==b'\x4e'*5:
            bits=np.unpackbits(buf[i:i+min(len(prefix)-i,8*91)],bitorder='big')
            sc=_score_candidate(bits,0,False)
            if sc<best_score:
                best_score=sc
                best=(i,0,'big',False)
                if sc<=4:
                    return best
    for bitorder in ('big','little'):
        bits=np.unpackbits(buf,bitorder=bitorder)
        n=len(bits)-5*728+720
        if n<=0:
            continue
        for inverted in (False,True):
            target=(1-FAW_BITS) if inverted else FAW_BITS
            m=np.ones(n,dtype=bool)
            for k in range(8):
                m&=(bits[k:k+n]==target[k])
            hits=np.flatnonzero(m)
            checked=0
            for pos in hits:
                ok=True
                for f in range(1,5):
                    p=pos+f*728
                    if p+8>len(bits) or not np.array_equal(bits[p:p+8],target):
                        ok=False
                        break
                if ok:
                    sc=_score_candidate(bits,int(pos),inverted)
                    if sc<best_score:
                        best_score=sc
                        best=(int(pos//8),int(pos%8),bitorder,inverted)
                        if sc==0:
                            return best
                    checked+=1
                    if checked>=8:
                        break
    return best

def _iter_aligned_frames(path,byte_off,bit_off,bitorder,inverted,chunk_frames=2048):
    """Yield chunks of shape (M, 91) uint8 aligned MSB-first frames."""
    size=path.stat().st_size
    if bit_off==0 and bitorder=='big' and not inverted:
        count=(size-byte_off)//91
        raw=np.memmap(path,mode='r',dtype=np.uint8,offset=byte_off,shape=(count,91))
        for start in range(0,count,chunk_frames):
            yield raw[start:start+chunk_frames]
        return
    # Bit-shifted / LSB-first / inverted path: stream in chunks
    total_bits=(size-byte_off)*8-bit_off
    count=total_bits//728
    with path.open('rb') as f:
        f.seek(byte_off)
        rem_bits=np.empty(0,dtype=np.uint8)
        first=True
        emitted=0
        read_bytes=chunk_frames*91+4
        while emitted<count:
            raw_chunk=f.read(read_bytes)
            if not raw_chunk:
                break
            b=np.unpackbits(np.frombuffer(raw_chunk,dtype=np.uint8),bitorder=bitorder)
            if inverted:
                b^=1
            if first:
                b=b[bit_off:]
                first=False
            if len(rem_bits):
                b=np.concatenate([rem_bits,b])
            n_frames=min(len(b)//728,count-emitted)
            if n_frames<=0:
                rem_bits=b
                continue
            used=n_frames*728
            packed=np.packbits(b[:used].reshape(n_frames,728),axis=1)
            rem_bits=b[used:]
            emitted+=n_frames
            yield packed

def unpack(frames):
    """Unpack stereo frames (kept public for compatibility)."""
    clear=frames[:,1:]^MASK
    control=clear[:,0]
    bits=np.unpackbits(clear[:,2:],axis=1)[:,INDEX].reshape(-1,32,2,11)
    parity=np.bitwise_xor.reduce(bits[:,:,:,4:],axis=-1)
    code=(parity[:,:27].reshape(-1,9,3,2).sum(axis=1)>=5)
    expected=np.zeros_like(parity)
    expected[:,:27]=np.tile(code,(1,9,1))
    bad=(parity!=expected).sum(axis=(1,2))
    scale=code[:,0]*4+code[:,1]*2+code[:,2]
    unsigned=bits[:,:,:,:10]@WEIGHTS
    pcm=((unsigned^512)-512)<<SHIFTS[scale][:,None,:]
    return control,pcm,bad

def unpack_mono(clear):
    """Unpack 64 sequential mono samples (2x32-sample blocks) per frame (EN 300 163 §4.4)."""
    bits=np.unpackbits(clear[:,2:],axis=1)[:,INDEX].reshape(-1,64,11)
    parity=np.bitwise_xor.reduce(bits[:,:,4:],axis=-1) # (N, 64)
    code0=(parity[:,0:27].reshape(-1,9,3).sum(axis=1)>=5)
    code1=(parity[:,27:54].reshape(-1,9,3).sum(axis=1)>=5)
    expected=np.zeros_like(parity)
    expected[:,0:27]=np.tile(code0,(1,9))
    expected[:,27:54]=np.tile(code1,(1,9))
    bad=(parity!=expected).sum(axis=1)
    scale0=code0[:,0]*4+code0[:,1]*2+code0[:,2]
    scale1=code1[:,0]*4+code1[:,1]*2+code1[:,2]
    unsigned=bits[:,:,:10]@WEIGHTS
    signed=(unsigned^512)-512
    pcm=np.empty_like(signed)
    pcm[:,:32]=signed[:,:32]<<SHIFTS[scale0][:,None]
    pcm[:,32:]=signed[:,32:]<<SHIFTS[scale1][:,None]
    return pcm,bad

class _WavWriter:
    def __init__(self,temp_path,final_path,channels,taps):
        self.temp=temp_path
        self.final=final_path
        self.channels=channels
        self.taps=taps
        self.history=np.zeros((len(taps)-1,channels))
        self.wav=None
        self.frames_written=0
        self.peak=0
        self._sum_l2=0.0
        self._sum_r2=0.0
        self._sum_lr=0.0

    def _ensure_open(self,pad_samples):
        if self.wav is not None:
            return
        self.wav=wave.open(str(self.temp),'wb')
        self.wav.setparams((self.channels,2,32000,0,'NONE','not compressed'))
        if pad_samples>0:
            chunk=min(pad_samples,65536)
            zeros=bytes(chunk*self.channels*2)
            rem=pad_samples
            while rem>0:
                n=min(rem,chunk)
                self.wav.writeframesraw(zeros[:n*self.channels*2])
                rem-=n

    def write(self,samples,pad_samples=0):
        # samples: (M, channels) int array before J.17 de-emphasis
        self._ensure_open(pad_samples)
        joined=np.vstack([self.history,samples])
        self.history=joined[-len(self.history):]
        audio=np.column_stack([np.convolve(c,self.taps,'valid') for c in joined.T])
        clipped=np.rint(audio).clip(-32768,32767).astype('<i2')
        self.wav.writeframesraw(clipped.tobytes())
        self.frames_written+=len(clipped)
        if len(clipped):
            mx=int(np.max(np.abs(clipped.astype(np.int32))))
            if mx>self.peak:
                self.peak=mx
            if self.channels==2:
                fl=clipped[:,0].astype(np.float64)
                fr=clipped[:,1].astype(np.float64)
                self._sum_l2+=float(np.dot(fl,fl))
                self._sum_r2+=float(np.dot(fr,fr))
                self._sum_lr+=float(np.dot(fl,fr))

    def finish(self):
        if self.wav is None:
            return False
        self.wav.close()
        self.wav=None
        self.temp.replace(self.final)
        return True

    def close_abort(self):
        if self.wav is not None:
            self.wav.close()
            self.wav=None
        self.temp.unlink(missing_ok=True)

    def correlation(self):
        denom=np.sqrt(self._sum_l2*self._sum_r2)
        return float(np.clip(self._sum_lr/denom,-1.0,1.0)) if denom>1.0 else None

def decode(path,out):
    # Lock to five successive frame alignment words (auto bit-shift / LSB / polarity).
    with path.open('rb') as f:
        prefix=f.read(262144)
    aligned=_find_alignment(prefix)
    if aligned is None:
        return {'Status':'No frame lock','Input':'NICAM 728 bitstream (.nicam), at least five complete 91-byte frames'},None
    byte_off,bit_off,bitorder,inverted=aligned
    size=path.stat().st_size
    total_bits=(size-byte_off)*8-bit_off
    count=total_bits//728
    if count<5:
        return {'Status':'Truncated input'},None

    taps=_j17_taps()
    w_stereo=_WavWriter(out/'nicam.partial',out/'nicam.wav',2,taps)
    w_chA=_WavWriter(out/'nicam_chA.partial',out/'nicam_chA.wav',1,taps)
    w_chB=_WavWriter(out/'nicam_chB.partial',out/'nicam_chB.wav',1,taps)
    w_mono=_WavWriter(out/'nicam_mono.partial',out/'nicam_mono.wav',1,taps)
    data_chunks=[]
    ad_chunks=[]

    modes=Counter()
    c4_counts=Counter()
    c3_switches=0
    ad_nonzero=0
    preview=None
    preview_kind=None
    stereo_errors=dual_errors=mono_errors=0
    missing=muted=phase_errors=0
    previous=np.empty(0,np.uint8)
    odd_phase=None # frame_index % 2 that corresponds to odd frame (M1)
    prev_c0=None
    global_idx=0

    try:
        for frame in _iter_aligned_frames(path,byte_off,bit_off,bitorder,inverted,2048):
            nf=len(frame)
            clear=frame[:,1:]^MASK
            control=clear[:,0]
            lock=frame[:,0]==78
            missing+=int((~lock).sum())

            mode_raw=(control>>4)&7
            base=np.array([BASE_MODE[int(m)] for m in mode_raw],dtype=np.uint8)
            for m in np.unique(mode_raw[lock]):
                modes[MODES.get(int(m),'Reserved')]+=int(((mode_raw==m)&lock).sum())
            c3_switches+=int(((mode_raw&1)&lock).sum())

            c4=(control>>3)&1
            c4_counts[1]+=int(((c4==1)&lock).sum())
            c4_counts[0]+=int(((c4==0)&lock).sum())

            # Additional data AD0..AD10 (11 bits per frame)
            ad_hi=control&7
            ad_lo=clear[:,1]
            ad_vals=(ad_hi.astype(np.uint16)<<8)|ad_lo.astype(np.uint16)
            nz_ad=lock&(ad_vals!=0)
            if nz_ad.any():
                ad_nonzero+=int(nz_ad.sum())
                ad_chunks.append(ad_vals[nz_ad].astype('<u2').tobytes())

            # C0 8-frame toggle sequence & odd-frame phase detection
            c0=control>>7
            flags=np.r_[previous,c0]
            phase_errors+=int(np.count_nonzero(flags[8:]==flags[:-8]))
            previous=flags[-8:]
            if odd_phase is None:
                c0_seq=c0 if prev_c0 is None else np.r_[prev_c0,c0]
                diffs=np.flatnonzero(c0_seq[1:]!=c0_seq[:-1])
                if len(diffs):
                    # First transition index in global coordinates is an odd frame (1 or 9)
                    trans_global=global_idx+(int(diffs[0]) if prev_c0 is not None else int(diffs[0])+1)
                    odd_phase=trans_global&1
            prev_c0=int(c0[-1])
            frame_is_odd=((np.arange(global_idx,global_idx+nf)&1)==(0 if odd_phase is None else odd_phase))

            # 1) Stereo (mode 0/1)
            stereo_mask=lock&(base==0)
            if stereo_mask.any() or w_stereo.wav is not None:
                _,pcm_st,bad_st=unpack(frame)
                stereo_errors+=int(bad_st[stereo_mask].sum())
                good_st=stereo_mask&(bad_st<=6)
                muted+=int((stereo_mask&~good_st).sum())
                if good_st.any() or w_stereo.wav is not None:
                    pcm_st[~good_st]=0
                    if preview is None and good_st.any():
                        j=int(np.flatnonzero(good_st)[0])
                        preview=pcm_st[j:j+32].reshape(-1,2).copy()
                        preview_kind='stereo'
                    w_stereo.write(pcm_st.reshape(-1,2),pad_samples=global_idx*32)

            # 2) Dual Mono (mode 2/3): odd frames = Ch A (M1), even frames = Ch B (M2)
            dual_mask=lock&(base==2)
            if dual_mask.any():
                pcm_m,bad_m=unpack_mono(clear[dual_mask])
                dual_errors+=int(bad_m.sum())
                good_m=bad_m<=12
                muted+=int((~good_m).sum())
                pcm_m[~good_m]=0
                is_odd_dual=frame_is_odd[dual_mask]
                a_frames=pcm_m[is_odd_dual]
                b_frames=pcm_m[~is_odd_dual]
                if len(a_frames):
                    w_chA.write(a_frames.reshape(-1,1))
                if len(b_frames):
                    w_chB.write(b_frames.reshape(-1,1))
                if preview is None and (len(a_frames) or len(b_frames)):
                    pa=a_frames[:16].reshape(-1) if len(a_frames) else np.zeros(1024,dtype=np.int32)
                    pb=b_frames[:16].reshape(-1) if len(b_frames) else np.zeros(1024,dtype=np.int32)
                    n_prev=min(len(pa),len(pb))
                    if n_prev>0:
                        preview=np.column_stack([pa[:n_prev],pb[:n_prev]]).copy()
                        preview_kind='dual'

            # 3) Mono + 352 kbit/s Data (mode 4/5): odd frames = Mono, even frames = Data
            md_mask=lock&(base==4)
            if md_mask.any():
                m_sel=md_mask&frame_is_odd
                d_sel=md_mask&(~frame_is_odd)
                if m_sel.any():
                    pcm_m,bad_m=unpack_mono(clear[m_sel])
                    mono_errors+=int(bad_m.sum())
                    good_m=bad_m<=12
                    muted+=int((~good_m).sum())
                    pcm_m[~good_m]=0
                    w_mono.write(pcm_m.reshape(-1,1))
                    if preview is None and good_m.any():
                        j=int(np.flatnonzero(good_m)[0])
                        pm=pcm_m[j:j+16].reshape(-1)
                        preview=np.column_stack([pm,pm]).copy()
                        preview_kind='mono'
                if d_sel.any():
                    data_chunks.append(clear[d_sel,2:].tobytes())

            # 4) Data only (mode 6/7): 704 kbit/s
            data_mask=lock&(base==6)
            if data_mask.any():
                data_chunks.append(clear[data_mask,2:].tobytes())

            global_idx+=nf
    except Exception:
        w_stereo.close_abort()
        w_chA.close_abort()
        w_chB.close_abort()
        w_mono.close_abort()
        raise

    has_stereo=w_stereo.finish()
    has_chA=w_chA.finish()
    has_chB=w_chB.finish()
    has_mono=w_mono.finish()

    align_desc=('MSB-first' if bitorder=='big' else 'LSB-first')
    if bit_off:
        align_desc+=f', bit offset {bit_off}'
    else:
        align_desc+=', byte-aligned'
    if inverted:
        align_desc+=', inverted'

    info={
        'Frames':count,
        'Seconds':round(count/1000,3),
        'Bit alignment':align_desc,
        'Sync errors':missing,
        'Muted frames':muted,
        'Modes':dict(modes),
        'C0 sequence errors':phase_errors,
        'Stereo parity errors':stereo_errors,
        'Leading bytes':byte_off,
        'Trailing bytes':(total_bits%728)//8,
    }
    if dual_errors or has_chA or has_chB:
        info['Dual mono parity errors']=dual_errors
    if mono_errors or has_mono:
        info['Mono parity errors']=mono_errors
    if c3_switches:
        info['Config change flags (C3)']=c3_switches
    if c4_counts[1] and not c4_counts[0]:
        info['Reserve sound (C4)']='Same as analogue FM/AM'
    elif c4_counts[0] and not c4_counts[1]:
        info['Reserve sound (C4)']='Different from analogue (or data)'
    elif c4_counts[0] and c4_counts[1]:
        info['Reserve sound (C4)']=f'Mixed (same: {c4_counts[1]}, diff: {c4_counts[0]})'
    if ad_nonzero:
        ad_path=out/'nicam_ad.bin'
        ad_path.write_bytes(b''.join(ad_chunks))
        info['Additional data (AD0..AD10)']=f'{ad_nonzero} non-zero frames -> nicam_ad.bin'

    if has_stereo:
        info['Stereo audio']='nicam.wav / 32 kHz / PCM 16-bit / J.17 de-emphasis'
        if w_stereo.peak>0:
            info['Peak level']=f'{20*np.log10(w_stereo.peak/32768.0):.1f} dBFS'
        corr=w_stereo.correlation()
        if corr is not None:
            info['Stereo correlation']=f'{corr:+.3f}'
    if has_chA or has_chB:
        parts=[]
        if has_chA:parts.append(f'nicam_chA.wav ({w_chA.frames_written/32000:.2f} s)')
        if has_chB:parts.append(f'nicam_chB.wav ({w_chB.frames_written/32000:.2f} s)')
        info['Dual mono audio']=', '.join(parts)+' / 32 kHz mono 16-bit / J.17'
    if has_mono:
        info['Mono audio']=f'nicam_mono.wav ({w_mono.frames_written/32000:.2f} s) / 32 kHz mono 16-bit / J.17'
    if data_chunks:
        raw_data=b''.join(data_chunks)
        (out/'nicam_data.bin').write_bytes(raw_data)
        info['Data channel']=f'nicam_data.bin ({len(raw_data)} bytes)'

    if not (has_stereo or has_chA or has_chB or has_mono or data_chunks):
        info['Audio']='No usable audio or data frames'
    if preview_kind:
        info['Preview channel']=preview_kind
    return info,preview
