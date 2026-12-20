#include "pricedata.h"
#include "ui/util.h"
#include <algorithm>
#include <cstring>
#include <set>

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
