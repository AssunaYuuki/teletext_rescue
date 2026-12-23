#include "finds.h"
#include "arjcheck.h"
#include "ttdata.h"
#include "teledata.h"
#include "wstdata.h"
#include "eurodata.h"
#include "biznestext.h"
#include "decoder.h"
#include "faxg4.h"
#include "itsidl.h"
#include "en300708.h"
#include "vbiextra.h"
#include "pcxfix.h"
#include "png.h"
#include "rar.h"
#include "tvinform.h"
#include "telesoft.h"
#include "util.h"
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <set>

namespace {
const char* const kTvi = "\xD0\xA2\xD0\x92-\xD0\xB8\xD0\xBD\xD1\x84\xD0\xBE\xD1\x80\xD0\xBC";              // ТВ-информ
const char* const kBt = "\xD0\x91\xD0\xB8\xD0\xB7\xD0\xBD\xD0\xB5\xD1\x81-\xD0\xA2\xD0\xB5\xD0\xBA\xD1\x81\xD1\x82";   // Бизнес-Текст

std::string lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }

// a RAR archive unpacked into <path>_files (rar.cpp); the note for the find, "" when it is not a RAR archive
std::string unpackRar(const std::string& path, const std::vector<uint8_t>& d, std::vector<std::string>* list = nullptr)
{
    if (d.size() < 7 || memcmp(d.data(), "Rar!", 4)) return "";
    std::vector<RarEntry> es;
    std::string err;
    if (!rarExtract(d, es, err)) return "RAR: " + err;
    int ok = 0, files = 0;
    std::string dir = path + "_files", bad;
    for (auto& e : es) {
        if (e.dir) continue;
        files++;
        if (list) list->push_back(e.name + (e.ok ? "" : " - " + e.error));
        if (!e.ok) { bad += (bad.empty() ? "" : ", ") + e.name + ": " + e.error; continue; }
        std::string name;   // no way out of the folder
        for (auto& part : split(e.name, '/'))
            if (!part.empty() && part != "." && part != "..") name = name.empty() ? part : path_join(name, part);
        if (name.empty()) continue;
        try {
            std::string out = path_join(dir, name);
            make_dirs(dirname(out));
            write_file(out, e.data.data(), e.data.size());
            ok++;
        } catch (...) {}
    }
    return fmt("RAR archive unpacked into %s_files: %d of %d files", basename(path).c_str(), ok, files) + (bad.empty() ? "" : "; not unpacked: " + bad);
}

std::string byExtension(const std::string& name)
{
    std::string e = lower(name.substr(name.find_last_of('.') == std::string::npos ? name.size() : name.find_last_of('.') + 1));
    if (e == "arj") return "ARJ archive";
    if (e == "zip") return "ZIP archive";
    if (e == "rar") return "RAR archive";
    if (e == "txt" || e == "doc" || e == "lst") return "text";
    if (e == "tif" || e == "tiff") return "TIFF image";
    if (e == "exe" || e == "com") return "DOS program";
    if (e == "gif") return "GIF image";
    if (e == "pcx") return "PCX image";
    if (e == "eml") return "e-mail message";
    if (e == "htm" || e == "html" || e == "shtml") return "web page";
    if (e == "mid" || e == "midi") return "MIDI audio";
    if (e == "jpg" || e == "jpeg") return "JPEG image";
    return e.empty() ? "" : e + " file";
}

// TIFF: the compression of the first directory (3/4 = CCITT fax)
std::string tiffKind(const Bytes& d)
{
    if (d.size() < 8) return "TIFF image";
    bool le = d[0] == 'I';
    auto u16 = [&](size_t i) -> uint32_t { return i + 2 > d.size() ? 0 : le ? d[i] | d[i + 1] << 8 : d[i] << 8 | d[i + 1]; };
    auto u32 = [&](size_t i) -> uint32_t { return i + 4 > d.size() ? 0 : le ? u16(i) | u16(i + 2) << 16 : u16(i) << 16 | u16(i + 2); };
    uint32_t ifd = u32(4), w = 0, h = 0, comp = 0;
    uint32_t n = u16(ifd);
    for (uint32_t k = 0; k < n && k < 64; k++) {
        size_t e = ifd + 2 + 12 * k;
        uint32_t tag = u16(e), type = u16(e + 2), v = type == 3 ? u16(e + 8) : u32(e + 8);
        if (tag == 256) w = v;
        if (tag == 257) h = v;
        if (tag == 259) comp = v;
    }
    std::string s = comp == 4 ? "TIFF image, fax CCITT G4" : comp == 3 ? "TIFF image, fax CCITT G3" : "TIFF image";
    if (w && h) s += fmt(", %ux%u", w, h);
    return s;
}
}

std::string fileTypeOf(const std::string& path, const std::string& name)
{
    Bytes d;
    try { if (!path.empty() && exists(path)) d = read_file(path); } catch (...) {}
    if (d.size() >= 4) {
        if ((d[0] == 'I' && d[1] == 'I' && d[2] == 42) || (d[0] == 'M' && d[1] == 'M' && d[3] == 42)) {
            std::string k = tiffKind(d);
            if (k.find("fax") == std::string::npos) {   // the directory lost with the last blocks: the strips still decode
                int w = 0, h = 0;
                std::vector<uint8_t> px, t(d.begin(), d.end());
                std::string note;
                if (faxTiffDecode(t, w, h, px, note)) k = fmt("TIFF image, fax CCITT G4, %dx%d", w, h);
            }
            return k;
        }
        if (d[0] == 0x60 && d[1] == 0xEA) return "ARJ archive";
        if (d[0] == 'P' && d[1] == 'K' && d[2] == 3 && d[3] == 4) return "ZIP archive";
        if (d[0] == 'R' && d[1] == 'a' && d[2] == 'r' && d[3] == '!') return "RAR archive";
        if (d[0] == 'G' && d[1] == 'I' && d[2] == 'F') return "GIF image";
        if (d[0] == 0xFF && d[1] == 0xD8) return "JPEG image";
        if (d[0] == 'B' && d[1] == 'M') return "BMP image";
        if (d[0] == 0x0A && d[1] <= 5 && d[2] == 1) return "PCX image";
        if (d[0] == 'M' && d[1] == 'Z') return "DOS / Windows program";
        if (d[0] == 'M' && d[1] == 'T' && d[2] == 'h' && d[3] == 'd') return "MIDI audio";
        if (d.size() >= 9 && memcmp(d.data(), "TESSARC\r\n", 9) == 0) return "RAI TESSARC archive";
        size_t text = 0, n = std::min<size_t>(d.size(), 4096);
        for (size_t i = 0; i < n; i++) text += d[i] >= 32 || d[i] == '\r' || d[i] == '\n' || d[i] == '\t';
        if (text * 100 >= n * 97) return "text";
    }
    std::string e = byExtension(name);
    return e.empty() ? "data" : e;
}

// the first n bytes of a UTF-8 text, not cutting a character in two
static std::string utf8Head(const std::string& s, size_t n)
{
    if (s.size() <= n) return s;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    return s.substr(0, n);
}

void addTviFinds(std::vector<Find>& out, const TviStream& t, const std::string& where)
{
    std::string svc = t.rate < 0 ? std::string(kTvi) + " (Norpak packets, 5.73 Mbit/s)" : std::string(kTvi) + (t.rate == 0 ? " (f\xD0\xA2" "1)" : t.rate == 1 ? " (f\xD0\xA2" "2)" : " (f\xD0\xA2" "3, 6.94 Mbit/s)");
    if (!t.d8Lines.empty()) {
        if (t.rate == 1) svc = std::string(kTvi) + " (RTR D8)";
        Find x;
        x.kind = Find::Text; x.service = svc; x.where = where;
        x.name = t.rate == 1 ? "RTR D8 / fT1 transfer" : "fT1 file transfer"; x.type = "packet report";
        x.text = t.report;
        x.status = t.fileInfo.empty() && t.rate == 1 ? "Waiting for file data" : fmt("%zu files",t.fileInfo.size());
        out.push_back(x);
    }
    for (auto& f : t.fileInfo) {
        Find x;
        x.kind = f.path.empty() && !f.have ? Find::Announced : Find::File;
        x.name = f.name; x.shortName = f.shortName != f.name ? f.shortName : "";
        x.type = f.note.rfind("Norpak-26:", 0) == 0 ? (f.have ? "Norpak-26 proprietary encoded data" : "Norpak-26 file description") : fileTypeOf(f.path, f.name);
        x.service = svc; x.where = where;
        x.when = f.time.empty() ? "" : "written " + f.time;
        x.size = f.size; x.blocks = f.blocks; x.have = f.have;
        x.status = f.have >= f.blocks ? "complete" : fmt("%d of %d blocks", f.have, f.blocks) + (f.damaged.empty() ? "" : fmt(" + %zu damaged", f.damaged.size()));
        if (!t.d8Lines.empty()) {
            bool ft1=f.name.rfind("FT1_",0)==0;
            x.blockBytes = ft1 ? 29 : 13;
            if (ft1) x.service=std::string(kTvi)+" (RTR fT1)";
            x.type = f.name.substr(f.name.find_last_of('.')+1);
            size_t n = f.size - f.unread.size();
            x.status = fmt("%zu/%u bytes (%.2f%%), unverified",n,f.size,100.*n/f.size);
        }
        x.path = f.path;
        x.note = f.note;
        x.text = f.text;
        x.unread = f.unread;
        if (!f.damaged.empty()) {
            std::string m;
            for (int b : f.damaged) m += (m.empty() ? "" : " ") + fmt("%d", b);
            x.note += (x.note.empty() ? "" : "; ") + std::string("damaged blocks (CRC does not match): ") + m;
        }
        if (!f.missing.empty()) {
            std::string m;
            for (int b : f.missing) m += (m.empty() ? "" : " ") + fmt("%d", b);
            x.note += (x.note.empty() ? "" : "; ") + std::string("blocks not received: ") + m;
        }
        out.push_back(x);
    }
    // Norpak: the source beacon (who sends, when the data was last updated)
    for (auto& b : t.beacons) {
        Find x;
        x.kind = Find::Text;
        size_t q = b.find('"', 1);
        x.name = "source beacon: " + (q != std::string::npos ? b.substr(1, q - 1) : b);
        x.type = "service information, records D5 F3 C9 06";
        x.service = svc; x.where = where;
        size_t u = b.find("updated ");
        x.when = u != std::string::npos ? b.substr(u, 27) : "";
        size_t m = b.rfind("- ");
        x.status = m != std::string::npos ? b.substr(m + 2) : "";
        x.text = {b};
        x.note = "the source beacon of the ТВ-информ packet channel: source name, time of the last update, version word";
        out.push_back(x);
    }
    if (t.rate < 0 || t.words.empty()) return;
    // fТ3 (RTR): the stream itself, shown as soon as its lines are read (whole files are rare: most of the
    // service's lines are not captured), and the readable texts in it
    if (t.rate == 2) {
        Find x;
        x.kind = Find::Text;
        x.name = "file transfer stream (RTR): " + fmt("%zu lines read", t.words.size());
        x.type = "records 7E 80 80 80 80, CRC-32";
        x.service = svc; x.where = where;
        x.status = t.report.size() > 1 ? strip(t.report[1]) : "reading";
        if (!t.beacons.empty()) {
            size_t c = t.beacons[0].find("clock ");
            if (c != std::string::npos) x.when = t.beacons[0].substr(c + 6, t.beacons[0].find(',', c) - c - 6);
        }
        x.text = t.report;
        x.note = t.report.size() > 2 ? strip(t.report[2]) : "";
        out.push_back(x);
        if (!t.texts.empty()) {
            Find y;
            y.kind = Find::Text;
            std::string first = t.texts[0];
            for (auto& c : first) if (c == '\r' || c == '\n') c = ' ';
            y.name = "texts: " + utf8Head(strip(first), 60) + "...";
            y.type = "text, ASCII (WMO bulletins)";
            y.service = svc; y.where = where;
            y.status = fmt("%zu pieces", t.texts.size());
            for (auto& p : t.texts) {
                std::string l;
                for (char c : p) {
                    if (c == '\r') continue;
                    if (c == '\n') { y.text.push_back(l); l.clear(); } else l += c;
                }
                if (!l.empty()) y.text.push_back(l);
                y.text.push_back("----");
            }
            for (auto& l : y.text) y.size += l.size() + 1;
            out.push_back(y);
        }
        if (!t.meteo.empty()) {
            Find y;
            y.kind = Find::Text;
            int n = 0;
            for (auto& l : t.meteo) n += l.rfind("      Аэродром", 0) == 0;
            y.name = fmt("weather: WMO bulletins, %d METAR reports in Russian", n);
            y.type = "text, UTF-8 (METAR / TAF / SYNOP)";
            y.service = svc; y.where = where;
            y.status = fmt("%zu lines", t.meteo.size());
            y.text = t.meteo;
            for (auto& l : y.text) y.size += l.size() + 1;
            out.push_back(y);
        }
        if (!t.catalog.empty()) {
            Find y;
            y.kind = Find::Announced;
            y.name = fmt("files of the inserter: %zu names", t.catalog.size());
            y.type = "file list";
            y.service = svc; y.where = where;
            y.status = "contents not in the recording (sent on lines the capture does not keep)";
            y.text = t.catalog;
            for (auto& l : y.text) y.size += l.size() + 1;
            out.push_back(y);
        }
        return;
    }
    TviSummary s = tviSummarize(t);
    if (s.kind != TviSummary::Data && s.kind != TviSummary::Test) return;
    Find x;
    x.kind = s.kind == TviSummary::Data ? Find::Text : Find::Test;
    x.name = s.kind == TviSummary::Data ? "document" : "test message of the inserter";
    for (auto& l : s.text) if (s.kind == TviSummary::Data && !strip(l).empty()) { x.name = "document: " + utf8Head(strip(l), 70) + "..."; break; }
    x.type = "text, " + s.charset;
    x.service = svc; x.where = where;
    x.status = fmt("%d lines with data", s.dataLines);
    x.size = 0;
    for (auto& l : s.text) x.size += l.size() + 1;
    x.text = s.text;
    x.note = s.what;
    out.push_back(x);
}

void addBtFinds(std::vector<Find>& out, const BtCatalog& c, const std::string& where, const std::string& dir,
                const FindStatus& status)
{
    std::vector<BtWritten> written;
    std::string keyNote;
    // a folder that cannot be written (no rights, disk full) must not end the program: the catalogue is still listed
    if (!dir.empty() && c.hasData())
        try { written = c.writeFiles(dir, keyNote, status); }
        catch (const std::exception& e) { keyNote = std::string("files not written: ") + e.what(); }
    addBtFinds(out, c, where, written, keyNote);
}

void addBtFinds(std::vector<Find>& out, const BtCatalog& c, const std::string& where, const std::vector<BtWritten>& written,
                const std::string& keyNote, int64_t nowFrame)
{
    std::string svc = std::string(kBt) + " (teletext catalogue)";
    std::map<std::string, BtWritten> got;
    for (auto& w : written) if (w.carvedFrom.empty() && w.archiveFrom.empty()) got[w.name] = w;
    std::map<std::string, BtProgress> prog;
    for (auto& p : c.progress(3, nowFrame)) prog[p.name] = p;
    // the table of files: the blocks as they stand now, and what the last writing made of the file
    auto table = [&](Find& x, const BtWritten* w) {
        auto it = prog.find(x.name);
        if (it == prog.end()) return;
        BtProgress p = it->second;
        p.kind = x.type;
        if (w && w->rowsHave) {
            p.written = true; p.decrypted = w->decrypted; p.open = w->open; p.checkOk = w->checkOk;
            p.readPct = w->readPct; p.path = w->path; p.content = w->content; p.check = w->check;
            if (w->blockBytes > 0 && w->blockBytes != p.blockBytes && p.size > 0) {   // the form the writing found
                p.blockBytes = w->blockBytes;
            }
        }
        x.bt = std::make_shared<const BtProgress>(std::move(p));
    };
    for (auto& f : c.files()) {
        Find x;
        x.kind = Find::Announced;
        x.name = f.name;
        x.type = byExtension(f.name);
        x.service = svc; x.where = where + (f.page.empty() ? "" : ", page " + f.page);
        x.when = f.date;
        x.blocks = f.blocks;
        x.blockBytes = 800;
        if (f.size > 0) x.size = (uint64_t)f.size;
        x.have = 0;
        std::string s;
        for (int b : f.sent) s += (s.empty() ? "" : " ") + fmt("%d", b);
        x.status = fmt("announced %d times", f.copies) + (f.blocks > 0 ? fmt(", %d blocks", f.blocks) : "");
        x.note = (s.empty() ? std::string("") : "blocks the catalogue said were on the air: " + s + "; ") +
                 "the blocks are rows 1-20 of the catalogue pages (8-bit, encrypted unless the file is sent open)" +
                 (f.check.empty() ? "" : "; row 23: " + f.check);
        auto g = got.find(f.name);
        if (g != got.end() && g->second.rowsHave) {
            const BtWritten& w = g->second;
            x.kind = Find::File;
            x.path = w.path;
            x.unread = w.unread;
            x.have = w.blocksHave;
            x.blockBytes = w.blockBytes;
            x.type = fileTypeOf(w.path, f.name);
            x.status = fmt("%.1f%% read%s; %d of %d blocks, %d of %d rows received", w.readPct, w.checkOk ? ", checks OK" : "", w.blocksHave,
                           std::max(w.blocks, w.blocksHave), w.rowsHave, w.rows) +
                       (w.decrypted ? ", decrypted" : w.open ? ", sent open (not encrypted)" : ", as sent (encrypted)") + (w.content.empty() ? "" : "; " + w.content) +
                       (w.check.empty() ? "" : "; check: " + w.check);
            x.note = (w.text.empty() ? std::string("") : "text: " + w.text + "; ") + keyNote + "; " + x.note;
            if (!w.text.empty() && x.type != "text") {
                try {
                    std::string view = read_text(w.text);
                    size_t at = 0;
                    while (at < view.size() && x.text.size() < 600) {
                        size_t end = view.find('\n', at);
                        std::string line = view.substr(at, end == std::string::npos ? std::string::npos : end - at);
                        if (!line.empty() && line.back() == '\r') line.pop_back();
                        x.text.push_back(line);
                        if (end == std::string::npos) break;
                        at = end + 1;
                    }
                } catch (...) {}
            }
        }
        table(x, g != got.end() ? &g->second : nullptr);
        out.push_back(x);
    }
    // files the catalogue does not name: one file sent under several names, its copies voted together
    for (auto& w : written) {
        if (w.combinedOf.empty() || !w.rowsHave) continue;
        Find x;
        x.kind = Find::File;
        x.name = w.name;
        x.path = w.path;
        x.unread = w.unread;
        x.type = fileTypeOf(w.path, w.name);
        x.service = svc;
        x.where = where;
        x.have = w.blocksHave;
        x.blocks = w.blocks;
        x.blockBytes = w.blockBytes;
        std::string names;
        for (auto& n : w.combinedOf) names += (names.empty() ? "" : ", ") + n;
        x.status = fmt("%.1f%% read%s; one file sent as %s - all their copies voted together", w.readPct, w.checkOk ? ", checks OK" : "", names.c_str()) +
                   (w.decrypted ? ", decrypted" : w.open ? ", sent open (not encrypted)" : ", as sent (encrypted)") + (w.check.empty() ? "" : "; check: " + w.check);
        x.note = keyNote;
        out.push_back(x);
    }
    // every file unpacked from a received ARJ: readable text and pictures open straight from the live finds window
    for (auto& w : written) {
        if (w.archiveFrom.empty()) continue;
        Find x;
        x.kind = Find::File;
        x.name = w.name;
        x.path = w.path;
        x.type = fileTypeOf(w.path, w.name);
        x.service = svc;
        x.where = where + "; inside " + w.archiveFrom;
        if (w.archiveSize >= 0) x.size = (uint64_t)w.archiveSize;
        x.status = fmt("%.1f%% read; unpacked from %s", w.readPct, w.archiveFrom.c_str()) +
                   (w.check.empty() ? "" : "; " + w.check);
        x.note = w.text.empty() ? "" : "text: " + w.text;
        out.push_back(x);
    }
    // whole files of the sender's disk found inside the leftovers of the sent files (9.07.94: JINN.EXE, its READ.ME)
    for (auto& w : written) {
        if (w.carvedFrom.empty()) continue;
        Find x;
        x.kind = Find::File;
        x.name = w.name;
        x.path = w.path;
        x.unread = w.unread;
        x.type = fileTypeOf(w.path, w.name);
        x.service = svc;
        x.where = where + "; inside " + w.carvedFrom;
        x.status = fmt("%.1f%% read; %s, found whole in the old disk contents of %s", w.readPct, w.content.c_str(), w.carvedFrom.c_str());
        x.note = (w.carvedEntry.empty() ? std::string("no FAT entry of this size on the disk: named by where it lies")
                                        : "FAT entry on the sender's disk: " + w.carvedEntry) +
                 (w.text.empty() ? std::string() : "; text: " + w.text) + "; all the disk's directory entries: leftovers\\catalog.txt";
        out.push_back(x);
    }
    // a few packets 8/31 with noise for text are teletext rows read with a wrong address (Ukrainian
    // Партнер-Телетекст 1999: 7-12 of them, text "08,, ,,,"), not the «Бизнес-Текст» data channel
    int alnum = 0;
    for (unsigned char ch : c.dataText()) alnum += isalnum(ch) != 0;
    if (c.dataPackets() >= 20 && alnum >= 8) {
        Find x;
        // not part of the receiver: a service descriptor sent in the signal with the channel data
        x.kind = Find::Text;
        x.name = "service descriptor: " + c.dataText();
        x.type = "service information, packets 8/31 (independent data lines)";
        x.service = svc; x.where = where;
        x.status = fmt("%lld packets", (long long)c.dataPackets());
        x.text = {c.dataText()};
        x.note = "service information (descriptor) of the data channel, sent with the signal";
        out.push_back(x);
    }
}

std::vector<Find> findsOf(const DecodeResult& r)
{
    if (r.finds) return *r.finds;
    return findsCompute(r, nullptr);
}

void prepareFinds(DecodeResult& r, const FindStatus& status)
{
    r.finds = std::make_shared<const std::vector<Find>>(findsCompute(r, status));
}

void addInterTvFinds(std::vector<Find>& out, const ItsIdl& its, const std::string& dir)
{
    if (!its.itvFound()) return;
    const std::string svc = "InterTVNet (TV-Inform St Petersburg, packets 8/31 with BCH)";
    const std::string where = "teletext lines";
    // where VbiDump.ax puts a file (under C:\IBS\ROOT\): kinds 1 and 2 in S<service>\ - the service number is
    // never set there, so always S0 -; kind 3 in the folder the access list gives its resource (BDA_ACL_GetResource;
    // VbiDump drops a file whose resource is not listed or not open to its card, here all are kept, unknown
    // ones in R<n>)
    ItvAcl acl;
    for (auto& f : its.itvFiles())
        if (f.resource == 0 && f.name == "aclinfo.dat" && f.complete) acl = itvAclOf(f.data);
    auto folder = [&](int kind, int res) {
        if (kind < 3) return std::string("S0");
        std::string d = acl.folderOf(res);
        return d.empty() ? fmt("R%d", res) : d;
    };
    for (auto& f : its.itvFiles()) {
        Find x;
        x.kind = Find::File;
        x.name = f.name;
        x.service = svc;
        x.where = where;
        x.size = f.size;
        x.status = f.complete ? (f.copies > 1 ? fmt("complete (%d copies)", f.copies) : "complete") : fmt("%zu of %u bytes", f.data.size(), f.size);
        if (!f.data.empty()) {
            bool aclFile = f.resource == 0 && f.name == "aclinfo.dat" && f.kind >= 3;
            std::string p = path_join(path_join(dir, aclFile ? "acl" : folder(f.kind, f.resource)), f.complete ? f.name : f.name + ".part");
            try {
                make_dirs(dirname(p));
                write_file(p, f.data.data(), f.data.size());
                x.path = p;
            } catch (...) {}
            if (f.complete && !x.path.empty() && f.name.rfind(".@") == std::string::npos) {
                std::string n = unpackRar(x.path, f.data, &x.text);
                if (!n.empty()) x.note = n;
            }
        }
        x.type = f.resource == 0 && f.name == "aclinfo.dat" ? "access list (resources, their groups, subscribers' cards)"
                                                            : (x.path.empty() ? "data" : fileTypeOf(x.path, f.name));
        size_t pc = f.name.rfind(".@");
        if (pc != std::string::npos && pc > 0 && pc + 2 < f.name.size() && f.name.find_first_not_of("0123456789", pc + 2) == std::string::npos)
            x.type = "piece " + f.name.substr(pc + 2) + " of " + f.name.substr(0, pc);
        x.note = fmt("resource %d, kind %d, flags %02X", f.resource, f.kind, f.flags) + (x.note.empty() ? "" : "; " + x.note);
        out.push_back(x);
    }
    // a big file comes in pieces <name>.@0, <name>.@1 ...: joined in order, as the «Рубрикатор» (Show2k.exe) does
    std::map<std::pair<int, std::string>, std::map<int, const ItvFile*>> pieces;
    for (auto& f : its.itvFiles()) {
        size_t at = f.name.rfind(".@");
        if (at == std::string::npos || at == 0 || at + 2 >= f.name.size()) continue;
        std::string num = f.name.substr(at + 2);
        if (num.size() > 5 || num.find_first_not_of("0123456789") != std::string::npos) continue;
        pieces[{f.resource, f.name.substr(0, at)}][atoi(num.c_str())] = &f;
    }
    for (auto& kv : pieces) {
        const auto& pm = kv.second;
        int last = pm.rbegin()->first, have = 0;
        std::string missing;
        std::vector<uint8_t> joined;
        for (int k = 0; k <= last; k++) {
            auto it = pm.find(k);
            if (it == pm.end() || !it->second->complete) {
                missing += (missing.empty() ? "" : " ") + fmt("%d", k);
                continue;
            }
            have++;
            if (missing.empty()) joined.insert(joined.end(), it->second->data.begin(), it->second->data.end());
        }
        Find x;
        x.kind = Find::File;
        x.name = kv.first.second;
        x.service = svc;
        x.where = where;
        x.blocks = last + 1;
        x.have = have;
        x.blockBytes = 0;
        x.size = joined.size();
        x.status = missing.empty() ? fmt("complete, joined from %d pieces", last + 1) : fmt("%d of %d pieces (or more)", have, last + 1);
        x.note = fmt("resource %d, pieces %s.@0 .. .@%d", kv.first.first, kv.first.second.c_str(), last) +
                 (missing.empty() ? "" : "; pieces not received: " + missing);
        if (missing.empty()) {
            std::string p = path_join(path_join(dir, folder(pm.begin()->second->kind, kv.first.first)), kv.first.second);
            try {
                make_dirs(dirname(p));
                write_file(p, joined.data(), joined.size());
                x.path = p;
            } catch (...) {}
            std::string n = x.path.empty() ? "" : unpackRar(x.path, joined, &x.text);
            if (!n.empty()) x.note += "; " + n;
        }
        x.type = x.path.empty() ? byExtension(kv.first.second) : fileTypeOf(x.path, kv.first.second);
        if (x.type.empty()) x.type = "data";
        out.push_back(x);
    }
    if (!acl.resources.empty() || !acl.groups.empty() || acl.cards) {
        Find x;
        x.kind = Find::Text;
        x.name = fmt("InterTVNet access list: %zu resources, %zu groups, %d subscribers' records", acl.resources.size(), acl.groups.size(), acl.cards);
        x.type = acl.type == 2 ? "access list, personal" : "access list, public";
        x.service = svc;
        x.where = where;
        x.status = acl.ok ? "read to the end" : "read in part (an entry it does not know)";
        for (auto& r : acl.resources)
            x.text.push_back(fmt("resource %d: folder %s", r.first, r.second.a.c_str()) + (r.second.b.empty() ? "" : ", " + r.second.b) +
                             (r.second.flag ? " (flag)" : ""));
        for (auto& g : acl.groups) {
            std::string l = fmt("group %d%s: resources", g.first, g.first == 0 ? " (open to everyone)" : "");
            for (int v : g.second) l += fmt(" %d", v);
            x.text.push_back(l);
        }
        if (acl.cards)
            x.text.push_back(fmt("%d subscribers' records (which card opens which group), RC5-encrypted with the card's key: "
                                 "not readable without the card", acl.cards));
        x.note = "aclinfo.dat (acl_dll.dll): a receiver keeps group 0 and the groups its card opens";
        out.push_back(x);
    }
    Find x;
    x.kind = Find::Text;
    x.name = fmt("InterTVNet data channel: %zu files", its.itvFiles().size());
    x.type = "data broadcasting, packets X/31 of magazine 8 (BCH 63/51, CRC-16)";
    x.service = svc;
    x.where = where;
    x.status = fmt("%lld packets right (%lld corrected), %lld lost", (long long)its.itvGood(), (long long)its.itvCorrected(), (long long)its.itvLost());
    x.text = its.report();
    x.note = "files of InterTVNet 7.30 (VbiDump.ax): sent open, the access list decides which resources a subscriber keeps";
    out.push_back(x);
}

std::vector<Find> findsCompute(const DecodeResult& r, const FindStatus& status)
{
    std::vector<Find> out;
    // DVB subtitles drawn as pictures (decodeTs): one find a subtitle, shown as it was on the screen
    if (isDvb(r)) {
        std::string sd = path_join(legacyReportDir(r.path), "dvb_subtitles");
        try {
            if (exists(path_join(sd, "index.txt")))
                for (auto& l : split(read_text(path_join(sd, "index.txt")), '\n')) {
                    auto f = split(l, '\t');
                    if (f.size() < 7) continue;
                    double a = atof(f[3].c_str()), b = atof(f[4].c_str());
                    Find x;
                    x.kind = Find::File;
                    x.name = f[0];
                    x.type = "subtitle picture (" + f[1] + ")";
                    x.service = "DVB subtitles (EN 300 743)";
                    x.where = "PID " + f[2] + ", language " + f[1];
                    x.when = fmt("%d:%04.1f - %d:%04.1f", (int)(a / 60), fmod(a, 60.0), (int)(b / 60), fmod(b, 60.0));
                    x.status = fmt("%sx%s, shown %.1f s", f[5].c_str(), f[6].c_str(), b - a);
                    x.path = path_join(sd, f[0]);
                    std::error_code ec;
                    x.size = (uint64_t)std::filesystem::file_size(std::filesystem::u8path(x.path), ec);
                    out.push_back(x);
                }
        } catch (...) {}
    }
    // the time code line (ORT 2001 line 6): the time on the air
    if (r.timeCode.size() >= 3) {
        Find x;
        x.kind = Find::Text;
        const std::string& t = r.timeCode[2];
        size_t c = t.find(": ");
        x.name = "time on the air: " + (c != std::string::npos ? t.substr(c + 2) : t);
        x.type = "time code";
        size_t p = r.timeCode[0].find(" (line ");
        x.service = "time code line";
        x.where = p != std::string::npos ? r.timeCode[0].substr(p + 2, r.timeCode[0].find(')', p) - p - 2) : "";
        size_t q = r.timeCode[1].find("; ");
        x.status = q != std::string::npos ? r.timeCode[1].substr(q + 2) : r.timeCode[1];
        x.text = r.timeCode;
        x.note = "1 MHz reference burst and one symbol per frame (2.5 MHz = 1, 1.67 MHz = 0, 1.0 MHz = second mark), 25 a second";
        out.push_back(x);
    }
    for (auto& t : r.tvinform) {
        std::string w;
        if (!t.d8Lines.empty()) w = t.d8Lines;
        else if (t.rate < 0) {
            for (auto& li : r.lines)
                if (li.kind.rfind("TV-Inform packets", 0) == 0) w += (w.empty() ? "lines " : ", ") + fmt("%d", li.lineNo) + (li.field == 2 ? "/f2" : "");
            if (w.empty()) w = "lines 7-9";
        } else if (t.joined || t.rate == 2) {   // one stream over several lines
            std::set<std::pair<int, int>> ls;
            for (auto& x : t.words) ls.insert({x.field, x.lineNo});
            for (auto& x : ls) w += (w.empty() ? "lines " : ", ") + fmt("%d", x.second);
            if (!ls.empty()) w += fmt(" field %d", ls.begin()->first);
        } else if (!t.words.empty())
            w = fmt("line %d field %d", t.words[0].lineNo, t.words[0].field);
        addTviFinds(out, t, w);
    }
    // «Бизнес-Текст»: the packets of a live capture (binary rows too), else the teletext engine's stream
    std::string stem = r.path.substr(0, r.path.rfind('.'));
    {   // 525 lines: data that is not for a screen (wstdata.h), of several services. From the packets as received: the pages are
        // made of a .t42 without them
        std::string t34 = ends_with_i(r.path, ".t34") ? r.path : r.teletext.project.empty() ? "" : path_join(r.teletext.project, basename(stem_path(r.path)) + ".t34");
        std::string clean;
        if (!t34.empty() && !ends_with_i(r.path, ".t34")) {
            const std::string whole = t34.substr(0, t34.size() - 4) + ttAsReceived();
            clean = t34.substr(0, t34.size() - 4) + ttSlowPackets();
            if (!exists(clean)) clean.clear();
            if (exists(whole)) t34 = whole;
        }
        if (!t34.empty() && exists(t34)) {
            try {
                const std::string up = r.teletext.project.empty() ? "" : dirname(r.teletext.project);
                auto folder = [&](const std::string& name) { return ends_with_i(up, "_vbi") ? path_join(up, name) : stem + "_" + name; };
                const WstDataPages data = wstDataOf(t34), slow = wstSlowDataOf(t34, data, clean);
                if (status && (!data.empty() || !slow.empty())) status("Teletext: reading the data services");
                addWstDataFinds(out, data, "WST lines", folder);
                addWstDataFinds(out, slow, "WST lines, 5.55 Mbit/s signal", folder);
            } catch (const std::exception&) {}
        }
    }
    std::string t42 = ends_with_i(r.path, ".t42") ? r.path : exists(stem + ".raw.t42") ? stem + ".raw.t42" : "";
    if (t42.empty() && !r.teletext.project.empty() && exists(path_join(r.teletext.project, "stream.t42"))) t42 = path_join(r.teletext.project, "stream.t42");
    // pages built from the live decoder's stream (decoder.cpp liveTeletext): the stream has the recording's name
    std::string own = r.teletext.project.empty() ? "" : path_join(r.teletext.project, basename(stem_path(r.path)) + ".t42");
    if (t42.empty() && !own.empty() && exists(own)) t42 = own;
    if (!t42.empty()) {
        // the data rows of a recording come from its live packets (.raw.t42) when it has them: the file decoder's
        // stream repairs parity and spoils 8-bit bytes (ntvtest: its copies agree with the live ones in 5-15 bytes
        // of 40), so a stream gives the catalogue only then (weight 0)
        auto trust = [](const std::string& p) {
            if (p.size() > 8 && p.compare(p.size() - 8, 8, ".raw.t42") == 0) return 1;
            std::string vbiDir = dirname(dirname(p));   // <recording>_vbi/teletext/stream.t42
            if (vbiDir.size() > 4 && vbiDir.compare(vbiDir.size() - 4, 4, "_vbi") == 0 && exists(vbiDir.substr(0, vbiDir.size() - 4) + ".raw.t42"))
                return 0;
            return 1;
        };
        // 525 lines (USA): the European and Russian file services were never sent there, what looks like one is chance
        const bool usa = ends_with_i(r.path, ".t34") || r.teletext.system.rfind("525-line", 0) == 0;
        BtCatalog c = usa ? BtCatalog() : btCatalogOf(t42, trust(t42));
        // the same transmission in other recordings next to this one (the tape played again): their copies of
        // the blocks fill the rows this one lost. A recording's live packets (.raw.t42) and the decoder's stream
        // are read both
        std::string merged;
        if (!c.empty()) {
            std::set<std::string> streams, own;
            std::string mine = stem + ".raw.t42";
            for (const std::string& p : {mine, r.teletext.project.empty() ? std::string() : path_join(r.teletext.project, "stream.t42")})
                if (!p.empty() && p != t42 && exists(p)) { streams.insert(p); own.insert(p); }
            std::error_code ec;
            for (auto& de : std::filesystem::directory_iterator(std::filesystem::u8path(dirname(r.path)), ec)) {
                std::string p = de.path().u8string();
                if (p.size() > 8 && p.compare(p.size() - 8, 8, ".raw.t42") == 0 && p != t42 && std::filesystem::u8path(p) != std::filesystem::u8path(mine)) {
                    streams.insert(p);
                    std::string st = path_join(p.substr(0, p.size() - 8) + "_vbi", "teletext/stream.t42");
                    if (exists(st)) streams.insert(st);
                }
            }
            for (auto& p : streams) {
                BtCatalog o = btCatalogOf(p, trust(p));
                if (own.count(p) || c.sameFiles(o)) {
                    c.merge(o);
                    if (!own.count(p)) merged += (merged.empty() ? "" : ", ") + basename(p);
                }
            }
        }
        std::string w;
        std::set<int> seen;
        for (auto& li : r.lines)
            if (li.kind.find("WST") != std::string::npos && seen.insert(li.lineNo + 1000 * li.field).second)
                w += (w.empty() ? "lines " : ", ") + fmt("%d", li.lineNo) + (li.field == 2 ? "/f2" : "");
        // the files: next to the teletext folder of the results
        std::string dir = !r.teletext.project.empty() ? path_join(dirname(r.teletext.project), "biznestext_files") : stem + "_biznestext_files";
        if (!usa) addBtFinds(out, c, (w.empty() ? "teletext lines" : w) + (merged.empty() ? "" : "; with " + merged), dir, status);
        addTtDataFinds(out, ttDataPagesOf(t42), w.empty() ? "teletext lines" : w);
        std::string tddir = !r.teletext.project.empty() ? path_join(dirname(r.teletext.project), "teledata_files") : stem + "_teledata_files";
        if (!usa) addTeledataFinds(out, teledataPagesOf(t42), w.empty() ? "teletext lines" : w, tddir);
        if (!usa) {   // European WST & X/31 services (3DA Web-Push, RAI Telesoftware/878/Borsa, Skydata, EuroNews Reuters, ...)
            EuroDataCollector ed = euroDataOf(t42);
            if (!r.teletext.project.empty()) {
                std::string decStream = path_join(r.teletext.project, "stream.t42");
                if (decStream != t42 && exists(decStream)) {
                    EuroDataCollector ed2 = euroDataOf(decStream);
                    if (ed2.activityCount() > ed.activityCount()) ed = std::move(ed2);
                }
            }
            if (!ed.empty()) {
                std::string eddir = !r.teletext.project.empty() ? path_join(dirname(r.teletext.project), "eurodata_files") : stem + "_eurodata_files";
                addEuroDataFinds(out, ed, w.empty() ? "teletext lines" : w, eddir, true);
            }
        }
        if (!usa) {   // BBC Ceefax telesoftware: BBC BASIC programs, run in the BBC Micro window
            std::string tdir = !r.teletext.project.empty() ? path_join(dirname(r.teletext.project), "telesoftware") : stem + "_telesoftware";
            auto progs = telesoftOf(t42);
            if (!progs.empty()) addTelesoftFinds(out, progs, w.empty() ? "teletext lines" : w, tdir);
        }
        ItsIdl its = usa ? ItsIdl() : itsIdlOf(t42);
        if (!usa && !r.teletext.project.empty()) {
            std::string decodedPath = path_join(r.teletext.project, "stream.t42");
            if (decodedPath != t42 && exists(decodedPath)) {
                ItsIdl decoded = itsIdlOf(decodedPath);
                if (decoded.good() + decoded.itvGood() > its.good() + its.itvGood()) its = decoded;
            }
        }
        if (its.found()) {
            // the packets X/31 are ITS data channels: the «Бизнес-Текст» descriptor made of them is noise
            out.erase(std::remove_if(out.begin(), out.end(), [](const Find& f) { return f.type == "service information, packets 8/31 (independent data lines)"; }),
                      out.end());
            Find x;
            x.kind = Find::Text;
            int64_t keys = 0, open = 0, enc = 0;
            std::set<uint32_t> rx;
            for (auto& kv : its.channels()) {
                auto& t = kv.second.types;
                if (t.count("key")) keys += t.at("key");
                if (t.count("open")) open += t.at("open");
                if (t.count("encrypted")) enc += t.at("encrypted");
                rx.insert(kv.second.receivers.begin(), kv.second.receivers.end());
            }
            x.name = "ITS data channels (packets X/31)" + std::string(keys ? fmt(": keys for %zu subscribers' receivers", rx.size()) : "");
            x.type = "data broadcasting, packets X/31 (independent data lines, format A)";
            x.service = "IBS of ITS (ТЕЛЕИНФ / TV-Inform St Petersburg)";
            x.where = w.empty() ? "teletext lines" : w;
            x.status = fmt("%lld packets with right CRC; %lld key, %lld open, %lld encrypted messages", (long long)its.good(), (long long)keys,
                           (long long)open, (long long)enc);
            x.text = its.report();
            x.note = "the encrypted data needs the subscriber's hardware key; the keys go to each receiver by its number";
            out.push_back(x);
        }
        if (its.itvFound()) {
            // InterTVNet: the files, written next to the teletext folder of the results
            std::string idir = !r.teletext.project.empty() ? path_join(dirname(r.teletext.project), "intertvnet_files") : stem + "_intertvnet_files";
            addInterTvFinds(out, its, idir);
        }
        // Generic ETSI EN 300 708 decoders (IDL Format A/B, Page Format Clear / NexTView EPG,
        // Packet 8/30 Format 2 PDC, and EACEM Teletext triggers)
        {
            En300708Scanner sc = en300708ScanFile(t42);
            auto guides = sc.nextviewGuides();
            if (!r.teletext.project.empty()) {
                std::string decStream = path_join(r.teletext.project, "stream.t42");
                if (decStream != t42 && exists(decStream)) {
                    En300708Scanner sc2 = en300708ScanFile(decStream);
                    for (auto& alternate : sc2.nextviewGuides()) {
                        auto same = std::find_if(guides.begin(), guides.end(), [&](const auto& guide) {
                            return guide.page == alternate.page && guide.provider == alternate.provider;
                        });
                        if (same == guides.end()) guides.push_back(std::move(alternate));
                        else if (same->programmes.size() < alternate.programmes.size()) *same = std::move(alternate);
                    }
                    if (sc2.pdc().packets + (int64_t)sc2.pfcStreams().size() * 10 > sc.pdc().packets + (int64_t)sc.pfcStreams().size() * 10)
                        sc = std::move(sc2);
                }
            }
            std::string whereStr = w.empty() ? "teletext lines" : w;
            if (guides.empty() && !r.teletext.project.empty()) {
                NextviewGuide ttGuide;
                if (parseTeletextTvGuide(r.teletext.project, ttGuide)) guides.push_back(std::move(ttGuide));
            }
            for (auto& guide : guides) {
                Find f;
                f.kind = Find::Text;
                f.name = guide.provider == "Teletext TV Guide" ? "Teletext TV Guide (EPG)" : "NexTView EPG";
                f.type = guide.provider == "Teletext TV Guide" ? "Teletext Schedule" : "ETS 300 707";
                f.service = guide.provider;
                f.where = fmt("%s %03X", guide.provider == "Teletext TV Guide" ? "pages" : "PFC page", guide.page);
                f.status = fmt("%zu channels, %zu recovered events", guide.channels.size(), guide.programmes.size());
                f.text = nextviewText(guide);
                f.nextview = std::make_shared<const NextviewGuide>(std::move(guide));
                out.push_back(std::move(f));
            }
            if (sc.hasPdc()) {
                Find f;
                f.kind = Find::Text;
                f.name = "PDC programme delivery control (packet 8/30 format 2)";
                f.type = "EN 300 231 PDC";
                f.service = "Teletext 8/30-2 PDC";
                f.where = whereStr;
                f.status = fmt("%lld packets across %zu label channel(s)", (long long)sc.pdc().packets, sc.pdc().byLci.size());
                f.text = sc.pdcReport();
                out.push_back(std::move(f));
            }
            if (sc.hasPfc()) {
                Find f;
                f.kind = Find::Text;
                int64_t totalBlk = 0;
                bool hasNextView = false;
                for (const auto& kv : sc.pfcStreams()) {
                    totalBlk += kv.second.blocksTotal;
                    if (kv.second.pgno == 0x1DF || kv.second.pgno == 0x2DF || kv.second.pgno == 0x3DF || sc.epgPages().count(kv.second.pgno) != 0) hasNextView = true;
                }
                f.name = hasNextView ? "Page Format Clear / NexTView EPG (EN 300 708)" : "Page Format Clear data blocks (EN 300 708)";
                f.type = "EN 300 708 PFC";
                f.service = hasNextView ? "NexTView EPG / PFC" : "Teletext PFC";
                f.where = whereStr;
                f.status = fmt("%lld blocks across %zu stream(s)", (long long)totalBlk, sc.pfcStreams().size());
                f.text = sc.pfcReport();
                out.push_back(std::move(f));
            }
            if (sc.hasIdl() && !its.found() && !its.itvFound()) {
                Find f;
                f.kind = Find::Text;
                int64_t okPkts = 0;
                size_t nCh = 0;
                for (const auto& kv : sc.idlStreams()) if (kv.second.crcOk >= 3) { okPkts += kv.second.crcOk; nCh++; }
                f.name = fmt("Independent Data Lines — IDL (EN 300 708): %zu channel(s)", nCh);
                f.type = "EN 300 708 IDL Format A/B";
                f.service = "Teletext IDL (X/30-X/31)";
                f.where = whereStr;
                f.status = fmt("%lld CRC-verified packets", (long long)okPkts);
                f.text = sc.idlReport();
                out.push_back(std::move(f));
            }
            if (!sc.eacemTriggers().empty()) {
                Find f;
                f.kind = Find::Text;
                f.name = fmt("EACEM Teletext interactive triggers (%zu)", sc.eacemTriggers().size());
                f.type = "EACEM TP 14-99-16 triggers";
                f.service = "EACEM Teletext";
                f.where = whereStr;
                f.status = fmt("%zu verified trigger(s)", sc.eacemTriggers().size());
                for (const auto& tr : sc.eacemTriggers()) f.text.push_back(triggerLine(tr));
                out.push_back(std::move(f));
            }
        }
    }
    if (!r.triggers.empty()) {
        Find f;
        f.kind = Find::Text;
        f.name = fmt("ATVEF / WebTV interactive triggers (%zu)", r.triggers.size());
        f.type = "EIA-746-A / ATVEF triggers";
        f.service = "ATVEF / WebTV (line 21)";
        f.where = "line 21 text mode (T2)";
        f.status = fmt("%zu verified trigger(s)", r.triggers.size());
        for (const auto& tr : r.triggers) f.text.push_back(triggerLine(tr));
        out.push_back(std::move(f));
    }
    return out;
}

void addTeledataFinds(std::vector<Find>& out, const TeledataPages& t, const std::string& where, const std::string& dir)
{
    const std::string service = "TeletextData Petersburg / \xD0\xA2\xD1\x85\xD0\xA2 2/200";
    std::vector<TeledataBlock> blocks = t.blocks();
    TeledataCatalog cat = teledataCatalogue(blocks);
    if (cat.files.empty()) return;
    auto safeName = [](const std::string& name) {
        std::string s;
        for (unsigned char c : name) s += c < 32 || c > 126 || strchr("\\/:*?\"<>|", c) ? '_' : (char)c;
        return s.empty() || s == "." || s == ".." ? "file" : s;
    };
    auto textLines = [](const std::vector<uint8_t>& data) {
        std::vector<std::string> lines;
        std::string line;
        for (uint8_t c : data) {
            if (c == '\r' || c == 0x1A) continue;
            if (c == '\n') { lines.push_back(line); line.clear(); }
            else line += utf8Of866(c);
        }
        if (!line.empty()) lines.push_back(line);
        return lines;
    };
    auto writeFind = [&](Find& x, const std::string& name, const std::vector<uint8_t>& data) {
        if (dir.empty() || data.empty()) return;
        try {
            make_dirs(dir);
            x.path = path_join(dir, safeName(name));
            write_file(x.path, data);
        } catch (const std::exception& e) {
            x.note += (x.note.empty() ? "" : "; ") + std::string("file not written: ") + e.what();
        }
    };
    Find directory;
    directory.kind = Find::File;
    directory.name = "dir.log";
    directory.type = "file catalogue, CP866 text";
    directory.service = service;
    directory.where = where + fmt(", page %03X, subcode %04X", cat.page, cat.sub);
    directory.status = fmt("%zu files announced, %d copies voted", cat.files.size(), cat.copies);
    directory.size = cat.bytes.size();
    directory.text = textLines(cat.bytes);
    writeFind(directory, directory.name, cat.bytes);
    if (!directory.path.empty()) openableCopy(directory.path, true);
    out.push_back(std::move(directory));

    std::map<int, std::vector<const TeledataBlock*>> bySlot;
    for (const auto& b : blocks) bySlot[b.page << 16 | b.sub].push_back(&b);
    for (const auto& f : cat.files) {
        Find x;
        x.kind = Find::File;
        x.name = f.name;
        x.service = service;
        x.size = f.size;
        x.blocks = (int)((f.size + kTeledataBlockBytes - 1) / kTeledataBlockBytes);
        x.blockBytes = kTeledataBlockBytes;
        std::vector<int> pages;
        for (int p = f.firstPage, i = 0; i < f.pageCount; i++, p = teledataNextBcd(p)) pages.push_back(p);
        x.where = where + fmt(", pages 8%02X-8%02X", f.firstPage, pages.back());
        std::string ext = f.name.substr(f.name.find_last_of('.') == std::string::npos ? f.name.size() : f.name.find_last_of('.') + 1);
        for (char& c : ext) c = (char)tolower((unsigned char)c);
        bool textExt = ext == "txt" || ext == "doc" || ext == "lst" || ext == "log";
        std::vector<uint8_t> data;
        std::vector<char> lost;
        std::vector<std::string> missing;
        std::vector<std::vector<uint8_t>> alts;
        data.reserve(f.size);
        lost.reserve(f.size);
        alts.reserve(f.size);
        int copies = 0;
        for (int sub = 0; sub <= 0x99 && (int)missing.size() + x.have < x.blocks; sub = teledataNextBcd(sub)) {
            for (int p : pages) {
                int index = x.have + (int)missing.size();
                if (index >= x.blocks) break;
                auto it = bySlot.find((0x800 | p) << 16 | (0x1000 | sub));
                if (it == bySlot.end()) continue;
                std::vector<const TeledataBlock*> candidates;
                bool controlSlot = false;
                for (const TeledataBlock* b : it->second) {
                    controlSlot |= b->control;
                    if (!b->control) candidates.push_back(b);
                }
                if (candidates.empty() || (controlSlot && textExt)) continue;
                bool last = index + 1 == x.blocks;
                const TeledataBlock* b = nullptr;
                auto duplicate = [&](const TeledataBlock* candidate) {
                    if (textExt) return false;
                    for (size_t at = 0; at + kTeledataBlockBytes <= data.size(); at += kTeledataBlockBytes)
                        if (!memcmp(data.data() + at, candidate->data.data(), kTeledataBlockBytes)) return true;
                    return false;
                };
                for (const TeledataBlock* candidate : candidates) {
                    bool suitable = textExt ? candidate->mixed && candidate->text : !candidate->mixed && candidate->entropy >= 7.0;
                    if (!suitable || duplicate(candidate)) continue;
                    if (!textExt && f.pageCount == 1) {
                        int known = std::count(candidate->known.begin(), candidate->known.end(), 1);
                        int bestKnown = b ? std::count(b->known.begin(), b->known.end(), 1) : -1;
                        if (!b || known > bestKnown || (known == bestKnown && candidate->copies > b->copies)) b = candidate;
                    } else if (!b || candidate->seedRows > b->seedRows) b = candidate;
                }
                if (!b && controlSlot && !last) continue;   // service record and its damaged copies, not a file block
                if (!b && last)
                    for (const TeledataBlock* candidate : candidates)
                        if (candidate->mixed == textExt) { b = candidate; break; }
                size_t take = (size_t)std::min<uint64_t>(kTeledataBlockBytes, f.size - data.size());   // uint64_t: size_t is 32 bits on x86
                if (!b) {
                    missing.push_back(fmt("%03X/%02X", 0x800 | p, sub));
                    data.resize(data.size() + take, 0);
                    lost.resize(lost.size() + take, 1);
                    alts.resize(alts.size() + take);
                    continue;
                }
                x.have++;
                copies += b->copies;
                for (size_t k = 0; k < take; k++) {
                    data.push_back(b->data[k]);
                    lost.push_back(!b->known[k]);
                    alts.push_back(b->alts[k]);
                    if (!b->known[k]) x.unread.push_back((long)data.size() - 1);
                }
            }
        }
        if (data.size() < f.size) {
            size_t n = f.size - data.size();
            data.resize(f.size, 0);
            lost.resize(f.size, 1);
            alts.resize(f.size);
            for (size_t i = 0; i < n; i++) x.unread.push_back((long)(f.size - n + i));
            missing.push_back("blocks whose positions did not come");
        }
        x.unread.clear();
        for (size_t i = 0; i < data.size(); i++) if (lost[i]) x.unread.push_back((long)i);
        x.status = x.have == x.blocks && x.unread.empty() ? "complete" : fmt("%d of %d blocks, %zu bytes not received", x.have, x.blocks, x.unread.size());
        x.note = fmt("630 bytes a block; %d block copies voted by their repeated readings", copies);
        if (!missing.empty()) {
            x.note += "; blocks not received or not file data: ";
            for (const auto& m : missing) x.note += (m == missing.front() ? "" : " ") + m;
        }
        writeFind(x, f.name, data);
        x.type = x.path.empty() ? byExtension(f.name) : fileTypeOf(x.path, f.name);
        bool arj = data.size() >= 2 && data[0] == 0x60 && data[1] == 0xEA;
        if (arj || ext == "arj") {
            ArjCheck c = arjCheck(data, &lost);
            if (c.archive) {
                bool encrypted = false;
                for (const auto& e : c.files) encrypted |= e.why.find("encrypted") != std::string::npos;
                if (!encrypted && c.good() < (int)c.files.size()) {
                    std::string repairLog;
                    int mended = arjRepair(data, &lost, &alts, repairLog, 3);
                    for (size_t first = 0; first < data.size() && !mended;) {
                        if (alts[first].empty()) { first++; continue; }
                        size_t end = first + 1, combinations = (int)alts[first].size() + 1;
                        while (end < data.size() && end - first < 8 && !alts[end].empty()) {
                            int next = combinations * ((int)alts[end].size() + 1);
                            if (next > 64) break;
                            combinations = next;
                            end++;
                        }
                        if (end - first >= 2 && combinations <= 64) {
                            std::vector<uint8_t> before(data.begin() + first, data.begin() + end);
                            for (int choice = 0; choice < combinations && !mended; choice++) {
                                int q = choice;
                                for (size_t k = first; k < end; k++) {
                                    size_t options = alts[k].size() + 1, v = q % options;
                                    q /= (int)options;
                                    data[k] = v ? alts[k][v - 1] : before[k - first];
                                }
                                ArjCheck test = arjCheck(data, &lost);
                                if (test.archive && test.headerOk && test.complete && !test.files.empty() && test.good() == (int)test.files.size()) {
                                    mended = 1;
                                    repairLog += fmt("bytes %zu-%zu chosen from the repeated copies by CRC\n", first, end - 1);
                                }
                            }
                            if (!mended) std::copy(before.begin(), before.end(), data.begin() + first);
                        }
                        first++;
                    }
                    if (mended) {
                        c = arjCheck(data, &lost);
                        if (!x.path.empty()) write_file(x.path, data);
                        x.note += "; " + repairLog;
                    }
                }
                x.note += "; " + c.summary();
                for (const auto& e : c.files) if (!e.ok) x.note += "; " + e.name + ": " + e.why;
                if (encrypted) {
                    x.note += "; ARJ Garble: the contents are encrypted, a password is required";
                    x.status += "; encrypted";
                }
                if (!x.path.empty()) {
                    std::string xd = x.path + "_files";
                    try {
                        std::string list = arjExtract(c, xd);
                        x.text = split(list, '\n');
                        while (!x.text.empty() && x.text.back().empty()) x.text.pop_back();
                        if (!list.empty() && exists(xd)) write_file(path_join(xd, "_unpacked.txt"), list.data(), list.size());
                        for (const auto& e : c.files) if (!e.data.empty()) openableCopy(path_join(xd, safeName(e.name)), true);
                    } catch (const std::exception& e) { x.note += "; not unpacked: " + std::string(e.what()); }
                }
            }
        } else if (textExt) {
            x.text = textLines(data);
            if (!x.path.empty()) openableCopy(x.path, true, &x.unread);
        }
        out.push_back(std::move(x));
    }
}

void addTtDataFinds(std::vector<Find>& out, const TtDataPages& t, const std::string& where)
{
    for (auto& d : t.pages()) {
        Find x;
        x.kind = Find::Text;
        std::string first;
        for (auto& l : d.text) if (!strip(l).empty()) { first = strip(l).substr(0, 60); break; }
        x.name = fmt("data page %03X/%04X", d.page, d.sub) + (first.empty() ? (d.zeros ? ": zero bytes" : "") : ": " + first);
        x.type = d.text.empty() ? (d.zeros ? "data, all zero bytes" : "binary data") : "text";
        std::string h = strip(d.headerText);
        x.service = "teletext" + (h.empty() ? std::string("") : " (" + h + ")") + ", Hamming 8/4 data page";
        x.where = where + fmt(", page %03X, subcode %04X", d.page, d.sub);
        x.status = fmt("%d copies, %zu bytes", d.copies, d.data.size()) + (d.unread ? fmt(", %d not read", d.unread) : "");
        x.size = d.data.size();
        std::string hx;
        for (uint8_t b : d.head) hx += fmt("%02X ", b);
        while (hx.size() >= 3 && hx.compare(hx.size() - 3, 3, "00 ") == 0) hx.resize(hx.size() - 3);
        x.note = std::string(d.inhibit ? "display inhibited (C10); " : "") + "row 1: " + strip(hx) +
                 "; rows 2-24 carry the data, two Hamming 8/4 codewords per byte, low nibble first";
        x.text = d.text;
        if (x.text.empty()) {   // binary: as hex lines of 16 bytes
            for (size_t i = 0; i < d.data.size(); i += 16) {
                std::string l;
                for (size_t k = i; k < std::min(d.data.size(), i + 16); k++) l += fmt("%02X ", d.data[k]);
                x.text.push_back(strip(l));
            }
        }
        out.push_back(x);
    }
}

// ---------------------------------------------------------------- files Windows can open
namespace {
bool sameExt(const std::string& path, const std::string& ext)
{
    size_t dot = path.find_last_of('.'), sl = path.find_last_of("\\/");
    if (dot == std::string::npos || (sl != std::string::npos && dot < sl)) return false;
    return lower(path.substr(dot)) == ext;
}
}  // namespace

std::string combineReceptions(const std::string& path, const std::vector<std::string>& others, std::string& outPath)
{
    std::vector<Bytes> copies{read_file(path)};
    for (auto& o : others) copies.push_back(read_file(o));
    std::string log = "combined: " + path + "\n";
    for (auto& o : others) log += "    with: " + o + "\n";
    Bytes m = combineCopies(copies, log);
    if (m.empty()) return log;
    std::string name = path.substr(path.find_last_of("\\/") + 1);
    std::string dir = path_join(path.substr(0, path.find_last_of("\\/")), name + "_combined");
    make_dirs(dir);
    outPath = path_join(dir, name);
    write_file(outPath, m);
    if (m.size() >= 4 && m[0] == 0x60 && m[1] == 0xEA) {
        ArjCheck c = arjCheck(m);
        log += "\nunpacked into " + name + "_files:\n" + arjExtract(c, path_join(dir, name + "_files"));
    } else {
        std::vector<long> un;
        for (size_t i = 0; i < m.size(); i++) if (!m[i]) un.push_back((long)i);
        openableCopy(outPath, true, &un);
    }
    write_file(path_join(dir, "combined.txt"), log.data(), log.size());
    return log;
}

std::string openableCopy(const std::string& path, bool refresh, const std::vector<long>* unread)
{
    if (path.empty() || !exists(path)) return "";
    // HTML web pages: open in browser with inline Web Audio MIDI player if .mid soundtrack exists (never download .mid or convert to .txt)
    if (sameExt(path, ".htm") || sameExt(path, ".html")) {
        std::string playable = makePlayableMidiHtml(path, refresh);
        return !playable.empty() ? playable : path;
    }
    if (!refresh && exists(path + ".txt")) return path + ".txt";
    if (!refresh && exists(path + ".png")) return path + ".png";
    Bytes d;
    try { d = read_file(path); } catch (...) { return ""; }
    if (d.size() < 8) return "";
    auto copyAs = [&](const std::string& ext) -> std::string {
        if (sameExt(path, ext)) return path;
        std::string out = path + ext;
        try { write_file(out, d); } catch (...) { return ""; }
        return out;
    };
    auto pngOf = [&](const Image& im) -> std::string {
        try { png_save(path + ".png", im); } catch (...) { return ""; }
        return path + ".png";
    };
    // pictures
    if ((d[0] == 'I' && d[1] == 'I' && d[2] == 42) || (d[0] == 'M' && d[1] == 'M' && d[3] == 42)) {
        int w = 0, h = 0;
        std::vector<uint8_t> px, t(d.begin(), d.end());
        std::string note;
        if (faxTiffDecode(t, w, h, px, note) && w > 0 && h > 0) {   // fax G4: Windows' viewer often cannot
            Image im(w, h, 0xFFFFFF);
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (px[(size_t)y * w + x]) im.set(x, y, 0);
            return pngOf(im);
        }
        return copyAs(".tif");
    }
    if (d[0] == 0x0A && d[1] <= 5 && d[2] == 1) {
        Image im;   // put together again where bytes were lost (the line above fills the lines lost)
        if (pcxDecode(d, unread ? *unread : std::vector<long>(), im, true)) { copyAs(".pcx"); return pngOf(im); }
        return copyAs(".pcx");
    }
    if (d[0] == 'G' && d[1] == 'I' && d[2] == 'F') return copyAs(".gif");
    if (d[0] == 0xFF && d[1] == 0xD8) return copyAs(".jpg");
    if (d[0] == 'B' && d[1] == 'M') return copyAs(".bmp");
    // archives (7-Zip, WinRAR open them all; Windows itself ZIP)
    if (d[0] == 0x60 && d[1] == 0xEA) return copyAs(".arj");
    if (d[0] == 'P' && d[1] == 'K' && d[2] == 3 && d[3] == 4) return copyAs(".zip");
    if (d[0] == 'R' && d[1] == 'a' && d[2] == 'r' && d[3] == '!') {   // unpacked by rar.cpp: the folder opens
        std::string c = copyAs(".rar");
        unpackRar(path, d);
        return exists(path + "_files") ? path + "_files" : c;
    }
    if (d[2] == '-' && d[3] == 'l' && (d[4] == 'h' || d[4] == 'z') && d[6] == '-') return copyAs(".lzh");
    if (d[0] == 0x1A && d[1] >= 1 && d[1] <= 11 && d.size() > 16) {   // ARC: a DOS name of up to 12 characters, 0 at its end
        int k = 2;
        while (k < 15 && d[k] > 0x20 && d[k] < 0x7F) k++;
        if (k > 2 && d[k] == 0) return copyAs(".arc");
    }
    if (d[0] == 'Z' && d[1] == 'O' && d[2] == 'O') return copyAs(".zoo");
    if (d[0] == 0x1F && d[1] == 0x8B) return copyAs(".gz");
    // documents
    if (d[0] == 0xD0 && d[1] == 0xCF && d[2] == 0x11 && d[3] == 0xE0) return copyAs(".doc");   // Word 97+ / Excel
    if (d[0] == 0x31 && d[1] == 0xBE && d[2] == 0 && d[3] == 0) return copyAs(".doc");         // Word for Windows 1-2
    if (d[0] == 0xDB && d[1] == 0xA5) return copyAs(".doc");                                   // Word 2.0
    if (!memcmp(d.data(), "{\\rtf", 5)) return copyAs(".rtf");
    if (!memcmp(d.data(), "%PDF", 4)) return copyAs(".pdf");
    if (!memcmp(d.data(), "%!PS", 4)) return copyAs(".ps");
    if (d[0] == 0x09 && d[1] == 0x04 && d[2] == 0x06 && d[3] == 0) return copyAs(".xls");      // Excel 4
    // DOS text (CP866) -> UTF-8 .txt for Notepad
    size_t text = 0, n = std::min<size_t>(d.size(), 4096);
    for (size_t i = 0; i < n; i++) text += d[i] >= 32 || d[i] == '\r' || d[i] == '\n' || d[i] == '\t' || d[i] == 0x1A;
    if (text * 100 >= n * 97) {
        // Windows text (CP1251: р..я = F0-FF) or DOS (CP866: а..п = A0-AF, р..я = E0-EF)
        size_t w = 0, dos = 0;
        for (uint8_t c : d) { w += c >= 0xF2; dos += c >= 0xA0 && c <= 0xAF; }
        auto win = [](uint8_t c) -> std::string {
            if (c >= 0xC0) return from_cp(0x410 + (c - 0xC0));
            if (c == 0xA8) return from_cp(0x401);
            if (c == 0xB8) return from_cp(0x451);
            if (c == 0xB9) return from_cp(0x2116);
            if (c < 0x80) return std::string(1, (char)c);
            return "?";
        };
        std::string s;
        for (uint8_t c : d) if (c != 0x1A) s += c == '\r' || c == '\n' || c == '\t' ? std::string(1, (char)c) : w > dos ? win(c) : utf8Of866(c);
        try { write_file(path + ".txt", s.data(), s.size()); } catch (...) { return ""; }
        return path + ".txt";
    }
    return "";
}
