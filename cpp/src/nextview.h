#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

struct NextviewChannel {
    std::string name;
    int cni = 0, days = 0, alphabet = 0;
    bool operator==(const NextviewChannel&) const = default;
};

struct NextviewProgramme {
    int channel = 0, block = 0, mjd = 0, start = 0, stop = -1;  // UTC minutes within the day
    std::string title;
    bool operator==(const NextviewProgramme&) const = default;
};

struct NextviewGuide {
    std::string provider;
    int page = 0, currentChannel = -1;
    std::array<int, 2> versions{};
    int navigationAnnounced = 0;
    size_t navigationReceived = 0;
    bool mipAdvertised = false;
    std::vector<NextviewChannel> channels;
    std::vector<NextviewProgramme> programmes;
    bool operator==(const NextviewGuide&) const = default;
};

class NextviewDecoder {
public:
    void block(int page, int app, const uint8_t* data, size_t size);
    size_t guideCount(const std::set<int>& mipPages) const;
    std::vector<NextviewGuide> guides(const std::set<int>& mipPages) const;
    void merge(NextviewDecoder&& other);

private:
    struct Candidate {
        NextviewGuide guide;
        int nameErrors = -1;
        std::set<int> navigation;
        std::map<std::tuple<int, int, int, int>, std::pair<std::vector<uint8_t>, int>> programmes;
    };
    bool isGuide(const std::pair<int, int>& key, const Candidate& candidate, const std::set<int>& mipPages) const;
    std::map<int, std::set<int>> epgApps_;  // Bundle Information per transport page
    std::map<std::pair<int, int>, Candidate> candidates_;
};

std::string nextviewSummary(const NextviewGuide& guide);
std::string nextviewDate(int mjd);
std::string nextviewClock(int minutes);
std::vector<std::string> nextviewText(const NextviewGuide& guide);
