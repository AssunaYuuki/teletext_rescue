from test_lab import ham
import airtime,nicam
import numpy as np
from datetime import date
import tempfile,wave,unittest
from pathlib import Path

def stereo(frames):
    # Serial bit fixture: two separate sine waves, scale 7 and scale 5.
    output=bytearray()
    scrambler=[1]*9
    for i in range(720):scrambler.append(scrambler[-9]^scrambler[-5])
    for k in range(frames):
        payload=[0]*704
        loc=0
        for i in range(64):
            scale=5 if i%2 else 7
            v=round(210*np.sin(2*np.pi*(32*k+i//2)*(i%2+1)/32))&1023
            parity=(v>>4).bit_count()%2
            if i<54:parity^=(scale>>(2-(i//2)%3))&1
            v|=parity<<10
            for j in range(11):
                payload[loc]=(v>>j)&1
                loc+=16
                if loc>=704:loc-=703
        bits=[1-(k//8)%2]+[0]*15+payload
        output.append(78)
        output.extend(np.packbits(np.bitwise_xor(bits,scrambler[9:])).tobytes())
    return bytes(output)

def clock(second):
    m=(date(1996,2,1)-date(1858,11,17)).days
    p=bytearray(42)
    p[:3]=bytes(map(ham,[0,15,0]))
    p[11]=4
    digits=[0]+[int(v)+1 for v in f'{m:05d}2330{second:02d}']
    p[12:18]=bytes(a*16+b for a,b in zip(digits[::2],digits[1::2]))
    return bytes(p)

class TestAir(unittest.TestCase):
    def test_utc(self):
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'bad_name_2020.t42'
            p.write_bytes(clock(3)+clock(4)+clock(72))
            d,_=airtime.inspect(p,'',p.parent)
            self.assertEqual(d['Date'],'1996-02-02')
            self.assertEqual(d['Observations'],2)
            self.assertEqual(d['Status'],'Clock advances')
    def test_headers(self):
        for s,expected in [('World Thu 01 Feb 18:03:17','--02-01'),('RAI Me 14 Mag 08:33:32','--05-14'),
                           ('TV 1997.05.14 08:34:17','1997-05-14'),('31.02.97 01:00:10',None)]:
            self.assertEqual(airtime.header(bytes(10)+s.encode()),expected)
    def test_xds(self):
        d,_=airtime.inspect(None,'XDS Misc time of day 17:25 UTC, 5/3/1994',None)
        self.assertEqual(d['Date'],'1994-05-03')
    def test_audio(self):
        with tempfile.TemporaryDirectory() as tmp:
            out=Path(tmp)
            p=out/'audio.t42'
            packets=[bytes(map(ham,[channel,15,sb,3]))+bytes(range(38)) for channel,sb in [(4,0),(12,2),(12,7)]]
            p.write_bytes(b''.join(packets)*2)
            airtime.inspect(p,'',out)
            self.assertFalse(list(out.glob('*.bin')))
            p.write_bytes(b''.join(packets)*5)
            _,audio=airtime.inspect(p,'',out)
            self.assertEqual(audio['Status'],'Audio payload found')
            for name in ('audetel','audio12_single','audio12_dual'):
                self.assertEqual((out/(name+'.bin')).read_bytes(),bytes(range(38))*5)
    def test_nicam(self):
        with tempfile.TemporaryDirectory() as tmp:
            out=Path(tmp)
            p=out/'music.nicam'
            p.write_bytes(b'junk'+stereo(100))
            info,preview=nicam.decode(p,out)
            self.assertEqual(info['Stereo parity errors'],0)
            self.assertEqual(info['C0 sequence errors'],0)
            self.assertEqual(preview.max(axis=0).tolist(),[210*64,210*16])
            with wave.open(str(out/'nicam.wav'),'rb') as f:
                self.assertEqual((f.getframerate(),f.getnframes(),f.getnchannels()),(32000,3200,2))
                y=np.frombuffer(f.readframes(3200),'<i2').reshape(-1,2)
                self.assertEqual(abs(np.fft.rfft(y,axis=0)).argmax(0).tolist(),[100,200])
    def test_nicam_invalid(self):
        with tempfile.TemporaryDirectory() as tmp:
            out=Path(tmp)
            p=out/'no.nicam'
            p.write_bytes(bytes(1000))
            self.assertIsNone(nicam.decode(p,out)[1])
            self.assertFalse((out/'nicam.wav').exists())
    def test_nicam_bit_shifted_lsb_inverted(self):
        with tempfile.TemporaryDirectory() as tmp:
            out=Path(tmp)
            raw=stereo(40)
            bits=np.unpackbits(np.frombuffer(raw,dtype=np.uint8),bitorder='big')
            shifted=np.concatenate([np.array([1,0,1],dtype=np.uint8),bits^1,np.zeros(5,dtype=np.uint8)])
            p=out/'shifted.nicam'
            p.write_bytes(np.packbits(shifted,bitorder='little').tobytes())
            info,preview=nicam.decode(p,out)
            self.assertEqual(info['Stereo parity errors'],0)
            self.assertIn('LSB-first',info['Bit alignment'])
            self.assertIn('inverted',info['Bit alignment'])
            self.assertEqual(preview.max(axis=0).tolist(),[210*64,210*16])
    def test_nicam_dual_mono(self):
        scrambler=[1]*9
        for _ in range(720):scrambler.append(scrambler[-9]^scrambler[-5])
        def make_mono_payload(vals,s0,s1):
            payload=[0]*704
            loc=0
            for i in range(64):
                v=int(vals[i])&1023
                parity=(v>>4).bit_count()%2
                if i<27:parity^=(s0>>(2-i%3))&1
                elif i<54:parity^=(s1>>(2-(i-27)%3))&1
                v|=parity<<10
                for j in range(11):
                    payload[loc]=(v>>j)&1
                    loc+=16
                    if loc>=704:loc-=703
            return payload
        out_bytes=bytearray()
        # 32 frames: C0=1 for 0..7, C0=0 for 8..15, etc. Even idx (0,2,..) = Frame 1,3.. (Ch A); odd idx = Ch B.
        a_idx=b_idx=0
        for k in range(32):
            c0=1-(k//8)%2
            if k%2==0:
                vals=[round(200*np.sin(2*np.pi*(a_idx*64+i)*1/32)) for i in range(64)]
                payload=make_mono_payload(vals,6,6)
                a_idx+=1
            else:
                vals=[round(200*np.sin(2*np.pi*(b_idx*64+i)*3/32)) for i in range(64)]
                payload=make_mono_payload(vals,5,5)
                b_idx+=1
            # mode=2 (010), C4=1, AD=0x155
            ad_bits=[(0x155>>(10-b))&1 for b in range(11)]
            bits=[c0,0,1,0,1]+ad_bits+payload
            out_bytes.append(78)
            out_bytes.extend(np.packbits(np.bitwise_xor(bits,scrambler[9:])).tobytes())
        with tempfile.TemporaryDirectory() as tmp:
            out=Path(tmp)
            p=out/'dual.nicam'
            p.write_bytes(bytes(out_bytes))
            info,preview=nicam.decode(p,out)
            self.assertEqual(info['Dual mono parity errors'],0)
            self.assertEqual(info['Reserve sound (C4)'],'Same as analogue FM/AM')
            self.assertTrue((out/'nicam_chA.wav').exists())
            self.assertTrue((out/'nicam_chB.wav').exists())
            self.assertTrue((out/'nicam_ad.bin').exists())
            with wave.open(str(out/'nicam_chA.wav'),'rb') as fa, wave.open(str(out/'nicam_chB.wav'),'rb') as fb:
                self.assertEqual((fa.getframerate(),fa.getnchannels(),fa.getnframes()),(32000,1,1024))
                self.assertEqual((fb.getframerate(),fb.getnchannels(),fb.getnframes()),(32000,1,1024))
                ya=np.frombuffer(fa.readframes(1024),'<i2')
                yb=np.frombuffer(fb.readframes(1024),'<i2')
                self.assertEqual(int(abs(np.fft.rfft(ya)).argmax()),32)
                self.assertEqual(int(abs(np.fft.rfft(yb)).argmax()),96)
    def test_nicam_mono_plus_data(self):
        scrambler=[1]*9
        for _ in range(720):scrambler.append(scrambler[-9]^scrambler[-5])
        out_bytes=bytearray()
        expected_data=bytearray()
        for k in range(16):
            c0=1-(k//8)%2
            if k%2==0:
                payload=[0]*704
            else:
                d=bytes([(k+i)&255 for i in range(88)])
                expected_data.extend(d)
                payload=np.unpackbits(np.frombuffer(d,dtype=np.uint8)).tolist()
            # mode=4 (100), C4=0
            bits=[c0,1,0,0,0]+[0]*11+payload
            out_bytes.append(78)
            out_bytes.extend(np.packbits(np.bitwise_xor(bits,scrambler[9:])).tobytes())
        with tempfile.TemporaryDirectory() as tmp:
            out=Path(tmp)
            p=out/'monodata.nicam'
            p.write_bytes(bytes(out_bytes))
            info,_=nicam.decode(p,out)
            self.assertEqual(info['Mono parity errors'],0)
            self.assertTrue((out/'nicam_mono.wav').exists())
            self.assertEqual((out/'nicam_data.bin').read_bytes(),bytes(expected_data))
    def test_rp186_afd_atc_cgmsa(self):
        import vanc,signal_lab as sl
        # 1) ST 2016-3 AFD (16:9 coded, AFD=1001 4:3 pillarbox, Left/Right bars 90/630)
        afd=vanc.decode_afd(bytes([(9<<3)|(1<<2),0,0,0x30,0,90,2,118]))
        self.assertEqual(afd['Coded frame'],'16:9')
        self.assertIn('pillarbox',afd['AFD'])
        self.assertIn('Left=90',afd['Bar data'])
        # 2) ST 12-2 ATC (ATC_LTC 12:34:56:24)
        nibs=[4,0,2,0,6,0,5,0,4,0,3,0,2,0,1,0]
        atc_bytes=bytes((n<<4) for n in nibs)
        self.assertEqual(vanc.decode_atc(atc_bytes),('ATC_LTC','12:34:56:24'))
        # 3) SMPTE RP 186 Class 1.1..3.1
        rp=vanc.decode_rp186([0x44,0x00,0x00,0x01,0x00,0x00,0x01,0x00,0x00])
        self.assertEqual(rp['Class 1.1 Aspect ratio'],'16:9')
        self.assertEqual(rp['Class 2.1 Colorimetry'],'Rec. 709')
        self.assertEqual(rp['Class 3.1 Transfer'],'Rec. 709')
        # 4) IEC 61880 / CGMS-A on NTSC Line 20 (16:9 anamorphic, Copy never, PSP+4-line)
        payload=[1,0, 0,0,0,0, 1,1,1,1,0,0,0,0] # w0=1 (16:9), w2=0x0F (CGMS=3 Copy never, APS=3)
        crc=sl._crc6_iec61880(payload)
        bits=[1]+payload+crc
        fs=13.5
        spb=fs*2.235
        row=np.full(720,20.0)
        start=60
        for i,b in enumerate(bits):
            a=int(round(start+i*spb))
            z=int(round(start+(i+1)*spb))
            row[a:z]=200.0 if b else 20.0
        res=sl.video_index_line(np.tile(row,(4,1)),fs,False,20)
        self.assertIsNotNone(res)
        self.assertEqual(res['Aspect ratio'],'16:9 Anamorphic')
        self.assertEqual(res['CGMS-A'],'Copy never')
        self.assertEqual(res['CRC-6'],'Valid')

