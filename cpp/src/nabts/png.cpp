#include "png.h"
#include "saa5050.h"

static uint32_t crc_table[256];
static struct CrcInit { CrcInit() {
    for (uint32_t n = 0; n < 256; n++) { uint32_t c = n; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; crc_table[n] = c; }
} } crc_init_;
static uint32_t crc(const u8 *p, size_t n, uint32_t c = 0xFFFFFFFFu) {
    for (size_t i = 0; i < n; i++) c = crc_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c;
}

// deflate: LZ77 (хэш по 3 байтам) + фиксированные коды Хаффмана.
namespace {
struct BitW {
    Bytes &o; uint32_t acc = 0; int n = 0;
    explicit BitW(Bytes &b) : o(b) {}
    void put(uint32_t v, int bits) { acc |= v << n; n += bits; while (n >= 8) { o.push_back(acc & 0xFF); acc >>= 8; n -= 8; } }
    void huff(uint32_t code, int len) { uint32_t r = 0; for (int i = 0; i < len; i++) r |= ((code >> i) & 1) << (len - 1 - i); put(r, len); }
    void flush() { if (n) { o.push_back(acc & 0xFF); acc = 0; n = 0; } }
};
void lit(BitW &w, int v) {
    if (v < 144) w.huff(0x30 + v, 8); else if (v < 256) w.huff(0x190 + v - 144, 9);
    else if (v < 280) w.huff(v - 256, 7); else w.huff(0xC0 + v - 280, 8);
}
const int LBASE[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
const int LEXT[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
const int DBASE[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
const int DEXT[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
void match(BitW &w, int len, int dist) {
    int i = 28; while (LBASE[i] > len) i--;
    lit(w, 257 + i); if (LEXT[i]) w.put(len - LBASE[i], LEXT[i]);
    int d = 29; while (DBASE[d] > dist) d--;
    w.huff(d, 5); if (DEXT[d]) w.put(dist - DBASE[d], DEXT[d]);
}
Bytes deflate(const Bytes &in) {
    Bytes z = {0x78, 0x01}; BitW w(z);
    w.put(1, 1); w.put(1, 2);
    const int HB = 15, WIN = 32768;
    std::vector<int> head(1 << HB, -1), prev(in.size(), -1);
    auto hash = [&](size_t i) { return ((in[i] << 10) ^ (in[i + 1] << 5) ^ in[i + 2]) & ((1 << HB) - 1); };
    size_t i = 0, n = in.size();
    while (i < n) {
        int bl = 0, bd = 0;
        if (i + 2 < n) {
            int h = hash(i), c = head[h], tries = 32;
            while (c >= 0 && (int)i - c <= WIN && tries--) {
                int l = 0; size_t mx = std::min<size_t>(258, n - i);
                while ((size_t)l < mx && in[c + l] == in[i + l]) l++;
                if (l > bl) { bl = l; bd = (int)i - c; if (l == 258) break; }
                c = prev[c];
            }
        }
        size_t adv = bl >= 3 ? bl : 1;
        if (bl >= 3) match(w, bl, bd); else lit(w, in[i]);
        for (size_t k = 0; k < adv; k++, i++) if (i + 2 < n) { int h = hash(i); prev[i] = head[h]; head[h] = (int)i; }
    }
    lit(w, 256); w.flush();
    return z;
}
}

Bytes png_encode(const Image &im) {
    Bytes raw;
    raw.reserve((size_t)(im.w * 3 + 1) * im.h);
    for (int y = 0; y < im.h; y++) {
        raw.push_back(0);
        for (int x = 0; x < im.w; x++) { uint32_t c = im.px[(size_t)y * im.w + x]; raw.push_back((c >> 16) & 0xFF); raw.push_back((c >> 8) & 0xFF); raw.push_back(c & 0xFF); }
    }
    Bytes z = deflate(raw);
    uint32_t a = 1, b = 0;
    for (u8 v : raw) { a = (a + v) % 65521; b = (b + a) % 65521; }
    uint32_t ad = (b << 16) | a;
    z.push_back(ad >> 24); z.push_back(ad >> 16); z.push_back(ad >> 8); z.push_back(ad);
    Bytes out = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    auto chunk = [&](const char *type, const Bytes &d) {
        uint32_t n = (uint32_t)d.size();
        out.push_back(n >> 24); out.push_back(n >> 16); out.push_back(n >> 8); out.push_back(n);
        size_t start = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), d.begin(), d.end());
        uint32_t c = crc(&out[start], out.size() - start) ^ 0xFFFFFFFFu;
        out.push_back(c >> 24); out.push_back(c >> 16); out.push_back(c >> 8); out.push_back(c);
    };
    Bytes ih = {(u8)(im.w >> 24), (u8)(im.w >> 16), (u8)(im.w >> 8), (u8)im.w, (u8)(im.h >> 24), (u8)(im.h >> 16), (u8)(im.h >> 8), (u8)im.h, 8, 2, 0, 0, 0};
    chunk("IHDR", ih); chunk("IDAT", z); chunk("IEND", {});
    return out;
}

void png_save(const std::string &path, const Image &im) { write_file(path, png_encode(im)); }

Image Image::scaled(int W, int H) const {
    Image o(W, H);
    for (int y = 0; y < H; y++) {
        int sy = std::min(h - 1, (int)((long long)y * h / H));
        for (int x = 0; x < W; x++) o.px[(size_t)y * W + x] = px[(size_t)sy * w + std::min(w - 1, (int)((long long)x * w / W))];
    }
    return o;
}

// ---------------------------------------------------------------- страница телетекста -> картинка
static const uint32_t COL[8] = {0x000000, 0xFF0000, 0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF};

// G3 Smooth Mosaic & Line Drawing renderer (ETSI EN 300 706 §15.7.2, 0x20..0x7F)
static void draw_g3(Image &im, int x, int y, int w, int h, int ch, uint32_t fg) {
    // 0x40..0x5F: box drawing / line graphics
    if (ch >= 0x40 && ch <= 0x5F) {
        int mx = x + w / 2, my = y + h / 2;
        int lw = std::max(2, w / 6), lh = std::max(2, h / 10);
        auto hline = [&](int x0, int x1, int yy) { im.fill(x0, yy - lh / 2, x1 - x0, lh, fg); };
        auto vline = [&](int xx, int y0, int y1) { im.fill(xx - lw / 2, y0, lw, y1 - y0, fg); };
        switch (ch) {
            case 0x40: hline(x, x + w, y + lh / 2); break;
            case 0x41: hline(x, x + w, y + h / 3); break;
            case 0x42: hline(x, x + w, y + 2 * h / 3); break;
            case 0x43: hline(x, x + w, y + h - lh / 2); break;
            case 0x44: vline(x + lw / 2, y, y + h); break;
            case 0x45: vline(x + w / 3, y, y + h); break;
            case 0x46: vline(x + 2 * w / 3, y, y + h); break;
            case 0x47: vline(x + w - lw / 2, y, y + h); break;
            case 0x48: hline(x, x + w, my); break;
            case 0x49: vline(mx, y, y + h); break;
            case 0x4A: hline(mx, x + w, my); vline(mx, my, y + h); break;
            case 0x4B: hline(x, mx + lw / 2, my); vline(mx, my, y + h); break;
            case 0x4C: hline(mx, x + w, my); vline(mx, y, my + lh / 2); break;
            case 0x4D: hline(x, mx + lw / 2, my); vline(mx, y, my + lh / 2); break;
            case 0x4E: hline(mx, x + w, my); vline(mx, y, y + h); break;
            case 0x4F: hline(x, mx + lw / 2, my); vline(mx, y, y + h); break;
            case 0x50: hline(x, x + w, my); vline(mx, my, y + h); break;
            case 0x51: hline(x, x + w, my); vline(mx, y, my + lh / 2); break;
            case 0x52: hline(x, x + w, my); vline(mx, y, y + h); break;
            case 0x53: im.fill(x, y, w, h, fg); break;
            default:   im.fill(x + w / 4, y + h / 4, w / 2, h / 2, fg); break;
        }
        return;
    }
    // 0x20..0x3F and 0x60..0x7F: smoothed mosaics (ETSI EN 300 706 §15.7.2 Table 48 / Unicode U+1FB3C..U+1FB6F)
    // 0x60..0x7F are the exact bitwise inverses of 0x20..0x3F.
    const bool inv = (ch >= 0x60 && ch <= 0x7F);
    const int base = inv ? (ch - 0x40) : ch;
    for (int yy = 0; yy < h; yy++) {
        double v = (yy + 0.5) / h;   // 0..1 top to bottom
        for (int xx = 0; xx < w; xx++) {
            double u = (xx + 0.5) / w;   // 0..1 left to right
            bool on = false;
            switch (base) {
                // 0x20..0x25: Lower-left diagonals (U+1FB3C..U+1FB40, U+25E3)
                case 0x20: on = (v >= (2.0 / 3.0) + (2.0 / 3.0) * u); break;          // (0,2/3)-(1/2,1)
                case 0x21: on = (v >= (2.0 / 3.0) + (1.0 / 3.0) * u); break;          // (0,2/3)-(1,1)
                case 0x22: on = (v >= (1.0 / 3.0) + (4.0 / 3.0) * u); break;          // (0,1/3)-(1/2,1)
                case 0x23: on = (v >= (1.0 / 3.0) + (2.0 / 3.0) * u); break;          // (0,1/3)-(1,1)
                case 0x24: on = (v >= 2.0 * u); break;                                // (0,0)-(1/2,1)
                case 0x25: on = (v >= u); break;                                      // (0,0)-(1,1)
                case 0x26: on = (u <= 0.5); break;                                    // left half
                case 0x27: on = (v >= 0.5 && v >= u && v >= 1.0 - u); break;          // lower quarter triangle (U+1FB6F)
                // 0x28..0x2D: Lower-right diagonals from left/top (U+1FB41..U+1FB46)
                case 0x28: on = (v >= (1.0 / 3.0) - (2.0 / 3.0) * u); break;          // (0,1/3)-(1/2,0)
                case 0x29: on = (v >= (1.0 / 3.0) - (1.0 / 3.0) * u); break;          // (0,1/3)-(1,0)
                case 0x2A: on = (v >= (2.0 / 3.0) - (4.0 / 3.0) * u); break;          // (0,2/3)-(1/2,0)
                case 0x2B: on = (v >= (2.0 / 3.0) - (2.0 / 3.0) * u); break;          // (0,2/3)-(1,0)
                case 0x2C: on = (v >= 1.0 - 2.0 * u); break;                          // (0,1)-(1/2,0)
                case 0x2D: on = (v >= (2.0 / 3.0) - (1.0 / 3.0) * u); break;          // (0,2/3)-(1,1/3)
                case 0x2E: on = (u <= 0.5 && v >= u && v <= 1.0 - u); break;          // left quarter triangle (U+1FB6C)
                case 0x2F: on = (v <= 0.5 && v <= u && v <= 1.0 - u); break;          // upper quarter triangle (U+1FB6D)
                // 0x30..0x35: Lower-right diagonals from bottom/right (U+1FB47..U+1FB4B, U+25E2)
                case 0x30: on = (v >= (4.0 / 3.0) - (2.0 / 3.0) * u); break;          // (1/2,1)-(1,2/3)
                case 0x31: on = (v >= 1.0 - (1.0 / 3.0) * u); break;                  // (0,1)-(1,2/3)
                case 0x32: on = (v >= (5.0 / 3.0) - (4.0 / 3.0) * u); break;          // (1/2,1)-(1,1/3)
                case 0x33: on = (v >= 1.0 - (2.0 / 3.0) * u); break;                  // (0,1)-(1,1/3)
                case 0x34: on = (v >= 2.0 - 2.0 * u); break;                          // (1/2,1)-(1,0)
                case 0x35: on = (v >= 1.0 - u); break;                                // (0,1)-(1,0)
                case 0x36: on = (v >= 0.5); break;                                    // lower half
                case 0x37: on = (u >= 0.5); break;                                    // right half
                // 0x38..0x3D: Lower-left diagonals from top/right (U+1FB4C..U+1FB51)
                case 0x38: on = (v >= (2.0 / 3.0) * (u - 0.5)); break;                // (1/2,0)-(1,1/3)
                case 0x39: on = (v >= (1.0 / 3.0) * u); break;                        // (0,0)-(1,1/3)
                case 0x3A: on = (v >= (4.0 / 3.0) * (u - 0.5)); break;                // (1/2,0)-(1,2/3)
                case 0x3B: on = (v >= (2.0 / 3.0) * u); break;                        // (0,0)-(1,2/3)
                case 0x3C: on = (v >= 2.0 * (u - 0.5)); break;                        // (1/2,0)-(1,1)
                case 0x3D: on = (v >= (1.0 / 3.0) + (1.0 / 3.0) * u); break;          // (0,1/3)-(1,2/3)
                case 0x3E: on = (u >= 0.5 && v <= u && v >= 1.0 - u); break;          // right quarter triangle (U+1FB6E)
                case 0x3F: on = true; break;                                          // full block (0x7F = empty)
                default:   on = false; break;
            }
            if (inv) on = !on;
            if (on) im.set(x + xx, y + yy, fg);
        }
    }
}

Image render_teletext(const Rows &rows, const Charset &t, const Charset *t2, const Over *over, const RenderOpts &o,
                      bool *has_flash, bool *has_box) {
    const int CW = 12, CH = 20;
    L25Palette pal;
    auto cs = level25_cells(rows, t, t2, over, o.l25, &pal, has_flash, has_box);
    int leftC = (pal.active && !o.tv) ? pal.left_cols : 0;
    int rightC = (pal.active && !o.tv) ? pal.right_cols : 0;
    int totalC = leftC + 40 + rightC;
    uint32_t bg0 = o.tv ? 0x3C3C3C : (pal.active ? pal.clut[pal.screen_col & 31] : 0);
    Image im(totalC * CW, 25 * CH, bg0);
    // Map logical column (0..39 main, 40..40+rightC-1 right panel, 56-leftC..55 left panel) to visual X column
    auto vis_col = [&](int c) -> int {
        if (c < 40) return leftC + c;
        if (rightC > 0 && c >= 40 && c < 40 + rightC) return leftC + c;
        if (leftC > 0 && c >= 56 - leftC && c < 56) return c - (56 - leftC);
        return -1;
    };
    // Непринятые строки остаются без ячеек и рисовались чёрным — на цветной странице это чёрные полосы.
    // Заливаем их фоном ближайшей принятой строки (или Full Row Colour в Level 2.5), чтобы страница выглядела целой.
    if (pal.active && !o.tv) {
        for (int r = 0; r < 25; r++)
            if (!rows.count(r)) im.fill(0, r * CH, totalC * CW, CH, pal.clut[pal.row_col[r] & 31]);
    } else if (!o.tv) {
        // фон страницы — самый частый цвет фона на принятых строках
        int page_bg = 0, best = -1;
        {
            std::map<int, int> cnt;
            for (auto &cell : cs) cnt[cell.bg] += cell.w;
            for (auto &x : cnt) if (x.second > best) { best = x.second; page_bg = x.first; }
        }
        if (page_bg > 0)
            for (int r = 0; r < 25; r++)
                if (!rows.count(r)) im.fill(0, r * CH, totalC * CW, CH, pal.clut[page_bg & 31]);
    }
    for (auto &cell : cs) {
        int vc = vis_col(cell.c);
        if (vc < 0) continue;
        int x = vc * CW, y = cell.r * CH;
        if (o.tv && !cell.box) continue;
        int w = cell.w * CW, h = cell.h * CH;
        uint32_t c_fg = pal.clut[cell.fg & 31];
        uint32_t c_bg = pal.clut[cell.bg & 31];
        // CLUT entry 8 = Transparent (EN 300 706 §12.4): in TV overlay mode leave backdrop visible
        if (!(o.tv && pal.active && (cell.bg & 31) == 8))
            im.fill(x, y, std::max(w, CW), std::max(h, cell.bh * CH), c_bg);
        if (cell.conceal && !o.reveal) continue;
        int fm = cell.flash_mode ? cell.flash_mode : (cell.flash ? 1 : 0);
        if (fm == 1 && !o.flash_on) continue;
        if (fm == 2 && o.flash_on) continue;
        if (fm == 3 && !o.flash_on) c_fg = pal.clut[(cell.fg ^ 8) & 31];
        if (cell.drcs >= 0 && o.l25) {
            auto dit = o.l25->drcs.find(cell.drcs);
            if (dit != o.l25->drcs.end()) {
                const L25DrcsChar &dc = dit->second;
                bool is_norm = (cell.drcs & 64) != 0;
                for (int yy = 0; yy < h; yy++) {
                    int sy = yy * 10 / h;
                    for (int xx = 0; xx < w; xx++) {
                        int sx = xx * 12 / w;
                        uint8_t pv = dc.px[sy * 12 + sx];
                        if (dc.mode == 0) {
                            if (pv) im.set(x + xx, y + yy, c_fg);
                        } else if (dc.mode == 1) {
                            int ci = is_norm ? pal.dclut4_n[pv & 3] : pal.dclut4_g[pv & 3];
                            if (!(o.tv && (ci & 31) == 8)) im.set(x + xx, y + yy, pal.clut[ci & 31]);
                        } else if (dc.mode == 2 || dc.mode == 3) {
                            int ci = is_norm ? pal.dclut16_n[pv & 15] : pal.dclut16_g[pv & 15];
                            if (!(o.tv && (ci & 31) == 8)) im.set(x + xx, y + yy, pal.clut[ci & 31]);
                        }
                    }
                }
            }
        } else if (cell.g3) {
            draw_g3(im, x, y, w, h, cell.g3, c_fg);
        } else if (cell.mosaic) {
            int ch = cell.mosaic; int bits[6] = {ch & 1, ch & 2, ch & 4, ch & 8, ch & 16, ch & 64};
            double cw = w / 2.0, chh = h / 3.0; int g = cell.sep ? 1 : 0;
            for (int i = 0; i < 6; i++) if (bits[i]) {
                double cx = x + (i % 2) * cw, cy = y + (i / 2) * chh;
                int x0 = (int)cx + g, y0 = (int)cy + g, x1 = (int)(cx + cw) - 1 - g, y1 = (int)(cy + chh) - 1 - g;
                im.fill(x0, y0, x1 - x0 + 1, y1 - y0 + 1, c_fg);
            }
        } else if (!cell.text.empty() && cell.text != " ") {
            std::u32string u = to_u32(cell.text);
            const Glyph20 *g = u.size() == 1 ? saa_rounded(u[0]) : nullptr;
            if (!g && u.size() > 1) g = saa_rounded(u[0]);
            if (g) {
                for (int yy = 0; yy < h; yy++) {
                    int sy = yy * 20 / h;
                    int shear = cell.italic ? ((h - 1 - yy) * 2 / h) : 0;
                    for (int xx = 0; xx < w; xx++) if ((*g)[sy][xx * 12 / w]) {
                        int px = std::min(x + w - 1, x + xx + shear);
                        im.set(px, y + yy, c_fg);
                        if (cell.bold && px + 1 < x + w) im.set(px + 1, y + yy, c_fg);
                    }
                }
            } else {
                // нет в знакогенераторе — рамка-заглушка
                im.fill(x + 3, y + 4, w - 6, 1, c_fg); im.fill(x + 3, y + h - 5, w - 6, 1, c_fg);
                im.fill(x + 3, y + 4, 1, h - 8, c_fg); im.fill(x + w - 4, y + 4, 1, h - 8, c_fg);
            }
            if (cell.underline) im.fill(x, y + h - 2, w, 2, c_fg);
        } else if (cell.underline) {
            im.fill(x, y + h - 2, w, 2, c_fg);
        }
    }
    if (o.codes) {
        // control codes (spacing attributes, 00..1F) as two small hex digits; colour codes in their colour
        static const uint16_t DIG[16] = {0x7B6F, 0x2C97, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7292, 0x7BEF, 0x7BCF, 0x7BED, 0x6BAE, 0x7927, 0x6B6E, 0x79E7, 0x79E4};
        for (auto &kv : rows) {
            int r = kv.first;
            if (r < 0 || r > 24) continue;
            for (int c = r == 0 ? 8 : 0; c < 40; c++) {
                int v = kv.second[c] & 0x7F;
                if (v >= 0x20) continue;
                int x = c * CW, y = r * CH;
                uint32_t fg = (v >= 1 && v <= 7) || (v >= 0x11 && v <= 0x17) ? COL[v & 7] : 0xC0C0C0;
                im.fill(x + 1, y + 6, CW - 2, 9, 0x202020);
                for (int k = 0; k < 2; k++) {
                    uint16_t g = DIG[k ? v & 15 : v >> 4];
                    for (int yy = 0; yy < 5; yy++)
                        for (int xx = 0; xx < 3; xx++)
                            if (g >> (14 - yy * 3 - xx) & 1) im.fill(x + 2 + k * 4 + xx, y + 8 + yy, 1, 1, fg);
                }
                im.fill(x + 1, y + 16, CW - 2, 1, fg);
            }
        }
    }
    if (o.cursor_r >= 0) {
        int x = o.cursor_c * CW, y = o.cursor_r * CH;
        uint32_t c = 0xFF8800;
        im.fill(x, y, CW, 2, c); im.fill(x, y + CH - 2, CW, 2, c); im.fill(x, y, 2, CH, c); im.fill(x + CW - 2, y, 2, CH, c);
    }
    return im;
}
