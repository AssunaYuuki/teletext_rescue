#pragma once
// MLSE detector with a linear channel model fitted to every line, ported from
// the original Teletext Rescue (cpp/src/mlse.cpp). Three reads per bit
// (0.3, 0.5, 0.7), L bits before / R bits after in the model, Viterbi over
// 2^(L+R+1) states; the run-in and framing code are known bits. After the
// packet is read, bytes with a code (Hamming 8/4, odd parity) are re-decided
// among the valid code words against the fitted channel.
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace mlse {

constexpr int NP = 3; // reads per bit
// bits before and after the one read in the pattern of Engine::bend. Measured on lines it was not learnt on (NBC, five tapes
// of December 1983 and January 1984), 3 before leave 45 .. 65 % of the misfit, 6 leave 37 .. 57 %, 7 no less. A
// fourth after it, with the states for it, explains more yet and reads worse.
constexpr int BEFORE = 6, AFTER = 3, BENDS = 1 << (BEFORE + AFTER + 1);

// Another span of the channel model to read a packet with: neighbour bits and tail as in Model
struct Span { int L, R, tail; };

struct Model {
    double spb = 0;             // samples per bit
    uint8_t pre[3] = {0x55, 0x55, 0x27}; // run-in + framing code, LSB first on the wire
    int nbytes = 34;            // data bytes after the framing code
    int L = 3, R = 3;           // neighbour bits in the model
    int ntop = 2;               // start offsets tried per line
    int refits = 3;             // refits of the model on the whole packet (fewer when the bits stop changing)
    int tail = 4;               // still older bits whose ringing is taken off by each path's own past (0: not done)
    int soft = -1;              // from this data byte on, say how sure each byte is (Result::soft); -1: not wanted
    std::vector<Span> again;    // tried in turn on a packet with bytes that fail parity, see Engine::parity
    std::function<int(const uint8_t*)> failed;         // how many bytes of the packet fail their parity
    int prefix = 0;             // first data bytes that are Hamming 8/4: they must not get worse by it
    std::function<bool(const uint8_t*)> good;          // packet fit to train the model on
    std::function<bool(const uint8_t*)> present;       // looser: a packet is there at all (not set: as good)
    std::function<int(const uint8_t*, int)> code;      // byte i: 0 any, 1 Hamming 8/4, 2 odd parity
    int NT() const { return 24 + nbytes * 8; }
    int NTAP() const { return L + R + 1; }
    int NS() const { return 1 << NTAP(); }
};

struct Result {
    std::vector<uint8_t> data; // nbytes, LSB first
    double off = 0, met = 0;
    bool good = false, present = false;
    std::vector<double> C;     // fitted channel (NP x (NTAP+1))
    // Model::soft: a byte for each data byte from there on, if they have odd parity. Upper 5 bits: how much better the
    // value explains the line than any other of odd parity (1 .. 31, a step is 2 in units of the noise). The value is
    // the byte itself, or, where that has wrong parity, the byte with the bit in the lower 3 bits turned over.
    std::vector<uint8_t> soft;
};

struct Pre;

class Engine {
public:
    explicit Engine(const Model& m);
    // One line, learning the prior from good packets (start-up, sequential).
    Result decodeLearn(const float* y, int n, double lo, double hi, double step);
    // One line against the current prior (thread safe; learn() afterwards).
    Result decode(const float* y, int n, double lo, double hi, double step) const;
    void learn(const Result& r);
    // The channel as another decoder learnt it.
    void start(const std::vector<double>& channel, int learned);
    // The last steps of decode() for a line read elsewhere (the graphics card): off and data of r are its free reading;
    // data, good and present are made anew. The rest of r stays.
    void finish(const float* y, int n, Result& r) const;
    bool hasPrior() const { return !prior.empty(); }
    int learned() const { return n_; }
    const std::vector<double>& channel() const { return prior; }   // NP x (NTAP+1)
    const Model M;
    // What the channel leaves of the reads for the bits around them, NP for each pattern of BEFORE bits before the bit read,
    // itself and AFTER after it (the oldest is the highest bit of the index). The channel is linear, tape is not: after a run
    // of ones the next zero comes too high, always, and was read as a one with the zero after it (10 as 01, which keeps
    // the parity). Such an error is the same in most copies of a page, so that no vote takes it out. Empty: not known.
    std::vector<float> bend;
    // The reads of a bit are a fraction of a bit apart, and what the tape adds to them is much the same in all three (NBC
    // 1983/84: correlation .95). Taken for separate noise it counts three times. NP x NP, lower triangular: makes three
    // others of them, whose noise is even. Empty: as sampled. bend is of the reads so made. (The noise is still there in
    // the next bit, .3 .. .7 of it. To take that off too reads worse: more wrong bytes on all of the tapes.)
    std::vector<double> white;
    // One line as read by decode(): its part of the sums that make bend (learnBend).
    struct BendSums { std::vector<double> sum, times; double all = 0, noise[NP][NP] = {}; };
    void measureBend(const float* y, int n, const Result& r, BendSums& to) const;
    // The table from the sums; share: how much of what the channel left over it explains (0..1).
    static std::vector<float> bendOf(const BendSums& s, double* share = nullptr);
    // white from the sums of lines read without them; bend is to be learnt anew after it.
    void whiten(const BendSums& s);
    // Whether the text of this line has odd parity. Only then can failed() tell which of two readings of a packet is the
    // better one, and Model::again is used. The caller finds out on the packets of the start-up.
    bool parity = false;

private:
    void even(double* Y, int bits) const;   // the reads of so many bits through white
    void settle(const float* y, int n, std::vector<uint8_t>& bits, const std::vector<double>& C, Result& r) const;
    struct Shape { std::shared_ptr<Pre> pre, wide; int tail = 0; };   // wide: the model with the tail
    static Shape makeShape(const Model& m);
    // The tail passes over bits read with the short model; C: the channel they end with.
    void tailPasses(const Shape& s, const double* Y, std::vector<uint8_t>& bits, std::vector<double>& C) const;
    std::shared_ptr<Pre> pre_, wide_;
    std::vector<Shape> again_;
    std::vector<double> prior;
    int n_ = 0;
};

// mean 0, deviation 1 over the line
void normalize(const float* in, int n, float* out);
// Hamming 8/4 codeword -> 0..15, -1 if not a codeword
int hamExact(uint8_t b);
// a codeword, or one wrong bit away from it
bool hamNear(uint8_t b);
bool oddParity(uint8_t b);
// the rule of WST rows: address/header bytes Hamming, text odd parity
int wstCode(const uint8_t* p, int i);

} // namespace mlse
