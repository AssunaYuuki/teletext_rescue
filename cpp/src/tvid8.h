#pragma once
#include "tvinform.h"
#include "vbifile.h"
#include <array>
#include <atomic>
#include <map>
#include <mutex>
#include <deque>
#include <cstring>

// SAA713x PAL file packets. One receiver per input, shared by all its VBI rows.
// The capture worker feeds the receiver. The finds window takes periodic snapshots.
class TviD8 {
public:
    static bool supported(const VbiGeometry& g);
    static int probe(const uint8_t* p, int n, int stride);
    void reset();
    // Read already sliced packets (including earlier Live sessions).
    bool loadLog(const std::string& path);
    void feed(const uint8_t* p, int row, int tv, int64_t frame, bool allow1, bool allow2);
    TviStream snapshot(const std::string& parent);
    uint64_t activity() const { return activity_.load(std::memory_order_relaxed); }
    struct Status { std::string name; int packets; double good; };
    std::map<int, Status> labels(int64_t now);
private:
    using Packet = std::array<uint8_t,22>;
    struct Block { std::array<uint8_t,13> data; int votes=1; };
    struct File {
        std::map<int,Block> blocks;
        std::map<int,std::vector<Block>> alternatives;
        std::map<int,int> sizes;
        int conflicts=0, last=-1, beforeLast=-1;
        bool lastNew=false;
        bool dirty=true;
        TviFile saved;
    };
    struct Line {
        int tv=0, hits=0, slow=0;
        int64_t at=-1000, slowAt=-1000;
        std::string slowPending;
        std::deque<int64_t> recent;
        std::vector<std::pair<int64_t,Packet>> pending;
    };
    std::mutex lock_;
    std::map<int,Line> lines_;
    std::map<int,File> files_;
    using Word = std::array<uint8_t,10>;
    struct SlowFrame {
        Word a{},b{},c{},d{},h5{},h6{},header{},h8{};
        int lineA=0,lineB=0,lineC=0,lineD=0;
        bool sync=false;
        int index() const {return a[0] ? (a[1]&127)+128*a[2] : -1;}
        bool gif() const {return !std::memcmp(a.data()+4,"GIF8",4);}
    };
    std::map<int64_t,SlowFrame> slowFrames_;
    std::vector<TviFile> slowSaved_;
    size_t slowDone_=0;
    void slowRow(int64_t frame,int tv,const char* bits);
    void slowFiles(TviStream& s);
    size_t blockCount_=0, count_=0, slowCount_=0;
    std::atomic<uint64_t> activity_{0};
    std::string path_, log_, slowLog_;
    size_t written_=0, slowWritten_=0;
    void accept(const Packet& a, int tv, int64_t frame);
    static bool slice(const uint8_t* p, Packet& packet);
    TviFile save(int id, const File& f, int size);
};
