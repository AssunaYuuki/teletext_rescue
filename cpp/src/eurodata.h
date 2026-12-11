#pragma once
// European WST teletext & X/31 data services (Live & VBI file decoding):
//   - Page 3DA VBI Web-Push (sub=0078 Win32 SYSTEMTIME sync, sub=0178 HTML/JPG/GIF/MID/TXT sites)
//   - RAI Telesoftware pages 880-899 (XOR 0xAA, 836 B/subpage: Totobit .TB, TESSARC .ARC, ARJ archives)
//   - RAI Legacy Telesoftware catalog & files pages 800-809 (XOR 40-byte keystream M)
//   - RAI 1 / RAI 3 Page 878 (ITALCOM interactive TV terminal: Hamming 8/4 high-nibble-first + CRC-16/XMODEM)
//   - RAI 1 X/31 mag=3 (CED BORSA MILANO real-time stock/FX feed: plaintext + Caesar mod-123 over [0x04..0x7E])
//   - Skydata X/31 mag=1 (RAI 1, RAI 3, NBC Europe: rotating 4-key XOR 0x8A/0x2F/0xBB/0x46)
//   - EuroNews X/31 mag=8 (Reuters interbank Forex feed + F1CAXXXX idle keepalive)
//   - Teletext Unlimited X/31 mag=3 binary datacast, BBC World X/31 mag=3 Intelfax test, RAI 1/30 test,
//     and service hex pages summary (1F0-1F3, 6EF, 4E9, 1DF, 5EF, ...)
// Also provides an offline Web Audio MIDI wrapper for extracted HTML websites containing .mid files so
// browsers play the MIDI soundtrack inline instead of triggering a file download.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct Find;

class EuroDataCollector {
public:
    EuroDataCollector();
    ~EuroDataCollector();
    EuroDataCollector(const EuroDataCollector& o);
    EuroDataCollector& operator=(const EuroDataCollector& o);

    // Feed one 42-byte WST packet (2-byte MRAG + 40-byte payload), in transmission order.
    void packet(const uint8_t* p, int64_t frame = 0);

    bool empty() const;
    uint64_t activityCount() const;   // monotonically increasing counter when interesting packets arrive

    // Exact date (YYYY-MM-DD) discovered by 3DA SYSTEMTIME or 3DA DOS timestamps ("" if none).
    std::string webPushDate() const;
    bool hasWebPush3DA() const;

    // Write extracted files into dir (if non-empty) and append Find entries to out.
    void emitFinds(std::vector<Find>& out, const std::string& where, const std::string& dir, bool writeFiles = true) const;

private:
    struct Impl;
    std::shared_ptr<Impl> d_;
};

// Scan an entire .t42 / .raw.t42 file into an EuroDataCollector.
EuroDataCollector euroDataOf(const std::string& t42Path);

// Add finds for an EuroDataCollector (shared by live.cpp and finds.cpp).
void addEuroDataFinds(std::vector<Find>& out, const EuroDataCollector& ed, const std::string& where,
                      const std::string& dir = "", bool writeFiles = true);

// If path is an .htm / .html file that references .mid files (or sits in a folder with .mid files),
// generates playable sibling HTML copy/copies (<name>.play.html) with embedded base64 Web Audio MIDI
// synthesizer (zero CORS issues on file://, no .mid download) and rewrites relative links between
// sibling .htm pages so browsing the whole site plays MIDI seamlessly. Returns path to playable HTML
// (or "" if not an HTML file with MIDI).
std::string makePlayableMidiHtml(const std::string& htmlPath, bool forceRebuild = false);
