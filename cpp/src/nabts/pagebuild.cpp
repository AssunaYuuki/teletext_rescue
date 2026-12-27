#include "pagebuild.h"
#include "../wst_row_order.h"
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <fstream>
#include <numeric>
#include <unordered_map>

// счётчик подстраницы в шапке: «NN/MM» в строке 0 (5-й канал: 100 — это «00/20»…«20/20», все под одним субкодом)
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
// a packet with how sure the reader was of each byte: 1 .. 31 as in mlse::Result::soft, 0 where that is not known
struct Pk : Packet42 { std::array<u8, 42> sure{}; };
struct Sent34 { size_t at, n; int key; };   // the packets of one transmission in the stream, the header first
static std::vector<std::string> number_rotation(std::vector<Pk> &out, std::vector<int> &outKey, const std::vector<Sent34> &sent) {
    std::vector<std::string> notes;
    auto row_of = [](const Pk &q) { int a = H(q[0]), b = H(q[1]); return a < 0 || b < 0 ? -1 : (a >> 3) | (b << 1); };
    struct Copy { const Sent34 *s; std::map<int, const Pk *> rows; int text = 0, group = -1; };
    auto bad_of = [](const Pk &q) { int n = 0; for (int k = 2; k < 42; k++) n += !odd_parity(q[k]); return n; };
    auto text_of = [](const Pk &q) { int n = 0; for (int k = 2; k < 42; k++) n += odd_parity(q[k]) && (q[k] & 0x7F) > 0x20; return n; };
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
    std::map<const Sent34 *, std::vector<Pk>> put;       // what goes out in place of a transmission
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
            Pk h = out[c.s->at];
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
            std::map<int, Pk> page;
            for (auto *g : G)
                for (auto &r : g->rows) {
                    auto at = page.find(r.first);
                    if (at == page.end()) { page[r.first] = *r.second; continue; }
                    // of two copies: the one with the fewer errors, its wrong characters from the other, and of two
                    // different characters the one the reader was surer of
                    Pk a = at->second, b = *r.second;
                    if (bad_of(b) < bad_of(a)) std::swap(a, b);
                    for (int k = 2; k < 42; k++) {
                        const bool known = odd_parity(b[k]) && a.sure[k] && b.sure[k];
                        if (known && a[k] == b[k]) a.sure[k] = (u8)std::min(31, a.sure[k] + b.sure[k]);
                        else if (!odd_parity(a[k]) || (known && b.sure[k] > a.sure[k])) { a[k] = b[k]; a.sure[k] = b.sure[k]; }
                    }
                    at->second = a;
                }
            for (int n = 0; n < 3; n++) { p.push_back(h); for (auto &r : page) p.push_back(r.second); }
        }
        notes.push_back(fmt("page %d%02X: another text in nearly every transmission: %zu texts in %zu transmissions, numbered as subpages",
                            kv.first >> 8 ? kv.first >> 8 : 8, kv.first & 0xFF, groups.size(), whole));
    }
    if (put.empty()) return notes;
    std::vector<Pk> o2; std::vector<int> k2;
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

int t34_to_t42(const std::string &src, const std::string &dst, Progress &pr, const Bytes *sure, Bytes *sure42) {
    Bytes d = read_file(src);
    size_t n = d.size() / 34;
    if (sure && sure->size() != n * 32) sure = nullptr;
    static const u8 unsure[32] = {0};
    auto sure_of = [&](size_t i) { return sure ? &(*sure)[i * 32] : unsure; };   // of the bytes from the third on
    auto addr = [&](const u8 *p, int &m, int &r) {
        int a = H(p[0]), b = H(p[1]);
        if (a < 0 || b < 0) return false;
        m = a & 7; r = (a >> 3) | (b << 1); return true;
    };
    int hdr[8] = {0}, blk[8] = {0}, other[8] = {0};
    for (size_t i = 0; i < n; i++) {
        const u8 *p = &d[i * 34]; int m, r;
        if (!addr(p, m, r)) continue;
        if (r == 0 && H(p[2]) >= 0 && H(p[3]) >= 0 && ((H(p[3]) << 4) | H(p[2])) != 0xFF) hdr[m]++;
        else if (r == 1 || r == 4 || r == 8 || r == 12 || r == 16 || r == 20) blk[m]++;
        else other[m]++;
    }
    // a carrier magazine sends only rows 1, 4, 8 .. 20 (the last 8 characters of rows
    // 0-3, 4-7 .. 20-23 of magazine m-4); noise gives it a few stray headers and rows
    std::set<int> carrier;
    for (int m = 4; m < 8; m++) if (blk[m] >= 6 && blk[m] > 5 * (hdr[m] + other[m])) carrier.insert(m);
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
    struct Frag { int row, n; u8 text[10], sure[10]; };
    struct OpenPage {
        std::vector<Pk> rows;     // the header first
        std::vector<Frag> frags;
        int key = -1;                   // magazine and page number; -1: not read
        int last = 0;                   // the last row received
        bool restarted = false;         // rows began again without a header: another page, its header lost
    };
    std::vector<Pk> out;
    std::vector<int> outKey;            // >= 0: a row made of a Frag only, its page and row
    std::vector<Sent34> sent;           // transmissions of the split magazines
    std::set<int> received;             // page and row of every row received whole
    std::map<int, OpenPage> page;
    auto emit = [&](const Pk &q, int key) { out.push_back(q); outKey.push_back(key); };
    auto row_of = [&](const Pk &q) { int m, r; return addr(q.data(), m, r) ? r : -1; };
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
                Pk q; q.fill(0xA0);     // a space with wrong parity: not received
                q[0] = ham::enc[m | ((fr[f].row & 1) << 3)]; q[1] = ham::enc[fr[f].row >> 1];
                memcpy(&q[42 - fr[f].n], fr[f].text, fr[f].n);
                memcpy(&q.sure[42 - fr[f].n], fr[f].sure, fr[f].n);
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
    auto put_end = [&](OpenPage &pg, int row, const u8 *t, const u8 *ts, int len) {
        bool found = false;
        for (auto &pk : pg.rows) {
            if (row_of(pk) != row) continue;
            found = true;
            for (int k = 0; k < len; k++) {
                u8 c = t[k], &cur = pk[42 - len + k];
                if (odd_parity(c) && (cur == 0x20 || !odd_parity(cur))) { cur = c; pk.sure[42 - len + k] = ts[k]; }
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
            fr.sure[k] = ts[k];
        }
        if (bad <= 1 && text) pg.frags.push_back(fr);
    };
    int ext = 0;
    for (size_t i = 0; i < n; i++) {
        const u8 *p = &d[i * 34], *ps = sure_of(i); int m, r;
        if (dataHead[i]) continue;
        Pk q; q.fill(0x20); memcpy(q.data(), p, 34); memcpy(&q.sure[2], ps, 32);
        if (!addr(p, m, r)) {
            int a = ham::fix[p[0]], b = ham::fix[p[1]];   // the builder corrects one bit of the address
            if (a < 0 || b < 0 || !data.count(a & 7)) emit(q, -1);
            continue;
        }
        if (data.count(m)) continue;
        if (carrier.count(m)) {
            auto it = page.find(m & 3);
            if (it == page.end()) continue;
            for (int g = 0; g < 4; g++) put_end(it->second, r / 4 * 4 + g, p + 2 + 8 * g, ps + 8 * g, 8);
            ext++; continue;
        }
        if (split[m]) {
            if (r == 20 || r == 21) {
                auto it = page.find(m);
                if (it == page.end() || (r == 20 && blended[m])) continue;
                int first = r == 21 ? 18 : H(p[2]);
                if (first < 0 || first % 3) first = it->second.last / 3 * 3;   // the number is damaged: by its place
                if (first > 18 || (r == 20 && first == 18)) continue;
                for (int g = 0; g < (r == 21 ? 2 : 3); g++) put_end(it->second, first + g, p + 3 + 10 * g, ps + 1 + 10 * g, 10);
                continue;
            }
            q.fill(0x20); q[0] = p[0]; q[1] = p[1];
            q.sure.fill(0);
            if (r == 0) { memcpy(&q[2], p + 2, 8); memcpy(&q[10], p + 11, 22); memcpy(&q.sure[10], ps + 9, 22); }
            else { memcpy(&q[2], p + 3, 30); memcpy(&q.sure[2], ps + 1, 30); }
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
    write_t42(dst, std::vector<Packet42>(out.begin(), out.end()));
    if (sure42) {
        sure42->clear();
        if (sure) for (auto &q : out) sure42->insert(sure42->end(), q.sure.begin(), q.sure.end());
    }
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

void recover_arabic_pages(const std::string &stream, Pages &pages)
{
    // Sparse service pages may have several header-only copies and only one copy with text.
    // Keep the strongest complete transmission for each language, using the same header and
    // parity checks as the Level 1 decoder. The VBI project cache may predate that separation.
    std::ifstream in(P(stream), std::ios::binary);
    struct Transmission {
        std::string page;
        Version version;
        int errors = 0;
    };
    std::array<Transmission, 8> open;
    using LanguageVersions = std::map<int, Transmission>;
    std::map<std::string, std::map<std::string, LanguageVersions>> received;
    auto close = [&](Transmission &tx) {
        if (tx.version.rows.size() > 1) {
            auto &best = received[tx.page][tx.version.s][tx.version.nat];
            if (tx.version.rows.size() > best.version.rows.size() ||
                (tx.version.rows.size() == best.version.rows.size() && tx.errors <= best.errors)) {
                if (!best.page.empty()) tx.version.t = best.version.t;
                best = std::move(tx);
            }
        }
        tx = {};
    };

    Packet42 packet;
    long index = 0;
    for (; in.read(reinterpret_cast<char *>(packet.data()), packet.size()); ++index) {
        const int a = H(packet[0]), b = H(packet[1]);
        if (a < 0 || b < 0) continue;
        const int magazine = a & 7, row = (a >> 3) | (b << 1);
        auto &tx = open[magazine];
        if (row == 0) {
            const int control = H(packet[9]);
            if (control >= 0 && (control & 1)) {
                for (auto &previous : open) close(previous);
            } else close(tx);
            if (control < 0) continue;
            const int nat = national_of(control);
            const int units = H(packet[2]), tens = H(packet[3]);
            if ((nat != 0 && nat != 7) || units < 0 || tens < 0 || units > 9 || tens > 9) continue;
            const std::string id = pid_of(magazine ? magazine : 8, tens, units);
            if (!pages.count(id)) continue;
            int sub[4];
            for (int k = 0; k < 4; ++k) sub[k] = H(packet[k + 4]);
            if (*std::min_element(std::begin(sub), std::end(sub)) < 0) continue;
            tx.page = id;
            tx.version.s = sub_code(sub);
            tx.version.nat = nat;
            tx.version.t = index / 650.0;
            tx.version.n = 1;
            Row &header = tx.version.rows[0];
            header.fill(0x20);
            for (int k = 8; k < 40; ++k)
                if (odd_parity(packet[k + 2])) header[k] = packet[k + 2] & 0x7F;
        } else if (!tx.page.empty() && row <= 24) {
            // An out-of-order row can be the start of a different page with a lost header.
            if (row < tx.version.rows.rbegin()->first && !tx.version.rows.count(row)) {
                close(tx);
                continue;
            }
            if (tx.version.rows.count(row)) continue;
            Row body;
            int errors = 0;
            for (int k = 0; k < 40; ++k) {
                const u8 code = packet[k + 2];
                const bool good = odd_parity(code) != 0;
                errors += !good;
                body[k] = good ? code & 0x7F : 0x20;
            }
            if (errors <= 4) {
                tx.version.rows[row] = body;
                tx.errors += errors;
            }
        }
    }
    for (auto &tx : open) close(tx);

    for (auto &entry : received) {
        Page &page = pages.at(entry.first);
        for (auto &sub : entry.second) {
            auto &langs = sub.second;
            if (!langs.count(7)) continue;
            auto &versions = page.versions;
            auto sameSub = [&](const Version &v) { return v.s == sub.first || (v.s.empty() && sub.first == "0000"); };
            auto hasBody = [](const Version &v) { return v.rows.upper_bound(0) != v.rows.end(); };
            if (!langs.count(0)) {
                if (std::any_of(versions.begin(), versions.end(), [&](const Version &v) { return sameSub(v) && hasBody(v); })) continue;
                Version &arabic = langs.at(7).version;
                if (arabic.rows.size() < 3) continue;
                versions.erase(std::remove_if(versions.begin(), versions.end(), sameSub), versions.end());
                versions.push_back(std::move(arabic));
                continue;
            }
            if (langs.at(7).version.rows.size() < 3 || langs.at(0).version.rows.size() < 3) continue;
            std::vector<Version> separate;
            for (auto &language : langs) {
                Version &raw = language.second.version;
                for (const auto &cached : versions)
                    if (sameSub(cached) && cached.nat == raw.nat && cached.rows.size() >= raw.rows.size())
                        raw = cached;
                separate.push_back(std::move(raw));
            }
            std::sort(separate.begin(), separate.end(), [](const Version &a, const Version &b) { return a.t < b.t; });
            versions.erase(std::remove_if(versions.begin(), versions.end(), sameSub), versions.end());
            for (size_t i = 0; i < separate.size(); ++i) {
                separate[i].rot = static_cast<int>(i);
                versions.push_back(std::move(separate[i]));
            }
        }
    }
}



Json extract_extras(const std::vector<Packet42> &st, Progress &pr) {
    std::map<std::string, std::map<int, Counter<std::string>>> flof;
    std::map<std::string, std::map<std::string, Counter<std::string>>> x26;
    std::map<std::string, std::map<std::string, std::map<std::string, Counter<std::string>>>> x26s;
    // Level 2.5: per-(pid, subpage, dc) majority vote over 13 triplets for X/26/0..15 and X/28/0,1,3,4, plus magazine M/29/0,1,4
    using TripletVotes = std::array<Counter<int>, 13>;
    std::map<std::string, std::map<std::string, std::map<int, TripletVotes>>> l25_x26, l25_x28;
    std::map<int, std::map<int, TripletVotes>> l25_m29;
    // X/27/4..5 compositional links: pid -> sub -> link_func (0=GPOP,1=POP,2=GDRCS,3=DRCS) -> target pid
    std::map<std::string, std::map<std::string, std::map<int, Counter<std::string>>>> l25_links;
    // Hex service pages (POP/GPOP, DRCS, MOT xFE): (pid, sub) -> row (1..25) -> raw 40 bytes
    std::map<std::string, std::map<std::string, std::map<int, std::array<u8, 40>>>> hex_rows;
    std::map<int, std::string> cursub, cur, cur_any;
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
            std::string any_pid = (u >= 0 && t >= 0 && !(t == 15 && u == 15)) ? fmt("%d%X%X", mag, t, u) : "";
            cur[mag] = pid;
            cur_any[mag] = any_pid;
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
        if ((row == 28 || row == 29) && (H(p[2]) == 0 || H(p[2]) == 1 || (row == 28 && H(p[2]) == 2) || H(p[2]) == 3 || H(p[2]) == 4)) {
            int dc = H(p[2]);
            int tr[13]; bool ok = true; int good_cnt = 0;
            for (int i = 0; i < 13; i++) {
                tr[i] = ham::h2418(p[3 + 3 * i], p[4 + 3 * i], p[5 + 3 * i]);
                if (tr[i] < 0) ok = false; else good_cnt++;
            }
            bool accept = (dc == 2) ? (good_cnt >= 10 && tr[0] == 0) : (good_cnt >= 10);
            if (accept) {
                if (row == 29) {
                    auto &tv = l25_m29[mag][dc];
                    for (int i = 0; i < 13; i++) if (tr[i] >= 0) tv[i].add(tr[i]);
                } else {
                    auto it28 = cur_any.find(mag);
                    if (it28 != cur_any.end() && !it28->second.empty()) {
                        const std::string &pid28 = it28->second;
                        std::string sub28 = cursub[mag].empty() ? "0000" : cursub[mag];
                        if (!cur[mag].empty()) seen(pid28);
                        auto &tv = l25_x28[pid28][sub28][dc];
                        for (int i = 0; i < 13; i++) if (tr[i] >= 0) tv[i].add(tr[i]);
                    }
                }
            }
            int val = ok ? (tr[0] >> 7) & 0x7F : 0;
            // X/28 with 0 there sets the other things (colours) and leaves the set as the receiver has it:
            // Polsat 2012 sends 143 of those against M/29 "group 1 (Eastern Europe), Polish"
            if (ok && (dc == 0 || dc == 4) && (row == 29 || ((tr[0] & 0xF) == 0 && val != 0))) {
                std::string cs = "latin";
                int grp = (val >> 3) & 0xF, nb = val & 7;   // the G0 set and national option sent in X/28 / M/29
                if (grp == 4) cs = nb == 0 ? "cyr1" : nb == 4 ? "cyr2" : nb == 5 ? "cyr3" : nb == 2 || nb == 3 ? "latin_bal" : "latin";
                else if (grp == 1 || grp == 3) cs = "latin_e";
                else if (grp == 2) cs = "latin_tr";
                else if (grp == 6) cs = nb == 7 ? "greek" : "latin_tr";
                else if ((grp == 8 || grp == 10) && nb == 7) cs = "latin_ar";
                else if (grp == 10 && nb == 5) cs = "hebrew";
                g0.add(cs);
            }
        }
        // Collect raw rows for hex service pages (POP/GPOP, DRCS, MOT xFE)
        if (row >= 1 && row <= 25) {
            auto ita = cur_any.find(mag);
            if (ita != cur_any.end() && !ita->second.empty() && cur[mag].empty()) {
                std::string subh = cursub[mag].empty() ? "0000" : cursub[mag];
                std::array<u8, 40> rbuf;
                for (int q = 0; q < 40; q++) rbuf[q] = p[2 + q];
                hex_rows[ita->second][subh][row] = rbuf;
            }
        }
        auto it = cur.find(mag);
        if (it == cur.end() || it->second.empty()) continue;
        const std::string &pid = it->second;
        if (row == 27 && (H(p[2]) == 4 || H(p[2]) == 5)) {
            int dc27 = H(p[2]);
            std::string sub27 = cursub[mag].empty() ? "0000" : cursub[mag];
            int tr[13];
            for (int i = 0; i < 13; i++) tr[i] = ham::h2418(p[3 + 3 * i], p[4 + 3 * i], p[5 + 3 * i]);
            for (int li = 0; li < 6; li++) {
                int tA = tr[li * 2];
                if (tA < 0) continue;
                int lfn = (dc27 == 4 && li < 4) ? li : (tA & 3);
                int pu = (tA >> 4) & 0xF, pt = (tA >> 8) & 0xF, rmag = (tA >> 12) & 7;
                if (pt == 0xF && pu == 0xF) continue;
                int tmag = (mag ^ rmag) ? (mag ^ rmag) : 8;
                l25_links[pid][sub27][lfn].add(fmt("%d%X%X", tmag, pt, pu));
            }
        } else if (row == 27 && H(p[2]) == 0) {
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
            int dc = H(p[2]);
            std::string sub26 = cursub[mag].empty() ? "0000" : cursub[mag];
            int r_ = -1;
            for (int i = 0; i < 13; i++) {
                int t = ham::h2418(p[3 + 3 * i], p[4 + 3 * i], p[5 + 3 * i]);
                if (t >= 0 && dc >= 0) {
                    seen(pid);
                    l25_x26[pid][sub26][dc][i].add(t);
                }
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
            int ns = 0; long stop = 0;
            for (auto &kv : subs[pid].v) stop = std::max(stop, kv.second);
            for (auto &kv : subs[pid].v) if (kv.second >= 3 && kv.second * 10 >= stop) ns++;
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
        {
            int pmag = (!pid.empty() && pid[0] >= '1' && pid[0] <= '8') ? (pid[0] - '0') : 0;
            bool has_m29 = pmag > 0 && l25_m29.count(pmag) && !l25_m29[pmag].empty();
            // Full MOT (xFE) parsing (EN 300 706 §10.6.1):
            // - Rows 19-20: 8 Object links (0=GPOP, 1..7=POP), each 10 bytes with optional 2 Default Objects
            // - Row 21 (and 22 for L3.5): 8 DRCS links (0=GDRCS, 1..7=DRCS), each 4 bytes
            // - Rows 1-5: per-page associations for decimal pages M00..M99 (2 bytes per page)
            struct MotObjLink {
                std::string pid;
                int def_type[2] = {0, 0};
                int def_n9[2] = {0, 0};
            };
            MotObjLink mot_obj[8];
            std::string mot_drcs[8];
            int page_pop_idx = 1, page_drcs_idx = 1;
            bool page_use_gpop = true, page_use_gdrcs = true;
            if (pmag > 0) {
                std::string mot_pid = fmt("%dFE", pmag);
                auto mi = hex_rows.find(mot_pid);
                if (mi != hex_rows.end() && !mi->second.empty()) {
                    const auto &mrows = mi->second.begin()->second;
                    for (int li = 0; li < 8; li++) {
                        int mrow = 19 + li / 4, base = (li % 4) * 10;
                        auto rit = mrows.find(mrow);
                        if (rit == mrows.end()) continue;
                        const u8 *b = rit->second.data();
                        int m_ = H(b[base]), pt_ = H(b[base + 1]), pu_ = H(b[base + 2]);
                        if (m_ >= 0 && pt_ >= 0 && pu_ >= 0 && !(pt_ == 15 && pu_ == 15)) {
                            mot_obj[li].pid = fmt("%d%X%X", (m_ & 7) ? (m_ & 7) : 8, pt_, pu_);
                            int fl = H(b[base + 5]);
                            if (fl >= 0) {
                                int t1 = fl & 3, t2 = (fl >> 2) & 3;
                                int lo1 = H(b[base + 6]), hi1 = H(b[base + 7]);
                                int lo2 = H(b[base + 8]), hi2 = H(b[base + 9]);
                                if (t1 >= 1 && t1 <= 3 && lo1 >= 0 && hi1 >= 0) {
                                    mot_obj[li].def_type[0] = t1;
                                    mot_obj[li].def_n9[0] = (hi1 << 4) | lo1;
                                }
                                if (t2 >= 1 && t2 <= 3 && lo2 >= 0 && hi2 >= 0) {
                                    mot_obj[li].def_type[1] = t2;
                                    mot_obj[li].def_n9[1] = (hi2 << 4) | lo2;
                                }
                            }
                        }
                    }
                    auto r21 = mrows.find(21);
                    if (r21 != mrows.end()) {
                        const u8 *b = r21->second.data();
                        for (int li = 0; li < 8; li++) {
                            int m_ = H(b[li * 4]), pt_ = H(b[li * 4 + 1]), pu_ = H(b[li * 4 + 2]);
                            if (m_ >= 0 && pt_ >= 0 && pu_ >= 0 && !(pt_ == 15 && pu_ == 15))
                                mot_drcs[li] = fmt("%d%X%X", (m_ & 7) ? (m_ & 7) : 8, pt_, pu_);
                        }
                    }
                    // Per-page associations in MOT rows 1..5 for decimal pages M PT PU
                    if (pid.size() == 3 && pid[1] >= '0' && pid[1] <= '9' && pid[2] >= '0' && pid[2] <= '9') {
                        int idx = (pid[1] - '0') * 10 + (pid[2] - '0');
                        int arow = 1 + idx / 20, aoff = (idx % 20) * 2;
                        auto ra = mrows.find(arow);
                        if (ra != mrows.end()) {
                            int oa = H(ra->second[aoff]), da = H(ra->second[aoff + 1]);
                            if (oa >= 0) { page_pop_idx = oa & 7; page_use_gpop = ((oa >> 3) & 1) != 0; }
                            if (da >= 0) { page_drcs_idx = da & 7; page_use_gdrcs = ((da >> 3) & 1) != 0; }
                        }
                    }
                }
            }
            bool has_mot_def = (page_use_gpop && !mot_obj[0].pid.empty() && (mot_obj[0].def_type[0] || mot_obj[0].def_type[1])) ||
                               (page_pop_idx > 0 && !mot_obj[page_pop_idx].pid.empty() && (mot_obj[page_pop_idx].def_type[0] || mot_obj[page_pop_idx].def_type[1]));
            if (l25_x26.count(pid) || l25_x28.count(pid) || l25_links.count(pid) || has_m29 || has_mot_def) {
                std::set<std::string> subkeys;
                if (l25_x26.count(pid)) for (auto &sk : l25_x26[pid]) subkeys.insert(sk.first);
                if (l25_x28.count(pid)) for (auto &sk : l25_x28[pid]) subkeys.insert(sk.first);
                if (l25_links.count(pid)) for (auto &sk : l25_links[pid]) subkeys.insert(sk.first);
                if (subkeys.empty()) subkeys.insert("0000");
                auto tv_to_arr = [](const TripletVotes &tv) {
                    std::array<int, 13> a;
                    for (int i = 0; i < 13; i++) a[i] = tv[i].empty() ? -1 : tv[i].top().first;
                    return a;
                };
                auto encode_arr = [](const std::array<int, 13> &a) {
                    Json ja = Json::array();
                    for (int v : a) ja.push(v);
                    return ja;
                };
                auto bits_of = [](const std::array<int, 13> &tr, int lo1, int hi1) {
                    int val = 0;
                    for (int b = lo1; b <= hi1; b++) {
                        int idx = (b - 1) / 18, bit = (b - 1) % 18;
                        int t = (idx >= 0 && idx < 13 && tr[idx] >= 0) ? tr[idx] : 0;
                        if ((t >> bit) & 1) val |= (1 << (b - lo1));
                    }
                    return val;
                };
                // Helper: parse a POP/GPOP hex page's object by (src, type, N9)
                auto resolve_pop_obj = [&](const std::string &pop_pid, int type, int N9, L25ObjectDef &out_def) -> bool {
                    auto hip = hex_rows.find(pop_pid);
                    if (hip == hex_rows.end() || hip->second.empty()) return false;
                    int sub_s1 = N9 & 0x0F;
                    // Find matching subpage (S1 == sub_s1) or fallback to "0000" / single subpage
                    const std::map<int, std::array<u8, 40>> *rmap = nullptr;
                    for (auto &sv : hip->second) {
                        if (sv.first.size() == 4) {
                            int s1v = (sv.first[3] >= '0' && sv.first[3] <= '9') ? (sv.first[3] - '0') :
                                      (sv.first[3] >= 'A' && sv.first[3] <= 'F') ? (sv.first[3] - 'A' + 10) : -1;
                            if (s1v == sub_s1) { rmap = &sv.second; break; }
                        }
                    }
                    if (!rmap) rmap = &hip->second.begin()->second;
                    int ptr_row = 1 + ((N9 >> 7) & 3);
                    int ptr_slot = (N9 >> 5) & 3;
                    int ptr_half = (N9 >> 4) & 1;
                    // EN 300 706 §10.5.1.1: pointer table packet has triplet 0 (fallback) followed by 4 groups of 3
                    // triplets (Active, Adaptive, Passive), each triplet holding 2 x 9-bit pointers.
                    auto rit = rmap->find(ptr_row);
                    if (rit == rmap->end()) return false;
                    int ti = 1 + ptr_slot * 3 + (type - 1);
                    if (ti < 1 || ti > 12) return false;
                    const u8 *rb = rit->second.data();
                    int pt = ham::h2418(rb[1 + 3 * ti], rb[2 + 3 * ti], rb[3 + 3 * ti]);
                    if (pt < 0) return false;
                    int t_off = ptr_half ? ((pt >> 9) & 0x1FF) : (pt & 0x1FF);
                    if (t_off == 0x1FF) return false;
                    // EN 300 706 §10.5.1.2: object definitions start at packet 3, triplet 0 (13 triplets per packet)
                    out_def.type = type;
                    out_def.triplets.clear();
                    int cur_t = t_off;
                    for (int guard = 0; guard < 120; guard++, cur_t++) {
                        int rr = 3 + cur_t / 13, kk = cur_t % 13;
                        auto it_r = rmap->find(rr);
                        if (it_r == rmap->end()) break;
                        const u8 *b = it_r->second.data();
                        int v = ham::h2418(b[1 + 3 * kk], b[2 + 3 * kk], b[3 + 3 * kk]);
                        if (v < 0) break;
                        int addr = v & 0x3F, mode = (v >> 6) & 0x1F;
                        if (addr >= 40 && mode == 0x1F) break;
                        if (addr >= 40 && mode >= 0x15 && mode <= 0x17) {
                            if (guard == 0) continue;   // this object's own definition header
                            break;                      // start of the next object definition
                        }
                        out_def.triplets.push_back(v);
                    }
                    return !out_def.triplets.empty();
                };
                // Helper: decode DRCS glyph idx (0..47) from a DRCS downloading hex page subtable S1 (EN 300 706 §14.1, Table 20)
                auto resolve_drcs_char = [&](const std::string &drcs_pid, int sub_s1, int cidx, L25DrcsChar &out_ch) -> bool {
                    if (cidx < 0 || cidx >= 48) return false;
                    auto hip = hex_rows.find(drcs_pid);
                    if (hip == hex_rows.end() || hip->second.empty()) return false;
                    const std::map<int, std::array<u8, 40>> *rmap_ptr = nullptr;
                    std::string matched_sub;
                    for (auto &sv : hip->second) {
                        if (sv.first.size() == 4) {
                            int s1v = (sv.first[3] >= '0' && sv.first[3] <= '9') ? (sv.first[3] - '0') :
                                      (sv.first[3] >= 'A' && sv.first[3] <= 'F') ? (sv.first[3] - 'A' + 10) : -1;
                            if (s1v == sub_s1) { rmap_ptr = &sv.second; matched_sub = sv.first; break; }
                        }
                    }
                    if (!rmap_ptr) { rmap_ptr = &hip->second.begin()->second; matched_sub = hip->second.begin()->first; }
                    const auto &rmap = *rmap_ptr;
                    int ptu_mode = 0;
                    if (l25_x28.count(drcs_pid)) {
                        const auto &submap = l25_x28[drcs_pid];
                        auto smit = (!matched_sub.empty() && submap.count(matched_sub)) ? submap.find(matched_sub) : submap.begin();
                        if (smit != submap.end()) {
                            auto it3 = smit->second.find(3);
                            if (it3 != smit->second.end()) {
                                auto tr3 = tv_to_arr(it3->second);
                                ptu_mode = bits_of(tr3, 15 + cidx * 4, 18 + cidx * 4) & 0xF;
                            }
                        }
                    }
                    if (ptu_mode == 14 || ptu_mode == 15) return false;
                    auto get_ptu = [&](int ptu, uint8_t out20[20]) -> bool {
                        if (ptu < 0 || ptu >= 48) return false;
                        int rr = 1 + ptu / 2;
                        auto it_r = rmap.find(rr);
                        if (it_r == rmap.end()) return false;
                        const u8 *b = it_r->second.data() + (ptu % 2) * 20;
                        for (int q = 0; q < 20; q++) out20[q] = b[q] & 0x3F;
                        return true;
                    };
                    uint8_t p0[20], p1[20], p2[20], p3[20];
                    if (!get_ptu(cidx, p0)) return false;
                    out_ch.mode = ptu_mode;
                    out_ch.px.fill(0);
                    if (ptu_mode == 0) {   // Mode 0: 12x10 x 1-bit (1 PTU)
                        for (int y = 0; y < 10; y++)
                            for (int x = 0; x < 12; x++)
                                out_ch.px[y * 12 + x] = (p0[y * 2 + x / 6] >> (5 - (x % 6))) & 1;
                    } else if (ptu_mode == 1) {   // Mode 1: 12x10 x 2-bit (2 PTUs)
                        if (!get_ptu(cidx + 1, p1)) return false;
                        for (int y = 0; y < 10; y++)
                            for (int x = 0; x < 12; x++) {
                                int b0 = (p0[y * 2 + x / 6] >> (5 - (x % 6))) & 1;
                                int b1 = (p1[y * 2 + x / 6] >> (5 - (x % 6))) & 1;
                                out_ch.px[y * 12 + x] = (uint8_t)(b0 | (b1 << 1));
                            }
                    } else if (ptu_mode == 2) {   // Mode 2 (Level 3.5): 12x10 x 4-bit (4 PTUs)
                        if (!get_ptu(cidx + 1, p1) || !get_ptu(cidx + 2, p2) || !get_ptu(cidx + 3, p3)) return false;
                        for (int y = 0; y < 10; y++)
                            for (int x = 0; x < 12; x++) {
                                int b0 = (p0[y * 2 + x / 6] >> (5 - (x % 6))) & 1;
                                int b1 = (p1[y * 2 + x / 6] >> (5 - (x % 6))) & 1;
                                int b2 = (p2[y * 2 + x / 6] >> (5 - (x % 6))) & 1;
                                int b3 = (p3[y * 2 + x / 6] >> (5 - (x % 6))) & 1;
                                out_ch.px[y * 12 + x] = (uint8_t)(b0 | (b1 << 1) | (b2 << 2) | (b3 << 3));
                            }
                    } else if (ptu_mode == 3) {   // Mode 3: 6x5 x 4-bit (1 PTU) -> scaled 2x to 12x10
                        for (int y = 0; y < 5; y++)
                            for (int x = 0; x < 6; x++) {
                                uint8_t v = 0;
                                for (int pl = 0; pl < 4; pl++)
                                    v |= (uint8_t)(((p0[pl * 5 + y] >> (5 - x)) & 1) << pl);
                                out_ch.px[(y * 2) * 12 + x * 2] = v;
                                out_ch.px[(y * 2) * 12 + x * 2 + 1] = v;
                                out_ch.px[(y * 2 + 1) * 12 + x * 2] = v;
                                out_ch.px[(y * 2 + 1) * 12 + x * 2 + 1] = v;
                            }
                    } else {
                        return false;
                    }
                    return true;
                };
                // Per-page MOT links (GPOP=0, POP=page_pop_idx, GDRCS=0, DRCS=page_drcs_idx)
                std::string mot_links[4] = {
                    page_use_gpop ? mot_obj[0].pid : "",
                    (page_pop_idx > 0 && page_pop_idx < 8) ? mot_obj[page_pop_idx].pid : "",
                    page_use_gdrcs ? mot_drcs[0] : "",
                    (page_drcs_idx > 0 && page_drcs_idx < 8) ? mot_drcs[page_drcs_idx] : ""
                };
                Json l25j = Json::object();
                for (auto &sk : subkeys) {
                    Json o = Json::object();
                    std::map<int, std::array<int, 13>> sub_x26, sub_x28;
                    if (l25_x26.count(pid) && l25_x26[pid].count(sk)) {
                        Json p26 = Json::object();
                        for (auto &dk : l25_x26[pid][sk]) {
                            auto arr = tv_to_arr(dk.second);
                            sub_x26[dk.first] = arr;
                            p26[std::to_string(dk.first)] = encode_arr(arr);
                        }
                        if (p26.size()) o["26"] = p26;
                    }
                    if (has_m29) {
                        for (auto &dk : l25_m29[pmag]) sub_x28[dk.first] = tv_to_arr(dk.second);
                    }
                    if (l25_x28.count(pid) && l25_x28[pid].count(sk)) {
                        for (auto &dk : l25_x28[pid][sk]) sub_x28[dk.first] = tv_to_arr(dk.second);
                    }
                    Json p28 = Json::object();
                    for (auto &dk : sub_x28)
                        if (dk.first == 0 || dk.first == 2 || dk.first == 3 || dk.first == 4) p28[std::to_string(dk.first)] = encode_arr(dk.second);
                    if (p28.size()) o["28"] = p28;
                    // DCLUT4 & DCLUT16 from X/28/1 or M/29/1 (EN 300 706 §9.4.2.3)
                    auto it1 = sub_x28.find(1);
                    if (it1 != sub_x28.end()) {
                        auto save_dclut = [&](const char *k, int start_bit, int cnt) {
                            Json a = Json::array();
                            for (int q = 0; q < cnt; q++) a.push(bits_of(it1->second, start_bit + q * 5, start_bit + q * 5 + 4));
                            o[k] = a;
                        };
                        save_dclut("dc4g", 5, 4);
                        save_dclut("dc4n", 25, 4);
                        save_dclut("dc16g", 45, 16);
                        save_dclut("dc16n", 125, 16);
                    }
                    // Determine GPOP/POP/GDRCS/DRCS target pages (X/27/4 overrides MOT defaults)
                    std::string lnk[4] = {mot_links[0], mot_links[1], mot_links[2], mot_links[3]};
                    if (l25_links.count(pid) && l25_links[pid].count(sk)) {
                        for (int li = 0; li < 4; li++) {
                            auto itl = l25_links[pid][sk].find(li);
                            if (itl != l25_links[pid][sk].end() && !itl->second.empty()) lnk[li] = itl->second.top().first;
                        }
                    }
                    // Recursively scan triplets (MOT Default Objects + sub_x26 + nested POP/GPOP) and resolve DRCS (including subtable via mode 0x18)
                    Json oo = Json::object(), dd = Json::object(), def_arr = Json::array();
                    std::set<int> done_obj, done_drcs;
                    auto add_drcs_char = [&](int norm, int sub_s1, int cidx) {
                        if (cidx < 0 || cidx >= 48) return;
                        int dkey = ((sub_s1 & 0xF) << 7) | ((norm & 1) << 6) | cidx;
                        if (done_drcs.count(dkey)) return;
                        done_drcs.insert(dkey);
                        const std::string &target = norm ? lnk[3] : lnk[2];
                        L25DrcsChar ch;
                        if (!target.empty() && resolve_drcs_char(target, sub_s1 & 0xF, cidx, ch)) {
                            Json a = Json::array();
                            a.push(ch.mode);
                            std::string hex; hex.reserve(120);
                            static const char HEX[] = "0123456789ABCDEF";
                            for (uint8_t pxv : ch.px) hex.push_back(HEX[pxv & 15]);
                            a.push(hex);
                            dd[std::to_string(dkey)] = a;
                        }
                    };
                    std::function<void(const std::vector<int>&, int)> scan_triplets;
                    auto resolve_and_scan_obj = [&](int src, int otype, int N9, int depth) -> bool {
                        int key = (src << 12) | (otype << 9) | N9;
                        if (done_obj.count(key)) return true;
                        done_obj.insert(key);
                        const std::string &target = (src == 3) ? lnk[0] : lnk[1];
                        L25ObjectDef def;
                        if (!target.empty() && resolve_pop_obj(target, otype, N9, def)) {
                            Json a = Json::array();
                            a.push(def.type);
                            for (int tv : def.triplets) a.push(tv);
                            oo[std::to_string(key)] = a;
                            scan_triplets(def.triplets, depth + 1);
                            return true;
                        }
                        return false;
                    };
                    scan_triplets = [&](const std::vector<int> &stream, int depth) {
                        if (depth > 4) return;
                        int gdrcs_sub = 0, ndrcs_sub = 0;
                        for (int v : stream) {
                            if (v < 0) continue;
                            int addr = v & 0x3F, mode = (v >> 6) & 0x1F, data = (v >> 11) & 0x7F;
                            if (addr >= 40 && mode == 0x18) {   // DRCS Mode (EN 300 706 Table 26)
                                if ((data >> 6) & 1) ndrcs_sub = data & 0xF;
                                else gdrcs_sub = data & 0xF;
                            } else if (addr >= 40 && mode >= 0x11 && mode <= 0x13) {
                                int src = (addr >> 3) & 3;   // 2=POP, 3=GPOP
                                int otype = mode - 0x10;     // 1=Active, 2=Adaptive, 3=Passive
                                int N9 = ((addr & 3) << 7) | data;
                                if (src == 2 || src == 3) resolve_and_scan_obj(src, otype, N9, depth);
                            } else if (addr < 40 && mode == 0x0D) {
                                int norm = (data >> 6) & 1;
                                int cidx = data & 0x3F;
                                add_drcs_char(norm, norm ? ndrcs_sub : gdrcs_sub, cidx);
                            }
                        }
                    };
                    // MOT Default Objects (GPOP first, then POP)
                    auto add_mot_defaults = [&](int link_i, int src) {
                        if (link_i < 0 || link_i >= 8 || mot_obj[link_i].pid.empty()) return;
                        for (int di = 0; di < 2; di++) {
                            int dt = mot_obj[link_i].def_type[di];
                            int dn = mot_obj[link_i].def_n9[di];
                            if (dt >= 1 && dt <= 3) {
                                int key = (src << 12) | (dt << 9) | dn;
                                if (resolve_and_scan_obj(src, dt, dn, 0)) def_arr.push(key);
                            }
                        }
                    };
                    if (page_use_gpop) add_mot_defaults(0, 3);
                    if (page_pop_idx > 0 && page_pop_idx < 8) add_mot_defaults(page_pop_idx, 2);
                    // Main page X/26 triplets
                    {
                        std::vector<int> main_tr;
                        for (auto &dk : sub_x26)
                            for (int v : dk.second) main_tr.push_back(v);
                        scan_triplets(main_tr, 0);
                    }
                    if (oo.size()) o["obj"] = oo;
                    if (def_arr.size()) o["def"] = def_arr;
                    if (dd.size()) o["drcs"] = dd;
                    if (o.size()) l25j[sk] = o;
                }
                if (l25j.size()) e["l25"] = l25j;
            }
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
    Counter<std::string> status, ni, offs, pdcCni, pdcPil;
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
        if (dc >> 1) {                                        // формат 2 (PDC, EN 300 231)
            int h6 = H(p[9]);
            if (h6 >= 0) {
                int pb[13] = {};
                bool pok = true;
                for (int i = 7; i <= 12; i++) {
                    int lo = H(p[i * 2 - 4]), hi = H(p[i * 2 - 3]);
                    if (lo < 0 || hi < 0) { pok = false; break; }
                    pb[i] = rev8(lo | (hi << 4));
                }
                if (pok) {
                    int cni = ((pb[7] & 0x0F) << 12) | ((pb[10] & 0x03) << 10) | ((pb[11] & 0xC0) << 2) | (pb[8] & 0xC0) | (pb[11] & 0x3F);
                    int pil = ((pb[8] & 0x3F) << 14) | (pb[9] << 6) | (pb[10] >> 2);
                    if (cni && cni != 0xFFFF) pdcCni.add(fmt("%04X", cni));
                    pdcPil.add(fmt("%02d.%02d %02d:%02d", (pil >> 15) & 31, (pil >> 11) & 15, (pil >> 6) & 31, pil & 63));
                }
            }
            continue;
        }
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
    if (!pdcCni.empty() && pdcCni.top().second >= 2) out["pdc_cni"] = pdcCni.top().first;
    if (!pdcPil.empty() && pdcPil.top().second >= 2) out["pdc_pil"] = pdcPil.top().first;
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
struct RowIn : R40 { R40 sure{}; };                          // a row as received, with Pk::sure of its characters
using SegRows = std::vector<std::pair<int, RowIn>>;           // ряды в порядке прихода
struct Tx { long i; std::shared_ptr<SegRows> rows; std::string sub; bool has_sub; };
struct Seg { bool has_pid = false; std::string pid; std::shared_ptr<SegRows> rows; long i = 0; std::string prev; };
const int CONTENT_LO = 5, CONTENT_HI = 21;
bool content_row(int r) { return r >= CONTENT_LO && r <= CONTENT_HI; }
bool informative(const R40 &b) { int n = 0; for (u8 c : b) n += (c != 0x20 && c != 0xA0); return n >= 12; }
int dist(const R40 &a, const R40 &b) { int d = 0; for (int k = 0; k < 40; k++) d += a[k] != b[k]; return d; }
// characters that differ where either row shows text (not mosaic): a row with a mosaic logo and a headline after it
// (Интер 2002 page 100: "j h||||||  ЗАСЛУГА ВИКТОРА ЮЩЕНКО 102") is told apart by its headline; a mosaic row by nothing
// two texts of a row that are two pages, not a copy torn by the tape: each sent 3 times at least, the rarer at least a
// quarter as often (a glued channel holds two captures of one tape, so a torn copy comes twice: BBC World 1996 310)
static bool twoTexts(size_t a, size_t b) { return std::min(a, b) >= 3 && 4 * std::min(a, b) >= std::max(a, b); }
static int textDist(const R40 &a, const R40 &b) {
    bool ga = false, gb = false;
    int d = 0;
    for (int k = 0; k < 40; k++) {
        int x = a[k] & 0x7F, y = b[k] & 0x7F;
        bool ta = !ga, tb = !gb;   // cells in text mode only: mosaic pictures, blast-through capitals included, decide nothing
        if (x > 0x20 && y > 0x20 && x != y && (ta || tb)) d++;   // as textDiff: a space against a letter is not counted
        if (x < 0x20) { if (x <= 0x07) ga = false; else if (x >= 0x10 && x <= 0x17) ga = true; }
        if (y < 0x20) { if (y <= 0x07) gb = false; else if (y >= 0x10 && y <= 0x17) gb = true; }
    }
    return d;
}
bool near4(const R40 &a, const R40 &b) { return dist(a, b) <= 4; }
// A copy counts by how sure the reader was of the character, three times as much at the most: an error of a worn tape can
// look sure, and the many are still right against the one. Where it is not known (0) a copy counts as an average one, and
// in a stream without it all count the same.
R40 vote(const std::vector<const RowIn *> &mem) {
    R40 out;
    for (int k = 0; k < 40; k++) {
        Counter<int> c;
        for (auto m : mem) if (odd_parity((*m)[k])) c.add((*m)[k], m->sure[k] ? m->sure[k] + 15 : 40);
        out[k] = (u8)((c.empty() ? 0x20 : c.top().first) & 0x7F);
    }
    return out;
}
// голосование по рядам, которые уже собраны (7 бит, чётность снята), с весом каждой версии (сколько раз она пришла):
// берётся самый весомый знак, при равенстве — не пробел (пробел в собранном ряду чаще всего значит «ни одна копия не
// дала верный знак»)
R40 vote_clean(const std::vector<std::pair<const R40 *, int>> &mem) {
    R40 out;
    for (int k = 0; k < 40; k++) {
        std::map<int, int> c;
        for (auto &m : mem) c[(*m.first)[k] & 0x7F] += std::max(1, m.second);
        int best = 0x20, bn = -1;
        for (auto &kv : c) if (kv.second > bn || (kv.second == bn && best == 0x20)) { best = kv.first; bn = kv.second; }
        out[k] = (u8)best;
    }
    return out;
}
// страница, которую станция крутит под одним субкодом (777 ГЦРТ: дюжина разных страниц подряд, каждая
// передача — одна копия): сборка оставляет их версиями из одного снимка, и голосовать не по чему — каждая
// копия в единственном числе. Похожие версии склеиваем и голосуем: по одной чистой странице на кадр карусели.
std::vector<Version> cluster_rotations(const std::vector<Version> &in) {
    if (in.size() < 2) return in;
    auto mosaic = [](const Row &r) { for (u8 c : r) if ((c & 0x7F) >= 0x10 && (c & 0x7F) <= 0x17) return true; return false; };
    auto textDiff = [&](const Row &x, const Row &y) {
        int d = 0;
        for (int k = 0; k < 40; k++) { u8 a = x[k] & 0x7F, b = y[k] & 0x7F; d += a != b && a != 0x20 && b != 0x20; }
        return d;
    };
    // a — представитель группы (пришёл чаще всех в ней), b — кандидат
    auto sim = [&](const Version &a, const Version &b) {
        // копия, пришедшая вчетверо реже, с другим рядом — чаще всего порченная лентой (ОРТ 2002, 453: 20 копий
        // против одной «0 г бнт"  Жб  йибе»): она вливается, и голос частой перевешивает. Ряд текста, другой больше
        // чем в 10 знаках у версий, пришедших примерно одинаково часто, — уже другая страница, сколько бы остальных
        // рядов ни совпало: ТЕЛЕИНФ 100 крутит под 0000 четыре анонса в рядах 11-14 при общих 20 рядах, и
        // посимвольное голосование склеивало их в «НАСТАБИДЬНОС БАПНАИЛ»
        bool strict = a.n < 4 * b.n;
        int eq = 0, tot = 0;
        for (int r = 0; r <= 24; r++) {
            auto ia = a.rows.find(r), ib = b.rows.find(r);
            if (ia == a.rows.end() || ib == b.rows.end()) continue;
            // by the text cells: a mosaic logo before a headline (Интер 2002 page 100) no longer hides the headline
            if (strict && r >= 1 && r <= 23 &&
                ((!mosaic(ia->second) && !mosaic(ib->second) && textDiff(ia->second, ib->second) > 10) ||
                 (twoTexts((size_t)a.n, (size_t)b.n) && textDist(ia->second, ib->second) > 10)))
                return 0.0;
            for (int k = 0; k < 40; k++) eq += ia->second[k] == ib->second[k];
            tot += 40;
        }
        return tot >= 200 ? (double)eq / tot : 0.0;
    };
    // частые версии первыми: представитель группы — та, что пришла чаще всех
    std::vector<int> order(in.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int x, int y) { return in[x].n > in[y].n; });
    std::vector<std::vector<int>> cl;
    for (int i : order) {
        int best = -1; double bs = 0;
        for (int c = 0; c < (int)cl.size(); c++) { double s = sim(in[cl[c][0]], in[i]); if (s > bs) { bs = s; best = c; } }
        if (best >= 0 && bs >= 0.85) cl[best].push_back(i);
        else cl.push_back({i});
    }
    std::vector<Version> out;
    for (auto &c : cl) {
        Version v = in[c[0]];
        double t = v.t; int n = 0;
        std::map<int, std::vector<std::pair<const R40 *, int>>> mem;
        for (int i : c) {
            n += in[i].n; t = std::min(t, in[i].t);
            for (auto &rb : in[i].rows) mem[rb.first].push_back({&rb.second, in[i].n});
        }
        // ряды версий уже проголосованы (бит чётности снят): vote() с проверкой чётности здесь выбросил бы
        // каждый знак с чётным числом единиц (о, е, т, р, и, «0» — ТВ6 2000, 100/0002 вышла наполовину пустой)
        // ряд, который есть только у одной версии группы, тоже остаётся (НТВ 1996, 133: «банков мира на закрытие NYSE»
        // пришёл не в той версии, что чаще всех)
        for (auto &kv : mem) {
            if (kv.second.size() > 1) v.rows[kv.first] = vote_clean(kv.second);
            else if (!v.rows.count(kv.first)) v.rows[kv.first] = *kv.second[0].first;
        }
        // копий ряда — наибольшее по версиям группы (c версии — копии всего кластера ряда, так что не суммируем): с
        // копиями одного представителя ряд, пришедший в других версиях, получал 0, и проход «чужие ряды» отдавал его
        // соседней странице (НТВ 132/133 «ОТКРЫТИЯ ЗАКРЫТИЯ»)
        for (int i : c)
            for (auto &rb : in[i].rows) {
                if (rb.first == 0) continue;
                auto ci = in[i].c.find(rb.first);
                int k = ci == in[i].c.end() ? 1 : ci->second;
                auto &dst = v.c[rb.first];
                dst = std::max(dst, k);
            }
        v.t = t; v.n = n;
        out.push_back(v);
    }
    // склейка двух страниц карусели (НТВ 1996, 160: ряд 3 от одной страницы, ряд 4 от другой, ни одного своего ряда)
    // теперь не растворяется в похожей версии - она убирается, когда каждый её ряд текста есть у одной из двух
    // версий, пришедших не реже, а от каждой из них она в каком-то ряду отличается
    auto textRow = [&](int r, const Row &x) {
        if (r < 1 || r > 23 || mosaic(x)) return false;
        int n = 0; for (u8 c : x) n += (c & 0x7F) != 0x20; return n >= 12;
    };
    // -1: в w нет ряда, 0: тот же текст, 1: другой
    auto rel = [&](const Version &v, const Version &w, int r) {
        auto it = w.rows.find(r);
        if (it == w.rows.end()) return -1;
        return textDiff(v.rows.at(r), it->second) > 10 ? 1 : 0;
    };
    std::vector<char> splice(out.size(), 0);
    for (size_t i = 0; i < out.size(); i++)
        for (size_t a = 0; a < out.size() && !splice[i]; a++)
            for (size_t b = a + 1; b < out.size() && !splice[i]; b++) {
                if (a == i || b == i || splice[a] || splice[b] || out[a].n < out[i].n || out[b].n < out[i].n) continue;
                bool covered = true, offA = false, offB = false; int rows = 0;
                for (auto &rb : out[i].rows) {
                    if (!textRow(rb.first, rb.second)) continue;
                    rows++;
                    int ra = rel(out[i], out[a], rb.first), rbb = rel(out[i], out[b], rb.first);
                    if (ra != 0 && rbb != 0) { covered = false; break; }
                    offA |= ra == 1; offB |= rbb == 1;
                }
                if (covered && rows >= 2 && offA && offB) splice[i] = 1;
            }
    std::vector<Version> kept;
    for (size_t i = 0; i < out.size(); i++) if (!splice[i]) kept.push_back(out[i]);
    out.swap(kept);
    std::stable_sort(out.begin(), out.end(), [](const Version &a, const Version &b) { return a.t < b.t; });
    return out;
}
}

PagesBuild export_pages(const std::vector<Packet42> &st, const ExportOpts &o, Progress &pr) {
    const long N = (long)st.size();
    const u8 *sure = o.sure && o.sure->size() == st.size() * 42 ? o.sure->data() : nullptr;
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
    std::map<int, int> last;
    std::vector<std::pair<std::string, std::shared_ptr<Seg>>> orphans;
    std::vector<std::shared_ptr<Seg>> loose;
    std::map<int, std::string> lasthdr;
    std::map<std::string, Counter<std::string>> follow;
    std::map<const SegRows *, int> txNat;   // a transmission's national option (C12-C14 of its header)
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
            RowIn h; for (int k = 0; k < 8; k++) h[k] = 0x20; memcpy(&h[8], p + 10, 32);
            if (sure) memcpy(&h.sure[8], sure + i * 42 + 10, 32);
            rows->push_back({0, h});
            { int c = H(p[9]); if (c >= 0) txNat[rows.get()] = national_of(c); }
            tx[pid].push_back({i, rows, ok ? sub_code(sc) : "", ok});
            auto s = std::make_shared<Seg>(); s->has_pid = true; s->pid = pid; s->rows = rows; s->i = i;
            cur[mag] = s; last[mag] = 0;
        } else if (row >= 1 && row <= 24) {
            auto it = cur.find(mag);
            if (it == cur.end() || !it->second) continue;
            RowIn r; memcpy(r.data(), p + 2, 40);
            if (sure) memcpy(r.sure.data(), sure + i * 42 + 2, 40);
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
                if (!rep) cur[mag] = nullptr;
                continue;
            }
            it->second->rows->push_back({row, r}); last[mag] = row;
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
    auto numbered_subs = [](const std::vector<Tx> &T) {
        Counter<std::string> copies;
        for (auto &t : T) if (t.has_sub) copies.add(t.sub);
        std::map<int, std::map<std::string, std::set<int>>> byMM;
        for (auto &t : T) {
            if (!t.has_sub || copies.get(t.sub) < 2) continue;
            for (auto &rb : *t.rows) {
                if (rb.first < 0 || rb.first > 24) continue;
                std::string text; for (u8 c : rb.second) text += (char)(c & 0x7F);
                auto dg = [&](size_t j) { return j < text.size() && text[j] >= '0' && text[j] <= '9'; };
                for (size_t i = 0; i < text.size(); i++) {
                    if (!dg(i) || (i > 0 && (dg(i - 1) || text[i - 1] == '/'))) continue;
                    int a = text[i] - '0'; size_t slash = i + 1;
                    if (dg(slash)) { a = a * 10 + text[slash] - '0'; slash++; }
                    if (slash + 2 >= text.size() || text[slash] != '/' || !dg(slash + 1) || !dg(slash + 2)) continue;
                    size_t end = slash + 3;
                    if (end < text.size() && (dg(end) || text[end] == '/')) continue;
                    int b = (text[slash + 1] - '0') * 10 + text[slash + 2] - '0';
                    if (a <= b && b >= 2 && b <= 99) byMM[b][t.sub].insert(a);
                }
            }
        }
        for (auto &mm : byMM) {
            if (mm.first < 4) continue;
            std::set<std::string> subs; std::set<int> values;
            for (auto &sb : mm.second) {
                if (sb.first.size() != 4 || sb.first[2] < '0' || sb.first[2] > '9' || sb.first[3] < '0' || sb.first[3] > '9') continue;
                int value = (sb.first[2] - '0') * 10 + sb.first[3] - '0';
                if (value < 1 || value > mm.first || !sb.second.count(value)) continue;
                subs.insert(sb.first); values.insert(value);
            }
            bool complete = values.size() == mm.first;
            for (int value = 1; value <= mm.first; value++) complete &= values.count(value);
            if (complete) return subs;
        }
        return std::set<std::string>();
    };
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
    auto assign_subs = [&](const std::vector<Tx> &T, const std::set<std::string> &numbered, const std::set<std::string> &carousel) {
        std::vector<TT> out;
        Counter<std::string> main;
        for (auto &t : T) if (t.has_sub) main.add(t.sub);
        if (main.empty()) { for (auto &t : T) out.push_back({t.i, t.rows, "0000"}); return out; }
        std::set<std::string> kn;
        long top = main.top().second;
        // субкод, встретившийся в единицы раз на сотню (0x2B вместо 0x15 — сбитый бит на ленте), — не подстраница
        for (auto &kv : main.v)
            if (((kv.second >= MIN_TX || (kv.second >= 2 && numbered.count(kv.first))) && kv.second * 10 >= top) || carousel.count(kv.first)) kn.insert(kv.first);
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

    // карусель под одним субкодом (777 ГЦРТ: десятки разных страниц, каждая приходит кусками по 3-7 строк):
    // передача принадлежит той странице, чьи строки она повторяет. Строка с тем же номером, но другим
    // содержимым — уже другая страница. Обычную страницу, где передачи повторяют друг друга, не трогаем.
    auto split_rotation = [&](const std::vector<TT> &T) {
        std::vector<std::vector<TT>> one{T};
        if (T.size() < 4) return one;
        auto agree = [](const TT &a, const TT &b, int &eq, int &diff) {
            eq = diff = 0;
            for (auto &ra : *a.rows)
                for (auto &rb : *b.rows) if (rb.first == ra.first) {
                    int d = 0; for (int k = 0; k < 40; k++) d += ra.second[k] != rb.second[k];
                    if (d <= 6) eq++; else diff++;
                    break;
                }
        };
        int eq, diff, same = 0;
        for (auto &t : T) { agree(T[0], t, eq, diff); if (eq >= 1 && diff == 0) same++; }
        if (same * 4 >= (int)T.size() * 3) return one;      // 75% и больше повторяют первую — обычная страница
        // связные компоненты передач: две передачи — одна страница, если у них есть общая строка с тем же
        // содержимым и нет строки с тем же номером, но другим содержимым. Кусок, у которого общих строк нет
        // ни с кем, остаётся своей страницей (его строки не подмешиваются к чужим).
        int n = (int)T.size();
        std::vector<int> par(n);
        for (int i = 0; i < n; i++) par[i] = i;
        auto root = [&](int x) { while (par[x] != x) { par[x] = par[par[x]]; x = par[x]; } return x; };
        for (int i = 0; i < n; i++)
            for (int j = i + 1; j < n; j++) {
                int e, d; agree(T[i], T[j], e, d);
                if (e >= 1 && d == 0) { int a = root(i), b = root(j); if (a != b) par[a] = b; }
            }
        std::map<int, std::vector<TT>> by;
        for (int i = 0; i < n; i++) by[root(i)].push_back(T[i]);
        std::vector<std::vector<TT>> cl;
        for (auto &kv : by) cl.push_back(kv.second);
        return cl;
    };
    std::string curPid;   // страница, которую сейчас строим (для TR_PB_DEBUG)
    // minRow: copies a row must have to be taken (1 for a subpage of a carousel sent once or twice)
    auto build = [&](const std::vector<TT> &T, int minRow) {
        struct Cl { const R40 *rep; std::vector<const RowIn *> mem; };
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
                    if (rb.first < 0 || rb.first > 24) continue;   // и шапка: у 5-го канала «100 ТхТ-ТЕКСТ  01/20» — в строке 0
                    std::string t; for (u8 c : rb.second) t += (char)(c & 0x7F);
                    for (size_t i = 0; i + 5 <= t.size(); i++) {
                        auto dg = [&](size_t j) { return j < t.size() && t[j] >= '0' && t[j] <= '9'; };
                        if (!dg(i) || !dg(i + 1) || t[i + 2] != '/' || !dg(i + 3) || !dg(i + 4)) continue;
                        if ((i > 0 && (dg(i - 1) || t[i - 1] == '/')) || dg(i + 5) || (i + 5 < t.size() && t[i + 5] == '/')) continue;
                        int a = (t[i] - '0') * 10 + t[i + 1] - '0', b = (t[i + 3] - '0') * 10 + t[i + 4] - '0';
                        // «00/20» — тоже счётчик: 5-й канал нумерует подстраницы с нуля
                        if (a >= 0 && a <= b && b >= 2 && b <= 99) { mm = b; return a; }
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
                // two pages under one number and subcode in two languages: Gulfax 1996 601 is an Arabic page (C12-C14
                // 111) and an English one (000) in turn, and their rows were mixed into one. With no counter of its
                // own, a page whose transmissions say two national options (each at least minRow times) takes the
                // option for its counter
                if (!bestMM) {
                    std::map<int, int> nats;
                    std::vector<int> nk(T.size(), -1);
                    for (size_t k = 0; k < T.size(); k++) {
                        auto it = txNat.find(T[k].rows.get());
                        if (it != txNat.end()) { nk[k] = it->second; nats[it->second]++; }
                    }
                    int big = 0;
                    for (auto &kv : nats) big += kv.second >= std::max(minRow, 2);
                    if (big >= 2)
                        for (size_t k = 0; k < T.size(); k++) if (nk[k] >= 0 && nats[nk[k]] >= std::max(minRow, 2)) ctr[k] = 200 + nk[k];
                }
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
                    // a capture that loses frames cuts some transmissions short (1tv.vbi 101: 12-18 rows of 23 in
                    // half of them), and the texts its right column turns through were gathered row by row into
                    // snapshots that mixed them. Whole too when three transmissions at least, and a third of all,
                    // brought 80% of the rows: a torn tape (tvinfoorm), where few come whole, stays as it was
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
                    bool textDiffers = false;
                    for (auto &kv : sig) {
                        auto it = gs[g].sig.find(kv.first);
                        if (it == gs[g].sig.end()) continue;
                        common++; same += it->second == kv.second;
                        // a row of other text (more than 10 characters) is another page, however many rows agree: Интер 2002
                        // page 100 turns 4 headline sets (rows 2-4) under 0000, and tape noise made 20 rows "varying",
                        // so 17 of 20 agreed and the four pages were voted into one («МИДГИЛЬСКИЕ НЧЕАЫЕ»)
                        if (it->second != kv.second && whole) {
                                                        const auto &cp = reps[kv.first][kv.second], &cq = reps[kv.first][it->second];
                            if (twoTexts(cp.mem.size(), cq.mem.size()) && textDist(*cp.rep, *cq.rep) > 10) textDiffers = true;
                        }
                    }
                    if (textDiffers && !sameCtr) continue;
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
                            const auto &cp = reps[kv.first][kv.second], &cq = reps[kv.first][it->second];
                            const R40 &p = *cp.rep, &q = *cq.rep;
                            if ((!mosaic(p) && !mosaic(q) && dist(p, q) > 10) ||
                                (twoTexts(cp.mem.size(), cq.mem.size()) && textDist(p, q) > 10)) { differ = true; break; }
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
            if (getenv("TR_PB_DEBUG"))
            {
                fprintf(stderr, "PB %s: T=%zu ctrs=%zu whole=%d rotation=%d real=%zu gs=%zu varyAll=%zu\n", curPid.c_str(), T.size(), ctrs.size(), (int)whole,
                        (int)rotation, real.size(), gs.size(), varyAll.size());
                if (getenv("TR_PB_DEBUG")[0] == '2')
                    for (auto &g : gs) {
                        fprintf(stderr, "   group mem=%zu sig rows:", g.mem.size());
                        for (auto &kv : g.sig) fprintf(stderr, " %d/%d", kv.first, kv.second);
                        fprintf(stderr, "\n");
                    }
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
                    if (g->ctr >= 200 && g->ctr < 208) v.nat = g->ctr - 200;   // told apart by the national option
                    else {
                        std::map<int, int> gnat;
                        int gtot = 0;
                        for (size_t k : g->mem) {
                            auto it = txNat.find(T[k].rows.get());
                            if (it != txNat.end()) { gnat[it->second]++; gtot++; }
                        }
                        if (gtot > 0) {
                            int bn = -1, bc = 0;
                            for (auto &kv : gnat) if (kv.second > bc) { bc = kv.second; bn = kv.first; }
                            if (bn >= 0 && bc * 2 > gtot) v.nat = bn;
                        }
                    }
                    v.t = round(T[g->mem[0]].i / 650.0 * 10) / 10;
                    Row h; std::copy(hdr0.begin(), hdr0.end(), h.begin()); v.rows[0] = h;
                    std::map<int, std::map<int, int>> cnt;   // row -> cluster -> transmissions of this group
                    std::map<int, std::map<int, std::vector<const RowIn *>>> own;   // row -> cluster -> this group's copies
                    for (size_t k : g->mem) {
                        for (auto &rc : lab[k]) if (rc.first != 0) cnt[rc.first][rc.second]++;
                        auto &L = lab[k]; auto &R = *T[k].rows;
                        for (size_t j = 0; j < R.size() && j < L.size(); j++) own[R[j].first][L[j].second].push_back(&R[j].second);
                    }
                    // the header of this page's own transmissions (its counter "2/5")
                    if (own.count(0)) {
                        const std::vector<const RowIn *> *hb = nullptr;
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
        for (int k = (int)snaps.size() - 2; k >= 0; k--) {
            // недостающие ряды подтягиваем только у соседа той же страницы: на карусели (777 ГЦРТ) соседний
            // снимок — уже другая страница, и её ряды в чужой кадр не годятся
            int same = 0, both = 0;
            for (auto &rc : snaps[k + 1].st) {
                int ci = st_get(snaps[k].st, rc.first);
                if (ci < 0) continue;
                both++;
                if (near4(vote(reps[rc.first][ci].mem), vote(reps[rc.first][rc.second].mem))) same++;
            }
            if (both && same * 2 < both) continue;
            for (auto &rc : snaps[k + 1].st) if (st_get(snaps[k].st, rc.first) < 0) snaps[k].st.push_back(rc);
        }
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
    // обычный путь страницы: субкоды, карусель по содержимому, версии
    auto build_page = [&](const std::vector<Tx> &received, std::vector<Version> &out) {
        const std::vector<Tx> src = mend_subs(received);
        const size_t from = out.size();
        std::set<std::string> numbered = numbered_subs(src), carousel = carousel_subs(src);
        std::map<std::string, std::vector<TT>> by;
        for (auto &t : assign_subs(src, numbered, carousel)) by[t.sub].push_back(t);
        if (getenv("TR_PB_DEBUG") && curPid == "100")
            for (auto &sb2 : by) fprintf(stderr, "  sub[%s] n=%zu\n", sb2.first.c_str(), sb2.second.size());
        for (auto &sb : by) {
            int min_tx = numbered.count(sb.first) ? 2 : MIN_TX;
            bool rare = (int)sb.second.size() < MIN_TX && carousel.count(sb.first);
            if ((int)sb.second.size() < min_tx && by.size() > 1 && !rare) continue;
            std::vector<Version> snaps;
            auto groups = split_rotation(sb.second);
            auto build_groups = [&](int minRow) {
                snaps.clear();
                int gi = 0;
                for (auto &g : groups) {
                    auto part = build(g, minRow);
                    // кадры карусели не подмешиваем друг к другу: rot >= 0 говорит merge_pages, что это отдельная страница
                    if (groups.size() > 1) for (auto &v : part) v.rot = gi;
                    snaps.insert(snaps.end(), part.begin(), part.end());
                    gi++;
                }
            };
            build_groups(rare ? 1 : MIN_ROW);
            // a subpage of a carousel whose every transmission has another text (share prices: 209/0005 of capture
            // 232625): no row came twice and only headers were left, filled with the rows of other subpages
            if (!rare && carousel.count(sb.first) &&
                std::none_of(snaps.begin(), snaps.end(), [](const Version &v) { return v.rows.size() > (v.rows.count(0) ? 1u : 0u); }))
                build_groups(1);
            // кусок карусели из одной передачи, все ряды которой испорчены лентой, даёт версию из одного заголовка
            // (ТВ6 2000, 100: три пустых кадра между настоящими); она пустая, пока есть версия с рядами
            {
                auto empty = [](const Version &v) { for (auto &rb : v.rows) if (rb.first >= 1 && rb.first <= 24) return false; return true; };
                bool full = std::any_of(snaps.begin(), snaps.end(), [&](const Version &v) { return !empty(v); });
                if (full) snaps.erase(std::remove_if(snaps.begin(), snaps.end(), empty), snaps.end());
            }
            if (snaps.size() > 1) snaps = cluster_rotations(snaps);
            if (snaps.size() == 1 && carousel.count(sb.first)) add_late_rows(sb.second, snaps[0]);
            for (auto &s : snaps) { s.s = sb.first; s.byOrder = rare; }
            out.insert(out.end(), snaps.begin(), snaps.end());
        }
        mark_not_sent(by, out, from);
    };
    for (auto &kv : tx) {
        if ((int)kv.second.size() < MIN_TX) continue;
        curPid = kv.first;
        std::vector<Version> out;
        // карусель, которая нумерует себя в шапке («100 ТхТ-ТЕКСТ 04/20»): счётчик важнее субкода — редкие подкоды
        // иначе отбрасываются как шум от ленты, а подстраницы под одним 0000 сливаются в одну
        bool byCounter = false;
        {
            std::map<int, std::vector<const Tx *>> byCtr;
            std::map<int, int> mmOf, mmCnt;
            size_t nRow0 = 0;
            for (auto &t : kv.second) {
                if (!t.rows || t.rows->empty() || t.rows->front().first != 0) continue;
                nRow0++;
                int mm = 0, c = header_counter(*t.rows, mm);
                if (c >= 0) { byCtr[c].push_back(&t); mmOf[c] = mm; mmCnt[mm]++; }
            }
            int bestMM = 0; long bn = 0;
            for (auto &x : mmCnt) if (x.second > bn) { bn = x.second; bestMM = x.first; }
            int gn = 0; for (auto &x : byCtr) if (mmOf[x.first] == bestMM) gn++;
            // счётчик считается настоящим, если он есть у большинства передач с шапкой и даёт хотя бы две подстраницы
            if (getenv("TR_PB_DEBUG"))
                fprintf(stderr, "CTR %s: segs=%zu row0=%zu byCtr=%zu bn=%ld mm=%d gn=%d\n",
                        kv.first.c_str(), kv.second.size(), nRow0, byCtr.size(), bn, bestMM, gn);
            if (bestMM && gn >= 2 && bn >= 3) {
                byCounter = true;
                std::set<long> used;
                for (auto &x : byCtr) {
                    if (mmOf[x.first] != bestMM) continue;
                    std::vector<Version> vs;
                    for (auto *t : x.second) {
                        Version v; v.t = t->i; v.n = 1;
                        for (auto &rb : *t->rows) { R40 r = rb.second; for (auto &c2 : r) c2 &= 0x7F; v.rows[rb.first] = r; }
                        vs.push_back(v);
                        used.insert(t->i);
                    }
                    std::string sub = x.second[0]->has_sub ? x.second[0]->sub : "0000";
                    if (vs.size() == 1) { vs[0].s = sub; out.push_back(vs[0]); continue; }
                    for (auto &v : cluster_rotations(vs)) { v.s = sub; out.push_back(v); }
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
    // чужие ряды: a row the same on two pages of a tape is kept where it came most often (a header lost on the
    // tape gives one page's rows to the one before) - but not in a stream without errors, and not when the
    // page has the row in two versions or subpages of its own (a logo on 101 and 109, Polsat 2012)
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
        if (o.clean) break;
        auto &L = kv.second;
        int best = 0; for (auto &e : L) best = std::max(best, e.c);
        std::set<std::string> bestp, allp;
        std::map<std::string, int> versions;
        for (auto &e : L) { allp.insert(e.pid); versions[e.pid]++; if (e.c == best) bestp.insert(e.pid); }
        if (allp.size() < 2) continue;
        for (auto &e : L)
            if (!bestp.count(e.pid) && e.c * 3 <= best && versions[e.pid] < 2) { e.sn->rows.erase(kv.first.first); e.sn->c.erase(kv.first.first); dropped++; }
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
        // a header sent again and again with no rows (Інтер 2002, 498: 3-4 bare headers before each subpage) gives a
        // version of the header alone; the rows shared by the subpages then made it a page of rows 0-2 that the viewer
        // showed in place of the text. Left out while the subpage has a version with rows of its own
        {
            auto bare = [](const Version &v) { if (!v.notSent.empty()) return false; for (auto &rb : v.rows) if (rb.first >= 1 && rb.first <= 24) return false; return true; };
            std::set<std::string> withRows;
            for (auto &s : G) if (!bare(s)) withRows.insert(s.s);
            for (auto &s : F) if (!bare(s)) withRows.insert(s.s);
            G.erase(std::remove_if(G.begin(), G.end(), [&](const Version &v) { return bare(v) && withRows.count(v.s); }), G.end());
        }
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
    auto line_std = [&](long f, int l) {
        const u8 *y = v + ((uint64_t)f * lpf + l) * SPL;
        double s = 0, s2 = 0;
        for (int k = 0; k < SPL; k++) { s += y[k]; s2 += (double)y[k] * y[k]; }
        double m = s / SPL; return sqrt(std::max(0.0, s2 / SPL - m * m));
    };
    std::vector<int> DATA;
    {
        long step = std::max(1L, nfr / 300); std::vector<int> cnt(lpf, 0), pk(lpf, 0); int ns = 0;
        for (long f = 0; f < nfr; f += step) {
            ns++;
            for (int l = 0; l < lpf; l++) { cnt[l] += line_std(f, l) > 20; pk[l] += lp.at(f, l) >= 0; }
        }
        // teletext lines: those that gave packets. A line with a signal and never a packet is a test signal or picture
        // (Интер 2002, SAA713x: lines 17 / 18 VITS and the picture lines made «unreadable 57%» of a clean recording)
        for (int l = 0; l < lpf; l++) if (ns && pk[l] > 0.02 * ns) DATA.push_back(l);
        if (DATA.empty()) for (int l = 0; l < lpf; l++) if (ns && cnt[l] > 0.02 * ns) DATA.push_back(l);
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
                bool sig = line_std(f, l) > 20, g = lp.at(f, l) >= 0;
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

static bool sparse_stream(const std::vector<Packet42> &st) {
    std::map<std::tuple<int, int, int>, int> cnt;
    std::map<std::tuple<int, int, int, int, int, int, int>, int> subs;
    long headers = 0;
    for (auto &p : st) {
        int a = H(p[0]), b = H(p[1]);
        if (a < 0 || b < 0 || ((a >> 3) | (b << 1)) != 0) continue;
        cnt[{a & 7, p[2], p[3]}]++;
        subs[{a & 7, p[2], p[3], p[4], p[5], p[6], p[7]}]++;
        headers++;
    }
    if (cnt.empty()) return false;
    std::vector<double> v; for (auto &kv : cnt) v.push_back(kv.second);
    long single = 0; for (auto &kv : subs) single += kv.second == 1;
    return median(v) < 6 || single * 10 >= headers * 9;
}
// no transmission errors: the display rows keep odd parity in (nearly) every byte - DVB, a cleaned stream
static bool clean_stream(const std::vector<Packet42> &st) {
    long bytes = 0, bad = 0;
    for (auto &p : st) {
        int a = H(p[0]), b = H(p[1]);
        if (a < 0 || b < 0) { bad += 40; bytes += 40; continue; }
        int row = (a >> 3) | (b << 1);
        if (row < 1 || row > 24) continue;
        for (int k = 2; k < 42; k++) { bytes++; bad += popcount8(p[k]) % 2 == 0; }
    }
    return bytes > 40 * 500 && bad * 2000 < bytes;
}
static long headers(const std::vector<Packet42> &st) {
    long n = 0;
    for (auto &p : st) { int a = H(p[0]), b = H(p[1]); if (a >= 0 && b >= 0 && ((a >> 3) | (b << 1)) == 0) n++; }
    return n;
}

void build_project(const std::string &t42_in, const std::string &out, const std::string &lines_npy, int lpf,
                   const std::string &vbi, Progress &pr, const Bytes *sure34) {
    std::string T42 = abspath(t42_in), SOURCE = T42;
    Bytes sure;
    make_dirs(out);
    if (!is_dir(out))   // the folder is made here, and a refusal said plainly, not "No such file or directory" later
        throw std::runtime_error("cannot create the folder " + out + ": Windows did not let it be made.\n\n"
                                 "Choose another folder (for example on the Desktop) and repeat.");
    uint64_t sz = file_size(T42);
    if (ends_with_i(T42, ".t34") || (sz % 42 && !(sz % 34))) {
        pr.step("converting .t34 (525 lines, 32 characters per row) to .t42");
        std::string conv = path_join(out, "stream.t42");
        pr.log(fmt("packets %d", t34_to_t42(T42, conv, pr, sure34, &sure)));
        T42 = conv;
    }
    auto st = read_t42(T42);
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
    // a stream with almost no headers is noise; a file of one or two pages (25-26 packets at Level 1,
    // up to ~45+ packets at Level 2.5 with X/26/0..15 + X/27 + X/28) is those pages
    {
        const size_t h = headers(st);
        if (h == 0 || (h < 3 && st.size() > 80 * h))
            throw std::runtime_error("The stream has almost no page headers \xE2\x80\x94 there is nothing to build pages from.");
    }
    bool sparse = sparse_stream(st);
    pr.step(std::string("building pages") + (sparse ? " (pages repeat rarely \xE2\x80\x94 a cleaned stream or a short recording: each page is taken from its first copy)" : ""));
    ExportOpts fo; fo.field_reset = false; fo.sparse = sparse; fo.clean = clean_stream(st);
    if (!sure.empty()) fo.sure = &sure;
    PagesBuild full = export_pages(st, fo, pr);
    PagesBuild good = full;
    if (skip) {
        ExportOpts go; go.sparse = sparse; go.clean = fo.clean; go.lines = &lp; go.field = lpf / 2; go.sure = fo.sure;
        good = export_pages(st, go, pr);
    }
    PagesBuild merged = merge_pages(good, full, ex, pr);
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
