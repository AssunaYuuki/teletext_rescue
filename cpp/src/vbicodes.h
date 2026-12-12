#pragma once
// Fixed service lines of 625-line television:
//   VPS (EN 300 231, line 16 of field 1): 15 bytes, biphase at 2.5 Mbit/s (5 MHz half-bits): run-in, start code,
//       then bytes 3..15 - source/control data, sound, the label (CNI of the network, PIL = announced start
//       of the programme or a special code) and the programme type
//   WSS (EN 300 294, line 23 of field 1): 14 bits, each sent as 6 elements at 5 MHz (biphase) - aspect ratio,
//       film/camera mode, subtitles, surround sound, copy protection
#include <cstdint>
#include <string>
#include <vector>

// y = one line's samples (any scale), fs = samples per second. b = bytes 3..15 of the line (13)
bool vpsRead(const float* y, int n, double fs, uint8_t b[13]);
// the same for a line already known to carry VPS: reads the frames vpsRead leaves out (not for finding VPS)
bool vpsReadKnown(const float* y, int n, double fs, uint8_t b[13]);
struct VpsLabel {
    int cni = 0;          // 12 bits, e.g. 0xD88
    int day = 0, month = 0, hour = 0, minute = 0;
    int pty = 0;          // programme type (byte 15)
    int sound = 0;        // byte 5 bits 7-6: 0 unknown, 1 mono, 2 stereo, 3 two channels
};
VpsLabel vpsLabel(const uint8_t b[13]);
std::string vpsCniName(int cni);         // "VIVA", "" if not in the register
std::string vpsText(const uint8_t b[13]);   // one line for people

// The station's text in byte 4 (b[1]), one character a frame: b4 = (frame, byte 4 as read) in frame order.
// "" when byte 4 is no repeating text; period = frames a turn. VIVA: "V I V A", Novy Kanal: "NOVY.TV.",
// Eurosport "Eurospor". Read also where the capture lost frames (a card that keeps 2 frames of 3 shows the text
// in another order: "VI  AV  VA  IV"): bit 7 marks the first character, so a turn has exactly one marked one.
struct VpsTextStats {
    int stretches = 0;       // stretches of ~4 s the text was read on
    int lossy = 0;           // of them, stretches where the capture had lost frames
    int keepNum = 0, keepDen = 0;   // the commonest loss there: keepNum frames of every keepDen kept (2 of 3)
};
std::string vpsStationText(const std::vector<std::pair<int64_t, uint8_t>>& b4, int* period = nullptr, VpsTextStats* stats = nullptr);
// one name for people: the register's name when the station text is that name (VIVA, "Eurospor" = Eurosport),
// else the station's own text ("NOVY.TV", "DBP-2"), else the register's name, else a near register entry
// ("Studio 1+1?" for 7C1), else ""
std::string vpsDisplayName(const std::string& station, int cni);
std::string vpsCniGuess(int cni);        // a register entry of the same country one or two codes off: "Studio 1+1 (7C0)"

// A whole recording's VPS line: everything it tells. One reading = the 13 bytes of one frame.
struct VpsReading { int64_t frame = 0; uint8_t b[13] = {}; bool second = false; };   // second = read by vpsReadKnown
struct VpsFile {
    int cni = 0;
    std::string head;                  // one line: "VPS: NOVY.TV. · M1 (CNI 7C5) · ..."
    std::string name;                  // short name for the line map: station text, else the register name, else "CNI 7C5"
    std::string station;               // the text sent in byte 4, a character a frame ("" = none)
    std::vector<std::string> report;   // the full text
    std::string csv;                   // every frame read: frame; time; 13 bytes; the character of byte 4
    // what it was made from (to make it again with the clocks of the recording once the teletext is read)
    std::vector<VpsReading> readings;
    int64_t frames = 0;
    double fps = 25;
    int line = 0, field = 0;
};
// Clocks of the same recording that tell the real time (filled by the decoder when it has them)
struct VpsClocks {
    std::string ttDate;              // date in the teletext page headers ("Do 23.11.95"), "" = none
    std::string ttFrom, ttTo;        // first and last clock of the headers ("10:15:27")
    double ttSeconds = -1;           // broadcast seconds between them (-1 = not known)
    std::string vitcFrom, vitcTo;    // VITC time code first / last
    double vitcSeconds = -1;         // broadcast seconds VITC ran
    int64_t vitcFrames = 0;          // recording frames between those two VITC readings
};
// frames = frames in the recording, fps = 25, line / field = where it was read
VpsFile vpsAnalyse(const std::vector<VpsReading>& r, int64_t frames, double fps, int line, int field, const VpsClocks* clocks = nullptr);

// A line in the VPS format (biphase 2.5 Mbit/s, the VPS start code) that is not the VPS label: the uplink's or the
// station's own data. Eurosport 20.01.98 (satellite): lines 7 / 320 the date and clock in BCD (bits as VPS sends
// them: reversed), "20 01 98 18 22 46"; lines 8 / 321 the text " EUROSPORT ". One frame's bytes:
struct VpsData { bool clock = false; int day = 0, month = 0, year = 0, hour = 0, minute = 0, second = 0, at = -1; std::string text; };
bool vpsDataOf(const uint8_t b[13], VpsData& out, int clockAt = -1);   // clockAt: the byte the date starts at (-1 = look)
std::string vpsDataText(const VpsData& d);                            // "20.01.98 18:22:46" / "\"EUROSPORT\""
// a whole recording's such line: what it carries, voted (one line for the line map) and the report lines;
// the clock's first and last reading for the time of the broadcast
struct VpsDataFile { std::string kind; std::vector<std::string> report; std::string clockFrom, clockTo, date; double seconds = -1; };
VpsDataFile vpsDataAnalyse(const std::vector<VpsReading>& r, int64_t frames, double fps, int line, int field);

bool wssRead(const float* y, int n, double fs, int& bits);   // bits b0..b13 (b0 = bit 0)
std::string wssText(int bits);

// 525-line Wide Screen Signalling / CGMS-A (IEC 61880 / EIA-J CPR-1204, NTSC line 20 / 283):
// reference pulse (1T high, 1T low at fsc/8 = 447.443 kHz) + 20 NRZ bits LSB-first (14 payload + 6 CRC-6).
bool wss525CrcOk(uint32_t bits20);
bool wss525Read(const float* y, int n, double fs, uint32_t& bits20);
std::string wss525Text(uint32_t bits20);

// European broadcast network identification database (ETSI TS 101 231 / EBU, 880+ networks):
// maps 8/30 format 1 NI, 8/30 format 2 CNI, PDC CNI and VPS CNI to country and station name.
struct NetworkEntry {
    const char* country;
    const char* name;
    uint16_t ni8301;
    uint16_t cni8302;
    uint16_t cniPdc;
    uint16_t cniVps;
};
const NetworkEntry* networkByVps(int cni);
const NetworkEntry* networkBy8301(int ni);
const NetworkEntry* networkBy8302(int cni);
const NetworkEntry* networkByPdc(int cni);
std::string networkName8301(int ni);
std::string networkName8302(int cni);
std::string networkCountry8301(int ni);
std::string networkCountry8302(int cni);
std::string networkCountryVps(int cni);

// Teletext packet 8/30 format 2 — PDC (EN 300 706 §9.8.2 / EN 300 231 §8.2.1).
struct Pdc8302 {
    int lci = 0;           // Label Channel Identifier (0..3)
    bool luf = false;      // Label Update Flag
    bool prf = false;      // Prepare to Record Flag
    bool mi = false;       // Mode Identifier
    int pcs = 0;           // Programme Control Status audio: 0 unknown, 1 mono, 2 stereo, 3 dual
    int cni = 0;           // 16-bit Country & Network Identifier (EN 300 706 / 8/30-2)
    int day = 0, month = 0, hour = 0, minute = 0;   // PIL (Programme Identification Label)
    int pty = 0;           // Programme Type (0..255)
    std::string status;    // 20-byte status display (trimmed ASCII)
};
bool pdc8302Decode(const uint8_t pkt42[42], Pdc8302& out);
std::string pdcPilText(int day, int month, int hour, int minute);
std::string pdcPtyName(int pty);
std::string pdc8302Text(const Pdc8302& p);
