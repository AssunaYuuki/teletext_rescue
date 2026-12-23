#include "pricedata.h"
#include "ui/util.h"
#include <algorithm>
#include <cstring>
#include <set>
#include <tuple>

namespace {
// "47#" = 47 3/8, "0/22" = 22/32, "219946" of an index = 2199.46; at: after it
bool price(const std::string& s, size_t& at, bool hundredths, std::string& out)
{
    size_t e = at;
    int64_t v = 0;
    while (e < s.size() && s[e] >= '0' && s[e] <= '9' && e - at < 9) v = v * 10 + (s[e++] - '0');
    if (e == at) return false;
    double d = (double)v;
    bool whole = true;
    if (e < s.size() && s[e] >= '!' && s[e] <= '\'') { d += (s[e++] - '!' + 1) / 8.0; whole = false; }
    else if (e + 2 < s.size() && s[e] == '/') {
        int n = (s[e + 1] - '0') * 10 + s[e + 2] - '0';
        if (!isdigit((unsigned char)s[e + 1]) || !isdigit((unsigned char)s[e + 2]) || n > 31) return false;
        d += n / 32.0; e += 3; whole = false;
    }
    if (hundredths && whole) out = fmt("%.2f", d / 100);
    else {
        out = fmt("%.5f", d);
        while (out.back() == '0') out.pop_back();
        if (out.back() == '.') out.pop_back();
    }
    at = e;
    return true;
}

struct Quote { char market = 0, trade = 0; std::string symbol, close, before, volume; };

bool quote(const std::string& s, Quote& q)   // one whole record
{
    size_t p = 1;
    q = Quote();
    q.market = s[0];
    if (p < s.size() && s[p] >= 'a' && s[p] <= 'z') q.trade = s[p++];
    while (p < s.size() && ((s[p] >= 'A' && s[p] <= 'Z') || strchr(".-+*", s[p]))) q.symbol += s[p++];
    if (q.symbol.empty() || q.symbol.size() > 7 || q.symbol[0] < 'A') return false;
    const bool hundredths = ends_with_i(q.symbol, ".X") || (q.market == 15 && q.symbol.size() > 4 && ends_with_i(q.symbol, "XX"));
    const size_t fields = p;
    if (p < s.size() && s[p] == 'c' && !price(s, ++p, hundredths, q.close)) return false;
    if (p < s.size() && s[p] == 'y' && !price(s, ++p, hundredths, q.before)) return false;
    if (p < s.size() && s[p] == 'v') {
        while (++p < s.size() && isdigit((unsigned char)s[p])) q.volume += s[p];
        if (q.volume.empty()) return false;
    }
    return p == s.size() && p > fields;
}
}  // namespace

// the closing prices: every symbol once, as most of its records have it
bool stockPrices(const std::vector<WstDataPage>& recs, PriceTable& t)
{
    // the pages are numbered 0-3 only: how many were lost is seen by the time as well
    std::vector<int64_t> steps;
    for (size_t i = 1; i < recs.size(); i++) steps.push_back(recs[i].at - recs[i - 1].end);
    if (steps.empty()) return false;
    std::nth_element(steps.begin(), steps.begin() + steps.size() / 2, steps.end());
    const int64_t step = steps[steps.size() / 2];
    std::string s;
    std::set<size_t> joints;                 // where pages meet: with pages lost unseen, parts of two records meet there
    for (size_t i = 0; i < recs.size(); i++) {
        const WstDataPage& r = recs[i];
        joints.insert(s.size());
        if (i && (r.seq != ((recs[i - 1].seq + 1) & 3) || r.at - recs[i - 1].end > step * 4)) s += kWstLost;
        const size_t cells = r.good.empty() ? 0 : r.data.size() / r.good.size();
        for (size_t g = 0; g < r.good.size(); g++) s += r.good[g] ? r.data.substr(g * cells, cells) : std::string(cells, kWstLost);
    }
    struct Seen { int times = 0, whole = 0; };   // whole: of them inside one page
    std::map<std::pair<char, std::string>, std::map<std::string, Seen>> all;
    const std::string marks = {13, 14, 15, 31, 0, kWstLost};
    int right = 0;
    Quote q;
    for (size_t p = s.find_first_of("\r\x0E\x0F\x1F"); p != std::string::npos;) {
        size_t e = s.find_first_of(marks, p + 1);
        if (e == std::string::npos) break;       // the last one: its end did not come
        const std::string r = s.substr(p, e - p);
        if (r[0] == 31) {
            if (s[e] != kWstLost && r.size() == 6 && r[3] == ':') { t.to = r.substr(1); if (t.from.empty()) t.from = t.to; }
        }
        else if (s[e] == kWstLost || s[e] == 0 || !quote(r, q)) t.damaged++;
        else {
            auto& a = all[{q.market, q.symbol}][r];
            auto j = joints.upper_bound(p);
            a.times++;
            a.whole += j == joints.end() || *j > e;
            right++;
        }
        p = s.find_first_of("\r\x0E\x0F\x1F", e);
    }
    if (right < 20 || right < t.damaged * 4) { t.damaged = 0; t.from = t.to = ""; return false; }
    std::map<char, std::vector<int>> often;  // how often a symbol of the exchange came
    for (auto& kv : all) {
        int n = 0;
        for (auto& r : kv.second) n += r.second.times;
        often[kv.first.first].push_back(n);
    }
    for (auto& kv : often) std::nth_element(kv.second.begin(), kv.second.begin() + kv.second.size() / 2, kv.second.end());
    t.type = "table (CSV), closing prices";
    t.unit = "symbols";
    t.stem = "quotes";
    t.data = "exchange,symbol,close,previous close,volume,last trade code,times received,times as shown,record as sent\n";
    for (auto& kv : all) {
        const std::pair<const std::string, Seen>* best = nullptr;
        int times = 0;
        for (auto& r : kv.second) {
            times += r.second.times;
            if (!best || std::make_pair(r.second.times, r.second.whole) > std::make_pair(best->second.times, best->second.whole)) best = &r;
        }
        const auto& usual = often[kv.first.first];
        if (times == 1 && usual[usual.size() / 2] >= 4) { t.damaged++; continue; }   // no such symbol: sent wrong, or parts of two
        quote(best->first, q);
        std::string sent;
        for (char c : best->first.substr(1)) sent += c == '"' ? std::string(2, c) : std::string(1, c);
        t.data += std::string(q.market == 13 ? "NYSE" : q.market == 14 ? "AMEX" : "NASDAQ") + "," + q.symbol + "," + q.close + "," + q.before + "," +
                  q.volume + "," + (q.trade ? std::string(1, q.trade) : "") + fmt(",%d,%d,\"", times, best->second.times) + sent + "\"\n";
        t.rows++;
    }
    return true;
}

// what a symbol of the futures table is, and what its whole numbers are divided by (8 and 32: eighths and 32nds)
static const struct Contract { const char* symbol; const char* name; int divisor; const char* unit; } kContracts[] = {
    {"C", "Corn", 8, "cents a bushel"}, {"O", "Oats", 8, "cents a bushel"}, {"S", "Soybeans", 8, "cents a bushel"},
    {"W", "Wheat (Chicago)", 8, "cents a bushel"}, {"WK", "Wheat (Kansas City)", 8, "cents a bushel"},
    {"SM", "Soybean meal", 10, "dollars a ton"}, {"BO", "Soybean oil", 100, "cents a pound"},
    {"LC", "Live cattle", 100, "cents a pound"}, {"FC", "Feeder cattle", 100, "cents a pound"}, {"LH", "Live hogs", 100, "cents a pound"},
    {"PB", "Pork bellies", 100, "cents a pound"}, {"BR", "Broilers", 100, "cents a pound"},
    {"CC", "Cocoa", 1, "dollars a tonne"}, {"CF", "Coffee", 100, "cents a pound"}, {"SU", "Sugar", 100, "cents a pound"},
    {"OJ", "Orange juice", 100, "cents a pound"}, {"CT", "Cotton", 100, "cents a pound"}, {"PT", "Potatoes", 100, "dollars a hundredweight"},
    {"LB", "Lumber", 100, "dollars a 1000 board feet"}, {"PW", "Plywood", 10, "dollars a 1000 square feet"},
    {"HO", "Heating oil", 100, "cents a gallon"}, {"HR", "Gasoline", 100, "cents a gallon"}, {"CU", "Copper", 100, "cents a pound"},
    {"GDC", "Gold (New York)", 10, "dollars an ounce"}, {"GDI", "Gold (Chicago)", 10, "dollars an ounce"},
    {"SIC", "Silver (New York)", 10, "cents an ounce"}, {"SIB", "Silver (Chicago)", 10, "cents an ounce"}, {"SNB", "Silver (Chicago)", 10, "cents an ounce"},
    {"PL", "Platinum", 10, "dollars an ounce"}, {"PA", "Palladium", 100, "dollars an ounce"},
    {"BP", "British pound", 10000, "dollars"}, {"CD", "Canadian dollar", 10000, "dollars"}, {"DM", "German mark", 10000, "dollars"},
    {"SF", "Swiss franc", 10000, "dollars"}, {"FF", "French franc", 100000, "dollars"}, {"MP", "Mexican peso", 100000, "dollars"},
    {"JY", "Japanese yen", 1000000, "dollars"},
    {"TB", "Treasury bills", 100, "points"}, {"ED", "Eurodollars", 100, "points"}, {"DCB", "Certificates of deposit", 100, "points"},
    {"DCI", "Certificates of deposit", 100, "points"}, {"US", "Treasury bonds", 32, "points"}, {"TY", "Treasury notes", 32, "points"},
    {"GN", "GNMA certificates", 32, "points"}, {"SP", "S&P 500 futures", 100, "points"}, {"IN", "S&P 500 index", 100, "points"},
};

// the futures prices of 1982 as a table: the last received record of every contract
bool futuresPrices(const std::string& s, PriceTable& t)
{
    struct Row { std::string symbol; int month = 0, year = 0, v[5] = {0}, count = 0; std::string clock; };
    std::map<int, Row> rows;
    std::string clock;
    int good = 0, marks = 0, decade = 1980, thisYear = 0;
    auto check = [&](size_t at, size_t n) {
        int x = 0;
        for (size_t i = at; i < at + n; i++) { if (s[i] == kWstLost) return false; x ^= s[i]; }
        return x == 0;
    };
    for (size_t i = 0; i + 12 <= s.size(); i++) {
        if (i >= 3 && s[i - 1] == 0x7F && s[i - 2] == 0x7F && s[i - 3] == 0x7F && s[i] != 0x7F) marks++;
        if (s[i] == 'p' && check(i, 12) && std::all_of(&s[i + 1], &s[i + 11], [](char c) { return c >= '0' && c <= '9'; })) {
            const int month = atoi(s.substr(i + 1, 2).c_str()), year = 1900 + atoi(s.substr(i + 5, 2).c_str());
            if (month < 1 || month > 12) continue;
            clock = fmt("%d-", year) + s.substr(i + 1, 2) + "-" + s.substr(i + 3, 2) + " " + s.substr(i + 7, 2) + ":" + s.substr(i + 9, 2);
            if (t.from.empty()) t.from = clock;
            t.to = clock;
            decade = year / 10 * 10;
            thisYear = year;
            good++;
            i += 11;
            continue;
        }
        if (i + 20 > s.size() || (s[i] & 0x72) != 0x40 || !check(i, 20)) continue;
        const uint8_t* b = (const uint8_t*)&s[i];
        auto value = [&](int at, int top) { return b[at] << 8 | b[at + 1] | (top ? 0x80 : 0); };
        Row r;
        r.v[0] = value(2, b[0] & 1);
        r.v[1] = value(4, b[12] & 0x40);
        if (r.v[1] & 0x4000) r.v[1] -= 0x8000;
        r.v[2] = value(6, b[12] & 0x10);
        r.v[3] = value(8, b[12] & 4);
        r.v[4] = value(10, b[12] & 1);
        r.month = b[16] & 15;
        r.year = b[17] & 15;
        bool name = b[15] != ' ';
        for (int k = 13; k < 16; k++) {
            if (b[k] != ' ') r.symbol += (char)b[k];
            name &= (b[k] >= 'A' && b[k] <= 'Z') || (b[k] == ' ' && r.symbol.empty());
        }
        if (!name || r.month < 1 || r.month > 12 || r.year > 9) continue;
        good++;
        i += 19;
        if (r.symbol == "ZZZ" || r.v[3] > r.v[0] || r.v[0] > r.v[2]) continue;
        Row& to = rows[(b[0] >> 2 & 3) << 7 | b[1]];
        r.count = to.count + 1;
        r.clock = clock;
        to = r;
    }
    if (rows.size() < 20) return false;
    std::vector<const Row*> order;
    for (auto& x : rows) order.push_back(&x.second);
    auto year = [&](const Row& r) { int y = decade + r.year; return y < thisYear ? y + 10 : y; };
    std::stable_sort(order.begin(), order.end(), [&](const Row* a, const Row* b) {
        return std::make_tuple(a->symbol, year(*a), a->month) < std::make_tuple(b->symbol, year(*b), b->month);
    });
    t.data = "symbol,name,delivery,last,change,high,low,open,unit,times_received,clock\n";
    for (const Row* r : order) {
        const Contract* c = nullptr;
        for (auto& x : kContracts) if (r->symbol == x.symbol) c = &x;
        const int d = c ? c->divisor : 1;
        int digits = d == 8 ? 3 : d == 32 ? 5 : 0;
        if (!digits) for (int k = d; k > 1; k /= 10) digits++;
        t.data += r->symbol + "," + (c ? c->name : "") + "," + (r->symbol == "IN" ? std::string() : fmt("%d-%02d", year(*r), r->month));
        for (int v : r->v) t.data += fmt(",%.*f", digits, (double)v / d);
        t.data += std::string(",") + (c ? c->unit : "as sent") + fmt(",%d,", r->count) + r->clock + "\n";
    }
    t.rows = (int)rows.size();
    t.damaged = std::max(0, marks - good);
    t.type = "table (CSV), commodity and financial futures";
    t.unit = "contracts";
    t.stem = "futures";
    return true;
}
