#include "en300708.h"
#include "ui/util.h"
#include <algorithm>
#include <cctype>
#include <cstring>

namespace {

int unham8(uint8_t x)
{
    static const uint8_t cw[16] = {
        0x15, 0x02, 0x49, 0x5E, 0x64, 0x73, 0x38, 0x2F,
        0xD0, 0xC7, 0x8C, 0x9B, 0xA1, 0xB6, 0xFD, 0xEA
    };
    for (int v = 0; v < 16; v++) {
        uint8_t d = x ^ cw[v];
        if (!d || !(d & (d - 1))) return v;
    }
    return -1;
}

int unham16(const uint8_t p[2])
{
    int lo = unham8(p[0]), hi = unham8(p[1]);
    return (lo < 0 || hi < 0) ? -1 : (lo | (hi << 4));
}

bool oddParity(uint8_t b) { return (__builtin_popcount(b) & 1) != 0; }

void extractTextRuns(const std::vector<uint8_t>& data, std::vector<std::string>& out, size_t maxLines = 40)
{
    std::string cur;
    auto flush = [&]() {
        while (!cur.empty() && cur.front() == ' ') cur.erase(0, 1);
        while (!cur.empty() && cur.back() == ' ') cur.pop_back();
        int alpha = 0;
        for (char c : cur) alpha += isalpha((unsigned char)c) != 0;
        if (cur.size() >= 6 && alpha >= 4 && out.size() < maxLines) out.push_back(cur);
        cur.clear();
    };
    for (uint8_t b : data) {
        uint8_t c = b & 0x7F;
        if (c >= 0x20 && c < 0x7F) {
            cur += (char)c;
            if (cur.size() >= 120) flush();
        } else {
            flush();
        }
    }
    flush();
}

} // namespace

En300708Scanner::En300708Scanner()
{
    // EN 300 708 §6.5.6 CRC-16: x^16 + x^9 + x^7 + x^4 + 1 (reflected 0x8940)
    for (unsigned i = 0; i < 256; i++) {
        unsigned crc = 0, val = i;
        for (int j = 0; j < 8; j++) {
            unsigned fb = (val ^ crc) & 1u;
            crc >>= 1;
            if (fb) crc ^= 0x8940u;
            val >>= 1;
        }
        crcTable_[i] = (uint16_t)crc;
    }
}

void En300708Scanner::feedIdlA(int channel, int ft, const uint8_t p[42])
{
    int ial = unham8(p[3]);
    if (ial < 0) return;
    int spaLen = ial & 7;
    if (spaLen == 7) return;   // reserved

    uint32_t spa = 0;
    for (int i = 0; i < spaLen; i++) {
        int h = unham8(p[4 + i]);
        if (h < 0) return;
        spa |= (uint32_t)h << (4 * i);
    }

    int idx = spaLen;
    uint8_t ri = 0;
    if (ft & 0x02) ri = p[4 + idx++];

    uint16_t crc = 0;
    for (int j = 4 + idx; j < 42; j++)
        crc = (uint16_t)((crc >> 8) ^ crcTable_[(crc & 0xFF) ^ p[j]]);

    int ci = 0;
    if (ft & 0x04) {
        ci = p[4 + idx++];
    } else {
        ci = crc & 0xFF;
        crc ^= (uint16_t)(ci | (ci << 8));
    }

    uint64_t key = ((uint64_t)1 << 40) | ((uint64_t)channel << 32) | ((uint64_t)spaLen << 28) | spa;
    IdlStream& st = idl_[key];
    if (st.packets == 0) {
        st.channel = channel;
        st.format = 1;
        st.spa = spa;
        st.spaLen = spaLen;
    }
    st.packets++;
    if (ial & 0x08) st.dependent = true;

    if (crc != 0) {
        if (!(ri & 0x80)) { st.prevCi = -1; st.prevRi = -1; }
        else st.prevRi = (ri + 1) & 0x0F;
        return;
    }
    st.crcOk++;

    // Repeat handling (EN 300 708 §6.5.3)
    if (ft & 0x02) {
        if (st.prevRi >= 0) {
            if (((ri ^ st.prevRi) & 0x0F) != 0) {
                st.prevCi = -1; st.prevRi = -1;
                if ((ri & 0x0F) != 0) { st.repeats++; return; }
            }
        } else if ((ri & 0x0F) != 0) {
            st.repeats++;
            return;
        }
        st.prevRi = -1;
    }

    if (st.prevCi >= 0 && ((ci ^ st.prevCi) & 0xFF) != 0) st.lost++;
    st.prevCi = (ci + 1) & 0xFF;

    int dl = 36 - idx;
    if (ft & 0x08) dl = std::min(dl, (int)(p[4 + idx++] & 0x3F));
    if (dl <= 0 || 4 + idx + dl > 40) return;

    // Strip dummy bytes after 8 consecutive 0x00 or 0xFF (EN 300 708 §6.5.7.1)
    uint8_t hist = (uint8_t)ci;
    int dupes = 0;
    for (int k = 0; k < dl; k++) {
        uint8_t t = p[4 + idx + k];
        if ((t == 0x00 || t == 0xFF) && t == hist) {
            dupes++;
        } else {
            hist = t;
            if (dupes == 7) { dupes = 0; continue; }
            dupes = 0;
        }
        if (st.data.size() < 512 * 1024) st.data.push_back(t);
    }
}

void En300708Scanner::feedIdlB(int channel, int ft, const uint8_t p[42])
{
    // EN 300 708 §6.8 IDL Format B: FT bit 0 = 1, bit 1 = 0 -> (ft & 3) == 1
    int ai = unham8(p[3]);
    int ci = unham8(p[4]);
    if (ai < 0 || ci < 0) return;

    // CRC-16 over bytes 5..41 (same polynomial as Format A)
    uint16_t crc = 0;
    for (int j = 5; j < 42; j++)
        crc = (uint16_t)((crc >> 8) ^ crcTable_[(crc & 0xFF) ^ p[j]]);
    if (crc != 0) return;

    uint64_t key = ((uint64_t)2 << 40) | ((uint64_t)channel << 32) | (uint32_t)ai;
    IdlStream& st = idl_[key];
    if (st.packets == 0) {
        st.channel = channel;
        st.format = 2;
        st.spa = (uint32_t)ai;
        st.spaLen = 1;
    }
    st.packets++;
    st.crcOk++;
    if (st.prevCi >= 0 && ((st.prevCi + 1) & 15) != ci) st.lost++;
    st.prevCi = ci;
    for (int j = 5; j < 40; j++) {
        if (st.data.size() < 512 * 1024) st.data.push_back(p[j]);
    }
}

void En300708Scanner::feedPfc(const uint8_t p[42], int mag, int row, bool collectBlocks)
{
    if (row == 0) {
        int pu = unham16(p + 2);
        int subLo = unham16(p + 4), subHi = unham16(p + 6);
        int c1 = unham8(p[8]), c2 = unham8(p[9]);
        if (pu < 0 || subLo < 0 || subHi < 0 || c1 < 0 || c2 < 0) {
            activePfcKey_[mag] = -1;
            return;
        }
        int pgno = (mag << 8) | pu;
        int subno = subLo | (subHi << 8);
        // PFC pages are either hex pages (e.g. 1DF/3DF NexTView) or have C10 inhibit display (bit 2 of c1)
        bool hexPage = ((pu & 0xF) > 9) || ((pu >> 4) > 9);
        bool inhibit = (c1 & 0x04) != 0;
        if (!hexPage && !inhibit) {
            activePfcKey_[mag] = -1;
            return;
        }
        int stream = (subno >> 8) & 15;
        int ci = subno & 15;
        int nPackets = ((subno >> 4) & 7) + ((subno >> 9) & 0x18);
        if (nPackets <= 0 || nPackets > 25) {
            activePfcKey_[mag] = -1;
            return;
        }
        int key = (pgno << 4) | stream;
        activePfcKey_[mag] = key;
        PfcState& st = pfcState_[key];
        st.pgno = pgno;
        st.stream = stream;
        if (ci != st.ci) st.reset();
        st.pgno = pgno;
        st.stream = stream;
        st.ci = (ci + 1) & 15;
        st.packet = 1;
        st.nPackets = nPackets;
        return;
    }

    int key = activePfcKey_[mag];
    if (key < 0) return;
    auto it = pfcState_.find(key);
    if (it == pfcState_.end()) return;
    PfcState& st = it->second;
    if (row > st.nPackets) return;
    if (row != st.packet) st.resetBlock();  // a later row can start a new block
    st.packet = row + 1;

    // Decode PFC packet payload (EN 300 708 §4.3)
    constexpr int BLOCK_SEPARATOR = 0x0C;
    constexpr int FILLER_BYTE = 0x03;

    int bp = unham8(p[2]);
    if (bp < 0 || bp * 3 > 39) { st.resetBlock(); return; }
    bp *= 3;

    int col = 3;
    while (col < 42) {
        if (st.left > 0) {
            int sz = std::min(st.left, 42 - col);
            if (st.bi + sz <= 2048) memcpy(st.buf + st.bi, p + col, (size_t)sz);
            st.bi += sz;
            st.left -= sz;
            if (st.left > 0) return;
            col += sz;

            if (st.appId < 0) {
                int shLo = unham16(st.buf), shHi = unham16(st.buf + 2);
                if (shLo < 0 || shHi < 0) { st.resetBlock(); return; }
                int sh = shLo + shHi * 256;
                st.appId = sh & 0x1F;
                st.blockSize = sh >> 5;
                if (st.blockSize <= 0 || st.blockSize > 2048) { st.resetBlock(); return; }
                st.bi = 0;
                st.left = st.blockSize;
                continue;
            } else {
                nextview_.block(st.pgno, st.appId, st.buf, size_t(st.blockSize));
                if (collectBlocks) {
                    PfcStream& ps = pfc_[key];
                    ps.pgno = st.pgno;
                    ps.stream = st.stream;
                    ps.packets += st.nPackets;
                    ps.blocksTotal++;
                    std::vector<uint8_t> blk(st.buf, st.buf + st.blockSize);
                    auto found = std::find_if(ps.blocks.begin(), ps.blocks.end(), [&](const auto& block) {
                        return block.appId == st.appId && block.data == blk;
                    });
                    if (found != ps.blocks.end()) ++found->copies;
                    else if (ps.blocks.size() < 256)
                        ps.blocks.push_back({st.pgno, st.stream, st.appId, std::move(blk)});
                }
            }
        }

        if (col == 42) return;
        int bs = -1;
        if (col <= 3) {
            if (bp >= 39) return;
            col = bp + 4;
            if (col - 1 >= 42) return;
            bs = unham8(p[col - 1]);
        } else {
            while (col < 42 && (bs = unham8(p[col++])) == FILLER_BYTE) {}
            if (bs == FILLER_BYTE) return;
        }
        if (bs != BLOCK_SEPARATOR) { st.resetBlock(); return; }
        st.bi = 0;
        st.left = 4;
        st.appId = -1;
    }
}

void En300708Scanner::feedMip(const uint8_t p[42], int mag, int row)
{
    if (row == 0) {
        activeMip_[mag] = unham16(p + 2) == 0xFD;
        return;
    }
    if (!activeMip_[mag] || row > 14) return;
    // ETS 300 706, figure 26: the catalogue groups decimal and hexadecimal addresses.
    const int count = row < 9 ? 20 : row < 14 ? 18 : 6;
    for (int i = 0; i < count; ++i) {
        if (unham16(p + 2 + 2 * i) != 0xE3) continue;
        int tens, units;
        if (row <= 5) {
            tens = (row - 1) * 2 + i / 10;
            units = i % 10;
        } else if (row <= 8) {
            tens = 10 + (row - 6) * 2 + i / 10;
            units = i % 10;
        } else {
            tens = row == 14 ? 15 : (row - 9) * 3 + i / 6;
            units = 10 + i % 6;
        }
        epgPages_.insert((mag << 8) | (tens << 4) | units);
    }
}

void En300708Scanner::feedEacemRow(const uint8_t p[42], int mag, int row, int64_t index)
{
    if (row < 1 || row > 25) return;
    // Scan clean odd-parity text rows for EACEM "<http://...>[...][XXXX]" triggers
    std::string line;
    line.reserve(40);
    int bad = 0;
    for (int k = 2; k < 42; k++) {
        if (!oddParity(p[k])) { bad++; line += ' '; continue; }
        uint8_t c = p[k] & 0x7F;
        if (c >= 0x20 && c < 0x7F) line += (char)c;
    }
    if (bad > 2) return;
    while (!line.empty() && line.back() == ' ') line.pop_back();
    if (line.find('<') == std::string::npos && eacemBuf_[mag].empty()) return;

    eacemBuf_[mag] += line;
    if (eacemBuf_[mag].size() > 512) eacemBuf_[mag].erase(0, eacemBuf_[mag].size() - 256);

    std::vector<VbiTrigger> found;
    extractTriggersFromText(eacemBuf_[mag], fmt("EACEM (Teletext mag %d)", mag), index / 20, found, true);
    if (!found.empty()) {
        for (auto& t : found) {
            bool dup = false;
            for (auto& e : triggers_) {
                if (e.url == t.url && e.name == t.name && e.script == t.script) { e.copies++; dup = true; break; }
            }
            if (!dup) triggers_.push_back(std::move(t));
        }
        eacemBuf_[mag].clear();
    }
}

void En300708Scanner::packet(const uint8_t pkt42[42], int64_t index)
{
    int m0 = unham8(pkt42[0]), m1 = unham8(pkt42[1]);
    if (m0 < 0 || m1 < 0) return;
    int mag = (m0 & 7) ? (m0 & 7) : 8;
    int row = (m0 >> 3) | (m1 << 1);

    // Packet 8/30 Format 2 (PDC, EN 300 231)
    if (mag == 8 && row == 30) {
        Pdc8302 pdc;
        if (pdc8302Decode(pkt42, pdc)) {
            pdc_.packets++;
            pdc_.byLci[pdc.lci] = pdc;
            std::string evKey = fmt("%04X|%02d.%02d %02d:%02d|%02X|%d|%d%d%d",
                                    pdc.cni, pdc.day, pdc.month, pdc.hour, pdc.minute, pdc.pty, pdc.pcs,
                                    (int)pdc.luf, (int)pdc.prf, (int)pdc.mi);
            if (pdcLastKey_[pdc.lci] != evKey) {
                pdcLastKey_[pdc.lci] = evKey;
                if (pdc_.events.size() < 200) pdc_.events.push_back(pdc8302Text(pdc));
            }
        }
    }

    // Packets X/30 and X/31: EN 300 708 IDL Format A and Format B
    if (row == 30 || row == 31) {
        if (!(mag == 8 && row == 30)) {
            int ft = unham8(pkt42[2]);
            if (ft >= 0) {
                if ((ft & 1) == 0) feedIdlA(m0, ft, pkt42);
                else if ((ft & 3) == 1) feedIdlB(m0, ft, pkt42);
            }
        }
    }

    // PFC (Page Format Clear)
    if (row <= 25) {
        feedMip(pkt42, mag, row);
        feedPfc(pkt42, mag, row, true);
        feedEacemRow(pkt42, mag, row, index);
    }
}

void En300708Scanner::guidePacket(const uint8_t p[42])
{
    const int address = unham16(p);
    if (address < 0 || (address >> 3) > 25) return;
    const int mag = (address & 7) ? address & 7 : 8;
    const int row = address >> 3;
    feedMip(p, mag, row);
    feedPfc(p, mag, row, false);
}

void En300708Scanner::resetGuideTransport()
{
    pfcState_.clear();
    std::fill(std::begin(activePfcKey_), std::end(activePfcKey_), -1);
    std::fill(std::begin(activeMip_), std::end(activeMip_), false);
}

void En300708Scanner::mergeGuides(En300708Scanner&& other)
{
    epgPages_.merge(other.epgPages_);
    nextview_.merge(std::move(other.nextview_));
}

void En300708Scanner::finish()
{
    for (auto& kv : idl_) {
        extractTextRuns(kv.second.data, kv.second.textLines);
    }
}

bool En300708Scanner::hasIdl() const
{
    for (const auto& kv : idl_) {
        if (kv.second.crcOk >= 3) return true;
    }
    return false;
}

bool En300708Scanner::hasPfc() const
{
    for (const auto& kv : pfc_) {
        if (kv.second.blocksTotal >= 2) return true;
    }
    return false;
}

std::vector<std::string> En300708Scanner::idlReport() const
{
    std::vector<std::string> out;
    out.push_back("EN 300 708 Independent Data Line (IDL) channels:");
    for (const auto& kv : idl_) {
        const auto& s = kv.second;
        if (s.crcOk < 3) continue;
        int mag = (s.channel & 7) ? (s.channel & 7) : 8;
        int row = (s.channel & 8) ? 31 : 30;
        std::string hdr = fmt("  Packet %d/%d  Format %s  %s %0*X:  %lld CRC-valid packets (%lld repeats, %lld gaps), %zu bytes",
                              mag, row, s.format == 1 ? "A" : "B",
                              s.format == 1 ? "SPA" : "AI",
                              std::max(1, s.spaLen), (unsigned)s.spa,
                              (long long)s.crcOk, (long long)s.repeats, (long long)s.lost, s.data.size());
        if (s.dependent) hdr += "  [dependent]";
        out.push_back(hdr);
        if (!s.textLines.empty()) {
            size_t show = std::min<size_t>(s.textLines.size(), 15);
            for (size_t i = 0; i < show; i++) out.push_back("    " + s.textLines[i]);
        } else if (!s.data.empty()) {
            std::string hx = "    first bytes:";
            size_t n = std::min<size_t>(s.data.size(), 32);
            for (size_t i = 0; i < n; i++) hx += fmt(" %02X", s.data[i]);
            out.push_back(hx);
        }
    }
    return out;
}

std::vector<std::string> En300708Scanner::pfcReport() const
{
    std::vector<std::string> out;
    out.push_back("EN 300 708 Page Format Clear (PFC) streams:");
    for (const auto& kv : pfc_) {
        const auto& ps = kv.second;
        if (ps.blocksTotal < 2) continue;
        bool nextview = (ps.pgno == 0x1DF || ps.pgno == 0x2DF || ps.pgno == 0x3DF || epgPages_.count(ps.pgno) != 0);
        out.push_back(fmt("  Page %03X stream %d%s: %lld blocks (%zu unique)",
                          ps.pgno, ps.stream, nextview ? " (NexTView EPG)" : "",
                          (long long)ps.blocksTotal, ps.blocks.size()));
        size_t shown = 0;
        for (const auto& b : ps.blocks) {
            if (shown++ >= 20) { out.push_back(fmt("    ... and %zu more unique blocks", ps.blocks.size() - 20)); break; }
            std::string sample;
            size_t n = std::min<size_t>(b.data.size(), 24);
            for (size_t i = 0; i < n; i++) sample += fmt("%02X ", b.data[i]);
            out.push_back(fmt("    app %2d  size %4zu B (x%d)  %s", b.appId, b.data.size(), b.copies, sample.c_str()));
            std::vector<std::string> txt;
            extractTextRuns(b.data, txt, 4);
            for (auto& l : txt) out.push_back("      \"" + l + "\"");
        }
    }
    return out;
}

std::vector<std::string> En300708Scanner::pdcReport() const
{
    std::vector<std::string> out;
    out.push_back(fmt("Packet 8/30 format 2 — PDC (EN 300 231): %lld packets across %zu label channel(s)",
                      (long long)pdc_.packets, pdc_.byLci.size()));
    for (const auto& kv : pdc_.byLci) {
        out.push_back("  " + pdc8302Text(kv.second));
    }
    if (pdc_.events.size() > pdc_.byLci.size()) {
        out.push_back("  Transitions:");
        for (const auto& ev : pdc_.events) out.push_back("    " + ev);
    }
    return out;
}

En300708Scanner en300708ScanFile(const std::string& t42Path)
{
    En300708Scanner sc;
    if (t42Path.empty() || !exists(t42Path)) return sc;
    try {
        Bytes raw = read_file(t42Path);
        const size_t n = raw.size() / 42;
        for (size_t i = 0; i < n; i++) sc.packet(raw.data() + i * 42, (int64_t)i);
        sc.finish();
    } catch (...) {}
    return sc;
}
