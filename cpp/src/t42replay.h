#pragma once
#include "vbifile.h"
#include "nabts/teletext.h"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

// .t42 can hold every VBI slot (including zero padding) or only the lines
// actually received. Count slots between changes of the broadcast clock.
class T42Replay {
    std::ifstream in_;
    int64_t slots_ = 0, next_ = 0;
    int rate_ = 0;
    static int clockOf(const uint8_t* p) {
        if (ham::dec[p[0]] < 0 || ham::dec[p[0]] >= 8 || ham::dec[p[1]] != 0) return -1;
        for (int i = 2; i < 10; ++i) if (ham::fix[p[i]] < 0) return -1;
        char s[8];
        for (int i = 0; i < 8; ++i) {
            if (!(popcount8(p[34+i]) & 1)) return -1;
            s[i] = p[34+i] & 127;
        }
        auto pair = [&](int i) {
            return s[i] >= '0' && s[i] <= '9' && s[i+1] >= '0' && s[i+1] <= '9'
                ? 10*(s[i]-'0') + s[i+1]-'0' : 100;
        };
        // HH:MM:SS, HH.MM.SS and IDENT's colour control + HHMM:SS.
        if (s[5] != ':' && s[5] != '.') return -1;
        int h = pair(s[2] == s[5] ? 0 : 1), m = pair(3), sec = pair(6);
        return h < 24 && m < 60 && sec < 60 ? 3600*h + 60*m + sec : -1;
    }
    int64_t offset(int64_t frame) const { return std::min(slots_, frame * rate_ / 25); }
public:
    VbiGeometry geom;
    std::string info;
    bool open(const std::string& path, std::string& err) {
        in_ = std::ifstream(std::filesystem::u8path(path), std::ios::binary | std::ios::ate);
        if (!in_) { err = "cannot open T42 stream"; return false; }
        slots_ = int64_t(in_.tellg()) / 42;
        // Discard only the empty tail. Zeros inside the stream take time.
        std::vector<uint8_t> buf(4096 * 42);
        while (slots_) {
            auto count = std::min<int64_t>(slots_, 4096);
            in_.seekg((slots_ - count) * 42);
            if (!in_.read((char*)buf.data(), count * 42)) { err = "cannot read T42 stream"; return false; }
            auto end = buf.begin() + count * 42;
            while (end != buf.begin() && !end[-1]) --end;
            slots_ -= count;
            if (end != buf.begin()) { slots_ += (end - buf.begin() + 41) / 42; break; }
        }
        if (!slots_) { err = "no complete non-empty T42 packets"; return false; }
        in_.seekg(0);
        int last = -1, changed = -1;
        std::vector<int> rates;
        uint8_t p[42];
        bool padded = false;
        for (int i = 0; i < std::min<int64_t>(slots_, 90000) && rates.size() < 90; ++i) {
            if (!in_.read((char*)p, 42)) { err = "cannot read T42 packet"; return false; }
            if (!p[0] && !p[1]) padded = true;
            int t = clockOf(p);
            if (t < 0 || t == last) continue;
            if (changed >= 0 && t == (last+1)%86400 && i-changed <= 1000) rates.push_back(i-changed);
            changed = i;
            last = t;
        }
        bool timed = rates.size() >= 4;
        rate_ = padded ? 900 : 400;
        if (timed) {
            std::sort(rates.begin(), rates.end());
            rate_ = rates[rates.size()/2];
        }
        geom = {};
        geom.linesPerFrame = 0; // no analog samples or physical line numbers
        geom.pal = true;
        geom.lineRate = 15625;
        geom.fastRate = 444;
        geom.frames = (slots_ * 25 + rate_ - 1) / rate_;
        info = path.substr(path.find_last_of("/\\") + 1) + fmt(" (T42, %d slots/s, %s)", rate_, timed ? "header clock" : "estimated");
        in_.seekg(0);
        next_ = 0;
        return true;
    }
    bool read(int64_t frame, std::vector<uint8_t>& out) {
        if (frame < 0 || frame >= geom.frames) return false;
        auto first = offset(frame);
        if (next_ != first) in_.seekg(first*42);
        next_ = offset(frame+1);
        out.resize((next_-first)*42);
        return out.empty() || bool(in_.read((char*)out.data(), out.size()));
    }
    template<class Running, class Counter, class Callback>
    void play(Running& running, Counter& fields, Counter& loops, const Callback& deliver) {
        std::vector<uint8_t> buf;
        auto next = std::chrono::steady_clock::now();
        int64_t f = 0;
        while (running && read(f, buf)) {
            fields += 2;
            bool end = ++f == geom.frames;
            if (deliver) deliver(buf.data(), buf.size(), end);
            if (end) { f = 0; ++loops; }
            next += std::chrono::milliseconds(40);
            next = std::max(next, std::chrono::steady_clock::now());
            std::this_thread::sleep_until(next);
        }
    }
};
