#include "decode_vbi.h"
#include "opencl.h"
#include "pagebuild.h"
#include "teletext.h"
#include <chrono>
#include <atomic>
#include <mutex>

float line_std(const u8 *y, int n) {
    double s = 0, s2 = 0;
    for (int i = 0; i < n; i++) { s += y[i]; s2 += (double)y[i] * y[i]; }
    double m = s / n; return (float)sqrt(std::max(0.0, s2 / n - m * m));
}
// Almost-empty WST rows (e.g. background-only, all spaces 0x20, or a few characters) have mostly 0-bits in the
// 40-byte payload, so their full-line std can drop below 20 (often 14-19) even on clean captures. The 24-bit
// clock run-in + framing code (55 55 27) and MRAG still swing 50/50 regardless of payload content.
// Plain white lines (e.g. TVN / Canal+ Polska VBI) have high full-line std (~28) solely from the blanking edges
// while their interior [mid_a..mid_b] is completely flat (std ~2, 1-bit lag diff ~2); reject those first.
static bool has_wst_signal(const u8 *y, int n, double win_lo = -1, double win_hi = -1) {
    int mid_a = (win_hi >= 0) ? std::clamp((int)(win_hi + 26.0 * tpl::SPB), 240, n - 1) : std::min(260, n);
    int mid_b = (win_lo >= 0) ? std::clamp((int)(win_lo + 340.0 * tpl::SPB), mid_a, std::max(mid_a, n - 120))
                              : std::max(mid_a, std::min(n - 180, 1860));
    if (mid_b - mid_a >= 256) {
        if (line_std(y + mid_a, mid_b - mid_a) < 6.0f) return false;
        double hf = 0;
        const int lag = 5; // ~1 WST bit at 35.47 MHz
        for (int i = mid_a; i + lag < mid_b; i++) hf += abs((int)y[i + lag] - (int)y[i]);
        if (hf / (mid_b - mid_a - lag) < 3.0) return false;
    }
    if (line_std(y, n) > 20.0f) return true;
    if (win_lo >= 0 && win_hi >= win_lo) {
        int a = std::clamp((int)win_lo, 0, n);
        int b = std::clamp((int)(win_hi + 40.0 * tpl::SPB), a, n);
        if (b - a >= 32 && line_std(y + a, b - a) > 8.0f) return true;
    }
    return n > 200 && line_std(y + 100, std::min(1800, n - 100)) > 10.0f;
}

int wst_par_bad(const u8 *p) { int n = 0; for (int k = 2; k < 42; k++) n += !odd_parity(p[k]); return n; }
// Bytes 2-9 of a page header (number, subcode, flags) are Hamming 8/4, and every codeword is of odd parity: two wrong
// bits keep the parity right. n-tv 1998 (capture_2026-11-28_232625): the templates read the tens 73 as 75 after C7 in
// every header of pages 259, 359 ... - such a header was taken as read well and those pages were lost
static int wst_hdr_bad(const u8 *p) {
    int a = ham::fix[p[0]], b = ham::fix[p[1]], n = 0;
    if (a < 0 || b < 0 || ((a >> 3) | (b << 1)) != 0) return 0;
    for (int k = 2; k < 10; k++) n += ham::fix[p[k]] < 0;
    return n;
}
bool wst_confident(const u8 *p) { return ham::dec[p[0]] >= 0 && ham::dec[p[1]] >= 0 && wst_par_bad(p) <= 1 && !wst_hdr_bad(p); }
static int ham_fix_ok(u8 x) { return ham::fix[x] >= 0; }
static int score(const u8 *p) { return wst_par_bad(p) + 10 * wst_hdr_bad(p) + 20 * (!ham_fix_ok(p[0]) + !ham_fix_ok(p[1])); }

MlseModel wst_mlse_model() {
    MlseModel m;
    m.spb = 35.46895 / 6.9375; m.pre[0] = 0x55; m.pre[1] = 0x55; m.pre[2] = 0x27; m.nbytes = 42;
    m.L = 3; m.R = 3; m.ntop = 3; m.refits = 2;
    m.good = [](const u8 *p) { return wst_confident(p); };
    return m;
}

VbiReader::VbiReader(const std::string &path, int lpf_, bool use_gpu, Progress &pr_)
    : mf(path), lpf(lpf_), pr(pr_), dec(tpl::base_templates()) {
    N = (int)(mf.size() / ((uint64_t)lpf * 2048));
    if (use_gpu && gpu::available()) {
        try { gpu.reset(new tpl::GpuDecoder(dec.templates())); pr.log("decoding on the GPU: " + gpu->name()); }
        catch (std::exception &e) { pr.log(std::string("GPU unavailable (") + e.what() + ") \xE2\x80\x94 decoding on the CPU"); }
    }
}
VbiReader::~VbiReader() {}

void VbiReader::set_templates(const tpl::Templates &T) { dec.set_templates(T); if (gpu) gpu->set_templates(T); }
void VbiReader::reset_templates() { set_templates(tpl::base_templates()); fallback = false; warm.clear(); }

std::vector<std::pair<int, int>> VbiReader::sample(int n_frames, int n_lines, unsigned seed) {
    std::mt19937 rng(seed);
    std::vector<int> fs(N); for (int i = 0; i < N; i++) fs[i] = i;
    std::shuffle(fs.begin(), fs.end(), rng);
    fs.resize(std::min(N, n_frames)); std::sort(fs.begin(), fs.end());
    std::vector<std::pair<int, int>> cand;
    for (int f : fs) for (int l = 0; l < lpf; l++) if (use_line(l) && has_wst_signal(line(f, l), 2048)) cand.push_back({f, l});
    std::shuffle(cand.begin(), cand.end(), rng);
    if ((int)cand.size() > n_lines) cand.resize(n_lines);
    return cand;
}

std::vector<LineRes> VbiReader::tpl_lines(const std::vector<std::pair<int, int>> &sel) {
    std::vector<LineRes> out(sel.size());
    if (gpu) {
        for (size_t a = 0; a < sel.size(); a += 20000) {
            size_t n = std::min<size_t>(20000, sel.size() - a);
            std::vector<float> L(n * 2048);
            for (size_t i = 0; i < n; i++) { const u8 *y = line(sel[a + i].first, sel[a + i].second); for (int k = 0; k < 2048; k++) L[i * 2048 + k] = y[k]; }
            auto r = gpu->decode(L, n, win_lo, win_hi);
            for (size_t i = 0; i < n; i++) out[a + i] = {sel[a + i].first, sel[a + i].second, r[i].data, r[i].off, true};
            pr.progress(a + n, sel.size());
        }
        return out;
    }
    std::atomic<size_t> done{0};
    parallel_for(sel.size(), [&](size_t i) {
        auto y = tpl::norm(line(sel[i].first, sel[i].second), 2048);
        auto r = dec.decode_fast(y, win_lo, win_hi);
        out[i] = {sel[i].first, sel[i].second, r.data, r.off, true};
        size_t d = ++done;
        if (d % 200 == 0) pr.progress(d, sel.size());
    }, &pr, 8);
    return out;
}

std::vector<LineRes> VbiReader::mlse_lines(const std::vector<std::pair<int, int>> &sel, double lo, double hi) {
    std::vector<LineRes> out(sel.size());
    MlseModel m = wst_mlse_model();
    if (gpu && sel.size() > 1500) {
        // много строк: модель канала копится на первых строках (процессор), остальное — пачками на видеокарте
        MlseDecoder D(m);
        std::vector<float> y(2048);
        for (size_t i = 0; i < warm.size() && D.n <= 150; i++) {
            const u8 *src = line(warm[i].first, warm[i].second);
            for (int k = 0; k < 2048; k++) y[k] = src[k];
            D.decode(y.data(), 2048, lo, hi, 0.5);
        }
        size_t w = 0;
        for (; w < sel.size() && w < 300 && D.n <= 150; w++) {
            const u8 *src = line(sel[w].first, sel[w].second);
            for (int k = 0; k < 2048; k++) y[k] = src[k];
            auto r = D.decode(y.data(), 2048, lo, hi, 0.5);
            out[w] = {sel[w].first, sel[w].second, {}, r.off, true};
            memcpy(out[w].b.data(), r.data.data(), 42);
        }
        if (D.n >= 30) {
            MlseBatch bd(m, D.prior, D.n, true, pr);
            if (bd.on_gpu()) {
                std::vector<float> buf;
                for (size_t a = w; a < sel.size(); a += bd.batch()) {
                    size_t n = std::min(bd.batch(), sel.size() - a);
                    buf.resize(n * 2048);
                    std::vector<const float *> rp(n);
                    for (size_t i = 0; i < n; i++) { const u8 *src = line(sel[a + i].first, sel[a + i].second); for (int k = 0; k < 2048; k++) buf[i * 2048 + k] = src[k]; rp[i] = &buf[i * 2048]; }
                    auto res = bd.decode(rp, 2048, lo, hi, nullptr, 0.5);
                    for (size_t i = 0; i < n; i++) { out[a + i] = {sel[a + i].first, sel[a + i].second, {}, res[i].off, true}; memcpy(out[a + i].b.data(), res[i].data.data(), 42); }
                    pr.progress(a + n, sel.size(), "MLSE decoder (GPU)");
                }
                return out;
            }
        }
    }
    size_t nch = (sel.size() + 39) / 40;
    std::atomic<size_t> done{0};
    parallel_for(nch, [&](size_t c) {
        MlseDecoder D(m);
        std::vector<float> y(2048);
        for (size_t i = c * 40; i < std::min(sel.size(), c * 40 + 40); i++) {
            const u8 *src = line(sel[i].first, sel[i].second);
            for (int k = 0; k < 2048; k++) y[k] = src[k];
            auto r = D.decode(y.data(), 2048, lo, hi, 0.5);
            LineRes lr{sel[i].first, sel[i].second, {}, r.off, true};
            memcpy(lr.b.data(), r.data.data(), 42);
            out[i] = lr;
        }
        size_t d = done += 40;
        pr.progress(std::min(d, sel.size()), sel.size(), "MLSE decoder");
    }, &pr);
    return out;
}

int VbiReader::train(const std::vector<LineRes> &res) {
    std::vector<std::tuple<std::vector<float>, double, std::vector<u8>>> S;
    for (auto &r : res)
        if (wst_confident(r.b.data())) S.emplace_back(tpl::norm(line(r.f, r.l), 2048), r.off, bits_lsb(r.b.data(), 42));
    // 300 строк — обычный запас; на слабой записи учимся и на меньшем числе, иначе шаблоны не обновятся вовсе
    if (S.size() >= 40) set_templates(tpl::train_zoned(S));   // слабая запись: учимся и на десятках строк
    return (int)S.size();
}

// вступление + код кадра 0x27, размытые гауссом; среднее 0, норма 1
static std::vector<double> cri_template(double spb, double &lead_off, double blur = 0.4, int lead = 1) {
    std::vector<int> bits;
    for (int b : {0x55, 0x55, 0x27}) for (int i = 0; i < 8; i++) bits.push_back((b >> i) & 1);
    int n = (int)ceil((lead + bits.size()) * spb);
    std::vector<double> v(n, -0.5);
    int prev = 0;
    for (size_t i = 0; i < bits.size(); i++) {
        if (bits[i] != prev)
            for (int x = 0; x < n; x++) v[x] += (bits[i] ? 1 : -1) * 0.5 * (1 + erf((x - (lead + (double)i) * spb) / (blur * spb * sqrt(2.0))));
        prev = bits[i];
    }
    double m = 0; for (double x : v) m += x; m /= n;
    double s = 0; for (auto &x : v) { x -= m; s += x * x; }
    s = sqrt(s); for (auto &x : v) x /= s;
    lead_off = lead * spb;
    return v;
}
static std::pair<double, int> cri_peak(const u8 *y, const std::vector<double> &t, int hi = 700) {
    int n = (int)t.size(); double best = -1e18; int bi = 0;
    for (int i = 0; i + n <= hi; i++) {
        double c = 0, s = 0, s2 = 0;
        for (int k = 0; k < n; k++) { c += y[i + k] * t[k]; s += y[i + k]; s2 += (double)y[i + k] * y[i + k]; }
        double sd = sqrt(std::max(s2 - s * s / n, 1e-9));
        double r = c / sd;
        if (r > best) { best = r; bi = i; }
    }
    return {best, bi};
}

double VbiReader::calibrate(const std::vector<std::pair<int, int>> &cand) {
    double lead; auto t = cri_template(tpl::SPB, lead);
    std::vector<double> pos;
    size_t n = std::min<size_t>(cand.size(), 1500);
    std::mutex mu;
    parallel_for(n, [&](size_t i) {
        auto r = cri_peak(line(cand[i].first, cand[i].second), t);
        if (r.first >= 0.5) { std::lock_guard<std::mutex> lk(mu); pos.push_back(r.second + lead); }
    });
    if (pos.size() < 30) return -1;
    int mx = 0; for (double p : pos) mx = std::max(mx, (int)lround(p));
    std::vector<int> h(mx + 1, 0); for (double p : pos) h[lround(p)]++;
    int best = 0, m = 0;
    for (int i = 0; i <= mx; i++) { int s = 0; for (int k = i - 4; k <= i + 4; k++) if (k >= 0 && k <= mx) s += h[k]; if (s > best) { best = s; m = i; } }
    std::vector<double> near;
    for (double p : pos) if (fabs(p - m) <= 8) near.push_back(p);
    if (near.size() < 30) return -1;
    double med = median(near);
    std::vector<double> dev; for (double p : near) dev.push_back(fabs(p - med));
    pr.log(fmt("run-in found on %zu of %zu sampled lines, offset %.1f samples (spread %.1f)", pos.size(), n, med, median(dev) * 1.4826));
    return med;
}

double VbiReader::prepare(const std::vector<std::pair<int, int>> &cand, bool train_, bool mlse_seed) {
    auto rate = [](const std::vector<LineRes> &r) { size_t k = 0; for (auto &x : r) k += wst_confident(x.b.data()); return (double)k / std::max<size_t>(1, r.size()); };
    pr.step("calibrating the offset from the run-in");
    double off = calibrate(cand);
    if (off >= 0) { win_lo = off - 6; win_hi = off + 6; }
    pr.step("checking with the base templates");
    double r0 = rate(tpl_lines(cand));
    pr.log(fmt("base templates: %.0f%% of sampled lines read confidently", r0 * 100));
    double rm = -1;
    if (r0 < 0.3) {
        pr.step("unfamiliar recording: calibrating with the MLSE decoder");
        std::vector<std::pair<int, int>> sub(cand.begin(), cand.begin() + std::min<size_t>(1200, cand.size()));
        auto m = mlse_lines(sub, 90.0, 135.0);
        std::vector<LineRes> ok;
        for (auto &x : m) if (wst_confident(x.b.data())) ok.push_back(x);
        rm = (double)ok.size() / std::max<size_t>(1, m.size());
        pr.log(fmt("MLSE decoder without training: %.0f%% of sampled lines read confidently", rm * 100));
        if (ok.size() >= 100 && mlse_seed) {
            warm.clear(); for (auto &x : ok) warm.push_back({x.f, x.l});
            std::vector<double> offs; for (auto &x : ok) offs.push_back(x.off);
            double med = median(offs);
            win_lo = med - 6; win_hi = med + 6;
            pr.log(fmt("packet start offset: %.1f samples (search window %.0f\xE2\x80\x93%.0f)", med, win_lo, win_hi));
            std::vector<LineRes> refined(ok.size());
            parallel_for(ok.size(), [&](size_t i) {
                auto &x = ok[i];
                auto y = tpl::norm(line(x.f, x.l), 2048);
                std::vector<u8> bits = bits_lsb((const u8 *)"\x55\x55\x27", 3);
                auto d = bits_lsb(x.b.data(), 42); bits.insert(bits.end(), d.begin(), d.end());
                double o = tpl::best_offset(y, bits, x.off - 3, x.off + 3, 1.0);
                o = tpl::best_offset(y, bits, o - 1, o + 1, 0.25);
                refined[i] = x; refined[i].off = o;
            }, &pr);
            train(refined);
        } else if (r0 < 0.03) return -1;
    }
    double rt = r0;
    if (train_) {
        auto res = tpl_lines(cand); rt = rate(res);
        // on a weak recording the share read climbs slowly and dips on the way (Партнер-Телетекст 1999: 28, 25,
        // 26, 28, 33 ... 65%): the passes go on until four in a row bring nothing, the best templates are kept
        tpl::Templates bestT = dec.templates(); double bestR = rt; int still = 0;
        for (int it = 1; it < 48; it++) {
            pr.step(fmt("adapting templates to the recording, pass %d", it));
            if (train(res) < 40) { pr.log("too few confident lines \xE2\x80\x94 templates are left unchanged"); break; }
            res = tpl_lines(cand); rt = rate(res);
            pr.log(fmt("%.0f%% of sampled lines read confidently", rt * 100));
            if (rt > bestR + 0.005) { bestR = rt; bestT = dec.templates(); still = 0; }
            else if (++still >= 4) break;
        }
        if (bestR > rt) { set_templates(bestT); rt = bestR; pr.log(fmt("the best templates are kept: %.0f%%", rt * 100)); }
    }
    if (rm >= 0.03) {
        fallback = true;
        pr.log(fmt("on this recording the MLSE decoder is better (%.0f%% vs %.0f%%): it will read the lines the templates could not", rm * 100, rt * 100));
    }
    rate_tpl = rt; rate_mlse = rm;
    double best = std::max(rt, rm);
    return best >= 0.03 ? best : -1;
}


// Быстрое чтение строки по порогу: захват по вступлению 55 55, порог — посередине между его уровнями,
// код кадра 27, 42 байта по центрам битов. Принимается, только если пакет целиком безупречен:
// адрес и служебные байты — точные кодовые слова Хэмминга, все остальные байты — с нечётной чётностью.
// Такие строки не нужно читать тяжёлым декодером; остальные идут в него как раньше.
static std::atomic<long> FR[8];
static bool fast_read(const u8 *y, int n, double lo, double hi, std::array<u8, 42> &out) {
    const double spb = tpl::SPB;
    auto at = [&](double x) {
        if (x < 0 || x >= n - 1) return 0.0;
        int i = (int)x; double f = x - i; return y[i] * (1 - f) + y[i + 1] * f;
    };
    // порог — средний уровень области данных (в пакете единиц и нулей примерно поровну); вступление для уровней
    // не годится: это самая высокая частота сигнала, и тракт записи её ослабляет сильнее всего
    int a = std::max(0, (int)(lo + 16 * spb)), b = std::min(n - 1, (int)(hi + 360 * spb));
    if (b - a < 200) return false;
    double sum = 0, mn = 255, mx = 0;
    int hist[256] = {0};
    for (int i = a; i < b; i++) { sum += y[i]; mn = std::min(mn, (double)y[i]); mx = std::max(mx, (double)y[i]); hist[y[i]]++; }
    if (mx - mn < 40) { FR[0]++; return false; }
    const double th_mean = sum / (b - a);
    // On almost-empty (all spaces / background-only) or dense-graphics rows, the mean is skewed away from the
    // 0/1 midpoint; also try the 5th/95th-percentile midpoint when the mean fails.
    int cnt = b - a, p5 = (int)mn, p95 = (int)mx, acc = 0;
    for (int v = 0; v < 256; v++) { acc += hist[v]; if (acc * 20 >= cnt) { p5 = v; break; } }
    acc = 0;
    for (int v = 255; v >= 0; v--) { acc += hist[v]; if (acc * 20 >= cnt) { p95 = v; break; } }
    const double th_mid = 0.5 * (p5 + p95);
    const double ths[2] = {th_mean, th_mid};
    const int nths = (p95 - p5 >= 35 && fabs(th_mid - th_mean) > 3.0) ? 2 : 1;
    bool framed = false;
    for (int ti = 0; ti < nths; ti++) {
        const double th = ths[ti];
        for (double t = std::max(0.0, lo - 2); t <= hi + 2; t += 0.25) {
            int fc = 0;
            for (int k = 0; k < 8; k++) fc |= (at(t + (16 + k + 0.5) * spb) > th) << k;
            if (fc != 0x27) continue;
            framed = true;
            for (int bb = 0; bb < 42; bb++) {
                int v = 0;
                for (int k = 0; k < 8; k++) v |= (at(t + (24 + bb * 8 + k + 0.5) * spb) > th) << k;
                out[bb] = (u8)v;
                if (bb == 1 && (ham::dec[out[0]] < 0 || ham::dec[out[1]] < 0)) break;
            }
            int ad = ham::dec[out[0]], c = ham::dec[out[1]];
            if (ad < 0 || c < 0) { FR[3]++; continue; }
            int row = (ad >> 3) | (c << 1);
            bool good = true;
            if (row == 0) {
                for (int k = 2; k < 10 && good; k++) good = ham::dec[out[k]] >= 0;
                for (int k = 10; k < 42 && good; k++) good = odd_parity(out[k]);
            } else if (row <= 25) {
                for (int k = 2; k < 42 && good; k++) good = odd_parity(out[k]);
            } else good = false;                             // служебные пакеты 26–31 — тяжёлому декодеру
            if (good) return true;
            FR[row == 0 ? 4 : 5]++;
        }
    }
    if (!framed) FR[2]++;
    return false;
}

static bool fast_read_8bit(const u8 *y, int n, double lo, double hi, std::array<u8, 42> &out) {
    static const int kRun[24] = {1,0,1,0,1,0,1,0, 1,0,1,0,1,0,1,0, 1,1,1,0,0,1,0,0};
    const double spb = tpl::SPB;
    auto at = [&](double x) {
        if (x < 0 || x >= n - 1) return 0.0;
        int i = (int)x; double f = x - i; return y[i] * (1 - f) + y[i + 1] * f;
    };
    int a0 = std::max(0, (int)(lo - 6)), b0 = std::min(n - 1, (int)(hi + 360 * spb));
    if (b0 - a0 < 200) return false;
    // Use 5th/95th percentile over the packet window so all-zero or all-FF 8-bit data rows keep a true 50% threshold
    int hist[256] = {0};
    int cnt = b0 - a0;
    for (int i = a0; i < b0; i++) hist[y[i]]++;
    int p5 = 0, p95 = 255, acc = 0;
    for (int v = 0; v < 256; v++) { acc += hist[v]; if (acc * 20 >= cnt) { p5 = v; break; } }
    acc = 0;
    for (int v = 255; v >= 0; v--) { acc += hist[v]; if (acc * 20 >= cnt) { p95 = v; break; } }
    if (p95 - p5 < 35) return false;
    const double th = 0.5 * (p5 + p95);
    // Find exact bit phase by correlating with the 24-bit CRI + framing code (55 55 27)
    double best = -1e30, bestT = lo;
    for (double t = std::max(0.0, lo - 4.0); t <= hi + 4.0; t += 0.25) {
        double s = 0;
        for (int k = 0; k < 24; k++) s += (kRun[k] ? 1.0 : -1.0) * (at(t + (k + 0.5) * spb) - th);
        if (s > best) { best = s; bestT = t; }
    }
    double t0 = bestT;
    for (double t = std::max(0.0, t0 - 0.3); t <= t0 + 0.3; t += 0.05) {
        double s = 0;
        for (int k = 0; k < 24; k++) s += (kRun[k] ? 1.0 : -1.0) * (at(t + (k + 0.5) * spb) - th);
        if (s > best) { best = s; bestT = t; }
    }
    double norm = best / (24.0 * 0.5 * (p95 - p5));
    if (norm < 0.35) return false;
    int fc = 0;
    for (int k = 0; k < 8; k++) fc |= (at(bestT + (16 + k + 0.5) * spb) > th) << k;
    if (__builtin_popcount((unsigned)(fc ^ 0x27)) > 1) return false;
    for (int bb = 0; bb < 42; bb++) {
        int v = 0;
        for (int k = 0; k < 8; k++) v |= (at(bestT + (24 + bb * 8 + k + 0.5) * spb) > th) << k;
        out[bb] = (u8)v;
    }
    int ad = ham::dec[out[0]], c = ham::dec[out[1]];
    if (ad < 0 || c < 0) {
        if (fc != 0x27) return false;
        ad = ham::fix[out[0]]; c = ham::fix[out[1]];
        if (ad < 0 || c < 0) return false;
    }
    int row = (ad >> 3) | (c << 1);
    if (row == 0) {
        int hbad = 0;
        for (int k = 2; k < 10; k++) hbad += (ham::fix[out[k]] < 0);
        if (hbad > 0) return false;
    }
    return true;
}

// A burst error in a spacing attribute can keep odd parity. Re-read the colour
// and background pair from the waveform, using the run-in to set phase and level.
// Keep the packet unless nearby phases confirm the new-background code and the
// address and the rest of the row agree with the text decoder.
static int restore_wst_background(const u8 *wave, double lo, double hi, std::array<u8, 42> &packet) {
    constexpr u8 background = 0x9d; // 0x1d with odd parity
    std::vector<int> cells;
    for (int k = 3; k < 10; k++) {
        const int colour = packet[k - 1] & 0x7f;
        const int code = packet[k] & 0x7f;
        if ((colour <= 7 || (colour >= 0x10 && colour <= 0x17)) &&
            (code == 0x1a || code == 0x1e) && odd_parity(packet[k - 1]))
            cells.push_back(k);
    }
    if (cells.empty()) return 0;

    constexpr int samples = 2048;
    const double spb = tpl::SPB;
    std::array<float, samples> y;
    y.front() = wave[0];
    y.back() = wave[samples - 1];
    for (int i = 1; i + 1 < samples; i++) y[i] = (wave[i - 1] + 2 * wave[i] + wave[i + 1]) * 0.25f;
    auto at = [&](double x) {
        const int i = (int)x;
        return y[i] + (y[i + 1] - y[i]) * float(x - i);
    };
    const std::array<u8, 3> run = {0x55, 0x55, 0x27};
    double strongest = 0, center = -1;
    for (double t = std::max(2.0, lo - 12); t <= std::min(hi + 12, samples - 10 - 360 * spb); t += 0.25) {
        double correlation = 0;
        for (int i = 0; i < 24; i++) {
            const int sign = (run[i / 8] >> (i % 8)) & 1 ? 1 : -1;
            correlation += sign * at(t + (i + 0.5) * spb);
        }
        if (correlation > strongest) { strongest = correlation; center = t; }
    }
    if (center < 0 || strongest < 120) return 0;

    using Score = std::pair<int, int>; // parity errors, other bytes that differ
    std::array<Score, 42> newScore, oldScore;
    newScore.fill({42, 42});
    oldScore.fill({42, 42});
    std::array<int, 42> support{};
    for (int phase = -7; phase <= 7; phase++) {
        std::array<float, 360> signal;
        float level = 0;
        for (int i = 0; i < 360; i++) {
            signal[i] = at(center + phase * 0.25 + (i + 0.5) * spb);
            if (i < 16) level += signal[i] / 16;
        }
        std::array<bool, 42> seen{};
        for (int bias : {0, -3, 3, -6, 6}) {
            auto byte = [&](int off) {
                int value = 0;
                for (int i = 0; i < 8; i++) value |= (signal[off + i] > level + bias) << i;
                return value;
            };
            if (__builtin_popcount((unsigned)(byte(16) ^ 0x27)) > 1 ||
                byte(24) != packet[0] || byte(32) != packet[1]) continue;
            std::array<u8, 42> direct{};
            int errors = 0, differences = 0;
            for (int k = 2; k < 42; k++) {
                direct[k] = (u8)byte(24 + k * 8);
                errors += !odd_parity(direct[k]);
                differences += direct[k] != packet[k];
            }
            if (errors > 3 || differences > 6) continue;
            for (int k : cells) {
                if (direct[k - 1] != packet[k - 1]) continue;
                const Score score{errors, differences - (direct[k] != packet[k])};
                if (direct[k] == packet[k]) oldScore[k] = std::min(oldScore[k], score);
                if (direct[k] != background) continue;
                newScore[k] = std::min(newScore[k], score);
                seen[k] = true;
            }
        }
        for (int k : cells) support[k] += seen[k];
    }
    int restored = 0;
    for (int k : cells) {
        if (support[k] < 2 || newScore[k] >= oldScore[k]) continue;
        packet[k] = background;
        restored++;
    }
    return restored;
}

std::map<std::pair<int, int>, std::array<u8, 42>> VbiReader::decode_all(const std::vector<int> *frames_in) {
    std::vector<int> frames;
    if (frames_in) frames = *frames_in; else { frames.resize(N); for (int i = 0; i < N; i++) frames[i] = i; }
    std::map<std::pair<int, int>, std::array<u8, 42>> res;
    std::map<std::pair<int, int>, double> offs;
    std::vector<std::pair<int, int>> sel;
    pr.step(fmt("finding lines with a signal in %zu frames", frames.size()));
    {
        std::vector<std::vector<std::pair<int, int>>> per(frames.size());
        parallel_for(frames.size(), [&](size_t i) {
            for (int l = 0; l < lpf; l++) if (use_line(l) && has_wst_signal(line(frames[i], l), 2048, win_lo, win_hi)) per[i].push_back({frames[i], l});
        }, &pr, 64);
        for (auto &v : per) sel.insert(sel.end(), v.begin(), v.end());
    }
    // быстрое чтение по порогу: безупречные строки сразу в результат, остальные — декодеру
    // сначала проба на 2000 строк: на записях с узкой полосой (VHS, SECAM, многие платы) биты расплываются и порог
    // почти ничего не читает — тогда этот проход пропускается
    bool fast_ok = false;
    if (!getenv("TR_NO_FAST") && !sel.empty()) {
        size_t m = std::min<size_t>(2000, sel.size()), k = 0; std::array<u8, 42> tmp;
        for (size_t i = 0; i < m; i++) k += fast_read(line(sel[i * (sel.size() / m)].first, sel[i * (sel.size() / m)].second), 2048, win_lo, win_hi, tmp);
        fast_ok = k >= 0.3 * m;
        if (getenv("TR_DEBUG")) pr.log(fmt("fast read probe: %zu of %zu", k, m));
    }
    if (fast_ok) {
        pr.step(fmt("reading clean lines directly: %zu lines", sel.size()));
        std::vector<char> ok(sel.size(), 0);
        std::vector<std::array<u8, 42>> fb(sel.size());
        parallel_for(sel.size(), [&](size_t i) { ok[i] = fast_read(line(sel[i].first, sel[i].second), 2048, win_lo, win_hi, fb[i]); }, &pr, 512);
        std::vector<std::pair<int, int>> rest;
        size_t nf = 0;
        for (size_t i = 0; i < sel.size(); i++) { if (ok[i]) { res[sel[i]] = fb[i]; nf++; } else rest.push_back(sel[i]); }
        if (getenv("TR_DEBUG")) pr.log(fmt("fast reject: amp %ld runin %ld framing %ld mrag %ld hdrpar %ld rowpar %ld", (long)FR[0], (long)FR[1], (long)FR[2], (long)FR[3], (long)FR[4], (long)FR[5]));
        pr.log(fmt("%zu of %zu lines read directly (%.0f%%), %zu go to the decoder", nf, sel.size(), 100.0 * nf / std::max<size_t>(1, sel.size()), rest.size()));
        sel.swap(rest);
    }
    const bool mlse_primary = fallback && rate_mlse > rate_tpl + 0.05;
    if (mlse_primary && !sel.empty()) {
        pr.step(fmt("reading %zu lines with the MLSE decoder (primary: %.0f%% vs %.0f%%)", sel.size(), rate_mlse * 100, rate_tpl * 100));
        std::vector<std::pair<int, int>> rest;
        for (auto &x : mlse_lines(sel, win_lo, win_hi)) {
            res[{x.f, x.l}] = x.b;
            if (!wst_confident(x.b.data())) rest.push_back({x.f, x.l});
        }
        pr.log(fmt("MLSE read %zu of %zu lines confidently, %zu go to templates", sel.size() - rest.size(), sel.size(), rest.size()));
        sel.swap(rest);
    }
    if (!sel.empty()) {
        pr.step(gpu ? fmt("decoding %zu frames on the GPU", frames.size()) : fmt("decoding %zu frames on %u cores", frames.size(), std::max(1u, std::thread::hardware_concurrency() - 1)));
        auto t0 = std::chrono::steady_clock::now();
        const size_t CH = gpu ? 8000 : 2000;
        for (size_t a = 0; a < sel.size(); a += CH) {
            std::vector<std::pair<int, int>> part(sel.begin() + a, sel.begin() + std::min(sel.size(), a + CH));
            Progress sub; sub.on_progress = nullptr;
            std::vector<LineRes> r;
            if (gpu) {
                std::vector<float> L(part.size() * 2048);
                for (size_t i = 0; i < part.size(); i++) { const u8 *y = line(part[i].first, part[i].second); for (int k = 0; k < 2048; k++) L[i * 2048 + k] = y[k]; }
                auto g = gpu->decode(L, part.size(), win_lo, win_hi);
                for (size_t i = 0; i < part.size(); i++) r.push_back({part[i].first, part[i].second, g[i].data, g[i].off, true});
            } else {
                r.resize(part.size());
                parallel_for(part.size(), [&](size_t i) {
                    auto y = tpl::norm(line(part[i].first, part[i].second), 2048);
                    auto d = dec.decode_fast(y, win_lo, win_hi);
                    r[i] = {part[i].first, part[i].second, d.data, d.off, true};
                }, &pr, 8);
            }
            for (auto &x : r) {
                auto it = res.find({x.f, x.l});
                if (!mlse_primary || it == res.end() || score(x.b.data()) < score(it->second.data())) {
                    res[{x.f, x.l}] = x.b; offs[{x.f, x.l}] = x.off;
                }
            }
            size_t done = std::min(sel.size(), a + CH);
            double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            double left = el / done * (sel.size() - done);
            pr.progress(done, sel.size(), left >= 90 ? fmt("~%.0f min left", left / 60) : fmt("~%.0f s left", left));
        }
    }
    if (fallback && !mlse_primary) {
        std::vector<std::pair<int, int>> weak;
        for (auto &kv : res) if (!wst_confident(kv.second.data())) weak.push_back(kv.first);
        pr.step(fmt("reading the rest with the MLSE decoder: %zu lines", weak.size()));
        int better = 0;
        for (auto &x : mlse_lines(weak, win_lo, win_hi))
            if (score(x.b.data()) < score(res[{x.f, x.l}].data())) { res[{x.f, x.l}] = x.b; offs.erase({x.f, x.l}); better++; }
        pr.log(fmt("the MLSE decoder improved %d of %zu lines", better, weak.size()));
    }
    if (do_repair) {
        std::vector<std::pair<int, int>> todo;
        for (auto &kv : res) {
            if (!offs.count(kv.first)) continue;
            auto &b = kv.second; int a = ham::fix[b[0]], c = ham::fix[b[1]];
            if (a < 0 || c < 0) continue;
            int row = (a >> 3) | (c << 1); int k0 = row == 0 ? 10 : 2;
            if (row > 25) continue;
            int nbad = 0; for (int k = k0; k < 42; k++) nbad += !odd_parity(b[k]);
            // an 8-bit data row (a file sent in teletext, «Бизнес-Текст»: > 12 of 40 bytes fail parity) has no parity:
            // the repair would make every even byte odd by one bit (BTEST: 73% of its even bytes spoilt)
            if (row > 0 && nbad > 12) continue;
            if (nbad) todo.push_back(kv.first);
        }
        pr.step(fmt("repairing damaged bytes: %zu lines", todo.size()));
        std::atomic<int> fixed{0};
        std::vector<std::array<u8, 42>> fx(todo.size());
        parallel_for(todo.size(), [&](size_t i) {
            auto y = tpl::norm(line(todo[i].first, todo[i].second), 2048);
            fx[i] = res[todo[i]];
            fixed += dec.repair(y, offs[todo[i]], fx[i]);
        }, &pr, 64);
        for (size_t i = 0; i < todo.size(); i++) res[todo[i]] = fx[i];
        pr.log(fmt("bytes repaired: %d in %zu lines", (int)fixed, todo.size()));
    }
    if (do_repair) {
        std::vector<decltype(res)::iterator> packets;
        std::array<bool, 8> textPage{};
        for (auto it = res.begin(); it != res.end(); ++it) {
            const auto &p = it->second;
            const int a = ham::fix[p[0]], b = ham::fix[p[1]];
            if (a < 0 || b < 0) continue;
            const int mag = a & 7, row = (a >> 3) | (b << 1);
            if (row == 0) {
                const int units = ham::fix[p[2]], tens = ham::fix[p[3]], flags = ham::fix[p[8]];
                textPage[mag] = units >= 0 && units <= 9 && tens >= 0 && tens <= 9 && flags >= 0 && !(flags & 8);
            } else if (row <= 24 && textPage[mag] && ham::dec[p[0]] >= 0 && ham::dec[p[1]] >= 0 &&
                       wst_par_bad(p.data()) <= 3) {
                packets.push_back(it);
            }
        }
        std::atomic<int> restored{0};
        parallel_for(packets.size(), [&](size_t i) {
            auto &[pos, data] = *packets[i];
            const int n = restore_wst_background(line(pos.first, pos.second), win_lo, win_hi, data);
            if (n) restored += n;
        }, &pr, 128);
        if (restored) pr.log(fmt("background controls recovered from the waveform: %d", (int)restored));
    }
    return res;
}

double train_templates(VbiReader &R, Progress &pr) {
    auto cand = R.sample();
    if (cand.empty()) return -2;
    double got = R.prepare(cand, true);
    // the templates grow from a random sample of lines and on a weak recording may stall at a few per cent
    // (Партнер-Телетекст 1999: 14% or 74% by the sample; seeded by the MLSE lines never above 12%): when
    // they stay below half, other samples are tried from the built-in templates and the best one is kept
    if (got >= 0 && got < 0.5) {
        int bestSeed = -1; double best = got;   // -1: the first calibration (MLSE seed allowed)
        for (unsigned sd = 0; sd <= 4 && best < 0.5; sd++) {
            pr.log(fmt("the templates stalled at %.0f%%: again from the built-in ones, sample %u", best * 100, sd + 1));
            R.reset_templates();
            double r = R.prepare(R.sample(1500, 2500, sd), true, false);
            if (r > best + 0.01) { best = r; bestSeed = (int)sd; }
            if (best >= 0.5 && bestSeed == (int)sd) break;   // the calibration just made is the one kept
        }
        if (best < 0.5) {   // none reached half: the best one is made again
            R.reset_templates();
            R.prepare(bestSeed < 0 ? cand : R.sample(1500, 2500, (unsigned)bestSeed), true, bestSeed < 0);
        }
        got = best;
    }
    return got;
}

void decode_vbi_project(const std::string &vbi_in, const std::string &out_in, int lpf, bool use_gpu, bool repair, Progress &pr,
                        const std::vector<int> *rows) {
    std::string VBI = abspath(vbi_in), OUT = abspath(out_in);
    make_dirs(OUT);
    VbiReader R(VBI, lpf, use_gpu, pr);
    int N = R.frames();
    if (N == 0) throw std::runtime_error(fmt("the file is smaller than one frame (%d x 2048 bytes) \xE2\x80\x94 check the format", lpf));
    pr.log(fmt("%s: %d frames (%.0f s), %d lines of 2048 samples", basename(VBI).c_str(), N, N / 25.0, lpf));
    R.do_repair = repair;
    if (rows && !rows->empty()) {
        R.only.assign(lpf, 0);
        for (int r : *rows) if (r >= 0 && r < lpf) R.only[r] = 1;
        pr.log(fmt("teletext lines only: %zu of %d lines in the frame", rows->size(), lpf));
    }
    double got = train_templates(R, pr);
    if (got == -2) throw std::runtime_error("no lines with a teletext signal were found in the recording");
    if (got < 0) {
        // Check for a clean WST 8-bit data broadcast (e.g. Page 3DA Web-Push, X/31 IDC datacast)
        // whose rows carry raw 8-bit binary data without odd parity, so base templates / odd-parity MLSE saw 0%.
        auto cand = R.sample(1200, 1200);
        size_t ok8 = 0, bin8 = 0;
        std::array<u8, 42> tmp;
        for (auto &fl : cand) {
            if (fast_read_8bit(R.line(fl.first, fl.second), 2048, R.win_lo, R.win_hi, tmp)) {
                ok8++;
                int a0 = ham::fix[tmp[0]], a1 = ham::fix[tmp[1]];
                int prow = (a0 >= 0 && a1 >= 0) ? ((a0 >> 3) | (a1 << 1)) : -1;
                if (prow == 31 || (prow >= 1 && prow <= 25 && wst_par_bad(tmp.data()) > 10)) bin8++;
            }
        }
        double r8 = (double)ok8 / std::max<size_t>(1, cand.size());
        if (ok8 >= 40 && r8 >= 0.10 && bin8 >= ok8 / 5) {
            pr.log(fmt("WST 8-bit data broadcast detected (%.0f%% direct read); decoding with unconstrained MLSE (no parity forcing)", r8 * 100));
            MlseModel m8;
            m8.spb = 35468950.0 / 6937500.0;
            m8.pre[0] = 0x55; m8.pre[1] = 0x55; m8.pre[2] = 0x27;
            m8.nbytes = 43;   // 1 extra trailing byte so PAL line 21/334 end-of-line pulses (bit 360) do not corrupt bit 359 (byte 39 bit 7)!
            m8.L = 6; m8.R = 5; m8.ntop = 2; m8.refits = 1;
            m8.good = [](const u8 *p) { return ham::dec[p[0]] >= 0 && ham::dec[p[1]] >= 0; };
            m8.code_kind = 0;   // CRITICAL: no odd-parity forcing on 8-bit binary data rows
            int half = lpf / 2;
            std::vector<std::vector<int>> fields(2);
            for (int l = 0; l < lpf; l++) if (R.use_line(l)) fields[l >= half].push_back(l);
            struct WS8 { std::unique_ptr<MlseDecoder> dec; double off = -1; bool ok = false; };
            std::vector<WS8> ws(2);
            double learnLo = std::max(0.0, R.win_lo - 15.0), learnHi = R.win_hi + 15.0;
            auto learn8 = [&](int k) {
                if (fields[k].empty()) return;
                std::vector<float> y(2044);
                ws[k].dec.reset(new MlseDecoder(m8));
                int cnt = 0;
                for (int f = 0; f < N && ws[k].dec->n <= 150 && cnt < 350; f += 7) {
                    for (int r : fields[k]) {
                        const u8 *l = R.line(f, r);
                        if (line_std(l + 100, 1800) <= 12) continue;
                        for (int q = 0; q < 2044; q++) y[q] = l[q];
                        auto rr = ws[k].dec->decode(y.data(), 2044, learnLo, learnHi, 0.5);
                        cnt++;
                        if (rr.good) ws[k].off = rr.off;
                        if (ws[k].dec->n > 150 || cnt >= 350) break;
                    }
                }
                ws[k].ok = ws[k].dec->n >= 20;
            };
            {
                std::thread t2([&] { learn8(1); });
                learn8(0);
                t2.join();
            }
            int gk = ws[0].ok ? 0 : ws[1].ok ? 1 : -1;
            if (gk >= 0) {
                std::vector<std::tuple<int, int, std::array<u8, 42>>> pkAll;
                for (int k = 0; k < 2; k++) {
                    if (fields[k].empty()) continue;
                    std::vector<double> prior = ws[k].ok ? ws[k].dec->prior : ws[gk].dec->prior;
                    int nprior = ws[k].ok ? ws[k].dec->n : 20;
                    double off = ws[k].ok ? ws[k].off : ws[gk].off;
                    MlseBatch bd(m8, prior, nprior, use_gpu, pr);
                    std::vector<std::pair<int, int>> sel;
                    for (int f = 0; f < N; f++)
                        for (int r : fields[k])
                            if (line_std(R.line(f, r) + 100, 1800) > 12) sel.push_back({f, r});
                    double lo = std::max(0.0, off - 8.0), hi = off + 8.0;
                    size_t good = 0;
                    std::vector<float> buf;
                    for (size_t b = 0; b < sel.size(); b += bd.batch()) {
                        size_t nb = std::min(bd.batch(), sel.size() - b);
                        buf.resize(nb * 2044);
                        std::vector<const float *> rp(nb);
                        for (size_t i = 0; i < nb; i++) {
                            const u8 *l = R.line(sel[b + i].first, sel[b + i].second);
                            for (int q = 0; q < 2044; q++) buf[i * 2044 + q] = l[q];
                            rp[i] = &buf[i * 2044];
                        }
                        auto res = bd.decode(rp, 2044, lo, hi, nullptr, 0.5);
                        std::vector<double> go;
                        for (size_t i = 0; i < nb; i++) {
                            if (res[i].data.size() < 42) continue;
                            if (res[i].good) { go.push_back(res[i].off); good++; }
                            std::array<u8, 42> d; memcpy(d.data(), res[i].data.data(), 42);
                            if (ham::fix[d[0]] >= 0 && ham::fix[d[1]] >= 0)
                                pkAll.emplace_back(sel[b + i].first, sel[b + i].second, d);
                        }
                        if (!go.empty()) { double c = median(go); lo = std::max(0.0, c - 8.0); hi = c + 8.0; }
                        pr.progress(b + nb, sel.size());
                    }
                    pr.log(fmt("WST 8-bit field %d: %zu lines, %zu with exact MRAG (%.0f%%)", k + 1, sel.size(), good, 100.0 * good / std::max<size_t>(1, sel.size())));
                }
                std::sort(pkAll.begin(), pkAll.end(), [](auto &a, auto &b) {
                    return std::get<0>(a) != std::get<0>(b) ? std::get<0>(a) < std::get<0>(b) : std::get<1>(a) < std::get<1>(b);
                });
                LineMap lp; lp.frames = N; lp.lpf = lpf; lp.v.assign((size_t)N * lpf, -1);
                std::vector<Packet42> pk;
                pk.reserve(pkAll.size());
                std::map<int, int> decHdrs;
                int totalHdrs = 0, decHdrTotal = 0;
                for (auto &t : pkAll) {
                    lp.v[(size_t)std::get<0>(t) * lpf + std::get<1>(t)] = (int32_t)pk.size();
                    Packet42 p; memcpy(p.data(), std::get<2>(t).data(), 42); pk.push_back(p);
                    int a0 = ham::fix[p[0]], a1 = ham::fix[p[1]];
                    if (a0 >= 0 && a1 >= 0 && ((a0 >> 3) | (a1 << 1)) == 0) {
                        int u = ham::fix[p[2]], th = ham::fix[p[3]];
                        if (u >= 0 && th >= 0) {
                            totalHdrs++;
                            if (u < 10 && th < 10) { decHdrs[((a0 & 7) << 8) | (th << 4) | u]++; decHdrTotal++; }
                        }
                    }
                }
                std::string t42 = path_join(OUT, "stream.t42"), lines = path_join(OUT, "line_pkt.npy");
                write_t42(t42, pk);
                save_npy_i32(lines, lp);
                pr.log(fmt("WST 8-bit data stream: %zu packets saved (unconstrained MLSE, no parity forcing)", pk.size()));
                int realDecPages = 0;
                for (auto &kv : decHdrs) if (kv.second >= 3) realDecPages++;
                if (realDecPages >= 1 && decHdrTotal >= 10 && decHdrTotal * 10 >= totalHdrs) {
                    build_project(t42, OUT, lines, lpf, VBI, pr);
                } else {
                    write_text(path_join(OUT, "pages.json"), "{}");
                    if (!exists(path_join(OUT, "extras.json"))) write_text(path_join(OUT, "extras.json"), "{}");
                    Json pj = Json::object();
                    pj["source"] = VBI; pj["stream"] = t42; pj["lines"] = lines; pj["lpf"] = lpf;
                    pj["field_skipping"] = false; pj["break_rates"] = Json(); pj["charset"] = "latin";
                    pj["data_only"] = true; pj["pages_build"] = 3;
                    pj["note"] = "WST 8-bit data service (no teletext pages)";
                    save_json(path_join(OUT, "project.json"), pj, 1);
                    pr.log("WST 8-bit data service: no displayable teletext pages (data packets extracted cleanly)");
                }
                return;
            }
        }
        throw std::runtime_error("The decoder cannot read this recording: almost no line gave a valid address\n(neither with templates nor with the MLSE decoder). Probably a different capture format\n(sample rate, number of lines) or the signal is too distorted. If you have a .t42 stream\nfrom another program, open it with \xE2\x80\x9COpen stream .t42\xE2\x80\x9D.");
    }
    auto res = R.decode_all();
    pr.step("writing the stream");
    LineMap lp; lp.frames = N; lp.lpf = lpf; lp.v.assign((size_t)N * lpf, -1);
    std::vector<Packet42> pk; int rej = 0;
    for (auto &kv : res) {
        auto &b = kv.second;
        // an 8-bit data row («Бизнес-Текст», rows 1-25 with > 12 bytes failing parity) stays in the stream as read: the
        // files are put together from it (before, the byte repair had made it odd and so let it through)
        int a0 = ham::fix[b[0]], a1 = ham::fix[b[1]], prow = a0 < 0 || a1 < 0 ? -1 : (a0 >> 3) | (a1 << 1);
        bool data8 = prow >= 1 && prow <= 25 && wst_par_bad(b.data()) > 12;
        if (a0 < 0 || a1 < 0 || (wst_par_bad(b.data()) > 10 && !data8)) { rej++; continue; }
        lp.v[(size_t)kv.first.first * lpf + kv.first.second] = (int32_t)pk.size();
        Packet42 p; memcpy(p.data(), b.data(), 42); pk.push_back(p);
    }
    std::string t42 = path_join(OUT, "stream.t42"), lines = path_join(OUT, "line_pkt.npy");
    write_t42(t42, pk);
    save_npy_i32(lines, lp);
    pr.log(fmt("packets %zu, lines discarded %d", pk.size(), rej));
    build_project(t42, OUT, lines, lpf, VBI, pr);
}
