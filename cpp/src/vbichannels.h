// Recordings of several channels one after another (a tape that went through the satellite channels, a capture
// that kept running while the channels were switched): every frame is told by what the channel itself sends
// - the station name in the teletext page headers, the network code of packet 8/30 (NI) and of VPS (CNI) - and
// the recordings are cut into channels. The parts of one channel with one date, from all the recordings given
// (two captures of one tape, several tapes), are glued into one recording: the decoder gets every copy of the
// carousel at once. Each glued recording is decoded, its character set taken from the network's country and the
// national option of its pages, and its pages written as text. A channel whose page headers were not captured
// (they ran on a line the card did not take) gets its pages rebuilt from the rows alone.
// Stretches with no sign of a channel (no teletext, no VPS) long enough to be a recording are kept apart as
// unknown_A, unknown_B ... (the same set of VBI lines = the same letter, also across the recordings).
#pragma once
#include "vbisplit.h"
#include <atomic>
#include <functional>
#include <string>
#include <array>
#include <map>
#include <vector>

struct ChanOptions {
    bool gpu = true;
    bool decode = true;        // decode every glued channel (false: only cut and glue)
    bool again = false;        // decode the source recordings again even where results exist
    bool scanOnly = false;     // only tell the parts and the groups (nothing written)
    bool keepVbi = true;       // keep the glued .vbi after decoding (false: only its results folder stays)
    bool russianMode = false;  // Russian channels: MLSE VHS scan, TELEINF section merging, body-row dates & clock-jump splitting
    double gapSec = 2.0;       // frames of one channel with less than this of nothing between them are one part
    double minUnknown = 20;    // a stretch with no channel this long (s) is a recording of its own (unknown_X)
    std::function<void(const std::string &)> log;
    std::atomic<bool> *cancel = nullptr;
};

struct ChanPart {
    std::string rec;                  // the recording
    int64_t start = 0, end = 0;       // frames [start, end)
    double fps = 25;
    std::string channel, date;        // name, YYYY-MM-DD ("" = no date known)
    std::string key;                  // what parts are glued by: C:<VPS CNI>, N:<8/30 NI>, H:<header station>, U:<letter>
    std::string why;                  // what told the channel and the date
    std::vector<float> sig;           // unknown parts: the line fingerprint (to match across recordings)
    std::string hdr;                  // the station its page headers name most ("" none)
    std::string nearDate;             // the date of the parts around it (within a minute), for a part with none
    bool confirmed = false;           // told by its own VPS / 8/30 readings, not by the header alone
    std::string country;              // ISO letters of the network's country ("" unknown)
    int64_t frameBytes = 0;           // bytes a frame in the recording (parts of different layouts are not glued)
    std::string info;                 // the .info line of the layout
    int vitcStart = -1, vitcEnd = -1; // VITC time-of-day in seconds (when present), for matching across captures
};

struct ChanGroup {
    std::string name, date, folder;   // folder = <name>_<date>
    std::vector<ChanPart> parts;
    std::string vbi, results;         // the glued recording, its results folder
    std::string mergedDir;            // non-empty when merged from multiple recordings / aliases (Объединено)
    std::string charset, note;
    int pages = 0, subpages = 0, headerless = 0;
    int64_t frames = 0;
};

// one recording: decoded (or its saved results taken), read once more for VPS and the line fingerprint, cut
bool chanScan(const std::string &rec, const ChanOptions &o, std::vector<ChanPart> &parts, std::string &err);
// the parts of all the recordings -> one group per channel and date
std::vector<ChanGroup> chanGroups(std::vector<ChanPart> parts);
// glues, decodes, writes the pages and channels.txt into outDir
bool chanBuild(std::vector<ChanGroup> &groups, const std::string &outDir, const ChanOptions &o, std::string &err);
// all of it
bool chanRun(const std::vector<std::string> &recs, const std::string &outDir, const ChanOptions &o, std::string &err);

// the character set family for a teletext project ("latin", "latin_e", "latin_tr", "latin_bal", "cyr2", ...):
// country = ISO letters of the network ("PL", "TR", "DE", ...; "" unknown). Writes it into project.json and
// returns it ("" = left as it was)
std::string ttSetCharset(const std::string &project, const std::string &country);
// the pages of a teletext project as text, each page in its own national set: <dir>/<page>[_<n>].txt and all.txt
int ttWriteTextPages(const std::string &project, const std::string &dir);
// pages of a stream whose page headers (row 0) were not captured: rows of one page come in rising order within a
// magazine; the repeats of the carousel are matched by their rows and voted. -> pages written into dir
int ttHeaderlessPages(const std::string &t42, const std::string &dir, const std::string &charset, int national, std::string *summary = nullptr);

// shared with the live capture (live.cpp), which keeps the pages of every channel of a tape apart:
// the station a page header names ("100 TELEVIDEO Me 14 Mag 08:34:02" -> "TELEVIDEO"; "" = none or a misread
// character '?' in it), letters and digits only in capitals, the country of a network code (8/30 NI in the
// corrected byte order, VPS CNI: ISO letters, "" unknown) and the character set family of a country ("" unknown)
std::string headerStation(const std::string &h, int page);
std::string squeeze(const std::string &s);
std::string niCountry(int ni);
std::string cniCountry(int cni);
std::string countryCharset(const std::string &country);

// the pages of packets whose page headers were not captured (ttHeaderlessPages without the files): magazine 1-8,
// place in its carousel (1..), copies voted, rows 1-23 as 7-bit codes (the strongest reading of every character)
struct HeaderlessPage {
    int magazine = 0, index = 0, copies = 0;
    std::map<int, std::array<uint8_t, 40>> rows;
};
std::vector<HeaderlessPage> ttHeaderlessFrom(const uint8_t *t42, size_t bytes, std::string *summary = nullptr);
// a stream that lost its page headers: rows 1-23 many, headers few (as the recordings are judged)
bool ttHeadersLost(const uint8_t *t42, size_t bytes);
