import unittest, tempfile, sys
from pathlib import Path
import numpy as np
sys.path.insert(0,str(Path(__file__).resolve().parent))
import analyze
import broadcast as bc
import signal_lab as sl
import vanc

def ham(n):
    return next(i for i,p in enumerate(bc.HAM84) if p==(n,0))

def idl(head,ci,data):
    body=bytes([ci,len(data)])+data
    crc=bc.idl.crc_register(body)
    tail=int(f'{crc:016b}'[::-1],2).to_bytes(2,'little')
    return (bytes(map(ham,head))+body).ljust(40,b'\x55')+tail

def clock(sec):
    return bytes(map(ham,[10,15,4,0]))+bytes([sec&255])+bytes(ham(int(c,16)) for c in f'db0032{sec:07x}')+bytes([ham(0)])*24

def packet_service():
    data=b'\x00\x10\x02\x07\x01\x05\x00\x10\x10\x01\x06\x0d\x00\x01\x00\x00PRbIDXA1939Hi\x00\x10\x03'
    return b''.join([clock(189640578),clock(189640579),idl([8,15,12,6]+[7]*6,2,b'TIDXX\r\n'),
        idl([8,15,12,6]+[7]*6,1,b'TIXXX\r\n'),idl([11,15,12,1,7],0,data)])

def anc(service,payload):
    def word(n):
        return n|(256 if n.bit_count()%2 else 512)
    words=list(map(word,[*service,len(payload),*payload]))
    s=sum(words)&511
    words.append(s|((~s&256)<<1))
    bits=f'{9<<12:030b}'+''.join(format(w,'010b') for w in words)
    bits+='1'*(-len(bits)%8)
    return int(bits,2).to_bytes(len(bits)//8,'big')

def ts():
    cdp=bytes.fromhex('9669114f40000172e1fc41427400010000')
    cdp=cdp[:-1]+bytes([-sum(cdp)%256])
    payload=anc((97,1),cdp)+anc((65,12),b'\1\4\0\1\0\2')
    body=b'\x80\0\0'+payload
    return (b'\x47\x41\x15\x10\0\0\1\xbd'+len(body).to_bytes(2,'big')+body).ljust(188,b'\xff')+b'\x47\x1f\xff\x10'.ljust(188,b'\xff')*4

def dff():
    x=np.full((30,32,2048),52,np.uint8)
    b=np.unpackbits(np.uint8([255,160,255,255,159,255]))
    chips=np.column_stack((b,1-b)).flatten()
    raw=chips[(np.arange(int(48*35.46895))*2/35.46895).astype(int)]
    x[:,[9,25],177:177+len(raw)]=raw*140+52
    return x

class Checks(unittest.TestCase):
    def test_ddr(self):
        a=dff()
        self.assertIn('DFF 1',sl.dff(a[0,9],35.46895))
        self.assertIsNone(sl.dff(a[0,0],35.46895))
    def test_vanc(self):
        with tempfile.TemporaryDirectory() as tmp:
            d=Path(tmp)
            (d/'x.ts').write_bytes(ts())
            counts=vanc.extract(d/'x.ts',d)
            self.assertEqual(len(counts),2)
            self.assertEqual((d/'cc_data.bin').read_bytes(),bytes.fromhex('fc4142'))
            corrupted=bytearray(anc((0x61,1),b'abc'))
            corrupted[9]^=1
            self.assertEqual(list(vanc.anc(corrupted)),[])
    def test_services(self):
        with tempfile.TemporaryDirectory() as tmp:
            d=Path(tmp)
            (d/'x.t42').write_bytes(packet_service())
            info=bc.inspect_packets(bc.t42(d/'x.t42'),d)
            for name in ('RTL','ZDF','ARD','GIS'):
                self.assertTrue(any(name in k for k in info),str(info))
            self.assertEqual(info['GIS · records'],1)
    def test_vir(self):
        fs=14.31818
        t=np.arange(910)/fs
        y=np.select([t<12,t<36,t<48],[0,70,50],default=7.5)
        y+=20*np.cos(t*2*np.pi*3.579545)*(((t>5)&(t<8))|((t>=12)&(t<36)))
        result=sl.vir(y,fs)
        self.assertAlmostEqual(result['saturation %'],100,delta=5)
        self.assertAlmostEqual(result['phase vs burst deg'],0,delta=6)
    def test_echo(self):
        rng=np.random.default_rng(17)
        y=rng.normal(size=900)
        v,_=sl.echoes(y+np.roll(y,48)*.35,16)
        self.assertEqual(v[0][0],3)
    def test_protocol(self):
        rng=np.random.default_rng(6)
        y=np.repeat(rng.integers(0,2,(10,96))*180,16,axis=1)
        self.assertEqual(sl.protocol(y,32)['Mbit/s'],2.0)
    def test_pay(self):
        pattern=np.unpackbits(np.frombuffer(bytes.fromhex('76412940'),np.uint8))
        line=np.zeros(2048)
        line[40:840]=np.repeat(pattern,25)*160
        self.assertTrue(sl.pay({318:np.tile(line,(5,1))},32.03125,False))
    def test_video(self):
        for variant,n,hz in [('1990',4,.8),('1993',10,2)]:
            lines=[]
            for i in range(14):
                y=np.full(2048,32.)
                b=np.unpackbits(np.frombuffer(bytes(range(50+i,50+i+n)),np.uint8),bitorder='little').reshape(-1,8)
                cells=np.column_stack((np.ones(n),1-b,np.zeros(n))).flatten()
                v=cells[(np.arange(int(n*10*35.46895/hz))*hz/35.46895).astype(int)]
                y[160:160+len(v)]+=150*v
                lines.append(y)
            self.assertEqual(bc.video_probe(lines,bc.vd.FMT_BTTV),variant)


    def test_recover1990(self):
        import numpy as np
        def packet(block,data):
            d=b''.join(bytes((v,)) if v>=32 else bytes((24,v^32)) for v in data)
            chk=sum(d)%256
            return bytes((1,36,block+32,32+len(d)))+d+bytes((chk if chk>=32 else chk^255,))
        body=b'Teletext Rescue VideoDat Test'
        stream=(packet(0,len(body).to_bytes(4,'big')+b'\x01DEMO.TXT')*2+packet(1,body)*3+packet(0,b'')+b' '*20)*30
        frames=np.full((len(stream)//24,32,2048),32,np.uint8)
        idx=(np.arange(1773)*.8/35.46895).astype(int)
        for i,row in enumerate(frames):
            for j,l in enumerate((4,5,6,20,21,22)):
                offset=24*i+4*j
                bits=np.unpackbits(np.frombuffer(stream[offset:offset+4],np.uint8),bitorder='little').reshape(4,8)
                cells=np.column_stack((np.ones(4),1-bits,np.zeros(4))).flatten()
                row[l,160:160+len(idx)]=32+150*cells[idx]
        with tempfile.TemporaryDirectory() as temp:
            out=Path(temp)
            frames.tofile(out/'demo.vbi')
            bc.recovery(out/'demo.vbi',out,True,False)
            self.assertEqual(next(out.rglob('DEMO.TXT')).read_bytes(),body)


    def test_recover1993(self):
        import numpy as np
        def packet(i):
            data=b'\x05DEMO TEST DATA!'
            hdr=bytes([1,4,i])
            return b'\x56\xae'+hdr+b'\0\0\0X'+data+(sum(hdr)+sum(data)).to_bytes(2,'little')
        stream=b''.join(packet(i%256) for i in range(500))
        frames=np.full((len(stream)//60,32,2048),32,np.uint8)
        idx=(np.arange(1773)*2/35.46895).astype(int)
        for i,row in enumerate(frames):
            for j,l in enumerate((4,5,6,20,21,22)):
                offset=60*i+10*j
                bits=np.unpackbits(np.frombuffer(stream[offset:offset+10],np.uint8),bitorder='little').reshape(10,8)
                cells=np.column_stack((np.ones(10),1-bits,np.zeros(10))).flatten()
                row[l,160:160+len(idx)]=32+150*cells[idx]
        with tempfile.TemporaryDirectory() as temp:
            out=Path(temp)
            frames.tofile(out/'demo.vbi')
            bc.recovery(out/'demo.vbi',out,True,False)
            self.assertIn('500 Pruefsumme ok',(out/'videodat.log').read_text(encoding='utf8'))

    def test_anc_sdi(self):
        op47=b'\x51\x15\x3a\x02\x90'+bytes(4)+b'\x55\x55\x27'+bytes(range(42))+b'\x74\x00\x01'
        op47+=bytes([-sum(op47)%256])
        encoded=anc((67,2),op47)
        bits=''.join(f'{x:08b}' for x in encoded)
        with tempfile.TemporaryDirectory() as temp:
            out=Path(temp)
            p=out/'x.vanc'
            p.write_bytes(b'\0\0\xff\x03\xff\x03'+b''.join(int(bits[i:i+10],2).to_bytes(2,'little') for i in range(30,30+10*(4+len(op47)),10)))
            self.assertTrue(vanc.extract(p,out))
            self.assertEqual((out/'op47.t42').read_bytes(),bytes(range(42)))

    def test_response(self):
        rng=np.random.default_rng(7)
        ref=rng.normal(size=900)
        peaks,h=sl.response(ref+np.roll(ref,48)*.35,ref,16)
        self.assertAlmostEqual(peaks[0][0],3,delta=.1)
        self.assertAlmostEqual(peaks[0][1],-9,delta=.8)

    def test_dtvcc(self):
        blocks=list(vanc.Dtvcc().feed(bytes([255,2,34,254,65,66]),9000))
        self.assertEqual(blocks,[{'service':1,'data':'4142','pts90k':9000}])

if __name__=='__main__':
    unittest.main()
