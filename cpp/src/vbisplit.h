// Splitting a long VBI recording that holds several recordings one after another (channels switched while
// the card kept recording) into parts. Each channel has its own set of VBI lines with a signal (teletext,
// test lines, captions...), so the per-line level and spread of every frame make a fingerprint; a part ends
// where the fingerprint of the seconds before differs from that of the seconds after. Short stretches between
// two parts are channel switching / tuning. Parts with the same fingerprint get the same letter (the same
// channel). The list can be changed by hand (window "Split a recording", or the text file <rec>_segments.txt,
// the same format as vbi_split.py) and the file is cut frame by frame, the bytes unchanged.
#pragma once
#include "vbifile.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct SplitFeatures {
    std::string path;
    VbiGeometry geom;
    int64_t frames = 0;
    int lines = 0;            // stored lines per frame in the file
    int64_t frameBytes = 0;   // bytes per frame in the file
    double fps = 25;
    std::vector<float> mean, sd;   // frames x lines: level and spread of each stored line (0..255)
};

struct SplitParams {
    double threshold = 5;   // how strong a change makes a cut (smaller: more cuts)
    double window = 3;      // seconds compared before / after a frame
    double minLen = 20;     // a part shorter than this (s) is switching
    double same = 1.2;      // fingerprints closer than this are the same channel (same letter)
    double maxGap = 10;     // switching shorter than this (s) between two parts of one channel is glued over
};

struct SplitSegment {
    int64_t start = 0, end = 0;   // frames [start, end)
    bool record = true;           // false: switching / tuning
    std::string group;            // channel letter ("" for switching)
    std::string name;             // file name of the part (without .vbi)
    bool use = true;              // cut it
    bool named = false;           // name given by hand (kept by splitRename)
};

// reads the whole recording once (progress 0..1); false with err when it cannot
bool splitScan(const std::string &path, VbiFormat force, SplitFeatures &f, const std::function<void(double)> &progress,
               std::atomic<bool> *cancel, std::string &err);
// the parts; score (optional) = strength of change at each frame
std::vector<SplitSegment> splitDetect(const SplitFeatures &f, const SplitParams &p, std::vector<float> *score = nullptr);
// fingerprint of frames [s, e) as one hex digit a line (spread / 6), for the list
std::string splitSignature(const SplitFeatures &f, int64_t s, int64_t e);
// a letter for each record part by its fingerprint (after a hand change)
void splitRegroup(const SplitFeatures &f, std::vector<SplitSegment> &segs, double same);
void splitRename(std::vector<SplitSegment> &segs);   // 01_channel_A, 02_switching ... (not the named ones)

std::string splitTime(int64_t frame, double fps);   // 1:02:03.40
// 1:02:03.4, 12:30, 750s, 18750f, end; -1 = not a time
int64_t splitParseTime(const std::string &t, double fps, int64_t frames);

std::string splitListPath(const std::string &rec);   // <rec without extension>_segments.txt
std::string splitPartsDir(const std::string &rec);   // <rec without extension>_parts
bool splitWriteList(const std::string &listPath, const SplitFeatures &f, const std::vector<SplitSegment> &segs, std::string &err);
// unchecked lines (starting with #) come back with use = false only when keepUnused
bool splitReadList(const std::string &listPath, const SplitFeatures &f, std::vector<SplitSegment> &segs, bool keepUnused, std::string &err);

// copies frames [s, e) of the recording to dst (and <rec>.lines next to it, when there is one)
bool splitCut(const SplitFeatures &f, int64_t s, int64_t e, const std::string &dst, const std::function<void(double)> &progress,
              std::atomic<bool> *cancel, std::string &err);
// cuts every part with use set into dir (made when missing); returns the files written
std::vector<std::string> splitCutAll(const SplitFeatures &f, const std::vector<SplitSegment> &segs, const std::string &dir,
                                     const std::function<void(int part, int parts, double)> &progress, std::atomic<bool> *cancel,
                                     std::string &err);
