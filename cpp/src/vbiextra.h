#pragma once
// Additional VBI & broadcast service detectors:
//   - LaserDisc VBI: Philips Code (IEC 60857, 24-bit Manchester on lines 16-18) + NTSC White Flag (line 11)
//   - GCR: Ghost Cancellation Reference (ITU-R BT.1124 PAL line 318 / Philips-ClearVision NTSC line 19/282)
//   - Short WST-clocked VBI Cue / ID / Ad-Insertion packets (6.9375 MHz, 55 55 27, <42 B — e.g. NTV L20/332, TNS/cue)
//   - PALplus (ETS 300 731) WSS interpretation
//   - V-Chip parental ratings (CEA-608 XDS Class 0x01 Type 0x05)
//   - Wink Communications (ICAP) interactive trigger detection
//   - D2-MAC / B-MAC wideband VBI line-625 duobinary burst indicator
#include <cstdint>
#include <string>
#include <vector>

// ---- LaserDisc VBI (IEC 60857 Philips Code + White Flag)
struct LdVbiFrame {
    int64_t frame = 0;
    uint32_t code16 = 0, code17 = 0, code18 = 0;
    bool has16 = false, has17 = false, has18 = false;
    bool whiteFlag = false;
};
bool ldPhilipsRead(const float* y, int n, double fs, uint32_t& code24);
bool ldWhiteFlagRead(const float* y, int n);
std::string ldPhilipsDecode(uint32_t code24);
std::vector<std::string> ldVbiReport(const std::vector<LdVbiFrame>& frames, int64_t totalFrames);

// ---- Ghost Cancellation Reference (GCR: ITU-R BT.1124 PAL / Philips NTSC)
struct GcrInfo {
    bool found = false;
    int lineNo = 0, field = 0;
    std::string standard;   // "ITU-R BT.1124 (PAL GCR)" or "Philips/ClearVision (NTSC GCR)"
    double score = 0.0;     // 0..1
    double echoDb = 0.0;    // estimated strongest echo level relative to main pulse (dB, negative = cleaner)
    std::string summary;
};
bool gcrProbeLine(const float* y, int n, double fs, bool pal, double& scoreOut, double& echoDbOut);

// ---- Short WST-clocked VBI Cue / ID / Ad-Insertion packets (6.9375 MHz, 55 55 27, 8..38 bytes)
struct VbiCuePacket {
    int64_t frame = 0;
    int lineNo = 0, field = 0;
    std::vector<uint8_t> bytes;   // LSB-first bytes including 55 55 27
};
bool vbiCueRead(const float* y, int n, double fs, std::vector<uint8_t>& outBytes);
struct VbiCueSummary {
    int lineNo = 0, field = 0;
    int64_t count = 0;
    size_t uniquePackets = 0;
    size_t byteLen = 0;
    std::string headline;
    std::vector<std::string> report;
};
VbiCueSummary vbiCueAnalyse(const std::vector<VbiCuePacket>& pkts, int64_t totalFrames, double fps, int lineNo, int field);

// ---- V-Chip (CEA-608 XDS Content Advisory, bytes c1, c2)
std::string vchipDecode(uint8_t c1, uint8_t c2);

// ---- Wink Communications / ICAP trigger check in text/CC/NABTS
bool winkCheckLine(const std::string& text, std::string& summaryOut);

// ---- D2-MAC / B-MAC duobinary burst probe (wideband captures)
bool macVbiProbe(const float* y, int n, double fs);

// ---- Teletext TV-Guide page parser -> NextviewGuide (so regular TV listings open in the EPG viewer)
struct NextviewGuide;
struct TtGuidePage {
    int page = 0;                 // decimal page number (e.g. 300..399, 600..699)
    std::string header;           // row 0 text
    std::vector<std::string> rows; // rows 1..23 text
};
bool parseTeletextTvGuidePages(const std::vector<TtGuidePage>& pages, NextviewGuide& outGuide, const std::string& fallbackChannel = "");
bool parseTeletextTvGuide(const std::string& projectDir, NextviewGuide& outGuide);
