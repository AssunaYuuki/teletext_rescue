// test: the byte re-decision of the PAL tape decoder on the graphics card (REFINE_KERNEL in legacy/src/mlse.cpp) against
// the same on the processor (refine_bytes). A recording reaches the kernel only when the usual teletext decoder found no
// pages and the tape decoder reads it instead, so most recordings never test it. Here the tape decoder's own model reads
// the same PAL lines both ways and every byte must agree.
// The lines are made here - teletext packets smeared as by a tape, three levels of noise, all kinds of rows - or taken
// from a recording: raw bt8x8 PAL (32 lines of 2048 x u8 a frame, not FLAC), the teletext lines 7-9, 11-13, 20 and 21.
// Needs a graphics card with OpenCL and double precision (Apple's have none).
// build, after build.sh, from cpp/:
//   g++ -std=gnu++20 -O2 tools/refinetest/main.cpp -Isrc -Isrc/legacy/src build-linux/libtrcore.a -lpthread -ldl -o build-linux/refinetest
// run: build-linux/refinetest [rec.vbi]
// exit code: 0 all bytes agree, 1 some differ, 2 the kernel was not tested (the reason is printed)
#include "legacy/pre.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <random>
#include <string>
#include <vector>
#define private public   // to see whether MlseBatch kept its kernel: it goes back to the processor without a word
namespace legacy {
#include "legacy/src/mlse.h"
#undef private
#include "legacy/src/mlse.cpp"      // these two instead of the library's copies: the model and the kernel are static
#include "legacy/src/vhs_wst.cpp"
}
using namespace legacy;

static const int LEN = 2044;
using Lines = std::vector<std::vector<float>>;

static Lines made(double noise, int count)
{
    std::mt19937 g(1999);
    std::normal_distribution<double> nd(0, noise);
    auto text = [&] { int c = 0x20 + g() % 0x5F; return (u8)(odd_parity(c) ? c : c | 0x80); };
    auto hamming = [&] { return (u8)ham::CODEWORDS[g() & 15]; };
    const double spb = 35468950.0 / 6937500.0;
    Lines out;
    for (int n = 0; n < count; n++) {
        // rows 0..29: headers, text, X/26..X/29; now and then a row of 8-bit data, which must stay as read
        const int row = n % 30, mag = g() & 7;
        const bool binary = row >= 1 && row <= 25 && n % 7 == 0;
        u8 pk[45] = {0x55, 0x55, 0x27, (u8)ham::CODEWORDS[mag | (row & 1) << 3], (u8)ham::CODEWORDS[row >> 1]};
        for (int i = 2; i < 42; i++)
            pk[i + 3] = binary ? (u8)g() : (row == 0 && i < 10) || (row == 27 && i < 40) || (row > 25 && i == 2) ? hamming()
                      : row > 25 ? (u8)g() : text();
        const double off = 100 + (g() % 100) / 100.0;
        std::vector<float> y(LEN);
        for (int i = 0; i < LEN; i++) {
            double v = 0, w = 0;
            for (int k = -20; k <= 20; k++) {   // a bit smeared over its neighbours, and an echo 1.5 bits late
                const double u = k * .1, a = std::exp(-u * u / (2 * .55 * .55));
                for (int e = 0; e < 2; e++) {
                    const int q = (int)std::floor((i - off) / spb + u - (e ? 1.5 : 0));
                    if (q >= 0 && q < 360 && (pk[q / 8] >> (q % 8) & 1)) v += (e ? .15 : 1) * a;
                }
                w += a;
            }
            y[i] = (float)(60 + 120 * v / w + nd(g));
        }
        out.push_back(std::move(y));
    }
    return out;
}

static Lines recorded(const char* path, int count)
{
    Lines out;
    std::ifstream f(path, std::ios::binary);
    std::vector<char> frame(65536);
    while ((int)out.size() < count && f.read(frame.data(), frame.size()))
        for (int r : {0, 1, 2, 4, 5, 6, 13, 14, 16, 17, 18, 20, 21, 22, 29, 30}) {
            std::vector<float> y(LEN);
            for (int i = 0; i < LEN; i++) y[i] = (u8)frame[r * 2048 + i];
            out.push_back(std::move(y));
        }
    return out;
}

// 0 agree, 1 differ, 2 not tested
static int compare(const char* name, const Lines& lines)
{
    MlseModel m = vhs_model();
    MlseDecoder learn(m);
    std::vector<double> offs;
    for (size_t i = 0; i < lines.size() && i < 600 && learn.n < 60; i++) {
        auto r = learn.decode(lines[i].data(), LEN, 60, 140, 0.5);
        if (r.good) offs.push_back(r.off);
    }
    if (learn.n < 30) {
        printf("%s: NOT TESTED, only %d packets to learn the channel on\n", name, learn.n);
        return 2;
    }
    const double off = median(offs);
    std::string why;
    Progress pr;
    pr.on_log = [&](const std::string& s) { why += "\n    " + s; };
    std::vector<const float*> rows;
    for (auto& l : lines) rows.push_back(l.data());
    std::vector<Bytes> got[3];   // the free reading, re-decided on the processor, on the card
    for (int how = 0; how < 3; how++) {
        MlseModel q = m;
        if (how == 0) q.code = nullptr;
        if (how == 1) q.code_kind = 0;   // the kernel is not built: refine_bytes
        MlseBatch bd(q, learn.prior, learn.n, true, pr);
        for (size_t a = 0; a < rows.size(); a += bd.batch()) {
            std::vector<const float*> part(rows.begin() + a, rows.begin() + std::min(rows.size(), a + bd.batch()));
            for (auto& r : bd.decode(part, LEN, off - 8, off + 8, nullptr, 0.5)) got[how].push_back(r.data);
        }
        if (!bd.p->k || (how == 2 && !bd.p->kr)) {   // no card, not built, or failed on the way
            printf("%s: NOT TESTED, the graphics card did not do it:%s\n", name, why.empty() ? " (failed while running)" : why.c_str());
            return 2;
        }
    }
    size_t bad = 0, badLast = 0, badLines = 0, changed = 0, changedLast = 0;
    for (size_t i = 0; i < rows.size(); i++) {
        size_t here = 0;
        for (int b = 0; b < 42; b++) {
            const bool c = got[0][i][b] != got[1][i][b], d = got[1][i][b] != got[2][i][b];
            changed += c; here += d;
            if (b == 41) { changedLast += c; badLast += d; }
        }
        bad += here;
        if (here && badLines++ < 5) {
            printf("  line %zu, byte: processor / card:", i);
            for (int b = 0; b < 42; b++)
                if (got[1][i][b] != got[2][i][b]) printf("  %d: %02X / %02X", b, got[1][i][b], got[2][i][b]);
            printf("\n");
        }
    }
    printf("%s: %zu lines, %zu bytes re-decided to another value (%zu of them the last of the row); processor and card differ in %zu bytes of %zu lines (%zu the last)\n",
           name, rows.size(), changed, changedLast, bad, badLines, badLast);
    if (!bad && !changed) {
        printf("  NOT TESTED: nothing was re-decided, the lines are too clean\n");
        return 2;
    }
    return bad ? 1 : 0;
}

int main(int argc, char** argv)
{
    if (!gpu::available()) { printf("NOT TESTED: no graphics card with OpenCL\n"); return 2; }
    printf("graphics card: %s\n", gpu::device_name().c_str());
    std::vector<int> rs;
    if (argc > 1) {
        const Lines l = recorded(argv[1], 4096);
        if (l.empty()) { printf("cannot read frames of %s\n", argv[1]); return 2; }
        rs.push_back(compare("recording", l));
    } else {
        rs.push_back(compare("made, noise 10", made(10, 1024)));
        rs.push_back(compare("made, noise 20", made(20, 1024)));
        rs.push_back(compare("made, noise 30", made(30, 1024)));
    }
    const bool differ = std::count(rs.begin(), rs.end(), 1), untested = std::count(rs.begin(), rs.end(), 2);
    printf("%s\n", differ ? "FAILED: the card and the processor differ" : untested ? "NOT TESTED (see above)" : "OK: the card and the processor agree");
    return differ ? 1 : untested ? 2 : 0;
}
