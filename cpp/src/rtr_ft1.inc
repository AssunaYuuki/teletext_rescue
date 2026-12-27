static uint32_t ft1Crc32(const uint8_t* p, size_t n)
{
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int b = 0; b < 8; ++b)
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return c ^ 0xffffffffu;
}

static std::string ft1Cp866Name(const uint8_t* raw, size_t n)
{
    std::string out;
    for (size_t i = 0; i < n && raw[i]; ++i) {
        uint8_t b = raw[i];
        uint32_t cp = 0;
        if (b >= 0x20 && b < 0x7f) {
            if (b=='/' || b=='\\' || b==':' || b=='*' || b=='?' || b=='"' || b=='<' || b=='>' || b=='|') cp = '_';
            else cp = b;
        } else if (b >= 0x80 && b <= 0xaf) cp = 0x0410u + (b - 0x80u);
        else if (b >= 0xe0 && b <= 0xef) cp = 0x0440u + (b - 0xe0u);
        else if (b == 0xf0) cp = 0x0401u;
        else if (b == 0xf1) cp = 0x0451u;
        else continue;
        if (cp < 0x80) out.push_back(char(cp));
        else {
            out.push_back(char(0xc0 | (cp >> 6)));
            out.push_back(char(0x80 | (cp & 0x3f)));
        }
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    return out;
}

// fT1 is transmitted as 2 or 4 rows per group (A5/A6/A7/A8 header,
// AA/AB/AC/AD 29-byte data block + IEEE CRC-32). Keep rows until snapshot:
// the three-row acquisition gate can deliver them out of frame order.
void TviD8::slowRow(int64_t frame,int tv,const char* bits)
{
    if (slowFrames_.size()>=120000) return;
    Word w{};
    for (int j=0;j<80;++j) w[j/8]=uint8_t(w[j/8]*2+(bits[j]=='1'));
    auto& r=slowFrames_[frame];
    switch (w[0]) {
    case 0xaa:
        if ((w[3]&127) || !(std::popcount(unsigned(w[1]))%2) ||
            !(std::popcount(unsigned(w[2])+256u*w[3])%2)) return;
        r.a=w;r.lineA=tv;
        break;
    case 0xab:r.b=w;r.lineB=tv;break;
    case 0xac:r.c=w;r.lineC=tv;break;
    case 0xad:r.d=w;r.lineD=tv;break;
    case 0xa5:r.h5=w;r.sync=true;break;
    case 0xa6:r.h6=w;break;
    case 0xa7:
        if ((w[1]==32 && w[2]==0 && w[3]==32) || (w[2]==0 && (w[3]==32 || w[3]==0)))
            r.header=w;
        break;
    case 0xa8:r.h8=w;break;
    }
}

void TviD8::slowFiles(TviStream& s)
{
    if (slowFrames_.empty()) return;
    if (slowDone_!=slowCount_) {
        bool hasFull4 = false;
        for (const auto& [time,r] : slowFrames_)
            if (r.b[0] || r.d[0] || r.h6[0] || r.h8[0]) { hasFull4 = true; break; }

        std::vector<TviFile> rebuilt;
        size_t allocated=0;

        if (hasFull4) {
            // Full 4-line fT1 protocol (A5+A6+A7+A8 header with CRC-32, AA+AB+AC+AD 29B blocks with CRC-32).
            struct FullHdr {
                std::string name;
                uint32_t size=0, crc=0;
                uint8_t dosDate[4]={};
                bool operator<(const FullHdr& o) const {
                    if (crc != o.crc) return crc < o.crc;
                    if (size != o.size) return size < o.size;
                    return name < o.name;
                }
            };
            auto checkHdr = [](const Word& w5, const Word& w6, const Word& w7, const Word& w8, FullHdr& out) -> bool {
                if (!w5[0] || !w6[0] || !w7[0] || !w8[0]) return false;
                uint8_t raw[32];
                memcpy(raw, w5.data()+1, 9);
                memcpy(raw+9, w6.data()+1, 9);
                memcpy(raw+18, w7.data()+1, 9);
                memcpy(raw+27, w8.data()+1, 5);
                uint32_t stored = uint32_t(w8[6]) | (uint32_t(w8[7])<<8) | (uint32_t(w8[8])<<16) | (uint32_t(w8[9])<<24);
                if (ft1Crc32(raw, 32) != stored) return false;
                uint8_t nameRaw[13];
                memcpy(nameRaw, w5.data()+8, 2);
                memcpy(nameRaw+2, w6.data()+1, 9);
                memcpy(nameRaw+11, w7.data()+1, 2);
                out.name = ft1Cp866Name(nameRaw, 13);
                if (out.name.empty()) return false;
                out.size = uint32_t(w7[8]) | (uint32_t(w7[9])<<8) | (uint32_t(w8[1])<<16) | (uint32_t(w8[2])<<24);
                out.crc = stored;
                memcpy(out.dosDate, w7.data()+4, 4);
                return out.size > 0 && out.size <= 4000000u;
            };

            struct Entry { int64_t time; const SlowFrame* r; };
            struct Seg { FullHdr hdr; std::vector<Entry> rows; };
            std::map<FullHdr, std::vector<Entry>> byHdr;
            Word last5{}, last6{}, last7{}, last8{};
            bool haveCur = false;
            FullHdr cur{};

            for (const auto& [time, r] : slowFrames_) {
                if (r.h5[0] && r.h6[0]) {
                    last5 = r.h5; last6 = r.h6;
                    FullHdr h;
                    if (checkHdr(last5, last6, last7, last8, h)) { cur = h; haveCur = true; }
                }
                if (r.header[0] && r.h8[0]) {
                    last7 = r.header; last8 = r.h8;
                    FullHdr h;
                    if (checkHdr(last5, last6, last7, last8, h)) { cur = h; haveCur = true; }
                }
                if (haveCur && (r.a[0] || r.c[0]))
                    byHdr[cur].push_back({time, &r});
            }

            for (const auto& [hdr, rows] : byHdr) {
                if (rows.empty()) continue;
                int n = int(hdr.size);
                if ((allocated += size_t(n)) > 8000000) continue;
                Bytes data(n), mask(n), diff(n), verified(n);
                std::map<int, std::map<uint8_t, int>> votes;
                int copies=0, crcOk=0;
                auto putByte = [&](int pos, uint8_t v, bool isCrcOk) {
                    if (pos < 0 || pos >= n) return;
                    if (verified[pos]) {
                        if (data[pos] == v) ++copies;
                        return;
                    }
                    if (isCrcOk) {
                        if (mask[pos] && data[pos] == v) ++copies;
                        data[pos] = v; mask[pos] = 1; diff[pos] = 0; verified[pos] = 1;
                        votes.erase(pos);
                        return;
                    }
                    if (!mask[pos]) {
                        data[pos] = v; mask[pos] = 1;
                        return;
                    }
                    if (data[pos] == v && !diff[pos]) {
                        ++copies;
                        if (votes.count(pos)) ++votes[pos][v];
                        return;
                    }
                    auto& m = votes[pos];
                    if (m.empty()) m[data[pos]] = 1 + (diff[pos] ? 0 : 0);
                    ++m[v];
                    // Majority vote: keep the most frequent value; mark diff only on tie
                    int bestC = 0, secondC = 0;
                    uint8_t bestV = data[pos];
                    for (const auto& [val, cnt] : m) {
                        if (cnt > bestC) { secondC = bestC; bestC = cnt; bestV = val; }
                        else if (cnt > secondC) secondC = cnt;
                    }
                    if (bestC > secondC) { data[pos] = bestV; mask[pos] = 1; diff[pos] = 0; }
                    else { diff[pos] = 1; mask[pos] = 0; data[pos] = 0; }
                };

                struct BlkRef { const Word *a=nullptr,*b=nullptr,*c=nullptr,*d=nullptr; };
                std::map<int, std::vector<BlkRef>> blkObs;
                const int nr = int(rows.size());
                for (int j = 0; j < nr; ++j) {
                    const auto& r = *rows[j].r;
                    int k = r.index();
                    if (k >= 0) {
                        BlkRef ref; ref.a = &r.a;
                        if (r.b[0]) ref.b = &r.b;
                        if (r.c[0] && r.lineC > r.lineA) { ref.c = &r.c; if (r.d[0]) ref.d = &r.d; }
                        blkObs[k].push_back(ref);
                    }
                    if (r.c[0]) {
                        int i = -1;
                        if (k >= 0) i = k - (r.lineC < r.lineA);
                        else if (j > 0 && rows[j-1].r->index() >= 0 && rows[j].time - rows[j-1].time == 1)
                            i = rows[j-1].r->index();
                        else if (j + 1 < nr && rows[j+1].r->index() >= 0 && rows[j+1].time - rows[j].time == 1)
                            i = rows[j+1].r->index() - 1;
                        else if (j > 1 && rows[j-1].r->c[0] && rows[j-2].r->index() >= 0 && rows[j].time - rows[j-2].time == 2)
                            i = rows[j-2].r->index() + 1;
                        if (i >= 0 && !(k >= 0 && i == k && r.lineC > r.lineA)) {
                            BlkRef ref; ref.c = &r.c;
                            if (r.d[0]) ref.d = &r.d;
                            blkObs[i].push_back(ref);
                        }
                    }
                }

                for (const auto& [k, obs] : blkObs) {
                    const Word *bestA=nullptr,*bestB=nullptr,*bestC=nullptr,*bestD=nullptr;
                    bool ok4 = false;
                    // Deduplicate (A,B) and (C,D) pairs so repeated copies do not cause O(N^2) CRC checks
                    std::vector<std::pair<const Word*, const Word*>> abPairs, cdPairs;
                    for (const auto& o : obs) {
                        if (o.a && o.b) {
                            bool dup = false;
                            for (const auto& p : abPairs) if (*p.first == *o.a && *p.second == *o.b) { dup = true; break; }
                            if (!dup && abPairs.size() < 16) abPairs.push_back({o.a, o.b});
                        }
                        if (o.c && o.d) {
                            bool dup = false;
                            for (const auto& p : cdPairs) if (*p.first == *o.c && *p.second == *o.d) { dup = true; break; }
                            if (!dup && cdPairs.size() < 16) cdPairs.push_back({o.c, o.d});
                        }
                    }
                    // Check if any (A,B,C,D) combination for block k passes IEEE CRC-32
                    for (const auto& p1 : abPairs) {
                        for (const auto& p2 : cdPairs) {
                            uint8_t raw[32];
                            memcpy(raw, p1.first->data()+1, 9);
                            memcpy(raw+9, p1.second->data()+1, 9);
                            memcpy(raw+18, p2.first->data()+1, 9);
                            memcpy(raw+27, p2.second->data()+1, 5);
                            uint32_t stored = uint32_t((*p2.second)[6]) | (uint32_t((*p2.second)[7])<<8) |
                                              (uint32_t((*p2.second)[8])<<16) | (uint32_t((*p2.second)[9])<<24);
                            if (ft1Crc32(raw, 32) == stored) {
                                bestA=p1.first; bestB=p1.second; bestC=p2.first; bestD=p2.second; ok4=true; break;
                            }
                        }
                        if (ok4) break;
                    }
                    if (ok4) {
                        ++crcOk;
                        for (int t=0;t<6;++t) putByte(29*k+t, (*bestA)[4+t], true);
                        for (int t=0;t<9;++t) putByte(29*k+6+t, (*bestB)[1+t], true);
                        for (int t=0;t<9;++t) putByte(29*k+15+t, (*bestC)[1+t], true);
                        for (int t=0;t<5;++t) putByte(29*k+24+t, (*bestD)[1+t], true);
                    } else {
                        for (const auto& o : obs) {
                            if (o.a) for (int t=0;t<6;++t) putByte(29*k+t, (*o.a)[4+t], false);
                            if (o.b) for (int t=0;t<9;++t) putByte(29*k+6+t, (*o.b)[1+t], false);
                            if (o.c) for (int t=0;t<9;++t) putByte(29*k+15+t, (*o.c)[1+t], false);
                            if (o.d) for (int t=0;t<5;++t) putByte(29*k+24+t, (*o.d)[1+t], false);
                        }
                    }
                }

                TviFile f;
                f.name = hdr.name;
                f.size = n; f.blocks = (n + 28) / 29; f.id = hdr.crc;
                for (int k = 0; k < n; ++k) if (!mask[k]) f.unread.push_back(k);
                for (int k = 0; k < n; k += 29) if (mask[k] || (k+15<n && mask[k+15])) ++f.have;
                bool complete = f.unread.empty();
                f.path = path_join(path_, complete ? f.name : (f.name + ".part"));
                f.note = fmt("fT1 file, %d/%d blocks (%d CRC-32 OK), %d repeated bytes.", f.have, f.blocks, crcOk, copies);
                if (!complete) f.note += " Gaps are zeroed. See .mask and .diff.";
                write_file(f.path, data);
                if (!complete) { write_file(f.path+".mask", mask); write_file(f.path+".diff", diff); }
                if ((!memcmp(data.data(),"GIF87a",6) || !memcmp(data.data(),"GIF89a",6)) && !complete) {
                    auto* layout = profile(data, mask);
                    if (layout && gifPreview(f.path, data, mask, *layout))
                        f.note += " Estimated interlaced LZW preview (.part.png).";
                }
                rebuilt.push_back(std::move(f));
            }
        } else {
            // Legacy 2-line fT1 path (only A5/A7/AA/AC present, e.g. partial captures).
            struct Run {
                std::map<Word,int> votes;
                std::vector<const SlowFrame*> frames;
                int last=-1;
            };
            std::vector<Run> runs;
            std::map<Word,int> allHeaders;
            int64_t prior=-1;
            bool lastHeader=false;
            for (auto& [time,r]:slowFrames_) {
                int k=r.index();
                if (runs.empty() || time-prior>50 ||
                    (((k==0 && r.gif()) || (lastHeader && r.header[0])) && runs.back().last>4))
                    runs.emplace_back();
                lastHeader=r.header[0]!=0;
                auto& run=runs.back();
                if (r.header[0]) {++run.votes[r.header];++allHeaders[r.header];}
                run.frames.push_back(&r);
                if (k>=0) run.last=k;
                prior=time;
            }
            struct Piece {int offset,n;const uint8_t* data;};
            std::map<Word,std::vector<Piece>> files;
            for (auto& run:runs) {
                Word key{};int best=0;
                for (auto& [h,v]:run.votes) if (v>best && allHeaders[h]>=2) {key=h;best=v;}
                if (!best || run.frames.size()<8) continue;
                auto& pieces=files[key];
                int prev=-1;
                auto& rows=run.frames;
                for (int j=0;j<int(rows.size());++j) {
                    auto& r=*rows[j];int k=r.index();
                    if (k<0) {
                        if (r.sync && prev>=0 && (prev&127)==127 && r.c[0] && r.lineC<=312)
                            pieces.push_back({29*prev+15,9,r.c.data()+1});
                        prev=-1;
                        continue;
                    }
                    bool near=false;
                    for (int t=std::max(0,j-3);t<=std::min(j+3,int(rows.size())-1);++t) {
                        int z=rows[t]->index();
                        if (z>=0 && (t-j)*(z-k)>0 && std::abs(z-k)<=14) near=true;
                    }
                    if (!near) continue;
                    pieces.push_back({29*k,6,r.a.data()+4});
                    if (r.c[0]) {
                        int i=k-(r.lineC<r.lineA);
                        if (i>=0) pieces.push_back({29*i+15,9,r.c.data()+1});
                    }
                    prev=k;
                }
            }
            for (auto& [key,parts]:files) {
                if (parts.size()<16) continue;
                int hi=0;
                for (auto& p:parts) hi=std::max(hi,p.offset);
                int n=key[8]+256*key[9];
                while (n<=hi) n+=65536;
                if (n<794 || n>1000000 || (allocated+=n)>4000000) continue;
                Bytes data(n),mask(n),diff(n);
                int copies=0;
                for (auto& p:parts) for (int j=0;j<p.n && j+p.offset<n;++j) {
                    int k=p.offset+j;
                    if (diff[k]) continue;
                    if (mask[k]) {
                        ++copies;
                        if (data[k]!=p.data[j]) {diff[k]=1;mask[k]=0;data[k]=0;}
                    } else {data[k]=p.data[j];mask[k]=1;}
                }
                if (memcmp(data.data(),"GIF87a",6) && memcmp(data.data(),"GIF89a",6)) continue;
                auto* layout=profile(data,mask);
                if (layout && layout->size>n) {
                    n=layout->size;data.resize(n);mask.resize(n);diff.resize(n);
                }
                TviFile f;
                f.name=fmt("FT1_%02X%02X%02X%02X_%02X%02X.gif",key[7],key[6],key[5],key[4],key[9],key[8]);
                f.path=path_join(path_,f.name+".part");
                f.size=n;f.blocks=(n+28)/29;f.id=(unsigned(key[5])<<16)|(key[9]<<8)|key[8];
                for (int k=0;k<n;++k) if (!mask[k]) f.unread.push_back(k);
                for (int k=0;k<n;k+=29) if (mask[k] || (k+15<n && mask[k+15])) ++f.have;
                f.note=fmt("fT1 GIF, %d groups seen, %d repeated bytes, estimated size. Gaps are zeroed. See .mask and .diff.",f.have,copies);
                write_file(f.path,data);write_file(f.path+".mask",mask);write_file(f.path+".diff",diff);
                if (layout && hi>n-512 && gifPreview(f.path,data,mask,*layout))
                    f.note+=" Estimated interlaced LZW preview (.part.png). Colors, positions and gaps are approximate.";
                rebuilt.push_back(std::move(f));
            }
        }
        slowSaved_=std::move(rebuilt);slowDone_=slowCount_;
    }
    for (const auto& f:slowSaved_) {
        s.files.push_back(f.path);s.fileInfo.push_back(f);
        s.report.push_back(fmt("%s  %zu/%u bytes (%.2f%%)  %s",f.name.c_str(),f.size-f.unread.size(),f.size,
            100.*(f.size-f.unread.size())/f.size,f.note.c_str()));
    }
}
