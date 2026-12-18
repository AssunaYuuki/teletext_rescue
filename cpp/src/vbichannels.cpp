// Cutting recordings into channels and gluing the parts of one channel and date: see vbichannels.h.
#include "vbichannels.h"
#include "decoder.h"
#include "eurodata.h"
#include "finds.h"
#include "live.h"
#include "rescache.h"
#include "vbicodes.h"
#include "vitc.h"
#include "teletext.h"
#include "project.h"
#include "json.h"
#include "ui/util.h"
#include <algorithm>
#include <climits>
#include <tuple>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <numeric>
#include <set>

namespace {

inline bool oddPar(uint8_t x) { return popcount8(x) & 1; }
inline int rev8(int x) { int r = 0; for (int i = 0; i < 8; i++) if (x & (1 << i)) r |= 0x80 >> i; return r; }

void say(const ChanOptions &o, const std::string &s) { if (o.log) o.log(s); }

// ---------------------------------------------------------------- line_pkt.npy (frames x lines, int32: packet or -1)
bool loadNpyI32(const std::string &path, int64_t &rows, int &cols, std::vector<int32_t> &v)
{
    Bytes b;
    try { b = read_file(path); } catch (...) { return false; }
    if (b.size() < 12 || memcmp(b.data(), "\x93NUMPY", 6) != 0) return false;
    size_t hl, off;
    if (b[6] == 1) { hl = b[8] | (b[9] << 8); off = 10; }
    else { hl = b[8] | (b[9] << 8) | (b[10] << 16) | ((size_t)b[11] << 24); off = 12; }
    if (off + hl > b.size()) return false;
    std::string h((const char *)b.data() + off, hl);
    if (h.find("<i4") == std::string::npos || h.find("'fortran_order': True") != std::string::npos) return false;
    size_t s = h.find("'shape':");
    if (s == std::string::npos) return false;
    long long r = 0, c = 0;
    if (sscanf(h.c_str() + h.find('(', s), "(%lld, %lld)", &r, &c) != 2 || r <= 0 || c <= 0) return false;
    size_t data = off + hl;
    if (data + (size_t)(r * c * 4) > b.size()) return false;
    rows = r; cols = (int)c;
    v.resize((size_t)(r * c));
    memcpy(v.data(), b.data() + data, v.size() * 4);
    return true;
}

// ---------------------------------------------------------------- what the page header tells
std::string lowerA(std::string s) { for (char &c : s) c = (char)tolower((unsigned char)c); return s; }

// month by its first letters in the languages of the European teletext (raw codes: Turkish Ş is '[' in the
// Latin set, French é '{'...) -> 1..12, 0 = not a month
int monthOf(const std::string &w0)
{
    std::string w = lowerA(w0);
    while (!w.empty() && (w.back() == '.' || w.back() == ',')) w.pop_back();
    if (w.size() < 3) return 0;
    static const char *const M[12][10] = {
        {"jan", "gen", "ene", "sty", "oca", "jaa", nullptr},
        {"feb", "fev", "f{v", "fév", "lut", "[ub", "sub", "f`v", nullptr},
        {"mar", "mrz", "m{r", "maa", nullptr},
        {"apr", "avr", "abr", "kwi", "nis", nullptr},
        {"may", "mai", "mag", "maj", "mei", nullptr},
        {"jun", "jui", "giu", "cze", "haz", nullptr},
        {"jul", "lug", "lip", "tem", nullptr},
        {"aug", "aou", "ago", "sie", "a{u", nullptr},
        {"sep", "set", "wrz", "eyl", nullptr},
        {"oct", "okt", "ott", "paz", "eki", nullptr},
        {"nov", "lis", "kas", nullptr},
        {"dec", "dez", "dic", "gru", "ara", nullptr}};
    std::string p = w.substr(0, 3);
    for (int m = 0; m < 12; m++)
        for (int k = 0; M[m][k]; k++)
            if (p == M[m][k]) {
                // "juin" / "juil": French June and July begin alike
                if (m == 5 && w.size() >= 4 && w.compare(0, 4, "juil") == 0) return 7;
                // "mar" Tuesday (French / Italian / Spanish day) beside a number is rare: a month
                return m + 1;
            }
    return 0;
}

bool weekdayWord(const std::string &w0)
{
    std::string w = lowerA(w0);
    while (!w.empty() && (w.back() == '.' || w.back() == ',')) w.pop_back();
    static const char *const D[] = {"mon", "tue", "wed", "thu", "fri", "sat", "sun", "mo", "di", "mi", "do", "fr", "sa", "so",
                                    "lun", "mar", "mer", "jeu", "ven", "sam", "dim", "lu", "ma", "me", "gi", "ve",
                                    "mie", "jue", "vie", "sab", "dom", "pn", "wt", "sr", "cz", "pt", "nd", "pon", "wto", "sro",
                                    "czw", "pia", "sob", "nie", "pzt", "sal", "car", "per", "cum", "cmt", "paz", "ma", "zo", "wo", "vr",
                                    "monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday", nullptr};
    for (int k = 0; D[k]; k++) if (w == D[k]) return true;
    return false;
}

std::vector<std::string> words(const std::string &s)
{
    std::vector<std::string> w;
    std::string cur;
    for (char c : s) {
        if (c == ' ') { if (!cur.empty()) w.push_back(cur); cur.clear(); }
        else cur += c;
    }
    if (!cur.empty()) w.push_back(cur);
    return w;
}

// the station of a header: its words without the page number, the date, the clock and the names of days and
// months ("100 TELEVIDEO Me 14 Mag 08:34:02" -> "TELEVIDEO"); "" when a kept word has a misread character
}  // namespace
std::string headerStation(const std::string &h, int page)
{
    std::vector<std::string> w = words(h), keep;
    for (size_t i = 0; i < w.size(); i++) {
        std::string x = w[i];
        // the page number: 100, P100, 1FF (the page's own, or the first word of three hexadecimal digits)
        std::string y = x[0] == 'P' || x[0] == 'p' ? x.substr(1) : x;
        bool hex3 = y.size() == 3 && std::all_of(y.begin(), y.end(), [](char c) { return isdigit((unsigned char)c) || (c >= 'A' && c <= 'F'); });
        bool hasDigit = std::any_of(y.begin(), y.end(), [](char c) { return isdigit((unsigned char)c) != 0; });
        if (hex3 && hasDigit && (i == 0 || (page >= 0 && strtol(y.c_str(), nullptr, 16) == page))) continue;   // BBC is no page
        int letters = 0, digits = 0, upper = 0;
        for (char c : x) { if (isalpha((unsigned char)c)) { letters++; upper += isupper((unsigned char)c) != 0; } else if (isdigit((unsigned char)c)) digits++; }
        std::string al;
        for (char c : x) if (!isdigit((unsigned char)c)) al += c;
        if (letters == 0) continue;                                   // 14.05.97  08:34:02  01/02
        {   // X-14-MAY, 14.MAI: every piece a number, a month, a day or one letter
            bool dateLike = true, any = false;
            std::string piece;
            auto test = [&]() {
                if (piece.empty()) return;
                bool dg = std::all_of(piece.begin(), piece.end(), ::isdigit);
                bool mo = monthOf(piece) != 0;
                if (dg || mo) any = true;
                else if (!(weekdayWord(piece) || (piece.size() == 1 && isalpha((unsigned char)piece[0])))) dateLike = false;
                piece.clear();
            };
            for (char c : x) { if (c == '-' || c == '.' || c == '/' || c == ',') test(); else piece += c; }
            test();
            if (dateLike && any) continue;
        }
        if (monthOf(al) || weekdayWord(al)) continue;                  // Mag  1Feb  Thu  sr.14.05
        if (digits >= 2 && letters <= 3) continue;                     // 14May 1996r
        if (letters <= 3 && upper < letters) continue;                 // Me Do sr. [ub (a day or month misread)
        if (letters < 2) continue;
        if (x.find('?') != std::string::npos) return "";
        keep.push_back(x);
    }
    std::string s;
    for (auto &k : keep) { if (!s.empty()) s += ' '; s += k; }
    std::string u;
    for (char c : s) u += (char)toupper((unsigned char)c);
    return u;
}
namespace {

struct Ymd { int y = 0, m = 0, d = 0; };
inline int packYmd(const Ymd &a) { return a.y * 10000 + a.m * 100 + a.d; }
inline Ymd unpackYmd(int v) { Ymd a; a.y = v / 10000; a.m = v / 100 % 100; a.d = v % 100; return a; }
int fullYear(int y) { return y >= 100 ? y : y >= 50 ? 1900 + y : 2000 + y; }
bool okYmd(const Ymd &a) { return a.m >= 1 && a.m <= 12 && a.d >= 1 && a.d <= 31 && (a.y == 0 || (a.y >= 1970 && a.y <= 2049)); }

// a date in a header: 14.05.97, 1997.05.14, 01-02-96, 14/05/1997, Thu 01 Feb, 1Feb, 14 Mag, MAY 14, 01.02. (no year)
bool headerDate(const std::string &h, Ymd &out)
{
    auto num = [&](size_t &i, int maxd) { int v = 0, n = 0; while (i < h.size() && isdigit((unsigned char)h[i]) && n < maxd) { v = v * 10 + (h[i] - '0'); i++; n++; } return n ? v : -1; };
    // numbers separated by . - /
    for (size_t i = 0; i < h.size(); i++) {
        if (!isdigit((unsigned char)h[i]) || (i && isdigit((unsigned char)h[i - 1]))) continue;
        size_t j = i;
        int a = num(j, 4);
        size_t la = j - i;
        if (j >= h.size() || !strchr(".-/", h[j])) continue;
        char sep = h[j];
        size_t k = j + 1;
        int b = num(k, 2);
        if (b < 0) continue;
        if (k < h.size() && h[k] == sep && k + 1 < h.size() && isdigit((unsigned char)h[k + 1])) {
            size_t q = k + 1;
            int c = num(q, 4);
            size_t lc = q - k - 1;
            if (q < h.size() && isdigit((unsigned char)h[q])) continue;
            Ymd x;
            if (la == 4) { x.y = a; x.m = b; x.d = c; }
            else if (lc == 2 || lc == 4) { x.d = a; x.m = b; x.y = fullYear(c); }
            else continue;
            if (la > 2 && la != 4) continue;
            if (okYmd(x)) { out = x; return true; }
        } else if (sep == '.' && la <= 2 && k < h.size() && h[k] == '.' && (k + 1 >= h.size() || !isdigit((unsigned char)h[k + 1]))) {
            Ymd x; x.d = a; x.m = b;                                    // 01.02. - day and month only
            if (okYmd(x)) { out = x; return true; }
        } else if (sep == '.' && la <= 2 && i >= 3 && lowerA(h.substr(i - 3, 3)) == "sr.") {
            // TV Polonia "sr.14.05": day name, day, month
            Ymd x; x.d = a; x.m = b;
            if (okYmd(x)) { out = x; return true; }
        }
    }
    // a month name beside a day number
    std::string hs = h;
    for (char &c : hs) if (c == '-' || c == '/') c = ' ';
    std::vector<std::string> w = words(hs);
    for (size_t i = 0; i < w.size(); i++) {
        std::string x = w[i], al, dg;
        for (char c : x) { if (isdigit((unsigned char)c)) dg += c; else al += c; }
        int m = monthOf(al);
        if (!m) continue;
        Ymd d; d.m = m;
        if (!dg.empty() && dg.size() <= 2) d.d = atoi(dg.c_str());                    // 1Feb  14May
        else if (i > 0 && w[i - 1].size() <= 2 && std::all_of(w[i - 1].begin(), w[i - 1].end(), ::isdigit)) d.d = atoi(w[i - 1].c_str());
        else if (i + 1 < w.size() && w[i + 1].size() <= 2 && std::all_of(w[i + 1].begin(), w[i + 1].end(), ::isdigit)) d.d = atoi(w[i + 1].c_str());
        else continue;
        if (i + 1 < w.size() && w[i + 1].size() == 4 && std::all_of(w[i + 1].begin(), w[i + 1].end(), ::isdigit)) d.y = atoi(w[i + 1].c_str());
        if (okYmd(d)) { out = d; return true; }
    }
    return false;
}

// HH:MM:SS on-air clock in a teletext header -> seconds since midnight (0..86399), or -1 if none
int headerClockSec(const std::string &h)
{
    for (int i = (int)h.size() - 8; i >= 0; i--) {
        if (!isdigit((unsigned char)h[i]) || !isdigit((unsigned char)h[i + 1]) ||
            !isdigit((unsigned char)h[i + 3]) || !isdigit((unsigned char)h[i + 4]) ||
            !isdigit((unsigned char)h[i + 6]) || !isdigit((unsigned char)h[i + 7])) continue;
        if (h[i + 2] != ':' && h[i + 2] != '.' && h[i + 2] != '/') continue;
        if (h[i + 5] != ':' && h[i + 5] != '.' && h[i + 5] != '/') continue;
        int hh = (h[i] - '0') * 10 + (h[i + 1] - '0');
        int mm = (h[i + 3] - '0') * 10 + (h[i + 4] - '0');
        int ss = (h[i + 6] - '0') * 10 + (h[i + 7] - '0');
        if (hh >= 0 && hh < 24 && mm >= 0 && mm < 60 && ss >= 0 && ss < 60)
            return hh * 3600 + mm * 60 + ss;
    }
    return -1;
}

// Merge section headers of Russian teletext services (especially TELEINF, whose headers carry section names
// like NOWOSTI / FINANS / MEDICINA / KALEJDOSKOP / KOMMENTARII / GOROSKOP / MINI-VURNAL) into one channel name.
std::string normalizeRussianStation(const std::string &st)
{
    std::string sq = squeeze(st);
    if (sq.empty()) return st;
    if (sq.find("TELEINF") != std::string::npos || sq.find("TJLEINF") != std::string::npos || sq.find("JLMINF") != std::string::npos ||
        sq.rfind("NOWOS", 0) == 0 || sq.rfind("FINANS", 0) == 0 || sq.rfind("MEDICIN", 0) == 0 || sq.rfind("MEDECIN", 0) == 0 ||
        sq.rfind("MKDICIN", 0) == 0 || sq.rfind("KALEJD", 0) == 0 || sq.rfind("KOMMEN", 0) == 0 || sq.rfind("GOROSK", 0) == 0 ||
        sq.rfind("ASTROP", 0) == 0 || sq.rfind("MINIVURN", 0) == 0 || sq.rfind("POZDRAWL", 0) == 0 || sq.rfind("REKLAM", 0) == 0 ||
        sq.rfind("POGOD", 0) == 0 || sq.rfind("PROGRAM", 0) == 0 || sq.rfind("KULTUR", 0) == 0)
        return "TELEINF";
    if (sq.rfind("RTR", 0) == 0 || sq.find("RTEL") != std::string::npos) return "RTR";
    if (sq.rfind("OSTANK", 0) == 0 || sq == "ORT" || sq.rfind("ORT", 0) == 0) return "ORT";
    if (sq == "NTV" || sq == "NTW" || sq.rfind("NTV", 0) == 0) return "NTV";
    return st;
}

std::string ymdText(const Ymd &a)
{
    if (!a.m) return "";
    return a.y ? fmt("%04d-%02d-%02d", a.y, a.m, a.d) : fmt("xxxx-%02d-%02d", a.m, a.d);
}

Ymd mjdYmd(long mjd)
{
    long yp = (long)((mjd - 15078.2) / 365.25), mp = (long)((mjd - 14956.1 - (long)(yp * 365.25)) / 30.6001);
    long d = mjd - 14956 - (long)(yp * 365.25) - (long)(mp * 30.6001), k = (mp == 14 || mp == 15) ? 1 : 0;
    Ymd r; r.y = (int)(1900 + yp + k); r.m = (int)(mp - 1 - k * 12); r.d = (int)d;
    return r;
}

int editDist(const std::string &a, const std::string &b)
{
    std::vector<int> p(b.size() + 1), c(b.size() + 1);
    std::iota(p.begin(), p.end(), 0);
    for (size_t i = 1; i <= a.size(); i++) {
        c[0] = (int)i;
        for (size_t j = 1; j <= b.size(); j++) c[j] = std::min({p[j] + 1, c[j - 1] + 1, p[j - 1] + (a[i - 1] != b[j - 1])});
        std::swap(p, c);
    }
    return p[b.size()];
}

// a name for people and folders: the words of a teletext service ("TEXT", "TXT-") left out
std::string cleanName(const std::string &s0)
{
    std::string s = s0;
    for (const char *pre : {"TXT-", "TXT ", "TEXT-"}) if (s.rfind(pre, 0) == 0) s = s.substr(strlen(pre));
    for (const char *suf : {"-TEXT", "-TXT"}) {
        size_t n = strlen(suf);
        if (s.size() > n + 1 && s.compare(s.size() - n, n, suf) == 0 && s[s.size() - n - 1] != ' ') s = s.substr(0, s.size() - n);
    }
    std::vector<std::string> w = words(s), keep;
    for (auto &x : w) {
        std::string u;
        for (char c : x) u += (char)toupper((unsigned char)c);
        if (u == "TEXT" || u == "TELETEXT" || u == "TXT" || u == "VIDEOTEXT" || u == "TELETEXTO" || u == "VIDEOTEXTO" || u == "TELETEKST" ||
            u == "TELETEXTE" || u == "-" || u == "TELETEXT:")
            continue;
        keep.push_back(x);
    }
    std::string r;
    for (auto &k : keep) { if (!r.empty()) r += ' '; r += k; }
    r = strip(r);
    if (r.empty()) r = strip(s0);
    size_t a = 0, b = r.size();
    while (a < b && !isalnum((unsigned char)r[a]) && (unsigned char)r[a] < 0x80) a++;
    while (b > a && !isalnum((unsigned char)r[b - 1]) && (unsigned char)r[b - 1] < 0x80) b--;
    return r.substr(a, b - a);
}

std::string folderName(const std::string &s)
{
    std::string r;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '.' || c >= 0x80) r += (char)c;
        else if (c == ' ' || c == '_' || c == '(' || c == ')' || c == '+') { if (!r.empty() && r.back() != '_') r += '_'; }
    }
    while (!r.empty() && (r.back() == '_' || r.back() == '.')) r.pop_back();
    return r.empty() ? "channel" : r;
}

}  // namespace
std::string squeeze(const std::string &s) { std::string r; for (char c : s) if (isalnum((unsigned char)c)) r += (char)toupper((unsigned char)c); return r; }

// the country of a teletext network code (8/30 NI or 8/30-2 PDC CNI): check ETSI TS 101 231 database first,
// then fall back to telephone-code prefix (Italy 39xx, France 33xx, Germany 49xx, Poland 48xx, Turkey 90xx)
std::string niCountry(int ni)
{
    std::string c = networkCountry8301(ni);
    if (!c.empty()) return c;
    c = networkCountry8302(ni);
    if (!c.empty()) return c;
    switch (ni >> 8) {
    case 0x30: return "GR"; case 0x31: return "NL"; case 0x32: return "BE"; case 0x33: return "FR"; case 0x34: return "ES";
    case 0x36: return "HU"; case 0x39: return "IT"; case 0x40: return "RO"; case 0x41: return "CH"; case 0x42: return "CZ";
    case 0x43: return "AT"; case 0x44: return "GB"; case 0x45: return "DK"; case 0x46: return "SE"; case 0x47: return "NO";
    case 0x48: return "PL"; case 0x49: return "DE"; case 0x90: return "TR"; case 0x07: return "RU";
    }
    return "";
}
std::string cniCountry(int cni)
{
    std::string c = networkCountryVps(cni);
    if (!c.empty()) return c;
    switch (cni >> 8) { case 0xD: return "DE"; case 0xA: return "AT"; case 0x4: return "CH"; case 0x7: return "UA"; }
    return "";
}
namespace {

struct Uf {
    std::vector<int> p;
    std::vector<std::set<int>> ni, cni;
    int find(int x) { while (p[x] != x) x = p[x] = p[p[x]]; return x; }
};

// frames x lines -> median of each line's spread and half its level over [s, e)
std::vector<float> sigOf(const SplitFeatures &f, int64_t s, int64_t e)
{
    std::vector<float> out(2 * f.lines, 0), v;
    if (e <= s) return out;
    int64_t step = std::max<int64_t>(1, (e - s) / 5000);
    for (int d = 0; d < 2 * f.lines; d++) {
        v.clear();
        for (int64_t t = s; t < e; t += step)
            v.push_back(d < f.lines ? f.sd[(size_t)t * f.lines + d] : 0.5f * f.mean[(size_t)t * f.lines + d - f.lines]);
        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
        out[d] = v[v.size() / 2];
    }
    return out;
}
double sigDist(const std::vector<float> &a, const std::vector<float> &b)
{
    if (a.size() != b.size() || a.empty()) return 1e9;
    double s = 0;
    for (size_t i = 0; i < a.size(); i++) s += std::fabs(a[i] - b[i]);
    return s / a.size();
}

// WST 625 read for telling the channel (not for the pages): the run-in and framing code looked for at every start
// in the first 6 us, the bits taken at the clock of 444 fH from the levels of the run-in. Every line of every frame,
// whatever the decoder's line map says (a channel's teletext lines are its own: a recording of several channels
// has lines one channel uses and the others not)
struct WstQuick {
    double spb = 0;
    std::vector<int> pos;
    int pre[24], pack[336], prefix[24];
    int maxOff = 0;
    void init(double fs)
    {
        spb = fs / 6937500.0;
        static const uint8_t RUN[3] = {0x55, 0x55, 0x27};
        for (int k = 0; k < 24; k++) { prefix[k] = (RUN[k / 8] >> (k % 8)) & 1; pre[k] = (int)std::lround(k * spb); }
        for (int k = 0; k < 336; k++) pack[k] = (int)std::lround((k + 24) * spb);
        maxOff = pack[335];
        double sc = fs / 35468950.0;
        int last = (int)std::lround(210 * sc), step = std::max(1, (int)std::lround(2 * sc));
        for (int p = 0; p <= last; p += step) pos.push_back(p);
    }
    // y: 8-bit samples of the line; out: the 42 bytes. Rows 1-25 with few parity errors, headers with a readable
    // page address, 8/30
    bool read(const uint8_t *y, int n, uint8_t out[42]) const
    {
        struct C { float c; int p; };
        C best[8];
        int nb = 0;
        for (int p : pos) {
            if (p + maxOff >= n) break;
            int s = 0;
            for (int k = 0; k < 24; k++) s += prefix[k] ? y[p + pre[k]] : -(int)y[p + pre[k]];
            float c = s / 24.0f;
            if (c < 6) continue;
            if (nb < 8) best[nb++] = {c, p};
            else {
                int w = 0;
                for (int i = 1; i < 8; i++) if (best[i].c < best[w].c) w = i;
                if (c > best[w].c) best[w] = {c, p};
            }
        }
        std::sort(best, best + nb, [](const C &a, const C &b) { return a.c > b.c; });
        for (int i = 0; i < nb; i++) {
            int p = best[i].p;
            float clk[24], lo[12], hi[12];
            int nl = 0, nh = 0;
            for (int k = 0; k < 24; k++) { clk[k] = y[p + pre[k]]; (prefix[k] ? hi[nh++] : lo[nl++]) = clk[k]; }
            float srt[24];
            memcpy(srt, clk, sizeof srt);
            std::sort(srt, srt + 24);
            float base = (srt[11] + srt[12]) / 2;
            int mis = 0;
            for (int k = 0; k < 24; k++) mis += (clk[k] > base) != (prefix[k] != 0);
            if (mis > 2) continue;
            std::sort(lo, lo + 12);
            std::sort(hi, hi + 12);
            auto pct = [](const float *v, double q) { double x = q * 11; int a = (int)x; double f = x - a; return a >= 11 ? v[11] : (float)(v[a] + f * (v[a + 1] - v[a])); };
            float thr = (pct(lo, 0.65) + pct(hi, 0.35)) / 2;
            if (thr <= 0) continue;
            for (int j = 0; j < 42; j++) {
                int v = 0;
                for (int b = 0; b < 8; b++) v |= (y[p + pack[j * 8 + b]] > thr) << b;
                out[j] = (uint8_t)v;
            }
            int a = ham::fix[out[0]], b = ham::fix[out[1]];
            if (a < 0 || b < 0) continue;
            int mag = (a & 7) ? (a & 7) : 8;
            int row = (a >> 3) | (b << 1);
            int par = 0;
            if (row == 0) {
                int badh = 0;
                for (int k = 2; k < 10; k++) badh += ham::fix[out[k]] < 0;
                bool is3da = (mag == 3 && ham::fix[out[2]] == 0xA && ham::fix[out[3]] == 0xD);
                if (is3da) {
                    if (badh > 1) continue;
                } else {
                    for (int k = 10; k < 42; k++) par += oddPar(out[k]);
                    if (badh > 1 || par < 25) continue;
                }
            } else {
                // Allow mag=3 row=1 binary Win32 SYSTEMTIME heartbeat for Page 3DA (0x01 + year 1990..2030)
                bool is3daTime = (mag == 3 && row == 1 && out[2] == 0x01 &&
                                  (uint16_t)(out[3] | (out[4] << 8)) >= 1990 && (uint16_t)(out[3] | (out[4] << 8)) <= 2030 &&
                                  (uint16_t)(out[5] | (out[6] << 8)) >= 1 && (uint16_t)(out[5] | (out[6] << 8)) <= 12);
                if (!is3daTime) {
                    if (row > 25 && !(row == 30 && (a & 7) == 0)) continue;
                    for (int k = 2; k < 42; k++) par += oddPar(out[k]);
                    if (row <= 25 && par < 33) continue;
                }
            }
            out[0] = ham::enc[a];   // the address as read (mended)
            out[1] = ham::enc[b];
            return true;
        }
        return false;
    }
};

struct Pk { int64_t frame; uint8_t b[42]; };

// one pass over the file: level and spread of every stored line (the fingerprint of vbisplit), the VPS network, the
// VITC user bits and the teletext page headers and 8/30 packets of every frame
bool featurePass(const std::string &path, VbiFormat format, SplitFeatures &f, std::vector<uint16_t> &cni, std::vector<uint8_t> &vpsB4, std::vector<uint32_t> &vitcUser,
                 std::vector<int> &vitcSec, std::vector<Pk> &hdr, std::vector<Pk> &p830, std::vector<Pk> &wp3daTime, int64_t &display, const ChanOptions &o, std::string &err)
{
    VbiFile vf;
    if (!vf.open(path, err, format)) return false;
    f = SplitFeatures();
    f.path = path;
    f.geom = vf.geom();
    f.frameBytes = f.geom.fileFrameBytes();
    f.lines = (int)(f.frameBytes / f.geom.lineBytes);
    f.frames = vf.size() / f.frameBytes;
    f.fps = f.geom.pal ? 25.0 : 30000.0 / 1001.0;
    const VbiGeometry g = f.geom;
    vf.close();
    if (f.frames <= 0 || f.lines <= 0) { err = "file too small"; return false; }
    const bool same = f.lines == g.linesPerFrame;   // stored lines are the used ones (their TV lines are known)
    // VPS: line 16 of field 1 (a tape or a card may move it 1-2 lines), plus line 329 (field 2 line 16) as fallback
    std::vector<int> vpsRows;
    if (g.pal && same) {
        for (int l = 0; l < g.linesPerFrame; l++) {
            int ln, fl;
            lineOf(g, l, ln, fl);
            if (fl == 1 && ln >= 14 && ln <= 18) vpsRows.push_back(l);
        }
        for (int l = 0; l < g.linesPerFrame; l++) {
            int ln, fl;
            lineOf(g, l, ln, fl);
            if (fl == 2 && ln == 16) vpsRows.push_back(l);
        }
    }
    cni.assign((size_t)f.frames, 0);
    vpsB4.assign((size_t)f.frames, 0);
    vitcUser.assign((size_t)f.frames, 0);
    vitcSec.assign((size_t)f.frames, -1);
    hdr.clear();
    p830.clear();
    wp3daTime.clear();
    display = 0;
    FILE *in = _wfopen(widen(path).c_str(), L"rb");
    if (!in) { err = "cannot open " + path; return false; }
    f.mean.assign((size_t)f.frames * f.lines, 0);
    f.sd.assign((size_t)f.frames * f.lines, 0);
    const bool u16 = g.fmt != 0;
    const int samples = g.lineBytes / (u16 ? 2 : 1);
    const int n = std::min(g.validSamples > 0 ? g.validSamples : samples, samples);
    const double fs = g.lineSamples * g.lineRate;
    WstQuick wst;
    if (g.pal) wst.init(fs);
    std::vector<float> y(n);
    std::vector<uint8_t> y8(samples);
    std::set<int> vitcLines;
    const int64_t chunk = std::max<int64_t>(1, (64 << 20) / f.frameBytes);
    std::vector<uint8_t> buf((size_t)(chunk * f.frameBytes));
    int lastPct = -1;
    for (int64_t i = 0; i < f.frames;) {
        if (o.cancel && *o.cancel) { fclose(in); err = "cancelled"; return false; }
        int64_t k = std::min(chunk, f.frames - i);
        size_t got = fread(buf.data(), 1, (size_t)(k * f.frameBytes), in);
        k = (int64_t)got / f.frameBytes;
        if (k <= 0) break;
        for (int64_t j = 0; j < k; j++) {
            const int64_t fr = i + j;
            const uint8_t *frp = &buf[(size_t)(j * f.frameBytes)];
            for (int l = 0; l < f.lines; l++) {
                const uint8_t *p = frp + (int64_t)l * g.lineBytes;
                uint64_t s = 0, s2 = 0;
                if (u16) for (int x = 0; x < samples; x++) { unsigned v = p[2 * x + 1]; s += v; s2 += v * v; }
                else for (int x = 0; x < samples; x++) { unsigned v = p[x]; s += v; s2 += v * v; }
                double m = (double)s / samples, var = (double)s2 / samples - m * m;
                float sd = (float)std::sqrt(std::max(0.0, var));
                f.mean[(size_t)fr * f.lines + l] = (float)m;
                f.sd[(size_t)fr * f.lines + l] = sd;
                if (g.pal && sd >= 5) {
                    const uint8_t *z = p;
                    if (u16) { for (int x = 0; x < samples; x++) y8[x] = p[2 * x + 1]; z = y8.data(); }
                    Pk pk;
                    if (wst.read(z, samples, pk.b)) {
                        int a = ham::dec[pk.b[0]], b = ham::dec[pk.b[1]];
                        int mag = (a & 7) ? (a & 7) : 8;
                        int row = (a >> 3) | (b << 1);
                        pk.frame = fr;
                        if (row == 0) hdr.push_back(pk);
                        else if (row == 30 && (a & 7) == 0) p830.push_back(pk);
                        else if (mag == 3 && row == 1 && pk.b[2] == 0x01 &&
                                 (uint16_t)(pk.b[3] | (pk.b[4] << 8)) >= 1990 && (uint16_t)(pk.b[3] | (pk.b[4] << 8)) <= 2030)
                            wp3daTime.push_back(pk);
                        else display++;
                    }
                }
            }
            for (int l : vpsRows) {
                const uint8_t *p = frp + (int64_t)l * g.lineBytes;
                for (int x = 0; x < n; x++) y[x] = u16 ? (p[2 * x] | (p[2 * x + 1] << 8)) / 256.0f : (float)p[x];
                uint8_t b[13];
                if (vpsRead(y.data(), n, fs, b)) {
                    int c = vpsLabel(b).cni;
                    if (c && c != 0xFFF) { cni[(size_t)fr] = (uint16_t)c; vpsB4[(size_t)fr] = b[1]; break; }
                }
            }
            // VITC: every line once a second, the lines it was found on every frame
            if (same) {
                bool look = fr % 25 == 0;
                for (int l = 0; l < f.lines; l++) {
                    if (!look && !vitcLines.count(l)) continue;
                    if (f.sd[(size_t)fr * f.lines + l] < 20) continue;
                    VitcCode c;
                    float q;
                    if (vitcSlice(frp + (int64_t)l * g.lineBytes, g.fmt, n, g.lineSamples, g.pal, c, q)) {
                        vitcLines.insert(l);
                        if (c.hour >= 0 && c.hour < 24 && c.minute >= 0 && c.minute < 60 && c.second >= 0 && c.second < 60 && vitcSec[(size_t)fr] < 0)
                            vitcSec[(size_t)fr] = c.hour * 3600 + c.minute * 60 + c.second;
                        if (c.user) { vitcUser[(size_t)fr] = c.user; break; }
                    }
                }
            }
        }
        i += k;
        int pc = (int)(100 * i / f.frames);
        if (pc / 10 != lastPct / 10) { lastPct = pc; say(o, fmt("  reading the lines: %d%%", pc)); }
    }
    fclose(in);
    if (getenv("TR_CHAN_DEBUG")) {
        std::string t = "  VITC lines:";
        for (int l : vitcLines) t += fmt(" %d", l);
        say(o, t);
    }
    return true;
}

// Fast sampled MLSE pass for VHS / Russian tapes where WstQuick's threshold slicer finds almost no headers:
// reads short bursts (12 frames every 150 frames = 6 s) with LiveDecoder to recover page headers, 8/30 packets,
// on-air clocks, and broadcast dates printed on rows 1-4 (e.g. TELEINF "22.09.97   w&pusk 17:00").
void mlseScanPass(const std::string &path, const SplitFeatures &f, std::vector<Pk> &hdr, std::vector<Pk> &p830,
                  std::vector<std::pair<int64_t, int>> &bodyDateAt, int64_t &display, const ChanOptions &o)
{
    if (!f.geom.pal || f.frames <= 0 || f.frameBytes <= 0) return;
    FILE *in = _wfopen(widen(path).c_str(), L"rb");
    if (!in) return;
    say(o, "  scanning VHS teletext headers & page dates with MLSE...");
    LiveDecoder dec;
    dec.reset(f.geom);
    dec.setGpu(false);
    const int64_t stride = std::max<int64_t>(25, (int64_t)std::llround(6.0 * f.fps));
    const int64_t burst = 12;
    std::vector<uint8_t> frame((size_t)f.frameBytes);
    size_t prevPk = 0;
    int lastPct = -1;
    for (int64_t f0 = 0; f0 < f.frames; f0 += stride) {
        if (o.cancel && *o.cancel) break;
        if (_fseeki64(in, f0 * f.frameBytes, SEEK_SET) != 0) break;
        for (int64_t j = 0; j < burst && f0 + j < f.frames; j++) {
            if (fread(frame.data(), 1, (size_t)f.frameBytes, in) != (size_t)f.frameBytes) break;
            dec.feed(frame.data());
            std::vector<uint8_t> all = dec.sessionPackets();
            const int64_t fr = f0 + j;
            for (size_t q = prevPk; q + 42 <= all.size(); q += 42) {
                const uint8_t *p = &all[q];
                int a = ham::fix[p[0]], b = ham::fix[p[1]];
                if (a < 0 || b < 0) continue;
                int row = (a >> 3) | (b << 1);
                Pk pk;
                pk.frame = fr;
                memcpy(pk.b, p, 42);
                pk.b[0] = ham::enc[a];
                pk.b[1] = ham::enc[b];
                if (row == 0) hdr.push_back(pk);
                else if (row == 30 && (a & 7) == 0) p830.push_back(pk);
                else {
                    display++;
                    if (row >= 1 && row <= 4) {
                        int bad = 0;
                        std::string s(40, ' ');
                        for (int k = 0; k < 40; k++) {
                            uint8_t c = p[2 + k];
                            if (!oddPar(c)) { bad++; s[k] = ' '; continue; }
                            c &= 0x7F;
                            s[k] = (c >= 0x20 && c < 0x7F) ? (char)c : ' ';
                        }
                        Ymd d;
                        if (bad <= 3 && headerDate(s, d) && d.y >= 1990 && d.y <= 2030)
                            bodyDateAt.push_back({fr, packYmd(d)});
                    }
                }
            }
            prevPk = all.size();
        }
        int pc = (int)(100 * f0 / f.frames);
        if (pc / 20 != lastPct / 20) { lastPct = pc; say(o, fmt("  MLSE scan: %d%% (%zu headers, %zu page dates)", pc, hdr.size(), bodyDateAt.size())); }
    }
    fclose(in);
    dec.joinProbe();
    dec.waitTemplates();
    dec.waitBent();
    say(o, fmt("  MLSE scan done: %zu headers, %zu page dates", hdr.size(), bodyDateAt.size()));
}

}  // namespace

// ================================================================ one recording
bool chanScan(const std::string &rec, const ChanOptions &o, std::vector<ChanPart> &parts, std::string &err)
{
    say(o, "=== " + rec);
    // the layout as the decoder sees it (signal, .info): several layouts share a frame size
    VbiFormat format = VbiFormat::Unknown;
    {
        DecodeOptions po;
        po.probeOnly = true;
        po.cancel = o.cancel;
        DecodeResult pr;
        std::string perr;
        if (decodeFile(rec, po, pr, perr) && pr.geom.format != VbiFormat::Unknown) format = pr.geom.format;
    }
    SplitFeatures f;
    std::vector<uint16_t> cniF;
    std::vector<uint8_t> b4F;
    std::vector<uint32_t> vitcF;
    std::vector<int> vitcSecF;
    std::vector<Pk> hdrP, p830P, wp3daP;
    std::vector<std::pair<int64_t, int>> bodyDateAt;
    int64_t display = 0;
    if (!featurePass(rec, format, f, cniF, b4F, vitcF, vitcSecF, hdrP, p830P, wp3daP, display, o, err)) return false;
    if ((o.russianMode || hdrP.size() < 20) && f.geom.pal && f.frames > 0)
        mlseScanPass(rec, f, hdrP, p830P, bodyDateAt, display, o);
    const int64_t N = f.frames;
    const double fps = f.fps;
    std::string info = fmt("format %s, %dx%d@%dHz %s\n", formatKey(f.geom.format), f.geom.lineBytes, f.lines, f.geom.pal ? 25 : 30, f.geom.pal ? "PAL/SECAM" : "NTSC");

    // ---- teletext evidence of every frame
    std::map<std::string, int> keyId;
    std::vector<std::string> keyName;
    std::vector<std::pair<int64_t, int>> hdrAt;          // frame, header station
    std::vector<std::pair<int64_t, int>> dateAt;         // frame, header date (packed)
    std::vector<std::pair<int64_t, int>> clockAt;        // frame, on-air clock seconds (0..86399)
    std::vector<std::pair<int64_t, int>> niAt, mjdAt;    // frame, NI / 8/30 date
    std::map<int, std::map<std::string, int>> statusOf;  // NI -> status texts
    const int64_t headers = (int64_t)hdrP.size();
    for (auto &pk : hdrP) {
        const uint8_t *p = pk.b;
        const int64_t fr = pk.frame;
        int a = ham::dec[p[0]];
        int mag = (a & 7) ? (a & 7) : 8;
        int u = ham::fix[p[2]], t = ham::fix[p[3]];
        int page = u < 0 || t < 0 ? -1 : (mag << 8) | (t << 4) | u;
        // Dedicated VBI Web-Push Page 3DA (no regular ASCII header; bytes 10..33 are Hamming 8/4)
        if (page == 0x3DA) {
            std::string st = "VBI WEBPUSH 3DA";
            auto it = keyId.find(st);
            int id = it != keyId.end() ? it->second : (int)keyName.size();
            if (it == keyId.end()) { keyId[st] = id; keyName.push_back(st); }
            hdrAt.push_back({fr, id});
            continue;
        }
        int bad = 0;
        std::string h(32, ' ');
        for (int k = 0; k < 32; k++) {
            uint8_t c = p[10 + k];
            if (!oddPar(c)) { bad++; h[k] = '?'; continue; }
            c &= 0x7F;
            h[k] = c >= 0x20 && c < 0x7F ? (char)c : ' ';
        }
        if (bad > 3) continue;
        std::string st = headerStation(h, page);
        if (!st.empty()) {
            // Normalize noisy Turkish TRT Telegun headers ("PELEGN", "TELEG^N" -> "TRT TELEGUN")
            std::string sq = squeeze(st);
            if (sq == "TELEGN" || sq == "PELEGN" || sq == "TELEGUN" || sq == "TRTTELEGUN" || sq == "TRTTELEGN") st = "TRT TELEGUN";
            if (o.russianMode) st = normalizeRussianStation(st);
            auto it = keyId.find(st);
            int id;
            if (it != keyId.end()) id = it->second;
            else { id = (int)keyName.size(); keyId[st] = id; keyName.push_back(st); }
            hdrAt.push_back({fr, id});
        }
        Ymd d;
        if (bad == 0 && headerDate(h, d)) dateAt.push_back({fr, packYmd(d)});
        int clk = bad <= 2 ? headerClockSec(h) : -1;
        if (clk >= 0) clockAt.push_back({fr, clk});
    }
    // Extract exact dates from Page 3DA sub=0078 Win32 SYSTEMTIME heartbeats
    for (auto &pk : wp3daP) {
        const uint8_t *d = pk.b + 2;
        int yr = d[1] | (d[2] << 8);
        int mo = d[3] | (d[4] << 8);
        int dy = d[7] | (d[8] << 8);
        Ymd y{yr, mo, dy};
        if (okYmd(y) && yr >= 1990 && yr <= 2030) dateAt.push_back({pk.frame, packYmd(y)});
    }
    for (auto &pk : p830P) {
        const uint8_t *p = pk.b;
        const int64_t fr = pk.frame;
        int dc = ham::fix[p[2]];
        if (dc < 0 || dc > 3) continue;
        if ((dc >> 1) == 1) {
            // Packet 8/30 format 2 (PDC, EN 300 231)
            Pdc8302 pdc;
            if (pdc8302Decode(p, pdc) && pdc.cni && pdc.cni != 0xFFFF) {
                int mapped = pdc.cni;
                if (const NetworkEntry *ne = networkBy8302(pdc.cni)) {
                    if (ne->ni8301) mapped = ne->ni8301;
                }
                niAt.push_back({fr, mapped});
                if (!pdc.status.empty()) statusOf[mapped][pdc.status]++;
            }
            continue;
        }
        int ni = (rev8(p[9]) << 8) | rev8(p[10]);
        if (ni && ni != 0xFFFF) niAt.push_back({fr, ni});
        auto dg = [](int x) { return x - 1; };
        int dd[5] = {dg(p[12] & 15), dg(p[13] >> 4), dg(p[13] & 15), dg(p[14] >> 4), dg(p[14] & 15)};
        bool ok = true;
        for (int x : dd) ok &= x >= 0 && x <= 9;
        if (ok) {
            long mjd = dd[0] * 10000L + dd[1] * 1000 + dd[2] * 100 + dd[3] * 10 + dd[4];
            Ymd y = mjdYmd(mjd);
            if (mjd > 40000 && mjd < 70000 && okYmd(y)) mjdAt.push_back({fr, packYmd(y)});
        }
        std::string s;
        bool sok = true;
        for (int k = 22; k < 42; k++) { if (!oddPar(p[k])) sok = false; int c = p[k] & 0x7F; s += c >= 0x20 && c < 0x7F ? (char)c : ' '; }
        if (sok && ni && ni != 0xFFFF) statusOf[ni][strip(s)]++;
    }
    say(o, fmt("  %lld frames; teletext headers %lld, rows %lld; 8/30 network codes %zu; VPS frames %lld; VITC user bits in %lld frames", (long long)N,
               (long long)headers, (long long)display, niAt.size(), (long long)std::count_if(cniF.begin(), cniF.end(), [](uint16_t c) { return c != 0; }),
               (long long)std::count_if(vitcF.begin(), vitcF.end(), [](uint32_t c) { return c != 0; })));

    // ---- which codes are real: a station read often, its misreadings taken to it
    std::vector<int> keyCount(keyName.size(), 0), keyMap(keyName.size(), -1);
    for (auto &h : hdrAt) keyCount[h.second]++;
    for (size_t k = 0; k < keyName.size(); k++) if (keyCount[k] >= 3) keyMap[k] = (int)k;
    for (size_t k = 0; k < keyName.size(); k++) {
        if (keyMap[k] >= 0) continue;
        int best = -1, bd = 99;
        for (size_t q = 0; q < keyName.size(); q++) {
            if (keyCount[q] < 3) continue;
            int d = editDist(keyName[k], keyName[q]);   // one misread character (EBN / NBC are two apart)
            if (d <= 1 && keyName[q].size() >= 4 && d < bd) { bd = d; best = (int)q; }
        }
        keyMap[k] = best;
    }
    std::map<int, int> niCount, cniCount;
    for (auto &x : niAt) niCount[x.second]++;
    for (auto c : cniF) if (c) cniCount[c]++;
    auto niOk = [&](int ni) { auto it = niCount.find(ni); return it != niCount.end() && it->second >= 5; };
    auto cniOk = [&](int c) { auto it = cniCount.find(c); return it != cniCount.end() && (it->second >= 50 || (it->second >= 10 && !vpsCniName(c).empty())); };

    // ---- nodes: header stations, NI, CNI; linked when one second has each of them alone
    std::map<std::string, int> node;
    std::vector<std::string> nodeName;
    auto nodeOf = [&](const std::string &k) { auto it = node.find(k); if (it != node.end()) return it->second; node[k] = (int)nodeName.size(); nodeName.push_back(k); return (int)nodeName.size() - 1; };
    const int64_t S = (N + 24) / 25;
    std::vector<std::map<int, int>> secH(S), secN(S), secC(S);
    for (auto &h : hdrAt) if (keyMap[h.second] >= 0) secH[h.first / 25][keyMap[h.second]]++;
    for (auto &x : niAt) if (niOk(x.second)) secN[x.first / 25][x.second]++;
    for (int64_t fr = 0; fr < N; fr++) if (cniF[fr] && cniOk(cniF[fr])) secC[fr / 25][cniF[fr]]++;
    auto dominant = [](const std::map<int, int> &m, int minN) {
        int tot = 0, best = -1, bn = 0;
        for (auto &kv : m) { tot += kv.second; if (kv.second > bn) { bn = kv.second; best = kv.first; } }
        return bn >= minN && bn * 10 >= tot * 7 ? best : -1;
    };
    std::map<std::pair<int, int>, int> link;
    std::map<int, int> domSec;   // the seconds each code is the dominant one
    for (int64_t s = 0; s < S; s++) {
        std::vector<int> ns;
        int h = dominant(secH[s], 2), ni = dominant(secN[s], 1), c = dominant(secC[s], 5);
        if (h >= 0) ns.push_back(nodeOf("H:" + keyName[h]));
        if (ni >= 0) ns.push_back(nodeOf(fmt("N:%04X", ni)));
        if (c >= 0) ns.push_back(nodeOf(fmt("C:%03X", c)));
        for (int n : ns) domSec[n]++;
        for (size_t a = 0; a < ns.size(); a++)
            for (size_t b = a + 1; b < ns.size(); b++) link[{std::min(ns[a], ns[b]), std::max(ns[a], ns[b])}]++;
    }
    // every code read becomes a node (also those never linked)
    for (size_t k = 0; k < keyName.size(); k++) if (keyMap[k] == (int)k) nodeOf("H:" + keyName[k]);
    for (auto &kv : niCount) if (niOk(kv.first)) nodeOf(fmt("N:%04X", kv.first));
    for (auto &kv : cniCount) if (cniOk(kv.first)) nodeOf(fmt("C:%03X", kv.first));
    Uf uf;
    uf.p.resize(nodeName.size());
    std::iota(uf.p.begin(), uf.p.end(), 0);
    uf.ni.resize(nodeName.size());
    uf.cni.resize(nodeName.size());
    for (size_t i = 0; i < nodeName.size(); i++) {
        int v = (int)strtol(nodeName[i].c_str() + 2, nullptr, 16);
        if (nodeName[i][0] == 'N') uf.ni[i].insert(v);
        if (nodeName[i][0] == 'C') uf.cni[i].insert(v);
    }
    std::vector<std::pair<int, std::pair<int, int>>> edges;
    auto strong = [&](const std::pair<std::pair<int, int>, int> &kv) {
        int x = kv.first.first, y = kv.first.second;
        // a page header goes with a code when a quarter of its own seconds have that code (Euronews' header read
        // through the Onyx stretch is no Onyx); two codes: a quarter of the rarer one
        int base = nodeName[x][0] == 'H' ? domSec[x] : nodeName[y][0] == 'H' ? domSec[y] : std::min(domSec[x], domSec[y]);
        return kv.second >= 3 && kv.second * 4 >= base;
    };
    for (auto &kv : link) if (strong(kv)) edges.push_back({kv.second, kv.first});
    std::sort(edges.rbegin(), edges.rend());
    std::set<int> ambiguous;   // a header station two networks send (Televideo of RAI 1 and RAI 3)
    for (auto &e : edges) {
        int a = uf.find(e.second.first), b = uf.find(e.second.second);
        if (a == b) continue;
        auto clash = [](const std::set<int> &x, const std::set<int> &y) { return !x.empty() && !y.empty() && x != y; };
        if (clash(uf.ni[a], uf.ni[b]) || clash(uf.cni[a], uf.cni[b])) {
            for (int nd : {e.second.first, e.second.second}) if (nodeName[nd][0] == 'H') ambiguous.insert(nd);
            continue;
        }
        uf.p[b] = a;
        uf.ni[a].insert(uf.ni[b].begin(), uf.ni[b].end());
        uf.cni[a].insert(uf.cni[b].begin(), uf.cni[b].end());
    }
    // a station linked to two networks says nothing alone
    for (auto &kv : link)
        if (strong(kv)) {
            int a = kv.first.first, b = kv.first.second;
            for (auto [h, other] : {std::pair<int, int>{a, b}, {b, a}})
                if (nodeName[h][0] == 'H' && nodeName[other][0] != 'H' && uf.find(h) != uf.find(other)) ambiguous.insert(h);
        }

    // ---- the channel of every frame: VPS, else 8/30, else the header station
    std::vector<int> lab((size_t)N, -1);
    for (auto &h : hdrAt) {
        int k = keyMap[h.second];
        if (k < 0) continue;
        int nd = node["H:" + keyName[k]];
        if (!ambiguous.count(nd)) lab[h.first] = uf.find(nd);
    }
    for (auto &x : niAt) if (niOk(x.second)) lab[x.first] = uf.find(node[fmt("N:%04X", x.second)]);
    for (int64_t fr = 0; fr < N; fr++) if (cniF[fr] && cniOk(cniF[fr])) lab[fr] = uf.find(node[fmt("C:%03X", cniF[fr])]);
    // a misread frame among another channel's frames: the majority of the second around
    std::vector<std::pair<int64_t, int>> L;
    for (int64_t fr = 0; fr < N; fr++) if (lab[fr] >= 0) L.push_back({fr, lab[fr]});
    std::vector<int> sm(L.size());
    {
        size_t lo = 0, hi = 0;
        std::map<int, int> win;
        for (size_t i = 0; i < L.size(); i++) {
            while (hi < L.size() && L[hi].first <= L[i].first + 12) win[L[hi++].second]++;
            while (L[lo].first < L[i].first - 12) { if (--win[L[lo].second] == 0) win.erase(L[lo].second); lo++; }
            int best = L[i].second, bn = 0;
            for (auto &kv : win) if (kv.second > bn) { bn = kv.second; best = kv.first; }
            sm[i] = best;
        }
    }
    struct Run { int c; int64_t s, e; int n; bool conf = false, sparse = false; };
    std::vector<Run> runs;
    const int64_t gap = (int64_t)(o.gapSec * fps);
    for (size_t i = 0; i < L.size(); i++) {
        if (!runs.empty() && runs.back().c == sm[i] && L[i].first - runs.back().e < gap) { runs.back().e = L[i].first + 1; runs.back().n++; continue; }
        runs.push_back({sm[i], L[i].first, L[i].first + 1, 1, false, false});
    }
    runs.erase(std::remove_if(runs.begin(), runs.end(), [](const Run &x) { return x.n < 3; }), runs.end());
    // a stretch told by its headers takes the network its own VPS or 8/30 readings name (a header two networks send:
    // Televideo of RAI 1 and RAI 3)
    for (auto &x : runs) {
        std::map<int, int> nc, cc;
        int nt = 0, ct = 0;
        for (auto it = std::lower_bound(niAt.begin(), niAt.end(), std::pair<int64_t, int>{x.s, INT32_MIN}); it != niAt.end() && it->first < x.e; ++it)
            if (niOk(it->second)) { nc[it->second]++; nt++; }
        for (int64_t fr = x.s; fr < x.e; fr++) if (cniF[fr] && cniOk(cniF[fr])) { cc[cniF[fr]]++; ct++; }
        auto top = [](const std::map<int, int> &m, int tot) { for (auto &kv : m) if (kv.second * 10 >= tot * 7) return kv.first; return -1; };
        int c = -1;
        if (ct >= 10 && top(cc, ct) >= 0) c = uf.find(node[fmt("C:%03X", top(cc, ct))]);
        else if (nt >= 2 && top(nc, nt) >= 0) c = uf.find(node[fmt("N:%04X", top(nc, nt))]);
        if (c >= 0) { x.c = c; x.conf = true; }
    }
    // a channel, a dropout of a few seconds, the same channel: one part
    {
        std::vector<Run> m;
        for (auto &x : runs) {
            if (!m.empty() && m.back().c == x.c && x.s - m.back().e <= (int64_t)(10 * fps)) { m.back().e = x.e; m.back().n += x.n; m.back().conf |= x.conf; continue; }
            m.push_back(x);
        }
        runs.swap(m);
    }
    // the frames before the first sign and after the last: up to a second, never into the neighbour
    for (size_t i = 0; i < runs.size(); i++) {
        int64_t before = i ? (runs[i].s - runs[i - 1].e) / 2 : runs[i].s;
        int64_t after = i + 1 < runs.size() ? (runs[i + 1].s - runs[i].e) / 2 : N - runs[i].e;
        runs[i].s -= std::min<int64_t>((int64_t)fps, std::max<int64_t>(0, before));
        runs[i].e += std::min<int64_t>((int64_t)fps, std::max<int64_t>(0, after));
    }

    // ---- between them: a stretch with one set of VBI lines (vbisplit) and a few signs of a channel only (a weak
    // capture reads few headers) is that channel; with none at all and long enough, a channel of its own (unknown)
    SplitParams sp;
    sp.minLen = o.minUnknown;
    std::vector<SplitSegment> split = splitDetect(f, sp);
    const int64_t minU = (int64_t)(o.minUnknown * fps);
    std::vector<std::pair<int64_t, int64_t>> unknownSpans;
    {
        std::vector<std::pair<int64_t, int64_t>> gaps;
        int64_t at = 0;
        for (auto &x : runs) { if (x.s - at >= (int64_t)(2 * fps)) gaps.push_back({at, x.s}); at = std::max(at, x.e); }
        if (N - at >= (int64_t)(2 * fps)) gaps.push_back({at, N});
        std::vector<Run> sparse;
        for (auto &g : gaps)
            for (auto &sg : split) {
                if (!sg.record) continue;
                int64_t a = std::max(g.first, sg.start), b = std::min(g.second, sg.end);
                if (b - a < (int64_t)(2 * fps)) continue;
                std::map<int, int> cnt;
                int tot = 0;
                for (int64_t fr = a; fr < b; fr++) if (lab[fr] >= 0) { cnt[lab[fr]]++; tot++; }
                int c = -1;
                for (auto &kv : cnt) if (kv.second * 10 >= tot * 7) c = kv.first;
                if (tot >= 2 && c >= 0) sparse.push_back({c, a, b, tot, false, true});
                else if (b - a >= minU) unknownSpans.push_back({a, b});
            }
        if (!sparse.empty()) {
            runs.insert(runs.end(), sparse.begin(), sparse.end());
            std::sort(runs.begin(), runs.end(), [](const Run &x, const Run &y) { return x.s < y.s; });
            std::vector<Run> m;
            for (auto &x : runs) {
                if (!m.empty() && m.back().c == x.c && x.s - m.back().e <= (int64_t)(10 * fps)) {
                    m.back().e = std::max(m.back().e, x.e); m.back().n += x.n; m.back().conf |= x.conf; m.back().sparse &= x.sparse; continue;
                }
                m.push_back(x);
            }
            runs.swap(m);
        }
    }

    // ---- a stretch whose page headers change their date (the same channel from two passes of the tape a few seconds
    // apart: Polsat 1996 / 1997 at 31:14) is two parts
    {
        std::vector<Run> out;
        for (auto &x : runs) {
            std::map<int, int> cnt;
            std::map<int, std::pair<int64_t, int64_t>> span;
            int total = 0;
            for (auto it = std::lower_bound(dateAt.begin(), dateAt.end(), std::pair<int64_t, int>{x.s, INT32_MIN}); it != dateAt.end() && it->first < x.e; ++it) {
                if (it->second / 10000 == 0) continue;
                total++;
                if (!cnt[it->second]++) span[it->second] = {it->first, it->first};
                span[it->second].second = it->first;
            }
            std::vector<std::pair<int64_t, int64_t>> s2v;   // first, last frame of each date read often
            std::vector<int> big;
            for (auto &kv : cnt)
                if (kv.second >= 5 && kv.second * 10 >= total) big.push_back(kv.first);
            for (int d : big) s2v.push_back(span[d]);
            std::sort(s2v.begin(), s2v.end());
            bool apart = s2v.size() >= 2;
            for (size_t k = 0; k + 1 < s2v.size() && apart; k++) apart = s2v[k].second < s2v[k + 1].first;
            if (!apart) { out.push_back(x); continue; }
            std::vector<std::pair<int64_t, int>> s2;
            std::vector<int64_t> l2;
            for (auto &sp : s2v) { s2.push_back({sp.first, 0}); l2.push_back(sp.second); }
            int64_t from = x.s;
            for (size_t k = 0; k + 1 < s2.size(); k++) {
                int64_t cut = (l2[k] + s2[k + 1].first) / 2 + 1;
                Run y = x; y.s = from; y.e = cut; out.push_back(y);
                from = cut;
            }
            Run y = x; y.s = from; out.push_back(y);
        }
        runs.swap(out);
    }

    // ---- Russian channels / clock-jump split: consecutive recordings of the same channel on different days
    // (e.g. TELEINF where headers have HH:MM:SS clock but no date) show a sharp jump in (clockSec - frame/fps)
    if (o.russianMode && clockAt.size() >= 10) {
        std::sort(clockAt.begin(), clockAt.end());
        auto medOf = [](std::vector<int> v) {
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            return v[v.size() / 2];
        };
        std::vector<Run> out;
        for (auto &x : runs) {
            std::vector<std::pair<int64_t, int>> pts;
            for (auto it = std::lower_bound(clockAt.begin(), clockAt.end(), std::pair<int64_t, int>{x.s, INT32_MIN});
                 it != clockAt.end() && it->first < x.e; ++it) {
                pts.push_back({it->first, it->second - (int)std::llround(it->first / fps)});
            }
            if (pts.size() < 10) { out.push_back(x); continue; }
            std::vector<int64_t> cuts;
            int64_t lastCut = x.s;
            const int W = 4;
            for (size_t i = W; i + W < pts.size(); i++) {
                std::vector<int> a, b;
                for (int k = 0; k < W; k++) { a.push_back(pts[i - k].second); b.push_back(pts[i + 1 + k].second); }
                int ma = medOf(a), mb = medOf(b);
                int diff = std::abs(mb - ma);
                if (std::abs(diff - 86400) <= 120) continue;   // midnight wrap
                if (diff > 120 && pts[i + 1].first - lastCut >= (int64_t)(30 * fps) && x.e - pts[i + 1].first >= (int64_t)(30 * fps)) {
                    int64_t cut = (pts[i].first + pts[i + 1].first) / 2;
                    cuts.push_back(cut);
                    lastCut = cut;
                    i += W;
                }
            }
            if (cuts.empty()) { out.push_back(x); continue; }
            int64_t from = x.s;
            for (int64_t cut : cuts) { Run y = x; y.s = from; y.e = cut; out.push_back(y); from = cut; }
            Run y = x; y.s = from; out.push_back(y);
        }
        runs.swap(out);
    }

    // ---- names of the channels
    std::map<int, std::string> nameOf, whyOf, countryOf, keyOf;
    {
        std::map<int, std::map<int, int>> hdrCount;   // channel -> station -> headers
        for (auto &h : hdrAt) {
            int k = keyMap[h.second];
            if (k < 0) continue;
            int c = uf.find(node["H:" + keyName[k]]);
            hdrCount[c][k]++;
        }
        std::set<int> chans;
        for (auto &x : runs) chans.insert(x.c);
        for (int c : chans) {
            std::string cniName, hdr, status, code, ctry;
            int cniV = -1, niV = -1;
            if (!uf.cni[c].empty()) {
                cniV = *uf.cni[c].begin();
                code = fmt("CNI %03X", cniV);
                ctry = cniCountry(cniV);
                // the station's own text in byte 4 (VIVA Zwei sends " VIVA 2" under the register's Comedy Central)
                std::vector<std::pair<int64_t, uint8_t>> b4;
                for (int64_t fr = 0; fr < N; fr++) if (cniF[fr] == cniV) b4.push_back({fr, b4F[fr]});
                std::string reg = vpsCniName(cniV), st = vpsDisplayName(vpsStationText(b4), cniV);
                cniName = st.empty() ? reg : (reg.empty() || squeeze(st) == squeeze(reg)) ? st : st + " (" + reg + ")";
            }
            if (!uf.ni[c].empty()) {
                niV = *uf.ni[c].begin();
                if (code.empty()) code = fmt("NI %04X", niV);
                if (ctry.empty()) ctry = niCountry(niV);
                int bn = 0;
                for (auto &kv : statusOf[niV]) if (kv.second > bn && !cleanName(kv.first).empty()) { bn = kv.second; status = cleanName(kv.first); }
            }
            int bn = 0, hk = -1;
            for (auto &kv : hdrCount[c]) if (kv.second > bn) { bn = kv.second; hk = kv.first; hdr = cleanName(keyName[kv.first]); }
            // the name: the register's for a VPS code, the station's own (8/30 status) or register for a teletext
            // network code, else the header's; the network code is what parts are glued by (the same in every recording)
            std::string niReg = niV >= 0 ? networkName8301(niV) : "";
            if (niReg.empty() && niV >= 0) niReg = networkName8302(niV);
            int sl = 0;
            for (char ch : status) sl += isalpha((unsigned char)ch) != 0;
            std::string name = !cniName.empty() ? cniName : niV >= 0 && sl >= 3 ? status : !hdr.empty() ? hdr : !niReg.empty() ? niReg : !status.empty() ? status : code;
            if (cniName.empty() && niV >= 0 && sl >= 3 && !hdr.empty()) {
                std::string a = squeeze(hdr), b = squeeze(status);
                if (a.find(b) == std::string::npos && b.find(a) == std::string::npos) name = status + " (" + hdr + ")";
            }
            keyOf[c] = cniV >= 0 ? fmt("C:%03X", cniV) : niV >= 0 ? fmt("N:%04X", niV) : hk >= 0 ? "H:" + keyName[hk] : fmt("X:%d", c);
            std::string why;
            if (cniV >= 0) why += fmt("VPS %03X%s", cniV, cniName.empty() ? "" : (" " + cniName).c_str());
            if (niV >= 0) why += (why.empty() ? "" : ", ") + fmt("8/30 NI %04X", niV) + (niReg.empty() ? "" : " " + niReg) + (status.empty() ? "" : " \"" + status + "\"");
            if (hk >= 0) why += (why.empty() ? "" : ", ") + fmt("header \"%s\" (%d)", keyName[hk].c_str(), bn);
            nameOf[c] = name;
            whyOf[c] = why;
            countryOf[c] = ctry;
        }
    }

    // ---- dates
    auto vitcDate = [&](int64_t s, int64_t e) {
        std::map<uint32_t, int> ub;
        for (int64_t fr = std::max<int64_t>(0, s); fr < std::min(e, N); fr++) if (vitcF[fr]) ub[vitcF[fr]]++;
        int bn = 0;
        uint32_t best = 0;
        for (auto &kv : ub) if (kv.second > bn) { bn = kv.second; best = kv.first; }
        if (bn < 10) return Ymd();
        std::string t = fmt("%08X", best);   // UB8..UB1: DDMMYYYY on the tapes that carry the date there
        if (!std::all_of(t.begin(), t.end(), ::isdigit)) return Ymd();
        Ymd y; y.d = atoi(t.substr(0, 2).c_str()); y.m = atoi(t.substr(2, 2).c_str()); y.y = atoi(t.substr(4).c_str());
        return okYmd(y) && y.y ? y : Ymd();
    };
    auto commonIn = [](const std::vector<std::pair<int64_t, int>> &v, int64_t s, int64_t e, bool full, int &n) {
        std::map<int, int> c;
        auto it = std::lower_bound(v.begin(), v.end(), std::pair<int64_t, int>{s, INT32_MIN});
        for (; it != v.end() && it->first < e; ++it) if ((it->second / 10000 != 0) == full) c[it->second]++;
        int best = 0;
        n = 0;
        for (auto &kv : c) if (kv.second > n) { n = kv.second; best = kv.first; }
        return best;
    };
    std::vector<ChanPart> mine;
    std::vector<Ymd> partial;
    for (auto &x : runs) {
        ChanPart p;
        p.rec = rec; p.start = x.s; p.end = x.e; p.fps = fps;
        p.channel = nameOf[x.c];
        p.key = keyOf[x.c];
        p.country = countryOf[x.c];
        p.frameBytes = f.frameBytes;
        p.info = info;
        p.why = whyOf[x.c] + (x.sparse ? fmt("; few signs (%d frames), one set of VBI lines", x.n) : "");
        p.confirmed = x.conf;
        p.sig = sigOf(f, x.s, x.e);
        for (int64_t fr = x.s; fr < x.e && fr < N; fr++) if (vitcSecF[(size_t)fr] >= 0) { if (p.vitcStart < 0) p.vitcStart = vitcSecF[(size_t)fr]; p.vitcEnd = vitcSecF[(size_t)fr]; }
        {
            std::map<int, int> hc;
            for (auto it = std::lower_bound(hdrAt.begin(), hdrAt.end(), std::pair<int64_t, int>{x.s, INT32_MIN}); it != hdrAt.end() && it->first < x.e; ++it)
                if (keyMap[it->second] >= 0) {
                    // a header read through another channel's stretch (Euronews under Onyx) is not this channel's
                    auto nd = node.find("H:" + keyName[keyMap[it->second]]);
                    if (nd != node.end() && (uf.find(nd->second) == x.c || ambiguous.count(nd->second))) hc[keyMap[it->second]]++;
                }
            int bn = 0;
            for (auto &kv : hc) if (kv.second > bn) { bn = kv.second; p.hdr = keyName[kv.first]; }
        }
        int nf = 0, nm = 0, np = 0;
        int full = commonIn(dateAt, x.s, x.e, true, nf), mjd = commonIn(mjdAt, x.s, x.e, true, nm), part = commonIn(dateAt, x.s, x.e, false, np);
        Ymd d;
        if (nf >= 3) { d = unpackYmd(full); p.why += fmt("; date: page headers (%d)", nf); }
        else if (nm >= 3) { d = unpackYmd(mjd); p.why += fmt("; date: 8/30 (%d)", nm); }
        else if (np >= 3) {
            d = unpackYmd(part);
            Ymd v = vitcDate(x.s, x.e);
            if (nm >= 1) d.y = unpackYmd(mjd).y;
            else if (v.y) d.y = v.y;
            p.why += fmt("; date: page headers, no year (%d)", np) + (nm >= 1 ? ", year 8/30" : v.y ? ", year VITC user bits" : "");
        }
        else { d = vitcDate(x.s, x.e); if (d.m) p.why += "; date: VITC user bits"; }
        if (!d.m && !bodyDateAt.empty()) {
            std::map<int, int> bc;
            for (auto &bd : bodyDateAt)
                if (bd.first >= x.s && bd.first < x.e && bd.second / 10000 >= 1990) bc[bd.second]++;
            int bestD = 0, bestN = 0;
            for (auto &kv : bc) if (kv.second >= 2 && kv.first > bestD) { bestD = kv.first; bestN = kv.second; }
            if (!bestD) for (auto &kv : bc) if (kv.second > bestN) { bestD = kv.first; bestN = kv.second; }
            if (bestD) { d = unpackYmd(bestD); p.why += fmt("; date: page rows (%d)", bestN); }
        }
        int clkFirst = -1, clkLast = -1;
        for (auto it = std::lower_bound(clockAt.begin(), clockAt.end(), std::pair<int64_t, int>{x.s, INT32_MIN});
             it != clockAt.end() && it->first < x.e; ++it) {
            if (clkFirst < 0) clkFirst = it->second;
            clkLast = it->second;
        }
        if (clkFirst >= 0)
            p.why += fmt("; clock %02d:%02d-%02d:%02d", clkFirst / 3600, (clkFirst % 3600) / 60, clkLast / 3600, (clkLast % 3600) / 60);
        p.date = d.m && d.y ? ymdText(d) : "";
        if (o.russianMode && p.date.empty() && clkFirst >= 0)
            p.date = fmt("part%zu_%02dh%02d", mine.size() + 1, clkFirst / 3600, (clkFirst % 3600) / 60);
        partial.push_back(d);
        mine.push_back(p);
    }
    // a day and month without a year: the year of the nearest part with a full date, else of the VITC user bits
    for (size_t i = 0; i < mine.size(); i++) {
        if (!mine[i].date.empty() || !partial[i].m) continue;
        int64_t bd = INT64_MAX;
        int year = 0;
        for (size_t j = 0; j < mine.size(); j++) {
            if (j == i || mine[j].date.empty()) continue;
            int64_t d = std::llabs(mine[j].start - mine[i].start);
            if (d < bd) { bd = d; year = atoi(mine[j].date.c_str()); }
        }
        if (!year) year = vitcDate(0, N).y;
        Ymd d = partial[i];
        d.y = year;
        mine[i].date = year ? ymdText(d) : "";
        if (year) mine[i].why += " (year from the neighbouring part)";
    }
    // no date at all: the date of the nearest part of the same channel in this recording
    if (!o.russianMode) for (size_t i = 0; i < mine.size(); i++) {
        if (!mine[i].date.empty()) continue;
        int64_t bd = INT64_MAX;
        std::string date;
        for (size_t j = 0; j < mine.size(); j++) {
            if (j == i || mine[j].date.empty() || mine[j].key != mine[i].key) continue;
            int64_t d = std::min(std::llabs(mine[j].start - mine[i].end), std::llabs(mine[i].start - mine[j].end));
            if (d < bd && d <= (int64_t)(300 * fps)) { bd = d; date = mine[j].date; }
        }
        if (!date.empty()) { mine[i].date = date; mine[i].why += "; date: the nearest part of the same channel"; }
    }
    // the date of the parts around (within a minute), kept for when the other recordings tell nothing
    for (size_t i = 0; i < mine.size(); i++) {
        if (!mine[i].date.empty()) continue;
        int64_t b1 = INT64_MAX, b2 = INT64_MAX;
        std::string d1;
        for (size_t j = 0; j < mine.size(); j++) {
            if (j == i || mine[j].date.empty()) continue;
            int64_t d = std::min(std::llabs(mine[j].start - mine[i].end), std::llabs(mine[i].start - mine[j].end));
            if (mine[j].date == d1) { b1 = std::min(b1, d); continue; }
            if (d < b1) { if (!d1.empty()) b2 = b1; b1 = d; d1 = mine[j].date; }
            else if (d < b2) b2 = d;
        }
        // the nearest part with a date, a minute at most, the nearest with another date at least twice as far
        if (!d1.empty() && b1 <= (int64_t)(60 * fps) && (b2 == INT64_MAX || b2 >= 2 * b1 + (int64_t)fps)) mine[i].nearDate = d1;
    }

    // ---- stretches with no channel: recordings of channels without teletext or VPS (their VBI lines tell them apart)
    for (auto &u : unknownSpans) {
        {
            int64_t a = u.first, b = u.second;
            ChanPart p;
            p.rec = rec; p.start = a; p.end = b; p.fps = fps;
            p.frameBytes = f.frameBytes;
            p.info = info;
            p.sig = sigOf(f, a, b);
            for (int64_t fr = a; fr < b && fr < N; fr++) if (vitcSecF[(size_t)fr] >= 0) { if (p.vitcStart < 0) p.vitcStart = vitcSecF[(size_t)fr]; p.vitcEnd = vitcSecF[(size_t)fr]; }
            p.key = "U";
            Ymd d = vitcDate(a, b);
            p.date = d.m ? ymdText(d) : "";
            p.why = "no teletext, no VPS: told by its VBI lines (" + splitSignature(f, a, b) + ")" +
                    (p.vitcStart >= 0 ? fmt("; VITC %02d:%02d:%02d", p.vitcStart / 3600, p.vitcStart / 60 % 60, p.vitcStart % 60) : "") +
                    (d.m ? "; date: VITC user bits" : "");
            mine.push_back(p);
        }
    }
    std::sort(mine.begin(), mine.end(), [](const ChanPart &a, const ChanPart &b) { return a.start < b.start; });
    for (auto &p : mine)
        say(o, fmt("  %s - %s  %-28s %-10s  %s", splitTime(p.start, fps).c_str(), splitTime(p.end, fps).c_str(),
                   p.channel.empty() ? "(unknown)" : p.channel.c_str(), p.date.empty() ? "no date" : p.date.c_str(), p.why.c_str()));
    parts.insert(parts.end(), mine.begin(), mine.end());
    return true;
}

// ================================================================ groups
std::vector<ChanGroup> chanGroups(std::vector<ChanPart> parts)
{
    // another capture of the same tape: the part that covers the same time there tells a part that was not told
    // here by its own VPS / 8/30 (a weaker capture reads fewer headers, a header shared by two networks)
    auto overlap = [](const ChanPart &x, const ChanPart &y) {
        double a0 = std::max(x.start / x.fps, y.start / y.fps), a1 = std::min(x.end / x.fps, y.end / y.fps);
        return std::max(0.0, a1 - a0) / std::max(1e-9, (x.end - x.start) / x.fps);
    };
    auto similar = [](const std::string &x, const std::string &y) {
        if (x.empty() || y.empty()) return false;
        std::string a = squeeze(x), b = squeeze(y);
        return a.find(b) != std::string::npos || b.find(a) != std::string::npos || editDist(a, b) <= 2;
    };
    auto sameStretch = [&](bool dateOnly) {
    for (auto &p : parts) {
        if (dateOnly && !p.date.empty()) continue;
        const ChanPart *best = nullptr;
        double bo = 0;
        for (auto &q : parts) {
            if (q.rec == p.rec || q.key.empty() || q.key[0] == 'U') continue;
            double ov = overlap(p, q);
            if (ov > bo) { bo = ov; best = &q; }
        }
        if (!best || bo < 0.5) continue;
        if (best->key == p.key) {
            if (p.date.empty() && !best->date.empty()) { p.date = best->date; p.why += "; date: the same stretch in " + basename(best->rec); }
            continue;
        }
        if (p.confirmed || dateOnly) continue;
        bool take = p.key[0] == 'U' ? sigDist(p.sig, best->sig) < 3.0 : p.key[0] == 'H' ? similar(p.hdr, best->hdr) : best->confirmed;
        if (!take) continue;
        bool wasU = p.key[0] == 'U';
        p.key = best->key;
        p.channel = best->channel;
        p.country = best->country;
        if (p.hdr.empty()) p.hdr = best->hdr;
        if (wasU || p.date.empty()) p.date = best->date;
        p.why = (wasU ? std::string("no sign of a channel read here") : p.why) +
                fmt("; channel: the same stretch of %s (%s - %s) is %s", basename(best->rec).c_str(), splitTime(best->start, best->fps).c_str(),
                    splitTime(best->end, best->fps).c_str(), best->channel.c_str());
    }
    };
    sameStretch(false);
    // no date: the date of the channel when it has one date in all the recordings
    {
        std::map<std::string, std::set<std::string>> dates;
        for (auto &p : parts) if (!p.date.empty() && p.key[0] != 'U') dates[p.key].insert(p.date);
        for (auto &p : parts)
            if (p.date.empty() && dates[p.key].size() == 1) { p.date = *dates[p.key].begin(); p.why += "; date: the channel's only date in the recordings"; }
        for (auto &p : parts)
            if (p.date.empty() && !p.nearDate.empty()) { p.date = p.nearDate; p.why += "; date: of the part next to it"; }
    }
    sameStretch(true);
    // Merge truncated/noisy header-only station aliases (e.g. "EURO" -> "EURO NEWS") on the same date when
    // the shorter name is a prefix/word of a longer header-only channel nearby or overlapping across captures
    {
        for (auto &p : parts) {
            if (p.confirmed || p.key.rfind("H:", 0) != 0 || p.hdr.empty()) continue;
            std::string pa = squeeze(p.hdr);
            if (pa.size() < 3) continue;
            const ChanPart *match = nullptr;
            for (auto &q : parts) {
                if (&q == &p || q.key == p.key || q.hdr.empty() || q.key[0] == 'U') continue;
                if (!p.date.empty() && !q.date.empty() && p.date != q.date) continue;
                std::string qa = squeeze(q.hdr);
                if (qa.size() <= pa.size()) continue;
                if (qa.rfind(pa, 0) != 0 && editDist(pa, qa) > 1) continue;
                // Must either overlap in another recording or be adjacent (<= 180s) in the same recording
                bool near = (q.rec != p.rec && overlap(p, q) >= 0.35) ||
                            (q.rec == p.rec && std::min(std::llabs(q.start - p.end), std::llabs(p.start - q.end)) <= (int64_t)(180 * p.fps));
                if (near && sigDist(p.sig, q.sig) < 3.0) { match = &q; break; }
            }
            if (match) {
                p.key = match->key;
                p.channel = match->channel;
                p.hdr = match->hdr;
                if (p.country.empty()) p.country = match->country;
                if (p.date.empty()) p.date = match->date;
                p.why += "; merged alias -> " + match->channel + " (same date/time & VBI lines)";
            }
        }
    }
    // unknown parts: the same VBI lines OR matching VITC timecode + date in another recording = the same channel
    struct UnkRep { std::vector<float> sig; std::string date; int vStart = -1, vEnd = -1; double tStart = 0, tEnd = 0; std::string rec; };
    std::vector<UnkRep> sigs;
    for (auto &p : parts) {
        if (p.key != "U") continue;
        int best = -1;
        double bd = 1.8;
        for (size_t k = 0; k < sigs.size(); k++) {
            // 1. Exact VITC timecode overlap on the same date across captures (e.g. two VHS captures of same tape)
            if (p.vitcStart >= 0 && sigs[k].vStart >= 0 && p.date == sigs[k].date) {
                int ov = std::min(p.vitcEnd, sigs[k].vEnd) - std::max(p.vitcStart, sigs[k].vStart);
                if (ov >= -10) { best = (int)k; break; }
            }
            // 2. Overlapping time window in another capture with similar VBI line fingerprint
            double d = sigDist(sigs[k].sig, p.sig);
            if (p.rec != sigs[k].rec && (p.date.empty() || sigs[k].date.empty() || p.date == sigs[k].date)) {
                double ov = std::min(p.end / p.fps, sigs[k].tEnd) - std::max(p.start / p.fps, sigs[k].tStart);
                if (ov > 10.0 && d < 3.2) { best = (int)k; break; }
            }
            if (d < bd) { bd = d; best = (int)k; }
        }
        if (best < 0) {
            best = (int)sigs.size();
            sigs.push_back({p.sig, p.date, p.vitcStart, p.vitcEnd, p.start / p.fps, p.end / p.fps, p.rec});
        } else if (p.date.empty() && !sigs[best].date.empty()) {
            p.date = sigs[best].date;
        }
        p.channel = best < 26 ? std::string("unknown_") + (char)('A' + best) : fmt("unknown_%d", best + 1);
        p.key = "U:" + p.channel;
    }
    // a part told by its page headers alone (no VPS, no 8/30 read in it): the network of the parts its header station
    // goes with where those were read - in this recording or another one. A station two networks send (Televideo:
    // RAI 1 and RAI 3) goes to the network whose parts have the nearest set of VBI lines
    {
        std::map<std::string, std::set<std::string>> keysOfHdr;
        std::map<std::string, std::vector<size_t>> confOf;
        for (size_t i = 0; i < parts.size(); i++) {
            auto &p = parts[i];
            if (!p.confirmed || p.hdr.empty() || (p.key[0] != 'N' && p.key[0] != 'C')) continue;
            keysOfHdr[p.hdr].insert(p.key);
            confOf[p.key].push_back(i);
        }
        for (auto &p : parts) {
            if (p.confirmed || p.hdr.empty() || p.key[0] == 'U') continue;
            auto it = keysOfHdr.find(p.hdr);
            if (it == keysOfHdr.end()) continue;
            std::string to;
            if (it->second.size() == 1) to = *it->second.begin();
            else {
                double b1 = 1e9, b2 = 1e9;
                for (auto &k : it->second) {
                    double d = 1e9;
                    for (size_t q : confOf[k]) d = std::min(d, sigDist(p.sig, parts[q].sig));
                    if (d < b1) { b2 = b1; b1 = d; to = k; } else if (d < b2) b2 = d;
                }
                if (!(b1 < 0.75 * b2)) to.clear();
            }
            if (to.empty() || to == p.key) continue;
            std::map<std::string, int> nm;
            for (size_t q : confOf[to]) nm[parts[q].channel]++;
            int bn = 0;
            for (auto &kv : nm) if (kv.second > bn) { bn = kv.second; p.channel = kv.first; }
            p.country = parts[confOf[to][0]].country;
            p.why += "; network: the parts with the header \"" + p.hdr + "\"" + (it->second.size() > 1 ? " and the nearest VBI lines" : "") + " (" + to + ")";
            p.key = to;
        }
    }
    std::map<std::tuple<std::string, std::string, int64_t>, size_t> at;
    std::vector<ChanGroup> g;
    for (auto &p : parts) {
        auto key = std::make_tuple(p.key, p.date, p.frameBytes);
        auto it = at.find(key);
        if (it == at.end()) {
            ChanGroup x;
            x.name = p.channel;
            x.date = p.date;
            at[key] = g.size();
            g.push_back(x);
            it = at.find(key);
        }
        g[it->second].parts.push_back(p);
    }
    // the name of a group: the one its parts give most often (of those, the longest: one with the header beside)
    for (auto &x : g) {
        std::map<std::string, int> n;
        for (auto &p : x.parts) n[p.channel]++;
        int bn = 0;
        for (auto &kv : n)
            if (kv.second > bn || (kv.second == bn && kv.first.size() > x.name.size())) { bn = kv.second; x.name = kv.first; }
    }
    std::set<std::string> used;
    for (auto &x : g) {
        std::string f = folderName(x.name) + "_" + (x.date.empty() ? "undated" : x.date);
        std::string base = f;
        for (int k = 2; used.count(lowerA(f)); k++) f = base + fmt("_%d", k);
        used.insert(lowerA(f));
        x.folder = f;
    }
    std::sort(g.begin(), g.end(), [](const ChanGroup &a, const ChanGroup &b) { return lowerA(a.folder) < lowerA(b.folder); });
    return g;
}

// ================================================================ character sets
std::string countryCharset(const std::string &country)
{
    static const std::map<std::string, std::string> byCountry = {
        {"PL", "latin_e"}, {"CZ", "latin_e"}, {"SK", "latin_e"}, {"HU", "latin_e"}, {"HR", "latin_e"}, {"SI", "latin_e"}, {"RO", "latin_e"},
        {"TR", "latin_tr"}, {"EE", "latin_bal"}, {"LV", "latin_bal"}, {"LT", "latin_bal"}, {"RU", "cyr2"}, {"BG", "cyr2"}, {"BY", "cyr2"},
        {"UA", "cyr3"}, {"GR", "greek"}, {"IL", "hebrew"}};
    if (country.empty()) return "";
    auto it = byCountry.find(country);
    return it != byCountry.end() ? it->second : "latin";
}

std::string ttSetCharset(const std::string &project, const std::string &country)
{
    std::string pjPath = path_join(project, "project.json");
    Json pj = load_json(pjPath, Json());
    if (!pj.is_obj()) return "";
    std::string was = pj.get_str("charset");
    Json ex = load_json(path_join(project, "extras.json"), Json::object());
    // the national option most pages have (C12-C14)
    std::map<int, int> nat;
    if (ex.is_obj())
        for (auto &kv : ex.o) if (kv.first != "_meta" && kv.second.is_obj() && kv.second.has("nat")) nat[(int)kv.second["nat"].num()]++;
    int nb = 0, dom = (int)ex["_meta"].get_num("national", 0);
    for (auto &kv : nat) if (kv.second > nb) { nb = kv.second; dom = kv.first; }
    std::string cs = was;
    if (!country.empty()) {
        cs = countryCharset(country);
    } else if (cs.rfind("cyr", 0) == 0) {
        // the Cyrillic sets go with C12-C14 000 / 100 (Russian), 000 / 101 (Ukrainian), 000 (Serbian): a page that says
        // German, Swedish, Italian, Spanish, Czech is no Cyrillic one, whatever its words looked like read that way
        auto fits = [&](int n) { return cs == "cyr2" ? (n == 0 || n == 4) : cs == "cyr3" ? (n == 0 || n == 5) : n == 0; };
        int all = 0, ok = 0;
        for (auto &kv : nat) { all += kv.second; if (fits(kv.first)) ok += kv.second; }
        if (!fits(dom) || (all > 0 && ok * 10 < all * 8)) cs = "latin";
    }
    if (cs == was) return "";
    pj["charset"] = cs;
    save_json(pjPath, pj, 1);
    return cs;
}

// ================================================================ pages as text
static std::string csName(const std::string &cs)
{
    for (auto &c : CHARSET_NAMES) if (c.first == cs) return c.second;
    return cs;
}

int ttWriteTextPages(const std::string &project, const std::string &dir)
{
    Project P;
    if (!P.open(project)) return 0;
    std::set<std::string> edited;
    std::string src;
    Pages pages;
    try { pages = P.load_state(edited, src); } catch (...) { return 0; }
    make_dirs(dir);
    static const char *const natName[8] = {"0", "1", "2", "3", "4", "5", "6", "7"};
    std::string all;
    int n = 0;
    for (auto &kv : pages) {
        if (kv.second.deleted) continue;
        std::vector<Version> vs = P.full_versions(kv.second);
        const Charset &pageT = P.table(&kv.second);
        const int pageNat = kv.second.ex.nat >= 0 ? kv.second.ex.nat : P.national;
        for (size_t k = 0; k < vs.size(); k++) {
            std::string name = vs.size() > 1 ? fmt("%s_%d", kv.first.c_str(), (int)k + 1) : kv.first;
            // a version with its own national option (Gulfax 1996 601: Arabic 7 and English 0 under one subcode)
            const int nat = vs[k].nat >= 0 ? vs[k].nat : pageNat;
            const Charset &t = vs[k].nat >= 0 ? P.table(&kv.second, &vs[k]) : pageT;
            const bool arabic = is_arabic(t[0x41 - 0x20]);
            std::string txt = fmt("--- page %s  (%s, national option %s%s)\n", name.c_str(), arabic ? "Arabic" : csName(P.charset).c_str(),
                                  natName[nat & 7], arabic ? ": the rows are in screen order, read the Arabic from the right" : "");
            for (auto &rb : vs[k].rows) {
                if (rb.first > 24) continue;
                std::string line = rstrip(P.row_text(rb.second, nullptr, rb.first, t));
                // the page holds the Arabic in screen order: LRO ... PDF keeps a text viewer from turning it round again
                bool ar = false;
                for (char32_t c : to_u32(line)) if (is_arabic(c)) { ar = true; break; }
                if (ar) line = "\xE2\x80\xAD" + line + "\xE2\x80\xAC";
                txt += fmt("%2d ", rb.first) + line + "\n";
            }
            write_text(path_join(dir, folderName(name) + ".txt"), txt);
            all += txt + "\n";
            n++;
        }
    }
    write_text(path_join(dir, "all.txt"), all);
    return n;
}

// ================================================================ pages without headers
bool ttHeadersLost(const uint8_t *s, size_t n)
{
    int64_t hdr = 0, rows = 0;
    for (size_t i = 0; i + 42 <= n; i += 42) {
        int a = ham::dec[s[i]], c = ham::dec[s[i + 1]];
        if (a < 0 || c < 0) continue;
        int row = (a >> 3) | (c << 1);
        if (row == 0) hdr++; else if (row < 24) rows++;
    }
    return rows >= 1000 && hdr * 50 < rows;
}

std::vector<HeaderlessPage> ttHeaderlessFrom(const uint8_t *b, size_t n, std::string *summary)
{
    using RowB = std::array<uint8_t, 40>;
    using Inst = std::map<int, RowB>;
    std::map<int, Inst> cur;
    std::map<int, int> last;
    std::map<int, std::vector<Inst>> inst;
    auto close = [&](int m) { if (cur[m].size() >= 3) inst[m].push_back(cur[m]); cur[m].clear(); };
    for (size_t i = 0; i + 42 <= n; i += 42) {
        const uint8_t *p = &b[i];
        int a = ham::dec[p[0]], c = ham::dec[p[1]];
        if (a < 0 || c < 0) continue;
        int m = (a & 7) ? (a & 7) : 8, r = (a >> 3) | (c << 1);
        if (r == 0) { close(m); last[m] = 0; continue; }
        if (r > 23) continue;
        auto lt = last.find(m);
        if (lt == last.end() || r <= lt->second) close(m);
        last[m] = r;
        int good = 0;
        for (int k = 2; k < 42; k++) good += oddPar(p[k]);
        if (good < 36) continue;
        RowB row;
        memcpy(row.data(), p + 2, 40);
        cur[m][r] = row;
    }
    for (auto &kv : cur) close(kv.first);
    struct Cl { int n = 0; std::map<int, std::array<std::map<int, int>, 40>> rows; };
    std::vector<HeaderlessPage> out;
    std::string sum;
    for (auto &mk : inst) {
        int m = mk.first;
        std::vector<Cl> cls;
        std::map<std::string, std::map<int, int>> idx;   // row key -> cluster -> rows
        auto key = [](int r, const RowB &d) { std::string k(1, (char)r); for (uint8_t x : d) k += (char)(oddPar(x) ? x & 0x7F : 0); return k; };
        for (auto &rows : mk.second) {
            std::map<int, int> votes;
            for (auto &rd : rows) {
                std::string k = key(rd.first, rd.second);
                int filled = 0;
                for (size_t q = 1; q < k.size(); q++) filled += k[q] != 0 && k[q] != ' ';
                if (filled < 4) continue;   // blank rows say nothing
                auto it = idx.find(k);
                if (it != idx.end()) for (auto &cv : it->second) votes[cv.first]++;
            }
            int c = -1, bv = 0;
            for (auto &v : votes) if (v.second > bv) { bv = v.second; c = v.first; }
            if (c < 0 || bv < std::max<int>(2, (int)rows.size() / 3)) { c = (int)cls.size(); cls.emplace_back(); }
            cls[c].n++;
            for (auto &rd : rows) {
                for (int j = 0; j < 40; j++) if (oddPar(rd.second[j])) cls[c].rows[rd.first][j][rd.second[j] & 0x7F]++;
                idx[key(rd.first, rd.second)][c]++;
            }
        }
        int keep = 0;
        for (auto &c : cls) {
            if (c.n < 2) continue;
            HeaderlessPage hp;
            hp.magazine = m; hp.index = ++keep; hp.copies = c.n;
            for (auto &rw : c.rows) {
                std::array<uint8_t, 40> r;
                for (int j = 0; j < 40; j++) {
                    int x = 32, bn = 0;
                    for (auto &v : rw.second[j]) if (v.second > bn) { bn = v.second; x = v.first; }
                    r[j] = (uint8_t)x;
                }
                hp.rows[rw.first] = r;
            }
            out.push_back(std::move(hp));
        }
        sum += fmt("magazine %d: %zu page transmissions, %zu different pages, %d seen at least twice\n", m, mk.second.size(), cls.size(), keep);
    }
    if (summary) *summary = sum;
    return out;
}

int ttHeaderlessPages(const std::string &t42path, const std::string &dir, const std::string &charset, int national, std::string *summary)
{
    Bytes b;
    try { b = read_file(t42path); } catch (...) { return 0; }
    std::string sum;
    std::vector<HeaderlessPage> pages = ttHeaderlessFrom(b.data(), b.size(), &sum);
    make_dirs(dir);
    const Charset &t = charset_table(charset.empty() ? "latin" : charset, national);
    std::string all;
    int written = 0;
    for (auto &hp : pages) {
        std::string name = fmt("M%d_%03d", hp.magazine, hp.index);
        std::string txt = fmt("--- %s  (page number not captured; magazine %d, page %d of its carousel; %d copies voted)\n", name.c_str(), hp.magazine, hp.index, hp.copies);
        for (auto &rw : hp.rows) {
            std::u32string u;
            bool gfx = false;
            for (int j = 0; j < 40; j++) {
                int x = rw.second[j];
                if (x < 32) {
                    if (x >= 0x10 && x <= 0x17) gfx = true;
                    else if (x <= 7) gfx = false;
                    u += U' ';
                    continue;
                }
                u += gfx && !(x >= 0x40 && x <= 0x5F) ? (char32_t)0x2592 : t[x - 0x20];
            }
            while (!u.empty() && u.back() == U' ') u.pop_back();
            txt += fmt("%2d ", rw.first) + from_u32(u) + "\n";
        }
        write_text(path_join(dir, name + ".txt"), txt);
        all += txt + "\n";
        written++;
    }
    write_text(path_join(dir, "all.txt"), sum + "\n" + all);
    if (summary) *summary = sum;
    return written;
}

// ================================================================ glue and decode
static bool appendFrames(const ChanPart &p, FILE *out, std::string &err)
{
    FILE *in = _wfopen(widen(p.rec).c_str(), L"rb");
    if (!in) { err = "cannot open " + p.rec; return false; }
    _fseeki64(in, p.start * p.frameBytes, SEEK_SET);
    int64_t left = (p.end - p.start) * p.frameBytes;
    std::vector<uint8_t> buf(32 << 20);
    while (left > 0) {
        size_t want = (size_t)std::min<int64_t>(left, (int64_t)buf.size());
        size_t got = fread(buf.data(), 1, want, in);
        if (!got) break;
        if (fwrite(buf.data(), 1, got, out) != got) { fclose(in); err = "write error (disk full?)"; return false; }
        left -= (int64_t)got;
    }
    fclose(in);
    return true;
}

bool chanBuild(std::vector<ChanGroup> &groups, const std::string &outDir, const ChanOptions &o, std::string &err)
{
    make_dirs(outDir);
    const std::string kMergedFolder = "\xD0\x9E\xD0\xB1\xD1\x8A\xD0\xB5\xD0\xB4\xD0\xB8\xD0\xBD\xD0\xB5\xD0\xBD\xD0\xBE"; // Объединено
    for (auto &g : groups) {
        if (o.cancel && *o.cancel) { err = "cancelled"; return false; }
        std::string dir = path_join(outDir, g.folder);
        make_dirs(dir);
        // If this channel group merges parts from multiple recordings or merged aliases (or if an earlier
        // .vbi already exists in outDir/<folder> for the same channel & date), write the merged output into
        // <folder>/Объединено/ so the merged result is clearly separated and preserved.
        std::set<std::string> srcRecs;
        bool hasAliasMerge = false;
        for (auto &p : g.parts) {
            srcRecs.insert(p.rec);
            if (p.why.find("merged alias") != std::string::npos || p.why.find("same stretch of ") != std::string::npos)
                hasAliasMerge = true;
        }
        std::string prevVbi = path_join(dir, g.folder + ".vbi");
        bool mergeWithExisting = exists(prevVbi) && srcRecs.size() == 1;
        bool useMergedSubdir = (srcRecs.size() > 1) || hasAliasMerge || mergeWithExisting;
        std::string targetDir = useMergedSubdir ? path_join(dir, kMergedFolder) : dir;
        if (useMergedSubdir) {
            make_dirs(targetDir);
            g.mergedDir = targetDir;
        }
        g.vbi = path_join(targetDir, g.folder + ".vbi");
        say(o, fmt("=== %s: %zu parts%s", g.folder.c_str(), g.parts.size(), useMergedSubdir ? " -> Объединено" : ""));
        FILE *out = _wfopen(widen(g.vbi).c_str(), L"wb");
        if (!out) { err = "cannot write " + g.vbi; return false; }
        std::string seg = "# " + g.folder + ": the parts of one channel with one date from the recordings, glued in this order\n"
                          "# frames in the glued file | recording | frames there | time there | what told the channel and the date\n";
        g.frames = 0;
        if (mergeWithExisting && !g.parts.empty()) {
            // Preserve existing channel .vbi of the same channel & date by prepending it into Объединено
            ChanPart existingPart;
            existingPart.rec = prevVbi;
            existingPart.start = 0;
            existingPart.frameBytes = g.parts[0].frameBytes;
            existingPart.fps = g.parts[0].fps;
            VbiFile evf;
            std::string eerr;
            if (evf.open(prevVbi, eerr)) {
                existingPart.end = evf.size() / std::max<int64_t>(1, existingPart.frameBytes);
                evf.close();
                if (existingPart.end > 0 && appendFrames(existingPart, out, err)) {
                    seg += fmt("%9lld-%9lld | %-28s | %8lld-%8lld | %s - %s (%.1f s) | existing recording merged by channel+date\n",
                               (long long)g.frames, (long long)(g.frames + existingPart.end), basename(prevVbi).c_str(),
                               0LL, (long long)existingPart.end, splitTime(0, existingPart.fps).c_str(),
                               splitTime(existingPart.end, existingPart.fps).c_str(), existingPart.end / existingPart.fps);
                    g.frames += existingPart.end;
                }
            }
        }
        for (auto &p : g.parts) {
            if (!appendFrames(p, out, err)) { fclose(out); return false; }
            int64_t n = p.end - p.start;
            seg += fmt("%9lld-%9lld | %-28s | %8lld-%8lld | %s - %s (%.1f s) | %s\n", (long long)g.frames, (long long)(g.frames + n), basename(p.rec).c_str(),
                       (long long)p.start, (long long)p.end, splitTime(p.start, p.fps).c_str(), splitTime(p.end, p.fps).c_str(), n / p.fps, p.why.c_str());
            g.frames += n;
        }
        if (fclose(out) != 0) { err = "write error (disk full?) " + g.vbi; return false; }
        write_text(g.vbi + ".info", g.parts[0].info);
        if (exists(g.parts[0].rec + ".lines")) try { write_text(g.vbi + ".lines", read_text(g.parts[0].rec + ".lines")); } catch (...) {}
        write_text(path_join(targetDir, "segments.txt"), seg);
        if (!o.decode) continue;
        DecodeOptions opt;
        opt.gpu = o.gpu;
        opt.again = true;
        opt.cancel = o.cancel;
        DecodeResult r;
        std::string derr;
        if (!decodeFile(g.vbi, opt, r, derr)) { g.note = "not decoded: " + derr; say(o, "  " + g.note); continue; }
        // Automatically extract all data/files (3DA Web-Push + MIDI web player, RAI Telesoftware/878/Borsa, EuroNews Reuters, ...)
        try {
            prepareFinds(r, [&](const std::string &s) { say(o, "  " + s); });
        } catch (...) {}
        g.results = legacyReportDir(g.vbi);
        if (r.teletext.project.empty()) { g.note = "no teletext"; }
        else {
            std::string country;
            for (auto &p : g.parts) if (!p.country.empty()) { country = p.country; break; }
            std::string cs = ttSetCharset(r.teletext.project, country);
            Project P;
            if (P.open(r.teletext.project)) g.charset = P.charset;
            if (!cs.empty()) say(o, "  character set: " + csName(cs) + (country.empty() ? " (the national option of the pages)" : " (country " + country + ")"));
            g.subpages = ttWriteTextPages(r.teletext.project, path_join(targetDir, "pages"));
            bool unknown = true;
            for (auto &p : g.parts) if (!p.key.empty() && p.key[0] != 'U') unknown = false;
            if (g.subpages > 0) {
                std::string all;
                try { all = read_text(path_join(path_join(targetDir, "pages"), "all.txt")); } catch (...) {}
                std::map<std::string, int> st, dt;
                int headers = 0, worded = 0;
                std::map<std::string, int> wordIn;   // headers a word is in
                size_t a = 0;
                while (a < all.size()) {
                    size_t b = all.find('\n', a);
                    if (b == std::string::npos) b = all.size();
                    std::string line = all.substr(a, b - a);
                    a = b + 1;
                    if (line.rfind(" 0 ", 0) != 0) continue;
                    std::string h = line.substr(3), n = headerStation(h, -1);
                    headers++;
                    int run = 0, best = 0;
                    for (unsigned char c : h) { run = isalpha(c) ? run + 1 : 0; best = std::max(best, run); }
                    if (best >= 3) worded++;
                    {
                        std::set<std::string> ws;
                        std::string w;
                        for (unsigned char c : h + " ") { if (isalpha(c)) w += (char)toupper(c); else { if (w.size() >= 3) ws.insert(w); w.clear(); } }
                        for (auto &x : ws) wordIn[x]++;
                    }
                    if (!n.empty()) st[n]++;
                    Ymd d;
                    if (headerDate(h, d) && d.y) dt[ymdText(d)]++;
                }
                std::string bn, bd;
                int nn = 0, nd = 0, tot = 0;
                for (auto &kv : st) { tot += kv.second; if (kv.second > nn) { nn = kv.second; bn = kv.first; } }
                for (auto &kv : dt) if (kv.second > nd) { nd = kv.second; bd = kv.first; }
                // page headers with no word of three letters: noise taken for pages (Onyx: teletext is there, the
                // tape's high frequencies are not)
                int topWord = 0;
                for (auto &kv : wordIn) topWord = std::max(topWord, kv.second);
                // the station's name is in nearly every header of a teletext read right; in a few of noise taken for
                // pages (Onyx 1997: "ONYX" in 50 of 9448 headers - the tape lost the high frequencies there)
                if (headers >= 20 && (worded * 10 < headers || topWord * 20 < headers)) {
                    g.note = fmt("the pages are noise (%d of %d page headers have a word, the commonest word is in %d): the teletext is not readable", worded, headers, topWord);
                    say(o, "  " + g.note);
                } else if (unknown && nn >= 3 && nn * 2 >= tot) {
                    ChanGroup *matchG = nullptr;
                    for (auto &h : groups) {
                        if (&h == &g) continue;
                        bool known = false;
                        for (auto &p : h.parts) if (!p.key.empty() && p.key[0] != 'U') known = true;
                        if (known && (squeeze(cleanName(h.name)) == squeeze(cleanName(bn))) && (bd.empty() || h.date == bd)) { matchG = &h; break; }
                    }
                    if (matchG && !matchG->vbi.empty() && exists(matchG->vbi) && exists(g.vbi)) {
                        // Automatically merge rescued unknown channel into <matchG>/Объединено/!
                        std::string mdir = path_join(path_join(outDir, matchG->folder), kMergedFolder);
                        make_dirs(mdir);
                        std::string mvbi = path_join(mdir, matchG->folder + ".vbi");
                        if (mvbi != matchG->vbi) {
                            std::string mtmp = mvbi + ".tmp";
                            FILE *mo = _wfopen(widen(mtmp).c_str(), L"wb");
                            if (mo) {
                                ChanPart p1{matchG->vbi, 0, matchG->frames, matchG->parts[0].fps, "", "", "", "", {}, "", "", false, "", matchG->parts[0].frameBytes, ""};
                                ChanPart p2{g.vbi, 0, g.frames, g.parts[0].fps, "", "", "", "", {}, "", "", false, "", g.parts[0].frameBytes, ""};
                                std::string merr;
                                bool ok1 = appendFrames(p1, mo, merr);
                                bool ok2 = ok1 && appendFrames(p2, mo, merr);
                                fclose(mo);
                                if (ok2) {
                                    _wremove(widen(mvbi).c_str());
                                    _wrename(widen(mtmp).c_str(), widen(mvbi).c_str());
                                    write_text(mvbi + ".info", matchG->parts[0].info);
                                    std::string s1, s2;
                                    try { s1 = read_text(path_join(dirname(matchG->vbi), "segments.txt")); } catch (...) {}
                                    try { s2 = read_text(path_join(targetDir, "segments.txt")); } catch (...) {}
                                    write_text(path_join(mdir, "segments.txt"), s1 + "\n# + rescued from " + g.folder + " (decoded headers: \"" + bn + "\" " + bd + ")\n" + s2);
                                    matchG->mergedDir = mdir;
                                    g.note = "merged into " + matchG->folder + "/" + kMergedFolder + " (decoded headers: \"" + bn + "\"" + (nd >= 3 ? " " + bd : "") + ")";
                                } else {
                                    _wremove(widen(mtmp).c_str());
                                }
                            }
                        } else {
                            // matchG->vbi is already inside Объединено: append g.vbi directly
                            FILE *mo = _wfopen(widen(mvbi).c_str(), L"ab");
                            if (mo) {
                                ChanPart p2{g.vbi, 0, g.frames, g.parts[0].fps, "", "", "", "", {}, "", "", false, "", g.parts[0].frameBytes, ""};
                                std::string merr;
                                if (appendFrames(p2, mo, merr)) {
                                    matchG->frames += g.frames;
                                    std::string s1, s2;
                                    try { s1 = read_text(path_join(mdir, "segments.txt")); } catch (...) {}
                                    try { s2 = read_text(path_join(targetDir, "segments.txt")); } catch (...) {}
                                    write_text(path_join(mdir, "segments.txt"), s1 + "\n# + rescued from " + g.folder + " (decoded headers: \"" + bn + "\" " + bd + ")\n" + s2);
                                    g.note = "merged into " + matchG->folder + "/" + kMergedFolder + " (decoded headers: \"" + bn + "\"" + (nd >= 3 ? " " + bd : "") + ")";
                                }
                                fclose(mo);
                            }
                        }
                    } else {
                        g.note = "its decoded page headers say \"" + bn + "\"" + (nd >= 3 ? " " + bd : "");
                    }
                    say(o, "  " + g.note);
                }
            }
            {
                std::set<std::string> ed;
                std::string src;
                try { if (P.open(r.teletext.project)) g.pages = (int)P.load_state(ed, src).size(); } catch (...) {}
            }
            // the page headers lost (they ran on a line the card did not take): the pages from the rows alone
            Bytes s;
            try { s = read_file(path_join(r.teletext.project, "stream.t42")); } catch (...) {}
            int64_t hdr = 0, rows = 0;
            for (size_t i = 0; i + 42 <= s.size(); i += 42) {
                int a = ham::dec[s[i]], c = ham::dec[s[i + 1]];
                if (a < 0 || c < 0) continue;
                int row = (a >> 3) | (c << 1);
                if (row == 0) hdr++; else if (row < 24) rows++;
            }
            if (ttHeadersLost(s.data(), s.size())) {
                std::string sum;
                g.headerless = ttHeaderlessPages(path_join(r.teletext.project, "stream.t42"), path_join(targetDir, "pages_headerless"), g.charset, P.national, &sum);
                g.note = fmt("page headers not captured (%lld headers for %lld rows): %d pages rebuilt without page numbers in pages_headerless", (long long)hdr,
                             (long long)rows, g.headerless);
                say(o, "  " + g.note);
            }
        }
        say(o, fmt("  %lld frames, %d pages, %d subpages as text%s", (long long)g.frames, g.pages, g.subpages, g.charset.empty() ? "" : (", " + g.charset).c_str()));
        if (!o.keepVbi) { _wremove(widen(g.vbi).c_str()); }
    }
    // the list of it all
    std::string t = "Channels of: ";
    std::set<std::string> recs;
    for (auto &g : groups) for (auto &p : g.parts) recs.insert(p.rec);
    for (auto &r : recs) t += "\n  " + r;
    t += fmt("\n\n%-44s %9s %7s %6s %9s  %s\n", "folder (channel_date)", "seconds", "parts", "pages", "subpages", "character set / note");
    for (auto &g : groups)
        t += fmt("%-44s %9.1f %7zu %6d %9d  %s%s%s\n", g.folder.c_str(), g.frames / (g.parts.empty() ? 25.0 : g.parts[0].fps), g.parts.size(), g.pages, g.subpages,
                 g.charset.c_str(), g.charset.empty() || g.note.empty() ? "" : "; ", g.note.c_str());
    t += "\nEach folder: <channel_date>.vbi (the parts glued), segments.txt (where each part came from and what told the channel),\n"
         "<channel_date>_vbi (the decoder's results), pages (the teletext pages as text, each in its own national set),\n"
         "pages_headerless (when the page headers were not captured).\n"
         "unknown_X: a stretch with no teletext and no VPS, told apart by its VBI lines only.\n";
    write_text(path_join(outDir, "channels.txt"), t);
    return true;
}

bool chanRun(const std::vector<std::string> &recs, const std::string &outDir, const ChanOptions &o, std::string &err)
{
    std::vector<ChanPart> parts;
    for (auto &r : recs)
        if (!chanScan(r, o, parts, err)) { err = r + ": " + err; return false; }
    std::vector<ChanGroup> g = chanGroups(parts);
    say(o, fmt("=== %zu channels with dates in %zu parts", g.size(), parts.size()));
    for (auto &x : g) {
        say(o, fmt("  %-40s %zu parts", x.folder.c_str(), x.parts.size()));
        if (o.scanOnly)
            for (auto &p : x.parts)
                say(o, fmt("      %-24s %s - %s  %s", basename(p.rec).c_str(), splitTime(p.start, p.fps).c_str(), splitTime(p.end, p.fps).c_str(), p.why.c_str()));
    }
    if (o.scanOnly) return true;
    return chanBuild(g, outDir, o, err);
}
