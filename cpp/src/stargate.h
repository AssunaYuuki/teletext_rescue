#pragma once
// Stargate: Usenet news sent by satellite in the teletext of WTBS Atlanta, an experiment of 1984-88 (first tape here November
// 1984, last one 1988). Only Usenet articles and Stargate's own messages are its; the other data beside them (wstdata.h) is of
// other services.
// 1986 on, data page 314 carries packets: "|1 " checksum (5) kind (1) ' ' offset (5) ' ' length (5) ' ' time (9, Unix), the
// data (LF sent as CR LF), ten 1E, CR LF. The checksum is that of Unix sum(1) over everything after the kind. Kinds:
// 0 = start of a file ("size name checksum owner"), 1 = its first sending, 2 = the second, 9 = the end ("name checksum").
// On the tape of October 1986 the page has messages without packets.
// Before that (November 1984, February 1985): data channel 859, "***STARGATE***  [84]  date", an empty line, the article.
#include "wstdata.h"

struct StargateFile {
    std::string name;                    // as announced: number of the article ("34086") or "news.7.shar"
    int page = 0;                        // 0x314
    int64_t size = -1;                   // announced; -1 = neither the start nor the end came
    int sum = -1;                        // announced checksum of the whole file
    int64_t time = 0;                    // when it was sent (Unix time)
    std::map<int64_t, std::string> pieces;   // by offset
    std::map<int64_t, std::string> doubtful;   // packets whose checksum is wrong: used where no other came
    int64_t have = 0;                    // bytes received
    int64_t doubt = 0;                   // of them from doubtful packets
    bool complete = false;               // every byte came and the checksum is right
    std::string data;                    // the file; lines that tell what is missing in place of the gaps
    int breaks = -1;                     // of channel 859: places where packets are missing (no size or checksum is sent)
    std::string sent;                    // and its date as the message says it
    std::string newsgroups, subject, from, date;   // of a Usenet article
};

bool isStargate(const WstChannel& c);
bool isStargate(const std::vector<WstDataPage>& pages);   // they carry its packets
std::vector<StargateFile> stargateFiles(const WstDataPages& s);

class StargateFinds {
public:
    explicit StargateFinds(const std::string& dir) { files_.dir = dir; }   // "" = only listed
    void add(std::vector<Find>& out, const WstDataPages& s, const std::string& where);
    // a text of a page or channel without packets: added if it is of Stargate
    bool addText(std::vector<Find>& out, Find& x, const std::string& where, int page, const std::string& data);
private:
    WstFindFiles files_;
};
