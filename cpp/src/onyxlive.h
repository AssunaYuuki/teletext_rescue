#pragma once

#include <array>
#include <cstdint>
#include <vector>

// A fallback for the weak 54-frame ONYX carousel on 35.47 MHz Bt8x8 captures.
// It takes complete cycles of the signal and returns ordinary 42-byte WST packets.
class OnyxLive {
public:
    void clear();
    bool collecting() const { return first_ >= 0; }
    bool reading() const { return reading_; }
    std::vector<uint8_t> feed(const uint8_t* frame, int64_t sourceFrame, int cni,
                              const std::array<bool, 32>& enabled);

private:
    std::vector<uint8_t> recover() const;

    std::vector<uint8_t> samples_;
    std::vector<int> copies_;
    int64_t first_ = -1;
    int64_t seen_ = -1;
    int consecutive_ = 0;
    int otherCni_ = 0;
    int otherRun_ = 0;
    bool reading_ = false;
};
