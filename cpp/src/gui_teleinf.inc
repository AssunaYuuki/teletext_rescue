struct TeleinfWindow final : Window {
    LiveDecoder* decoder=nullptr;
    TeleinfView data;
    HWND tabs[6]{}, pause{}, mode{}, grid{};
    int filter=0, lines=0, gaps=0;
    bool paused=false, raw=false;
    static constexpr COLORREF mint=RGB(95,226,187),sky=RGB(128,194,255),base=RGB(17,22,29);
    int px(int n)const{return S(hwnd,n);}
    static std::string text1251(std::string s){
        for(char& c:s)if((unsigned char)c<32)c=' ';
        wchar_t buf[512];
        int n=MultiByteToWideChar(1251,0,s.data(),int(s.size()),buf,512);
        return N(std::wstring(buf,n));
    }
    void populate(){
        lines=gaps=0;
        for(int i=0;i<6;i++){
            auto title=i?std::to_string(790+i):"Все";
            if(i){
                auto& p=data.pages[i-1];
                title+=p.inferred?"  ?":p.present()?"  ●":"  ·";
            }
            set_text(tabs[i],title);
            set_button_style(tabs[i],filter==i?BTN_ACCENT:BTN_NORMAL);
        }
        SendMessageW(grid,WM_SETREDRAW,FALSE,0);
        for(int i=0;i<5;i++){
            const auto& page=data.pages[i];
            if(!page.present() || (filter && filter!=i+1))continue;
            std::string line;
            int prev=0,start=0,missing=0,fixed=0;
            bool estimate=false;
            auto flush=[&](){
                size_t first=line.find_first_not_of(" \r\n");
                if(first!=line.npos && (raw || line.find_first_of("0123456789")!=line.npos ||
                    line.find("USD")!=line.npos || line.find("DM")!=line.npos ||
                    std::any_of(line.begin(),line.end(),[](unsigned char c){return c>=192;}))){
                    auto str=line.substr(first,line.find_last_not_of(" \r\n")-first+1);
                    if(!raw){
                        // Keep the packet view literal. Isolated punctuation
                        // between fields in estimated rows is usually noise.
                        std::string clean;
                        for(size_t k=0;k<str.size();){
                            auto end=str.find(' ',k);
                            auto word=str.substr(k,end-k);
                            if(!word.empty() && !(estimate && word.find_first_not_of("+'\xb0")==word.npos)){
                                if(!clean.empty())clean+=k>=2 && str[k-2]==' '?"    ":" ";
                                clean+=word;
                            }
                            if(end==str.npos)break;
                            k=end+1;
                        }
                        str=std::move(clean);
                    }
                    std::string status=missing?fmt("Потери · %d",missing):estimate?"По сигналу":fixed?"Исправлено":"Принято";
                    if(page.inferred)status="Без заголовка";
                    lv_set(grid,lines,0,std::to_string(791+i)+(page.inferred?" ?":""));
                    lv_set(grid,lines,1,start==prev?std::to_string(prev):fmt("%d–%d",start,prev));
                    lv_set(grid,lines,2,text1251(str));
                    lv_set(grid,lines,3,status);
                    ++lines;
                }
                line.clear();missing=fixed=0;estimate=false;start=0;
            };
            for(int j=2;j<=23;j++){
                auto& row=page.rows[j];
                if(row.data.empty())continue;
                if(prev && j!=prev+1){
                    if(!raw && !line.empty())line+=" ...";
                    flush();++gaps;
                    if(!raw)line="... ";
                }
                // The first 15 bytes are the P command, identifier and CRLF.
                for(size_t k=(!raw && j==2)?15:0;k<row.data.size();k++){
                    char c=row.data[k];
                    if(!raw && (c=='\r'||c=='\n')){flush();continue;}
                    if(!start){
                        start=j;
                        fixed=0;
                    }
                    prev=j;
                    estimate|=row.estimated;
                    fixed|=row.fixed;
                    missing+=c=='?';
                    if(raw && (c=='\r'||c=='\n'))line+=c=='\r'?"\\r":"\\n";
                    else line+=c;
                }
                if(raw)flush();
            }
            flush();
        }
        while(ListView_GetItemCount(grid)>lines)ListView_DeleteItem(grid,lines);
        SendMessageW(grid,WM_SETREDRAW,TRUE,0);
        ShowWindow(grid,lines?SW_SHOWNA:SW_HIDE);
        InvalidateRect(grid,nullptr,FALSE);
        InvalidateRect(hwnd,nullptr,FALSE);
    }
    void refresh(bool force=false){
        if(!paused){
            auto next=decoder->teleinfSnapshot();
            if(!force && next.revision==data.revision)return;
            data=std::move(next);
        }
        populate();
    }
    void layout(){
        RECT r;GetClientRect(hwnd,&r);
        int w=r.right,h=r.bottom,p=px(20),g=px(7);
        MoveWindow(pause,w-p-px(100),px(17),px(100),px(33),TRUE);
        MoveWindow(mode,w-p-px(236),px(17),px(128),px(33),TRUE);
        for(int i=0;i<6;i++){
            int x=(w-2*p+g)*i/6;
            MoveWindow(tabs[i],p+x,px(87),(w-2*p+g)*(i+1)/6-x-g,px(36),TRUE);
        }
        MoveWindow(grid,p,px(177),w-2*p,std::max(1,h-px(228)),TRUE);
        ListView_SetColumnWidth(grid,2,std::max(px(270),w-2*p-px(309)-GetSystemMetrics(SM_CXVSCROLL)));
        InvalidateRect(hwnd,nullptr,FALSE);
    }
    void paint(HDC dc,RECT r){
        int w=r.right,h=r.bottom,p=px(20);
        fill(dc,r,base);
        fill(dc,{0,0,w,px(68)},RGB(27,35,45));
        fill(dc,{p,px(17),p+px(4),px(51)},mint);
        SetBkMode(dc,TRANSPARENT);
        auto label=[&](int x,int y,int right,int height,std::string s,COLORREF color,int size,bool bold=false){
            RECT a{x,y,right,y+height};
            auto old=SelectObject(dc,font(hwnd,size,bold));
            SetTextColor(dc,color);
            DrawTextW(dc,W(s).c_str(),-1,&a,DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX|DT_END_ELLIPSIS);
            SelectObject(dc,old);
        };
        label(p+px(14),0,px(308),px(68),"TELEINF Financial Data",FG,15,true);
        label(px(311),0,w-p-px(240),px(68),paused?"Ⅱ  ПАУЗА":data.count()?"●  LIVE":"○  ПОИСК",paused?ACCENT2:mint,10,true);
        label(p,px(125),w-p,px(50),fmt("Блоки   %d / 5        Строки   %d        Разрывы   %d",data.count(),lines,gaps),sky,10,true);
        if(!lines){
            int mid=(h+px(120))/2;
            label(p,mid-px(35),w-p,px(35),paused?"Просмотр приостановлен":"Ожидание данных TELEINF",FG,15,true);
            label(p,mid,w-p,px(32),"Данные появятся при приёме выбранных страниц в Live.",MUTED,10);
        }
        label(p,h-px(49),w-p,px(46),"Просмотр эфира    ·    ?  не удалось прочитать    ·    ...  пропуск строк    ·    По сигналу  —  оценка",MUTED,9);
    }
    LRESULT proc(UINT m,WPARAM w,LPARAM l)override{
        switch(m){
        case WM_CREATE:
            pause=button(hwnd,101,"Пауза");
            mode=button(hwnd,102,"Пакеты");
            for(int i=0;i<6;i++)tabs[i]=button(hwnd,110+i,"");
            grid=listview(hwnd,120,{{"Страница",88},{"Строки",72},{"Данные TELEINF",400},{"Приём",145}});
            ListView_SetImageList(grid,ImageList_Create(1,px(31),ILC_COLOR32,1,1),LVSIL_SMALL);
            SendMessageW(grid,WM_SETFONT,(WPARAM)font(hwnd,11,false,L"Consolas"),TRUE);
            layout();refresh(true);SetTimer(hwnd,1,350,nullptr);return 0;
        case WM_COMMAND:{
            int id=LOWORD(w);
            if(id==101){paused=!paused;set_text(pause,paused?"Продолжить":"Пауза");refresh(true);}
            else if(id==102){raw=!raw;set_text(mode,raw?"Сводка":"Пакеты");populate();}
            else if(id>=110 && id<116){filter=id-110;populate();if(lines)ListView_EnsureVisible(grid,0,FALSE);}
            break;
        }
        case WM_TIMER:if(!paused)refresh();return 0;
        case WM_SIZE:if(grid && w!=SIZE_MINIMIZED)layout();return 0;
        case WM_GETMINMAXINFO:((MINMAXINFO*)l)->ptMinTrackSize={px(710),px(410)};return 0;
        case WM_NOTIFY:{
            auto* cd=(NMLVCUSTOMDRAW*)l;
            if(cd->nmcd.hdr.hwndFrom!=grid || cd->nmcd.hdr.code!=NM_CUSTOMDRAW)break;
            switch(cd->nmcd.dwDrawStage){
            case CDDS_PREPAINT:return CDRF_NOTIFYITEMDRAW;
            case CDDS_ITEMPREPAINT:return CDRF_NOTIFYSUBITEMDRAW;
            case CDDS_ITEMPREPAINT|CDDS_SUBITEM:
                cd->clrTextBk=cd->nmcd.dwItemSpec%2?RGB(29,36,45):RGB(34,42,52);
                cd->clrText=cd->iSubItem==0?mint:cd->iSubItem==1?MUTED:FG;
                if(cd->iSubItem==3){
                    wchar_t value[64]{};
                    ListView_GetItemText(grid,int(cd->nmcd.dwItemSpec),3,value,64);
                    cd->clrText=!wcscmp(value,L"Принято")?mint:!wcscmp(value,L"Исправлено")?sky:ACCENT2;
                }
                return CDRF_DODEFAULT;
            }
            break;
        }
        case WM_ERASEBKGND:return 1;
        case WM_PAINT:{
            PAINTSTRUCT ps;auto dc=BeginPaint(hwnd,&ps);
            RECT r;GetClientRect(hwnd,&r);
            HDC mem=CreateCompatibleDC(dc);auto bmp=CreateCompatibleBitmap(dc,r.right,r.bottom);
            auto old=SelectObject(mem,bmp);
            paint(mem,r);BitBlt(dc,0,0,r.right,r.bottom,mem,0,0,SRCCOPY);
            SelectObject(mem,old);DeleteObject(bmp);DeleteDC(mem);EndPaint(hwnd,&ps);return 0;
        }
        case WM_NCDESTROY:{auto ret=Window::proc(m,w,l);delete this;return ret;}
        }
        return Window::proc(m,w,l);
    }
};
