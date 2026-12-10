// Splitting a long VBI recording into parts: see vbisplit.h.
#include "vbisplit.h"
#include "decoder.h"
#include "ui/util.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
// fingerprint of one frame: spread of each line, then half its level
constexpr float kLevelWeight = 0.5f;
constexpr double kNtscFps = 30000.0 / 1001.0;

int dims(const SplitFeatures &f) { return 2 * f.lines; }
inline float X(const SplitFeatures &f, int64_t t, int d)
{
    return d < f.lines ? f.sd[(size_t)t * f.lines + d] : kLevelWeight * f.mean[(size_t)t * f.lines + d - f.lines];
}

// per-dimension median over frames [s, e)
std::vector<float> medianSig(const SplitFeatures &f, int64_t s, int64_t e)
{
    int D = dims(f);
    std::vector<float> out(D, 0), v;
    if (e <= s) return out;
    // long parts: every k-th frame is enough for a median
    int64_t step = std::max<int64_t>(1, (e - s) / 20000);
    for (int d = 0; d < D; d++) {
        v.clear();
        for (int64_t t = s; t < e; t += step) v.push_back(X(f, t, d));
        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
        out[d] = v[v.size() / 2];
    }
    return out;
}

double dist(const std::vector<float> &a, const std::vector<float> &b)
{
    double s = 0;
    for (size_t i = 0; i < a.size(); i++) s += std::fabs(a[i] - b[i]);
    return a.empty() ? 0 : s / a.size();
}

std::string letter(int k)
{
    if (k < 26) return std::string(1, (char)('A' + k));
    return fmt("Z%d", k);
}

std::string trim(const std::string &s)
{
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::string safeName(std::string n)
{
    for (char &c : n)
        if (strchr("\\/:*?\"<>|", c) || (unsigned char)c < 32) c = '_';
    n = trim(n);
    return n.empty() ? "part" : n;
}
}  // namespace

bool splitScan(const std::string &path, VbiFormat force, SplitFeatures &f, const std::function<void(double)> &progress,
               std::atomic<bool> *cancel, std::string &err)
{
    // several layouts share a frame size (bttv NTSC and PAL: 2048 x 32): the decoder's own recognition (by the
    // signal, .info, .lines) decides; it gives the frame rate of the time stamps
    if (force == VbiFormat::Unknown) {
        FILE *t = _wfopen(widen(path).c_str(), L"rb");
        int64_t size = 0;
        if (t) { _fseeki64(t, 0, SEEK_END); size = _ftelli64(t); fclose(t); }
        if (candidateFormats(size).size() > 1) {
            DecodeOptions opt;
            opt.probeOnly = true;
            opt.cancel = cancel;
            DecodeResult r;
            std::string perr;
            if (decodeFile(path, opt, r, perr) && r.geom.format != VbiFormat::Unknown) force = r.geom.format;
        }
    }
    VbiFile vf;
    if (!vf.open(path, err, force)) return false;
    f = SplitFeatures();
    f.path = path;
    f.geom = vf.geom();
    f.frameBytes = f.geom.fileFrameBytes();
    f.lines = (int)(f.frameBytes / f.geom.lineBytes);
    f.frames = vf.size() / f.frameBytes;
    f.fps = f.geom.pal ? 25.0 : kNtscFps;
    vf.close();
    if (f.frames <= 0 || f.lines <= 0) { err = "file too small"; return false; }

    FILE *in = _wfopen(widen(path).c_str(), L"rb");
    if (!in) { err = "cannot open file"; return false; }
    f.mean.assign((size_t)f.frames * f.lines, 0);
    f.sd.assign((size_t)f.frames * f.lines, 0);
    const bool u16 = f.geom.fmt != 0;
    const int samples = f.geom.lineBytes / (u16 ? 2 : 1);
    const int64_t chunk = std::max<int64_t>(1, (64 << 20) / f.frameBytes);
    std::vector<uint8_t> buf((size_t)(chunk * f.frameBytes));
    for (int64_t i = 0; i < f.frames;) {
        if (cancel && *cancel) { fclose(in); err = "cancelled"; return false; }
        int64_t k = std::min(chunk, f.frames - i);
        size_t got = fread(buf.data(), 1, (size_t)(k * f.frameBytes), in);
        k = (int64_t)got / f.frameBytes;
        if (k <= 0) break;
        for (int64_t j = 0; j < k; j++)
            for (int l = 0; l < f.lines; l++) {
                const uint8_t *p = &buf[(size_t)(j * f.frameBytes + (int64_t)l * f.geom.lineBytes)];
                uint64_t s = 0, s2 = 0;
                if (u16)
                    for (int x = 0; x < samples; x++) { unsigned v = p[2 * x + 1]; s += v; s2 += v * v; }
                else
                    for (int x = 0; x < samples; x++) { unsigned v = p[x]; s += v; s2 += v * v; }
                double m = (double)s / samples, var = (double)s2 / samples - m * m;
                f.mean[(size_t)(i + j) * f.lines + l] = (float)m;
                f.sd[(size_t)(i + j) * f.lines + l] = (float)std::sqrt(std::max(0.0, var));
            }
        i += k;
        if (progress) progress((double)i / f.frames);
    }
    fclose(in);
    return true;
}

std::vector<SplitSegment> splitDetect(const SplitFeatures &f, const SplitParams &p, std::vector<float> *scoreOut)
{
    const int64_t n = f.frames;
    const int D = dims(f);
    const int64_t W = std::max<int64_t>(5, (int64_t)(p.window * f.fps));
    std::vector<float> score((size_t)n, 0);
    // sliding sums of the W frames before and the W frames after t
    if (n > 2 * W) {
        std::vector<double> before(D, 0), after(D, 0);
        for (int64_t t = 0; t < W; t++)
            for (int d = 0; d < D; d++) { before[d] += X(f, t, d); after[d] += X(f, t + W, d); }
        for (int64_t t = W; t < n - W; t++) {
            double s = 0;
            for (int d = 0; d < D; d++) s += std::fabs(before[d] - after[d]);
            score[(size_t)t] = (float)(s / W / D);
            for (int d = 0; d < D; d++) {
                double x = X(f, t, d);
                before[d] += x - X(f, t - W, d);
                if (t + W < n) after[d] += X(f, t + W, d) - x;
            }
        }
    }
    // peaks over the threshold, at least W apart
    std::vector<int64_t> bounds{0};
    for (int64_t t = 0; t < n; t++) {
        if (score[(size_t)t] <= p.threshold) continue;
        int64_t lo = std::max<int64_t>(0, t - W), hi = std::min(n, t + W);
        float mx = *std::max_element(score.begin() + lo, score.begin() + hi);
        if (score[(size_t)t] == mx && t - bounds.back() >= W) bounds.push_back(t);
    }
    bounds.push_back(n);

    // neighbours with the same fingerprint are one part
    std::vector<std::pair<int64_t, int64_t>> merged;
    std::vector<float> lastSig;
    for (size_t i = 0; i + 1 < bounds.size(); i++) {
        int64_t s = bounds[i], e = bounds[i + 1];
        if (e <= s) continue;
        std::vector<float> sg = medianSig(f, s, e);
        if (!merged.empty() && dist(medianSig(f, merged.back().first, merged.back().second), sg) < p.threshold * 0.6)
            merged.back().second = e;
        else
            merged.push_back({s, e});
    }
    // short parts: switching; switching next to switching is one
    const int64_t minF = (int64_t)(p.minLen * f.fps);
    std::vector<SplitSegment> out;
    for (auto &m : merged) {
        bool rec = m.second - m.first >= minF;
        if (!rec && !out.empty() && !out.back().record) { out.back().end = m.second; continue; }
        SplitSegment s;
        s.start = m.first; s.end = m.second; s.record = rec; s.use = rec;
        out.push_back(s);
    }
    splitRegroup(f, out, p.same);
    // "channel X - short gap - channel X" is one recording with a dropout
    const int64_t gap = (int64_t)(p.maxGap * f.fps);
    std::vector<SplitSegment> res;
    for (auto &s : out) {
        size_t r = res.size();
        if (r >= 2 && s.record && !res[r - 1].record && res[r - 1].end - res[r - 1].start <= gap && res[r - 2].group == s.group) {
            res.pop_back();
            res.back().end = s.end;
        } else if (r && s.record && res[r - 1].record && res[r - 1].group == s.group) {
            res.back().end = s.end;
        } else
            res.push_back(s);
    }
    splitRename(res);
    if (scoreOut) *scoreOut = std::move(score);
    return res;
}

void splitRegroup(const SplitFeatures &f, std::vector<SplitSegment> &segs, double same)
{
    std::vector<std::pair<std::vector<float>, std::string>> groups;
    for (auto &s : segs) {
        if (!s.record) { s.group.clear(); continue; }
        std::vector<float> v = medianSig(f, s.start, s.end);
        int best = -1; double bd = 1e9;
        for (size_t g = 0; g < groups.size(); g++) {
            double d = dist(groups[g].first, v);
            if (d < bd) { bd = d; best = (int)g; }
        }
        if (best >= 0 && bd < same) s.group = groups[best].second;
        else { groups.push_back({v, letter((int)groups.size())}); s.group = groups.back().second; }
    }
}

void splitRename(std::vector<SplitSegment> &segs)
{
    for (size_t i = 0; i < segs.size(); i++)
        if (!segs[i].named) segs[i].name = segs[i].record ? fmt("%02d_channel_%s", (int)i + 1, segs[i].group.c_str()) : fmt("%02d_switching", (int)i + 1);
}

std::string splitSignature(const SplitFeatures &f, int64_t s, int64_t e)
{
    std::vector<float> v = medianSig(f, s, e);
    std::string out;
    for (int l = 0; l < f.lines; l++) out += "0123456789abcdef"[std::min(15, (int)(v[l] / 6))];
    return out;
}

std::string splitTime(int64_t frame, double fps)
{
    double s = frame / fps;
    int h = (int)(s / 3600), m = (int)(std::fmod(s, 3600) / 60);
    return fmt("%d:%02d:%05.2f", h, m, std::fmod(s, 60));
}

int64_t splitParseTime(const std::string &t0, double fps, int64_t frames)
{
    std::string t = trim(t0);
    for (char &c : t) c = (char)tolower((unsigned char)c);
    if (t.empty()) return -1;
    if (t == "end") return frames;
    char *e = nullptr;
    if (t.back() == 'f') { long long v = strtoll(t.c_str(), &e, 10); return e && *e == 'f' ? v : -1; }
    if (t.back() == 's') { double v = strtod(t.c_str(), &e); return e && *e == 's' ? (int64_t)std::llround(v * fps) : -1; }
    double sec = 0;
    size_t pos = 0;
    while (pos <= t.size()) {
        size_t c = t.find(':', pos);
        std::string part = t.substr(pos, c == std::string::npos ? std::string::npos : c - pos);
        double v = strtod(part.c_str(), &e);
        if (part.empty() || !e || *e) return -1;
        sec = sec * 60 + v;
        if (c == std::string::npos) break;
        pos = c + 1;
    }
    return (int64_t)std::llround(sec * fps);
}

std::string splitListPath(const std::string &rec) { return stem_path(rec) + "_segments.txt"; }
std::string splitPartsDir(const std::string &rec) { return stem_path(rec) + "_parts"; }

bool splitWriteList(const std::string &listPath, const SplitFeatures &f, const std::vector<SplitSegment> &segs, std::string &err)
{
    FILE *o = _wfopen(widen(listPath).c_str(), L"wb");
    if (!o) { err = "cannot write " + listPath; return false; }
    fprintf(o, "# Parts of: %s\n", basename(f.path).c_str());
    fprintf(o, "# Frame %lld bytes (%d lines), %lld frames (%s).\n", (long long)f.frameBytes, f.lines, (long long)f.frames, splitTime(f.frames, f.fps).c_str());
    fprintf(o, "# A line:  START  END  NAME   (time 0:12:30.00, seconds 750s or frame 18750f; END may be 'end')\n");
    fprintf(o, "# Delete a line or put # before it to leave the part out; change the times or the names as you like.\n");
    fprintf(o, "# Same letter = same set of VBI lines (most likely the same channel). switching = channel change / tuning.\n#\n");
    for (auto &s : segs) {
        std::string line = fmt("%12s  %12s  %-20s # %s  lines %s", splitTime(s.start, f.fps).c_str(), splitTime(s.end, f.fps).c_str(),
                               s.name.c_str(), splitTime(s.end - s.start, f.fps).c_str(), splitSignature(f, s.start, s.end).c_str());
        fprintf(o, "%s%s\n", s.use ? "" : "#", line.c_str());
    }
    fclose(o);
    return true;
}

bool splitReadList(const std::string &listPath, const SplitFeatures &f, std::vector<SplitSegment> &segs, bool keepUnused, std::string &err)
{
    if (!exists(listPath)) { err = "no list " + listPath; return false; }
    std::string text;
    try { text = read_text(listPath); } catch (const std::exception &) { err = "cannot read " + listPath; return false; }
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF) text = text.substr(3);
    segs.clear();
    double listFps = f.fps;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        std::string ln = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? text.size() : nl + 1;
        bool use = true;
        ln = trim(ln);
        // Preserve the frame boundaries of lists saved before the capture format was corrected.
        if (ln.rfind("# Frame ", 0) == 0) {
            long long frameBytes = 0, frames = 0;
            int lines = 0;
            char duration[40] = {};
            if (sscanf(ln.c_str(), "# Frame %lld bytes (%d lines), %lld frames (%39[^)])", &frameBytes, &lines, &frames, duration) == 4 &&
                frameBytes == f.frameBytes && lines == f.lines && frames == f.frames)
                for (double fps : {25.0, kNtscFps})
                    if (splitTime(frames, fps) == duration) listFps = fps;
            continue;
        }
        if (!ln.empty() && ln[0] == '#') {
            if (!keepUnused) continue;
            use = false;
            ln = trim(ln.substr(1));
        }
        size_t h = ln.find('#');
        if (h != std::string::npos) ln = trim(ln.substr(0, h));
        if (ln.empty()) continue;
        // START END NAME
        size_t a = ln.find_first_of(" \t");
        if (a == std::string::npos) continue;
        std::string t1 = ln.substr(0, a), rest = trim(ln.substr(a));
        size_t b = rest.find_first_of(" \t");
        std::string t2 = b == std::string::npos ? rest : rest.substr(0, b), name = b == std::string::npos ? "" : trim(rest.substr(b));
        int64_t s = splitParseTime(t1, listFps, f.frames), e = splitParseTime(t2, listFps, f.frames);
        if (s < 0 || e < 0) {
            if (use) { err = "not a time: " + ln; return false; }
            continue;   // a comment of the header
        }
        SplitSegment sg;
        sg.start = std::clamp<int64_t>(s, 0, f.frames);
        sg.end = std::clamp<int64_t>(e, 0, f.frames);
        sg.name = name.empty() ? fmt("part%02d", (int)segs.size() + 1) : name;
        sg.record = sg.name.find("switching") == std::string::npos;
        sg.use = use;
        sg.named = !name.empty();
        segs.push_back(sg);
    }
    return true;
}

bool splitCut(const SplitFeatures &f, int64_t s, int64_t e, const std::string &dst, const std::function<void(double)> &progress,
              std::atomic<bool> *cancel, std::string &err)
{
    s = std::clamp<int64_t>(s, 0, f.frames);
    e = std::clamp<int64_t>(e, 0, f.frames);
    if (e <= s) { err = "empty part"; return false; }
    FILE *in = _wfopen(widen(f.path).c_str(), L"rb");
    if (!in) { err = "cannot open " + f.path; return false; }
    FILE *out = _wfopen(widen(dst).c_str(), L"wb");
    if (!out) { fclose(in); err = "cannot write " + dst; return false; }
    _fseeki64(in, s * f.frameBytes, SEEK_SET);
    int64_t total = (e - s) * f.frameBytes, left = total;
    std::vector<uint8_t> buf(32 << 20);
    bool ok = true;
    while (left > 0) {
        if (cancel && *cancel) { err = "cancelled"; ok = false; break; }
        size_t want = (size_t)std::min<int64_t>(left, (int64_t)buf.size());
        size_t got = fread(buf.data(), 1, want, in);
        if (!got) { err = "read error"; ok = false; break; }
        if (fwrite(buf.data(), 1, got, out) != got) { err = "write error (disk full?) " + dst; ok = false; break; }
        left -= (int64_t)got;
        if (progress) progress(1.0 - (double)left / total);
    }
    fclose(in);
    if (fclose(out) != 0 && ok) { err = "write error (disk full?) " + dst; ok = false; }
    if (!ok) { _wremove(widen(dst).c_str()); return false; }
    // The part has the same layout as its parent, even if the channel carries no identifying signal.
    const std::string infoPath = dst + ".info";
    FILE *info = _wfopen(widen(infoPath).c_str(), L"wb");
    if (!info) { err = "cannot write " + infoPath; return false; }
    const int written = fprintf(info, "format %s, %dx%d@%dHz %s\n", formatKey(f.geom.format),
                                f.geom.lineBytes, f.lines, f.geom.pal ? 25 : 30, f.geom.pal ? "PAL/SECAM" : "NTSC");
    if (fclose(info) != 0 || written < 0) { err = "cannot write " + infoPath; return false; }
    // the first VBI line asked of the card goes with the part
    std::string lines;
    if (exists(f.path + ".lines")) try { lines = read_text(f.path + ".lines"); } catch (const std::exception &) {}
    if (!lines.empty())
        if (FILE *l = _wfopen(widen(dst + ".lines").c_str(), L"wb")) { fwrite(lines.data(), 1, lines.size(), l); fclose(l); }
    return true;
}

std::vector<std::string> splitCutAll(const SplitFeatures &f, const std::vector<SplitSegment> &segs, const std::string &dir,
                                     const std::function<void(int, int, double)> &progress, std::atomic<bool> *cancel, std::string &err)
{
    std::vector<std::string> done;
    make_dirs(dir);
    int parts = 0, k = 0;
    for (auto &s : segs) parts += s.use && s.end > s.start;
    for (auto &s : segs) {
        if (!s.use || s.end <= s.start) continue;
        std::string dst = path_join(dir, safeName(s.name) + ".vbi");
        if (!splitCut(f, s.start, s.end, dst, [&](double x) { if (progress) progress(k, parts, x); }, cancel, err)) return done;
        done.push_back(dst);
        k++;
    }
    err.clear();
    return done;
}
