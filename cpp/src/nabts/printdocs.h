// Printed documents: computer text a broadcaster sent as teletext pages for a printer at the other end
// (Channel 4 IDENT 1990: schedules, trailer playouts, transmission logs). Each subpage carries the next
// 880 bytes of a plain ASCII file - rows 1..22 x 40 bytes, cut without regard to words, with CR LF, TAB,
// NUL and ESC printer codes inside. Shown as teletext, CR (0x0D) is "double height" and the page is a mess;
// here the rows of each subpage are voted over every copy in the stream, put in subpage order and turned
// back into the text that was printed.
#pragma once
#include "pagebuild.h"

enum class IdentKind { Other, Screen, Print, Data };
IdentKind ident_kind(const Row& header);
std::string printer_text(const Bytes& bytes);
std::string allocation_summary(const std::string& text);
int export_ident(const std::string& stream, const std::string& dir);

struct PrintDoc {
    std::string page;            // "151"
    std::string title;           // from the cover subpage ("TRAILERS .. 7-FEB-1990"), else the first line
    std::string text;            // UTF-8, '\n' line ends; a row no copy came for is a run of U+2591
    int subpages = 0, rows = 0;  // data subpages and rows put together
    int lost = 0;                // rows of the data no copy came for
    int guessed = 0;             // bytes no copy read with right parity (taken as received)
};

struct ScrambledPage { std::string page, title; int subpages = 0; };

struct PrintDocs {
    std::vector<PrintDoc> docs;
    std::vector<ScrambledPage> scrambled;   // pages with a cover but random bytes after it: enciphered files
};

// Headers in row zero, 7-bit voted payloads in rows 1..22.
using IdentPages = std::map<int, std::map<int, Rows>>;
IdentPages collect_ident(const std::vector<Packet42>& packets);
PrintDocs printer_docs(const std::vector<Packet42> &st);
// dir/<page>.txt for every document and dir/index.txt; returns the number of files written (0: none)
int write_printer_docs(const PrintDocs &d, const std::string &dir, const std::string &source_name);

// Formatted IDENT display pages (directory, listings, print text, binary map) built from a .t42 stream.
// Empty if the stream does not contain Channel 4 IDENT pages.
struct IdentPageView {
    std::string title;
    std::vector<Rows> subpages;
};
std::map<std::string, IdentPageView> ident_formatted_pages(const std::string& t42_path);
