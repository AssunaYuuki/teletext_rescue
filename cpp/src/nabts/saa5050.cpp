#include "saa5050.h"
#include <map>
#include <mutex>
#include <algorithm>
#include <cstring>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace {
struct G9 { uint32_t cp; uint8_t r[9]; };
const G9 GLYPHS[] = {
#include "gen_saa5050.inc"
};
const uint8_t *find(uint32_t cp) {
    static std::map<uint32_t, const uint8_t *> idx;
    static std::once_flag once;
    std::call_once(once, [] { for (auto &g : GLYPHS) idx[g.cp] = g.r; });
    auto it = idx.find(cp);
    return it == idx.end() ? nullptr : it->second;
}

struct ArabicGlyph { uint32_t cp; uint8_t rows[16]; };
const ArabicGlyph ARABIC_GLYPHS[] = {
#include "unifont_arabic.inc"
};

bool arabic_glyph(char32_t cp, Glyph20 &glyph) {
    for (const auto &entry : ARABIC_GLYPHS) {
        if (entry.cp != cp) continue;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 12; ++x)
                glyph[y + 2][x] = (entry.rows[y] & (0x80 >> (x * 8 / 12))) != 0;
        return true;
    }
    return false;
}

bool pix(const uint8_t *g, int c, int r) {
    int mc = c - 1, mr = r - 1;
    return mc >= 0 && mc < 5 && mr >= 0 && mr < 9 && ((g[mr] >> (4 - mc)) & 1);
}
}

// a character the table lacks, from Arial (Tahoma, Segoe UI if Arial has none) at 3 x the cell: its advance stretched
// over the cell width, so the joining strokes of Arabic letters meet the neighbouring cells
static bool sysGlyph(char32_t cp, Glyph20 &o)
{
#ifdef _WIN32
    if (cp < 0x80 || cp > 0xFFFF) return false;
    const int H = 60;
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    bool ok = false;
    for (const wchar_t *face : {L"Arial", L"Tahoma", L"Segoe UI"}) {
        HFONT f = CreateFontW(-46, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY,
                              DEFAULT_PITCH, face);
        if (!f) continue;
        HGDIOBJ of = SelectObject(dc, f);
        wchar_t ch = (wchar_t)cp;
        WORD gi = 0;
        bool has = GetGlyphIndicesW(dc, &ch, 1, &gi, GGI_MARK_NONEXISTING_GLYPHS) != GDI_ERROR && gi != 0xFFFF;
        SIZE sz{};
        if (has && GetTextExtentPoint32W(dc, &ch, 1, &sz) && sz.cx > 0) {
            const int W = sz.cx;
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(bi.bmiHeader); bi.bmiHeader.biWidth = W; bi.bmiHeader.biHeight = -H;
            bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
            void *bits = nullptr;
            HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (bm && bits) {
                HGDIOBJ ob = SelectObject(dc, bm);
                memset(bits, 0, (size_t)W * H * 4);
                SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(255, 255, 255));
                TextOutW(dc, 0, (H - sz.cy) / 2, &ch, 1);
                GdiFlush();
                const uint32_t *px = (const uint32_t *)bits;
                bool any = false;
                for (int y = 0; y < 20; y++)
                    for (int x = 0; x < 12; x++) {
                        int on = 0, all = 0;
                        for (int yy = y * H / 20; yy < (y + 1) * H / 20; yy++)
                            for (int xx = x * W / 12; xx < std::max(x * W / 12 + 1, (x + 1) * W / 12); xx++) { all++; on += (px[yy * W + xx] & 0xFF) > 127; }
                        o[y][x] = all && on * 10 >= all * 4;
                        any |= o[y][x];
                    }
                ok = any;
                SelectObject(dc, ob);
            }
            if (bm) DeleteObject(bm);
        }
        SelectObject(dc, of);
        DeleteObject(f);
        if (ok) break;
    }
    DeleteDC(dc);
    return ok;
#else
    (void)cp; (void)o;
    return false;
#endif
}

const Glyph20 *saa_rounded(char32_t cp) {
    static std::map<uint32_t, Glyph20> cache;
    static std::mutex mu;
    std::lock_guard<std::mutex> lk(mu);
    auto it = cache.find(cp);
    if (it != cache.end()) return &it->second;
    const uint8_t *g = find(cp);
    if (!g) {
        Glyph20 o{};
        if (!arabic_glyph(cp, o) && !sysGlyph(cp, o)) return nullptr;
        return &(cache[cp] = o);
    }
    Glyph20 o{};
    for (int r = 0; r < 10; r++)
        for (int c = 0; c < 6; c++) {
            int x = 2 * c, y = 2 * r;
            if (pix(g, c, r)) { o[y][x] = o[y][x + 1] = o[y + 1][x] = o[y + 1][x + 1] = true; continue; }
            bool w = pix(g, c - 1, r), e = pix(g, c + 1, r), n = pix(g, c, r - 1), s = pix(g, c, r + 1);
            if (w && n && !pix(g, c - 1, r - 1)) o[y][x] = true;
            if (e && n && !pix(g, c + 1, r - 1)) o[y][x + 1] = true;
            if (w && s && !pix(g, c - 1, r + 1)) o[y + 1][x] = true;
            if (e && s && !pix(g, c + 1, r + 1)) o[y + 1][x + 1] = true;
        }
    return &(cache[cp] = o);
}
