"""SMPTE ST 2038 private_stream_1 over MPEG-TS. No external demuxer."""
from collections import Counter

TYPES={(0x61,1):'CEA-708 CDP',(0x61,2):'CEA-608',(0x43,2):'RDD 8 / OP-47',
       (0x41,5):'AFD',(0x41,7):'SCTE-104',(0x60,0x60):'ATC',(0x41,0x0c):'ST 2108-1 HDR',
       (0x41,1):'ST 352 VPID'}
def anc(payload,errors=None):
    if errors is None:errors=Counter()
    pos=0
    while pos+9<=len(payload):
        if payload[pos]==255:
            pos+=1
            continue
        head=int.from_bytes(payload[pos:pos+8],'big')>>4
        if head>>54:break
        line=(head>>42)&2047
        h=(head>>30)&4095
        n=head&255
        size=(60+10*(n+1)+7)//8
        if pos+size>len(payload):
            errors["Truncated ANC"]+=1
            break
        val=int.from_bytes(payload[pos:pos+size],'big')
        words=[(val>>(size*8-40-i*10))&1023 for i in range(n+4)]
        pos+=size
        s=sum(words[:-1])&511
        if words[-1] != (s|((~s&256)<<1)):
            errors["Checksum failure"]+=1
            continue
        if any(((v>>8)^(v>>9))&1==0 or (v&511).bit_count()%2 for v in words[:-1]):
            errors["Parity failure"]+=1
            continue
        did,sdid=words[0]&255,words[1]&255
        yield dict(line=line,offset=h,component='C' if (head>>53)&1 else 'Y',
                   did=f'{did:02X}',sdid=f'{sdid:02X}',service=TYPES.get((did,sdid),'ANC'),
                   data=bytes(w&255 for w in words[3:-1]).hex())

def pes(path):
    with path.open('rb') as f:
        head=f.read(2048)
        sync=next(((i,step) for step in (188,192,204) for i in range(step)
                   if all(head[i+j*step:i+j*step+1]==b'G' for j in range(3))),None)
        if not sync:return
        f.seek(sync[0])
        step=sync[1]
        pending={}
        while True:
            chunk=f.read(step*8192)
            if not chunk:break
            for i in range(0,len(chunk)-187,step):
                if chunk[i]!=71:continue
                pid=((chunk[i+1]&31)<<8)|chunk[i+2]
                start=chunk[i+1]&64
                if not start and pid not in pending:continue
                flags=chunk[i+3]
                if chunk[i+1]&128 or flags&192:
                    pending.pop(pid,None)
                    continue
                if not flags&16:continue
                off=4+(1+chunk[i+4] if flags&32 else 0)
                data=chunk[i+off:i+188]
                if start:
                    pending.pop(pid,None)
                    if data[:4]!=b'\0\0\1\xbd' or len(data)<6:continue
                    pending[pid]=(flags&15,bytearray(data))
                else:
                    cc,b=pending[pid]
                    if (flags&15)!=(cc+1)%16:
                        del pending[pid]
                        continue
                    b.extend(data)
                    pending[pid]=(flags&15,b)
                buf=pending[pid][1]
                length=6+int.from_bytes(buf[4:6],'big')
                if len(buf)<length:continue
                del pending[pid]
                if length<9 or buf[6]&192!=128:continue
                pts=None
                if buf[7]&128 and buf[8]>=5 and length>=14:
                    a=buf[9:14]
                    pts=((a[0]&14)<<29)|(a[1]<<22)|((a[2]&254)<<14)|(a[3]<<7)|(a[4]>>1)
                yield pid,pts,buf[9+buf[8]:length]

def sdi_words(path):
    """Little-endian unpacked ten-bit component words with SMPTE 291 ADF."""
    marker=b'\0\0\xff\x03\xff\x03'
    buf=b''
    with path.open('rb') as f:
        while block:=f.read(1048576):
            buf+=block
            start=0
            while True:
                a=buf.find(marker,start)
                if a<0:
                    buf=buf[-5:]
                    break
                if a+12>len(buf):
                    buf=buf[a:]
                    break
                count=buf[a+10]
                end=a+14+2*count
                if end>len(buf):
                    buf=buf[a:]
                    break
                words=[int.from_bytes(buf[i:i+2],'little') for i in range(a+6,end,2)]
                start=a+6
                if max(words)>1023:continue
                bits='0'*30+''.join(f'{v:010b}' for v in words)
                bits+='1'*(-len(bits)%8)
                yield None,None,int(bits,2).to_bytes(len(bits)//8,'big')

class Dtvcc:
    def __init__(self):
        self.buf=bytearray()
        self.start=None
    def feed(self,triplets,pts):
        for j in range(0,len(triplets)-2,3):
            tag,a,b=triplets[j:j+3]
            if tag&7==7:
                self.buf=bytearray((a,b))
                self.start=pts
            elif tag&7==6 and self.buf:self.buf.extend((a,b))
            else:continue
            if len(self.buf)<(self.buf[0]&63 or 64)*2:continue
            data,self.buf=self.buf,bytearray()
            pos=1
            while pos<len(data):
                service,n=divmod(data[pos],32)
                pos+=1
                if service==7 and pos<len(data):
                    service=data[pos]&63
                    pos+=1
                if pos+n>len(data):break
                if service and n:
                    yield {'service':service,'pts90k':self.start,'data':data[pos:pos+n].hex()}
                pos+=n


def hdr_frames(data):
    import struct
    pos=0
    while pos+2<=len(data):
        kind,n=data[pos:pos+2]
        pos+=2
        frame=data[pos:pos+n]
        if len(frame)!=n:break
        pos+=n
        if kind==0 and n==26 and frame[:2]==b'\x89\x18':
            v=struct.unpack('>8H2I',frame[2:])
            yield {'Primaries xy':[list(v[i:i+2]) for i in (0,2,4)],
                   'White xy':list(v[6:8]),'xy scale':50000,
                   'Max / min luminance (cd/m2)':[x/10000 for x in v[8:]]}
        elif kind==1 and n==6 and frame[:2]==b'\x90\x04':
            cll,fall=struct.unpack('>HH',frame[2:])
            yield {'MaxCLL':cll,'MaxFALL':fall}
        else:yield {'Frame type':kind,'Payload':frame.hex()}

class CaptionScreen:
    """Plain text preview. Keep eight windows, without font and effect rendering."""
    def __init__(self):
        self.current=0
        self.windows=['']*8
        self.visible=1

    def update(self,data):
        i=0
        while i<len(data):
            c=data[i]
            i+=1
            w=self.current
            text=self.windows[w]
            if c==16:
                if i>=len(data):break
                ext=data[i]
                i+=1
                if ext<32:i+=ext//8
                elif 128<=ext<144:i+=4+(ext>=136)
                elif 144<=ext<160:
                    if i>=len(data):break
                    i+=1+(data[i]&63)
                else:text+={32:' ',33:' ',37:'…',42:'Š',48:'█',49:'‘',50:'’',51:'“',52:'”',53:'•',58:'š',61:'℠',63:'Ÿ',160:'㏄'}.get(ext,'�')
            elif c<32:
                if c==8:text=text[:-1]
                elif c==13:text+='\n'
                elif c==14:text=text[:text.rfind('\n')+1]
                elif c==12:text=''
                elif c>=17:i+=1 if c<24 else 2
            elif c<128 or c>=160:text+='♪' if c==127 else chr(c)
            elif c<136:self.current=c-128
            elif c<=140:
                if i>=len(data):break
                mask=data[i]
                i+=1
                if c in (136,140):
                    for j in range(8):
                        if mask>>j&1:self.windows[j]=''
                if c==137:self.visible|=mask
                if c in (138,140):self.visible&=~mask
                if c==139:self.visible^=mask
                continue
            elif c==143:
                self.__init__()
                continue
            elif c>=152:
                if i+6>len(data):break
                self.current=c-152
                mask=1<<self.current
                self.visible=(self.visible&~mask)|(mask if data[i]&32 else 0)
                i+=6
            else:i+={141:1,144:2,145:3,146:2,151:4}.get(c,0)
            self.windows[w]=text[-2048:]
        return '\n'.join(t.strip() for j,t in enumerate(self.windows) if self.visible>>j&1 and t.strip())

def timestamp(ticks):
    seconds,ms=divmod(round(ticks/90),1000)
    minutes,s=divmod(seconds,60)
    h,m=divmod(minutes,60)
    return f'{h:02}:{m:02}:{s:02},{ms:03}'

class Subtitle:
    def __init__(self,path):
        self.path=path
        self.screen=CaptionScreen()
        self.previous=''
        self.start=None
        self.preview=[]
        self.count=0

    def close_cue(self,end):
        if self.previous and self.start is not None and end>self.start:
            with self.path.open('a' if self.count else 'w',encoding='utf8') as f:
                self.count+=1
                print(self.count,timestamp(self.start)+' --> '+timestamp(end),self.previous,'',sep='\n',file=f)

    def feed(self,block,origin):
        text=self.screen.update(bytes.fromhex(block['data']))
        if text==self.previous:return
        pts=block['pts90k']
        if pts is not None:
            t=(pts-origin)%(1<<33)
            if t>(1<<32):return
            self.close_cue(t)
            self.start=t
        self.previous=text
        if text and len(self.preview)<60:self.preview.append(text)

AFD_NAMES={
    (0,0):'Undefined (4:3)',(0,2):'Box 16:9 top',(0,3):'Box 14:9 top',(0,4):'Box >16:9 center',
    (0,8):'Full frame 4:3',(0,9):'Full frame 4:3',(0,10):'16:9 letterbox (protected)',
    (0,11):'14:9 letterbox center',(0,13):'4:3 shoot & protect 14:9',(0,14):'16:9 shoot & protect 14:9',
    (0,15):'16:9 shoot & protect 4:3',
    (1,0):'Undefined (16:9)',(1,2):'Full frame 16:9',(1,3):'14:9 pillarbox',(1,4):'Box >16:9 center',
    (1,8):'Full frame 16:9',(1,9):'4:3 pillarbox center',(1,10):'16:9 full (protected)',
    (1,11):'14:9 pillarbox center',(1,13):'4:3 shoot & protect 14:9',(1,14):'16:9 shoot & protect 14:9',
    (1,15):'16:9 shoot & protect 4:3',
}

def decode_afd(data):
    """SMPTE ST 2016-3 Active Format Description & Bar Data (DID 0x41 / SDID 0x05)."""
    if len(data)<1:return None
    afd=(data[0]>>3)&15
    ar=1 if (data[0]>>2)&1 else 0
    out={'Coded frame':'16:9' if ar else '4:3',
         'AFD':f'{afd:04b} ({AFD_NAMES.get((ar,afd),"Reserved")})'}
    if len(data)>=8:
        flags=data[3]
        v1=int.from_bytes(data[4:6],'big')
        v2=int.from_bytes(data[6:8],'big')
        bars=[]
        if flags&0x80:bars.append(f'Top={v1}')
        if flags&0x40:bars.append(f'Bottom={v2}')
        if flags&0x20:bars.append(f'Left={v1}')
        if flags&0x10:bars.append(f'Right={v2}')
        if bars:out['Bar data']=', '.join(bars)
    return out

def decode_atc(data):
    """SMPTE ST 12-2 Ancillary Timecode (DID 0x60 / SDID 0x60)."""
    if len(data)<16:return None
    nib=[(b>>4)&15 for b in data[:16]]
    dbb1=sum(((data[i]>>3)&1)<<i for i in range(8))
    kind={0:'ATC_LTC',1:'ATC_VITC1',2:'ATC_VITC2'}.get(dbb1,f'DBB1=0x{dbb1:02X}')
    fu,ft=nib[0],nib[2]&3
    df=bool(nib[2]&4)
    su,st=nib[4],nib[6]&7
    mu,mt=nib[8],nib[10]&7
    hu,ht=nib[12],nib[14]&3
    ff,ss,mm,hh=ft*10+fu,st*10+su,mt*10+mu,ht*10+hu
    if hh>23 or mm>59 or ss>59 or ff>29:return None
    sep=';' if df else ':'
    return kind,f'{hh:02d}:{mm:02d}:{ss:02d}{sep}{ff:02d}'

def decode_rp186(octets):
    """SMPTE RP 186 Video Index (Class 1.1..3.1, 3 octets per class)."""
    if len(octets)<3:return None
    b0,b1,b2=octets[0],octets[1],octets[2]
    scan={0:'4:2:2 interlaced',1:'4:2:2 progressive',2:'4:4:4 interlaced',3:'4:4:4 progressive'}.get(b0&3,'Unknown')
    ar='16:9' if (b0>>2)&1 else '4:3'
    afd=(b0>>3)&15
    out={'Standard':'SMPTE RP 186 Video Index',
         'Class 1.1 Scanning':scan,
         'Class 1.1 Aspect ratio':ar,
         'Class 1.1 Format / AFD':f'{afd:04b} ({AFD_NAMES.get((1 if ar=="16:9" else 0,afd),"Custom/Reserved")})',
         'Class 1.1 Octets':f'{b0:02X} {b1:02X} {b2:02X}'}
    if len(octets)>=6:
        c2=octets[3:6]
        col={0:'Unspecified',1:'Rec. 709',2:'Rec. 601 (525)',3:'Rec. 601 (625)',4:'SMPTE 240M'}.get(c2[0]&7,f'Code {c2[0]&7}')
        out['Class 2.1 Colorimetry']=col
        out['Class 2.1 Octets']=f'{c2[0]:02X} {c2[1]:02X} {c2[2]:02X}'
    if len(octets)>=9:
        c3=octets[6:9]
        xfer={0:'Unspecified',1:'Rec. 709',2:'Linear',3:'SMPTE 240M'}.get(c3[0]&7,f'Code {c3[0]&7}')
        out['Class 3.1 Transfer']=xfer
        out['Class 3.1 Octets']=f'{c3[0]:02X} {c3[1]:02X} {c3[2]:02X}'
    return out

def extract(path,out,views=None):
    from contextlib import ExitStack
    if views is None:views={}
    counts=Counter()
    errors=Counter()
    decoders={}
    origins={}
    sequence={}
    captions={}
    packets=[]
    op_lines=Counter()
    source=sdi_words if path.suffix.lower()=='.vanc' else pes
    streams={}
    with ExitStack() as stack:
        def write(name,buf):
            if name not in streams:streams[name]=stack.enter_context((out/name).open('wb'))
            streams[name].write(buf)
        for pid,pts,payload in source(path):
            label='SDI' if pid is None else f'PID {pid}'
            if pts is not None:origins.setdefault(pid,pts)
            for x in anc(payload,errors):
                service=x['service']
                data=bytes.fromhex(x['data'])
                counts[f"{label} · {service} · {x['did']}/{x['sdid']}"]+=1
                if len(packets)<100:
                    where=f"L{x['line']} {x['component']} +{x['offset']}" if pid is not None else 'ADF'
                    packets.append(f"{label}  {where}  PTS {pts if pts is not None else '-'}  {service}  {x['data'][:100]}")
                if service=='RDD 8 / OP-47':
                    lines=[i for i in data[4:9] if i]
                    if data[:2]!=b'\x51\x15' or len(data)<13 or data[2]!=len(data) or len(data)!=13+45*len(lines) or sum(data)%256:
                        errors['Invalid OP-47 SDP']+=1
                        continue
                    for i,v in enumerate(lines):
                        write('op47.t42',data[12+45*i:54+45*i])
                        op_lines[f"{label} · field bit {v>>7} · L{v&31}"]+=1
                elif service=='CEA-708 CDP':
                    if len(data)<11 or data[:2]!=b'\x96\x69' or data[2]!=len(data) or sum(data)%256:
                        errors['Invalid CDP']+=1
                        decoders.pop(pid,None)
                        continue
                    seq=int.from_bytes(data[5:7],'big')
                    if pid in sequence and seq!=(sequence[pid]+1)%65536:
                        errors[label+' / CDP sequence gaps']+=1
                        decoders.pop(pid,None)
                    sequence[pid]=seq
                    p=7+(5 if data[4]&128 else 0)
                    if not data[4]&64:continue
                    if p+2>len(data)-4 or data[p]!=114 or p+2+3*(data[p+1]&31)>len(data)-4:
                        errors['Truncated cc_data']+=1
                        continue
                    triplets=data[p+2:p+2+3*(data[p+1]&31)]
                    write('cc_data.bin',triplets)
                    if pid not in decoders:decoders[pid]=Dtvcc()
                    for block in decoders[pid].feed(triplets,pts):
                        key=f"{label.replace(' ','')}_service_{block['service']}"
                        if key not in captions:captions[key]=Subtitle(out/f'708_{key}.srt')
                        captions[key].feed(block,origins.get(pid))
                elif service=='ST 2108-1 HDR':
                    for meta in hdr_frames(data):
                        views.setdefault(f'HDR · {label}',{}).update(meta)
                elif service=='AFD':
                    meta=decode_afd(data)
                    if meta:views.setdefault(f'AFD / RP 186 · {label}',{}).update(meta)
                elif service=='ATC':
                    tc=decode_atc(data)
                    if tc:
                        sec=views.setdefault(f'ATC Timecode · {label}',{})
                        sec.setdefault(tc[0]+' (first)',tc[1])
                        sec[tc[0]+' (last)']=tc[1]
                elif service=='CEA-608' and len(data)>=3:
                    write('cea608.bin',data)
    if packets:views['ANC packets']={'First 100 valid packets':packets}
    if op_lines:views['OP-47']=dict(op_lines)
    for key,sub in captions.items():
        if sub.start is not None:sub.close_cue(sub.start+270000)
        views['CEA-708 · '+key]={'Screen changes':sub.preview,'Timed cues':sub.count}
    if errors:views['ANC diagnostics']=dict(errors)
    return dict(counts)

