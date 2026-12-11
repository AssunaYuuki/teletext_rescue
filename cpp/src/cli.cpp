// trcli: command-line front end, same engine as the GUI.
//   trcli <capture.vbi> [--gpu] [--threads N] [--frames N] [--unverified]
//         [--import old.json] [--json out.json] [--text out.txt] [--export folder]
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "decoder.h"
#include "ui/util.h"
#include "ssjson.h"
#include "export.h"
#include "finds.h"
#include "ttpages.h"
#include "vbirepair.h"
#include "rescache.h"
#include "version.h"
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include "live.h"
#include "norpak26dec.h"
#include <map>
#include "vbisplit.h"
#include "vbichannels.h"
// trcli --split <rec.vbi> [--list <file>] [--out <dir>] [--scan-only] [--threshold 5] [--min-len 20] [--format key]:
// a long recording of several channels one after another cut into parts. Without --list the parts are found
// (and written to <rec>_segments.txt, which can be changed by hand and given back with --list); --scan-only
// writes the list and cuts nothing.
static int splitCli(const std::vector<std::string>& args)
{
    std::string in, list, out;
    bool scanOnly = false;
    SplitParams p;
    VbiFormat force = VbiFormat::Unknown;
    for (size_t i = 1; i < args.size(); i++) {
        const std::string& a = args[i];
        auto next = [&]() { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "--list") list = next();
        else if (a == "--out") out = next();
        else if (a == "--scan-only") scanOnly = true;
        else if (a == "--threshold") p.threshold = atof(next().c_str());
        else if (a == "--min-len") p.minLen = atof(next().c_str());
        else if (a == "--window") p.window = atof(next().c_str());
        else if (a == "--format") force = formatFromKey(next());
        else in = a;
    }
    if (in.empty()) {
        fprintf(stderr, "trcli --split <rec.vbi> [--list <file>] [--out <dir>] [--scan-only] [--threshold 5] [--min-len 20] [--format key]\n");
        return 1;
    }
    SplitFeatures f;
    std::string err;
    int last = -1;
    auto pct = [&](double x) { int v = (int)(x * 100); if (v / 10 != last / 10) { fprintf(stderr, "%d%% ", v); last = v; } };
    fprintf(stderr, "reading %s\n", in.c_str());
    if (!splitScan(in, force, f, pct, nullptr, err)) { fprintf(stderr, "\nerror: %s\n", err.c_str()); return 2; }
    fprintf(stderr, "\n");
    printf("%s: %s, %lld frames (%s)\n", basename(in).c_str(), formatName(f.geom.format), (long long)f.frames, splitTime(f.frames, f.fps).c_str());
    std::vector<SplitSegment> segs;
    if (!list.empty()) {
        if (!splitReadList(list, f, segs, false, err)) { fprintf(stderr, "error: %s\n", err.c_str()); return 2; }
    } else {
        segs = splitDetect(f, p);
        list = splitListPath(in);
        if (!splitWriteList(list, f, segs, err)) { fprintf(stderr, "error: %s\n", err.c_str()); return 2; }
    }
    printf("%3s  %11s  %11s  %11s  %s\n", "#", "start", "end", "length", "part");
    for (size_t i = 0; i < segs.size(); i++)
        printf("%3d  %11s  %11s  %11s  %s%s\n", (int)i + 1, splitTime(segs[i].start, f.fps).c_str(), splitTime(segs[i].end, f.fps).c_str(),
               splitTime(segs[i].end - segs[i].start, f.fps).c_str(), segs[i].name.c_str(), segs[i].use ? "" : "   (left out)");
    printf("list: %s\n", list.c_str());
    if (scanOnly) return 0;
    if (out.empty()) out = splitPartsDir(in);
    int lastPart = -1;
    auto files = splitCutAll(f, segs, out, [&](int k, int n, double) { if (k != lastPart) { lastPart = k; fprintf(stderr, "cutting %d of %d\n", k + 1, n); } }, nullptr, err);
    if (!err.empty()) { fprintf(stderr, "error: %s\n", err.c_str()); return 2; }
    for (auto& fl : files) printf("  %s\n", fl.c_str());
    printf("%d parts in %s\n", (int)files.size(), out.c_str());
    return 0;
}
// trcli --channels <rec.vbi> [<rec2.vbi> ...] [--out <dir>] [--cpu] [--again] [--no-decode] [--no-keep] [--min-unknown 20]:
// the recordings cut into channels (told by the page headers, 8/30 and VPS), the parts of one channel with one
// date glued from all the recordings, each glued channel decoded, its character set chosen and its pages written
// as text (vbichannels.h)
static int channelsCli(const std::vector<std::string>& args)
{
    std::vector<std::string> recs;
    std::string out;
    ChanOptions o;
    for (size_t i = 1; i < args.size(); i++) {
        const std::string& a = args[i];
        auto next = [&]() { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "--out") out = next();
        else if (a == "--cpu") o.gpu = false;
        else if (a == "--gpu") o.gpu = true;
        else if (a == "--again") o.again = true;
        else if (a == "--no-decode") o.decode = false;
        else if (a == "--no-keep") o.keepVbi = false;
        else if (a == "--scan-only") o.scanOnly = true;
        else if (a == "--min-unknown") o.minUnknown = atof(next().c_str());
        else if (a == "--gap") o.gapSec = atof(next().c_str());
        else recs.push_back(abspath(a));
    }
    if (recs.empty()) {
        fprintf(stderr, "trcli --channels <rec.vbi> [<rec2.vbi> ...] [--out <dir>] [--cpu] [--again] [--no-decode] [--no-keep] [--min-unknown 20]\n");
        return 1;
    }
    if (out.empty()) out = path_join(dirname(recs[0]), "channels");
    o.log = [](const std::string& s) { printf("%s\n", s.c_str()); fflush(stdout); };
    std::string err;
    if (!chanRun(recs, abspath(out), o, err)) { fprintf(stderr, "error: %s\n", err.c_str()); return 2; }
    if (!o.scanOnly) printf("\n%s", read_text(path_join(abspath(out), "channels.txt")).c_str());
    return 0;
}
// trcli --norpak26 <folder with *.encoded.bin> [out folder] [catalog.csv ...]: the ТВ-информ files of the Norpak-26
// container (tvinform_files\encoded) deciphered into texts, ARJ volumes (and what unpacks from them), bytes of other
// code pages. The place of each file in the stream (it gives the phase of the cut-out bytes) comes from
// norpak26_catalog.csv in the folder or next to it, and from the catalogs given (of the recordings the files were
// taken from: a row counts when the file it names is there and has the same bytes).
static int norpak26Cli(const std::vector<std::string>& args)
{
    if (args.size() < 2) { fprintf(stderr, "trcli --norpak26 <folder with *.encoded.bin> [out folder] [norpak26_catalog.csv ...]\n"); return 1; }
    std::string dir = abspath(args[1]);
    std::string out = args.size() > 2 ? args[2] : path_join(dirname(dir), "decoded");
    std::vector<Norpak26Input> in;
    for (auto& e : fs::directory_iterator(P(dir))) {
        std::string p = U(e.path()), b = basename(p);
        if (!ends_with_i(b, ".encoded.bin")) continue;
        Norpak26Input x;
        x.name = b.substr(0, b.size() - 12);
        Bytes r = read_file(p);
        x.raw.assign(r.begin(), r.end());
        in.push_back(std::move(x));
    }
    if (in.empty()) { fprintf(stderr, "no *.encoded.bin in %s\n", dir.c_str()); return 1; }
    std::map<std::string, size_t> byName;   // lower-case file name -> input
    for (size_t i = 0; i < in.size(); i++) byName[lower(in[i].name + ".encoded.bin")] = i;
    std::vector<std::string> cats;
    for (const std::string& c : {path_join(dir, "norpak26_catalog.csv"), path_join(dirname(dir), "norpak26_catalog.csv")})
        if (exists(c)) { cats.push_back(c); break; }
    for (size_t i = 3; i < args.size(); i++) cats.push_back(args[i]);
    size_t placed = 0;
    for (auto& c : cats) {
        if (!exists(c)) { fprintf(stderr, "no catalog %s\n", c.c_str()); continue; }
        for (auto& line : split(read_text(c), '\n')) {
            auto f = split(rstrip(line), ',');   // name,timestamp,declared_size,description_copies,data_offset,file
            if (f.size() < 6 || f[4].empty() || f[4][0] < '0' || f[4][0] > '9') continue;
            auto it = byName.find(lower(basename(f[5])));
            if (it == byName.end() || in[it->second].streamOffset >= 0) continue;
            std::string src = f[5];
            if (!exists(src)) src = path_join(path_join(dirname(c), "encoded"), basename(f[5]));
            if (!exists(src)) continue;
            Bytes r = read_file(src);
            if (r.size() != in[it->second].raw.size() || !std::equal(r.begin(), r.end(), in[it->second].raw.begin())) continue;
            in[it->second].streamOffset = atoll(f[4].c_str());
            placed++;
        }
    }
    std::vector<std::string> rep;
    norpak26DecodeAll(in, out, rep);
    printf("%zu files (%zu with their place in the stream)\n", in.size(), placed);
    for (auto& l : rep) printf("%s\n", l.c_str());
    return 0;
}

#ifdef __linux__
#include "linux_live.h"
#include <charconv>
#include <chrono>
#include <thread>

static constexpr char captureUsage[] =
    "trcli --capture <out.vbi> [--seconds N] [--device /dev/vbiN|N|/dev/dvb/adapterN/demux0:PID]\n"
    "trcli --capture-list\n"
    "  Record raw VBI (V4L2 read/MMAP) or DVB teletext PES, and companion .t42 streams (defaults: 60 s, /dev/vbi0).\n";

static int captureCli(const std::vector<std::string>& args)
{
    if (args.size() == 2 && args[1] == "--help") { fputs(captureUsage, stdout); return 0; }
    if (args.size() < 2 || args[1].empty() || args[1][0] == '-') { fputs(captureUsage, stderr); return 1; }
    const std::string& out = args[1];
    int seconds = 60;
    std::string device = "/dev/vbi0";
    for (size_t i = 2; i < args.size(); i += 2) {
        const auto& opt = args[i];
        if (opt != "--seconds" && opt != "--device") {
            fprintf(stderr, "unsupported Linux capture option: %s\n%s", opt.c_str(), captureUsage);
            return 1;
        }
        if (i + 1 >= args.size() || args[i + 1].empty() || args[i + 1][0] == '-') {
            fprintf(stderr, "%s requires a value\n%s", opt.c_str(), captureUsage);
            return 1;
        }
        const auto& value = args[i + 1];
        if (opt == "--seconds") {
            const char* end = value.data() + value.size();
            auto result = std::from_chars(value.data(), end, seconds);
            if (result.ec != std::errc{} || result.ptr != end || seconds < 1) {
                fprintf(stderr, "--seconds requires a positive whole number, got '%s'\n", value.c_str());
                return 1;
            }
        } else {
            device = value.find_first_not_of("0123456789") == std::string::npos ? "/dev/vbi" + value : value;
        }
    }

    LinuxLiveCapture cap;
    std::string err;
    if (!cap.start(device, err)) { fprintf(stderr, "cannot start capture on %s: %s\n", device.c_str(), err.c_str()); return 1; }
    LiveDecoder& dec = cap.decoder();
    if (!cap.record(out, err)) { cap.stop(); fprintf(stderr, "cannot record: %s\n", err.c_str()); return 1; }
    printf("recording %s to %s for %d seconds\n", device.c_str(), out.c_str(), seconds);
    const auto start = std::chrono::steady_clock::now();
    for (int s = 0; s < seconds && cap.running(); ++s) {
        std::this_thread::sleep_until(start + std::chrono::seconds(s + 1));
        if ((s + 1) % 5 == 0 || s + 1 == seconds) {
            printf("%3d s  %lld frames\n", s + 1, (long long)dec.recordedFrames());
            fflush(stdout);
        }
    }
    const bool stoppedEarly = !cap.running();
    const std::string captureError = cap.error();
    cap.stop();
    cap.record("", err);
    const auto frames = dec.recordedFrames();
    if (stoppedEarly || !captureError.empty()) {
        fprintf(stderr, "capture on %s stopped: %s\n", device.c_str(), captureError.empty() ? "device stopped unexpectedly" : captureError.c_str());
        return 1;
    }
    if (!frames) { fprintf(stderr, "no raw VBI frames recorded from %s\n", device.c_str()); return 1; }
    printf("written %s (+ .t42)\n", out.c_str());
    return 0;
}
#endif

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#include "capture.h"

// trcli --replay <rec.vbi> [--format key]: a recording through the live decoder -> <rec>.t42 and
// <rec>.raw.t42 (every packet with a good address, binary rows included)
static int replayCli(const std::vector<std::string>& args)
{
    if (args.size() < 2) { fprintf(stderr, "trcli --replay <rec.vbi> [--format saa713x-pal] [--start F] [--frames N] [--realtime] [--loops N]\n"); return 1; }
    std::string in = args[1], key;
    // the streams written next to the recording replace the ones there (a live capture's own .t42 / .raw.t42):
    // those are kept as .bak first (once - an older .bak is the original)
    for (const char* ext : {".t42", ".raw.t42"}) {
        std::string p = in.substr(0, in.find_last_of('.')) + ext;
        std::error_code ec;
        if (exists(p) && std::filesystem::file_size(std::filesystem::u8path(p), ec) > 0 && !exists(p + ".bak")) {
            std::filesystem::rename(std::filesystem::u8path(p), std::filesystem::u8path(p + ".bak"), ec);
            if (!ec) printf("kept %s as .bak\n", p.c_str());
        }
    }
    int64_t start = 0, limit = -1;
    bool manual = false, realtime = false;   // --realtime: frame by frame at the speed of the air, waiting for nothing
    int loops = 1;                           // --loops: played over and over, as "Test file" does
    std::vector<std::pair<int, LineForce>> forces;   // --line <index in the frame>=<key>, as a click in the capture window
    for (size_t i = 2; i < args.size(); i += 2) {
        if (args[i] == "--manual") { manual = true; i--; continue; }
        if (args[i] == "--realtime") { realtime = true; i--; continue; }
        if (i + 1 >= args.size()) break;
        if (args[i] == "--line") { auto e = args[i + 1].find('='); if (e != std::string::npos) forces.push_back({atoi(args[i + 1].c_str()), lineForceFromKey(args[i + 1].substr(e + 1))}); }
        else if (args[i] == "--format") key = args[i + 1];
        else if (args[i] == "--start") start = atoll(args[i + 1].c_str());
        else if (args[i] == "--frames") limit = atoll(args[i + 1].c_str());
        else if (args[i] == "--loops") loops = std::max(1, atoi(args[i + 1].c_str()));
    }
    if (key.empty()) {   // the layout as the capture window finds it for a test file
        DecodeResult r;
        DecodeOptions o;
        std::string e;
        o.probeOnly = true;
        key = decodeFile(in, o, r, e) ? formatKey(r.geom.format) : "saa713x-pal";
        printf("layout: %s\n", key.c_str());
    }
    VbiFormat format = formatFromKey(key);
    if (format == VbiFormat::Unknown) { fprintf(stderr, "unknown format %s\n", key.c_str()); return 1; }
    VbiFile file;
    std::string err;
    if (!file.open(in, err, format)) { fprintf(stderr, "%s: %s\n", in.c_str(), err.c_str()); return 1; }
    const VbiGeometry& g = file.geom();
    start = std::clamp<int64_t>(start, 0, g.frames);
    int64_t n = g.frames - start;
    if (limit >= 0) n = std::min(n, limit);
    LiveDecoder dec;
    dec.reset(g);
    dec.setManual(manual);
    for (auto& f : forces) dec.setLineForce(f.first, (int)f.second);
    if (!dec.record(in, err, false)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
    std::vector<uint8_t> frame;
    const int64_t whole = n * loops;
    const auto began = std::chrono::steady_clock::now();
    double slowest = 0;
    int late = 0;
    bool bent = false;
    for (int64_t f = 0; f < whole; f++) {
        if (file.read(start + f % n, 1, frame) != 1) break;
        if (realtime) {
            const auto due = began + std::chrono::microseconds((int64_t)(f * (g.pal ? 40000.0 : 33366.7)));
            const auto now = std::chrono::steady_clock::now();
            if (now < due) std::this_thread::sleep_until(due);
            else if (now - due > std::chrono::seconds(1)) late++;   // the capture window would skip frames now
        }
        const auto t = std::chrono::steady_clock::now();
        dec.feed(frame.data());
        slowest = std::max(slowest, std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count());
        if (dec.bentReading() != bent) {
            bent = !bent;
            printf("frame %lld (%.0f s): %s\n", (long long)f, f / (g.pal ? 25.0 : 29.97), bent ? "read by the reader for a bent channel" : "read by the lines again");
        }
        if (!realtime && f % 125 == 124) { dec.joinProbe(); dec.waitTemplates(); dec.waitBent(); }   // every 5 s chunk goes through the probe (live it runs beside)
        if (realtime && f % 250 == 249) {
            LiveSnapshot now;
            dec.snapshot(now, 0);
            printf("%4.0f s: %zu pages, slowest frame %.0f ms%s%s\n", (f + 1) / 25.0, now.list.size(), slowest * 1000, now.bent.empty() ? "" : "  -  ", now.bent.c_str());
            fflush(stdout);
            slowest = 0;
        }
        if (f % 500 == 0) { fprintf(stderr, "\r%lld / %lld frames", (long long)f, (long long)whole); }
    }
    if (realtime) printf("frames more than a second late: %d\n", late);
    dec.bentFlush();
    dec.record("", err);
    dec.joinProbe();
    LiveSnapshot sn;
    dec.snapshot(sn, 0);
    if (auto r = dec.pages525())
        printf("live 525 lines: Japanese %zu pages, NABTS %zu records, StarSight %zu programmes / %zu show lists / %zu channels\n",
               r->jtes.pages.size(), r->nabtsRecords.size(), r->db.programs.size(), r->db.showLists.size(), r->db.channels.size());
    for (auto& l : sn.lines)
        if (!l.vitc.empty()) printf("line %d: VITC %s\n", l.lineNo, l.vitc.c_str());
    // the line map as the capture window shows it: live name, then the probe's
    for (auto& l : sn.lines)
        if (!l.kind.empty() || !l.probe.empty())
            printf("       line %3d f%d  %-22s %-38s %3d%%  %d packets\n", l.lineNo, l.field, l.kind.c_str(), l.probe.c_str(), (int)std::lround(l.good * 100), l.packets);
    if (!sn.vps.empty()) printf("VPS: %s\n", sn.vps.c_str());
    if (!sn.wss.empty()) printf("WSS: %s\n", sn.wss.c_str());
    {
        LiveVps vi = dec.vpsInfo();
        for (auto& e : vi.history) printf("  VPS from frame %lld: %s\n", (long long)e.frame, e.text.c_str());
        for (auto& e : vi.wssHistory) printf("  WSS from frame %lld: %s\n", (long long)e.frame, e.text.c_str());
    }
    dec.finds();       // starts writing the «Бизнес-Текст» files (in a thread, as live)
    dec.waitFiles();
    printf("%s\n", dec.btStatus().c_str());
    printf("files: %s\n", dec.filesDir().c_str());
    for (auto& f : dec.finds())
        printf("  %-9s %s%s  [%s]  %s  %s, %s  %s\n", f.kind == Find::File ? "FILE" : f.kind == Find::Announced ? "ANNOUNCED" : f.kind == Find::Text ? "TEXT" : "TEST",
               f.name.c_str(), f.shortName.empty() ? "" : (" (" + f.shortName + ")").c_str(), f.type.c_str(), f.status.c_str(), f.service.c_str(), f.where.c_str(), f.when.c_str());
    if (sn.channels.size() > 1) {
        printf("\nchannels (each with its own pages):\n");
        int all = 0;
        for (auto& c : sn.channels) {
            printf("  %-12s %-28s %4d pages%s\n", c.key.empty() ? "-" : c.key.c_str(), c.name.c_str(), c.pages, c.onAir ? "  (on the air at the end)" : "");
            all += c.pages;
        }
        printf("  %d pages in all\n", all);
    }
    printf("\n%lld frames, %zu packets, %zu pages\n", (long long)n, sn.packets, sn.list.size());
    return 0;
}

static int captureCli(const std::vector<std::string>& args)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    auto devs = captureDevices();
    if (args[0] == "--capture-list") {
        for (size_t i = 0; i < devs.size(); i++) printf("%zu  %s%s\n", i, devs[i].name.c_str(), devs[i].vbi ? "  (raw VBI)" : "");
        return 0;
    }
    std::string out = args.size() > 1 ? args[1] : "";
    int seconds = 60, device = -1, input = -1, videoTop = 0;
    long channel = -1;
    std::string standard;
    int picW = 0, picH = 0, hsync = -1, vsync = -1;
    for (size_t i = 2; i + 1 < args.size(); i += 2) {
        if (args[i] == "--hsync") hsync = atoi(args[i + 1].c_str());   // Behold line / frame sync mode (Capture::syncMode)
        if (args[i] == "--vsync") vsync = atoi(args[i + 1].c_str());
        if (args[i] == "--seconds") seconds = atoi(args[i + 1].c_str());
        else if (args[i] == "--device") device = atoi(args[i + 1].c_str());
        else if (args[i] == "--input") input = atoi(args[i + 1].c_str());
        else if (args[i] == "--channel") channel = atol(args[i + 1].c_str());
        else if (args[i] == "--video-top") videoTop = atoi(args[i + 1].c_str());
        else if (args[i] == "--standard") standard = args[i + 1];
        else if (args[i] == "--picture") sscanf(args[i + 1].c_str(), "%dx%d", &picW, &picH);
    }
    if (out.empty()) { fprintf(stderr, "trcli --capture <out.vbi> [--seconds N] [--device I] [--input I] [--channel N] [--standard S] [--picture WxH]\n"); return 1; }
    if (device < 0)
        for (size_t i = 0; i < devs.size(); i++)
            if (devs[i].vbi) { device = (int)i; break; }
    if (device < 0 || device >= (int)devs.size()) { fprintf(stderr, "no capture card with a raw VBI pin\n"); return 1; }
    Capture cap;
    LiveDecoder dec;
    std::string err;
    if (!cap.open(device, err)) { fprintf(stderr, "cannot open %s: %s\n", devs[device].name.c_str(), err.c_str()); return 1; }
    if (input >= 0) cap.setInput(input);
    if (picW > 0 && picH > 0) cap.setPictureSize(picW, picH);   // --picture WxH (bt8x8: larger than 384x288 loses VBI fields)
    if (channel >= 0 && cap.hasTuner()) cap.setChannel(channel);
    // --hsync / --vsync N: the card's sync modes for this capture (put back afterwards)
    int oldH = cap.syncMode(0), oldV = cap.syncMode(1);
    if (hsync >= 0) printf("line sync %d%s\n", hsync, cap.setSyncMode(0, hsync) ? "" : " (refused by the card)");
    if (vsync >= 0) printf("frame sync %d%s\n", vsync, cap.setSyncMode(1, vsync) ? "" : " (refused by the card)");
    // --standard "PAL D" / SECAM / NTSC ...: the first standard of the card whose name starts with it
    if (!standard.empty()) {
        bool found = false;
        for (auto& st : captureStandards())
            if (_strnicmp(st.name, standard.c_str(), standard.size()) == 0 && (cap.standards() & st.bit)) {
                printf("standard %s%s\n", st.name, cap.setStandard(st.bit) ? "" : " (refused by the card)");
                found = true;
                break;
            }
        if (!found) fprintf(stderr, "the card has no standard %s\n", standard.c_str());
    }
    auto in = cap.inputs();
    printf("%s, input %s%s\n", devs[device].name.c_str(), cap.input() >= 0 && cap.input() < (int)in.size() ? in[cap.input()].c_str() : "?",
           cap.hasTuner() ? (", channel " + std::to_string(cap.channel())).c_str() : "");
    cap.onFrame = [&](const uint8_t* f) { dec.push(f, cap.geom().frameBytes()); };
    // --video-top N: the luma of the top N rows of every picture frame -> <out>.top (u16 w, u16 N, then rows)
    FILE* top = nullptr;
    if (videoTop > 0) top = _wfopen(widen(out + ".top").c_str(), L"wb");
    std::mutex topMu;
    if (top)
        cap.onVideo = [&](const uint8_t* p, int w, int h, int stride) {
            std::lock_guard<std::mutex> lk(topMu);
            uint16_t hd[2] = {(uint16_t)w, (uint16_t)std::min(videoTop, h)};
            fwrite(hd, 2, 2, top);
            std::vector<uint8_t> y(w);
            for (int r = 0; r < hd[1]; r++) {
                for (int x = 0; x < w; x++) y[x] = p[(size_t)r * stride + 2 * x];
                fwrite(y.data(), 1, w, top);
            }
        };
    if (!cap.run(err)) { fprintf(stderr, "cannot start: %s\n", err.c_str()); return 1; }
    dec.reset(cap.geom());
    printf("VBI: %s\n", cap.vbiInfo().c_str());
    if (!dec.record(out, err)) { fprintf(stderr, "cannot record: %s\n", err.c_str()); cap.stop(); return 1; }
    for (int s = 1; s <= seconds; s++) {
        Sleep(1000);
        if (s % 5 && s != seconds) continue;
        LiveSnapshot sn;
        dec.snapshot(sn, 0);
        printf("%3d s  %lld frames, %zu packets, %zu pages%s%s\n", s, (long long)dec.recordedFrames(), sn.packets, sn.list.size(),
               sn.channel.empty() ? "" : (", " + sn.channel).c_str(), "");
        if (s == seconds)   // what each line carries, at the end
            for (auto& l : sn.lines)
            if (!l.kind.empty() || !l.probe.empty()) printf("       line %3d f%d  %-22s %s\n", l.lineNo, l.field, l.kind.c_str(), l.probe.c_str());
        fflush(stdout);
    }
    dec.record("", err);
    cap.stop();
    if (hsync >= 0 && oldH >= 0) cap.setSyncMode(0, oldH);
    if (vsync >= 0 && oldV >= 0) cap.setSyncMode(1, oldV);
    if (top) { std::lock_guard<std::mutex> lk(topMu); fclose(top); top = nullptr; }
    dec.stopWorker();
    dec.joinProbe();
    printf("written %s (+ .t42)\n", out.c_str());
    return 0;
}

// trcli --follow <rec.vbi> [--format key] [--seconds N] [--out dir] [--idle S]: the recording read as it grows.
// The frames that came since the last look go through the live decoder (the same voting over the copies of a
// page as the capture window); every few hundred frames the ready pages are written as clean text to <out>,
// and at the end the session's packets make <out>/live.t42 - the program opens it as any teletext stream.
static int followCli(const std::vector<std::string>& args)
{
    if (args.size() < 2) {
        fprintf(stderr, "trcli --follow <rec.vbi> [--format saa713x-pal] [--seconds N] [--out dir] [--idle S]\n");
        return 1;
    }
    std::string in = args[1], key = "saa713x-pal", out;
    int seconds = 0, idle = 60, every = 500;
    for (size_t i = 2; i + 1 < args.size(); i += 2) {
        if (args[i] == "--format") key = args[i + 1];
        else if (args[i] == "--seconds") seconds = atoi(args[i + 1].c_str());
        else if (args[i] == "--out") out = args[i + 1];
        else if (args[i] == "--idle") idle = atoi(args[i + 1].c_str());
        else if (args[i] == "--every") every = std::max(50, atoi(args[i + 1].c_str()));
    }
    VbiGeometry g = formatGeometry(formatFromKey(key));
    if (g.format == VbiFormat::Unknown) { fprintf(stderr, "unknown format %s\n", key.c_str()); return 1; }
    int64_t fb = g.fileFrameBytes();
    FILE* fi = _wfopen(widen(in).c_str(), L"rb");
    if (!fi || fb <= 0) { fprintf(stderr, "cannot open %s\n", in.c_str()); return 1; }
    if (out.empty()) out = in.substr(0, in.find_last_of('.')) + "_live";
    std::filesystem::create_directories(std::filesystem::u8path(out));
    LiveDecoder dec;
    dec.reset(g);
    dec.setGpu(true);
    std::vector<uint8_t> frame((size_t)fb);
    int64_t pos = 0, frames = 0, lastDump = -1000000;
    // телесофт 8-го журнала: шапка страницы 800..8FF несёт имя файла и номер блока, строки 3..23 — 840 байт блока
    struct TsBlock { std::string name; int total = 0; long size = 0; std::vector<uint8_t> data; bool ready = false; };
    std::map<std::string, std::map<int, TsBlock>> tsFiles;   // имя файла -> блок -> содержимое
    auto nib = [](unsigned v) -> int {
        switch (v & 0x7F) {
        case 0x15: return 0; case 0x02: return 1; case 0x49: return 2; case 0x5E: return 3;
        case 0x64: return 4; case 0x73: return 5; case 0x38: return 6; case 0x2F: return 7;
        case 0xD0: return 8; case 0xC7: return 9; case 0x8C: return 10; case 0x9B: return 11;
        case 0xA1: return 12; case 0xB6: return 13; case 0xFD: return 14; case 0xEA: return 15;
        }
        return -1;
    };
    // the ready pages of the session so far: every subpage with at least 20 rows, as clean text
    auto writePages = [&]() {
        LiveSnapshot all;
        dec.snapshot(all, 0);
        int ready = 0, files = 0;
        auto dir = std::filesystem::u8path(out);
        for (auto& kv : all.list) {
            LiveSnapshot one;
            dec.snapshot(one, kv.first);
            auto it = one.pages.find(kv.first);
            if (it == one.pages.end()) continue;
            int nsub = (int)it->second.size();
            int sub = 0;
            for (auto& sb : it->second) {
                sub++;
                const LivePage& pg = sb.second;
                if (pg.rows.size() < 20) continue;
                std::string cs = all.charset.empty() ? "cyr2" : all.charset;
                const Charset& t = charset_table(cs, pg.national);
                std::string txt;
                for (int r = 0; r < 25; r++) {
                    auto ri = pg.rows.find(r);
                    if (ri == pg.rows.end()) continue;
                    std::u32string u;
                    for (int c = 0; c < 40; c++) {
                        unsigned v = ri->second[c];
                        u += v >= 0x20 && v < 0x80 ? t[v - 0x20] : U' ';
                    }
                    while (!u.empty() && u.back() == U' ') u.pop_back();
                    if (u.empty()) continue;
                    txt += from_u32(u) + "\n";
                }
                char name[48];
                if (nsub > 1) snprintf(name, sizeof name, "%03X_%d.txt", kv.first, sub);
                else snprintf(name, sizeof name, "%03X.txt", kv.first);
                FILE* f = _wfopen((dir / std::filesystem::u8path(name)).c_str(), L"wb");
                if (f) { fwrite(txt.data(), 1, txt.size(), f); fclose(f); ready++; }
                // 8-й журнал: блок телесофта
                if (kv.first >= 0x800 && kv.first <= 0x8FF && pg.rows.count(0)) {
                    const Row& h = pg.rows.at(0);
                    std::string nm;
                    for (int c = 11; c < 22; c++) { unsigned v = h[c] & 0x7F; if (v > 0x20 && v < 0x7F) nm += (char)v; }
                    int a = h.size() > 26 ? nib(h[25]) : -1, b = h.size() > 26 ? nib(h[26]) : -1;
                    if (!nm.empty() && a >= 0 && b >= 0) {
                        int blk = a * 8 + b;
                        TsBlock& tb = tsFiles[nm][blk];
                        tb.name = nm;
                        if (pg.rows.count(2)) {   // «имя размер блок всего»
                            std::string s2;
                            const Row& r2 = pg.rows.at(2);
                            for (int c = 0; c < 40; c++) { unsigned v = r2[c] & 0x7F; s2 += v >= 0x20 && v < 0x7F ? (char)v : ' '; }
                            long sz = 0; int got = -1, tot = 0;
                            if (sscanf(s2.c_str(), "%*s %ld %d %d", &sz, &got, &tot) >= 2) { tb.size = sz; tb.total = tot; }
                        }
                        tb.data.assign(21 * 40, 0);
                        for (int r = 3; r <= 23; r++) {
                            auto ri = pg.rows.find(r);
                            if (ri == pg.rows.end()) continue;
                            for (int c = 0; c < 40; c++) tb.data[(r - 3) * 40 + c] = ri->second[c] & 0x7F;
                        }
                    }
                }
            }
        }
        // файлы телесофта: каждый блок отдельно и файл целиком, когда все блоки на месте
        if (!tsFiles.empty()) {
            std::filesystem::path fd = dir / std::filesystem::u8path("files");
            std::filesystem::create_directories(fd);
            for (auto& kv : tsFiles) {
                std::string safe = kv.first;
                for (auto& ch : safe) if (ch == '/' || ch == '\\' || ch == ':') ch = '_';
                int have = 0, total = 0;
                for (auto& b : kv.second) { total = std::max(total, b.first + 1); b.second.ready = true; }
                std::string all;
                for (int i = 0; i < total; i++) {
                    auto bi = kv.second.find(i);
                    if (bi == kv.second.end()) continue;
                    have++;
                    char bn[64];
                    snprintf(bn, sizeof bn, "%s_b%02d.bin", safe.c_str(), i);
                    FILE* f = _wfopen((fd / std::filesystem::u8path(bn)).c_str(), L"wb");
                    if (f) { fwrite(bi->second.data.data(), 1, bi->second.data.size(), f); fclose(f); }
                    all.append((const char*)bi->second.data.data(), bi->second.data.size());
                }
                if (have == total && total > 0) {
                    FILE* f = _wfopen((fd / std::filesystem::u8path(safe)).c_str(), L"wb");
                    if (f) { fwrite(all.data(), 1, all.size(), f); fclose(f); files++; }
                }
            }
        }
        printf("pages %zu, ready %d, files %d, packets %zu, frames %lld\n", all.list.size(), ready, files,
               all.packets, (long long)frames);
        fflush(stdout);
    };
    int64_t t0 = GetTickCount64(), lastGrow = t0;
    for (;;) {
        _fseeki64(fi, 0, SEEK_END);
        int64_t avail = _ftelli64(fi) / fb;
        if (avail > pos) {
            lastGrow = GetTickCount64();
            _fseeki64(fi, pos * fb, SEEK_SET);
            while (pos < avail) {
                if (fread(frame.data(), 1, (size_t)fb, fi) != (size_t)fb) break;
                dec.feed(frame.data());
                pos++; frames++;
                if (frames % 250 == 0) dec.joinProbe();
            }
            if (frames - lastDump >= every) { lastDump = frames; writePages(); }
        }
        if (seconds && (int64_t)(GetTickCount64() - t0) / 1000 >= seconds) break;
        if (!seconds && (int64_t)(GetTickCount64() - lastGrow) / 1000 >= idle) break;
        Sleep(1000);
    }
    writePages();
    // «сохранить страницы»: все пакеты сессии одним потоком, как .t42 живой записи
    {
        std::vector<uint8_t> pk = dec.sessionPackets();
        FILE* f = _wfopen((std::filesystem::u8path(out) / std::filesystem::u8path("live.t42")).c_str(), L"wb");
        if (f) { fwrite(pk.data(), 1, pk.size(), f); fclose(f); }
        printf("live.t42: %zu packets, %zu bytes -> %s\n", pk.size() / 42, pk.size(), out.c_str());
    }
    fclose(fi);
    return 0;
}

int wmain(int argc, wchar_t** wargv)
{
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> args;
    for (int i = 1; i < argc; i++) args.push_back(narrow(wargv[i]));
#else
int main(int argc, char** argv)
{
    std::vector<std::string> args;
    for (int i = 1; i < argc; i++) args.push_back(argv[i]);
#endif
    if (args.empty()) {
        printf("Teletext Rescue " TR_VERSION " - trcli\n"
               "usage: trcli <capture.vbi> [--gpu] [--format tbc|bttv|cx88|saa7134|cx23885|em28xx|ivtv]\n"
               "             [--threads N] [--frames N] [--unverified] [--again] [--reunpack] [--clean] [--squash v1|v3|auto|aggressive|...]\n"
               "             [--repair noise=30,dropout=50,align=40,...]\n"
               "       trcli --channels <rec.vbi> [<rec2.vbi> ...] [--out dir] [--cpu] [--no-decode] [--no-keep] [--scan-only]\n"
               "       trcli --split <long.vbi> [--list parts.txt] [--out dir] [--scan-only] [--threshold 5] [--min-len 20]\n"
               "         a recording of several channels one after another cut into parts\n"
               "  .flac recordings are unpacked once to x_vbi/x.vbi next to them; --reunpack does it again\n"
               "  a recording decoded before opens from <recording>_vbi/results.trc; --again decodes it again\n"
               "             [--import old.json] [--json out.json] [--text out.txt]\n");
#ifdef __linux__
        fputs(captureUsage, stdout);
#endif
        return 1;
    }
#ifdef _WIN32
    // trcli --capture <out.vbi> [--seconds N] [--device I] [--input I] [--channel N] [--standard S]: record from a capture
    // card without the window (the live decoder writes <out>.vbi and <out>.t42); --capture-list shows cards
    if (!args.empty() && (args[0] == "--capture" || args[0] == "--capture-list")) return captureCli(args);
    if (!args.empty() && args[0] == "--replay") return replayCli(args);
    if (!args.empty() && args[0] == "--follow") return followCli(args);
#elif defined(__linux__)
    if (args[0] == "--capture") return captureCli(args);
    if (args[0] == "--capture-list") {
        auto devs = LinuxLiveCapture::listDevices();
        if (devs.empty()) { printf("no V4L2 raw VBI (/dev/vbi*) or DVB (/dev/dvb/*) devices found\n"); return 0; }
        for (size_t i = 0; i < devs.size(); i++)
            printf("%zu  %s  %s%s\n", i, devs[i].path.c_str(), devs[i].name.c_str(),
                   devs[i].dvb ? "  (DVB)" : devs[i].streaming ? "  (V4L2 MMAP)" : "  (V4L2 read)");
        return 0;
    }
#endif
    if (!args.empty() && args[0] == "--norpak26") return norpak26Cli(args);
    if (!args.empty() && args[0] == "--split") return splitCli(args);
    if (!args.empty() && args[0] == "--channels") return channelsCli(args);
    // trcli --text-pages <x_vbi\teletext> <out dir>: the pages of a decoded project written as text again (as --channels
    // writes them), e.g. after a character set was added - no decoding
    if (!args.empty() && args[0] == "--text-pages") {
        if (args.size() < 3) { fprintf(stderr, "trcli --text-pages <x_vbi\\teletext> <out dir>\n"); return 1; }
        int n = ttWriteTextPages(abspath(args[1]), abspath(args[2]));
        printf("%d pages as text in %s\n", n, abspath(args[2]).c_str());
        return n > 0 ? 0 : 2;
    }
    // trcli --repair-measure <rec.vbi> <spec> [first frame] [frames] [--format key]: what a VBI repair does to the
    // teletext, per line (as the repair window's Measure)
    if (!args.empty() && args[0] == "--repair-measure") {
        if (args.size() < 3) { fprintf(stderr, "trcli --repair-measure <rec.vbi> <noise=30,...> [first] [frames] [--format key]\n"); return 1; }
        VbiRepair rp;
        std::string err;
        if (!vbiRepairParse(args[2], rp, err)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
        int64_t from = args.size() > 3 && args[3][0] != '-' ? atoll(args[3].c_str()) : 0;
        int64_t count = args.size() > 4 && args[4][0] != '-' ? atoll(args[4].c_str()) : 100;
        VbiFormat f = VbiFormat::Unknown;
        for (size_t i = 3; i + 1 < args.size(); i++) if (args[i] == "--format") f = formatFromKey(args[i + 1]);
        VbiRepairMeasure ms;
        if (!liveRepairMeasure(args[1], f, rp, from, count, ms, err)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
        for (auto& s : ms.lines)
            if (s.packets[0] || s.packets[1]) printf("line %2d  packets %4d -> %4d\n", s.index, s.packets[0], s.packets[1]);
        printf("all lines: packets %ld -> %ld, parity errors %.2f%% -> %.2f%% (%s)\n", ms.packets[0], ms.packets[1],
               ms.bytes[0] ? 100.0 * ms.bad[0] / ms.bytes[0] : 0.0, ms.bytes[1] ? 100.0 * ms.bad[1] / ms.bytes[1] : 0.0, rp.text().c_str());
        return 0;
    }
    DecodeOptions opt;
    std::string in, jsonOut, textOut, importJson, exportDir;
    bool cleanPages = false;
    std::string squashMode;   // --squash v1|v3|auto|<profile>: Clean pages by the VHSTTX squash
    std::string destDir;      // --dest <dir>: where clean.t42 and the cleaned pages go (as the GUI's folder choice)
    std::string repairSpec;   // --repair noise=30,dropout=50: VBI repair (VHSTTX) before decoding
    for (size_t i = 0; i < args.size(); i++) {
        const std::string& a = args[i];
        auto next = [&]() { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "--gpu") opt.gpu = true;
        else if (a == "--cpu") opt.gpu = false;
        else if (a == "--threads") opt.threads = atoi(next().c_str());
        else if (a == "--frames") opt.maxFrames = atoll(next().c_str());
        else if (a == "--unverified") opt.keepUnverified = true;
        else if (a == "--reunpack") opt.reunpack = opt.again = true;
        else if (a == "--again") opt.again = true;
        else if (a == "--clean") cleanPages = true;
        else if (a == "--squash") { cleanPages = true; squashMode = next(); }
        else if (a == "--dest") { cleanPages = true; destDir = next(); }
        else if (a == "--json") jsonOut = next();
        else if (a == "--text") textOut = next();
        else if (a == "--export") exportDir = next();
        else if (a == "--import") importJson = next();
        else if (a == "--dump") opt.dumpDir = next();
        else if (a == "--line") {   // --line <stored line index>=<cc|sr|amol|gemstar|tvi1|tvi2|fast|wst|vitc|test|norpak|none>
            std::string v = next();
            size_t e = v.find('=');
            LineForce f = e == std::string::npos ? LineForce::Count : lineForceFromKey(v.substr(e + 1));
            if (f == LineForce::Count) { fprintf(stderr, "--line wants <index>=<auto|none|cc|sr|amol|gemstar|tvi1|tvi2|fast|wst|vitc|test|norpak>\n"); return 1; }
            opt.lineForce[atoi(v.substr(0, e).c_str())] = f;
            opt.again = true;
        }
        else if (a == "--format") {
            std::string k = next();
            opt.force = formatFromKey(k);
            if (opt.force == VbiFormat::Unknown && k != "auto") {
                fprintf(stderr, "unknown format '%s' (tbc bttv cx88 saa7134 cx23885 em28xx ivtv bttv-pal cx88-pal cx23885-pal em28xx-pal auto)\n", k.c_str());
                return 1;
            }
        }
        else if (a == "--repair") repairSpec = next();
        else in = a;
    }
    int lastPct = -1;
    opt.progress = [&](double f, const std::string&) {
        int p = (int)(f * 100);
        if (p / 10 != lastPct / 10) { fprintf(stderr, "%d%% ", p); lastPct = p; }
    };
    if (!repairSpec.empty()) {   // VBI repair (VHSTTX): a repaired copy next to the recording, decoded instead of it
        VbiRepair rp;
        std::string rerr;
        if (!vbiRepairParse(repairSpec, rp, rerr)) { fprintf(stderr, "%s\n", rerr.c_str()); return 1; }
        std::string out = in.substr(0, in.find_last_of('.')) + "_repaired.vbi";
        fprintf(stderr, "VBI repair (%s) -> %s\n", rp.text().c_str(), out.c_str());
        if (!vbiRepairFile(in, out, opt.force, rp, [&](double x) { opt.progress(x, ""); }, nullptr, rerr)) { fprintf(stderr, "repair: %s\n", rerr.c_str()); return 1; }
        fprintf(stderr, "\n");
        in = out;
        opt.again = true;
    }
    DecodeResult r;
    std::string err;
    bool cached = !opt.again && opt.lineForce.empty() && opt.maxFrames == 0 && opt.force == VbiFormat::Unknown && resultsCached(in) && loadResults(in, r, err);
    if (cached) fprintf(stderr, "saved results: %s (--again decodes again)\n", resultsCachePath(in).c_str());
    if (!cached && !decodeFile(in, opt, r, err)) {
        for (auto& l : r.log) fprintf(stderr, "%s\n", l.c_str());
        fprintf(stderr, "\nerror: %s\n", err.c_str());
        return 2;
    }
    fprintf(stderr, "\n");
    if (!importJson.empty()) {
        SsDatabase old;
        if (!ssImportJson(importJson, old, err)) fprintf(stderr, "import: %s\n", err.c_str());
        // old data first, then the freshly decoded packets update it
        SsStats fresh = r.db.stats;
        old.merge(r.db);
        r.db = old;
        r.db.stats.commands = fresh.commands;
    }
    std::string sum = summarize(r);
    for (size_t p; (p = sum.find('\r')) != std::string::npos;) sum.erase(p, 1);
    printf("%s", sum.c_str());
    // files and texts of their own, as the window "Found files and texts" lists them
    prepareFinds(r, [](const std::string& s) { fprintf(stderr, "%s\n", s.c_str()); });
    auto finds = findsOf(r);
    if (!finds.empty()) printf("\nFound files and texts:\n");
    for (auto& f : finds)
        printf("  %-9s %s%s  [%s]  %s  %s, %s  %s\n", f.kind == Find::File ? "FILE" : f.kind == Find::Announced ? "ANNOUNCED" : f.kind == Find::Text ? "TEXT" : "TEST",
               f.name.c_str(), f.shortName.empty() ? "" : (" (" + f.shortName + ")").c_str(), f.type.c_str(), f.status.c_str(), f.service.c_str(), f.where.c_str(), f.when.c_str());
    if (!jsonOut.empty() && !ssExportJson(jsonOut, r.db, &r, err)) fprintf(stderr, "%s\n", err.c_str());
    if (!textOut.empty()) {
        FILE* f = _wfopen(widen(textOut).c_str(), L"wb");
        if (f) {
            fprintf(f, "%s\n", sum.c_str());
            for (auto& l : captionsTimed(r)) fprintf(f, "%s\n", l.c_str());
            for (auto& l : r.xds) fprintf(f, "%s\n", l.c_str());
            for (auto& m : r.silentRadio) fprintf(f, "[SR frame %lld]%s%s %s\n", (long long)m.frame, m.zone.empty() ? "" : " zone ", m.zone.c_str(), m.text.c_str());
            for (auto& a : r.amol)
                for (auto& t : a.stamps)
                    fprintf(f, "[AMOL frame %lld] %s%s\n", (long long)t.frame, t.text().c_str(), t.parityOk ? "" : "  (parity error)");
            for (auto& g : r.gemstar)
                for (auto& m : g.messages)
                    fprintf(f, "[Gemstar frame %lld L%d F%d] %s %s%s\n", (long long)m.frame, g.lineNo, g.field, m.x2 ? "2x" : "1x", m.hex().c_str(),
                            m.copies > 1 ? (" (x" + std::to_string(m.copies) + ")").c_str() : "");
            for (auto& l : r.fastText) fprintf(f, "%s\n", l.c_str());
            for (auto& l : r.db.log) fprintf(f, "%s\n", l.c_str());
            fclose(f);
        }
    }
    if (cleanPages && !r.teletext.project.empty()) {
        // teletext pages cleaned as in the GUI's "Clean pages": <project>/clean
        try {
            std::string note, out = ttClean(r.teletext.project, console_progress(), note, destDir, squashMode);
            printf("\nClean pages: %s\ncleaned project: %s\n", note.c_str(), out.c_str());
        } catch (std::exception& e) { fprintf(stderr, "clean: %s\n", e.what()); }
    }
    if (!exportDir.empty()) {
        try {
            printf("%s", exportResult(r, exportDir, console_progress()).c_str());
        } catch (std::exception& e) {
            fprintf(stderr, "export: %s\n", e.what());
            return 1;
        }
    }
    return 0;
}
