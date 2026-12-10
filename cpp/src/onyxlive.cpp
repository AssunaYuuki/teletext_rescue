#include "onyxlive.h"
#include "nabts/teletext.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <limits>

namespace {

#include "onyx_equalizer.inc"

constexpr int kCni = 0xd7c;
constexpr int kPeriod = 54;
constexpr int kCopies = 12;
constexpr int kMinCopies = 5;
constexpr int kLineBytes = 2048;
constexpr int kLineCount = 20;
constexpr int kSlotCount = kPeriod * kLineCount;
constexpr float kBit = 35.46895f / 6.9375f;
constexpr float kOrigin = 98;
constexpr int kFirstSample = 125;
constexpr int kLastSample = 1980;
constexpr int kSampleCount = kLastSample - kFirstSample;
constexpr int kLines[kLineCount] = {
    0, 1, 2, 4, 5, 6, 7, 8, 13, 14,
    16, 17, 18, 20, 21, 22, 23, 24, 29, 30
};
using Bits = std::array<float, 8>;
using Packet = std::array<uint8_t, 42>;

template<class T>
float lerp(const T* samples, float at)
{
    int i = (int)at;
    return samples[i] + (at - i) * ((float)samples[i + 1] - samples[i]);
}

// The leading part of the run-in is outside the captured window. Match the
// last alternating bits and the framing pulse, before the address can affect it.
template<class T>
float origin(const T* samples)
{
    float best = 1.58f;
    float found = -1;
    constexpr int count = (int)std::size(kPrefixShape);
    for (float start = 90; start <= 106; start += .5f) {
        float sum = 0, squares = 0, dot = 0;
        for (int i = 0; i < count; ++i) {
            const float y = lerp(samples, start + 15 * kBit + .65f * i);
            sum += y;
            squares += y * y;
            dot += y * kPrefixShape[i];
        }
        const float power = squares - sum * sum / count;
        if (power > 1 && dot > best * std::sqrt(power)) {
            best = dot / std::sqrt(power);
            found = start;
        }
    }
    return found;
}

template<size_t N>
float equalize(const float* samples, float at, const float (&coef)[N], int first, int step)
{
    float value = coef[N - 1];
    for (size_t i = 0; i + 1 < N; ++i)
        value += coef[i] * lerp(samples, at + first + step * (int)i);
    return value;
}

template<size_t N>
float quadratic(const float* samples, float at, const float (&coef)[N])
{
    std::array<float, 13> points;
    float value = coef[N - 1];
    for (int i = 0; i < (int)points.size(); ++i) {
        points[i] = lerp(samples, at - 12 + 2 * i);
        value += coef[i] * points[i];
    }
    size_t k = points.size();
    for (int i = 0; i < (int)points.size(); ++i)
        for (int j = i; j < (int)points.size() && j <= i + 4; ++j)
            value += coef[k++] * points[i] * points[j];
    return value;
}

float bitScore(const float* samples, float at, bool secondField)
{
    const float common = equalize(samples, at, kCommonFilter, -13, 1);
    const float field = secondField ?
        (equalize(samples, at, kField2Filter1, -14, 2) +
         quadratic(samples, at, kField2Filter2) +
         equalize(samples, at, kField2Filter3, -19, 2)) / 3 :
        (equalize(samples, at, kField1Filter1, -14, 2) +
         quadratic(samples, at, kField1Filter2) +
         equalize(samples, at, kField1Filter3, -19, 2)) / 3;
    return 2 * std::lerp(field, common, secondField ? .38f : .12f) - 1;
}

float byteScore(const Bits& bits, uint8_t value)
{
    float score = 0;
    for (int i = 0; i < 8; ++i) score += (value & (1 << i)) ? bits[i] : -bits[i];
    return score;
}

int nibble(const Bits& bits)
{
    int best = 0;
    for (int n = 1; n < 16; ++n)
        if (byteScore(bits, ham::CODEWORDS[n]) > byteScore(bits, ham::CODEWORDS[best])) best = n;
    return best;
}

uint8_t textByte(const Bits& bits)
{
    int value = 0;
    int weakest = 0;
    for (int b = 0; b < 8; ++b) {
        if (bits[b] > 0) value |= 1 << b;
        if (std::abs(bits[b]) < std::abs(bits[weakest])) weakest = b;
    }
    if ((std::popcount((unsigned)value) & 1) == 0) value ^= 1 << weakest;
    return (uint8_t)value;
}

struct Readout {
    bool valid = false;
    std::array<Bits, 42> bytes{};
    int magazine = 0;
    int row = -1;
};

struct Page {
    std::vector<Packet> packets;
};

int slot(int frame, int line)
{
    return (frame % kPeriod) * kLineCount + line;
}

// Two pages occupy every three frames. The header is repeated on five lines.
// There are two positions for the header because the magazine continues in
// the second field of the same frame in one of the two cases.
Page pageAt(const std::vector<Readout>& lines, int frame, bool lateHeader)
{
    const int headerLine = lateHeader ? 15 : 5;
    std::array<Bits, 42> header{};
    int available = 0, zeroRows = 0;
    for (int l = headerLine; l < headerLine + 5; ++l) {
        const auto& read = lines[slot(frame, l)];
        if (!read.valid) continue;
        ++available;
        zeroRows += read.row == 0;
        for (int b = 0; b < 42; ++b)
            for (int k = 0; k < 8; ++k) header[b][k] += read.bytes[b][k];
    }
    if (available < 3 || zeroRows == 0 || nibble(header[1]) != 0) return {};
    const int mag = nibble(header[0]) & 7;
    int magCopies = 0;
    for (int l = headerLine; l < headerLine + 5; ++l) {
        const auto& read = lines[slot(frame, l)];
        magCopies += read.valid && read.magazine == mag;
    }
    if (magCopies < 2) return {};

    auto digit = [&](int hamByte, int textAt) {
        float best = -std::numeric_limits<float>::infinity(), runnerUp = best;
        int value = 0;
        for (int d = 0; d <= 9; ++d) {
            const float score = byteScore(header[hamByte], ham::CODEWORDS[d]) +
                                .63f * byteScore(header[textAt], ham::odd('0' + d));
            if (score > best) { runnerUp = best; best = score; value = d; }
            else runnerUp = std::max(runnerUp, score);
        }
        return best - runnerUp < 1.4f * available ? -1 : value;
    };
    const int units = digit(2, 12), tens = digit(3, 11);
    if (units < 0 || tens < 0) return {};

    Packet pk{};
    pk[0] = ham::CODEWORDS[mag];
    pk[1] = ham::CODEWORDS[0];
    pk[2] = ham::CODEWORDS[units];
    pk[3] = ham::CODEWORDS[tens];
    for (int i = 4; i < 10; ++i) pk[i] = ham::CODEWORDS[nibble(header[i])];
    for (int i = 10; i < 42; ++i) pk[i] = textByte(header[i]);
    Page result;
    result.packets.push_back(pk);
    int matching = 0;
    for (int i = 0; i < 24; ++i) {
        const int at = lateHeader ?
            (i < 20 ? slot(frame + 1, i) : slot(frame + 2, i - 20)) :
            (i < 10 ? slot(frame, i + 10) : slot(frame + 1, i - 10));
        const auto& read = lines[at];
        if (!read.valid) continue;
        const int row = i + 1;
        matching += read.row == row && read.magazine == mag;
        pk[0] = ham::CODEWORDS[mag | ((row & 1) << 3)];
        pk[1] = ham::CODEWORDS[row >> 1];
        for (int j = 2; j < 42; ++j) pk[j] = textByte(read.bytes[j]);
        result.packets.push_back(pk);
    }
    return matching >= 13 ? std::move(result) : Page{};
}

} // namespace

void OnyxLive::clear()
{
    samples_.clear();
    copies_.clear();
    first_ = seen_ = -1;
    consecutive_ = 0;
    otherCni_ = otherRun_ = 0;
    reading_ = false;
}

std::vector<uint8_t> OnyxLive::feed(const uint8_t* frame, int64_t sourceFrame, int cni,
                                    const std::array<bool, 32>& enabled)
{
    if (cni == kCni) {
        seen_ = sourceFrame;
        if (consecutive_ < 3) ++consecutive_;
        otherCni_ = otherRun_ = 0;
    } else {
        if (cni != otherCni_) { otherCni_ = cni; otherRun_ = 0; }
        if (cni > 0) ++otherRun_;
        if (seen_ >= 0 && (otherRun_ >= 4 || sourceFrame - seen_ >= 25)) clear();
    }
    if (consecutive_ < 3) return {};
    if (first_ < 0) {
        samples_.resize(kSlotCount * kCopies * kSampleCount);
        copies_.assign(kSlotCount, 0);
        first_ = sourceFrame;
    }

    const int phase = (int)(sourceFrame % kPeriod);
    for (int l = 0; l < kLineCount; ++l) {
        const int index = kLines[l];
        const int at = slot(phase, l);
        if (!enabled[index] || copies_[at] == kCopies) continue;
        const uint8_t* raw = frame + index * kLineBytes;
        const float start = origin(raw);
        if (start < 0) continue;
        uint8_t blank[40];
        std::copy(raw + 65, raw + 105, blank);
        std::nth_element(blank, blank + 20, blank + 40);
        const float baseline = 55.f - blank[20];
        uint8_t* dest = samples_.data() + (at * kCopies + copies_[at]++) * kSampleCount;
        for (int n = 0; n < kSampleCount; ++n) {
            const float v = lerp(raw, kFirstSample + n + start - kOrigin) + baseline;
            dest[n] = (uint8_t)std::clamp((int)(v + .5f), 0, 255);
        }
    }

    if (sourceFrame - first_ + 1 < kPeriod * kCopies) return {};
    auto packets = recover();
    if (std::getenv("TR_DEBUG"))
        std::fprintf(stderr, "ONYX carousel: frame %lld, %zu packets\n",
                     (long long)sourceFrame, packets.size() / 42);
    first_ = sourceFrame + 1;
    std::fill(copies_.begin(), copies_.end(), 0);
    reading_ = reading_ || !packets.empty();
    return packets;
}

std::vector<uint8_t> OnyxLive::recover() const
{
    std::vector<Readout> slots(kSlotCount);
    std::array<float, kLineBytes> wave;
    for (int at = 0; at < kSlotCount; ++at) {
        const int count = copies_[at];
        if (count < kMinCopies) continue;
        wave.fill(55);
        const uint8_t* first = samples_.data() + at * kCopies * kSampleCount;
        for (int n = 0; n < kSampleCount; ++n) {
            uint8_t bin[kCopies];
            for (int c = 0; c < count; ++c) bin[c] = first[c * kSampleCount + n];
            const int q = (int)(.55f * (count - 1) + .5f);
            std::nth_element(bin, bin + q, bin + count);
            wave[kFirstSample + n] = bin[q];
        }
        const float start = origin(wave.data());
        if (start < 0) continue;
        for (float& y : wave) y = (y - 51.5f) / 135;
        auto& read = slots[at];
        const bool secondField = at % kLineCount >= 10;
        for (int b = 0; b < 42; ++b)
            for (int k = 0; k < 8; ++k)
                read.bytes[b][k] = bitScore(wave.data(), start + (24 + 8 * b + k) * kBit, secondField);
        const int a = nibble(read.bytes[0]), b = nibble(read.bytes[1]);
        read.magazine = a & 7;
        read.row = (a >> 3) | (b << 1);
        read.valid = true;
    }
    size_t bestPages = 0;
    std::vector<uint8_t> packets;
    for (int shift = 0; shift < 3; ++shift) {
        std::vector<uint8_t> candidate;
        size_t pages = 0;
        for (int n = 0; n < kPeriod; ++n) {
            if (n % 3 == 1) continue;
            auto page = pageAt(slots, n + shift, n % 3 == 0);
            if (page.packets.empty()) continue;
            ++pages;
            for (const auto& pk : page.packets) candidate.insert(candidate.end(), pk.begin(), pk.end());
        }
        if (pages > bestPages) {
            bestPages = pages;
            packets = std::move(candidate);
        }
    }
    return bestPages >= 22 ? packets : std::vector<uint8_t>{};
}
