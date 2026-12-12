// Native signal viewer. Cached sections use RS between title, fields and trace pairs.
struct LabWindow : Window {
    ResultPtr result;
    std::function<ResultPtr()> source;
    HWND listen=nullptr;
    HWND sections=nullptr, body=nullptr, hold=nullptr, mode=nullptr, cycle=nullptr;
    std::vector<std::string> parts, names, plots;
    std::vector<std::pair<std::string,std::string>> stats;
    bool paused=false, raw=false, updating=false;
    int active=0, left=0, margin=0, chartY=0, detailsY=0, hover=-1;
    RECT graph{};
    COLORREF ink=RGB(18,21,26), panel=RGB(29,34,41), border=RGB(48,56,66),
        soft=RGB(161,175,193), mint=RGB(93,223,193), blue=RGB(126,181,255);
    int px(int n) const {return S(hwnd,n);}
    void labelAt(HDC dc, RECT r,const std::string& s,COLORREF color,int pt=10,bool bold=false,UINT align=DT_LEFT) {
        if(r.right<=r.left)return;
        auto old=SelectObject(dc,font(hwnd,pt,bold));
        SetTextColor(dc,color); SetBkMode(dc,TRANSPARENT);
        DrawTextW(dc,W(s).c_str(),-1,&r,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX|align);
        SelectObject(dc,old);
    }
    void card(HDC dc,RECT r,COLORREF c) {
        auto brush=SelectObject(dc,GetStockObject(DC_BRUSH));
        auto pen=SelectObject(dc,GetStockObject(NULL_PEN));
        SetDCBrushColor(dc,c);
        RoundRect(dc,r.left,r.top,r.right,r.bottom,px(13),px(13));
        SelectObject(dc,pen);SelectObject(dc,brush);
    }
    void refreshLab(ResultPtr next) {
        if(next==result && !parts.empty())return;
        if(hold)EnableWindow(hold,next!=nullptr);
        std::string prior=parts.empty()?"":parts.front();
        result=next;
        if(source)set_text(hwnd,result?"VBI Lab - "+result->path:"VBI Lab - Live");
        int row=0;
        updating=true;
        SendMessageW(sections,WM_SETREDRAW,FALSE,0);
        int count=result?int(result->labViews.size()):0;
        names.clear();
        while(ListView_GetItemCount(sections)>count)ListView_DeleteItem(sections,count);
        for(int i=0;i<count;++i){
            auto& v=result->labViews[i];
            names.push_back(v.substr(0,v.find('\x1e')));
            lv_set(sections,i,0,names.back());
            if(names.back()==prior)row=i;
        }
        if(count){
            ListView_SetItemState(sections,row,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
            ListView_EnsureVisible(sections,row,FALSE);
        }
        SendMessageW(sections,WM_SETREDRAW,TRUE,0);
        updating=false;
        InvalidateRect(sections,nullptr,TRUE);
        if(count)select(row);
        else {
            parts={"Waiting","Waiting for the first VBI sample..."};
            stats.clear();plots.clear();
            set_text(body,parts[1]);layout();
        }
    }
    void select(int index) {
        if(updating || !result || index<0 || size_t(index)>=result->labViews.size())return;
        bool same=!parts.empty() && parts.front()==names[index];
        if(!same){active=0; hover=-1;}
        parts=split(result->labViews[index],'\x1e');
        if(parts.size()<2)return;
        plots.assign(parts.begin()+2,parts.end());
        if(parts[0]=="Capture" && plots.empty()){
            for(auto& v:result->labViews){
                auto p=split(v,'\x1e');
                if(p.size()>=4){plots={p[0]+"   /   "+p[2],p[3]};break;}
            }
        }
        if(active*2+1>=int(plots.size()))active=0;
        stats.clear();
        std::string t;
        auto& data=parts[1];
        for(size_t pos=0;pos<data.size();){
            auto end=data.find("\n\n",pos);
            auto block=data.substr(pos,end-pos);
            auto nl=block.find('\n');
            if(nl==std::string::npos)t+=block+"\n";
            else {
                auto key=block.substr(0,nl),value=block.substr(nl+1);
                if(value.size()<=15 && !value.empty() && value[0]!='[' && value.find('\n')==std::string::npos && stats.size()<4)
                    stats.emplace_back(key,value);
                if(key.size()<31 && value.size()<55 && value.find('\n')==std::string::npos)
                    t+=key+std::string(32-key.size(),' ')+value+"\n";
                else t+=key+"\n"+value+"\n\n";
            }
            if(end==std::string::npos)break;
            pos=end+2;
        }
        if(raw || data.find('\n')==std::string::npos)t=data;
        auto scroll=SendMessageW(body,EM_GETFIRSTVISIBLELINE,0,0);
        set_text(body,replace_all(t,"\n","\r\n"));
        if(same)SendMessageW(body,EM_LINESCROLL,0,scroll-SendMessageW(body,EM_GETFIRSTVISIBLELINE,0,0));
        layout();
    }
    void layout(){
        if(!body)return;
        RECT rc;GetClientRect(hwnd,&rc);
        int w=rc.right,h=rc.bottom;
        margin=px(20);
        int sidebar=std::clamp(w/4,px(188),px(286));
        left=sidebar+margin;
        int end=w-margin;
        MoveWindow(sections,px(10),px(104),sidebar-px(20),std::max(1,h-px(120)),TRUE);
        ListView_SetColumnWidth(sections,0,sidebar-px(20)-GetSystemMetrics(SM_CXVSCROLL));
        if(hold)MoveWindow(hold,end-px(104),px(13),px(104),px(32),TRUE);
        MoveWindow(listen,end-px(218),px(73),px(100),px(32),TRUE);
        ShowWindow(listen,!source && parts.size()>=2 && parts[0]=="NICAM 728" &&
                   parts[1].find("nicam.wav")!=std::string::npos ? SW_SHOW:SW_HIDE);
        MoveWindow(mode,end-px(108),px(73),px(108),px(32),TRUE);
        chartY=px(120)+(!raw && !stats.empty()?px(94):0);
        int chartH=raw || plots.size()<2?0:std::max(px(120),std::min((h-chartY)*56/100,h-chartY-px(148)));
        detailsY=chartY+chartH+(chartH?px(14):0);
        graph={left+px(16),chartY+px(43),end-px(16),chartY+chartH-px(32)};
        MoveWindow(cycle,end-px(103),chartY+px(7),px(90),px(27),TRUE);
        ShowWindow(cycle,chartH && plots.size()>2?SW_SHOW:SW_HIDE);
        set_text(cycle,fmt("%d / %d   ›",active+1,int(plots.size()/2)));
        MoveWindow(body,left+px(14),detailsY+px(41),std::max(1,end-left-px(28)),std::max(1,h-detailsY-px(72)),TRUE);
        InvalidateRect(hwnd,nullptr,FALSE);
    }
    LRESULT navigation(NMLVCUSTOMDRAW *d){
        auto& n=d->nmcd;
        if(n.dwDrawStage==CDDS_PREPAINT)return CDRF_NOTIFYITEMDRAW;
        if(n.dwDrawStage!=CDDS_ITEMPREPAINT || n.dwItemSpec>=names.size())return CDRF_DODEFAULT;
        RECT r{},client;
        if(!ListView_GetItemRect(sections,int(n.dwItemSpec),&r,LVIR_BOUNDS))return CDRF_DODEFAULT;
        GetClientRect(sections,&client);r.left=0;r.right=client.right;
        bool on=ListView_GetItemState(sections,int(n.dwItemSpec),LVIS_SELECTED)!=0;
        fill(n.hdc,r,panel);
        r.top+=px(2);r.bottom-=px(2);
        if(on)card(n.hdc,r,RGB(69,52,32));
        if(on)fill(n.hdc,{r.left,r.top+px(6),r.left+px(3),r.bottom-px(6)},ACCENT);
        auto name=names[n.dwItemSpec];
        auto p=name.find(" · L");
        if(p!=std::string::npos){
            labelAt(n.hdc,{r.right-px(54),r.top,r.right-px(10),r.bottom},name.substr(p+4),on?ACCENT2:blue,9,true,DT_RIGHT);
            name.resize(p);r.right-=px(54);
        }
        r.left+=px(14);
        labelAt(n.hdc,r,name,on?ACCENT2:FG,10,on);
        return CDRF_SKIPDEFAULT;
    }
    void chart(HDC dc,int end){
        if(raw || plots.size()<2 || graph.bottom<=graph.top)return;
        card(dc,{left,chartY,end,detailsY-px(14)},panel);
        auto label=plots[active*2];
        auto& trace=plots[active*2+1];
        auto sep=label.rfind("    /    ");
        std::string axis;
        if(sep!=std::string::npos){axis=label.substr(sep+9);label.resize(sep);}
        labelAt(dc,{graph.left,chartY,end-px(plots.size()>2?112:15),graph.top},label,FG,10,true);
        fill(dc,graph,RGB(14,20,26));
        int width=graph.right-graph.left-1, height=graph.bottom-graph.top-1;
        if(width<2 || trace.size()<2)return;
        for(int i=0;i<=10;i++){
            int x=graph.left+i*width/10;
            fill(dc,{x,graph.top,x+1,graph.bottom},border);
        }
        for(int i=0;i<=4;i++){
            int y=graph.top+i*height/4;
            fill(dc,{graph.left,y,graph.right,y+1},border);
        }
        std::vector<POINT> line;
        for(size_t j=0;j<trace.size();++j)
            line.push_back({graph.left+int(j*width/(trace.size()-1)),graph.bottom-1-(trace[j]-33)*height/93});
        auto pen=CreatePen(PS_SOLID,px(1),active?blue:mint);
        auto old=SelectObject(dc,pen);
        Polyline(dc,line.data(),int(line.size()));
        SelectObject(dc,old); DeleteObject(pen);
        RECT base={graph.left,graph.bottom,graph.right,graph.bottom+px(30)};
        labelAt(dc,base,axis,soft,9,false,DT_RIGHT);
        if(hover>=graph.left && hover<graph.right){
            auto i=size_t((hover-graph.left)*double(trace.size()-1)/width+.5);
            auto pt=line[i];
            fill(dc,{pt.x,graph.top,pt.x+1,graph.bottom},ACCENT);
            card(dc,{pt.x-px(4),pt.y-px(4),pt.x+px(5),pt.y+px(5)},ACCENT);
            labelAt(dc,base,fmt("Point %zu   /   %.1f%% of range",i+1,100.*(trace[i]-33)/93),ACCENT2,9);
        }else labelAt(dc,base,fmt("%zu points",trace.size()),soft,9);
    }
    void paint(HDC dc,RECT rc){
        int sidebar=left-margin,end=rc.right-margin;
        fill(dc,rc,ink);
        fill(dc,{0,0,sidebar,rc.bottom},panel);
        fill(dc,{sidebar,0,sidebar+1,rc.bottom},border);
        fill(dc,{0,px(58),rc.right,px(58)+1},border);
        POINT wave[]={{px(20),px(30)},{px(26),px(30)},{px(31),px(18)},{px(37),px(40)},{px(42),px(26)},{px(46),px(30)},{px(51),px(30)}};
        auto pen=CreatePen(PS_SOLID,px(2),ACCENT);
        auto old=SelectObject(dc,pen);Polyline(dc,wave,7);SelectObject(dc,old);DeleteObject(pen);
        labelAt(dc,{px(62),0,sidebar,px(58)},"VBI Lab",FG,16,true);
        labelAt(dc,{px(23),px(60),sidebar,px(104)},fmt("SECTIONS   /   %zu",names.size()),soft,9,true);
        labelAt(dc,{left,0,left+px(90),px(58)},source?(paused?"PAUSED":"●  LIVE"):"RECORDING",source?(paused?ACCENT2:mint):blue,9,true);
        std::string name=result?(source?result->path:file_name(*result)):"Waiting for signal";
        labelAt(dc,{left+px(97),0,end-px(source?118:0),px(58)},name,soft);
        if(parts.size()<2)return;
        labelAt(dc,{left,px(61),end-px(118),px(115)},parts[0],FG,17,true);
        if(!raw)for(int i=0;i<int(stats.size());i++){
            int gap=px(10),n=int(stats.size());
            int width=std::min((end-left+gap)/n,px(365));
            int x=left+i*width,right=x+width-gap;
            card(dc,{x,px(120),right,px(200)},panel);
            static const std::map<std::string,std::string> labels={
                {"low ADC","Low / ADC"},{"high ADC","High / ADC"},{"noise RMS ADC","RMS noise / ADC"},
                {"plateau SNR dB (est.)","Est. SNR / dB"},{"MHz","Rate / MHz"},{"frames","Frames"},
                {"samples per line","Samples / line"},{"frames inspected","Inspected"},{"coding candidate","Coding"},
                {"edge coherence","Edge coherence"},{"unique / samples","Unique / total"}};
            auto tag=labels.find(stats[i].first);
            labelAt(dc,{x+px(13),px(125),right-px(8),px(155)},tag==labels.end()?stats[i].first:tag->second,soft,width<px(146)?9:10);
            labelAt(dc,{x+px(13),px(151),right-px(8),px(194)},stats[i].second,i==0?ACCENT2:FG,16,true);
        }
        chart(dc,end);
        card(dc,{left,detailsY,end,rc.bottom-margin},panel);
        labelAt(dc,{left+px(15),detailsY,end,detailsY+px(40)},raw?"RAW TEXT":"DETAILS",soft,9,true);
    }
    LRESULT proc(UINT m,WPARAM w,LPARAM l) override {
        switch(m){
        case WM_CREATE:{
            sections=listview(hwnd,101,{{"VBI Lab",180}});
            SetWindowLongPtrW(sections,GWL_STYLE,GetWindowLongPtrW(sections,GWL_STYLE)|LVS_NOCOLUMNHEADER|LVS_NOSORTHEADER);
            ListView_SetBkColor(sections,panel);
            ListView_SetImageList(sections,ImageList_Create(1,px(38),ILC_COLOR32,1,1),LVSIL_SMALL);
            body=edit(hwnd,102,"",ES_MULTILINE|ES_READONLY|WS_VSCROLL|WS_HSCROLL);
            SendMessageW(body,WM_SETFONT,(WPARAM)font(hwnd,10,false,L"Consolas"),TRUE);
            listen=button(hwnd,106,"Open WAV",BTN_ACCENT);
            mode=button(hwnd,103,"Raw text");
            cycle=button(hwnd,104,"Next");
            if(source)hold=button(hwnd,105,"Pause view");
            refreshLab(source?source():result);
            if(source)SetTimer(hwnd,1,500,nullptr);
            return 0;
        }
        case WM_GETMINMAXINFO:{
            auto mi=reinterpret_cast<MINMAXINFO*>(l);
            mi->ptMinTrackSize={px(730),px(550)};
            return 0;
        }
        case WM_COMMAND:
            switch(LOWORD(w)){
            case 106:
                if(result && !source){
                    auto wav=path_join(legacyReportDir(result->path),"lab_data/nicam.wav");
                    if(exists(wav))open_path(wav);
                    else ask(hwnd,"NICAM 728","WAV file missing. Decode the stream again.",MB_ICONINFORMATION);
                }
                return 0;
            case 103:raw=!raw;set_text(mode,raw?"Overview":"Raw text");select(ListView_GetNextItem(sections,-1,LVNI_SELECTED));return 0;
            case 104:if(plots.size()>=4){active=(active+1)%int(plots.size()/2);layout();}return 0;
            case 105:if(source){paused=!paused;set_text(hold,paused?"Resume":"Pause view");if(!paused)refreshLab(source());InvalidateRect(hwnd,nullptr,FALSE);}return 0;
            }
            break;
        case WM_TIMER:if(source && !paused && w==1)refreshLab(source());return 0;
        case WM_SIZE:layout();return 0;
        case WM_MOUSEMOVE:
        case WM_MOUSELEAVE:{
            POINT p={short(LOWORD(l)),short(HIWORD(l))};
            int x=m==WM_MOUSEMOVE && PtInRect(&graph,p) && !raw && !plots.empty()?int(p.x):-1;
            if(x!=hover){
                if(hover<0){TRACKMOUSEEVENT t{sizeof t,TME_LEAVE,hwnd,0};TrackMouseEvent(&t);}
                hover=x;InvalidateRect(hwnd,nullptr,FALSE);
            }
            return 0;
        }
        case WM_NOTIFY:{
            auto* n=(NMHDR*)l;
            if(n->hwndFrom==sections){
                if(n->code==NM_CUSTOMDRAW)return navigation((NMLVCUSTOMDRAW*)l);
                if(n->code==LVN_ITEMCHANGED && (((NMLISTVIEW*)l)->uNewState&LVIS_SELECTED))select(((NMLISTVIEW*)l)->iItem);
            }
            break;
        }
        case WM_CTLCOLORSTATIC:
            if(HWND(l)==body){SetTextColor(HDC(w),FG);SetBkColor(HDC(w),panel);SetDCBrushColor(HDC(w),panel);return (LRESULT)GetStockObject(DC_BRUSH);}
            break;
        case WM_ERASEBKGND:return 1;
        case WM_PRINTCLIENT:{RECT r;GetClientRect(hwnd,&r);paint((HDC)w,r);return 0;}
        case WM_PAINT:{
            PAINTSTRUCT ps; HDC dc=BeginPaint(hwnd,&ps);
            RECT rc;GetClientRect(hwnd,&rc);
            HDC mem=CreateCompatibleDC(dc);
            auto bmp=CreateCompatibleBitmap(dc,rc.right,rc.bottom);
            auto old=SelectObject(mem,bmp);
            paint(mem,rc);BitBlt(dc,0,0,rc.right,rc.bottom,mem,0,0,SRCCOPY);
            SelectObject(mem,old);DeleteObject(bmp);DeleteDC(mem);
            EndPaint(hwnd,&ps);return 0;
        }
        case WM_NCDESTROY:{auto ret=Window::proc(m,w,l);delete this;return ret;}
        }
        return Window::proc(m,w,l);
    }
};
static void show_lab(HWND owner, ResultPtr r, std::function<ResultPtr()> source={}) {
    auto *win=new LabWindow;
    win->result=r;
    win->source=std::move(source);
    win->create(L"TRLab",r?"VBI Lab - "+file_name(*r):"VBI Lab - Live",WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,
        std::min(GetSystemMetrics(SM_CXSCREEN)-40,S(owner,1140)),
        std::min(GetSystemMetrics(SM_CYSCREEN)-80,S(owner,760)),owner);
    ShowWindow(win->hwnd,SW_SHOW);
}

void lab_window_live(HWND owner, std::function<ResultPtr()> source) {
    show_lab(owner,nullptr,std::move(source));
}

