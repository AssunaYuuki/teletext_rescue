#include "pagebuild.h"
#include "../../wst_row_order.h"
#include <deque>
#include <functional>
#include <numeric>
#include <unordered_map>

// ---------------------------------------------------------------- счётчик с порядком вставки (как Counter)
template <class K>
struct Counter {
    std::vector<std::pair<K, long>> v;
    std::map<K, size_t> idx;
    void add(const K &k, long n = 1) {
        auto it = idx.find(k);
        if (it == idx.end()) { idx[k] = v.size(); v.push_back({k, n}); }
        else v[it->second].second += n;
    }
    long get(const K &k) const { auto it = idx.find(k); return it == idx.end() ? 0 : v[it->second].second; }
    bool empty() const { return v.empty(); }
    size_t size() const { return v.size(); }
    std::vector<std::pair<K, long>> most_common() const {
        auto r = v;
        std::stable_sort(r.begin(), r.end(), [](auto &a, auto &b) { return a.second > b.second; });
        return r;
    }
    std::pair<K, long> top() const { auto r = most_common(); return r.empty() ? std::pair<K, long>{} : r[0]; }
    long total() const { long s = 0; for (auto &p : v) s += p.second; return s; }
};

// ---------------------------------------------------------------- файлы потоков
std::vector<Packet42> read_t42(const std::string &path) {
    Bytes b = read_file(path);
    std::vector<Packet42> out(b.size() / 42);
    for (size_t i = 0; i < out.size(); i++) memcpy(out[i].data(), &b[i * 42], 42);
    return out;
}
void write_t42(const std::string &path, const std::vector<Packet42> &pk) {
    Bytes b(pk.size() * 42);
    for (size_t i = 0; i < pk.size(); i++) memcpy(&b[i * 42], pk[i].data(), 42);
    write_file(path, b);
}

void save_npy_i32(const std::string &path, const LineMap &m) {
    std::string hdr = fmt("{'descr': '<i4', 'fortran_order': False, 'shape': (%d, %d), }", m.frames, m.lpf);
    while ((10 + hdr.size() + 1) % 64) hdr += ' ';
    hdr += '\n';
    Bytes b = {0x93, 'N', 'U', 'M', 'P', 'Y', 1, 0, (u8)(hdr.size() & 0xFF), (u8)(hdr.size() >> 8)};
    b.insert(b.end(), hdr.begin(), hdr.end());
    size_t o = b.size(); b.resize(o + m.v.size() * 4);
    memcpy(&b[o], m.v.data(), m.v.size() * 4);
    write_file(path, b);
}
LineMap load_npy_i32(const std::string &path) {
    LineMap m;
    Bytes b = read_file(path);
    if (b.size() < 10 || b[0] != 0x93) throw std::runtime_error("not a .npy file: " + path);
    size_t hl, off;
    if (b[6] == 1) { hl = b[8] | (b[9] << 8); off = 10; } else { hl = b[8] | (b[9] << 8) | (b[10] << 16) | (b[11] << 24); off = 12; }
    std::string hdr(b.begin() + off, b.begin() + off + hl);
    size_t p = hdr.find("shape");
    p = hdr.find('(', p);
    sscanf(hdr.c_str() + p, "(%d, %d)", &m.frames, &m.lpf);
    m.v.resize((size_t)m.frames * m.lpf);
    memcpy(m.v.data(), &b[off + hl], m.v.size() * 4);
    return m;
}

static inline int H(u8 x) { return ham::dec[x]; }

// ---------------------------------------------------------------- .t34 -> .t42
// A page of which nearly every transmission has another text, all under one subcode (the AP news of Electra's page 499:
// 150 bulletins, each sent one to four times in 40 minutes). The page builder needs three copies of a subpage and
// votes among them, which mixes the bulletins; here the transmissions are grouped by their text and every group gets
// a subcode of its own, 0001 up in the order of appearance (0079 is followed by 0100). A group of one or two is
// voted here and sent three times
struct Sent34 { size_t at, n; int key; };   // the packets of one transmission in the stream, the header first
static std::vector<std::string> number_rotation(std::vector<Packet42> &out, std::vector<int> &outKey, const std::vector<Sent34> &sent) {
    std::vector<std::string> notes;
    auto row_of = [](const Packet42 &q) { int a = H(q[0]), b = H(q[1]); return a < 0 || b < 0 ? -1 : (a >> 3) | (b << 1); };
    struct Copy { const Sent34 *s; std::map<int, const Packet42 *> rows; int text = 0, group = -1; };
    auto bad_of = [](const Packet42 &q) { int n = 0; for (int k = 2; k < 42; k++) n += !odd_parity(q[k]); return n; };
    auto text_of = [](const Packet42 &q) { int n = 0; for (int k = 2; k < 42; k++) n += odd_parity(q[k]) && (q[k] & 0x7F) > 0x20; return n; };
    std::map<int, std::vector<Copy>> pages;
    for (auto &s : sent) {
        Copy c; c.s = &s;
        int prev = 0;
        for (size_t i = s.at + 1; i < s.at + s.n; i++) {
            int r = row_of(out[i]);
            if (r <= prev) break;                      // another page, its header lost
            prev = r;
            if (outKey[i] >= 0) continue;
            c.rows[r] = &out[i];
            c.text += r > 3 && bad_of(out[i]) <= 2 && text_of(out[i]) >= 4;   // rows 1-3 are the title of the service
        }
        pages[s.key].push_back(c);
    }
    auto same = [&](const Copy &a, const Copy &b) {
        int eq = 0, diff = 0;
        for (auto &x : a.rows) {
            auto y = b.rows.find(x.first);
            if (x.first <= 3 || y == b.rows.end() || bad_of(*x.second) > 2 || bad_of(*y->second) > 2) continue;
            if (text_of(*x.second) < 4 && text_of(*y->second) < 4) continue;
            int d = 0;
            for (int k = 2; k < 42; k++) {
                u8 p = (*x.second)[k], q = (*y->second)[k];
                d += odd_parity(p) && odd_parity(q) && p != q;
            }
            if (d >= 3) diff++; else eq++;
        }
        return eq >= 1 && (diff == 0 || (diff == 1 && eq >= 3));   // one row may be spoilt with its parity right
    };
    std::map<const Sent34 *, std::vector<Packet42>> put;       // what goes out in place of a transmission
    for (auto &kv : pages) {
        auto &T = kv.second;
        std::vector<std::vector<Copy *>> groups;
        size_t whole = 0, biggest = 0;
        for (auto &c : T) {
            if (!c.text) continue;
            whole++;
            for (size_t g = 0; g < groups.size() && c.group < 0; g++) if (same(*groups[g][0], c)) c.group = (int)g;
            if (c.group < 0) { c.group = (int)groups.size(); groups.emplace_back(); }
            groups[c.group].push_back(&c);
            biggest = std::max(biggest, groups[c.group].size());
        }
        if (groups.size() < 4 || groups.size() > 799 || biggest * 2 > whole) continue;
        for (auto &c : T) {
            auto &p = put[c.s];                        // a header alone, or a page with nothing readable: nothing
            if (c.group < 0) continue;
            auto &G = groups[c.group];
            Packet42 h = out[c.s->at];
            const int no = c.group + 1, s2 = H(h[5]), s4 = H(h[7]);
            h[4] = ham::enc[no % 10];
            h[5] = ham::enc[(no / 10 % 8) | (s2 > 0 ? s2 & 8 : 0)];
            h[6] = ham::enc[no / 80];
            h[7] = ham::enc[s4 > 0 ? s4 & 12 : 0];
            if (G.size() >= 3) {
                p.push_back(h);
                for (auto &r : c.rows) p.push_back(*r.second);
                continue;
            }
            if (&c != G[0]) continue;
            std::map<int, Packet42> page;
            for (auto *g : G)
                for (auto &r : g->rows) {
                    auto at = page.find(r.first);
                    if (at == page.end()) { page[r.first] = *r.second; continue; }
                    // of two copies: the one with the fewer errors, its wrong characters from the other
                    Packet42 a = at->second, b = *r.second;
                    if (bad_of(b) < bad_of(a)) std::swap(a, b);
                    for (int k = 2; k < 42; k++) if (!odd_parity(a[k])) a[k] = b[k];
                    at->second = a;
                }
            for (int n = 0; n < 3; n++) { p.push_back(h); for (auto &r : page) p.push_back(r.second); }
        }
        notes.push_back(fmt("page %d%02X: another text in nearly every transmission: %zu texts in %zu transmissions, numbered as subpages",
                            kv.first >> 8 ? kv.first >> 8 : 8, kv.first & 0xFF, groups.size(), whole));
    }
    if (put.empty()) return notes;
    std::vector<Packet42> o2; std::vector<int> k2;
    size_t i = 0;
    for (auto &s : sent) {
        auto it = put.find(&s);
        if (it == put.end()) continue;
        for (; i < s.at; i++) { o2.push_back(out[i]); k2.push_back(outKey[i]); }
        for (auto &q : it->second) { o2.push_back(q); k2.push_back(-1); }
        i = s.at + s.n;
    }
    for (; i < out.size(); i++) { o2.push_back(out[i]); k2.push_back(outKey[i]); }
    out.swap(o2); outKey.swap(k2);
    return notes;
}

int t34_to_t42(const std::string &src, const std::string &dst, Progress &pr) {
    Bytes d = read_file(src);
    size_t n = d.size() / 34;
    auto addr = [&](const u8 *p, int &m, int &r) {
        int a = H(p[0]), b = H(p[1]);
        if (a < 0 || b < 0) return false;
        m = a & 7; r = (a >> 3) | (b << 1); return true;
    };
    int hdr[8] = {0}, blk[8] = {0};
    for (size_t i = 0; i < n; i++) {
        const u8 *p = &d[i * 34]; int m, r;
        if (!addr(p, m, r)) continue;
        if (r == 0 && H(p[2]) >= 0 && H(p[3]) >= 0 && ((H(p[3]) << 4) | H(p[2])) != 0xFF) hdr[m]++;
        else if (r == 1 || r == 4 || r == 8 || r == 12 || r == 16 || r == 20) blk[m]++;
    }
    std::set<int> carrier;
    for (int m = 4; m < 8; m++) if (hdr[m] == 0 && blk[m] >= 6) carrier.insert(m);
    // A magazine of data pages (wstdata.h) is not for a screen: the 16 bytes after the
    // page header are a 4 x 4 grid whose rows and columns XOR to 7F
    std::set<int> data;
    {
        int heads[8] = {0}, grids[8] = {0};
        for (size_t i = 0; i < n; i++) {
            const u8 *p = &d[i * 34]; int m, r;
            if (!addr(p, m, r) || r) continue;
            int bad = 0;
            for (int k = 0; k < 4; k++) {
                u8 x = 0x7F, y = 0x7F;
                for (int j = 0; j < 4; j++) { x ^= p[10 + k * 4 + j] & 0x7F; y ^= p[10 + j * 4 + k] & 0x7F; }
                bad += (x != 0) + (y != 0);
            }
            heads[m]++; grids[m] += bad <= 2;
        }
        for (int m = 0; m < 8; m++) if (grids[m] >= 4 && grids[m] * 4 >= heads[m] * 3) data.insert(m);
    }
    // Magazine 8 carries data in headers that no rows follow: their first character is a Hamming 8/4 type of packet
    // (0, 1, F). Pages for the screen may be in the same magazine
    std::vector<char> dataHead(n, 0);
    int dataHeads = 0;
    {
        std::vector<size_t> alone;
        std::map<int, int> typed;           // by page
        int sure = 0;
        long last = -1;
        auto of_type = [&](size_t i) { int t = d[i * 34 + 10] & 0x7F; return t == 0x15 || t == 0x02 || t == 0x6A; };
        auto page_of = [&](size_t i) { int u = H(d[i * 34 + 2]), t = H(d[i * 34 + 3]); return u < 0 || t < 0 ? -1 : t << 4 | u; };
        auto keep = [&] {
            if (last < 0) return;
            alone.push_back((size_t)last);
            if (of_type((size_t)last)) {
                typed[page_of((size_t)last)]++;
                sure += (d[last * 34 + 10] & 0x7F) != 0x02;   // 02 alone may be the colour of an ordinary header
            }
            last = -1;
        };
        for (size_t i = 0; i < n; i++) {
            const u8 *p = &d[i * 34];
            int a = ham::fix[p[0]], b = ham::fix[p[1]];
            if (a < 0 || b < 0 || (a & 7)) continue;
            if ((a >> 3) | (b << 1)) { last = -1; continue; }
            keep();
            last = (long)i;
        }
        keep();
        if (sure >= 40 && !data.count(0)) {
            for (size_t i : alone) {
                auto t = typed.find(page_of(i));
                if (of_type(i) || (t != typed.end() && (t->first < 0 || t->second >= 10))) dataHead[i] = 1;
            }
            // on a page of data a row after a header is noise: it goes with the header
            bool drop = false;
            for (size_t i = 0; i < n; i++) {
                const u8 *p = &d[i * 34];
                int a = ham::fix[p[0]], b = ham::fix[p[1]];
                if (a < 0 || b < 0 || (a & 7)) continue;
                if (!((a >> 3) | (b << 1))) {
                    auto t = typed.find(page_of(i));
                    drop = dataHead[i] || (of_type(i) && t != typed.end() && t->second >= 10);
                    dataHeads += drop;
                }
                if (drop) dataHead[i] = 1;
            }
        }
    }
    // Magazine 4 on the tapes of WTBS (test pages, the AP news of page 499 of Electra) divides its pages 30 + 10, not 32 + 8, and
    // keeps the gearing packets in its own magazine. A row 1-19 is a check byte, 30 characters and a check byte; a
    // header has 22 characters so. Row 20 comes six times a page: Hamming 8/4 number of its first row (0, 3 .. 15),
    // then the last 10 characters of three rows. Row 21 does the same for rows 18 and 19, its number is 2.
    // The 30 + 10 division of rows follows the example in "Possible application to 525/60 Systems", an appendix to the
    // UK Broadcast Teletext Specification (September 1976, published jointly by the BBC, the IBA and BREMA). The recordings
    // use the same idea, but the packets are addressed differently in practice.
    bool split[8] = {false}, blended[8] = {false};
    {
        int r20[8] = {0}, r20num[8] = {0}, r21[8] = {0}, r21num[8] = {0}, placed[8] = {0}, agree[8] = {0}, last[8];
        std::fill(last, last + 8, -1);
        for (size_t i = 0; i < n; i++) {
            const u8 *p = &d[i * 34]; int m, r;
            if (!addr(p, m, r) || carrier.count(m)) continue;
            int num = H(p[2]);
            if (r == 20) {
                r20[m]++; r20num[m] += num >= 0 && num % 3 == 0;
                if (num >= 0 && last[m] >= 0 && last[m] < 18) { placed[m]++; agree[m] += num == last[m] / 3 * 3; }
            }
            else if (r == 21) { r21[m]++; r21num[m] += popcount8(p[2] ^ 0x49) <= 2; }
            else if (r < 20) last[m] = r;
        }
        for (int m = 4; m < 8; m++) {
            split[m] = r20[m] >= 2 && r21[m] >= 2 && r20num[m] * 10 >= r20[m] * 6 && r21num[m] * 2 >= r21[m];
            // a stream averaged (squashed) before by a program that took the six packets for copies of one row:
            // their numbers do not fit their places, and the text of different rows is mixed in them
            blended[m] = split[m] && agree[m] * 2 < placed[m];
            if (split[m] && !placed[m]) blended[m] = true;
        }
    }
    // the last characters (8, or 10 of a split magazine) of a row that has not come
    struct Frag { int row, n; u8 text[10]; };
    struct OpenPage {
        std::vector<Packet42> rows;     // the header first
        std::vector<Frag> frags;
        int key = -1;                   // magazine and page number; -1: not read
        int last = 0;                   // the last row received
        bool restarted = false;         // rows began again without a header: another page, its header lost
    };
    std::vector<Packet42> out;
    std::vector<int> outKey;            // >= 0: a row made of a Frag only, its page and row
    std::vector<Sent34> sent;           // transmissions of the split magazines
    std::set<int> received;             // page and row of every row received whole
    std::map<int, OpenPage> page;
    auto emit = [&](const Packet42 &q, int key) { out.push_back(q); outKey.push_back(key); };
    auto row_of = [&](const Packet42 &q) { int m, r; return addr(q.data(), m, r) ? r : -1; };
    auto close = [&](int m) {
        auto it = page.find(m);
        if (it == page.end()) return;
        auto &rows = it->second.rows;
        auto &fr = it->second.frags;
        std::stable_sort(fr.begin(), fr.end(), [](const Frag &a, const Frag &b) { return a.row < b.row; });
        size_t f = 0, at = out.size();
        auto emit_frags = [&](int before) {   // in the order of rows, the first reading of each
            for (; f < fr.size() && fr[f].row < before; f++) {
                if (f && fr[f].row == fr[f - 1].row) continue;
                Packet42 q; q.fill(0xA0);     // a space with wrong parity: not received
                q[0] = ham::enc[m | ((fr[f].row & 1) << 3)]; q[1] = ham::enc[fr[f].row >> 1];
                memcpy(&q[42 - fr[f].n], fr[f].text, fr[f].n);
                emit(q, it->second.key << 5 | fr[f].row);
            }
        };
        int prev = 0;
        for (size_t i = 0; i < rows.size(); i++) {
            int r = row_of(rows[i]);
            if (i && r <= prev) emit_frags(99);   // another page goes on from here
            emit_frags(r);
            emit(rows[i], -1);
            prev = r;
        }
        emit_frags(99);
        if (split[m] && it->second.key >= 0) sent.push_back({at, out.size() - at, it->second.key});
        page.erase(it);
    };
    auto put_end = [&](OpenPage &pg, int row, const u8 *t, int len) {
        bool found = false;
        for (auto &pk : pg.rows) {
            if (row_of(pk) != row) continue;
            found = true;
            for (int k = 0; k < len; k++) {
                u8 c = t[k], &cur = pk[42 - len + k];
                if (odd_parity(c) && (cur == 0x20 || !odd_parity(cur))) cur = c;
            }
        }
        // a receiver writes these characters to its memory whether the row itself came or not (AN153)
        if (found || pg.restarted || pg.key < 0 || row < 1 || row > 23) return;
        Frag fr; fr.row = row; fr.n = len;
        int bad = 0, text = 0;
        for (int k = 0; k < len; k++) {
            bool ok = odd_parity(t[k]);
            bad += !ok; text += ok && (t[k] & 0x7F) > 0x20;
            fr.text[k] = ok ? t[k] : 0xA0;
        }
        if (bad <= 1 && text) pg.frags.push_back(fr);
    };
    int ext = 0;
    for (size_t i = 0; i < n; i++) {
        const u8 *p = &d[i * 34]; int m, r;
        if (dataHead[i]) continue;
        Packet42 q; q.fill(0x20); memcpy(q.data(), p, 34);
        if (!addr(p, m, r)) {
            int a = ham::fix[p[0]], b = ham::fix[p[1]];   // the builder corrects one bit of the address
            if (a < 0 || b < 0 || !data.count(a & 7)) emit(q, -1);
            continue;
        }
        if (data.count(m)) continue;
        if (carrier.count(m)) {
            auto it = page.find(m & 3);
            if (it == page.end()) continue;
            for (int g = 0; g < 4; g++) put_end(it->second, r / 4 * 4 + g, p + 2 + 8 * g, 8);
            ext++; continue;
        }
        if (split[m]) {
            if (r == 20 || r == 21) {
                auto it = page.find(m);
                if (it == page.end() || (r == 20 && blended[m])) continue;
                int first = r == 21 ? 18 : H(p[2]);
                if (first < 0 || first % 3) first = it->second.last / 3 * 3;   // the number is damaged: by its place
                if (first > 18 || (r == 20 && first == 18)) continue;
                for (int g = 0; g < (r == 21 ? 2 : 3); g++) put_end(it->second, first + g, p + 3 + 10 * g, 10);
                continue;
            }
            q.fill(0x20); q[0] = p[0]; q[1] = p[1];
            if (r == 0) { memcpy(&q[2], p + 2, 8); memcpy(&q[10], p + 11, 22); }
            else memcpy(&q[2], p + 3, 30);
        }
        if (r == 0) {
            close(m);
            OpenPage pg; pg.rows = {q};
            // not by the subcode: one broken on tape would pass for a subpage that never got its rows
            if (H(p[2]) >= 0 && H(p[3]) >= 0) pg.key = m << 8 | H(p[3]) << 4 | H(p[2]);
            page[m] = pg;
        }
        else if (page.count(m) && r >= 1 && r <= 23) {
            OpenPage &pg = page[m];
            if (r <= pg.last) pg.restarted = true;
            pg.last = r;
            if (!pg.restarted) {
                // the end of a row comes after the row: one that came before it is most likely of another page,
                // whose header was lost, and is not joined to this row
                pg.frags.erase(std::remove_if(pg.frags.begin(), pg.frags.end(), [&](const Frag &f) { return f.row == r; }), pg.frags.end());
                if (pg.key >= 0) received.insert(pg.key << 5 | r);
            }
            pg.rows.push_back(q);
        }
        else emit(q, -1);
    }
    std::vector<int> ms; for (auto &kv : page) ms.push_back(kv.first);
    for (int m : ms) close(m);
    for (auto &note : number_rotation(out, outKey, sent)) pr.log(note);
    // a row of which only the end came is of use where the page never got the row: next to whole copies
    // it would look like another text of the row, and the page would get a version more
    int ends = 0; size_t w = 0;
    for (size_t i = 0; i < out.size(); i++) {
        if (outKey[i] >= 0) { if (received.count(outKey[i])) continue; ends++; }
        out[w++] = out[i];
    }
    out.resize(w);
    write_t42(dst, out);
    std::string cs;
    for (int m : carrier) cs += (cs.empty() ? "" : ", ") + std::to_string(m);
    pr.log(fmt("row-continuation carriers: magazines %s; continuations %d", carrier.empty() ? "none" : ("[" + cs + "]").c_str(), ext));
    for (int m : data) pr.log(fmt("magazine %d: data pages, not meant for display; what they carry is among the found files and texts", m ? m : 8));
    if (dataHeads) pr.log(fmt("magazine 8: %d headers are packets of data channels, not meant for display; what they carry is among the found files and texts", dataHeads));
    if (ends) pr.log(fmt("rows of which only the last characters came: %d", ends));
    for (int m = 4; m < 8; m++) {
        if (split[m]) pr.log(fmt("magazine %d: rows divided 30 + 10, the last 10 characters in its rows 20 and 21", m));
        if (blended[m]) pr.log(fmt("magazine %d: this stream was averaged before and the row 20 packets of different rows are mixed: "
                                   "the last 10 characters of rows 0-17 are lost; take the stream as received", m));
    }
    return (int)out.size();
}

// ---------------------------------------------------------------- служебные данные (extract_extras)
static std::string pid_of(int mag, int t, int u) { return fmt("%d%d%d", mag, t, u); }
static std::string sub_code(const int sc[4]) { return fmt("%X%X%X%X", sc[3] & 3, sc[2], sc[1] & 7, sc[0]); }

Json extract_extras(const std::vector<Packet42> &st, Progress &pr) {
    std::map<std::string, std::map<int, Counter<std::string>>> flof;
    std::map<std::string, std::map<std::string, Counter<std::string>>> x26;
    std::map<std::string, std::map<std::string, std::map<std::string, Counter<std::string>>>> x26s;
    std::map<int, std::string> cursub, cur;
    std::map<std::string, Counter<int>> nat;
    Counter<std::string> g0, tx, c6;
    std::map<std::string, Counter<std::string>> subs;
    std::vector<std::pair<long, int>> clock;
    std::vector<std::string> order;                   // порядок появления страниц
    auto seen = [&](const std::string &p) { if (std::find(order.begin(), order.end(), p) == order.end()) order.push_back(p); };
    for (size_t k = 0; k < st.size(); k++) {
        const u8 *p = st[k].data();
        int a = H(p[0]), b = H(p[1]);
        if (a < 0 || b < 0) continue;
        int mag = (a & 7) ? (a & 7) : 8, row = (a >> 3) | (b << 1);
        if (row == 0) {
            int u = H(p[2]), t = H(p[3]);
            std::string pid = (u >= 0 && t >= 0 && t <= 9 && u <= 9) ? pid_of(mag, t, u) : "";
            cur[mag] = pid;
            int sc[4]; bool ok = true;
            for (int i = 0; i < 4; i++) { sc[i] = H(p[4 + i]); if (sc[i] < 0) ok = false; }
            cursub[mag] = ok ? sub_code(sc) : "";
            int d[6]; bool dok = true;
            for (int i = 0; i < 6; i++) { d[i] = H(p[4 + i]); if (d[i] < 0) dok = false; }
            if (!pid.empty() && dok) {
                seen(pid);
                tx.add(pid); c6.add(pid, (d[3] >> 3) & 1); nat[pid].add(national_of(d[5]));
                subs[pid].add(fmt("%d,%d,%d,%d", d[3] & 3, d[2], d[1] & 7, d[0]));
            }
            char txt[9];
            for (int i = 0; i < 8; i++) txt[i] = (char)(p[34 + i] & 0x7F);
            txt[8] = 0;
            auto dig = [&](int i) { return txt[i] >= '0' && txt[i] <= '9'; };
            if (txt[2] == ':' && txt[5] == ':' && dig(0) && dig(1) && dig(3) && dig(4) && dig(6) && dig(7)) {
                int hh = (txt[0] - '0') * 10 + txt[1] - '0', mm = (txt[3] - '0') * 10 + txt[4] - '0', ss = (txt[6] - '0') * 10 + txt[7] - '0';
                if (hh < 24 && mm < 60 && ss < 60) clock.push_back({(long)k, hh * 3600 + mm * 60 + ss});
            }
            continue;
        }
        if ((row == 28 || row == 29) && (H(p[2]) == 0 || H(p[2]) == 4)) {
            int tr[13]; bool ok = true;
            for (int i = 0; i < 13; i++) { tr[i] = ham::h2418(p[3 + 3 * i], p[4 + 3 * i], p[5 + 3 * i]); if (tr[i] < 0) ok = false; }
            if (ok && (row == 29 || (tr[0] & 0xF) == 0)) {
                int val = (tr[0] >> 7) & 0x7F;
                std::string cs = "latin";
                if (((val >> 3) & 0xF) == 4) { int nb = val & 7; cs = nb == 0 ? "cyr1" : nb == 4 ? "cyr2" : nb == 5 ? "cyr3" : "latin"; }
                g0.add(cs);
            }
        }
        auto it = cur.find(mag);
        if (it == cur.end() || it->second.empty()) continue;
        const std::string &pid = it->second;
        if (row == 27 && H(p[2]) == 0) {
            for (int i = 0; i < 6; i++) {
                int d[6]; bool ok = true;
                for (int q = 0; q < 6; q++) { d[q] = H(p[3 + 6 * i + q]); if (d[q] < 0) ok = false; }
                if (!ok) continue;
                int pu = d[0], pt = d[1];
                if (pu > 9 || pt > 9) continue;
                int m = mag ^ (((d[3] >> 3) & 1) | (((d[5] >> 2) & 1) << 1) | (((d[5] >> 3) & 1) << 2));
                seen(pid);
                flof[pid][i].add(fmt("%d%d%d", m ? m : 8, pt, pu));
            }
        } else if (row == 26) {
            int r_ = -1;
            for (int i = 0; i < 13; i++) {
                int t = ham::h2418(p[3 + 3 * i], p[4 + 3 * i], p[5 + 3 * i]);
                // a triplet the tape spoilt (two bit errors): skipped, the rest of the packet still read (it used to
                // end the packet: from a VBI capture most X/26 accents were lost, issue 5). A spoilt one may have been
                // a row address: the characters after it wait for the next row address
                if (t < 0) { r_ = -1; continue; }
                int addr = t & 0x3F, mode = (t >> 6) & 0x1F, data = (t >> 11) & 0x7F;
                if (addr >= 40) {
                    if (mode == 0x1F) break;
                    r_ = addr == 40 ? 24 : (mode == 0x04 ? addr - 40 : -1);
                } else if (r_ >= 0) {
                    std::string ch;
                    if (mode == 0x0F) { char32_t g = g2_extract(data); if (g) ch = from_cp(g); }
                    else if (mode == 0x09) { if (data >= 0x20) ch = from_cp(data); }
                    else if (mode >= 0x10 && data >= 0x20) ch = compose_nfc(data, diacritic_mark(mode - 0x10));
                    if (!strip(ch).empty()) {
                        std::string pos = fmt("%d,%d", r_, addr);
                        seen(pid);
                        x26[pid][pos].add(ch);
                        if (!cursub[mag].empty()) x26s[pid][cursub[mag]][pos].add(ch);
                    }
                }
            }
        }
    }
    Json out = Json::object();
    auto pick = [](const Counter<std::string> &c, std::string &v) {
        auto t = c.top();
        if (t.second >= 2 && t.second >= 0.6 * c.total()) { v = t.first; return true; }
        return false;
    };
    std::vector<std::string> pids = order;
    std::sort(pids.begin(), pids.end());
    for (auto &pid : pids) {
        Json e = Json::object();
        if (tx.get(pid)) {
            e["tx"] = (int)tx.get(pid);
            int ns = 0; for (auto &kv : subs[pid].v) if (kv.second >= 3) ns++;
            e["subpages"] = ns ? ns : 1;
            if (c6.get(pid) >= std::max(2.0, 0.5 * tx.get(pid))) e["boxed"] = true;
            e["nat"] = nat[pid].empty() ? 1 : nat[pid].top().first;
        }
        if (flof.count(pid)) {
            std::vector<std::string> links(6);
            for (int i = 0; i < 6; i++) { auto c = flof[pid].find(i); if (c != flof[pid].end()) pick(c->second, links[i]); }
            if (!links[0].empty() || !links[1].empty() || !links[2].empty() || !links[3].empty()) {
                Json a = Json::array();
                for (int i : {0, 1, 2, 3, 5}) a.a.push_back(links[i].empty() ? Json() : Json(links[i]));
                e["flof"] = a;
            }
        }
        if (x26.count(pid)) {
            Json ov = Json::object();
            for (auto &kv : x26[pid]) { std::string ch; if (pick(kv.second, ch)) ov[kv.first] = ch; }
            if (ov.size()) e["x26"] = ov;
            Json per = Json::object();
            for (auto &sk : x26s[pid]) {
                Json o = Json::object();
                for (auto &kv : sk.second) { std::string ch; if (pick(kv.second, ch)) o[kv.first] = ch; }
                if (o.size()) per[sk.first] = o;
            }
            if (per.size() > 1 || (per.size() == 1 && per.o[0].first != "0000")) e["x26s"] = per;
        }
        if (e.size()) out[pid] = e;
    }
    Json meta = Json::object();
    if (!clock.empty()) {
        size_t n = clock.size();
        std::vector<double> K(n), T(n);
        double kmin = 1e300, kmax = -1e300;
        for (size_t i = 0; i < n; i++) { K[i] = clock[i].first / 650.0; T[i] = clock[i].second; kmin = std::min(kmin, K[i]); kmax = std::max(kmax, K[i]); }
        double ptp = kmax - kmin; if (ptp == 0) ptp = 1;
        // скорость часов относительно записи: медиана наклонов между далёкими точками
        std::vector<double> sl;
        uint64_t s = 88172645463325252ull;
        for (int q = 0; q < 4000; q++) {
            s ^= s << 13; s ^= s >> 7; s ^= s << 17; size_t i0 = s % n;
            s ^= s << 13; s ^= s >> 7; s ^= s << 17; size_t i1 = s % n;
            double dk = K[i1] - K[i0];
            if (fabs(dk) > 0.2 * ptp) sl.push_back((T[i1] - T[i0]) / dk);
        }
        double slope = sl.size() > 10 ? median(sl) : 1.0;
        std::vector<double> res(n); for (size_t i = 0; i < n; i++) res[i] = T[i] - slope * K[i];
        double med = median(res);
        double sx = 0, sy = 0, sxx = 0, sxy = 0; int m = 0;
        for (size_t i = 0; i < n; i++) if (fabs(res[i] - med) < 30) { sx += K[i]; sy += T[i]; sxx += K[i] * K[i]; sxy += K[i] * T[i]; m++; }
        double b_ = slope, a_ = med;
        if (m > 1 && m * sxx - sx * sx != 0) { b_ = (m * sxy - sx * sy) / (m * sxx - sx * sx); a_ = (sy - b_ * sx) / m; }
        Json c = Json::array(); c.push(round(a_ * 100) / 100); c.push(round(b_ * 1e5) / 1e5);
        meta["clock"] = c;
    }
    Counter<int> allnat;
    for (auto &kv : nat) for (auto &p : kv.second.v) allnat.add(p.first, p.second);
    if (!allnat.empty()) meta["national"] = allnat.top().first;
    if (!g0.empty() && g0.top().second >= 2) meta["g0"] = g0.top().first;
    meta["service"] = service_info(st);
    out["_meta"] = meta;
    int nf = 0, nx = 0, nb = 0;
    for (auto &kv : out.o) { if (kv.second.has("flof")) nf++; if (kv.second.has("x26")) nx++; if (kv.second.get_bool("boxed")) nb++; }
    pr.log(fmt("key links on %d pages, character enhancements on %d pages, service (C6) %d; %s", nf, nx, nb, meta.dump().c_str()));
    return out;
}


// ---------------------------------------------------------------- канал и время (8/30, заголовок)
static int rev8(int x) { int r = 0; for (int i = 0; i < 8; i++) if (x & (1 << i)) r |= 0x80 >> i; return r; }
static std::string hex_of(const u8 *p, int n) { std::string s; for (int i = 0; i < n; i++) s += fmt("%02X", p[i] & 0x7F); return s; }
static std::string iso_of(long mjd, int hh, int mm, int ss) {
    // MJD -> дата (EN 300 468, приложение C)
    long yp = (long)((mjd - 15078.2) / 365.25), mp = (long)((mjd - 14956.1 - (long)(yp * 365.25)) / 30.6001);
    long d = mjd - 14956 - (long)(yp * 365.25) - (long)(mp * 30.6001), k = (mp == 14 || mp == 15) ? 1 : 0;
    long y = 1900 + yp + k, m = mp - 1 - k * 12;
    return fmt("%04ld-%02ld-%02ld %02d:%02d:%02d", y, m, d, hh, mm, ss);
}

Json service_info(const std::vector<Packet42> &st) {
    Counter<std::string> status, ni, offs;
    std::string first, last;
    std::vector<std::array<u8, 24>> heads;
    for (auto &pk : st) {
        const u8 *p = pk.data();
        int a = H(p[0]), b = H(p[1]);
        if (a < 0 || b < 0) continue;
        int row = (a >> 3) | (b << 1);
        if (row == 0 && heads.size() < 200000) {
            std::array<u8, 24> h; bool ok = true;
            for (int k = 0; k < 24; k++) { if (!odd_parity(p[10 + k])) ok = false; h[k] = p[10 + k] & 0x7F; }
            if (ok) heads.push_back(h);
            continue;
        }
        if (row != 30 || (a & 7) != 0) continue;            // 8/30
        int dc = H(p[2]);
        if (dc < 0 || dc > 3) continue;
        bool sok = true; for (int k = 22; k < 42; k++) if (!odd_parity(p[k])) sok = false;
        if (sok) status.add(hex_of(p + 22, 20));
        if (dc >> 1) continue;                                // формат 2 (PDC): только строка состояния
        ni.add(fmt("%04X", rev8(p[9]) | (rev8(p[10]) << 8)));
        int to = p[11];
        offs.add(fmt("%d", ((to >> 6) & 1 ? -1 : 1) * ((to >> 1) & 0x1F) * 30));
        auto dig = [&](int x) { return x - 1; };
        int d[5] = {dig(p[12] & 15), dig(p[13] >> 4), dig(p[13] & 15), dig(p[14] >> 4), dig(p[14] & 15)};
        int t[6] = {dig(p[15] >> 4), dig(p[15] & 15), dig(p[16] >> 4), dig(p[16] & 15), dig(p[17] >> 4), dig(p[17] & 15)};
        bool ok = true; for (int x : d) if (x < 0 || x > 9) ok = false; for (int x : t) if (x < 0 || x > 9) ok = false;
        if (!ok) continue;
        long mjd = d[0] * 10000L + d[1] * 1000 + d[2] * 100 + d[3] * 10 + d[4];
        int hh = t[0] * 10 + t[1], mm = t[2] * 10 + t[3], ss = t[4] * 10 + t[5];
        if (mjd < 40000 || mjd > 70000 || hh > 23 || mm > 59 || ss > 59) continue;
        std::string iso = iso_of(mjd, hh, mm, ss);
        if (first.empty()) first = iso;
        last = iso;
    }
    Json out = Json::object();
    if (!status.empty() && status.top().second >= 2) out["status"] = status.top().first;
    if (!ni.empty() && ni.top().second >= 2) out["ni"] = ni.top().first;
    if (!first.empty()) {
        Json u = Json::array(); u.push(first); u.push(last); out["utc"] = u;
        if (!offs.empty()) out["offset_min"] = (double)std::stoi(offs.top().first);
    }
    // текст заголовка без номера страницы (имя канала, службы, дата): самый частый вид (цифры не различаются),
    // из заголовков этого вида — самый частый текст
    if (heads.size() >= 20) {
        auto mask = [](const std::array<u8, 24> &h) { std::string m(h.begin(), h.end()); for (auto &c : m) if (c >= '0' && c <= '9') c = '#'; return m; };
        Counter<std::string> tm;
        for (auto &x : heads) tm.add(mask(x));
        auto top = tm.top();
        Counter<std::string> real;
        for (auto &x : heads) if (mask(x) == top.first) real.add(std::string(x.begin(), x.end()));
        std::string h = real.top().first;
        size_t k = 0;
        while (k < h.size() && (h[k] == ' ' || (u8)h[k] < 0x20)) k++;
        size_t d = k; while (d < h.size() && h[d] >= '0' && h[d] <= '9') d++;
        if (d - k == 3) k = d;                               // номер страницы
        bool any = false; for (size_t i = k; i < h.size(); i++) if ((u8)h[i] > 0x20) any = true;
        if (any && top.second >= 0.05 * heads.size()) out["header"] = hex_of((const u8 *)h.data() + k, (int)(h.size() - k));
    }
    return out;
}

// ---------------------------------------------------------------- сборка страниц (export_json)
namespace {
using R40 = std::array<u8, 40>;
using SegRows = std::vector<std::pair<int, R40>>;           // ряды в порядке прихода
struct Tx { long i; std::shared_ptr<SegRows> rows; std::string sub; bool has_sub; };
struct Seg { bool has_pid = false; std::string pid; std::shared_ptr<SegRows> rows; long i = 0; std::string prev; };
const int CONTENT_LO = 5, CONTENT_HI = 21;
bool content_row(int r) { return r >= CONTENT_LO && r <= CONTENT_HI; }
bool informative(const R40 &b) { int n = 0; for (u8 c : b) n += (c != 0x20 && c != 0xA0); return n >= 12; }
int dist(const R40 &a, const R40 &b) { int d = 0; for (int k = 0; k < 40; k++) d += a[k] != b[k]; return d; }
bool near4(const R40 &a, const R40 &b) { return dist(a, b) <= 4; }
R40 vote(const std::vector<const R40 *> &mem) {
    R40 out;
    for (int k = 0; k < 40; k++) {
        Counter<int> c;
        for (auto m : mem) if (odd_parity((*m)[k])) c.add((*m)[k]);
        out[k] = (u8)((c.empty() ? 0x20 : c.top().first) & 0x7F);
    }
    return out;
}
}

// счётчик подстраницы в шапке: «NN/MM» в строке 0 (5-й канал: 100 — это «00/20»…«20/20» под одним субкодом)
template <class RowsT>
static int header_counter(const RowsT &rows, int &mm) {
    for (auto &rb : rows) {
        if (rb.first != 0) continue;
        std::string t; for (u8 c : rb.second) t += (char)(c & 0x7F);
        auto dg = [&](size_t j) { return j < t.size() && t[j] >= '0' && t[j] <= '9'; };
        for (size_t i = 0; i + 5 <= t.size(); i++) {
            if (!dg(i) || !dg(i + 1) || t[i + 2] != '/' || !dg(i + 3) || !dg(i + 4)) continue;
            if ((i > 0 && (dg(i - 1) || t[i - 1] == '/')) || dg(i + 5) || (i + 5 < t.size() && t[i + 5] == '/')) continue;
            int a = (t[i] - '0') * 10 + t[i + 1] - '0', b = (t[i + 3] - '0') * 10 + t[i + 4] - '0';
            if (a >= 0 && a <= b && b >= 2 && b <= 99) { mm = b; return a; }
        }
    }
    return -1;
}

PagesBuild export_pages(const std::vector<Packet42> &st, const ExportOpts &o, Progress &pr) {
    const long N = (long)st.size();
    auto hbits = [](int x) { return ((x >> 1) & 1) | (((x >> 3) & 1) << 1) | (((x >> 5) & 1) << 2) | (((x >> 7) & 1) << 3); };
    std::vector<char> boundary(N, 0);
    {
        std::vector<char> ev(N, 0); std::map<int, int> last;
        for (long i = 0; i < N; i++) {
            int a = hbits(st[i][0]), b = hbits(st[i][1]);
            int m = a & 7, r = (a >> 3) | (b << 1);
            if (r > 24) continue;
            auto it = last.find(m);
            if (it != last.end() && r != 0 && r != it->second + 1) ev[i] = 1;
            last[m] = r;
        }
        const long STEP = 260, WIN = 1040;
        for (long s0 = 0; s0 < N; s0 += STEP) {
            long w0 = std::max(0L, s0 + STEP / 2 - WIN / 2);
            int cnt[13] = {0}; bool any = false;
            for (long i = w0; i < std::min(N, w0 + WIN); i++) if (ev[i]) { cnt[i % 13]++; any = true; }
            int ph = 0;
            if (any) for (int k = 1; k < 13; k++) if (cnt[k] > cnt[ph]) ph = k;
            for (long i = s0; i < std::min(N, s0 + STEP); i++) if (i % 13 == ph) boundary[i] = 1;
        }
    }
    if (o.lines) {
        std::fill(boundary.begin(), boundary.end(), 0);
        const LineMap &lp = *o.lines;
        size_t tot = lp.v.size(), F = o.field;
        for (size_t f0 = 0; f0 + F <= tot; f0 += F) {
            int32_t mn = INT32_MAX;
            for (size_t k = f0; k < f0 + F; k++) if (lp.v[k] >= 0) mn = std::min(mn, lp.v[k]);
            if (mn != INT32_MAX && mn < N) boundary[mn] = 1;
        }
    }
    const int MIN_TX = o.sparse ? 1 : 3, MIN_ROW = o.sparse ? 1 : 2;
    std::map<std::string, std::vector<Tx>> tx;
    std::map<int, std::shared_ptr<Seg>> cur;                // нет ключа или null — нет сегмента
    std::map<int, int> last, strike;
    std::vector<std::pair<std::string, std::shared_ptr<Seg>>> orphans;
    std::vector<std::shared_ptr<Seg>> loose;
    std::map<int, std::string> lasthdr;
    std::map<std::string, Counter<std::string>> follow;
    const bool descending = wst_descending_rows(st, H);
    auto close = [&](int mag, const std::string &next_pid) {
        auto it = cur.find(mag);
        if (it == cur.end() || !it->second) return;
        auto seg = it->second;
        if (!seg->has_pid) {
            if (!next_pid.empty() && !seg->rows->empty()) orphans.push_back({next_pid, seg});
            else if (!seg->rows->empty() && !seg->prev.empty()) loose.push_back(seg);
        } else if (!next_pid.empty()) follow[next_pid].add(seg->pid);
    };
    for (long i = 0; i < N; i++) {
        if (o.field_reset && boundary[i]) {
            std::vector<int> ms; for (auto &kv : cur) ms.push_back(kv.first);
            for (int m : ms) close(m, "");
            cur.clear(); last.clear();
            for (int m = 1; m <= 8; m++) {
                auto s = std::make_shared<Seg>(); s->rows = std::make_shared<SegRows>(); s->i = i;
                auto lh = lasthdr.find(m); if (lh != lasthdr.end()) s->prev = lh->second;
                cur[m] = s; last[m] = 0;
            }
        }
        const u8 *p = st[i].data();
        int a = H(p[0]), b = H(p[1]);
        if (a < 0 || b < 0) {
            // a page header with one wrong bit in its address (ТЕЛЕИНФ 352/0003 was lost so): taken when the
            // address corrects to row 0 and the page number and subcode read exactly. Single-bit correction
            // is not used elsewhere: on tape a bit slip turns 0x15 (0) into 0x2B / 0x2D, which "correct" to 7
            int fa = ham::fix[p[0]], fb = ham::fix[p[1]];
            bool hdr = fa >= 0 && fb >= 0 && ((fa >> 3) | (fb << 1)) == 0;
            for (int k = 2; k < 8 && hdr; k++) hdr = H(p[k]) >= 0;
            if (hdr) { a = fa; b = fb; }
        }
        if (a < 0 || b < 0) continue;
        int mag = (a & 7) ? (a & 7) : 8, row = (a >> 3) | (b << 1);
        if (row == 0) {
            const int control = H(p[9]);
            if (descending && control >= 0 && (control & 1)) {
                for (auto &entry : cur) {
                    if (entry.first == mag) continue;
                    close(entry.first, "");
                    entry.second.reset();
                }
            }
            int u = H(p[2]), t = H(p[3]);
            if (u < 0 || t < 0 || t > 9 || u > 9) { cur[mag] = nullptr; continue; }
            std::string pid = pid_of(mag, t, u);
            close(mag, pid); lasthdr[mag] = pid;
            int sc[4]; bool ok = true;
            for (int k = 0; k < 4; k++) { sc[k] = H(p[4 + k]); if (sc[k] < 0) ok = false; }
            auto rows = std::make_shared<SegRows>();
            R40 h; for (int k = 0; k < 8; k++) h[k] = 0x20; memcpy(&h[8], p + 10, 32);
            rows->push_back({0, h});
            tx[pid].push_back({i, rows, ok ? sub_code(sc) : "", ok});
            auto s = std::make_shared<Seg>(); s->has_pid = true; s->pid = pid; s->rows = rows; s->i = i;
            cur[mag] = s; last[mag] = 0; strike[mag] = 0;
        } else if (row >= 1 && row <= 24) {
            auto it = cur.find(mag);
            if (it == cur.end() || !it->second) continue;
            R40 r; memcpy(r.data(), p + 2, 40);
            if (descending) {
                auto &rows = *it->second->rows;
                auto old = std::find_if(rows.begin(), rows.end(), [row](const auto &v) { return v.first == row; });
                if (old != rows.end()) {
                    auto errors = [](const R40 &v) {
                        return std::count_if(v.begin(), v.end(), [](u8 c) { return !odd_parity(c); });
                    };
                    if (errors(r) <= errors(old->second)) old->second = r;
                } else if (last[mag] > 0 && last[mag] < 8 && row >= 18 && rows.size() > 6) {
                    // A new run from the bottom after the previous page reached the top.
                    cur[mag].reset();
                } else {
                    rows.push_back({row, r});
                    last[mag] = row;
                }
                continue;
            }
            if (row <= last[mag]) {
                // повтор уже принятого ряда (DVB шлёт группы рядов дважды: 1,2,3,1,2,3,4,5,6…) — страница продолжается;
                // другой ряд с тем же номером — значит, начался чужой кусок
                bool rep = false, seen = false, onlyLow = true;
                for (auto &rb : *it->second->rows) {
                    if (rb.first == row) { seen = true; if (dist(rb.second, r) <= 4) rep = true; }
                    if (rb.first >= 1 && rb.first < 20) onlyLow = false;
                }
                // the bottom rows first, then 1..21 (Polsat 1996: header, 22, 23, 24, 27, 1, 2, ...): a row not yet
                // received after only rows 20+ goes on with the page
                if (!seen && onlyLow) { it->second->rows->push_back({row, r}); last[mag] = row; continue; }
                if (!rep) {
                    // a damaged address re-decided among the code words may name another row (Партнер-Телетекст
                    // 1999: 7, 20, 9 or 12, 5, 14); before, one such row ended the page there
                    auto &rs = *it->second->rows;
                    int last2 = rs.size() >= 2 ? rs[rs.size() - 2].first : -1;
                    // the row before jumped ahead and this one goes on from the row before it: that one goes
                    if (row > last2 && last[mag] > last2 + 1 && rs.back().first == last[mag]) {
                        rs.pop_back(); rs.push_back({row, r}); last[mag] = row; strike[mag] = 0; continue;
                    }
                    // one row out of order is skipped; the second in a row means another page (its header lost)
                    if (!strike[mag]) { strike[mag] = 1; continue; }
                    cur[mag] = nullptr;
                }
                continue;
            }
            it->second->rows->push_back({row, r}); last[mag] = row; strike[mag] = 0;
        }
    }
    if (descending) {
        for (auto &page : tx)
            for (auto &transmission : page.second)
                std::sort(transmission.rows->begin(), transmission.rows->end(),
                          [](const auto &a, const auto &b) { return a.first < b.first; });
    }
    // хвосты-сироты
    std::map<std::string, long> hdrs;
    for (auto &kv : tx) hdrs[kv.first] = (long)kv.second.size();
    long med = 0;
    { std::vector<long> v; for (auto &kv : hdrs) v.push_back(kv.second); std::sort(v.begin(), v.end()); if (!v.empty()) med = v[v.size() / 2]; }
    std::vector<std::string> known;
    for (auto &kv : hdrs) if (kv.second >= 3) known.push_back(kv.first);   // map -> уже по возрастанию
    auto hd = [&](const std::string &p) { auto it = hdrs.find(p); return it == hdrs.end() ? 0L : it->second; };
    auto prev_page = [&](const std::string &p) {
        std::string best;
        for (auto &k : known) if (k[0] == p[0] && k < p) best = k;
        return best;
    };
    for (auto &op : orphans) {
        const std::string &nxt = op.first;
        if (hd(nxt) > 2 * med) continue;
        std::string prev;
        auto f = follow.find(nxt);
        prev = (f != follow.end() && !f->second.empty()) ? f->second.top().first : prev_page(nxt);
        if (prev.empty() || hd(prev) > 2 * med) continue;
        tx[prev].push_back({op.second->i, op.second->rows, "", false});
    }
    auto cand_pages = [&](const std::string &A) {
        std::vector<std::string> same;
        for (auto &k : known) if (k[0] == A[0]) same.push_back(k);
        auto it = std::find(same.begin(), same.end(), A);
        if (it == same.end()) return std::vector<std::string>();
        size_t j = it - same.begin();
        return std::vector<std::string>(same.begin() + j, same.begin() + std::min(same.size(), j + 3));
    };
    int added = 0;
    for (int pass = 0; pass < 4; pass++) {
        std::map<std::pair<char, int>, std::vector<std::pair<const R40 *, std::string>>> idx;
        for (auto &kv : tx)
            for (auto &t : kv.second)
                for (auto &rb : *t.rows)
                    if (content_row(rb.first) && informative(rb.second)) idx[{kv.first[0], rb.first}].push_back({&rb.second, kv.first});
        std::vector<std::shared_ptr<Seg>> rest; int n0 = added;
        std::vector<std::pair<std::string, std::shared_ptr<Seg>>> to_add;
        for (auto &seg : loose) {
            auto C = cand_pages(seg->prev);
            if (C.empty()) continue;
            Counter<std::string> hits;
            for (auto &rb : *seg->rows) {
                if (!content_row(rb.first) || !informative(rb.second)) continue;
                std::set<std::string> owners;
                auto it = idx.find({seg->prev[0], rb.first});
                if (it != idx.end()) for (auto &e : it->second) if (near4(*e.first, rb.second)) owners.insert(e.second);
                if (owners.size() == 1 && std::find(C.begin(), C.end(), *owners.begin()) != C.end()) hits.add(*owners.begin());
            }
            auto mc = hits.most_common();
            if (mc.size() == 1 || (mc.size() > 1 && mc[1].second * 3 <= mc[0].second)) { to_add.push_back({mc[0].first, seg}); added++; }
            else rest.push_back(seg);
        }
        for (auto &ta : to_add) tx[ta.first].push_back({ta.second->i, ta.second->rows, "", false});
        loose = rest;
        if (added == n0) break;
    }
    pr.log(fmt("orphans by content: %d remaining %zu", added, loose.size()));
    // оставшиеся куски — группы по совпадающим рядам
    std::vector<int> parent(loose.size());
    std::iota(parent.begin(), parent.end(), 0);
    std::function<int(int)> find = [&](int x) { while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; } return x; };
    std::map<std::pair<char, int>, std::vector<std::pair<int, const R40 *>>> buckets;
    for (size_t si = 0; si < loose.size(); si++)
        for (auto &rb : *loose[si]->rows)
            if (content_row(rb.first) && informative(rb.second)) buckets[{loose[si]->prev[0], rb.first}].push_back({(int)si, &rb.second});
    // связность «отличаются не более чем в 3 знаках»: одинаковые ряды склеиваются сразу, а пары кандидатов
    // ищутся по 4 блокам по 10 знаков (при ≤ 3 отличиях хотя бы один блок совпадает) — вместо перебора всех пар
    auto unite = [&](int a, int b) { int x = find(a), y = find(b); if (x != y) parent[x] = y; };
    for (auto &kv : buckets) {
        auto &items = kv.second;
        std::map<R40, int> uniq_of; std::vector<const R40 *> U; std::vector<int> owner;
        for (auto &it : items) {
            auto ins = uniq_of.insert({*it.second, (int)U.size()});
            if (ins.second) { U.push_back(it.second); owner.push_back(it.first); }
            else unite(it.first, owner[ins.first->second]);
        }
        for (int blk = 0; blk < 4; blk++) {
            std::unordered_map<std::string, std::vector<int>> by;
            for (size_t u = 0; u < U.size(); u++) by[std::string((const char *)U[u]->data() + blk * 10, 10)].push_back((int)u);
            for (auto &g : by) {
                auto &v = g.second;
                for (size_t i = 0; i < v.size(); i++)
                    for (size_t j = i + 1; j < v.size(); j++) {
                        if (find(owner[v[i]]) == find(owner[v[j]])) continue;
                        if (dist(*U[v[i]], *U[v[j]]) <= 3) unite(owner[v[i]], owner[v[j]]);
                    }
            }
        }
    }
    std::map<int, std::vector<int>> groups;
    for (size_t si = 0; si < loose.size(); si++) groups[find((int)si)].push_back((int)si);
    int gadded = 0;
    for (auto &g : groups) {
        if (g.second.size() < 2) continue;
        std::set<std::string> C; bool first = true;
        for (int si : g.second) {
            auto c = cand_pages(loose[si]->prev);
            std::set<std::string> cs(c.begin(), c.end());
            if (first) { C = cs; first = false; }
            else { std::set<std::string> x; for (auto &v : C) if (cs.count(v)) x.insert(v); C = x; }
        }
        if (C.size() == 1) {
            std::string pg = *C.begin();
            for (int si : g.second) { tx[pg].push_back({loose[si]->i, loose[si]->rows, "", false}); gadded++; }
        }
    }
    pr.log(fmt("orphans by candidate intersection: %d", gadded));
    for (auto &kv : tx) std::stable_sort(kv.second.begin(), kv.second.end(), [](const Tx &a, const Tx &b) { return a.i < b.i; });

    // подстраницы
    struct TT { long i; std::shared_ptr<SegRows> rows; std::string sub; };
    // subpages sent in turn, 0001, 0002 .. 0019, over and over: a recording of one or two rounds holds each of them
    // once or twice, below MIN_TX, and only one of them was left (Channel 4 2002, 119: 19 subpages in 26
    // transmissions). The order tells them from subcodes the tape broke (0B00, 2048): a subcode is taken when the
    // transmission before or after it has the number next to it, on a page where three quarters of the steps go so
    // (the same subcode sent again at once is no step: 171 sends each of them twice)
    auto carousel_subs = [](const std::vector<Tx> &T) {
        std::vector<std::pair<int, std::string>> v;
        for (auto &t : T) {
            if (!t.has_sub || (!v.empty() && v.back().second == t.sub)) continue;
            const std::string &s = t.sub;
            bool num = s.size() == 4 && s[0] == '0' && s[1] == '0' && s[2] >= '0' && s[2] <= '9' && s[3] >= '0' && s[3] <= '9';
            v.push_back({num ? (s[2] - '0') * 10 + s[3] - '0' : -1, s});
        }
        std::set<std::string> out;
        size_t next = 0, wrap = 0;
        for (size_t k = 1; k < v.size(); k++) {
            int a = v[k - 1].first, b = v[k].first;
            if (a >= 0 && b == a + 1) { next++; out.insert(v[k - 1].second); out.insert(v[k].second); }
            else if (b >= 0 && b < a && b <= 1) wrap++;
        }
        if (next < 3 || (next + wrap) * 4 < (v.size() - 1) * 3) { out.clear(); return out; }
        // the last one of the round, when the recording begins with it (276: 0021, 0001, 0002 .. 0020)
        for (size_t k = 1; k < v.size(); k++)
            if (v[k].first >= 0 && v[k].first <= 1 && v[k - 1].first > 1 && v[k - 1].first == std::stoi(*out.rbegin()) + 1) out.insert(v[k - 1].second);
        // and one that the page itself numbers so, where three others do it in the same row with the same total
        // (298: "26/26" with the subcode 0026, sent once, no 25 in the recording)
        auto numbers = [](const Tx &t, int n) {   // (row, total) of every "n/total" of the transmission
            std::set<std::pair<int, int>> res;
            for (auto &rb : *t.rows) {
                if (rb.first < 0 || rb.first > 24) continue;
                std::string x; for (u8 c : rb.second) x += (char)(c & 0x7F);
                auto dg = [&](size_t j) { return j < x.size() && x[j] >= '0' && x[j] <= '9'; };
                for (size_t k = 1; k + 1 < x.size(); k++) {
                    if (x[k] != '/' || !dg(k - 1) || !dg(k + 1)) continue;
                    size_t a = k - 1, b = k + 2;
                    if (a > 0 && dg(a - 1)) a--;
                    if (dg(b)) b++;
                    if ((a > 0 && (dg(a - 1) || x[a - 1] == '/')) || dg(b) || (b < x.size() && x[b] == '/')) continue;
                    int total = std::stoi(x.substr(k + 1, b - k - 1));
                    if (std::stoi(x.substr(a, k - a)) == n && n >= 1 && n <= total) res.insert({rb.first, total});
                }
            }
            return res;
        };
        std::map<std::pair<int, int>, std::set<std::string>> own;
        for (auto &t : T) if (t.has_sub && out.count(t.sub)) for (auto &rt : numbers(t, std::stoi(t.sub))) own[rt].insert(t.sub);
        std::set<std::string> more;
        for (auto &t : T) {
            if (!t.has_sub || out.count(t.sub) || t.sub.compare(0, 2, "00") || t.sub.find_first_not_of("0123456789") != std::string::npos) continue;
            for (auto &rt : numbers(t, std::stoi(t.sub))) { auto it = own.find(rt); if (it != own.end() && it->second.size() >= 3) more.insert(t.sub); }
        }
        out.insert(more.begin(), more.end());
        return out;
    };
    // a header whose subcode did not read, between n and n + 2 of a carousel, is n + 1 (its text went to another
    // subpage); not when n + 1 came often enough by itself
    auto mend_subs = [&](const std::vector<Tx> &T) {
        std::vector<Tx> out = T;
        std::set<std::string> carousel = carousel_subs(T);
        if (carousel.empty()) return out;
        Counter<std::string> main;
        for (auto &t : T) if (t.has_sub) main.add(t.sub);
        auto header = [](const Tx &t) { return t.rows && !t.rows->empty() && t.rows->front().first == 0; };
        for (size_t k = 1; k + 1 < T.size(); k++) {
            const Tx &a = T[k - 1], &b = T[k + 1];
            if (T[k].has_sub || !header(T[k]) || !a.has_sub || !b.has_sub || !carousel.count(a.sub) || !carousel.count(b.sub)) continue;
            int n = std::stoi(a.sub);
            if (std::stoi(b.sub) != n + 2) continue;
            std::string sub = fmt("%04d", n + 1);
            if (main.get(sub) < MIN_TX) { out[k].sub = sub; out[k].has_sub = true; }
        }
        return out;
    };
    auto assign_subs = [&](const std::vector<Tx> &T, const std::set<std::string> &carousel) {
        std::vector<TT> out;
        Counter<std::string> main;
        for (auto &t : T) if (t.has_sub) main.add(t.sub);
        if (main.empty()) { for (auto &t : T) out.push_back({t.i, t.rows, "0000"}); return out; }
        std::set<std::string> kn;
        for (auto &kv : main.v) if (kv.second >= MIN_TX || carousel.count(kv.first)) kn.insert(kv.first);
        if (kn.empty()) kn.insert(main.top().first);
        if (kn.size() == 1) {
            std::string only = *kn.begin();
            for (auto &t : T) if (!t.has_sub || kn.count(t.sub)) out.push_back({t.i, t.rows, only});
            return out;
        }
        std::map<int, std::vector<std::pair<const R40 *, std::string>>> ref;
        for (auto &t : T)
            if (t.has_sub && kn.count(t.sub))
                for (auto &rb : *t.rows) if (content_row(rb.first) && informative(rb.second)) ref[rb.first].push_back({&rb.second, t.sub});
        std::string lastsub;
        for (auto &t : T) {
            if (t.has_sub) { if (kn.count(t.sub)) { lastsub = t.sub; out.push_back({t.i, t.rows, t.sub}); } continue; }
            Counter<std::string> hits;
            for (auto &rb : *t.rows) {
                if (!content_row(rb.first) || !informative(rb.second)) continue;
                std::set<std::string> own;
                for (auto &e : ref[rb.first]) if (near4(*e.first, rb.second)) own.insert(e.second);
                if (own.size() == 1) hits.add(*own.begin());
            }
            auto mc = hits.most_common();
            if (!mc.empty() && (mc.size() == 1 || mc[1].second * 3 <= mc[0].second)) out.push_back({t.i, t.rows, mc[0].first});
            else if (!lastsub.empty() && !(carousel.count(lastsub) && main.get(lastsub) < MIN_TX)) out.push_back({t.i, t.rows, lastsub});   // one or two copies would not outvote it
        }
        return out;
    };

    // minRow: copies a row must have to be taken (1 for a subpage of a carousel sent once or twice)
    auto build = [&](const std::vector<TT> &T, int minRow) {
        struct Cl { const R40 *rep; std::vector<const R40 *> mem; };
        std::map<int, std::vector<Cl>> reps;
        std::vector<std::vector<std::pair<int, int>>> lab;
        for (auto &t : T) {
            std::vector<std::pair<int, int>> L;
            for (auto &rb : *t.rows) {
                auto &cl = reps[rb.first]; bool done = false;
                for (size_t ci = 0; ci < cl.size(); ci++)
                    if (dist(*cl[ci].rep, rb.second) <= 6) { cl[ci].mem.push_back(&rb.second); L.push_back({rb.first, (int)ci}); done = true; break; }
                if (!done) { cl.push_back({&rb.second, {&rb.second}}); L.push_back({rb.first, (int)cl.size() - 1}); }
            }
            lab.push_back(L);
        }
        // pages a station rotates under one subcode («Самбия» 676 01/16 .. 16/16, all 0000): every transmission
        // differs from the one before, so no snapshot below lasts minRow transmissions and all but one or two are
        // lost. The transmissions are grouped by their own rows instead: rows that differ between transmissions
        // (each variant sent at least minRow times) say which page of the rotation a transmission is
        {
            auto sigRow = [](int r) { return r >= 1 && r <= 23; };
            std::set<int> varying;
            for (auto &kv : reps) {
                if (!sigRow(kv.first)) continue;
                int big = 0;
                for (auto &cl : kv.second) if ((int)cl.mem.size() >= minRow && informative(*cl.rep)) big++;
                if (big >= 2) varying.insert(kv.first);
            }
            // the page's own counter "NN/MM" (676: "06/16"): rows of two pages of a rotation can be the same but
            // for these two digits, so transmissions with different NN never join
            auto counterOf = [](const SegRows &rows, int &mm) {
                for (auto &rb : rows) {
                    if (rb.first < 1 || rb.first > 24) continue;
                    std::string t; for (u8 c : rb.second) t += (char)(c & 0x7F);
                    for (size_t i = 0; i + 5 <= t.size(); i++) {
                        auto dg = [&](size_t j) { return j < t.size() && t[j] >= '0' && t[j] <= '9'; };
                        if (!dg(i) || !dg(i + 1) || t[i + 2] != '/' || !dg(i + 3) || !dg(i + 4)) continue;
                        if ((i > 0 && (dg(i - 1) || t[i - 1] == '/')) || dg(i + 5) || (i + 5 < t.size() && t[i + 5] == '/')) continue;
                        int a = (t[i] - '0') * 10 + t[i + 1] - '0', b = (t[i + 3] - '0') * 10 + t[i + 4] - '0';
                        if (a >= 1 && a <= b && b >= 2 && b <= 99) { mm = b; return a; }
                    }
                }
                // or "N/M" in the header (Саратов 100: "меню телетекст 2/5", five pages under 0000; the
                // graphic one does not send row 16, which the snapshots took from the page before)
                // or at the right end of row 1 (НТВ 1994 115: "НОВОСТИ      1/2")
                for (auto &rb : rows) {
                    if (rb.first > 1) continue;
                    std::string t; for (u8 c : rb.second) t += (char)(c & 0x7F);
                    auto dg = [&](size_t j) { return j < t.size() && t[j] >= '0' && t[j] <= '9'; };
                    for (size_t i = rb.first ? 30 : 12; i + 3 <= t.size(); i++) {
                        if (!dg(i) || t[i + 1] != '/' || !dg(i + 2)) continue;
                        if (dg(i - 1) || t[i - 1] == '/' || dg(i + 3) || (i + 3 < t.size() && t[i + 3] == '/')) continue;
                        if (rb.first) { bool end = true; for (size_t j = i + 3; j < t.size(); j++) end &= t[j] == ' '; if (!end) continue; }
                        int a = t[i] - '0', b = t[i + 2] - '0';
                        if (a >= 1 && a <= b && b >= 2) { mm = 100 + b; return a; }
                    }
                }
                return -1;
            };
            std::vector<int> ctr(T.size(), -1);
            {
                std::map<int, std::map<int, int>> byMM;   // MM -> NN -> transmissions
                std::vector<int> mms(T.size(), 0);
                for (size_t k = 0; k < T.size(); k++) { ctr[k] = counterOf(*T[k].rows, mms[k]); if (ctr[k] >= 0) byMM[mms[k]][ctr[k]]++; }
                int bestMM = 0, bn = 0;
                for (auto &kv : byMM) { int s = 0; for (auto &x : kv.second) s += x.second; if (s > bn && kv.second.size() >= 2) { bn = s; bestMM = kv.first; } }
                for (size_t k = 0; k < T.size(); k++) if (!bestMM || mms[k] != bestMM) ctr[k] = -1;
            }
            // only a page that numbers its own pages is taken for a rotation: on a torn tape (tvinfoorm) a
            // transmission brings a few rows, and the snapshots below gather them, while groups of
            // transmissions would lose the rows of transmissions with nothing to tell their page by
            std::set<int> ctrs; for (int c : ctr) if (c >= 0) ctrs.insert(c);
            bool whole = false;
            {
                std::set<int> uni; std::vector<int> per;
                for (size_t k = 0; k < T.size(); k++) {
                    int n = 0;
                    for (auto &rb : *T[k].rows) if (sigRow(rb.first) && informative(rb.second)) { uni.insert(rb.first); n++; }
                    if (n) per.push_back(n);
                }
                if (uni.size() >= 8 && per.size() >= 4) {
                    std::sort(per.begin(), per.end());
                    whole = per[per.size() / 4] * 10 >= (int)uni.size() * 8;   // three quarters bring 80% of the rows
                    // a capture that loses frames cuts some transmissions short (1tv.vbi 101: 12-18 rows of 23 in a
                    // third of them), and the rotation of texts in its right column was gathered row by row into
                    // snapshots that mixed the texts. Whole too when three transmissions at least, and a third of all,
                    // brought 80% of the rows (101 0001: 3 of 8): a torn tape (tvinfoorm), where few come whole, stays
                    size_t full = 0;
                    for (int n : per) full += n * 10 >= (int)uni.size() * 8;
                    if (!whole && full >= 3 && 3 * full >= per.size()) whole = true;
                }
            }
            // rows that change between whole transmissions, a variant seen once included
            std::set<int> varyAll;
            if (whole)
                for (auto &kv : reps) {
                    if (!sigRow(kv.first)) continue;
                    int inf = 0;
                    for (auto &cl : kv.second) if (informative(*cl.rep)) inf++;
                    if (inf >= 2) varyAll.insert(kv.first);
                }
            bool rotation = ctrs.size() >= 2 || whole;
            struct G { std::map<int, int> sig; std::vector<size_t> mem; int ctr = -1; };
            std::vector<G> gs;
            for (size_t k = 0; k < T.size(); k++) {
                std::map<int, int> sig;
                for (auto &rc : lab[k]) {
                    auto &cl = reps[rc.first][rc.second];
                    if (!informative(*cl.rep)) continue;
                    if (whole && ctrs.size() < 2 ? varyAll.count(rc.first) : varying.count(rc.first) && (int)cl.mem.size() >= minRow)
                        sig[rc.first] = rc.second;
                }
                if (sig.empty() && ctr[k] < 0) continue;
                int best = -1; double ba = 0;
                for (size_t g = 0; g < gs.size(); g++) {
                    // a different counter never joins; the same counter still wants the same rows (665 "02/02"
                    // was sent with three different contents in turn: updates of that page)
                    bool sameCtr = ctr[k] >= 0 && ctr[k] == gs[g].ctr;
                    if (ctr[k] >= 0 && gs[g].ctr >= 0 && !sameCtr) continue;
                    int same = 0, common = 0;
                    for (auto &kv : sig) { auto it = gs[g].sig.find(kv.first); if (it == gs[g].sig.end()) continue; common++; same += it->second == kv.second; }
                    if (!common) { if (sameCtr && ba < 0.8) { ba = 0.8; best = (int)g; } continue; }
                    double a = (double)same / common;
                    if (a > ba) { ba = a; best = (int)g; }
                }
                if (best >= 0 && ba >= 0.8) {
                    gs[best].mem.push_back(k); for (auto &kv : sig) gs[best].sig.emplace(kv.first, kv.second);
                    if (gs[best].ctr < 0) gs[best].ctr = ctr[k];
                } else gs.push_back({sig, {k}, ctr[k]});
            }
            std::vector<const G *> real;
            for (auto &g : gs) if ((int)g.mem.size() >= minRow) real.push_back(&g);
            // a page of a long rotation sent once in the recording (205: 52 pages) is taken when its own counter
            // says which page it is and no other group has that number (the fullest such transmission)
            {
                std::set<int> have; for (auto *g : real) if (g->ctr >= 0) have.insert(g->ctr);
                std::map<int, const G *> once;
                for (auto &g : gs)
                    if ((int)g.mem.size() < minRow && g.ctr >= 0 && !have.count(g.ctr)) {
                        auto it = once.find(g.ctr);
                        if (it == once.end() || T[g.mem[0]].rows->size() > T[it->second->mem[0]].rows->size()) once[g.ctr] = &g;
                    }
                for (auto &kv : once) real.push_back(kv.second);
                // whole transmissions without a counter: a page sent once is taken when at least two of its rows
                // are new text (more than 10 characters from that row of every other page: a table of contents changes half a row), not tape damage
                if (whole)
                    for (auto &g : gs) {
                        if (ctrs.size() >= 2 && g.ctr >= 0) continue;   // numbered pages: by their number above
                        if ((int)g.mem.size() >= minRow) continue;
                        int fresh = 0;
                        for (auto &kv : g.sig) {
                            const R40 &mine = *reps[kv.first][kv.second].rep;
                            bool near = false;
                            for (auto &h : gs) {
                                if (&h == &g) continue;
                                auto it = h.sig.find(kv.first);
                                if (it != h.sig.end() && dist(*reps[kv.first][it->second].rep, mine) <= 10) { near = true; break; }
                            }
                            fresh += !near;
                        }
                        if (fresh >= 2) real.push_back(&g);
                    }
                std::stable_sort(real.begin(), real.end(), [&](const G *a, const G *b) { return T[a->mem[0]].i < T[b->mem[0]].i; });
            }
            // without a counter two groups are two pages only when a row of text differs (more than 10
            // characters): copies of one page that tape noise split (Культура 130: a mosaic row and a few
            // letters) are joined again; a table of contents may change one row only (101)
            std::deque<G> joined;
            if (rotation && ctrs.size() < 2 && real.size() >= 2) {
                auto mosaic = [](const R40 &r) { for (u8 c : r) if ((c & 0x7F) >= 0x10 && (c & 0x7F) <= 0x17) return true; return false; };
                std::vector<int> root(real.size());
                for (size_t i = 0; i < real.size(); i++) root[i] = (int)i;
                std::function<int(int)> find = [&](int i) { return root[i] == i ? i : root[i] = find(root[i]); };
                for (size_t x = 0; x < real.size(); x++)
                    for (size_t y = x + 1; y < real.size(); y++) {
                        bool differ = false;
                        for (auto &kv : real[x]->sig) {
                            auto it = real[y]->sig.find(kv.first);
                            if (it == real[y]->sig.end()) continue;
                            const R40 &p = *reps[kv.first][kv.second].rep, &q = *reps[kv.first][it->second].rep;
                            if (!mosaic(p) && !mosaic(q) && dist(p, q) > 10) { differ = true; break; }
                        }
                        if (!differ) root[find((int)y)] = find((int)x);
                    }
                std::map<int, G *> byRoot;
                for (size_t i = 0; i < real.size(); i++) {
                    int r = find((int)i);
                    if (!byRoot.count(r)) { joined.push_back(G{}); byRoot[r] = &joined.back(); }
                    G &g = *byRoot[r];
                    g.mem.insert(g.mem.end(), real[i]->mem.begin(), real[i]->mem.end());
                    for (auto &kv : real[i]->sig) g.sig.emplace(kv.first, kv.second);
                }
                real.clear();
                for (auto &g : joined) { std::sort(g.mem.begin(), g.mem.end()); real.push_back(&g); }
                std::stable_sort(real.begin(), real.end(), [&](const G *x, const G *y) { return T[x->mem[0]].i < T[y->mem[0]].i; });
            }
            if (rotation && real.size() >= 2) {
                R40 hdr0; hdr0.fill(32);
                if (reps.count(0) && !reps[0].empty()) {
                    auto &cl = reps[0]; size_t b = 0;
                    for (size_t k = 1; k < cl.size(); k++) if (cl[k].mem.size() > cl[b].mem.size()) b = k;
                    hdr0 = vote(cl[b].mem);
                }
                std::vector<Version> out;
                int rk = 0;
                for (auto *g : real) {
                    Version v; v.n = (int)g->mem.size(); v.rot = rk++;
                    v.t = round(T[g->mem[0]].i / 650.0 * 10) / 10;
                    Row h; std::copy(hdr0.begin(), hdr0.end(), h.begin()); v.rows[0] = h;
                    std::map<int, std::map<int, int>> cnt;   // row -> cluster -> transmissions of this group
                    std::map<int, std::map<int, std::vector<const R40 *>>> own;   // row -> cluster -> this group's copies
                    for (size_t k : g->mem) {
                        for (auto &rc : lab[k]) if (rc.first != 0) cnt[rc.first][rc.second]++;
                        auto &L = lab[k]; auto &R = *T[k].rows;
                        for (size_t j = 0; j < R.size() && j < L.size(); j++) own[R[j].first][L[j].second].push_back(&R[j].second);
                    }
                    // the header of this page's own transmissions (its counter "2/5")
                    if (own.count(0)) {
                        const std::vector<const R40 *> *hb = nullptr;
                        for (auto &c : own[0]) if (!hb || c.second.size() > hb->size()) hb = &c.second;
                        R40 r = vote(*hb); std::copy(r.begin(), r.end(), v.rows[0].begin());
                    }
                    for (auto &rk : cnt) {
                        int bc = -1, bn = 0;
                        for (auto &c : rk.second) if (c.second > bn) { bn = c.second; bc = c.first; }
                        // a row of this page only, or one every page shares (sent often enough as a whole)
                        // (a page sent a few times keeps all its rows: НТВ 1994 sends each page of a rotation once or twice)
                        if (bn < minRow && (int)reps[rk.first][bc].mem.size() < minRow && (int)g->mem.size() > 2 * minRow) continue;
                        // voted from this page's own copies: rows of two pages of a rotation that differ in a
                        // few characters (the counter) fall in one cluster
                        R40 r = vote(own[rk.first][bc]);
                        Row rr; std::copy(r.begin(), r.end(), rr.begin());
                        // copies of the row as in the snapshots: the foreign-row pass below compares pages by it
                        v.rows[rk.first] = rr; v.c[rk.first] = (int)reps[rk.first][bc].mem.size();
                    }
                    out.push_back(v);
                }
                return out;
            }
        }
        struct Snap { std::vector<std::pair<int, int>> st; long t0, t1; int n; };
        auto st_get = [](const std::vector<std::pair<int, int>> &st, int r) { for (auto &p : st) if (p.first == r) return p.second; return -1; };
        auto st_set = [](std::vector<std::pair<int, int>> &st, int r, int ci) { for (auto &p : st) if (p.first == r) { p.second = ci; return; } st.push_back({r, ci}); };
        std::vector<std::pair<int, int>> state; std::vector<Snap> snaps;
        for (size_t k = 0; k < T.size(); k++) {
            bool changed = false;
            for (auto &rc : lab[k]) {
                int r = rc.first, ci = rc.second;
                if (r == 0) continue;
                if (st_get(state, r) != ci && (int)reps[r][ci].mem.size() >= minRow) {
                    if (st_get(state, r) >= 0) changed = true;
                    st_set(state, r, ci);
                    if (!snaps.empty() && !changed) st_set(snaps.back().st, r, ci);
                }
            }
            if (changed || snaps.empty()) snaps.push_back({state, T[k].i, T[k].i, 1});
            else { snaps.back().t1 = T[k].i; snaps.back().n++; }
        }
        for (int k = (int)snaps.size() - 2; k >= 0; k--)
            for (auto &rc : snaps[k + 1].st) if (st_get(snaps[k].st, rc.first) < 0) snaps[k].st.push_back(rc);
        std::vector<Snap> good;
        for (auto &s : snaps) if (s.n >= minRow) good.push_back(s);
        if (good.empty() && !snaps.empty()) {
            size_t b = 0; for (size_t k = 1; k < snaps.size(); k++) if (snaps[k].n > snaps[b].n) b = k;
            good.push_back(snaps[b]);
        }
        R40 hdr; hdr.fill(32);
        if (reps.count(0) && !reps[0].empty()) {
            auto &cl = reps[0]; size_t b = 0;
            for (size_t k = 1; k < cl.size(); k++) if (cl[k].mem.size() > cl[b].mem.size()) b = k;
            hdr = vote(cl[b].mem);
        }
        std::vector<Version> out;
        std::map<std::vector<std::pair<int, int>>, size_t> seen;
        for (auto &s : good) {
            auto key = s.st; std::sort(key.begin(), key.end());
            auto it = seen.find(key);
            if (it != seen.end()) { out[it->second].n += s.n; continue; }
            Version v; v.t = round(s.t0 / 650.0 * 10) / 10; v.n = s.n;
            Row h; std::copy(hdr.begin(), hdr.end(), h.begin()); v.rows[0] = h;
            for (auto &rc : s.st) {
                R40 r = vote(reps[rc.first][rc.second].mem);
                Row rr; std::copy(r.begin(), r.end(), rr.begin());
                v.rows[rc.first] = rr; v.c[rc.first] = (int)reps[rc.first][rc.second].mem.size();
            }
            seen[key] = out.size(); out.push_back(v);
        }
        return out;
    };
    // a row that came in one transmission only (597/0002: a result added while the page was being recorded): taken
    // when it has no wrong byte and stands between rows of its transmission that are the subpage's own - the rows of
    // another page (a lost header) only come after them
    auto add_late_rows = [](const std::vector<TT> &T, Version &v) {
        auto same = [&](const std::pair<int, R40> &rb) {
            auto it = v.rows.find(rb.first);
            if (it == v.rows.end()) return -1;
            int d = 0; for (int k = 0; k < 40; k++) d += (rb.second[k] & 0x7F) != (it->second[k] & 0x7F);
            return d <= 4 ? 1 : 0;
        };
        std::map<int, Row> add;
        for (auto &t : T) {
            if (t.rows->empty() || t.rows->front().first != 0) continue;
            int agree = 0; bool other = false;
            for (auto &rb : *t.rows) if (rb.first > 0) { int s = same(rb); agree += s == 1; other |= s == 0; }
            if (agree < 5 || other) continue;
            for (size_t k = 1; k + 1 < t.rows->size(); k++) {
                auto &rb = (*t.rows)[k];
                if (rb.first < 1 || rb.first > 23 || v.rows.count(rb.first) || !informative(rb.second)) continue;
                bool good = true; for (u8 c : rb.second) good &= odd_parity(c) != 0;
                bool before = false, after = false;
                for (size_t j = 0; j < k; j++) before |= (*t.rows)[j].first > 0 && same((*t.rows)[j]) == 1;
                for (size_t j = k + 1; j < t.rows->size(); j++) after |= same((*t.rows)[j]) == 1;
                if (!good || !before || !after) continue;
                Row r; for (int c = 0; c < 40; c++) r[c] = rb.second[c] & 0x7F;
                add[rb.first] = r;   // the latest
            }
        }
        for (auto &kv : add) { v.rows[kv.first] = kv.second; v.c[kv.first] = 1; }
    };
    // rows that other subpages have and this one never came with: how often a row comes where it is sent says how
    // likely it is to be lost in all transmissions of this one. Under 1% it is not sent here, and merge_pages must not
    // fill it (Channel 4 2002, 693: a line of 0003 was put on 0001 and 0002, each received nine times without it).
    // Only transmissions with rows before and after it count, and only a recording with few errors: a tape loses whole
    // pieces at once (SVT 326/2307 came as headers alone, and its rows are rightly those of 2306)
    // An assembled stream (clean.t42: one copy of everything, not one wrong byte) has lost nothing: what it does not
    // have is not sent, and there is no second copy to tell it by (Clean put 620 such lines on 113 pages)
    bool fewErrors = false, nothingLost = false;
    {
        long bytes = 0, bad = 0;
        for (auto &p : st) {
            int a = H(p[0]), b = H(p[1]);
            if (a < 0 || b < 0) { bad += 40; bytes += 40; continue; }   // as clean_stream: a tape has many of them
            int row = (a >> 3) | (b << 1);
            if (row < 1 || row > 24) continue;
            for (int k = 2; k < 42; k++) { bytes++; bad += !odd_parity(p[k]); }
        }
        fewErrors = bad * 100 < bytes * 3;
        nothingLost = o.sparse && bytes && !bad;
    }
    auto mark_not_sent = [&](const std::map<std::string, std::vector<TT>> &by, std::vector<Version> &out, size_t from) {
        if (!fewErrors || by.size() < 2) return;
        std::map<std::string, std::map<int, int>> got, could;   // subcode -> row -> transmissions with it; that went past it
        std::map<std::string, std::set<int>> any;
        for (auto &sb : by)
            for (auto &t : sb.second) {
                std::set<int> rs; for (auto &rb : *t.rows) if (rb.first > 0) rs.insert(rb.first);
                any[sb.first].insert(rs.begin(), rs.end());
                if (rs.empty() || t.rows->front().first != 0) continue;
                for (int r = *rs.begin() + 1; r < *rs.rbegin(); r++) { could[sb.first][r]++; got[sb.first][r] += (int)rs.count(r); }
            }
        for (size_t k = from; k < out.size(); k++) {
            Version &v = out[k];
            for (int r = 1; r <= 24; r++) {
                if (any[v.s].count(r)) continue;
                if (nothingLost) { v.notSent.insert(r); continue; }
                if (!could[v.s].count(r)) continue;
                int sent = 0, all = 0;
                for (auto &g : got) { auto it = g.second.find(r); if (it != g.second.end() && it->second) { sent += it->second; all += could[g.first][r]; } }
                if (all && pow(1 - (sent + 1.0) / (all + 2.0), could[v.s][r]) < 0.01) v.notSent.insert(r);
            }
        }
    };
    PagesBuild res;
    std::map<int, int> nsub;
    auto build_page = [&](const std::vector<Tx> &received, std::vector<Version> &out) {
        const std::vector<Tx> src = mend_subs(received);
        const size_t from = out.size();
        std::map<std::string, std::vector<TT>> by;
        std::set<std::string> carousel = carousel_subs(src);
        for (auto &t : assign_subs(src, carousel)) by[t.sub].push_back(t);
        for (auto &sb : by) {
            bool rare = (int)sb.second.size() < MIN_TX && carousel.count(sb.first);
            if ((int)sb.second.size() < MIN_TX && by.size() > 1 && !rare) continue;
            auto snaps = build(sb.second, rare ? 1 : MIN_ROW);
            // a subpage of a carousel whose every transmission has another text: no row came twice, only the header was left
            if (!rare && carousel.count(sb.first) &&
                std::none_of(snaps.begin(), snaps.end(), [](const Version &v) { return v.rows.size() > (v.rows.count(0) ? 1u : 0u); }))
                snaps = build(sb.second, 1);
            if (snaps.size() == 1 && carousel.count(sb.first)) add_late_rows(sb.second, snaps[0]);
            for (auto &s : snaps) { s.s = sb.first; s.byOrder = rare; }
            out.insert(out.end(), snaps.begin(), snaps.end());
        }
        mark_not_sent(by, out, from);
    };
    for (auto &kv : tx) {
        if ((int)kv.second.size() < MIN_TX) continue;
        std::vector<Version> out;
        // карусель, которая нумерует себя в шапке («100 ТхТ-ТЕКСТ 04/20»): счётчик важнее субкода — иначе
        // редкие подкоды отбрасываются как шум от ленты, а подстраницы под одним 0000 сливаются в одну
        bool byCounter = false;
        {
            std::map<int, std::vector<const Tx *>> byCtr;
            std::map<int, int> mmOf, mmCnt;
            for (auto &t : kv.second) {
                if (!t.rows || t.rows->empty() || t.rows->front().first != 0) continue;
                int mm = 0, c = header_counter(*t.rows, mm);
                if (c >= 0) { byCtr[c].push_back(&t); mmOf[c] = mm; mmCnt[mm]++; }
            }
            int bestMM = 0; long bn = 0;
            for (auto &x : mmCnt) if (x.second > bn) { bn = x.second; bestMM = x.first; }
            int gn = 0; for (auto &x : byCtr) if (mmOf[x.first] == bestMM) gn++;
            if (bestMM && gn >= 2 && bn >= 3) {
                byCounter = true;
                std::set<long> used;
                // transmissions under one number that carry different texts (1tv.vbi 101 "01/01": the right column
                // turns through several texts, each sent once or twice): a row two of them carry more than 12
                // characters apart, in two rows at least, is no tape damage - the number is built as a page of its own
                // (rotation or snapshots below), not voted row by row into one mix of the texts
                auto differ = [&](const std::vector<const Tx *> &ts) {
                    auto mosaic = [](const R40 &r) { for (u8 c : r) if ((c & 0x7F) >= 0x10 && (c & 0x7F) <= 0x17) return true; return false; };
                    std::map<int, std::vector<const R40 *>> by;
                    for (auto *t : ts) for (auto &rb : *t->rows) if (rb.first >= 1 && rb.first <= 23 && informative(rb.second) && !mosaic(rb.second)) by[rb.first].push_back(&rb.second);
                    int rows = 0;
                    for (auto &kv2 : by) {
                        bool d = false;
                        for (size_t a = 0; a < kv2.second.size() && !d; a++)
                            for (size_t b = a + 1; b < kv2.second.size() && !d; b++) d = dist(*kv2.second[a], *kv2.second[b]) > 12;
                        rows += d;
                    }
                    return rows >= 2;
                };
                for (auto &x : byCtr) {
                    if (mmOf[x.first] != bestMM) continue;
                    if (x.second.size() >= 2 && differ(x.second)) {
                        std::vector<TT> T;
                        for (auto *t : x.second) { used.insert(t->i); T.push_back({t->i, t->rows, t->has_sub ? t->sub : "0000"}); }
                        std::stable_sort(T.begin(), T.end(), [](const TT &a, const TT &b) { return a.i < b.i; });
                        auto vs = build(T, MIN_ROW);
                        for (auto &v : vs) { v.s = T[0].sub; out.push_back(v); }
                        continue;
                    }
                    Version v; v.t = x.second[0]->i; v.n = (int)x.second.size();
                    std::map<int, std::vector<const R40 *>> mem;
                    for (auto *t : x.second) { used.insert(t->i); for (auto &rb : *t->rows) mem[rb.first].push_back(&rb.second); }
                    for (auto &m : mem) {
                        if (m.first < 0 || m.first > 24) continue;
                        v.rows[m.first] = vote(m.second);
                        v.c[m.first] = (int)m.second.size();
                    }
                    v.s = x.second[0]->has_sub ? x.second[0]->sub : "0000";
                    out.push_back(v);
                }
                std::vector<Tx> rest;
                for (auto &t : kv.second) if (!used.count(t.i)) rest.push_back(t);
                if (!rest.empty()) build_page(rest, out);
            }
        }
        if (!byCounter) build_page(kv.second, out);
        if (!out.empty()) {
            std::set<std::string> ss; for (auto &v : out) ss.insert(v.s);
            nsub[std::min((int)ss.size(), 5)]++;
            res[kv.first] = out;
        }
    }
    // чужие ряды
    struct Occ { int c; std::string pid; Version *sn; };
    std::map<std::pair<int, Row>, std::vector<Occ>> occ;
    for (auto &kv : res)
        for (auto &sn : kv.second)
            for (auto &rb : sn.rows)
                if (content_row(rb.first) && informative(rb.second)) {
                    auto c = sn.c.find(rb.first);
                    occ[{rb.first, rb.second}].push_back({c == sn.c.end() ? 0 : c->second, kv.first, &sn});
                }
    int dropped = 0;
    for (auto &kv : occ) {
        auto &L = kv.second;
        int best = 0; for (auto &e : L) best = std::max(best, e.c);
        std::set<std::string> bestp, allp;
        for (auto &e : L) { allp.insert(e.pid); if (e.c == best) bestp.insert(e.pid); }
        if (allp.size() < 2) continue;
        for (auto &e : L)
            if (!bestp.count(e.pid) && e.c * 3 <= best) { e.sn->rows.erase(kv.first.first); e.sn->c.erase(kv.first.first); dropped++; }
    }
    pr.log(fmt("foreign rows removed: %d", dropped));
    std::map<int, int> nv;
    for (auto &kv : res) nv[std::min((int)kv.second.size(), 5)]++;
    std::string a, b;
    for (auto &x : nv) a += fmt("%s%d: %d", a.empty() ? "" : ", ", x.first, x.second);
    for (auto &x : nsub) b += fmt("%s%d: %d", b.empty() ? "" : ", ", x.first, x.second);
    pr.log(fmt("%zu pages; versions per page: {%s} ; subpages: {%s}", res.size(), a.c_str(), b.c_str()));
    return res;
}

// ---------------------------------------------------------------- объединение сборок (merge)
PagesBuild merge_pages(const PagesBuild &good, const PagesBuild &full, const Json &extras, Progress &pr) {
    const Json *clk = extras["_meta"].find("clock");
    auto set_clock = [&](Row h, double t) {
        if (!clk || !clk->is_arr() || clk->size() < 2) return h;
        long s = lround(clk->a[0].num() + clk->a[1].num() * t);
        std::string txt = fmt("%02ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
        if (h[34] == ':' && h[37] == ':') for (int k = 0; k < 8; k++) h[32 + k] = (u8)txt[k];
        return h;
    };
    PagesBuild out; long filled = 0, shared_filled = 0;
    std::set<std::string> pids;
    for (auto &kv : good) pids.insert(kv.first);
    for (auto &kv : full) pids.insert(kv.first);
    for (auto &pid : pids) {
        std::vector<Version> G = good.count(pid) ? good.at(pid) : std::vector<Version>();
        const std::vector<Version> F = full.count(pid) ? full.at(pid) : std::vector<Version>();
        std::set<std::string> gs; for (auto &s : G) gs.insert(s.s);
        for (auto &s : F) if (!gs.count(s.s)) { Version v; v.t = s.t; v.n = s.n; v.s = s.s; v.notSent = s.notSent; G.push_back(v); }
        std::set<int> shared;
        std::set<std::string> subs; for (auto &x : G) subs.insert(x.s);
        if (subs.size() > 1) {
            std::map<int, std::vector<const Row *>> byrow;
            // on a page with subpages taken by their place in the carousel, half of the subpages must have the row: one
            // that a single subpage sends is its own (Channel 4 2002, 443: an advertisement of 2 subpages was put on
            // the other 24). Elsewhere the subcode may be the time (2303 .. 2309) of one page, its lost rows filled
            bool byOrder = false;
            for (const std::vector<Version> *L : {(const std::vector<Version> *)&G, &F}) for (auto &x : *L) byOrder |= x.byOrder;
            std::map<int, std::set<std::string>> holders;
            for (const std::vector<Version> *L : {(const std::vector<Version> *)&G, &F}) for (auto &x : *L) for (auto &rb : x.rows) holders[rb.first].insert(x.s);
            for (const std::vector<Version> *L : {(const std::vector<Version> *)&G, &F}) for (auto &x : *L) for (auto &rb : x.rows) byrow[rb.first].push_back(&rb.second);
            for (auto &kv : byrow) {
                if (kv.first == 0 || (byOrder && holders[kv.first].size() * 2 < subs.size())) continue;
                auto &L = kv.second; size_t bi = 0; int bc = -1;
                for (size_t i = 0; i < L.size(); i++) {
                    int c = 0; for (auto *b : L) c += (*b == *L[i]);
                    if (c > bc) { bc = c; bi = i; }
                }
                bool all = true;
                for (auto *b : L) { int d = 0; for (int k = 0; k < 40; k++) d += (*b)[k] != (*L[bi])[k]; if (d > 3) { all = false; break; } }
                if (all) shared.insert(kv.first);
            }
        }
        std::vector<Version> res;
        for (auto &s : G) {
            Version v = s;
            const Version *f = nullptr;
            // a page of a rotation under one subcode: the full snapshots of that subcode hold the other pages' rows
            // (Саратов 100: the graphic page sends no row 12 and got the one of the page before)
            if (s.rot < 0 || s.rows.size() < 4) for (auto &x : F) if (x.s == s.s && (!f || fabs(x.t - s.t) < fabs(f->t - s.t))) f = &x;
            if (f) for (auto &rb : f->rows) if (!v.rows.count(rb.first)) {
                v.rows[rb.first] = rb.second; auto c = f->c.find(rb.first); v.c[rb.first] = c == f->c.end() ? 1 : c->second; filled++;
            }
            for (int r : shared) {
                if (v.rows.count(r) || v.notSent.count(r)) continue;
                const Version *src = nullptr;
                for (const std::vector<Version> *L : {(const std::vector<Version> *)&G, &F}) for (auto &x : *L) if (x.rows.count(r) && (!src || fabs(x.t - s.t) < fabs(src->t - s.t))) src = &x;
                if (src) { v.rows[r] = src->rows.at(r); auto c = src->c.find(r); v.c[r] = c == src->c.end() ? 1 : c->second; filled++; shared_filled++; }
            }
            if (v.rows.count(0)) v.rows[0] = set_clock(v.rows[0], s.t);
            res.push_back(v);
        }
        std::stable_sort(res.begin(), res.end(), [](const Version &a, const Version &b) { return a.s != b.s ? a.s < b.s : a.t < b.t; });
        out[pid] = res;
    }
    long tot = 0; for (auto &kv : out) for (auto &s : kv.second) tot += (long)s.rows.size();
    pr.log(fmt("%zu pages; rows filled in %ld (%.0f%%), of which shared between subpages %ld", out.size(), filled, tot ? 100.0 * filled / tot : 0.0, shared_filled));
    return out;
}

// ---------------------------------------------------------------- карта качества ленты (quality)
Json quality_map(const std::string &vbi, const std::vector<Packet42> &st, const LineMap &lp, int lpf, const Json &extras, Progress &pr) {
    const int SPL = 2048, FPM = 25 * 60;
    MappedFile mf(vbi);
    long nfr = (long)(mf.size() / ((uint64_t)lpf * SPL));
    nfr = std::min<long>(nfr, lp.frames);
    const u8 *v = mf.data();
    auto line_sig = [&](long f, int l) {
        const u8 *y = v + ((uint64_t)f * lpf + l) * SPL;
        auto seg_std = [&](int a, int n) {
            double s = 0, s2 = 0;
            for (int k = a; k < a + n; k++) { s += y[k]; s2 += (double)y[k] * y[k]; }
            double m = s / n; return sqrt(std::max(0.0, s2 / n - m * m));
        };
        return seg_std(0, SPL) > 20 || seg_std(100, 1800) > 10;
    };
    std::vector<int> DATA;
    {
        long step = std::max(1L, nfr / 300); std::vector<int> cnt(lpf, 0); int ns = 0;
        for (long f = 0; f < nfr; f += step) { ns++; for (int l = 0; l < lpf; l++) cnt[l] += line_sig(f, l); }
        for (int l = 0; l < lpf; l++) if (ns && cnt[l] > 0.02 * ns) DATA.push_back(l);
        if (DATA.empty()) for (int l = 0; l < lpf; l++) DATA.push_back(l);
    }
    std::vector<std::array<u8, 40>> badb(st.size());
    for (size_t i = 0; i < st.size(); i++) for (int k = 0; k < 40; k++) badb[i][k] = !odd_parity(st[i][2 + k]);
    const Json *clk = extras["_meta"].find("clock");
    Json rows = Json::array();
    for (long m0 = 0; m0 < nfr; m0 += FPM) {
        long m1 = std::min(nfr, m0 + FPM);
        long got = 0, exp = 0, unread = 0, nbad = 0, nby = 0; long kmin = LONG_MAX, kmax = -1;
        for (long f = m0; f < m1; f++) {
            for (int l : DATA) {
                bool sig = line_sig(f, l), g = lp.at(f, l) >= 0;
                got += g; exp += (sig || g); unread += (sig && !g);
            }
            for (int l = 0; l < lpf; l++) {
                int32_t k = lp.at(f, l);
                if (k < 0 || k >= (int32_t)st.size()) continue;
                for (int q = 0; q < 40; q++) nbad += badb[k][q];
                nby += 40; kmin = std::min<long>(kmin, k); kmax = std::max<long>(kmax, k);
            }
            if ((f - m0) % 300 == 0) pr.progress(f, nfr);
        }
        Json r = Json::object();
        r["minute"] = (int)(m0 / FPM); r["from_s"] = round(m0 / 25.0 * 10) / 10; r["to_s"] = round(m1 / 25.0 * 10) / 10;
        r["received"] = round(10000.0 * got / std::max(1L, exp)) / 100;
        r["unreadable"] = round(10000.0 * unread / std::max(1L, exp)) / 100;
        r["parity"] = nby ? Json(round(100000.0 * nbad / nby) / 1000) : Json();
        if (clk && clk->size() >= 2 && kmax >= 0) {
            double a = clk->a[0].num(), b = clk->a[1].num();
            r["air"] = hms(a + b * kmin / 650.0) + "\xE2\x80\x93" + hms(a + b * kmax / 650.0);
        }
        pr.log(fmt("min %2d (%s): received %5.1f%%  unreadable %4.1f%%  errors %.3f%%", (int)(m0 / FPM), r.get_str("air").c_str(),
                   r["received"].num(), r["unreadable"].num(), r["parity"].num()));
        rows.push(r);
    }
    Json q = Json::object();
    q["stream"] = "stream.t42"; q["minutes"] = rows;
    return q;
}

// ---------------------------------------------------------------- проект
static std::pair<bool, std::pair<double, double>> field_skipping(const std::vector<Packet42> &st, const LineMap &lp, int lpf) {
    int half = lpf / 2;
    std::map<int, std::pair<int, std::pair<int, int>>> last;   // mag -> (row, (frame, half))
    long cnt[2][2] = {{0, 0}, {0, 0}};                            // in, edge
    for (int f = 0; f < lp.frames; f++)
        for (int l = 0; l < lpf; l++) {
            int32_t k = lp.at(f, l);
            if (k < 0 || k >= (int32_t)st.size()) continue;
            int a = H(st[k][0]), b = H(st[k][1]);
            if (a < 0 || b < 0) continue;
            int m = a & 7, r = (a >> 3) | (b << 1);
            if (r > 24) continue;
            auto fh = std::make_pair(f, l / half);
            auto it = last.find(m);
            if (it != last.end() && r != 0) {
                int pr = it->second.first; int kind = it->second.second == fh ? 0 : 1;
                cnt[kind][0]++;
                cnt[kind][1] += (r != pr + 1 && pr != 0) || (pr == 0 && r > 3);
            }
            last[m] = {r, fh};
        }
    double rin = cnt[0][0] ? (double)cnt[0][1] / cnt[0][0] : 0, redge = cnt[1][0] ? (double)cnt[1][1] / cnt[1][0] : 0;
    return {redge > 2 * std::max(rin, 0.01), {rin, redge}};
}

// A row between rows a and a+2 of its magazine that came with another number is row a+1: the byte repair
// re-decides a damaged address among the code words and may pick a wrong one (Партнер-Телетекст 1999:
// 12, 5, 14), and the page would end there
static long mend_rows(std::vector<Packet42> &st) {
    std::map<int, std::vector<std::pair<long, int>>> seq;   // mag -> (packet, row)
    for (long i = 0; i < (long)st.size(); i++) {
        int a = H(st[i][0]), b = H(st[i][1]);
        if (a < 0 || b < 0) continue;
        int row = (a >> 3) | (b << 1);
        if (row <= 24) seq[a & 7].push_back({i, row});
    }
    long n = 0;
    for (auto &kv : seq) {
        auto &v = kv.second;
        for (size_t k = 1; k + 1 < v.size(); k++) {
            int a = v[k - 1].second, r = v[k].second;
            if (r == 0 || a >= 23 || v[k + 1].second != a + 2 || r == a + 1 || v[k + 1].first - v[k - 1].first > 6) continue;
            int row = a + 1;
            st[v[k].first][0] = ham::enc[kv.first | (row & 1) << 3];
            st[v[k].first][1] = ham::enc[row >> 1];
            v[k].second = row; n++;
        }
    }
    return n;
}

static bool sparse_stream(const std::vector<Packet42> &st) {
    std::map<std::tuple<int, int, int>, int> cnt;
    for (auto &p : st) {
        int a = H(p[0]), b = H(p[1]);
        if (a < 0 || b < 0 || ((a >> 3) | (b << 1)) != 0) continue;
        cnt[{a & 7, p[2], p[3]}]++;
    }
    if (cnt.empty()) return false;
    std::vector<double> v; for (auto &kv : cnt) v.push_back(kv.second);
    return median(v) < 6;
}
static long headers(const std::vector<Packet42> &st) {
    long n = 0;
    for (auto &p : st) { int a = H(p[0]), b = H(p[1]); if (a >= 0 && b >= 0 && ((a >> 3) | (b << 1)) == 0) n++; }
    return n;
}

void build_project(const std::string &t42_in, const std::string &out, const std::string &lines_npy, int lpf,
                   const std::string &vbi, Progress &pr) {
    std::string T42 = abspath(t42_in), SOURCE = T42;
    make_dirs(out);
    uint64_t sz = file_size(T42);
    if (ends_with_i(T42, ".t34") || (sz % 42 && !(sz % 34))) {
        pr.step("converting .t34 (525 lines, 32 characters per row) to .t42");
        std::string conv = path_join(out, "stream.t42");
        pr.log(fmt("packets %d", t34_to_t42(T42, conv, pr)));
        T42 = conv;
    }
    auto st = read_t42(T42);
    if (long m = mend_rows(st)) pr.log(fmt("row numbers mended between their neighbours: %ld", m));
    pr.step("service data: keys, flags, clock");
    Json ex = extract_extras(st, pr);
    save_json(path_join(out, "extras.json"), ex, 0);
    bool skip = false; Json rate;
    LineMap lp;
    if (!lines_npy.empty()) {
        lp = load_npy_i32(lines_npy);
        pr.step("checking for skipped fields");
        auto fsk = field_skipping(st, lp, lpf);
        skip = fsk.first;
        rate = Json::object(); rate["in"] = fsk.second.first; rate["edge"] = fsk.second.second;
        pr.log(fmt("row breaks: within a field %.1f%%, at boundaries %.1f%% -> %s", fsk.second.first * 100, fsk.second.second * 100,
                   skip ? "fields are skipped, building field-aware" : "continuous recording"));
    }
    if (headers(st) < 3) throw std::runtime_error("The stream has almost no page headers \xE2\x80\x94 there is nothing to build pages from.");
    bool sparse = sparse_stream(st);
    pr.step(std::string("building pages") + (sparse ? " (pages repeat rarely \xE2\x80\x94 a cleaned stream or a short recording: each page is taken from its first copy)" : ""));
    ExportOpts fo; fo.field_reset = false; fo.sparse = sparse;
    PagesBuild full = export_pages(st, fo, pr);
    PagesBuild good = full;
    if (skip) {
        ExportOpts go; go.sparse = sparse; go.lines = &lp; go.field = lpf / 2;
        good = export_pages(st, go, pr);
    }
    PagesBuild merged = merge_pages(good, full, ex, pr);
    // the field-aware build, when it holds less than half the rows of its pages: the rest was filled in from the
    // snapshots of other transmissions, so one page showed rows of two or three versions over each other. A
    // capture card whose VBI window misses lines (SAA7231: 1tv.vbi, 5tv, ostankino - rows break at the field
    // boundaries though no field is skipped) gave 69-95% filled rows; the plain build reads these pages as live does
    if (skip) {
        auto rows = [](const PagesBuild &b) { long n = 0; for (auto &kv : b) for (auto &v : kv.second) n += (long)v.rows.size(); return n; };
        long all = rows(merged), own = rows(good);
        if (all > 0 && 2 * (all - own) > all) {
            pr.log(fmt("the field-aware build holds %ld of %ld rows: the pages are built without it", own, all));
            merged = merge_pages(full, full, ex, pr);
        }
    }
    save_json(path_join(out, "pages.json"), build_to_json(merged));
    if (!vbi.empty() && !lp.empty()) {
        pr.step("tape quality map");
        save_json(path_join(out, "quality.json"), quality_map(vbi, st, lp, lpf, ex, pr), 1);
    }
    Json old = load_json(path_join(out, "project.json"), Json::object());
    std::string charset = old.get_str("charset");
    const Json &em = ex["_meta"];
    if (charset.empty()) charset = em.get_str("g0");
    if (charset.empty()) {
        std::vector<const u8 *> rows;
        for (auto &kv : merged) if (!kv.second.empty()) for (auto &rb : kv.second[0].rows) if (rb.first != 0) rows.push_back(rb.second.data());
        charset = guess_charset(rows, (int)em.get_num("national", 0));
        std::string name = charset;
        for (auto &cn : CHARSET_NAMES) if (cn.first == charset) name = cn.second;
        pr.log("character set: " + name + " (guessed from the text; change it in the \xE2\x80\x9C" "Character set\xE2\x80\x9D menu)");
    }
    Json pj = Json::object();
    pj["source"] = abspath(!vbi.empty() ? vbi : SOURCE);
    pj["stream"] = T42;
    pj["lines"] = lines_npy.empty() ? Json() : Json(abspath(lines_npy));
    pj["field_skipping"] = skip;
    pj["break_rates"] = rate;
    pj["charset"] = charset;
    if (lpf != 32) pj["lpf"] = lpf;
    pj["pages_build"] = 3;   // 3: support broadcasts that send page rows in descending order
    save_json(path_join(out, "project.json"), pj, 1);
    pr.step("done");
}

// ---------------------------------------------------------------- субтитры
std::vector<std::pair<std::string, int>> subtitle_pages(const std::string &t42) {
    auto st = read_t42(t42);
    std::map<std::string, int> res;
    for (auto &p : st) {
        int a = ham::fix[p[0]], b = ham::fix[p[1]];
        if (a < 0 || b < 0 || ((a >> 3) | (b << 1))) continue;
        int h[6]; for (int i = 0; i < 6; i++) h[i] = ham::fix[p[2 + i]];
        if (h[0] < 0 || h[1] < 0 || h[5] < 0 || !(h[5] & 8)) continue;
        int pn = h[0] | (h[1] << 4);
        if (pn == 0xFF || (pn & 0xF) > 9 || (pn >> 4) > 9) continue;
        res[fmt("%d%02X", (a & 7) ? (a & 7) : 8, pn)]++;
    }
    std::vector<std::pair<std::string, int>> v(res.begin(), res.end());
    std::stable_sort(v.begin(), v.end(), [](auto &x, auto &y) { return x.second > y.second; });
    return v;
}

std::vector<double> packet_times(size_t n, const std::string &lines, const std::string &vbi, int lpf, const Json *clock) {
    std::vector<double> t(n, NAN);
    if (!lines.empty() && exists(lines)) {
        LineMap lp = load_npy_i32(lines);
        std::vector<long long> frame(lp.frames);
        for (int f = 0; f < lp.frames; f++) frame[f] = f;
        if (!vbi.empty() && exists(vbi)) {
            MappedFile mf(vbi);
            long N = (long)(mf.size() / ((uint64_t)lpf * 2048));
            if (N == lp.frames && N > 1) {
                std::vector<long long> cnt(N);
                for (long f = 0; f < N; f++) { uint32_t c; memcpy(&c, mf.data() + (uint64_t)(f + 1) * lpf * 2048 - 4, 4); cnt[f] = c; }
                long ok = 0; std::vector<double> d;
                for (long f = 1; f < N; f++) { d.push_back((double)(cnt[f] - cnt[f - 1])); ok += cnt[f] - cnt[f - 1] >= 1; }
                if (ok > 0.99 * (N - 1) && median(d) == 1) for (long f = 0; f < N; f++) frame[f] = cnt[f] - cnt[0];
            }
        }
        for (int f = 0; f < lp.frames; f++)
            for (int l = 0; l < lp.lpf; l++) {
                int32_t k = lp.at(f, l);
                if (k >= 0 && (size_t)k < n) t[k] = (frame[f] * 2 + (l >= lpf / 2)) / 50.0;
            }
        double last = 0;
        for (size_t i = 0; i < n; i++) { if (std::isnan(t[i])) t[i] = last; else last = t[i]; }
        return t;
    }
    double b = (clock && clock->size() >= 2) ? clock->a[1].num() : 1.0;
    for (size_t i = 0; i < n; i++) t[i] = i / 650.0 * b;
    return t;
}

static std::string page_text_sub(const std::map<int, Row> &rows, const Charset &t, const Charset *t2, bool boxed_only) {
    Rows rr; for (auto &kv : rows) if (kv.first >= 1) rr[kv.first] = kv.second;
    auto cs = level1_cells(rr, t, t2, nullptr);
    std::map<int, std::map<int, std::string>> grid;
    for (auto &c : cs) {
        if (c.mosaic || c.conceal || (boxed_only && !c.box)) continue;
        std::string ch = c.text.empty() ? " " : c.text;
        if (!strip(ch).empty()) grid[c.r][c.c] = ch;
    }
    std::vector<std::string> out;
    for (auto &kv : grid) {
        std::string s; bool sp = true;
        for (int col = 0; col < 40; col++) {
            auto it = kv.second.find(col);
            if (it != kv.second.end()) { s += it->second; sp = false; }
            else if (!sp) { s += ' '; sp = true; }
        }
        s = rstrip(s);
        if (!s.empty()) out.push_back(s);
    }
    std::string r;
    for (size_t i = 0; i < out.size(); i++) r += (i ? "\n" : "") + out[i];
    return r;
}

std::vector<Cue> subtitle_cues(const std::string &t42, const std::string &page, const std::vector<double> &times,
                               const std::string &charset, const std::string &charset2) {
    auto st = read_t42(t42);
    size_t n = st.size();
    int want_m = (page[0] - '0') % 8, want_p = (int)strtol(page.substr(1).c_str(), nullptr, 16);
    const Charset *t2 = charset2.empty() ? nullptr : &charset_table(charset2, 0);
    struct Pg { int p; bool c4, c5, c6; int nat; std::map<int, Row> rows; double last; };
    std::map<int, Pg> opened;
    std::vector<Cue> out; bool has_cur = false; Cue cur{};
    auto clear = [&](double at) { if (has_cur && at > cur.a) out.push_back({cur.a, at, cur.text}); has_cur = false; };
    auto completed = [&](Pg &pg) {
        if (!pg.c6) { clear(pg.last); return; }
        std::string txt = page_text_sub(pg.rows, charset_table(charset, pg.nat), t2, pg.c5 || pg.c6);
        if (has_cur && cur.text == txt) return;
        clear(pg.last);
        if (!txt.empty()) { cur = {pg.last, 0, txt}; has_cur = true; }
    };
    auto terminate = [&](int m) {
        auto it = opened.find(m);
        if (it == opened.end()) return;
        Pg pg = it->second; opened.erase(it);
        if (pg.p == want_p && m == want_m) completed(pg);
    };
    for (size_t i = 0; i < n; i++) {
        const u8 *p = st[i].data();
        int a = ham::fix[p[0]], b = ham::fix[p[1]];
        if (a < 0 || b < 0) continue;
        int m = a & 7, row = (a >> 3) | (b << 1); double tm = times[i];
        if (row == 0) {
            int h[8]; for (int k = 0; k < 8; k++) h[k] = ham::fix[p[2 + k]];
            if (h[0] < 0 || h[1] < 0) continue;
            int pn = h[0] | (h[1] << 4);
            bool c4 = h[3] >= 0 && (h[3] & 8), c5 = h[5] >= 0 && (h[5] & 4), c6 = h[5] >= 0 && (h[5] & 8), serial = h[7] >= 0 && (h[7] & 1);
            if (serial) { std::vector<int> ms; for (auto &kv : opened) ms.push_back(kv.first); for (int mm : ms) terminate(mm); }
            else terminate(m);
            if (m == want_m && pn == want_p && (c4 || !c6)) clear(tm);
            if (pn == 0xFF) continue;
            opened[m] = {pn, c4, c5, c6, national_of(h[7] >= 0 ? h[7] : 0), {}, tm};
        } else if (row <= 24 && opened.count(m)) {
            Pg &pg = opened[m]; pg.last = tm;
            Row r; for (int k = 0; k < 40; k++) r[k] = odd_parity(p[2 + k]) ? (p[2 + k] & 0x7F) : 0x20;
            pg.rows[row] = r;
        }
    }
    std::vector<int> ms; for (auto &kv : opened) ms.push_back(kv.first);
    for (int m : ms) terminate(m);
    clear(n ? times[n - 1] : 0.0);
    std::vector<Cue> res;
    for (auto &c : out) if (c.b > c.a) res.push_back(c);
    return res;
}

static std::string srt_time(double s) {
    long long ms = llround(s * 1000);
    return fmt("%02lld:%02lld:%02lld,%03lld", ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000);
}
std::string to_srt(const std::vector<Cue> &cs) {
    std::string out;
    for (size_t i = 0; i < cs.size(); i++)
        out += fmt("%zu\n", i + 1) + srt_time(cs[i].a) + " --> " + srt_time(cs[i].b) + "\n" + cs[i].text + "\n\n";
    return out;
}
