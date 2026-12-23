#pragma once
// Data that is sent as 525-line teletext but is not meant for display: how it is packed, whoever sends it. Services that
// have nothing to do with each other share these two forms (seen on the recordings of WTBS Atlanta, 1982-89); what one of
// them is belongs in a file of its own: stargate.h (Usenet news), wirecopy.h (news wires), pricedata.h (prices).
// A page or a channel is named after a service only where its data names it.
//
// Data pages (seen in magazine 3, 1986-89). Row 0 (after its 8 Hamming bytes) and rows 1-23 are 760 bytes, odd parity:
//   bytes 0-15   4 x 4 grid, every row and column XOR to 7F:  nn cc 00 | counter (3) | 0E 00 51 | checks
//                nn: bits 0-4 the side n of the data grids, bits 5-6 the page's number in its sequence (0-3)
//                cc: bits 0-5 grids with data, bit 6: a page of the counter (3F0, 360)
//   bytes 16-..  728 / n^2 grids of n x n bytes, sent by rows in turn: row 0 of every grid, row 1 of every grid ..
//                The last byte of a row and the last row are checks (XOR 7F), so n - 1 squared are data.
// n = 11: data (600 bytes a page); n = 19: filler and test patterns. A page is sent again now and then under the
// same number. On the tapes of 18-29 May 1987 a transmission has only its odd or only its even rows.
//
// Data channels (seen in magazine 8, 1984-87): page headers that no rows follow; the page number is the channel. Pages for
// the screen may be in the same magazine. The 24 bytes after the 8 Hamming ones, odd parity:
//   type (Hamming 8/4, as the number of the subchannel and of the packet), data, a byte that says nothing
//   type F: subchannel, number of the packet 0-7, 20 characters; sent twice. Types 0 and 1: 22 bytes with no number
// The slower form of 525-line teletext (slowwst.h) has such channels in magazine 2.
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

struct Find;

constexpr char kWstLost = '\xFF';        // a byte that was not received (the data is 7-bit)

struct WstDataPage {                     // the data of one transmission, or of several copies of it
    int64_t at = 0, end = 0;             // place of the first and the last copy in the stream, packets
    int seq = 0;                         // its number 0-3
    std::string data;
    std::vector<char> good;              // by grid: its checks are right
};

struct WstChannel {
    int page = 0, type = 0, sub = 0;     // type 0, 1 or 15; sub: of type 15 only
    std::string data;
    int packets() const { return (int)(data.size() / (type == 15 ? 20 : 22)); }
};

class WstDataPages {
public:
    void packet(const uint8_t* p);       // every packet of a .t34 stream (34 bytes) in order
    void finish();                       // after the last one
    const std::map<int, std::vector<WstDataPage>>& pages() const { return pages_; }   // by page number (0x314)
    const std::vector<WstChannel>& channels() const { return channels_; }
    bool empty() const { return pages_.empty() && channels_.empty(); }
    void onlyData(int mag) { dataMag_ = mag; }   // the magazine of the channels, when not 8
    bool noisy() const { return dataMag_ != 0; }   // from the slower signal: many characters are wrong
    void dropMisread();
    void drop(int page);
    bool has(int page) const;
private:
    struct Tx { int64_t at = 0; int page = -1; std::vector<uint8_t> b; std::vector<char> known; int rows = 0, last = 0; };   // 760 bytes
    struct Head { int page; std::array<uint8_t, 24> b; bool alone; };
    void close(int m);
    Tx open_[8];
    std::map<int, std::vector<Tx>> waiting_;   // halves waiting for the other rows
    std::map<int, std::vector<WstDataPage>> pages_;
    std::vector<Head> heads_[8];
    Head head_[8];                       // the last header, until it is known that no rows follow it
    bool headOpen_[8] = {false};
    std::vector<WstChannel> channels_;
    int64_t n_ = 0;
    int dataMag_ = 0;
};

// a row 0 of 525-line teletext that begins a data page (34 bytes)
bool wstDataHeader(const uint8_t* p);
WstDataPages wstDataOf(const std::string& t34);
// the channels of the slower signal (slowwst.h); those that the ordinary one has in magazine 8 as well are left out
// clean: file of its packets read from a raw capture at their own rate, if there is one
WstDataPages wstSlowDataOf(const std::string& t34, const WstDataPages& ordinary, const std::string& clean = "");

// the data of pages in a row, kWstLost where one is missing in between
std::string wstStream(const std::vector<WstDataPage>& pages);
// as text: CR LF and CR -> LF, controls left out, what did not come marked: ? or [...]
std::string wstPlain(const std::string& s);

// files of finds, written into dir ("" = only listed)
struct WstFindFiles {
    std::string dir;
    std::map<std::string, int> used;
    void write(Find& x, const std::string& stem, const std::string& ext, const std::string& data);
};
std::vector<std::string> wstLines(const std::string& data);

// All that was found, every service by its own reader. folder: the name of the folder for a kind of files ("teletext_data_files")
// -> its path, "" = only listed
void addWstDataFinds(std::vector<Find>& out, const WstDataPages& s, const std::string& where,
                     const std::function<std::string(const std::string&)>& folder);
