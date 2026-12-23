#include "wstdata.h"
#include "finds.h"
#include "nabts/teletext.h"
#include "pricedata.h"
#include "slowwst.h"
#include "stargate.h"
#include "ui/util.h"
#include "wirecopy.h"
#include <algorithm>
#include <cstring>
#include <set>

namespace {
constexpr int kPageBytes = 760, kHead = 16;

bool oddParity(uint8_t c) { c ^= c >> 4; c ^= c >> 2; c ^= c >> 1; return c & 1; }

// n x n bytes, XOR of every row and column 7F. Lost bytes are found first (a line that lost one), then wrong ones
// (the row and the column that are wrong by the same bits)
bool mendGrid(uint8_t* g, char* known, int n)
{
    for (bool more = true; more;) {
        more = false;
        for (int l = 0; l < 2 * n; l++) {
            int lost = 0, at = 0;
            uint8_t x = 0x7F;
            for (int k = 0; k < n; k++) {
                int i = l < n ? l * n + k : k * n + l - n;
                if (known[i]) x ^= g[i]; else { lost++; at = i; }
            }
            if (lost == 1) { g[at] = x; known[at] = 1; more = true; }
        }
    }
    for (int i = 0; i < n * n; i++) if (!known[i]) return false;
    for (int step = 0; step <= n; step++) {
        std::vector<uint8_t> r(n, 0x7F), c(n, 0x7F);
        for (int i = 0; i < n * n; i++) { r[i / n] ^= g[i]; c[i % n] ^= g[i]; }
        int bi = -1, bj = -1, wrong = 0;
        for (int i = 0; i < n; i++) wrong += (r[i] != 0) + (c[i] != 0);
        if (!wrong) return true;
        for (int i = 0; i < n && bi < 0; i++)
            for (int j = 0; j < n && r[i]; j++) if (r[i] == c[j]) { bi = i; bj = j; break; }
        if (bi < 0) return false;
        g[bi * n + bj] ^= r[bi];
    }
    return false;
}
}  // namespace

bool wstDataHeader(const uint8_t* p)
{
    // the checks of the 16 bytes; one or two lines may be damaged
    int bad = 0;
    for (int i = 0; i < 4; i++) {
        uint8_t r = 0x7F, c = 0x7F;
        for (int k = 0; k < 4; k++) { r ^= p[10 + i * 4 + k] & 0x7F; c ^= p[10 + k * 4 + i] & 0x7F; }
        bad += (r != 0) + (c != 0);
    }
    return bad <= 2;
}

void WstDataPages::packet(const uint8_t* p)
{
    n_++;
    int a = ham::dec[p[0]], b = ham::dec[p[1]];
    if (a < 0 || b < 0) return;
    int m = a & 7, r = (a >> 3) | (b << 1);
    Tx& t = open_[m];
    if (r == 0) {
        close(m);
        if (headOpen_[m]) heads_[m].push_back(head_[m]);
        headOpen_[m] = false;
        int units = ham::dec[p[2]], tens = ham::dec[p[3]];
        if (units < 0 || tens < 0) return;
        head_[m].page = (m ? m : 8) << 8 | tens << 4 | units;
        memcpy(head_[m].b.data(), p + 10, 24);
        head_[m].alone = true;
        headOpen_[m] = true;
        if (!wstDataHeader(p)) return;
        t.at = n_;
        t.page = (m ? m : 8) << 8 | tens << 4 | units;
        t.b.assign(kPageBytes, 0);
        t.known.assign(kPageBytes, 0);
        for (int i = 0; i < 24; i++) { t.b[i] = p[10 + i] & 0x7F; t.known[i] = oddParity(p[10 + i]); }
        return;
    }
    head_[m].alone = false;
    if (t.page >= 0 && r <= 23) {
        if (r <= t.last) { close(m); return; }   // rows from the top again: another page, its header lost
        t.last = r;
        t.rows++;
        for (int i = 0; i < 32; i++) {
            int at = 24 + 32 * (r - 1) + i;
            t.b[at] = p[2 + i] & 0x7F;
            t.known[at] = oddParity(p[2 + i]);
        }
    }
}

void WstDataPages::close(int m)
{
    Tx t = std::move(open_[m]);
    open_[m] = Tx();
    if (t.page < 0 || t.rows < 4 || !mendGrid(t.b.data(), t.known.data(), 4)) return;
    auto decode = [](const Tx& x, WstDataPage& rec) {   // true: every grid is right
        const int n = x.b[0] & 31;
        if (n < 5 || n > 26) return false;
        const int slots = (kPageBytes - kHead) / (n * n), grids = std::min(slots, x.b[1] & 63);
        rec.at = rec.end = x.at;
        rec.seq = x.b[0] >> 5;
        rec.data.clear();
        rec.good.clear();
        bool all = true;
        for (int g = 0; g < grids; g++) {
            std::vector<uint8_t> v(n * n);
            std::vector<char> k(n * n);
            for (int i = 0; i < n * n; i++) {
                int at = kHead + (i / n * slots + g) * n + i % n;
                v[i] = x.b[at]; k[i] = x.known[at];
            }
            bool ok = mendGrid(v.data(), k.data(), n);
            all &= ok;
            rec.good.push_back(ok);
            for (int i = 0; i < n * (n - 1); i++) if (i % n < n - 1) rec.data += k[i] ? (char)v[i] : kWstLost;
        }
        return all && grids > 0;
    };
    auto keep = [&](const Tx& x, WstDataPage& rec) { if ((x.b[0] & 31) == 11) pages_[x.page].push_back(std::move(rec)); else pages_[x.page]; };
    WstDataPage rec;
    if (decode(t, rec)) { keep(t, rec); return; }
    if ((t.b[0] & 31) != 11) return;
    // the rest of its rows in another transmission with the same head: grids are right only when both are of one page
    auto& w = waiting_[t.page];
    size_t best = w.size();
    long right = 1;
    Tx joined;
    WstDataPage made;
    for (size_t i = w.size(); i-- > 0;) {
        if (memcmp(w[i].b.data(), t.b.data(), kHead)) continue;
        Tx j = w[i];
        for (int k = 0; k < kPageBytes; k++) if (!j.known[k]) { j.b[k] = t.b[k]; j.known[k] = t.known[k]; }
        j.rows += t.rows;
        WstDataPage r2;
        decode(j, r2);
        long g = (long)std::count(r2.good.begin(), r2.good.end(), 1);
        if (g <= right) continue;
        best = i; right = g; joined = std::move(j); made = std::move(r2);
    }
    if (best < w.size()) {
        keep(joined, made);
        w.erase(w.begin() + best);
        return;
    }
    if (t.rows >= 18) keep(t, rec);   // most of the page: the packets in it are checked each by itself
    else {
        w.push_back(std::move(t));
        if (w.size() > 24) w.erase(w.begin());
    }
}

void WstDataPages::finish()
{
    for (int m = 0; m < 8; m++) close(m);
    waiting_.clear();
    for (int m = 0; m < 8; m++) {
        auto& h = heads_[m];
        if (headOpen_[m]) h.push_back(head_[m]);
        headOpen_[m] = false;
        size_t typed = 0;
        std::map<int, int> alone;            // headers that no rows follow, by page
        for (auto& x : h) { int c = x.b[0] & 0x7F; bool d = x.alone && (c == 0x15 || c == 0x6A); typed += d; alone[x.page] += d; }   // types 0, F
        if (m == dataMag_ && typed >= 40) {   // magazine 8, or 2 of the slower signal
            struct Last { int seq = -1, n = 0; std::string d; };
            std::map<std::pair<int, int>, Last> last;
            std::map<std::pair<int, int>, std::string> lines;   // page; type and subchannel -> data
            for (auto& x : h) {
                const int type = ham::dec[x.b[0]], ch = ham::dec[x.b[1]], seq = ham::dec[x.b[2]];
                const bool counted = type == 15;
                if (!x.alone && alone[x.page] < 10) continue;   // rows follow: a page for the screen, else noise
                if (type < 0 || (type > 1 && !counted) || (counted && (ch < 0 || seq < 0 || seq > 7))) continue;
                std::string d;
                for (int i = counted ? 3 : 1; i < 23; i++) d += oddParity(x.b[i]) ? (char)(x.b[i] & 0x7F) : kWstLost;
                const std::pair<int, int> key{x.page, counted ? 15 << 4 | ch : type << 4};
                Last& l = last[key];
                std::string& s = lines[key];
                size_t same = 0;
                for (size_t i = 0; i < d.size() && i < l.d.size(); i++) same += l.d[i] == d[i];
                if (l.n && (counted ? seq == l.seq && same * 2 > d.size() : same == d.size())) {   // sent again
                    for (size_t i = 0; i < d.size(); i++) if (l.d[i] == kWstLost) s[s.size() - d.size() + i] = l.d[i] = d[i];
                    continue;
                }
                if (counted && l.n && seq != ((l.seq + 1) & 7)) s += std::string(20, kWstLost);
                s += d;
                l.seq = seq; l.d = d; l.n++;
            }
            for (auto& kv : last) if (kv.second.n < 10) lines.erase(kv.first);   // page numbers read wrong
            for (auto& kv : lines) channels_.push_back({kv.first.first, kv.first.second >> 4, kv.first.second & 15, std::move(kv.second)});
        }
        h.clear();
    }
    for (auto& kv : pages_) {
        auto& v = kv.second;
        std::stable_sort(v.begin(), v.end(), [](const WstDataPage& a, const WstDataPage& b) { return a.at < b.at; });
        // a page sent again: what one copy lost, from the other
        std::vector<WstDataPage> one;
        for (auto& r : v) {
            if (!one.empty() && one.back().seq == r.seq && one.back().data.size() == r.data.size()) {
                WstDataPage& l = one.back();
                size_t both = 0, same = 0;
                for (size_t i = 0; i < r.data.size(); i++)
                    if (l.data[i] != kWstLost && r.data[i] != kWstLost) { both++; same += l.data[i] == r.data[i]; }
                if (same * 4 >= both * 3) {
                    l.end = r.end;
                    for (size_t g = 0, cells = r.data.size() / r.good.size(); g < r.good.size(); g++) {
                        if (r.good[g] && !l.good[g]) { l.data.replace(g * cells, cells, r.data, g * cells, cells); l.good[g] = 1; }
                        else if (!r.good[g] && !l.good[g])
                            for (size_t i = g * cells; i < (g + 1) * cells; i++) if (l.data[i] == kWstLost) l.data[i] = r.data[i];
                    }
                    continue;
                }
            }
            one.push_back(std::move(r));
        }
        v = std::move(one);
    }
}

std::string wstStream(const std::vector<WstDataPage>& recs)
{
    std::string s;
    int last = -1;
    for (auto& r : recs) {
        if (last >= 0 && r.seq != ((last + 1) & 3)) s += kWstLost;
        s += r.data;
        last = r.seq;
    }
    return s;
}

std::string wstPlain(const std::string& s)
{
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if (c == kWstLost) {
            size_t e = s.find_first_not_of(kWstLost, i);
            if (e == std::string::npos) e = s.size();
            o += e - i <= 3 ? std::string(e - i, '?') : "[...]";
            i = e - 1;
        }
        else if (c == '\r') { if (i + 1 >= s.size() || s[i + 1] != '\n') o += '\n'; }
        else if (c == '\n' || c == '\t' || (c >= 32 && c < 127)) o += c;
    }
    return o;
}

WstDataPages wstDataOf(const std::string& t34)
{
    WstDataPages s;
    Bytes d = read_file(t34);
    for (size_t i = 0; i + 34 <= d.size(); i += 34) s.packet(&d[i]);
    s.finish();
    return s;
}

// the part of a whose runs of four characters also occur in b
static bool isCopy(const std::string& a, const std::string& b)
{
    if (a.size() < 8 || b.size() < 8) return true;
    std::set<std::string> runs;
    for (size_t i = 0; i + 4 <= b.size(); i++) runs.insert(b.substr(i, 4));
    size_t found = 0;
    for (size_t i = 0; i + 4 <= a.size(); i++) found += runs.count(a.substr(i, 4));
    return found * 4 > a.size();
}

bool WstDataPages::has(int page) const
{
    return std::any_of(channels_.begin(), channels_.end(), [&](const WstChannel& c) { return c.page == page; });
}

void WstDataPages::drop(int page)
{
    channels_.erase(std::remove_if(channels_.begin(), channels_.end(), [&](const WstChannel& c) { return c.page == page; }), channels_.end());
}

// in a noisy signal digits of the page number, the type and the subchannel are read wrong: a little of a strong channel turns
// up beside it, under a number that differs in one digit. A weak channel with a text of its own stays.
void WstDataPages::dropMisread()
{
    std::vector<WstChannel> good;
    for (auto& l : channels_) {
        const size_t n = l.data.size();
        bool weak = (l.page & 15) > 9 || (l.page >> 4 & 15) > 9;
        for (auto& o : channels_) {
            const int d = o.page ^ l.page;
            if (weak || &o == &l || (d >= 16 && (d & 15))) continue;
            const size_t m = o.data.size();
            if (n * 6 < m) weak = n < 1000 || n * 20 < m || isCopy(l.data, o.data);
            else if (!d && n < m) weak = isCopy(l.data, o.data);
        }
        if (!weak) good.push_back(l);
    }
    channels_.swap(good);
}

WstDataPages wstSlowDataOf(const std::string& t34, const WstDataPages& ordinary, const std::string& clean)
{
    WstDataPages s;
    const SlowWst w = slowWst(read_file(t34), clean.empty() ? Bytes() : read_file(clean));
    if (w.data.empty()) return s;
    s.onlyData(2);
    for (size_t i = 0; i + 34 <= w.data.size(); i += 34) s.packet(&w.data[i]);
    s.finish();
    s.dropMisread();
    for (int p = 0; p < 256; p++) if (ordinary.has(0x800 | p)) s.drop(0x200 | p);
    return s;
}

void WstFindFiles::write(Find& x, const std::string& stem, const std::string& ext, const std::string& data)
{
    std::string name;
    for (unsigned char c : stem) name += c <= 32 || c > 126 || strchr("\\/:*?\"<>|", c) ? '_' : (char)c;
    int n = ++used[name + ext];
    if (n > 1) name += fmt("_%d", n);
    if (dir.empty()) return;
    try {
        make_dirs(dir);
        x.path = path_join(dir, name + ext);
        write_file(x.path, data.data(), data.size());
    } catch (const std::exception& e) {
        x.path.clear();
        x.note += std::string("; file not written: ") + e.what();
    }
}

std::vector<std::string> wstLines(const std::string& data)
{
    auto v = split(data, '\n');
    while (!v.empty() && v.back().empty()) v.pop_back();
    return v;
}

namespace {
// drawing commands (0E command operands, 0F text): the text that comes most often
std::string titleOf(const std::string& s)
{
    std::map<std::string, int> seen;
    for (size_t p = s.find(15); p != std::string::npos; p = s.find(15, p + 1)) {
        std::string w;
        for (size_t i = p + 1; i < s.size() && s[i] >= 32 && s[i] < 127; i++) w += s[i];
        if (w.size() >= 6) seen[strip(w)]++;
    }
    std::string best;
    int most = 2;
    for (auto& x : seen) if (x.second > most) { most = x.second; best = x.first; }
    return best;
}

// screens of 32 characters a line without ends of lines: 02 text 03, between them the number of the screen
std::string screens(const std::string& s)
{
    std::string o;
    bool head = false;
    int col = 0;
    for (char c : s) {
        if (c == 3) { head = true; o += "\n\n"; col = 0; }
        else if (c == 2) { head = false; col = 0; if (!o.empty() && o.back() != '\n') o += "\n\n"; }
        else if (c == kWstLost) { head = false; o += c; }
        else if (!head && c >= 32 && c < 127) { o += c; if (++col == 32) { o += '\n'; col = 0; } }
    }
    return o;
}

struct Counts {               // the characters of a channel
    size_t often[256] = {0};
    size_t all = 0, up = 0, printed = 0, ends = 0, screen = 0, shifted = 0, commands = 0, near = 0;
    explicit Counts(const std::string& s)
    {
        for (size_t i = 0; i < s.size(); i++) {
            char c = s[i];
            if (c == kWstLost) continue;
            all++;
            often[(unsigned char)c]++;
            up += i && c == (s[i - 1] + 1);
            near += i && c != s[i - 1] && s[i - 1] != kWstLost && ((c ^ s[i - 1]) & 0xFF) < 8;
            if (c == 14 && i + 1 < s.size() && s[i + 1] != kWstLost) { shifted++; commands += s[i + 1] >= 32 && s[i + 1] < 64; }
            ends += c == '\n';
            screen += c == 2;
            printed += (c >= 32 && c < 127) || c == '\r' || c == '\n';
        }
    }
};

// the character set in its order (a test) or a channel at rest
bool idle(const std::string& s, const Counts& n, bool noisy)
{
    if (noisy) {   // also the table of codes ("7F 7F 7F 7F h065  AA"), two characters in turn, the codes in another order
                   // (only a few low bits change at a time)
        size_t first = 0, second = 0;
        for (int c = 33; c < 127; c++) { size_t v = n.often[c]; if (v > first) { second = first; first = v; } else if (v > second) second = v; }
        std::set<std::string> runs;                          // few different ones: one line over and over
        for (size_t i = 0; i + 3 <= s.size(); i++) runs.insert(s.substr(i, 3));
        const bool isTable = n.often[0x7F] * 12 > n.all && n.often[(int)'h'] * 60 > n.all;
        if (n.up * 5 > n.all || isTable || n.near * 7 > n.all * 2 || (runs.size() < 1500 && runs.size() * 8 < s.size()) || (first + second) * 2 > n.all) return true;
    }
    return !n.all || n.up * 2 > n.all || n.often[0] * 10 > n.all * 7 || (n.often[0] + n.often[0x1A]) * 10 > n.all * 9 ||
           std::set<char>(s.begin(), s.end()).size() < 8;
}
}  // namespace

void addWstDataFinds(std::vector<Find>& out, const WstDataPages& s, const std::string& where,
                     const std::function<std::string(const std::string&)>& folder)
{
    WstFindFiles files;
    files.dir = folder("teletext_data_files");
    StargateFinds stargate(folder("stargate_files"));
    stargate.add(out, s, where);
    auto add = [&](Find& x, const std::string& kind, int page, int sub, const std::string& at, const std::string& ext, const std::string& data) {
        x.where = at;
        x.size = data.size();
        const std::string stem = kind + fmt("_%03X", page) + (sub > 0 ? fmt("_%d", sub) : "");
        files.write(x, stem, ext, data);
        out.push_back(std::move(x));
    };
    auto text = [&](Find& x, int page, const std::string& t) {
        x.kind = Find::Text;
        x.text = wstLines(t);
        x.name = fmt("text, page %03X", page);
        x.type = "text";
        x.service = "data service, not identified";
        const std::string credits = wireCredits(t);
        if (credits.empty()) return;
        x.name = fmt("wire copy, page %03X", page);
        x.type = "text, wire copy";
        x.service = "wire service, provider not identified; copy credited to " + credits;
    };
    auto prices = [&](const PriceTable& t, const char* what, int page, int sub, const std::string& at) {
        Find x;
        x.kind = Find::Text;
        x.text = wstLines(t.data);
        x.name = fmt("%s, page %03X", what, page);
        x.type = t.type;
        x.service = std::string(what) + ", provider not identified";
        x.status = fmt("%d %s; %d damaged records left out", t.rows, t.unit, t.damaged);
        if (!t.from.empty()) x.when = "clock in the data " + t.from + (t.to == t.from ? "" : " to " + t.to);
        add(x, t.stem, page, sub, at, ".csv", t.data);
    };
    for (auto& c : s.channels()) {
        const std::string at = where + fmt(", data channel %03X", c.page) + (c.sub > 0 ? fmt("/%d", c.sub) : "");
        if (isStargate(c)) continue;
        PriceTable futures;
        if (c.type == 15 && futuresPrices(c.data, futures)) { prices(futures, "futures prices", c.page, c.sub, at); continue; }
        const Counts n(c.data);
        if (idle(c.data, n, s.noisy())) continue;
        const bool drawing = n.shifted * 20 >= n.all && n.commands * 10 >= n.shifted * 7;
        const bool teleprinter = isTeleprinter(c.data, s.noisy());
        const bool printed = teleprinter || (!drawing && n.printed * 100 >= n.all * (s.noisy() ? 75 : 90));
        Find x;
        std::string d = c.data;
        if (printed) {
            d = wstPlain(teleprinter ? teleprinterText(d) : n.screen && n.ends * 100 < n.all ? screens(d) : d);
            if (c.type != 15) {   // these packets have no number: what is missing between them is not seen
                while (!d.empty() && d.back() == '\n') d.pop_back();
                d += '\n';
            }
            text(x, c.page, d);
            if (teleprinter) {
                x.name = fmt("wire copy, page %03X", c.page);
                x.type = "text, wire copy, 5-bit teleprinter code";
                if (x.service == "data service, not identified") x.service = "wire service, provider not identified";
            }
        }
        else {
            x.kind = Find::File;
            const std::string title = drawing ? titleOf(c.data) : "";
            x.name = (title.empty() ? std::string(drawing ? "pictures" : "data") : title) + fmt(", page %03X", c.page);
            x.type = drawing ? "drawing commands (NAPLPS or Telidon), not drawn" : "7-bit data, not identified";
            x.service = title.empty() ? "data service, not identified" : "data service; its pictures show the title \"" + title + "\"";
        }
        x.status = fmt("%d packets of data, %zu bytes", c.packets(), d.size());
        if (printed && stargate.addText(out, x, at, c.page, d)) continue;
        add(x, "page", c.page, c.sub, at, printed ? ".txt" : ".bin", d);
    }
    for (auto& kv : s.pages()) {
        if (kv.second.empty()) continue;
        const std::string at = where + fmt(", data page %03X", kv.first);
        if (isStargate(kv.second)) continue;
        PriceTable stocks;
        if (stockPrices(kv.second, stocks)) { prices(stocks, "stock prices", kv.first, 0, at); continue; }
        std::string d = wstStream(kv.second);
        size_t printed = 0, all = 0;
        for (char c : d) if (c && c != kWstLost) { all++; printed += (c >= 32 && c < 127) || c == '\r' || c == '\n'; }
        if (std::set<char>(d.begin(), d.end()).size() < 8) continue;   // filler
        const bool isText = printed * 100 >= all * 90;
        Find x;
        if (isText) { d = wstPlain(d); text(x, kv.first, d); }
        else {
            x.kind = Find::File;
            x.name = fmt("data, page %03X", kv.first);
            x.type = "7-bit data, not identified";
            x.service = "data service, not identified";
        }
        x.status = fmt("%zu pages of data, %zu bytes", kv.second.size(), d.size());
        if (isText && stargate.addText(out, x, at, kv.first, d)) continue;
        add(x, "page", kv.first, 0, at, isText ? ".txt" : ".bin", d);
    }
}
