// Live capture window on Linux — mirrors gui_capture.cpp.
// Left:  video picture, then VBI raster with line labels and service colours.
// Right: live teletext page (rendered as on a TV), page navigation, page list, captions.
// Header: device path, Start/Stop, Record, Save pages, Decode, Lines..., Services, stats.
#ifdef __linux__
#include "draw.h"
#include "png.h"
#include "linecolour.h"
#include "linux_live.h"
#include "decoder.h"
#include "export.h"
#include "rescache.h"

#include <linux/videodev2.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <poll.h>
#include <filesystem>
#include <ctime>

namespace xg {
namespace {

constexpr char titleLive[] = "Capture card \xe2\x80\x94 live";
bool windowOpen = false;

// ------------------------------------------------------------------ V4L2 video reader
// Reads one YUYV frame from a V4L2 video capture node using read() and converts it to RGB.
struct VideoReader {
    int fd = -1;
    int w = 0, h = 0;
    std::thread thr;
    std::mutex mu;
    std::vector<uint32_t> frame;  // 0xRRGGBB, under mu
    bool dirty = false;
    std::atomic<bool> run{false};

    bool open(const std::string &path, std::string &err)
    {
        int f = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (f < 0) { err = path + ": " + strerror(errno); return false; }
        v4l2_capability cap{};
        if (ioctl(f, VIDIOC_QUERYCAP, &cap) < 0) { close(f); err = path + ": not a V4L2 device"; return false; }
        uint32_t caps = cap.capabilities & V4L2_CAP_DEVICE_CAPS ? cap.device_caps : cap.capabilities;
        if (!(caps & V4L2_CAP_VIDEO_CAPTURE) || !(caps & V4L2_CAP_READWRITE))
            { close(f); err = path + ": not a readable video capture device"; return false; }
        v4l2_format fmt{}; fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (ioctl(f, VIDIOC_G_FMT, &fmt) < 0) { close(f); err = path + ": cannot get format"; return false; }
        if (fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV)
            { close(f); err = path + ": video device does not deliver YUYV; switch it in tvtime or v4l2-ctl first"; return false; }
        fd = f; w = fmt.fmt.pix.width; h = fmt.fmt.pix.height; run = true;
        thr = std::thread([this] { worker(); });
        return true;
    }
    void stop()
    {
        run = false;
        if (thr.joinable()) thr.join();
        if (fd >= 0) { close(fd); fd = -1; }
        w = h = 0;
    }
    ~VideoReader() { stop(); }

    void worker()
    {
        std::vector<uint8_t> buf((size_t)w * h * 2);
        pollfd p{fd, POLLIN, 0};
        while (run) {
            if (poll(&p, 1, 100) <= 0) continue;
            if (p.revents & (POLLHUP | POLLNVAL)) break;
            ssize_t n = read(fd, buf.data(), buf.size());
            if (n != (ssize_t)buf.size()) continue;
            std::vector<uint32_t> rgb((size_t)w * h);
            const uint8_t *s = buf.data();
            uint32_t *d = rgb.data();
            auto clamp = [](int v) -> uint8_t { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; };
            for (int i = 0; i < w * h; i += 2, s += 4) {
                int y0 = s[0]-16, u = s[1]-128, y1 = s[2]-16, v = s[3]-128;
                auto px = [&](int y) -> uint32_t {
                    int r = clamp((298*y + 409*v + 128) >> 8);
                    int g = clamp((298*y - 100*u - 208*v + 128) >> 8);
                    int b = clamp((298*y + 516*u + 128) >> 8);
                    return (uint32_t)r << 16 | (uint32_t)g << 8 | b;
                };
                d[i] = px(y0); if (i+1 < w*h) d[i+1] = px(y1);
            }
            std::lock_guard lk(mu);
            frame = std::move(rgb);
            dirty = true;
        }
    }
    // call from the render thread: returns true when a new frame is available
    bool poll_frame(uint32_t **px, int *W, int *H)
    {
        std::lock_guard lk(mu);
        if (!dirty || frame.empty()) return false;
        dirty = false;
        *px = frame.data(); *W = w; *H = h;
        return true;
    }
};

// ------------------------------------------------------------------ TV standards

struct StdEntry { const char *name; v4l2_std_id id; };
static const StdEntry kStandards[] = {
    {"PAL-B/G",    V4L2_STD_PAL_BG},
    {"PAL-D/K",    V4L2_STD_PAL_DK},
    {"PAL-I",      V4L2_STD_PAL_I},
    {"PAL-M",      V4L2_STD_PAL_M},
    {"PAL-N",      V4L2_STD_PAL_N},
    {"SECAM-B/G",  V4L2_STD_SECAM_B | V4L2_STD_SECAM_G},
    {"SECAM-D/K",  V4L2_STD_SECAM_DK},
    {"SECAM-L",    V4L2_STD_SECAM_L},
    {"SECAM-Lc",   V4L2_STD_SECAM_LC},
    {"NTSC-M",     V4L2_STD_NTSC_M},
    {"NTSC-M-JP",  V4L2_STD_NTSC_M_JP},
};
static constexpr int kNumStds = (int)(sizeof kStandards / sizeof kStandards[0]);

// Apply std to /dev/videoN companion of a /dev/vbiN path
static bool apply_std(const std::string &vbiPath, v4l2_std_id std_id, std::string &err)
{
    std::string vd = vbiPath;
    size_t p = vd.rfind("vbi");
    if (p == std::string::npos) { err = "not a /dev/vbiN path"; return false; }
    vd = vd.substr(0, p) + "video" + vd.substr(p + 3);
    int fd = ::open(vd.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) { err = vd + ": " + strerror(errno); return false; }
    int rc = ioctl(fd, VIDIOC_S_STD, &std_id);
    ::close(fd);
    if (rc < 0) { err = vd + " VIDIOC_S_STD: " + strerror(errno); return false; }
    return true;
}

// ------------------------------------------------------------------ Live window

struct LiveWin : Win {
    LinuxLiveCapture cap;
    VideoReader vid;
    char device[256] = "/dev/vbi0";
    char recPath[512] = "";
    bool active = false, recording = false, saving = false;
    std::string error, recError, statusMsg;
    std::string saveDir;
    std::string lastRecording;
    LiveSnapshot snap;
    int page = 0x100, sub = kLiveReceiving;
    bool reveal = false;
    double nextRefresh = 0;
    // VBI raster texture
    Tex rastTex;
    // video texture
    Tex vidTex;
    // teletext page texture
    Tex pageTex;
    int64_t renderedFrames = -1;
    int renderedPage = -1, renderedSub = -2;
    // line force context menu
    int ctxLine = -1;
    // TV standard
    int stdSel = 0;  // index into kStandards[]
    // character set override (empty = auto from snap.charset)
    int csSel = 0;   // index into CHARSET_NAMES (0 = auto)

    ~LiveWin() override
    {
        if (recording) { std::string e; cap.decoder().record("", e); }
        cap.stop(); vid.stop();
        windowOpen = false;
    }

    // ------------------------------------------------------------------ capture control

    void do_start()
    {
        error.clear();
        if (!cap.start(device, error)) {
            if (error.empty()) error = "Could not open " + std::string(device) + ".";
            return;
        }
        // try to open the companion video node (/dev/videoN for /dev/vbiN)
        std::string vidDev = device;
        {
            size_t p = vidDev.rfind("vbi");
            if (p != std::string::npos) {
                std::string vd = vidDev.substr(0, p) + "video" + vidDev.substr(p + 3);
                std::string verr;
                if (!vid.open(vd, verr)) vid.stop(); // non-fatal
            }
        }
        active = true; recording = false;
        page = 0x100; sub = kLiveReceiving; nextRefresh = 0;
        rastTex.clear(); pageTex.clear(); vidTex.clear(); renderedFrames = -1;
        statusMsg.clear(); lastRecording.clear();
    }

    void do_stop()
    {
        if (recording) do_stop_record();
        cap.stop(); vid.stop();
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
        recording = true; lastRecording = recPath;
    }

    void do_stop_record()
    {
        std::string e; cap.decoder().record("", e);
        recording = false;
    }

    // ------------------------------------------------------------------ V4L2 control helpers
    // Write an integer V4L2 control to the companion /dev/videoN device.
    bool v4l2_set(uint32_t ctrl_id, int32_t value, std::string &err)
    {
        std::string vd = device;
        size_t p = vd.rfind("vbi");
        if (p != std::string::npos) vd = vd.substr(0, p) + "video" + vd.substr(p + 3);
        int fd = ::open(vd.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) { err = vd + ": " + strerror(errno); return false; }
        v4l2_control c{}; c.id = ctrl_id; c.value = value;
        bool ok = ioctl(fd, VIDIOC_S_CTRL, &c) == 0;
        if (!ok) err = vd + " ctrl " + std::to_string(ctrl_id) + ": " + strerror(errno);
        ::close(fd);
        return ok;
    }

    int syncSel = 0;   // 0=Normal, 1=Fast, 2=Free running  (line_tracking V4L2 control)
    bool muted = false;

    void do_set_sync(int sel)
    {
        syncSel = sel;
        std::string err;
        if (!v4l2_set(0x00981964 /*line_tracking*/, sel, err)) statusMsg = err;
        else {
            static const char *names[] = {"Normal tracking", "Fast tracking", "Free running"};
            statusMsg = std::string("line sync: ") + names[std::max(0, std::min(2, sel))];
        }
    }

    void do_set_mute(bool m)
    {
        muted = m;
        std::string err;
        v4l2_set(V4L2_CID_AUDIO_MUTE, m ? 1 : 0, err);
        if (!err.empty()) statusMsg = err;
    }

    void do_set_volume(int v)
    {
        std::string err;
        v4l2_set(V4L2_CID_AUDIO_VOLUME, v, err);
        if (!err.empty()) statusMsg = err;
    }

    void do_services()
    {
        if (lastRecording.empty()) { statusMsg = "record first to open service windows"; return; }
        std::string path = lastRecording;
        auto res = std::make_shared<DecodeResult>();
        run_task("Opening " + basename(path), [path, res](Task &t) {
            std::string err;
            if (!loadResults(path, *res, err)) {
                DecodeOptions opt; opt.gpu = false; opt.cancel = &t.cancel;
                opt.progress = [&](double, const std::string &s){ std::lock_guard lk(t.mu); t.step = s; };
                decodeFile(path, opt, *res, err);
            }
        }, [res](bool ok) { if (ok) open_results(res); });
    }

    void do_save_pages()
    {
        if (saving) return;
        std::vector<uint8_t> pk = cap.decoder().sessionPackets();
        if (pk.empty()) { statusMsg = "nothing to save yet: no teletext received"; return; }
        // choose output folder
        bool fresh = saveDir.empty();
        auto go = [this, pk](const std::string &dir) {
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            std::string t42 = (std::filesystem::path(dir) / "live.t42").string();
            FILE *f = fopen(t42.c_str(), "wb");
            if (!f) { statusMsg = "cannot write " + t42; return; }
            fwrite(pk.data(), 1, pk.size(), f);
            fclose(f);
            saving = true;
            statusMsg = fmt("saving %zu packets \xe2\x86\x92 %s\xe2\x80\xa6", pk.size() / 42, dir.c_str());
            std::string out = dir;
            run_task("Save pages", [t42, out](Task &t) {
                DecodeOptions opt; opt.gpu = true;
                DecodeResult r; std::string err;
                if (!decodeFile(t42, opt, r, err)) throw std::runtime_error(err);
                Progress pr;
                pr.on_step = [&](const std::string &s) { std::lock_guard lk(t.mu); t.step = s; };
                exportResult(r, out, pr);
            }, [this, out](bool ok) {
                saving = false;
                if (ok) {
                    statusMsg = "saved \xe2\x86\x92 " + out;
                    open_path(out);
                } else {
                    statusMsg = "saving failed";
                }
            });
        };
        if (fresh) {
            time_t now = time(nullptr);
            char ts[32]; strftime(ts, sizeof ts, "live_%Y-%m-%d_%H%M%S", localtime(&now));
            std::string start = saveDir.empty() ? std::filesystem::current_path().string() : saveDir;
            open_folder_dialog("Save pages: choose the base folder", start, [this, go, ts](std::string d) {
                if (d.empty()) return;
                saveDir = (std::filesystem::path(d) / ts).string();
                go(saveDir);
            });
        } else {
            go(saveDir);
        }
    }

    void do_decode_recording()
    {
        if (lastRecording.empty()) return;
        std::string path = lastRecording;
        do_stop();
        // use the shared decode pathway from main.cpp via open_recording_hook if available, else run directly
        auto res = std::make_shared<DecodeResult>();
        run_task("Decode " + basename(path), [path, res](Task &t) {
            DecodeOptions opt; opt.gpu = true; opt.cancel = &t.cancel;
            opt.progress = [&](double, const std::string &s) { std::lock_guard lk(t.mu); t.step = s; };
            opt.log = [&](const std::string &s) { std::lock_guard lk(t.mu); t.log.push_back(s); };
            opt.count = [&](int64_t a, int64_t b) { std::lock_guard lk(t.mu); t.done = a; t.all = b; };
            std::string err;
            if (!decodeFile(path, opt, *res, err)) {
                if (t.cancel) throw Cancelled();
                throw std::runtime_error(err);
            }
        }, [res](bool ok) { if (ok) open_results(res); });
    }

    void do_lines()
    {
        // Build a minimal ResultPtr from the live snapshot so lines_window can open.
        // If there is a recording open it properly; otherwise show just the current frame's raw lines.
        if (!lastRecording.empty()) {
            auto res = std::make_shared<DecodeResult>();
            std::string path = lastRecording;
            run_task("Opening recording", [path, res](Task &t) {
                std::string err;
                if (!loadResults(path, *res, err)) {
                    DecodeOptions opt; opt.gpu = false; opt.cancel = &t.cancel;
                    decodeFile(path, opt, *res, err);
                }
            }, [res](bool ok) { if (ok) lines_window(res); });
        } else {
            statusMsg = "record first to view the VBI lines in the lines window";
        }
    }

    // ------------------------------------------------------------------ snapshot

    void refresh()
    {
        cap.decoder().snapshot(snap, page);
        if (!snap.list.empty() && !snap.pages.count(page)) {
            page = snap.list.front().first; sub = kLiveReceiving;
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
            for (int x = 0; x < n; x++) { uint8_t v = row[x]; dst[x] = (uint32_t)v<<16|(uint32_t)v<<8|v; }
        }
        rastTex.set(im.px.data(), n, L);
    }

    // ------------------------------------------------------------------ teletext page

    void rebuild_page()
    {
        pageTex.clear();
        auto it = snap.pages.find(page);
        if (it == snap.pages.end() || it->second.empty()) return;
        const auto &subs = it->second;
        if (sub == kLiveReceiving) {
            auto s = subs.upper_bound(kLiveReceiving);
            if (s == subs.end()) return;
            sub = s->first;
        }
        auto sit = subs.find(sub);
        if (sit == subs.end()) return;
        const LivePage &pg = sit->second;
        const Charset &cs = charset_table(
            csSel > 0 ? CHARSET_NAMES[csSel-1].first :
            (snap.charset.empty() ? "" : snap.charset), pg.national);
        RenderOpts o; o.reveal = reveal;
        Image im = render_teletext(pg.rows, cs, nullptr, nullptr, o);
        pageTex.set(im.px.data(), im.w, im.h);
        renderedPage = page; renderedSub = sub; renderedFrames = snap.frames;
    }

    // ------------------------------------------------------------------ draw helpers

    void draw_video_panel(Rc r)
    {
        // update texture from new frame
        uint32_t *px; int W, H;
        if (vid.poll_frame(&px, &W, &H))
            vidTex.set(px, W, H);
        fillr(r, IM_COL32(0,0,0,255));
        if (vidTex.t) {
            ImVec2 at, sz;
            ImGui::SetCursorScreenPos(ImVec2(r.l, r.t));
            ImGui::BeginChild("##vid", ImVec2(r.w(), r.h()), 0, ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoNav);
            image_fit(vidTex, ImGui::GetContentRegionAvail(), (double)vid.w / vid.h * (720.0/576));
            ImGui::EndChild();
        } else {
            text_in(r, active ? "Video: connect /dev/videoN" : "Start capture", DIM, NORM, 8, CENTER);
        }
    }

    void draw_raster(Rc r)
    {
        fillr(r, PANEL);
        if (!snap.geom.linesPerFrame) return;
        rebuild_raster();
        if (!rastTex.t) return;
        int L = snap.geom.linesPerFrame;
        float labW = px(60), markW = px(6), pad = px(4);
        Rc img{r.l + labW + markW + pad, r.t + px(4), r.r - px(4), r.b - px(4)};
        DL()->AddImage(rastTex.id(), ImVec2(img.l, img.t), ImVec2(img.r, img.b));
        float rh = img.h() / std::max(1, L);
        bool hov = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        ImVec2 m = ImGui::GetMousePos();
        for (int l = 0; l < L; l++) {
            float y0 = img.t + l * rh, y1 = y0 + rh;
            ImU32 sc = service_colour("empty");
            std::string lbl;
            int frc = cap.decoder().lineForce(l);
            for (auto &ls : snap.lines)
                if (ls.index == l) { sc = service_colour(ls.kind.empty() ? "empty" : ls.kind); lbl = ls.kind; break; }
            fillr({r.l + labW, y0+1, r.l + labW + markW, std::max(y0+2, y1-1)}, sc);
            if (rh >= px(10)) {
                int lineNo, field; lineOf(snap.geom, l, lineNo, field);
                ImU32 tc = frc ? ACCENT : MUTED;
                text(r.l + px(4), y0 + (rh - px(11))/2, fmt("%d f%d", lineNo, field), tc, NORM, 7);
            }
            // right-click for line force menu
            if (hov && ImGui::IsMouseClicked(1) && m.y >= y0 && m.y < y1 && m.x >= r.l && m.x < r.r)
                ctxLine = l;
        }
    }

    void draw_page_right(Rc r)
    {
        // navigation
        ImGui::SetCursorScreenPos(ImVec2(r.l, r.t));
        if (ImGui::Button("\xe2\x97\x80")) nav_step(-1); ImGui::SameLine(0, px(4));
        static char pnum[8]; snprintf(pnum, sizeof pnum, "%03X", page);
        ImGui::SetNextItemWidth(px(52));
        if (ImGui::InputText("##pn", pnum, sizeof pnum, ImGuiInputTextFlags_EnterReturnsTrue)) {
            int v = (int)strtol(pnum, nullptr, 16);
            if (v >= 0x100 && v <= 0x8ff) { page = v; sub = kLiveReceiving; refresh(); }
        }
        ImGui::SameLine(0, px(4));
        if (ImGui::Button("\xe2\x96\xb6")) nav_step(1);
        ImGui::SameLine(0, px(10));
        // sub-page arrows
        {
            auto it = snap.pages.find(page);
            int nsubs = it != snap.pages.end() ? (int)it->second.size() - (it->second.count(kLiveReceiving)?1:0) : 0;
            ImGui::BeginDisabled(nsubs <= 1);
            if (ImGui::Button("\xe2\x97\x80##s")) sub_step(-1); ImGui::SameLine(0, px(2));
            ImGui::Text("sub %s", sub == kLiveReceiving ? "..." : fmt("%04X", sub).c_str()); ImGui::SameLine(0, px(2));
            if (ImGui::Button("\xe2\x96\xb6##s")) sub_step(1);
            ImGui::EndDisabled();
        }
        ImGui::SameLine(0, px(10));
        if (ImGui::Checkbox("concealed", &reveal)) rebuild_page();
        if (!snap.service.empty()) { ImGui::SameLine(0, px(10)); ImGui::PushStyleColor(ImGuiCol_Text, MUTED); ImGui::TextUnformatted(snap.service.c_str()); ImGui::PopStyleColor(); }

        float nh = ImGui::GetCursorScreenPos().y - r.t;
        Rc pageArea{r.l, r.t + nh + px(2), r.r, r.b};
        if (snap.pages.count(page) && (snap.frames != renderedFrames || page != renderedPage || sub != renderedSub))
            rebuild_page();
        fillr(pageArea, IM_COL32(0,0,0,255));
        if (pageTex.t) {
            ImGui::SetCursorScreenPos(ImVec2(pageArea.l, pageArea.t));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, (ImU32)IM_COL32(0,0,0,255));
            ImGui::BeginChild("##pg", ImVec2(pageArea.w(), pageArea.h()), 0, ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoNav);
            image_fit(pageTex, ImGui::GetContentRegionAvail(), 1.0);
            ImGui::EndChild();
            ImGui::PopStyleColor();
        } else {
            text_in(pageArea, active ? "Waiting for teletext..." : (snap.list.empty() ? "No teletext received." : "Select a page."), MUTED, NORM, 9, CENTER);
        }
    }

    void nav_step(int d)
    {
        if (snap.list.empty()) return;
        for (int i = 0; i < (int)snap.list.size(); i++) {
            if (snap.list[i].first == page) {
                page = snap.list[(i+d+(int)snap.list.size())%(int)snap.list.size()].first;
                sub = kLiveReceiving; refresh(); return;
            }
        }
        page = snap.list[0].first; sub = kLiveReceiving; refresh();
    }

    void sub_step(int d)
    {
        auto it = snap.pages.find(page);
        if (it == snap.pages.end()) return;
        const auto &subs = it->second;
        std::vector<int> keys;
        for (auto &kv : subs) if (kv.first != kLiveReceiving) keys.push_back(kv.first);
        if (keys.empty()) return;
        int cur = sub;
        for (int i = 0; i < (int)keys.size(); i++)
            if (keys[i] == cur) { sub = keys[(i+d+(int)keys.size())%(int)keys.size()]; rebuild_page(); return; }
        sub = keys[0]; rebuild_page();
    }

    void draw_page_list(Rc r)
    {
        ImGui::SetCursorScreenPos(ImVec2(r.l, r.t));
        text(r.l, r.t + px(1),
             fmt("Pages received: %zu", snap.list.size()) + (snap.service.empty() ? "" : "   \xc2\xb7   " + snap.service),
             FG, BOLD, 9);
        ImGui::SetCursorScreenPos(ImVec2(r.l, r.t + px(20)));
        if (ImGui::BeginChild("##list", ImVec2(r.w(), r.h() - px(20)), 0, 0)) {
            int cols = std::max(1, (int)(r.w() / px(44)));
            int col = 0;
            for (auto &entry : snap.list) {
                if (col && col % cols == 0) col = 0;
                if (col) ImGui::SameLine(0, px(2));
                ImGui::PushID(entry.first);
                bool sel = entry.first == page;
                if (sel) ImGui::PushStyleColor(ImGuiCol_Button, (ImU32)SEL);
                std::string lbl = entry.second > 1 ? fmt("%03X+", entry.first) : fmt("%03X", entry.first);
                if (entry.second > 1) ImGui::PushStyleColor(ImGuiCol_Text, ACCENT);
                if (ImGui::Button(lbl.c_str(), ImVec2(px(42), 0))) { page = entry.first; sub = kLiveReceiving; refresh(); }
                if (entry.second > 1) ImGui::PopStyleColor();
                if (sel) ImGui::PopStyleColor();
                ImGui::PopID();
                col++;
            }
        }
        ImGui::EndChild();
    }

    void draw_captions(Rc r)
    {
        ImGui::SetCursorScreenPos(ImVec2(r.l, r.t));
        if (ImGui::BeginChild("##cap", ImVec2(r.w(), r.h()), 0, 0)) {
            if (snap.captions.empty())
                wrapped(MUTED, "No captions (CC) received.");
            else
                text_box("##captext", snap.captions);
        }
        ImGui::EndChild();
    }

    void draw_line_force_menu()
    {
        if (ctxLine < 0) return;
        int l = ctxLine;
        ctxLine = -1;
        ImGui::OpenPopup("##lineforce");
        // store for use inside the popup next frame
        static int popupLine = -1;
        popupLine = l;
        (void)popupLine;
    }

    void line_force_popup()
    {
        static int popupLine = -1;
        // We detect when OpenPopup was called this frame by tracking ctxLine transitions
        if (ctxLine >= 0) { popupLine = ctxLine; ctxLine = -1; ImGui::OpenPopup("##lf"); }
        if (!ImGui::BeginPopup("##lf")) return;
        int cur = popupLine >= 0 ? cap.decoder().lineForce(popupLine) : 0;
        bool pal = snap.geom.pal;
        for (int i = 0; i < (int)LineForce::Count; i++) {
            LineForce f = (LineForce)i;
            if (pal ? (f == LineForce::SilentRadio) : (f == LineForce::Teletext625 || f == LineForce::Norpak || f == LineForce::TviT1 || f == LineForce::TviT2 || f == LineForce::TviT3)) continue;
            std::string name = lineForceName(f);
            if (f == LineForce::Auto) name = "Automatic (the program decides)";
            bool chk = cur == i;
            if (ImGui::MenuItem(name.c_str(), nullptr, chk) && popupLine >= 0) {
                cap.decoder().setLineForce(popupLine, i);
                int lineNo = 0;
                for (auto &ls : snap.lines) if (ls.index == popupLine) { lineNo = ls.lineNo; break; }
                statusMsg = fmt("line %d: ", lineNo) + (i ? "set by hand to " + name : "automatic");
            }
            if (f == LineForce::None) ImGui::Separator();
        }
        ImGui::EndPopup();
    }

    // ------------------------------------------------------------------ main draw

    void draw() override
    {
        // detect device stop
        if (active && !cap.running()) {
            std::string e = cap.error();
            if (!e.empty() && error.empty()) error = e;
            else if (error.empty()) error = "The device stopped.";
            cap.stop(); vid.stop();
            active = false;
            refresh();
        }

        // ---- header ----
        header("Capture card \xe2\x80\x94 live", "Linux raw VBI");

        ImGui::BeginDisabled(active);
        ImGui::SetNextItemWidth(px(190));
        ImGui::InputText("Device", device, sizeof device);
        ImGui::EndDisabled();
        ImGui::SameLine(0, px(6));
        if (active) {
            if (ImGui::Button("Stop")) do_stop();
        } else {
            if (accent_button("Start")) do_start();
        }

        if (active) {
            ImGui::SameLine(0, px(10));
            ImGui::BeginDisabled(recording || saving);
            ImGui::SetNextItemWidth(px(180));
            ImGui::InputTextWithHint("##rec", "recording.vbi", recPath, sizeof recPath);
            ImGui::SameLine(0, px(4));
            if (!recording) { if (ImGui::Button("Record")) do_start_record(); }
            else { if (ImGui::Button("Stop rec")) do_stop_record(); }
            ImGui::EndDisabled();

            ImGui::SameLine(0, px(10));
            ImGui::BeginDisabled(saving);
            if (ImGui::Button("\xf0\x9f\x92\xbe Save pages")) do_save_pages();
            ImGui::EndDisabled();

            ImGui::SameLine(0, px(6));
            ImGui::BeginDisabled(lastRecording.empty());
            if (ImGui::Button("Decode the recording")) do_decode_recording();
            ImGui::EndDisabled();

            ImGui::SameLine(0, px(6));
            if (ImGui::Button("Lines\xe2\x80\xa6")) do_lines();

            // GPU status
            ImGui::SameLine(0, px(10));
            {
                bool gpuA = cap.decoder().gpuActive();
                ImGui::PushStyleColor(ImGuiCol_Text, gpuA ? ACCENT : DIM);
                ImGui::TextUnformatted(gpuA ? "\xe2\x9a\xa1 GPU: reading" : cap.decoder().gpuFrames() ? "\xe2\x9a\xa1 GPU: learning" : "\xe2\x9a\xa1 GPU");
                ImGui::PopStyleColor();
            }
        }

        // ---- second header row: standard, charset, Services, VPS, Finds ----
        ImGui::BeginDisabled(active);
        ImGui::SetNextItemWidth(px(110));
        if (ImGui::BeginCombo("Std", kStandards[stdSel].name)) {
            for (int i = 0; i < kNumStds; i++)
                if (ImGui::Selectable(kStandards[i].name, i == stdSel)) {
                    stdSel = i;
                    std::string serr;
                    if (!apply_std(device, kStandards[i].id, serr)) statusMsg = serr;
                    else statusMsg = std::string("standard set to ") + kStandards[i].name;
                }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0, px(10));
        {
            std::string csLabel = csSel == 0 ? std::string("Characters: auto") : CHARSET_NAMES[csSel-1].second;
            ImGui::SetNextItemWidth(px(190));
            if (ImGui::BeginCombo("##cs", csLabel.c_str())) {
                if (ImGui::Selectable("Automatic", csSel == 0)) { csSel = 0; rebuild_page(); }
                for (int i = 0; i < (int)CHARSET_NAMES.size(); i++)
                    if (ImGui::Selectable(CHARSET_NAMES[i].second.c_str(), csSel == i+1)) { csSel = i+1; rebuild_page(); }
                ImGui::EndCombo();
            }
        }
        ImGui::SameLine(0, px(14));
        // Line sync combo (matches the Windows "Line sync" dropdown)
        {
            static const char *syncNames[] = {"Line sync: VCR", "Line sync: fast track", "Line sync: free run"};
            ImGui::SetNextItemWidth(px(170));
            if (ImGui::BeginCombo("##sync", syncNames[std::max(0,std::min(2,syncSel))])) {
                for (int i = 0; i < 3; i++)
                    if (ImGui::Selectable(syncNames[i], syncSel == i)) do_set_sync(i);
                ImGui::EndCombo();
            }
        }
        ImGui::SameLine(0, px(10));
        // Mute button + volume
        {
            if (ImGui::Checkbox("\xf0\x9f\x94\x87 Mute", &muted)) do_set_mute(muted);
            ImGui::SameLine(0, px(6));
            static int vol = 0;
            ImGui::SetNextItemWidth(px(100));
            if (ImGui::SliderInt("##vol", &vol, -15, 15, "Vol %d")) do_set_volume(vol);
        }
        {   // VPS / WSS readout
            LiveVps vi = cap.decoder().vpsInfo();
            if (vi.have) {
                ImGui::SameLine(0, px(10));
                ImGui::PushStyleColor(ImGuiCol_Text, ACCENT);
                ImGui::TextUnformatted(("VPS: " + vi.name + (vi.wssHave ? fmt("  WSS: %d", vi.wssBits) : "")).c_str());
                ImGui::PopStyleColor();
            }
        }
        {   // Finds / Services buttons
            size_t nFinds = cap.decoder().finds().size();
            ImGui::SameLine(0, px(10));
            ImGui::BeginDisabled(lastRecording.empty());
            if (ImGui::Button(nFinds ? fmt("Services / Found (%zu)", nFinds).c_str() : "Services\xe2\x80\xa6"))
                do_services();
            ImGui::EndDisabled();
        }

        if (!error.empty()) wrapped(ACCENT, error);
        if (!recError.empty()) wrapped(ACCENT, recError);

        // ---- stats ----
        if (active || snap.frames > 0) {
            ImGui::PushStyleColor(ImGuiCol_Text, MUTED);
            ImGui::Text("%s   %lld frames   %lld dropped   %zu packets (%.1f/s)   %zu pages   %d lines %.0f MHz %.0f spl",
                active ? "capturing" : "stopped",
                (long long)snap.frames, (long long)snap.dropped,
                snap.packets, snap.packetsPerSecond, snap.list.size(),
                snap.geom.linesPerFrame,
                snap.geom.lineSamples * snap.geom.lineRate / 1e6,
                (double)snap.geom.samplesPerLine);
            ImGui::PopStyleColor();
        }
        if (!statusMsg.empty()) { ImGui::PushStyleColor(ImGuiCol_Text, MUTED); ImGui::TextUnformatted(statusMsg.c_str()); ImGui::PopStyleColor(); }

        // ---- refresh ----
        if ((active || recording) && ImGui::GetTime() >= nextRefresh) refresh();

        // ---- layout ----
        ImVec2 avail = ImGui::GetContentRegionAvail();
        float lw   = avail.x * 0.42f;
        float vidH = avail.y * 0.38f;    // video picture height
        float rasterH = avail.y - vidH;  // rest to VBI raster
        float listH = px(110);
        float capH  = px(80);
        float pageH = avail.y - listH - capH;

        ImVec2 p0 = ImGui::GetCursorScreenPos();

        // left column: video + VBI raster
        Rc vidPane  {p0.x, p0.y,            p0.x + lw, p0.y + vidH};
        Rc rastPane {p0.x, p0.y + vidH,     p0.x + lw, p0.y + (float)avail.y};
        draw_video_panel(vidPane);
        draw_raster(rastPane);

        // right column
        ImGui::SetCursorScreenPos(ImVec2(p0.x + lw + px(6), p0.y));
        ImGui::BeginChild("##right", ImVec2(avail.x - lw - px(6), avail.y), 0, ImGuiWindowFlags_NoScrollbar);
        ImVec2 rp = ImGui::GetCursorScreenPos();
        float rw = ImGui::GetContentRegionAvail().x;
        Rc pagePane {rp.x, rp.y,          rp.x + rw, rp.y + pageH};
        Rc listPane {rp.x, rp.y + pageH,  rp.x + rw, rp.y + pageH + listH};
        Rc capPane  {rp.x, rp.y + pageH + listH, rp.x + rw, rp.y + (float)avail.y};
        draw_page_right(pagePane);
        draw_page_list(listPane);
        draw_captions(capPane);
        ImGui::EndChild();

        // right-click line force popup
        line_force_popup();
    }
};

} // namespace

void live_vbi_window()
{
    if (windowOpen) { ImGui::SetWindowFocus(titleLive); return; }
    auto w = std::make_unique<LiveWin>();
    w->title = titleLive;
    w->size = ImVec2(px(1300), px(860));
    windowOpen = true;
    add_window(std::move(w));
}

} // namespace xg
#endif
