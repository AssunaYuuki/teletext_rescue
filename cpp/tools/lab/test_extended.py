import unittest
import tempfile
from pathlib import Path
import numpy as np
from test_lab import anc, ham
import analyze, vanc, signal_lab as sl

class Extended(unittest.TestCase):
    def test_vcs(self):
        lines=[24,25,26,27,336,337,338,339]
        samples={line:[] for line in lines}
        for frame in range(6):
            msg=bytes(range(frame,frame+9))
            msg+=bytes([sum(msg)%256])
            buf=bytearray(ham(n) for v in msg*2 for n in (v>>4,v&15))
            for j in (0,6,12,20,26,32):
                group=buf[j:j+8]
                for i in (0,7):group[i]=int(f'{group[i]:08b}'[::-1],2)
                for i in range(8):buf[j+i]=sum(((v>>(7-i))&1)<<k for k,v in enumerate(group))
            for i,line in enumerate(lines):
                row=np.zeros(1135)
                row[211:1091]=np.repeat(np.unpackbits(np.frombuffer(buf[i*5:i*5+5],np.uint8),bitorder='little'),22)
                samples[line].append(row)
        self.assertTrue(sl.vcs_scan(samples,17.734475))
        samples[24]=np.zeros((6,1135))
        self.assertFalse(sl.vcs_scan(samples,17.734475))

    def test_alignment(self):
        import zlib
        rows=[]
        for i in range(12):
            p=bytes((85,33,i,73))
            p+=zlib.crc32(p).to_bytes(4,'little')
            rows.append([0,0,1]+list(np.unpackbits(np.frombuffer(p,np.uint8),bitorder='little')^1))
        h=sl.packet_hypotheses(np.array(rows,np.uint8))
        self.assertIn('CRC-32 little',h[2])
        self.assertIn('bit +3',h[2])
        self.assertEqual(h[1][5,2],5)
        self.assertIsNone(sl.packet_hypotheses(np.random.default_rng(6).integers(2,size=(20,80),dtype=np.uint8)))

    def test_hdr(self):
        import struct
        packet=bytes([0,26,137,24])+struct.pack('>8H2I',*range(8),10000000,100)
        packet+=bytes([1,6,144,4])+struct.pack('>2H',850,330)
        m=list(vanc.hdr_frames(packet))
        self.assertEqual(m[0]['Max / min luminance (cd/m2)'],[1000,.01])
        self.assertEqual(m[1],{'MaxCLL':850,'MaxFALL':330})
        self.assertEqual(list(vanc.hdr_frames(packet[:-1])),m[:1])

    def test_caption(self):
        c=vanc.CaptionScreen()
        self.assertEqual(c.update(b'\x98'+bytes(6)+b'TEST'),'')
        self.assertEqual(c.update(b'\x89\x01\x08T\rAB'),'TEST\nAB')
        self.assertEqual(c.update(b'\x8a\x01'),'')
        self.assertEqual(c.update(b'\x89\x01\x88\x01'),'')
        self.assertEqual(c.update(b'\x90ABOK'),'OK')

    def test_cdp_ts(self):
        def ts(chars,seq,pts):
            triples=bytes([255,seq*64+2,34,254])+chars
            b=bytes.fromhex('9669134f4000')+bytes([seq,114,226])+triples+bytes([116,0,seq])
            cdp=b+bytes([-sum(b)%256])
            stamp=bytes([33,(pts>>22)&255,((pts>>14)&254)|1,(pts>>7)&255,((pts<<1)&254)|1])
            body=b'\x80\x80\x05'+stamp+anc((97,1),cdp)
            return (bytes([71,65,21,16+seq,0,0,1,189])+len(body).to_bytes(2,'big')+body).ljust(188,b'\xff')
        with tempfile.TemporaryDirectory() as tmp:
            out=Path(tmp)
            path=out/'captions.ts'
            path.write_bytes(ts(b'AB',0,90000)+ts(b'\x88\x01',1,270000)+ts(b'OK',2,360000))
            views={}
            vanc.extract(path,out,views)
            sub=(out/'708_PID277_service_1.srt').read_text(encoding='utf8')
            self.assertIn('00:00:00,000 --> 00:00:02,000\nAB',sub)
            self.assertIn('00:00:03,000 --> 00:00:06,000\nOK',sub)
            self.assertFalse((out/'anc.jsonl').exists())
            path.write_bytes(ts(b'AB',0,90000)+ts(b'OK',2,180000)+ts(b'AA',3,270000))
            views={}
            vanc.extract(path,out,views)
            self.assertEqual(views['ANC diagnostics']['PID 277 / CDP sequence gaps'],1)

    def test_views(self):
        traces=analyze.graph([1,2,3],1,'Test')
        v=analyze.make_views({'A':{'x':'X\x1e\x1f\x00'}},{'A':traces})
        self.assertEqual(len(v.split('\x1e')),4)
        self.assertNotIn('\x1f',v)
        self.assertEqual(v[-1],'~')

