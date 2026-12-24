// Телетекст: Хэмминг 8/4 и 24/18, наборы символов G0 (EN 300 706 §15),
// разбор страницы уровня 1 в клетки экрана (§12.2).
#pragma once
#include "util.h"
#include <array>
#include <map>

// ---------------------------------------------------------------- Хэмминг
namespace ham {
extern int dec[256];        // точное кодовое слово -> 0..15, иначе -1
extern int fix[256];        // с исправлением одиночной ошибки -> 0..15, иначе -1
extern u8 enc[16];
extern const u8 CODEWORDS[16];
inline int d(u8 x) { return dec[x]; }
int h2418(u8 b0, u8 b1, u8 b2);         // 18 бит данных или -1
void enc2418(int data, u8 out[3]);
inline u8 odd(int c) { c &= 0x7F; return (u8)(popcount8(c) % 2 == 0 ? c | 0x80 : c); }
// адрес пакета (точные кодовые слова): mag 1..8 (0 -> 8), row; false — не читается
bool mrag(const u8 *p, int &mag, int &row);
}

// ---------------------------------------------------------------- наборы символов
using Charset = std::array<char32_t, 96>;
extern const std::vector<std::pair<std::string, std::string>> CHARSET_NAMES;   // ключ -> название
const Charset &charset_table(const std::string &cs, int national);
std::string wst_service_charset(const std::string &label);
std::string wst_page_charset(const std::string &charset, int national);
bool is_arabic(char32_t c);
int national_of(int ctrl);              // 10-й байт заголовка (C11..C14) -> вариант C12C13C14
std::string guess_charset(const std::vector<const u8 *> &rows, int national = 1);
std::map<char32_t, int> charset_reverse(const Charset &t);
const char32_t *g2_latin();              // G2 латиница (tt_export: для записи X/26), 96 знаков с 0x20
const char32_t *nabts_supp();            // дополнительный набор NAPLPS, 96 знаков с 0x20
char32_t g2_extract(int code);           // G2 латиница для X/26 (0x20..0x7F)
char32_t diacritic_mark(int mode);       // режимы 0x11..0x1F -> комбинирующий знак (или 0)
std::string compose_nfc(char32_t base, char32_t mark);   // буква + знак -> одна буква (если есть)
char32_t nfd_base(const std::string &ch);                // первая буква разложения NFD
std::pair<char32_t, char32_t> nfd_split(const std::string &ch);  // (основа, знак) или (c, 0)
char32_t cc_special(int c);              // EIA-608 особые символы (0 — нет)

// ---------------------------------------------------------------- уровень 1
using Row = std::array<u8, 40>;
using Rows = std::map<int, Row>;           // ряд 0..24 -> 40 кодов
struct Cell {
    int r = 0, c = 0;         // c: 0..39 main page, 40..55 side panels (when enabled)
    std::string text = " ";   // символ (для мозаики/G3/DRCS — пусто)
    int mosaic = 0; bool sep = false;
    int g3 = 0;               // G3 smoothed mosaic / line drawing (EN 300 706 §15.7.2, 0 = none)
    int drcs = -1;            // DRCS character key: (sub<<7)|(normal<<6)|idx (sub 0..15, idx 0..47), -1 = none
    int fg = 7, bg = 0;       // 0..7 (Level 1) or 0..31 (Level 2.5 CLUT 0..3)
    bool flash = false, conceal = false;
    int flash_mode = 0;       // 0=steady, 1=normal, 2=invert phase, 3=adjacent CLUT (fg^8)
    bool underline = false, invert = false;
    bool bold = false, italic = false, prop = false;   // Level 3.5 Font Style (X/26 mode 0x0E)
    int w = 1, h = 1, bh = 1;
    bool box = false;
};
struct L25ObjectDef {
    int type = 1;                 // 1=Active, 2=Adaptive, 3=Passive
    std::vector<int> triplets;    // raw 18-bit triplets of object body
};
struct L25DrcsChar {
    int mode = 0;                 // 0=12x10x1b, 1=12x10x2b, 2=12x10x4b (L3.5), 3=6x5x4b
    std::array<uint8_t, 120> px{}; // 12x10 pixel colour indices (0..15)
};
struct L25Packets {
    std::map<int, std::array<int, 13>> x26, x28;
    // Resolved POP/GPOP objects: key = (src<<12)|(otype<<9)|N9 (src: 2=POP, 3=GPOP)
    std::map<int, L25ObjectDef> objects;
    // MOT Default Object keys to invoke automatically before page X/26 (EN 300 706 §13.8)
    std::vector<int> def_objects;
    // Resolved DRCS glyphs: key = (sub<<7)|(normal<<6)|char_idx (sub: 0..15, normal: 0=Global, 1=Normal; char_idx: 0..47)
    std::map<int, L25DrcsChar> drcs;
    // DCLUT4 & DCLUT16 tables (Global & Normal) from X/28/1 or M/29/1 (EN 300 706 §9.4.2.3)
    std::array<uint8_t, 4> dclut4_g = {0, 1, 2, 3}, dclut4_n = {0, 1, 2, 3};
    std::array<uint8_t, 16> dclut16_g = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
    std::array<uint8_t, 16> dclut16_n = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
};
struct L25Palette {
    uint32_t clut[32];
    int screen_col = 0;
    int row_col[25];
    bool black_bg_sub = false;
    int fg_remap = 0, bg_remap = 0;
    int left_cols = 0, right_cols = 0;   // Side panels width in columns (0..16, left+right <= 16)
    std::array<uint8_t, 4> dclut4_g = {0, 1, 2, 3}, dclut4_n = {0, 1, 2, 3};
    std::array<uint8_t, 16> dclut16_g = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
    std::array<uint8_t, 16> dclut16_n = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
    bool active = false;
};
using Over = std::map<std::pair<int, int>, std::string>;   // поправки X/26 (ряд, столбец) -> символ
std::vector<Cell> level1_cells(const Rows &rows, const Charset &t, const Charset *t2, const Over *over,
                               bool *has_flash = nullptr, bool *has_box = nullptr);
std::vector<Cell> level25_cells(const Rows &rows, const Charset &t, const Charset *t2, const Over *over,
                                const L25Packets *l25, L25Palette *pal_out = nullptr,
                                bool *has_flash = nullptr, bool *has_box = nullptr);
std::map<int, std::string> row_texts(const Rows &rows, const Charset &t, const Charset *t2, const Over *over);
// words of the rows that a short dictionary knows, read with set t at the start of each row and ESC switching to t2:
// tells which of the two sets a page starts its rows in (Ostankino 1993: pages with national option 0 start in Latin)
int words_known(const Rows &rows, const Charset &t, const Charset *t2);
// > 0: the words of the rows read better with Latin at the start of each row and ESC to Cyrillic than the other way
// round (latin_score of every word of 3+ letters, -3..3); nwords: the words counted
// sure: words a dictionary knows that only a Latin start explains (English before ESC, Russian after it)
double latin_first_vote(const Rows &rows, const Charset &cyr, const Charset &lat, int *nwords = nullptr, int *sure = nullptr);
// a Cyrillic page whose rows start in Latin, ESC to Cyrillic (Russian teletext without X/28: the receivers took that
// from the national option, 0 against the usual 4). versions: the copies of the page; nat0: its option is 0 in a
// stream of another one
bool rows_start_latin(const std::vector<const Rows *> &versions, const Charset &cyr, const Charset &lat, bool nat0,
                      double *vote = nullptr, int *words = nullptr);
// Russian teletext writes English names with the Latin letters of the same codes (no ESC to a second set):
// how much more the word looks English read in Latin than Russian read in Cyrillic (mean log probability
// of its letter pairs, abc_pairs.inc), -99 when the Russian dictionary knows it or a letter is outside
// both alphabets; enKnown: the English / German dictionary knows the Latin reading (words.cpp)
double latin_score(const std::u32string &cyr, const std::u32string &lat, bool *enKnown);
bool dict_known(const std::string &charset, const std::u32string &word);

// Teletext level detection (ETSI EN 300 706): 10 = Level 1, 15 = Level 1.5, 25 = Level 2.5, 35 = Level 3.5
int l25_triplet_level(int tr);
int l25_level_of(const L25Packets *l25, bool has_over = false);
const char *teletext_level_name(int lvl);
