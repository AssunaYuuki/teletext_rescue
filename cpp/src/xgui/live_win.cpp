// Live capture window on Linux: matches gui_capture.cpp.
// Left: raw VBI raster of the last frame with line labels and service colours.
// Right: live teletext page (rendered as on a TV), page navigation, page list.
// Header: device path, Start/Stop, Record, stats.
#ifdef __linux__
#include "draw.h"
#include "png.h"
#include "linecolour.h"
#include "linux_live.h"

namespace xg {
namespace {

constexpr char titleLive[] = "Capture card \xE2\x80\x94 live";
bool windowOpen = false;

// Convert a live line's kind string to its raster colour, same as the Windows program.
static ImU32 line_colour_live(const std::string &kind)
{
    return service_colour(kind.empty() ? "empty" : kind);
}

struct LiveWin : Win {
    LinuxLiveCapture cap;
    char device[256] = "/dev/vbi0";
    char recPath[512] = "";
    bool active = false, recording = false;
    std::string error, recError;
    LiveSnapshot snap;
    int page = 0x100, sub = kLiveReceiving;
    bool reveal = false;
    double nextRefresh = 0;
    // VBI raster texture
    Tex rastTex;
    int rastW = 0, rastH = 0;
    // teletext page texture
    Tex pageTex;
    // last rendered page+sub so we don't re-render every frame
    int64_t renderedFrames = -1;
    int renderedPage = -1, renderedSub = -2;

    ~LiveWin() override
    {
        if (recording) { std::string e; cap.decoder().record("", e); }
        cap.stop();
        windowOpen = false;
    }

    // ------------------------------------------------------------------ capture

    void do_start()
    {
        error.clear();
        if (!cap.start(device, error)) {
            if (error.empty()) error = "Could not open " + std::string(device) + ".";
            return;
        }
        active = true;
        page = 0x100; sub = kLiveReceiving; nextRefresh = 0;
        rastTex.clear(); pageTex.clear(); renderedFrames = -1;
    }

    void do_stop()
    {
        if (recording) do_stop_record();
        cap.stop();
        active = false;
        refresh();
    }

    void do_start_record()
    {
        if (!active) return;
        if (!recPath[0]) { recError = "Enter an output path first."; return; }
        recError.clear();
        std::string e;
        if (!cap.decoder().record(recPath, e)) { recError = e; return; }
        recording = true;
    }

    void do_stop_record()
    {
        std::string e;
        cap.decoder().record("", e);
        recording = false;
    }

    // ------------------------------------------------------------------ snapshot

    void refresh()
    {
        cap.decoder().snapshot(snap, page);
        // auto-select the first page if needed
        if (!snap.list.empty() && !snap.pages.count(page)) {
            page = snap.list.front().first;
            sub = kLiveReceiving;
            cap.decoder().snapshot(snap, page);
        }
        nextRefresh = ImGui::GetTime() + 0.25;
    }

    // ------------------------------------------------------------------ VBI raster

    void rebuild_raster()
    {
        if (snap.frame.empty()) return;
        int L = snap.geom.linesPerFrame, n = snap.geom.validSamples;
        if (L <= 0 || n <= 0) return;
        Image im(n, L);
        const uint8_t *base = snap.frame.data();
        for (int l = 0; l < L; l++) {
            const uint8_t *row = base + (size_t)l * snap.geom.lineBytes;
            uint32_t *dst = &im.px[(size_t)l * n];
            for (int x = 0; x < n; x++) {
                uint8_t v = row[x];
                dst[x] = (uint32_t)v << 16 | (uint32_t)v << 8 | v;
            }
        }
        rastTex.set(im.px.data(), n, L);
        rastW = n; rastH = L;
    }

    // ------------------------------------------------------------------ teletext page

    void rebuild_page()
    {
        auto it = snap.pages.find(page);
        if (it == snap.pages.end() || it->second.empty()) { pageTex.clear(); return; }
        const auto &subs = it->second;
        // choose subpage
        if (sub == kLiveReceiving) {
            auto s = subs.upper_bound(kLiveReceiving);
            if (s == subs.end()) { pageTex.clear(); return; }
            sub = s->first;
        }
        auto sit = subs.find(sub);
        if (sit == subs.end()) { pageTex.clear(); return; }
        const LivePage &pg = sit->second;
        const Charset &cs = charset_table(snap.charset.empty() ? "" : snap.charset, pg.national);
        RenderOpts o; o.reveal = reveal;
        Image im = render_teletext(pg.rows, cs, nullptr, nullptr, o);
        pageTex.set(im.px.data(), im.w, im.h);
        renderedPage = page; renderedSub = sub;
        renderedFrames = snap.frames;
    }

    // ------------------------------------------------------------------ draw

    void draw_raster(Rc r)
    {
        fillr(r, PANEL);
        if (!snap.geom.linesPerFrame) {
            text_in(r, "Start capture to see the VBI raster.", MUTED, NORM, 9, CENTER);
            return;
        }
        rebuild_raster();
        if (!rastTex.t) return;
        int L = snap.geom.linesPerFrame;
        float labW = px(60), markW = px(6), pad = px(4);
        Rc img{r.l + labW + markW + pad, r.t + px(4), r.r - px(4), r.b - px(4)};
        DL()->AddImage(rastTex.id(), ImVec2(img.l, img.t), ImVec2(img.r, img.b));
        float rh = img.h() / std::max(1, L);
        for (int l = 0; l < L; l++) {
            float y0 = img.t + l * rh, y1 = y0 + rh;
            ImU32 sc = MUTED;
            std::string lbl;
            for (auto &ls : snap.lines) {
                if (ls.index == l) {
                    sc = line_colour_live(ls.kind);
                    lbl = ls.kind.substr(0, 16);
                    break;
                }
            }
            if (sc == MUTED) sc = service_colour("empty");
            fillr({r.l + labW, y0 + 1, r.l + labW + markW, std::max(y0 + 2, y1 - 1)}, sc);
            if (rh >= px(10)) {
                int lineNo, field;
                lineOf(snap.geom, l, lineNo, field);
                text(r.l + px(4), y0 + (rh - px(11)) / 2,
                     fmt("%d f%d", lineNo, field), MUTED, NORM, 7);
            }
        }
    }

    void draw_page_right(Rc r)
    {
        // navigation header
        float nh = px(28);
        Rc nav{r.l, r.t, r.r, r.t + nh};
        // prev / page number / next
        ImGui::SetCursorScreenPos(ImVec2(nav.l, nav.t));
        if (ImGui::Button("\xE2\x97\x80")) nav_step(-1);
        ImGui::SameLine(0, px(4));
        static char pnum[8]; snprintf(pnum, sizeof pnum, "%03X", page);
        ImGui::SetNextItemWidth(px(52));
        if (ImGui::InputText("##pn", pnum, sizeof pnum, ImGuiInputTextFlags_EnterReturnsTrue)) {
            int v = (int)strtol(pnum, nullptr, 16);
            if (v >= 0x100 && v <= 0x8ff) { page = v; sub = kLiveReceiving; refresh(); }
        }
        ImGui::SameLine(0, px(4));
        if (ImGui::Button("\xE2\x96\xB6")) nav_step(1);
        ImGui::SameLine(0, px(12));
        if (ImGui::Checkbox("concealed", &reveal)) rebuild_page();
        ImGui::SameLine(0, px(12));
        if (!snap.service.empty()) { ImGui::PushStyleColor(ImGuiCol_Text, MUTED); ImGui::TextUnformatted(snap.service.c_str()); ImGui::PopStyleColor(); }

        // page image
        Rc pageArea{r.l, r.t + nh + px(2), r.r, r.b};
        // only rebuild if something changed
        if (snap.pages.count(page) && (snap.frames != renderedFrames || page != renderedPage || sub != renderedSub))
            rebuild_page();
        if (pageTex.t) {
            ImVec2 at, sz;
            ImGui::SetCursorScreenPos(ImVec2(pageArea.l, pageArea.t));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, (ImU32)IM_COL32(0,0,0,255));
            ImGui::BeginChild("##pg", ImVec2(pageArea.w(), pageArea.h()), 0, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav);
            image_fit(pageTex, ImGui::GetContentRegionAvail(), 1.0);
            ImGui::EndChild();
            ImGui::PopStyleColor();
        } else {
            fillr(pageArea, IM_COL32(0,0,0,255));
            text_in(pageArea, active ? "Waiting for page..." : (snap.list.empty() ? "No teletext received." : "Select a page."), MUTED, NORM, 9, CENTER);
        }
    }

    void nav_step(int d)
    {
        if (snap.list.empty()) return;
        int cur = page;
        for (int i = 0; i < (int)snap.list.size(); i++) {
            if (snap.list[i].first == cur) {
                int ni = (i + d + (int)snap.list.size()) % (int)snap.list.size();
                page = snap.list[ni].first;
                sub = kLiveReceiving;
                refresh();
                return;
            }
        }
        page = snap.list[0].first;
        sub = kLiveReceiving;
        refresh();
    }

    void draw_page_list(Rc r)
    {
        ImGui::SetCursorScreenPos(ImVec2(r.l, r.t));
        text(r.l, r.t, fmt("Pages received: %zu", snap.list.size()) +
             (snap.service.empty() ? "" : "   \xC2\xB7   " + snap.service), FG, BOLD, 9);
        ImGui::SetCursorScreenPos(ImVec2(r.l, r.t + px(20)));
        if (ImGui::BeginChild("##list", ImVec2(r.w(), r.h() - px(20)), 0, 0)) {
            int cols = std::max(1, (int)(r.w() / px(44)));
            int col = 0;
            for (auto &entry : snap.list) {
                if (col > 0 && col % cols == 0) col = 0;
                if (col) ImGui::SameLine(0, px(2));
                ImGui::PushID(entry.first);
                bool sel = entry.first == page;
                if (sel) ImGui::PushStyleColor(ImGuiCol_Button, (ImU32)SEL);
                if (entry.second > 1) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ACCENT);
                    if (ImGui::Button(fmt("%03X+", entry.first).c_str(), ImVec2(px(42), 0))) {
                        page = entry.first; sub = kLiveReceiving; refresh();
                    }
                    ImGui::PopStyleColor();
                } else {
                    if (ImGui::Button(fmt("%03X", entry.first).c_str(), ImVec2(px(42), 0))) {
                        page = entry.first; sub = kLiveReceiving; refresh();
                    }
                }
                if (sel) ImGui::PopStyleColor();
                ImGui::PopID();
                col++;
            }
        }
        ImGui::EndChild();
    }

    void draw() override
    {
        // detect device stop
        if (active && !cap.running()) {
            std::string e = cap.error();
            if (!e.empty() && error.empty()) error = e;
            else if (error.empty()) error = "The device stopped delivering frames.";
            cap.stop();
            active = false;
            refresh();
        }

        // ---- header row ----
        header("Capture card \xE2\x80\x94 live", "Linux raw VBI");
        ImGui::BeginDisabled(active);
        ImGui::SetNextItemWidth(px(200));
        ImGui::InputText("Device", device, sizeof device);
        ImGui::EndDisabled();
        ImGui::SameLine(0, px(8));
        if (active) {
            if (ImGui::Button("Stop")) do_stop();
        } else {
            if (accent_button("Start")) do_start();
        }
        ImGui::SameLine(0, px(16));
        if (active) {
            ImGui::BeginDisabled(recording);
            ImGui::SetNextItemWidth(px(200));
            ImGui::InputTextWithHint("##rec", "recording.vbi (output path)", recPath, sizeof recPath);
            ImGui::SameLine(0, px(4));
            if (!recording) {
                if (ImGui::Button("Record")) do_start_record();
            } else {
                if (ImGui::Button("Stop recording")) do_stop_record();
            }
            ImGui::EndDisabled();
        }
        if (!error.empty()) { ImGui::SameLine(0, px(12)); wrapped(ACCENT, error); }
        if (!recError.empty()) { ImGui::SameLine(0, px(12)); wrapped(ACCENT, recError); }

        // ---- stats row ----
        if (active || snap.frames > 0) {
            ImGui::PushStyleColor(ImGuiCol_Text, MUTED);
            int L = snap.geom.linesPerFrame;
            double rate = snap.geom.pal ? 25.0 : 30.0;
            ImGui::Text("%s   %lld frames   %lld dropped   %zu packets (%.1f/s)   %zu pages   %d VBI lines %.0f MHz %.0f samples",
                active ? "capturing" : "stopped",
                (long long)snap.frames, (long long)snap.dropped,
                snap.packets, snap.packetsPerSecond,
                snap.list.size(),
                L, snap.geom.lineSamples * snap.geom.lineRate / 1e6,
                (double)snap.geom.samplesPerLine);
            if (snap.hasClock) {
                ImGui::SameLine(0, px(10));
                char clk[20];
                snprintf(clk, sizeof clk, "%02X:%02X:%02X",
                         snap.clock[6], snap.clock[7] < 60 ? snap.clock[7] : 0, 0);
                ImGui::TextUnformatted(clk);
            }
            ImGui::PopStyleColor();
        }

        // ---- refresh ----
        if ((active || recording) && ImGui::GetTime() >= nextRefresh) refresh();

        // ---- main panes ----
        ImVec2 avail = ImGui::GetContentRegionAvail();
        float lw = avail.x * 0.42f;      // raster pane width
        float listH = px(120);            // page list height at the bottom
        float pageH = avail.y - listH;    // right pane: page image occupies the rest

        // left: VBI raster
        ImGui::SetCursorScreenPos(ImGui::GetCursorScreenPos());
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        Rc rast{p0.x, p0.y, p0.x + lw, p0.y + avail.y};
        draw_raster(rast);

        // right column
        ImGui::SetCursorScreenPos(ImVec2(p0.x + lw + px(6), p0.y));
        ImGui::BeginChild("##right", ImVec2(avail.x - lw - px(6), avail.y), 0, ImGuiWindowFlags_NoScrollbar);
        ImVec2 rp0 = ImGui::GetCursorScreenPos();
        Rc pagePane{rp0.x, rp0.y, rp0.x + ImGui::GetContentRegionAvail().x, rp0.y + pageH - px(6)};
        draw_page_right(pagePane);
        Rc listPane{rp0.x, rp0.y + pageH, rp0.x + ImGui::GetContentRegionAvail().x, rp0.y + (float)avail.y};
        draw_page_list(listPane);
        ImGui::EndChild();
    }
};

} // namespace

void live_vbi_window()
{
    if (windowOpen) { ImGui::SetWindowFocus(titleLive); return; }
    auto w = std::make_unique<LiveWin>();
    w->title = titleLive;
    w->size = ImVec2(px(1280), px(820));
    windowOpen = true;
    add_window(std::move(w));
}

} // namespace xg
#endif
