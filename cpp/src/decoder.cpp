#include "decoder.h"
#include "wstdata.h"
#include "pal18.h"
#include "lab.h"
#include "videocrypt.h"
#include "antiope.h"
#include "ui/util.h"
#include "jtes.h"
#include "jtesrx.h"
#include "flac.h"
#include "colour.h"
#include "tvinorpak.h"
#include "tviftr3.h"
#include "tvtime.h"
#include "tvid8.h"
#include "rescache.h"
#include "slicer.h"
#include "live.h"
#include "nlteletext.h"
#include "legacy_bridge.h"
#include "vbicodes.h"
#include "vbiextra.h"
#include "ttpages.h"
#include "teletext.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include "fastdata_core.h"
#include "dvbts.h"

namespace {

constexpr float kCcScore = 1.5f; // run-in found and "0 0 1" before the data
constexpr float kSrScore = 2.2f; // Silent Radio preamble matched

// (92nd - 8th percentile) of a line as a share of full scale
static float lineSwing(const uint8_t* p, int fmt, int n)
{
    std::vector<float> v(n);
    for (int i = 0; i < n; i++) v[i] = fmt == 1 ? (float)(p[2 * i] | (p[2 * i + 1] << 8)) : (float)p[i];
    std::nth_element(v.begin(), v.begin() + n * 8 / 100, v.end());
    float lo = v[n * 8 / 100];
    std::nth_element(v.begin(), v.begin() + n * 92 / 100, v.end());
    return (v[n * 92 / 100] - lo) / (fmt == 1 ? 65535.0f : 255.0f);
}
bool detected(const float* o, int mode) { return o[0] > 0 && o[3] > (mode == MODE_CC ? kCcScore : kSrScore); }

struct Stream {
    int lineNo = 0, mode = 0;
    SoftStream soft;               // both fields interleaved, 2 bytes per field
    std::vector<uint8_t> valid;    // per byte
    std::vector<uint8_t> field;    // per byte, 1 or 2
    std::vector<int64_t> frame;    // per byte pair
};

double now()
{
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// Test signals (VITS: white bar, multiburst, staircase) look the same in
// every frame and hold a level for several microseconds; data changes.
// ATSC / ITU-R BT.1124 Ghost Cancellation Reference (GCR) on NTSC line 19:
// Bessel chirp that inverts polarity over an 8-field cycle (+ + - - or + - - +).
static bool looksLikeGcr(const std::vector<uint8_t>& cbuf, int got, const VbiGeometry& g, int line)
{
    if (g.pal || got < 12) return false;
    const int a0 = std::min(g.validSamples - 1, (int)(g.lineSamples * 0.22f));
    const int a1 = std::min(g.validSamples, (int)(g.lineSamples * 0.88f));
    const int m = a1 - a0;
    if (m < 200) return false;
    auto readRow = [&](int f, std::vector<double>& v) {
        const uint8_t* p = &cbuf[(size_t)f * g.frameBytes() + (size_t)line * g.lineBytes];
        v.resize(m);
        double mean = 0;
        for (int i = 0; i < m; i++) {
            int k = a0 + i;
            v[i] = g.fmt == 1 ? (double)(p[2 * k] | (p[2 * k + 1] << 8)) : (double)p[k];
            mean += v[i];
        }
        mean /= m;
        for (double& x : v) x -= mean;
    };
    std::vector<double> r0, rk;
    readRow(0, r0);
    double e0 = 0;
    for (double x : r0) e0 += x * x;
    const double full = g.fmt == 1 ? 65535.0 : 255.0;
    if (std::sqrt(e0 / m) < 0.04 * full) return false;
    double maxPos = 0, minNeg = 0;
    for (int f = 1; f < 8; f++) {
        readRow(f, rk);
        double ek = 0, dot = 0;
        for (int i = 0; i < m; i++) { ek += rk[i] * rk[i]; dot += r0[i] * rk[i]; }
        if (ek <= 0) continue;
        double c = dot / std::sqrt(e0 * ek);
        if (c > maxPos) maxPos = c;
        if (c < minNeg) minNeg = c;
    }
    return maxPos > 0.85 && minNeg < -0.75;
}

// Compared after a 1 us moving average, which also hides tape jitter on
// the multiburst packets.
bool looksLikeTestSignal(const std::vector<uint8_t>& probe, int probeN, const VbiGeometry& g, int line)
{
    const float usec = g.lineSamples / 63.556f;
    const int n = g.validSamples, box = std::max(1, (int)usec);
    int hits = 0, seen = 0;
    double diff = 0;
    std::vector<float> prev;
    for (int i = 0; i < probeN; i++) {
        const uint8_t* p = &probe[(size_t)i * g.frameBytes() + (size_t)line * g.lineBytes];
        std::vector<float> v(n), m(n, 0.0f);
        for (int k = 0; k < n; k++) v[k] = g.fmt == 1 ? (float)(p[2 * k] | (p[2 * k + 1] << 8)) : (float)p[k];
        std::vector<float> s(v);
        std::nth_element(s.begin(), s.begin() + n * 3 / 10, s.end());
        float lo = s[n * 3 / 10];
        std::nth_element(s.begin(), s.begin() + n * 98 / 100, s.end());
        float hi = s[n * 98 / 100];
        if (hi - lo < (g.fmt == 1 ? 65535.0f : 255.0f) * 0.15f) continue;
        seen++;
        float thr = lo + 0.6f * (hi - lo);
        int run = 0, best = 0;
        for (int k = 0; k < n; k++) { run = v[k] > thr ? run + 1 : 0; best = std::max(best, run); }
        hits += best > 4 * usec;
        double acc = 0;
        for (int k = 0; k < n; k++) acc += v[k] - (k >= box ? v[k - box] : 0.0f), m[k] = (float)(acc / box);
        if (!prev.empty()) {
            double d = 0;
            for (int k = box; k < n; k++) d += std::fabs(m[k] - prev[k]);
            diff += d / (n - box) / (hi - lo);
        }
        prev = m;
    }
    return seen * 2 >= probeN && seen > 1 && hits * 2 >= seen && diff / (seen - 1) < 0.08;
}

} // namespace

static const char* const kForceName[] = {
    "Automatic", "Nothing (skip the line)", "Captions / XDS / StarSight (32 x fH)", "Silent Radio (80 x fH)",
    "Nielsen AMOL I (64 x fH)", "Gemstar 2x / 1x", "TV-Inform fT1 (111 x fH)", "TV-Inform fT2 (222 x fH)",
    "5.7 Mbit/s, kind found automatically (NABTS / WST 525 / 2D)", "Teletext WST 625 (old engine)", "VITC time code", "Test signal (VITS)",
    "TV-Inform packets, Norpak (55 55 E7, 5.73 Mbit/s)", "TV-Inform fT3, RTR: file transfer (444 x fH, header FB AC)",
    "NABTS (5.7 Mbit/s, sync 55 55 E7)", "Teletext WST 525 (5.7 Mbit/s, sync 55 55 27)"};
static const char* const kForceKey[] = {"auto", "none", "cc", "sr", "amol", "gemstar", "tvi1", "tvi2", "fast", "wst", "vitc", "test", "norpak", "tvi3", "nabts", "wst525"};
static_assert(sizeof kForceName / sizeof *kForceName == (size_t)LineForce::Count, "a name for every LineForce");
static_assert(sizeof kForceKey / sizeof *kForceKey == (size_t)LineForce::Count, "a key for every LineForce");
const LineForce kLineForceMenu[(int)LineForce::Count] = {
    LineForce::Auto, LineForce::None, LineForce::Captions, LineForce::SilentRadio, LineForce::Amol, LineForce::Gemstar,
    LineForce::TviT1, LineForce::TviT2, LineForce::Fast, LineForce::Nabts, LineForce::Wst525, LineForce::Teletext625,
    LineForce::Vitc, LineForce::Test, LineForce::Norpak, LineForce::TviT3};
bool lineForceOffered(LineForce f, bool pal)
{
    // 625 lines: no Silent Radio; WST is the old engine's (Teletext625). 525 lines: no WST 625, no Norpak packets
    return pal ? f != LineForce::SilentRadio && f != LineForce::Wst525 : f != LineForce::Teletext625 && f != LineForce::Norpak;
}
const char* lineForceName(LineForce f) { return (int)f < (int)LineForce::Count ? kForceName[(int)f] : "?"; }
const char* lineForceKey(LineForce f) { return (int)f < (int)LineForce::Count ? kForceKey[(int)f] : "?"; }
LineForce lineForceFromKey(const std::string& k)
{
    for (int i = 0; i < (int)LineForce::Count; i++) if (k == kForceKey[i]) return (LineForce)i;
    return LineForce::Count;
}

// How convincingly a geometry fits: the best line's share of frames where a
// 608-style run-in (captions are on nearly every NTSC recording) is found.
static double formatScore(const std::string& path, VbiFormat f, Slicer& cpu, double* captions = nullptr)
{
    if (captions) *captions = 0;
    VbiFile vf;
    std::string err;
    if (!vf.open(path, err, f)) return -1;
    const VbiGeometry& g = vf.geom();
    const int n = (int)std::min<int64_t>(g.frames, 60);
    std::vector<uint8_t> buf, one;
    for (int i = 0; i < n; i++) {
        vf.read(g.frames * i / n, 1, one);
        buf.insert(buf.end(), one.begin(), one.end());
    }
    std::vector<SliceJob> jobs;
    for (int l = 0; l < g.linesPerFrame; l++) jobs.push_back({l, MODE_CC});
    std::vector<float> out;
    cpu.run(buf.data(), n, g, jobs, out, err);
    double best = 0;
    // a run-in alone is not enough: both bytes of a 608 pair have odd parity. Half lines of a 1440-sample capture read
    // as 720-sample lines turn Nielsen AMOL (64 x fH) into a caption-rate run-in (wcbs sample.vbi: em28xx 0.65 against
    // cx23885 0.38), but what follows is not 7 bits + parity
    auto oddPair = [](const float* o) {
        int ones[2] = {0, 0};
        for (int k = 0; k < 16; k++) ones[k / 8] += o[4 + k] > 0;
        return (ones[0] & 1) && (ones[1] & 1);
    };
    for (int l = 0; l < g.linesPerFrame && !g.pal; l++) { // 608 captions only exist in 525-line video
        int hits = 0;
        for (int i = 0; i < n; i++) {
            const float* o = &out[((size_t)i * jobs.size() + l) * kSliceOut];
            hits += detected(o, MODE_CC) && oddPair(o);
        }
        best = std::max(best, (double)hits / n);
    }
    if (captions) *captions = best;
    if (best >= 0.8) return best;
    // no clear captions (625-line captures have none): try teletext-rate
    // sync on the busiest lines
    std::vector<std::pair<double, int>> busy;
    for (int l = 0; l < g.linesPerFrame; l++) {
        int sig = 0;
        for (int i = 0; i < n; i++) {
            float info[4];
            fd_prepare(&buf[(size_t)i * g.frameBytes() + (size_t)l * g.lineBytes], g.fmt, g.validSamples, g.lineSamples,
                       info);
            sig += info[3] > 0;
        }
        busy.push_back({(double)sig, l});
    }
    std::sort(busy.rbegin(), busy.rend());
    for (size_t k = 0; k < busy.size() && k < 3; k++) {
        std::vector<const uint8_t*> ptr;
        for (int i = 0; i < n; i++) ptr.push_back(&buf[(size_t)i * g.frameBytes() + (size_t)busy[k].second * g.lineBytes]);
        FastCalib c = fdCalibrate(ptr, g, g.fastRate);
        best = std::max(best, c.syncRate);
    }
    return best;
}

// Packet streams, opened directly as in the original program: .t42 (625-line WST, 42 bytes per
// packet), .t34 (525-line WST, 34 bytes), .t33 (NABTS, 33 bytes after 55 55 E7).
static bool decodeStream(const std::string& path, const DecodeOptions& opt, DecodeResult& res, std::string& err)
{
    double t0 = now();
    res = DecodeResult{};
    res.path = path;
    auto note = [&](const std::string& m) {
        res.log.push_back(m);
        if (opt.log) opt.log(m);
    };
    Bytes st;
    try { st = read_file(path); } catch (std::exception& e) { err = e.what(); return false; }
    LineInfo li;
    li.mode = MODE_TEST + 1;
    li.detectRate = 1;
    if (ends_with_i(path, ".t33")) {
        res.slicerName = "NABTS packet stream (.t33)";
        res.nabtsT33 = st;
        if (opt.progress) opt.progress(0, "Reading the NABTS records (CEA-516, NAPLPS)");
        res.nabtsRecords = nabts::read_packets(res.nabtsT33, res.nabtsSummary);
        nabts::interpret(res.nabtsRecords, 256, 200);
        int pages = 0;
        for (auto& r : res.nabtsRecords) pages += r.page != nullptr;
        note(fmt("NABTS: %zu packets, %zu records, %d pages", st.size() / 33, res.nabtsRecords.size(), pages));
        li.kind = "NABTS";
    } else {
        bool is525 = ends_with_i(path, ".t34");
        res.geom.pal = !is525;
        res.slicerName = is525 ? "525-line teletext stream (.t34)" : "625-line teletext stream (.t42)";
        if (opt.progress) opt.progress(0, "Building the teletext pages");
        if (!ttBuild(st, is525, ttPagesDir(path), path, res.teletext, note, err)) {
            // A clock, audio or IDL stream is valid without a single display page.
            bool idl=false;
            if (is525) {   // or data that is not for a screen alone
                try { idl = !wstDataOf(path).empty(); } catch (const std::exception&) {}
                if (!idl) return false;
            } else if (st.size()%42 || st.empty()) return false;
            for(size_t i=0; !is525 && i+42<=st.size(); i+=42)
                if (st[i+1]==0xEA && (st[i]==0x15 || st[i]==0x64 || st[i]==0xA1 || st[i]==0x9B || st[i]==0x8C || st[i]==0xD0)) { idl=true; break; }
            if (!idl) return false;
            note("Data-only teletext stream: no display pages");
            err.clear();
            res.teletext = TtResult{};
        }
        res.teletext.system = is525 ? "525-line WST (.t34)" : "625-line WST (.t42)";
        note("teletext: " + std::to_string(res.teletext.pages) + " pages, " + std::to_string(res.teletext.subpages) + " versions");
        li.kind = "Teletext stream";
    }
    res.lines.push_back(li);
    res.totalSeconds = now() - t0;
    return true;
}

// DVB recording: teletext packets from the transport stream, then pages
static bool decodeTs(const std::string& path, const DecodeOptions& opt, DecodeResult& res, std::string& err)
{
    double t0 = now();
    res = DecodeResult{};
    res.path = path;
    res.geom.pal = true;
    res.slicerName = "DVB transport stream";
    auto note = [&](const std::string& m) {
        res.log.push_back(m);
        if (opt.log) opt.log(m);
    };
    // everything the stream says about itself: in the report and in <recording>_vbi/dvb_info.txt
    if (opt.progress) opt.progress(0, "Reading the tables of the transport stream (channels, streams, programmes)");
    try {
        auto info = ts_info(path);
        std::string txt = "DVB transport stream: " + path + "\n\n";
        for (auto& l : info) { note("DVB: " + l); txt += l + "\n"; }
        res.dvbInfo = info;
        std::string dir = legacyReportDir(opt.sourcePath.empty() ? path : opt.sourcePath);
        make_dirs(dir);
        write_text(path_join(dir, "dvb_info.txt"), txt);
        // the DVB subtitles: pictures in <recording>_vbi/dvb_subtitles, with index.txt (when each was shown)
        std::map<int, std::string> langs;
        for (auto& l : info) {
            size_t k = l.find("DVB subtitles (EN 300 743)"), q = l.find("PID 0x");
            if (k == std::string::npos || q == std::string::npos) continue;
            int pid = (int)strtol(l.c_str() + q + 6, nullptr, 16);
            std::string rest = l.substr(k, l.find(';', k) - k), lang;
            size_t c = rest.rfind(", ");
            if (c != std::string::npos && rest.size() - c - 2 == 3) lang = rest.substr(c + 2);
            if (!lang.empty()) langs[pid] = lang;
        }
        if (!langs.empty()) {
            if (opt.progress) opt.progress(0, "DVB subtitles: drawing their pictures");
            std::string sd = path_join(dir, "dvb_subtitles");
            auto idx = ts_subtitles(path, sd, langs);
            std::string it;
            for (auto& l : idx) it += l + "\n";
            if (!idx.empty()) write_text(path_join(sd, "index.txt"), it);
            note(fmt("DVB subtitles: %zu pictures written to ", idx.size()) + sd);
        }
    } catch (std::exception& e) { note(std::string("DVB tables not read: ") + e.what()); }
    if (opt.progress) opt.progress(0, "Reading VBI / teletext from the transport stream");
    Progress pr;
    pr.on_progress = [&](long long a, long long b, const std::string&) { if (opt.progress && b) opt.progress((double)a / b, "Reading VBI / teletext from the transport stream"); };
    DvbVbiData vbi;
    try {
        vbi = ts_vbi_extract(path, pr);
    } catch (std::exception& e) {
        err = e.what();
        return false;
    }
    const auto& pk = vbi.teletext;
    note("DVB teletext (EN 300 472 / EN 301 775): " + std::to_string(pk.size()) + " packets" +
         (vbi.invTeletext ? fmt(" (incl. %lld inverted 0xC0)", (long long)vbi.invTeletext) : ""));
    // EN 301 775: VPS (0xC3)
    if (vbi.vps.size() >= 3) {
        std::vector<VpsReading> vr;
        vr.reserve(vbi.vps.size());
        for (const auto& p : vbi.vps) {
            VpsReading x; x.frame = p.frame;
            memcpy(x.b, p.b, 13);
            vr.push_back(x);
        }
        VpsFile vf = vpsAnalyse(vr, std::max<int64_t>(vbi.pesFrames, (int64_t)vr.size()), 25.0, 16, 1);
        res.vpsReport.clear();
        res.vpsReport.push_back(vf.head);
        for (auto& l : vf.report) res.vpsReport.push_back(l);
        note("DVB VBI VPS (EN 301 775 0xC3): " + vf.head);
    }
    // EN 301 775: WSS 625 (0xC4)
    if (!vbi.wss625.empty()) {
        std::map<int, int> wc;
        for (auto& kv : vbi.wss625) wc[kv.second]++;
        int bestBits = 0, bestN = 0;
        for (auto& kv : wc) if (kv.second > bestN) { bestN = kv.second; bestBits = kv.first; }
        std::string wt = wssText(bestBits);
        res.dvbInfo.push_back(fmt("DVB VBI WSS (EN 301 775 0xC4): %s (%zu frames)", wt.c_str(), vbi.wss625.size()));
        note("DVB VBI WSS (0xC4): " + wt);
    }
    // EN 301 775: Closed Captions (0xC5)
    if (vbi.ccField1.size() >= 4) {
        res.captions.push_back("--- DVB VBI field 1: captions (0xC5) ---");
        ccDecodeCaptions(vbi.ccField1, res.captions, 1, &vbi.ccFrame1, &res.captionCues, &res.ccScreens, &res.triggers);
        LineInfo ci; ci.lineNo = 21; ci.field = 1; ci.mode = MODE_CC; ci.detectRate = 1; ci.kind = "Captions";
        res.lines.push_back(ci);
        note(fmt("DVB VBI Closed Captions F1 (0xC5): %zu pairs", vbi.ccFrame1.size()));
    }
    if (vbi.ccField2.size() >= 4) {
        res.xds.push_back("--- DVB VBI field 2: XDS (0xC5) ---");
        ccDecodeXds(vbi.ccField2, res.xds);
        ccDecodeCaptions(vbi.ccField2, res.captions, 3, &vbi.ccFrame2, &res.captionCues, &res.ccScreens, &res.triggers);
        LineInfo xi; xi.lineNo = 21; xi.field = 2; xi.mode = MODE_CC; xi.detectRate = 1; xi.kind = "XDS / CC3";
        res.lines.push_back(xi);
        note(fmt("DVB VBI Closed Captions / XDS F2 (0xC5): %zu pairs", vbi.ccFrame2.size()));
    }
    if (pk.empty()) {   // no teletext: the stream's tables / EN 301 775 VBI are still the result
        note("no DVB teletext in this transport stream");
        res.totalSeconds = now() - t0;
        return true;
    }
    Bytes st;
    for (auto& p : pk) st.insert(st.end(), p.begin(), p.end());
    if (opt.progress) opt.progress(1, "Building the teletext pages");
    if (!ttBuild(st, false, ttPagesDir(path), path, res.teletext, note, err)) return false;
    LineInfo li;
    li.kind = "DVB teletext";
    li.mode = MODE_TEST + 1;
    li.detectRate = 1;
    res.lines.push_back(li);
    note("teletext: " + std::to_string(res.teletext.pages) + " pages, " + std::to_string(res.teletext.subpages) + " versions");
    res.totalSeconds = now() - t0;
    return true;
}

// 625-line recordings: the engine of the original Teletext Rescue reads them as it always did
// (WST PAL teletext with its tape decoder, VPS, WSS, Nagravision/Syster, SECAM identification,
// test signals) and keeps its results in "<recording>_vbi". Its line map fills the lines ours left.
static bool runLegacy(DecodeResult& res, const DecodeOptions& opt, const std::string& path,
                      const std::function<void(const std::string&)>& note, std::string& err)
{
    std::string src = opt.sourcePath.empty() ? path : opt.sourcePath;
    if (opt.progress) opt.progress(0, "625 lines: teletext, VPS, Syster (Teletext Rescue engine)");
    LegacyReport L;
    std::string e;
    // lines set by hand: teletext / 55 55 E7 packets go to the old engine, all others are not its lines
    std::map<int, std::string> force;
    for (auto& kv : opt.lineForce)
        if (kv.second != LineForce::Auto)
            force[kv.first] = kv.second == LineForce::Teletext625 || kv.second == LineForce::Wst525 ? "WST PAL teletext"
                            : (kv.second == LineForce::Fast || kv.second == LineForce::Nabts || kv.second == LineForce::Norpak) ? "NABTS" : "empty";
    for (auto& li : res.lines)
        if (li.kind == "TV-Inform D8" || li.kind.rfind("Time code (",0) == 0) force.emplace(li.index,"empty");
    // weak teletext lines: euronews 1996 lines 8 / 321 mostly blanked (the first 120 samples at the blanking level), a
    // whole packet in 7% of the frames. The old engine finds too little teletext clock there and leaves them, so rows
    // 2, 5, 8 ... of page 100 (sent on line 8 only) were missing, while the live decoder, slicing every line, had 2-5
    // copies of each. Found by their packets (Hamming MRAG + 37 of 40 bytes of odd parity) and given to it as teletext
    if (res.geom.pal) {
        VbiFile cf;
        std::string cerr;
        if (cf.open(path, cerr, res.geom.format)) {
            const VbiGeometry& cg = cf.geom();
            const int pn = (int)std::min<int64_t>(cg.frames, 60);
            std::vector<uint8_t> pr((size_t)std::max(pn, 0) * cg.frameBytes()), one;
            for (int i = 0; i < pn; i++) {
                cf.read(cg.frames * i / pn, 1, one);
                if (one.size() >= (size_t)cg.frameBytes()) std::copy(one.begin(), one.begin() + cg.frameBytes(), pr.begin() + (size_t)i * cg.frameBytes());
            }
            for (int l = 0; pn >= 20 && l < cg.linesPerFrame; l++) {
                if (opt.lineForce.count(l)) continue;
                bool used = false;   // a line one of our decoders reads (a test signal line is not one)
                for (auto& li : res.lines) used |= li.index == l && li.mode != MODE_TEST;
                if (used) continue;
                int runIn = 0;
                const int h = wstPayloadTestLine(pr.data(), pn, (size_t)cg.frameBytes(), (size_t)l * cg.lineBytes, cg.fmt, cg.validSamples,
                                                 cg.lineSamples * (float)cg.lineRate, runIn);
                if (getenv("TR_DEBUG")) fprintf(stderr, "payload test: stored line %d: %d of %d frames, %d with the run-in\n", l, h, pn, runIn);
                if (h * 20 >= pn && runIn * 5 < pn) {   // 5% of the frames at least; a line with more the old engine takes itself
                    force[l] = "WST PAL teletext";
                    int ln, fl;
                    lineOf(cg, l, ln, fl);
                    note(fmt("  line %d field %d: teletext packets without the run-in (%d of %d frames): read as teletext", ln, fl, h, pn));
                }
            }
        }
    }
    if (!legacyRun(src, opt.again || !force.empty(), [&](const std::string& s) { if (opt.progress) opt.progress(0, s); },
                   [&](const std::string& s) { note("  " + s); }, opt.cancel, L, e, force, opt.gpu, res.geom.format)) {
        if (opt.cancel && *opt.cancel) { err = "cancelled"; return false; }
        note("Teletext Rescue engine: " + e);
        return true;
    }
    const VbiGeometry& g = res.geom;
    int per = g.linesPerFrame / 2;
    // Norpak packets (55 55 E7, 5.73 Mbit/s) on GOST lines 7-9 / 320-322: our fТ2 slicer also passes
    // them (pilot test), so where the old engine reads such packets, every fТ2 guess on these lines
    // is the same packet signal (ORT 2002: lines 7 and 321 too)
    auto gostPk = [](int tv) { return (tv >= 7 && tv <= 9) || (tv >= 320 && tv <= 322); };
    // 625 lines: 55 55 E7 packets on any line are ТВ-информ with Norpak equipment (ORT 2001, sample.vbi:
    // lines 17-19 / 331-333); NABTS itself never ran on 625-line TV
    bool norpak = false;
    std::set<int> pkLines;
    for (auto& l : L.lines)
        if (l.kind == "NABTS") { norpak = true; pkLines.insert(l.tvLine); }
    if (norpak)
        for (size_t i = 0; i < res.lines.size();) {
            LineInfo& li = res.lines[i];
            int tv = li.field == 2 ? li.lineNo + 313 : li.lineNo;
            if (li.mode == MODE_TVINFORM && li.tviRate == 1 && (gostPk(tv) || pkLines.count(tv))) {
                int ln = li.lineNo, fl = li.field;
                res.tvinform.erase(std::remove_if(res.tvinform.begin(), res.tvinform.end(), [&](const TviStream& t) {
                                       return !t.words.empty() && t.words[0].lineNo == ln && t.words[0].field == fl;
                                   }), res.tvinform.end());
                li.mode = MODE_TEST + 1;
                li.kind = "TV-Inform packets (Norpak, 55 55 E7)";
                note(fmt("line %d field %d: Norpak packets at 5.73 Mbit/s (not fТ2)", ln, fl));
            }
            i++;
        }
    for (auto& l : L.lines) {
        if (l.kind == "empty" || l.kind.empty()) continue;
        // a service the old engine names for sure (teletext, VPS, WSS, Syster ...) beats our
        // ТВ-информ guess: NRZ teletext sliced at fТ2 also passes the pilot test (1.vbi, NTV)
        // The old engine does not know ТВ-информ and calls its lines "NABTS" or "datacast"
        // (ORT 1999/2002), so those never win. Teletext only beats an fТ2 line it reads more
        // surely than we do (fТ1 lines are too slow to be mistaken); WSS, Syster always win. "VPS" is only
        // the old engine's 5 MHz clock guess on line 16: an fТ2 line we slice in most frames stays ТВ-информ
        // (ORT 2001, sample.vbi line 16: 85%, no VPS start code; NTV+ VPS line: 32%)
        bool wst = l.kind.find("WST") != std::string::npos;
        bool vps = l.kind.rfind("VPS", 0) == 0;
        bool fixedSvc = vps || l.kind.rfind("WSS", 0) == 0 || l.kind.find("Syster") != std::string::npos;
        if (wst || fixedSvc)
            for (size_t i = 0; i < res.lines.size(); i++)
                if (res.lines[i].index == l.row && res.lines[i].mode == MODE_TVINFORM &&
                    ((fixedSvc && !(vps && res.lines[i].detectRate >= 0.75)) || (wst && res.lines[i].tviRate == 1 && l.signal >= res.lines[i].detectRate))) {
                    int ln = res.lines[i].lineNo, fl = res.lines[i].field;
                    res.tvinform.erase(std::remove_if(res.tvinform.begin(), res.tvinform.end(), [&](const TviStream& t) {
                                           return !t.words.empty() && t.words[0].lineNo == ln && t.words[0].field == fl;
                                       }), res.tvinform.end());
                    res.lines.erase(res.lines.begin() + i);
                    note(fmt("line %d field %d: %s (not ТВ-информ)", ln, fl, l.kind.c_str()));
                    break;
                }
        bool have = false;
        for (auto& li : res.lines) have |= li.index == l.row;
        if (have) continue;
        // numbered from the field sync: the old engine's guesses on sync and picture lines (test signal,
        // "interference", "data at ...": the broad and equalising pulses) are dropped
        if (tvNotVbi(g, l.row) && (l.kind.rfind("test signal", 0) == 0 || l.kind.rfind("interference", 0) == 0 || l.kind.rfind("data at", 0) == 0)) continue;
        LineInfo li;
        li.index = l.row;
        li.field = l.tvLine > 313 ? 2 : 1;
        li.lineNo = l.tvLine > 313 ? l.tvLine - 313 : l.tvLine;
        li.mode = MODE_TEST + 1;   // shown, decoded by the old engine
        li.detectRate = l.signal;
        li.kind = l.kind;
        if (li.kind.rfind("test signal", 0) == 0) { li.mode = MODE_TEST; li.kind = "Test signal (VITS)"; }
        // 625 lines: 55 55 E7 packets (NABTS packet format) are ТВ-информ (lines 7-9 / 320-322, ORT 2001 17-19 / 331-333),
        // sent with Norpak equipment (GOST R 50822-95 lines; NABTS as a teletext service was never
        // used on Russian TV): ORT 1999 test transmission, ORT 2002 beacon
        if (li.kind.find("NABTS") != std::string::npos ||
            ((li.kind.find("Didon") != std::string::npos || li.kind.find("TV-Inform") != std::string::npos) && gostPk(l.tvLine)))
            li.kind = "TV-Inform packets (Norpak, 55 55 E7)";
        (void)per;
        res.lines.push_back(li);
    }
    std::sort(res.lines.begin(), res.lines.end(), [](const LineInfo& a, const LineInfo& b) { return a.index < b.index; });
    for (auto& r : L.results) {
        if (r.kind == "t33" && g.pal)
            for (auto& li : res.lines)
                if (li.kind.rfind("TV-Inform packets", 0) == 0 || norpak) {
                    r.service = "TV-Inform packets (" + std::string("\xD0\xA2\xD0\x92-\xD0\xB8\xD0\xBD\xD1\x84\xD0\xBE\xD1\x80\xD0\xBC") + ", .t33)";
                    // Norpak product code, beacon, test transmission
                    note("TV-Inform packets: correcting errors (Norpak FEC) and reading the data stream");
                    TviNorpak tn;
                    if (tviNorpakDecode(r.path, L.dir, tn)) {
                        TviStream ts;
                        ts.rate = -1; ts.nbits = 0;
                        ts.report = tn.report;
                        for (auto& f : tn.files)
                            if (!f.path.empty()) ts.files.push_back(f.path);
                        ts.fileInfo = tn.files;
                        ts.beacons = tn.beacons;
                        res.tvinform.erase(std::remove_if(res.tvinform.begin(), res.tvinform.end(), [](const TviStream& t) { return t.rate < 0; }), res.tvinform.end());
                        res.tvinform.push_back(std::move(ts));
                        r.note = fmt("%lld bundles corrected", (long long)tn.bundlesOk) + (tn.testPackets ? fmt(", %lld test-pattern packets", (long long)tn.testPackets) : "");
                    }
                    break;
                }
        if (r.kind == "teletext_project") {
            res.teletext.project = r.path;
            res.teletext.system = "625-line WST";
            Project P;
            if (P.open(r.path)) res.teletext.level = P.detected_level();
        }
    }
    note("results folder: " + L.dir);
    res.legacy = std::move(L);
    return true;
}

// em28xx-pal (720 samples x 36) and cx23885-pal (1440 x 36) differ only in the length of the line, and the files of
// one divide into frames of the other (ut1-1p1.vbi went to em28xx-pal). Where two rows are halves of one line the
// change across their border goes with the changes beside it (27 MHz is far more than the signal needs): correlation
// 0.99-1.00 on six recordings. Where they are two lines it has nothing to do with them: -0.76 to 0.16 on the same six
// with every line halved. The size of the jump tells nothing, most lines begin and end at the same level
static bool halvesOfOneLine(const std::string& path)
{
    VbiFile f;
    std::string err;
    if (!f.open(path, err, VbiFormat::Cx23885Pal)) return false;
    const VbiGeometry& g = f.geom();
    if (g.fmt != 0 || g.lineBytes != 1440 || g.frames < 50 || f.size() % g.fileFrameBytes()) return false;
    std::vector<uint8_t> buf;
    double both = 0, across = 0, beside = 0;
    int lines = 0;
    for (int i = 0; i < 100; i++) {
        if (f.read(g.frames * i / 100, 1, buf) < 1) continue;
        for (int l = 0; l < g.linesPerFrame; l++) {
            const uint8_t* p = buf.data() + (size_t)l * g.lineBytes;
            // only where something goes on around the border: 12 samples on both sides, each side by itself
            auto activity = [&](int a) {
                double m = 0, v = 0;
                for (int k = a; k < a + 12; k++) m += p[k] / 12.0;
                for (int k = a; k < a + 12; k++) v += (p[k] - m) * (p[k] - m) / 12;
                return v;
            };
            if (activity(708) < 60 || activity(720) < 60) continue;
            lines++;
            const double d = p[720] - p[719], e = (p[719] - p[718] + p[721] - p[720]) / 2.0;
            both += d * e;
            across += d * d;
            beside += e * e;
        }
    }
    return lines >= 100 && across > 0 && beside > 0 && both > 0.8 * std::sqrt(across * beside);
}

// A 720-sample NTSC interpretation can score highly on filtered WST.
// Verify continuity at sample 720, then require the active/blank pattern
// to repeat at 18 lines and not at the competing 12, 16, 19 or 20.
bool confirmedPal18(const std::string& path)
{
    if (!halvesOfOneLine(path)) return false;
    VbiFile f;
    std::string err;
    if (!f.open(path, err, VbiFormat::Cx23885Pal)) return false;
    std::vector<uint8_t> data;
    if (f.read(0, 40, data) != 40) return false;
    int active[18] = {};
    for (int l = 0; l < 80 * 18; ++l) {
        const auto p = data.data() + l * 1440;
        int lo = 255, hi = 0;
        for (int i = 0; i < 1440; i += 16) {
            lo = std::min<int>(lo, p[i]);
            hi = std::max<int>(hi, p[i]);
        }
        if (hi - lo > 45) ++active[l % 18];
    }
    int quiet = 0, busy = 0;
    for (int n : active) { quiet += n <= 4; busy += n >= 76; }
    if (quiet < 2 || busy < 3) return false;
    for (int period : {12, 16, 19, 20}) {
        int changes = 0;
        for (int i = 0; i < 18; ++i)
            changes += std::abs(active[i] - active[(i + period) % 18]) >= 72;
        if (changes < 2) return false;
    }
    return true;
}

// 27 MHz captures of our own live window (SAA7231 / SAA713x, 1440 samples): the old engine resamples
// them to the bt8x8 layout and may read no teletext at all, while the live decoder (run-in by
// correlation, then the channel-fitting MLSE at the place it found) reads the same lines well
// (capture_2026-10-15_003002: 0 pages vs 135). So when the lines carry WST and no pages came,
// the recording goes through the live decoder and its .t42 makes the pages.
static void liveTeletext(DecodeResult& res, const DecodeOptions& opt, const std::string& path,
                         const std::function<void(const std::string&)>& note)
{
    const VbiGeometry& g = res.geom;
    if (g.lineSamples * g.lineRate < 26e6 || g.lineSamples * g.lineRate > 28e6) return;
    std::vector<bool> allowed(g.linesPerFrame, true);
    bool anyAllowed = false;
    for (int l = 0; l < g.linesPerFrame; l++) {
        auto it = opt.lineForce.find(l);
        if (it != opt.lineForce.end() && it->second != LineForce::Auto && it->second != LineForce::Teletext625 && it->second != LineForce::Wst525)
            allowed[l] = false;
        anyAllowed |= allowed[l];
    }
    if (!anyAllowed) return;
    int wst = 0;
    for (auto& li : res.lines) wst += li.kind.find("WST") != std::string::npos;
    if (!wst && res.teletext.pages > 0) return;
    if (!wst) {   // the engine knew no line at all (ntv111.vbi: "Unknown recording format"): a quick look the live way
        int64_t fb0 = g.fileFrameBytes();
        FILE* f0 = _wfopen(widen(path).c_str(), L"rb");
        int64_t n0 = 0;
        if (f0 && fb0 > 0) { _fseeki64(f0, 0, SEEK_END); n0 = _ftelli64(f0) / fb0; }
        if (f0) fclose(f0);
        LiveReadStats q;
        liveReadTeletext(path, g, std::min<int64_t>(n0, 1500), false, {}, opt.cancel, q, std::max<int64_t>(0, n0 / 2 - 750), &allowed);
        if (q.packets < 200) return;
    }
    // rows 1-24 that came at least twice exactly the same (address and text), of all different rows: the old
    // engine's tape decoder re-decides every byte among the code words, so its stream has a valid address
    // even on noise - repeats tell the rows read from the noise
    auto confirmed = [](const Bytes& s, size_t& different) {
        std::map<std::string, int> seen;
        for (size_t i = 0; i + 42 <= s.size(); i += 42) {
            int a = ham::dec[s[i]], b = ham::dec[s[i + 1]];
            if (a < 0 || b < 0) continue;
            int row = (a >> 3) | (b << 1);
            if (row >= 1 && row <= 24) seen[std::string((const char*)&s[i], 42)]++;
        }
        size_t n = 0;
        for (auto& kv : seen) n += kv.second >= 2;
        different = seen.size();
        return n;
    };
    // a tape the tape decoder reads badly (tvinfoorm.vbi: 876 confirmed rows in 207 773 different ones; the
    // live way 2 982 in 12 680): the live way is tried as well and the stream with more confirmed rows kept
    // A clean broadcast (not a tape) the old engine also reads well, yet not as the live decoder does: lines its probe
    // did not know, page numbers misread the same way every time (neww\1, 2026-11-29: RTL 605 of 605 pages with rows
    // missing against 45 live; n-tv without pages 259, 359 ...). How much of a stream repeats, and how much of its text
    // is of good parity, tells such a recording from a tape (off the air 94-96% of the rows clean and 89-98% repeated,
    // the tapes 1tv 85% / 80% and rainbow 49% / 60% - those keep the rule below)
    struct Rows { size_t rows = 0, clean = 0, repeated = 0; };
    auto rowsOf = [](const Bytes& s) {
        Rows q;
        std::map<std::string, size_t> seen;
        for (size_t i = 0; i + 42 <= s.size(); i += 42) {
            int a = ham::dec[s[i]], b = ham::dec[s[i + 1]];
            if (a < 0 || b < 0) continue;
            int row = (a >> 3) | (b << 1);
            if (row < 1 || row > 24) continue;
            q.rows++;
            bool ok = true;
            for (int k = 2; k < 42 && ok; k++) ok = __builtin_popcount(s[i + k]) & 1;
            q.clean += ok;
            seen[std::string((const char*)&s[i], 42)]++;
        }
        for (auto& kv : seen) if (kv.second >= 2) q.repeated += kv.second;
        return q;
    };
    size_t oldConf = 0;
    Rows oldRows;
    bool cleanStream = false;
    if (!res.teletext.project.empty()) {
        Bytes os;
        try { os = read_file(path_join(res.teletext.project, "stream.t42")); } catch (...) {}
        size_t diff = 0;
        oldConf = confirmed(os, diff);
        oldRows = rowsOf(os);
        if (diff == 0 && res.teletext.pages > 0) return;   // no stream to compare with: keep the pages
        cleanStream = diff && oldConf >= 0.2 * diff;
    }
    int64_t fb = g.fileFrameBytes();
    FILE* fi = _wfopen(widen(path).c_str(), L"rb");
    if (!fi || fb <= 0) { if (fi) fclose(fi); return; }
    _fseeki64(fi, 0, SEEK_END);
    int64_t n = _ftelli64(fi) / fb;
    fclose(fi);
    if (opt.maxFrames > 0) n = std::min<int64_t>(n, opt.maxFrames);
    if (cleanStream) {   // a quick look at the middle: only a clean broadcast is read the live way as well
        LiveReadStats q;
        int64_t m = std::min<int64_t>(n, 500);
        Rows r = rowsOf(liveReadTeletext(path, g, m, opt.gpu, {}, opt.cancel, q, (n - m) / 2, &allowed));
        if (r.rows < 500 || r.clean < 0.9 * r.rows) return;
    }
    std::string dir = path_join(legacyReportDir(opt.sourcePath.empty() ? path : opt.sourcePath), "teletext");
    make_dirs(dir);
    // in batches on the device chosen (graphics card / processor), not frame by frame on the processor
    LiveReadStats rs;
    Bytes st = liveReadTeletext(path, g, n, opt.gpu, opt.progress, opt.cancel, rs, 0, &allowed);
    {
        std::string ls;
        for (int l : rs.lines) ls += (ls.empty() ? "" : ", ") + std::to_string(lineNoOf(g, l)) + (fieldOf(g, l) == 2 ? "/f2" : "");
        note("teletext: lines " + (ls.empty() ? std::string("-") : ls) + ", " + std::to_string(rs.packets) + " packets (" +
             std::to_string(rs.mended) + " headers with a mended address), read on " + (rs.onGpu ? "the graphics card" : "the processor"));
    }
    try { write_file(path_join(dir, "live.t42"), st); } catch (...) {}
    if (st.size() < 42 * 50) return;
    // a channel no linear model fits (nlteletext.h): teletext is there, but few rows are clean and most headers have
    // no page number (ut1-1p1.vbi: 9% of the rows clean, 152 of 158 headers without a number, 3 pages). Nearly no
    // pages so far, so nothing is lost; the result is taken only when it stands its own checks
    bool bent = false;
    if (res.teletext.pages < 20) {
        Rows q = rowsOf(st);
        size_t heads = 0, lost = 0;
        for (size_t i = 0; i + 42 <= st.size(); i += 42) {
            int a = ham::dec[st[i]], b = ham::dec[st[i + 1]];
            if (a < 0 || b < 0 || ((a >> 3) | (b << 1)) != 0) continue;
            heads++;
            for (int k = 2; k < 10; k++) if (ham::dec[st[i + k]] < 0) { lost++; break; }
        }
        if (q.rows >= 500 && q.clean < 0.3 * q.rows && heads >= 20 && lost > 0.5 * heads) {
            note(fmt("teletext: %zu of %zu rows without a parity error, %zu of %zu headers without a page number - trying the reader for a bent channel",
                     q.clean, q.rows, lost, heads));
            NlStats ns;
            Bytes nb = nlReadTeletext(path, g, n, rs.lines, rs.starts, opt.threads, opt.progress, note, opt.cancel, ns);
            if (ns.cancelled) return;
            note(fmt("teletext, bent channel: %d lines of %lld frames%s, %d of them were read a bit off; %d headers, %d transmissions of %d contents, "
                     "page number trusted for %d (%d pages); both halves of the copies agree on the number for %d of %d; %d rows filled from other copies, %d lines left out",
                     ns.lines, (long long)ns.frames, ns.frames < n ? " (the first part of the recording only)" : "", ns.reseated, ns.headers, ns.blocks,
                     ns.groups, ns.numbered, ns.pages, ns.halvesAgree, ns.halvesTried, ns.filled, ns.dropped));
            bent = !nb.empty() && ns.pages > 2 * res.teletext.pages && nlConvincing(ns);
            if (bent) {
                st = std::move(nb);
                try { write_file(path_join(dir, "restored.t42"), st); } catch (...) {}
                note("teletext: the pages are built from these packets (restored.t42). Letters and digits may still be wrong: "
                     "the parity is forced, so errors are not marked; subcodes and control bits are not read");
                res.teletext = TtResult();
            } else
                note("teletext, bent channel: not convincing, not used");
        }
    }
    if (!bent && !res.teletext.project.empty()) {
        size_t diff = 0, liveConf = confirmed(st, diff);
        note("teletext: rows that came twice the same - tape decoder " + std::to_string(oldConf) + ", read the live way " + std::to_string(liveConf));
        if (cleanStream) {
            Rows r = rowsOf(st);
            note("teletext: a clean broadcast; rows repeated exactly - tape decoder " + std::to_string(oldRows.repeated) + " of " + std::to_string(oldRows.rows) +
                 ", read the live way " + std::to_string(r.repeated) + " of " + std::to_string(r.rows));
            // as much read both ways: the live pages, they have fewer rows missing and mixed (024047: 47 pages with
            // rows missing against 87; 180424: 195 with rows of two transmissions against 993). The number of different
            // repeated rows does not decide here: the old engine had more of them on 180424 and 232625, and worse pages
            bool better = r.clean >= 0.9 * r.rows && r.repeated >= 0.85 * r.rows && r.repeated >= 0.98 * oldRows.repeated;
            if (!better) { note("teletext: the tape decoder's pages are kept"); return; }
        } else if (liveConf < 1.2 * oldConf) { note("teletext: the tape decoder's pages are kept"); return; }
        note("teletext: the pages are built from the packets read the live way");
        res.teletext = TtResult();
    }
    std::string terr;
    if (ttBuild(st, false, dir, path, res.teletext, note, terr)) {
        res.teletext.system = "625-line WST";
        note("teletext: " + std::to_string(res.teletext.pages) + " pages, " + std::to_string(res.teletext.subpages) + " versions (live decoder)");
    } else
        note("teletext: no pages (" + terr + ")");
}

// the original program's engine guesses only Latin or Russian: Polish, Czech, Turkish ... pages are guessed again
template <class Note> static void recheckCharset(DecodeResult& res, Note& note)
{
    try {
        std::string cs = ttRecheckCharset(res.teletext.project);
        if (cs.empty()) return;
        std::string name = cs;
        for (auto& cn : CHARSET_NAMES) if (cn.first == cs) name = cn.second;
        note("teletext: character set " + name + " (guessed again from the words of the pages)");
    } catch (...) {}
}

static void saveAnalysis(DecodeResult& res, const DecodeOptions& opt, const std::string& path)
{
    try {
        std::string dir = legacyReportDir(opt.sourcePath.empty() ? path : opt.sourcePath);
        make_dirs(dir);
        double labStart=now();
        analyzeLab(res,opt,path_join(dir,"lab_data"));
        res.totalSeconds+=now()-labStart;
        if(opt.cancel && *opt.cancel) return;
        if (opt.maxFrames <= 0) saveResults(opt.sourcePath.empty() ? path : opt.sourcePath, res);   // a part of the recording is no result to keep
    } catch (...) {}
}

// VPS (625 lines, line 16 of field 1): the line is found by its start code in the probe frames (any stored line:
// a tape or a processor may move it by one), then read in every frame of the recording - first as everywhere
// (vpsRead), the frames that fails by the more tolerant reading of a line known to be VPS. What all the frames
// tell together (network, the station's text in byte 4, label, sound, every byte, changes, gaps) is the report.
// Returns the stored line, -1 = no VPS.
// Other lines in the VPS format (Eurosport 20.01.98: lines 7 / 320 date and clock, 8 / 321 " EUROSPORT " - the
// satellite uplink's own lines, taken for ТВ-информ before) are read in the same pass: extra = (stored line, what it carries)
struct VpsExtra { int row = -1; VpsDataFile data; double rate = 0; };
static int vpsPass(VbiFile& vf, const VbiGeometry& g, int64_t frames, const std::vector<uint8_t>& probe, int probeN, const DecodeOptions& opt,
                   VpsFile& out, double& rate, std::vector<VpsExtra>& extra)
{
    const int n = g.validSamples;
    const double fs = g.lineSamples * g.lineRate;
    std::vector<float> y(n);
    auto load = [&](const uint8_t* p) { for (int i = 0; i < n; i++) y[i] = g.fmt == 1 ? (p[2 * i] | (p[2 * i + 1] << 8)) / 256.0f : (float)p[i]; };
    int row = -1, best = 0;
    uint8_t b[13];
    std::vector<int> hitsOf(g.linesPerFrame, 0);
    std::vector<int> labelOk(g.linesPerFrame, 0);   // probe readings that are a VPS label (a CNI of the register)
    for (int l = 0; l < g.linesPerFrame; l++) {
        auto it = opt.lineForce.find(l);
        if (it != opt.lineForce.end() && it->second != LineForce::Auto) continue;   // set by hand to another signal
        int hits = 0;
        for (int i = 0; i < probeN; i++) {
            load(probe.data() + (size_t)i * g.frameBytes() + (size_t)l * g.lineBytes);
            if (vpsRead(y.data(), n, fs, b)) { hits++; labelOk[l] += !vpsCniName(vpsLabel(b).cni).empty(); }
            if (i == 79 && hits == 0 && probeN > 100) break;   // nothing in 80 probe frames: not this line
        }
        hitsOf[l] = hits;
    }
    // the VPS line: read most often - of lines read about as often, one whose label names a network of the
    // register, then the one nearest line 16 of its field
    {
        double bs = -1;
        for (int l = 0; l < g.linesPerFrame; l++) {
            if (!hitsOf[l]) continue;
            int ln, fl;
            lineOf(g, l, ln, fl);
            double sc = hitsOf[l] + (labelOk[l] * 2 > hitsOf[l] ? 0.1 * probeN : 0) - 0.01 * probeN * std::abs(ln - 16);
            if (sc > bs) { bs = sc; row = l; best = hitsOf[l]; }
        }
    }
    const bool strongVps = row >= 0 && best * 4 >= probeN;
    const bool knownPartialVps = row >= 0 && best >= 3 && best * 20 >= probeN && labelOk[row] * 2 >= best;
    if (!strongVps && !knownPartialVps) return -1;
    std::vector<int> others;
    for (int l = 0; l < g.linesPerFrame; l++)
        if (l != row && hitsOf[l] >= 5 && hitsOf[l] * 10 >= probeN) others.push_back(l);
    std::vector<std::vector<VpsReading>> ord(others.size());
    std::vector<VpsReading> rd;
    std::vector<uint8_t> buf;
    for (int64_t f = 0; f < frames;) {
        if (opt.cancel && *opt.cancel) return -1;
        int64_t got = vf.read(f, std::min<int64_t>(200, frames - f), buf);
        if (got <= 0) break;
        for (int64_t k = 0; k < got; k++) {
            load(buf.data() + (size_t)k * g.frameBytes() + (size_t)row * g.lineBytes);
            VpsReading x;
            x.frame = f + k;
            if (vpsRead(y.data(), n, fs, x.b)) rd.push_back(x);
            else if (vpsReadKnown(y.data(), n, fs, x.b)) { x.second = true; rd.push_back(x); }
            for (size_t o = 0; o < others.size(); o++) {
                load(buf.data() + (size_t)k * g.frameBytes() + (size_t)others[o] * g.lineBytes);
                VpsReading z;
                z.frame = f + k;
                if (vpsRead(y.data(), n, fs, z.b)) ord[o].push_back(z);
                else if (vpsReadKnown(y.data(), n, fs, z.b)) { z.second = true; ord[o].push_back(z); }
            }
        }
        f += got;
    }
    if (rd.empty()) return -1;
    int ln, fl;
    lineOf(g, row, ln, fl);
    out = vpsAnalyse(rd, frames, 25.0, ln, fl);
    rate = (double)rd.size() / std::max<int64_t>(1, frames);
    extra.clear();
    for (size_t o = 0; o < others.size(); o++) {
        if (ord[o].size() * 4 < (size_t)frames) continue;
        int ln2, fl2;
        lineOf(g, others[o], ln2, fl2);
        VpsExtra e;
        e.row = others[o];
        e.rate = (double)ord[o].size() / std::max<int64_t>(1, frames);
        e.data = vpsDataAnalyse(ord[o], frames, 25.0, ln2, fl2);
        if (e.data.kind == "VPS-format data") {
            // a second VPS label (ARD 23.11.95 line 329, the SECAM test tape on both fields): told as VPS
            VpsFile v2 = vpsAnalyse(ord[o], frames, 25.0, ln2, fl2);
            e.data.kind = "VPS (second line): " + v2.name;
            e.data.report.insert(e.data.report.begin() + 2, "  As a VPS label   " + v2.head.substr(5));
        }
        extra.push_back(std::move(e));
    }
    return row;
}

// The real time of a recording for the VPS report: the clock and date of the teletext page headers (the decoder's
// stream, else the live capture's .t42 next to the recording) and the VITC time code. A clock counts when it came
// three times among the first / last readings (a tape's broken digits do not); the date is the commonest
// "dd.mm.yy" of the headers. ARD 1995 tape: "Do 23.11.95" 10:15:27 .. 10:16:40 for a label 23.11 10:03
static VpsClocks vpsClocksOf(const DecodeResult& res, const std::string& path)
{
    VpsClocks c;
    std::string stem = path.substr(0, path.rfind('.'));
    std::vector<std::string> cand;
    if (!res.teletext.project.empty()) cand.push_back(path_join(res.teletext.project, "stream.t42"));
    cand.push_back(stem + ".t42");
    cand.push_back(stem + ".raw.t42");
    Bytes s;
    for (auto& p : cand) {
        if (!exists(p)) continue;
        try { s = read_file(p); } catch (...) { s.clear(); }
        if (s.size() >= 42 * 50) break;
    }
    auto h4 = [](uint8_t b) { return ((b >> 1) & 1) | (((b >> 3) & 1) << 1) | (((b >> 5) & 1) << 2) | (((b >> 7) & 1) << 3); };
    std::vector<int> secs;
    std::map<std::string, int> dates;
    for (size_t i = 0; i + 42 <= s.size() && secs.size() < 400000; i += 42) {
        const uint8_t* p = &s[i];
        int row = (h4(p[0]) | (h4(p[1]) << 4)) >> 3;
        if (row != 0) continue;
        char t[33];
        for (int k = 0; k < 32; k++) { int ch = p[10 + k] & 0x7F; t[k] = ch >= 0x20 && ch < 0x7F ? (char)ch : ' '; }
        t[32] = 0;
        // HH:MM:SS (or HH:MM/SS, HH.MM.SS) at the end of the header
        const char* e = t + 24;
        auto dg = [](char ch) { return ch >= '0' && ch <= '9'; };
        if (dg(e[0]) && dg(e[1]) && !dg(e[2]) && dg(e[3]) && dg(e[4]) && !dg(e[5]) && dg(e[6]) && dg(e[7])) {
            int hh = (e[0] - '0') * 10 + e[1] - '0', mm = (e[3] - '0') * 10 + e[4] - '0', ss = (e[6] - '0') * 10 + e[7] - '0';
            if (hh < 24 && mm < 60 && ss < 60) secs.push_back(hh * 3600 + mm * 60 + ss);
        }
        // a date: dd.mm.yy / dd.mm.yyyy / dd.mm. with the word before it (weekday)
        for (int k = 0; k + 5 <= 24; k++) {
            if (!(dg(t[k]) && dg(t[k + 1]) && t[k + 2] == '.' && dg(t[k + 3]) && dg(t[k + 4]))) continue;
            if (k > 0 && dg(t[k - 1])) continue;
            int dd = (t[k] - '0') * 10 + t[k + 1] - '0', mo = (t[k + 3] - '0') * 10 + t[k + 4] - '0';
            if (dd < 1 || dd > 31 || mo < 1 || mo > 12) continue;
            int end = k + 5;
            if (end < 32 && t[end] == '.') { end++; while (end < 32 && dg(t[end]) && end < k + 10) end++; }
            int st = k;
            if (st >= 2 && t[st - 1] == ' ' && isalpha((unsigned char)t[st - 2])) { st -= 2; while (st > 0 && isalpha((unsigned char)t[st - 1])) st--; }
            std::string d(t + st, t + end);
            while (!d.empty() && d.back() == '.') d.pop_back();
            dates[d]++;
            break;
        }
    }
    auto steady = [&](bool fromEnd) {
        std::map<int, int> n;
        for (size_t k = 0; k < secs.size() && k < 60; k++) {
            int v = secs[fromEnd ? secs.size() - 1 - k : k];
            if (++n[v] >= 3) return v;
        }
        return -1;
    };
    int a = steady(false), b = steady(true);
    auto hms = [](int v) { return fmt("%02d:%02d:%02d", v / 3600, v / 60 % 60, v % 60); };
    if (a >= 0) {
        c.ttFrom = hms(a);
        if (b >= 0) { c.ttTo = hms(b); c.ttSeconds = b >= a ? b - a : b + 86400 - a; }
    }
    int best = 0;
    for (auto& d : dates) if (d.second > best && d.second >= 3) { best = d.second; c.ttDate = d.first; }
    if (!res.vitc.empty()) {
        const VitcCode& f = res.vitc.front();
        const VitcCode& l = res.vitc.back();
        c.vitcFrom = f.text(); c.vitcTo = l.text();
        double fs = f.hour * 3600 + f.minute * 60 + f.second + f.fr / 25.0, ls = l.hour * 3600 + l.minute * 60 + l.second + l.fr / 25.0;
        if (ls < fs) ls += 86400;
        c.vitcSeconds = ls - fs;
        c.vitcFrames = l.frame - f.frame;
    }
    return c;
}

// the VPS line in the line map (whatever else was guessed there: ТВ-информ fТ3 header look-alikes on viva.vbi, the old
// engine's "interference (2.50 MHz sine)" for a label of all ones), its report and every frame's bytes in the results folder.
// The report is made again with the clocks of the recording (teletext, VITC): the time of the broadcast and frames
// the capture lost
// the Didon lines named and the Antiope pages written to <recording>_vbi/antiope (after the old engine, which names lines)
static void applyAntiope(DecodeResult& res, const DecodeOptions& opt, const std::string& path, const AntiopeResult& a)
{
    if (a.rows.empty()) return;
    res.antiopeData = a;
    for (size_t i = 0; i < a.rows.size(); i++) {
        LineInfo* li = nullptr;
        for (auto& x : res.lines) if (x.index == a.rows[i]) li = &x;
        if (!li) {
            res.lines.emplace_back();
            li = &res.lines.back();
            li->index = a.rows[i];
            lineOf(res.geom, a.rows[i], li->lineNo, li->field);
        }
        li->mode = MODE_TEST + 1;
        li->detectRate = i < a.rates.size() ? a.rates[i] : 0;
        li->tviRate = 1;
        li->kind = "Antiope (Didon packets, 6.2 Mbit/s)";
    }
    std::sort(res.lines.begin(), res.lines.end(), [](const LineInfo& x, const LineInfo& y) { return x.index < y.index; });
    try {
        std::string dir = path_join(legacyReportDir(opt.sourcePath.empty() ? path : opt.sourcePath), "antiope");
        std::string all = antiopeWrite(a, dir);
        res.legacy.results.erase(std::remove_if(res.legacy.results.begin(), res.legacy.results.end(), [](const LegacyResult& x) { return x.kind == "antiope"; }),
                                 res.legacy.results.end());
        if (!all.empty())
            res.legacy.results.push_back({"Antiope pages (French teletext)", "antiope", all, res.antiope.empty() ? std::string() : res.antiope[0]});
    } catch (...) {}
}

// the VideoCrypt lines named (the old engine called them "unknown signal (0.06 MHz peak)") and its messages in
// <recording>_vbi/videocrypt.txt; after the old engine, which names the lines it found
static void applyVideocrypt(DecodeResult& res, const DecodeOptions& opt, const std::string& path, const std::vector<VcStream>& vc)
{
    if (vc.empty()) return;
    for (auto& v : vc) {
        double rate = v.frames ? (double)v.halves / v.frames : 0;
        for (int row : v.rows) {
            LineInfo* li = nullptr;
            for (auto& x : res.lines) if (x.index == row) li = &x;
            if (li && (li->mode == MODE_TVINFORM || li->mode == MODE_FAST || li->mode == MODE_CC)) continue;   // a service our slicers read wins
            if (!li) {
                res.lines.emplace_back();
                li = &res.lines.back();
                li->index = row;
                lineOf(res.geom, row, li->lineNo, li->field);
            }
            li->mode = MODE_TEST + 1;
            li->detectRate = rate;
            li->tviRate = 1;
            li->kind = v.system == 1 ? "VideoCrypt I data (scrambling system)" : "VideoCrypt II data (scrambling system)";
        }
    }
    std::sort(res.lines.begin(), res.lines.end(), [](const LineInfo& a, const LineInfo& b) { return a.index < b.index; });
    try {
        std::string dir = legacyReportDir(opt.sourcePath.empty() ? path : opt.sourcePath);
        make_dirs(dir);
        write_text(path_join(dir, "videocrypt.txt"), videocryptMessagesText(vc));
        res.legacy.results.erase(std::remove_if(res.legacy.results.begin(), res.legacy.results.end(), [](const LegacyResult& x) { return x.kind == "videocrypt"; }),
                                 res.legacy.results.end());
        res.legacy.results.push_back({"VideoCrypt messages (scrambling system data)", "videocrypt", path_join(dir, "videocrypt.txt"),
                                      res.videocrypt.empty() ? std::string() : res.videocrypt[0]});
    } catch (...) {}
}

static void applyVps(DecodeResult& res, const DecodeOptions& opt, const std::string& path, int row, const VpsFile& v0, double rate,
                     const std::vector<VpsExtra>& extra)
{
    if (row < 0) return;
    VpsFile v = v0;
    if (!v0.readings.empty()) {
        VpsClocks ck = vpsClocksOf(res, opt.sourcePath.empty() ? path : opt.sourcePath);
        // no teletext clock: the clock line in the VPS format (Eurosport 20.01.98 18:22:46)
        for (auto& e : extra)
            if (!e.data.clockFrom.empty()) {
                if (ck.ttFrom.empty()) { ck.ttDate = e.data.date; ck.ttFrom = e.data.clockFrom; ck.ttTo = e.data.clockTo; ck.ttSeconds = e.data.seconds; }
                else if (ck.ttDate.empty()) ck.ttDate = e.data.date;   // the teletext headers without a date (Eurosport's SPORTEXT)
            }
        v = vpsAnalyse(v0.readings, v0.frames, v0.fps, v0.line, v0.field, &ck);
        if (!extra.empty()) {
            v.report.push_back("");
            for (auto& e : extra) {
                for (auto& l : e.data.report) v.report.push_back(l);
                v.report.push_back("");
            }
        }
    }
    // the other lines in the VPS format in the line map, in place of what was guessed there (ТВ-информ on Eurosport)
    for (auto& e : extra) {
        LineInfo* lx = nullptr;
        for (auto& x : res.lines) if (x.index == e.row) lx = &x;
        if (lx && lx->mode == MODE_TVINFORM) {
            int ln = lx->lineNo, fl = lx->field;
            res.tvinform.erase(std::remove_if(res.tvinform.begin(), res.tvinform.end(), [&](const TviStream& t) {
                                   return !t.words.empty() && t.words[0].lineNo == ln && t.words[0].field == fl;
                               }), res.tvinform.end());
        }
        if (!lx) {
            res.lines.emplace_back();
            lx = &res.lines.back();
            lx->index = e.row;
            lineOf(res.geom, e.row, lx->lineNo, lx->field);
        }
        lx->mode = MODE_TEST + 1;
        lx->detectRate = e.rate;
        lx->tviRate = 1;
        lx->kind = e.data.kind;
    }
    LineInfo* li = nullptr;
    for (auto& x : res.lines) if (x.index == row) li = &x;
    if (li && li->mode == MODE_TVINFORM) {
        int ln = li->lineNo, fl = li->field;
        res.tvinform.erase(std::remove_if(res.tvinform.begin(), res.tvinform.end(), [&](const TviStream& t) {
                               return !t.words.empty() && t.words[0].lineNo == ln && t.words[0].field == fl;
                           }), res.tvinform.end());
    }
    if (!li) {
        res.lines.emplace_back();
        li = &res.lines.back();
        li->index = row;
        lineOf(res.geom, row, li->lineNo, li->field);
    }
    li->mode = MODE_TEST + 1;
    li->detectRate = rate;
    li->tviRate = 1;
    li->kind = "VPS: " + v.name + (v.name.rfind("CNI ", 0) == 0 ? "" : fmt(" (CNI %03X)", v.cni));
    std::sort(res.lines.begin(), res.lines.end(), [](const LineInfo& a, const LineInfo& b) { return a.index < b.index; });
    res.vpsReport.clear();
    res.vpsReport.push_back(v.head);
    res.vpsReport.insert(res.vpsReport.end(), v.report.begin(), v.report.end());
    try {
        std::string dir = legacyReportDir(opt.sourcePath.empty() ? path : opt.sourcePath);
        make_dirs(dir);
        std::string t = v.head + "\r\n\r\n";
        for (auto& l : v.report) t += l + "\r\n";
        write_text(path_join(dir, "vps.txt"), t);
        write_text(path_join(dir, "vps_frames.csv"), v.csv);
        res.legacy.results.erase(std::remove_if(res.legacy.results.begin(), res.legacy.results.end(), [](const LegacyResult& x) { return x.kind == "vps"; }),
                                 res.legacy.results.end());
        res.legacy.results.push_back({"VPS (network, label, station text)", "vps", path_join(dir, "vps.txt"), v.head.substr(5)});
        res.legacy.results.push_back({"VPS, every frame (table)", "vps", path_join(dir, "vps_frames.csv"), "the 13 bytes of every frame read"});
    } catch (...) {}
}

bool decodeFile(const std::string& path, const DecodeOptions& opt, DecodeResult& res, std::string& err)
{
    if (ends_with_i(path, ".nicam")) {
        res=DecodeResult{}; res.path=path; res.slicerName="NICAM 728";
        if (!exists(path)) {err="Cannot read NICAM stream";return false;}
        saveAnalysis(res,opt,path);
        if (!opt.probeOnly && res.labViews.empty()) {err="NICAM requires VBI Lab, Python and NumPy";return false;}
        return true;
    }
    if (ends_with_i(path, ".vanc")) {
        res=DecodeResult{}; res.path=path; res.slicerName="SDI VANC";
        if (!exists(path)) { err="Cannot read VANC dump";return false; }
        saveAnalysis(res,opt,path);
        if (!opt.probeOnly && res.labViews.empty()) { err="VANC requires VBI Lab and Python";return false; }
        return true;
    }
    if (ends_with_i(path, ".ts") || ends_with_i(path, ".mts") || ends_with_i(path, ".m2ts")) { if(!decodeTs(path,opt,res,err)) return false; saveAnalysis(res,opt,path); return true; }
    // a transport stream under another name (GitHub issue 4: "...The Fall.ts.del" was read as a bttv VBI recording):
    // known by its sync bytes, not by the name
    if (!ends_with_i(path, ".vbi") && !ends_with_i(path, ".t42") && !ends_with_i(path, ".t34") && !ends_with_i(path, ".t33") && !is_flac(path) &&
        ts_packet_size(path))
        { if(!decodeTs(path,opt,res,err)) return false; saveAnalysis(res,opt,path); return true; }
    if (ends_with_i(path, ".t42") || ends_with_i(path, ".t34") || ends_with_i(path, ".t33")) { if(!decodeStream(path,opt,res,err)) return false; if(ends_with_i(path,".t42")) saveAnalysis(res,opt,path); return true; }
    if (is_flac(path)) {
        // FLAC-compressed capture: unpacked once to x_vbi/x.vbi next to it, then read as a plain recording
        std::string raw;
        std::vector<std::string> flog;
        try {
            Progress pr;
            pr.on_step = [&](const std::string& s) { if (opt.progress) opt.progress(0, s); };
            pr.on_log = [&](const std::string& s) { flog.push_back(s); if (opt.log) opt.log(s); };
            pr.on_progress = [&](long long a, long long b, const std::string&) {
                if (opt.cancel && *opt.cancel) throw Cancelled();
                if (opt.progress && b) opt.progress((double)a / b, "Unpacking the FLAC-compressed recording");
            };
            raw = flac_unpack_cached(path, opt.reunpack, pr);
        } catch (std::exception& e) {
            err = std::string("FLAC: ") + e.what();
            return false;
        }
        DecodeOptions o2 = opt;
        o2.sourcePath = path;
        bool ok = decodeFile(raw, o2, res, err);
        res.source = path;
        res.log.insert(res.log.begin(), flog.begin(), flog.end());
        return ok;
    }
    double t0 = now();
    VbiFormat format = opt.force;
    std::string formatLog;
    const std::string notes = capture_notes(path);   // e.g. "8bit, little-endian, 2048x32@25Hz"
    // ТВ-информ fТ3 (RTR 2001): the line header FB AC is found only in the right layout of the file size
    auto tvi3Layout = [&](VbiFormat c) {
        VbiFile cf;
        std::string cerr;
        if (!cf.open(path, cerr, c)) return 0;
        const VbiGeometry& cg = cf.geom();
        const int pn = (int)std::min<int64_t>(cg.frames, 40);
        if (pn < 10) return 0;
        std::vector<uint8_t> pr((size_t)pn * cg.frameBytes()), one;
        for (int i = 0; i < pn; i++) {
            cf.read(cg.frames * i / pn, 1, one);
            if (one.size() >= (size_t)cg.frameBytes()) std::copy(one.begin(), one.begin() + cg.frameBytes(), pr.begin() + (size_t)i * cg.frameBytes());
        }
        int lines = 0;
        for (int l = 0; l < cg.linesPerFrame; l++)
            lines += tvi3TestLine(pr.data(), pn, (size_t)cg.frameBytes(), (size_t)l * cg.lineBytes, cg.fmt, cg.validSamples, cg.lineSamples * (float)cg.lineRate) * 10 >= pn * 3;
        return lines;
    };
    if (format == VbiFormat::Unknown) {
        format = formatFromRecordingInfo(notes);
        if (format != VbiFormat::Unknown) formatLog += std::string("layout named by the recording (.info): ") + formatKey(format) + "\n";
    }
    const bool autoFormat = format == VbiFormat::Unknown;   // neither set by hand nor named by the recording
    if (autoFormat) {
        // 16-bit samples and rows that stay alike from frame to frame name a TBC layout by themselves: neither captions
        // nor teletext are needed for it (NBC Teletext of May 1983, NABTS and no captions: 16-bit TBC read as
        // cx23885-pal and as tbc-full, none of its pages found)
        std::error_code ec;
        const uintmax_t size = std::filesystem::file_size(std::filesystem::u8path(path), ec);
        std::string why;
        const auto left = formatsBySamples(path, candidateFormats(ec ? 0 : (int64_t)size), &why);
        if (left.size() == 1 && formatGeometry(left[0]).fmt == 1) {
            format = left[0];
            formatLog += why + "taking " + formatKey(format) + "\n";
        }
    }
    if (format == VbiFormat::Unknown) {
        // several chips share frame sizes (e.g. 1440 x 24 and 720 x 48 bytes),
        // so let the signal decide
        FILE* f = _wfopen(widen(path).c_str(), L"rb");
        int64_t size = 0;
        if (f) { _fseeki64(f, 0, SEEK_END); size = _ftelli64(f); fclose(f); }
        const auto bySize = candidateFormats(size);
        auto cands = formatsBySamples(path, bySize, &formatLog);
        auto probeCpu = makeCpuSlicer(opt.threads);
        // the capture notes name the field rate: 25 Hz = 625 lines, 30 Hz = 525 lines
        bool want625 = notes.find("@25") != std::string::npos || notes.find("PAL") != std::string::npos ||
                       notes.find("SECAM") != std::string::npos;
        // a recording of ours without .info: <recording>.lines holds its first line; a number past 300 is
        // the field-2 numbering of a 625-line driver (AVerMedia SAA7134: 313 -> 312)
        if (FILE* lf = _wfopen(widen(path + ".lines").c_str(), L"rb")) {
            int first = 0;
            if (fscanf(lf, "%d", &first) == 1 && first > 300) { want625 = true; formatLog += "first line in .lines past 300: 625 lines\n"; }
            fclose(lf);
        }
        bool want525 = notes.find("@30") != std::string::npos || notes.find("@29") != std::string::npos ||
                       notes.find("NTSC") != std::string::npos;
        // the rows ruled every 625-line layout of the file size out: none of the searches for one below, which NABTS lines
        // pass by chance (NBC Teletext of October 1983 and CBS ExtraVision of June 1986: "fТ3 headers" on 5-6 lines)
        auto pal8 = [](const std::vector<VbiFormat>& v) {
            return std::any_of(v.begin(), v.end(), [](VbiFormat c) { return formatGeometry(c).pal && formatGeometry(c).fmt == 0; });
        };
        if (!want625 && pal8(bySize) && !pal8(cands)) want525 = true;
        if (want625 != want525) {
            std::vector<VbiFormat> keep;
            for (VbiFormat c : cands) if (formatGeometry(c).pal == want625) keep.push_back(c);
            if (!keep.empty()) { cands = keep; formatLog += std::string(notes.empty() ? "" : "capture notes: ") + (want625 ? "625 lines, 25 Hz" : "525 lines, 30 Hz") + "\n"; }
        }
        double best = -1, bestPal = -1;
        VbiFormat pal = VbiFormat::Unknown;
        std::map<VbiFormat, double> scoreOf, capsOf;
        for (VbiFormat c : cands) {
            double s = formatScore(path, c, *probeCpu, &capsOf[c]);
            scoreOf[c] = s;
            char b[160];
            snprintf(b, sizeof b, "format candidate %s: signal score %.2f, 608 captions with parity %.2f", formatKey(c), s, capsOf[c]);
            formatLog += std::string(b) + "\n";
            if (s > best + 0.05) { best = s; format = c; }
            if (formatGeometry(c).pal && s > bestPal) { bestPal = s; pal = c; }
        }
        // captions with good parity on nearly every frame: a 525-line recording, whatever else its lines look like
        // (January 1998 Whyy Test: 1.00, went to cx23885-pal on 3 lines of "alternating SECAM subcarriers")
        const bool clearCaptions = format != VbiFormat::Unknown && !formatGeometry(format).pal && capsOf[format] >= 0.9;
        // the file holds a whole number of this layout's frames
        std::error_code szec;
        const uintmax_t fileSize = std::filesystem::file_size(std::filesystem::u8path(path), szec);
        auto wholeFrames = [&](VbiFormat c) {
            const int64_t fb = formatGeometry(c).fileFrameBytes();
            return !szec && fb > 0 && fileSize % (uintmax_t)fb == 0;
        };
        // The original Teletext Rescue's detector (line timing, sync, SECAM identification,
        // teletext coherence) knows 625-line captures well; the score above also measures the fast data
        // clock, which WST can match without carrying captions (25_каналN.vbi and 27_каналL.vbi). Its answer is
        // taken when it names a 625-line layout, or when we found no clear captions.
        bool legacyPick = false;
        {
            std::string ln;
            VbiFormat lf = legacyDetectFormat(path, &ln);
            // its 525-line answer only when that layout reads about as well as the best one (channel surfing test
            // data.vbi: it named em28xx-ntsc, whose half lines of a 1440-sample capture score far below cx23885)
            const bool asGood = formatGeometry(lf).pal || !scoreOf.count(lf) || scoreOf[lf] >= best - 0.1;
            if (lf != VbiFormat::Unknown && (formatGeometry(lf).pal || best < 0.8) && asGood && !clearCaptions &&
                std::find(cands.begin(), cands.end(), lf) != cands.end()) {
                formatLog += "format by the Teletext Rescue detector: " + ln + "\n";
                format = lf;
                legacyPick = true;
            }
        }
        // Japanese teletext tapes captured at 27 MHz (GV-USB2, Hauppauge): no 608 captions, and a 720-sample layout
        // of the same frame size passes too ([NHK]-2001-10-13.vbi went to em28xx): the JTES receiver decides. Found,
        // it keeps the 525-line layout against the fТ3 search below (Betamax 1994 GV-USB2: 6 header-like lines in
        // cx23885-pal took the file away from JTES)
        bool jtesLayout = false;
        if (best < 0.8 && !want625 &&
            std::find(cands.begin(), cands.end(), VbiFormat::Cx23885) != cands.end()) {
            VbiFile jf;
            std::string jerr;
            JtesRecRead jr;
            std::unique_ptr<Slicer> js;   // the processor or the GPU, as chosen
            if (opt.gpu) js = makeGpuSlicer(jerr);
            if (!js) js = makeCpuSlicer(opt.threads);
            if (jf.open(path, jerr, VbiFormat::Cx23885) && jtesProbeRecording(jf, *js, opt.cancel, jr)) {
                formatLog += "Japanese teletext found in the 1440-sample layout: " + jr.why + "\n";
                format = VbiFormat::Cx23885;
                legacyPick = true;
                jtesLayout = true;
            }
        }
        if (!want525 && !jtesLayout) {
            // a layout of another frame size shifts the rows frame by frame but still finds the fТ3 lines on its
            // rows (test3/part2.vbi: 1440 x 36 over a 1440 x 32 file): the one the file size is a whole number
            // of frames of goes first
            int best3 = 0;
            bool bestExact = false;
            VbiFormat f3 = VbiFormat::Unknown;
            std::error_code fec;
            const uintmax_t fsize = std::filesystem::file_size(std::filesystem::u8path(path), fec);
            for (VbiFormat c : cands) {
                if (!formatGeometry(c).pal) continue;
                int n3 = tvi3Layout(c);
                const int64_t fb = formatGeometry(c).fileFrameBytes();
                const bool exact = !fec && fb > 0 && fsize % (uintmax_t)fb == 0;
                if (n3) formatLog += fmt("format candidate %s: %d lines with the ТВ-информ fТ3 header%s\n", formatKey(c), n3, exact ? "" : " (file size not a whole number of its frames)");
                if (n3 && (exact > bestExact || (exact == bestExact && n3 > best3))) { best3 = n3; f3 = c; bestExact = exact; }
            }
            // one header-like line in a layout the file does not divide into is chance (NHK 1996 4fsc u16 tape:
            // saa713x-pal, 1 line - took it over 4fsc16 and lost 289 of 1418 pages)
            if (f3 != VbiFormat::Unknown && !bestExact && best3 < 3) {
                formatLog += "not taking " + std::string(formatKey(f3)) + " for fТ3: too few lines and not its frame size\n";
                f3 = VbiFormat::Unknown;
            }
            // nor a layout the file does not divide into when a 525-line one divides it exactly and reads well: in the
            // wrong frame length the 5.7 Mbit/s lines of an NTSC capture drift over all the rows and some look like the
            // fТ3 header (wcbs sample.vbi: 23 "fТ3 lines" in cx23885-pal, the NTSC layout is 22 109 whole frames)
            // fТ3 runs on a few lines of a frame (RTR 2001: 5 of ~14); "fТ3" on most rows of a layout the file does not
            // divide into is data drifting over the rows (wcbs sample.vbi: 23 of 36 in cx23885-pal, 21 of 32 in saa713x-pal)
            if (f3 != VbiFormat::Unknown && !bestExact && best3 * 2 > formatGeometry(f3).linesPerFrame) {
                formatLog += fmt("not taking %s for fТ3: %d of its %d rows, not its frame size - data drifting over the rows\n",
                                 formatKey(f3), best3, formatGeometry(f3).linesPerFrame);
                f3 = VbiFormat::Unknown;
            }
            if (f3 != VbiFormat::Unknown && !bestExact)
                for (VbiFormat c : cands)
                    if (!formatGeometry(c).pal && wholeFrames(c) && scoreOf[c] >= 0.5) {
                        formatLog += "not taking " + std::string(formatKey(f3)) + " for fТ3: not its frame size, and " +
                                     formatKey(c) + " divides the file and reads\n";
                        f3 = VbiFormat::Unknown;
                        break;
                    }
            if (f3 != VbiFormat::Unknown) {
                formatLog += "taking " + std::string(formatKey(f3)) + ": its lines carry ТВ-информ fТ3\n";
                format = f3;
                legacyPick = true;
            }
        }
        // SECAM tapes through a 1440-sample chip (CX23103 / CX231xx, SAA7113: K021-1): the 525-line layout of the
        // same file size wins on caption-like lines, but the colour identification of lines 7-15 is only where the
        // 625-line layout puts it - a SECAM picture decides for that layout
        if (!legacyPick && !want525 && !clearCaptions && format != VbiFormat::Unknown && !formatGeometry(format).pal)
            for (VbiFormat c : cands) {
                if (!formatGeometry(c).pal) continue;
                if (wholeFrames(format) && !wholeFrames(c)) continue;   // see keep525 below
                VbiFile cf;
                std::string cerr;
                if (!cf.open(path, cerr, c)) continue;
                ColourInfo ci = detectColour(cf);
                if (ci.system == "SECAM" && ci.secamLines >= 3) {
                    formatLog += "SECAM line identification in the 625-line layout " + std::string(formatKey(c)) + ": taking it (" + ci.why + ")\n";
                    format = c;
                    legacyPick = true;
                    break;
                }
            }
        // (not into a layout the file does not divide into from one it divides exactly: an NTSC capture without captions -
        // wcbs sample.vbi, NABTS and AMOL only - is 22 109 whole cx23885 frames and no whole number of cx23885-pal ones;
        // teletext found in a minute from the middle still decides below)
        const bool keep525 = format != VbiFormat::Unknown && pal != VbiFormat::Unknown && wholeFrames(format) && !wholeFrames(pal);
        if (keep525 && !legacyPick && !formatGeometry(format).pal && best < 0.5 && !want525)
            formatLog += std::string("no 608 captions, but the file is whole frames of ") + formatKey(format) + " and not of " + formatKey(pal) + ": keeping it\n";
        if (!keep525 && !legacyPick && format != VbiFormat::Unknown && !formatGeometry(format).pal && pal != VbiFormat::Unknown && best < 0.5 && !want525) {
            formatLog += "no 608 captions: taking the 625-line layout " + std::string(formatKey(pal)) + "\n";
            format = pal;
        }
        // Bt8x8 uses the same 2048 x 32 storage for both TV systems. A readable WST packet stream at
        // 35.47 MHz settles the ambiguity even with a partial last frame or in the splitter's probe.
        bool palConfirmed = false;
        if (!want525 && !clearCaptions && !jtesLayout && wholeFrames(VbiFormat::Cx23885Pal) &&
            confirmedPal18(path)) {
            formatLog += "continuous 1440-sample lines with an 18-line field period: taking cx23885-pal\n";
            format = VbiFormat::Cx23885Pal;
            palConfirmed = true;
        }
        if (!want525 && !formatGeometry(format).pal && std::find(cands.begin(), cands.end(), VbiFormat::BttvPal) != cands.end()) {
            VbiFile wst;
            std::string werr;
            if (wst.open(path, werr, VbiFormat::BttvPal) && hasWst625Packets(wst, opt.cancel)) {
                formatLog += "taking bttv-pal: verified 625-line teletext packets\n";
                format = VbiFormat::BttvPal;
                palConfirmed = true;
            }
        }
        // 625-line layouts of one file size (ntv111.vbi: 9 013 153 792 bytes = 137 529 bttv frames = 195 597 SAA713x
        // frames) that captions cannot tell apart: the teletext read the live way on a minute from the middle decides.
        // A capture stopped mid-frame leaves a part of a frame at the end (ntv111.vbi: 44 032 bytes after the last
        // SAA713x frame), so every 625-line layout is tried here, not only the ones the size divides
        // (also when a 525-line layout won without clear captions: a SECAM tape through a CX23103 / SAA7113 at
        // 1440 x 18 lines has the ТВ-информ fТ1 carrier on line 19, which passes for captions in 1440 x 12)
        // (not when only the lines are looked at - VBI lines opens at once; the layout can be changed there)
        // (not when the 525-line layout has captions whose bytes have good parity on half the frames or more: that is
        // no carrier passing for captions - channel surfing test data.vbi spent a minute here for nothing)
        const bool parityCaptions = format != VbiFormat::Unknown && !formatGeometry(format).pal && capsOf[format] >= 0.5;
        if (!opt.probeOnly && !palConfirmed && (best < 0.5 || (best < 0.9 && !legacyPick && !formatGeometry(format).pal && !parityCaptions)) && !want525) {
            std::vector<VbiFormat> tries;
            for (const char* k : {"bttv-pal", "cx88-pal", "cx23885-pal", "em28xx-pal", "saa7134-pal", "saa713x-pal", "ivtv-pal", "tbc-pal"}) {
                VbiFormat c = formatFromKey(k);
                if (c != VbiFormat::Unknown && size >= formatGeometry(c).fileFrameBytes() * 1500) tries.push_back(c);
            }
            size_t bestP = 0;
            VbiFormat bf = VbiFormat::Unknown;
            for (VbiFormat c : tries) {
                VbiGeometry cg = formatGeometry(c);
                if (tries.size() < 2 || cg.fileFrameBytes() <= 0) continue;
                int64_t nf = size / cg.fileFrameBytes();
                LiveReadStats rs;
                liveReadTeletext(path, cg, 1500, false, {}, opt.cancel, rs, nf / 2);
                // a wrong frame length lets the teletext drift over all the lines (cx23885-pal on ntv111: 36 lines),
                // the right one keeps it on a few: packets per line found decide
                size_t per = rs.packets / std::max<size_t>(1, rs.lines.size());
                formatLog += fmt("format candidate %s: %zu teletext packets on %zu lines in a minute from the middle\n", formatKey(c), rs.packets, rs.lines.size());
                if (rs.packets >= 200 && per > bestP) { bestP = per; bf = c; }
            }
            if (bestP > 0 && bf != format) {
                formatLog += "taking " + std::string(formatKey(bf)) + ": its lines read as teletext\n";
                format = bf;
            }
        }
    }
    if (format == VbiFormat::Em28xxPal && autoFormat && halvesOfOneLine(path)) {
        formatLog += "the signal runs on from each even 720-sample row into the next: one line of 1440 samples, taking cx23885-pal\n";
        format = VbiFormat::Cx23885Pal;
    }
    VbiFile vf;
    if (!vf.open(path, err, format)) return false;
    const VbiGeometry& g = vf.geom();
    ColourInfo colour = detectColour(vf);
    res = DecodeResult{};
    res.path = path;
    res.geom = g;
    res.colour = colour.system;
    res.colourWhy = colour.why;
    res.captureNotes = notes;
    // everything the decoder learns goes to the report and, live, to the GUI
    static const bool timing = getenv("TR_TIMING") != nullptr;   // each line with the seconds since the start
    auto note = [&](const std::string& m0) {
        const std::string m = timing ? fmt("[%6.2f] ", now() - t0) + m0 : m0;
        res.log.push_back(m);
        if (opt.log) opt.log(m);
    };
    {
        char b[200];
        snprintf(b, sizeof b, "%s: %lld frames (%.0f s), %d lines of %d samples, %s",
                 path.substr(path.find_last_of("/\\") + 1).c_str(), (long long)g.frames,
                 g.frames / (g.pal ? 25.0 : 29.97), g.linesPerFrame, g.samplesPerLine, formatName(g.format));
        note(b);
    }
    for (size_t a = 0, b; a < formatLog.size(); a = b + 1) {
        b = formatLog.find('\n', a);
        if (b == std::string::npos) b = formatLog.size();
        if (b > a) note(formatLog.substr(a, b - a));
    }
    auto progress = [&](double f, const std::string& s) { if (opt.progress) opt.progress(f, s); };
    // only open the recording (VBI lines window without decoding): format, geometry, colour system
    if (opt.probeOnly) {
        res.totalSeconds = now() - t0;
        return true;
    }

    std::unique_ptr<Slicer> slicer;
    if (opt.gpu) {
        std::string gerr;
        slicer = makeGpuSlicer(gerr);
        if (!slicer) note("GPU unavailable, using CPU: " + gerr);
    }
    if (!slicer) slicer = makeCpuSlicer(opt.threads);
    res.slicerName = slicer->name();
    note("decoding on " + res.slicerName);

    int64_t frames = g.frames;
    if (opt.maxFrames > 0 && opt.maxFrames < frames) frames = opt.maxFrames;

    // lines set by hand: the decoder takes that signal there and looks for nothing else
    res.lineForce = opt.lineForce;
    auto forced = [&](int l) { auto it = opt.lineForce.find(l); return it == opt.lineForce.end() ? LineForce::Auto : it->second; };
    // 5.7 Mbit/s set by hand: any kind (Fast) or one kind ('N' NABTS / 'W' WST 525, 0 for any)
    auto fastByHand = [&](int l) { LineForce f = forced(l); return f == LineForce::Fast || f == LineForce::Nabts || f == LineForce::Wst525; };
    auto handKind = [&](int l) -> char { LineForce f = forced(l); return f == LineForce::Nabts ? 'N' : f == LineForce::Wst525 ? 'W' : 0; };
    auto lineName = [&](int l) {
        return "line " + std::to_string(lineNoOf(g, l)) + " field " + std::to_string(fieldOf(g, l));
    };
    for (auto& kv : opt.lineForce)
        if (kv.second != LineForce::Auto && kv.first >= 0 && kv.first < g.linesPerFrame)
            note(lineName(kv.first) + ": set by hand to " + lineForceName(kv.second));
    // --- probe: which lines carry which signal ---------------------------
    progress(0, "Looking at the recording: what each line carries");
    note("finding lines with a signal");
    std::vector<SliceJob> all;
    for (int l = 0; l < g.linesPerFrame; l++) {
        all.push_back({l, MODE_CC});
        all.push_back({l, MODE_SILENT_RADIO});
    }
    const int probeN = (int)std::min<int64_t>(frames, 240);
    std::vector<uint8_t> probe((size_t)probeN * g.frameBytes()), one;
    for (int i = 0; i < probeN; i++) {
        int64_t f = frames * i / probeN;
        vf.read(f, 1, one);
        std::copy(one.begin(), one.end(), probe.begin() + (size_t)i * g.frameBytes());
    }
    // VPS first: its line is no ТВ-информ, captions or data line whatever those tests say of it
    VpsFile vpsFile;
    double vpsRate = 0;
    int vpsRow = -1;
    std::vector<VpsExtra> vpsExtra;
    if (g.pal) {
        progress(0, "VPS: reading its line in every frame");
        vpsRow = vpsPass(vf, g, frames, probe, probeN, opt, vpsFile, vpsRate, vpsExtra);
        if (opt.cancel && *opt.cancel) { err = "cancelled"; return false; }
        if (vpsRow >= 0) {
            note(vpsFile.head);
            for (auto& l : vpsFile.report) note(l);
        }
    }
    // VideoCrypt I / II (lines 8-15 / 321-328, 40 bits a line): what showed as blocks on those lines (MTV Europe 1995)
    std::vector<VcStream> vcStreams;
    if (g.pal) {
        progress(0, "VideoCrypt: reading its lines in every frame");
        vcStreams = videocryptPass(vf, g, frames, [&](double f) { progress(f, "VideoCrypt: reading its lines in every frame"); }, opt.cancel);
        if (opt.cancel && *opt.cancel) { err = "cancelled"; return false; }
        res.videocrypt = videocryptReport(vcStreams);
        for (auto& l : res.videocrypt) note(l);
    }
    // Antiope (French teletext, Didon packets at 397 x fH): its lines are no picture or unknown signal
    AntiopeResult antiope;
    if (g.pal) {
        progress(0, "Antiope: looking for Didon packets");
        if (antiopeDecode(vf, g, frames, opt.threads, [&](double f) { progress(f, "Antiope: reading the Didon lines"); }, opt.cancel, antiope)) {
            res.antiope = antiopeReport(antiope);
            for (auto& l : res.antiope) note(l);
        }
        if (opt.cancel && *opt.cancel) { err = "cancelled"; return false; }
    }
    std::vector<float> out;
    auto cpu = makeCpuSlicer(opt.threads);
    cpu->run(probe.data(), probeN, g, all, out, err);
    std::vector<SliceJob> jobs;
    for (int l = 0; l < g.linesPerFrame; l++) {
        double rate[2] = {0, 0};
        for (int m = 0; m < (g.pal ? 1 : 2); m++) {   // 625 lines: 608-style captions on any line (no Silent Radio there)
            int hits = 0;
            for (int i = 0; i < probeN; i++) hits += detected(&out[((size_t)i * all.size() + l * 2 + m) * kSliceOut], m);
            rate[m] = (double)hits / probeN;
        }
        int m = rate[1] > rate[0] ? 1 : 0;
        const LineForce fc = forced(l);
        if (fc == LineForce::Captions) m = MODE_CC;
        else if (fc == LineForce::SilentRadio) m = MODE_SILENT_RADIO;
        else if (fc != LineForce::Auto) continue;
        if (fc == LineForce::Auto && rate[m] < 0.75) continue;
        // Nielsen AMOL II (2.0 Mbit/s, 96 bits, 0xF20 preamble) can false-trigger the 80 x fH Silent Radio probe:
        // let AMOL II claim the line when its exact 12-bit sync is present.
        if (fc == LineForce::Auto && m == MODE_SILENT_RADIO && !g.pal) {
            int a2hits = 0;
            for (int i = 0; i < probeN; i++) {
                uint8_t b2[12];
                float q2;
                a2hits += amol2Slice(&probe[(size_t)i * g.frameBytes() + (size_t)l * g.lineBytes], g.fmt, g.validSamples,
                                     g.lineSamples, b2, q2);
            }
            if (a2hits * 2 >= probeN) continue;
        }
        // median start-bit position: the anchor that prevents bit slips
        std::vector<float> pos;
        for (int i = 0; i < probeN; i++) {
            const float* o = &out[((size_t)i * all.size() + l * 2 + m) * kSliceOut];
            if (detected(o, m)) pos.push_back(o[1]);
        }
        if (pos.empty())   // set by hand, no clean run-in in the probe: where the slicer saw the line start
            for (int i = 0; i < probeN; i++) {
                const float* o = &out[((size_t)i * all.size() + l * 2 + m) * kSliceOut];
                if (o[0] > 0) pos.push_back(o[1]);
            }
        if (pos.empty()) { note(lineName(l) + ": set by hand, but no signal to slice there"); continue; }
        std::nth_element(pos.begin(), pos.begin() + pos.size() / 2, pos.end());
        float anchor = pos[pos.size() / 2];
        LineInfo li;
        li.index = l;
        lineOf(g, l, li.lineNo, li.field);
        li.mode = m;
        li.detectRate = rate[m];
        res.lines.push_back(li);
        jobs.push_back({l, m, 0.0f, anchor});
        char b[160];
        snprintf(b, sizeof b, "  line %d field %d: %s   signal %3.0f%%", li.lineNo, li.field,
                 m == MODE_CC ? "data at the caption rate (captions / XDS / StarSight)" : "Silent Radio (LED sign service)",
                 rate[m] * 100);
        note(b);
    }
    // --- AMOL I (48 bits at 64 x fH) and AMOL II (96 bits at 2.0 Mbit/s) --
    std::vector<LineInfo> amolLines;
    for (int l = 0; l < g.linesPerFrame; l++) {
        if (g.pal && forced(l) != LineForce::Amol) continue;
        bool used = false;
        for (auto& j : jobs) used |= j.line == l;
        if (used || (forced(l) != LineForce::Auto && forced(l) != LineForce::Amol)) continue;
        int hits1 = 0, hits2 = 0;
        for (int i = 0; i < probeN; i++) {
            const uint8_t* lp = &probe[(size_t)i * g.frameBytes() + (size_t)l * g.lineBytes];
            uint64_t bits;
            uint8_t b2[12];
            float q;
            hits1 += amolSlice(lp, g.fmt, g.validSamples, g.lineSamples, bits, q);
            hits2 += amol2Slice(lp, g.fmt, g.validSamples, g.lineSamples, b2, q);
        }
        bool is2 = hits2 > hits1 && hits2 * 2 >= probeN;
        if (!is2 && hits1 * 2 < probeN && forced(l) != LineForce::Amol) continue;
        LineInfo li;
        li.index = l;
        lineOf(g, l, li.lineNo, li.field);
        li.mode = MODE_AMOL;
        li.detectRate = (double)(is2 ? hits2 : hits1) / probeN;
        li.kind = is2 ? "AMOL II (Nielsen)" : "AMOL (Nielsen)";
        amolLines.push_back(li);
        char b[160];
        snprintf(b, sizeof b,
                 is2 ? "  line %d field %d: Nielsen AMOL II (96 bits at 2.00 Mbit/s)   signal %3.0f%%"
                     : "  line %d field %d: Nielsen AMOL I (48 bits at 64 x fH)   signal %3.0f%%",
                 li.lineNo, li.field, li.detectRate * 100);
        note(b);
    }
    // --- Gemstar 2x: frame code 10011101101 + 32 bits at 64 x fH ----------
    std::vector<LineInfo> gemLines;
    for (int l = 0; l < g.linesPerFrame; l++) {
        if (g.pal && forced(l) != LineForce::Gemstar) continue;
        if (forced(l) != LineForce::Auto && forced(l) != LineForce::Gemstar) continue;
        bool used = false;
        for (auto& j : jobs) used |= j.line == l;
        for (auto& a : amolLines) used |= a.index == l;
        if (used) continue;
        int hits = 0;
        for (int i = 0; i < probeN; i++) {
            uint8_t w[4];
            float q;
            hits += gemstarSlice2x(&probe[(size_t)i * g.frameBytes() + (size_t)l * g.lineBytes], g.fmt, g.validSamples,
                                   g.lineSamples, w, q) && q > 0.2f;
        }
        if (hits * 4 < probeN && forced(l) != LineForce::Gemstar) continue;
        LineInfo li;
        li.index = l;
        lineOf(g, l, li.lineNo, li.field);
        li.mode = MODE_GEMSTAR;
        li.detectRate = (double)hits / probeN;
        li.kind = "Gemstar";
        gemLines.push_back(li);
        char b[160];
        snprintf(b, sizeof b, "  line %d field %d: Gemstar 2x/1x (VCR Plus+ / Guide Plus+ data)   signal %3.0f%%", li.lineNo, li.field,
                 li.detectRate * 100);
        note(b);
    }
    // --- VITC time code: 90 bits at 115 / 116 x fH, a CRC on every line ---
    std::vector<LineInfo> vitcLines;
    for (int l = 0; l < g.linesPerFrame; l++) {
        if (forced(l) != LineForce::Auto && forced(l) != LineForce::Vitc) continue;
        bool used = false;
        for (auto& j : jobs) used |= j.line == l;
        for (auto& a : amolLines) used |= a.index == l;
        for (auto& a : gemLines) used |= a.index == l;
        if (used) continue;
        int hits = 0;
        for (int i = 0; i < probeN; i++) {
            VitcCode c;
            float q;
            hits += vitcSlice(&probe[(size_t)i * g.frameBytes() + (size_t)l * g.lineBytes], g.fmt, g.validSamples, g.lineSamples, g.pal, c, q);
        }
        if (hits * 10 < probeN * 3 && forced(l) != LineForce::Vitc) continue;
        LineInfo li;
        li.index = l;
        lineOf(g, l, li.lineNo, li.field);
        li.mode = MODE_VITC;
        li.detectRate = (double)hits / probeN;
        li.kind = "VITC time code";
        vitcLines.push_back(li);
        char b[160];
        snprintf(b, sizeof b, "  line %d field %d: VITC time code (90 bits at %d x fH)   signal %3.0f%%", li.lineNo, li.field,
                 g.pal ? 116 : 115, li.detectRate * 100);
        note(b);
    }
    // --- ТВ-информ (GOST R 50822-95): NRZ at fТ2 = 3.46875 MHz, 180 bits,
    // a pilot pulse (first bit = 1) + run-in clock recovery. Russian datacast
    // (ORT/Channel 1, SECAM); claimed before the 5.7 Mbit/s pass so these
    // lines are not mistaken for NABTS/WST.
    TviD8 d8;
    std::set<int> d8Rows;
    std::vector<int> rtrRows;
    std::vector<LineInfo> tviLines;
    std::vector<int> tviRates;              // per line: clock index (0 = fТ1, 1 = fТ2)
    std::vector<char> tviPairs;             // per line: sliced at fТ2, every bit doubled = really fТ1
    const float fs = g.lineSamples * (float)g.lineRate;
    auto tviT = [&](int rate) { return fs / kTviRateHz[rate]; };   // samples per bit
    // ГОСТ allows fТ1 (90 bits), fТ2 (180) and fТ3 (360); recordings show fТ1 and fТ2 lines side by
    // side (ORT 2002). fТ3 equals the teletext clock (444 x fH), so it is left to the teletext pass.
    // A line is tried at fТ1 first: an fТ2 line fails there (its common edge gap is half a bit),
    // while an fТ1 line would also pass at fТ2. A clock needs at least ~6 samples/bit; a lower
    // sample rate (e.g. a 910-sample TBC decode) cannot tell ТВ-информ from NTSC datacast.
    for (int l = 0; l < g.linesPerFrame; l++) {
        bool used = false, capJob = false;
        for (auto& j : jobs) capJob |= j.line == l;
        for (auto& a : amolLines) used |= a.index == l;
        for (auto& a : gemLines) used |= a.index == l;
        for (auto& a : vitcLines) used |= a.index == l;
        const LineForce fc = forced(l);
        if (l == vpsRow) continue;   // read as VPS in the frames of the recording
        {   // the other lines in the VPS format (an uplink's clock / name lines): no ТВ-информ, captions or data either
            bool isExtra = false;
            for (auto& e : vpsExtra) isExtra |= e.row == l;
            if (isExtra) continue;
        }
        // 625 lines: the fТ1 idle carrier (1010 at 1.73 MHz) also passes the caption-rate test
        // (live SECAM capture 2026, Channel 1 line 19), so a caption line is tried here too
        if (capJob && !(g.pal && fc == LineForce::Auto)) used = true;
        if (used || (fc != LineForce::Auto && fc != LineForce::TviT1 && fc != LineForce::TviT2 && fc != LineForce::TviT3)) continue;
        // a Russian SECAM service: on 525 lines only when set by hand (NHK 2001 line 21 is no ТВ-информ)
        if (!g.pal && fc == LineForce::Auto) continue;
        // The fT1 and D8 carriers can move to other rows after the probe.
        // Keep the normal line decoders enabled for rows without a D8 lock.
        if (TviD8::supported(g) && fc!=LineForce::TviT3) rtrRows.push_back(l);
        int d8Hits = TviD8::supported(g) && (fc == LineForce::Auto || fc == LineForce::TviT2)
            ? TviD8::probe(probe.data()+size_t(l)*g.lineBytes, probeN, (int)g.frameBytes()) : 0;
        if (d8Hits) d8Rows.insert(l);
        // fТ3 (RTR 2001): the header FB AC after the run-in is on every line, idle or not
        if (!d8Hits && ((g.pal && fc == LineForce::Auto && !capJob) || fc == LineForce::TviT3)) {
            const int h3 = tvi3TestLine(probe.data(), probeN, (size_t)g.frameBytes(), (size_t)l * g.lineBytes, g.fmt, g.validSamples, fs);
            if (h3 * 10 >= probeN * 3 || (fc == LineForce::TviT3 && h3 > 0)) {
                LineInfo li;
                li.index = l;
                lineOf(g, l, li.lineNo, li.field);
                li.mode = MODE_TVINFORM;
                li.detectRate = (double)h3 / probeN;
                li.kind = "TV-Inform fТ3, RTR (file transfer, 6.94 Mbit/s)";
                li.tviRate = 2;
                tviLines.push_back(li);
                tviRates.push_back(2);
                tviPairs.push_back(0);
                char b[200];
                snprintf(b, sizeof b, "  line %d field %d: ТВ-информ fТ3 (GOST R 50822-95, 6.9375 MHz, header FB AC)   signal %3.0f%%", li.lineNo,
                         li.field, li.detectRate * 100);
                note(b);
                continue;
            }
        }
        const TviLineTest tt = d8Hits ? TviLineTest{1,d8Hits,false} : tviTestLine(probe.data(), probeN, (size_t)g.frameBytes(), (size_t)l * g.lineBytes, g.fmt, g.validSamples, fs,
                                           fc == LineForce::TviT1 ? 0 : fc == LineForce::TviT2 ? 1 : -1, capJob);
        const int rate = tt.rate, hits = tt.hits;
        const bool pairs = tt.pairs;
        if (rate < 0) continue;
        if (capJob) {
            jobs.erase(std::remove_if(jobs.begin(), jobs.end(), [&](const SliceJob& j) { return j.line == l; }), jobs.end());
            res.lines.erase(std::remove_if(res.lines.begin(), res.lines.end(), [&](const LineInfo& li) {
                                return li.index == l && (li.mode == MODE_CC || li.mode == MODE_SILENT_RADIO);
                            }), res.lines.end());
            note(lineName(l) + ": the caption-rate signal is the ТВ-информ idle carrier");
        }
        LineInfo li;
        li.index = l;
        lineOf(g, l, li.lineNo, li.field);
        li.mode = MODE_TVINFORM;
        li.detectRate = (double)hits / probeN;
        li.kind = d8Hits ? "TV-Inform D8" : "TV-Inform";
        li.tviRate = pairs ? 0 : rate;
        tviLines.push_back(li);
        tviRates.push_back(rate);
        tviPairs.push_back(pairs);
        char b[200];
        snprintf(b, sizeof b, "  line %d field %d: ТВ-информ (GOST R 50822-95, fТ%d %.5f MHz, %d bits)   signal %3.0f%%", li.lineNo,
                 li.field, li.tviRate + 1, kTviRateHz[li.tviRate] / 1e6, kTviBits[li.tviRate], li.detectRate * 100);
        note(b);
    }
    // --- 5.7 Mbit/s lines: anything else with a signal is a candidate ------
    std::vector<FastLineJob> slowJobs;   // lines with teletext at the slower rate (slowwst.h), and NABTS ones too worn for the first reading
    std::vector<FastJob> fastJobs;
    std::vector<size_t> fastLine; // index into res.lines
    std::vector<int> testLines;   // line indices that carry test signals
    std::vector<int> gcrLines;    // line indices that carry ATSC/ITU-R BT.1124 GCR (line 19)
    {
        std::vector<int> cand;
        for (int l = 0; l < g.linesPerFrame; l++) {
            bool used = false;
            for (auto& j : jobs) used |= j.line == l;
            for (auto& a : amolLines) used |= a.index == l;
            for (auto& a : gemLines) used |= a.index == l;
            for (auto& a : tviLines) used |= a.index == l;
            for (auto& a : vitcLines) used |= a.index == l;
            if (forced(l) == LineForce::Test) { testLines.push_back(l); continue; }
            if (used || (forced(l) != LineForce::Auto && !fastByHand(l))) continue;
            if (fastByHand(l) && !g.pal) { cand.push_back(l); continue; }
            int sig = 0;
            for (int i = 0; i < probeN; i++) {
                float info[4];
                fd_prepare(&probe[(size_t)i * g.frameBytes() + (size_t)l * g.lineBytes], g.fmt, g.validSamples,
                           g.lineSamples, info);
                sig += info[3] > 0;
            }
            if (sig * 2 >= probeN && !g.pal) cand.push_back(l);   // 625 lines: teletext comes from the old engine
        }
        if (!cand.empty()) {
            progress(0, "Calibrating the 5.7 Mbit/s decoder (MLSE)");
            note("calibrating the 5.7 Mbit/s decoder on " + std::to_string(cand.size()) + " lines");
            const int calN = (int)std::min<int64_t>(frames, 300);
            std::vector<uint8_t> cbuf;
            int got = (int)vf.read(std::max<int64_t>(0, std::min<int64_t>(frames / 3, frames - calN)), calN, cbuf);
            std::map<int, FastCalib> calByLineNo; // lineNo -> best framing-2D calibration (for paired field recovery)
            std::vector<std::pair<int, double>> weakCand; // (lineIndex, syncRate)
            for (int l : cand) {
                int lno = 0, fl = 1;
                lineOf(g, l, lno, fl);
                if (forced(l) == LineForce::Auto && !g.pal) {
                    if (lno == 19 && looksLikeGcr(cbuf, got, g, l)) {
                        gcrLines.push_back(l);
                        note(fmt("  line %d field %d: GCR (Ghost Cancellation Reference, ITU-R BT.1124)", lno, fl));
                        continue;
                    }
                    if ((lno == 17 || lno == 18) && looksLikeTestSignal(probe, probeN, g, l)) {
                        testLines.push_back(l);
                        continue;
                    }
                }
                std::vector<const uint8_t*> ptr;
                for (int f = 0; f < got; f++) ptr.push_back(&cbuf[(size_t)f * g.frameBytes() + (size_t)l * g.lineBytes]);
                const char hk = handKind(l);
                if (hk != 'N' && !g.pal && fdLineRate(ptr, g) == 353) {
                    // teletext packets at the slower rate (slowwst.h): read once, with a channel model for every line
                    // (a line set by hand to 5.7 Mbit/s or WST 525 too: that names the signal, not its exact rate)
                    FastLineJob j;
                    j.index = l;
                    j.lineNo = lno;
                    j.field = fl;
                    j.kind = 'S';
                    j.rate = 353;
                    slowJobs.push_back(j);
                    LineInfo li;
                    li.index = l;
                    li.lineNo = lno;
                    li.field = fl;
                    li.mode = MODE_FAST;
                    li.detectRate = 1;
                    li.kind = "WST teletext";
                    res.lines.push_back(li);
                    note(fmt("line %d field %d: teletext at the slower rate, 353 x fH (%.3f Mbit/s)", lno, fl, 353 * g.lineRate / 1e6));
                    continue;
                }
                FastCalib c = fdCalibrate(ptr, g, 0, hk);
                if (!c.ok || (c.syncRate < 0.35 && !fastByHand(l))) {
                    char b[128];
                    snprintf(b, sizeof b, "line index %d: no 5.7 Mbit/s sync (best %.0f%%)", l, c.syncRate * 100);
                    note(b);
                    if (fastByHand(l)) note(lineName(l) + ": set by hand to " + lineForceName(forced(l)) + ", but no packet sync found");
                    else {
                        weakCand.push_back({l, c.syncRate});
                        if (looksLikeTestSignal(probe, probeN, g, l)) testLines.push_back(l);
                    }
                    continue;
                }
                if (c.kind == 'X') calByLineNo[lno] = c;
                FastJob fj;
                fj.line = l;
                fj.phi = c.phi;
                fj.spb = c.spb;
                memcpy(fj.H, c.H, sizeof fj.H);
                fastJobs.push_back(fj);
                LineInfo li;
                li.index = l;
                lineOf(g, l, li.lineNo, li.field);
                li.mode = MODE_FAST;
                li.detectRate = c.syncRate;
                li.kind = c.kind == 'N' ? "NABTS" : c.kind == 'W' ? "WST teletext" : "Encrypted datacast (5.7 Mbit/s, framing 2D)";
                if (hk) note(lineName(l) + ": set by hand to " + lineForceName(forced(l)));
                fastLine.push_back(res.lines.size());
                res.lines.push_back(li);
                char b[200];
                snprintf(b, sizeof b,
                         "line %d field %d: MLSE calibrated, %.1f x fH (%.3f Mbit/s), sync on %.0f%% of lines, kind %c, "
                         "NABTS header valid %.0f%%",
                         li.lineNo, li.field, c.rate, c.rate * g.lineRate / 1e6, c.syncRate * 100, c.kind, c.headerOk * 100);
                note(b);
            }
            // Paired-field recovery: if one field of a framing-2D line (e.g. Wink L15 f2) calibrated cleanly,
            // also decode the opposite field (L15 f1) using its channel model so odd/even CI interleave seamlessly.
            for (auto& wc : weakCand) {
                int l = wc.first, lno = 0, fl = 1;
                lineOf(g, l, lno, fl);
                auto it = calByLineNo.find(lno);
                if (it == calByLineNo.end()) {
                    // NBC Teletext of 9, 13 and 14 December 1983: 3, 1 and 3 of the 4 lines were lost here, though the
                    // second reading finds a good prefix on nine of ten of their packets
                    if (!fdIsNabts(vf, l)) continue;
                    testLines.erase(std::remove(testLines.begin(), testLines.end(), l), testLines.end());
                    FastLineJob j;
                    j.index = l;
                    j.lineNo = lno;
                    j.field = fl;
                    j.kind = 'N';
                    slowJobs.push_back(j);
                    LineInfo li;
                    li.index = l;
                    li.lineNo = lno;
                    li.field = fl;
                    li.mode = MODE_FAST;
                    li.detectRate = wc.second;
                    li.kind = "NABTS";
                    res.lines.push_back(li);
                    note(fmt("line %d field %d: NABTS packets when read with a channel for every line", lno, fl));
                    continue;
                }
                // Remove from testLines if it was provisionally added there
                testLines.erase(std::remove(testLines.begin(), testLines.end(), l), testLines.end());
                const FastCalib& c = it->second;
                FastJob fj;
                fj.line = l;
                fj.phi = c.phi;
                fj.spb = c.spb;
                memcpy(fj.H, c.H, sizeof fj.H);
                fastJobs.push_back(fj);
                LineInfo li;
                li.index = l;
                li.lineNo = lno;
                li.field = fl;
                li.mode = MODE_FAST;
                li.detectRate = wc.second;
                li.kind = "Encrypted datacast (5.7 Mbit/s, framing 2D)";
                fastLine.push_back(res.lines.size());
                res.lines.push_back(li);
                note(fmt("line %d field %d: paired with opposite field for 5.7 Mbit/s framing-2D decoding", lno, fl));
            }
        }
    }
    std::vector<size_t> amolLine; // index into res.lines
    for (auto& a : amolLines) { amolLine.push_back(res.lines.size()); res.lines.push_back(a); }
    std::vector<size_t> gemLine; // index into res.lines
    for (auto& a : gemLines) { gemLine.push_back(res.lines.size()); res.lines.push_back(a); }
    std::vector<size_t> tviLine; // index into res.lines
    for (auto& a : tviLines) { tviLine.push_back(res.lines.size()); res.lines.push_back(a); }
    std::vector<size_t> vitcLine; // index into res.lines
    for (auto& a : vitcLines) { vitcLine.push_back(res.lines.size()); res.lines.push_back(a); }
    for (int l : gcrLines) {
        LineInfo li;
        li.index = l;
        lineOf(g, l, li.lineNo, li.field);
        li.mode = MODE_TEST;
        li.detectRate = 1;
        li.kind = "GCR (Ghost Cancellation Reference)";
        res.lines.push_back(li);
    }
    for (int l : testLines) {
        // numbered from the field sync: the sync and the picture lines are no test signals
        if (tvNotVbi(g, l)) continue;
        LineInfo li;
        li.index = l;
        lineOf(g, l, li.lineNo, li.field);
        li.mode = MODE_TEST;
        li.detectRate = 1;
        li.kind = "Test signal (VITS)";
        res.lines.push_back(li);
    }
    std::vector<std::vector<AmolWord>> amolWords(amolLine.size());
    std::vector<std::vector<Amol2Word>> amol2Words(amolLine.size());
    std::vector<std::vector<GemstarWord>> gemWords(gemLine.size());
    std::vector<std::vector<TviWord>> tviWords(tviLine.size());
    std::vector<std::unique_ptr<Tvi3Slicer>> tvi3(tviLine.size());   // fТ3 lines: MLSE slicer each
    for (size_t a = 0; a < tviLine.size(); a++)
        if (tviRates[a] == 2) tvi3[a] = std::make_unique<Tvi3Slicer>(fs);
    // fТ1 lines also on a fixed bit grid: a Hamming stream that runs over several lines (tviJoin)
    std::vector<std::unique_ptr<TviGridSlicer>> tviGrid(tviLine.size());
    for (size_t a = 0; a < tviLine.size(); a++)
        if (tviRates[a] != 2 && !d8Rows.count(res.lines[tviLine[a]].index)) tviGrid[a] = std::make_unique<TviGridSlicer>(fs / kTviRateHz[0]);   // (fТ2 too: tviJoin keeps fТ1 codewords only)
    auto decodeClock = [&]() {
        // a ТВ-информ guess that is the time code line (ORT 2001, sample.vbi line 6: sliced at fТ2 it passes)
        // ... or a line no service took (ORT 07.03.1999, test.vbi line 6: the 5 MHz symbols look like 5 Mbit/s data)
        if (g.pal)
            for (int l = 0; l < g.linesPerFrame; l++) {
                LineInfo* tli = nullptr;
                bool other = false;
                for (auto& li : res.lines)
                    if (li.index == l) {
                        // On RTR a valid clock can pass the CC rate probe, then
                        // be provisionally labelled a test signal.
                        if (li.mode == MODE_TVINFORM ||
                            (forced(l) == LineForce::Auto && li.kind.rfind("Test signal",0) == 0))
                            tli = &li;
                        else other = true;
                    }
                if (forced(l) != LineForce::Auto || (other && !tli) || (tli && tli->kind.rfind("TV-Inform fТ1, Hamming", 0) == 0)) continue;
                if (!tvTimeProbe(vf, l)) continue;
                TvTimeCode tc;
                if (!tvTimeDecode(vf, l, opt.maxFrames, tc, opt.cancel)) continue;
                if (tli) {
                    int ln = tli->lineNo, fl = tli->field;
                    res.tvinform.erase(std::remove_if(res.tvinform.begin(), res.tvinform.end(), [&](const TviStream& t) {
                                           return !t.joined && !t.words.empty() && t.words[0].lineNo == ln && t.words[0].field == fl;
                                       }), res.tvinform.end());
                } else {
                    res.lines.push_back(LineInfo());
                    tli = &res.lines.back();
                    tli->index = l;
                    lineOf(g, l, tli->lineNo, tli->field);
                    tli->detectRate = 1;
                }
                tli->mode = MODE_TEST + 1;
                tli->kind = "Time code (1 MHz burst + 25 symbols a second)";
                res.timeCode = tc.report;
                for (auto& r : tc.report) note(r);
                break;
            }
    };
    if (jobs.empty() && fastJobs.empty() && amolLine.empty() && gemLine.empty() && tviLine.empty() && vitcLine.empty()) {
        if (g.pal) {   // the old engine may still find teletext, VPS, Syster ...
            decodeClock();
            if (!runLegacy(res, opt, path, note, err)) return false;
            liveTeletext(res, opt, path, note);
            applyVps(res, opt, path, vpsRow, vpsFile, vpsRate, vpsExtra);   // after the teletext: its clock goes in the VPS report
            applyVideocrypt(res, opt, path, vcStreams);
            applyAntiope(res, opt, path, antiope);
            recheckCharset(res, note);
            res.totalSeconds = now() - t0;
            saveAnalysis(res, opt, path);
            return true;
        }
        // nothing to decode: still a result, so the recording window and its VBI line viewer open
        note("no data lines found");
        res.totalSeconds = now() - t0;
        saveAnalysis(res, opt, path);
        return true;
    }

    // --- phase calibration ----------------------------------------------
    // Tape group delay shifts the best sampling point. Try offsets on a
    // contiguous stretch and keep the one giving most CRC-valid StarSight
    // packets (or, for caption lines, the best parity ratio).
    {
        progress(0, "Calibrating the sampling phase");
        note("calibrating the sampling phase");
        const int calN = (int)std::min<int64_t>(frames, 2400);
        const int64_t calStart = std::max<int64_t>(0, std::min<int64_t>(frames / 3, frames - calN));
        std::vector<uint8_t> cbuf;
        int got = (int)vf.read(calStart, calN, cbuf);
        std::vector<float> phases;
        for (int k = -6; k <= 12; k++) phases.push_back(k * 0.05f);
        std::vector<SliceJob> cj;
        std::vector<int> cjJob;
        for (size_t j = 0; j < jobs.size(); j++)
            if (jobs[j].mode == MODE_CC)
                for (float ph : phases) { cj.push_back({jobs[j].line, MODE_CC, ph, jobs[j].anchor}); cjJob.push_back((int)j); }
        if (!cj.empty() && got > 0 && cpu->run(cbuf.data(), got, g, cj, out, err)) {
            std::map<int, std::vector<double>> score; // lineNo -> per phase
            for (size_t pi = 0; pi < phases.size(); pi++) {
                std::map<int, std::vector<uint8_t>> bytes;
                for (int f = 0; f < got; f++)
                    for (size_t c = pi; c < cj.size(); c += phases.size()) {
                        const float* o = &out[((size_t)f * cj.size() + c) * kSliceOut];
                        uint8_t by[2] = {0, 0};
                        for (int k = 0; k < 16; k++) by[k >> 3] |= (o[4 + k] > 0) << (k & 7);
                        auto& v = bytes[res.lines[cjJob[c]].lineNo];
                        v.push_back(by[0]);
                        v.push_back(by[1]);
                    }
                for (auto& kv : bytes) {
                    auto& sc = score[kv.first];
                    sc.resize(phases.size());
                    sc[pi] = ssCountGoodPackets(kv.second) + 0.5 * ccParityRatio(kv.second, {});
                }
            }
            for (auto& kv : score) {
                auto& sc = kv.second;
                size_t best = 6; // phase 0
                double bv = -1;
                for (size_t pi = 0; pi < sc.size(); pi++) {
                    double v = sc[pi] + 0.5 * ((pi ? sc[pi - 1] : sc[pi]) + (pi + 1 < sc.size() ? sc[pi + 1] : sc[pi]));
                    if (v > bv + 1e-9) { bv = v; best = pi; }
                }
                for (size_t j = 0; j < jobs.size(); j++)
                    if (jobs[j].mode == MODE_CC && res.lines[j].lineNo == kv.first) jobs[j].phase = phases[best];
                char b[128];
                snprintf(b, sizeof b, "line %d: sampling phase %+.2f bit (score %.1f)", kv.first, phases[best], sc[best]);
                note(b);
            }
        }
    }

    // --- main pass --------------------------------------------------------
    std::map<std::pair<int, int>, Stream> streams;
    for (auto& li : res.lines) {
        if (li.mode != MODE_CC && li.mode != MODE_SILENT_RADIO) continue;
        auto& s = streams[{li.lineNo, li.mode}];
        s.lineNo = li.lineNo;
        s.mode = li.mode;
    }
    const int chunk = (int)std::max<int64_t>(64, (64LL << 20) / g.frameBytes());
    const std::string mainMsg = "decoding " + std::to_string(frames) + " frames on " +
                                (opt.gpu && res.slicerName.rfind("GPU", 0) == 0 ? "the GPU" : "the processor");
    note(mainMsg);
    progress(0, mainMsg);
    std::vector<uint8_t> buf;
    std::vector<VitcCode> vitcAll;
    double sliceTime = 0;
    for (int64_t f0 = 0; f0 < frames; f0 += chunk) {
        if (opt.cancel && *opt.cancel) { err = "cancelled"; return false; }
        int64_t want = std::min<int64_t>(chunk, frames - f0);
        int got = (int)vf.read(f0, want, buf);
        if (got <= 0) break;
        if (!rtrRows.empty())
            for (int f = 0; f < got; ++f)
                for (int l : rtrRows)
                    d8.feed(buf.data()+size_t(f)*g.frameBytes()+size_t(l)*g.lineBytes, l, tvLineOf(g,l), f0+f,
                            forced(l) != LineForce::TviT2, forced(l) != LineForce::TviT1);
        double ts = now();
        if (!jobs.empty() && !slicer->run(buf.data(), got, g, jobs, out, err)) return false;
        if (!fastJobs.empty()) {
            std::vector<uint8_t> fbits;
            std::string ferr;
            if (!slicer->runFast(buf.data(), got, g, fastJobs, fbits, ferr)) {
                note("GPU MLSE failed, using CPU: " + ferr);
                cpu->runFast(buf.data(), got, g, fastJobs, fbits, ferr);
            }
            for (int f = 0; f < got; f++)
                for (size_t j = 0; j < fastJobs.size(); j++) {
                    const uint8_t* b = &fbits[((size_t)f * fastJobs.size() + j) * kFastBits];
                    char kind;
                    int pos, e;
                    if (!fdFindSync(b, kFastBits, kind, pos, e, handKind(fastJobs[j].line))) continue;
                    FastPacket pk = fdMakePacket(b, kFastBits, kind, pos, e);
                    const LineInfo& li = res.lines[fastLine[j]];
                    pk.frame = f0 + f;
                    pk.lineNo = li.lineNo;
                    pk.field = li.field;
                    res.fastPackets.push_back(std::move(pk));
                }
        }
        for (size_t a = 0; a < amolLine.size(); a++) {
            const LineInfo& li = res.lines[amolLine[a]];
            const bool is2 = li.kind.rfind("AMOL II", 0) == 0;
            for (int f = 0; f < got; f++) {
                const uint8_t* lp = &buf[(size_t)f * g.frameBytes() + (size_t)li.index * g.lineBytes];
                if (is2) {
                    Amol2Word w;
                    if (!amol2Slice(lp, g.fmt, g.validSamples, g.lineSamples, w.bytes, w.quality)) continue;
                    w.frame = f0 + f;
                    amol2Words[a].push_back(w);
                } else {
                    AmolWord w;
                    if (!amolSlice(lp, g.fmt, g.validSamples, g.lineSamples, w.bits, w.quality)) continue;
                    w.frame = f0 + f;
                    amolWords[a].push_back(w);
                }
            }
        }
        for (size_t a = 0; a < gemLine.size(); a++) {
            const LineInfo& li = res.lines[gemLine[a]];
            for (int f = 0; f < got; f++) {
                const uint8_t* p = &buf[(size_t)f * g.frameBytes() + (size_t)li.index * g.lineBytes];
                GemstarWord w;
                w.frame = f0 + f;
                if (gemstarSlice2x(p, g.fmt, g.validSamples, g.lineSamples, w.b, w.quality)) w.x2 = true;
                else if (gemstarSlice1x(p, g.fmt, g.validSamples, g.lineSamples, w.b, w.ok)) w.x2 = false, w.quality = 1;
                else continue;
                gemWords[a].push_back(w);
            }
        }
        for (size_t a = 0; a < tviLine.size(); a++) {
            const LineInfo& li = res.lines[tviLine[a]];
            if (d8Rows.count(li.index)) continue;
            if (tvi3[a]) {
                for (int f = 0; f < got; f++)
                    tvi3[a]->add(&buf[(size_t)f * g.frameBytes() + (size_t)li.index * g.lineBytes], g.fmt, g.validSamples, f0 + f, li.lineNo, li.field);
                continue;
            }
            if (tviGrid[a])
                for (int f = 0; f < got; f++)
                    tviGrid[a]->add(&buf[(size_t)f * g.frameBytes() + (size_t)li.index * g.lineBytes], g.fmt, g.validSamples, f0 + f, li.lineNo, li.field);
            for (int f = 0; f < got; f++) {
                TviWord w;
                if (!tviSlice(&buf[(size_t)f * g.frameBytes() + (size_t)li.index * g.lineBytes], g.fmt, g.validSamples,
                              tviT(tviRates[a]), kTviBits[tviRates[a]], w.bytes, w.quality))
                    continue;
                if (tviPairs[a]) w.bytes = tviCollapse(w.bytes, kTviBits[1]);
                w.frame = f0 + f;
                w.lineNo = li.lineNo;
                w.field = li.field;
                tviWords[a].push_back(std::move(w));
            }
        }
        for (size_t a = 0; a < vitcLine.size(); a++) {
            const LineInfo& li = res.lines[vitcLine[a]];
            for (int f = 0; f < got; f++) {
                VitcCode c;
                float q;
                if (!vitcSlice(&buf[(size_t)f * g.frameBytes() + (size_t)li.index * g.lineBytes], g.fmt, g.validSamples, g.lineSamples, g.pal, c, q))
                    continue;
                c.frame = f0 + f;
                c.lineNo = li.lineNo;
                c.field = li.field;
                vitcAll.push_back(c);
            }
        }
        sliceTime += now() - ts;
        for (int f = 0; f < got; f++)
            for (size_t j = 0; j < jobs.size(); j++) {
                const LineInfo& li = res.lines[j];
                const float* o = &out[((size_t)f * jobs.size() + j) * kSliceOut];
                Stream& s = streams[{li.lineNo, li.mode}];
                // keep weak lines too: soft confidences let the CRC repair them
                bool ok = li.mode == MODE_CC ? o[0] > 0 : detected(o, li.mode);
                uint8_t by[2] = {0, 0};
                for (int k = 0; k < 16; k++) {
                    // Silent Radio keeps a line without its preamble too, as an erasure: two bytes per
                    // field always, so the copies of a packet stay aligned; its bits count for little
                    float v = ok ? o[4 + k] : li.mode == MODE_SILENT_RADIO && o[0] > 0 ? 0.05f * o[4 + k] : 0.0f;
                    int bit = v > 0;
                    if (li.mode == MODE_CC) by[k >> 3] |= bit << (k & 7);
                    else by[k >> 3] |= bit << (7 - (k & 7));
                    if (li.mode == MODE_CC) s.soft.conf.push_back(std::fabs(v));
                    else s.soft.conf.push_back(std::max(-2.0f, std::min(2.0f, v)));   // signed, MSB first
                }
                for (int k = 0; k < 2; k++) {
                    s.soft.bytes.push_back(by[k]);
                    s.valid.push_back(ok);
                    s.field.push_back((uint8_t)li.field);
                }
                s.frame.push_back(f0 + f);
            }
        progress((double)(f0 + got) / frames, mainMsg);
        if (opt.count) opt.count(f0 + got, frames);
    }
    res.sliceSeconds = sliceTime;

    // --- per stream decoding ------------------------------------------
    progress(1.0, "Decoding the services");
    note("decoding the services");
    // --- 5.7 Mbit/s lines: the kind is what the line actually delivered -----
    // Calibration looks at a few hundred lines; noise and teletext lines can
    // throw up stray syncs of another kind. Per line: the majority kind wins,
    // NABTS must have mostly valid Hamming headers, the rest is dropped.
    std::map<std::pair<int, int>, char> lineKind; // (line, field) -> N W X, E = NABTS sync with a foreign header, ? = unclear
    std::map<std::pair<int, int>, char> handLine; // (line, field) -> the kind set by hand (N / W)
    for (auto& fj : fastJobs)
        if (char hk = handKind(fj.line)) { int ln, fl; lineOf(g, fj.line, ln, fl); handLine[{ln, fl}] = hk; }
    if (!res.fastPackets.empty()) {
        std::map<std::pair<int, int>, std::map<char, int>> kinds;   // (line, field) -> kind -> packets
        std::map<std::pair<int, int>, std::pair<int, int>> ham;     // NABTS header bytes valid / all
        std::map<std::pair<int, int>, int64_t> fill2d;               // AA / 55 bytes after the sync and header
        for (auto& p : res.fastPackets) {
            kinds[{p.lineNo, p.field}][p.kind]++;
            for (size_t b = 5; b < p.bytes.size() && b < 37; b++) fill2d[{p.lineNo, p.field}] += p.bytes[b] == 0xAA || p.bytes[b] == 0x55;
            if (p.kind == 'N') {   // the whole 5-byte prefix must be Hamming 8/4
                bool all = p.bytes.size() >= 8;
                for (int b = 3; b < 8 && all; b++) all = hamming84(p.bytes[b]) >= 0;
                auto& h = ham[{p.lineNo, p.field}];
                h.first += all;
                h.second++;
            }
        }
        // WST (55 55 27) and NABTS (55 55 E7) differ in the last sync bit only and
        // both start with Hamming bytes: on a noisy tape one passes for the other.
        // The recording decides, a line keeps its own kind only by a clear margin.
        int totN = 0, totW = 0;
        for (auto& kv : kinds) { totN += kv.second['N']; totW += kv.second['W']; }
        const char family = totW > totN ? 'W' : 'N';
        for (auto& kv : kinds) {
            int nN = kv.second['N'], nW = kv.second['W'], nX = kv.second['X'], all = nN + nW + nX;
            char best = nX > nN + nW ? 'X' : nN > 0.8 * (nN + nW) ? 'N' : nW > 0.8 * (nN + nW) ? 'W' : family;
            auto h = ham[kv.first];
            if (best == 'N' && h.second && (double)h.first / h.second < 0.3) best = 'E';
            if (best == 'X' ? nX * 2 < all : (nN + nW) * 2 < all) best = '?'; // no clear kind
            // a test signal with a chroma packet passes the AA AA B4 (or 55 55 27) sync: the 3.58 MHz subcarrier
            // sliced at 5.73 Mbit/s is 1010.., so its "payload" is half AA/55 (CBS 1997 line 18, WVIZ 1995 lines
            // 19/20: the same waveform); real 2D data has ~0.3 such bytes a packet, WST/NABTS bytes with odd parity none
            if (all && (double)fill2d[kv.first] / all >= 8) best = 'T';
            if (best == 'E' || best == '?')
                for (auto& li : res.lines) {
                    if (li.mode != MODE_FAST || li.lineNo != kv.first.first || li.field != kv.first.second) continue;
                    if (fdIsNabts(vf, li.index)) { best = 'N'; break; }
                    if (fdIsWst(vf, li.index)) { best = 'W'; break; }
                }
            auto hand = handLine.find(kv.first);
            if (hand != handLine.end()) best = hand->second;   // set by hand: no vote
            char b[220];
            snprintf(b, sizeof b, "5.7 Mbit/s line %d field %d: NABTS %d, WST %d, 2D %d packets; NABTS prefix valid in %.0f%%, AA/55 bytes %.1f a packet -> %c",
                     kv.first.first, kv.first.second, nN, nW, nX, h.second ? 100.0 * h.first / h.second : 0.0, all ? (double)fill2d[kv.first] / all : 0.0, best);
            note(b);
            lineKind[kv.first] = best;
            for (auto& li : res.lines)
                if (li.mode == MODE_FAST && li.lineNo == kv.first.first && li.field == kv.first.second)
                    li.kind = best == 'N' ? "NABTS" : best == 'W' ? "WST teletext" : best == 'X' ? "Encrypted datacast (5.7 Mbit/s, framing 2D)"
                            : best == 'T' ? "Test signal (VITS)" : best == 'E' ? "Encrypted datacast (5.7 Mbit/s, NABTS sync, no NABTS header)" : "5.7 Mbit/s data (unknown)";
        }
        // same bytes from the sync on: a WST/NABTS packet takes its line's kind
        for (auto& p : res.fastPackets) {
            char k = lineKind[{p.lineNo, p.field}];
            if ((k == 'N' || k == 'W') && (p.kind == 'N' || p.kind == 'W')) p.kind = k;
        }
        size_t before = res.fastPackets.size();
        res.fastPackets.erase(std::remove_if(res.fastPackets.begin(), res.fastPackets.end(),
                                             [&](const FastPacket& p) { return lineKind[{p.lineNo, p.field}] != p.kind; }),
                              res.fastPackets.end());
        if (before != res.fastPackets.size())
            note("5.7 Mbit/s: " + std::to_string(before - res.fastPackets.size()) + " packets of a kind foreign to their line dropped");
    }
    for (auto& j : slowJobs)
        if (j.kind == 'N') lineKind[{j.lineNo, j.field}] = 'N';
    // --- Japanese teletext in a 27 MHz 8-bit capture (GV-USB2, Hauppauge USB-Live2): read by the JTES Decoder
    // receiver (jtesrx.cpp) instead of the general 5.7 Mbit/s reading, which misses most of these packets
    JtesRecRead jtesRx;
    bool jtesOwn = false;
    if (opt.probeOnly) {}
    else if (opt.jtesHow && !opt.jtesHow->slots.empty()) { jtesRx = *opt.jtesHow; jtesOwn = true; }
    else if (opt.jtesProbe) {
        // JTES lines look like 'E' (NABTS sync, foreign header) to the first reading, on a weak GV-USB2 tape like
        // 'X' (framing 2D: NHK 2001-10-18): only they and their neighbours
        std::vector<int> eSlots;
        for (int l = 0; l < g.linesPerFrame; l++) {
            int ln, fl;
            lineOf(g, l, ln, fl);
            auto it = lineKind.find({ln, fl});
            if (it != lineKind.end() && (it->second == 'E' || it->second == 'X') && !handLine.count({ln, fl})) eSlots.push_back(l % (g.linesPerFrame / 2));
        }
        // a probe of a few hundred rows: on the processor (on the graphics card its small calls cost more than the work:
        // tbs star wars test.vbi 2-4 s against 0.2 s); the reading of a JTES recording itself goes where chosen
        std::unique_ptr<Slicer> probeSl = makeCpuSlicer(opt.threads);
        if (!eSlots.empty() && jtesProbeRecording(vf, *probeSl, opt.cancel, jtesRx, eSlots)) {
            jtesOwn = true;
            if (opt.jtesFound) *opt.jtesFound = jtesRx;
        }
    }
    std::set<std::pair<int, int>> jtesLines;
    if (jtesOwn) {
        note(jtesRx.why);
        for (int s : jtesRx.slots)
            for (int l : {s, s + 12}) {
                int ln, fl;
                lineOf(g, l, ln, fl);
                if (!handLine.count({ln, fl})) jtesLines.insert({ln, fl});   // a line set by hand keeps its kind
            }
    }
    // --- 5.7 Mbit/s: second reading with a channel model fitted to every line
    if ((!lineKind.empty() && !getenv("TR_FIRST_MLSE")) || !slowJobs.empty()) {
        std::vector<FastLineJob> sj = slowJobs;
        for (auto& fj : fastJobs) {
            FastLineJob j;
            j.index = fj.line;
            lineOf(g, fj.line, j.lineNo, j.field);
            auto it = lineKind.find({j.lineNo, j.field});
            if (it == lineKind.end() || !strchr("NWXE", it->second)) continue;
            if (jtesLines.count({j.lineNo, j.field})) continue;   // read by the JTES receiver below
            j.kind = it->second;
            j.byHand = handLine.count({j.lineNo, j.field}) > 0;
            if (j.kind == 'X') { // the line's service bytes (3 % of its packets or more)
                std::map<int, int> sv;
                int tot = 0;
                static const uint8_t cyc[8] = {0x8B, 0x9C, 0x4D, 0xC6, 0x17, 0xE8, 0x39, 0x5A};
                int inCycle = 0;
                for (auto& p : res.fastPackets)
                    if (p.lineNo == j.lineNo && p.field == j.field && p.bytes.size() > 4) {
                        sv[p.bytes[3]]++;
                        tot++;
                        inCycle += std::find(cyc, cyc + 8, p.bytes[4]) != cyc + 8;
                    }
                for (auto& kv : sv)
                    if (kv.second * 100 >= tot * 2) j.services.push_back(kv.first);
                j.cycle8 = inCycle * 2 > tot;
            }
            sj.push_back(j);
        }
        if (!sj.empty()) {
            const std::string msg = "5.7 Mbit/s: reading again with a per-line channel model (MLSE)";
            note(msg);
            double ts = now();
            std::vector<std::pair<int, int>> rejected;
            auto pk = fdSecondPass(vf, sj, opt.threads, opt.cancel, [&](double x) { progress(x, msg); }, note, &rejected,
                                   opt.gpu && res.slicerName.rfind("GPU", 0) == 0);
            if (opt.cancel && *opt.cancel) { err = "cancelled"; return false; }
            std::set<std::pair<int, int>> redone(rejected.begin(), rejected.end());
            for (auto& p : pk) redone.insert({p.lineNo, p.field});
            for (auto& r : rejected) {
                lineKind[r] = '?';
                for (auto& li : res.lines)
                    if (li.mode == MODE_FAST && li.lineNo == r.first && li.field == r.second) li.kind = "5.7 Mbit/s data (unknown)";
            }
            res.fastPackets.erase(std::remove_if(res.fastPackets.begin(), res.fastPackets.end(),
                                                 [&](const FastPacket& p) { return redone.count({p.lineNo, p.field}) > 0; }),
                                  res.fastPackets.end());
            res.fastPackets.insert(res.fastPackets.end(), pk.begin(), pk.end());
            std::stable_sort(res.fastPackets.begin(), res.fastPackets.end(), [](const FastPacket& a, const FastPacket& b) {
                if (a.frame != b.frame) return a.frame < b.frame;
                if (a.field != b.field) return a.field < b.field;
                return a.lineNo < b.lineNo;
            });
            char b[120];
            snprintf(b, sizeof b, "5.7 Mbit/s second reading: %.1f s", now() - ts);
            note(b);
        }
    }
    if (jtesOwn) {
        const std::string msg = "Japanese teletext: reading the lines with the JTES receiver";
        note(msg);
        double ts = now();
        JtesRxStats st;
        std::vector<FastPacket> pk;
        std::string jerr;
        if (!jtesReadRecording(vf, jtesRx, frames, *slicer, opt.cancel, [&](double x) { progress(x, msg); }, pk, jerr, &st)) {
            err = "Japanese teletext receiver: " + jerr;
            return false;
        }
        if (opt.cancel && *opt.cancel) { err = "cancelled"; return false; }
        note("JTES receiver on " + res.slicerName);
        note(fmt("JTES receiver: %lld lines read, %lld packets (%lld at once, %lld refined, %lld by a wide timing search), %lld idle; %.1f s",
                 (long long)st.scanned, (long long)pk.size(), (long long)st.found, (long long)st.refined, (long long)st.wide,
                 (long long)st.idle, now() - ts));
        pk.erase(std::remove_if(pk.begin(), pk.end(), [&](const FastPacket& p) { return handLine.count({p.lineNo, p.field}) > 0; }), pk.end());
        std::map<std::pair<int, int>, int64_t> per;
        for (auto& p : pk) per[{p.lineNo, p.field}]++;
        // the receiver's lines replace whatever the general reading made of them
        res.fastPackets.erase(std::remove_if(res.fastPackets.begin(), res.fastPackets.end(),
                                             [&](const FastPacket& p) { return jtesLines.count({p.lineNo, p.field}) > 0; }),
                              res.fastPackets.end());
        res.fastPackets.insert(res.fastPackets.end(), pk.begin(), pk.end());
        std::stable_sort(res.fastPackets.begin(), res.fastPackets.end(), [](const FastPacket& a, const FastPacket& b) {
            if (a.frame != b.frame) return a.frame < b.frame;
            if (a.field != b.field) return a.field < b.field;
            return a.lineNo < b.lineNo;
        });
        for (auto& kv : per) {
            if (kv.second * 100 < frames) continue;   // under 1 % of the frames: a stray packet, not a JTES line
            lineKind[kv.first] = 'E';
            LineInfo* li = nullptr;
            for (auto& x : res.lines)
                if (x.lineNo == kv.first.first && x.field == kv.first.second) li = &x;
            if (!li) {
                res.lines.push_back(LineInfo());
                li = &res.lines.back();
                for (int l = 0; l < g.linesPerFrame; l++) {
                    int ln, fl;
                    lineOf(g, l, ln, fl);
                    if (ln == kv.first.first && fl == kv.first.second) li->index = l;
                }
                li->lineNo = kv.first.first;
                li->field = kv.first.second;
            }
            li->mode = MODE_FAST;
            li->detectRate = std::min(1.0, (double)kv.second / std::max<int64_t>(1, frames));
            li->kind = "Japanese teletext (JTES)";
        }
    }
    if (!res.fastPackets.empty()) {
        note("5.7 Mbit/s data: " + std::to_string(res.fastPackets.size()) + " packets");
        auto crcLines = fd2dCrc(res.fastPackets);
        for (auto& l : crcLines) note(l);
        FastReport fr = fdReport(res.fastPackets);
        res.fastReport = fr.lines;
        res.fastReport.insert(res.fastReport.begin() + std::min<size_t>(1, res.fastReport.size()), crcLines.begin(), crcLines.end());
        res.fastText = fr.text;
        for (auto& rl : res.fastReport) {
            if (rl.rfind("Wink Interactive TV", 0) == 0) {
                for (auto& li : res.lines)
                    if (li.mode == MODE_FAST && li.kind.rfind("Encrypted datacast", 0) == 0)
                        li.kind = "Wink Interactive TV (5.7 Mbit/s)";
                break;
            }
        }
        // Japanese teletext: the "NABTS sync, foreign header" lines carry (272,190) codewords
        if (jtesDecode(res.fastPackets, res.jtes)) {
            for (auto& l : res.jtes.report) note(l);
            std::set<std::pair<int, int>> jl;
            for (auto& pk : res.fastPackets)
                if (pk.kind == 'E') jl.insert({pk.lineNo, pk.field});
            for (auto& li : res.lines)
                if (li.mode == MODE_FAST && jl.count({li.lineNo, li.field})) li.kind = "Japanese teletext (JTES)";
            res.fastReport.insert(res.fastReport.end(), res.jtes.report.begin(), res.jtes.report.end());
        }
        // 525-line VITS on line 17/18 can occasionally false-sync as WST with 0 valid pages and 0 readable rows:
        // demote such lines to Test signal (VITS) so they don't show up as bogus teletext.
        if (!g.pal && res.teletext.pages == 0 && res.fastText.empty()) {
            bool demoted = false;
            for (auto& li : res.lines) {
                if (li.mode == MODE_FAST && li.kind == "WST teletext" && (li.lineNo == 17 || li.lineNo == 18) && !handLine.count({li.lineNo, li.field})) {
                    li.mode = MODE_TEST;
                    li.kind = "Test signal (VITS)";
                    demoted = true;
                }
            }
            if (demoted) {
                res.fastPackets.erase(std::remove_if(res.fastPackets.begin(), res.fastPackets.end(),
                    [&](const FastPacket& p) { return p.kind == 'W' && (p.lineNo == 17 || p.lineNo == 18) && !handLine.count({p.lineNo, p.field}); }),
                    res.fastPackets.end());
                res.fastReport.clear();
            }
        }
        // NABTS: the packets after 55 55 E7 are the 33-byte .t33 records of CEA-516
        for (auto& pk : res.fastPackets)
            if (pk.kind == 'N' && pk.bytes.size() >= 36 && lineKind[{pk.lineNo, pk.field}] == 'N') {
                res.nabtsT33.insert(res.nabtsT33.end(), pk.bytes.begin() + 3, pk.bytes.begin() + 36);
                res.nabtsField.push_back((int)(pk.frame * 2 + pk.field - 1));
                res.nabtsLine.push_back(pk.lineNo); // a WaveTop bundle runs on one line through both fields
                nabts::add_soft(res.nabtsSoft, pk.soft);
            }
        // WST: 34 bytes after 55 55 27 (address 2 + 32 characters) make the .t34 stream
        Bytes t34, sure;
        for (auto& pk : res.fastPackets)
            if (pk.kind == 'W' && pk.bytes.size() >= 37) {
                t34.insert(t34.end(), pk.bytes.begin() + 3, pk.bytes.begin() + 37);
                for (size_t k = 0; k < 32; k++) sure.push_back(k < pk.soft.size() ? pk.soft[k] >> 3 : 0);
            }
        Bytes slow;
        for (auto& pk : res.fastPackets)
            if (pk.kind == 'S' && pk.bytes.size() >= 37) slow.insert(slow.end(), pk.bytes.begin() + 3, pk.bytes.begin() + 37);
        if (t34.size() + slow.size() >= 34 * 50) {
            progress(1.0, "WST teletext: building pages");
            std::string terr;
            if (ttBuild(t34, true, ttPagesDir(path), path, res.teletext, note, terr, slow, sure))
                note("WST teletext: " + std::to_string(res.teletext.pages) + " pages, " + std::to_string(res.teletext.subpages) + " versions" +
                     (res.teletext.service.empty() ? "" : " (" + res.teletext.service + ")"));
            else
                note("WST teletext: no pages (" + terr + ")");
        }
        if (!res.nabtsT33.empty()) {
            progress(1.0, "NABTS: assembling groups and records, drawing NAPLPS pages");
            try {
                res.nabtsRecords = nabts::read_packets(res.nabtsT33, res.nabtsSummary, nullptr, &res.nabtsSoft);
                nabts::interpret(res.nabtsRecords, 256, 200);
            } catch (std::exception& e) {
                note(std::string("NABTS: ") + e.what());
            }
            int pages = 0;
            for (auto& r : res.nabtsRecords) pages += r.page != nullptr;
            char b[200];
            snprintf(b, sizeof b, "NABTS (CEA-516): %ld packets, %ld groups, %zu records, %d NAPLPS pages",
                     res.nabtsSummary.packets, res.nabtsSummary.groups["complete"], res.nabtsRecords.size(), pages);
            note(b);
        }
        if (!opt.dumpDir.empty())
            if (FILE* f = _wfopen(widen(opt.dumpDir + "/fast_packets.txt").c_str(), L"wb")) {
                for (auto& pk : res.fastPackets) {
                    fprintf(f, "%lld L%d F%d %c e%d ", (long long)pk.frame, pk.lineNo, pk.field, pk.kind, pk.syncErr);
                    for (uint8_t c : pk.bytes) fprintf(f, "%02x", c);
                    fprintf(f, "\n");
                }
                fclose(f);
            }
    }
    for (size_t a = 0; a < amolLine.size(); a++) {
        AmolStream as;
        as.lineNo = res.lines[amolLine[a]].lineNo;
        as.field = res.lines[amolLine[a]].field;
        if (res.lines[amolLine[a]].kind.rfind("AMOL II", 0) == 0) {
            amol2Decode(amol2Words[a], as);
            note("AMOL II, line " + std::to_string(as.lineNo) + ": " + std::to_string(as.words) + " words");
        } else {
            amolDecode(amolWords[a], as);
            note("AMOL, line " + std::to_string(as.lineNo) + ": " + std::to_string(as.stamps.size()) + " timestamps");
        }
        res.amol.push_back(std::move(as));
    }
    for (size_t a = 0; a < gemLine.size(); a++) {
        GemstarStream gs;
        gs.lineNo = res.lines[gemLine[a]].lineNo;
        gs.field = res.lines[gemLine[a]].field;
        gs.words = std::move(gemWords[a]);
        gemstarDecode(gs);
        if (const char *wf = getenv("TR_GSWORDS")) {          // отладка: слова для tools/gemstar/*.py
            FILE *f = fopen(wf, "ab");
            if (f) {
                for (auto &w : gs.words)
                    fprintf(f, "%s,%d,%d,%lld,%02X%02X%02X%02X\n", w.x2 ? "2x" : "1x", gs.lineNo, gs.field,
                            (long long)w.frame, w.b[0], w.b[1], w.b[2], w.b[3]);
                fclose(f);
            }
        }
        note("Gemstar, line " + std::to_string(gs.lineNo) + " field " + std::to_string(gs.field) + ": " + std::to_string(gs.messages.size()) + " messages");
        res.gemstar.push_back(std::move(gs));
    }
    {   // fТ3: one stream over all its lines (the data runs line after line, field 1 then field 2)
        TviStream t3;
        t3.rate = 2;
        t3.nbits = kTviBits[2];
        for (size_t a = 0; a < tviLine.size(); a++) {
            if (!tvi3[a]) continue;
            auto w = tvi3[a]->finish();
            note("ТВ-информ fТ3, line " + std::to_string(res.lines[tviLine[a]].lineNo) + " field " +
                 std::to_string(res.lines[tviLine[a]].field) + ": " + std::to_string(w.size()) + " lines with the header");
            t3.words.insert(t3.words.end(), w.begin(), w.end());
        }
        std::stable_sort(t3.words.begin(), t3.words.end(), [](const TviWord& x, const TviWord& y) { return x.frame != y.frame ? x.frame < y.frame : x.field < y.field; });
        if (!t3.words.empty()) res.tvinform.push_back(std::move(t3));
    }
    // fТ1 lines of one field that carry one Hamming(7,4) stream between them: one stream instead of a stream a line
    std::set<std::pair<int, int>> tviJoined;   // (field, line) taken into a joined stream
    {
        std::vector<std::vector<TviWord>> grid;
        int nb = 0;
        for (size_t a = 0; a < tviLine.size(); a++) {
            if (!tviGrid[a]) continue;
            grid.push_back(tviGrid[a]->finish());
            nb = std::max(nb, tviGrid[a]->nbits());
        }
        for (auto& j : tviJoin(grid, nb)) {
            std::set<std::pair<int, int>> ls;
            for (auto& w : j.words) ls.insert({w.field, w.lineNo});
            std::string names;
            for (auto& x : ls) { tviJoined.insert(x); names += (names.empty() ? "" : ", ") + std::to_string(x.second); }
            note("ТВ-информ fТ1: lines " + names + " field " + std::to_string(ls.begin()->first) + " carry one Hamming(7,4) stream: " +
                 std::to_string(j.words.size()) + " lines read on a fixed bit grid");
            for (auto& li : res.lines)
                if (li.mode == MODE_TVINFORM && ls.count({li.field, li.lineNo})) li.kind = "TV-Inform fТ1, Hamming stream over lines";
            res.tvinform.push_back(std::move(j));
        }
    }
    for (size_t a = 0; a < tviLine.size(); a++) {
        if (tvi3[a] || d8Rows.count(res.lines[tviLine[a]].index)) continue;
        if (tviJoined.count({res.lines[tviLine[a]].field, res.lines[tviLine[a]].lineNo})) continue;
        TviStream tvi;
        tvi.rate = tviPairs[a] ? 0 : tviRates[a];
        tvi.nbits = kTviBits[tvi.rate];
        tvi.words = std::move(tviWords[a]);
        note("ТВ-информ, line " + std::to_string(res.lines[tviLine[a]].lineNo) + " field " +
             std::to_string(res.lines[tviLine[a]].field) + ": " + std::to_string(tvi.words.size()) + " lines");
        res.tvinform.push_back(std::move(tvi));
    }
    for (auto& kv : streams) {
        Stream& s = kv.second;
        auto setKind = [&](int field, const std::string& k) {
            for (auto& li : res.lines)
                if (li.lineNo == s.lineNo && li.mode == s.mode && (field == 0 || li.field == field)) li.kind = k;
        };
        if (!opt.dumpDir.empty()) {
            std::string fn = opt.dumpDir + "/line" + std::to_string(s.lineNo) + (s.mode ? "_sr" : "_cc") + ".bin";
            if (FILE* f = _wfopen(widen(fn).c_str(), L"wb")) {
                fwrite(s.soft.bytes.data(), 1, s.soft.bytes.size(), f);
                fclose(f);
            }
        }
        if (s.mode == MODE_SILENT_RADIO) {
            size_t before = res.silentRadio.size(), nz = 0;
            for (uint8_t c : s.soft.bytes) nz += c != 0;
            srDecode(s.soft.bytes, s.frame, res.silentRadio, &s.valid, &s.soft.conf);
            bool idle = res.silentRadio.size() == before && nz * 100 < s.soft.bytes.size();
            // the same 80 x fH preamble without any sign text is not taken for Silent Radio
            (void)idle;
            setKind(0, res.silentRadio.size() == before ? "data at 80 x fH (no text)" : "Silent Radio");
            note("Silent Radio, line " + std::to_string(s.lineNo) + ": " +
                 std::to_string(res.silentRadio.size() - before) + " messages");
            continue;
        }
        bool textField[3] = {false, false, false};
        std::vector<uint8_t> per[3], perValid[3];
        std::vector<int64_t> perFrame[3];   // per byte pair
        for (size_t i = 0; i < s.soft.bytes.size(); i++) {
            per[s.field[i]].push_back(s.soft.bytes[i]);
            perValid[s.field[i]].push_back(s.valid[i]);
            if (!(i & 1) && i / 2 < s.frame.size()) perFrame[s.field[i]].push_back(s.frame[i / 2]);
        }
        // XDS lives in field 2 only; when it turns up in the first stored
        // field, the capture has the fields the other way round
        int xdsField = 2;
        if (s.lineNo == 21 && !per[1].empty()) {
            int x1 = ccCountXds(per[1]), x2 = per[2].empty() ? 0 : ccCountXds(per[2]);
            if (x1 >= 3 && x1 > 2 * x2) {
                xdsField = 1;
                res.fieldsSwapped = true;
                note("line 21: XDS found in the first stored field - the capture stores field 2 first");
            }
        }
        // captions only in the second stored field and no XDS there: captions
        // (CC1) live in field 1, so the capture has the fields the other way round
        if (s.lineNo == 21 && xdsField == 2 && !per[2].empty() && ccCountXds(per[2]) == 0 &&
            ccParityRatio(per[2], perValid[2]) >= 0.85 && (per[1].empty() || ccParityRatio(per[1], perValid[1]) < 0.85)) {
            xdsField = 1;
            res.fieldsSwapped = true;
            note("line 21: captions only in the second stored field, no XDS - the capture stores field 2 first");
        }
        for (int fl = 1; fl <= 2; fl++) {
            if (per[fl].empty()) continue;
            double pr = ccParityRatio(per[fl], perValid[fl]);
            if (pr < 0.85) {
                // a recording that goes from channel to channel (channel surfing test data.vbi: 0.79 over all, ~1.0
                // where a captioned channel is on): the good stretches are captions, the rest is blanked
                std::vector<uint8_t> kept = per[fl];
                double share = 0;
                const int good = ccKeepGoodStretches(kept, perValid[fl], &share);
                if (good < 3 || share < 0.1) continue;
                note(fmt("line %d field %d: odd parity in %.0f%% of the bytes over all; captions taken from %d stretches "
                         "of 4 s with good parity (%.0f%% of the recording)", s.lineNo, fl, pr * 100, good, share * 100));
                per[fl] = std::move(kept);
            }
            textField[fl] = true;
            char hdr[64];
            const int logical = fl == xdsField ? 2 : 1;
            if (logical == 2 && s.lineNo == 21) {
                snprintf(hdr, sizeof hdr, "--- line %d field 2: XDS ---", s.lineNo);
                res.xds.push_back(hdr);
                ccDecodeXds(per[fl], res.xds);
                ccDecodeCaptions(per[fl], res.captions, 3, &perFrame[fl], &res.captionCues, &res.ccScreens, &res.triggers);
                setKind(fl, "XDS / CC3");
                note("XDS, line " + std::to_string(s.lineNo) + " field 2");
            } else {
                snprintf(hdr, sizeof hdr, "--- line %d field %d: captions ---", s.lineNo, logical);
                res.captions.push_back(hdr);
                ccDecodeCaptions(per[fl], res.captions, logical == 1 ? 1 : 3, &perFrame[fl], &res.captionCues, &res.ccScreens, &res.triggers);
                setKind(fl, "Captions");
                note("captions, line " + std::to_string(s.lineNo) + " field " + std::to_string(logical));
            }
        }
        if (textField[1] && (textField[2] || per[2].empty())) continue;
        if (g.pal) {   // no StarSight in 625-line video: pulses at about the caption rate (Macrovision AGC, test bursts)
            for (int fl = 1; fl <= 2; fl++)
                if (!textField[fl]) setKind(fl, "Test signal / copy-protection pulses");
            continue;
        }
        SsDatabase db;
        ssDecodeStream(s.soft, db, opt.keepUnverified);
        char b[160];
        snprintf(b, sizeof b, "line %d: %d StarSight packets", s.lineNo, db.stats.packets);
        note(b);
        if (db.stats.packets > 0) {
            for (int fl = 1; fl <= 2; fl++)
                if (!textField[fl]) setKind(fl, "StarSight");
            res.db.merge(db);
        } else {
            for (int fl = 1; fl <= 2; fl++)
                if (!textField[fl]) {
                    bool vits = false;
                    for (auto& li : res.lines)
                        if (li.lineNo == s.lineNo && li.mode == s.mode && li.field == fl)
                            vits = looksLikeTestSignal(probe, probeN, g, li.index);
                    setKind(fl, vits ? "Test signal (VITS)" : "8-bit data (unknown)");
                }
        }
    }
    if (int named = ssApplyChannelNames(res.db, res.path))
        note(fmt("StarSight: %d channel names taken from starsight_channels.txt", named));
    if (res.fieldsSwapped) {
        // report fields as broadcast
        for (auto& li : res.lines) li.field = 3 - li.field;
        for (auto& a : res.amol) a.field = 3 - a.field;
        for (auto& a : res.gemstar) a.field = 3 - a.field;
        for (auto& t : res.tvinform) for (auto& w : t.words) w.field = 3 - w.field;
        for (auto& p : res.fastPackets) p.field = 3 - p.field;
    }
    // VITC: one code per frame (the first line that read it), then the captions get their times
    if (!vitcAll.empty()) {
        std::stable_sort(vitcAll.begin(), vitcAll.end(), [](const VitcCode& a, const VitcCode& b) { return a.frame < b.frame; });
        for (auto& c : vitcAll)
            if (res.vitc.empty() || res.vitc.back().frame != c.frame) res.vitc.push_back(c);
        res.vitcReport = vitcReport(res.vitc, g.pal, g.pal ? 25.0 : 30000.0 / 1001.0);
        for (auto& l : res.vitcReport) note(l);
    }
    std::stable_sort(res.captionCues.begin(), res.captionCues.end(), [](const CaptionCue& a, const CaptionCue& b) { return a.frame < b.frame; });
    if (!res.captionCues.empty())
        note(std::string("captions: times from ") + (res.vitc.empty() ? "the place in the recording (no VITC time code)" : "the VITC time code of the tape"));
    for (auto& a : res.amol) amolBuildReport(a);
    gemstarGuide(res.gemstar);
    for (auto& a : res.gemstar) gemstarBuildReport(a);
    // 525-line WSS / CGMS-A (IEC 61880 / EIA-J CPR-1204, typically line 20 / 283)
    if (!g.pal && probeN >= 10) {
        const double fs = g.lineSamples * g.lineRate;
        std::vector<float> y(g.validSamples);
        auto load = [&](const uint8_t* p) {
            for (int i = 0; i < g.validSamples; i++)
                y[i] = g.fmt == 1 ? (p[2 * i] | (p[2 * i + 1] << 8)) / 256.0f : (float)p[i];
        };
        for (int l = 0; l < g.linesPerFrame; l++) {
            if (forced(l) != LineForce::Auto) continue;
            int ln = 0, fl = 1;
            lineOf(g, l, ln, fl);
            if (ln < 19 || ln > 21) continue;
            bool used = false;
            for (auto& li : res.lines)
                if (li.index == l && li.mode != MODE_TEST && li.kind.rfind("8-bit data", 0) != 0 && li.kind.rfind("Test signal", 0) != 0)
                    used = true;
            if (used) continue;
            int hits = 0;
            std::map<uint32_t, int> counts;
            for (int i = 0; i < probeN; i++) {
                load(probe.data() + (size_t)i * g.frameBytes() + (size_t)l * g.lineBytes);
                uint32_t b20 = 0;
                if (wss525Read(y.data(), g.validSamples, fs, b20)) { hits++; counts[b20]++; }
            }
            if (hits * 5 < probeN || hits < 4) continue;
            // Full sampled pass (up to 600 frames across recording) for accurate voting & transitions
            std::map<uint32_t, int> allCounts;
            int totalChecked = 0, totalHits = 0;
            std::vector<std::pair<int64_t, uint32_t>> changes;
            uint32_t prev = 0xFFFFFFFFu;
            int64_t step = std::max<int64_t>(1, frames / 600);
            std::vector<uint8_t> fbuf;
            for (int64_t f = 0; f < frames; f += step) {
                if (opt.cancel && *opt.cancel) break;
                if (vf.read(f, 1, fbuf) <= 0) break;
                totalChecked++;
                load(fbuf.data() + (size_t)l * g.lineBytes);
                uint32_t b20 = 0;
                if (wss525Read(y.data(), g.validSamples, fs, b20)) {
                    totalHits++;
                    allCounts[b20]++;
                    if (b20 != prev) { prev = b20; changes.push_back({f, b20}); }
                }
            }
            if (allCounts.empty()) continue;
            uint32_t bestVal = 0; int bestCnt = 0;
            for (auto& kv : allCounts) if (kv.second > bestCnt) { bestCnt = kv.second; bestVal = kv.first; }
            std::string desc = wss525Text(bestVal);
            LineInfo* exist = nullptr;
            for (auto& li : res.lines) if (li.index == l) { exist = &li; break; }
            if (!exist) { res.lines.push_back(LineInfo{}); exist = &res.lines.back(); exist->index = l; exist->lineNo = ln; exist->field = fl; }
            exist->mode = MODE_TEST + 1;
            exist->detectRate = (double)totalHits / std::max(1, totalChecked);
            exist->kind = "WSS / CGMS-A (525): " + desc;
            res.wss525Report.push_back(fmt("Line %d field %d (IEC 61880 / EIA-J CPR-1204): %s  [%d/%d frames]",
                                           ln, fl, desc.c_str(), totalHits, totalChecked));
            if (allCounts.size() > 1) {
                for (auto& kv : allCounts)
                    res.wss525Report.push_back(fmt("  %s  (x%d)", wss525Text(kv.first).c_str(), kv.second));
            }
            note(fmt("WSS 525 / CGMS-A line %d field %d: %s", ln, fl, desc.c_str()));
        }
    }
    // Extra VBI services on unclaimed lines: Short WST-clocked VBI Cue/ID packets (e.g. NTV L20/332 55 55 27),
    // LaserDisc Philips Code (IEC 60857) + White Flag, GCR (Ghost Cancellation Reference), D2-MAC bursts.
    {
        const int n = g.validSamples;
        const double fs = g.lineSamples * g.lineRate;
        const double fps = g.pal ? 25.0 : 30000.0 / 1001.0;
        std::vector<float> y(n);
        auto loadRow = [&](const uint8_t* p) {
            for (int i = 0; i < n; i++) y[i] = g.fmt == 1 ? (p[2 * i] | (p[2 * i + 1] << 8)) / 256.0f : (float)p[i];
        };
        auto isClaimed = [&](int l) {
            for (auto& li : res.lines)
                if (li.index == l && li.kind.find("unknown") == std::string::npos && li.kind.find("picture") == std::string::npos)
                    return true;
            return false;
        };
        std::vector<int> cueRows;
        std::vector<int> ldRows;
        int wfRow = -1;
        for (int l = 0; l < g.linesPerFrame; l++) {
            if (forced(l) != LineForce::Auto || isClaimed(l)) continue;
            int ln, fl;
            lineOf(g, l, ln, fl);
            int cueHits = 0, ldHits = 0, gcrHits = 0, macHits = 0, wfHits = 0;
            double gcrSum = 0, gcrEcho = 0;
            int checked = std::min(probeN, 40);
            for (int i = 0; i < checked; i++) {
                loadRow(probe.data() + (size_t)i * g.frameBytes() + (size_t)l * g.lineBytes);
                std::vector<uint8_t> cb;
                if (g.pal && vbiCueRead(y.data(), n, fs, cb)) cueHits++;
                uint32_t c24 = 0;
                if (ln >= 16 && ln <= 18 && ldPhilipsRead(y.data(), n, fs, c24)) ldHits++;
                if (!g.pal && ln == 11 && ldWhiteFlagRead(y.data(), n)) wfHits++;
                double gs = 0, ge = 0;
                if (((g.pal && (ln == 16 || ln == 318 || ln == 18)) || (!g.pal && (ln == 19 || ln == 282))) &&
                    gcrProbeLine(y.data(), n, fs, g.pal, gs, ge)) { gcrHits++; gcrSum += gs; gcrEcho += ge; }
                if (g.pal && macVbiProbe(y.data(), n, fs)) macHits++;
            }
            if (cueHits >= 3 && cueHits * 5 >= checked) cueRows.push_back(l);
            if (ldHits >= 3 && ldHits * 5 >= checked) ldRows.push_back(l);
            if (wfHits * 2 >= checked) wfRow = l;
            if (gcrHits * 3 >= checked && cueHits == 0 && ldHits == 0) {
                std::string stdName = g.pal ? "ITU-R BT.1124 (PAL GCR)" : "Philips/ClearVision (NTSC GCR)";
                res.extraVbiReport.push_back(fmt("GCR (%s): line %d field %d, score %.0f%%, est. post-echo %.1f dB (%d/%d probe frames)",
                                                 stdName.c_str(), ln, fl, 100.0 * gcrSum / gcrHits, gcrEcho / gcrHits, gcrHits, checked));
            }
            if (macHits * 2 >= checked && cueHits == 0) {
                res.extraVbiReport.push_back(fmt("D2-MAC / B-MAC duobinary burst candidate: line %d field %d (%d/%d probe frames)",
                                                 ln, fl, macHits, checked));
            }
        }
        // Full pass for short WST-clocked VBI cue/ID packets (e.g. NTV L20/332)
        if (!cueRows.empty()) {
            std::vector<std::vector<VbiCuePacket>> perRow(cueRows.size());
            std::vector<uint8_t> buf;
            for (int64_t f = 0; f < frames;) {
                if (opt.cancel && *opt.cancel) break;
                int64_t got = vf.read(f, std::min<int64_t>(200, frames - f), buf);
                if (got <= 0) break;
                for (int64_t k = 0; k < got; k++) {
                    for (size_t c = 0; c < cueRows.size(); c++) {
                        int l = cueRows[c];
                        loadRow(buf.data() + (size_t)k * g.frameBytes() + (size_t)l * g.lineBytes);
                        std::vector<uint8_t> b;
                        if (vbiCueRead(y.data(), n, fs, b)) {
                            int ln, fl; lineOf(g, l, ln, fl);
                            perRow[c].push_back({f + k, ln, fl, std::move(b)});
                        }
                    }
                }
                f += got;
            }
            for (size_t c = 0; c < cueRows.size(); c++) {
                if (perRow[c].empty()) continue;
                int ln, fl; lineOf(g, cueRows[c], ln, fl);
                VbiCueSummary sm = vbiCueAnalyse(perRow[c], frames, fps, ln, fl);
                for (auto& rl : sm.report) res.extraVbiReport.push_back(rl);
                LineInfo* exist = nullptr;
                for (auto& li : res.lines) if (li.index == cueRows[c]) { exist = &li; break; }
                if (!exist) { res.lines.push_back(LineInfo{}); exist = &res.lines.back(); exist->index = cueRows[c]; exist->lineNo = ln; exist->field = fl; }
                exist->mode = MODE_TEST + 1;
                exist->detectRate = (double)sm.count / std::max<int64_t>(1, frames);
                exist->kind = fmt("VBI Cue/ID (6.94 MHz, %zu B)", sm.byteLen);
                note(sm.headline);
            }
        }
        // Full pass for LaserDisc Philips Code (IEC 60857)
        if (!ldRows.empty()) {
            std::vector<LdVbiFrame> ldFrames;
            std::vector<uint8_t> buf;
            for (int64_t f = 0; f < frames;) {
                if (opt.cancel && *opt.cancel) break;
                int64_t got = vf.read(f, std::min<int64_t>(200, frames - f), buf);
                if (got <= 0) break;
                for (int64_t k = 0; k < got; k++) {
                    LdVbiFrame lf; lf.frame = f + k;
                    bool any = false;
                    for (int l : ldRows) {
                        int ln, fl; lineOf(g, l, ln, fl);
                        loadRow(buf.data() + (size_t)k * g.frameBytes() + (size_t)l * g.lineBytes);
                        uint32_t c24 = 0;
                        if (ldPhilipsRead(y.data(), n, fs, c24)) {
                            any = true;
                            if (ln == 16) { lf.has16 = true; lf.code16 = c24; }
                            else if (ln == 17) { lf.has17 = true; lf.code17 = c24; }
                            else if (ln == 18) { lf.has18 = true; lf.code18 = c24; }
                        }
                    }
                    if (wfRow >= 0) {
                        loadRow(buf.data() + (size_t)k * g.frameBytes() + (size_t)wfRow * g.lineBytes);
                        lf.whiteFlag = ldWhiteFlagRead(y.data(), n);
                    }
                    if (any) ldFrames.push_back(lf);
                }
                f += got;
            }
            if (!ldFrames.empty()) {
                for (auto& rl : ldVbiReport(ldFrames, frames)) res.extraVbiReport.push_back(rl);
                note(fmt("LaserDisc VBI (IEC 60857): decoded %zu frames", ldFrames.size()));
            }
        }
    }
    decodeClock();
    for (auto& a : res.tvinform) {
        if (a.rate != 2) { tviBuild(a); continue; }
        // broadcast order of the fields (a capture may store field 2 first)
        std::stable_sort(a.words.begin(), a.words.end(), [](const TviWord& x, const TviWord& y) { return x.frame != y.frame ? x.frame < y.frame : x.field < y.field; });
        tvi3Build(a, legacyReportDir(opt.sourcePath.empty() ? path : opt.sourcePath), g.pal ? 25.0 : 30000.0 / 1001.0);
        for (auto& l : a.report) note(l);
    }
    if (!rtrRows.empty()) {
        auto d = d8.snapshot(path_join(legacyReportDir(opt.sourcePath.empty() ? path : opt.sourcePath),"tv_d8"));
        for (auto& l : d.report) note(l);
        if (!d.d8Lines.empty()) res.tvinform.push_back(std::move(d));
    }
    if (g.pal && !runLegacy(res, opt, path, note, err)) return false;
    if (g.pal) liveTeletext(res, opt, path, note);
    if (g.pal) applyVps(res, opt, path, vpsRow, vpsFile, vpsRate, vpsExtra);   // after the teletext: its clock goes in the VPS report
    if (g.pal) applyVideocrypt(res, opt, path, vcStreams);
    if (g.pal) applyAntiope(res, opt, path, antiope);
    recheckCharset(res, note);
    res.totalSeconds = now() - t0;
    saveAnalysis(res, opt, path);
    return true;
}

bool isDvb(const DecodeResult& r) { return r.slicerName == "DVB transport stream"; }

std::vector<std::string> dvbInfoOf(const DecodeResult& r)
{
    if (r.slicerName=="SDI VANC" || r.slicerName=="NICAM 728") {
        if(!r.labViews.empty()) {
            auto fields=split(r.labViews.front(),'\x1e');
            if(fields.size()>1)return split(fields[1],'\n');
        }
    }
    if (!r.dvbInfo.empty() || !isDvb(r)) return r.dvbInfo;
    std::vector<std::string> v;
    try {
        std::string t = read_text(path_join(legacyReportDir(r.path), "dvb_info.txt"));
        size_t a = t.find("\n\n");   // after the title line
        for (auto& l : split(a == std::string::npos ? t : t.substr(a + 2), '\n')) if (!l.empty()) v.push_back(l);
    } catch (...) {}
    return v;
}

std::vector<std::string> headline(const DecodeResult& r)
{
    std::vector<std::string> h;
    if (r.slicerName=="NICAM 728") return {"NICAM 728 audio stream"};
    if (r.slicerName=="SDI VANC") return {"SDI ancillary data"};
    if (isDvb(r)) {   // a DVB stream: its programs, then the teletext
        auto info = dvbInfoOf(r);
        std::string prog, tt;
        for (auto& l : info) {
            if (l.rfind("channel (SDT)", 0) == 0 && prog.empty()) prog = "Channel: " + l.substr(l.find(':') + 2);
            if (l.find("teletext (EN 300 472)") != std::string::npos && tt.empty()) tt = l.substr(l.find("PID"), l.find(')') - l.find("PID") + 1);
        }
        if (!prog.empty()) h.push_back(prog.substr(0, prog.find(';')));
        h.push_back(r.teletext.pages ? "Teletext: yes" + (tt.empty() ? std::string() : ", " + tt) +
                    (r.teletext.level.empty() ? std::string() : ", " + r.teletext.level) + ", " + std::to_string(r.teletext.pages) + " pages"
                                     : std::string("Teletext: none in this stream"));
        // the subtitles drawn as pictures (index.txt, a line a picture)
        int subs = 0;
        std::set<std::string> subLang;
        try {
            for (auto& l : split(read_text(path_join(path_join(legacyReportDir(r.path), "dvb_subtitles"), "index.txt")), '\n')) {
                auto f = split(l, '\t');
                if (f.size() >= 2) { subs++; subLang.insert(f[1]); }
            }
        } catch (...) {}
        for (auto& l : info)
            if (l.find("DVB subtitles") != std::string::npos) {
                std::string ls;
                for (auto& x : subLang) ls += (ls.empty() ? "" : ", ") + x;
                h.push_back(subs ? fmt("DVB subtitles: %d pictures", subs) + (ls.empty() ? "" : " (" + ls + ")") : std::string("DVB subtitles: in the stream, none whole in this recording"));
                break;
            }
        return h;
    }
    std::string sys = r.geom.pal ? "625 lines, 25 frames/s" : "525 lines, 30 frames/s";
    if (r.slicerName.find("stream") != std::string::npos || r.slicerName.find("DVB") != std::string::npos) sys.clear();
    if (!sys.empty())
        h.push_back("Picture: " + sys + (r.colour.empty() ? (r.geom.pal ? ", colour system not visible in the VBI (PAL or SECAM)" : "")
                                                         : ", " + r.colour) +
                    (r.colourWhy.empty() || r.colour.empty() ? "" : "  (" + r.colourWhy + ")"));
    auto linesOf = [&](auto pred) {
        std::string s;
        for (auto& li : r.lines)
            if (pred(li)) s += (s.empty() ? "" : ", ") + std::to_string(li.lineNo) + (li.field == 2 ? "/f2" : "");
        return s;
    };
    if (r.geom.pal) {
        std::string t = linesOf([](const LineInfo& li) { return li.mode == MODE_TVINFORM || li.kind.rfind("TV-Inform", 0) == 0; });
        std::string pk2 = linesOf([](const LineInfo& li) { return li.kind.rfind("TV-Inform packets", 0) == 0; });
        std::string pk = linesOf([](const LineInfo& li) { return li.kind.find("NABTS") != std::string::npos || li.kind.find("Didon") != std::string::npos; });
        // the rate does not name the channel: fТ1 / fТ2 came on ORT, ТВЦ and RTR (test2, 2026 capture), fТ3 on RTR
        bool f3 = false, f12 = false;
        for (auto& li : r.lines)
            if (li.mode == MODE_TVINFORM) (li.tviRate == 2 ? f3 : f12) = true;
        std::string who = f3 && f12 ? "fТ1-fТ2 and fТ3" : f3 ? "fТ3 file transfer, as on RTR" : "fТ1-fТ2";
        if (t.empty() && !pk.empty())
            h.push_back("TV-Inform (\xD0\xA2\xD0\x92-\xD0\xB8\xD0\xBD\xD1\x84\xD0\xBE\xD1\x80\xD0\xBC): no GOST R 50822-95 lines; "
                        "packet datacast with 55 55 E7 sync on lines " + pk + " (possibly \xD0\xA2\xD0\x92-\xD0\xB8\xD0\xBD\xD1\x84\xD0\xBE\xD1\x80\xD0\xBC in packet form)");
        else
        h.push_back(t.empty() ? "TV-Inform (\xD0\xA2\xD0\x92-\xD0\xB8\xD0\xBD\xD1\x84\xD0\xBE\xD1\x80\xD0\xBC): none"
                              : "TV-Inform (\xD0\xA2\xD0\x92-\xD0\xB8\xD0\xBD\xD1\x84\xD0\xBE\xD1\x80\xD0\xBC): YES, lines " + t +
                                    " (GOST R 50822-95 datacast; " + who + ")" + std::string(pk2.empty() ? "" : "; in packets 55 55 E7 on lines " + pk2));
    }
    std::string tt = linesOf([](const LineInfo& li) { return li.kind.find("WST") != std::string::npos || li.kind == "Teletext stream" || li.kind == "DVB teletext"; });
    bool wstDataOnly = false;
    for (auto& x : r.legacy.results)
        if (x.kind == "teletext_project" && x.note.find("no teletext pages") != std::string::npos) wstDataOnly = true;
    if (wstDataOnly && r.teletext.pages == 0)
        h.push_back("WST data broadcast (files, no teletext pages)" + (tt.empty() ? std::string() : ", lines " + tt));
    else if (!tt.empty() || !r.teletext.project.empty())
        h.push_back("Teletext: yes" + (tt.empty() ? std::string() : ", lines " + tt) +
                    (r.teletext.level.empty() ? std::string() : ", " + r.teletext.level) +
                    (r.teletext.pages ? ", " + std::to_string(r.teletext.pages) + " pages" : ""));
    else
        h.push_back("Teletext: none");
    if (!r.vpsReport.empty()) h.push_back(r.vpsReport[0]);
    if (!r.videocrypt.empty()) h.push_back(r.videocrypt[0]);
    if (!r.antiope.empty()) h.push_back(r.antiope[0]);
    std::vector<std::string> other;
    for (auto& li : r.lines) {
        if (!r.vpsReport.empty() && li.kind.rfind("VPS", 0) == 0) continue;
        if (!r.videocrypt.empty() && li.kind.rfind("VideoCrypt", 0) == 0) continue;
        if (!r.antiope.empty() && li.kind.rfind("Antiope", 0) == 0) continue;
        if (li.mode == MODE_TVINFORM ||li.mode == MODE_TEST || li.kind.rfind("TV-Inform", 0) == 0 || li.kind.find("WST") != std::string::npos || li.kind == "Teletext stream" ||
            li.kind.rfind("picture", 0) == 0 || li.kind.rfind("Test", 0) == 0)
            continue;
        if (std::find(other.begin(), other.end(), li.kind) == other.end()) other.push_back(li.kind);
    }
    if (!other.empty()) {
        std::string s = "Also: ";
        for (size_t i = 0; i < other.size(); i++) s += (i ? "; " : "") + other[i];
        h.push_back(s);
    }
    return h;
}

std::string summarize(const DecodeResult& r)
{
    if (const char* dump = getenv("TR_NBDUMP")) {          // отладка: сырые 5.7 Мбит/с пакеты (NABTS и WST)
        static bool done = false;
        if (!done) {
            done = true;
            if (FILE* f = fopen(dump, "wb")) {
                for (auto& p : r.fastPackets) {
                    if (p.kind != 'N' && p.kind != 'W') continue;
                    fprintf(f, "%lld %d %d %c ", (long long)p.frame, p.lineNo, p.field, p.kind);
                    for (uint8_t b : p.bytes) fprintf(f, "%02X", b);
                    fprintf(f, "\n");
                }
                fclose(f);
            }
        }
    }
    std::string s;
    char b[512];
    if (r.slicerName=="NICAM 728") {
        std::string summary="File: "+r.path+"\nNICAM 728\n";
        for(auto& line:dvbInfoOf(r)) summary+=line+"\n";
        return summary;
    }
    if (r.slicerName=="SDI VANC") snprintf(b,sizeof b,"File: %s\r\nSDI VANC (10-bit words)\r\n",r.path.c_str());
    else if (isDvb(r)) snprintf(b, sizeof b, "File: %s\r\nDVB transport stream, read in %.2f s\r\n\r\n", r.path.c_str(), r.totalSeconds);
    else
    snprintf(b, sizeof b, "File: %s\r\nFormat: %s, %lld frames (%.1f min)\r\nDecoder: %s, slicing %.2f s, total %.2f s\r\n\r\n",
             r.path.c_str(), formatName(r.geom.format), (long long)r.geom.frames,
             r.geom.frames / (r.geom.pal ? 25.0 : 29.97) / 60.0,
             r.slicerName.c_str(), r.sliceSeconds, r.totalSeconds);
    s += b;
    if (!r.source.empty()) {
        // the report starts with where the unpacked copy came from
        size_t e = s.find("\r\n");
        s.insert(e + 2, "Unpacked from: " + r.source + "\r\n");
    }
    for (auto& l : headline(r)) s += l + "\r\n";
    for (auto& l : r.vitcReport) s += l + "\r\n";
    for (auto& l : r.timeCode) s += l + "\r\n";
    s += "\r\n";
    auto air = onAirSummary(r);
    if (!air.empty()) {
        s += "On the air:\r\n";
        for (auto& l : air) s += "  " + l + "\r\n";
        s += "\r\n";
    }
    if (isDvb(r)) {   // the stream's tables instead of the VBI lines
        s += "DVB transport stream:\r\n";
        for (auto& l : dvbInfoOf(r)) s += "  " + l + "\r\n";
        s += "\r\n";
    }
    if (r.vpsReport.size() > 1) {
        for (size_t i = 1; i < r.vpsReport.size(); i++) s += r.vpsReport[i] + "\r\n";
        s += "\r\n";
    }
    if (!r.wss525Report.empty()) {
        s += "WSS 525 / CGMS-A (IEC 61880 / CPR-1204):\r\n";
        for (auto& l : r.wss525Report) s += "  " + l + "\r\n";
        s += "\r\n";
    }
    if (!r.extraVbiReport.empty()) {
        s += "Additional VBI services (LaserDisc / GCR / Cue-ID / MAC):\r\n";
        for (auto& l : r.extraVbiReport) s += "  " + l + "\r\n";
        s += "\r\n";
    }
    if (!r.triggers.empty()) {
        s += fmt("Interactive TV triggers (ATVEF / WebTV / EACEM): %zu found\r\n", r.triggers.size());
        for (auto& t : r.triggers) s += "  " + triggerLine(t) + "\r\n";
        s += "\r\n";
    }
    if (r.videocrypt.size() > 1) {
        for (size_t i = 1; i < r.videocrypt.size(); i++) s += r.videocrypt[i] + "\r\n";
        s += "\r\n";
    }
    if (r.antiope.size() > 1) {
        for (size_t i = 1; i < r.antiope.size(); i++) s += r.antiope[i] + "\r\n";
        s += "\r\n";
    }
    if (!isDvb(r)) s += "Lines:\r\n";
    for (auto& li : r.lines) {
        if (isDvb(r)) break;
        snprintf(b, sizeof b, "  line %2d field %d  %-13s %3.0f%%  %s\r\n", li.lineNo, li.field,
                 li.mode == MODE_CC ? "32xfH (608)" : li.mode == MODE_FAST ? (r.geom.pal ? "444xfH (MLSE)" : std::any_of(r.fastPackets.begin(), r.fastPackets.end(), [&](const FastPacket& p) { return p.kind == 'S' && p.lineNo == li.lineNo && p.field == li.field; }) ? "353xfH (MLSE)" : "364xfH (MLSE)")
                 : li.mode == MODE_AMOL ? (li.kind.rfind("AMOL II", 0) == 0 ? "127xfH (AMOL2)" : "64xfH (AMOL)") : li.mode == MODE_GEMSTAR ? "64/32xfH" : li.mode == MODE_TVINFORM ? (li.tviRate == 0 ? "111xfH" : li.tviRate == 1 ? "222xfH" : "444xfH (fТ3)")
                 : li.mode == MODE_TEST ? "-" : li.mode == MODE_VITC ? (r.geom.pal ? "116xfH (VITC)" : "115xfH (VITC)")
                 : li.kind.rfind("TV-Inform packets", 0) == 0 ? "366xfH (5.73)"
                 : li.kind.find("WST") != std::string::npos ? "444xfH"
                 : li.mode == MODE_SILENT_RADIO ? "80xfH" : "-",
                 li.detectRate * 100, li.kind.c_str());
        s += b;
    }
    const SsStats& st = r.db.stats;
    if (st.packets) {
        int good = st.crcOk + st.fixedSingle + st.fixedChase + st.fixedCombine;
        snprintf(b, sizeof b,
                 "\r\nStarSight: %d packets, %d good (%d clean, %d fixed 1-bit, %d fixed soft/Chase, %d fixed by "
                 "combining copies), %d failed, %d headers repaired\r\n",
                 st.packets, good, st.crcOk, st.fixedSingle, st.fixedChase, st.fixedCombine, st.failed,
                 st.headerFixed);
        s += b;
        s += "Commands:";
        for (auto& kv : st.commands) {
            const char* name = ssCommandName(kv.first);
            if (name[0]) snprintf(b, sizeof b, " %s x%d", name, kv.second);
            else snprintf(b, sizeof b, " type %d x%d", kv.first, kv.second);
            s += b;
        }
        snprintf(b, sizeof b,
                 "\r\nUpdates: show lists %d new, %d replaced (new version), %d unchanged; %d titles, %d "
                 "descriptions, %d channels\r\nDatabase: %zu channels with schedules, %zu show lists, %zu titles, %zu "
                 "descriptions\r\n",
                 st.listsAdded, st.listsReplaced, st.listsUnchanged, st.titlesAdded, st.descriptionsAdded,
                 st.channelsAdded, r.db.channelIds().size(), r.db.showLists.size(), r.db.programs.size(),
                 r.db.descriptions.size());
        s += b;
        if (st.encrypted) {
            s += "Encrypted commands (flag 0x80, 8-byte cipher blocks, cannot be read):";
            for (auto& kv : st.encryptedByType) {
                snprintf(b, sizeof b, " %s x%d", kv.first == 5 ? "show lists" : ("type " + std::to_string(kv.first)).c_str(), kv.second);
                s += b;
            }
            if (!st.timeKeys.empty()) {
                snprintf(b, sizeof b, "; the time command carries %zu key words that change every minute:", st.timeKeys.size());
                s += b;
                for (uint32_t k : st.timeKeys) { snprintf(b, sizeof b, " %08X", k); s += b; }
            }
            s += "\r\n";
        }
        int comp = 0, whole = 0;
        for (auto& kv : r.db.programs)
            if (kv.second.compressed) { comp++; whole += !kv.second.partial; }
        if (comp) {
            snprintf(b, sizeof b, "Titles: %d Huffman-compressed, %d decoded in full, %d cut short (codes not recovered)\r\n",
                     comp, whole, comp - whole);
            s += b;
        }
        // what was on and what came next on every channel at the broadcast clock
        // (schedules are sent days ahead: when the broadcast clock is before
        // them, the table is for the first listed moment)
        SsTime first = r.db.firstTime();
        for (SsTime now : {r.db.nowTime(), first}) {
            if (!now || r.db.programs.empty()) continue;
            std::string rows;
            int n = 0;
            for (int id : r.db.channelIds()) {
                auto v = r.db.slotsFor(id);
                for (size_t k = 0; k < v.size(); k++) {
                    if (!(v[k].start <= now && now < v[k].start + v[k].duration)) continue;
                    std::string name, lab, call;
                    auto it = r.db.channels.find(id);
                    if (it != r.db.channels.end() && !it->second.name.empty()) name = it->second.name;
                    else if (ssKnownChannel(id, lab, call)) name = call.empty() ? lab : call;
                    else name = "channel " + std::to_string(id);
                    auto hm = [&](SsTime t) {
                        int y, mo, d, h, mi, wd;
                        ssCivil(t + r.db.utcOffset(), y, mo, d, h, mi, wd);
                        char x[16];
                        snprintf(x, sizeof x, "%d:%02d", h, mi);
                        return std::string(x);
                    };
                    std::string line = "  " + name + std::string(name.size() < 10 ? 10 - name.size() : 1, ' ') + hm(v[k].start) + "  " + r.db.titleOf(v[k]);
                    if (k + 1 < v.size()) line += "   |  next " + hm(v[k + 1].start) + "  " + r.db.titleOf(v[k + 1]);
                    rows += line + "\r\n";
                    n++;
                    break;
                }
            }
            if (n) {
                int y, mo, d, h, mi, wd;
                ssCivil(now + r.db.utcOffset(), y, mo, d, h, mi, wd);
                SsTime last = 0;
                for (auto& kv : r.db.showLists)
                    for (auto& sl : kv.second.slots) last = std::max(last, sl.start + sl.duration);
                int y2, mo2, d2, h2, mi2, wd2;
                ssCivil(last + r.db.utcOffset(), y2, mo2, d2, h2, mi2, wd2);
                snprintf(b, sizeof b, "\r\nStarSight, on the air at %d/%d/%d %d:%02d local (%s) and next; listings run to %d/%d:\r\n", mo, d, y, h,
                         mi, now == first && now != r.db.nowTime() ? "first listed time: the broadcast clock is before the schedules sent" : "broadcast clock",
                         mo2, d2);
                s += b + rows;
                break;
            }
        }
    }
    if (!r.silentRadio.empty()) {
        snprintf(b, sizeof b, "Silent Radio: %zu messages\r\n", r.silentRadio.size());
        s += b;
    }
    if (r.fieldsSwapped) s += "Fields: the capture stores field 2 first (found from line 21: XDS or captions); fields are reported as broadcast\r\n";
    for (auto& a : r.amol) {
        s += "\r\n";
        for (auto& l : a.report) s += l + "\r\n";
    }
    for (auto& a : r.gemstar) {
        s += "\r\n";
        for (auto& l : a.report) s += l + "\r\n";
    }
    for (auto& a : r.tvinform) {
        s += "\r\n";
        for (auto& l : a.report) s += l + "\r\n";
    }
    if (!r.fastReport.empty()) {
        s += "\r\n";
        for (auto& l : r.fastReport) s += l + "\r\n";
    }
    if (!r.legacy.dir.empty()) {
        s += "\r\nTeletext Rescue engine (625 lines), results folder " + r.legacy.dir + ":\r\n";
        for (auto& x : r.legacy.results) s += "  " + x.service + ": " + x.path + (x.note.empty() ? "" : " \xE2\x80\x94 " + x.note) + "\r\n";
        for (auto& v : r.legacy.vits) s += "  " + v + "\r\n";
    }
    for (auto& l : r.log) s += l + "\r\n";
    return s;
}
