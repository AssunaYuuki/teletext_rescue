// "Split a recording": a long .vbi that holds several recordings one after another (channels switched while the
// card kept recording) cut into parts (vbisplit.h). The parts are found by the set of VBI lines each channel
// has; on the time line above the list every stored line is a row (brighter = more signal) and the parts are
// the coloured bar under it, one colour a channel, grey = switching. By hand: click the time line to pick a
// part, right click there to cut it or move its start / end; double click a row to type its times and name;
// only the checked parts are written. The list is kept as <recording>_segments.txt (as vbi_split.py writes it).
#include "gui_app.h"
#include "vbisplit.h"
#include "vbichannels.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <sstream>

namespace ui {
namespace {
enum {
    B_FIND = 701, B_CHAN = 730, B_SPLIT, B_FOLDER, B_EDIT, B_CUTAT, B_MERGE, B_OPEN, E_THR, E_MIN, LST = 720,
    P_CUT = 801, P_START, P_END, P_USE,
};

const uint32_t kGroupColours[] = {0xE65050, 0x50AAF0, 0x6ED26E, 0xF0C83C, 0xC86EE6, 0x3CD2C8, 0xFA8C28, 0xA0A0FF, 0xFF78B4, 0x96C83C};

uint32_t group_colour(const SplitSegment &s)
{
    if (!s.record || s.group.empty()) return 0x5A5A5A;
    int k = s.group[0] - 'A';
    if (s.group.size() > 1) k = atoi(s.group.c_str() + 1);
    return kGroupColours[(unsigned)k % (sizeof kGroupColours / sizeof kGroupColours[0])];
}
COLORREF cref(uint32_t rgb) { return RGB(rgb >> 16, (rgb >> 8) & 255, rgb & 255); }

struct SplitWin : Window {
    std::shared_ptr<SplitFeatures> F;
    std::vector<SplitSegment> segs;
    std::vector<float> score;
    SplitParams P;
    std::string listNote;
    Header hd;
    HWND lst = nullptr, eThr = nullptr, eMin = nullptr, lThr = nullptr, lMin = nullptr, hint = nullptr;
    std::vector<HWND> tools;
    RECT tl{};            // the time line
    Image heat;
    int sel = -1;
    int64_t cursor = -1;
    bool filling = false;

    double fps() const { return F->fps; }
    std::string T(int64_t f) const { return splitTime(f, fps()); }

    // ---------------------------------------------------------------- data
    void make_heat()
    {
        const int cols = (int)std::min<int64_t>(F->frames, 2400), L = F->lines;
        heat = Image(cols, L);
        for (int c = 0; c < cols; c++) {
            int64_t a = F->frames * c / cols, b = std::max(a + 1, F->frames * (c + 1) / cols);
            int64_t step = std::max<int64_t>(1, (b - a) / 64);
            for (int l = 0; l < L; l++) {
                double s = 0; int n = 0;
                for (int64_t t = a; t < b; t += step) { s += F->sd[(size_t)t * L + l]; n++; }
                double v = std::clamp((s / std::max(1, n) - 10) / 40, 0.0, 1.0);
                int r = (int)(v * 255), g = (int)(std::sqrt(v) * 200), bl = (int)((1 - v) * 90 + v * 40);
                heat.set(c, l, (uint32_t)(r << 16 | g << 8 | bl));
            }
        }
    }
    void detect()
    {
        P.threshold = std::max(0.5, atof(get_text(eThr).c_str()));
        P.minLen = std::max(0.0, atof(get_text(eMin).c_str()));
        segs = splitDetect(*F, P, &score);
        listNote = "found automatically";
        sel = -1;
        save_list();
        refresh();
    }
    void save_list()
    {
        std::string err;
        if (!splitWriteList(splitListPath(F->path), *F, segs, err)) ask(hwnd, "Split a recording", err, MB_ICONWARNING);
    }
    void tidy()   // after a change by hand: order, letters, names, list file
    {
        std::stable_sort(segs.begin(), segs.end(), [](const SplitSegment &a, const SplitSegment &b) { return a.start < b.start; });
        segs.erase(std::remove_if(segs.begin(), segs.end(), [](const SplitSegment &s) { return s.end <= s.start; }), segs.end());
        splitRegroup(*F, segs, P.same);
        splitRename(segs);
        listNote = "changed by hand";
        save_list();
        refresh();
    }
    int seg_at(int64_t frame) const
    {
        for (size_t i = 0; i < segs.size(); i++)
            if (frame >= segs[i].start && frame < segs[i].end) return (int)i;
        return -1;
    }

    // ---------------------------------------------------------------- view
    void update_sub()
    {
        int used = 0; int64_t usedFrames = 0;
        for (auto &s : segs) if (s.use) { used++; usedFrames += s.end - s.start; }
        set_text(hd.sub, std::string(formatKey(F->geom.format)) + "  \xC2\xB7  " + T(F->frames) +
                             fmt("  \xC2\xB7  %d parts, %d checked (", (int)segs.size(), used) + T(usedFrames) + ")  \xC2\xB7  list: " + listNote);
        hd.layout(hwnd);
        InvalidateRect(hwnd, &tl, FALSE);
    }
    void refresh()
    {
        filling = true;
        SendMessageW(lst, WM_SETREDRAW, FALSE, 0);
        ListView_DeleteAllItems(lst);
        for (size_t i = 0; i < segs.size(); i++) {
            auto &s = segs[i];
            lv_set(lst, (int)i, 0, s.name);
            lv_set(lst, (int)i, 1, T(s.start));
            lv_set(lst, (int)i, 2, T(s.end));
            lv_set(lst, (int)i, 3, T(s.end - s.start));
            lv_set(lst, (int)i, 4, s.record ? "channel " + s.group : "switching");
            lv_set(lst, (int)i, 5, fmt("%.0f MB", (double)(s.end - s.start) * F->frameBytes / 1048576.0));
            lv_set(lst, (int)i, 6, splitSignature(*F, s.start, s.end));
            ListView_SetCheckState(lst, (int)i, s.use);
        }
        if (sel >= 0 && sel < (int)segs.size()) {
            ListView_SetItemState(lst, sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(lst, sel, FALSE);
        }
        SendMessageW(lst, WM_SETREDRAW, TRUE, 0);
        filling = false;
        update_sub();
    }
    void layout()
    {
        RECT rc; GetClientRect(hwnd, &rc);
        int p = S(hwnd, 14), y = hd.layout(hwnd), h = S(hwnd, 28), x = p;
        auto place = [&](HWND w, int width) { MoveWindow(w, x, y + (w == lThr || w == lMin ? S(hwnd, 5) : 0), S(hwnd, width), h, TRUE); x += S(hwnd, width) + S(hwnd, 6); };
        place(lThr, 76); place(eThr, 46); x += S(hwnd, 8);
        place(lMin, 118); place(eMin, 46); x += S(hwnd, 16);
        int widths[] = {70, 94, 120, 132};
        for (size_t i = 0; i < tools.size(); i++) place(tools[i], widths[i]);
        y += h + S(hwnd, 10);
        int th = std::max(S(hwnd, 120), std::min(S(hwnd, 260), (int)(rc.bottom - y) / 3));
        tl = {p, y, rc.right - p, y + th};
        y = tl.bottom + S(hwnd, 4);
        MoveWindow(hint, p, y, rc.right - 2 * p, S(hwnd, 20), TRUE);
        y += S(hwnd, 24);
        MoveWindow(lst, p, y, rc.right - 2 * p, std::max(0L, rc.bottom - y - p), TRUE);
        InvalidateRect(hwnd, nullptr, FALSE);
    }
    // inside the time line: the picture of the lines, the bar of the parts, the change strength, minute marks
    RECT heat_rect() const { return {tl.left, tl.top, tl.right, tl.bottom - S(hwnd, 52)}; }
    int64_t frame_at(int x) const
    {
        int w = std::max(1L, tl.right - tl.left);
        return std::clamp<int64_t>((int64_t)((double)(x - tl.left) / w * F->frames), 0, F->frames - 1);
    }
    int x_of(int64_t f) const { return tl.left + (int)((double)f / std::max<int64_t>(1, F->frames) * (tl.right - tl.left)); }
    void paint(HDC dc)
    {
        RECT rc; GetClientRect(hwnd, &rc);
        fill(dc, rc, BG);
        RECT hr = heat_rect();
        fill(dc, tl, PANEL);
        blit(dc, heat, hr.left, hr.top, hr.right - hr.left, hr.bottom - hr.top);
        int barY = hr.bottom + S(hwnd, 4), barH = S(hwnd, 16);
        for (size_t i = 0; i < segs.size(); i++) {
            auto &s = segs[i];
            RECT r{x_of(s.start), barY, std::max(x_of(s.start) + 1, x_of(s.end)), barY + barH};
            uint32_t c = group_colour(s);
            if (!s.use) c = (c >> 1) & 0x7F7F7F;
            fill(dc, r, cref(c));
            RECT edge{r.left, hr.top, r.left + 1, barY + barH};
            fill(dc, edge, RGB(0xF0, 0xF0, 0xF0));
            if ((int)i == sel) {
                RECT a{r.left, r.bottom + 1, r.right, r.bottom + S(hwnd, 4)};
                fill(dc, a, ACCENT);
                RECT t1{r.left, hr.top, r.left + 2, r.bottom}, t2{r.right - 2, hr.top, r.right, r.bottom};
                fill(dc, t1, ACCENT); fill(dc, t2, ACCENT);
            }
            if (s.record && r.right - r.left > S(hwnd, 14))
                text_out(dc, r.left + S(hwnd, 3), barY + S(hwnd, 1), s.group, RGB(0x10, 0x10, 0x10), font(hwnd, 8, true));
        }
        // change strength (yellow over the sensitivity)
        int sy = barY + barH + S(hwnd, 8), sh = S(hwnd, 14), w = tl.right - tl.left;
        if (!score.empty() && w > 0)
            for (int x = 0; x < w; x++) {
                int64_t a = F->frames * x / w, b = std::max(a + 1, F->frames * (x + 1) / w);
                float m = 0;
                for (int64_t t = a; t < b && t < (int64_t)score.size(); t++) m = std::max(m, score[(size_t)t]);
                int hh = std::min(sh, (int)(m / (P.threshold * 3) * sh));
                if (hh <= 0) continue;
                RECT r{tl.left + x, sy + sh - hh, tl.left + x + 1, sy + sh};
                fill(dc, r, m > P.threshold ? RGB(0xFF, 0xE0, 0x30) : RGB(0x70, 0x68, 0x20));
            }
        // minute marks
        const int steps[] = {1, 2, 5, 10, 15, 30, 60, 120};
        double total = F->frames / fps() / 60;
        int step = 120;
        for (int s : steps) if (w * s / std::max(0.01, total) >= S(hwnd, 70)) { step = s; break; }
        HFONT small = font(hwnd, 8);
        for (int m = 0; m <= total; m += step) {
            int x = x_of((int64_t)(m * 60 * fps()));
            RECT r{x, hr.bottom, x + 1, hr.bottom + S(hwnd, 4)};
            fill(dc, r, MUTED);
            text_out(dc, x + S(hwnd, 2), tl.bottom - S(hwnd, 16), fmt("%d:%02d", m / 60, m % 60), MUTED, small);
        }
        if (cursor >= 0) {
            int x = x_of(cursor);
            RECT r{x, tl.top, x + 1, tl.bottom};
            fill(dc, r, RGB(0xFF, 0xFF, 0xFF));
            text_out(dc, std::min(x + S(hwnd, 4), (int)tl.right - S(hwnd, 70)), tl.top + S(hwnd, 2), T(cursor), RGB(0xFF, 0xFF, 0xFF), font(hwnd, 9, true));
        }
    }

    // ---------------------------------------------------------------- by hand
    void select(int i)
    {
        sel = i;
        if (i >= 0) {
            ListView_SetItemState(lst, -1, 0, LVIS_SELECTED);
            ListView_SetItemState(lst, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(lst, i, FALSE);
        }
        InvalidateRect(hwnd, &tl, FALSE);
    }
    void cut_at(int64_t f)
    {
        int i = seg_at(f);
        if (i < 0 || f <= segs[i].start) return;
        SplitSegment b = segs[i];
        b.start = f; b.named = false;
        segs[i].end = f;
        segs.insert(segs.begin() + i + 1, b);
        sel = i + 1;
        tidy();
    }
    void set_start(int i, int64_t f)
    {
        if (i < 0 || f >= segs[i].end) return;
        if (i > 0 && segs[i - 1].end == segs[i].start) segs[i - 1].end = f;   // the neighbour follows
        segs[i].start = f;
        tidy();
    }
    void set_end(int i, int64_t f)
    {
        if (i < 0 || f <= segs[i].start) return;
        if (i + 1 < (int)segs.size() && segs[i + 1].start == segs[i].end) segs[i + 1].start = f;
        segs[i].end = f;
        tidy();
    }
    void merge_next()
    {
        if (sel < 0 || sel + 1 >= (int)segs.size()) return;
        auto &a = segs[sel], &b = segs[sel + 1];
        a.end = b.end;
        a.record = a.record || b.record;
        a.use = a.use || b.use;
        segs.erase(segs.begin() + sel + 1);
        tidy();
    }
    void edit_part()
    {
        if (sel < 0) { ask(hwnd, "Split a recording", "Pick a part in the list or on the time line first.", MB_ICONINFORMATION); return; }
        auto &s = segs[sel];
        std::string v = T(s.start) + "  " + T(s.end) + "  " + s.name;
        if (!input(hwnd, "Part", "Start, end and name of the part:\n(time 0:12:30.00, seconds 750s, frame 18750f; end may be 'end')", v)) return;
        std::istringstream is(v);
        std::string a, b, name;
        is >> a >> b;
        std::getline(is, name);
        int64_t st = splitParseTime(a, fps(), F->frames), en = splitParseTime(b, fps(), F->frames);
        if (st < 0 || en < 0 || en <= st) { ask(hwnd, "Part", "Not two times, the end after the start: " + v, MB_ICONWARNING); return; }
        size_t q = name.find_first_not_of(" \t");
        name = q == std::string::npos ? "" : name.substr(q);
        s.start = std::min(st, F->frames); s.end = std::min(en, F->frames);
        if (!name.empty() && name != s.name) { s.name = name; s.named = true; }
        tidy();
    }
    void cut_at_typed()
    {
        std::string v = cursor >= 0 ? T(cursor) : "";
        if (!input(hwnd, "Cut", "Cut the recording at (time 0:12:30.00, seconds 750s or frame 18750f):", v)) return;
        int64_t f = splitParseTime(v, fps(), F->frames);
        if (f <= 0 || f >= F->frames) { ask(hwnd, "Cut", "Not a time inside the recording: " + v, MB_ICONWARNING); return; }
        cursor = f;
        cut_at(f);
    }
    void timeline_menu(int x, int y)
    {
        int64_t f = frame_at(x);
        cursor = f;
        int i = seg_at(f);
        select(i);
        if (i < 0) return;
        HMENU m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING, P_CUT, W("Cut here  (" + T(f) + ")").c_str());
        AppendMenuW(m, MF_STRING, P_START, W("Part " + segs[i].name + " starts here").c_str());
        AppendMenuW(m, MF_STRING, P_END, W("Part " + segs[i].name + " ends here").c_str());
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING | (segs[i].use ? MF_CHECKED : 0), P_USE, L"Write this part");
        POINT pt{x, y}; ClientToScreen(hwnd, &pt);
        int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
        DestroyMenu(m);
        if (c == P_CUT) cut_at(f);
        else if (c == P_START) set_start(i, f);
        else if (c == P_END) set_end(i, f + 1);
        else if (c == P_USE) { segs[i].use = !segs[i].use; save_list(); refresh(); }
    }
    std::string part_path(int i) const
    {
        std::string n = segs[i].name;
        for (char &c : n) if (strchr("\\/:*?\"<>|", c)) c = '_';
        return path_join(splitPartsDir(F->path), n + ".vbi");
    }
    void open_part()
    {
        if (sel < 0) { ask(hwnd, "Split a recording", "Pick a part first.", MB_ICONINFORMATION); return; }
        std::string p = part_path(sel);
        if (!exists(p)) {
            if (ask(hwnd, "Split a recording", "The part is not written yet:\n" + p + "\n\nWrite it now and open it?", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
            auto f = F;
            SplitSegment s = segs[sel];
            run_task(hwnd, "Writing " + s.name, [f, s, p](Progress &pr) {
                std::string err;
                make_dirs(dirname(p));
                pr.step("Writing " + basename(p));
                if (!splitCut(*f, s.start, s.end, p, [&](double x) { pr.progress((long long)(x * 1000), 1000); }, &pr.cancel, err)) throw std::runtime_error(err);
            }, [p](bool ok) { if (ok && open_recording_hook()) open_recording_hook()(p); });
            return;
        }
        if (open_recording_hook()) open_recording_hook()(p);
    }
    void split_all()
    {
        int n = 0;
        for (auto &s : segs) n += s.use;
        if (!n) { ask(hwnd, "Split a recording", "No part is checked.", MB_ICONINFORMATION); return; }
        save_list();
        auto f = F;
        auto list = segs;
        std::string dir = splitPartsDir(F->path);
        run_task(hwnd, "Splitting " + basename(F->path), [f, list, dir](Progress &pr) {
            std::string err;
            int last = -1;
            auto files = splitCutAll(*f, list, dir, [&](int k, int n, double x) {
                if (k != last) { last = k; pr.step(fmt("Part %d of %d", k + 1, n)); }
                pr.progress((long long)((k + x) * 1000), (long long)n * 1000);
            }, &pr.cancel, err);
            if (!err.empty()) throw std::runtime_error(err);
            for (auto &fl : files) pr.log(fl);
            pr.log(fmt("%d parts written to ", (int)files.size()) + dir);
        }, [dir](bool ok) { if (ok) open_path(dir); });
    }

    LRESULT proc(UINT m, WPARAM w, LPARAM l) override
    {
        switch (m) {
        case WM_CREATE: {
            dark_window(hwnd);
            hd.create(hwnd, "Split a recording", "");
            hd.add(hwnd, B_FIND, "Find parts again", 140);
            hd.add(hwnd, B_FOLDER, "Open folder", 110);
            hd.add(hwnd, B_CHAN, "By channels\xE2\x80\xA6", 120);
            HWND bs = hd.add(hwnd, B_SPLIT, "Write checked parts", 170);
            set_button_style(bs, BTN_ACCENT);
            lThr = label(hwnd, "Sensitivity"); set_label_colour(lThr, MUTED);
            eThr = edit(hwnd, E_THR, fmt("%g", P.threshold));
            lMin = label(hwnd, "Shortest part, s"); set_label_colour(lMin, MUTED);
            eMin = edit(hwnd, E_MIN, fmt("%g", P.minLen));
            tools = {button(hwnd, B_EDIT, "Edit\xE2\x80\xA6"), button(hwnd, B_CUTAT, "Cut at\xE2\x80\xA6"), button(hwnd, B_MERGE, "Merge with next"),
                     button(hwnd, B_OPEN, "Open in decoder")};
            hint = label(hwnd, "Click the time line: pick a part  \xC2\xB7  right click: cut here, the part starts / ends here  \xC2\xB7  "
                               "double click a row: its times and name  \xC2\xB7  only checked parts are written  \xC2\xB7  "
                               "sensitivity smaller = more cuts");
            set_label_colour(hint, DIM);
            lst = listview(hwnd, LST, {{"Part", 190}, {"Start", -90}, {"End", -90}, {"Length", -90}, {"What", 100}, {"Size", -80}, {"Lines (signal by line)", 320}});
            ListView_SetExtendedListViewStyleEx(lst, LVS_EX_CHECKBOXES, LVS_EX_CHECKBOXES);
            make_heat();
            refresh();
            layout();
            return 0;
        }
        case WM_SIZE: layout(); return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps; HDC dc = BeginPaint(hwnd, &ps); RECT rc; GetClientRect(hwnd, &rc);
            HDC mem = CreateCompatibleDC(dc); HBITMAP bm = CreateCompatibleBitmap(dc, std::max(1L, rc.right), std::max(1L, rc.bottom));
            HGDIOBJ ob = SelectObject(mem, bm);
            paint(mem);
            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, ob); DeleteObject(bm); DeleteDC(mem); EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_LBUTTONDOWN: {
            POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            if (PtInRect(&tl, pt)) { cursor = frame_at(pt.x); select(seg_at(cursor)); }
            return 0;
        }
        case WM_RBUTTONUP: {
            POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            if (PtInRect(&tl, pt)) timeline_menu(pt.x, pt.y);
            return 0;
        }
        case WM_NOTIFY: {
            auto *nh = (NMHDR *)l;
            if (nh->hwndFrom == lst && !filling) {
                if (nh->code == LVN_ITEMCHANGED) {
                    auto *nv = (NMLISTVIEW *)l;
                    if (nv->iItem >= 0 && nv->iItem < (int)segs.size() && (nv->uChanged & LVIF_STATE)) {
                        bool c = ListView_GetCheckState(lst, nv->iItem) != 0;
                        if (c != segs[nv->iItem].use) {
                            segs[nv->iItem].use = c;
                            save_list();
                            update_sub();
                            ListView_RedrawItems(lst, nv->iItem, nv->iItem);
                        }
                        if ((nv->uNewState & LVIS_SELECTED) && !(nv->uOldState & LVIS_SELECTED)) { sel = nv->iItem; InvalidateRect(hwnd, &tl, FALSE); }
                    }
                }
                if (nh->code == NM_DBLCLK) { int i = ListView_GetNextItem(lst, -1, LVNI_SELECTED); if (i >= 0) { sel = i; edit_part(); } }
                if (nh->code == NM_CUSTOMDRAW)
                    return lv_custom_draw(l, [this](int row) { return row < (int)segs.size() && !segs[row].use ? DIM : FG; });
            }
            break;
        }
        case WM_COMMAND:
            switch (LOWORD(w)) {
            case B_FIND: detect(); break;
            case B_CHAN: channels_window(hwnd, F->path); break;
            case B_SPLIT: split_all(); break;
            case B_FOLDER: { std::string d = splitPartsDir(F->path); open_path(exists(d) ? d : dirname(F->path)); break; }
            case B_EDIT: edit_part(); break;
            case B_CUTAT: cut_at_typed(); break;
            case B_MERGE: merge_next(); break;
            case B_OPEN: open_part(); break;
            }
            return 0;
        case WM_NCDESTROY: { LRESULT r = Window::proc(m, w, l); delete this; return r; }
        }
        return Window::proc(m, w, l);
    }
};
}  // namespace

// every recording cut into channels told by what they send, the parts of one channel and date glued, decoded, the
// pages written as text (vbichannels.h): <first recording>_channels
void channels_window(HWND owner, const std::string &first, bool russianMode)
{
    std::vector<std::string> recs;
    std::string p = first.empty() ? open_file(owner, russianMode ? "Russian recording to split by date / clock" : "Recording to cut into channels", {{"VBI recording", "*.vbi"}, {"All files", "*.*"}}) : first;
    if (p.empty()) return;
    recs.push_back(p);
    for (;;) {
        std::string list;
        for (auto &r : recs) list += "  " + r + "\n";
        if (ask(owner, russianMode ? "Cut Russian channels (by date / clock)" : "Cut into channels",
                (russianMode
                    ? "Russian channels mode: reads VHS teletext headers and page dates with MLSE, merges TELEINF section headers, and splits different broadcast days by date and on-air clock jumps.\n\nRecordings:\n"
                    : "The recordings are cut into channels by what each channel sends (page headers, 8/30, VPS); the parts of one "
                      "channel with one date are glued from all of them, decoded, and the pages written as text, each in its own "
                      "character set.\n\nRecordings:\n") + list + "\nAdd another recording (another capture of the same tape, another tape)?",
                MB_YESNO | MB_ICONQUESTION) != IDYES)
            break;
        std::string q = open_file(owner, "Another recording", {{"VBI recording", "*.vbi"}, {"All files", "*.*"}});
        if (q.empty()) break;
        if (std::find(recs.begin(), recs.end(), q) == recs.end()) recs.push_back(q);
    }
    std::string out = path_join(dirname(recs[0]), basename(stem_path(recs[0])) + (russianMode ? "_ru_channels" : "_channels"));
    run_task(owner, russianMode ? "Splitting Russian channels (by date / clock)" : "Cutting into channels", [recs, out, russianMode](Progress &pr) {
        ChanOptions o;
        o.gpu = true;
        o.russianMode = russianMode;
        o.cancel = &pr.cancel;
        o.log = [&](const std::string &s) {
            if (s.rfind("===", 0) == 0) pr.step(s.substr(4));
            pr.log(s);
        };
        std::string err;
        if (!chanRun(recs, out, o, err)) {
            if (pr.cancel) throw Cancelled();
            throw std::runtime_error(err);
        }
        pr.log("written to " + out);
    }, [out](bool ok) { if (ok) open_path(out); });
}

void split_window(HWND owner, const std::string &path, VbiFormat force, bool autoWrite)
{
    auto F = std::make_shared<SplitFeatures>();
    run_task(owner, "Reading " + basename(path), [F, path, force](Progress &pr) {
        pr.step("Reading the recording (each frame's VBI lines)");
        std::string err;
        if (!splitScan(path, force, *F, [&](double x) { pr.progress((long long)(x * 1000), 1000, splitTime((int64_t)(x * F->frames), F->fps)); }, &pr.cancel, err)) {
            if (pr.cancel) throw Cancelled();
            throw std::runtime_error(err);
        }
        pr.log(fmt("%lld frames, ", (long long)F->frames) + splitTime(F->frames, F->fps) + ", " + formatName(F->geom.format));
    }, [owner, F, autoWrite](bool ok) {
        if (!ok) return;
        auto *w = new SplitWin;
        w->F = F;
        // the list kept from last time, unless the parts are to be found and written at once
        std::string lp = splitListPath(F->path), err;
        if (!autoWrite && exists(lp) && splitReadList(lp, *F, w->segs, true, err) && !w->segs.empty()) {
            splitRegroup(*F, w->segs, w->P.same);
            w->listNote = basename(lp);
            (void)splitDetect(*F, w->P, &w->score);   // only the change strength for the time line
        } else {
            w->segs = splitDetect(*F, w->P, &w->score);
            w->listNote = "found automatically";
            splitWriteList(lp, *F, w->segs, err);
        }
        int width = std::min(GetSystemMetrics(SM_CXSCREEN) - 40, S(owner, 1280));
        w->create(L"TRSplit", "Split a recording \xE2\x80\x94 " + basename(F->path), WS_OVERLAPPEDWINDOW, width, S(owner, 800), owner);
        ShowWindow(w->hwnd, SW_SHOW);
        if (autoWrite) w->split_all();
    });
}
}
