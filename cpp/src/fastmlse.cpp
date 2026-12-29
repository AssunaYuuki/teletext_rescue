// Second reading of the 5.7 Mbit/s lines once their kind is known: the MLSE
// of the original Teletext Rescue (mlse.cpp) with a channel model fitted to
// every line and code-constrained bytes. The first pass (fastdata_core.h)
// uses one channel per line position, which is too coarse for worn tape.
#include "fastdata.h"
#include "fastdata_core.h"
#include "mlse.h"
#include "legacy/pre.h"
namespace legacy {
#include "legacy/src/mlse.h"
}
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>

namespace {

uint8_t rev8(uint8_t v)
{
    v = (uint8_t)((v & 0xF0) >> 4 | (v & 0x0F) << 4);
    v = (uint8_t)((v & 0xCC) >> 2 | (v & 0x33) << 2);
    return (uint8_t)((v & 0xAA) >> 1 | (v & 0x55) << 1);
}

const uint8_t kCounter2D[8] = {0x8B, 0x9C, 0x4D, 0xC6, 0x17, 0xE8, 0x39, 0x5A};

// NABTS byte i: 1 where it is a Hamming 8/4 one. The five of the prefix always are; in a packet that opens a data group
// so are the eight of the group's header (CEA-516 4.2.1) and the first five of the record's (5.2: type, designator,
// address). A wrong bit in those loses the group, and a page with it. They are taken for such only where enough of them
// were read as code words: made to fit, a line that is no packet opens groups that were never sent, in place of real
// ones. p is re-decided byte by byte from the left, so what passes at the first byte of a header passes at all of them.
int nabtsCode(const uint8_t* p, int i)
{
    if (i < 5) return 1;
    if (i >= 18) return 0;
    const int structure = mlse::hamExact(p[4]);
    if (structure < 0 || !(structure & 1)) return 0;
    auto words = [&](int from, int to) { int n = 0; for (int k = from; k < to; k++) n += mlse::hamExact(p[k]) >= 0; return n; };
    if (i < 13) return words(5, 13) >= 4;                   // by chance 1 of 1000
    return p[5] == 0x15 && words(5, 13) == 8 && words(13, 18) >= 3;   // 0x15: a group of teletext
}

// NABTS bytes of text that fail their parity. A packet that opens a group has headers there, one without the marks of
// text (one of data on a line shared with it) is not judged: 0.
int nabtsFailed(const uint8_t* p)
{
    const int structure = mlse::hamExact(p[4]);
    if (structure < 0 || (structure & 1)) return 0;
    const int n = 28 - (structure >> 2 == 2 ? 2 : structure >> 2 == 3 ? 28 : 0);   // a suffix of 2 or 28 bytes is not text
    int bad = 0;
    for (int i = 0; i < n; i++) bad += !(__builtin_popcount(p[5 + i]) & 1);
    return bad * 3 <= n ? bad : 0;
}

mlse::Model modelFor(const FastLineJob& j, double spb)
{
    mlse::Model m;
    m.spb = spb;
    m.pre[0] = 0x55;
    m.pre[1] = 0x55;
    switch (j.kind) {
    case 'N':
        m.pre[2] = 0xE7;
        m.nbytes = 33;
        m.prefix = 5;
        m.soft = 5;
        m.again = {{3, 3, 8}, {2, 3, 5}};
        m.failed = nabtsFailed;
        m.good = [](const uint8_t* p) {
            for (int i = 0; i < 5; i++)
                if (mlse::hamExact(p[i]) < 0) return false;
            return true;
        };
        // a worn tape leaves few prefixes without a wrong bit; by chance 1 line of 18 passes this
        m.present = [](const uint8_t* p) {
            for (int i = 0; i < 5; i++)
                if (!mlse::hamNear(p[i])) return false;
            return true;
        };
        m.code = nabtsCode;
        break;
    case 'W':
    case 'S':
        m.pre[2] = 0x27;
        m.nbytes = 34;
        m.prefix = 2;
        m.soft = 2;
        m.good = [](const uint8_t* p) { return mlse::hamExact(p[0]) >= 0 && mlse::hamExact(p[1]) >= 0; };
        m.code = mlse::wstCode;
        break;
    case 'X': {
        m.pre[2] = 0x2D;
        m.nbytes = 34;
        std::vector<int> svc = j.services;
        bool cyc = j.cycle8;
        m.good = [svc, cyc](const uint8_t* p) {
            uint8_t s = rev8(p[0]), c = rev8(p[1]);
            bool okS = std::find(svc.begin(), svc.end(), s) != svc.end();
            bool okC = !cyc || std::find(kCounter2D, kCounter2D + 8, c) != kCounter2D + 8;
            return okS && okC;
        };
        break;
    }
    default: // NABTS sync, header not NABTS: nothing to check the packet with; 34 bytes so that a
             // Japanese teletext line (BT.653 system D: 272-bit (272,190) codeword after E7) is whole
        m.pre[2] = 0xE7;
        m.nbytes = 34;
        m.good = [](const uint8_t*) { return true; };
        break;
    }
    return m;
}

template <class F> void parallelFor(size_t n, int threads, F fn)
{
    int nt = threads > 0 ? threads : (int)std::max(1u, std::thread::hardware_concurrency());
    nt = (int)std::min<size_t>(nt, std::max<size_t>(1, n));
    std::atomic<size_t> next{0};
    std::vector<std::thread> th;
    for (int t = 0; t < nt; t++)
        th.emplace_back([&] {
            for (size_t i; (i = next.fetch_add(1)) < n;) fn(i);
        });
    for (auto& t : th) t.join();
}

struct LineSig {
    std::vector<float> y; // normalised samples
    float edge = 0;
    bool ok = false;
};

void getLine(const uint8_t* p, const VbiGeometry& g, LineSig& s)
{
    float info[4];
    fd_prepare(p, g.fmt, g.validSamples, g.lineSamples, info);
    s.ok = info[3] > 0;
    s.edge = info[0];
    if (!s.ok) return;
    std::vector<float> raw(g.validSamples);
    for (int k = 0; k < g.validSamples; k++) raw[k] = fd_get(p, g.fmt, k);
    s.y.resize(g.validSamples);
    mlse::normalize(raw.data(), g.validSamples, s.y.data());
}

// The place of the line by its framing code instead of the run-in. Tape can filter the run-in flat, and some cards start
// in the middle of it: then the edge found by level jumps between several places. The end of the run-in and the framing
// code together are compared with the line; the samples before the first one are the run-in continued to the left.
struct Framing {
    std::vector<double> wave;   // what is looked for, mean 0
    double norm = 0, spb = 0;
    int pad = 0;
    double from = -1e9, to = 1e9;   // where s.edge can be, once known
    Framing(uint8_t code, double samplesPerBit) : spb(samplesPerBit), pad((int)std::ceil(24 * samplesPerBit))
    {
        double mean = 0;
        for (int i = 0; i < (int)(14 * spb); i++) {
            double v = 0, w = 0;
            for (int k = -12; k <= 12; k++) {
                const int b = (int)std::floor((i + .5) / spb + k * .1);
                const double g = std::exp(-k * k * .01 / .72);
                v += g * (b < 6 ? (b & 1 ? -1 : 1) : b < 14 ? (code >> (b - 6) & 1 ? 1 : -1) : 0);
                w += g;
            }
            wave.push_back(v / w);
            mean += v / w;
        }
        for (double& v : wave) { v -= mean / wave.size(); norm += v * v; }
    }
    bool place(LineSig& s, int lineSamples) const
    {
        const int W = (int)wave.size(), n = (int)s.y.size(), end = std::min(n - W, (int)(lineSamples * .33));
        double best = .7, at = -1;
        std::vector<double> sc(std::max(0, end) + 1, -1);
        for (int o = 0; o < end; o++) {
            double a = 0, q = 0, c = 0;
            for (int i = 0; i < W; i++) { const double v = s.y[o + i]; a += v; q += v * v; c += v * wave[i]; }
            const double d = q - a * a / W;
            if (d > .02 * W) sc[o] = c / std::sqrt(d * norm);
            const double edge = pad + o - 10 * spb;
            if (edge < from || edge > to) continue;
            if (sc[o] > best) { best = sc[o]; at = o; }
            // the data further on may look like it too: the first good place is the one, or a better one a few bits on
            if (best > .85 && o > at + 12 * spb) break;
        }
        if (at < 0) return false;
        std::vector<float> y(pad + n);
        std::copy(s.y.begin(), s.y.end(), y.begin() + pad);
        const int period = std::max(1, (int)std::lround(2 * spb));
        for (int i = pad - 1; i >= 0; i--) y[i] = y[i + period];
        s.y.swap(y);
        s.edge = (float)(pad + at - 10 * spb);   // the first bit of the two run-in bytes
        return true;
    }
};

double median(std::vector<double> v)
{
    if (v.empty()) return 0;
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
}

// The model sees 3 bits before and after the one it reads, and start-up takes the first place where the preamble fits:
// that may be whole bits off, with the main response of the channel in the last tap and what follows it cut off. The
// address still reads, the text does not. So start-up is repeated with the window moved by whole bits; the place that
// explains the lines clearly better is taken. read(decoder, line, from, to) gives a result with good, off and met.
// blind: where start-up found no packets at all, the places around the usual one, a bit after the edge, are tried; only for
// a kind whose check tells packets from anything else.
template <class Decoder, class Read>
void bestPlace(std::unique_ptr<Decoder>& dec, const std::function<std::unique_ptr<Decoder>()>& make, Read read,
               const std::vector<LineSig>& lines, double spb, int threads, std::vector<double>& rel, std::vector<double>& mets, bool blind)
{
    const bool none = rel.size() < 5;
    if (lines.empty() || (none && !blind)) return;
    const double d0 = none ? spb : median(rel);
    struct Try { std::unique_ptr<Decoder> dec; std::vector<double> rel, mets; };
    std::vector<Try> tries(7);   // -3 .. +3 bits; the middle one is the place found, on the same lines
    parallelFor(tries.size(), threads, [&](size_t k) {
        Try& t = tries[k];
        t.dec = make();
        const double at = d0 + ((int)k - 3) * spb;
        for (auto& s : lines) {
            const auto r = read(*t.dec, s, s.edge + at - .6 * spb, s.edge + at + .6 * spb);
            if (r.good) { t.rel.push_back(r.off - s.edge); t.mets.push_back(r.met); }
        }
    });
    size_t best = 3;
    for (size_t k = 0; k < tries.size(); k++)
        if (tries[k].rel.size() >= 5 && tries[k].rel.size() * 10 >= tries[3].rel.size() * 9 &&
            median(tries[k].mets) < .95 * (tries[3].rel.size() < 5 ? none ? 1e300 : median(mets) : median(tries[3].mets)) &&
            (best == 3 || median(tries[k].mets) < median(tries[best].mets))) best = k;
    if (best == 3 && (!none || tries[3].rel.size() < 5)) return;
    dec = std::move(tries[best].dec);
    rel = std::move(tries[best].rel);
    mets = std::move(tries[best].mets);
}

// The start-up again for a line of NABTS text, on lines from the whole recording: the first seconds of a tape may be its
// worst. Three places a bit apart learn the channel; one that explains the lines better than the middle one is taken.
// (Not the one with the fewest bytes of wrong parity: the usual error of tape, 10 read as 01, keeps the parity.) What is
// found stays as it is to the end: learnt on from line to line, the channel and the place pull each other along, on one
// line of NBC 1983-05-16 by a whole bit in 11 minutes. false: no text, nothing is changed. Worn text has nine bytes of
// ten with right parity, other data every second one (KET 1998). true: Engine::parity is to be set.
bool textStart(VbiFile& vf, const FastLineJob& j, const mlse::Model& model, int threads, std::vector<double>& rel,
               std::vector<double>& mets, std::unique_ptr<mlse::Engine>& found)
{
    const VbiGeometry& g = vf.geom();
    if (!model.failed || rel.size() < 5) return false;
    const int64_t n = std::min<int64_t>(g.frames, 200);
    std::vector<LineSig> lines;
    std::vector<uint8_t> buf;
    for (int64_t k = 0; k < n; k++) {
        LineSig s;
        if (vf.read(k * g.frames / n, 1, buf) < 1) break;
        getLine(&buf[(size_t)j.index * g.lineBytes], g, s);
        if (s.ok) lines.push_back(std::move(s));
    }
    const double d0 = median(rel), spb = model.spb;
    struct Try { std::unique_ptr<mlse::Engine> dec; std::vector<double> rel, mets; };
    std::vector<Try> tries(3);
    parallelFor(tries.size(), threads, [&](size_t k) {
        Try& t = tries[k];
        t.dec = std::make_unique<mlse::Engine>(model);
        const double at = d0 + ((int)k - 1) * spb;
        for (auto& s : lines) {
            const auto r = t.dec->decodeLearn(s.y.data(), (int)s.y.size(), s.edge + at - .6 * spb, s.edge + at + .6 * spb, spb / 5);
            if (r.good) { t.rel.push_back(r.off - s.edge); t.mets.push_back(r.met); }
        }
    });
    size_t best = 1;
    for (size_t k : {0, 2})
        if (tries[k].rel.size() >= 5 && tries[k].rel.size() * 10 >= tries[1].rel.size() * 9 &&
            median(tries[k].mets) < (best == 1 ? .98 : 1) * median(tries[best].mets)) best = k;
    Try& t = tries[best];
    if (t.rel.size() < 5) return false;
    const double d = median(t.rel);
    std::vector<int> odd(lines.size(), -1);
    parallelFor(lines.size(), threads, [&](size_t i) {
        const LineSig& s = lines[i];
        const auto r = t.dec->decode(s.y.data(), (int)s.y.size(), s.edge + d - 1.5 * spb, s.edge + d + 1.5 * spb, spb / 16);
        if (!r.good || (mlse::hamExact(r.data[4]) & 1)) return;   // the second: it has headers
        odd[i] = 0;
        for (int b = 5; b < 31; b++) odd[i] += __builtin_popcount(r.data[b]) & 1;
    });
    int packets = 0, right = 0;
    for (int o : odd)
        if (o >= 0) { packets++; right += o; }
    if (packets < 10 || right * 4 < packets * 26 * 3) return false;
    rel = std::move(t.rel);
    mets = std::move(t.mets);
    found = std::move(t.dec);
    return true;
}

// Engine::bend for a line of teletext, learnt on lines from the whole recording: read, the misfit of each bit pattern
// taken, read again with it. d0: where the packet starts from the edge; take: the line as the caller finds it. What it
// explained of the misfit; 0: too few packets. In between the noise left by the table is measured and the reads made even
// by it (Engine::whiten). (Pages that NBC sent unchanged from December 1983 to January 1984, on four tapes that check each
// other: of the bytes read wrong with a table of 3 bits before and as many after, 6 before leave 63 .. 82 %, the even
// reads as well 32 .. 42 %.)
double learnBend(VbiFile& vf, const FastLineJob& j, mlse::Engine& eng, double d0, int threads,
                 const std::function<void(const uint8_t*, LineSig&)>& take)
{
    if (!strchr("NWS", j.kind) || !eng.hasPrior()) return 0;   // the others have no check that tells a packet from noise
    const VbiGeometry& g = vf.geom();
    const double spb = eng.M.spb;
    const int64_t n = std::min<int64_t>(g.frames, 800);
    std::vector<LineSig> lines;
    std::vector<uint8_t> buf;
    for (int64_t k = 0; k < n; k++) {
        LineSig s;
        if (vf.read(k * g.frames / n, 1, buf) < 1) break;
        take(&buf[(size_t)j.index * g.lineBytes], s);
        if (s.ok) lines.push_back(std::move(s));
    }
    double share = 0, told = 0;
    for (int round = 0; round < 7; round++) {
        std::vector<mlse::Result> rs(lines.size());
        parallelFor(lines.size(), threads, [&](size_t i) {
            const LineSig& s = lines[i];
            const double c = s.edge + d0;
            rs[i] = eng.decode(s.y.data(), (int)s.y.size(), c - 1.5 * spb, c + 1.5 * spb, spb / 16);
        });
        mlse::Engine::BendSums sums;
        int good = 0;
        for (size_t i = 0; i < lines.size(); i++)
            if (rs[i].good) { eng.measureBend(lines[i].y.data(), (int)lines[i].y.size(), rs[i], sums); good++; }
        if (good < 60) { eng.bend.clear(); eng.white.clear(); return told; }
        if (round == 3) {   // the noise is known now: the reads are made even by it, and the table begins again for them
            eng.whiten(sums);
            eng.bend.clear();
            continue;
        }
        eng.bend = mlse::Engine::bendOf(sums, &share);
        if (round < 3) told = share;
    }
    return told;
}

// The same MLSE on the GPU: the original engine's MlseBatch (legacy/src/mlse.cpp, the code mlse.cpp was ported
// from) reads thousands of lines at once. Its search window is one for all lines, so each line is moved to put its
// expected start at the same place first. Returns false when the GPU is not there (the processor reads instead).
bool secondPassGpu(VbiFile& vf, const FastLineJob& j, double spb, std::atomic<bool>* cancel,
                   const std::function<void(double)>& progress, size_t jn, size_t jobsN, int threads,
                   std::vector<FastPacket>& pk, size_t& lines, size_t& good, size_t& kept, bool& noPrior, double& bend)
{
    const VbiGeometry& g = vf.geom();
    const int64_t frames = g.frames;
    mlse::Model m = modelFor(j, spb);
    legacy::MlseModel lm;
    lm.spb = m.spb;
    for (int i = 0; i < 3; i++) lm.pre[i] = m.pre[i];
    lm.nbytes = m.nbytes; lm.L = m.L; lm.R = m.R; lm.ntop = m.ntop; lm.refits = std::max(1, m.refits);
    lm.good = m.good;
    lm.present = m.present;
    lm.code = m.code;
    // start-up: the channel learnt on the first lines (as decodeLearn)
    auto learner = std::make_unique<legacy::MlseDecoder>(lm);
    std::vector<LineSig> seen;
    std::vector<double> rel, mets;
    std::vector<uint8_t> buf;
    LineSig s;
    const int64_t learnN = std::min<int64_t>(frames, 600);
    vf.read(0, learnN, buf);
    for (int64_t f = 0; f < learnN && learner->n < 200; f++) {
        getLine(&buf[(size_t)f * g.frameBytes() + (size_t)j.index * g.lineBytes], g, s);
        if (!s.ok) continue;
        auto r = learner->decode(s.y.data(), g.validSamples, s.edge - 4 * spb, s.edge + 4 * spb, spb / 5);
        if (r.good) { rel.push_back(r.off - s.edge); mets.push_back(r.met); }
        seen.push_back(s);
    }
    if (strchr("NWS", j.kind))
        bestPlace<legacy::MlseDecoder>(learner, [&] { return std::make_unique<legacy::MlseDecoder>(lm); },
                                       [&](legacy::MlseDecoder& d, const LineSig& l, double lo, double hi) { return d.decode(l.y.data(), g.validSamples, lo, hi, spb / 5); },
                                       seen, spb, threads, rel, mets, j.kind == 'N');
    std::unique_ptr<mlse::Engine> found;
    const bool text = textStart(vf, j, m, threads, rel, mets, found);
    if (text) { learner->prior = found->channel(); learner->n = found->learned(); }   // the same layout
    const legacy::MlseDecoder& learn = *learner;
    if (!learn.has_prior() || rel.size() < 5) { noPrior = true; return true; }
    const double d0 = median(rel), gate = 4 * median(mets);
    legacy::Progress lp;
    legacy::MlseModel bare = lm;
    bare.code = nullptr;            // the bytes are re-decided after the tail passes
    mlse::Engine last(m);           // the last steps, on the processor for both paths
    last.parity = text;
    legacy::MlseBatch bd(bare, learn.prior, learn.n, true, lp);
    if (!bd.on_gpu()) return false;
    last.start(learn.prior, learn.n);
    bend = learnBend(vf, j, last, d0, threads, [&](const uint8_t* p, LineSig& l) { getLine(p, g, l); });
    const int n = g.validSamples;
    const double A = 2 * spb + 8;   // where every line's expected start is put
    const int64_t chunk = std::max<int64_t>(64, (int64_t)bd.batch());
    std::vector<float> rows;
    for (int64_t f0 = 0; f0 < frames; f0 += chunk) {
        if (cancel && *cancel) return true;
        int got = (int)vf.read(f0, std::min<int64_t>(chunk, frames - f0), buf);
        if (got <= 0) break;
        rows.assign((size_t)got * n, 0.0f);
        std::vector<const float*> rp;
        std::vector<int> idx, shift;
        for (int f = 0; f < got; f++) {
            getLine(&buf[(size_t)f * g.frameBytes() + (size_t)j.index * g.lineBytes], g, s);
            if (!s.ok) continue;
            int sh = (int)std::floor(s.edge + d0 - A);
            float* row = &rows[(size_t)f * n];
            for (int i = 0; i < n; i++) { int k = i + sh; row[i] = k >= 0 && k < n ? s.y[k] : 0.0f; }
            rp.push_back(row); idx.push_back(f); shift.push_back(sh);
        }
        if (rp.empty()) continue;
        auto rs = bd.decode(rp, n, A - 1.5 * spb, A + 1.5 * spb + 1, nullptr, spb / 16);
        std::vector<mlse::Result> fin(std::min(rs.size(), idx.size()));
        parallelFor(fin.size(), threads, [&](size_t k) {
            fin[k].off = rs[k].off;
            fin[k].met = rs[k].met;
            fin[k].data.assign(rs[k].data.begin(), rs[k].data.end());
            if (!fin[k].data.empty()) last.finish(rp[k], n, fin[k]);
        });
        for (size_t k = 0; k < fin.size(); k++) {
            auto& r = fin[k];
            if (r.data.empty()) continue;
            lines++;
            good += r.present;
            if (r.met > gate && !r.present) continue;   // no packet on this line in this frame
            FastPacket p;
            p.frame = f0 + idx[k];
            p.lineNo = j.lineNo;
            p.field = j.field;
            p.kind = j.kind;
            p.bytes.assign(m.pre, m.pre + 3);
            p.bytes.insert(p.bytes.end(), r.data.begin(), r.data.end());
            p.soft = std::move(r.soft);
            if (p.kind == 'X')
                for (auto& v : p.bytes) v = rev8(v);
            p.syncErr = r.present ? 0 : 1;
            pk.push_back(std::move(p));
            kept++;
        }
        if (progress) progress(((double)jn + (double)(f0 + got) / frames) / jobsN);
    }
    return true;
}

// The samples a bit of this recording against the nominal ones (1 = as it should be). A capture card samples by its own
// crystal while the tape runs at whatever speed the transport had: the lines come out up to 0.1 % longer or shorter, a
// third of a bit at the end of a packet. The run-in is too short to show that; how well the channel fitted to a whole
// line explains it does: over trial rates the misfit is a smooth valley with its bottom at the true rate. All the lines
// were sampled by the same clock, so a few of them, over the whole recording, are measured together. Two valleys: of the
// middle line, and of the best tenth. On a worn tape many lines are read a bit off their place at a wrong rate and pull
// the middle one too far (CBS 1986: -0.11 %, best read at -0.07 %); the best tenth alone strays on time-base corrected
// recordings, which are right as they are. The one nearer to nominal is taken, and only if both are clearly off it.
double bitClock(VbiFile& vf, const std::vector<FastLineJob>& jobs, int threads, std::atomic<bool>* cancel)
{
    const VbiGeometry& g = vf.geom();
    const int kTrials = 13, kFrames = 120, kJobs = 6;
    const double kStep = .0005;                    // -0.3 % .. +0.3 %
    std::vector<const FastLineJob*> use;
    for (auto& j : jobs)
        if (strchr("NWS", j.kind)) use.push_back(&j);   // the others have no check that tells a packet from noise
    if (g.pal || use.empty()) return 1;
    if ((int)use.size() > kJobs) {
        std::vector<const FastLineJob*> few;
        for (int k = 0; k < kJobs; k++) few.push_back(use[k * use.size() / kJobs]);
        use.swap(few);
    }
    std::vector<std::vector<LineSig>> ls(use.size());
    std::vector<uint8_t> buf;
    const int64_t frames = std::min<int64_t>(kFrames, g.frames);
    for (int64_t k = 0; k < frames; k++) {
        if (vf.read(k * g.frames / frames, 1, buf) < 1) continue;
        for (size_t u = 0; u < use.size(); u++) {
            LineSig s;
            getLine(&buf[(size_t)use[u]->index * g.lineBytes], g, s);
            if (s.ok) ls[u].push_back(std::move(s));
        }
    }
    std::vector<double> valley[2] = {std::vector<double>(kTrials, 0.0), std::vector<double>(kTrials, 0.0)};   // middle, best tenth
    int measured = 0;
    for (size_t u = 0; u < use.size(); u++) {
        const FastLineJob& j = *use[u];
        const double nominal = g.lineSamples / (j.rate > 0 ? j.rate : g.fastRate);
        // found by the run-in; where that finds no packets, by the framing code (as in fdSecondPass)
        for (bool byFraming : {false, true}) {
            if (cancel && *cancel) return 1;
            if (byFraming ? j.kind == 'N' : j.rate > 0) continue;
            std::vector<LineSig> at;
            const Framing framing(modelFor(j, nominal).pre[2], nominal);
            for (LineSig s : ls[u])
                if (!byFraming || framing.place(s, (int)g.lineSamples)) at.push_back(std::move(s));
            std::vector<double> middle(kTrials, 0.0), tenth(kTrials, 0.0);
            std::vector<int> good(kTrials, 0);
            parallelFor(kTrials, threads, [&](size_t t) {
                const double spb = nominal * (1 + ((int)t - kTrials / 2) * kStep), reach = (byFraming ? 1.2 : 4) * spb;
                mlse::Engine eng(modelFor(j, spb));
                std::vector<double> m;
                for (auto& s : at) {
                    const mlse::Result r = eng.decodeLearn(s.y.data(), (int)s.y.size(), s.edge - reach, s.edge + reach, spb / 5);
                    m.push_back(std::log(r.met + 1e-9));
                    good[t] += r.good;
                }
                if (m.empty()) return;
                std::sort(m.begin(), m.end());
                middle[t] = m[m.size() / 2];
                tenth[t] = m[m.size() / 10];
            });
            if (*std::max_element(good.begin(), good.end()) < 12) continue;
            for (int t = 0; t < kTrials; t++) { valley[0][t] += middle[t]; valley[1][t] += tenth[t]; }
            measured++;
            break;
        }
    }
    if (!measured) return 1;
    double off[2];
    for (int w = 0; w < 2; w++) {   // the bottom of the valley: a parabola through its five lowest places
        const int b = (int)(std::min_element(valley[w].begin(), valley[w].end()) - valley[w].begin());
        if (b < 2 || b > kTrials - 3) return 1;
        const double* v = &valley[w][b];
        const double slope = (-2 * v[-2] - v[-1] + v[1] + 2 * v[2]) / 10, bend = (2 * v[-2] - v[-1] - 2 * v[0] - v[1] + 2 * v[2]) / 14;
        if (bend <= 0) return 1;
        off[w] = (b - kTrials / 2 + std::clamp(-slope / (2 * bend), -1.0, 1.0)) * kStep;
    }
    if (getenv("TR_DEBUG")) fprintf(stderr, "bit clock: middle line %+.5f, best tenth %+.5f, %d lines measured\n", off[0], off[1], measured);
    const double least = std::min(std::fabs(off[0]), std::fabs(off[1]));
    if (off[0] * off[1] <= 0 || least < .0005) return 1;   // under a seventh of a bit at the end of the packet
    return 1 + std::copysign(least, off[0]);
}

} // namespace

bool fdIsWst(VbiFile& vf, int index)
{
    const VbiGeometry& g = vf.geom();
    if (g.pal) return false;
    FastLineJob j;
    j.kind = 'W';
    const double spb = g.lineSamples / g.fastRate;
    const mlse::Model model = modelFor(j, spb);
    const Framing framing(model.pre[2], spb);
    mlse::Engine eng(model);
    std::vector<uint8_t> buf;
    const int64_t n = vf.read(std::max<int64_t>(0, g.frames / 2 - 150), std::min<int64_t>(300, g.frames), buf);
    int tried = 0, good = 0;
    for (int64_t f = 0; f < n; f++) {
        LineSig s;
        getLine(&buf[(size_t)f * g.frameBytes() + (size_t)index * g.lineBytes], g, s);
        if (!s.ok) continue;
        tried++;
        if (!framing.place(s, (int)g.lineSamples)) continue;
        good += eng.decodeLearn(s.y.data(), (int)s.y.size(), s.edge - 1.2 * spb, s.edge + 1.2 * spb, spb / 5).good;
    }
    return tried >= 20 && good * 2 > tried;   // by chance one line of 256
}

bool fdIsNabts(VbiFile& vf, int index)
{
    const VbiGeometry& g = vf.geom();
    if (g.pal) return false;
    FastLineJob j;
    j.kind = 'N';
    const double spb = g.lineSamples / g.fastRate;
    const mlse::Model model = modelFor(j, spb);
    std::vector<uint8_t> buf;
    std::vector<LineSig> lines;
    const int64_t n = std::min<int64_t>(200, g.frames);
    for (int64_t k = 0; k < n; k++) {   // over the whole recording, not in its order: a worn stretch must not decide
        if (vf.read((k * 77 % n) * g.frames / n, 1, buf) < 1) continue;
        LineSig s;
        getLine(&buf[(size_t)index * g.lineBytes], g, s);
        if (s.ok) lines.push_back(std::move(s));
    }
    if (lines.size() < 20) return false;
    // a search over all the places at once may learn the channel on a wrong one and find next to nothing (NBC 1983-12-09:
    // 3 lines of 200, 43 from the right place)
    std::vector<int> good(5, 0);
    parallelFor(good.size(), 0, [&](size_t p) {
        mlse::Engine eng(model);
        for (auto& s : lines)
            good[p] += eng.decodeLearn(s.y.data(), (int)s.y.size(), s.edge + ((int)p - 1.6) * spb, s.edge + ((int)p - .4) * spb, spb / 5).good;
    });
    const int best = *std::max_element(good.begin(), good.end());
    return best >= 5 && best * 10 > (int)lines.size();
}

std::vector<FastPacket> fdSecondPass(VbiFile& vf, const std::vector<FastLineJob>& jobs, int threads, std::atomic<bool>* cancel,
                                     const std::function<void(double)>& progress, const std::function<void(const std::string&)>& note,
                                     std::vector<std::pair<int, int>>* rejected, bool gpu)
{
    std::vector<FastPacket> out;
    const VbiGeometry& g = vf.geom();
    const int64_t frames = g.frames;
    std::vector<uint8_t> buf;
    const double clock = bitClock(vf, jobs, threads, cancel);
    if (clock != 1) {
        char b[160];
        snprintf(b, sizeof b, "MLSE (per-line channel): the bits of this capture are %.3f%% %s than they should be, read at their own rate",
                 100 * std::fabs(clock - 1), clock > 1 ? "longer" : "shorter");
        note(b);
    }
    for (size_t jn = 0; jn < jobs.size(); jn++) {
        const FastLineJob& j = jobs[jn];
        const double spb = g.lineSamples / (j.rate > 0 ? j.rate : g.fastRate) * clock;
        char b[240];
        size_t lines = 0, good = 0, kept = 0;
        std::vector<FastPacket> pk;
        bool onGpu = false, noPrior = false;
        double bend = 0;
        // Japanese teletext (E) stays on the processor: its channel follows the tape line by line there, the GPU
        // batch only between thousands of lines (NHK 1996 4fsc: 1418 pages on the processor, 1370 on the GPU)
        if (gpu && j.kind != 'E' && j.rate <= 0) onGpu = secondPassGpu(vf, j, spb, cancel, progress, jn, jobs.size(), threads, pk, lines, good, kept, noPrior, bend);
        if (cancel && *cancel) return {};
        if (onGpu && j.kind == 'W' && !g.pal && (noPrior || good * 10 < lines * 8)) {
            // the processor can look for the line by its framing code
            noPrior = onGpu = false;
            lines = good = kept = 0;
            pk.clear();
        }
        if (noPrior) {
            snprintf(b, sizeof b, "MLSE (per-line channel): line %d field %d: no packets to learn the channel on, first reading kept",
                     j.lineNo, j.field);
            note(b);
            continue;
        }
        if (!onGpu) {
        const mlse::Model model = modelFor(j, spb);
        Framing framing(model.pre[2], spb);
        bool byFraming = j.rate > 0;
        auto take = [&](const uint8_t* p, LineSig& s) {
            getLine(p, g, s);
            if (s.ok && byFraming) s.ok = framing.place(s, (int)g.lineSamples);
        };
        std::unique_ptr<mlse::Engine> engine;
        // --- start-up: learn the channel on the first lines ---------------
        std::vector<double> rel, mets, edges;
        std::vector<LineSig> seen;
        const int64_t learnN = std::min<int64_t>(frames, 600);
        double share = -1;   // of the lines that were a packet when found by the run-in
        for (;;) {
            size_t tried = 0;
            engine = std::make_unique<mlse::Engine>(model);
            rel.clear();
            mets.clear();
            edges.clear();
            seen.clear();
            // the start of a recording may be empty: from its middle then
            for (int64_t from : {(int64_t)0, (frames - learnN) / 2}) {
                if (rel.size() >= 5 || (from && !byFraming)) break;
                const int64_t got = vf.read(from, learnN, buf);
                for (int64_t f = 0; f < got && engine->learned() < 200; f++) {
                    LineSig s;
                    take(&buf[(size_t)f * g.frameBytes() + (size_t)j.index * g.lineBytes], s);
                    if (!s.ok) continue;
                    tried++;
                    const double reach = byFraming ? 1.2 : 4;
                    mlse::Result r = engine->decodeLearn(s.y.data(), (int)s.y.size(), s.edge - reach * spb, s.edge + reach * spb, spb / 5);
                    if (r.good) { rel.push_back(r.off - s.edge); mets.push_back(r.met); edges.push_back(s.edge); }
                    seen.push_back(std::move(s));
                }
            }
            if (g.pal || j.kind != 'W') break;   // S: only by the framing code
            const double now = tried ? (double)rel.size() / tried : 0;
            if (byFraming ? now >= share : now > .93 || share >= 0) break;
            share = byFraming ? 2 : now;         // the run-in is little help on this tape: which of the two finds more?
            byFraming = !byFraming;
        }
        if (strchr("NWS", j.kind))
            bestPlace<mlse::Engine>(engine, [&] { return std::make_unique<mlse::Engine>(model); },
                                    [&](mlse::Engine& e, const LineSig& l, double lo, double hi) { return e.decodeLearn(l.y.data(), (int)l.y.size(), lo, hi, spb / 5); },
                                    seen, spb, threads, rel, mets, j.kind == 'N');
        const bool text = textStart(vf, j, model, threads, rel, mets, engine);
        mlse::Engine& eng = *engine;
        eng.parity = text;
        if (!eng.hasPrior() || rel.size() < 5) {
            snprintf(b, sizeof b, "MLSE (per-line channel): line %d field %d: no packets to learn the channel on, first reading kept",
                     j.lineNo, j.field);
            note(b);
            continue;
        }
        const double d0 = median(rel);
        const double gate = 4 * median(mets);
        if (byFraming) {   // not to take the data of a weak line for its framing code: where the good ones were, and a little around
            const double mid = median(edges);
            framing.from = mid - 6 * spb;
            framing.to = mid + 6 * spb;
        }
        bend = learnBend(vf, j, eng, d0, threads, take);
        // --- whole recording ------------------------------------------------
        const int chunk = 512;
        for (int64_t f0 = 0; f0 < frames; f0 += chunk) {
            if (cancel && *cancel) return {};
            int got = (int)vf.read(f0, std::min<int64_t>(chunk, frames - f0), buf);
            if (got <= 0) break;
            std::vector<LineSig> ls(got);
            std::vector<mlse::Result> rs(got);
            parallelFor(got, threads, [&](size_t f) {
                take(&buf[f * g.frameBytes() + (size_t)j.index * g.lineBytes], ls[f]);
                if (!ls[f].ok) return;
                double c = ls[f].edge + d0;
                rs[f] = eng.decode(ls[f].y.data(), (int)ls[f].y.size(), c - 1.5 * spb, c + 1.5 * spb, spb / 16);
            });
            for (int f = 0; f < got; f++) {
                if (!ls[f].ok || rs[f].data.empty()) continue;
                lines++;
                good += rs[f].present;
                if (!text) eng.learn(rs[f]);
                if (rs[f].met > gate && !rs[f].present) continue; // no packet on this line in this frame
                FastPacket p;
                p.frame = f0 + f;
                p.lineNo = j.lineNo;
                p.field = j.field;
                p.kind = j.kind; // E: NABTS sync, not NABTS data
                p.bytes.assign(eng.M.pre, eng.M.pre + 3);
                p.bytes.insert(p.bytes.end(), rs[f].data.begin(), rs[f].data.end());
                p.soft = std::move(rs[f].soft);
                if (p.kind == 'X')
                    for (auto& v : p.bytes) v = rev8(v); // the 2D service is read MSB first
                p.syncErr = rs[f].present ? 0 : 1;
                pk.push_back(std::move(p));
                kept++;
            }
            if (progress) progress(((double)jn + (double)(f0 + got) / frames) / jobs.size());
        }
        }   // processor
        snprintf(b, sizeof b,
                 "MLSE (per-line channel%s): line %d field %d (%c): %zu lines with signal, %zu packets, %zu pass the check (%.0f%%)",
                 onGpu ? ", GPU" : "", j.lineNo, j.field, j.kind, lines, kept, good, 100.0 * good / std::max<size_t>(1, lines));
        note(b);
        if (bend > 0) {
            snprintf(b, sizeof b, "  line %d field %d: %.0f%% of what the channel does not explain depends on the bits around, taken off",
                     j.lineNo, j.field, 100 * bend);
            note(b);
        }
        // a line that mostly fails the check is not this service: under a quarter
        // it is dropped, under a half only checked packets stay
        if (j.kind == 'X' && good * 4 < lines) { // 2D: the check knows little, keep the first reading
            snprintf(b, sizeof b, "  line %d field %d: the 2D check fails here, first reading kept", j.lineNo, j.field);
            note(b);
            continue;
        }
        if (j.byHand && good * 4 < lines) {   // set by hand: the user knows better than the check, nothing dropped
            snprintf(b, sizeof b, "  line %d field %d: set by hand to %c, the check fails here, first reading kept", j.lineNo, j.field, j.kind);
            note(b);
            continue;
        }
        if (j.kind != 'E' && good * 4 < lines) {
            snprintf(b, sizeof b, "  line %d field %d: not %c after all (%zu of %zu checked), dropped", j.lineNo, j.field, j.kind, good, lines);
            note(b);
            if (rejected) rejected->push_back({j.lineNo, j.field});
            continue;
        }
        if (j.kind != 'E' && good * 2 < lines) {
            pk.erase(std::remove_if(pk.begin(), pk.end(), [](const FastPacket& p) { return p.syncErr != 0; }), pk.end());
            snprintf(b, sizeof b, "  line %d field %d: mostly not %c, %zu checked packets kept", j.lineNo, j.field, j.kind, pk.size());
            note(b);
        }
        out.insert(out.end(), pk.begin(), pk.end());
    }
    std::stable_sort(out.begin(), out.end(), [](const FastPacket& a, const FastPacket& b) {
        if (a.frame != b.frame) return a.frame < b.frame;
        if (a.field != b.field) return a.field < b.field;
        return a.lineNo < b.lineNo;
    });
    return out;
}
