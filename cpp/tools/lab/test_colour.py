import unittest
import numpy as np
import colour

class ColourTest(unittest.TestCase):
    def signal(self,fs,mode,first=7):
        rng=np.random.default_rng(344)
        t=np.arange(int(53*fs))/fs
        data={}
        for line in range(first,first+9):
            v=rng.normal(70,1.5,(12,len(t)))
            is_red=(line+np.arange(12)[:,None])%2
            f=np.where(is_red,colour.DR,colour.DB)
            gate=(t>=5.6)&(t<8.1)
            if mode=='field':
                gate=t>10
                f=f+np.where(is_red,.35,-.35)*np.clip((t-9)/15,0,1)
            elif mode=='line':pass
            elif mode=='noise':gate=False
            elif mode=='one':f=colour.DR
            elif mode=='vits':
                gate=(t>22)&(t<43)
                f=colour.PAL
            else:f=mode
            phase=np.cumsum(np.broadcast_to(f,v.shape),axis=1)*2*np.pi/fs
            data[line]=v+gate*28*np.sin(phase+rng.uniform(0,np.pi,(12,1)))
        return data

    def test_burst(self):
        for fs in (13.5,27,35.46895,14.31818):
            for freq,pal,name in [(colour.PAL,True,'PAL'),(colour.NTSC,False,'NTSC')]:
                info,sec,tr=colour.analyse(self.signal(fs,freq),fs,pal)
                self.assertEqual(info['Colour'],name)
                self.assertAlmostEqual(info['Carrier MHz'],freq,delta=.007)
                self.assertTrue(tr)
                if not pal:self.assertFalse(sec)

    def test_secam(self):
        for fs in (13.5,27,35.46895):
            for mode in ('line','field'):
                y=self.signal(fs,mode,320)
                info,sec,tr=colour.analyse(y,fs,True)
                self.assertEqual(info['Colour'],'SECAM')
                self.assertEqual(sec[mode.title()+' ID'],'Detected')
                self.assertEqual(len(tr),2)
                if mode=='field':
                    self.assertAlmostEqual(sec['Db plateau MHz'],3.9,delta=.005)
                    self.assertAlmostEqual(sec['Dr plateau MHz'],4.75625,delta=.005)
    def test_cropped(self):
        y=self.signal(27,'vits')
        self.assertEqual(colour.analyse(y,27,True)[0]['Colour'],'PAL likely')
        self.assertEqual(colour.analyse(y,27,False)[0]['Colour'],'Unknown')

    def test_ambiguous(self):
        for mode in ('noise','one',3.46875):
            info,sec,tr=colour.analyse(self.signal(27,mode),27,True)
            self.assertEqual(info['Colour'],'Unknown')
        y=self.signal(27,'field',16)
        self.assertEqual(colour.analyse(y,27,True)[0]['Colour'],'Unknown')
        y=self.signal(27,colour.PAL)
        info=colour.analyse({k:np.full_like(v,120) for k,v in y.items()},27,True)[0]
        self.assertEqual(info['Colour'],'Unknown')

    def test_u16(self):
        y={k:v*257 for k,v in self.signal(14.31818,colour.NTSC).items()}
        self.assertEqual(colour.analyse(y,14.31818,False,True)[0]['Colour'],'NTSC')


    def test_survey(self):
        rows=self.signal(27,'field')
        def read(start,size):
            return rows if start==12 else self.signal(27,'noise')
        info,sec,traces,example=colour.survey(read,36,27,True,False)
        self.assertEqual(info['Colour'],'SECAM')
        self.assertEqual(sec['SECAM windows'],'1 / 3')
        f,db=colour.id_spectrum(example,27,False)
        self.assertLess(abs(f[db.argmax()]-3.90) if f[db.argmax()]<4.25 else abs(f[db.argmax()]-4.75625),.02)
        self.assertEqual(len(traces),2)

