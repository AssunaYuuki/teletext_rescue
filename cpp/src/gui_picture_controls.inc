// These adjustments apply only to the YUY2 -> RGB preview conversion.
struct PictureValues {
    int brightness=0, contrast=100, saturation=100, sharpness=0;
    bool bypass=false;
    void convert(const uint8_t* p,int stride,Image& im)const{
        int lut[256];
        for(int i=0;i<256;i++){
            int y=((i-16)*298)>>8;
            lut[i]=128+(y-128)*contrast/100+brightness;
        }
        for(int y=0;y<im.h;y++){
            const auto* row=p+size_t(y)*stride;
            auto* d=im.px.data()+size_t(y)*im.w;
            for(int x=0;x<im.w;x+=2){
                auto* s=row+2*x;
                int u=(s[1]-128)*saturation/100,v=(s[3]-128)*saturation/100;
                int rv=(409*v)>>8,gu=(100*u+208*v)>>8,bu=(516*u)>>8;
                for(int k=0;k<2;k++){
                    int i=x+k,Y=lut[s[2*k]];
                    // Horizontal detail only, so separate video fields never mix.
                    if(sharpness && i && i+1<im.w){
                        int detail=2*Y-lut[row[2*i-2]]-lut[row[2*i+2]];
                        Y+=std::clamp(detail*sharpness/400,-32,32);
                    }
                    d[i]=uint32_t(clamp8(Y+rv))<<16 | uint32_t(clamp8(Y-gu))<<8 | clamp8(Y+bu);
                }
            }
        }
    }
};
struct PictureControls {
    std::mutex mutex;
    PictureValues values;
    PictureValues get(){std::lock_guard<std::mutex> lock(mutex);return values;}
    void set(PictureValues p){std::lock_guard<std::mutex> lock(mutex);values=p;}
};
struct PicturePanel : Window {
    PictureControls* state=nullptr;
    HWND sliders[4]{},numbers[4]{},compare{};
    PictureValues value;
    int px(int x){return S(hwnd,x);}
    void update(){
        int vals[]={value.brightness,value.contrast,value.saturation,value.sharpness};
        for(int i=0;i<4;i++){
            SendMessageW(sliders[i],TBM_SETPOS,TRUE,vals[i]);
            set_text(numbers[i],fmt(i?"%d%%":"%+d",vals[i]));
        }
        set_text(compare,value.bypass?"Применить":"Оригинал");
        state->set(value);
    }
    LRESULT proc(UINT m,WPARAM w,LPARAM l)override{
        switch(m){
        case WM_CREATE:{
            value=state->get();
            auto place=[&](HWND c,int x,int y,int width,int h){
                MoveWindow(c,px(x),px(y),px(width),px(h),TRUE);
            };
            place(label(hwnd,"Только предпросмотр  •  Запись и VBI без изменений"),16,15,410,24);
            const char* names[]={"Яркость","Контраст","Насыщенность","Резкость"};
            for(int i=0;i<4;i++){
                int y=49+i*42;
                place(label(hwnd,names[i]),16,y+4,113,24);
                sliders[i]=CreateWindowExW(0,TRACKBAR_CLASSW,L"",WS_CHILD|WS_VISIBLE|WS_TABSTOP|TBS_NOTICKS,
                    0,0,0,0,hwnd,(HMENU)(INT_PTR)(200+i),inst(),nullptr);
                SendMessageW(sliders[i],TBM_SETRANGE,TRUE,MAKELPARAM(i==0?-80:i==3?-100:0,i==0?80:i==3?100:200));
                place(sliders[i],130,y,229,30);
                numbers[i]=label(hwnd,"",0,SS_RIGHT);
                place(numbers[i],365,y+4,54,24);
            }
            place(compare=button(hwnd,101,"",BTN_ACCENT),16,224,126,33);
            place(button(hwnd,102,"Сбросить"),153,224,126,33);
            place(button(hwnd,103,"Готово"),290,224,129,33);
            RECT r{0,0,px(435),px(274)};
            AdjustWindowRectEx(&r,DWORD(GetWindowLongPtrW(hwnd,GWL_STYLE)),FALSE,0);
            SetWindowPos(hwnd,nullptr,0,0,r.right-r.left,r.bottom-r.top,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
            update();return 0;
        }
        case WM_HSCROLL:{
            auto pos=[&](int i){return int(SendMessageW(sliders[i],TBM_GETPOS,0,0));};
            value={pos(0),pos(1),pos(2),pos(3),false};
            update();return 0;
        }
        case WM_COMMAND:
            if(LOWORD(w)==101){value.bypass=!value.bypass;update();return 0;}
            if(LOWORD(w)==102){value={};update();return 0;}
            if(LOWORD(w)==103){DestroyWindow(hwnd);return 0;}
            break;
        case WM_NCDESTROY:{auto ret=Window::proc(m,w,l);delete this;return ret;}
        }
        return Window::proc(m,w,l);
    }
};
