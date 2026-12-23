#include "stargate.h"
#include "finds.h"
#include "ui/util.h"
#include <algorithm>
#include <cstring>
#include <ctime>

namespace {
const char* const kMark = "***STARGATE***";

int sumOf(const std::string& s, int v = 0)   // Unix sum(1), BSD
{
    for (unsigned char c : s) v = ((v >> 1) + ((v & 1) << 15) + c) & 0xFFFF;
    return v;
}

struct Packet { int kind; int64_t off, time; std::string data; bool good; };

bool number(const std::string& s, size_t at, size_t n, int64_t& v)   // right-aligned in its field
{
    v = 0;
    bool digit = false;
    for (size_t i = at; i < at + n; i++) {
        if (s[i] == ' ' && !digit) continue;
        if (s[i] < '0' || s[i] > '9') return false;
        digit = true;
        v = v * 10 + (s[i] - '0');
    }
    return digit;
}

std::vector<Packet> packetsOf(const std::string& s)
{
    std::vector<Packet> out;
    for (size_t p = s.find("|1 "); p != std::string::npos; p = s.find("|1 ", p + 1)) {
        if (p + 31 > s.size()) break;
        int64_t sum, kind, off, len, time;
        if (s[p + 9] != ' ' || s[p + 15] != ' ' || s[p + 21] != ' ') continue;
        if (!number(s, p + 3, 5, sum) || !number(s, p + 8, 1, kind) || !number(s, p + 10, 5, off) || !number(s, p + 16, 5, len) ||
            !number(s, p + 22, 9, time) || len > 4096) continue;
        std::string d;
        for (size_t i = p + 31; i < s.size() && (int64_t)d.size() < len; i++) {
            if (s[i] == kWstLost) break;
            if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') continue;
            d += s[i];
        }
        if ((int64_t)d.size() != len) continue;
        bool good = sumOf(d, sumOf(s.substr(p + 9, 22))) == sum;
        if (!good && (d.find('\x1E') != std::string::npos || d.find("|1 ") != std::string::npos)) continue;   // another packet has begun
        out.push_back({(int)kind, off, time, d, good});
    }
    return out;
}

std::string headerLine(const std::string& d, const char* key)   // of an article: before the first empty line
{
    for (size_t p = 0; p < d.size();) {
        size_t e = d.find('\n', p);
        if (e == std::string::npos) e = d.size();
        if (e == p) break;
        if (d.compare(p, strlen(key), key) == 0) return strip(d.substr(p + strlen(key), e - p - strlen(key)));
        p = e + 1;
    }
    return "";
}

void finishFile(StargateFile& f)
{
    int64_t at = 0, top = f.pieces.empty() ? 0 : f.pieces.rbegin()->first + (int64_t)f.pieces.rbegin()->second.size();
    for (auto& kv : f.doubtful) {   // only into a hole it fits
        auto n = f.pieces.lower_bound(kv.first);
        int64_t end = kv.first + (int64_t)kv.second.size(), from = 0;
        if (n != f.pieces.begin()) { auto b = std::prev(n); from = b->first + (int64_t)b->second.size(); }
        if (from > kv.first || end > (n != f.pieces.end() ? n->first : std::max(f.size, top))) continue;
        f.pieces[kv.first] = kv.second;
        f.doubt += (int64_t)kv.second.size();
    }
    bool gaps = false;
    for (auto& kv : f.pieces) {
        int64_t end = kv.first + (int64_t)kv.second.size();
        if (kv.first > at) {
            f.data += fmt("\n[... %lld bytes not received ...]\n", (long long)(kv.first - at));
            gaps = true;
            at = kv.first;
        }
        if (end <= at) continue;
        f.data += kv.second.substr((size_t)(at - kv.first));
        f.have += end - at;
        at = end;
    }
    f.complete = !gaps && f.size == at && f.sum >= 0 && sumOf(f.data) == f.sum;
    if (f.pieces.count(0)) {
        f.newsgroups = headerLine(f.data, "Newsgroups:");
        f.subject = headerLine(f.data, "Subject:");
        f.from = headerLine(f.data, "From:");
        f.date = headerLine(f.data, "Date:");
    }
    if (f.size > at) f.data += fmt("\n[... %lld bytes not received ...]\n", (long long)(f.size - at));
    else if (f.size < 0) f.data += "\n[... the end of the file was not received ...]\n";
}

std::string utc(int64_t t, const char* form)
{
    time_t v = (time_t)t;
    std::tm g{};
#ifdef _WIN32
    gmtime_s(&g, &v);
#else
    gmtime_r(&v, &g);
#endif
    char b[64];
    return std::string(b, strftime(b, sizeof b, form, &g));
}

// the messages of the channel of 1984-85
std::vector<StargateFile> messagesOf(int page, const std::string& s)
{
    std::vector<StargateFile> out;
    const std::string mark = kMark;
    for (size_t p = 0; p < s.size();) {
        size_t next = s.find(mark, p + (p ? 1 : 0)), end = next == std::string::npos ? s.size() : next;
        if (!p && end == 0) { p = 0; next = s.find(mark, 1); end = next == std::string::npos ? s.size() : next; }
        std::string raw = s.substr(p, end - p);
        StargateFile f;
        f.page = page;
        f.breaks = 0;
        for (size_t i = 0; i < raw.size();) {
            if (raw[i] != kWstLost) { i++; continue; }
            size_t e = raw.find_first_not_of(kWstLost, i);
            if (e == std::string::npos) e = raw.size();
            f.breaks += e - i > 3;
            i = e;
        }
        std::string d = wstPlain(raw);
        if (raw.compare(0, mark.size(), mark) == 0) {
            size_t e = std::min(d.find('\n'), d.size()), a = d.find('['), b = d.find(']');
            if (a < e && b < e && a < b) { f.name = strip(d.substr(a + 1, b - a - 1)); f.sent = strip(d.substr(b + 1, e - b - 1)); }
            d = d.substr(e);
            d.erase(0, std::min(d.find_first_not_of('\n'), d.size()));
            f.newsgroups = headerLine(d, "Newsgroups:");
            f.subject = headerLine(d, "Subject:");
            f.from = headerLine(d, "From:");
            f.date = headerLine(d, "Date:");
        }
        while (!d.empty() && (d.back() == '\n' || d.back() == ' ')) d.pop_back();
        f.have = (int64_t)d.size();
        f.data = d + "\n";
        if (!d.empty()) out.push_back(std::move(f));
        if (next == std::string::npos) break;
        p = next;
    }
    return out;
}
}  // namespace

bool isStargate(const WstChannel& c) { return c.data.find(kMark) != std::string::npos; }

bool isStargate(const std::vector<WstDataPage>& pages)
{
    auto packets = packetsOf(wstStream(pages));
    return std::any_of(packets.begin(), packets.end(), [](const Packet& p) { return p.good; });
}

std::vector<StargateFile> stargateFiles(const WstDataPages& s)
{
    std::vector<StargateFile> out;
    for (auto& kv : s.pages()) {
        StargateFile f;
        int pass = 0;
        int64_t lastOff = 0, lastTime = 0;
        auto next = [&] {
            if (!f.pieces.empty()) { finishFile(f); out.push_back(std::move(f)); }
            f = StargateFile();
            f.page = kv.first;
            pass = 0; lastOff = lastTime = 0;
        };
        next();
        for (auto& p : packetsOf(wstStream(kv.second))) {
            if (!p.good) {
                if (pass && p.kind == pass && p.off >= lastOff && p.time >= f.time && p.time - lastTime < 600) f.doubtful[p.off] = p.data;
                continue;
            }
            if (p.kind == 0) {
                auto w = split(strip(p.data), ' ');
                if (w.size() < 3) continue;
                int64_t size = atoll(w[0].c_str());
                if (f.name == w[1] && f.size == size && !pass) continue;   // sent twice
                next();
                f.size = size; f.name = w[1]; f.sum = atoi(w[2].c_str()); f.time = p.time;
                continue;
            }
            if (p.kind == 9) {
                auto w = split(strip(p.data), ' ');
                if (w.size() < 2) continue;
                if (!f.name.empty() && f.name != w[0]) next();
                // sent twice, the second after the first: the offset of the first is the size
                int64_t end = f.pieces.empty() ? 0 : f.pieces.rbegin()->first + (int64_t)f.pieces.rbegin()->second.size();
                int64_t len = (int64_t)p.data.size(), size = p.off - len == end ? end : p.off;
                if (end > size) next();
                if (f.size < 0 || size < f.size) f.size = size;
                f.name = w[0]; f.sum = atoi(w[1].c_str());
                if (!f.time) f.time = p.time;
                pass = 2;
                continue;
            }
            if (p.kind != 1 && p.kind != 2) continue;
            auto have = f.pieces.find(p.off);
            bool same = have != f.pieces.end() && have->second == p.data;
            if (!same) {
                // another file whose start did not come: other bytes in the same place, back to the first sending,
                // back in the file, past its end, or further on than the line carries in that time (160 bytes a second)
                const int64_t went = (p.time - lastTime) * 400 + 8000;
                if (have != f.pieces.end() || p.kind < pass || (p.kind == pass && p.off < lastOff) ||
                    (f.size >= 0 && p.off + (int64_t)p.data.size() > f.size) ||
                    (pass && (p.kind == pass ? p.off - lastOff : p.off) > went))
                    next();
                f.pieces[p.off] = p.data;
            }
            if (!f.time) f.time = p.time;
            pass = p.kind; lastOff = p.off; lastTime = p.time;
        }
        next();
    }
    for (auto& c : s.channels())
        if (isStargate(c))
            for (auto& f : messagesOf(c.page, c.data)) out.push_back(std::move(f));
    return out;
}

void StargateFinds::add(std::vector<Find>& out, const WstDataPages& s, const std::string& where)
{
    for (auto& f : stargateFiles(s)) {
        Find x;
        x.kind = Find::File;
        const bool old = f.breaks >= 0;
        x.name = old ? (f.name.empty() ? std::string("end of a message") : "message " + f.name) + (f.subject.empty() ? "" : ": " + f.subject) :
                 (f.name.empty() ? "article of " + utc(f.time, "%Y-%m-%d %H:%M UTC") : f.name) + (f.subject.empty() ? "" : ": " + f.subject);
        x.type = f.newsgroups.empty() ? "text, Usenet news feed" : "Usenet article, " + f.newsgroups;
        x.service = "Usenet news (Stargate)";
        x.where = where + fmt(old ? ", data channel %03X" : ", data page %03X", f.page);
        x.when = !old ? "sent " + utc(f.time, "%Y-%m-%d %H:%M UTC") : f.sent.empty() ? "" : "sent " + f.sent;
        x.size = (uint64_t)(f.size >= 0 ? f.size : f.have);
        x.status = old ? (f.breaks ? fmt("%d places not received", f.breaks) : std::string("received without gaps")) + " (no checksum is sent)"
                   : f.complete ? "complete, checksum right"
                   : f.size < 0 ? fmt("%lld bytes received, size not known", (long long)f.have)
                   : f.have >= f.size ? (f.doubt ? fmt("all bytes received, %lld of them doubtful", (long long)f.doubt)
                                                 : std::string(f.sum < 0 ? "all bytes received" : "all bytes received, checksum wrong"))
                                      : fmt("%lld of %lld bytes", (long long)f.have, (long long)f.size);
        x.note = f.from.empty() ? "" : "from " + f.from + (f.date.empty() ? "" : ", " + f.date);
        x.text = wstLines(f.data);
        std::string stem = old ? "message_" + (f.name.empty() ? "end" : f.name) : f.name.empty() ? "article_" + utc(f.time, "%Y-%m-%d_%H%M") : f.name;
        files_.write(x, stem, ".txt", f.data);
        out.push_back(std::move(x));
    }
}

bool StargateFinds::addText(std::vector<Find>& out, Find& x, const std::string& where, int page, const std::string& data)
{
    if (data.find("STARGATE") == std::string::npos && data.find("Newsgroups:") == std::string::npos) return false;
    x.name = fmt("Stargate messages, page %03X", page);
    x.type = "text, Usenet news feed";
    x.service = "Usenet news (Stargate)";
    x.where = where;
    x.size = data.size();
    files_.write(x, fmt("page_%03X", page), ".txt", data);
    out.push_back(std::move(x));
    return true;
}
