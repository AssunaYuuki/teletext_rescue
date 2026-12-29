#include "mlse.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace mlse {

namespace {

const double PH[NP] = {0.3, 0.5, 0.7};
const uint8_t kHam[16] = {0x15, 0x02, 0x49, 0x5E, 0x64, 0x73, 0x38, 0x2F,
                          0xD0, 0xC7, 0x8C, 0x9B, 0xA1, 0xB6, 0xFD, 0xEA};

double interp(double x, const float* y, int n)
{
    if (x < 0 || x > n - 1) return 0;
    int i = (int)x;
    if (i >= n - 1) return y[n - 1];
    double f = x - i;
    return y[i] * (1 - f) + y[i + 1] * f;
}

bool solve(std::vector<double> A, std::vector<double>& B, int n, int m)
{
    for (int c = 0; c < n; c++) {
        int p = c;
        double best = std::fabs(A[c * n + c]);
        for (int r = c + 1; r < n; r++)
            if (std::fabs(A[r * n + c]) > best) { best = std::fabs(A[r * n + c]); p = r; }
        if (best < 1e-300) return false;
        if (p != c) {
            for (int k = 0; k < n; k++) std::swap(A[c * n + k], A[p * n + k]);
            for (int k = 0; k < m; k++) std::swap(B[c * m + k], B[p * m + k]);
        }
        for (int r = 0; r < n; r++) {
            if (r == c) continue;
            double f = A[r * n + c] / A[c * n + c];
            if (f == 0) continue;
            for (int k = c; k < n; k++) A[r * n + k] -= f * A[c * n + k];
            for (int k = 0; k < m; k++) B[r * m + k] -= f * B[c * m + k];
        }
    }
    for (int r = 0; r < n; r++)
        for (int k = 0; k < m; k++) B[r * m + k] /= A[r * n + r];
    return true;
}

// regression row: neighbour bits (+-1, 0 outside the packet) and one
void designRow(const double* pm, int nbits, int i, int L, int R, double* out)
{
    int c = 0;
    for (int d = -L; d <= R; d++, c++) {
        int k = i + d;
        out[c] = (k >= 0 && k < nbits) ? pm[k] : 0.0;
    }
    out[c] = 1.0;
}

void sample(const float* y, int n, double off, double spb, int NT, double* Y)
{
    for (int i = 0; i < NT; i++)
        for (int p = 0; p < NP; p++) Y[i * NP + p] = interp(off + (i + PH[p]) * spb, y, n);
}

std::vector<double> offsets(double lo, double hi, double step)
{
    std::vector<double> v;
    int n = (int)std::ceil((hi + 1e-9 - lo) / step);
    for (int k = 0; k < n; k++) v.push_back(lo + k * step);
    return v;
}

} // namespace

struct Pre {
    int NT, NTAP, NS, L, R, K1;
    int NV;                      // NT and L places after the packet (zeros there): a late channel still tells its last bits
    std::vector<uint8_t> preb;
    std::vector<double> prepm;   // 24, +-1
    std::vector<double> PRE_X;   // 24 x K1
    std::vector<double> PRE_XP;  // (24-L-R) x K1
    std::vector<double> PRE_A;   // K1 x K1
    std::vector<int> km, kv;     // known bits per Viterbi step
};

static std::shared_ptr<Pre> makePre(const Model& m)
{
    auto p = std::make_shared<Pre>();
    p->NT = m.NT(); p->NV = p->NT + m.L; p->NTAP = m.NTAP(); p->NS = m.NS(); p->L = m.L; p->R = m.R; p->K1 = p->NTAP + 1;
    for (int i = 0; i < 24; i++) p->preb.push_back((m.pre[i / 8] >> (i % 8)) & 1);
    for (int i = 0; i < 24; i++) p->prepm.push_back(p->preb[i] * 2.0 - 1);
    p->PRE_X.resize(24 * p->K1);
    for (int i = 0; i < 24; i++) designRow(p->prepm.data(), 24, i, m.L, m.R, &p->PRE_X[i * p->K1]);
    int npi = 24 - m.L - m.R;
    p->PRE_XP.resize(npi * p->K1);
    for (int q = 0; q < npi; q++) designRow(p->prepm.data(), 24, m.L + q, m.L, m.R, &p->PRE_XP[q * p->K1]);
    p->PRE_A.assign(p->K1 * p->K1, 0);
    for (int q = 0; q < npi; q++)
        for (int a = 0; a < p->K1; a++)
            for (int b = 0; b < p->K1; b++) p->PRE_A[a * p->K1 + b] += p->PRE_XP[q * p->K1 + a] * p->PRE_XP[q * p->K1 + b];
    for (int a = 0; a < p->K1; a++) p->PRE_A[a * p->K1 + a] += 2.0;
    p->km.assign(p->NV, 0);
    p->kv.assign(p->NV, 0);
    for (int i = 0; i < p->NV; i++)
        for (int d = -m.L; d <= m.R; d++) {
            int k = i + d;
            if (k < 24 || k >= p->NT) {
                int bit = p->NTAP - 1 - (d + m.L);
                p->km[i] |= 1 << bit;
                if (k >= 0 && k < 24 && p->preb[k]) p->kv[i] |= 1 << bit;
            }
        }
    return p;
}

// least squares on rows [a, b); prior (NP x K1) pulls the fit with weight lam
static void fit(const Pre& P, const double* Y, const double* pm, int nbits, int a, int b, const std::vector<double>* prior,
                double lam, std::vector<double>& C)
{
    int K1 = P.K1;
    std::vector<double> A(K1 * K1, 0), B(K1 * NP, 0), x(K1);
    for (int q = a; q < b; q++) {
        designRow(pm, nbits, q, P.L, P.R, x.data());
        for (int i = 0; i < K1; i++) {
            if (x[i] == 0) continue;
            for (int j = 0; j < K1; j++) A[i * K1 + j] += x[i] * x[j];
            for (int p = 0; p < NP; p++) B[i * NP + p] += x[i] * Y[q * NP + p];
        }
    }
    if (prior && !prior->empty() && lam > 0) {
        for (int i = 0; i < K1; i++) A[i * K1 + i] += lam;
        for (int i = 0; i < K1; i++)
            for (int p = 0; p < NP; p++) B[i * NP + p] += lam * (*prior)[p * K1 + i];
    } else {
        double tr = 0;
        for (int i = 0; i < K1; i++) tr += A[i * K1 + i];
        for (int i = 0; i < K1; i++) A[i * K1 + i] += 1e-6 * (tr / K1 + 1e-30);
    }
    if (!solve(A, B, K1, NP)) std::fill(B.begin(), B.end(), 0.0);
    C.assign(NP * K1, 0);
    for (int i = 0; i < K1; i++)
        for (int p = 0; p < NP; p++) C[p * K1 + i] = B[i * NP + p];
}

// The pattern of read i, or -1 where it reaches out of the packet: nothing is corrected there.
static int bendPattern(const uint8_t* bits, int NT, int i)
{
    if (i < BEFORE || i >= NT - AFTER) return -1;
    int s = 0;
    for (int k = i - BEFORE; k <= i + AFTER; k++) s = s << 1 | (bits[k] & 1);
    return s;
}

static double viterbi(const Pre& P, const double* Y, const double* C, uint8_t* bits)
{
    const int NS = P.NS, NTAP = P.NTAP, K1 = P.K1, NT = P.NT, R = P.R;
    std::vector<float> pred((size_t)NS * NP);
    for (int s = 0; s < NS; s++)
        for (int p = 0; p < NP; p++) {
            double v = C[p * K1 + NTAP];
            for (int k = 0; k < NTAP; k++) v += (((s >> (NTAP - 1 - k)) & 1) ? 1.0 : -1.0) * C[p * K1 + k];
            pred[s * NP + p] = (float)v;
        }
    const int NW = (NS + 63) / 64;
    std::vector<float> met(NS), nm(NS), bm(NS);
    std::vector<uint64_t> back((size_t)NT * NW, 0);
    const int hs = NS >> 1;
    for (int i = 0; i < NT; i++) {
        float y0 = (float)Y[i * 3], y1 = (float)Y[i * 3 + 1], y2 = (float)Y[i * 3 + 2];
        int km = P.km[i], kv = P.kv[i];
        for (int s = 0; s < NS; s++) {
            if ((s & km) != kv) { bm[s] = 1e9f; continue; }
            const float* q = &pred[s * 3];
            float a = y0 - q[0], b = y1 - q[1], c = y2 - q[2];
            bm[s] = a * a + b * b + c * c;
        }
        if (i == 0) { met = bm; continue; }
        uint64_t* bw = &back[(size_t)i * NW];
        for (int s = 0; s < NS; s++) {
            float m0 = met[s >> 1], m1 = met[(s >> 1) | hs];
            bool ch = m1 < m0;
            nm[s] = (ch ? m1 : m0) + bm[s];
            if (ch) bw[s >> 6] |= 1ull << (s & 63);
        }
        met.swap(nm);
    }
    int s = 0;
    for (int q = 1; q < NS; q++)
        if (met[q] < met[s]) s = q;
    double best = met[s];
    std::vector<uint8_t> out(NT + R, 0);
    for (int i = NT - 1; i > 0; i--) {
        out[i + R] = s & 1;
        bool ch = (back[(size_t)i * NW + (s >> 6)] >> (s & 63)) & 1;
        s = (s >> 1) | (ch ? (1 << (NTAP - 1)) : 0);
    }
    for (int k = 0; k <= R; k++) out[k] = (s >> (R - k)) & 1;
    memcpy(bits, out.data(), NT);
    return best;
}

// Viterbi with a longer memory than its states: the T bits before those of the state are taken from the path that leads
// to it (decision feedback), so the ringing of worn tape is modelled at the cost of the short model. C has the taps of
// the wide model, oldest bit first.
static void viterbiTail(const Pre& P, int T, const double* Y, const double* C, const std::vector<float>& bend, uint8_t* bits)
{
    const int NS = P.NS, NTAP = P.NTAP, NT = P.NT, NV = P.NV, R = P.R, K = P.K1 + T, hs = NS >> 1, NH = 1 << T;
    std::vector<float> pred((size_t)NS * NP), tail((size_t)NH * NP), met(NS), nm(NS), left((size_t)NS * NP);
    for (int p = 0; p < NP; p++) {
        const double* c = C + p * K;
        for (int s = 0; s < NS; s++) {
            double v = c[K - 1];
            for (int k = 0; k < NTAP; k++) v += (((s >> (NTAP - 1 - k)) & 1) ? 1.0 : -1.0) * c[T + k];
            pred[s * NP + p] = (float)v;
        }
        for (int h = 0; h < NH; h++) {   // bit 0 of h: the newest of the T bits
            double v = 0;
            for (int k = 0; k < T; k++) v += (((h >> k) & 1) ? 1.0 : -1.0) * c[T - 1 - k];
            tail[h * NP + p] = (float)v;
        }
    }
    // the states with the correction for their pattern: its bits older than those of the state are the newest of the tail,
    // which has them all (T >= BEFORE - L); of bits later than the state knows the mean is taken
    const int older = std::max(0, BEFORE - P.L), late = std::max(0, AFTER - R), OM = (1 << older) - 1;
    std::vector<float> bent;
    if (!bend.empty() && older <= T) {
        bent.resize((size_t)NS * NP << older);
        for (int a = 0; a <= OM; a++)
            for (int s = 0; s < NS; s++)
                for (int p = 0; p < NP; p++) {
                    float mean = 0;
                    for (int b = 0; b < 1 << late; b++)
                        mean += bend[(((a << NTAP | s) << late | b) >> std::max(0, R - AFTER) & (BENDS - 1)) * NP + p];
                    bent[((size_t)a * NS + s) * NP + p] = pred[s * NP + p] + mean / (1 << late);
                }
    }
    std::vector<uint8_t> hist(NS, 0), nh(NS), past(NS), back((size_t)NV * NS, 0);
    for (int i = 0; i < NV; i++) {
        const int km = P.km[i], kv = P.kv[i];
        const double* y = Y + i * NP;
        const bool bending = !bent.empty() && i >= BEFORE && i < NT - AFTER;
        for (int q = 0; q < NS; q++) {   // what is left of the reads after the ringing of the path in state q
            past[q] = i ? (uint8_t)(((hist[q] << 1) | (q >> (NTAP - 1))) & (NH - 1)) : 0;
            for (int p = 0; p < NP; p++) left[q * NP + p] = (float)y[p] - tail[past[q] * NP + p];
        }
        for (int s = 0; s < NS; s++) {
            if ((s & km) != kv) { nm[s] = 1e9f; nh[s] = 0; continue; }
            const int q0 = s >> 1, q1 = q0 | hs;
            auto cost = [&](int q) {
                const float* w = bending ? &bent[((size_t)(past[q] & OM) * NS + s) * NP] : &pred[s * NP];
                const float* r = &left[q * NP];
                const float a = r[0] - w[0], b = r[1] - w[1], c = r[2] - w[2];
                return (i ? met[q] : 0.f) + (a * a + b * b + c * c);
            };
            const float m0 = cost(q0), m1 = i ? cost(q1) : 3e38f;
            const bool ch = m1 < m0;
            nm[s] = ch ? m1 : m0;
            nh[s] = past[ch ? q1 : q0];
            back[(size_t)i * NS + s] = ch;
        }
        met.swap(nm);
        hist.swap(nh);
    }
    int s = (int)(std::min_element(met.begin(), met.end()) - met.begin());
    std::vector<uint8_t> out(NV + R, 0);
    for (int i = NV - 1; i > 0; i--) {
        out[i + R] = s & 1;
        s = (s >> 1) | (back[(size_t)i * NS + s] ? hs : 0);
    }
    for (int k = 0; k <= R; k++) out[k] = (s >> (R - k)) & 1;
    memcpy(bits, out.data(), NT);
}

static void bytesLsb(const uint8_t* bits, int nbytes, uint8_t* out)
{
    for (int i = 0; i < nbytes; i++) {
        int v = 0;
        for (int k = 0; k < 8; k++) v |= (bits[i * 8 + k] & 1) << k;
        out[i] = (uint8_t)v;
    }
}

// bytes with a code are re-decided among valid values; other bits stay
static void refineBytes(const Pre& P, const Model& M, const double* Y, const double* C, const std::vector<float>& bend, uint8_t* bits)
{
    static std::vector<int> HAM, PAR, PAIR;
    static std::once_flag once;
    std::call_once(once, [] {
        for (int v = 0; v < 16; v++) HAM.push_back(kHam[v]);
        for (int v = 0; v < 256; v++)
            if (oddParity((uint8_t)v)) PAR.push_back(v);
        for (int x : HAM)
            for (int y : HAM) PAIR.push_back(x | (y << 8));
    });
    const int NT = P.NT, K1 = P.K1, L = P.L, R = P.R, NTAP = P.NTAP;
    std::vector<double> pm(NT);
    for (int i = 0; i < NT; i++) pm[i] = bits[i] * 2.0 - 1;
    std::vector<uint8_t> data(M.nbytes);
    bytesLsb(&bits[24], M.nbytes, data.data());
    std::vector<double> fixed;
    for (int b = 0; b < M.nbytes; b++) {
        int code = M.code(data.data(), b);
        if (!code) continue;
        // the two address bytes go together (16 x 16): an error in one drags the other
        bool two = b == 0 && code == 1 && M.nbytes > 1 && M.code(data.data(), 1) == 1;
        int nb = two ? 2 : 1, NB = 8 * nb;
        const std::vector<int>* cand = two ? &PAIR : code == 1 ? &HAM : &PAR;
        int b0 = 24 + b * 8, lo = std::max(0, b0 - R), hi = std::min(P.NV, b0 + NB + L);
        fixed.assign((hi - lo) * NP, 0);
        for (int i = lo; i < hi; i++)
            for (int p = 0; p < NP; p++) {
                double v = C[p * K1 + NTAP];
                for (int k = 0; k < NTAP; k++) {
                    int j = i - L + k;
                    if (j >= NT) v -= C[p * K1 + k];   // after the packet: zeros, as in the Viterbi
                    else if (j >= 0 && (j < b0 || j >= b0 + NB)) v += pm[j] * C[p * K1 + k];
                }
                fixed[(i - lo) * NP + p] = Y[i * NP + p] - v;
            }
        double best = 1e300;
        int bv = data[b] | (two ? data[1] << 8 : 0);
        std::vector<uint8_t> trial(bend.empty() ? 0 : NT);
        if (!bend.empty()) memcpy(trial.data(), bits, NT);
        for (int v : *cand) {
            double e = 0;
            if (!bend.empty()) for (int q = 0; q < NB; q++) trial[b0 + q] = (v >> q) & 1;
            for (int i = lo; i < hi && e < best; i++) {
                const int pat = bend.empty() ? -1 : bendPattern(trial.data(), NT, i);
                for (int p = 0; p < NP; p++) {
                    double d = fixed[(i - lo) * NP + p] - (pat >= 0 ? bend[pat * NP + p] : 0.f);
                    for (int q = 0; q < NB; q++) {
                        int k = b0 + q - i + L;
                        if (k >= 0 && k < NTAP) d -= (((v >> q) & 1) ? 1.0 : -1.0) * C[p * K1 + k];
                    }
                    e += d * d;
                }
            }
            if (e < best) { best = e; bv = v; }
        }
        for (int q = 0; q < nb; q++) data[b + q] = (uint8_t)(bv >> (8 * q));
        for (int q = 0; q < NB; q++) { bits[b0 + q] = (bv >> q) & 1; pm[b0 + q] = bits[b0 + q] * 2.0 - 1; }
        b += nb - 1;
    }
}

// The bits of a bendPattern that the bits m of a byte turn over, for a read from AFTER bits before the byte to BEFORE after it
struct Flips {
    uint16_t of[8 + BEFORE + AFTER][256];
    Flips()
    {
        for (int at = 0; at < 8 + BEFORE + AFTER; at++)
            for (int m = 0; m < 256; m++) {
                of[at][m] = 0;
                for (int k = 0; k <= BEFORE + AFTER; k++) {   // k = 0: the oldest of the pattern
                    const int q = at - AFTER - BEFORE + k;
                    if (q >= 0 && q < 8 && m >> q & 1) of[at][m] |= 1 << (BEFORE + AFTER - k);
                }
            }
    }
};

// Result::soft for the bits as decided: the cost of every other value of a byte, its neighbours as they are
static void softBytes(const Pre& P, const Model& M, const double* Y, const double* C, const std::vector<float>& bend, const uint8_t* bits,
                      std::vector<uint8_t>& out)
{
    const int NT = P.NT, K1 = P.K1, L = P.L, R = P.R, NTAP = P.NTAP;
    std::vector<double> pm(NT), res(P.NV * NP);
    for (int i = 0; i < NT; i++) pm[i] = bits[i] * 2.0 - 1;
    double var = 0;
    for (int i = 0; i < P.NV; i++) {
        const int pat = bend.empty() ? -1 : bendPattern(bits, NT, i);
        for (int p = 0; p < NP; p++) {
            double v = C[p * K1 + NTAP] + (pat >= 0 ? bend[pat * NP + p] : 0.f);
            for (int k = 0; k < NTAP; k++) {
                const int j = i - L + k;
                v += (j >= NT ? -1.0 : j >= 0 ? pm[j] : 0.0) * C[p * K1 + k];   // after the packet: zeros
            }
            const double d = res[i * NP + p] = Y[i * NP + p] - v;
            if (i >= L && i < NT - R) var += d * d;
        }
    }
    var = std::max(1e-9, var / ((NT - L - R) * NP));
    out.assign(M.nbytes - M.soft, 0);
    for (int b = M.soft; b < M.nbytes; b++) {
        const int b0 = 24 + b * 8, lo = std::max(0, b0 - R), hi = std::min(P.NV, b0 + 8 + L);
        // the cost of turning bits over is a sum over the bits and the pairs of them
        double one[8] = {}, two[8][8] = {}, cost[256];
        for (int i = lo; i < hi; i++)
            for (int p = 0; p < NP; p++) {
                double w[8];
                for (int q = 0; q < 8; q++) {
                    const int k = b0 + q - i + L;
                    w[q] = k >= 0 && k < NTAP ? 2 * pm[b0 + q] * C[p * K1 + k] : 0.0;
                }
                for (int q = 0; q < 8; q++) {
                    one[q] += 2 * res[i * NP + p] * w[q] + w[q] * w[q];
                    for (int r = 0; r < q; r++) two[q][r] += 2 * w[q] * w[r];
                }
            }
        cost[0] = 0;
        int ones = 0;
        for (int q = 0; q < 8; q++) {
            ones += bits[b0 + q];
            for (int m = 0; m < 1 << q; m++) {
                double c = cost[m] + one[q];
                for (int r = 0; r < q; r++)
                    if (m >> r & 1) c += two[q][r];
                cost[m | 1 << q] = c;
            }
        }
        if (!bend.empty()) {   // the reads near the byte have other corrections with its bits turned over: added for each value
            static const Flips flips;
            float more[256] = {};
            for (int i = std::max(lo, b0 - AFTER); i < std::min(hi, b0 + 8 + BEFORE); i++) {
                const int pat = bendPattern(bits, NT, i);
                if (pat < 0) continue;
                const uint16_t* flip = flips.of[i - b0 + AFTER];
                for (int p = 0; p < NP; p++) {
                    // moved: what is left of the read with the bits of m turned over and the old correction
                    float moved[256];
                    moved[0] = (float)res[i * NP + p];
                    for (int q = 0; q < 8; q++) {
                        const int k = b0 + q - i + L;
                        const float w = k >= 0 && k < NTAP ? (float)(2 * pm[b0 + q] * C[p * K1 + k]) : 0.f;
                        for (int m = 0; m < 1 << q; m++) moved[m | 1 << q] = moved[m] + w;
                    }
                    const float old = bend[pat * NP + p];
                    for (int m = 0; m < 256; m++) {
                        const float c = old - bend[(pat ^ flip[m]) * NP + p];
                        more[m] += c * (2 * moved[m] + c);
                    }
                }
            }
            for (int m = 0; m < 256; m++) cost[m] += more[m];
        }
        int take = 0, bit = 0;   // bits turned over: none, or one where the parity is wrong
        if (!(ones & 1)) {
            for (int q = 1; q < 8; q++)
                if (cost[1 << q] < cost[1 << bit]) bit = q;
            take = 1 << bit;
        }
        double next = 1e300;
        for (int m = 0; m < 256; m++)
            if (m != take && (__builtin_popcount(m) & 1) == (take != 0)) next = std::min(next, cost[m]);
        const double gap = (next - cost[take]) / var;
        out[b - M.soft] = (uint8_t)((int)std::clamp(gap / 2, 1.0, 31.0) << 3 | bit);
    }
}

static const std::vector<float> none;   // no correction: the narrow model

Engine::Shape Engine::makeShape(const Model& m)
{
    Shape s;
    s.pre = makePre(m);
    s.tail = m.tail;
    if (m.tail <= 0) return s;
    s.wide = std::make_shared<Pre>();   // only its sizes are used, by fit() and refineBytes()
    s.wide->NT = s.pre->NT; s.wide->NV = s.pre->NV; s.wide->L = s.pre->L + m.tail; s.wide->R = s.pre->R;
    s.wide->NTAP = s.pre->NTAP + m.tail; s.wide->K1 = s.pre->K1 + m.tail;
    return s;
}

Engine::Engine(const Model& m) : M(m)
{
    const Shape s = makeShape(m);
    pre_ = s.pre;
    wide_ = s.wide;
    for (const Span& a : m.again) {
        Model o = m;
        o.L = a.L; o.R = a.R; o.tail = a.tail;
        if (a.tail > 0 && a.L <= m.L) again_.push_back(makeShape(o));   // settle() has the reads of m.L places after the packet
    }
}

// wrong bits in the Hamming bytes at the start of the packet; a byte that cannot be put right counts much more
static int prefixDamage(const uint8_t* bits, int nbytes)
{
    int bad = 0;
    for (int b = 0; b < nbytes; b++) {
        uint8_t v;
        bytesLsb(&bits[24 + b * 8], 1, &v);
        bad += hamExact(v) >= 0 ? 0 : hamNear(v) ? 1 : 100;
    }
    return bad;
}

void Engine::tailPasses(const Shape& s, const double* Y, std::vector<uint8_t>& bits, std::vector<double>& C) const
{
    const int NT = s.pre->NT;
    std::vector<uint8_t> next(NT);
    std::vector<double> pm(NT), straight;
    auto fitWide = [&] {
        for (int i = 0; i < NT; i++) pm[i] = bits[i] * 2.0 - 1;
        if (!bend.empty()) {   // the channel is fitted to the reads without the correction
            straight.assign(Y, Y + NT * NP);
            for (int i = 0; i < NT; i++)
                if (const int pat = bendPattern(bits.data(), NT, i); pat >= 0)
                    for (int p = 0; p < NP; p++) straight[i * NP + p] -= bend[pat * NP + p];
        }
        fit(*s.wide, bend.empty() ? Y : straight.data(), pm.data(), NT, s.wide->L, NT - s.wide->R, nullptr, 0, C);
    };
    fitWide();
    for (int pass = 0; pass < 3; pass++) {
        viterbiTail(*s.pre, s.tail, Y, C.data(), bend, next.data());
        if (next == bits || prefixDamage(next.data(), M.prefix) > prefixDamage(bits.data(), M.prefix)) break;
        bits.swap(next);
        fitWide();
    }
}

// The bits as read with channel C -> the packet: the tail passes, the checks, the bytes with a code re-decided.
void Engine::settle(const float* y, int len, std::vector<uint8_t>& bits, const std::vector<double>& C, Result& r) const
{
    std::vector<double> CW, Yv(pre_->NV * NP);
    sample(y, len, r.off, M.spb, pre_->NV, Yv.data());
    if (wide_) even(Yv.data(), pre_->NV);
    const double* Y = Yv.data();
    const Pre* span = pre_.get();   // of the reading taken, and its channel
    if (wide_) {
        const std::vector<uint8_t> first = bits;
        tailPasses({pre_, wide_, M.tail}, Y, bits, CW);
        span = wide_.get();
        // Some tapes ring longer than the model reaches, or a path of the short model went wrong early: the bytes lost
        // to that are lost in every copy of the packet. Where the text has parity it shows it, and the packet is read
        // with other spans; a reading is taken only if fewer bytes fail and its address is no worse.
        if (parity && M.failed) {
            std::vector<uint8_t> data(M.nbytes);
            auto failed = [&](const std::vector<uint8_t>& b) { bytesLsb(&b[24], M.nbytes, data.data()); return M.failed(data.data()); };
            int bad = failed(bits);
            for (const Shape& s : again_) {
                if (!bad) break;
                std::vector<uint8_t> other = first;
                std::vector<double> CO;
                tailPasses(s, Y, other, CO);
                const int now = failed(other);
                if (now >= bad || prefixDamage(other.data(), M.prefix) > prefixDamage(bits.data(), M.prefix)) continue;
                bad = now;
                bits.swap(other);
                CW.swap(CO);
                span = s.wide.get();
            }
        }
    }
    const double* channel = wide_ ? CW.data() : C.data();
    r.data.resize(M.nbytes);
    bytesLsb(&bits[24], M.nbytes, r.data.data());
    r.good = M.good ? M.good(r.data.data()) : false;
    r.present = r.good || (M.present && M.present(r.data.data()));
    if (M.code) {   // after the checks: the constraint makes any address "valid"
        refineBytes(*span, M, Y, channel, wide_ ? bend : none, bits.data());
        bytesLsb(&bits[24], M.nbytes, r.data.data());
    }
    if (M.soft >= 0) softBytes(*span, M, Y, channel, wide_ ? bend : none, bits.data(), r.soft);
}

void Engine::measureBend(const float* y, int len, const Result& r, BendSums& to) const
{
    if (!wide_ || (int)r.data.size() != M.nbytes) return;
    const Pre& W = *wide_;
    const int NT = W.NT, np = BENDS;
    std::vector<uint8_t> bits(NT);
    std::vector<double> Y(NT * NP), S, pm(NT), C, x(W.K1);
    for (int i = 0; i < 24; i++) bits[i] = pre_->preb[i];
    for (int i = 24; i < NT; i++) bits[i] = (r.data[(i - 24) / 8] >> ((i - 24) % 8)) & 1;
    for (int i = 0; i < NT; i++) pm[i] = bits[i] * 2.0 - 1;
    sample(y, len, r.off, M.spb, NT, Y.data());
    even(Y.data(), NT);
    S = Y;
    if (!bend.empty())
        for (int i = 0; i < NT; i++)
            if (const int pat = bendPattern(bits.data(), NT, i); pat >= 0)
                for (int p = 0; p < NP; p++) S[i * NP + p] -= bend[pat * NP + p];
    fit(W, S.data(), pm.data(), NT, W.L, NT - W.R, nullptr, 0, C);
    if (to.sum.empty()) { to.sum.assign(np * NP, 0); to.times.assign(np, 0); }
    for (int i = std::max(W.L, BEFORE); i < NT - std::max(W.R, AFTER); i++) {
        designRow(pm.data(), NT, i, W.L, W.R, x.data());
        const int pat = bendPattern(bits.data(), NT, i);
        to.times[pat]++;
        double left[NP];
        for (int p = 0; p < NP; p++) {
            double d = Y[i * NP + p];
            for (int k = 0; k < W.K1; k++) d -= x[k] * C[p * W.K1 + k];
            to.sum[pat * NP + p] += d;
            to.all += d * d;
            left[p] = d - (bend.empty() ? 0.f : bend[pat * NP + p]);
        }
        for (int a = 0; a < NP; a++)
            for (int b = 0; b < NP; b++) to.noise[a][b] += left[a] * left[b];
    }
}

void Engine::even(double* Y, int bits) const
{
    if (white.empty()) return;
    for (int i = 0; i < bits; i++, Y += NP)
        for (int p = NP - 1; p >= 0; p--) {   // white is lower triangular: a read needs only those before it
            double v = 0;
            for (int q = 0; q <= p; q++) v += white[p * NP + q] * Y[q];
            Y[p] = v;
        }
}

void Engine::whiten(const BendSums& s)
{
    white.clear();
    double size = 0;
    for (int a = 0; a < NP; a++) size += s.noise[a][a] / NP;
    if (size <= 0) return;
    // the inverse of the Cholesky factor of the noise; a direction it hardly has is not to be trusted without limit
    double G[NP][NP] = {};
    for (int a = 0; a < NP; a++)
        for (int b = 0; b <= a; b++) {
            double v = s.noise[a][b] / size + (a == b ? .01 : 0);
            for (int k = 0; k < b; k++) v -= G[a][k] * G[b][k];
            if (a == b) { if (v <= 0) return; G[a][a] = std::sqrt(v); }
            else G[a][b] = v / G[b][b];
        }
    white.assign(NP * NP, 0);
    for (int c = 0; c < NP; c++)
        for (int a = c; a < NP; a++) {
            double v = a == c;
            for (int k = c; k < a; k++) v -= G[a][k] * white[k * NP + c];
            white[a * NP + c] = v / G[a][a];
        }
}

void Engine::start(const std::vector<double>& channel, int learned)
{
    prior = channel;
    n_ = learned;
}

std::vector<float> Engine::bendOf(const BendSums& s, double* share)
{
    std::vector<float> t(s.sum.size());
    double told = 0;
    for (size_t i = 0; i < t.size(); i++) {
        const double n = s.times[i / NP];
        t[i] = (float)(s.sum[i] / (n + 20));   // a pattern seldom met says little
        if (n > 0) told += s.sum[i] * s.sum[i] / n;
    }
    if (share) *share = s.all > 0 ? told / s.all : 0;
    return t;
}

void Engine::finish(const float* y, int len, Result& r) const
{
    const int NT = pre_->NT;
    std::vector<double> C, pm(NT);
    std::vector<uint8_t> bits(NT);
    for (int i = 0; i < 24; i++) bits[i] = pre_->preb[i];
    for (int i = 24; i < NT; i++) bits[i] = (r.data[(i - 24) / 8] >> ((i - 24) % 8)) & 1;
    if (!wide_ && (M.code || M.soft >= 0)) {
        std::vector<double> Y(NT * NP);
        sample(y, len, r.off, M.spb, NT, Y.data());
        for (int i = 0; i < NT; i++) pm[i] = bits[i] * 2.0 - 1;
        fit(*pre_, Y.data(), pm.data(), NT, M.L, NT - M.R, nullptr, 0, C);
    }
    settle(y, len, bits, C, r);
}

Result Engine::decodeLearn(const float* y, int len, double lo, double hi, double step)
{
    const Pre& P = *pre_;
    const int NT = P.NT, K1 = P.K1;
    std::vector<double> Y(NT * NP), C;
    std::vector<std::pair<double, double>> sc;
    for (double off : offsets(lo, hi, step)) {
        sample(y, len, off, M.spb, NT, Y.data());
        double r = 0;
        if (prior.empty()) {
            fit(P, Y.data(), P.prepm.data(), 24, M.L, 24 - M.R, nullptr, 0, C);
            for (int i = M.L; i < 24 - M.R; i++)
                for (int p = 0; p < NP; p++) {
                    double v = 0;
                    for (int k = 0; k < K1; k++) v += P.PRE_X[i * K1 + k] * C[p * K1 + k];
                    double d = Y[i * NP + p] - v;
                    r += d * d;
                }
        } else
            for (int i = 0; i < 24; i++)
                for (int p = 0; p < NP; p++) {
                    double v = 0;
                    for (int k = 0; k < K1; k++) v += P.PRE_X[i * K1 + k] * prior[p * K1 + k];
                    double d = Y[i * NP + p] - v;
                    r += d * d;
                }
        sc.push_back({r, off});
    }
    std::sort(sc.begin(), sc.end());
    double best = 1e300, boff = 0;
    std::vector<uint8_t> bbits(NT), bits(NT), last;
    std::vector<double> bC, pm(NT);
    for (int t = 0; t < std::min<int>(M.ntop, (int)sc.size()); t++) {
        double off = sc[t].second;
        sample(y, len, off, M.spb, NT, Y.data());
        fit(P, Y.data(), P.prepm.data(), 24, M.L, 24 - M.R, &prior, 2.0, C);
        double met = viterbi(P, Y.data(), C.data(), bits.data());
        for (int r = 0; r < M.refits; r++) {
            for (int i = 0; i < NT; i++) pm[i] = bits[i] * 2.0 - 1;
            fit(P, Y.data(), pm.data(), NT, M.L, NT - M.R, nullptr, 0, C);
            last = bits;
            met = viterbi(P, Y.data(), C.data(), bits.data());
            if (bits == last) break;   // the next fit would be the same
        }
        if (met < best) { best = met; boff = off; bbits = bits; bC = C; }
    }
    Result res;
    res.data.resize(M.nbytes);
    bytesLsb(&bbits[24], M.nbytes, res.data.data());
    res.off = boff;
    res.met = best / NT;
    res.good = M.good ? M.good(res.data.data()) : false;
    res.present = res.good || (M.present && M.present(res.data.data()));
    res.C = bC;
    learn(res);
    if (M.code && !bC.empty()) { // after the check: the constraint makes any address "valid"
        Y.resize(P.NV * NP);
        sample(y, len, boff, M.spb, P.NV, Y.data());
        refineBytes(P, M, Y.data(), bC.data(), none, bbits.data());
        bytesLsb(&bbits[24], M.nbytes, res.data.data());
    }
    return res;
}

Result Engine::decode(const float* y, int len, double lo, double hi, double step) const
{
    const Pre& P = *pre_;
    const int NT = P.NT, K1 = P.K1;
    Result res;
    if (prior.empty()) return res;
    // 1) start offsets scored by the preamble against the prior
    double Pp[24 * NP];
    for (int i = 0; i < 24; i++)
        for (int q = 0; q < NP; q++) {
            double v = 0;
            for (int k = 0; k < K1; k++) v += P.PRE_X[i * K1 + k] * prior[q * K1 + k];
            Pp[i * NP + q] = v;
        }
    std::vector<std::pair<double, double>> sc;
    for (double off : offsets(lo, hi, step)) {
        double s = 0;
        for (int i = 0; i < 24; i++)
            for (int ph = 0; ph < NP; ph++) {
                double d = interp(off + (i + PH[ph]) * M.spb, y, len) - Pp[i * NP + ph];
                s += d * d;
            }
        sc.push_back({s, off});
    }
    std::stable_sort(sc.begin(), sc.end(), [](auto& a, auto& b) { return a.first < b.first; });
    if (sc.empty()) return res;                      // no start offset to try: sc[0] and bbits stay empty
    const int KT = std::max(1, std::min<int>(M.ntop, (int)sc.size()));
    double best = 1e300;
    std::vector<double> Y(NT * NP), C, bC, pm(NT);
    std::vector<uint8_t> bits(NT), bbits, last;
    for (int c = 0; c < KT; c++) {
        double off = sc[c].second;
        sample(y, len, off, M.spb, NT, Y.data());
        // 2) model from the preamble, pulled to the prior
        std::vector<double> B(K1 * NP, 0);
        int npi = 24 - M.L - M.R;
        for (int qi = 0; qi < npi; qi++)
            for (int k = 0; k < K1; k++)
                for (int ph = 0; ph < NP; ph++) B[k * NP + ph] += P.PRE_XP[qi * K1 + k] * Y[(M.L + qi) * NP + ph];
        for (int k = 0; k < K1; k++)
            for (int ph = 0; ph < NP; ph++) B[k * NP + ph] += 2.0 * prior[ph * K1 + k];
        solve(P.PRE_A, B, K1, NP);
        C.assign(NP * K1, 0);
        for (int k = 0; k < K1; k++)
            for (int ph = 0; ph < NP; ph++) C[ph * K1 + k] = B[k * NP + ph];
        double met = viterbi(P, Y.data(), C.data(), bits.data());
        // 3) model from the whole packet, Viterbi again
        for (int r = 0; r < std::max(1, M.refits); r++) {
            for (int i = 0; i < NT; i++) pm[i] = bits[i] * 2.0 - 1;
            fit(P, Y.data(), pm.data(), NT, M.L, NT - M.R, nullptr, 0, C);
            last = bits;
            met = viterbi(P, Y.data(), C.data(), bits.data());
            if (bits == last) break;   // the next fit would be the same
        }
        if (met < best) { best = met; res.off = off; bbits = bits; bC = C; }
    }
    res.met = best / NT;
    res.C = bC;
    settle(y, len, bbits, bC, res);
    return res;
}

void Engine::learn(const Result& r)
{
    if (!r.good || r.C.empty()) return;
    n_++;
    double w = 1.0 / std::min(n_, 200);
    if (prior.empty()) prior = r.C;
    else
        for (size_t i = 0; i < prior.size(); i++) prior[i] = (1 - w) * prior[i] + w * r.C[i];
}

void normalize(const float* in, int n, float* out)
{
    double s = 0, s2 = 0;
    for (int i = 0; i < n; i++) { s += in[i]; s2 += (double)in[i] * in[i]; }
    double m = n ? s / n : 0, sd = n ? std::sqrt(std::max(0.0, s2 / n - m * m)) : 1;
    if (sd <= 1e-6) sd = 1;
    for (int i = 0; i < n; i++) out[i] = (float)((in[i] - m) / sd);
}

int hamExact(uint8_t b)
{
    for (int i = 0; i < 16; i++)
        if (kHam[i] == b) return i;
    return -1;
}

bool hamNear(uint8_t b)
{
    for (int i = 0; i < 16; i++)
        if (__builtin_popcount(kHam[i] ^ b) <= 1) return true;
    return false;
}

bool oddParity(uint8_t b) { return __builtin_popcount(b) & 1; }

int wstCode(const uint8_t* p, int i)
{
    if (i < 2) return 1;
    int a = hamExact(p[0]), b = hamExact(p[1]);
    if (a < 0 || b < 0) return 0;
    int row = (a >> 3) | (b << 1);
    if (row == 0) return i < 10 ? 1 : 2;
    if (row <= 25) return 2;
    if (row == 27) return i < 40 ? 1 : 0;
    if (row >= 26 && row <= 29) return i == 2 ? 1 : 0;
    return 0;
}

} // namespace mlse
