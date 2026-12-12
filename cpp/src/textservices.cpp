#include "textservices.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

static bool oddParity(uint8_t b) { return (__builtin_popcount(b) & 1) != 0; }

const char* ccModeName(CcMode m)
{
    switch (m) {
    case CcMode::PopOn:   return "Pop-on";
    case CcMode::RollUp:  return "Roll-up";
    case CcMode::PaintOn: return "Paint-on";
    case CcMode::Text:    return "Text";
    default:              return "";
    }
}

uint32_t ccColorRgb(uint8_t idx)
{
    static const uint32_t kPal[8] = {
        0xFFFFFF, // 0 white
        0x48E858, // 1 green
        0x5888FF, // 2 blue
        0x48E8E8, // 3 cyan
        0xFF5454, // 4 red
        0xFFE848, // 5 yellow
        0xEE68EE, // 6 magenta
        0x000000  // 7 black
    };
    return kPal[idx & 7];
}

static std::string u32ToUtf8(char32_t cp)
{
    std::string s;
    if (cp < 0x80) { s += (char)cp; }
    else if (cp < 0x800) {
        s += (char)(0xC0 | (cp >> 6));
        s += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        s += (char)(0xE0 | (cp >> 12));
        s += (char)(0x80 | ((cp >> 6) & 0x3F));
        s += (char)(0x80 | (cp & 0x3F));
    } else {
        s += (char)(0xF0 | (cp >> 18));
        s += (char)(0x80 | ((cp >> 12) & 0x3F));
        s += (char)(0x80 | ((cp >> 6) & 0x3F));
        s += (char)(0x80 | (cp & 0x3F));
    }
    return s;
}

double ccParityRatio(const std::vector<uint8_t>& bytes, const std::vector<uint8_t>& valid)
{
    size_t ok = 0, n = 0;
    for (size_t i = 0; i < bytes.size(); i++) {
        if (!valid.empty() && !valid[i]) continue;
        n++;
        ok += oddParity(bytes[i]);
    }
    return n ? (double)ok / n : 0.0;
}

int ccKeepGoodStretches(std::vector<uint8_t>& bytes, const std::vector<uint8_t>& valid, double* share)
{
    // 240 bytes = 120 pairs = 4 s of one field: long enough for a ratio, short enough for a channel change
    const size_t W = 240;
    int good = 0;
    size_t goodBytes = 0;
    for (size_t a = 0; a < bytes.size(); a += W) {
        const size_t b = std::min(bytes.size(), a + W);
        size_t ok = 0, n = 0;
        for (size_t i = a; i < b; i++) {
            if (!valid.empty() && !valid[i]) continue;
            n++;
            ok += oddParity(bytes[i]);
        }
        if (n >= 40 && ok >= 0.85 * n) { good++; goodBytes += b - a; continue; }
        for (size_t i = a; i < b; i++) bytes[i] = 0x80;   // a null with good parity
    }
    if (share) *share = bytes.empty() ? 0.0 : (double)goodBytes / bytes.size();
    return good;
}

// ---------------------------------------------------------------- EIA/CEA-608-B character sets
static char32_t ccBasicChar(uint8_t c)
{
    switch (c) {
    case 0x2A: return 0x00E1; // á
    case 0x5C: return 0x00E9; // é
    case 0x5E: return 0x00ED; // í
    case 0x5F: return 0x00F3; // ó
    case 0x60: return 0x00FA; // ú
    case 0x7B: return 0x00E7; // ç
    case 0x7C: return 0x00F7; // ÷
    case 0x7D: return 0x00D1; // Ñ
    case 0x7E: return 0x00F1; // ñ
    case 0x7F: return 0x2588; // █
    default:   return (char32_t)c;
    }
}

static char32_t ccSpecialNorthAmerica(uint8_t c2)
{
    static const char32_t kSp[16] = {
        0x00AE, 0x00B0, 0x00BD, 0x00BF, 0x2122, 0x00A2, 0x00A3, 0x266A,
        0x00E0, 0x0020, 0x00E8, 0x00E2, 0x00EA, 0x00EE, 0x00F4, 0x00FB
    };
    return kSp[c2 & 15];
}

// CEA-608-B Table 5: Extended Spanish / Miscellaneous / French (0x12 / 0x1A, 0x20..0x3F)
static char32_t ccExtSpanishFrench(uint8_t c2)
{
    static const char32_t kTab[32] = {
        0x00C1, 0x00C9, 0x00D3, 0x00DA, 0x00DC, 0x00FC, 0x2018, 0x00A1,
        0x002A, 0x0027, 0x2500, 0x00A9, 0x2120, 0x2022, 0x201C, 0x201D,
        0x00C0, 0x00C2, 0x00C7, 0x00C8, 0x00CA, 0x00CB, 0x00EB, 0x00CE,
        0x00CF, 0x00EF, 0x00D4, 0x00D9, 0x00F9, 0x00DB, 0x00AB, 0x00BB
    };
    return kTab[(c2 - 0x20) & 31];
}

// CEA-608-B Table 6: Extended Portuguese / German / Danish (0x13 / 0x1B, 0x20..0x3F)
static char32_t ccExtPortugueseGerman(uint8_t c2)
{
    static const char32_t kTab[32] = {
        0x00C3, 0x00E3, 0x00CD, 0x00CC, 0x00EC, 0x00D2, 0x00F2, 0x00D5,
        0x00F5, 0x007B, 0x007D, 0x005C, 0x005E, 0x005F, 0x007C, 0x007E,
        0x00C4, 0x00E4, 0x00D6, 0x00F6, 0x00DF, 0x00A5, 0x00A4, 0x2502,
        0x00C5, 0x00E5, 0x00D8, 0x00F8, 0x250C, 0x2510, 0x2514, 0x2518
    };
    return kTab[(c2 - 0x20) & 31];
}

// ---------------------------------------------------------------- ATVEF / WebTV / EACEM triggers
static bool verifyTriggerChecksum(const char* s, size_t len, uint16_t check)
{
    unsigned long sum1 = check;
    size_t i = 0;
    for (; i + 1 < len; i += 2) {
        sum1 += (unsigned long)(unsigned char)s[i] << 8;
        sum1 += (unsigned long)(unsigned char)s[i + 1];
    }
    unsigned long sum2 = sum1;
    if (i < len) {
        // RFC 1071 ambiguity: some encoders zero-pad high byte, others add unshifted
        sum1 += (unsigned long)(unsigned char)s[i] << 8;
        sum2 += (unsigned long)(unsigned char)s[i];
    }
    while (sum1 >= 0x10000UL) sum1 = (sum1 & 0xFFFFUL) + (sum1 >> 16);
    while (sum2 >= 0x10000UL) sum2 = (sum2 & 0xFFFFUL) + (sum2 >> 16);
    return sum1 == 0xFFFFUL || sum2 == 0xFFFFUL;
}

static std::string percentDecode(const std::string& in)
{
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); i++) {
        if (in[i] == '%' && i + 2 < in.size() && isxdigit((unsigned char)in[i + 1]) && isxdigit((unsigned char)in[i + 2])) {
            auto hexv = [](char c) -> int { return isdigit((unsigned char)c) ? c - '0' : (toupper((unsigned char)c) - 'A' + 10); };
            int v = (hexv(in[i + 1]) << 4) | hexv(in[i + 2]);
            if (v >= 0x20 && v < 0x7F) { out += (char)v; i += 2; continue; }
        }
        out += in[i];
    }
    return out;
}

void extractTriggersFromText(const std::string& text, const std::string& source, int64_t frame,
                             std::vector<VbiTrigger>& out, bool requireChecksum)
{
    size_t pos = 0;
    while ((pos = text.find('<', pos)) != std::string::npos) {
        size_t gt = text.find('>', pos + 1);
        if (gt == std::string::npos || gt - pos > 240) { pos++; continue; }
        std::string url = text.substr(pos + 1, gt - pos - 1);
        // Must look like a URL scheme (http:, https:, lid:, tv:, www., file:, etc.)
        bool looksUrl = (url.find("://") != std::string::npos) ||
                        (url.rfind("lid:", 0) == 0) || (url.rfind("tv:", 0) == 0) ||
                        (url.rfind("http:", 0) == 0) || (url.rfind("www.", 0) == 0);
        if (!looksUrl || url.size() < 6) { pos = gt + 1; continue; }

        VbiTrigger tr;
        tr.frame = frame;
        tr.source = source;
        tr.url = url;

        size_t p = gt + 1;
        bool hasCheck = false;
        while (p < text.size() && (text[p] == '[' || text[p] == '(')) {
            char close = (text[p] == '[') ? ']' : ')';
            size_t q = text.find(close, p + 1);
            if (q == std::string::npos || q - p > 200) break;
            std::string tok = text.substr(p + 1, q - p - 1);
            size_t col = tok.find(':');
            if (col == std::string::npos) {
                // Checksum bracket [XXXX]
                if (tok.size() == 4 &&
                    isxdigit((unsigned char)tok[0]) && isxdigit((unsigned char)tok[1]) &&
                    isxdigit((unsigned char)tok[2]) && isxdigit((unsigned char)tok[3])) {
                    uint16_t ck = (uint16_t)strtoul(tok.c_str(), nullptr, 16);
                    tr.checksumOk = verifyTriggerChecksum(text.data() + pos, p - pos, ck);
                    hasCheck = true;
                    p = q + 1;
                    break;
                }
                break;
            }
            std::string k = tok.substr(0, col);
            std::string v = percentDecode(tok.substr(col + 1));
            for (char& ch : k) ch = (char)tolower((unsigned char)ch);
            if (k == "n" || k == "name") tr.name = v;
            else if (k == "e" || k == "expires") tr.expires = v;
            else if (k == "s" || k == "script") tr.script = v;
            else if (k == "t" || k == "type") tr.type = v;
            else if (k == "v" || k == "view") tr.view = v;
            p = q + 1;
        }
        tr.raw = text.substr(pos, p - pos);
        if (hasCheck && tr.checksumOk) {
            bool dup = false;
            for (auto& e : out) {
                if (e.url == tr.url && e.name == tr.name && e.script == tr.script) { e.copies++; dup = true; break; }
            }
            if (!dup) out.push_back(std::move(tr));
        } else if (!requireChecksum && !hasCheck && url.find("://") != std::string::npos) {
            bool dup = false;
            for (auto& e : out) {
                if (e.url == tr.url && e.name == tr.name) { e.copies++; dup = true; break; }
            }
            if (!dup) out.push_back(std::move(tr));
        }
        pos = p;
    }
}

std::string triggerLine(const VbiTrigger& t)
{
    std::string s = "[" + t.source + "] <" + t.url + ">";
    if (!t.name.empty()) s += "  \"" + t.name + "\"";
    if (!t.script.empty()) s += "  script: " + t.script;
    if (!t.expires.empty()) s += "  expires: " + t.expires;
    if (!t.type.empty()) s += "  type: " + t.type;
    if (!t.view.empty()) s += "  view: " + t.view;
    s += t.checksumOk ? "  [CRC OK]" : "  [no CRC]";
    if (t.copies > 1) s += "  (x" + std::to_string(t.copies) + ")";
    return s;
}

// ---------------------------------------------------------------- Full 15x32 EIA-608-B screen decoder
namespace {
constexpr int kCcRows = 15, kCcCols = 32;

// One caption row for plain-text cue extraction
struct CcRow {
    std::vector<std::string> cells;
    size_t cursor = 0;
    void put(const std::string& c)
    {
        if (cursor >= cells.size()) cells.resize(cursor + 1, " ");
        cells[cursor++] = c;
    }
    void backspace() { if (cursor > 0) cursor--; }
    std::string str() const
    {
        std::string s;
        for (auto& c : cells) s += c;
        size_t a = s.find_first_not_of(' '), b = s.find_last_not_of(' ');
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    }
    void clear() { cells.clear(); cursor = 0; }
};

struct CcScreenBuf {
    std::array<CcCell, kCcRows * kCcCols> c;
    CcScreenBuf() { clear(); }
    void clear()
    {
        CcCell empty;
        empty.ch = U' '; empty.fg = 0; empty.bg = 7; empty.attr = kCcEmpty;
        c.fill(empty);
    }
    void clearRow(int r)
    {
        if (r < 0 || r >= kCcRows) return;
        CcCell empty; empty.ch = U' '; empty.fg = 0; empty.bg = 7; empty.attr = kCcEmpty;
        for (int x = 0; x < kCcCols; x++) c[(size_t)r * kCcCols + x] = empty;
    }
    bool hasVisible() const
    {
        for (const auto& cell : c)
            if (!(cell.attr & kCcEmpty) && cell.ch != U' ') return true;
        return false;
    }
    std::string signature() const
    {
        std::string s;
        for (int r = 0; r < kCcRows; r++) {
            std::string line;
            for (int x = 0; x < kCcCols; x++) {
                const auto& cell = c[(size_t)r * kCcCols + x];
                if (cell.attr & kCcEmpty) line += ' ';
                else line += u32ToUtf8(cell.ch);
            }
            while (!line.empty() && line.back() == ' ') line.pop_back();
            if (!line.empty()) { s += std::to_string(r) + ":" + line + "\n"; }
        }
        return s;
    }
};

struct CcChanState {
    CcScreenBuf buf[2];     // displayed & non-displayed
    int disp = 0;           // index of displayed buffer (0 or 1)
    CcMode mode = CcMode::Unknown;
    int row = 14, col = 0;  // cursor (0..14, 0..31)
    int winRows = 2;        // roll-up window height (2..4)
    uint8_t fg = 0, bg = 7, attr = 0;
    std::string lastSig;

    CcScreenBuf& writeBuf() { return buf[mode == CcMode::PopOn ? (1 - disp) : disp]; }
    const CcScreenBuf& dispBuf() const { return buf[disp]; }

    void putChar(char32_t ch, bool transparent = false)
    {
        if (row < 0) row = 0;
        if (row >= kCcRows) row = kCcRows - 1;
        if (col < 0) col = 0;
        if (col >= kCcCols) col = kCcCols - 1;
        CcCell cell;
        cell.ch = ch;
        cell.fg = fg;
        cell.bg = bg;
        cell.attr = transparent ? (uint8_t)kCcEmpty : (uint8_t)(attr & ~kCcEmpty);
        writeBuf().c[(size_t)row * kCcCols + col] = cell;
        if (col + 1 < kCcCols) col++;
    }
    void rollUp()
    {
        int n = (mode == CcMode::Text) ? kCcRows : std::max(1, std::min(winRows, row + 1));
        int top = std::max(0, row - n + 1);
        CcScreenBuf& b = writeBuf();
        // Clear anything outside the roll-up window
        if (mode == CcMode::RollUp) {
            for (int r = 0; r < top; r++) b.clearRow(r);
            for (int r = row + 1; r < kCcRows; r++) b.clearRow(r);
        }
        for (int r = top; r < row; r++) {
            for (int x = 0; x < kCcCols; x++)
                b.c[(size_t)r * kCcCols + x] = b.c[(size_t)(r + 1) * kCcCols + x];
        }
        b.clearRow(row);
        col = 0;
        fg = 0; bg = 7; attr = 0;
    }
    void deleteToEor()
    {
        CcScreenBuf& b = writeBuf();
        CcCell empty; empty.ch = U' '; empty.fg = 0; empty.bg = 7; empty.attr = kCcEmpty;
        for (int x = col; x < kCcCols; x++) b.c[(size_t)row * kCcCols + x] = empty;
    }
};

static const int8_t kPacRow[16] = {
    10, -1, 0, 1, 2, 3, 11, 12, 13, 14, 4, 5, 6, 7, 8, 9
};
} // namespace

void ccDecodeCaptions(const std::vector<uint8_t>& bytes, std::vector<std::string>& lines, int firstChannel,
                      const std::vector<int64_t>* frames, std::vector<CaptionCue>* cues,
                      std::vector<CcScreenSnap>* screens, std::vector<VbiTrigger>* triggers)
{
    // A field carries two channels (control byte 0x10-0x17 vs 0x18-0x1F),
    // each in caption mode (CC) or text mode (T, entered with TR/RTD).
    // Buffers: [channel * 2 + textMode].
    CcRow row[4];
    CcChanState scr[4];
    std::string last[4];
    std::string trigAcc[4];   // text-mode line buffer for ATVEF/WebTV triggers
    bool text[2] = {false, false};
    int ch = 0;
    bool inXds = false;
    uint8_t p1 = 0, p2 = 0;
    size_t at = 0;   // byte index being read

    auto curFrame = [&]() -> int64_t {
        if (!frames || frames->empty()) return (int64_t)(at / 2);
        return (*frames)[std::min(at / 2, frames->size() - 1)];
    };

    auto svcName = [&](int k) -> std::string {
        return std::string(k & 1 ? "T" : "CC") + std::to_string(firstChannel + (k >> 1));
    };

    auto emitScreen = [&](int k, bool blank = false) {
        if (!screens) return;
        std::string svc = svcName(k);
        int64_t fr = curFrame();
        if (blank) {
            for (auto it = screens->rbegin(); it != screens->rend(); ++it)
                if (it->svc == svc) { if (it->end < 0) it->end = fr; break; }
            scr[k].lastSig.clear();
            return;
        }
        const CcScreenBuf& db = scr[k].dispBuf();
        if (!db.hasVisible()) return;
        std::string sig = db.signature();
        if (sig.empty() || sig == scr[k].lastSig) return;
        scr[k].lastSig = sig;
        for (auto it = screens->rbegin(); it != screens->rend(); ++it)
            if (it->svc == svc) { if (it->end < 0) it->end = fr; break; }
        CcScreenSnap snap;
        snap.frame = fr;
        snap.svc = svc;
        snap.mode = scr[k].mode;
        snap.cells.assign(db.c.begin(), db.c.end());
        screens->push_back(std::move(snap));
    };

    auto flush = [&](int k) {
        std::string s = row[k].str();
        if (!s.empty() && s != last[k]) {
            std::string svc = svcName(k);
            lines.push_back(svc + ": " + s);
            if (cues && frames && !frames->empty()) {
                CaptionCue c;
                c.frame = curFrame();
                c.svc = svc;
                c.text = s;
                // EDM / a new caption takes the one before off the screen
                for (auto it = cues->rbegin(); it != cues->rend(); ++it)
                    if (it->svc == svc) { if (it->end < 0) it->end = c.frame; break; }
                cues->push_back(std::move(c));
            }
            if (triggers && (k & 1)) {
                // ATVEF / WebTV triggers live in Text mode (chiefly T2, occasionally T1/T3/T4)
                trigAcc[k] += s;
                if (trigAcc[k].size() > 1024) trigAcc[k].erase(0, trigAcc[k].size() - 512);
                const size_t before = triggers->size();
                extractTriggersFromText(trigAcc[k], "ATVEF/WebTV (" + svc + ")", curFrame(), *triggers, true);
                if (triggers->size() > before) trigAcc[k].clear();
            }
        }
        if (!s.empty()) last[k] = s;
        row[k].clear();
    };

    for (size_t i = 0; i + 1 < bytes.size(); i += 2) {
        at = i;
        uint8_t b1 = bytes[i], b2 = bytes[i + 1];
        if (!oddParity(b1) || !oddParity(b2)) continue;
        uint8_t c1 = b1 & 0x7F, c2 = b2 & 0x7F;
        if (c1 == 0 && c2 == 0) continue;
        // XDS packets share field 2: skip from a start code to its checksum
        if (c1 >= 0x01 && c1 <= 0x0F) { inXds = c1 != 0x0F; continue; }
        if (inXds && c1 >= 0x20) continue;
        inXds = false;
        if (c1 >= 0x10 && c1 <= 0x1F) {
            bool dup = (b1 == p1 && b2 == p2);
            p1 = b1;
            p2 = b2;
            if (dup) continue;
            ch = (c1 & 0x08) ? 1 : 0;
            uint8_t base = c1 & 0xF7;
            int k = ch * 2 + text[ch];

            if ((base == 0x14 || base == 0x15) && c2 >= 0x20 && c2 <= 0x2F) {
                switch (c2) {
                case 0x20: // RCL: Resume Caption Loading (Pop-on)
                    flush(ch * 2);
                    text[ch] = false;
                    scr[ch * 2].mode = CcMode::PopOn;
                    break;
                case 0x21: // BS: Backspace
                    row[k].backspace();
                    if (scr[k].col > 0) {
                        scr[k].col--;
                        CcCell empty; empty.ch = U' '; empty.fg = 0; empty.bg = 7; empty.attr = kCcEmpty;
                        scr[k].writeBuf().c[(size_t)scr[k].row * kCcCols + scr[k].col] = empty;
                    }
                    break;
                case 0x24: // DER: Delete to End of Row
                    row[k].cells.resize(row[k].cursor);
                    scr[k].deleteToEor();
                    break;
                case 0x25: case 0x26: case 0x27: // RU2 / RU3 / RU4 (Roll-up 2..4 rows)
                    flush(ch * 2);
                    text[ch] = false;
                    scr[ch * 2].mode = CcMode::RollUp;
                    scr[ch * 2].winRows = c2 - 0x23;
                    if (scr[ch * 2].row < scr[ch * 2].winRows - 1) scr[ch * 2].row = 14;
                    break;
                case 0x28: // FON: Flash On
                    scr[k].attr |= kCcFlash;
                    break;
                case 0x29: // RDC: Resume Direct Captioning (Paint-on)
                    flush(ch * 2);
                    text[ch] = false;
                    scr[ch * 2].mode = CcMode::PaintOn;
                    break;
                case 0x2A: // TR: Text Restart
                    text[ch] = true;
                    row[ch * 2 + 1].clear();
                    scr[ch * 2 + 1].mode = CcMode::Text;
                    scr[ch * 2 + 1].buf[0].clear();
                    scr[ch * 2 + 1].buf[1].clear();
                    scr[ch * 2 + 1].row = 0; scr[ch * 2 + 1].col = 0;
                    scr[ch * 2 + 1].fg = 0; scr[ch * 2 + 1].bg = 7; scr[ch * 2 + 1].attr = 0;
                    break;
                case 0x2B: // RTD: Resume Text Display
                    text[ch] = true;
                    scr[ch * 2 + 1].mode = CcMode::Text;
                    break;
                case 0x2C: // EDM: Erase Displayed Memory
                    flush(ch * 2);
                    if (cues && frames && !frames->empty()) {
                        std::string svc = "CC" + std::to_string(firstChannel + ch);
                        for (auto it = cues->rbegin(); it != cues->rend(); ++it)
                            if (it->svc == svc) { if (it->end < 0) it->end = curFrame(); break; }
                    }
                    scr[ch * 2].buf[scr[ch * 2].disp].clear();
                    emitScreen(ch * 2, true);
                    break;
                case 0x2D: // CR: Carriage Return
                    if (scr[k].mode == CcMode::RollUp || scr[k].mode == CcMode::PaintOn || scr[k].mode == CcMode::Text)
                        emitScreen(k);
                    flush(k);
                    if (scr[k].mode == CcMode::RollUp) scr[k].rollUp();
                    else if (scr[k].mode == CcMode::Text) {
                        if (scr[k].row + 1 < kCcRows) { scr[k].row++; scr[k].col = 0; }
                        else scr[k].rollUp();
                    }
                    break;
                case 0x2E: // ENM: Erase Non-Displayed Memory
                    scr[ch * 2].buf[1 - scr[ch * 2].disp].clear();
                    break;
                case 0x2F: // EOC: End of Caption (swap displayed & non-displayed)
                    flush(ch * 2);
                    scr[ch * 2].mode = CcMode::PopOn;
                    scr[ch * 2].disp = 1 - scr[ch * 2].disp;
                    emitScreen(ch * 2);
                    break;
                }
            } else if (base == 0x17 && c2 >= 0x21 && c2 <= 0x23) {
                int tab = c2 - 0x20;
                row[k].cursor += tab;
                scr[k].col = std::min(kCcCols - 1, scr[k].col + tab);
            } else if (base == 0x10 && c2 >= 0x20 && c2 <= 0x2F) {
                // Background attribute code (non-spacing)
                scr[k].bg = (c2 >> 1) & 7;
                if (c2 & 1) scr[k].attr |= kCcSemiBg; else scr[k].attr &= ~kCcSemiBg;
            } else if (base == 0x17 && c2 >= 0x2D && c2 <= 0x2F) {
                if (c2 == 0x2D) { scr[k].attr |= kCcSemiBg; scr[k].bg = 7; }
                else {
                    scr[k].fg = 7; // black foreground (spacing)
                    if (c2 == 0x2F) scr[k].attr |= kCcUnderline; else scr[k].attr &= ~kCcUnderline;
                    scr[k].putChar(U' ');
                }
            } else if (base == 0x11 && c2 >= 0x20 && c2 <= 0x2F) {
                // Mid-Row code (spacing): color / italics / underline
                int st = (c2 >> 1) & 7;
                if (st == 7) scr[k].attr |= kCcItalic;
                else { scr[k].fg = (uint8_t)st; scr[k].attr &= ~kCcItalic; }
                if (c2 & 1) scr[k].attr |= kCcUnderline; else scr[k].attr &= ~kCcUnderline;
                scr[k].attr &= ~kCcFlash;
                scr[k].putChar(U' ');
            } else if (c2 >= 0x40) {
                // Preamble Address Code (PAC)
                int rIdx = ((base & 7) << 1) | ((c2 >> 5) & 1);
                int r = kPacRow[rIdx & 15];
                if (r >= 0) {
                    if (scr[k].mode == CcMode::PaintOn && r != scr[k].row) emitScreen(k);
                    scr[k].row = r;
                    if (c2 & 0x10) {
                        scr[k].col = ((c2 >> 1) & 7) * 4;
                        scr[k].fg = 0;
                        scr[k].attr &= ~(kCcItalic | kCcFlash);
                    } else {
                        scr[k].col = 0;
                        int st = (c2 >> 1) & 7;
                        if (st == 7) { scr[k].fg = 0; scr[k].attr |= kCcItalic; }
                        else { scr[k].fg = (uint8_t)st; scr[k].attr &= ~kCcItalic; }
                        scr[k].attr &= ~kCcFlash;
                    }
                    if (c2 & 1) scr[k].attr |= kCcUnderline; else scr[k].attr &= ~kCcUnderline;
                    scr[k].bg = 7;
                    scr[k].attr &= ~kCcSemiBg;
                }
                if (text[ch]) row[k].cursor = (c2 & 0x10) ? ((c2 >> 1) & 7) * 4 : 0;
                else if (!row[k].cells.empty()) { row[k].cursor = row[k].cells.size(); row[k].put(" "); }
            } else if (base == 0x11 && c2 >= 0x30 && c2 <= 0x3F) {
                // Special North American character set
                char32_t cp = ccSpecialNorthAmerica(c2);
                row[k].put(u32ToUtf8(cp));
                scr[k].putChar(cp, c2 == 0x39); // 0x39 = transparent space
            } else if (base == 0x12 && c2 >= 0x20 && c2 <= 0x3F) {
                // Extended Spanish / Misc / French (replaces previous fallback char)
                char32_t cp = ccExtSpanishFrench(c2);
                row[k].backspace();
                row[k].put(u32ToUtf8(cp));
                if (scr[k].col > 0) scr[k].col--;
                scr[k].putChar(cp);
            } else if (base == 0x13 && c2 >= 0x20 && c2 <= 0x3F) {
                // Extended Portuguese / German / Danish (replaces previous fallback char)
                char32_t cp = ccExtPortugueseGerman(c2);
                row[k].backspace();
                row[k].put(u32ToUtf8(cp));
                if (scr[k].col > 0) scr[k].col--;
                scr[k].putChar(cp);
            }
            continue;
        }
        p1 = p2 = 0;
        int k = ch * 2 + text[ch];
        if (scr[k].mode == CcMode::Unknown) scr[k].mode = text[ch] ? CcMode::Text : CcMode::RollUp;
        CcRow& r = row[k];
        if (c1 >= 0x20) {
            char32_t cp = ccBasicChar(c1);
            r.put(u32ToUtf8(cp));
            scr[k].putChar(cp);
        }
        if (c2 >= 0x20) {
            char32_t cp = ccBasicChar(c2);
            r.put(u32ToUtf8(cp));
            scr[k].putChar(cp);
        }
    }
    for (int k = 0; k < 4; k++) {
        emitScreen(k);
        flush(k);
    }
}

static const char* kXdsClass[] = {"", "Current", "Current", "Future", "Future", "Channel", "Channel",
                                  "Misc", "Misc", "Public", "Public", "Reserved", "Reserved", "Private", "Private"};

static std::string xdsText(const std::vector<uint8_t>& d)
{
    std::string s;
    for (uint8_t c : d)
        if (c >= 0x20 && c < 0x7F) s += (char)c;
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

// EIA/CEA-608 program types (basic and detailed), codes 0x20..0x7F
static const char* kXdsGenre[96] = {
    "Education", "Entertainment", "Movie", "News", "Religious", "Sports", "Other", "Action", "Advertisement", "Animated",
    "Anthology", "Automobile", "Awards", "Baseball", "Basketball", "Bulletin", "Business", "Classical", "College", "Combat",
    "Comedy", "Commentary", "Concert", "Consumer", "Contemporary", "Crime", "Dance", "Documentary", "Drama", "Elementary",
    "Erotica", "Exercise", "Fantasy", "Farm", "Fashion", "Fiction", "Food", "Football", "Foreign", "Fund raiser",
    "Game/quiz", "Garden", "Golf", "Government", "Health", "High school", "History", "Hobby", "Hockey", "Home",
    "Horror", "Information", "Instruction", "International", "Interview", "Language", "Legal", "Live", "Local", "Math",
    "Medical", "Meeting", "Military", "Miniseries", "Music", "Mystery", "National", "Nature", "Police", "Politics",
    "Premiere", "Prerecorded", "Product", "Professional", "Public", "Racing", "Reading", "Repair", "Repeat", "Review",
    "Romance", "Science", "Series", "Service", "Shopping", "Soap opera", "Special", "Suspense", "Talk", "Technical",
    "Tennis", "Travel", "Variety", "Video", "Weather", "Western"};
static const char* kXdsLang[8] = {"unknown", "English", "Spanish", "French", "German", "Italian", "other", "none"};
static const char* kDays[8] = {"", "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

static std::string xdsDescribe(int cls, int type, const std::vector<uint8_t>& d)
{
    char b[256];
    std::string s;
    int k = (cls + 1) / 2; // 1 current, 2 future, 3 channel, 4 misc, 5 public, 7 private
    const bool prog = k == 1 || k == 2;
    if (prog && type == 1 && d.size() >= 4) {
        snprintf(b, sizeof b, "program start %d/%d %02d:%02d UTC%s%s", d[3] & 0x0F, d[2] & 0x1F, d[1] & 0x1F, d[0] & 0x3F,
                 (d[3] & 0x10) ? ", tape delayed" : "", (d[1] & 0x20) ? ", daylight saving" : "");
        return b;
    }
    if (prog && type == 2 && d.size() >= 2) {
        snprintf(b, sizeof b, "program length %d:%02d", d[1] & 0x3F, d[0] & 0x3F);
        s = b;
        if (d.size() >= 4) {
            snprintf(b, sizeof b, ", elapsed %d:%02d", d[3] & 0x3F, d[2] & 0x3F);
            s += b;
            if (d.size() >= 6 && (d[4] & 0x3F)) { snprintf(b, sizeof b, ":%02d", d[4] & 0x3F); s += b; }
        }
        return s;
    }
    if (prog && type == 3) return "program name: " + xdsText(d);
    if (prog && type == 4) {
        s = "program type:";
        for (uint8_t c : d)
            if (c >= 0x20 && c <= 0x7F) s += std::string(" ") + kXdsGenre[c - 0x20] + ",";
        if (s.back() == ',') s.pop_back();
        return s;
    }
    if (prog && type == 5 && d.size() >= 2) {
        static const char* mpaa[] = {"N/A", "G", "PG", "PG-13", "R", "NC-17", "X", "NR"};
        static const char* tv[] = {"None", "TV-Y", "TV-Y7", "TV-G", "TV-PG", "TV-14", "TV-MA", "None"};
        static const char* caE[] = {"Exempt", "C", "C8+", "G", "PG", "14+", "18+", ""};
        static const char* caF[] = {"Exempt", "G", "8 ans +", "13 ans +", "16 ans +", "18 ans +", "", ""};
        int sys = (d[0] >> 3) & 3;
        if (sys == 0 || sys == 2) return std::string("rating MPAA ") + mpaa[d[0] & 7];
        if (sys == 1) {
            int g = d[1] & 7;
            std::string r = std::string("rating ") + tv[g];
            if (d[0] & 0x20) r += " D (dialogue)";
            if (d[1] & 0x20) r += g == 2 ? " FV (fantasy violence)" : " V (violence)";
            if (d[1] & 0x10) r += " S (sex)";
            if (d[1] & 0x08) r += " L (language)";
            return r;
        }
        bool french = (d[0] & 0x20) != 0;
        if (!(d[1] & 0x08)) return std::string("rating Canada ") + (french ? "French " + std::string(caF[d[1] & 7]) : "English " + std::string(caE[d[1] & 7]));
        return "rating (reserved system)";
    }
    if (prog && type == 6 && d.size() >= 2) {
        static const char* mt[] = {"unknown", "mono", "simulated stereo", "stereo", "stereo surround", "data service", "other", "none"};
        static const char* st[] = {"unknown", "mono", "video descriptions", "non-program audio", "special effects", "data service", "other", "none"};
        return std::string("audio: main ") + kXdsLang[(d[0] >> 3) & 7] + " " + mt[d[0] & 7] + ", second program (SAP) " +
               kXdsLang[(d[1] >> 3) & 7] + " " + st[d[1] & 7];
    }
    if (prog && type == 7) {
        static const char* svc[] = {"CC1", "T1", "CC2", "T2", "CC3", "T3", "CC4", "T4"};
        s = "caption services:";
        for (uint8_t c : d)
            if (c) s += std::string(" ") + svc[c & 7] + " " + kXdsLang[(c >> 3) & 7] + ",";
        if (s.back() == ',') s.pop_back();
        return s;
    }
    if (prog && type == 8 && !d.empty()) {
        static const char* cg[] = {"copying permitted", "no more copies (condition not used)", "one generation", "never copy"};
        static const char* aps[] = {"no APS", "PSP on, split burst off", "PSP on, 2-line split burst", "PSP on, 4-line split burst"};
        return std::string("copy protection CGMS-A: ") + cg[(d[0] >> 3) & 3] + ", " + aps[(d[0] >> 1) & 3] + ((d[0] & 1) ? ", analog source" : "");
    }
    if (prog && type == 9 && d.size() >= 2) {
        int a = 22 + (d[0] & 0x3F), e = 262 - (d[1] & 0x3F);
        snprintf(b, sizeof b, "aspect ratio: active video lines %d-%d (%.2f:1)%s", a, e, 4.0 / 3.0 * 241 / std::max(1, e - a + 1),
                 d.size() >= 3 && (d[2] & 1) ? ", anamorphic (squeezed)" : "");
        return b;
    }
    if (prog && (type == 0x0C || type == 0x0D)) return std::string("composite packet ") + (type == 0x0C ? "1" : "2") + ": " + xdsText(d);
    if (prog && type >= 0x10 && type <= 0x17) return "description " + std::to_string(type - 0x0F) + ": " + xdsText(d);
    if (k == 3 && type == 1) return "network: " + xdsText(d);
    if (k == 3 && type == 2) {
        std::string t = xdsText(d);
        if (t.size() == 6 && isdigit((unsigned char)t[4]) && isdigit((unsigned char)t[5]))
            return "call letters: " + t.substr(0, 4) + ", channel " + std::to_string(atoi(t.substr(4).c_str()));
        return "call letters: " + t;
    }
    if (k == 3 && type == 3 && d.size() >= 2) {
        snprintf(b, sizeof b, "tape delay %d:%02d", d[1] & 0x1F, d[0] & 0x3F);
        return b;
    }
    if (k == 3 && type == 4 && d.size() >= 4) {
        snprintf(b, sizeof b, "transmission signal ID (TSID) %04X", (d[0] & 15) << 12 | (d[1] & 15) << 8 | (d[2] & 15) << 4 | (d[3] & 15));
        return b;
    }
    if (k == 4 && type == 1 && d.size() >= 6) {
        snprintf(b, sizeof b, "time of day %02d:%02d UTC, %d/%d/%d %s%s", d[1] & 0x1F, d[0] & 0x3F, d[3] & 0x0F, d[2] & 0x1F,
                 1990 + (d[5] & 0x3F), kDays[d[4] & 7], (d[3] & 0x20) ? " (tape delayed)" : "");
        return b;
    }
    if (k == 4 && type == 2 && d.size() >= 6) {
        snprintf(b, sizeof b, "impulse capture: start %d/%d %02d:%02d UTC, length %d:%02d", d[3] & 0x0F, d[2] & 0x1F, d[1] & 0x1F, d[0] & 0x3F,
                 d[5] & 0x3F, d[4] & 0x3F);
        return b;
    }
    if (k == 4 && type == 3) {
        s = "supplemental data on lines:";
        for (uint8_t c : d)
            if (c) s += " " + std::to_string(c & 0x1F) + ((c & 0x20) ? " field 2" : " field 1");
        return s;
    }
    if (k == 4 && type == 4 && !d.empty()) {
        snprintf(b, sizeof b, "local time zone UTC-%d%s", d[0] & 0x1F, (d[0] & 0x20) ? " DST" : "");
        return b;
    }
    if (k == 4 && type == 0x40 && !d.empty()) return "out-of-band channel " + std::to_string(d[0] & 0x3F);
    if (k == 5 && type == 1) return "weather service (NWS) code: " + xdsText(d);
    if (k == 5 && type == 2) return "weather service (NWS) message: " + xdsText(d);
    if (k == 7) s = "private type " + std::to_string(type) + ": ";
    else s = "type " + std::to_string(type) + ": ";
    std::string txt = xdsText(d);
    // CBS network 1997, line 21 field 2: one a second, 0x40 | second, minute, hour, date + 4 constant bytes
    if (k == 7 && type == 1 && d.size() == 8 && txt.size() == 8 && (d[0] & 0x3F) < 60 && (d[1] & 0x3F) < 60 && (d[2] & 0x3F) < 24 &&
        (d[3] & 0x3F) >= 1 && (d[3] & 0x3F) <= 31) {
        snprintf(b, sizeof b, " = clock %02d:%02d:%02d, day %d", d[2] & 0x3F, d[1] & 0x3F, d[0] & 0x3F, d[3] & 0x3F);
        return s + "\"" + txt + "\"" + b;
    }
    if (txt.size() * 2 >= d.size() && !txt.empty()) return s + "\"" + txt + "\"";
    for (uint8_t c : d) {
        snprintf(b, sizeof b, "%02x ", c);
        s += b;
    }
    return s;
}

void ccDecodeXds(const std::vector<uint8_t>& bytes, std::vector<std::string>& lines)
{
    struct Pkt { std::vector<uint8_t> data; int sum = 0; };
    std::map<std::pair<int, int>, Pkt> open;
    std::pair<int, int> cur{-1, -1};
    for (size_t i = 0; i + 1 < bytes.size(); i += 2) {
        uint8_t b1 = bytes[i], b2 = bytes[i + 1];
        if (!oddParity(b1) || !oddParity(b2)) { cur = {-1, -1}; continue; }
        uint8_t c1 = b1 & 0x7F, c2 = b2 & 0x7F;
        if (c1 >= 0x01 && c1 <= 0x0E) {
            int cls = (c1 - 1) | 1;
            cur = {cls, c2};
            if (c1 & 1) { Pkt& p = open[cur]; p.data.clear(); p.sum = c1 + c2; }
            else if (!open.count(cur)) cur = {-1, -1};
            continue;
        }
        if (cur.first < 0) continue;
        if (c1 == 0x0F) {
            Pkt& p = open[cur];
            int sum = p.sum + c1 + c2;
            if ((sum & 0x7F) == 0) {
                std::string s = std::string("XDS ") + kXdsClass[cur.first] + " " + xdsDescribe(cur.first, cur.second, p.data);
                if (lines.empty() || lines.back() != s) lines.push_back(s);
            }
            open.erase(cur);
            cur = {-1, -1};
            continue;
        }
        if (c1 >= 0x10 && c1 <= 0x1F) { cur = {-1, -1}; continue; }
        Pkt& p = open[cur];
        p.data.push_back(c1);
        p.data.push_back(c2);
        p.sum += c1 + c2;
        if (p.data.size() > 32) { open.erase(cur); cur = {-1, -1}; }
    }
}

int ccCountXds(const std::vector<uint8_t>& bytes)
{
    std::vector<std::string> l;
    ccDecodeXds(bytes, l);
    return (int)l.size();
}
