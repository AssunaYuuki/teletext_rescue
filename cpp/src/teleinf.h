#pragma once
#include "nabts/teletext.h"
#include <array>
#include <cmath>
#include <string>

// TELEINF P1..P5. Store bytes in their broadcast code page (Windows-1251).
struct TeleinfPage {
    struct Row {
        std::string data;
        int missing = 0, fixed = 0;
        bool estimated = false;
    };
    std::array<Row,24> rows;
    bool inferred = false;
    int64_t frame = 0;
    bool present() const { return frame != 0; }
};
struct TeleinfView {
    std::array<TeleinfPage,5> pages;
    uint64_t revision = 0;
    int count() const {
        int n=0;
        for(auto& p:pages) n+=p.present();
        return n;
    }
};

class TeleinfDecoder {
    using Row=TeleinfPage::Row;
    int active=-1, last=0;
    int64_t since=0;
    static bool marker(const std::string& s) {
        if(s.size()!=20 || s[0]!='\\' || s[1]!='P' || s[2]<'1' || s[2]>'5' || s[3]!=' ')return false;
        int digits=0;
        for(int i=4;i<13;i++)digits+=s[i]>='0' && s[i]<='9';
        return digits>=5 && (s[13]=='\r' || s[14]=='\n');
    }
    void put(int r, Row row, int64_t frame) {
        if(r==2 && marker(row.data)){
            active=row.data[2]-'1';
            since=frame;
            last=1;
            auto& page=view.pages[active];
            // Never combine bodies across different message identifiers.
            if(page.rows[2].data!=row.data) page={};
            page.inferred=false;
        }
        if(active<0 || frame-since>8 || r<2 || r>23 || r<last)return;
        auto& page=view.pages[active];
        auto& old=page.rows[r];
        if(r==2 && !marker(row.data))return;
        if(!old.data.empty() && (old.missing<row.missing ||
            (old.missing==row.missing && !old.estimated && row.estimated && old.fixed<6)))return;
        old=std::move(row);
        page.frame=frame+1;
        last=r;
        ++view.revision;
    }
public:
    TeleinfView view;
    void packet(const uint8_t* p,int64_t frame) {
        int a=ham::fix[p[0]], b=ham::fix[p[1]];
        if(a<0 || b<0 || (a&7)!=7)return;
        int r=2*b+(a>>3);
        if(!r){active=-1;return;}
        if(r<2 || r>23 || (r!=2 && (active<0 || frame-since>8)))return;
        Row row;
        for(int i=2;i<42;i+=2){
            int lo=ham::fix[p[i]],hi=ham::fix[p[i+1]];
            if(lo<0 || hi<0){row.data+='?';++row.missing;}
            else {
                row.fixed+=(ham::dec[p[i]]<0)+(ham::dec[p[i+1]]<0);
                row.data+=char(lo+16*hi);
            }
        }
        if(row.missing<=10)put(r,std::move(row),frame);
    }
    void analog(const uint8_t* samples,int64_t frame);
};
