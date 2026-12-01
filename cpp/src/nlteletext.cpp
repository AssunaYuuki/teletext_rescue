#include "nlteletext.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <numeric>
#include <set>
#include <thread>

namespace {

constexpr int NB = 360;                 // bits of a packet: run-in, framing code, 42 bytes
constexpr int T0 = 40, T1 = 340;        // bits the model is trained on (the line start is disturbed)
constexpr int kMaxLines = 60000;        // lines read at once (memory)
constexpr int kLiveFrames = 1500;       // frames kept live: the copies of a page in them tell its number
constexpr int kRunIn[24] = {1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 1, 1, 0, 0, 1, 0, 0};

struct Codes {
    uint8_t enc[16];
    bool exact[256] = {};
    Codes()
    {
        for (int d = 0; d < 16; d++) {
            int a = d & 1, b = d >> 1 & 1, c = d >> 2 & 1, e = d >> 3 & 1;
            int p1 = 1 ^ a ^ c ^ e, p2 = 1 ^ a ^ b ^ e, p3 = 1 ^ a ^ b ^ c, p4 = 1 ^ p1 ^ a ^ p2 ^ b ^ p3 ^ c ^ e;
            enc[d] = (uint8_t)(p1 | a << 1 | p2 << 2 | b << 3 | p3 << 4 | c << 5 | p4 << 6 | e << 7);
            exact[enc[d]] = true;
        }
    }
};
const Codes kH;
inline uint8_t withParity(int ch) { return (uint8_t)((__builtin_popcount(ch & 127) & 1) ? ch & 127 : (ch & 127) | 128); }

struct Pool { int n = 1; void (*start)() = nullptr; };   // threads, and what each does first (its priority)
template <class F> void parallelFor(int n, const Pool& pool, F f)
{
    std::atomic<int> next{0};
    std::vector<std::thread> th;
    for (int k = 0; k < std::max(1, std::min(pool.n, n)); k++)
        th.emplace_back([&] { if (pool.start) pool.start(); for (int i; (i = next++) < n;) f(i); });
    for (auto& t : th) t.join();
}

struct Model {
    int M = 7, pre = 3;                 // pattern: M bits, the newest is pre bits after the sample
    std::vector<float> mu;
    float iv = 1;                       // 1 / variance
};

// one step of the Viterbi: every state has two ways in (the bit that leaves the pattern was 0 or 1);
// c0 / c1 = the costs a new bit 0 / 1 comes from (they differ when the parity is followed)
#if (defined(__x86_64__) || defined(__i386__)) && defined(__GNUC__)
#define NL_AVX2 1
#endif
#if defined(__GNUC__) && !defined(__clang__)
#define NL_O3 __attribute__((optimize("O3")))
#else
#define NL_O3
#endif
#if defined(__GNUC__)
#define NL_INLINE __attribute__((always_inline)) inline
#else
#define NL_INLINE inline
#endif
NL_INLINE void stepBody(const float* __restrict c0, const float* __restrict c1, const float* __restrict m0,
                                                    const float* __restrict m1, float* __restrict d, uint8_t* __restrict b, int H)
{
    for (int a = 0; a < H; a++) {
        float x0 = c0[a] + m0[2 * a], x1 = c0[a + H] + m1[2 * a];
        float y0 = c1[a] + m0[2 * a + 1], y1 = c1[a + H] + m1[2 * a + 1];
        d[2 * a] = x1 < x0 ? x1 : x0;
        d[2 * a + 1] = y1 < y0 ? y1 : y0;
        b[2 * a] = x1 < x0;
        b[2 * a + 1] = y1 < y0;
    }
}
#ifdef NL_AVX2
NL_O3 __attribute__((target("avx2"))) void stepAvx(const float* a, const float* b, const float* c, const float* d, float* e, uint8_t* f, int H) { stepBody(a, b, c, d, e, f, H); }
#endif
NL_O3 void stepSse(const float* a, const float* b, const float* c, const float* d, float* e, uint8_t* f, int H) { stepBody(a, b, c, d, e, f, H); }

struct Viterbi {                        // buffers of one thread
    std::vector<float> c, d, m;
    std::vector<uint8_t> bp;
    // y: NB filtered samples; known: -1 = free; p0 = first bit of the bytes with odd parity, -1 = none
    void run(const float* y, const Model& mo, const float* wt, const int8_t* known, int p0, uint8_t* out)
    {
#ifdef NL_AVX2
        static const bool avx = __builtin_cpu_supports("avx2");
        auto step = avx ? stepAvx : stepSse;
#else
        auto step = stepSse;
#endif
        const int S = 1 << (mo.M - 1), H = S >> 1, L = NB + mo.pre, Q = p0 < 0 ? 1 : 2;
        constexpr float BIG = 1e7f;
        c.assign((size_t)Q * S, BIG);
        std::fill(c.begin(), c.begin() + S, 0.0f);
        d.resize((size_t)Q * S);
        m.resize((size_t)2 * S);
        bp.resize((size_t)L * Q * S);
        for (int t = 0; t < L; t++) {
            int k = t - mo.pre;
            float w = k >= 0 ? wt[k] * mo.iv : 0.0f, v = k >= 0 ? y[k] : 0.0f;
            for (int s = 0; s < 2 * S; s++) { float e = v - mo.mu[s]; m[s] = w * e * e; }
            uint8_t* b = &bp[(size_t)t * Q * S];
            const bool par = Q == 2 && t >= p0 && t < NB;
            const int at = par ? (t - p0) & 7 : -1;
            if (!par || at == 0) {
                step(&c[0], &c[0], &m[0], &m[S], &d[0], b, H);
                if (par) {              // first bit of a byte: the parity is the bit itself
                    std::memcpy(b + S, b, S);
                    for (int s = 0; s < S; s++) {
                        if (s & 1) { d[S + s] = d[s]; d[s] = BIG; } else d[S + s] = BIG;
                    }
                } else if (Q == 2) std::fill(d.begin() + S, d.end(), BIG);
            } else if (at == 7) {       // last bit: only odd bytes go on
                step(&c[S], &c[0], &m[0], &m[S], &d[0], b, H);
                std::fill(d.begin() + S, d.end(), BIG);
            } else {
                step(&c[0], &c[S], &m[0], &m[S], &d[0], b, H);
                step(&c[S], &c[0], &m[0], &m[S], &d[S], b + S, H);
            }
            if (t < NB && known[t] >= 0)
                for (int p = 0; p < Q; p++)
                    for (int s = 1 - known[t]; s < S; s += 2) d[(size_t)p * S + s] += 1e5f;
            std::swap(c, d);
        }
        int z = int(std::min_element(c.begin(), c.end()) - c.begin());
        int s = z & (S - 1), p = z >> (mo.M - 1);
        for (int t = L - 1; t >= 0; t--) {
            const int bit = s & 1;
            if (t < NB) out[t] = (uint8_t)bit;
            const int from = bp[(size_t)t * Q * S + (size_t)p * S + s];
            const bool par = Q == 2 && t >= p0 && t < NB;
            const int at = par ? (t - p0) & 7 : -1;
            if (!par || at == 0) p = 0;
            else if (at == 7) p = 1 ^ bit;
            else p ^= bit;
            s = (s >> 1) | (from << (mo.M - 2));
        }
    }
};

struct Reader {
    Pool pool;
    int from = 0;                       // lines before this one are done: the steps below work on the rest
    int xFirst = 0;                     // line x starts with
    std::vector<int> row;               // stored line of each of the rows
    std::vector<double> begin;          // where the packet starts on each
    std::vector<double> levels;         // the level table of the unfiltered signal (refit)
    int levM = 0, levPre = 0;
    double rangeGain = 1, rangeAdd = 0; // from the levels by the range of a line to the levels of the model
    const std::atomic<bool>* cancel = nullptr;
    int N = 0, n = 0, rows = 1;         // lines, samples of a line, lines of a frame
    double spb = 0;
    std::vector<float> x;               // samples
    std::vector<double> base, at;       // start of the packet: of the row, of the line
    std::vector<float> yr, y, z;        // at the bits: as captured / levelled / filtered
    std::vector<uint8_t> bits, free;    // decided with the parity / knowing nothing but the run-in
    std::vector<int> bad;               // parity errors of the free reading
    std::vector<float> wt;
    std::vector<float> taps = {0, 1, 0}; // filter, centre in the middle
    Model mo, small;                    // small: short patterns, for the timing and levels of new lines (fast)
    int freeEvery = 1;                  // the free reading of every n-th line only (it costs time and only tells the quality)
    int8_t known[NB];

    bool stop() const { return cancel && *cancel; }
    bool held(int i) const { return (i / rows) % 4 == 3; }
    template <class F> void each(F f) { parallelFor(N - from, pool, [&](int j) { f(from + j); }); }

    // cubic between the samples (the signal ends far below half the sampling rate)
    float sample(int i, double p) const
    {
        const float* q = &x[(size_t)(i - xFirst) * n];
        p = std::clamp(p, 1.0, n - 3.0);
        int k = (int)p;
        float f = (float)(p - k), a = q[k - 1], b = q[k], c = q[k + 1], d = q[k + 2];
        return b + 0.5f * f * (c - a + f * (2 * a - 5 * b + 4 * c - d + f * (3 * (b - c) + d - a)));
    }
    void sampleLine(int i, double t, float* o) const { for (int k = 0; k < NB; k++) o[k] = sample(i, t + (k + 0.5) * spb); }
    void sampleAll()
    {
        yr.resize((size_t)N * NB);
        each([&](int i) { sampleLine(i, at[i], &yr[(size_t)i * NB]); });
    }
    void levelsByRange()
    {
        y.resize(yr.size());
        each([&](int i) {
            const float* a = &yr[(size_t)i * NB];
            std::vector<float> v(a + 24, a + NB);
            std::sort(v.begin(), v.end());
            float lo = v[v.size() * 4 / 100], hi = v[v.size() * 96 / 100], r = std::max(1.0f, hi - lo);
            for (int k = 0; k < NB; k++) y[(size_t)i * NB + k] = (a[k] - lo) / r;
        });
    }
    // how the two kinds of levels go together, on the lines learnt from
    void learnRange()
    {
        double sx = 0, sy = 0, sxx = 0, sxy = 0, m = 0;
        for (int i = 0; i < N; i += 3) {
            if (bad[i] > 4) continue;
            const float* a = &yr[(size_t)i * NB];
            std::vector<float> v(a + 24, a + NB);
            std::sort(v.begin(), v.end());
            const float lo = v[v.size() * 4 / 100], hi = v[v.size() * 96 / 100], r = std::max(1.0f, hi - lo);
            for (int k = T0; k < T1; k++) {
                const double u = (a[k] - lo) / r, w = y[(size_t)i * NB + k];
                sx += u; sy += w; sxx += u * u; sxy += u * w; m++;
            }
        }
        const double d = m * sxx - sx * sx;
        if (m < 1000 || d < 1e-6) return;
        rangeGain = (m * sxy - sx * sy) / d;
        rangeAdd = (sy - rangeGain * sx) / m;
    }
    void filter()
    {
        z.resize(y.size());
        const int nt = (int)taps.size(), c = nt / 2;
        each([&](int i) {
            const float* a = &y[(size_t)i * NB];
            float* o = &z[(size_t)i * NB];
            for (int k = 0; k < NB; k++) {
                float s = 0;
                for (int j = 0; j < nt; j++) s += taps[j] * a[std::clamp(k + j - c, 0, NB - 1)];
                o[k] = s;
            }
        });
    }
    static void patterns(const uint8_t* b, int M, int pre, int* o)   // the pattern at every bit (bits outside = 0)
    {
        int s = 0, mask = (1 << M) - 1;
        for (int t = 0; t < NB + pre; t++) {
            s = ((s << 1) | (t < NB ? b[t] : 0)) & mask;
            if (t >= pre) o[t - pre] = s;
        }
    }
    // mean level of every pattern; a rare pattern leans on the table of the patterns one bit shorter at both ends
    std::vector<double> table(const std::vector<float>& v, const std::vector<int>& sel, int M, int pre) const
    {
        const double shr = 20;
        const int S2 = 1 << M;
        std::vector<double> sum(S2, 0), cnt(S2, 0), prior(S2, 0);
        std::vector<int> pc(NB);
        for (int i : sel) {
            patterns(&bits[(size_t)i * NB], M, pre, pc.data());
            const float* a = &v[(size_t)i * NB];
            for (int k = T0; k < T1; k++) { sum[pc[k]] += a[k]; cnt[pc[k]]++; }
        }
        if (M <= 5) {
            double a = std::accumulate(sum.begin(), sum.end(), 0.0) / std::max(1.0, std::accumulate(cnt.begin(), cnt.end(), 0.0));
            for (int s = 0; s < S2; s++) prior[s] = (sum[s] + a * shr) / (cnt[s] + shr);
            return prior;
        }
        auto inner = table(v, sel, M - 2, pre - 1);
        // what the two outer bits add on the whole
        double uu = 0, uw = 0, ww = 0, ru = 0, rw = 0;
        for (int s = 0; s < S2; s++) {
            prior[s] = inner[(s >> 1) & ((1 << (M - 2)) - 1)];
            double u = (s >> (M - 1)) - 0.5, w = (s & 1) - 0.5, e = sum[s] - cnt[s] * prior[s];
            uu += cnt[s] * u * u; uw += cnt[s] * u * w; ww += cnt[s] * w * w;
            ru += u * e; rw += w * e;
        }
        double det = uu * ww - uw * uw, gu = 0, gw = 0;
        if (det > 1e-9) { gu = (ru * ww - rw * uw) / det; gw = (rw * uu - ru * uw) / det; }
        for (int s = 0; s < S2; s++) {
            double p = prior[s] + ((s >> (M - 1)) - 0.5) * gu + ((s & 1) - 0.5) * gw;
            prior[s] = (sum[s] + p * shr) / (cnt[s] + shr);
        }
        return prior;
    }
    std::vector<int> trainingLines(int limit) const
    {
        std::vector<int> all;
        for (int i = 0; i < N; i++) if (!held(i)) all.push_back(i);
        std::stable_sort(all.begin(), all.end(), [&](int a, int b) { return bad[a] < bad[b]; });
        size_t good = 0;
        while (good < all.size() && bad[all[good]] <= limit) good++;
        all.resize(std::min(all.size(), std::max<size_t>(good, std::min<size_t>(all.size() / 4 + 1, 1500))));
        const size_t most = 15000;      // enough to fill the table: spread over the recording
        if (all.size() > most) {
            std::sort(all.begin(), all.end());
            std::vector<int> s;
            for (size_t k = 0; k < most; k++) s.push_back(all[k * all.size() / most]);
            all.swap(s);
        }
        return all;
    }
    void train(int M, int pre, int limit, bool weights)
    {
        auto sel = trainingLines(limit);
        auto t = table(z, sel, M, pre);
        mo.M = M; mo.pre = pre;
        mo.mu.assign(t.begin(), t.end());
        std::vector<double> e2(NB, 0);
        std::vector<int> pc(NB);
        const double m = std::max<size_t>(1, sel.size());
        for (int i : sel) {
            patterns(&bits[(size_t)i * NB], M, pre, pc.data());
            for (int k = 0; k < NB; k++) { double e = z[(size_t)i * NB + k] - t[pc[k]]; e2[k] += e * e / m; }
        }
        double v = 0;
        for (int k = T0; k < T1; k++) v += e2[k] / (T1 - T0);
        v = std::max(1e-6, v);
        mo.iv = (float)(1 / v);
        if (weights)                    // the disturbed start of the line counts less
            for (int k = 0; k < NB; k++) {
                double s = 0;
                for (int j = -2; j <= 2; j++) s += std::sqrt(e2[std::clamp(k + j, 0, NB - 1)]) / 5;
                wt[k] = (float)std::clamp(v / std::max(1e-9, s * s), 0.02, 1.3);
            }
    }
    void decode(bool parity)
    {
        bits.resize((size_t)N * NB);
        free.resize((size_t)N * NB);
        bad.resize(N);
        std::fill(bad.begin() + from, bad.end(), 0);
        std::atomic<int> next{from};
        parallelFor(pool.n, pool, [&](int) {
            Viterbi v;
            for (int i; (i = next++) < N;) {
                if (stop()) return;
                uint8_t* f = &free[(size_t)i * NB];
                if (parity && i % freeEvery) {
                    bad[i] = -1;
                    v.run(&z[(size_t)i * NB], mo, wt.data(), known, 40, &bits[(size_t)i * NB]);
                    continue;
                }
                v.run(&z[(size_t)i * NB], mo, wt.data(), known, -1, f);
                if (parity) v.run(&z[(size_t)i * NB], mo, wt.data(), known, 40, &bits[(size_t)i * NB]);
                else std::memcpy(&bits[(size_t)i * NB], f, NB);
                for (int k = 40; k < NB; k += 8) {
                    int p = 0;
                    for (int j = 0; j < 8; j++) p ^= f[k + j];
                    bad[i] += !p;
                }
            }
        });
    }
    // gain and level of every line by the model; timing: also the start that fits it best
    void refit(int limit, bool timing, bool learnTable = true)
    {
        if (learnTable) {
            levM = std::min(mo.M, 13);
            levPre = levM == mo.M ? mo.pre : 5;
            levels = table(y, trainingLines(limit), levM, levPre);
        }
        const int M = levM, pre = levPre;
        const auto& t = levels;
        each([&](int i) {
            std::vector<int> pc(NB);
            patterns(&bits[(size_t)i * NB], M, pre, pc.data());
            double pm = 0, pp = 1e-9;
            for (int k = T0; k < T1; k++) pm += t[pc[k]] / (T1 - T0);
            for (int k = T0; k < T1; k++) pp += (t[pc[k]] - pm) * (t[pc[k]] - pm);
            float* a = &yr[(size_t)i * NB];
            double gain = 1, mean = 0;
            auto fit = [&](const float* q) {
                mean = 0;
                for (int k = T0; k < T1; k++) mean += q[k] / (double)(T1 - T0);
                double s = 0, ss = 1e-9;
                for (int k = T0; k < T1; k++) { s += (t[pc[k]] - pm) * (q[k] - mean); ss += (q[k] - mean) * (q[k] - mean); }
                gain = std::max(s / pp, 0.2 * std::sqrt(ss / pp) + 1e-6);
                double e = 0;
                for (int k = T0; k < T1; k++) { double r = (q[k] - mean) / gain + pm - t[pc[k]]; e += r * r; }
                return e;
            };
            if (timing) {
                double best = 1e30, bt = at[i];
                std::vector<float> q(NB);
                for (int s = -3; s <= 3; s++) {
                    double tt = std::clamp(at[i] + s * spb / 16, base[i] - spb, base[i] + 1.3 * spb);
                    sampleLine(i, tt, q.data());
                    double e = fit(q.data());
                    if (e < best) { best = e; bt = tt; }
                }
                at[i] = bt;
                sampleLine(i, bt, a);
            }
            fit(a);
            for (int k = 0; k < NB; k++) y[(size_t)i * NB + k] = (float)((a[k] - mean) / gain + pm);
        });
    }
    // A line read a whole bit (or half) off is noise however good the model is, and the search for the timing cannot
    // leave it: the badly read lines are read again at other places. Forty random bytes have about 20 errors, so a
    // reading with half the errors and at most 8 is no chance
    int reseat()
    {
        std::atomic<int> moved{0}, next{from};
        parallelFor(pool.n, pool, [&](int) {
            Viterbi v;
            std::vector<float> a(NB), u(NB), f(NB);
            std::vector<uint8_t> b(NB);
            for (int i; (i = next++) < N && !stop();) {
                if (bad[i] < 10) continue;
                // the levels of the line as they are now
                const float *yo = &yr[(size_t)i * NB], *yn = &y[(size_t)i * NB];
                double ro = 0, rn = 0, vo = 1e-9, vn = 0;
                for (int k = T0; k < T1; k++) { ro += yo[k] / (double)(T1 - T0); rn += yn[k] / (double)(T1 - T0); }
                for (int k = T0; k < T1; k++) { vo += (yo[k] - ro) * (yo[k] - ro); vn += (yn[k] - rn) * (yn[k] - rn); }
                const double gain = std::sqrt(vn / vo), from = at[i];
                const int nt = (int)taps.size(), c = nt / 2;
                int best = std::min(bad[i] / 2, 8) + 1;
                double to = from;
                for (double d : {-1.0, 1.0, -0.5, 0.5, -1.5, 1.5}) {
                    sampleLine(i, from + d * spb, a.data());
                    for (int k = 0; k < NB; k++) u[k] = (float)((a[k] - ro) * gain + rn);
                    for (int k = 0; k < NB; k++) {
                        f[k] = 0;
                        for (int j = 0; j < nt; j++) f[k] += taps[j] * u[std::clamp(k + j - c, 0, NB - 1)];
                    }
                    v.run(f.data(), mo, wt.data(), known, -1, b.data());
                    int e = 0;
                    for (int k = 40; k < NB; k += 8) {
                        int q = 0;
                        for (int j = 0; j < 8; j++) q ^= b[k + j];
                        e += !q;
                    }
                    if (e >= best) continue;
                    best = e;
                    to = from + d * spb;
                    std::copy(b.begin(), b.end(), bits.begin() + (size_t)i * NB);
                }
                if (to == from) continue;
                at[i] = base[i] = to;
                bad[i] = best;
                sampleLine(i, to, &yr[(size_t)i * NB]);
                moved++;
            }
        });
        return moved;
    }
    void dropFront(int k)
    {
        auto cut = [&](auto& v, size_t w) { if (v.size() >= k * w) v.erase(v.begin(), v.begin() + (ptrdiff_t)(k * w)); };
        cut(base, 1); cut(at, 1); cut(bad, 1);
        cut(yr, NB); cut(y, NB); cut(z, NB); cut(bits, NB); cut(free, NB);
        N -= k; from -= k; xFirst -= k;
    }
    void firstModel(double fwhm)        // rectangular bits through a Gaussian filter
    {
        mo.M = 7; mo.pre = 3;
        double h[7];
        for (int j = 0; j < 7; j++) {   // j = 0: the newest bit
            double c = (3 - j) * spb, s = 0, w = 0;
            for (double u = -20; u <= 20; u += 0.25) {
                double q = std::exp(-4 * std::log(2.0) * u * u / (fwhm * fwhm));
                w += q;
                if (std::abs(c - u) < spb / 2) s += q;
            }
            h[j] = s / w;
        }
        mo.mu.assign(128, 0);
        for (int s = 0; s < 128; s++)
            for (int j = 0; j < 7; j++) if (s >> j & 1) mo.mu[s] += (float)h[j];
        mo.iv = 1 / (0.15f * 0.15f);
    }
    double badShare(bool heldOnly, double* clean = nullptr) const
    {
        double s = 0, c = 0, m = 0;
        for (int i = 0; i < N; i++) if (!heldOnly || held(i)) { s += bad[i]; c += bad[i] == 0; m++; }
        if (clean) *clean = 100 * c / std::max(1.0, m);
        return 100 * s / 40 / std::max(1.0, m);
    }
    // The cost of known bits 0 .. first-1 is their patterns' cost plus the best that can follow them, worked out
    // once for the line from behind (the known bits fill the whole pattern): no Viterbi for every candidate
    struct Ahead { int first = 0; std::vector<float> beta; };
    Ahead ahead(int i, int first) const
    {
        Ahead a;
        a.first = first;
        const int S = 1 << (mo.M - 1), mask = S - 1;
        const float* q = &z[(size_t)i * NB];
        std::vector<float> b(S, 0.0f), c(S);
        for (int t = first + 23; t >= first; t--) {
            int k = t - mo.pre;
            float w = k >= 0 ? wt[k] * mo.iv : 0.0f, v = k >= 0 ? q[k] : 0.0f;
            for (int s = 0; s < S; s++) {
                float e0 = v - mo.mu[2 * s], e1 = v - mo.mu[2 * s + 1];
                c[s] = std::min(w * e0 * e0 + b[(2 * s) & mask], w * e1 * e1 + b[(2 * s + 1) & mask]);
            }
            b.swap(c);
        }
        a.beta.swap(b);
        return a;
    }
    float knownCost(int i, const Ahead& a, const uint8_t* b) const
    {
        const float* q = &z[(size_t)i * NB];
        const int mask = (1 << mo.M) - 1;
        int s = 0;
        float c = 0;
        for (int t = 0; t < a.first; t++) {
            s = ((s << 1) | b[t]) & mask;
            int k = t - mo.pre;
            if (k >= 0) { float e = q[k] - mo.mu[s]; c += wt[k] * mo.iv * e * e; }
        }
        return c + a.beta[s & (mask >> 1)];
    }
};

void putByte(uint8_t* b, int at, int v) { for (int j = 0; j < 8; j++) b[at + j] = v >> j & 1; }
int byteAt(const uint8_t* b, int at) { int v = 0; for (int j = 0; j < 8; j++) v |= b[at + j] << j; return v; }

// Addresses of all the lines: what each line says (cost of the 256) and the order the rows are sent in, learnt from
// the lines that are sure (forward-backward)
void readAddresses(const std::vector<float>& cost, const std::vector<int>& header, std::vector<int>& seq, std::vector<double>& conf)
{
    const int N = (int)seq.size();
    std::vector<float> like((size_t)N * 256);
    std::vector<char> sure(N);
    for (int i = 0; i < N; i++) {
        float lo = 1e9f, lo2 = 1e9f;
        float* e = &like[(size_t)i * 256];
        for (int v = 0; v < 256; v++) {
            const bool ok = header[i] < 0 || (header[i] == 1) == ((v >> 3) == 0);
            e[v] = ok ? cost[(size_t)i * 256 + v] / 2 : 1e6f;
            if (e[v] < lo) { lo2 = lo; lo = e[v]; seq[i] = v; } else if (e[v] < lo2) lo2 = e[v];
        }
        for (int v = 0; v < 256; v++) e[v] = e[v] > 1e5f ? 0.0f : std::exp(-std::min(e[v] - lo, 20.0f));
        sure[i] = lo2 - lo >= 6;
    }
    std::vector<float> al((size_t)N * 256), P(256 * 256), be(256), q(256);
    for (int round = 0; round < 3; round++) {
        std::vector<double> same(32 * 32, 0.05), other(32 * 32, 0.05);
        for (int i = 0; i + 1 < N; i++)
            if (sure[i] && sure[i + 1])
                ((seq[i] & 7) == (seq[i + 1] & 7) ? same : other)[(seq[i] >> 3) * 32 + (seq[i + 1] >> 3)]++;
        for (int a = 0; a < 256; a++) {
            double t = 0;
            for (int k = 0; k < 32; k++) t += same[(a >> 3) * 32 + k] + other[(a >> 3) * 32 + k];
            for (int b = 0; b < 256; b++)
                P[a * 256 + b] = (float)(((a & 7) == (b & 7) ? same[(a >> 3) * 32 + (b >> 3)] : other[(a >> 3) * 32 + (b >> 3)] / 7) / t);
        }
        for (int i = 0; i < N; i++) {
            float *w = &al[(size_t)i * 256], t = 0;
            std::fill(w, w + 256, i ? 0.0f : 1.0f);
            if (i)
                for (int a = 0; a < 256; a++)
                    if (float v = w[a - 256]; v > 1e-9f)
                        for (int b = 0; b < 256; b++) w[b] += v * P[a * 256 + b];
            for (int b = 0; b < 256; b++) t += w[b] *= like[(size_t)i * 256 + b];
            for (int b = 0; b < 256; b++) w[b] = t > 0 ? w[b] / t : 1 / 256.0f;
        }
        std::fill(be.begin(), be.end(), 1.0f);
        for (int i = N - 1; i >= 0; i--) {
            double t = 0, top = -1;
            for (int b = 0; b < 256; b++) {
                double v = (double)al[(size_t)i * 256 + b] * be[b];
                t += v;
                if (v > top) { top = v; seq[i] = b; }
            }
            conf[i] = t > 0 ? top / t : 0;
            sure[i] = conf[i] > 0.95;
            float s = 0;
            std::fill(q.begin(), q.end(), 0.0f);
            for (int b = 0; b < 256; b++)
                if (float v = be[b] * like[(size_t)i * 256 + b]; v > 1e-12f)
                    for (int a = 0; a < 256; a++) q[a] += P[a * 256 + b] * v;
            for (float v : q) s += v;
            for (int b = 0; b < 256; b++) be[b] = s > 0 ? q[b] / s : 1.0f;
        }
    }
}

// Headers by the part of their text that is the same in all of them (name, date, spaces). The fixed distortion is
// the same too, so the signals themselves are compared with the mean of the lines the address calls headers.
// Returns the number found, 0 = the lines do not fall into two clearly separate kinds
int findHeaders(const std::vector<float>& y, int N, std::vector<int> seed, std::vector<int>& header)
{
    const int H0 = 24 + 80 + 24, H1 = NB - 8;
    std::vector<float> cor(N, 0.0f);
    std::vector<double> am(NB, 0), av(NB, 0);
    for (int k = H0; k < H1; k++) {
        for (int i = 0; i < N; i++) { double v = y[(size_t)i * NB + k]; am[k] += v / N; av[k] += v * v / N; }
        av[k] -= am[k] * am[k];
    }
    for (int round = 0; round < 5; round++) {
        if (seed.size() < 20) return 0;
        std::vector<double> mean(NB, 0), var(NB, 0), w(NB, 0);
        double ws = 0, mm = 0, mv = 1e-12;
        for (int k = H0; k < H1; k++) {
            // the median: lines wrongly called headers do not move it
            std::vector<float> v;
            for (int i : seed) v.push_back(y[(size_t)i * NB + k]);
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            mean[k] = v[v.size() / 2];
            for (float& q : v) q = std::abs(q - (float)mean[k]);
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            var[k] = std::pow(1.48 * v[v.size() / 2], 2);
            w[k] = std::max(0.0, 1 - var[k] / std::max(1e-9, 0.6 * av[k]));
            ws += w[k];
        }
        if (ws < 20) return 0;
        for (int k = H0; k < H1; k++) mm += w[k] * mean[k] / ws;
        for (int k = H0; k < H1; k++) mv += w[k] * (mean[k] - mm) * (mean[k] - mm);
        for (int i = 0; i < N; i++) {
            const float* a = &y[(size_t)i * NB];
            double m = 0, v = 1e-12, c = 0;
            for (int k = H0; k < H1; k++) m += w[k] * a[k] / ws;
            for (int k = H0; k < H1; k++) { v += w[k] * (a[k] - m) * (a[k] - m); c += w[k] * (a[k] - m) * (mean[k] - mm); }
            cor[i] = (float)(c / std::sqrt(v * mv));
        }
        seed.clear();
        for (int i = 0; i < N; i++) if (cor[i] > (round < 3 ? 0.75f : 0.65f)) seed.push_back(i);
    }
    size_t between = 0;
    for (int i = 0; i < N; i++) between += cor[i] > 0.5f && cor[i] <= 0.65f;
    if (getenv("NL_TRACE")) {
        fprintf(stderr, "header correlation 0..1 by 0.05:");
        for (int b = 0; b < 20; b++) {
            int c = 0;
            for (float v : cor) c += v >= b * 0.05f && v < (b + 1) * 0.05f;
            fprintf(stderr, " %d", c);
        }
        fprintf(stderr, "\n");
    }
    // a page has at most 25 rows and some more packets; several rows of one look are no headers
    if (seed.size() < 20 || seed.size() < (size_t)N / 60 || seed.size() > (size_t)N / 5 || between * 5 > seed.size()) return 0;
    for (int i = 0; i < N; i++) header[i] = cor[i] > 0.65f;
    return (int)seed.size();
}


using Say = std::function<void(double, const std::string&)>;
using Note = std::function<void(const std::string&)>;

// The channel learnt from the lines of r (r.x: frames x rows lines). fast: without the longest patterns
bool learnChannel(Reader& r, const std::vector<double>& starts, bool fast, const Say& progress, const Note& note, NlStats& st)
{
    const int R = r.rows;
    const int64_t frames = r.N / R;
    const bool trace = getenv("NL_TRACE") != nullptr;
    auto say = [&](double f, const char* t) { if (progress) progress(f, t); };
    auto stopped = [&] { if (r.stop()) st.cancelled = true; return st.cancelled; };
    for (int k = 0; k < NB; k++) r.known[k] = k < 24 ? (int8_t)kRunIn[k] : (int8_t)-1;
    r.wt.assign(NB, 1.0f);
    std::fill(r.wt.begin(), r.wt.begin() + 12, 0.1f);

    // 1. where the packet starts on every row: the place where the framing code and the address come out, read
    // freely with a small model on some of the lines
    r.begin.assign(R, 0);
    std::vector<double> got(R, 0);
    for (int k = 0; k < R; k++) {
        double best = -1, begin = starts[k];
        const int m = (int)std::min<int64_t>(160, frames);
        Reader q;
        q.pool = r.pool; q.cancel = r.cancel; q.n = r.n; q.N = m; q.spb = r.spb;
        q.x.resize((size_t)m * r.n);
        for (int j = 0; j < m; j++)
            std::memcpy(&q.x[(size_t)j * r.n], &r.x[((size_t)(frames * j / m) * R + k) * r.n], r.n * sizeof(float));
        std::fill(q.known, q.known + NB, (int8_t)-1);
        // the live reader counts the start some two bits later (its channel delays the bits): four bits around it in
        // steps of a quarter of a bit, then finer around the best
        auto score = [&](double start) {
            q.at.assign(m, start);
            q.wt = r.wt;
            q.sampleAll(); q.levelsByRange(); q.filter(); q.firstModel(7);
            q.decode(false);
            for (int it = 0; it < 2; it++) { q.train(7, 3, 12, false); q.decode(false); }
            double s = 0;
            for (int j = 0; j < m; j++) {
                const uint8_t* b = &q.bits[(size_t)j * NB];
                s += (byteAt(b, 16) == 0x27) + 2 * (kH.exact[byteAt(b, 24)] && kH.exact[byteAt(b, 32)]) + 0.1 * std::max(0, 20 - q.bad[j]);
            }
            if (s > best) { best = s; begin = start; }
        };
        for (int o = -16; o <= 16 && !r.stop(); o++) score(starts[k] + o * r.spb / 4);
        const double mid = begin;
        for (int o : {-1, 1}) score(mid + o * r.spb / 8);
        if (stopped()) return false;
        if (trace) fprintf(stderr, "row %d: start %.1f -> %.1f (score %.0f of %d)\n", r.row[k], starts[k], begin, best, 5 * m);
        r.begin[k] = begin;
        got[k] = best;
        say(0.10 * (k + 1) / R, "Teletext, bent channel: the place of the packet");
    }
    // a row that is far worse than the others carries no teletext (test signal, SECAM identification)
    {
        std::vector<double> v(got);
        std::nth_element(v.begin(), v.begin() + v.size() * 4 / 5, v.end());
        const double least = 0.4 * v[v.size() * 4 / 5];   // (the rows without any may be the most)
        std::vector<int> keep;
        for (int k = 0; k < R; k++) if (got[k] >= least) keep.push_back(k);
        if ((int)keep.size() < R) {
            const int K = (int)keep.size();
            for (int64_t f = 0; f < frames; f++)
                for (int k = 0; k < K; k++)
                    if (f * K + k != f * R + keep[k])
                        std::memmove(&r.x[(size_t)(f * K + k) * r.n], &r.x[(size_t)(f * R + keep[k]) * r.n], r.n * sizeof(float));
            for (int k = 0; k < K; k++) { r.row[k] = r.row[keep[k]]; r.begin[k] = r.begin[keep[k]]; }
            r.row.resize(K); r.begin.resize(K);
            r.rows = K;
            r.N = (int)frames * K;
            r.x.resize((size_t)r.N * r.n);
            if (r.N < 1500) return false;
        }
    }
    const int N = st.lines = r.N;
    r.base.resize(N);
    for (int i = 0; i < N; i++) r.base[i] = r.begin[i % r.rows];
    r.at = r.base;
    r.sampleAll();
    r.levelsByRange();
    r.filter();
    r.firstModel(7);

    // 2. the model: short patterns first, then longer ones. The filter evens out the noise (it is strongest where the
    // channel is weakest); it and the lengths were chosen on ut1-1p1.vbi by the frames not trained on
    struct Step { int M, pre, limit; bool parity, filter, timing; };
    std::vector<Step> plan = {{7, 3, 12, false, false, false}, {7, 3, 12, false, false, false}, {7, 3, 12, false, false, true},
                              {7, 3, 12, true, false, false}, {9, 4, 10, true, false, false}, {9, 4, 10, true, false, true},
                              {9, 4, 10, true, true, false}, {9, 4, 10, true, true, true}, {11, 5, 8, true, true, false},
                              {11, 5, 8, true, true, true}, {13, 5, 6, true, true, false}, {13, 5, 6, true, true, true},
                              {13, 5, 6, true, true, false}, {13, 5, 8, true, true, true}};
    if (!fast && N <= 25000) plan.insert(plan.end(), {{15, 6, 8, true, true, false}, {15, 6, 8, true, true, false}});
    double whole = 0, done = 0;
    for (auto& p : plan) whole += 1 << p.M;
    r.decode(false);
    st.badFirst = r.badShare(true);
    for (size_t k = 0; k < plan.size(); k++) {
        const Step& p = plan[k];
        say(0.1 + 0.75 * done / whole, "Teletext, bent channel: learning the channel");
        r.taps = p.filter ? std::vector<float>{0.1f, 0.5f, 1.0f, 0.3f, 0.1f} : std::vector<float>{0, 1, 0};
        r.filter();
        r.train(p.M, p.pre, p.limit, p.M >= 13);
        r.decode(p.parity);
        if (stopped()) return false;
        st.badLast = r.badShare(true, &st.cleanLast);
        if (trace)
            fprintf(stderr, "step %zu: M=%d sigma %.4f, not trained on: bad %.2f%% clean %.1f%%; all lines bad %.2f%%\n",
                    k, p.M, std::sqrt(1 / r.mo.iv), st.badLast, st.cleanLast, r.badShare(false));
        if (k + 1 < plan.size() && p.M >= 11 && p.timing) {
            const int moved = r.reseat();
            st.reseated += moved;
            if (trace) fprintf(stderr, "   %d lines were a bit off\n", moved);
            if (stopped()) return false;
        }
        if (k + 1 < plan.size()) r.refit(p.limit, p.timing);
        done += 1 << p.M;
    }
    if (note) {
        char b[200];
        snprintf(b, sizeof b, "teletext, bent channel: text bytes failing parity on the frames not trained on %.1f%% -> %.1f%%, lines without an error %.1f%%",
                 st.badFirst, st.badLast, st.cleanLast);
        note(b);
    }
    return st.badLast <= 25;            // above it half of them is noise
}

struct PageOut {                        // one transmission of a page
    int first;                          // its first line
    bool trusted, closed;               // its number is trusted; another one began after it
    std::vector<uint8_t> packets;
};

// Addresses, headers, page numbers and text of the lines of r, whose channel is learnt. ac: the address costs of the
// lines (those of new lines are added); wanted: the transmissions to read the text of, by their first line (all)
bool findPages(Reader& r, std::vector<float>& ac, const Say& progress, const std::function<bool(int)>& wanted,
               std::vector<PageOut>& pagesOut, NlStats& st)
{
    const int N = r.N;
    const bool trace = getenv("NL_TRACE") != nullptr;
    auto say = [&](double f, const char* t) { if (progress) progress(f, t); };
    auto stopped = [&] { if (r.stop()) st.cancelled = true; return st.cancelled; };

    // 3. addresses
    say(0.86, "Teletext, bent channel: addresses");
    const int had = (int)(ac.size() / 256);          // lines whose costs are known
    ac.resize((size_t)N * 256);
    parallelFor(N - had, r.pool, [&](int j) {
        const int i = had + j;
        auto a = r.ahead(i, 40);
        uint8_t b[40];
        for (int k = 0; k < 24; k++) b[k] = (uint8_t)kRunIn[k];
        float* c = &ac[(size_t)i * 256];
        for (int v = 0; v < 256; v++) {
            putByte(b, 24, kH.enc[v & 15]);
            putByte(b, 32, kH.enc[v >> 4]);
            c[v] = r.knownCost(i, a, b);
        }
        float lo = *std::min_element(c, c + 256);
        for (int v = 0; v < 256; v++) c[v] -= lo;
    });
    std::vector<int> seq(N), header(N, -1);          // header: 1 / 0 by its text, -1 = not known
    std::vector<double> conf(N);
    readAddresses(ac, header, seq, conf);
    if (stopped()) return false;
    {
        std::vector<int> seed;
        for (int i = 0; i < N; i++) if ((seq[i] >> 3) == 0 && conf[i] > 0.9) seed.push_back(i);
        st.headers = findHeaders(r.y, N, seed, header);
        if (trace) fprintf(stderr, "headers: %zu by the address, %d by the text\n", seed.size(), st.headers);
        if (st.headers) readAddresses(ac, header, seq, conf);
    }
    if (stopped()) return false;

    // 4. transmissions of pages: the rows after a header up to the next one (of any magazine when the pages are sent
    // one after another, else of the same magazine)
    size_t pairs = 0, sameMag = 0;
    for (int i = 0; i + 1 < N; i++)
        if (conf[i] > 0.9 && conf[i + 1] > 0.9 && (seq[i] >> 3) && (seq[i + 1] >> 3)) { pairs++; sameMag += (seq[i] & 7) == (seq[i + 1] & 7); }
    const bool serial = sameMag > 0.7 * pairs;
    // Rows are sent in rising order nearly always: where they start again a header was lost, and what follows is
    // another page. It has no header (head = -1); its copies may tell its number
    size_t steps = 0, rising = 0;
    for (int i = 0; i + 1 < N; i++) {
        const int a = seq[i] >> 3, b = seq[i + 1] >> 3;
        if (conf[i] > 0.9 && conf[i + 1] > 0.9 && (seq[i] & 7) == (seq[i + 1] & 7) && a && b && a <= 24 && b <= 24) { steps++; rising += b > a; }
    }
    const bool ordered = serial && steps > 200 && rising > 0.8 * steps;
    // one wrong address is no new page: the rows before and after the place must say so together
    std::vector<char> restart(N, 0);
    if (ordered) {
        auto isHeader = [&](int i) { return (seq[i] >> 3) == 0 && (header[i] == 1 || conf[i] >= 0.9); };
        auto around = [&](int i, int dir) {          // median row of the five sure rows on one side, -1 = fewer than four
            std::vector<int> v;
            for (int j = dir < 0 ? i - 1 : i; j >= 0 && j < N && v.size() < 5 && std::abs(j - i) < 12; j += dir) {
                if (isHeader(j)) break;
                const int w = seq[j] >> 3;
                if (w >= 1 && w <= 24 && conf[j] >= 0.9) v.push_back(w);
            }
            if (v.size() < 4) return -1;
            std::sort(v.begin(), v.end());
            return v[v.size() / 2];
        };
        int bestAt = -1, bestFall = 0;
        for (int i = 1; i < N; i++) {
            const int a = around(i, -1), b = around(i, 1), fall = a > 0 && b > 0 ? a - b : 0;
            if (fall >= 10 && fall > bestFall) { bestFall = fall; bestAt = i; }
            else if (bestAt >= 0 && (fall < 10 || i - bestAt > 6)) { restart[bestAt] = 1; bestAt = -1; bestFall = 0; }
        }
        if (bestAt >= 0) restart[bestAt] = 1;
    }
    struct Block { int head, first; std::map<int, int> row; std::vector<int> all; };   // row: number -> line
    std::vector<Block> blocks;
    {
        int cur[8];
        std::fill(cur, cur + 8, -1);
        for (int i = 0; i < N; i++) {
            const int m = seq[i] & 7, w = seq[i] >> 3;
            if (w == 0 && (header[i] == 1 || conf[i] >= 0.9)) {
                blocks.push_back({i, i, {}, {i}});
                if (serial) std::fill(cur, cur + 8, (int)blocks.size() - 1);
                else cur[m] = (int)blocks.size() - 1;
                continue;
            }
            if (cur[m] < 0 || (!serial && conf[i] < 0.9)) continue;
            if (restart[i]) {
                blocks.push_back({-1, i, {}, {}});
                st.split++;
                std::fill(cur, cur + 8, (int)blocks.size() - 1);
            }
            Block& b = blocks[cur[m]];
            b.all.push_back(i);
            if (w >= 1 && w <= 24 && conf[i] >= 0.9) {
                auto it = b.row.find(w);
                if (it == b.row.end() || conf[i] > conf[it->second]) b.row[w] = i;
            }
        }
    }
    const int B = (int)blocks.size();
    std::vector<int> big;
    for (int k = 0; k < B; k++) if (blocks[k].row.size() >= 6) big.push_back(k);
    st.blocks = (int)big.size();
    if (big.size() < 10) return false;

    // 5. the number of every header: the cost of the 256 page codes; the magazine by all the lines of the block
    say(0.90, "Teletext, bent channel: page numbers");
    std::vector<float> pc((size_t)B * 256, 0.0f), mc((size_t)B * 8, 0.0f);
    parallelFor((int)big.size(), r.pool, [&](int q) {
        const int k = big[q], i = blocks[k].head;
        if (i >= 0) {
            auto a = r.ahead(i, 56);
            uint8_t b[56];
            for (int j = 0; j < 24; j++) b[j] = (uint8_t)kRunIn[j];
            float* c = &pc[(size_t)k * 256];
            std::fill(c, c + 256, 1e9f);
            for (int m = 0; m < 8; m++) {
                putByte(b, 24, kH.enc[m]);
                putByte(b, 32, kH.enc[0]);
                for (int v = 0; v < 256; v++) {
                    putByte(b, 40, kH.enc[v & 15]);
                    putByte(b, 48, kH.enc[v >> 4]);
                    c[v] = std::min(c[v], r.knownCost(i, a, b));
                }
            }
            for (int v = 0; v < 256; v++) if ((v & 15) > 9 || (v >> 4) > 9) c[v] += 8;      // hexadecimal numbers are rare
            const float lo = *std::min_element(c, c + 256);
            for (int v = 0; v < 256; v++) c[v] = std::min(c[v] - lo, 40.0f);                // one broken header cannot outvote the rest
        }
        for (int l : blocks[k].all) {
            float m[8];
            std::fill(m, m + 8, 1e9f);
            for (int v = 0; v < 256; v++) m[v & 7] = std::min(m[v & 7], ac[(size_t)l * 256 + v]);
            const float ml = *std::min_element(m, m + 8);
            for (int v = 0; v < 8; v++) mc[(size_t)k * 8 + v] += std::min(m[v] - ml, 15.0f);
        }
    });
    // copies of one content: the signals of the same rows are alike
    const int U = NB - 48;
    std::vector<float> un((size_t)N * U);
    parallelFor(N, r.pool, [&](int i) {
        const float* a = &r.y[(size_t)i * NB + 44];
        double m = 0, v = 1e-9;
        for (int k = 0; k < U; k++) m += a[k] / (double)U;
        for (int k = 0; k < U; k++) v += (a[k] - m) * (a[k] - m);
        for (int k = 0; k < U; k++) un[(size_t)i * U + k] = (float)((a[k] - m) / std::sqrt(v));
    });
    auto alike = [&](int a, int b) {
        float s = 0;
        const float *p = &un[(size_t)a * U], *q = &un[(size_t)b * U];
        for (int k = 0; k < U; k++) s += p[k] * q[k];
        return s;
    };
    std::vector<int> parent(B);
    std::iota(parent.begin(), parent.end(), 0);
    auto root = [&](int k) { while (parent[k] != k) k = parent[k] = parent[parent[k]]; return k; };
    {
        std::vector<std::vector<int>> link(big.size());
        parallelFor((int)big.size(), r.pool, [&](int a) {
            std::vector<float> s;
            for (int b = a + 1; b < (int)big.size() && !r.stop(); b++) {
                s.clear();
                for (auto& kv : blocks[big[a]].row) {
                    auto it = blocks[big[b]].row.find(kv.first);
                    if (it != blocks[big[b]].row.end()) s.push_back(alike(kv.second, it->second));
                }
                if (s.size() < 4) continue;
                std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
                if (s[s.size() / 2] > 0.75f) link[a].push_back(b);
            }
        });
        for (size_t a = 0; a < big.size(); a++) for (int b : link[a]) parent[root(big[b])] = root(big[a]);
    }
    if (stopped()) return false;
    std::map<int, std::vector<int>> groups;
    for (int k : big) groups[root(k)].push_back(k);
    st.groups = (int)groups.size();
    struct Number { int mag = 0, page = 0; float sureMag = 0, surePage = 0; };
    auto vote = [&](const std::vector<int>& v) {
        std::vector<float> m(8, 0.0f), p(256, 0.0f);
        for (int k : v) {
            for (int j = 0; j < 8; j++) m[j] += mc[(size_t)k * 8 + j];
            for (int j = 0; j < 256; j++) p[j] += pc[(size_t)k * 256 + j];
        }
        Number q;
        q.mag = int(std::min_element(m.begin(), m.end()) - m.begin());
        q.page = int(std::min_element(p.begin(), p.end()) - p.begin());
        std::sort(m.begin(), m.end());
        std::sort(p.begin(), p.end());
        q.sureMag = m[1] - m[0];
        q.surePage = p[1] - p[0];
        return q;
    };

    // 6. the text: the copies of a row averaged, decided with the parity of its bytes. Copies that are not alike (a
    // clock, a changed price, a wrong address) stay apart
    say(0.93, "Teletext, bent channel: text");
    std::vector<int> number(B, -1);                  // magazine | page code << 8
    std::vector<std::vector<int>> jobs;
    std::map<int, int> seen;
    for (auto& gr : groups) {
        auto& v = gr.second;
        const Number q = vote(v);
        if (v.size() >= 4) {
            std::vector<int> h[2];
            for (size_t k = 0; k < v.size(); k++) h[k & 1].push_back(v[k]);
            const Number a = vote(h[0]), b = vote(h[1]);
            st.halvesTried++;
            st.halvesAgree += a.mag == b.mag && a.page == b.page;
        }
        if (q.sureMag < 10 || q.surePage < 10 || q.page == 0xFF) continue;
        st.numbered++;
        seen[q.mag | q.page << 8]++;
        for (int k : v) number[k] = q.mag | q.page << 8;
        if (wanted && std::none_of(v.begin(), v.end(), [&](int k) { return wanted(blocks[k].first); })) continue;
        for (int w = 1; w <= 24; w++) {
            std::vector<int> l;
            for (int k : v) { auto it = blocks[k].row.find(w); if (it != blocks[k].row.end()) l.push_back(it->second); }
            while (!l.empty()) {
                size_t best = 0, most = 0;
                for (size_t a = 0; a < l.size(); a++) {
                    size_t c = 0;
                    for (int b : l) c += alike(l[a], b) > 0.85f;
                    if (c > most) { most = c; best = a; }
                }
                std::vector<int> use, rest;
                for (size_t b = 0; b < l.size(); b++) (b == best || alike(l[best], l[b]) > 0.85f ? use : rest).push_back(l[b]);
                jobs.push_back(use);
                l.swap(rest);
            }
        }
    }
    st.pages = (int)seen.size();
    if (st.numbered < 3) return false;
    std::vector<std::vector<uint8_t>> text(N);       // the 40 bytes of a row
    {
        std::atomic<int> next{0};
        parallelFor(r.pool.n, r.pool, [&](int) {
            Viterbi v;
            std::vector<uint8_t> b(NB), t(40);
            for (int j; (j = next++) < (int)jobs.size() && !r.stop();) {
                std::vector<float> a(NB, 0.0f);
                for (int i : jobs[j]) for (int k = 0; k < NB; k++) a[k] += r.z[(size_t)i * NB + k] / jobs[j].size();
                v.run(a.data(), r.mo, r.wt.data(), r.known, 40, b.data());
                for (int k = 0; k < 40; k++) t[k] = (uint8_t)byteAt(b.data(), 40 + 8 * k);
                for (int i : jobs[j]) text[i] = t;
            }
        });
    }
    if (stopped()) return false;

    // 7. the packets, page after page in the order of the recording. A header whose number is in doubt closes the
    // page before it (FF), a lost one is put in with no text. Subcodes and control bits are not read (0, but C11 =
    // serial); the text of a header is its own line's. A row a copy lost comes from the other copies of the same
    // content - only when those that have it all agree on it
    std::map<int, std::map<int, int>> shared;        // group -> row -> a line of it, -1 = the copies differ
    for (auto& gr : groups)
        for (int k : gr.second)
            for (auto& kv : blocks[k].row) {
                auto it = shared[gr.first].find(kv.first);
                if (it == shared[gr.first].end()) shared[gr.first][kv.first] = kv.second;
                else if (it->second >= 0 && text[it->second] != text[kv.second]) it->second = -1;
            }
    int used = 0;
    for (int k = 0; k < B; k++) {
        const bool ok = number[k] >= 0, own = blocks[k].head >= 0;
        pagesOut.push_back({blocks[k].first, ok, serial ? k + 1 < B : k + 8 < B, {}});
        auto& out = pagesOut.back().packets;
        const int m = ok ? number[k] & 7 : seq[blocks[k].first] & 7, page = ok ? number[k] >> 8 : 0xFF;
        uint8_t h[42] = {kH.enc[m], kH.enc[0], kH.enc[page & 15], kH.enc[page >> 4]};
        for (int j = 4; j < 9; j++) h[j] = kH.enc[0];
        h[9] = kH.enc[serial ? 1 : 0];
        for (int j = 10; j < 42; j++) h[j] = ok && own ? (uint8_t)byteAt(&r.bits[(size_t)blocks[k].head * NB], 24 + 8 * j) : withParity(' ');
        out.insert(out.end(), h, h + 42);
        used += own;
        if (!ok) continue;
        const auto& sh = shared[root(k)];
        for (int w = 1; w <= 24; w++) {
            int line = -1;
            if (auto it = blocks[k].row.find(w); it != blocks[k].row.end()) { line = it->second; used++; }
            else if (auto it2 = sh.find(w); it2 != sh.end() && it2->second >= 0) { line = it2->second; st.filled++; }
            if (line < 0 || text[line].empty()) continue;
            out.push_back(kH.enc[m | (w & 1) << 3]);
            out.push_back(kH.enc[w >> 1]);
            out.insert(out.end(), text[line].begin(), text[line].end());
        }
    }
    st.dropped = N - used;
    say(1.0, "Teletext, bent channel: done");
    return true;
}

void putLine(const VbiGeometry& g, const uint8_t* p, int n, float* o)
{
    for (int s = 0; s < n; s++) o[s] = g.fmt == 1 ? (p[2 * s] | (p[2 * s + 1] << 8)) / 256.0f : (float)p[s];
}

// what a Reader needs to know of the lines; false = not enough of a line for a packet
bool setUp(Reader& r, const VbiGeometry& g, const std::vector<int>& rows, int64_t frames)
{
    r.rows = (int)rows.size();
    r.row = rows;
    r.n = g.validSamples;
    r.N = (int)frames * r.rows;
    r.spb = g.lineSamples * g.lineRate / 6937500.0;
    if (r.n < r.spb * 340) return false;
    r.x.assign((size_t)r.N * r.n, 0.0f);
    return true;
}

} // namespace

bool nlConvincing(const NlStats& st)
{
    return st.pages >= 10 && 2 * st.numbered >= st.groups && (st.halvesTried < 5 || 3 * st.halvesAgree >= 2 * st.halvesTried);
}

std::vector<uint8_t> nlReadTeletext(const std::string& path, const VbiGeometry& g, int64_t frames, const std::vector<int>& rows,
                                    const std::vector<double>& starts, int threads,
                                    const std::function<void(double, const std::string&)>& progress,
                                    const std::function<void(const std::string&)>& note,
                                    const std::atomic<bool>* cancel, NlStats& st)
{
    std::vector<uint8_t> out;
    st = NlStats();
    VbiFile vf;
    std::string err;
    if (rows.empty() || rows.size() != starts.size() || !vf.open(path, err, g.format)) return out;
    const int R = (int)rows.size();
    frames = std::min({frames, vf.geom().frames, (int64_t)(kMaxLines / R)});
    if (frames < 100 || frames * R < 1500) return out;
    Reader r;
    r.pool.n = threads > 0 ? threads : std::max(1, (int)std::thread::hardware_concurrency() - 1);
    r.cancel = cancel;
    if (!setUp(r, g, rows, frames)) return out;
    std::vector<uint8_t> buf;
    for (int64_t f = 0; f < frames; f += 64) {
        int64_t got = vf.read(f, std::min<int64_t>(64, frames - f), buf);
        for (int64_t j = 0; j < got; j++)
            for (int k = 0; k < R; k++)
                putLine(g, buf.data() + (size_t)j * g.frameBytes() + (size_t)rows[k] * g.lineBytes, r.n, &r.x[((size_t)(f + j) * R + k) * r.n]);
        if (r.stop()) { st.cancelled = true; return out; }
    }
    st.frames = frames;
    std::vector<float> ac;
    std::vector<PageOut> pages;
    if (!learnChannel(r, starts, false, progress, note, st) || !findPages(r, ac, progress, {}, pages, st)) return out;
    for (auto& p : pages) out.insert(out.end(), p.packets.begin(), p.packets.end());
    return out;
}

// ---------------------------------------------------------------------------------------------------- live

struct NlLive::Impl {
    VbiGeometry g;
    Reader r;
    std::vector<float> ac;
    int64_t line0 = 0;                  // number of the first line kept, counted from the first one learnt from
    std::set<int64_t> given;            // first lines of the transmissions already given
    NlStats learnt;
};

NlLive::NlLive() : d(new Impl) {}
NlLive::~NlLive() = default;

static void addFrames(const VbiGeometry& g, const std::vector<int>& rows, const NlFrames& frames, int n, std::vector<float>& x, size_t at)
{
    for (auto& f : frames)
        for (int l : rows) {
            putLine(g, f->data() + (size_t)l * g.lineBytes, n, &x[at]);
            at += n;
        }
}

bool NlLive::learn(const VbiGeometry& g, const NlFrames& frames, const std::vector<int>& rows, const std::vector<double>& starts,
                   int threads, void (*threadStart)(), const std::atomic<bool>* cancel, NlStats& st)
{
    d.reset(new Impl);
    st = NlStats();
    if (rows.empty() || rows.size() != starts.size() || frames.size() < 100 || frames.size() * rows.size() < 1500) return false;
    d->g = g;
    Reader& r = d->r;
    r.pool = {std::max(1, threads), threadStart};
    r.cancel = cancel;
    if (!setUp(r, g, rows, (int64_t)frames.size())) return false;
    addFrames(g, rows, frames, r.n, r.x, 0);
    st.frames = (int64_t)frames.size();
    const bool ok = learnChannel(r, starts, true, {}, {}, st);
    if (ok) {
        r.learnRange();
        {
            const Model big = r.mo;
            const std::vector<float> w = r.wt;
            r.train(9, 4, 6, false);
            r.small = r.mo;
            r.mo = big;
            r.wt = w;
        }
        // the start of a row on the whole, as the lines settled on it
        for (int k = 0; k < r.rows; k++) {
            std::vector<double> v;
            for (int i = k; i < r.N; i += r.rows) if (r.bad[i] <= 4) v.push_back(r.at[i]);
            if (v.size() < 20) continue;
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            r.begin[k] = v[v.size() / 2];
        }
    }
    // the samples are needed no more: what comes next is read by the model
    std::vector<float>().swap(r.x);
    r.from = r.xFirst = r.N;
    d->learnt = st;
    return ok;
}

void NlLive::add(const NlFrames& frames, const std::atomic<bool>* cancel)
{
    Reader& r = d->r;
    if (frames.empty() || r.rows <= 0 || r.levels.empty()) return;
    r.cancel = cancel;
    const int most = kLiveFrames * r.rows, more = (int)frames.size() * r.rows;
    if (r.N + more > most) {
        const int k = std::min(r.N, (r.N + more - most + r.rows - 1) / r.rows * r.rows);
        r.dropFront(k);
        d->ac.erase(d->ac.begin(), d->ac.begin() + (ptrdiff_t)std::min(d->ac.size(), (size_t)k * 256));
        d->line0 += k;
        d->given.erase(d->given.begin(), d->given.lower_bound(d->line0));
    }
    r.from = r.xFirst = r.N;
    r.N += more;
    r.x.assign((size_t)more * r.n, 0.0f);
    addFrames(d->g, r.row, frames, r.n, r.x, 0);
    for (int i = r.from; i < r.N; i++) r.base.push_back(r.begin[i % r.rows]);
    r.at.insert(r.at.end(), r.base.begin() + r.from, r.base.end());
    r.sampleAll();
    r.levelsByRange();
    for (size_t k = (size_t)r.from * NB; k < r.y.size(); k++) r.y[k] = (float)(r.y[k] * r.rangeGain + r.rangeAdd);
    r.filter();
    auto trace = [&](const char* what) { if (getenv("NL_TRACE")) fprintf(stderr, "  %s: bad %.2f%%\n", what, badNow((int)frames.size())); };
    // timing and levels first, by the small model (ut1-1p1.vbi, new lines: 11.5% bad after two rounds of the large one
    // alone, 7.4% this way, in half the time); then the large one
    std::swap(r.mo, r.small);
    r.freeEvery = 1000000;
    for (int k = 0; k < 8; k++) {
        r.decode(true);
        r.refit(0, true, false);
        r.filter();
    }
    std::swap(r.mo, r.small);
    r.freeEvery = 1;
    r.decode(true);
    trace("long patterns");
    r.reseat();
    r.refit(0, true, false);
    r.filter();
    r.freeEvery = 4;
    r.decode(true);
    trace("and again");
    r.freeEvery = 1;
    std::vector<float>().swap(r.x);
}

std::vector<uint8_t> NlLive::take(bool all, const std::atomic<bool>* cancel, NlStats& st)
{
    std::vector<uint8_t> out;
    st = d->learnt;
    Reader& r = d->r;
    r.cancel = cancel;
    st.lines = r.N;
    st.frames = r.rows ? r.N / r.rows : 0;
    std::vector<PageOut> pages;
    auto fresh = [&](int first) { return !d->given.count(d->line0 + first); };
    if (r.N < 1500 || !findPages(r, d->ac, {}, fresh, pages, st)) return out;
    for (auto& p : pages) {
        if (!p.trusted || (!p.closed && !all) || !fresh(p.first)) continue;
        d->given.insert(d->line0 + p.first);
        out.insert(out.end(), p.packets.begin(), p.packets.end());
    }
    return out;
}

double NlLive::badNow(int frames) const
{
    const Reader& r = d->r;
    const int k = std::min<int>(r.N, frames * r.rows);
    double s = 0, m = 0;
    for (int i = r.N - k; i < r.N; i++) if (r.bad[i] >= 0) { s += r.bad[i]; m++; }
    return m ? 100 * s / 40 / m : 100;
}
