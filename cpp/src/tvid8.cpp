#include "tvid8.h"
#include "nabts/png.h"
#include "ui/util.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <charconv>
#include <cstring>
#include <stdexcept>
#include <bit>
#include "rtr_preview.inc"
#include "rtr_ft1.inc"
#include "rtr_catalog.inc"

bool TviD8::supported(const VbiGeometry& g)
{
    return g.pal && !g.fmt && g.validSamples == 1440 && std::abs(g.lineSamples - 1728) < 1;
}

// RTR recordings, SAA713x at 27 MHz. Align to the pilot and the first
// byte, then equalize at fractional bit centres. Nibbles arrive high first.
bool TviD8::slice(const uint8_t* p, Packet& packet)
{
    if (p[40] < 120 || p[40] - p[94] < 45) return false;
    static constexpr int ref[] = {
        60,59,60,61,66,72,81,90,101,110,120,127,133,137,141,144,147,149,150,151,152,153,153,154,
        154,155,155,156,156,157,158,159,159,160,161,161,162,162,162,162,161,161,159,157,153,149,
        142,134,122,111,99,91,88,91,102,116,132,144,153,157,158,157,157,157,158,160,159,157,152,
        145,136,127,117,110,101,95,88,83,78,74,70,68,66,66,65,65,64,64,65,67,72,78,88,98};
    int cost[11] = {};
    for (int k = 0; k <= 10; ++k)
        for (int j = 0; j < 94; ++j) {
            int e = p[j+5+k] - ref[j];
            cost[k] += e*e;
        }
    int i = int(std::min_element(cost,cost+11) - cost);
    if (cost[i] > 94*24*24) return false;
    i = std::clamp(i,1,9);
    double off = std::clamp(i-5 + .5*(cost[i-1]-cost[i+1])/(cost[i-1]+cost[i+1]-2*cost[i]+1e-8), -4.,4.);
    static constexpr double fir[] = {-.23,-.01,.01,-.07,-.04,-.01,.08,.09,.13,.15,.24,.25,.27,.24,.09,-.02,-.04,-.02,-.04,-.19,.03};
    packet.fill(0);
    for (int b = 0; b < 180; ++b) {
        double x = 22.75 + off + b*(1728./222.), v = 0;
        int q = int(x);
        for (int d = -10; d <= 10; ++d)
            v += fir[d+10] * (p[q+d] + (x-q)*(p[q+d+1]-p[q+d]) - 110);
        if (b < 4) { if (v <= 0) return false; }
        else if (v > 0) packet[(b-4)/8] |= 1 << (((b-4)%8)^4);
        if (b == 11 && packet[0] != 0xD8) return false;
    }
    return true;
}

int TviD8::probe(const uint8_t* p, int n, int stride)
{
    std::map<int,int> hits;
    int total = 0, best = 0;
    Packet a;
    for (int f = 0; f < n; ++f)
        if (slice(p + size_t(f)*stride, a)) {
            ++total;
            best = std::max(best, ++hits[a[1]*256+a[2]]);
        }
    return best >= 3 ? total : 0;
}

void TviD8::reset()
{
    std::lock_guard<std::mutex> lk(lock_);
    files_.clear(); lines_.clear(); log_.clear(); slowLog_.clear(); path_.clear();
    slowFrames_.clear();slowSaved_.clear();slowDone_=0;
    blockCount_ = count_ = slowCount_ = written_ = slowWritten_ = 0;
    activity_.store(0, std::memory_order_relaxed);
}

static std::string slowBits(const uint8_t* p)
{
    if (p[29]<100 || p[44]>115 || p[60]<100 || p[75]>115) return {};
    // Re-estimate phase on both halves of the fT1 line. A fixed centre
    // loses many address bits when horizontal tracking drifts.
    auto level=[&](int x) {
        int sum=0;for(int j=-3;j<=3;++j) sum+=p[x+j];
        return sum/7.;
    };
    auto phase=[&](int start) {
        double best=-1e9;int result=28;
        for (int off=21;off<=35;++off) {
            double score=-2.2*(off-28)*(off-28);
            for (int j=start;j<start+40;++j)
                score+=std::min(45.,std::abs(level(off+(1728*j+55)/111)-105));
            if (score>best) {best=score;result=off;}
        }
        return result;
    };
    int a=phase(0),z=phase(40);
    std::array<double,90> samples{};
    for (int j=0;j<90;++j)
        samples[j]=level(int(std::lround(a+(z-a)*std::clamp((j-20)/40.,0.,1.)+1728.*j/111)));
    auto order=samples;
    std::sort(order.begin(),order.begin()+80);
    double threshold=std::clamp((order[6]+order[73])*.5,99.,109.);
    std::string bits;
    for (double v:samples) bits+=v>threshold?'1':'0';
    if (bits.compare(80,10,"0000000000")) return {};
    auto code = bits.substr(0,8);
    return code=="10100101" || code=="10100110" || code=="10100111" || code=="10101000" ||
           code=="10101010" || code=="10101011" || code=="10101100" || code=="10101101" ? bits : "";
}

void TviD8::feed(const uint8_t* p, int row, int tv, int64_t frame, bool allow1, bool allow2)
{
    Packet a;
    if (!allow2 || !slice(p,a)) {
        if (!allow1) return;
        auto bits = slowBits(p);
        if (bits.empty()) return;
        std::lock_guard<std::mutex> lk(lock_);
        Line& l = lines_[row];
        if (frame != l.slowAt+1 && l.slow < 3) { l.slowPending.clear(); l.slow = 0; }
        l.slowAt = frame; l.tv = tv;
        l.recent.push_back(frame);
        if (l.recent.size() > 25) l.recent.pop_front();
        l.slowPending += fmt("%lld;%d;", (long long)frame, tv) + bits + "\n";
        if (++l.slow >= 3) {
            slowRow(frame,tv,bits.c_str());
            if (l.slow==3) {
                auto begin=l.slowPending.c_str();
                for (int j=2;j>0;--j) {
                    auto e=strchr(begin,'\n');
                    if (!e || e-begin<90) break;
                    slowRow(frame-j,tv,e-90);
                    begin=e+1;
                }
            }
            if (slowLog_.size() < 16*1024*1024) slowLog_ += l.slowPending;
            slowCount_ += l.slow == 3 ? 3 : 1;
            activity_.fetch_add(1, std::memory_order_relaxed);
            l.slowPending.clear();
        }
        return;
    }
    std::lock_guard<std::mutex> lk(lock_);
    Line& l = lines_[row];
    // A displaced scanline can briefly echo an adjacent row. Wait
    // for three packets before allowing a row into the file assembler.
    if (l.hits < 3 && frame-l.at > 3) { l.pending.clear(); l.hits = 0; }
    l.tv = tv; l.at = frame;
    l.recent.push_back(frame);
    if (l.recent.size() > 25) l.recent.pop_front();
    if (++l.hits < 3) { l.pending.emplace_back(frame,a); return; }
    for (auto& pkt : l.pending) accept(pkt.second,tv,pkt.first);
    l.pending.clear();
    accept(a,tv,frame);
}

bool TviD8::loadLog(const std::string& path)
{
    FILE* f = ufopen(path,"rb");
    if (!f) return false;
    std::lock_guard<std::mutex> lk(lock_);
    char line[160];
    bool any = false;
    while (fgets(line,sizeof line,f)) {
        const char* p = line;
        const char* end = line + strcspn(line,"\r\n");
        auto field = [&](auto& value, int base) {
            auto r = std::from_chars(p,end,value,base);
            if (r.ec != std::errc() || r.ptr == end || *r.ptr != ';') return false;
            p = r.ptr + 1;
            return true;
        };
        int64_t frame;
        int tv,id,addr;
        if (!field(frame,10) || !field(tv,10) || frame<0 || tv<1 || tv>625) continue;
        if (end-p==90 && std::all_of(p,end,[](char b){return b=='0'||b=='1';})) {
            auto& l=lines_[tv]; l.tv=tv;++l.slow;
            slowRow(frame,tv,p);++slowCount_;
            if (slowLog_.size()<16*1024*1024) slowLog_+=std::string(line,end-line)+"\n";
            any=true;
            continue;
        }
        if (!field(id,16) || !field(addr,10) || end-p != 44) continue;
        Packet a{};
        for (auto& b : a) {
            auto r = std::from_chars(p,p+2,b,16);
            if (r.ec != std::errc() || r.ptr != p+2) break;
            p += 2;
        }
        if (p != end || a[0]!=0xd8 || id!=(0xd80000 | a[1]<<8 | a[2]) || addr!=(a[3] | a[4]<<8)) continue;
        Line& l = lines_[tv];
        l.tv = tv;
        ++l.hits;
        accept(a,tv,frame);
        any = true;
    }
    bool ok = !ferror(f);
    fclose(f);
    return any && ok;
}

void TviD8::accept(const Packet& a, int tv, int64_t frame)
{
    int id = 0xd80000 | (a[1]<<8) | a[2], addr = a[3] | (a[4]<<8);
    ++count_;
    activity_.fetch_add(1, std::memory_order_relaxed);
    if (log_.size() < 32*1024*1024) {
        log_ += fmt("%lld;%d;%06X;%d;", (long long)frame,tv,id,addr);
        for (auto c : a) { log_ += "0123456789ABCDEF"[c>>4]; log_ += "0123456789ABCDEF"[c&15]; }
        log_ += '\n';
    }
    if (std::all_of(a.begin()+5,a.end(),[](uint8_t c){return c==0;})) return;
    if (!files_.count(id) && files_.size() >= 1024) return;
    File& file = files_[id];
    if (addr == 65535) {
        int size = a[7] | (a[8]<<8) | (a[9]<<16);
        // RTR has at least two versions of bytes 14..17 (46 00 00 2A
        // and all zeroes). Size and block layout are identical in both.
        const bool knownTail = (a[14]==0x46 && a[17]==0x2a) ||
                               (!a[14] && !a[15] && !a[16] && !a[17]);
        if (size && size <= 65535*13 && a[5]==13 && a[6]==4 && knownTail) {
            ++file.sizes[size];
            if (file.saved.size != unsigned(size)) file.dirty = true;
        }
        return;
    }
    if (!file.blocks.count(addr) && blockCount_ >= 1000000) return;
    // Addresses in a run increase with gaps. Discard an isolated
    // jump only if the next packet resumes the previous run. Retain
    // genuine wraps, retransmissions and the original packets in CSV.
    if (file.lastNew && file.beforeLast >= 0 && addr > file.beforeLast && addr-file.beforeLast <= 16 &&
        (file.last > addr+16 || file.last < file.beforeLast-16)) {
        blockCount_ -= file.blocks.erase(file.last);
        file.alternatives.erase(file.last);
        file.last = file.beforeLast;
        file.dirty = true;
    }
    file.beforeLast = file.last;
    file.last = addr;
    file.lastNew = !file.blocks.count(addr);
    Block b;
    std::copy_n(a.begin()+5,13,b.data.begin());
    auto ins = file.blocks.emplace(addr,b);
    if (ins.second) ++blockCount_;
    else {
        Block& prev = ins.first->second;
        if (prev.data == b.data) {
            ++prev.votes;
            if (file.alternatives.count(addr)) file.dirty=true;
            return;
        }
        ++file.conflicts;
        auto& others=file.alternatives[addr];
        auto it=std::find_if(others.begin(),others.end(),[&](const Block& x){return x.data==b.data;});
        if (it!=others.end()) ++it->votes;
        else if (others.size()<8) others.push_back(b);
    }
    file.dirty = true;
}

std::map<int,TviD8::Status> TviD8::labels(int64_t now)
{
    std::lock_guard<std::mutex> lk(lock_);
    std::map<int,Status> names;
    for (auto& kv : lines_) {
        auto& l = kv.second;
        while (!l.recent.empty() && l.recent.front() <= now-25) l.recent.pop_front();
        double rate = l.recent.size()/25.;
        if (l.slow >= 3 && l.slowAt > l.at && l.slowAt > now-25)
            names[kv.first] = {"TV-Inform fT1 (90 bits)",l.slow,rate};
        else if (l.hits >= 3 && l.at > now-25)
            names[kv.first] = {"TV-Inform D8 (RTR)",l.hits,rate};
    }
    return names;
}

// Only the preview is interpolated. Both the original bytes and their
// validity map remain available alongside the two renderings.
static void preview(const std::string& path, const Bytes& data, const Bytes& mask, int w, int h)
{
    static constexpr uint32_t pal[] = {0,0x800000,0x008000,0x808000,0x000080,0x800080,0x008080,0xc0c0c0,
        0x808080,0xff0000,0x00ff00,0xffff00,0x0000ff,0xff00ff,0x00ffff,0xffffff};
    Image raw(w,h,0x232730), est = raw;
    float kernel[9][9];
    for (int dy=-4;dy<=4;++dy) for (int dx=-4;dx<=4;++dx)
        kernel[dy+4][dx+4] = float(std::exp(-.5*(dx*dx/2.56+dy*dy/1.69)));
    for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
        int k = 118+((h-1-y)*w+x)/2;
        if (mask[k]) raw.set(x,y,pal[(x&1) ? data[k]&15 : data[k]>>4]);
    }
    for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
        float r=0,g=0,b=0,n=0;
        for (int j=std::max(0,y-4);j<=std::min(h-1,y+4);++j)
            for (int i=std::max(0,x-4);i<=std::min(w-1,x+4);++i) {
                auto c = raw.get(i,j);
                if (c == 0x232730) continue;
                float t = kernel[j-y+4][i-x+4];
                n+=t; r+=t*(c>>16); g+=t*((c>>8)&255); b+=t*(c&255);
            }
        if (n > 0) est.set(x,y,(int(r/n)<<16)|(int(g/n)<<8)|int(b/n));
    }
    write_file(path+".raw.png",png_encode(raw));
    write_file(path+".png",png_encode(est));
}

TviFile TviD8::save(int id, const File& file, int size)
{
    TviFile f;
    f.id = id; f.size = size; f.blocks = (size+12)/13;
    Bytes data(size,0), mask(size,0);
    for (auto& kv : file.blocks) {
        int pos = kv.first*13;
        if (pos >= size || !kv.second.votes) continue;
        int n = std::min(13,size-pos);
        auto alt=file.alternatives.find(kv.first);
        if (alt==file.alternatives.end()) {
            std::copy_n(kv.second.data.begin(),n,data.begin()+pos);
            std::fill_n(mask.begin()+pos,n,1);
        } else {
            // A damaged copy can disagree on one byte out of thirteen.
            // Keep a strict majority at each position, leaving ties unread.
            for (int j=0;j<n;++j) {
                int votes[256]{};
                int total=kv.second.votes;
                votes[kv.second.data[j]]=total;
                for (const auto& b:alt->second) {votes[b.data[j]]+=b.votes;total+=b.votes;}
                auto best=std::max_element(votes,votes+256);
                if (*best>total/2) {data[pos+j]=uint8_t(best-votes);mask[pos+j]=1;}
            }
        }
        if (std::any_of(mask.begin()+pos,mask.begin()+pos+n,[](uint8_t v){return v!=0;})) ++f.have;
    }
    for (int k=0;k<size;++k) if (!mask[k]) f.unread.push_back(k);
    bool bm = size>=2 && data[0]=='B' && data[1]=='M';
    bool jpg = size>=3 && data[0]==255 && data[1]==216 && data[2]==255;
    bool uc2 = ucCatalog(data,mask,f.text);
    if (!uc2) bulletin(data,mask,f.text);
    int w = 0;
    if (bm || !mask[0]) {
        if (size == 19318 || size == 153718) w=640;
        if (size == 38518) w=320;
    }
    f.name = fmt("%06X_%d.",id,size) + (w || bm ? "bmp" : jpg ? "jpg" : uc2 ? "uc2" : "bin");
    f.path = path_join(path_, f.name + ".part");
    f.note = "RTR D8, 13 bytes/block. CRC unknown. Missing bytes are zero-filled (.mask = 1 for received bytes).";
    if (file.conflicts) f.note += fmt(" %d conflicting copies.", file.conflicts);
    if (w) f.note += fmt(" Estimated %dx%d 4-bit BMP preview, assumed palette.",w,(size-118)*2/w);
    write_file(f.path,data);
    write_file(f.path+".mask",mask);
    if (!f.text.empty()) {
        std::string summary;
        for (auto& line:f.text) summary+=line+"\n";
        write_text(f.path+".txt",summary);
    }
    if (w) preview(f.path,data,mask,w,(size-118)*2/w);
    return f;
}

static void flushLog(const std::string& path, const char* header, std::string& log, size_t& written)
{
    if (log.empty()) return;
    FILE* f = ufopen(path,written ? "ab" : "wb");
    if (!f) throw std::runtime_error("cannot write " + path);
    bool ok = (written || fputs(header,f)>=0) && fwrite(log.data(),1,log.size(),f)==log.size();
    if (fclose(f) || !ok) throw std::runtime_error("cannot finish " + path);
    written += log.size();
    log.clear();
}

TviStream TviD8::snapshot(const std::string& parent)
{
    std::lock_guard<std::mutex> lk(lock_);
    TviStream s;
    for (auto& kv : lines_) {
        auto& l = kv.second;
        if (l.hits >= 3 || l.slow >= 3) s.d8Lines += (s.d8Lines.empty() ? "lines " : ", ") + std::to_string(l.tv);
    }
    if (s.d8Lines.empty()) return s;
    if (!count_) { s.rate=0; s.nbits=90; }
    if (count_) s.report.push_back(fmt("TV-Inform D8 (RTR), %s, %zu packets, 13 bytes/block, CRC unknown",s.d8Lines.c_str(),count_));
    if (slowCount_) s.report.push_back(fmt("fT1: %zu rows (ft1.csv), 29-byte groups",slowCount_));
    try {
        if (path_ != parent) {
            path_ = parent;
            written_ = slowWritten_ = 0;
            slowDone_=0;
            for (auto& kv : files_) kv.second.dirty = true;
        }
        make_dirs(path_);
        flushLog(path_join(path_,"packets.csv"),"frame;tv_line;id;address;hex\n",log_,written_);
        flushLog(path_join(path_,"ft1.csv"),"frame;tv_line;bits\n",slowLog_,slowWritten_);
        slowFiles(s);
        size_t bytes = 0;
        for (auto& kv : files_) {
            File& f = kv.second;
            if (f.sizes.empty()) {
                if (f.blocks.size() >= 5)
                    s.report.push_back(fmt("%06X  %zu blocks, waiting for size header",kv.first,f.blocks.size()));
                continue;
            }
            if (f.blocks.empty()) continue;
            auto best = std::max_element(f.sizes.begin(),f.sizes.end(),[](auto& a,auto& b){return a.second<b.second;});
            if (best->second < 2 && f.blocks.size() < 3) continue;
            bytes += best->first;
            if (bytes > 16*1024*1024) { s.report.push_back("File preview memory limit reached"); break; }
            if (f.dirty) { f.saved = save(kv.first,f,best->first); f.dirty = false; }
            auto& x = f.saved;
            s.report.push_back(fmt("%s  %zu/%u bytes (%.2f%%), %d distinct blocks",x.name.c_str(),x.size-x.unread.size(),x.size,100.*(x.size-x.unread.size())/x.size,x.have));
            for (auto& line:x.text) s.report.push_back("  "+line);
            s.files.push_back(x.path);
            s.fileInfo.push_back(x);
        }
    } catch (const std::exception& e) { s.report.push_back(std::string("Write failed: ")+e.what()); }
    return s;
}
