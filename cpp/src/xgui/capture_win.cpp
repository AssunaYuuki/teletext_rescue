// Live VBI capture window for SDL3 / Dear ImGui (Linux V4L2/DVB, macOS file replay, Windows DirectShow).
#include "draw.h"
#include "capture.h"
#include "live.h"
#include "png.h"
#include "teletext.h"
#include <algorithm>
#include <cstdio>

namespace xg {
namespace {

struct LiveCaptureWin : Win {
    Capture cap;
    LiveDecoder dec;
    LiveSnapshot snap;
    Tex pageTex;

    std::vector<CaptureDeviceInfo> devs;
    int devIdx = 0;
    std::vector<std::string> inputs;
    int inpIdx = 0;
    long curStd = 0;
    int chanNum = 21;
    std::string statusMsg;

    int curPage = 0x100;
    bool pickFirstPage = false;
    int curSub = 0;
    bool reveal = false;
    bool readAll = false;
    double lastSnapAt = 0;
    double flashAt = 0;
    bool flashOn = true;

    LiveCaptureWin()
    {
        title = "Live VBI Capture##livecap";
        size = ImVec2(1100, 720);
        refreshDevices();
    }

    ~LiveCaptureWin() override
    {
        stopCapture();
    }

    void refreshDevices()
    {
        devs = captureDevices();
        if (devIdx >= (int)devs.size()) devIdx = 0;
    }

    void stopCapture()
    {
        if (cap.running()) cap.stop();
        dec.stopWorker();
        std::string e;
        if (dec.recording()) dec.record("", e);
        cap.close();
    }

    void startDevice(int idx)
    {
        stopCapture();
        std::string err;
        if (!cap.open(idx, err)) {
            statusMsg = "Open error: " + err;
            return;
        }
        inputs = cap.inputs();
        inpIdx = std::max(0, cap.input());
        curStd = cap.standard();
        chanNum = (int)cap.channel();
        startStream();
    }

    void startFile(const std::string &path)
    {
        stopCapture();
        std::string err;
        if (!cap.openFile(path, err)) {
            statusMsg = "Open file error: " + err;
            return;
        }
        inputs.clear();
        startStream(path);
    }

    void startStream(const std::string& path = {})
    {
        dec.enableLab(); dec.reset(cap.geom());
        if (cap.isT42()) dec.indexIdent(path);
        dec.setReadAll(readAll);
        cap.onPackets = [this](const uint8_t* p, size_t n, bool end) { dec.feedT42(p, n, end); };
        const int fbytes = cap.geom().frameBytes();
        cap.onFrame = [this, fbytes](const uint8_t *frame) {
            dec.push(frame, fbytes);
        };
        std::string err;
        if (!cap.run(err)) {
            statusMsg = "Start error: " + err;
            cap.close();
            return;
        }
        pickFirstPage = cap.isFile();
        statusMsg = cap.vbiInfo();
    }

    void renderCurrentPage()
    {
        auto pit = snap.pages.find(curPage);
        if (pit == snap.pages.end() || pit->second.empty()) {
            if (!snap.list.empty()) {
                curPage = snap.list[0].first;
                pit = snap.pages.find(curPage);
            }
        }
        if (pit == snap.pages.end() || pit->second.empty()) return;
        std::vector<int> subs;
        for (const auto &kv : pit->second) subs.push_back(kv.first);
        if (std::find(subs.begin(), subs.end(), curSub) == subs.end()) curSub = subs.front();
        const LivePage &lp = pit->second.at(curSub);

        Rows rows = lp.rows;
        if (snap.hasHeader && !rows.count(0)) rows[0] = snap.header;
        if (snap.hasClock && rows.count(0)) for (int k = 0; k < 8; ++k)
            if (snap.clock[k] >= 0x20) rows[0][32+k] = snap.clock[k];
        std::string cs = snap.charset.empty() ? "latin" : snap.charset;
        const Charset &t = charset_table(cs, lp.national);
        const Charset *t2 = (cs.rfind("cyr", 0) == 0 || cs == "greek" || cs == "hebrew" || cs == "arabic")
                                ? &charset_table("latin", 0)
                                : nullptr;
        RenderOpts ro;
        ro.reveal = reveal;
        ro.flash_on = flashOn;
        Image im = render_teletext(rows, t, t2, nullptr, ro);
        pageTex.set(im.px.data(), im.w, im.h);
    }

    void draw() override
    {
        double now = ImGui::GetTime();
        if (now - flashAt > 0.5) { flashAt = now; flashOn = !flashOn; }
        if (cap.running() && now - lastSnapAt > 0.12) {
            lastSnapAt = now;
            dec.snapshot(snap, pickFirstPage ? -1 : curPage, true);
            if (pickFirstPage && snap.firstReadable) { curPage = snap.firstReadable; pickFirstPage = false; }
            renderCurrentPage();
        }

        header("Live VBI Capture", cap.running() ? cap.vbiInfo() : "Linux V4L2 / DirectShow live tuner & .vbi replay");

        // Top toolbar
        ImGui::SetNextItemWidth(px(280));
        std::string devPreview = devs.empty() ? "(no VBI capture devices found)" : devs[devIdx].name;
        if (ImGui::BeginCombo("##dev", devPreview.c_str())) {
            for (int i = 0; i < (int)devs.size(); i++) {
                if (ImGui::Selectable(devs[i].name.c_str(), i == devIdx)) devIdx = i;
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Refresh")) refreshDevices();
        ImGui::SameLine();
        if (!cap.running()) {
            if (accent_button("Start", ImVec2(px(80), 0)) && !devs.empty()) startDevice(devIdx);
        } else {
            if (ImGui::Button("Stop", ImVec2(px(80), 0))) stopCapture();
        }
        ImGui::SameLine();
        if (ImGui::Button("Test file\xE2\x80\xA6")) {
            open_file_dialog("Live VBI or T42 playback", "vbi;t42", [this](std::string p) {
                if (!p.empty()) startFile(p);
            });
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("Weak signal (all lines)", &readAll)) dec.setReadAll(readAll);
        ImGui::SameLine();
        ImGui::Checkbox("Reveal", &reveal);

        // Input / Standard / Channel controls when hardware device is open
        if (cap.isOpen() && !cap.isFile()) {
            if (!inputs.empty()) {
                ImGui::SetNextItemWidth(px(140));
                if (ImGui::BeginCombo("Input", inputs[std::min(inpIdx, (int)inputs.size() - 1)].c_str())) {
                    for (int i = 0; i < (int)inputs.size(); i++) {
                        if (ImGui::Selectable(inputs[i].c_str(), i == inpIdx)) {
                            inpIdx = i;
                            cap.setInput(i);
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::SameLine();
            }
            const auto &stds = captureStandards();
            std::string stdName = "PAL B";
            for (const auto &s : stds) if (s.bit == curStd) stdName = s.name;
            ImGui::SetNextItemWidth(px(120));
            if (ImGui::BeginCombo("Standard", stdName.c_str())) {
                for (const auto &s : stds) {
                    if (!(cap.standards() & s.bit)) continue;
                    if (ImGui::Selectable(s.name, s.bit == curStd)) {
                        curStd = s.bit;
                        cap.setStandard(curStd);
                    }
                }
                ImGui::EndCombo();
            }
            if (cap.hasTuner()) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(px(80));
                if (ImGui::InputInt("Ch", &chanNum)) {
                    chanNum = std::max(1, std::min(125, chanNum));
                    cap.setChannel(chanNum);
                }
            }
            ImGui::SameLine();
            if (!dec.recording()) {
                if (ImGui::Button("Record .vbi\xE2\x80\xA6")) {
                    open_folder_dialog("Folder to save live recording", "", [this](std::string dir) {
                        if (dir.empty()) return;
                        std::string p = path_join(dir, "live_capture.vbi"), err;
                        if (!dec.record(p, err, true)) statusMsg = "Record error: " + err;
                        else statusMsg = "Recording to " + p;
                    });
                }
            } else {
                if (accent_button(fmt("Stop Rec (%lld f)", (long long)dec.recordedFrames()).c_str())) {
                    std::string e;
                    dec.record("", e);
                    statusMsg = "Recording saved.";
                }
            }
        }

        if (!statusMsg.empty()) wrapped(MUTED, statusMsg);

        // Channel switcher bar
        if (snap.channels.size() > 1) {
            for (size_t i = 0; i < snap.channels.size(); i++) {
                if (i) ImGui::SameLine();
                const auto &ch = snap.channels[i];
                std::string lbl = (ch.onAir ? "\xE2\x97\x8F " : "") + ch.name + fmt(" (%d)", ch.pages);
                bool sel = ch.key == snap.viewing;
                if (sel ? accent_button(lbl.c_str()) : ImGui::Button(lbl.c_str())) dec.viewChannel(ch.key);
            }
        }

        // Status line: frames, packets/s, VPS, WSS, CC
        std::string info = fmt("Frames: %lld  \xC2\xB7  Packets: %zu (%.0f/s)  \xC2\xB7  Pages: %zu",
                               (long long)snap.frames, snap.packets, snap.packetsPerSecond, snap.list.size());
        if (!snap.service.empty()) info += "  \xC2\xB7  8/30: " + snap.service;
        if (!snap.vps.empty()) info += "  \xC2\xB7  VPS: " + snap.vps;
        if (!snap.wss.empty()) info += "  \xC2\xB7  WSS: " + snap.wss;
        wrapped(ACCENT2, info);

        // Split view: left = live teletext screen, right = page list & VBI line status
        float availW = ImGui::GetContentRegionAvail().x;
        float availH = ImGui::GetContentRegionAvail().y;
        float leftW = std::max(px(360), availW * 0.62f);

        ImGui::BeginChild("##live_screen", ImVec2(leftW, availH), false);
        if (pageTex.t) {
            image_fit(pageTex, ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetContentRegionAvail().y - px(28)), 1.0);
        } else {
            wrapped(MUTED, cap.running() ? "Waiting for teletext pages\xE2\x80\xA6" : "Select a V4L2 / DirectShow device or open a .vbi or .t42 file.");
        }
        if (!snap.captions.empty()) wrapped(FG, "CC: " + snap.captions);
        ImGui::EndChild();

        ImGui::SameLine();

        ImGui::BeginChild("##live_right", ImVec2(0, availH), true);
        if (ImGui::BeginTabBar("##livetabs")) {
            if (ImGui::BeginTabItem("Pages")) {
                for (const auto &kv : snap.list) {
                    std::string lbl = kv.first >= kLiveUnnumbered
                                          ? fmt("#%d", kv.first - kLiveUnnumbered + 1)
                                          : fmt("%03X (%d)", kv.first, kv.second);
                    if (ImGui::Selectable(lbl.c_str(), kv.first == curPage)) {
                        pickFirstPage = false;
                        curPage = kv.first;
                        curSub = 0;
                        dec.snapshot(snap, curPage, true);
                        renderCurrentPage();
                    }
                }
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("VBI Lines")) {
                for (const auto &ln : snap.lines) {
                    std::string row = fmt("L%3d F%d  %-16s  %.0f%%  (%d pk)",
                                          ln.lineNo, ln.field, ln.kind.c_str(), ln.good * 100.0, ln.packets);
                    if (!ln.vitc.empty()) row += "  VITC " + ln.vitc;
                    ImGui::TextUnformatted(row.c_str());
                }
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        ImGui::EndChild();
    }
};

} // namespace

void capture_window()
{
    add_window(std::make_unique<LiveCaptureWin>());
}

} // namespace xg
