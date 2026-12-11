#pragma once
#include "silentradio.h"
#include <cstdint>
#include <string>
#include <vector>

// a caption line with the frame it came on the screen and the frame it went (end = -1: not known yet)
struct CaptionCue {
    int64_t frame = 0, end = -1;
    std::string svc, text;   // "CC1" .. "CC4", "T1" .. "T4"
};

// One cell of the 15x32 EIA-608-B screen.
// Color indices follow CEA-608-B table: 0=white, 1=green, 2=blue, 3=cyan, 4=red, 5=yellow, 6=magenta, 7=black.
struct CcCell {
    char32_t ch = U' ';
    uint8_t fg = 0;         // 0..7 (0 = white)
    uint8_t bg = 7;         // 0..7 (7 = black)
    uint8_t attr = 0;       // bit0=italic, bit1=underline, bit2=flash, bit3=bg_semitransparent, bit4=empty(no box)
};
constexpr uint8_t kCcItalic    = 1 << 0;
constexpr uint8_t kCcUnderline = 1 << 1;
constexpr uint8_t kCcFlash     = 1 << 2;
constexpr uint8_t kCcSemiBg    = 1 << 3;
constexpr uint8_t kCcEmpty     = 1 << 4;

enum class CcMode : uint8_t { Unknown = 0, PopOn, RollUp, PaintOn, Text };
const char* ccModeName(CcMode m);
uint32_t ccColorRgb(uint8_t idx);   // 0xRRGGBB for EIA-608 color index 0..7

struct CcScreenSnap {
    int64_t frame = 0, end = -1;
    std::string svc;                // "CC1".."CC4", "T1".."T4"
    CcMode mode = CcMode::Unknown;
    std::vector<CcCell> cells;      // 15 * 32 = 480 cells, row-major
};

// Interactive television trigger: ATVEF / WebTV (EIA-746-A, NTSC T2) or EACEM (Teletext).
struct VbiTrigger {
    int64_t frame = 0;
    std::string source;             // e.g. "ATVEF/WebTV (T2)", "EACEM (Teletext mag 1)"
    std::string url;
    std::string name;               // [n:...]
    std::string expires;            // [e:...]
    std::string script;             // [s:...]
    std::string type;               // [t:...]
    std::string view;               // [v:...]
    std::string raw;
    bool checksumOk = false;
    int copies = 1;
};

// Parse ATVEF / WebTV / EACEM "<URL>[attr:val]...[XXXX]" triggers from text (RFC 1071 16-bit checksum verified).
void extractTriggersFromText(const std::string& text, const std::string& source, int64_t frame,
                             std::vector<VbiTrigger>& out, bool requireChecksum = true);
std::string triggerLine(const VbiTrigger& t);

// EIA-608 closed captions (line 21 field 1) and XDS (line 21 field 2).
// bytes holds pairs as received, parity bit included.
// firstChannel: 1 for field 1 (CC1/CC2), 3 for field 2 (CC3/CC4).
// frames (one per byte pair): the frame each pair came in; with cues, every line also goes there with its frame.
// screens: optional 15x32 rendered screen snapshots (Pop-on, Roll-up, Paint-on, Text with PAC/colors/italics/underline).
// triggers: optional ATVEF / WebTV triggers extracted from T1..T4.
void ccDecodeCaptions(const std::vector<uint8_t>& bytes, std::vector<std::string>& lines, int firstChannel = 1,
                      const std::vector<int64_t>* frames = nullptr, std::vector<CaptionCue>* cues = nullptr,
                      std::vector<CcScreenSnap>* screens = nullptr, std::vector<VbiTrigger>* triggers = nullptr);
void ccDecodeXds(const std::vector<uint8_t>& bytes, std::vector<std::string>& lines);
// XDS packets with a good checksum (finds which field really is field 2).
int ccCountXds(const std::vector<uint8_t>& bytes);
double ccParityRatio(const std::vector<uint8_t>& bytes, const std::vector<uint8_t>& valid);
// stretches of 4 s whose bytes are mostly not 7 bits + odd parity become nulls (0x80); -> number of good stretches,
// share = part of the stream they cover. For a recording that changes channels: captions on some, noise on others
int ccKeepGoodStretches(std::vector<uint8_t>& bytes, const std::vector<uint8_t>& valid, double* share);

// Silent Radio: see silentradio.h
