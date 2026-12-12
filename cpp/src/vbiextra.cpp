#include "vbiextra.h"
#include "nextview.h"
#include "nabts/project.h"
#include "nabts/teletext.h"
#include "ui/util.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <map>
#include <regex>
#include <set>

namespace {

inline float atLin(const float* y, int n, double t)
{
    int i = (int)t;
    if (i < 0) return y[0];
    if (i + 1 >= n) return y[n - 1];
    double f = t - i;
    return (float)(y[i] * (1.0 - f) + y[i + 1] * f);
}

float lineSwing(const float* y, int n)
{
    if (n < 16) return 0.0f;
    std::vector<float> s(y, y + n);
    std::nth_element(s.begin(), s.begin() + n / 10, s.end());
    float lo = s[n / 10];
    std::nth_element(s.begin(), s.begin() + n * 9 / 10, s.end());
    float hi = s[n * 9 / 10];
    return hi - lo;
}

} // namespace

// ================================================================ LaserDisc VBI (IEC 60857)
// 24-bit Manchester (biphase) code at 1 bit = 2 us (0.5 Mbit/s, 1 MHz half-bits), total 48 us.
// Standard Philips coding: 0 = low-to-high, 1 = high-to-low (or inverted depending on polarity;
// IEC 60857: valid codes always have specific prefixes like 0x8xxxxx, 0xFxxxxx, 0x0xxxxx..0x7xxxxx).
bool ldPhilipsRead(const float* y, int n, double fs, uint32_t& code24)
{
    if (n < 200 || fs < 10e6) return false;
    const float sw = lineSwing(y, n);
    if (sw < 30.0f) return false;
    const double halfBit = fs * 1.0e-6;  // 1.0 us per half-bit
    const double total = 48.0 * halfBit;
    if (total + 10 >= n) return false;

    // Find first strong rising/falling edge above 35% of swing
    float mn = *std::min_element(y, y + n);
    float thr = mn + 0.45f * sw;
    int first = -1;
    for (int i = 4; i < n - (int)total; i++) {
        if (y[i] > thr) { first = i; break; }
    }
    if (first < 0) return false;

    // Search around first edge for cleanest 24-bit biphase eye
    double bestE = -1.0;
    uint32_t bestCode = 0;
    int bestWeak = 24;
    for (double off = std::max(0.0, first - 2.0 * halfBit); off <= std::min((double)n - total - 1, first + 2.0 * halfBit); off += 0.5) {
        double e = 0.0;
        int weak = 0;
        uint32_t code = 0;
        for (int b = 0; b < 24; b++) {
            double p = off + (2.0 * b) * halfBit;
            float a = atLin(y, n, p + 0.5 * halfBit);
            float c = atLin(y, n, p + 1.5 * halfBit);
            float d = a - c;
            e += std::fabs(d);
            if (std::fabs(d) < 0.25f * sw) weak++;
            code = (code << 1) | (d > 0 ? 1u : 0u);
        }
        if (weak < bestWeak || (weak == bestWeak && e > bestE)) {
            bestWeak = weak;
            bestE = e;
            bestCode = code;
        }
    }
    if (bestWeak > 2 || bestCode == 0 || bestCode == 0xFFFFFFu) return false;
    // Validate IEC 60857 structure (must match a known Philips code family)
    const uint8_t hi = (uint8_t)(bestCode >> 16);
    const bool validBcd = [](uint32_t v, int nibs) {
        for (int i = 0; i < nibs; i++) if (((v >> (4 * i)) & 0xF) > 9) return false;
        return true;
    }(bestCode & 0xFFFFFu, 5);
    const bool isCav = (bestCode >= 0xF00000u && bestCode <= 0xF79999u && validBcd);
    const bool isClvTime = ((hi & 0xF0) == 0xF0 && (bestCode & 0xF000u) == 0xD000u);
    const bool isSpecial = (bestCode == 0x88FFFFu || bestCode == 0x80EEEEu || bestCode == 0x82CFFFu ||
                            ((bestCode & 0xF00FFFu) == 0x800DDDu) || ((bestCode & 0xF00000u) == 0x800000u));
    if (!isCav && !isClvTime && !isSpecial) return false;
    code24 = bestCode;
    return true;
}

bool ldWhiteFlagRead(const float* y, int n)
{
    if (n < 100) return false;
    // White flag: sustained ~100 IRE (high plateau) across the middle 60% of line 11
    int a = n / 5, b = n * 4 / 5;
    double mean = 0;
    for (int i = a; i < b; i++) mean += y[i];
    mean /= (b - a);
    double var = 0;
    for (int i = a; i < b; i++) { double d = y[i] - mean; var += d * d; }
    var /= (b - a);
    return mean > 170.0 && std::sqrt(var) < 12.0;
}

std::string ldPhilipsDecode(uint32_t code24)
{
    if (code24 == 0x88FFFFu) return "Lead-In";
    if (code24 == 0x80EEEEu) return "Lead-Out";
    if (code24 == 0x82CFFFu) return "Picture Stop";
    if ((code24 & 0xF00FFFu) == 0x800DDDu) {
        int ch = (int)(((code24 >> 16) & 7) * 10 + ((code24 >> 12) & 0xF));
        return fmt("Chapter %02d", ch);
    }
    if (code24 >= 0xF00000u && code24 <= 0xF79999u) {
        int f = (int)(((code24 >> 16) & 7) * 10000 + ((code24 >> 12) & 0xF) * 1000 +
                      ((code24 >> 8) & 0xF) * 100 + ((code24 >> 4) & 0xF) * 10 + (code24 & 0xF));
        return fmt("CAV frame %05d", f);
    }
    if ((code24 & 0xF0F000u) == 0xF0D000u) {
        int hr = (int)((code24 >> 16) & 0xF);
        int mn = (int)(((code24 >> 8) & 0xF) * 10 + ((code24 >> 4) & 0xF));
        return fmt("CLV time %02d:%02d", hr, mn);
    }
    return fmt("Philips code %06X", code24);
}

std::vector<std::string> ldVbiReport(const std::vector<LdVbiFrame>& frames, int64_t totalFrames)
{
    std::vector<std::string> out;
    int wf = 0;
    std::set<std::string> kinds;
    for (const auto& f : frames) {
        if (f.whiteFlag) wf++;
        if (f.has16) kinds.insert(ldPhilipsDecode(f.code16));
        if (f.has17) kinds.insert(ldPhilipsDecode(f.code17));
        if (f.has18) kinds.insert(ldPhilipsDecode(f.code18));
    }
    out.push_back(fmt("LaserDisc VBI (IEC 60857 Philips Code): %zu of %lld frames decoded, White Flag in %d frames",
                      frames.size(), (long long)totalFrames, wf));
    size_t shown = 0;
    for (const auto& f : frames) {
        if (shown++ >= 30) { out.push_back(fmt("  ... (%zu frames total)", frames.size())); break; }
        std::string s = fmt("  frame %5lld:", (long long)f.frame);
        if (f.has16) s += "  L16=" + ldPhilipsDecode(f.code16);
        if (f.has17) s += "  L17=" + ldPhilipsDecode(f.code17);
        if (f.has18) s += "  L18=" + ldPhilipsDecode(f.code18);
        if (f.whiteFlag) s += "  [WhiteFlag]";
        out.push_back(s);
    }
    return out;
}

// ================================================================ GCR (Ghost Cancellation Reference)
// ITU-R BT.1124 (PAL line 318) & Philips/ClearVision (NTSC line 19/282):
// Characterized by a clean pedestal + swept-frequency Bessel/chirp burst (~0..4.2/5.0 MHz over ~24-44 us)
// with high crest factor and flat black margins on both sides.
bool gcrProbeLine(const float* y, int n, double fs, bool pal, double& scoreOut, double& echoDbOut)
{
    scoreOut = 0.0;
    echoDbOut = 0.0;
    if (n < 400 || fs < 12e6) return false;
    const float sw = lineSwing(y, n);
    if (sw < 35.0f) return false;
    // Quiet margin check at start and end of line
    int m0 = n / 12, m1 = n - n / 10;
    double meanL = 0, meanR = 0;
    for (int i = 0; i < m0; i++) meanL += y[i];
    meanL /= m0;
    for (int i = m1; i < n; i++) meanR += y[i];
    meanR /= (n - m1);
    double varL = 0, varR = 0;
    for (int i = 0; i < m0; i++) { double d = y[i] - meanL; varL += d * d; }
    for (int i = m1; i < n; i++) { double d = y[i] - meanR; varR += d * d; }
    if (std::sqrt(varL / m0) > 0.12 * sw || std::sqrt(varR / (n - m1)) > 0.12 * sw) return false;

    // Look for a strong isolated chirp/sinc pulse (high peak-to-RMS in active window)
    double mean = 0;
    for (int i = m0; i < m1; i++) mean += y[i];
    mean /= (m1 - m0);
    double sum2 = 0, peak = 0;
    int peakIdx = m0;
    for (int i = m0; i < m1; i++) {
        double d = std::fabs(y[i] - mean);
        sum2 += d * d;
        if (d > peak) { peak = d; peakIdx = i; }
    }
    double rms = std::sqrt(sum2 / (m1 - m0));
    if (rms < 5.0) return false;
    double crest = peak / rms;
    // GCR Bessel/chirp has crest factor typically 2.6..5.5 (higher than square data, lower than single glitch)
    if (crest < 2.6 || crest > 6.5) return false;
    // Check broadband swept energy via zero-crossing rate increasing across the burst
    int w = (int)(fs * 12e-6);
    int a0 = std::max(m0, peakIdx - w / 2), a1 = std::min(m1 - 1, peakIdx + w / 2);
    int zc1 = 0, zc2 = 0, mid = (a0 + a1) / 2;
    for (int i = a0; i < mid; i++) zc1 += ((y[i] - mean) * (y[i + 1] - mean) < 0);
    for (int i = mid; i < a1; i++) zc2 += ((y[i] - mean) * (y[i + 1] - mean) < 0);
    if (zc1 + zc2 < 12) return false;
    // Estimate post-echo energy 4..10 us after burst
    int e0 = std::min(m1 - 1, a1 + (int)(fs * 2e-6));
    int e1 = std::min(m1, e0 + (int)(fs * 6e-6));
    double echoPk = 0.5;
    for (int i = e0; i < e1; i++) echoPk = std::max(echoPk, std::fabs(y[i] - meanR));
    echoDbOut = 20.0 * std::log10(echoPk / std::max(1.0, peak));
    scoreOut = std::min(1.0, (crest - 2.2) / 2.5);
    return scoreOut >= 0.45 && (pal || zc1 != zc2);
}

// ================================================================ Short WST-clocked VBI Cue / ID packets (e.g. NTV L20/332)
bool vbiCueRead(const float* y, int n, double fs, std::vector<uint8_t>& outBytes)
{
    outBytes.clear();
    if (n < 400 || fs < 15e6) return false;
    const double bl = fs / 6937500.0;
    const int need24 = (int)std::ceil(24 * bl);
    if (n < need24 + (int)(64 * bl)) return false;

    // Must have a quiet second half (short packet, not full 45-byte WST teletext!)
    const int tailStart = std::min(n - 10, (int)(360 * bl * 0.72));
    double tailMean = 0, tailVar = 0;
    int tailN = n - tailStart;
    if (tailN < 100) return false;
    for (int i = tailStart; i < n; i++) tailMean += y[i];
    tailMean /= tailN;
    for (int i = tailStart; i < n; i++) { double d = y[i] - tailMean; tailVar += d * d; }
    if (std::sqrt(tailVar / tailN) > 6.0) return false;  // active in tail -> full WST or picture, not short cue

    static const int kPre[24] = {1,0,1,0,1,0,1,0, 1,0,1,0,1,0,1,0, 1,1,1,0,0,1,0,0};
    double bestC = 0.0, bestX = -1.0;
    const int maxSearch = std::min(n - need24 - 10, (int)(fs * 14e-6));
    for (double x = 0; x < maxSearch; x += 1.0) {
        double m = 0, s = 0, e = 0, v[24];
        for (int k = 0; k < 24; k++) { v[k] = atLin(y, n, x + (k + 0.5) * bl); m += v[k]; }
        m /= 24.0;
        for (int k = 0; k < 24; k++) { double d = v[k] - m; s += d * (kPre[k] ? 1.0 : -1.0); e += d * d; }
        if (e < 24 * 64.0) continue;
        double c = s / std::sqrt(e * 24.0);
        if (c > bestC) { bestC = c; bestX = x; }
    }
    if (bestX < 0 || bestC < 0.78) return false;
    // Fine refine
    double r0 = std::max(0.0, bestX - 1.5), r1 = std::min((double)maxSearch, bestX + 1.5);
    for (double x = r0; x <= r1; x += 0.25) {
        double m = 0, s = 0, e = 0, v[24];
        for (int k = 0; k < 24; k++) { v[k] = atLin(y, n, x + (k + 0.5) * bl); m += v[k]; }
        m /= 24.0;
        for (int k = 0; k < 24; k++) { double d = v[k] - m; s += d * (kPre[k] ? 1.0 : -1.0); e += d * d; }
        if (e < 24 * 64.0) continue;
        double c = s / std::sqrt(e * 24.0);
        if (c > bestC) { bestC = c; bestX = x; }
    }
    double hi = 0, lo = 0;
    int nhi = 0, nlo = 0;
    for (int k = 0; k < 24; k++) {
        double v = atLin(y, n, bestX + (k + 0.5) * bl);
        if (kPre[k]) { hi += v; nhi++; } else { lo += v; nlo++; }
    }
    if (hi / nhi - lo / nlo < 25.0) return false;
    const double thr = 0.5 * (hi / nhi + lo / nlo);

    // Find last active bit (up to 40 bytes = 320 bits)
    int lastOne = 23;
    std::vector<uint8_t> bits(320, 0);
    for (int k = 0; k < 320; k++) {
        double pos = bestX + (k + 0.5) * bl;
        if (pos >= n - 1) break;
        if (atLin(y, n, pos) > thr) { bits[k] = 1; lastOne = k; }
    }
    int nBytes = (lastOne + 8) / 8;
    if (nBytes < 8 || nBytes > 38) return false;
    outBytes.resize((size_t)nBytes);
    for (int i = 0; i < nBytes; i++) {
        uint8_t val = 0;
        for (int b = 0; b < 8; b++) val |= (uint8_t)(bits[i * 8 + b] << b);
        outBytes[i] = val;
    }
    if (outBytes[0] != 0x55 || outBytes[1] != 0x55 || outBytes[2] != 0x27) return false;
    return true;
}

VbiCueSummary vbiCueAnalyse(const std::vector<VbiCuePacket>& pkts, int64_t totalFrames, double fps, int lineNo, int field)
{
    VbiCueSummary s;
    s.lineNo = lineNo;
    s.field = field;
    s.count = (int64_t)pkts.size();
    if (pkts.empty()) return s;

    std::map<std::vector<uint8_t>, int> freq;
    for (const auto& p : pkts) freq[p.bytes]++;
    s.uniquePackets = freq.size();
    auto best = freq.begin();
    for (auto it = freq.begin(); it != freq.end(); ++it) if (it->second > best->second) best = it;
    s.byteLen = best->first.size();

    auto toHex = [](const std::vector<uint8_t>& v) {
        std::string h;
        for (size_t i = 0; i < v.size(); i++) h += fmt("%s%02X", i ? " " : "", v[i]);
        return h;
    };
    const bool isStatic = (s.uniquePackets == 1);
    s.headline = fmt("Short WST-clocked VBI packet (6.9375 MHz, 55 55 27, %zu B, %s): line %d f%d, %lld/%lld frames",
                     s.byteLen, isStatic ? "static ID/idle cue" : fmt("%zu variants", s.uniquePackets).c_str(),
                     lineNo, field, (long long)s.count, (long long)totalFrames);
    s.report.push_back(s.headline);
    s.report.push_back("  Commonest packet (LSB-first): " + toHex(best->first));
    if (!isStatic) {
        s.report.push_back("  Transitions:");
        std::vector<uint8_t> prev;
        int shown = 0;
        for (const auto& p : pkts) {
            if (p.bytes != prev) {
                prev = p.bytes;
                if (shown++ < 40) {
                    double t = p.frame / std::max(1.0, fps);
                    s.report.push_back(fmt("    [%02d:%05.2f] frame %lld: %s", (int)(t / 60), std::fmod(t, 60.0),
                                           (long long)p.frame, toHex(p.bytes).c_str()));
                }
            }
        }
    }
    return s;
}

// ================================================================ V-Chip (CEA-608 XDS Content Advisory)
std::string vchipDecode(uint8_t c1, uint8_t c2)
{
    c1 &= 0x7F; c2 &= 0x7F;
    const int sys = (c1 >> 3) & 3;
    const bool a1 = (c1 & 0x20) != 0, a0 = (c1 & 0x04) != 0;
    if (sys == 0 || sys == 2) {
        // MPAA rating
        static const char* const mpaa[8] = {"N/A", "G", "PG", "PG-13", "R", "NC-17", "X", "Not Rated"};
        return std::string("MPAA ") + mpaa[c1 & 7];
    }
    if (sys == 1) {
        // US TV Parental Guidelines
        static const char* const tv[8] = {"None", "TV-Y", "TV-Y7", "TV-G", "TV-PG", "TV-14", "TV-MA", "None"};
        std::string r = tv[c2 & 7];
        std::string flags;
        if (c1 & 0x20) flags += "D";
        if (c2 & 0x08) flags += "L";
        if (c2 & 0x10) flags += "S";
        if (c2 & 0x20) flags += ((c2 & 7) == 2 ? "FV" : "V");
        if (!flags.empty()) r += "-" + flags;
        return "US " + r;
    }
    if (sys == 3 && !a1 && !a0) {
        static const char* const caEn[8] = {"Exempt", "C", "C8+", "G", "PG", "14+", "18+", "Reserved"};
        return std::string("Canada EN ") + caEn[c2 & 7];
    }
    if (sys == 3 && !a1 && a0) {
        static const char* const caFr[8] = {"Exempt", "G", "8 ans+", "13 ans+", "16 ans+", "18 ans+", "Reserved", "Reserved"};
        return std::string("Canada FR ") + caFr[c2 & 7];
    }
    return fmt("V-Chip %02X %02X", c1, c2);
}

// ================================================================ Wink Communications (ICAP)
bool winkCheckLine(const std::string& text, std::string& summaryOut)
{
    if (text.find("WINK") != std::string::npos || text.find("ICAP") != std::string::npos ||
        text.find("wink://") != std::string::npos) {
        summaryOut = "Wink Interactive TV trigger: " + text;
        return true;
    }
    return false;
}

// ================================================================ D2-MAC / B-MAC duobinary burst probe
bool macVbiProbe(const float* y, int n, double fs)
{
    // D2-MAC line 625 carries 10.125 Mbit/s duobinary (3-level) data; requires fs >= 24 MHz.
    if (n < 800 || fs < 24e6) return false;
    const float sw = lineSwing(y, n);
    if (sw < 40.0f) return false;
    // Check for 3-level (duobinary) distribution in the active data burst
    float mn = *std::min_element(y + n / 8, y + n * 7 / 8);
    float mx = *std::max_element(y + n / 8, y + n * 7 / 8);
    if (mx - mn < 40.0f) return false;
    int low = 0, mid = 0, high = 0, tot = 0;
    for (int i = n / 8; i < n * 7 / 8; i++) {
        float t = (y[i] - mn) / (mx - mn);
        if (t < 0.25f) low++;
        else if (t > 0.75f) high++;
        else if (t > 0.40f && t < 0.60f) mid++;
        tot++;
    }
    // Duobinary has ~25% low, ~50% mid, ~25% high (NRZ binary has <15% mid)
    return mid * 100 > tot * 38 && low * 100 > tot * 15 && high * 100 > tot * 15;
}

// ================================================================ Teletext TV-Guide Page Parser -> NextviewGuide
namespace {
int dateToMjd(int year, int month, int day)
{
    using namespace std::chrono;
    if (year < 1970 || year > 2099 || month < 1 || month > 12 || day < 1 || day > 31) return -1;
    year_month_day ymd{std::chrono::year{year}, std::chrono::month{(unsigned)month}, std::chrono::day{(unsigned)day}};
    if (!ymd.ok()) return -1;
    return (int)sys_days{ymd}.time_since_epoch().count() + 40587;
}

void mjdToYmd(int mjd, int& year, int& month, int& day, int& wday)
{
    using namespace std::chrono;
    sys_days sd{days{mjd - 40587}};
    year_month_day ymd{sd};
    year = (int)ymd.year();
    month = (unsigned)ymd.month();
    day = (unsigned)ymd.day();
    // 0 = Sunday .. 6 = Saturday
    wday = (int)weekday{sd}.c_encoding();
}

int parseMonthName(const std::string& tok)
{
    std::string u;
    for (unsigned char c : tok) u += (char)std::toupper(c);
    if (u.rfind("JAN", 0) == 0 || u.rfind("JEN", 0) == 0) return 1;
    if (u.rfind("FEB", 0) == 0 || u.rfind("FEV", 0) == 0) return 2;
    if (u.rfind("MAR", 0) == 0 || u.rfind("MAE", 0) == 0) return 3;
    if (u.rfind("APR", 0) == 0 || u.rfind("AVR", 0) == 0) return 4;
    if (u.rfind("MAY", 0) == 0 || u == "MAI") return 5;
    if (u.rfind("JUN", 0) == 0 || u == "JUIN") return 6;
    if (u.rfind("JUL", 0) == 0 || u == "JUIL") return 7;
    if (u.rfind("AUG", 0) == 0 || u == "AOU" || u == "AOUT") return 8;
    if (u.rfind("SEP", 0) == 0) return 9;
    if (u.rfind("OCT", 0) == 0 || u.rfind("OKT", 0) == 0) return 10;
    if (u.rfind("NOV", 0) == 0) return 11;
    if (u.rfind("DEC", 0) == 0 || u.rfind("DEZ", 0) == 0) return 12;
    return 0;
}

int parseWeekdayName(const std::string& upperLine)
{
    // Returns 0=Sun..6=Sat, or -1 if none
    struct W { const char* k; int d; };
    static const W tbl[] = {
        {"SONNTAG", 0}, {"DIMANCHE", 0}, {"SUNDAY", 0},
        {"MONTAG", 1}, {"LUNDI", 1}, {"MONDAY", 1},
        {"DIENSTAG", 2}, {"MARDI", 2}, {"TUESDAY", 2},
        {"MITTWOCH", 3}, {"MERCREDI", 3}, {"WEDNESDAY", 3},
        {"DONNERSTAG", 4}, {"JEUDI", 4}, {"THURSDAY", 4},
        {"FREITAG", 5}, {"VENDREDI", 5}, {"FRIDAY", 5},
        {"SAMSTAG", 6}, {"SONNABEND", 6}, {"SAMEDI", 6}, {"SATURDAY", 6},
    };
    for (const auto& w : tbl) if (upperLine.find(w.k) != std::string::npos) return w.d;
    static const std::regex shortWd(R"(\b(SO|DIM|SUN|MO|LUN|MON|DI|MAR|TUE|MI|MER|WED|DO|JEU|THU|FR|VEN|FRI|SA|SAM|SAT)\b)");
    std::smatch m;
    if (std::regex_search(upperLine, m, shortWd)) {
        std::string s = m[1].str();
        if (s == "SO" || s == "DIM" || s == "SUN") return 0;
        if (s == "MO" || s == "LUN" || s == "MON") return 1;
        if (s == "DI" || s == "MAR" || s == "TUE") return 2;
        if (s == "MI" || s == "MER" || s == "WED") return 3;
        if (s == "DO" || s == "JEU" || s == "THU") return 4;
        if (s == "FR" || s == "VEN" || s == "FRI") return 5;
        if (s == "SA" || s == "SAM" || s == "SAT") return 6;
    }
    return -1;
}

int parseHeaderMjd(const std::string& hdr)
{
    // Match dd.mm.yy, dd.mm.yyyy, dd-mm-yy, dd/mm/yy
    static const std::regex dmy(R"(\b([0-3]?\d)[./-]([01]?\d)[./-](\d{2}|\d{4})\b)");
    std::smatch m;
    if (std::regex_search(hdr, m, dmy)) {
        int d = std::stoi(m[1].str()), mo = std::stoi(m[2].str()), y = std::stoi(m[3].str());
        if (y < 100) y += (y >= 70 ? 1900 : 2000);
        int mjd = dateToMjd(y, mo, d);
        if (mjd > 0) return mjd;
    }
    return -1;
}

// Detect multi-day date offset from the top banner rows of a TV-guide page (nxtvepg-style)
int detectPageMjd(const TtGuidePage& tp, int baseMjd)
{
    int by = 1997, bmo = 1, bd = 1, bw = 0;
    mjdToYmd(baseMjd, by, bmo, bd, bw);

    std::string banner;
    for (size_t r = 0; r < tp.rows.size() && r < 4; r++) {
        // Stop before the first schedule entry
        static const std::regex anyTime(R"((?:^|\s)([01]?\d|2[0-3])[:.]([0-5]\d)\s+)");
        if (std::regex_search(tp.rows[r], anyTime)) break;
        if (!banner.empty()) banner += ' ';
        banner += tp.rows[r];
    }
    if (banner.empty()) return baseMjd;

    // 1. Explicit dd.mm.yy or dd.mm.yyyy
    int exact = parseHeaderMjd(banner);
    if (exact > 0 && std::abs(exact - baseMjd) <= 14) return exact;

    // 2. Explicit dd.mm or dd/mm (without year)
    static const std::regex dmRe(R"(\b([0-3]?\d)[./]([01]?\d)\b)");
    std::smatch m;
    if (std::regex_search(banner, m, dmRe)) {
        int d = std::stoi(m[1].str()), mo = std::stoi(m[2].str());
        for (int dy : {0, 1, -1}) {
            int cand = dateToMjd(by + dy, mo, d);
            if (cand > 0 && cand >= baseMjd - 1 && cand <= baseMjd + 14) return cand;
        }
    }

    // 3. Explicit "15 Mai" / "15 May"
    static const std::regex dMonRe(R"(\b([0-3]?\d)\s+([A-Za-z]{3,9})\b)");
    if (std::regex_search(banner, m, dMonRe)) {
        int d = std::stoi(m[1].str()), mo = parseMonthName(m[2].str());
        if (mo > 0) {
            for (int dy : {0, 1, -1}) {
                int cand = dateToMjd(by + dy, mo, d);
                if (cand > 0 && cand >= baseMjd - 1 && cand <= baseMjd + 14) return cand;
            }
        }
    }

    // 4. Relative day keywords (German / French / English / Russian)
    std::string up;
    for (unsigned char c : banner) up += (char)std::toupper(c);
    if (up.find("UEBERMORGEN") != std::string::npos || up.find("APRES-DEMAIN") != std::string::npos ||
        banner.find("Послезавтра") != std::string::npos || banner.find("ПОСЛЕЗАВТРА") != std::string::npos)
        return baseMjd + 2;
    if (up.find("MORGEN") != std::string::npos || up.find("DEMAIN") != std::string::npos ||
        up.find("TOMORROW") != std::string::npos ||
        banner.find("Завтра") != std::string::npos || banner.find("ЗАВТРА") != std::string::npos)
        return baseMjd + 1;
    if (up.find("HEUTE") != std::string::npos || up.find("AUJOURD") != std::string::npos ||
        up.find("TODAY") != std::string::npos ||
        banner.find("Сегодня") != std::string::npos || banner.find("СЕГОДНЯ") != std::string::npos)
        return baseMjd;

    // 5. Weekday name -> forward 0..6 days from baseWeekday
    int wd = parseWeekdayName(up);
    if (wd >= 0) {
        int diff = (wd - bw + 7) % 7;
        return baseMjd + diff;
    }
    return baseMjd;
}

std::string cleanChannelFromHeader(const std::string& hdr)
{
    std::string s = strip(hdr);
    // Strip leading page number ("300 ", "P300 ")
    if (!s.empty() && (s[0] == 'P' || s[0] == 'p')) s.erase(0, 1);
    while (!s.empty() && std::isdigit((unsigned char)s[0])) s.erase(0, 1);
    s = strip(s);
    // Cut off before date or clock
    static const std::regex cutRe(R"(\b([0-3]?\d[./-][01]?\d[./-]\d{2,4}|\d{2}[:./]\d{2}[:./]\d{2}|Mon|Tue|Wed|Thu|Fri|Sat|Sun|Lun|Mar|Mer|Jeu|Ven|Sam|Dim|Mo|Di|Mi|Do|Fr|Sa|So)\b)", std::regex::icase);
    std::smatch m;
    if (std::regex_search(s, m, cutRe) && m.position() >= 2) s = strip(s.substr(0, (size_t)m.position()));
    if (s.size() > 24) s = strip(s.substr(0, 24));
    return s;
}

std::string normTitleKey(const std::string& s)
{
    std::string out;
    for (unsigned char c : s) if (std::isalnum(c)) out += (char)std::toupper(c);
    if (out.size() > 14) out.resize(14);
    return out;
}

// Extract optional 3-digit detail page reference (300..899) and broadcast flags from a schedule title
void extractTitleMeta(std::string& title, int selfPage, int& refPage, std::string& flagsOut)
{
    refPage = -1;
    flagsOut.clear();

    // Look for trailing or parenthesised page reference like "20.15 Tagesschau  312", "(345)", ">320", "S.315", "p.312"
    static const std::regex refRe(R"((?:\s+(?:[>SsPp]\.?\s*)?|\()([3-8]\d\d)\)?\s*$)");
    std::smatch m;
    if (std::regex_search(title, m, refRe)) {
        int pg = std::stoi(m[1].str());
        if (pg != selfPage && pg >= 300 && pg <= 899) {
            refPage = pg;
            title = strip(title.substr(0, (size_t)m.position()));
            // Trim trailing dots/dashes left before page number ("Tagesschau .... 312")
            while (!title.empty() && (title.back() == '.' || title.back() == '-' || title.back() == ' '))
                title.pop_back();
        }
    }

    // Extract common European teletext programme tags (Subtitles, 16:9, Stereo/2K, Repeat)
    static const std::regex subRe(R"((?:\s|^)(?:\(?(?:UT|VT|TT|ST|SUB)\)?)(?=\s|$))", std::regex::icase);
    static const std::regex wsRe(R"((?:\s|^)\(?16:9\)?(?=\s|$))");
    static const std::regex stRe(R"((?:\s|^)(?:\(S\)|Stereo|\(?2K\)?|Zweikanal)(?=\s|$))", std::regex::icase);
    static const std::regex repRe(R"((?:\s|^)(?:\(?Wdh\.?\)?|\(R\)|Rediff\.?)(?=\s|$))", std::regex::icase);
    std::vector<std::string> fl;
    if (std::regex_search(title, subRe)) fl.push_back("Sub");
    if (std::regex_search(title, wsRe)) fl.push_back("16:9");
    if (std::regex_search(title, stRe)) fl.push_back("Stereo");
    if (std::regex_search(title, repRe)) fl.push_back("Repeat");
    for (size_t i = 0; i < fl.size(); i++) {
        if (i) flagsOut += ',';
        flagsOut += fl[i];
    }
}

std::string buildDetailSnippet(const TtGuidePage& tp)
{
    std::string acc;
    for (size_t r = 1; r < tp.rows.size(); r++) {
        std::string ln = strip(tp.rows[r]);
        if (ln.size() < 4) continue;
        // Skip decorative separator lines (mostly ===, ---, ***)
        int alnum = 0;
        for (unsigned char c : ln) if (std::isalnum(c) || c >= 0xC0) alnum++;
        if (alnum * 2 < (int)ln.size()) continue;
        if (!acc.empty()) acc += ' ';
        acc += ln;
        if (acc.size() >= 110) break;
    }
    if (acc.size() > 110) {
        size_t sp = acc.rfind(' ', 108);
        acc = acc.substr(0, sp != std::string::npos && sp > 60 ? sp : 108) + "...";
    }
    return acc;
}
} // namespace

bool parseTeletextTvGuidePages(const std::vector<TtGuidePage>& pages, NextviewGuide& outGuide, const std::string& fallbackChannel)
{
    outGuide = NextviewGuide{};
    if (pages.empty()) return false;
    static const std::regex timeRe(R"((?:^|\s)([01]?\d|2[0-3])[:.]([0-5]\d)\s+([A-Za-z0-9\xC0-\xFF][^\r\n]{2,}))");

    std::string chName = fallbackChannel;
    int baseMjd = -1;
    std::map<std::tuple<int, int, std::string>, NextviewProgramme> dedup;

    // First pass: header date, channel name, and classify overview vs detail pages
    std::map<int, std::string> detailSnippets;
    std::vector<int> pageTimeCounts(pages.size(), 0);
    for (size_t idx = 0; idx < pages.size(); idx++) {
        const auto& tp = pages[idx];
        if (baseMjd < 0 && !tp.header.empty()) baseMjd = parseHeaderMjd(tp.header);
        if (chName.empty() && !tp.header.empty()) {
            std::string cn = cleanChannelFromHeader(tp.header);
            if (cn.size() >= 2) chName = cn;
        }
        int hits = 0;
        for (const auto& line : tp.rows)
            if (line.size() >= 8 && std::regex_search(line, timeRe)) hits++;
        pageTimeCounts[idx] = hits;
        if (hits < 3 && !detailSnippets.count(tp.page)) {
            std::string snip = buildDetailSnippet(tp);
            if (snip.size() >= 16) detailSnippets[tp.page] = std::move(snip);
        }
    }
    if (baseMjd < 0) baseMjd = 50000;
    if (chName.empty()) chName = "Teletext TV Guide";

    for (size_t idx = 0; idx < pages.size(); idx++) {
        if (pageTimeCounts[idx] < 4) continue;
        const auto& tp = pages[idx];
        int pageMjd = detectPageMjd(tp, baseMjd);
        int dayOff = 0, prevMin = -1;
        std::vector<NextviewProgramme> pageProgs;
        for (size_t r = 0; r < tp.rows.size(); r++) {
            const std::string& line = tp.rows[r];
            if (line.size() < 8) continue;
            std::smatch m;
            if (std::regex_search(line, m, timeRe)) {
                int hh = std::stoi(m[1].str()), mm = std::stoi(m[2].str());
                int mins = hh * 60 + mm;
                std::string title = strip(m[3].str());
                if (title.size() < 3) continue;
                int refPage = -1;
                std::string flags;
                extractTitleMeta(title, tp.page, refPage, flags);
                if (title.size() < 2) continue;

                // Append normalized flags and linked detail-page description if present
                if (!flags.empty()) title += " [" + flags + "]";
                if (refPage > 0) {
                    auto dit = detailSnippets.find(refPage);
                    if (dit != detailSnippets.end())
                        title += fmt(" — [p.%d] %s", refPage, dit->second.c_str());
                }

                if (prevMin >= 0 && mins + 180 < prevMin) dayOff++;
                prevMin = mins;
                NextviewProgramme pr;
                pr.channel = 0;
                pr.block = tp.page * 100 + (int)r + 1;
                pr.mjd = pageMjd + dayOff;
                pr.start = mins;
                pr.stop = -1;
                pr.title = std::move(title);
                pageProgs.push_back(std::move(pr));
            }
        }
        for (auto& pr : pageProgs) {
            auto key = std::make_tuple(pr.mjd, pr.start, normTitleKey(pr.title));
            auto it = dedup.find(key);
            if (it == dedup.end() || pr.title.size() > it->second.title.size())
                dedup[key] = std::move(pr);
        }
    }
    if (dedup.size() < 6) return false;

    std::vector<NextviewProgramme> progs;
    progs.reserve(dedup.size());
    std::set<int> daysSeen;
    for (auto& kv : dedup) {
        daysSeen.insert(kv.second.mjd);
        progs.push_back(std::move(kv.second));
    }
    // Cross-page chronological end-time inference (capped at 4 hours, supports midnight wrap)
    std::sort(progs.begin(), progs.end(), [](const NextviewProgramme& a, const NextviewProgramme& b) {
        return std::tie(a.mjd, a.start, a.block) < std::tie(b.mjd, b.start, b.block);
    });
    for (size_t i = 0; i + 1 < progs.size(); i++) {
        int diff = (progs[i + 1].mjd - progs[i].mjd) * 1440 + (progs[i + 1].start - progs[i].start);
        if (diff > 0 && diff <= 240)
            progs[i].stop = progs[i + 1].start;
    }

    outGuide.provider = "Teletext TV Guide";
    outGuide.page = 0x300;
    outGuide.currentChannel = 0;
    NextviewChannel ch;
    ch.name = chName;
    ch.days = std::max(1, (int)daysSeen.size());
    outGuide.channels.push_back(std::move(ch));
    outGuide.programmes = std::move(progs);
    return true;
}

bool parseTeletextTvGuide(const std::string& projectDir, NextviewGuide& outGuide)
{
    outGuide = NextviewGuide{};
    if (projectDir.empty() || !exists(path_join(projectDir, "pages.json"))) return false;
    try {
        Project P;
        if (!P.open(projectDir)) return false;
        std::set<std::string> edited;
        std::string src;
        Pages pages = P.load_state(edited, src);
        std::vector<TtGuidePage> list;
        for (const auto& kv : pages) {
            int pg = 0;
            try { pg = std::stoi(kv.first); } catch (...) { continue; }
            if (!((pg >= 300 && pg <= 399) || (pg >= 600 && pg <= 699))) continue;
            for (const auto& v : kv.second.versions) {
                const Charset& vt = P.table(&kv.second, &v);
                TtGuidePage tp;
                tp.page = pg;
                if (v.rows.count(0)) tp.header = strip(P.row_text(v.rows.at(0), nullptr, 0, vt));
                for (int r = 1; r <= 23; r++) {
                    auto it = v.rows.find(r);
                    if (it != v.rows.end()) tp.rows.push_back(strip(P.row_text(it->second, nullptr, r, vt)));
                }
                if (!tp.rows.empty()) list.push_back(std::move(tp));
            }
        }
        return parseTeletextTvGuidePages(list, outGuide);
    } catch (...) {
        return false;
    }
}
