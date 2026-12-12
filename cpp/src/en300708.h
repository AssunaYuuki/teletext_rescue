#pragma once
// ETSI EN 300 708 teletext data broadcasting decoders & EN 300 231 / EACEM stream analysis:
//   - IDL Format A (EN 300 708 §6.5): generic independent data line packets X/30-X/31 with CRC-16 (0x8940)
//   - IDL Format B (EN 300 708 §6.8): format-B data packets (FT & 3 == 1)
//   - PFC — Page Format Clear (EN 300 708 §4): binary blocks up to 2048 B (incl. NexTView EPG)
//   - Packet 8/30 Format 2 — PDC (EN 300 231): CNI, PIL, LCI 0..3, PTY, PCS audio, status
//   - EACEM Teletext interactive triggers (<http://...>[...][XXXX])
#include "vbicodes.h"
#include "textservices.h"
#include "nextview.h"
#include <cstdint>
#include <map>
#include <string>
#include <vector>

struct IdlStream {
    int channel = 0;         // 0..15 (packet 30/31 channel = mag | ((row&1)<<3))
    int format = 0;          // 1 = Format A, 2 = Format B
    uint32_t spa = 0;        // Format A SPA (up to 24 bits) or Format B AI
    int spaLen = 0;
    int64_t packets = 0;
    int64_t crcOk = 0;
    int64_t repeats = 0;
    int64_t lost = 0;
    bool dependent = false;
    std::vector<uint8_t> data;           // assembled payload (capped at 512 KB)
    std::vector<std::string> textLines;  // readable ASCII/UTF-8 runs (if text-like)
    // internal stream tracking
    int prevCi = -1;
    int prevRi = -1;
};

struct PfcBlock {
    int pgno = 0;            // hex page number, e.g. 0x1DF
    int stream = 0;          // 0..15
    int appId = 0;           // 0..31
    std::vector<uint8_t> data;
    int copies = 1;
};

struct PfcStream {
    int pgno = 0;
    int stream = 0;
    int64_t packets = 0;
    int64_t blocksTotal = 0;
    std::vector<PfcBlock> blocks;   // deduplicated unique blocks (capped)
};

struct PdcStreamSummary {
    int64_t packets = 0;
    std::map<int, Pdc8302> byLci;               // latest decoded state per LCI (0..3)
    std::vector<std::string> events;            // unique PIL / CNI / PTY transitions
};

class En300708Scanner {
public:
    En300708Scanner();
    void packet(const uint8_t pkt42[42], int64_t index = 0);
    void guidePacket(const uint8_t pkt42[42]);
    void resetGuideTransport();
    void mergeGuides(En300708Scanner&& other);
    void finish();

    const std::map<uint64_t, IdlStream>& idlStreams() const { return idl_; }
    const std::map<int, PfcStream>& pfcStreams() const { return pfc_; }
    const PdcStreamSummary& pdc() const { return pdc_; }
    const std::vector<VbiTrigger>& eacemTriggers() const { return triggers_; }
    const std::set<int>& epgPages() const { return epgPages_; }
    std::vector<NextviewGuide> nextviewGuides() const { return nextview_.guides(epgPages_); }
    size_t nextviewCount() const { return nextview_.guideCount(epgPages_); }

    bool hasIdl() const;
    bool hasPfc() const;
    bool hasPdc() const { return pdc_.packets >= 2; }
    std::vector<std::string> idlReport() const;
    std::vector<std::string> pfcReport() const;
    std::vector<std::string> pdcReport() const;

private:
    struct PfcState {
        int pgno = 0, stream = 0;
        int ci = 256, packet = 256, nPackets = 0;
        int bi = 0, left = 0;
        int appId = -1;
        int blockSize = 0;
        uint8_t buf[2048] = {};
        void resetBlock() { bi = 0; left = 0; appId = -1; blockSize = 0; }
        void reset() { ci = 256; packet = 256; nPackets = 0; resetBlock(); }
    };

    void feedIdlA(int channel, int ft, const uint8_t p[42]);
    void feedIdlB(int channel, int ft, const uint8_t p[42]);
    void feedPfc(const uint8_t p[42], int mag, int row, bool collectBlocks);
    void feedMip(const uint8_t p[42], int mag, int row);
    void feedEacemRow(const uint8_t p[42], int mag, int row, int64_t index);

    uint16_t crcTable_[256] = {};
    std::map<uint64_t, IdlStream> idl_;
    std::map<int, PfcStream> pfc_;
    std::map<int, PfcState> pfcState_;      // key = (pgno << 4) | stream
    int activePfcKey_[9] = {-1,-1,-1,-1,-1,-1,-1,-1,-1};   // per magazine 1..8
    bool activeMip_[9] = {};
    std::set<int> epgPages_;
    NextviewDecoder nextview_;
    PdcStreamSummary pdc_;
    std::map<int, std::string> pdcLastKey_; // per LCI
    std::vector<VbiTrigger> triggers_;
    std::string eacemBuf_[9];               // per-magazine line accumulator for triggers
};

En300708Scanner en300708ScanFile(const std::string& t42Path);
