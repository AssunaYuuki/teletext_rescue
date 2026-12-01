#pragma once
// Teletext (625-line WST) through a channel that bends the signal: fixed non-linear distortion and neighbour bits
// over many bit cells, so that every model with a linear channel (mlse.h, the tape decoder) reads mostly noise
// (ut1-1p1.vbi, UT-1 1996: 1010 nearly vanishes, the address of row 0 reads as row 4).
// The recording teaches itself: a table of the level for every pattern of M bits, the bits decided by Viterbi with
// the odd parity of the text bytes; every fourth frame is never trained on and tells how well it really reads.
// Addresses come from the order of the rows, headers from the part of their text that does not change, page
// numbers from all the copies of a page together. What stays in doubt is left out.
#include "vbifile.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct NlStats {
    int64_t frames = 0;                 // frames read (a long recording: its first part only)
    int lines = 0;                      // teletext lines read
    double badFirst = 0, badLast = 0;   // % of text bytes failing parity in the free reading of the frames not trained on
    double cleanLast = 0;               // % of those lines without a parity error
    int reseated = 0;                   // lines that were read a bit off, read again in the right place
    int split = 0;                      // pages whose header was lost, told by the rows starting again
    int headers = 0;                    // header lines found by their text (0 = by the address)
    int blocks = 0, groups = 0;         // transmissions of pages; different contents among them
    int numbered = 0;                   // contents whose page number is trusted
    int pages = 0;                      // different trusted page numbers
    int halvesAgree = 0, halvesTried = 0;   // contents with >= 4 copies: both halves of the copies give the same number
    int filled = 0;                     // rows a copy of a page lost, taken from its other copies
    int dropped = 0;                    // lines left out (address or page in doubt, rows 25-31)
    bool cancelled = false;
};

// rows = stored lines carrying teletext, starts = sample where the packet begins on each (within a bit or so).
// Returns the packets (42 bytes), page after page in the order of the recording; empty when nothing trustworthy came out.
// The parity of the text is forced by the decoder: it says nothing about the quality of these packets.
std::vector<uint8_t> nlReadTeletext(const std::string& path, const VbiGeometry& g, int64_t frames, const std::vector<int>& rows,
                                    const std::vector<double>& starts, int threads,
                                    const std::function<void(double, const std::string&)>& progress,
                                    const std::function<void(const std::string&)>& note,
                                    const std::atomic<bool>* cancel, NlStats& st);

// the result stands its own checks: enough pages, most contents numbered, the copies agree on the numbers
bool nlConvincing(const NlStats& st);

// The same live: the channel is learnt once from some seconds of the signal (in a thread of its own, half a minute to
// a minute of work), then only the new lines are read, and the pages found among the last minute's lines are given
// as they become complete. Not thread safe: one call at a time
using NlFrames = std::vector<std::shared_ptr<const std::vector<uint8_t>>>;   // whole frames (g.frameBytes() each)
class NlLive {
public:
    NlLive();
    ~NlLive();
    // threadStart: called by every thread started here (to lower its priority). Rows without teletext are left out
    bool learn(const VbiGeometry& g, const NlFrames& frames, const std::vector<int>& rows, const std::vector<double>& starts,
               int threads, void (*threadStart)(), const std::atomic<bool>* cancel, NlStats& st);
    void add(const NlFrames& frames, const std::atomic<bool>* cancel);          // the frames that came after them
    // packets of the transmissions with a trusted number not given yet; all = also the one still being received
    std::vector<uint8_t> take(bool all, const std::atomic<bool>* cancel, NlStats& st);
    double badNow(int frames) const;   // % of text bytes failing parity in the free reading of the last frames

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
