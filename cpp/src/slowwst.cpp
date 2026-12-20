#include "slowwst.h"
#include "nabts/teletext.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

namespace {
constexpr double kStep = 364.0 / 353;   // samples a bit
constexpr double kFirst = 0;
constexpr int kBytes = 33, kBits = kBytes * 8;

struct Tables {
    uint8_t far[256], word[256], odd[256];   // Hamming 8/4: bits from the nearest word, that word
    Tables()
    {
        for (int i = 0; i < 256; i++) {
            far[i] = 9; word[i] = 0;
            for (int w = 0; w < 16; w++) {
                int n = 0;
                for (int x = i ^ ham::enc[w]; x; x &= x - 1) n++;
                if (n < far[i]) { far[i] = (uint8_t)n; word[i] = (uint8_t)w; }
            }
            int n = 0;
            for (int x = i; x; x &= x - 1) n++;
            odd[i] = n & 1;
        }
    }
};
const Tables& T() { static const Tables t; return t; }

int cost(const uint8_t* o)   // how far 32 bytes are from a packet
{
    const Tables& t = T();
    const bool header = t.word[o[1]] == 0 && !(t.word[o[0]] & 8);
    int c = (t.far[o[0]] + t.far[o[1]]) * 4, k = 2;
    if (header) for (; k < 10; k++) c += t.far[o[k]] * 3;
    for (; k < 32; k++) c += !t.odd[o[k]] * 2;
    return c;
}

struct Soft {                 // bits with their certainty, summed over copies
    float v[kBits] = {0};
    int n = 0;
    void add(const Soft& s) { for (int i = 0; i < kBits; i++) v[i] += s.v[i]; n += s.n; }
    // share of certainty on which two agree, over the bytes [a, b)
    double like(const Soft& s, int a, int b) const
    {
        double same = 0, all = 0;
        for (int i = a * 8; i < b * 8; i++) {
            double w = std::min(std::fabs(v[i]) / n, std::fabs(s.v[i]) / s.n);
            all += w;
            if ((v[i] > 0) == (s.v[i] > 0)) same += w;
        }
        return all > 0 ? same / all : 0;
    }
    int hamming(int at) const
    {
        int best = 0;
        float top = -1e9f;
        for (int w = 0; w < 16; w++) {
            float x = 0;
            for (int k = 0; k < 8; k++) x += (ham::enc[w] >> k & 1) ? v[at * 8 + k] : -v[at * 8 + k];
            if (x > top) { top = x; best = w; }
        }
        return best;
    }
    uint8_t byte(int at) const
    {
        int c = 0;
        for (int k = 0; k < 8; k++) c |= (v[at * 8 + k] > 0) << k;
        return (uint8_t)c;
    }
    uint8_t letter(int at) const   // odd parity: the least certain bit turned when it is wrong
    {
        int c = 0, weak = 0;
        for (int k = 0; k < 8; k++) {
            c |= (v[at * 8 + k] > 0) << k;
            if (std::fabs(v[at * 8 + k]) < std::fabs(v[at * 8 + weak])) weak = k;
        }
        return (uint8_t)(T().odd[c] ? c : c ^ 1 << weak);
    }
};

int retime(const uint8_t* p, Soft& out)   // the cost of the best phase
{
    uint8_t b[272 + 4] = {0};
    for (int i = 0; i < 272; i++) b[i] = p[i >> 3] >> (i & 7) & 1;
    int best = 1 << 20, first = 0, last = 0;
    constexpr int kPhases = 22;          // the framing code was found before: the first bit is where it always is
    for (int ph = 0; ph < kPhases; ph++) {
        uint8_t o[32];
        double x = kFirst + ph * .05;
        for (int k = 0; k < 32; k++) {
            int c = 0;
            for (int q = 0; q < 8; q++, x += kStep) c |= (x < 0 ? 0 : b[std::min((int)x, 271)]) << q;
            o[k] = (uint8_t)c;
        }
        int c = cost(o);
        if (c < best) { best = c; first = last = ph; }
        else if (c == best && ph == last + 1) last = ph;
    }
    double x = kFirst + (first + last) * .025;
    for (int i = 0; i < kBits; i++, x += kStep) {
        // the samples in the bit by their distance from its middle: two at its edges that differ leave it open, and the
        // parity of the character decides
        const double middle = x - .5;
        out.v[i] = 0;
        for (int s = (int)std::floor(middle); s <= (int)std::floor(middle) + 1; s++)
            if (s >= 0 && s < 272) out.v[i] += (float)((b[s] ? 1 : -1) * std::max(.02, 1 - 1.5 * std::fabs(s - middle)));
    }
    out.n = 1;
    return best;
}

struct Text { Soft s; std::map<int, int> after; };   // a text of a row; after: the pages whose header came before it
struct Page {                 // one text of a page
    std::map<int, std::map<int, int>> rows;   // row (100 + first row: ends of three rows) -> its texts, how often
    int n = 0;
    int text(int row) const
    {
        auto h = rows.find(row);
        int best = -1, most = 0;
        if (h != rows.end()) for (auto& t : h->second) if (t.second > most) { most = t.second; best = t.first; }
        return best;
    }
};
struct Sent { int page; std::map<int, int> rows; };

bool same(const Soft& a, const Soft& b, int allowed)   // two copies of one text
{
    if (a.like(b, 3, 33) < .84) return false;
    int other = 0;                       // characters that differ in two certain bits
    for (int c = 3; c < 33; c++) {
        int k = 0;
        for (int i = c * 8; i < c * 8 + 8; i++)
            k += (a.v[i] > 0) != (b.v[i] > 0) && std::fabs(a.v[i]) > .5f * a.n && std::fabs(b.v[i]) > .5f * b.n;
        other += k >= 2;
    }
    return other <= allowed;
}

void put(Bytes& out, int mag, int row, const uint8_t* t32)
{
    out.push_back(ham::enc[(mag & 7) | (row & 1) << 3]);
    out.push_back(ham::enc[row >> 1]);
    out.insert(out.end(), t32, t32 + 32);
}
}  // namespace

SlowWst slowWst(const Bytes& d, const Bytes& clean)
{
    SlowWst r;
    const size_t n = d.size() / 34;
    auto slow = [&](size_t i, Soft& s) {
        const int c0 = cost(&d[i * 34]);
        if (c0 <= 6) return false;
        const int c = retime(&d[i * 34], s);
        return c <= 18 && c + 6 < c0;
    };
    if (clean.empty()) {   // is there such a signal at all? Noise passes for it in less than one packet of a hundred
        size_t seen = 0, found = 0;
        Soft s;
        for (size_t i = 0, step = std::max<size_t>(1, n / 20000); i < n; i += step) { seen++; found += slow(i, s); }
        if (found < 30 || found * 50 < seen) return r;
    }
    struct Packet { int mag, row; Soft s; };
    std::vector<Packet> all;
    r.rest.reserve(d.size());
    const size_t whole = clean.size() / 34;
    if (whole) r.rest = d;
    for (size_t i = 0; i < (whole ? whole : n); i++) {
        Packet p;
        if (whole) {
            for (int k = 0; k < kBits; k++) p.s.v[k] = clean[i * 34 + k / 8] >> (k & 7) & 1 ? 1.f : -1.f;
            p.s.n = 1;
        }
        if (whole || slow(i, p.s)) {
            const int a = p.s.hamming(0);
            p.mag = a & 7;
            p.row = a >> 3 | p.s.hamming(1) << 1;
            int digits = 0, zeros = 0;   // a header whose row number is damaged: digits follow, most of them 0
            for (int k = 2; k < 10; k++) { digits += T().far[p.s.byte(k)] <= 1; zeros += k > 3 && !p.s.hamming(k); }
            if (digits >= 7 && zeros >= 4) p.row = 0;
            all.push_back(p);
        }
        else r.rest.insert(r.rest.end(), &d[i * 34], &d[i * 34] + 34);
    }
    r.packets = all.size();

    size_t heads[8] = {0}, rows[8] = {0};
    for (auto& p : all) (p.row ? rows : heads)[p.mag]++;
    for (int m = 0; m < 8; m++) {
        if (heads[m] < 40) continue;
        if (rows[m] < heads[m]) {   // a magazine of data channels: headers only
            std::map<int, Soft> open;
            auto close = [&](int page, const Soft& s) {
                uint8_t q[34];
                q[0] = ham::enc[m]; q[1] = ham::enc[0]; q[2] = ham::enc[page & 15]; q[3] = ham::enc[page >> 4];
                for (int k = 4; k < 10; k++) q[k] = ham::enc[0];
                const int type = s.hamming(10);
                q[10] = ham::enc[type];
                for (int k = 11; k < 33; k++) q[k] = type == 15 && k < 13 ? ham::enc[s.hamming(k)] : s.letter(k);
                q[33] = 0x20;
                r.data.insert(r.data.end(), q, q + 34);
            };
            for (auto& p : all) {
                if (p.mag != m || p.row) continue;
                const int page = p.s.hamming(3) << 4 | p.s.hamming(2), type = p.s.hamming(10);
                if (type > 1 && type != 15) continue;
                auto it = open.find(page);
                if (it != open.end()) {   // sent again: the copies help each other
                    const Soft& o = it->second;
                    if (o.hamming(10) == type && (type != 15 || (o.hamming(11) == p.s.hamming(11) && o.hamming(12) == p.s.hamming(12))) &&
                        o.like(p.s, 11, 33) >= .88) { it->second.add(p.s); continue; }
                    close(page, o);
                    it->second = p.s;
                }
                else open[page] = p.s;
            }
            for (auto& kv : open) close(kv.first, kv.second);
            continue;
        }
        // rows first, each by itself: half of the packets are lost, the headers too
        std::map<int, std::vector<Text>> texts;
        std::map<int, Soft> titles;
        std::vector<Sent> sent;
        Sent cur;
        cur.page = -1;
        int last = 0;
        for (auto& p : all) {
            if (p.mag != m) continue;
            if (!p.row) {
                if (!cur.rows.empty()) sent.push_back(cur);
                cur = Sent();
                cur.page = p.s.hamming(3) << 4 | p.s.hamming(2);
                last = 0;
                titles[cur.page].add(p.s);
                continue;
            }
            int key = p.row, at = p.row;
            if (p.row > 21) continue;
            if (p.row == 20) { key = p.s.hamming(2); if (key % 3) continue; at = key + 2; key += 100; }
            else if (p.row == 21) { key = 118; at = 20; }
            if (at < last) {               // from the top again: another page, its header lost
                if (!cur.rows.empty()) sent.push_back(cur);
                cur = Sent();
                cur.page = -1;
            }
            last = at;
            auto& v = texts[key];
            int to = -1;
            double top = 0;
            for (size_t k = 0; k < v.size(); k++)
                if (same(v[k].s, p.s, key < 100 ? 3 : 0)) { double a = v[k].s.like(p.s, 3, 33); if (a > top) { top = a; to = (int)k; } }
            if (to < 0) { if (v.size() > 400) continue; to = (int)v.size(); v.push_back({}); }
            v[to].s.add(p.s);
            if (cur.page >= 0) v[to].after[cur.page]++;
            cur.rows[key] = to;
        }
        if (!cur.rows.empty()) sent.push_back(cur);
        // what was one text before enough copies of it came
        for (auto& kv : texts) {
            auto& v = kv.second;
            std::vector<int> to(v.size());
            for (size_t k = 0; k < v.size(); k++) {
                to[k] = (int)k;
                for (size_t j = 0; j < k; j++) {
                    if (to[j] != (int)j || !same(v[j].s, v[k].s, kv.first < 100 ? 3 : 0)) continue;
                    v[j].s.add(v[k].s);
                    for (auto& a : v[k].after) v[j].after[a.first] += a.second;
                    to[k] = (int)j;
                    break;
                }
            }
            for (auto& x : sent) { auto h = x.rows.find(kv.first); if (h != x.rows.end()) h->second = to[h->second]; }
        }
        auto home = [&](int key, int text) {   // the page a text belongs to
            const Text& x = texts[key][text];
            int best = -1, most = 0, sum = 0;
            for (auto& a : x.after) { sum += a.second; if (a.second > most) { most = a.second; best = a.first; } }
            return x.s.n >= 2 && most >= 2 && most * 2 > sum ? best : -1;
        };
        std::map<int, std::vector<Page>> pages;
        for (auto& x : sent) {
            std::map<int, std::map<int, int>> parts;   // by page: a header lost in between leaves rows of two pages together
            for (auto& q : x.rows) {
                int h = home(q.first, q.second);
                if (h < 0) h = texts[q.first][q.second].s.n >= 3 ? x.page : -1;   // a text of several pages, an empty row
                if (h >= 0) parts[h][q.first] = q.second;
            }
            for (auto& part : parts) {
                Page* to = nullptr;
                int top = 0;
                for (auto& y : pages[part.first]) {
                    int agree = 0, differ = 0;
                    for (auto& q : part.second) { int h = y.text(q.first); if (h >= 0) (h == q.second ? agree : differ)++; }
                    if (agree >= differ * 3 && agree > top) { top = agree; to = &y; }
                }
                if (!to) { pages[part.first].push_back({}); to = &pages[part.first].back(); }
                for (auto& q : part.second) to->rows[q.first][q.second]++;
                to->n++;
            }
        }
        for (auto& kv : pages) {
            auto& v = kv.second;
            // parts that do not contradict each other are one text
            for (bool more = true; more;) {
                more = false;
                for (size_t i = 0; i < v.size() && !more; i++)
                    for (size_t j = i + 1; j < v.size() && !more; j++) {
                        int agree = 0, differ = 0;
                        for (auto& q : v[j].rows) { int h = v[i].text(q.first); if (h >= 0) (h == v[j].text(q.first) ? agree : differ)++; }
                        if (agree < differ * 2 || (!agree && v.size() > 2)) continue;
                        for (auto& q : v[j].rows) for (auto& t : q.second) v[i].rows[q.first][t.first] += t.second;
                        v[i].n += v[j].n;
                        v.erase(v.begin() + j);
                        more = true;
                    }
            }
            std::stable_sort(v.begin(), v.end(), [](const Page& a, const Page& b) { return a.n > b.n; });
            const int most = v.empty() ? 0 : v[0].n;
            if (most < 3 || (kv.first & 15) > 9 || kv.first >> 4 > 9) continue;   // a number read wrong
            int sub = 0;
            v.erase(std::remove_if(v.begin(), v.end(), [](const Page& x) { return x.rows.size() < 4; }), v.end());
            for (auto& x : v) {
                if (x.n < 2 || sub == 79) break;
                sub++;
            }
            for (int k = 0; k < sub; k++) {
                uint8_t grid[24][40];
                bool have[24] = {false};
                memset(grid, 0x20, sizeof grid);
                for (auto& q : v[k].rows) {
                    const int key = q.first;
                    const Soft& x = texts[key][v[k].text(key)].s;
                    if (key < 100) {
                        for (int c = 0; c < 30; c++) grid[key][c] = x.letter(3 + c);
                        have[key] = true;
                    }
                    else for (int g = 0; g < (key == 118 ? 2 : 3); g++)
                        for (int c = 0; c < 10; c++) if (key - 100 + g) grid[key - 100 + g][30 + c] = x.letter(3 + g * 10 + c);
                }
                for (int c = 0; c < 22; c++) grid[0][8 + c] = titles[kv.first].letter(11 + c);
                uint8_t t[32];
                t[0] = ham::enc[kv.first & 15]; t[1] = ham::enc[kv.first >> 4];
                const int code = sub > 1 ? k + 1 : 0;
                t[2] = ham::enc[code % 10]; t[3] = ham::enc[code / 10 & 7];
                for (int c = 4; c < 8; c++) t[c] = ham::enc[0];
                memcpy(t + 8, grid[0] + 8, 24);
                Bytes one;
                put(one, m, 0, t);
                for (int row = 1; row < 24; row++) if (have[row]) put(one, m, row, grid[row]);
                for (int b = 0; b < 24; b += 4) {   // the last 8 characters of four rows, in the magazine 4 further on
                    for (int g = 0; g < 4; g++) memcpy(t + g * 8, grid[b + g] + 32, 8);
                    put(one, m + 4, b ? b : 1, t);
                }
                for (int c = 0; c < 3; c++) r.shown.insert(r.shown.end(), one.begin(), one.end());
                r.texts++;
            }
            r.pages += sub > 0;
        }
    }
    return r;
}
