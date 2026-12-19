// Printed documents: see printdocs.h.
#include "printdocs.h"
#include "teletext.h"
#include <cmath>
#include <set>
#include <algorithm>
#include <cctype>
#include <sstream>

namespace {
struct Key {
    std::string page; int sub, row;
    bool operator<(const Key &o) const { return std::tie(page, sub, row) < std::tie(o.page, o.sub, o.row); }
};
using Copy = std::array<u8, 40>;
const u8 LOST = 0xFF;   // a row no copy came for (inside the voted bytes)

int hdec(u8 x) { return ham::fix[x]; }

// bytes both copies read with right parity and that differ
int dist(const Copy &a, const Copy &b)
{
    int d = 0;
    for (int i = 0; i < 40; i++) if (odd_parity(a[i]) && odd_parity(b[i]) && (a[i] & 0x7F) != (b[i] & 0x7F)) d++;
    return d;
}

// the copies of one row: the biggest group of copies that agree (a row of another page put under this subcode
// by a broken header does not vote with them), then byte by byte the most frequent value of the right parity
Copy vote(std::vector<Copy> cs, int &guessed)
{
    if (cs.size() > 2) {
        if (cs.size() > 48) cs.resize(48);
        size_t best = 0; int bn = -1;
        for (size_t i = 0; i < cs.size(); i++) {
            int n = 0;
            for (auto &b : cs) if (dist(cs[i], b) <= 6) n++;
            if (n > bn) { bn = n; best = i; }
        }
        std::vector<Copy> g;
        for (auto &b : cs) if (dist(cs[best], b) <= 6) g.push_back(b);
        cs.swap(g);
    }
    Copy out{};
    for (int i = 0; i < 40; i++) {
        int good[128] = {}, all[128] = {}, gb = -1, ab = -1;
        for (auto &c : cs) {
            int v = c[i] & 0x7F;
            all[v]++;
            if (odd_parity(c[i])) good[v]++;
        }
        for (int v = 0; v < 128; v++) {
            if (good[v] && (gb < 0 || good[v] > good[gb])) gb = v;
            if (all[v] && (ab < 0 || all[v] > all[ab])) ab = v;
        }
        if (gb >= 0) out[i] = (u8)gb;
        else { out[i] = (u8)ab; guessed++; }
    }
    return out;
}

bool data_sub(const std::vector<u8> &b)   // a subpage of the file (has line ends), not a teletext cover page
{
    int lf = 0;
    for (u8 c : b) if (c == 0x0A) lf++;
    return lf >= 1;
}

std::string collapse(const std::string &s)
{
    std::string o;
    for (char c : s) {
        if (c == ' ' && (o.empty() || o.back() == ' ')) continue;
        o += c;
    }
    while (!o.empty() && o.back() == ' ') o.pop_back();
    return o;
}

// the cover subpage: an ordinary teletext page, every row a line, control codes as spaces
std::vector<std::string> cover_lines(const std::map<int, Copy> &rows)
{
    std::vector<std::string> out;
    for (auto &kv : rows) {
        std::string l;
        for (u8 c : kv.second) l += c >= 0x20 && c < 0x7F ? (char)c : ' ';
        l = collapse(l);
        if (!l.empty()) out.push_back(l);
    }
    return out;
}

void put_utf8(std::string &o, char32_t c)
{
    if (c < 0x80) o += (char)c;
    else if (c < 0x800) { o += (char)(0xC0 | (c >> 6)); o += (char)(0x80 | (c & 0x3F)); }
    else { o += (char)(0xE0 | (c >> 12)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
}

// the bytes of the file -> the text the printer printed
std::string to_text(const std::vector<u8> &b)
{
    std::string o;
    int col = 0;
    for (size_t i = 0; i < b.size(); i++) {
        u8 c = b[i];
        if (c == LOST) { put_utf8(o, 0x2591); col++; continue; }
        // Printer graphics are delimited by DCS ... ST. The 7-bit
        // recording also contains the control form 0x10 in place of ESC P.
        if ((c == 0x10 && i+3 < b.size() && b[i+1]=='9' && b[i+2]==';') ||
            (c == 0x1b && i+1 < b.size() && b[i+1]=='P')) {
            while (i+1 < b.size() && !(b[i]==0x1b && b[i+1]=='\\')) ++i;
            ++i;
            continue;
        }
        if (c == 0x1B) {
            if (++i >= b.size()) break;
            // A CSI can cross both row and subpage boundaries. Consume
            // parameters, intermediates and final (including the !| rules).
            if (b[i] == '[') {
                size_t j = i + 1;
                int n = 0;
                while (j < b.size() && b[j] >= 0x30 && b[j] <= 0x3f) {
                    if (b[j] <= '9') n = std::min(128, n*10 + b[j]-'0');
                    ++j;
                }
                if (j < b.size() && b[j] == '!' && j+1 < b.size() && b[j+1] == ' ') {
                    i = j; continue; // damaged positioning command before a space
                }
                while (j < b.size() && b[j] >= 0x20 && b[j] <= 0x2f) ++j;
                if (j == b.size()) break;
                if (b[j] >= 0x40 && b[j] <= 0x7e) {
                    if (b[j] == 'a' || b[j] == 0x60) {
                        int width = b[j] == 'a' ? std::max(1,n) : std::max(0,n-1-col);
                        o.append(width, ' '); col += width;
                    }
                    i = j;
                } else i = j-1;
            } else if ((b[i] == '(' || b[i] == ')') && i+1 < b.size()) ++i;
            continue;
        }
        if (c == 0x0A || c == 0x0D) {
            size_t j = i; int lf = 0;
            while (j < b.size() && (b[j] == 0x0A || b[j] == 0x0D)) { if (b[j] == 0x0A) lf++; j++; }
            if (lf) { o.append(lf, '\n'); col = 0; }
            else if (col) { o += '\n'; col = 0; }       // a CR alone after text: a new line too, never overprint
            i = j - 1;
            continue;
        }
        if (c == 0x0C) { if (col) o += '\n'; o += "\n"; col = 0; continue; }   // form feed
        if (c == 0x09) { int k = 8 - col % 8; o.append(k, ' '); col += k; continue; }
        if (c < 0x20 || c == 0x7F) continue;               // NUL padding, other printer codes
        o += (char)c; col++;
    }
    // no spaces at line ends, at most two empty lines in a row
    std::string r; std::string line; int empty = 0;
    auto flush = [&](bool nl) {
        while (!line.empty() && line.back() == ' ') line.pop_back();
        if (line.empty()) { if (nl && ++empty > 2) return; } else empty = 0;
        r += line; if (nl) r += '\n';
        line.clear();
    };
    for (char ch : o) { if (ch == '\n') flush(true); else line += ch; }
    flush(false);
    while (!r.empty() && r[0] == '\n') r.erase(0, 1);
    return r;
}

double entropy(const std::vector<u8> &b)
{
    if (b.empty()) return 0;
    double h = 0; size_t n[256] = {};
    for (u8 c : b) n[c]++;
    for (size_t v : n) if (v) { double p = (double)v / b.size(); h -= p * std::log2(p); }
    return h;
}
}  // namespace

IdentKind ident_kind(const Row& h)
{
    if (h[22] != 0x18 || h[17] >= 8) return IdentKind::Other;
    int matches = 0;
    for (int i=0; i<5; ++i) matches += h[12+i] == "IDENT"[i];
    if (matches < 3) return IdentKind::Other;
    // Five hidden digits after the conceal code distinguish the cover
    // (00000), text payloads (00010 / 00050) and non-text data (00011..13).
    if (h[26] == '1' && h[27] >= '1' && h[27] <= '3') return IdentKind::Data;
    if (h[26] == '1' || h[26] == '5') return IdentKind::Print;
    return IdentKind::Screen;
}

// Compact index for the IBA allocation forms. Use only the item and
// feed records actually present, not the many empty boxes on the form.
std::string allocation_summary(const std::string& text)
{
    std::istringstream in(text);
    std::string line, item, heading, out;
    while (std::getline(in,line)) {
        line=collapse(line);
        auto mark=line.find("..../00");
        auto iba=line.find("IBA ");
        if (mark!=std::string::npos && iba!=std::string::npos && iba>mark) {
            size_t start=mark;
            while (start && std::isdigit((unsigned char)line[start-1])) --start;
            item=line.substr(start,mark-start);
            if (heading.empty()) heading=line.substr(iba);
            continue;
        }
        if (item.empty() || line.empty()) continue;
        std::istringstream fields(line);
        std::string sw,range,desc;
        fields>>sw>>range;
        std::getline(fields,desc);
        if (sw.size()==7 && range.size()==15 && range[7]=='-' && !desc.empty())
            out+=item+"  "+range+"\n   "+collapse(desc)+"\n\n";
        item.clear();
    }
    if (out.empty()) return {};
    return heading+"\n\n"+out;
}

std::string printer_text(const Bytes& bytes)
{
    // A recording can start inside an ESC [ <n> a positioning command.
    size_t i = 0;
    while (i < bytes.size() && i < 3 && std::isdigit(bytes[i])) ++i;
    if (i && i+2 < bytes.size() && bytes[i] == 'a' && bytes[i+1] == ' ' && bytes[i+2] == ' ')
        return to_text(Bytes(bytes.begin()+i+1, bytes.end()));
    return to_text(bytes);
}

IdentPages collect_ident(const std::vector<Packet42>& st)
{
    IdentPages result;
    std::map<Key, std::vector<Copy>> copies;
    struct Cur { std::string page; int sub = -1, prev=0; };
    Cur cur[9];
    std::map<std::pair<int,int>,int> confidence;
    for (const auto &p : st) {
        int a = hdec(p[0]), b = hdec(p[1]);
        if (a < 0 || b < 0) continue;
        int mag = a & 7; if (!mag) mag = 8;
        int row = (a >> 3) | (b << 1);
        if (row == 0) {
            cur[mag] = Cur();
            Row header{};
            for (int k=8; k<40; ++k) header[k] = p[k+2] & 127;
            auto kind = ident_kind(header);
            if (kind == IdentKind::Other) continue;
            int h[8];
            bool ok = true;
            for (int i = 0; i < 8; i++) if ((h[i] = hdec(p[2 + i])) < 0) ok = false;
            if (!ok) { cur[mag] = Cur(); continue; }
            if (h[0]>9 || h[1]>9 || (h[6]&8) || mag!=1) continue;
            int pn=0x100+h[1]*16+h[0];
            if (pn==0x101) continue; // dynamic schedule, never vote across time
            int sub=((h[5]&3)<<12)|(h[4]<<8)|((h[3]&7)<<4)|h[2];
            if (sub>0x79 || (sub&15)>9 || (sub<2 && kind!=IdentKind::Screen)) continue;
            if (sub>1 && kind==IdentKind::Screen) continue;
            if (!sub && pn!=0x102 && (pn&15)) continue;
            int score=0;
            auto tag=fmt("%03X IDENT",pn);
            for (int i=0;i<9;++i) score+=header[8+i]==tag[i];
            if (score<7) continue;
            if (sub>1 && std::isdigit(header[28]) && std::isdigit(header[29]) &&
                ((header[28]-'0')*16+header[29]-'0')!=sub) continue;
            cur[mag]={fmt("%03X",pn),sub,0};
            for (int i=8;i<40;++i) score+=odd_parity(p[i+2]);
            if (score>confidence[{pn,sub}]) {
                confidence[{pn,sub}]=score;
                std::copy_n(("P"+tag.substr(0,3)+"    ").begin(),8,header.begin());
                result[pn][sub][0]=header;
            }
        } else if (row<=22 && cur[mag].sub>=0) {
            auto& state=cur[mag];
            bool exact=ham::dec[p[0]]>=0 && ham::dec[p[1]]>=0;
            if (!exact && (!state.prev || row!=state.prev+1)) continue;
            if (state.sub==1 && row!=6 && row!=8) { state=Cur(); continue; }
            if (state.sub>1 && state.prev && row<=state.prev) { state=Cur(); continue; }
            if (!state.sub && state.page!="102") {
                if (row!=1 && row!=5) {
                    int x=state.page=="100"?6:3;
                    if ((p[x]&127)!='1'||!std::isdigit(p[x+1]&127)||!std::isdigit(p[x+2]&127)) continue;
                }
            }
            state.prev=row;
            Copy c;
            std::copy(p.begin() + 2, p.end(), c.begin());
            auto& variants=copies[{state.page,state.sub,row}];
            if (variants.size()<64) variants.push_back(c);
        }
    }
    for (auto& [key, variants]:copies) {
        int guessed=0;
        result[std::stoi(key.page,nullptr,16)][key.sub][key.row]=vote(variants,guessed);
    }
    return result;
}

static PrintDocs from_ident(const IdentPages& data)
{
    std::map<std::string,std::map<int,Rows>> pages;
    std::map<std::pair<std::string,int>, IdentKind> kinds;
    for (auto& [pn,subs]:data) for (auto& [sub,rows]:subs) if (sub && rows.size()>1) {
        auto name=fmt("%03X",pn);
        kinds[{name,sub}]=ident_kind(rows.at(0));
        pages[name][sub].insert(std::next(rows.begin()),rows.end());
    }
    PrintDocs out;
    for (auto &pk : pages) {
        const std::string &pg = pk.first;
        // The recording may start after the cover or only contain one fragment.
        // which subpages are the file, how many rows its subpages have
        std::map<int, bool> isdata;
        int maxrow = 0, crlf = 0;
        std::vector<u8> all;
        for (auto &sk : pk.second) {
            std::vector<u8> b;
            for (auto &rk : sk.second) b.insert(b.end(), rk.second.begin(), rk.second.end());
            for (size_t i = 0; i + 1 < b.size(); i++) if ((b[i] == 0x0A && b[i + 1] == 0x0D) || (b[i] == 0x0D && b[i + 1] == 0x0A)) crlf++;
            isdata[sk.first] = kinds[{pg,sk.first}] != IdentKind::Screen;
            if (isdata[sk.first]) maxrow = std::max(maxrow, sk.second.rbegin()->first);
            if (sk.first != pk.second.begin()->first) all.insert(all.end(), b.begin(), b.end());
        }
        std::string title;
        int pn=std::stoi(pg,nullptr,16);
        auto idx=data.find(pn&0xff0);
        if(idx!=data.end() && idx->second.count(0)) for(auto& [r,row]:idx->second.at(0)){
            if(r<7 || !std::equal(pg.begin(),pg.end(),row.begin()+1)) continue;
            for(int x=5;x<40;++x)title+=row[x]>=32&&row[x]<127?(char)row[x]:' ';
            title=collapse(title);
        }
        for (auto &sk : pk.second)
            if (!isdata[sk.first]) {
                for (auto &l : cover_lines(sk.second))
                    if (title.empty() && l.find("following pages") == std::string::npos && l.find("IDENT") == std::string::npos) title = l;
                if (!title.empty()) break;
            }
        int binary = 0;
        for (const auto& sk : pk.second) binary += kinds[{pg,sk.first}] == IdentKind::Data;
        if (binary || (crlf < 20 && all.size() >= 2000 && entropy(all) > 6.0)) {
            out.scrambled.push_back({pg, title, binary ? binary : (int)pk.second.size() - 1});
            continue;
        }
        if (!maxrow) continue;
        PrintDoc d;
        d.page = pg;

        std::string head;
        std::vector<u8> bytes;
        int last = pk.second.rbegin()->first, prev=-1;
        for (auto &sk : pk.second) {
            if (!isdata[sk.first]) {
                for (auto &l : cover_lines(sk.second)) head += l + "\n";
                continue;
            }
            int number=(sk.first>>4)*10+(sk.first&15);
            if(prev>=0 && number!=prev+1)bytes.insert(bytes.end(),{10,LOST,10});
            prev=number;
            d.subpages++;
            int top = sk.first == last ? sk.second.rbegin()->first : 22;   // the last subpage may be shorter
            for (int r = 1; r <= top; r++) {
                auto it = sk.second.find(r);
                if (it == sk.second.end()) { bytes.insert(bytes.end(), 40, LOST); d.lost++; }
                else bytes.insert(bytes.end(), it->second.begin(), it->second.end());
                d.rows++;
            }
        }
        d.text = printer_text(bytes);
        // A damaged run of printer tab stops can decode as a long 000...1 pattern.
        if (d.text.rfind("0000000010000000",0)==0) {
            auto end=d.text.find('\n');
            if(end!=std::string::npos) d.text.erase(0,end+1);
        }
        auto overview = allocation_summary(d.text);
        if (!overview.empty()) d.text = overview + std::string(60, '-') + "\n" + d.text;
        if (title.empty()) {
            size_t a = d.text.find_first_not_of("\n *=-");
            if (a != std::string::npos) title = collapse(d.text.substr(a, d.text.find('\n', a) - a));
            if (title.size() > 60) title = title.substr(0, 60);
        }
        d.title = title;
        if (!head.empty()) d.text = head + std::string(60, '-') + "\n" + d.text;
        out.docs.push_back(std::move(d));
    }
    return out;
}

PrintDocs printer_docs(const std::vector<Packet42> &st) { return from_ident(collect_ident(st)); }

int write_printer_docs(const PrintDocs &d, const std::string &dir, const std::string &source_name)
{
    if (d.docs.empty()) return 0;
    make_dirs(dir);
    std::string idx = "Printed documents sent as teletext pages in " + source_name + "\n"
                      "(each page: its subpages put together in order, every row voted over all copies received)\n\n";
    int n = 0;
    for (auto &doc : d.docs) {
        write_text(path_join(dir, doc.page + ".txt"), doc.text);
        idx += fmt("%s.txt  %-40s  subpages %d, rows %d, lost rows %d\n", doc.page.c_str(), doc.title.c_str(), doc.subpages, doc.rows, doc.lost);
        n++;
    }
    if (!d.scrambled.empty()) {
        idx += "\nNon-text payloads (received rows in ../data)\n";
        for (auto &s : d.scrambled) idx += fmt("%s       %-40s  subpages %d\n", s.page.c_str(), s.title.c_str(), s.subpages);
    }
    write_text(path_join(dir, "index.txt"), idx);
    return n;
}

// The filename is printed on row 19, not a download envelope. Export
// snapshots of the received display, keeping each magazine independent.
int export_ident(const std::string& stream, const std::string& dir)
{
    auto packets = read_t42(stream);
    struct Schedule {
        Rows rows;
        std::vector<std::pair<std::string,std::string>> snapshots;
        bool named = false;
    };
    std::map<int, Schedule> schedules;
    int active[9] = {};
    bool found = false;
    for (const auto& p : packets) {
        int a=ham::fix[p[0]], b=ham::fix[p[1]];
        if (a<0 || b<0) continue;
        int mag=(a&7) ? a&7 : 8, row=(a>>3)+2*b;
        Row data{};
        for (int i=0;i<40;++i) data[i]=p[i+2]&127;
        if (row==0) {
            active[mag]=0;
            auto kind=ident_kind(data);
            if (kind==IdentKind::Other) continue;
            found=true;
            if (kind!=IdentKind::Screen || ham::fix[p[2]]!=1 || ham::fix[p[3]]!=0) continue;
            if (ham::fix[p[8]]<0 || (ham::fix[p[8]]&8)) continue;
            int page=active[mag]=100*mag+1;
            if (ham::fix[p[5]]>=0 && (ham::fix[p[5]]&8)) schedules[page].rows.clear();
            continue;
        }
        int page=active[mag];
        if (!page || row>19 || (row!=2 && row<5) || !(data[0]==13 || data[1]==13)) continue;
        if (!std::all_of(p.begin()+2,p.end(),[](u8 c){return odd_parity(c);})) continue;
        auto& s=schedules[page];
        auto& rows=s.rows;
        if (row==19) {
            auto name=fmt("SCHED%d.TXT",page);
            if (std::equal(name.begin(),name.end(),data.begin()+2)) s.named=true;
            continue;
        }
        rows[row]=data;
        if (row!=17 || !rows.count(2) || !rows.count(5)) continue;
        std::string current,body;
        for (auto& [r, chars] : rows) {
            std::string line;
            for (auto c : chars) line += c>=32 && c<127 ? (char)c : ' ';
            while (!line.empty() && line.back()==' ') line.pop_back();
            if (line.empty()) continue;
            if (r==2) current=line;
            else body+=line+"\n";
        }
        if (current.size()>=10 && current[4]==':' && current[7]==':')
            s.snapshots.emplace_back(current,body);
    }
    if (!found) return 0;
    auto collected=collect_ident(packets);
    int n=write_printer_docs(from_ident(collected),path_join(dir,"print"),basename(stream));
    // Keep received data rows, without inferring bytes for missing slots.
    // The manifest maps every 40-byte record back to its subpage and row.
    std::string db=path_join(dir,"data"), table="page,subcode_hex,row,offset,length,kind\n";
    for (auto& [pn,subs]:collected) {
        Bytes data;
        for (auto& [sub,rows]:subs) {
            auto type=ident_kind(rows.at(0));
            if (type!=IdentKind::Data && type!=IdentKind::Print) continue;
            for (auto& [r,line]:rows) if (r) {
                table+=fmt("%03X,%04X,%d,%zu,40,%s\n",pn,sub,r,data.size(),type==IdentKind::Data?"data":"print");
                data.insert(data.end(),line.begin(),line.end());
            }
        }
        if (!data.empty()) { make_dirs(db); write_file(path_join(db,fmt("%03X.bin",pn)),data); }
    }
    if (table.find("\n1")!=std::string::npos) write_text(path_join(db,"rows.csv"),table);
    for (const auto& [page,s] : schedules) {
        if (s.snapshots.empty()) continue;
        std::map<std::string,int> counts;
        int best=0;
        for (auto& frame : s.snapshots) best=std::max(best,++counts[frame.second]);
        std::string text,previous;
        for (auto& [current,body] : s.snapshots) {
            // Prefer repeated listings to an isolated bad reading.
            if (counts[body]<std::min(2,best) || body==previous) continue;
            text += fmt("%d IDENT\n",page)+current+"\n"+std::string(40,'-')+"\n"+body+"\n";
            previous=body;
        }
        make_dirs(dir);
        write_text(path_join(dir,s.named ? fmt("SCHED%d.TXT",page) : fmt("%d.txt",page)),text);
        ++n;
    }
    return n;
}
