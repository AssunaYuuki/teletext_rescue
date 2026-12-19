// Presentation of the independent IDENT service. Only display copies are changed.
#include "live.h"
#include "nabts/printdocs.h"
#include <algorithm>
#include <cctype>
#include <sstream>
#include <fstream>

namespace {
using Book = std::map<int,LivePage>;
using Library = std::map<int,Book>;
enum { Red=1, Green, Yellow, Blue, Pink, Cyan, White };
std::string trim(std::string s) {
    auto a=s.find_first_not_of(" \t\r");
    return a==s.npos ? "" : s.substr(a,s.find_last_not_of(" \t\r")-a+1);
}
std::string shortText(std::string s) {
    std::istringstream in(s);
    std::string w,out;
    while (in>>w) { if(!out.empty()) out+=' '; out+=w; }
    return out;
}
std::string field(const Row& r,int x,int end) {
    std::string s;
    for (;x<end;++x) s+=r[x]>=32 && r[x]<127 ? (char)r[x] : ' ';
    return trim(s);
}
IdentKind kind(const LivePage& p) {
    auto it=p.rows.find(0);
    return it==p.rows.end()?IdentKind::Other:ident_kind(it->second);
}
std::string section(int pn) {
    switch(pn&0xff0) {
        case 0x100:return "CHANNEL FOUR";
        case 0x120:return "TEST DOCUMENTS";
        case 0x130:return "MAIN DAILY SCHEDULES";
        case 0x140:return "TRANSMISSION SCHEDULES";
        case 0x150:return "TRAILER PLAYOUTS";
        case 0x160:return "TRANSMISSION HISTORY";
        case 0x170:return "QUARTERLY SCHEDULES";
        case 0x180:return "EMTV DAILY SCHEDULES";
        case 0x190:return "TRANSMISSION SHEETS";
        default:return "IDENT";
    }
}
struct Title {std::string name,date;};
Title titleOf(int pn,const Library& source) {
    auto idx=source.find(pn&0xff0);
    if(idx!=source.end())for(auto& [key,pg]:idx->second) if(kind(pg)==IdentKind::Screen)
        for(auto& [r,row]:pg.rows) if(r>=7 && field(row,1,4)==fmt("%03X",pn))
            return {shortText(field(row,5,28)),field(row,28,40)};
    auto it=source.find(pn);
    if(it!=source.end())for(auto& [key,pg]:it->second) if(pg.sub==1 && pg.rows.count(8)){
        auto& row=pg.rows.at(8);return {shortText(field(row,4,24)),field(row,28,40)};
    }
    return {};
}
void add(Row& row,int x,int colour,const std::string& text) {
    if(x>=40||x<0)return;
    row[x++]=(u8)colour;
    for(unsigned char c:text) {if(x>=40)break;row[x++]=(c>=32&&c<127)?c:' ';}
}
Row& put(LivePage& p,int y,int colour,const std::string& text,int start=0) {
    auto& r=p.rows[y];r.fill(' ');add(r,start,colour,text);return r;
}
void bar(LivePage& p,int y,const std::string& left,const std::string& right,int fg=Yellow) {
    Row& r=p.rows[y];r.fill(' ');r[0]=Blue;r[1]=0x1d;
    int x=std::max(4,38-(int)right.size());
    add(r,2,fg,left.substr(0,x-3));add(r,x,White,right);
}
LivePage base(const LivePage& src,std::string label,int part,int count) {
    LivePage p;
    p.number=src.number;p.frame=src.frame;p.tx=src.tx;
    p.counter=part;p.of=count;p.rows[0]=src.rows.at(0);
    auto& h=p.rows[0];
    // Header counter is non-display data. Keep clock and national set independent.
    std::fill(h.begin(),h.begin()+32,' ');
    add(h,0,White,fmt("P%03X",p.number));add(h,7,Cyan,"IDENT");add(h,14,White,label.substr(0,16));
    h[31]=Yellow;
    return p;
}
void directory(int pn,Book& b,const Library& lib,const LivePage& src) {
    auto p=base(src,"DIRECTORY",1,1);
    bar(p,2,pn==0x100?"FULL INDEX":section(pn),fmt("%03X",pn));
    if(pn==0x100){
        put(p,4,Cyan,"PAGE   SERVICE");
        int y=6;
        for(int page:{0x101,0x102,0x120,0x130,0x140,0x150,0x160,0x170,0x180,0x190}){
            if(page==0x120 && !lib.count(page))continue;
            auto& r=put(p,y++,Green,fmt("%03X",page));
            add(r,7,White,page==0x101?"REAL TIME PAGE":page==0x102?"CHANNEL FOUR LOGO":section(page));
            if(page==0x102||page==0x120)++y;
        }
        bar(p,23,"101  REAL TIME","102  LOGO",Cyan);
    }else{
        auto& head=put(p,4,Cyan,"PAGE  TITLE");add(head,27,Cyan,"ISSUED");
        int y=6;
        for(int id=1;id<=9;++id) {
            int page=pn+id;
            auto t=titleOf(page,lib);
            if(t.name.empty() && !lib.count(page))continue;
            auto& r=put(p,y++,Green,fmt("%03X",page));add(r,6,White,t.name.empty()?"Receiving...":t.name.substr(0,20));add(r,27,Yellow,t.date);
        }
        bar(p,23,"100  FULL INDEX","101  REAL TIME",Cyan);
    }
    b.clear();b.emplace(1,std::move(p));
}
using Block=std::map<int,Rows>;
void binaryView(Book& book,const LivePage& src,const Block& data,Title title) {
    int n=0,slots=0;
    for(auto& [sub,rows]:data)slots+=(int)rows.size();
    int count=std::max(1,((int)data.size()+10)/11);
    Book out;
    for(int i=1;i<=count;++i){
        auto p=base(src,"DATA",i,count);
        bar(p,2,section(src.number),fmt("%d/%d",i,count));
        auto& r=put(p,4,Cyan,title.name.empty()?"IDENT DATA":title.name.substr(0,25));add(r,27,White,title.date);
        put(p,6,White,fmt("%d subpages    %d bytes received",(int)data.size(),slots*40));
        put(p,8,Yellow,"SUB      ROWS 01-22              RX");
        out.emplace(i,std::move(p));
    }
    for(auto& [sub,rows]:data){
        auto& p=out.at(1+n/11);
        auto& r=put(p,9+n%11,Cyan,fmt("%04X",sub));
        std::string map;for(int y=1;y<=22;++y)map+=rows.count(y)?'o':'-';
        add(r,9,Green,map);add(r,33,White,fmt("%2d",(int)rows.size()));++n;
    }
    for(auto& [k,p]:out) {
        put(p,21,Cyan,"o received     - absent or unused");
        bar(p,23,fmt("%03X  INDEX",src.number&0xff0),"BINARY PAYLOAD",Cyan);
    }
    book.swap(out);
}
bool timeAt(const std::string& s,size_t pos,bool seconds) {
    int len=seconds?8:5;
    if(pos+len>s.size())return false;
    for(int i=0;i<len;++i) {
        char c=s[pos+i];
        if(i==2 || i==5) { if(c!=':' && (seconds || c!='.'))return false; }
        else if(!std::isdigit((unsigned char)c))return false;
    }
    return true;
}
struct Line {int color=White;std::string text,time,duration;};
using Lines=std::vector<Line>;
void wrap(Lines& lines,std::string s,int color=White) {
    s=shortText(s);
    while(s.size()>38){
        auto pos=s.rfind(' ',38);
        if(pos==0 || pos==s.npos)pos=38;
        lines.push_back({color,s.substr(0,pos)});s=trim(s.substr(pos));
    }
    if(!s.empty())lines.push_back({color,s});
}
std::string clean(std::string s) {
    const std::string lost="\xE2\x96\x91";
    size_t pos=0;
    while((pos=s.find(lost,pos))!=std::string::npos){
        size_t end=pos;while(s.compare(end,3,lost)==0)end+=3;
        s.replace(pos,end-pos," (gap) ");
    }
    return s;
}
std::string cut(const std::string& s,int pos,int length) {
    return pos>=0 && pos<(int)s.size()?trim(s.substr(pos,length)):"";
}
// Event columns are positions in the printed line, after tab expansion.
// Only rows with a complete clock and a printable title enter the listing.
void event(Lines& list,int pn,const std::string& s) {
    int group=pn&0xff0;
    bool schools=pn>=0x146 && pn<=0x149;
    int offset=-1,col=0,end=0,run=-1;
    bool full=true;
    if(group==0x140||group==0x190){
        offset=schools?13:9;col=schools?38:35;run=schools?62:58;end=run;
    }else if(group==0x160){
        offset=0;col=8;end=48;run=48;
    }else if(group==0x170){
        offset=2;col=8;end=62;full=false;
    }else if(group==0x180){
        offset=0;col=8;end=40;full=false;
    }else if(group==0x150){
        offset=0;col=5;end=40;full=false;
    }
    if(offset<0||!timeAt(s,offset,full))return;
    std::string title=shortText(cut(s,col,end-col));
    if(title.empty() || title.find("(gap)")!=title.npos)return;
    if (group==0x170) {
        size_t tail=title.find_last_not_of(" 0");
        if(tail!=title.npos && tail+2<title.size())title.erase(tail+1);
        if(title.rfind("00 ",0)==0)title.erase(0,3);
    }
    if(title.find("00000")!=title.npos)return;
    auto dur=cut(s,run,6);
    if(dur.size()!=6 || !std::isdigit((unsigned char)dur[0]) || !timeAt(dur,1,false))dur.clear();
    if(group==0x170) {
        dur=cut(s,62,5);
        if(dur.find_first_not_of("0123456789-")!=dur.npos) dur.clear();
    }
    auto time=cut(s,offset,full?8:5);
    if(!full && time.size()==5 && time[2]=='.')time[2]=':';
    if(!list.empty() && list.back().time==time && list.back().text==title)return;
    int w=dur.empty()?28:21;
    std::string rest;
    if((int)title.size()>w){
        size_t i=title.rfind(' ',w);if(i==title.npos || i<8)i=w;
        rest=trim(title.substr(i));title.resize(i);
    }
    list.push_back({White,title,time,dur});
    if(!rest.empty())wrap(list,rest,White);
}
void printView(Book& book,const LivePage& src,const Block& blocks,const Title& title) {
    int pn=src.number;
    Bytes raw;
    int gaps=0,last=-1;
    for(auto& [sub,rows]:blocks) {
        if(rows.empty())continue;
        int number=(sub>>4)*10+(sub&15);
        if(last>=0 && number!=last+1){raw.insert(raw.end(),{10,255,10});++gaps;}
        last=number;
        int top=(&rows==&blocks.rbegin()->second)?rows.rbegin()->first:22;
        for(int y=1;y<=top;++y) {
            auto it=rows.find(y);
            if(it==rows.end()){raw.insert(raw.end(),40,255);++gaps;}
            else raw.insert(raw.end(),it->second.begin(),it->second.end());
        }
    }
    auto text=clean(printer_text(raw));
    Lines list,detail;
    std::istringstream in(text);std::string l;
    auto summary=allocation_summary(text);
    if(!summary.empty()){
        std::istringstream a(summary);
        while(std::getline(a,l)){
            if(l.empty()){if(list.size()%16!=0)list.emplace_back();continue;}
            wrap(list,l,l[0]==' '?White:Cyan);
        }
    }
    bool test=pn==0x125 || pn==0x129;
    std::string message;
    for(;std::getline(in,l);){
        auto s=shortText(l);
        if(s.empty()||s.find_first_not_of("-=*+_ .")==s.npos)continue;
        if(s.find("0000000010000000")!=s.npos)continue;
        if(s.size()>60 && std::count(s.begin(),s.end(),'*')>10){
            auto f=s.find_first_not_of("* "),e=s.find_last_not_of("* ");
            if(f==s.npos)continue;
            s=s.substr(f,e-f+1);
        }
        auto failure=s.find("UNABLE TO PRINT");
        if(failure!=s.npos)message=s.substr(failure,s.find_last_not_of("* ")-failure+1);
        if(s.find("00000000")!=s.npos) {
            if(s.find("NEXT")!=s.npos || s.find("PREV")!=s.npos || s.find("0000:00:")!=s.npos)continue;
            for(size_t pos=0;(pos=s.find("00000000",pos))!=s.npos;){
                size_t end=s.find_first_not_of('0',pos);
                s.replace(pos,end-pos," (?) ");
            }
        }
        if(!test)event(list,pn,l);
        if(test) {
            for(size_t i=0;i<s.size();i+=38) detail.push_back({i?White:Cyan,s.substr(i,38)});
        } else {
            if(s.size()>25 && s.find_first_not_of("lqkxjm ")==s.npos)continue;
            int colour=White;
            if(s.find("(gap)")!=s.npos)colour=Yellow;
            else if(timeAt(s,0,false)||s.find("DAY")!=s.npos)colour=Cyan;
            else if(s.find("Schedule")!=s.npos||s.find("SCHEDULE")!=s.npos)colour=Green;
            wrap(detail,s,colour);
        }
    }
    bool notice=!message.empty() && list.empty();
    if(notice){
        list.push_back({Yellow,"Printer message"});
        wrap(list,message,Cyan);
        for(auto& rec:detail)if(rec.text.find("Date Last Edited")!=rec.text.npos)list.push_back(rec);
    }
    if(detail.empty())detail.push_back({Yellow,"Receiving document..."});
    while(!list.empty()&&list.back().text.empty())list.pop_back();
    std::vector<Lines> pages;
    auto paginate=[&](const Lines& lines) {
        for(size_t i=0;i<lines.size();){
            auto end=std::min(i+16,lines.size());
            if(end<lines.size() && !lines[end-1].time.empty() && lines[end].time.empty())--end;
            pages.emplace_back(lines.begin()+i,lines.begin()+end);i=end;
        }
    };
    paginate(list);
    int tables=(int)pages.size();
    paginate(detail);
    Book out;
    for(int n=0;n<(int)pages.size();++n){
        bool table=n<tables;
        auto pg=base(src,table?"LISTINGS":"DOCUMENT",n+1,(int)pages.size());
        bar(pg,2,section(pn),fmt("%d/%d",n+1,(int)pages.size()));
        auto& head=put(pg,3,Cyan,title.name.empty()?"IDENT PRINT":title.name.substr(0,25));add(head,27,White,title.date);
        if(table && !notice && summary.empty()){
            auto& r=put(pg,5,Yellow,"TIME      PROGRAMME");
            if((pn&0xff0)==0x170)add(r,32,Yellow,"WEEKS");
            else if((pn&0xff0)!=0x150 && pn!=0x181)add(r,32,Yellow,"LENGTH");
        }else put(pg,5,Green,notice&&table?"STATUS":table?"ALLOCATION":test?"CHARACTER TEST":"PRINT TEXT");
        int y=6;
        for(auto& line:pages[n]){
            if(!line.time.empty()) {
                auto& r=put(pg,y,Green,line.time);
                add(r,10,White,line.text);
                if(!line.duration.empty())add(r,32,Cyan,line.duration);
            }else put(pg,y,line.color,line.text,table&&!notice&&summary.empty()?10:0);
            ++y;
        }
        std::string right=table?fmt("TEXT FROM %d",tables+1):gaps?"GAPS MARKED":"PRINT TEXT";
        bar(pg,23,fmt("%03X  INDEX",pn&0xff0),right,Cyan);
        out.emplace(n+1,std::move(pg));
    }
    book.swap(out);
}
} // namespace

void identPreview(int pn,Book& subs,const Library& source) {
    if(pn<0x100 || pn>0x198 || pn==0x101 || pn==0x102 || subs.empty())return;
    Block blocks;
    const LivePage* latest=nullptr;
    bool binary=false;
    for(auto& [k,p]:subs){
        auto type=kind(p);
        if(type==IdentKind::Other)continue;
        if(!(pn&15) && type==IdentKind::Screen){directory(pn,subs,source,p);return;}
        if(type==IdentKind::Screen)continue;
        if(!latest || p.frame>latest->frame)latest=&p;
        binary|=type==IdentKind::Data;
        for(auto& [r,row]:p.rows)if(r>=1 && r<=22)blocks[p.sub].try_emplace(r,row);
    }
    if(!latest)return;
    auto title=titleOf(pn,source);
    if(binary)binaryView(subs,*latest,blocks,title);
    else printView(subs,*latest,blocks,title);
}

void LiveDecoder::indexIdent(const std::string& path) {
    // Bound the optional file index. For large captures use ordinary live reception.
    std::ifstream f(P(path),std::ios::binary|std::ios::ate);
    if(!f || f.tellg()>64*1024*1024)return;
    f.seekg(0);
    Packet42 p;
    int count=0;
    for(int i=0;i<5000 && f.read((char*)p.data(),42);++i){
        if(ham::dec[p[0]]!=1||ham::dec[p[1]]!=0)continue;
        Row r{};
        for(int x=8;x<40;++x)r[x]=p[x+2]&127;
        auto type=ident_kind(r);
        if((type==IdentKind::Print||type==IdentKind::Data) && ++count>=3)break;
    }
    if(count<3)return;
    Library source,ready;
    auto data=collect_ident(read_t42(path));
    for(auto& [pn,subs]:data) for(auto& [sub,rows]:subs) {
        if(rows.size()<2)continue;
        auto& pg=source[pn][sub];pg.number=pn;pg.sub=sub;pg.rows=std::move(rows);
    }
    for(auto& [pn,subs]:source){
        auto b=subs;
        identPreview(pn,b,source);
        ready.emplace(pn,std::move(b));
    }
    std::lock_guard<std::mutex> guard(mu_);
    identIndex_.swap(ready);
}

std::map<std::string, IdentPageView> ident_formatted_pages(const std::string& t42_path) {
    std::map<std::string, IdentPageView> out;
    if (t42_path.empty()) return out;
    std::ifstream f(P(t42_path), std::ios::binary | std::ios::ate);
    if (!f || f.tellg() > 64 * 1024 * 1024) return out;
    f.seekg(0);
    Packet42 p;
    int count = 0;
    for (int i = 0; i < 8000 && f.read((char*)p.data(), 42); ++i) {
        if (ham::dec[p[0]] != 1 || ham::dec[p[1]] != 0) continue;
        Row r{};
        for (int x = 8; x < 40; ++x) r[x] = p[x + 2] & 127;
        auto type = ident_kind(r);
        if ((type == IdentKind::Print || type == IdentKind::Data) && ++count >= 2) break;
    }
    if (count < 2) return out;
    Library source;
    auto data = collect_ident(read_t42(t42_path));
    for (auto& [pn, subs] : data) {
        for (auto& [sub, rows] : subs) {
            if (rows.size() < 2) continue;
            auto& pg = source[pn][sub];
            pg.number = pn;
            pg.sub = sub;
            pg.rows = std::move(rows);
        }
    }
    for (auto& [pn, subs] : source) {
        if (pn == 0x101 || pn == 0x102) continue;
        auto b = subs;
        identPreview(pn, b, source);
        IdentPageView view;
        if (pn == 0x100) view.title = "FULL INDEX";
        else if (!(pn & 15)) view.title = section(pn);
        else {
            auto t = titleOf(pn, source);
            view.title = !t.name.empty() ? (t.date.empty() ? t.name : t.name + " · " + t.date) : section(pn);
        }
        for (auto& [k, pg] : b) view.subpages.push_back(std::move(pg.rows));
        if (!view.subpages.empty()) out.emplace(fmt("%03X", pn), std::move(view));
    }
    return out;
}

