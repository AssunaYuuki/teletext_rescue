// Display ballistics use elapsed time so the speed is independent of the UI timer.
struct MeterDisplay {
    LiveSound state;
    ULONGLONG last=0;
    void update(LiveSound next,ULONGLONG now,bool pollTuner) {
        double elapsed=double(now-last);
        if(!pollTuner && next.rate)next.tuner=state.tuner;
        if(next.rate && next.rate==state.rate && next.channels==state.channels && elapsed<500){
            auto glide=[&](double from,double to,double attack,double release){
                if(std::abs(from-to)<.03)return to;
                return to+(from-to)*std::exp(-elapsed/(to>from?attack:release));
            };
            auto level=[&](double from,double to){
                return glide(std::max(-65.,from),std::max(-65.,to),32,205);
            };
            next.left=level(state.left,next.left);
            next.right=level(state.right,next.right);
            next.peakL=glide(state.peakL,next.peakL,1,55);
            next.peakR=glide(state.peakR,next.peakR,1,55);
        }
        state=std::move(next);
        last=now;
    }
};

// In the Live window. The tuner status is separate from the measured channel content.
static void draw_audio_meter(HWND hwnd,HDC dc,RECT area,const LiveSound& audio,bool running)
{
    const int dpiNow=dpi(hwnd);
    auto px=[&](int v){return MulDiv(v,dpiNow,96);};
    if(area.right-area.left<px(110))return;
    int saved=SaveDC(dc);
    IntersectClipRect(dc,area.left,area.top,area.right,area.bottom);
    SetViewportOrgEx(dc,area.left,area.top,nullptr);
    int height=area.bottom-area.top;
    const auto teal=RGB(82,229,185),sky=RGB(117,191,255),red=RGB(255,101,93);
    auto rect=[&](int x,int y,int w,int h,COLORREF color){
        fill(dc,{x,y,x+w,y+h},color);
    };
    auto label=[&](int x,int mid,int width,const std::string& text,COLORREF color,int size,bool mono=false){
        RECT rc{x,mid-px(10),x+width,mid+px(10)};
        auto old=SelectObject(dc,font(hwnd,size,!mono,mono?L"Consolas":L"Segoe UI"));
        SetBkMode(dc,TRANSPARENT);SetTextColor(dc,color);
        DrawTextW(dc,W(text).c_str(),-1,&rc,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX|DT_END_ELLIPSIS);
        SelectObject(dc,old);
    };
    bool valid=running && audio.rate>0;
    std::string title="AUDIO",sub=running?audio.mode:"Idle";
    COLORREF hue=MUTED;
    if(valid){
        auto& m=audio.mode;
        title=audio.channels==1?"MONO":"2 CH";
        if(m=="Silence")sub="Silence";
        else if(audio.channels==1){sub="1 channel";hue=ACCENT2;}
        else if(m=="Inverted phase"){title="PHASE";sub="L ≈ −R";hue=red;}
        else if(m=="Left only" || m=="Right only"){sub=m;hue=red;}
        else if(m=="Stereo-like"){title="STEREO";sub="L ≠ R";hue=teal;}
        else if(m=="Mono-like"){title="MONO";sub="L ≈ R";hue=sky;}
        else if(m=="Dual mono"){title="MONO";sub="L = R";hue=sky;}
        else if(m=="Narrow stereo"){title="STEREO";sub="Narrow";hue=teal;}
        else if(m=="Possible pseudo"){title="PSEUDO?";sub=fmt("%s +%.1f ms",audio.delayMs>0?"R":"L",std::abs(audio.delayMs));hue=ACCENT2;}
        else sub="Measuring";
        if(!audio.ltc.empty()){
            title=audio.ltcChannel==1?"LTC L":audio.ltcChannel==2?"LTC R":"LTC";
            sub=audio.ltc;
            hue=RGB(255,190,68);
        }
    }
    int side=px(valid?101:174);
    bool tv=valid && !audio.tuner.empty();
    int width=std::min<int>(area.right-area.left,valid?px(tv?625:535):side);
    bool info=width>=px(390);
    int tail=info?px(85):0;
    bool showTV=tv && width>=px(490);
    if(showTV)tail+=px(90);
    int mid=height/2;
    // Fluorescent display behind a recessed bezel, with a separate peak LED.
    const COLORREF glass=RGB(5,14,16),cyan=RGB(123,255,237),amber=RGB(255,190,68);
    const COLORREF print=RGB(154,186,184),rule=RGB(49,76,77);
    auto mix=[](COLORREF a,COLORREF b,int k){
        auto v=[&](int x,int y){return (x*(255-k)+y*k)/255;};
        return RGB(v(GetRValue(a),GetRValue(b)),v(GetGValue(a),GetGValue(b)),v(GetBValue(a),GetBValue(b)));
    };
    rect(0,0,width,height,RGB(9,10,11));
    rect(0,height-1,width,1,RGB(83,88,90));
    rect(width-1,0,1,height,RGB(64,68,70));
    rect(1,1,width-2,height-3,RGB(17,27,30));
    rect(px(3),px(3),width-px(6),height-px(7),glass);
    rect(px(3),px(3),width-px(6),1,rule);
    rect(px(4),px(4),width-px(8),px(5),RGB(12,24,27));
    auto box=[&](int x,int y,int w,int h,COLORREF c){
        rect(x,y,w,1,c);rect(x,y+h-1,w,1,c);
        rect(x,y,1,h,c);rect(x+w-1,y,1,h,c);
    };
    int badge=std::min(side,width)-px(24);
    box(px(13),mid-px(19),badge,px(19),mix(glass,hue,154));
    label(px(13),mid-px(10),badge,title,hue,10);
    label(px(4),mid+px(10),side-px(6),sub,valid?cyan:print,9,true);
    // Four positions, fixed decimal point, dim unlit electrodes.
    auto digits=[&](int x,int y,double reading,bool enabled,COLORREF c){
        static constexpr int glyph[]={63,6,91,79,102,109,125,7,127,111};
        int value=std::clamp(int(std::round(std::abs(reading)*10)),0,999);
        bool off=!enabled || reading<=-95;
        int mask[]={!off && value>0?64:0,off?64:value>=100?glyph[value/100]:0,
                    off?64:glyph[value/10%10],off?64:glyph[value%10]};
        for(int pos=0;pos<4;++pos){
            int xx=x+px(10*pos+(pos==3?4:0));
            auto part=[&](int bit,int dx,int dy,int w,int h){
                bool lit=(mask[pos]&(1<<bit))!=0;
                int l=xx+px(dx),t=y+px(dy),ww=px(dx+w)-px(dx),hh=px(dy+h)-px(dy);
                if(lit)rect(l-1,t-1,ww+2,hh+2,mix(glass,c,48));
                rect(l,t,ww,hh,lit?c:RGB(16,38,37));
            };
            part(0,2,-8,5,2);part(1,7,-6,2,5);part(2,7,1,2,5);
            part(3,2,6,5,2);part(4,0,1,2,5);part(5,0,-6,2,5);part(6,2,-1,5,2);
        }
        rect(x+px(30),y+px(6),px(2),px(2),off?rule:c);
    };
    if(valid && width>=px(225)){
        int start=side+px(26),len=width-tail-start-px(61);
        auto scale=[&](double db){return std::clamp(int(std::lround((db+60)*len/60)),0,len);};
        for(int mark:{-60,-50,-40,-30,-20,-12,-6,0}){
            if(len<px(235) && mark!=-60 && mark!=-40 && mark!=-20 && mark!=-6 && mark!=0)continue;
            if(len<px(175) && mark!=-60 && mark!=-20 && mark!=0)continue;
            if(len<px(105) && mark==-20)continue;
            int x=start+scale(mark);
            label(x-px(13),mid,px(26),std::to_string(mark),mark==0?red:mark>=-12?amber:print,8,true);
        }
        for(int i=0;i<2;++i){
            int y=mid+(i?px(14):-px(14));
            double db=i?audio.right:audio.left,peak=i?audio.peakR:audio.peakL;
            double reading=i?audio.readingR:audio.readingL;
            bool enabled=i<audio.channels;
            label(side,y,px(20),i?"R":"L",enabled?cyan:rule,11,true);
            int cells=std::clamp(len/px(7),6,40);
            int held=enabled && peak>-60?std::min(cells-1,scale(peak)*cells/len):-1;
            for(int k=0;k<cells;++k){
                int x=start+k*len/cells;
                int dx=(k+1)*len/cells-k*len/cells-px(1);
                double at=(k+.5)/cells;
                COLORREF lit=at>=.90?RGB(255,64,41):at>=.80?RGB(255,183,37):
                             mix(RGB(32,237,184),RGB(109,255,88),int(at*290));
                int power=enabled?std::clamp(int(((db+60)*cells/60-k)*255),0,255):0;
                if(k==held)power=255;
                auto face=mix(mix(glass,lit,23),lit,power);
                if(power)rect(x,y-px(7),dx,px(14),mix(glass,lit,power/4));
                rect(x,y-px(5),dx,px(10),face);
                if(power){
                    rect(x,y-px(5),dx,px(1),mix(face,RGB(255,255,222),power/2));
                    rect(x,y+px(3),dx,px(2),mix(glass,face,170));
                }
                if(k==held)rect(x,y+(i?px(6):-px(8)),dx,px(2),peak>=-.1?red:cyan);
            }
            digits(start+len+px(7),y,reading,enabled,peak>=-.1?red:cyan);
        }
        if(info){
            int x=width-tail;
            rect(x,px(8),1,height-px(16),rule);
            bool hot=std::max(audio.peakL,audio.peakR)>=-.1;
            auto led=hot?RGB(255,51,39):RGB(74,35,32);
            rect(x+px(12),mid-px(13),px(7),px(7),led);
            if(hot)rect(x+px(13),mid-px(12),px(4),px(2),RGB(255,192,163));
            label(x+px(19),mid-px(10),px(54),hot?"PEAK":"dBFS",hot?red:print,9,true);
            label(x,mid+px(10),px(85),fmt("%.1f kHz",audio.rate/1000.),amber,10,true);
            x+=px(85);
            if(showTV){
                rect(x,px(8),1,height-px(16),rule);
                label(x,mid-px(10),px(90),"TUNER",print,9,true);
                label(x,mid+px(10),px(90),audio.tuner.substr(4),cyan,10,true);
            }
        }
    }
    RestoreDC(dc,saved);
}
