#include "teletext.h"

namespace {
#include "gen_tables.inc"
}

// ================================================================ Хэмминг
namespace ham {
int dec[256], fix[256];
u8 enc[16];
const u8 CODEWORDS[16] = {0x15, 0x02, 0x49, 0x5E, 0x64, 0x73, 0x38, 0x2F, 0xD0, 0xC7, 0x8C, 0x9B, 0xA1, 0xB6, 0xFD, 0xEA};
static struct Init {
    Init() {
        for (int d = 0; d < 16; d++) {
            int b[4]; for (int i = 0; i < 4; i++) b[i] = (d >> i) & 1;
            int p1 = 1 ^ b[0] ^ b[2] ^ b[3], p2 = 1 ^ b[0] ^ b[1] ^ b[3], p3 = 1 ^ b[0] ^ b[1] ^ b[2];
            int p4 = 1 ^ (p1 ^ p2 ^ p3 ^ b[0] ^ b[1] ^ b[2] ^ b[3]);
            int v[8] = {p1, b[0], p2, b[1], p3, b[2], p4, b[3]};
            int w = 0; for (int i = 0; i < 8; i++) w |= v[i] << i;
            enc[d] = (u8)w;
        }
        for (int x = 0; x < 256; x++) {
            dec[x] = fix[x] = -1;
            int cand = -1, ncand = 0;
            for (int d = 0; d < 16; d++) {
                if (enc[d] == x) { dec[x] = fix[x] = d; }
                else if (popcount8(enc[d] ^ x) == 1) { cand = d; ncand++; }
            }
            if (dec[x] < 0 && ncand == 1) fix[x] = cand;
        }
    }
} init_;

static const int POS[18] = {3, 5, 6, 7, 9, 10, 11, 12, 13, 14, 15, 17, 18, 19, 20, 21, 22, 23};
int h2418(u8 b0, u8 b1, u8 b2) {
    unsigned w = b0 | (b1 << 8) | (b2 << 16);
    auto bit = [&](int p) { return (w >> (p - 1)) & 1; };
    // the syndrome of the five checks names the bit a single error is in; the sixth (all 24 bits) tells one
    // error (mended) from two (not) - EN 300 706 8.3. A recording off tape / air has single bit errors often:
    // without the mending X/26 (accented letters of Polish, Czech ... pages) was lost from VBI captures (issue 5)
    int syn = 0;
    for (int k : {1, 2, 4, 8, 16}) {
        int s = 0; for (int p = 1; p < 24; p++) if (p & k) s += bit(p);
        if (s % 2 != 1) syn |= k;
    }
    int s = 0; for (int p = 1; p < 25; p++) s += bit(p);
    bool allOk = s % 2 == 1;
    if (syn) {
        if (allOk || syn > 23) return -1;   // two errors (or more)
        w ^= 1u << (syn - 1);
    }
    int v = 0; for (int i = 0; i < 18; i++) v |= bit(POS[i]) << i;
    return v;
}
void enc2418(int data, u8 out[3]) {
    unsigned w = 0;
    for (int i = 0; i < 18; i++) w |= ((data >> i) & 1u) << (POS[i] - 1);
    for (int k : {1, 2, 4, 8, 16}) {
        int s = 0; for (int q = 1; q < 24; q++) if (q & k) s += (w >> (q - 1)) & 1;
        if (s % 2 != 1) w |= 1u << (k - 1);
    }
    int s = 0; for (int q = 0; q < 24; q++) s += (w >> q) & 1;
    if (s % 2 != 1) w |= 1u << 23;
    out[0] = w & 0xFF; out[1] = (w >> 8) & 0xFF; out[2] = (w >> 16) & 0xFF;
}
bool mrag(const u8 *p, int &mag, int &row) {
    int a = dec[p[0]], b = dec[p[1]];
    if (a < 0 || b < 0) return false;
    mag = (a & 7) ? (a & 7) : 8; row = (a >> 3) | (b << 1);
    return true;
}
}

// ================================================================ наборы символов
const std::vector<std::pair<std::string, std::string>> CHARSET_NAMES = {
    {"latin", "Latin \xE2\x80\x94 Western Europe (English, German, Swedish, Italian, French, Spanish, Czech)"},
    {"latin_e", "Latin \xE2\x80\x94 Eastern Europe (Polish, Hungarian, Czech, Serbian/Croatian, Romanian)"},
    {"latin_tr", "Latin \xE2\x80\x94 Southern Europe (Turkish, Spanish, Italian)"},
    {"latin_bal", "Latin \xE2\x80\x94 Baltic (Estonian, Latvian, Lithuanian)"},
    {"cyr2", "Cyrillic \xE2\x80\x94 Russian/Bulgarian"},
    {"cyr1", "Cyrillic \xE2\x80\x94 Serbian/Croatian"},
    {"cyr3", "Cyrillic \xE2\x80\x94 Ukrainian"},
    {"greek", "Greek"},
    {"hebrew", "Hebrew"},
    {"arabic", "Arabic"},
    {"latin_ar", "Latin / Arabic (by page)"},
};
const char32_t *g2_latin() { return G2_LATIN; }
const char32_t *nabts_supp() { return NABTS_SUPP; }

static const int NAT_POS[13] = {0x23, 0x24, 0x40, 0x5B, 0x5C, 0x5D, 0x5E, 0x5F, 0x60, 0x7B, 0x7C, 0x7D, 0x7E};

// the national option subsets of the other G0 Latin groups (EN 300 706 table 36), by C12-C14 of the header
// (receivers sold in a region took that region's group: a Polish page says 000 and means Polish)
namespace {
const char32_t NAT_EN[13] = {0xA3, 0x24, 0x40, 0x2190, 0xBD, 0x2192, 0x2191, 0x23, 0x2014, 0xBC, 0x2016, 0xBE, 0xF7};
const char32_t NAT_DE[13] = {0x23, 0x24, 0xA7, 0xC4, 0xD6, 0xDC, 0x5E, 0x5F, 0xB0, 0xE4, 0xF6, 0xFC, 0xDF};
const char32_t NAT_SV[13] = {0x23, 0xA4, 0xC9, 0xC4, 0xD6, 0xC5, 0xDC, 0x5F, 0xE9, 0xE4, 0xF6, 0xE5, 0xFC};   // Swedish/Finnish/Hungarian
const char32_t NAT_IT[13] = {0xA3, 0x24, 0xE9, 0xB0, 0xE7, 0x2192, 0x2191, 0x23, 0xF9, 0xE0, 0xF2, 0xE8, 0xEC};
const char32_t NAT_FR[13] = {0xE9, 0xEF, 0xE0, 0xEB, 0xEA, 0xF9, 0xEE, 0x23, 0xE8, 0xE2, 0xF4, 0xFB, 0xE7};
const char32_t NAT_ES[13] = {0xE7, 0x24, 0xA1, 0xE1, 0xE9, 0xED, 0xF3, 0xFA, 0xBF, 0xFC, 0xF1, 0xE8, 0xE0};   // Portuguese/Spanish
const char32_t NAT_CS[13] = {0x23, 0x16F, 0x10D, 0x165, 0x17E, 0xFD, 0xED, 0x159, 0xE9, 0xE1, 0x11B, 0xFA, 0x161};   // Czech/Slovak
const char32_t NAT_PL[13] = {0x23, 0x144, 0x105, 0x1B5, 0x15A, 0x141, 0x107, 0xF3, 0x119, 0x17C, 0x15B, 0x142, 0x17A};
const char32_t NAT_SR[13] = {0x23, 0xCB, 0x10C, 0x106, 0x17D, 0x110, 0x160, 0xEB, 0x10D, 0x107, 0x17E, 0x111, 0x161};   // Serbian/Croatian/Slovenian
const char32_t NAT_RO[13] = {0x23, 0xA4, 0x162, 0xC2, 0x15E, 0x102, 0xCE, 0x131, 0x163, 0xE2, 0x15F, 0x103, 0xEE};
const char32_t NAT_TR[13] = {0x20A4, 0x11F, 0x130, 0x15E, 0xD6, 0xC7, 0xDC, 0x11E, 0x131, 0x15F, 0xF6, 0xE7, 0xFC};
const char32_t NAT_ET[13] = {0x23, 0xF5, 0x160, 0xC4, 0xD6, 0x17D, 0xDC, 0xD5, 0x161, 0xE4, 0xF6, 0x17E, 0xFC};
const char32_t NAT_LV[13] = {0x23, 0x24, 0x160, 0x117, 0x119, 0x17D, 0x10D, 0x16B, 0x161, 0x105, 0x173, 0x17E, 0x12F};   // Lettish/Lithuanian
// C12-C14 000..111 -> subset, per group
const char32_t *const GROUP_E[8] = {NAT_PL, NAT_DE, NAT_SV, NAT_IT, NAT_FR, NAT_SR, NAT_CS, NAT_RO};
const char32_t *const GROUP_TR[8] = {NAT_EN, NAT_DE, NAT_SV, NAT_IT, NAT_FR, NAT_ES, NAT_TR, NAT_EN};
const char32_t *const GROUP_BAL[8] = {NAT_EN, NAT_DE, NAT_ET, NAT_LV, NAT_FR, NAT_ES, NAT_CS, NAT_EN};
// G0 Arabic (EN 300 706 15.6.10), 0x20-0x7F. The letters are the positional forms (isolated, initial, medial, final)
// a receiver draws, and the page holds them in screen order, left to right: MBC's header "EScDxoJ 'S 'H ¼G" read as
// English is «تيلتكست ام بي سي» read from the right. 0x26 is the tail a wide letter (seen, sheen) ends with after its
// initial form («جلفاكس» on Gulfax: initial seen + 0x26): U+FE73 ARABIC TAIL FRAGMENT.
const char32_t G0_ARABIC[96] = {
    0x0020, 0x0021, 0x0022, 0x00A3, 0x0024, 0x0025, 0xFE73, 0xFEF1, 0x0029, 0x0028, 0x002A, 0x002B, 0x002C, 0x002D, 0x002E, 0x002F,
    0x0030, 0x0031, 0x0032, 0x0033, 0x0034, 0x0035, 0x0036, 0x0037, 0x0038, 0x0039, 0x003A, 0x061B, 0x003E, 0x003D, 0x003C, 0x061F,
    0xFE94, 0xFE80, 0xFE92, 0xFE8F, 0xFE98, 0xFE95, 0xFE8E, 0xFE8D, 0xFE91, 0xFE93, 0xFE97, 0xFE9B, 0xFE9F, 0xFEA3, 0xFEA7, 0xFEA9,
    0xFEAB, 0xFEAD, 0xFEAF, 0xFEB3, 0xFEB7, 0xFEBB, 0xFEBF, 0xFEC3, 0xFEC7, 0xFECB, 0xFECF, 0xFE9C, 0xFEA0, 0xFEA4, 0xFEA8, 0x0023,
    0x0640, 0xFED3, 0xFED7, 0xFEDB, 0xFEDF, 0xFEE3, 0xFEE7, 0xFEEB, 0xFEED, 0xFEF0, 0xFEF3, 0xFE99, 0xFE9D, 0xFEA1, 0xFEA5, 0xFEF4,
    0xFEEF, 0xFECC, 0xFED0, 0xFED4, 0xFED1, 0xFED8, 0xFED5, 0xFED9, 0xFEE0, 0xFEDD, 0xFEE4, 0xFEE1, 0xFEE8, 0xFEE5, 0xFEFB, 0x25A0};
}

bool is_arabic(char32_t c) { return (c >= 0x600 && c <= 0x6FF) || (c >= 0xFB50 && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFF); }

std::string wst_service_charset(const std::string &label) {
    const std::string name = lower(label);
    if (name.find("gulfax") != std::string::npos || name.find("escdxoj") != std::string::npos)
        return "latin_ar";
    if (name.find("txt-tvr") != std::string::npos || name.find("antena 1") != std::string::npos ||
        name.find("telegazeta") != std::string::npos || name.find("tvp1") != std::string::npos ||
        name.find("tvp2") != std::string::npos || name.find("tvp ") != std::string::npos ||
        name.find("polsat") != std::string::npos)
        return "latin_e";
    return {};
}

std::string wst_page_charset(const std::string &charset, int national) {
    if (charset == "cyr2" || charset == "cyr3") {
        if (national == 4) return "cyr2";
        if (national == 5) return "cyr3";
    }
    return charset;
}

const Charset &charset_table(const std::string &cs, int national) {
    static std::map<std::pair<std::string, int>, Charset> cache;
    if (cs.rfind("cyr", 0) == 0) national = 0;
    auto key = std::make_pair(cs, national);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    Charset t;
    const char32_t *cyr = cs == "cyr1" ? CYR1 : cs == "cyr2" ? CYR2 : cs == "cyr3" ? CYR3 : nullptr;
    const char32_t *const *grp = cs == "latin_e" ? GROUP_E : cs == "latin_tr" ? GROUP_TR : cs == "latin_bal" ? GROUP_BAL : nullptr;
    if (cyr) for (int i = 0; i < 96; i++) t[i] = cyr[i];
    else if (cs == "arabic" || (cs == "latin_ar" && national == 7)) {
        std::copy(std::begin(G0_ARABIC), std::end(G0_ARABIC), t.begin());
    } else if (grp) {
        for (int i = 0; i < 95; i++) t[i] = 0x20 + i;
        t[95] = 0x25A0;
        const char32_t *sub = grp[national & 7];
        for (int k = 0; k < 13; k++) t[NAT_POS[k] - 0x20] = sub[k];
    } else if (cs == "greek") {   // G0 Greek: 0x40-0x7E as ISO 8859-7 0xC0-0xFE
        for (int i = 0; i < 95; i++) t[i] = 0x20 + i;
        t[95] = 0x25A0;
        for (int c = 0x40; c < 0x7F; c++) t[c - 0x20] = 0x390 + (c - 0x40);
        t[0x52 - 0x20] = 0x386;   // U+03A2 is not a letter: the set has Ά there
        t[0x3C - 0x20] = 0xAB; t[0x3E - 0x20] = 0xBB;
    } else if (cs == "hebrew") {   // G0 Hebrew: the English subset, 0x60-0x7A the 27 letters
        for (int i = 0; i < 95; i++) t[i] = 0x20 + i;
        t[95] = 0x25A0;
        for (int k = 0; k < 13; k++) t[NAT_POS[k] - 0x20] = NAT_EN[k];
        for (int c = 0x60; c <= 0x7A; c++) t[c - 0x20] = 0x5D0 + (c - 0x60);
        t[0x7B - 0x20] = 0x20AA;
    } else {
        for (int i = 0; i < 95; i++) t[i] = 0x20 + i;
        t[95] = 0x25A0;
        int n = (national >= 0 && national < 7) ? national : 0;
        for (int k = 0; k < 13; k++) t[NAT_POS[k] - 0x20] = NAT_SUBSETS[n][k];
    }
    return cache[key] = t;
}

int national_of(int d) { return (((d >> 1) & 1) << 2) | (((d >> 2) & 1) << 1) | ((d >> 3) & 1); }

std::map<char32_t, int> charset_reverse(const Charset &t) {
    std::map<char32_t, int> m;
    for (int i = 0; i < 96; i++) if (t[i] != 0x25A0 && !m.count(t[i])) m[t[i]] = i + 0x20;
    return m;
}

static bool word_char(char32_t c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
           (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7) || (c >= 0x370 && c <= 0x52F) || c == 0xAA || c == 0xB5 || c == 0xBA;
}

// words of 3+ letters that only one group's text has: Polish "i", "w", "na", "do" are the very codes of
// Russian "и", "в", "на", "до", so short words decide nothing between them
static const char *WORDS_E[] = {
    "nie", "się", "jest", "dla", "oraz", "przez", "lub", "tylko", "też", "już", "może", "będzie", "który", "która", "które",
    "kanał", "serwis", "antenowy", "antenowe", "nadajniki", "godz", "informacje", "pogoda", "telewizji", "strona", "strony",
    "wiadomości", "jutro", "dziś", "dzisiaj", "wczoraj", "ceny", "polska", "polski", "polsce", "warszawa", "kraków", "poznań", "łódź", "gdańsk",
    "telegazeta", "tvp", "poniedziałek", "wtorek", "środa", "czwartek", "piątek", "sobota", "niedziela", "zapraszamy",
    "wszystkie", "wszystkich", "więcej", "również", "ponadto", "między", "przed", "których", "można", "aktualności", "ogłoszenia", "kultura", "gospodarka", "kraj", "świat",
    "jsou", "není", "také", "který", "která", "které", "nebo", "podle", "bude", "jsme", "zprávy", "počasí", "strana", "dnes", "zítra",
    "és", "nem", "egy", "hogy", "műsor", "időjárás", "oldal", "már", "csak", "budapest",
    "este", "pentru", "care", "sunt", "vremea", "știri", "nije", "ili", "kao", "što", "danas", "vrijeme", "vijesti"};
static const char *WORDS_TR[] = {"için", "ile", "bir", "hava", "durumu", "haber", "haberler", "sayfa", "türkiye", "değil", "çok",
                                 "gibi", "daha", "kadar", "sonra", "istanbul", "ankara"};
static const char *WORDS_BAL[] = {"ilm", "uudised", "eesti", "tallinn", "ning", "kõik", "või", "orai", "žinios", "lietuva", "vilnius",
                                  "ir", "laikapstākļi", "ziņas", "latvija", "rīga", "kas", "arī"};
static const char *WORDS_CYR3[] = {"года", "для", "как", "россии", "что", "это", "новости", "погода", "программа", "курс", "москва",
                                   "сегодня", "при", "над", "под", "или", "так", "все", "его", "она", "они", "было", "будет",
                                   "только", "также", "время", "страница", "рублей", "доллар", "области", "президент"};
// lower case of the letters the Latin and Greek sets hold (util lower(): ASCII and Cyrillic only)
static char32_t low32(char32_t c) {
    if ((c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3A9)) return c + 0x20;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177)) return c | 1;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return (c & 1) ? c + 1 : c;
    if (c == 0x130) return 'i';
    return c;
}

std::string guess_charset(const std::vector<const u8 *> &rows, int national) {
    std::set<std::string> wl(std::begin(WORDS_LATIN), std::end(WORDS_LATIN)), wc(std::begin(WORDS_CYR), std::end(WORDS_CYR));
    std::set<std::string> we(std::begin(WORDS_E), std::end(WORDS_E)), wt(std::begin(WORDS_TR), std::end(WORDS_TR)),
        wb(std::begin(WORDS_BAL), std::end(WORDS_BAL)), wc3(std::begin(WORDS_CYR3), std::end(WORDS_CYR3));
    // 0 Western, 1 Cyrillic, 2 Eastern, 3 Southern, 4 Baltic; long words counted apart for the regional groups
    const Charset *t[5] = {&charset_table("latin", national), &charset_table("cyr2", 0), &charset_table("latin_e", national),
                           &charset_table("latin_tr", national), &charset_table("latin_bal", national)};
    long sc[5] = {0, 0, 0, 0, 0}, longC = 0;
    for (const u8 *b : rows) {
        for (int pass = 0; pass < 5; pass++) {
            std::u32string s;
            for (int k = 0; k < 40; k++) { int c = b[k] & 0x7F; s += c >= 0x20 ? low32((*t[pass])[c - 0x20]) : U' '; }
            std::u32string u = to_u32(lower(from_u32(s))), w;
            auto flush = [&]() {
                if (w.empty()) return;
                std::string x = from_u32(w);
                if (pass == 0 && wl.count(x)) sc[0]++;
                if (pass == 1 && wc.count(x)) sc[1]++;
                if (pass == 1 && wc3.count(x)) longC++;
                if (pass == 2 && we.count(x)) sc[2]++;
                if (pass == 3 && wt.count(x)) sc[3]++;
                if (pass == 4 && wb.count(x)) sc[4]++;
                w.clear();
            };
            for (char32_t c : u) { if (word_char(c)) w += c; else flush(); }
            flush();
        }
    }
    // a regional Latin group: its own words, more than the long Russian ones and the Western ones
    int best = 2;
    for (int g = 3; g < 5; g++) if (sc[g] > sc[best]) best = g;
    if (getenv("TR_CS_DEBUG"))
        fprintf(stderr, "charset words: western %ld, cyrillic %ld (long %ld), eastern %ld, southern %ld, baltic %ld\n", sc[0], sc[1], longC, sc[2], sc[3], sc[4]);
    if (sc[best] >= 6 && sc[best] > 2 * longC && sc[best] * 2 > sc[0]) return best == 2 ? "latin_e" : best == 3 ? "latin_tr" : "latin_bal";
    if (sc[best] >= 3 && longC == 0 && sc[best] * 2 > sc[0]) return best == 2 ? "latin_e" : best == 3 ? "latin_tr" : "latin_bal";
    // Require 3+ letter Russian words (longC) before choosing Cyrillic: 1-2 letter Polish words
    // ("w", "i", "na", "do", "po", "za", "o", "z") share exact byte codes with Russian words in WORDS_CYR.
    return (sc[1] > 1.5 * sc[0] && sc[1] >= 10 && longC >= 3 && longC >= sc[best]) ? "cyr2" : "latin";
}

double latin_first_vote(const Rows &rows, const Charset &cyr, const Charset &lat, int *nwords, int *sure) {
    // every word of 3+ letters: whether it is known unambiguously in Russian or English/German,
    // counted for a Latin start of the row when it stands before an even number of ESCs, against it after an odd one
    static const std::set<std::u32string> kEn3 = {
        U"the", U"and", U"for", U"are", U"has", U"had", U"you", U"all", U"can", U"one", U"our", U"out",
        U"day", U"get", U"his", U"how", U"its", U"may", U"new", U"old", U"see", U"two", U"way", U"who",
        U"did", U"any", U"she", U"too", U"use", U"why", U"own", U"end", U"big", U"few", U"off", U"put",
        U"run", U"say", U"set", U"try", U"yes"};
    double v = 0;
    int n = 0;
    for (auto &kv : rows) {
        if (kv.first == 0) continue;   // the header: the same for every page of the magazine
        bool mos = false, odd = false;
        std::u32string cy, la;
        auto flush = [&] {
            if (cy.size() >= 3) {
                // Only real dictionary words vote: broken mosaic runs (мэээээ / m‖‖‖‖, ыЛЛЛЛ / &LLLL, h||||)
                // and damaged text + symbols (from↑ / фромЧ) are not in the Russian dictionary and must NOT vote.
                // Words known in BOTH dictionaries (Sport/Спорт, plan/план, hotel/хотел, State/Стате, press/пресс,
                // Bob/Боб, firm/фирм) are ambiguous and do not vote either.
                bool sym = false;
                for (char32_t x : la) sym |= !((x | 0x20) >= 'a' && (x | 0x20) <= 'z');
                const bool ruK = dict_known("cyr2", cy);
                bool enK = !sym && dict_known("latin", la);
                if (enK && la.size() < 4) {
                    std::u32string lo;
                    for (char32_t x : la) lo += (x >= 'A' && x <= 'Z') ? (x + 32) : x;
                    enK = kEn3.count(lo) > 0;
                }
                if (getenv("TR_SWAP_WORDS") && (ruK || enK))
                    fprintf(stderr, "  %s / %s: %s%s%s\n", from_u32(cy).c_str(), from_u32(la).c_str(),
                            ruK ? "ru" : "", enK ? "en" : "", odd ? " (after ESC)" : "");
                if (ruK != enK) {
                    if (sure && ((enK && !odd) || (ruK && odd))) (*sure)++;
                    double s = ruK ? -2.5 : 2.0;   // a Russian word / an English one
                    v += odd ? -s : s;
                    n++;
                }
            }
            cy.clear(); la.clear();
        };
        for (int c = 0; c < 40; c++) {
            int ch = kv.second[c] & 0x7F;
            if (ch < 0x20) {
                flush();
                if (ch <= 0x07) mos = false;
                else if (ch >= 0x10 && ch <= 0x17) mos = true;
                else if (ch == 0x1B) odd = !odd;
                continue;
            }
            if (mos && (ch & 0x20)) { flush(); continue; }
            char32_t a = cyr[ch - 0x20], b = lat[ch - 0x20];
            if (a >= 0x400 && a <= 0x4FF) { cy += a; la += b; }   // (■ at 0x7F is no letter)
            else flush();
        }
        flush();
    }
    if (nwords) *nwords = n;
    return v;
}

bool rows_start_latin(const std::vector<const Rows *> &versions, const Charset &cyr, const Charset &lat, bool nat0, double *vote, int *words) {
    double v = 0;
    int n = 0, sure = 0;
    for (const Rows *r : versions) {
        int k = 0;
        v += latin_first_vote(*r, cyr, lat, &k, &sure);
        n += k;
    }
    if (vote) *vote = v;
    if (words) *words = n;
    if (sure < 2) return false;   // no dictionary word for a Latin start: binary pages, test patterns
    // only a clear vote turns a page (Телеэкспо 1999 264, ТВЦ 1998 252 sit at national option 0 and are Cyrillic);
    // option 0 on a page of a stream of option 4 asks for less
    return v > std::max(nat0 ? 1.0 : 3.0, (nat0 ? 0.1 : 0.3) * n);
}

int words_known(const Rows &rows, const Charset &t, const Charset *t2) {
    static const std::set<std::string> lat = [] {
        std::set<std::string> s(std::begin(WORDS_LATIN), std::end(WORDS_LATIN));
        for (const char *w : {"with", "from", "you", "your", "this", "that", "are", "all", "new", "information", "company", "firm",
                              "in", "on", "is", "by", "or", "an", "at", "our", "we", "can", "will", "has", "not", "be"}) s.insert(w);
        return s;
    }();
    static const std::set<std::string> cyr = [] {
        std::set<std::string> s(std::begin(WORDS_CYR), std::end(WORDS_CYR));
        s.insert(std::begin(WORDS_CYR3), std::end(WORDS_CYR3));
        for (const char *w : {"а", "у", "об", "или", "же", "уже", "руб", "тыс", "млн", "тел", "цена", "курс", "москва", "москве",
                              "фирма", "фирмы", "компания", "продукции", "тел", "факс", "адрес", "мин", "час", "день", "года", "г"}) s.insert(w);
        return s;
    }();
    int n = 0;
    for (auto &kv : rows) {
        const Charset *cs = &t;
        bool mos = false;
        std::u32string w;
        auto flush = [&] {
            if (w.size() >= 1) {
                std::string x = lower(from_u32(w));
                for (auto &c : x) c = (char)std::tolower((unsigned char)c);
                n += (*cs)[0x21] >= 0x400 ? cyr.count(x) : lat.count(x);
            }
            w.clear();
        };
        for (int c = 0; c < 40; c++) {
            int ch = kv.second[c] & 0x7F;
            if (ch < 0x20) {
                flush();
                if (ch <= 0x07) mos = false;
                else if (ch >= 0x10 && ch <= 0x17) mos = true;
                else if (ch == 0x1B && t2) cs = cs == &t ? t2 : &t;
                continue;
            }
            if (mos && (ch & 0x20)) { flush(); continue; }
            char32_t u = (*cs)[ch - 0x20];
            if (word_char(u) && !(u >= '0' && u <= '9')) w += u; else flush();
        }
        flush();
    }
    return n;
}

char32_t g2_extract(int code) { return code >= 0x20 && code < 0x80 ? G2_EXTRACT[code - 0x20] : 0; }

// National G2 supplementary character sets (ETSI EN 300 706 §15.6.2-15.6.4)
static char32_t g2_for_charset(const Charset &t, int code) {
    if (code < 0x20 || code >= 0x80) return 0;
    char32_t probe = t[0x41 - 0x20];
    if (probe >= 0x0370 && probe <= 0x03FF) {
        // Greek G2 (§15.6.3): common punctuation/symbols + Greek accented letters
        static const std::pair<int, char32_t> G2_GR[] = {
            {0x21, 0x00A1}, {0x22, 0x00A2}, {0x23, 0x00A3}, {0x24, 0x0024}, {0x25, 0x00A5}, {0x26, 0x0023},
            {0x27, 0x00A7}, {0x28, 0x00A4}, {0x29, 0x2018}, {0x2A, 0x201C}, {0x2B, 0x00AB}, {0x2C, 0x2190},
            {0x2D, 0x2191}, {0x2E, 0x2192}, {0x2F, 0x2193}, {0x30, 0x00B0}, {0x31, 0x00B1}, {0x32, 0x00B2},
            {0x33, 0x00B3}, {0x34, 0x00D7}, {0x35, 0x00B5}, {0x36, 0x00B6}, {0x37, 0x00B7}, {0x38, 0x00F7},
            {0x39, 0x2019}, {0x3A, 0x201D}, {0x3B, 0x00BB}, {0x3C, 0x00BC}, {0x3D, 0x00BD}, {0x3E, 0x00BE},
            {0x3F, 0x00BF}, {0x40, 0x0385}, {0x41, 0x0386}, {0x45, 0x0388}, {0x47, 0x0389}, {0x49, 0x038A},
            {0x4F, 0x038C}, {0x55, 0x038E}, {0x57, 0x038F}, {0x5A, 0x03AA}, {0x5B, 0x03AB},
            {0x61, 0x03AC}, {0x65, 0x03AD}, {0x67, 0x03AE}, {0x69, 0x03AF}, {0x6F, 0x03CC},
            {0x75, 0x03CD}, {0x77, 0x03CE}, {0x7A, 0x03CA}, {0x7B, 0x03CB}, {0x7C, 0x0390}, {0x7D, 0x03B0}
        };
        for (auto &p : G2_GR) if (p.first == code) return p.second;
    } else if (is_arabic(probe)) {
        // Arabic G2 (§15.6.4): Eastern Arabic-Indic digits + supplementary forms
        if (code >= 0x30 && code <= 0x39) return (char32_t)(0x0660 + (code - 0x30));
        static const std::pair<int, char32_t> G2_AR[] = {
            {0x21, 0x060C}, {0x22, 0x061B}, {0x23, 0x061F}, {0x24, 0x0621}, {0x25, 0x0622}, {0x26, 0x0623},
            {0x27, 0x0624}, {0x28, 0x0625}, {0x29, 0x0626}, {0x2A, 0x0627}, {0x2B, 0x0628}, {0x2C, 0x0629},
            {0x2D, 0x062A}, {0x2E, 0x062B}, {0x2F, 0x062C}
        };
        for (auto &p : G2_AR) if (p.first == code) return p.second;
    }
    return g2_extract(code);
}

// Modified G0/G2 Character Set Designation (EN 300 706 Table 32, X/26 col mode 0x08)
static const Charset *charset_from_x26_mode08(int data) {
    int grp = (data >> 3) & 0xF, nb = data & 7;
    std::string cs = "latin";
    if (grp == 4) cs = nb == 0 ? "cyr1" : nb == 4 ? "cyr2" : nb == 5 ? "cyr3" : (nb == 2 || nb == 3) ? "latin_bal" : "latin";
    else if (grp == 1 || grp == 3) cs = "latin_e";
    else if (grp == 2) cs = "latin_tr";
    else if (grp == 6) cs = nb == 7 ? "greek" : "latin_tr";
    else if ((grp == 8 || grp == 10) && nb == 7) cs = "arabic";
    else if (grp == 10 && nb == 5) cs = "hebrew";
    return &charset_table(cs, nb);
}
char32_t diacritic_mark(int mode) { return mode >= 0 && mode < 16 ? DIA_MARK[mode] : 0; }

#include "gen_compose.inc"
// буква + знак ударения <-> одна буква (таблица из Юникода: латиница, кириллица, греческий)
std::string compose_nfc(char32_t base, char32_t mark) {
    if (mark) for (auto &c : COMPOSE) if (c[0] == base && c[1] == mark) return from_cp(c[2]);
    return from_u32(std::u32string(1, base)) + (mark ? from_cp(mark) : "");
}
std::pair<char32_t, char32_t> nfd_split(const std::string &ch) {
    std::u32string u = to_u32(ch);
    if (u.empty()) return {0, 0};
    if (u.size() == 1) for (auto &c : COMPOSE) if (c[2] == u[0]) return {c[0], c[1]};
    return {u[0], u.size() > 1 ? u[1] : 0};
}
char32_t nfd_base(const std::string &ch) { return nfd_split(ch).first; }

char32_t cc_special(int c) {
    for (auto &p : CC_SPECIAL) if (p.first == c) return p.second;
    return 0;
}

// ================================================================ уровень 1
std::vector<Cell> level1_cells(const Rows &rows, const Charset &t, const Charset *t2, const Over *over,
                               bool *has_flash_out, bool *has_box_out) {
    std::vector<Cell> out;
    struct PageWord { size_t i, j; std::u32string la; double sc; bool en, cap, upper, ok; };
    std::vector<PageWord> words;   // words of the page that may be Latin (see the end)
    bool has_flash = false, has_box = false, skip_row = false;
    for (int r = 0; r < 25; r++) {
        if (skip_row) { skip_row = false; continue; }
        auto it = rows.find(r);
        if (it == rows.end()) continue;
        const Row &b = it->second;
        int fg = 7, bg = 0; bool mos = false, sep = false;
        bool flash = false, conceal = false, hold = false, box = false;
        int held = 0x20; bool held_sep = false;
        int w = 1, h = 1; const Charset *cs = &t; int prev = -1; bool skip_col = false, row_dh = false;
        std::vector<Cell> rc;
        std::vector<std::pair<int, const Charset *>> src;   // per cell of rc: its code and set (letters only), else 0
        auto mark = [&](int code) { while (src.size() < rc.size()) src.push_back({0, nullptr}); if (!src.empty() && code) src.back() = {code, cs}; };
        for (int c = 0; c < 40; c++) {
            int ch = b[c] & 0x7F;
            if (ch < 0x20) {
                if (ch == 0x09) flash = false;
                else if (ch == 0x0C) { if (w != 1 || h != 1) held = 0x20; w = 1; h = 1; }
                else if (ch == 0x18) conceal = true;
                else if (ch == 0x19) sep = false;
                else if (ch == 0x1A) sep = true;
                else if (ch == 0x1C) bg = 0;
                else if (ch == 0x1D) bg = fg;
                else if (ch == 0x1E) hold = true;
                if (!skip_col) {
                    Cell cell; cell.r = r; cell.c = c; cell.fg = fg; cell.bg = bg; cell.flash = flash; cell.conceal = conceal;
                    cell.w = 1; cell.h = h; cell.box = box;
                    if (hold && mos && held != 0x20) { cell.mosaic = held; cell.sep = held_sep; cell.text = ""; }
                    rc.push_back(cell);
                }
                skip_col = false;
                if (ch <= 0x07) { fg = ch; mos = false; conceal = false; held = 0x20; }
                else if (ch == 0x08) { flash = true; has_flash = true; }
                else if (ch == 0x0A && prev == 0x0A) box = false;
                else if (ch == 0x0B && prev == 0x0B) { box = true; has_box = true; }
                else if (ch == 0x0D || ch == 0x0E || ch == 0x0F) {
                    int nw = ch == 0x0D ? 1 : 2, nh = ch == 0x0E ? 1 : 2;
                    if (r >= 23 && nh == 2) nh = 1;
                    if (nw != w || nh != h) held = 0x20;
                    w = nw; h = nh;
                    if (h == 2) row_dh = true;
                }
                else if (ch >= 0x10 && ch <= 0x17) { fg = ch - 0x10; mos = true; conceal = false; }
                else if (ch == 0x1B && t2) cs = (cs == &t) ? t2 : &t;
                else if (ch == 0x1F) hold = false;
                prev = ch;
                continue;
            }
            prev = ch;
            if (skip_col) { skip_col = false; continue; }
            Cell cell; cell.r = r; cell.c = c; cell.fg = fg; cell.bg = bg; cell.flash = flash; cell.conceal = conceal;
            cell.w = w; cell.h = h; cell.box = box; cell.sep = sep;
            const std::string *ov = nullptr;
            if (over) { auto o = over->find({r, c}); if (o != over->end() && !o->second.empty()) ov = &o->second; }
            if (mos && (ch & 0x20) && !ov) { cell.mosaic = ch; cell.text = ""; held = ch; held_sep = sep; }
            else cell.text = ov ? *ov : from_cp((*cs)[ch - 0x20]);
            rc.push_back(cell);
            mark(!ov && !cell.mosaic && ch >= 0x40 && ch <= 0x7E ? ch : 0);
            if (w == 2) skip_col = true;
        }
        while (src.size() < rc.size()) src.push_back({0, nullptr});
        // English words on a Cyrillic page (EUR, CHF, http, BaltCom) are sent with the same codes as Russian
        // ones: the words of the row are collected here and judged with the whole page below
        if (t[0x21] >= 0x400) {
            const Charset &lat = charset_table("latin", 0);
            for (size_t i = 0; i < rc.size();) {
                if (!src[i].first || src[i].second != &t) { i++; continue; }
                size_t j = i;
                std::u32string cy, la;
                while (j < rc.size() && src[j].first && src[j].second == &t && rc[j].r == rc[i].r) {
                    cy += t[src[j].first - 0x20]; la += lat[src[j].first - 0x20]; j++;
                }
                if (j - i >= 3) {
                    PageWord w{out.size() + i, out.size() + j, la, 0, false, false, true, true};
                    w.sc = latin_score(cy, la, &w.en);
                    std::map<char32_t, int> n;
                    for (size_t k = 0; k < la.size(); k++) {
                        char32_t c = la[k] | 0x20;
                        n[c]++;
                        w.cap |= k > 0 && la[k] >= 'A' && la[k] <= 'Z' && la[k - 1] >= 'a' && la[k - 1] <= 'z';
                        w.upper &= la[k] >= 'A' && la[k] <= 'Z';
                        // й inside a word (j) and я (q without u) are Russian; a run of one letter is a drawing
                        if ((c == 'j' && k > 0) || (c == 'q' && (k + 1 >= la.size() || (la[k + 1] | 0x20) != 'u'))) w.ok = false;
                    }
                    for (auto &kv : n) if (la.size() >= 4 && kv.second * 2 > (int)la.size()) w.ok = false;
                    if (n.size() < 2) w.ok = false;
                    if (w.ok && w.sc > -50) words.push_back(w);
                }
                i = j;
            }
        }
        if (row_dh) { for (auto &cell : rc) cell.bh = 2; skip_row = true; }
        out.insert(out.end(), rc.begin(), rc.end());
    }
    // a word is Latin when its letter pairs are clearly English (1.5), or a little and the English dictionary
    // knows it (0.7) or it has a capital inside; on a page with two such sure words (a table of currencies, an
    // English lesson) also a word at 0.9, a short capitals one (USD) at 0.6. A word the Russian dictionary
    // knows stays Cyrillic. (Wikipedia words: no Russian word over 0.9; Russian names and acronyms
    // - Херсон, ООН - reach 1.2, so they turn only on such pages.)
    std::set<std::u32string> sure;
    for (auto &w : words) if (w.sc >= 1.5 || (w.en && w.sc >= 0.7)) sure.insert(w.la);
    bool latinPage = sure.size() >= 2;
    for (auto &w : words) {
        bool lat = w.sc >= 1.5 || (w.en && w.sc >= 0.7) || (w.cap && w.sc >= 0.5) ||
                   (latinPage && (w.sc >= 0.9 || (w.en && w.sc >= 0.5) || (w.upper && w.la.size() <= 4 && w.sc >= 0.6)));
        if (lat)
            for (size_t k = w.i; k < w.j && k < out.size(); k++) out[k].text = from_cp(w.la[k - w.i]);
    }
    if (has_flash_out) *has_flash_out = has_flash;
    if (has_box_out) *has_box_out = has_box;
    return out;
}

// ================================================================ Level 2.5 (ETSI EN 300 706 §9.4.2, §12.3, §12.4)
static const uint32_t DEFAULT_CLUT[32] = {
    // CLUT 0: standard Level 1 colours
    0x000000, 0xFF0000, 0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF,
    // CLUT 1: half-intensity defaults (entry 8 = transparent/black)
    0x000000, 0x770000, 0x007700, 0x777700, 0x000077, 0x770077, 0x007777, 0x777777,
    // CLUT 2: EN 300 706 Table 30 defaults
    0xFF0055, 0xFF7700, 0x00FF77, 0xFFFFBB, 0x00CCAA, 0x550000, 0x665522, 0xCC7777,
    // CLUT 3: EN 300 706 Table 30 defaults
    0x333333, 0xFF7777, 0x77FF77, 0xFFFF77, 0x7777FF, 0xFF77FF, 0x77FFFF, 0xDDDDDD,
};

static int l25_bits(const std::array<int, 13> &tr, int lo1, int hi1) {
    int val = 0;
    for (int b = lo1; b <= hi1; b++) {
        int idx = (b - 1) / 18;
        int bit = (b - 1) % 18;
        int t = (idx >= 0 && idx < 13 && tr[idx] >= 0) ? tr[idx] : 0;
        if ((t >> bit) & 1) val |= (1 << (b - lo1));
    }
    return val;
}

static uint32_t l25_rgb12(int c12) {
    uint32_t r = (uint32_t)((c12 & 0xF) * 17);
    uint32_t g = (uint32_t)(((c12 >> 4) & 0xF) * 17);
    uint32_t b = (uint32_t)(((c12 >> 8) & 0xF) * 17);
    return (r << 16) | (g << 8) | b;
}

std::vector<Cell> level25_cells(const Rows &rows, const Charset &t, const Charset *t2, const Over *over,
                                const L25Packets *l25, L25Palette *pal_out,
                                bool *has_flash_out, bool *has_box_out) {
    L25Palette pal;
    for (int i = 0; i < 32; i++) pal.clut[i] = DEFAULT_CLUT[i];
    for (int r = 0; r < 25; r++) pal.row_col[r] = 0;

    if (!l25 || (l25->x26.empty() && l25->x28.empty() && l25->def_objects.empty())) {
        if (pal_out) *pal_out = pal;
        return level1_cells(rows, t, t2, over, has_flash_out, has_box_out);
    }
    pal.dclut4_g = l25->dclut4_g;
    pal.dclut4_n = l25->dclut4_n;
    pal.dclut16_g = l25->dclut16_g;
    pal.dclut16_n = l25->dclut16_n;

    // 1. Parse X/28/0 and X/28/4 (EN 300 706 §9.4.2.1 & §9.4.2.2)
    static const int REMAP_FG[8] = {0, 0, 0, 8, 8, 16, 16, 16};
    static const int REMAP_BG[8] = {0, 8, 16, 8, 16, 8, 16, 24};
    int def_row_col = 0;
    auto apply_x28 = [&](const std::array<int, 13> &tr, int clut_base, bool apply_globals) {
        if (tr[0] < 0) return;
        int page_fn = l25_bits(tr, 1, 4);
        if (page_fn != 0) return;   // only LOP (Level One Page) format 1
        pal.active = true;
        if (apply_globals) {
            bool left_en = l25_bits(tr, 22, 22) != 0;
            bool right_en = l25_bits(tr, 23, 23) != 0;
            int lcols = l25_bits(tr, 25, 28);
            if (left_en) {
                pal.left_cols = (lcols == 0) ? 16 : lcols;
                pal.right_cols = right_en ? std::max(0, 16 - pal.left_cols) : 0;
            } else if (right_en) {
                pal.left_cols = 0;
                pal.right_cols = 16;
            }
        }
        for (int ci = 0; ci < 16; ci++) {
            int c12 = l25_bits(tr, 29 + ci * 12, 29 + ci * 12 + 11);
            pal.clut[clut_base + ci] = l25_rgb12(c12);
        }
        if (apply_globals) {
            pal.screen_col = l25_bits(tr, 221, 225);
            def_row_col = l25_bits(tr, 226, 230);
            // EN 300 706 §9.4.2.1 / §12.3.1: Row 0 (page header) defaults to black unless Address Display Row 0 (mode 0x07) sets it
            pal.row_col[0] = 0;
            for (int r = 1; r < 25; r++) pal.row_col[r] = def_row_col;
            pal.black_bg_sub = l25_bits(tr, 231, 231) != 0;
            int remap = l25_bits(tr, 232, 234) & 7;
            pal.fg_remap = REMAP_FG[remap];
            pal.bg_remap = REMAP_BG[remap];
        }
    };
    auto it28_4 = l25->x28.find(4);
    auto it28_0 = l25->x28.find(0);
    if (it28_4 != l25->x28.end()) apply_x28(it28_4->second, 0, it28_0 == l25->x28.end());
    if (it28_0 != l25->x28.end()) apply_x28(it28_0->second, 16, true);
    else {
        // Early pre-standard Softel Level 2.5 CLUT (X/28/2: 16x12-bit RGB starting at bit 19, e.g. EuroNews 1996 P389)
        auto it28_2 = l25->x28.find(2);
        if (it28_2 != l25->x28.end() && it28_2->second[0] == 0) {
            pal.active = true;
            for (int ci = 0; ci < 16; ci++) {
                int c12 = l25_bits(it28_2->second, 19 + ci * 12, 19 + ci * 12 + 11);
                pal.clut[16 + ci] = l25_rgb12(c12);
            }
            pal.black_bg_sub = true;
        }
    }

    // 2. Parse X/26/0..15 triplets + MOT Default / Local / POP / GPOP Objects (EN 300 706 §12.3.1, §13)
    // Columns 0..39 = main page, columns 40..55 = side panels (right panel 40..40+right_cols-1, left panel 56-left_cols..55)
    struct CellEnh {
        int fg = -1, bg = -1;
        int mosaic = 0, g3 = 0, drcs = -1;
        std::string text;
        bool has_attr = false;
        bool dh = false, dw = false, box = false, conceal = false, invert = false, underline = false;
        int flash_mode = -1;
        bool has_font = false, bold = false, italic = false, prop = false;   // Level 3.5 Font Style (mode 0x0E)
        const Charset *mod_cs = nullptr;                                      // Modified G0/G2 (mode 0x08)
        int obj_mode = 0;   // 0=page/Active (persists rightwards), 1=Adaptive, 2=Passive
    };
    std::array<std::array<CellEnh, 56>, 25> enh;

    // Helper: process a stream of triplets with origin offset (orig_r, orig_c) and object type (0=page, 1=Active, 2=Adaptive, 3=Passive)
    std::function<void(const std::vector<int>&, int, int, int, int)> run_triplets;
    run_triplets = [&](const std::vector<int> &stream, int orig_r, int orig_c, int otype, int depth) {
        if (depth > 4) return;
        int cur_row = (otype == 0) ? -1 : orig_r;
        int cur_col = (otype == 0) ? 0 : orig_c;
        int mod_r = 0, mod_c = 0;
        bool has_mod = false;
        int gdrcs_sub = 0, ndrcs_sub = 0;
        const Charset *cur_cs = &t;
        // Passive objects start with default attributes; Adaptive objects inherit underlying page attributes unless set
        int obj_fg = (otype == 3) ? (pal.fg_remap + 7) : -1;
        int obj_bg = (otype == 3) ? (pal.bg_remap + 0) : -1;
        for (int v : stream) {
            if (v < 0) { cur_row = -1; has_mod = false; continue; }
            int addr = v & 0x3F;
            int mode = (v >> 6) & 0x1F;
            int data = (v >> 11) & 0x7F;
            if (addr >= 40) {
                if (mode == 0x1F) break;                          // Termination marker
                else if (mode == 0x10) {                          // Origin Modifier (applies to next Invoke Object)
                    mod_r = addr - 40;
                    mod_c = data;
                    has_mod = true;
                    continue;
                } else if (mode == 0x18) {                        // DRCS Mode (EN 300 706 Table 26)
                    if ((data >> 6) & 1) ndrcs_sub = data & 0xF;
                    else gdrcs_sub = data & 0xF;
                    pal.active = true;
                    has_mod = false;
                    continue;
                } else if (mode >= 0x11 && mode <= 0x13) {        // Invoke Active (0x11) / Adaptive (0x12) / Passive (0x13) Object
                    int inv_type = mode - 0x10;
                    int src = (addr >> 3) & 3;                    // 1=Local, 2=POP, 3=GPOP
                    int N9 = ((addr & 3) << 7) | data;
                    int base_r = (cur_row >= 0 ? cur_row : 0) + (has_mod ? mod_r : 0);
                    int base_c = cur_col + (has_mod ? mod_c : 0);
                    has_mod = false;
                    if (src == 1) {                               // Local Object in this page's X/26 packets
                        int dc0 = (N9 >> 4) & 0xF;
                        int ti0 = N9 & 0xF;
                        std::vector<int> sub_tr;
                        for (auto it = l25->x26.find(dc0); it != l25->x26.end(); ++it) {
                            int start_k = (it->first == dc0) ? ti0 : 0;
                            bool stop = false;
                            for (int k = start_k; k < 13; k++) {
                                int tv = it->second[k];
                                if (tv < 0) { stop = true; break; }
                                int ta = tv & 0x3F, tm = (tv >> 6) & 0x1F;
                                if (ta >= 40 && tm == 0x1F) { stop = true; break; }
                                if (sub_tr.empty() && ta >= 40 && tm >= 0x15 && tm <= 0x17) continue;
                                sub_tr.push_back(tv);
                            }
                            if (stop || sub_tr.size() > 120) break;
                        }
                        if (!sub_tr.empty()) {
                            pal.active = true;
                            run_triplets(sub_tr, base_r, base_c, inv_type, depth + 1);
                        }
                    } else if (src == 2 || src == 3) {            // POP / GPOP Object
                        int key = (src << 12) | (inv_type << 9) | N9;
                        auto oit = l25->objects.find(key);
                        if (oit != l25->objects.end()) {
                            pal.active = true;
                            run_triplets(oit->second.triplets, base_r, base_c, inv_type, depth + 1);
                        }
                    }
                    continue;
                }
                has_mod = false;
                if (mode == 0x00) {                               // Full Screen Colour
                    if (otype == 0 && (data & 0x60) == 0) { pal.screen_col = data & 0x1F; pal.active = true; }
                } else if (mode == 0x01) {                        // Full Row Colour
                    int rrel = (addr == 40) ? (otype == 0 ? 24 : 0) : (addr - 40);
                    cur_row = orig_r + rrel;
                    cur_col = orig_c;
                    cur_cs = &t;
                    if (otype == 0 && cur_row >= 0 && cur_row < 25) {
                        if ((data & 0x60) == 0x00) { pal.row_col[cur_row] = data & 0x1F; pal.active = true; }
                        else if ((data & 0x60) == 0x60) {
                            for (int rr = cur_row; rr < 25; rr++) pal.row_col[rr] = data & 0x1F;
                            pal.active = true;
                        }
                    }
                } else if (mode == 0x04) {                        // Set Active Position
                    int rrel = (addr == 40) ? (otype == 0 ? 24 : 0) : (addr - 40);
                    int new_row = orig_r + rrel;
                    if (new_row != cur_row) cur_cs = &t;
                    cur_row = new_row;
                    cur_col = orig_c + ((data < 56) ? data : 0);
                } else if (mode == 0x07) {                        // Address Display Row 0
                    cur_row = orig_r;
                    cur_col = orig_c;
                    cur_cs = &t;
                    if (otype == 0) {
                        if ((data & 0x60) == 0x00) { pal.row_col[0] = data & 0x1F; pal.active = true; }
                        else if ((data & 0x60) == 0x60) {
                            for (int rr = 0; rr < 25; rr++) pal.row_col[rr] = data & 0x1F;
                            pal.active = true;
                        }
                    }
                }
            } else {
                has_mod = false;
                int tr_col = orig_c + addr;
                if (cur_row < 0 || cur_row >= 25 || tr_col < 0 || tr_col >= 56) continue;
                cur_col = tr_col;
                CellEnh &e = enh[cur_row][cur_col];
                bool is_non_leak = (otype == 2 || otype == 3);
                if (otype == 2 && e.obj_mode == 0) e.obj_mode = 1;
                else if (otype == 3) e.obj_mode = 2;
                if (mode == 0x00) {                               // Foreground Colour
                    if ((data & 0x60) == 0) {
                        if (is_non_leak) obj_fg = data & 0x1F;
                        e.fg = data & 0x1F;
                        pal.active = true;
                    }
                } else if (mode == 0x01) {                        // G1 Block Mosaic
                    if (data >= 0x20) {
                        e.mosaic = data; e.g3 = 0; e.drcs = -1; e.text.clear(); pal.active = true;
                        if (is_non_leak) { if (e.fg < 0 && obj_fg >= 0) e.fg = obj_fg; if (e.bg < 0 && obj_bg >= 0) e.bg = obj_bg; }
                    }
                } else if (mode == 0x02 || mode == 0x0B) {        // G3 Line Drawing / Smoothed Mosaic
                    if (data >= 0x20) {
                        e.g3 = data; e.mosaic = 0; e.drcs = -1; e.text.clear(); pal.active = true;
                        if (is_non_leak) { if (e.fg < 0 && obj_fg >= 0) e.fg = obj_fg; if (e.bg < 0 && obj_bg >= 0) e.bg = obj_bg; }
                    }
                } else if (mode == 0x03) {                        // Background Colour
                    if ((data & 0x60) == 0) {
                        if (is_non_leak) obj_bg = data & 0x1F;
                        e.bg = data & 0x1F;
                        pal.active = true;
                    }
                } else if (mode == 0x07) {                        // Additional Flash Functions
                    e.flash_mode = data & 0x1F;
                    pal.active = true;
                } else if (mode == 0x08) {                        // Modified G0 and G2 Character Set Designation
                    cur_cs = charset_from_x26_mode08(data);
                    e.mod_cs = cur_cs;
                    pal.active = true;
                } else if (mode == 0x09) {                        // G0 Character
                    if (data >= 0x20) {
                        e.text = from_cp((*cur_cs)[data - 0x20]); e.mosaic = 0; e.g3 = 0; e.drcs = -1;
                        if (is_non_leak) { if (e.fg < 0 && obj_fg >= 0) e.fg = obj_fg; if (e.bg < 0 && obj_bg >= 0) e.bg = obj_bg; }
                    }
                } else if (mode == 0x0C) {                        // Display Attributes
                    e.has_attr = true;
                    e.dh = (data & 0x01) != 0;
                    e.box = (data & 0x02) != 0;
                    e.conceal = (data & 0x04) != 0;
                    e.invert = (data & 0x10) != 0;
                    e.underline = (data & 0x20) != 0;
                    e.dw = (data & 0x40) != 0;
                    pal.active = true;
                } else if (mode == 0x0D) {                        // DRCS Character Invocation
                    int norm = (data >> 6) & 1;
                    int cidx = data & 0x3F;
                    if (cidx < 48) {
                        int sub = norm ? ndrcs_sub : gdrcs_sub;
                        int dkey = ((sub & 0xF) << 7) | (norm << 6) | cidx;
                        if (sub != 0 && !l25->drcs.count(dkey) && l25->drcs.count((norm << 6) | cidx))
                            dkey = (norm << 6) | cidx;
                        e.drcs = dkey;
                        e.mosaic = 0; e.g3 = 0; e.text.clear();
                        pal.active = true;
                        if (is_non_leak) { if (e.fg < 0 && obj_fg >= 0) e.fg = obj_fg; if (e.bg < 0 && obj_bg >= 0) e.bg = obj_bg; }
                    }
                } else if (mode == 0x0E) {                        // Font Style (Level 3.5, EN 300 706 Table 29)
                    bool fp = (data & 0x01) != 0, fb = (data & 0x02) != 0, fi = (data & 0x04) != 0;
                    int extra_rows = (data >> 4) & 7;
                    for (int rr = cur_row; rr <= std::min(24, cur_row + extra_rows); rr++) {
                        CellEnh &ef = enh[rr][cur_col];
                        ef.has_font = true; ef.prop = fp; ef.bold = fb; ef.italic = fi;
                        if (otype == 2 && ef.obj_mode == 0) ef.obj_mode = 1;
                        else if (otype == 3) ef.obj_mode = 2;
                    }
                    pal.active = true;
                } else if (mode == 0x0F) {                        // G2 Supplementary Character
                    char32_t g = g2_for_charset(*cur_cs, data);
                    if (g) {
                        e.text = from_cp(g); e.mosaic = 0; e.g3 = 0; e.drcs = -1;
                        if (is_non_leak) { if (e.fg < 0 && obj_fg >= 0) e.fg = obj_fg; if (e.bg < 0 && obj_bg >= 0) e.bg = obj_bg; }
                    }
                } else if (mode >= 0x10) {                        // G0 + Diacritical Mark
                    if (mode == 0x10 && data == 0x2A) { e.text = "@"; e.mosaic = 0; e.g3 = 0; e.drcs = -1; }
                    else if (data >= 0x20) { e.text = compose_nfc(data, diacritic_mark(mode - 0x10)); e.mosaic = 0; e.g3 = 0; e.drcs = -1; }
                    if (is_non_leak) { if (e.fg < 0 && obj_fg >= 0) e.fg = obj_fg; if (e.bg < 0 && obj_bg >= 0) e.bg = obj_bg; }
                }
            }
        }
    };

    // Invoke MOT Default Objects first (EN 300 706 §13.8), then page X/26 enhancement stream
    for (int dkey : l25->def_objects) {
        auto oit = l25->objects.find(dkey);
        if (oit != l25->objects.end()) {
            pal.active = true;
            run_triplets(oit->second.triplets, 0, 0, oit->second.type, 1);
        }
    }
    {
        std::vector<int> main_stream;
        for (auto &kv : l25->x26)
            for (int v : kv.second) main_stream.push_back(v);
        run_triplets(main_stream, 0, 0, 0, 0);
    }

    if (pal_out) *pal_out = pal;
    if (!pal.active) return level1_cells(rows, t, t2, over, has_flash_out, has_box_out);

    // 3. Build cells merging Level 1 spacing attributes with Level 2.5/3.5 non-spacing enhancements (0..39 + side panels 40..55)
    int max_col = (pal.left_cols > 0 || pal.right_cols > 0) ? 56 : 40;
    std::vector<Cell> out;
    bool has_flash = false, has_box = false, skip_row = false;
    for (int r = 0; r < 25; r++) {
        if (skip_row) { skip_row = false; continue; }
        auto it = rows.find(r);
        Row empty_row; empty_row.fill(0x20);
        const Row &b = (it != rows.end()) ? it->second : empty_row;
        bool row_has_enh = false;
        for (int c = 0; c < max_col; c++) {
            const auto &e = enh[r][c];
            if (e.fg >= 0 || e.bg >= 0 || e.mosaic || e.g3 || e.drcs >= 0 || !e.text.empty() || e.has_attr || e.has_font || e.flash_mode >= 0) { row_has_enh = true; break; }
        }
        if (it == rows.end() && !row_has_enh) continue;

        int fg = pal.fg_remap + 7;
        int bg = pal.black_bg_sub ? pal.row_col[r] : (pal.bg_remap + 0);
        bool mos = false, sep = false;
        int fl_mode = 0;
        bool conceal = false, hold = false, box = false;
        bool l25_underline = false, l25_invert = false;
        bool l35_bold = false, l35_italic = false, l35_prop = false;
        int held = 0x20; bool held_sep = false;
        int w = 1, h = 1; const Charset *cs = &t; int prev = -1; bool skip_col = false, row_dh = false;
        std::vector<Cell> rc;

        for (int c = 0; c < max_col; c++) {
            // Side panels (40..55): reset running attributes at boundary 40 and at left-panel boundary
            if (c == 40 || (pal.left_cols > 0 && c == 56 - pal.left_cols)) {
                fg = pal.fg_remap + 7;
                bg = pal.row_col[r];
                mos = false; sep = false; fl_mode = 0; conceal = false; hold = false;
                l25_underline = false; l25_invert = false; l35_bold = false; l35_italic = false; l35_prop = false;
                w = 1; h = 1; skip_col = false;
            }
            int ch = (c < 40) ? (b[c] & 0x7F) : 0x20;
            const CellEnh &e = enh[r][c];

            // Level 1 Set-At control codes
            if (ch < 0x20) {
                if (ch == 0x09) fl_mode = 0;
                else if (ch == 0x0C) { if (w != 1 || h != 1) held = 0x20; w = 1; h = 1; }
                else if (ch == 0x18) conceal = true;
                else if (ch == 0x19) sep = false;
                else if (ch == 0x1A) sep = true;
                else if (ch == 0x1C) bg = pal.black_bg_sub ? pal.row_col[r] : (pal.bg_remap + 0);
                else if (ch == 0x1D) bg = fg;
                else if (ch == 0x1E) hold = true;
            }

            // Level 2.5/3.5 non-spacing attributes (Active/page persist rightwards; Adaptive/Passive apply to this cell only)
            int cell_fg = fg, cell_bg = bg;
            bool cell_ul = l25_underline, cell_inv = l25_invert, cell_sep = sep;
            int cell_flmode = fl_mode;
            bool cell_conc = conceal, cell_box = box;
            bool cell_bold = l35_bold, cell_italic = l35_italic, cell_prop = l35_prop;
            int cell_w = w, cell_h = h;
            const Charset *cell_cs = cs;
            if (e.obj_mode == 0) {
                if (e.fg >= 0) fg = e.fg;
                if (e.bg >= 0) bg = e.bg;
                if (e.mod_cs) cs = e.mod_cs;
                if (e.flash_mode >= 0) { fl_mode = e.flash_mode & 3; if (fl_mode) has_flash = true; }
                if (e.has_attr) {
                    w = e.dw ? 2 : 1;
                    h = (e.dh && r < 23) ? 2 : 1;
                    if (h == 2) row_dh = true;
                    box = e.box; if (box) has_box = true;
                    conceal = e.conceal;
                    l25_invert = e.invert;
                    l25_underline = e.underline;
                    sep = e.underline;
                }
                if (e.has_font) { l35_bold = e.bold; l35_italic = e.italic; l35_prop = e.prop; }
                cell_fg = fg; cell_bg = bg; cell_ul = l25_underline; cell_inv = l25_invert;
                cell_sep = sep; cell_flmode = fl_mode; cell_conc = conceal; cell_box = box;
                cell_bold = l35_bold; cell_italic = l35_italic; cell_prop = l35_prop;
                cell_w = w; cell_h = h; cell_cs = cs;
            } else {
                if (e.obj_mode == 2) {   // Passive: isolated defaults where not explicitly set
                    cell_fg = pal.fg_remap + 7; cell_bg = pal.bg_remap + 0;
                    cell_ul = false; cell_inv = false; cell_sep = false; cell_flmode = 0;
                    cell_conc = false; cell_box = false; cell_bold = false; cell_italic = false; cell_prop = false;
                    cell_w = 1; cell_h = 1;
                }
                if (e.fg >= 0) cell_fg = e.fg;
                if (e.bg >= 0) cell_bg = e.bg;
                if (e.mod_cs) cell_cs = e.mod_cs;
                if (e.flash_mode >= 0) { cell_flmode = e.flash_mode & 3; if (cell_flmode) has_flash = true; }
                if (e.has_attr) {
                    cell_w = e.dw ? 2 : 1;
                    cell_h = (e.dh && r < 23) ? 2 : 1;
                    if (cell_h == 2) row_dh = true;
                    cell_box = e.box; if (cell_box) has_box = true;
                    cell_conc = e.conceal;
                    cell_inv = e.invert;
                    cell_ul = e.underline;
                    cell_sep = e.underline;
                }
                if (e.has_font) { cell_bold = e.bold; cell_italic = e.italic; cell_prop = e.prop; }
            }

            if (!skip_col) {
                Cell cell;
                cell.r = r; cell.c = c;
                cell.fg = cell_inv ? cell_bg : cell_fg;
                cell.bg = cell_inv ? cell_fg : cell_bg;
                cell.flash_mode = cell_flmode; cell.flash = (cell_flmode != 0);
                cell.conceal = cell_conc;
                cell.underline = cell_ul; cell.invert = cell_inv;
                cell.bold = cell_bold; cell.italic = cell_italic; cell.prop = cell_prop;
                bool has_glyph = (e.mosaic || e.g3 || e.drcs >= 0 || !e.text.empty());
                cell.w = (ch < 0x20 && !has_glyph) ? 1 : cell_w;
                cell.h = cell_h; cell.box = cell_box; cell.sep = cell_sep;

                if (e.drcs >= 0) {
                    cell.drcs = e.drcs; cell.text = "";
                } else if (e.mosaic) {
                    cell.mosaic = e.mosaic; cell.text = "";
                } else if (e.g3) {
                    cell.g3 = e.g3; cell.text = "";
                } else if (!e.text.empty()) {
                    cell.text = e.text;
                } else if (ch < 0x20) {
                    if (hold && mos && held != 0x20) { cell.mosaic = held; cell.sep = held_sep; cell.text = ""; }
                } else {
                    const std::string *ov = nullptr;
                    if (over && c < 40) { auto o = over->find({r, c}); if (o != over->end() && !o->second.empty()) ov = &o->second; }
                    if (mos && (ch & 0x20) && !ov) { cell.mosaic = ch; cell.text = ""; held = ch; held_sep = sep; }
                    else cell.text = ov ? *ov : from_cp((*cell_cs)[ch - 0x20]);
                }
                rc.push_back(cell);
                if (cell.w == 2) skip_col = true;
            } else {
                skip_col = false;
            }

            // Level 1 Set-After control codes (main page only)
            if (c < 40 && ch < 0x20) {
                if (ch <= 0x07) { fg = pal.fg_remap + ch; mos = false; conceal = false; held = 0x20; }
                else if (ch == 0x08) { fl_mode = 1; has_flash = true; }
                else if (ch == 0x0A && prev == 0x0A) box = false;
                else if (ch == 0x0B && prev == 0x0B) { box = true; has_box = true; }
                else if (ch == 0x0D || ch == 0x0E || ch == 0x0F) {
                    int nw = ch == 0x0D ? 1 : 2, nh = ch == 0x0E ? 1 : 2;
                    if (r >= 23 && nh == 2) nh = 1;
                    if (nw != w || nh != h) held = 0x20;
                    w = nw; h = nh;
                    if (h == 2) row_dh = true;
                }
                else if (ch >= 0x10 && ch <= 0x17) { fg = pal.fg_remap + (ch - 0x10); mos = true; conceal = false; }
                else if (ch == 0x1B && t2) cs = (cs == &t) ? t2 : &t;
                else if (ch == 0x1F) hold = false;
            }
            prev = ch;
        }
        if (row_dh) { for (auto &cell : rc) cell.bh = 2; skip_row = true; }
        out.insert(out.end(), rc.begin(), rc.end());
    }
    if (has_flash_out) *has_flash_out = has_flash;
    if (has_box_out) *has_box_out = has_box;
    return out;
}

std::map<int, std::string> row_texts(const Rows &rows, const Charset &t, const Charset *t2, const Over *over) {
    auto cs = level1_cells(rows, t, t2, over);
    std::map<int, std::vector<std::string>> grid;
    for (auto &cell : cs) {
        auto &line = grid[cell.r];
        if (line.empty()) line.assign(40, " ");
        if (!cell.mosaic) line[cell.c] = cell.text.empty() ? " " : cell.text;
    }
    std::map<int, std::string> out;
    for (auto &kv : grid) {
        std::string s; for (auto &x : kv.second) s += x;
        out[kv.first] = rstrip(s);
    }
    return out;
}

int l25_triplet_level(int tr) {
    if (tr < 0) return 10;
    int addr = tr & 0x3F;
    int mode = (tr >> 6) & 0x1F;
    if (addr >= 40) {
        if (mode == 0x1F) return 10;
        if (mode == 0x18) return (((tr >> 15) & 3) == 2) ? 35 : 25;   // DRCS Mode
        if (mode == 0x00 || mode == 0x01 || mode == 0x04 || mode == 0x07 ||
            mode == 0x10 || mode == 0x11 || mode == 0x12 || mode == 0x13) return 25;
        return 10;
    }
    if (mode == 0x0E) return 35;   // Font Style (Level 3.5)
    if (mode == 0x00 || mode == 0x01 || mode == 0x02 || mode == 0x03 ||
        mode == 0x07 || mode == 0x08 || mode == 0x0B || mode == 0x0C ||
        mode == 0x0D) return 25;
    if (mode >= 0x0F && mode <= 0x1F) return 15;
    return 10;
}

int l25_level_of(const L25Packets *l25, bool has_over) {
    int lvl = has_over ? 15 : 10;
    if (!l25) return lvl;
    if (l25->x28.count(3)) return 35;
    for (auto &dk : l25->drcs) if (dk.second.mode == 2) return 35;   // 12x10x4-bit DRCS (Level 3.5)
    if (!l25->x28.empty() || !l25->objects.empty() || !l25->def_objects.empty() || !l25->drcs.empty()) lvl = 25;
    for (auto &kv : l25->x26) {
        for (int v : kv.second) {
            int tl = l25_triplet_level(v);
            if (tl > lvl) lvl = tl;
        }
    }
    return lvl;
}

const char *teletext_level_name(int lvl) {
    if (lvl >= 35) return "Level 3.5";
    if (lvl >= 25) return "Level 2.5";
    if (lvl >= 15) return "Level 1.5";
    return "Level 1";
}
