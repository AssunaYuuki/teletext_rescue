#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

struct LiveSound {
    std::string mode="Waiting for audio", tuner;
    double left=-96, right=-96, correlation=0;
    double peakL=-96,peakR=-96;
    int channels=0, rate=0;
    double readingL=-96,readingR=-96; // slower numeric display
    double delayMs=0;
    std::string ltc; // SMPTE/EBU Linear Timecode (HH:MM:SS:FF)
    int ltcChannel=0; // 0=none, 1=L, 2=R, 3=L+R
};

// Real-time SMPTE 12M / EBU 80-bit Biphase-Mark (FM) Linear Timecode decoder.
class LtcDecoder {
    int rate_=0, lastSign_=0, sinceCross_=0;
    double cell_=24.0;
    bool half_=false;
    uint64_t lo_=0;
    uint16_t hi_=0;
    int hits_=0;
    int64_t samplePos_=0, lastGoodAt_=-1000000;
    std::string tc_;
    void pushBit(int b){
        lo_=(lo_>>1)|(uint64_t(hi_&1)<<63);
        hi_=uint16_t((hi_>>1)|(uint16_t(b&1)<<15));
        if(hi_==0xBFFC){
            int fu=int(lo_&0xF), ft=int((lo_>>8)&0x3), df=int((lo_>>10)&1);
            int su=int((lo_>>16)&0xF), st=int((lo_>>24)&0x7);
            int mu=int((lo_>>32)&0xF), mt=int((lo_>>40)&0x7);
            int hu=int((lo_>>48)&0xF), ht=int((lo_>>56)&0x3);
            int ff=ft*10+fu, ss=st*10+su, mm=mt*10+mu, hh=ht*10+hu;
            if(fu<=9 && su<=9 && mu<=9 && hu<=9 && hh<=23 && mm<=59 && ss<=59 && ff<=29){
                if(samplePos_-lastGoodAt_>rate_/6) hits_=0;
                if(hits_<4) ++hits_;
                lastGoodAt_=samplePos_;
                if(hits_>=2){
                    char buf[24];
                    std::snprintf(buf,sizeof(buf),"%02d:%02d:%02d%c%02d",hh,mm,ss,df?';':':',ff);
                    tc_=buf;
                }
            }
        }
    }
public:
    void reset(int rate=0){
        rate_=rate; lastSign_=0; sinceCross_=0; half_=false;
        cell_=rate>0?double(rate)/2000.0:24.0;
        lo_=0; hi_=0; hits_=0; samplePos_=0; lastGoodAt_=-1000000; tc_.clear();
    }
    void feedSample(double v,int rate){
        if(rate!=rate_){ reset(rate); }
        if(rate_<16000 || rate_>96000) return;
        ++samplePos_;
        ++sinceCross_;
        int sign=v>256.0?1:(v<-256.0?-1:0);
        if(sign && sign!=lastSign_){
            if(lastSign_){
                double dt=double(sinceCross_);
                double minCell=double(rate_)/2700.0;
                double maxCell=double(rate_)/1600.0;
                if(dt>=minCell*0.32 && dt<=maxCell*1.45){
                    if(dt<cell_*0.72){
                        if(half_){
                            pushBit(1);
                            half_=false;
                        } else {
                            half_=true;
                        }
                    } else if(dt<=cell_*1.45){
                        half_=false;
                        pushBit(0);
                        cell_=std::clamp(cell_*0.9+dt*0.1,minCell,maxCell);
                    } else {
                        half_=false;
                    }
                } else {
                    half_=false;
                }
            }
            lastSign_=sign;
            sinceCross_=0;
        }
        if(!tc_.empty() && samplePos_-lastGoodAt_>rate_/2){
            tc_.clear();
            hits_=0;
        }
    }
    const std::string& timecode() const { return tc_; }
};

// Only the current analysis block is retained for the delay check.
class AudioMeter {
    using Clock=std::chrono::steady_clock;
    std::mutex lock;
    Clock::time_point last{};
    struct Block {
        double l=0,r=0,ll=0,rr=0,lr=0;
        double peakL=0,peakR=0;
        int n=0;
    } b,shortBlock;
    LiveSound current;
    int holdL=0,holdR=0;
    int pending=0;
    std::string candidate;
    std::vector<int16_t> left,right;
    bool identical=true;
    int lagCandidate=0,lagHits=0;
    int inputRate=0,inputChannels=0;
    LtcDecoder ltcL,ltcR;
    // Find a unique delayed copy in either channel. Reject periodic signals
    // with competing peaks and verify the winning lag at full resolution.
    int delayedCopy(int rate) const {
        int limit=rate*30/1000, n=int(left.size())-limit;
        if(n<400 || rate>96000)return 0;
        auto correlation=[&](int lag,int step){
            auto x=left.data()+std::max(0,-lag),y=right.data()+std::max(0,lag);
            double a=0,b=0,aa=0,bb=0,ab=0,count=0;
            for(int i=0;i<n;i+=step){
                double u=x[i],v=y[i];
                a+=u;b+=v;aa+=u*u;bb+=v*v;ab+=u*v;++count;
            }
            double xx=aa-a*a/count,yy=bb-b*b/count;
            if(std::min(xx,yy)<count*2500)return 0.;
            return (ab-a*b/count)/std::sqrt(xx*yy);
        };
        int lag=0,step=std::max(1,n/192);
        double peak=0;
        for(int d=-limit;d<=limit;++d){
            double v=correlation(d,step);
            if(v>peak){peak=v;lag=d;}
        }
        if(peak<.965 || std::abs(lag)<rate/1000 || correlation(lag,1)<.97)return 0;
        for(int d=-limit;d<=limit;++d)
            if(std::abs(d-lag)>rate/1000 && correlation(d,step)>peak-.07)return 0;
        return lag;
    }
    // Update levels at 50 Hz, but classify the stereo image on full 100 ms blocks.
    void levels(int channels){
        auto& s=shortBlock;
        auto level=[&](double total,double sum){
            double power=(total-sum*sum/s.n)/s.n;
            return 10*std::log10(std::max(2.512e-10,power/1073741824.));
        };
        current.left=level(s.ll,s.l);
        current.right=channels==2?level(s.rr,s.r):-96;
        auto peak=[](double sample,double& shown,int& hold){
            double value=20*std::log10(std::max(1.585e-5,sample/32768.));
            if(value>=shown){shown=value;hold=40;}
            else if(hold>0)--hold;
            else shown=std::max(value,shown-.4);
        };
        peak(s.peakL,current.peakL,holdL);
        if(channels==2)peak(s.peakR,current.peakR,holdR);
        else current.peakR=-96;
        b.l+=s.l;b.r+=s.r;b.ll+=s.ll;b.rr+=s.rr;b.lr+=s.lr;b.n+=s.n;
        s={};
    }
    void finish(int rate,int channels){
        double ll=std::max(0.,b.ll-b.l*b.l/b.n), rr=std::max(0.,b.rr-b.r*b.r/b.n);
        double corr=std::clamp((b.lr-b.l*b.r/b.n)/std::sqrt(std::max(1.,ll*rr)),-1.,1.);
        auto db=[&](double energy){return 10*std::log10(std::max(2.512e-10,energy/b.n/1073741824.));};
        double l=db(ll),r=db(rr);
        current.rate=rate; current.channels=channels;
        current.readingL=l;current.readingR=channels==1?-96:r;
        current.correlation=corr;
        std::string next;
        if(std::max(l,r)<-56)next="Silence";
        else if(channels==1)next="Mono input";
        else if(std::min(l,r)<-56 || std::abs(l-r)>32)next=l>r?"Left only":"Right only";
        else if(corr<-.95)next="Inverted phase";
        else if(identical)next="Dual mono";
        else if(corr>(current.mode=="Mono-like"?.989:.992))next="Mono-like";
        else if(corr<(current.mode=="Stereo-like"?.96:.95))next="Stereo-like";
        else next="Narrow stereo";
        int lag=(next=="Stereo-like" || next=="Narrow stereo")?delayedCopy(rate):0;
        if(lag && std::abs(lag-lagCandidate)<=1)lagHits=std::min(lagHits+1,6);
        else lagHits=lag?1:0;
        lagCandidate=lag;
        if(lagHits>=3)next="Possible pseudo";
        if(next!=candidate){candidate=next;pending=0;}
        if(pending<6)++pending;
        if(pending>=3 || current.mode=="Waiting for audio"){
            current.mode=next;
            current.delayMs=next=="Possible pseudo"?1000.*lag/rate:0;
        }
        bool hasL=!ltcL.timecode().empty(), hasR=channels==2 && !ltcR.timecode().empty();
        current.ltcChannel=(hasL?1:0)|(hasR?2:0);
        current.ltc=hasL?ltcL.timecode():(hasR?ltcR.timecode():std::string());
        left.clear();right.clear();identical=true;
        b={};
    }
public:
    void reset(){
        std::lock_guard<std::mutex> g(lock);
        b={}; shortBlock={}; current={}; pending=holdL=holdR=0; candidate.clear();last={};
        left.clear();right.clear();identical=true;lagHits=lagCandidate=inputRate=inputChannels=0;
        ltcL.reset();ltcR.reset();
    }
    void feed(const uint8_t* data,int bytes,int rate,int channels,int bits){
        if(!data || (channels!=1 && channels!=2) || rate<8000 || rate>384000 ||
           (bits!=8 && bits!=16 && bits!=24 && bits!=32))return;
        int step=bits/8;
        auto read=[&](const uint8_t* p)->double{
            if(bits==8)return (int(*p)-128)*256;
            int16_t value;std::memcpy(&value,p+step-2,2);
            return value;
        };
        std::lock_guard<std::mutex> g(lock);
        auto now=Clock::now();
        if(now-last>std::chrono::seconds(1) || inputRate!=rate || inputChannels!=channels){
            b={};shortBlock={};current={};pending=holdL=holdR=0;
            left.clear();right.clear();identical=true;lagHits=lagCandidate=0;
            ltcL.reset(rate);ltcR.reset(rate);
            inputRate=rate;inputChannels=channels;
        }
        last=now;
        for(int i=0;i+step*channels<=bytes;i+=step*channels){
            double l=read(data+i),r=channels==2?read(data+i+step):l;
            ltcL.feedSample(l,rate);
            if(channels==2){
                ltcR.feedSample(r,rate);
                identical=identical && std::memcmp(data+i,data+i+step,step)==0;
                if(rate<=96000){left.push_back(int16_t(l));right.push_back(int16_t(r));}
            }
            auto& s=shortBlock;
            s.peakL=std::max(s.peakL,std::abs(l));
            s.peakR=std::max(s.peakR,std::abs(r));
            s.l+=l;s.r+=r;s.ll+=l*l;s.rr+=r*r;s.lr+=l*r;
            if(++s.n>=(rate+49)/50){
                levels(channels);
                if(b.n>=rate/10)finish(rate,channels);
            }
        }
    }
    LiveSound get(){
        std::lock_guard<std::mutex> g(lock);
        if(Clock::now()-last>std::chrono::seconds(1))return {};
        return current;
    }
};

