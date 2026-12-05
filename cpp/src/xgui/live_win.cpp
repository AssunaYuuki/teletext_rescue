// Live capture is a Linux raw VBI device feature, not a recording-file viewer.
#ifdef __linux__
#include "xgui.h"
#include "linux_live.h"
#include "live.h"

namespace xg {
namespace {
constexpr char titleLive[] = "Live VBI capture";
bool windowOpen = false;

struct LiveWin : Win {
    LinuxLiveCapture capture;
    char device[256] = "/dev/vbi0";
    bool active = false, haveSession = false;
    std::string error, pageText;
    LiveSnapshot snap;
    int page = 0x100, sub = kLiveReceiving;
    double nextRefresh = 0;

    ~LiveWin() override { capture.stop(); windowOpen = false; }

    void updateText()
    {
        pageText.clear();
        auto p = snap.pages.find(page);
        if (p == snap.pages.end() || p->second.empty()) return;
        const auto &subs = p->second;
        auto s = subs.find(sub);
        if (s == subs.end() || sub == kLiveReceiving) {
            // Prefer a complete subpage; use the incoming rows until one is available.
            s = subs.upper_bound(kLiveReceiving);
            if (s == subs.end()) s = subs.begin();
            sub = s->first;
        }
        const LivePage &pg = s->second;
        const Charset &cs = charset_table(snap.charset.empty() ? "latin" : snap.charset, pg.national);
        const Charset *alternate = snap.charset.rfind("cyr", 0) == 0 ? &charset_table("latin", 0) : nullptr;
        auto rows = row_texts(pg.rows, cs, alternate, nullptr);
        for (int r = 0; r <= 24; ++r) {
            if (r) pageText += '\n';
            auto it = rows.find(r);
            if (it != rows.end()) pageText += it->second;
        }
    }

    void refresh()
    {
        capture.decoder().snapshot(snap, page);
        if (!snap.list.empty() && !snap.pages.count(page)) {
            page = snap.list.front().first;
            sub = kLiveReceiving;
            capture.decoder().snapshot(snap, page);
        }
        updateText();
        nextRefresh = ImGui::GetTime() + 0.25;
    }

    void pages()
    {
        if (snap.list.empty()) {
            wrapped(MUTED, active ? "Waiting for a teletext page..." : "No teletext pages received.");
            return;
        }
        int chosen = page;
        ImGui::SetNextItemWidth(110);
        if (ImGui::BeginCombo("Page", fmt("%03X", page).c_str())) {
            for (const auto &entry : snap.list) {
                if (ImGui::Selectable(fmt("%03X", entry.first).c_str(), entry.first == page)) chosen = entry.first;
                if (entry.first == page) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        if (chosen != page) { page = chosen; sub = kLiveReceiving; refresh(); }
        auto p = snap.pages.find(page);
        if (p == snap.pages.end()) return;
        const auto &subs = p->second;
        auto label = [](const LivePage &pg, int index) {
            if (pg.counter) return fmt("%d/%d", pg.counter, pg.of);
            if (pg.sub) return fmt("%04X", pg.sub);
            return fmt("Version %d", index);
        };
        // The receiving copy is transient. Only offer it when there is no complete copy.
        if (sub == kLiveReceiving) { ImGui::SameLine(); ImGui::TextDisabled("Receiving..."); }
        else if (subs.size() - subs.count(kLiveReceiving) > 1) {
            ImGui::SameLine(); ImGui::SetNextItemWidth(140);
            auto first = subs.upper_bound(kLiveReceiving), cur = subs.find(sub);
            if (ImGui::BeginCombo("Subpage", label(cur->second, 1 + (int)std::distance(first, cur)).c_str())) {
                int index = 0;
                for (auto s = first; s != subs.end(); ++s) {
                    ImGui::PushID(s->first);
                    if (ImGui::Selectable(label(s->second, ++index).c_str(), s == cur)) { sub = s->first; updateText(); }
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
        }
        text_box("##livePage", pageText);
    }

    void draw() override
    {
        if (active && !capture.running()) {
            error = capture.error();
            if (error.empty()) error = "The device stopped delivering frames.";
            capture.stop();
            active = false;
            refresh();
        }
        header("Live VBI capture", "Linux raw VBI device");
        ImGui::BeginDisabled(active);
        ImGui::SetNextItemWidth(220);
        ImGui::InputText("Device", device, sizeof device);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (active) {
            if (ImGui::Button("Stop capture")) { capture.stop(); active = false; refresh(); }
        } else {
            ImGui::BeginDisabled(!device[0]);
            if (accent_button("Start capture")) {
                error.clear();
                if (capture.start(device, error)) {
                    active = haveSession = true;
                    page = 0x100; sub = kLiveReceiving; nextRefresh = 0;
                } else {
                    if (error.empty()) error = capture.error();
                    if (error.empty()) error = "Could not start capture.";
                    capture.stop();
                    haveSession = false;
                }
            }
            ImGui::EndDisabled();
        }
        if (!error.empty()) wrapped(ACCENT, error);
        if (!haveSession) { wrapped(MUTED, "Choose a raw /dev/vbiN device and start capture."); return; }
        if (active && ImGui::GetTime() >= nextRefresh) refresh();
        ImGui::Text("%s | Frames: %lld | Dropped: %lld", active ? "Capturing" : "Stopped", (long long)snap.frames, (long long)snap.dropped);
        ImGui::Text("Packets: %zu (%.1f/s) | Bad packets: %zu | Pages: %zu", snap.packets, snap.packetsPerSecond, snap.badPackets, snap.list.size());
        if (!snap.service.empty()) ImGui::Text("Service: %s", snap.service.c_str());
        if (ImGui::BeginTabBar("##liveViews")) {
            if (ImGui::BeginTabItem("Teletext pages")) { pages(); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Captions (CC1)")) {
                if (snap.captions.empty()) wrapped(MUTED, "No captions received.");
                else text_box("##liveCaptions", snap.captions);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
};
}

void live_vbi_window()
{
    if (windowOpen) { ImGui::SetWindowFocus(titleLive); return; }
    auto w = std::make_unique<LiveWin>();
    w->title = titleLive;
    windowOpen = true;
    add_window(std::move(w));
}
}
#endif
