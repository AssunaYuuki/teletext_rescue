#include "amol.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cctype>
#include <cstring>
#include <map>

static float sampleAt(const uint8_t* p, int fmt, int i) { return fmt == 1 ? (float)(p[2 * i] | (p[2 * i + 1] << 8)) : (float)p[i]; }

bool amolSlice(const uint8_t* line, int fmt, int n, float lineSamples, uint64_t& bits, float& quality)
{
    const float T = lineSamples / 64.0f; // samples per bit
    if (n < (int)(T * (kAmolBits + 4))) return false;
    std::vector<float> s(n);
    for (int i = 0; i < n; i++) s[i] = sampleAt(line, fmt, i);
    std::vector<float> sorted(s);
    std::nth_element(sorted.begin(), sorted.begin() + n * 3 / 10, sorted.end());
    float lo = sorted[n * 3 / 10];
    std::nth_element(sorted.begin(), sorted.begin() + n * 98 / 100, sorted.end());
    float hi = sorted[n * 98 / 100];
    const float full = fmt == 1 ? 65535.0f : 255.0f;
    if (hi - lo < 0.12f * full) return false;
    float thr = (lo + hi) / 2;
    auto avg = [&](float a, float b) { // mean over [a, b) samples
        int ia = std::max(0, (int)std::lround(a)), ib = std::min(n, (int)std::lround(b));
        if (ib <= ia) return lo;
        float sum = 0;
        for (int i = ia; i < ib; i++) sum += s[i];
        return sum / (ib - ia);
    };
    // the first rise that stays up for most of a bit (colour burst does not)
    int st = -1;
    for (int i = 1; i + (int)T < n; i++)
        if (s[i] > thr && s[i - 1] <= thr && avg(i, i + 0.7f * T) > thr) { st = i; break; }
    if (st < 0 || st + T * kAmolBits > n) return false;
    // refine the clock origin on the preamble edges (bit boundaries 1, 2, 3, 4, 6)
    float x0 = (float)st, shift = 0;
    int edges = 0;
    for (int k : {1, 2, 3, 4, 6}) {
        float c = x0 + k * T;
        for (int i = std::max(1, (int)(c - T / 3)); i < std::min(n, (int)(c + T / 3)); i++)
            if ((s[i - 1] - thr) * (s[i] - thr) < 0) {
                float f = (thr - s[i - 1]) / (s[i] - s[i - 1]);
                shift += (i - 1 + f) - c;
                edges++;
                break;
            }
    }
    if (edges >= 3) x0 += shift / edges;
    // levels from the preamble: ones at bits 0 2 4 5, zeros at 1 3 6
    float h = 0, l = 0;
    for (int k : {0, 2, 4, 5}) h += avg(x0 + (k + 0.25f) * T, x0 + (k + 0.75f) * T);
    for (int k : {1, 3, 6}) l += avg(x0 + (k + 0.25f) * T, x0 + (k + 0.75f) * T);
    h /= 4;
    l /= 3;
    if (h - l < 0.08f * full) return false;
    thr = (h + l) / 2;
    bits = 0;
    quality = 1;
    for (int k = 0; k < kAmolBits; k++) {
        float v = avg(x0 + (k + 0.2f) * T, x0 + (k + 0.8f) * T);
        bits = bits << 1 | (v > thr);
        quality = std::min(quality, std::fabs(v - thr) / (h - l) * 2);
    }
    int pre = (int)(bits >> 41), miss = __builtin_popcount(pre ^ 0x56); // 1010110
    return miss <= 1;
}

bool amolParityOk(uint64_t w) { return __builtin_popcountll(w & ((1ULL << 41) - 1)) & 1; }

std::string AmolStamp::text() const
{
    char b[96];
    snprintf(b, sizeof b, "SID %d  %d/%d  %d:%02d:%02d %s", sid, month, day, hour, minute, second, pm ? "PM" : "AM");
    return b;
}

std::string amolSourceName(int sid)
{
    // seen in the recordings: 37 on NBC 1983/1999/2002, 18 on WCAU (CBS) 1992, 53 on Cartoon Network 1999
    switch (sid) {
    case 18: return "CBS";
    case 37: return "NBC";
    case 53: return "Cartoon Network";
    default: return "";
    }
}

static AmolStamp stampOf(uint64_t w, int64_t frame)
{
    AmolStamp t;
    t.frame = frame;
    t.sid = amolField(w, 12, 6);
    t.month = amolField(w, 18, 4);
    t.day = amolField(w, 22, 5);
    t.hour = amolField(w, 27, 4);
    t.minute = amolField(w, 31, 6);
    t.second = amolField(w, 37, 6);
    t.pm = amolField(w, 43, 1);
    t.parityOk = amolParityOk(w);
    t.bits = w;
    return t;
}

static bool plausible(const AmolStamp& t)
{
    return t.month >= 1 && t.month <= 12 && t.day >= 1 && t.day <= 31 && t.hour <= 12 && t.minute < 60 && t.second < 60;
}

static int secondsOfDay(const AmolStamp& t) { return ((t.hour % 12) + (t.pm ? 12 : 0)) * 3600 + t.minute * 60 + t.second; }

void amolDecode(const std::vector<AmolWord>& in, AmolStream& s)
{
    std::vector<AmolWord> w(in);
    std::vector<int> fa(w.size());
    s.words = (int64_t)w.size();
    for (size_t i = 0; i < w.size(); i++) fa[i] = amolFrameAddress(w[i].bits);
    // frame addresses count with the frames: a bad one is repaired from both neighbours
    for (size_t i = 1; i + 1 < w.size(); i++) {
        int fromPrev = (int)((fa[i - 1] + (w[i].frame - w[i - 1].frame)) % 30);
        int fromNext = (int)(((fa[i + 1] - (w[i + 1].frame - w[i].frame)) % 30 + 30) % 30);
        if (fromPrev == fromNext && fromPrev != fa[i] && w[i].frame - w[i - 1].frame < 30 && w[i + 1].frame - w[i].frame < 30) {
            fa[i] = fromPrev;
            s.faFixed++;
        }
    }
    // one cycle of 30 frame addresses per second
    std::map<int64_t, std::vector<size_t>> cycles;
    std::map<std::pair<int, uint64_t>, size_t> otherAt;
    for (size_t i = 0; i < w.size(); i++) {
        uint64_t pay = amolPayload(w[i].bits);
        if (!pay) { s.idle++; }
        else if (amolParityOk(w[i].bits)) s.parityOk++;
        else s.parityBad++;
        if (fa[i] >= 30) continue;
        cycles[w[i].frame - fa[i]].push_back(i);
        if (pay && fa[i] != 2 && fa[i] != 3 && amolParityOk(w[i].bits)) {
            auto key = std::make_pair(fa[i], pay);
            auto it = otherAt.find(key);
            if (it == otherAt.end()) {
                otherAt[key] = s.other.size();
                s.other.push_back({fa[i], pay, 1, w[i].frame});
            } else s.other[it->second].count++;
        }
    }
    const uint64_t msgMask = ((1ULL << 35) - 1) << 1;
    for (auto& kv : cycles) {
        // the stamp: any frame address outside the text ones, as sent or inverted;
        // parity-checked, plausible and with zero spare bits first
        AmolStamp best;
        int bestScore = -1;
        std::map<int, std::string> text;   // frame address -> 5 characters
        for (size_t i : kv.second) {
            uint64_t pay = amolPayload(w[i].bits);
            if (!pay) continue;
            if (fa[i] != 2 && fa[i] != 3 && fa[i] != 26 && fa[i] != 27) {
                // text: 5 characters of 7 bits (frame addresses 20-25 on most feeds, 4-15 on NBC 1999)
                std::string t;
                bool ok = true;
                for (int c = 0; c < 5; c++) {
                    int v = amolField(w[i].bits, 12 + 7 * c, 7);
                    if (!isalnum(v) && !(v && strchr(" -./:&'", v))) ok = false, v = '.';   // plain text only (strchr finds the NUL too)
                    t += (char)v;
                }
                int alnum = 0;
                for (char c : t) alnum += isalnum((unsigned char)c) != 0;
                if (ok && alnum >= 3 && !text.count(fa[i])) text[fa[i]] = t;
                continue;
            }
            if (fa[i] != 2 && fa[i] != 3 && fa[i] != 26 && fa[i] != 27) continue; // stamp frame addresses
            for (int inv = 0; inv < 2; inv++) {
                uint64_t word = inv ? w[i].bits ^ msgMask : w[i].bits;
                AmolStamp t = stampOf(word, w[i].frame);
                t.parityOk = amolParityOk(w[i].bits);
                t.bits = w[i].bits;
                t.fa = fa[i];
                t.inverted = inv;
                if (!plausible(t) || t.hour == 0) continue;
                int score = 4 * t.parityOk + 2 * (amolField(word, 44, 3) == 0) + (fa[i] == 2 || fa[i] == 3);
                if (score > bestScore) { bestScore = score; best = t; }
            }
        }
        if (bestScore >= 0) s.stamps.push_back(best);
        std::string line;
        for (auto& t : text)   // each chunk comes twice, in an even and the next odd frame address
            if (!(t.first & 1) || !text.count(t.first - 1) || text[t.first - 1] != t.second) line += (line.empty() ? "" : " ") + t.second;
        if (!line.empty() && (s.texts.empty() || s.texts.back().text != line)) s.texts.push_back({kv.first, line});
    }
    // runs of consecutive seconds
    for (auto& t : s.stamps) {
        if (!s.runs.empty()) {
            AmolRun& r = s.runs.back();
            int dt = secondsOfDay(t) - secondsOfDay(r.last);
            int expect = (int)std::lround((t.frame - r.last.frame) / 29.97);
            if (t.sid == r.last.sid && t.month == r.last.month && t.day == r.last.day && dt >= 1 && dt <= std::max(expect, 1) + 3) { // dropped frames shorten expect
                r.last = t;
                r.seconds++;
                r.bad += !t.parityOk;
                continue;
            }
        }
        AmolRun r;
        r.first = r.last = t;
        r.seconds = 1;
        r.bad = !t.parityOk;
        s.runs.push_back(r);
    }
    // a lone stamp between two runs that join up is a misread: drop runs of 1 inside longer ones
    std::vector<AmolRun> keep;
    for (size_t i = 0; i < s.runs.size(); i++)
        if (s.runs[i].seconds > 1 || s.runs.size() == 1) keep.push_back(s.runs[i]);
    if (!keep.empty()) s.runs = keep;
    std::sort(s.other.begin(), s.other.end(), [](const AmolStream::Other& a, const AmolStream::Other& b) {
        return a.fa != b.fa ? a.fa < b.fa : a.count != b.count ? a.count > b.count : a.firstFrame < b.firstFrame;
    });
}

void amolBuildReport(AmolStream& s)
{
    if (!s.report.empty() && s.report[0].rfind("AMOL II", 0) == 0) {
        char hdr[160];
        size_t colon = s.report[0].find(':');
        std::string tail = colon != std::string::npos ? s.report[0].substr(colon) : "";
        snprintf(hdr, sizeof hdr, "AMOL II, line %d field %d%s", s.lineNo, s.field, tail.c_str());
        s.report[0] = hdr;
        return;
    }
    s.report.clear();
    char b[256];
    snprintf(b, sizeof b, "AMOL I, line %d field %d: %lld words, %lld idle, %lld with data (%lld parity OK, %lld parity errors), %lld frame addresses repaired",
             s.lineNo, s.field, (long long)s.words, (long long)s.idle, (long long)(s.parityOk + s.parityBad),
             (long long)s.parityOk, (long long)s.parityBad, (long long)s.faFixed);
    s.report.push_back(b);
    snprintf(b, sizeof b, "  timestamps: %zu seconds read, %zu continuous runs", s.stamps.size(), s.runs.size());
    s.report.push_back(b);
    for (auto& r : s.runs) {
        std::string src = amolSourceName(r.first.sid);
        snprintf(b, sizeof b, "  SID %d%s  %d/%d  %d:%02d:%02d %s .. %d:%02d:%02d %s  (%d s, %d without parity)", r.first.sid,
                 src.empty() ? "" : (" (" + src + ")").c_str(), r.first.month, r.first.day, r.first.hour, r.first.minute,
                 r.first.second, r.first.pm ? "PM" : "AM", r.last.hour, r.last.minute, r.last.second, r.last.pm ? "PM" : "AM",
                 r.seconds, r.bad);
        s.report.push_back(b);
    }
    if (!s.texts.empty()) {
        snprintf(b, sizeof b, "  text: %zu different lines", s.texts.size());
        s.report.push_back(b);
        for (size_t i = 0; i < s.texts.size() && i < 60; i++) s.report.push_back("    " + s.texts[i].text);
    }
    if (s.other.empty()) return;
    snprintf(b, sizeof b, "  other frame addresses: %zu distinct payloads", s.other.size());
    s.report.push_back(b);
    // a few values per frame address when they keep changing
    const bool many = s.other.size() > 40;
    int shown = 0, fa = -1;
    for (auto& o : s.other) {
        if (o.fa != fa) {
            fa = o.fa;
            shown = 0;
            if (many) {
                int n = 0, words = 0;
                for (auto& x : s.other)
                    if (x.fa == fa) { n++; words += x.count; }
                snprintf(b, sizeof b, "    FA %2d  %d words, %d distinct values, most frequent:", fa, words, n);
                s.report.push_back(b);
            }
        }
        if (many && shown >= 3) continue;
        shown++;
        snprintf(b, sizeof b, "    FA %2d  %09llx  x%d", o.fa, (unsigned long long)o.payload, o.count);
        s.report.push_back(b);
    }
}

// ---------------------------------------------------------------- AMOL II ---

bool amol2Slice(const uint8_t* line, int fmt, int n, float lineSamples, uint8_t out[12], float& quality)
{
    // 2.000 Mbit/s: 14.3181818 MHz / 2.0 MHz = 7.15909 samples/bit at 4fsc (910 samples/line),
    // i.e. lineSamples / 127.111f for any NTSC sample rate.
    const float T = lineSamples / 127.111f;
    if (n < (int)(T * (kAmol2Bits + 6))) return false;

    std::vector<float> s(n);
    for (int i = 0; i < n; i++) s[i] = sampleAt(line, fmt, i);

    // Measure low/high levels inside the active VBI region (skipping hsync/colour burst).
    const int a0 = std::min(n - 1, (int)(lineSamples * 0.14f));
    const int a1 = std::min(n, (int)(lineSamples * 0.98f));
    if (a1 - a0 < (int)(T * kAmol2Bits)) return false;

    std::vector<float> sorted(s.begin() + a0, s.begin() + a1);
    const size_t sn = sorted.size();
    std::nth_element(sorted.begin(), sorted.begin() + sn * 25 / 100, sorted.end());
    float lo = sorted[sn * 25 / 100];
    std::nth_element(sorted.begin(), sorted.begin() + sn * 97 / 100, sorted.end());
    float hi = sorted[sn * 97 / 100];
    const float full = fmt == 1 ? 65535.0f : 255.0f;
    if (hi - lo < 0.10f * full) return false;
    float thr = (lo + hi) * 0.5f;

    auto avg = [&](float a, float b) {
        int ia = std::max(0, (int)std::lround(a)), ib = std::min(n, (int)std::lround(b));
        if (ib <= ia) return lo;
        float sum = 0;
        for (int i = ia; i < ib; i++) sum += s[i];
        return sum / (ib - ia);
    };

    // Preamble starts with 1111 00 1 00000: find the first rise that stays high for ~3..5 bit periods.
    int st = -1;
    for (int i = std::max(1, a0); i + (int)(T * kAmol2Bits) < n; i++) {
        if (s[i] > thr && s[i - 1] <= thr &&
            avg(i + 0.3f * T, i + 3.4f * T) > thr &&
            avg(i + 4.3f * T, i + 5.7f * T) < thr) {
            st = i;
            break;
        }
    }
    if (st < 0 || st + T * kAmol2Bits > n) return false;

    // Sub-sample origin from rising edge + refine on preamble transitions (bit boundaries 4, 6, 7).
    float x0 = (s[st] != s[st - 1]) ? (st - 1 + (thr - s[st - 1]) / (s[st] - s[st - 1])) : (float)st;
    float shift = 0;
    int edges = 0;
    for (int k : {4, 6, 7}) {
        float c = x0 + k * T;
        for (int i = std::max(1, (int)(c - 0.45f * T)); i < std::min(n, (int)(c + 0.45f * T)); i++) {
            if ((s[i - 1] - thr) * (s[i] - thr) <= 0 && s[i] != s[i - 1]) {
                float f = (thr - s[i - 1]) / (s[i] - s[i - 1]);
                shift += (i - 1 + f) - c;
                edges++;
                break;
            }
        }
    }
    if (edges >= 2) x0 += shift / edges;

    // Refine threshold from the 12-bit preamble: 1s at {0,1,2,3,6}, 0s at {4,5,7,8,9,10,11}.
    float h = 0, l = 0;
    for (int k : {0, 1, 2, 3, 6}) h += avg(x0 + (k + 0.25f) * T, x0 + (k + 0.75f) * T);
    for (int k : {4, 5, 7, 8, 9, 10, 11}) l += avg(x0 + (k + 0.25f) * T, x0 + (k + 0.75f) * T);
    h /= 5.0f;
    l /= 7.0f;
    if (h - l < 0.08f * full) return false;
    thr = (h + l) * 0.5f;

    memset(out, 0, 12);
    float marginSum = 0;
    int transitions = 0, prevBit = -1;
    for (int k = 0; k < kAmol2Bits; k++) {
        float v = avg(x0 + (k + 0.2f) * T, x0 + (k + 0.8f) * T);
        int bit = v > thr ? 1 : 0;
        if (bit) out[k >> 3] |= (uint8_t)(1u << (7 - (k & 7)));
        marginSum += std::min(1.0f, std::fabs(v - thr) / (h - l) * 2.0f);
        if (k >= 12 && prevBit >= 0 && bit != prevBit) transitions++;
        prevBit = bit;
    }
    quality = marginSum / kAmol2Bits;

    const int pre = ((int)out[0] << 4) | (out[1] >> 4);
    const int miss = __builtin_popcount(pre ^ 0xF20);
    return miss <= 1 && transitions >= 8;
}

static uint8_t amol2Sym7(const uint8_t b[12], int symIdx)
{
    uint8_t v = 0;
    const int bit0 = 12 + symIdx * 7;
    for (int i = 0; i < 7; i++) {
        int pos = bit0 + i;
        if ((b[pos >> 3] >> (7 - (pos & 7))) & 1) v |= (uint8_t)(1u << i);
    }
    return v;
}

void amol2Decode(const std::vector<Amol2Word>& words, AmolStream& s)
{
    s.words = (int64_t)words.size();
    s.parityOk = 0;
    s.parityBad = 0;
    s.idle = 0;
    s.report.clear();
    if (words.empty()) return;

    // Count exact 0xF20 syncs and group identical 84-bit payloads to find the 1 Hz sync/ID frame.
    std::map<std::string, std::vector<size_t>> payloadIdx;
    double qSum = 0;
    for (size_t i = 0; i < words.size(); i++) {
        const auto& w = words[i];
        qSum += w.quality;
        int pre = ((int)w.bytes[0] << 4) | (w.bytes[1] >> 4);
        if (pre == 0xF20) s.parityOk++;
        else s.parityBad++;

        std::string key(12, '\0');
        for (int g = 0; g < 12; g++) key[g] = (char)amol2Sym7(w.bytes, g);
        payloadIdx[key].push_back(i);
    }

    // Most frequent identical 84-bit payload (repeats every 30 frames = 1 Hz in AMOL II).
    std::string syncKey;
    const std::vector<size_t>* syncOcc = nullptr;
    for (auto& kv : payloadIdx) {
        if (kv.second.size() >= 2 && (!syncOcc || kv.second.size() > syncOcc->size())) {
            syncKey = kv.first;
            syncOcc = &kv.second;
        }
    }

    char b[256];
    snprintf(b, sizeof b, "AMOL II, line %d field %d: %lld words (96 bits at 2.00 Mbit/s, %lld exact 0xF20 sync, %lld 1-bit sync err, avg quality %.0f%%)",
             s.lineNo, s.field, (long long)s.words, (long long)s.parityOk, (long long)s.parityBad,
             100.0 * qSum / words.size());
    s.report.push_back(b);

    if (syncOcc && syncOcc->size() >= 2) {
        // Compute median cycle period in frames.
        std::vector<int64_t> diffs;
        for (size_t i = 1; i < syncOcc->size(); i++)
            diffs.push_back(words[(*syncOcc)[i]].frame - words[(*syncOcc)[i - 1]].frame);
        std::nth_element(diffs.begin(), diffs.begin() + diffs.size() / 2, diffs.end());
        int64_t period = diffs[diffs.size() / 2];

        std::string symHex;
        for (int g = 0; g < 12; g++) {
            char h[8];
            snprintf(h, sizeof h, "%s%02X", g ? " " : "", (uint8_t)syncKey[g]);
            symHex += h;
        }
        std::string knownNet;
        if (symHex == "79 69 0B 68 5E 51 11 32 0A 7D 73 27") knownNet = "The History Channel (THC)";
        else if (symHex == "33 76 2C 6A 4D 0A 07 31 6E 25 20 5D") knownNet = "NBC (SID 37)";
        else if (symHex == "00 10 54 7D 1C 60 65 40 21 21 28 0D") knownNet = "Cartoon Network (SID 53)";
        snprintf(b, sizeof b, "  1 Hz sync/ID frame: %zu cycles (period %lld frames), 12x7b = %s%s",
                 syncOcc->size(), (long long)period, symHex.c_str(),
                 knownNet.empty() ? "" : (" [" + knownNet + "]").c_str());
        s.report.push_back(b);

        // Check slots +1 and +2 after each sync frame for constant low-nibble signatures.
        for (int off : {1, 2}) {
            std::map<std::string, int> nibSig;
            for (size_t idx : *syncOcc) {
                if (idx + off >= words.size()) continue;
                if (words[idx + off].frame != words[idx].frame + off) continue;
                std::string sig;
                for (int g = 0; g < 12; g++) {
                    char c[4];
                    snprintf(c, sizeof c, "%X", amol2Sym7(words[idx + off].bytes, g) & 0xF);
                    sig += c;
                }
                nibSig[sig]++;
            }
            std::string bestSig;
            int bestCnt = 0;
            for (auto& kv : nibSig) if (kv.second > bestCnt) { bestCnt = kv.second; bestSig = kv.first; }
            if (bestCnt >= 2) {
                snprintf(b, sizeof b, "  data slot +%d: low-nibble signature %s (%d/%zu cycles, 36-bit encrypted/whitened payload)",
                         off, bestSig.c_str(), bestCnt, syncOcc->size());
                s.report.push_back(b);
            }
        }
        s.idle = std::max<int64_t>(0, s.words - (int64_t)syncOcc->size() * 3);
    } else {
        s.report.push_back("  payload: encrypted/whitened Nielsen AMOL II 84-bit frames (no repeating 1 Hz sync frame in window)");
    }
}
