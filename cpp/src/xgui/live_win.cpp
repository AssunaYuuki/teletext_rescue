// Live capture window on Linux — mirrors gui_capture.cpp layout exactly.
// Row 1: Device | Record | Decode | ▶ Start (accent/yellow)
// Row 2: Std | Line sync | Sound: off/Mute
// Status: "N VBI lines · lines 7-22/320-335, 27 MHz, 1440 spl · data on N of them · …"
// Left 42%: video picture (4:3 SAA aspect) · captions top-right of picture ·
//           button row: Lines… | Line sync | Save pages | Found (N) | Services ·
//           VBI raster (raster left, labels+service text right)
// Right 58%: ◀ 246 ▶ sub◀ 0000 sub▶ Reveal | Characters: … ·
//            page image · Pages received: N · page list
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
#include <unistd.h>
#include <poll.h>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <ctime>
#include <system_error>

namespace xg {
namespace {

constexpr char titleLive[] = "Capture card \xe2\x80\x94 live";
bool windowOpen = false;

// ------------------------------------------------------------------ V4L2 video reader (YUYV, read())
struct VideoReader {
    int fd = -1;
    int w = 0, h = 0;
    size_t stride = 0, imageBytes = 0;
    std::thread thr;
    std::mutex mu;
    std::vector<uint32_t> frame;
    bool dirty = false;
    std::atomic<bool> run{false};

    bool open(const std::string &path, std::string &err)
    {
        stop();
        int f = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (f < 0) { err = path + ": " + strerror(errno); return false; }
        v4l2_capability cap{};
        if (ioctl(f, VIDIOC_QUERYCAP, &cap) < 0) { ::close(f); err = path + ": not a V4L2 device"; return false; }
        uint32_t caps = cap.capabilities & V4L2_CAP_DEVICE_CAPS ? cap.device_caps : cap.capabilities;
        if (!(caps & V4L2_CAP_VIDEO_CAPTURE) || !(caps & V4L2_CAP_READWRITE))
            { ::close(f); err = path + ": not a readable video capture node"; return false; }
        v4l2_format fmt{}; fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (ioctl(f, VIDIOC_G_FMT, &fmt) < 0) { ::close(f); err = path + ": cannot get format"; return false; }
        if (fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV)
            { ::close(f); err = path + ": not YUYV; set it first with v4l2-ctl or tvtime"; return false; }
        const auto& pix = fmt.fmt.pix;
        if (pix.width < 2 || pix.width > 4096 || (pix.width & 1) || !pix.height || pix.height > 4096 ||
            pix.bytesperline < pix.width * 2 || pix.bytesperline > 16384 ||
            pix.sizeimage < (size_t)(pix.height - 1) * pix.bytesperline + pix.width * 2 ||
            pix.sizeimage > 64 * 1024 * 1024) {
            ::close(f); err = path + ": unsupported YUYV frame layout"; return false;
        }
        fd = f; w = (int)pix.width; h = (int)pix.height;
        stride = pix.bytesperline; imageBytes = pix.sizeimage; run = true;
        try { thr = std::thread([this] { worker(); }); }
        catch (const std::system_error& e) { stop(); err = e.what(); return false; }
        return true;
    }
    void stop()
    {
        run = false;
        if (thr.joinable()) thr.join();
        if (fd >= 0) { ::close(fd); fd = -1; }
        w = h = 0;
        frame.clear(); dirty = false;
    }
    ~VideoReader() { stop(); }

    void worker()
    {
        std::vector<uint8_t> buf(imageBytes);
        const size_t needed = (size_t)(h - 1) * stride + (size_t)w * 2;
        pollfd p{fd, POLLIN, 0};
        auto clamp = [](int v) -> uint8_t { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; };
        while (run) {
            const int ready = ::poll(&p, 1, 100);
            if (ready < 0 && errno != EINTR) break;
            if (ready <= 0) continue;
            if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) break;
            ssize_t n = ::read(fd, buf.data(), buf.size());
            if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
            if (n <= 0) break;
            if ((size_t)n < needed) continue;
            std::vector<uint32_t> rgb((size_t)w * h);
            for (int y = 0; y < h; ++y) {
                const uint8_t* s = buf.data() + y * stride;
                uint32_t* d = rgb.data() + (size_t)y * w;
                for (int x = 0; x < w; x += 2, s += 4) {
                    const int y0 = s[0] - 16, u = s[1] - 128, y1 = s[2] - 16, v = s[3] - 128;
                    auto px = [&](int luma) -> uint32_t {
                        return (uint32_t)clamp((298*luma + 409*v + 128) >> 8) << 16 |
                               (uint32_t)clamp((298*luma - 100*u - 208*v + 128) >> 8) << 8 |
                               clamp((298*luma + 516*u + 128) >> 8);
                    };
                    d[x] = px(y0);
                    d[x + 1] = px(y1);
                }
            }
            std::lock_guard lk(mu); frame = std::move(rgb); dirty = true;
        }
    }
    bool takeFrame(std::vector<uint32_t>& pixels)
    {
        std::lock_guard lk(mu);
        if (!dirty || frame.empty()) return false;
        pixels.swap(frame);
        dirty = false;
        return true;
    }
};

// ------------------------------------------------------------------ TV standards
struct StdEntry { const char *name; v4l2_std_id id; };
static const StdEntry kStds[] = {
    {"PAL-B/G",V4L2_STD_PAL_BG},{"PAL-D/K",V4L2_STD_PAL_DK},{"PAL-I",V4L2_STD_PAL_I},
    {"PAL-M",V4L2_STD_PAL_M},{"PAL-N",V4L2_STD_PAL_N},
    {"SECAM-B/G",V4L2_STD_SECAM_B|V4L2_STD_SECAM_G},{"SECAM-D/K",V4L2_STD_SECAM_DK},
    {"SECAM-L",V4L2_STD_SECAM_L},{"SECAM-Lc",V4L2_STD_SECAM_LC},
    {"NTSC-M",V4L2_STD_NTSC_M},{"NTSC-M-JP",V4L2_STD_NTSC_M_JP},
};
static constexpr int kNStds = (int)(sizeof kStds / sizeof kStds[0]);

// ------------------------------------------------------------------ Live window
struct LiveWin : Win {
    LinuxLiveCapture cap;
    VideoReader vid;
    std::vector<uint32_t> videoPixels;
    const std::shared_ptr<int> lifetime = std::make_shared<int>(0);
    char device[256] = "/dev/vbi0";
    char recPath[512] = "";
    bool active = false, recording = false, saving = false;
    std::string error, recError, statusMsg, vbiInfoStr;
    std::string saveDir, lastRecording;
    LiveSnapshot snap;
    int page = 0x100, sub = kLiveReceiving;
    float pageWheel = 0;
    bool reveal = false;
    double nextRefresh = 0;
    Tex rastTex, vidTex, pageTex;
    int64_t renderedFrames = -1; int renderedPage = -1, renderedSub = -2;
    int ctxLine = -1;
    int stdSel = 0, csSel = 0;
    int syncSel = 0;
    bool muted = false;

    ~LiveWin() override
    {
        cap.stop();
        if (recording) { std::string err; cap.record("", err); }
        vid.stop();
        windowOpen = false;
    }

    // ------------------------------------------------------------------ V4L2 helpers
    std::string videoNode()
    {
        std::error_code ec;
        auto path = std::filesystem::canonical(device, ec);
        const std::string name = path.filename().string();
        if (ec || name.size() < 4 || name.compare(0, 3, "vbi") != 0 ||
            name.find_first_not_of("0123456789", 3) != std::string::npos) return {};
        auto bus = [](const std::string& node) {
            const int fd = ::open(node.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) return std::string{};
            v4l2_capability caps{};
            const bool ok = ioctl(fd, VIDIOC_QUERYCAP, &caps) == 0;
            ::close(fd);
            const auto* s = reinterpret_cast<const char*>(caps.bus_info);
            return ok ? std::string(s, strnlen(s, sizeof caps.bus_info)) : std::string{};
        };
        const std::string vd = (path.parent_path() / ("video" + name.substr(3))).string();
        const std::string origin = bus(path.string());
        return !origin.empty() && origin == bus(vd) ? vd : std::string{};
    }
    bool v4l2_set(uint32_t id, int32_t val, std::string &err)
    {
        std::string vd = videoNode();
        if (vd.empty()) { err = "no matching video device for this VBI node"; return false; }
        int fd = ::open(vd.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) { err = vd + ": " + strerror(errno); return false; }
        v4l2_control c{}; c.id = id; c.value = val;
        bool ok = ioctl(fd, VIDIOC_S_CTRL, &c) == 0;
        if (!ok) err = vd + ": " + strerror(errno);
        ::close(fd); return ok;
    }
    bool apply_std(v4l2_std_id std_id, std::string &err)
    {
        std::string vd = videoNode();
        if (vd.empty()) { err = "no matching video device for this VBI node"; return false; }
        int fd = ::open(vd.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) { err = vd + ": " + strerror(errno); return false; }
        bool ok = ioctl(fd, VIDIOC_S_STD, &std_id) == 0;
        if (!ok) err = vd + ": " + strerror(errno);
        ::close(fd); return ok;
    }

    // ------------------------------------------------------------------ capture control
    void do_start()
    {
        error.clear();
        const std::string video = videoNode();
        if (!cap.start(device, error)) { if (error.empty()) error = "Could not open " + std::string(device); return; }
        if (!video.empty()) { std::string verr; vid.open(video, verr); } // non-fatal
        active = true; recording = false;
        page = 0x100; sub = kLiveReceiving; nextRefresh = 0;
        rastTex.clear(); pageTex.clear(); vidTex.clear(); renderedFrames = -1;
        statusMsg.clear(); lastRecording.clear(); vbiInfoStr.clear();
    }
    void do_stop() { cap.stop(); if (recording) do_stop_record(); vid.stop(); active = false; refresh(); }
    void do_start_record() {
        if (!active || !recPath[0]) { recError = recPath[0] ? "" : "Enter an output path."; return; }
        recError.clear(); std::string e;
        if (!cap.record(recPath, e)) { recError = e; return; }
        recording = true; lastRecording = recPath;
    }
    void do_stop_record() { std::string e; cap.record("", e); recording = false; }
    void do_set_sync(int sel) {
        syncSel = sel; std::string err;
        if (!v4l2_set(0x00981964, sel, err)) statusMsg = err;
        else { static const char *n[]={"Normal","Fast","Free running"}; statusMsg = std::string("line sync: ") + n[std::clamp(sel,0,2)]; }
    }
    void do_set_mute(bool m) { muted = m; std::string e; v4l2_set(V4L2_CID_AUDIO_MUTE, m?1:0, e); if (!e.empty()) statusMsg = e; }
    void do_set_volume(int v) { std::string e; v4l2_set(V4L2_CID_AUDIO_VOLUME, v, e); if (!e.empty()) statusMsg = e; }
    void do_services() {
        if (lastRecording.empty()) { statusMsg = "record first to open service windows"; return; }
        std::string path = lastRecording;
        auto res = std::make_shared<DecodeResult>();
        run_task("Opening " + basename(path), [path, res](Task &t) {
            std::string err;
            if (!loadResults(path, *res, err)) { DecodeOptions opt; opt.gpu=false; opt.cancel=&t.cancel; decodeFile(path,opt,*res,err); }
        }, [res](bool ok) { if (ok) open_results(res); });
    }
    void do_save_pages() {
        if (saving) return;
        std::vector<uint8_t> pk = cap.decoder().sessionPackets();
        if (pk.empty()) { statusMsg = "no teletext received yet"; return; }
        const std::weak_ptr<int> alive = lifetime;
        auto go = [this, alive, pk = std::move(pk)](const std::string &dir) {
            if (alive.expired()) return;
            std::error_code ec; std::filesystem::create_directories(dir, ec);
            std::string t42 = (std::filesystem::path(dir) / "live.t42").string();
            FILE *f = fopen(t42.c_str(), "wb"); if (!f) { statusMsg = "cannot write " + t42; return; }
            const bool written = fwrite(pk.data(), 1, pk.size(), f) == pk.size();
            if (fclose(f) != 0 || !written) { statusMsg = "cannot finish writing " + t42; return; }
            saving = true; statusMsg = fmt("saving %zu packets\xe2\x80\xa6", pk.size()/42);
            std::string out = dir;
            run_task("Save pages", [t42, out](Task &t) {
                DecodeOptions opt; opt.gpu = true; DecodeResult r; std::string err;
                if (!decodeFile(t42, opt, r, err)) throw std::runtime_error(err);
                Progress pr; pr.on_step = [&](const std::string &s){ std::lock_guard lk(t.mu); t.step=s; }; exportResult(r, out, pr);
            }, [this, alive, out](bool ok) {
                if (alive.expired()) return;
                saving = false;
                if (ok) { statusMsg = "saved \xe2\x86\x92 " + out; open_path(out); }
                else statusMsg = "saving failed";
            });
        };
        if (saveDir.empty()) {
            time_t now = time(nullptr); char ts[32]; strftime(ts, sizeof ts, "live_%Y-%m-%d_%H%M%S", localtime(&now));
            open_folder_dialog("Save pages: choose folder", std::filesystem::current_path().string(), [this,alive,go,ts](std::string d) {
                if (d.empty() || alive.expired()) return;
                saveDir = (std::filesystem::path(d) / ts).string();
                go(saveDir);
            });
        } else go(saveDir);
    }
    void do_decode() {
        if (lastRecording.empty()) return;
        std::string path = lastRecording; do_stop();
        auto res = std::make_shared<DecodeResult>();
        run_task("Decode " + basename(path), [path, res](Task &t) {
            DecodeOptions opt; opt.gpu=true; opt.cancel=&t.cancel;
            opt.progress=[&](double,const std::string &s){std::lock_guard lk(t.mu);t.step=s;};
            opt.log=[&](const std::string &s){std::lock_guard lk(t.mu);t.log.push_back(s);};
            opt.count=[&](int64_t a,int64_t b){std::lock_guard lk(t.mu);t.done=a;t.all=b;};
            std::string err;
            if (!decodeFile(path, opt, *res, err)) { if (t.cancel) throw Cancelled(); throw std::runtime_error(err); }
        }, [res](bool ok) { if (ok) open_results(res); });
    }
    void do_lines() {
        if (lastRecording.empty()) { statusMsg = "record first to view the VBI lines window"; return; }
        std::string path = lastRecording; auto res = std::make_shared<DecodeResult>();
        run_task("Opening", [path,res](Task &t) { std::string err; if (!loadResults(path,*res,err)) { DecodeOptions opt; opt.gpu=false; opt.cancel=&t.cancel; decodeFile(path,opt,*res,err); } },
                 [res](bool ok) { if (ok) lines_window(res); });
    }

    // ------------------------------------------------------------------ snapshot + rebuild
    void refresh() {
        cap.decoder().snapshot(snap, page, true);
        if (!snap.list.empty() && !snap.pages.count(page)) { page = snap.list.front().first; sub = kLiveReceiving; cap.decoder().snapshot(snap, page, true); }
        // Build the VBI info string matching gui_capture.cpp's format
        const VbiGeometry &g = snap.geom;
        int L = g.linesPerFrame, nData = 0;
        for (auto &l : snap.lines) if (l.kind == "WST teletext" || l.kind == "CC 608") nData++;
        if (L) {
            int fst0 = g.tvFirst[0] > 0 ? g.tvFirst[0] : g.firstLine;
            int fst1 = g.tvFirst[1] > 0 ? g.tvFirst[1] : (g.firstLine + (g.pal ? 313 : 263));
            int lst0 = fst0 + L/2 - 1, lst1 = fst1 + L/2 - 1;
            vbiInfoStr = fmt("%d VBI lines  \xc2\xb7  lines %d\xe2\x80\x93%d / %d\xe2\x80\x93%d, %.0f MHz, %d samples per line",
                L, fst0, lst0, fst1, lst1, g.lineSamples * g.lineRate / 1e6, g.samplesPerLine);
            vbiInfoStr += nData ? fmt("  \xc2\xb7  data read live on %d of them", nData) : "  \xc2\xb7  no data line read yet";
        } else vbiInfoStr = "VBI lines";
        nextRefresh = ImGui::GetTime() + 0.25;
    }
    void rebuild_raster() {
        if (snap.frame.empty()) return;
        int L = snap.geom.linesPerFrame, n = snap.geom.validSamples; if (L<=0||n<=0) return;
        // stretch samples to frame range (match Windows per-line mean + histogram)
        std::vector<int> hist(256, 0);
        for (int l = 0; l < L; l++) for (int i = 0; i < n; i += 4) hist[snap.frame[(size_t)l*snap.geom.lineBytes+i]]++;
        int tot=0; for (int h:hist) tot+=h;
        int lo=0, hi=255, acc=0;
        for (int v=0;v<256;v++){acc+=hist[v];if(acc<=tot/100)lo=v;if(acc<=tot-tot/400)hi=v;}
        if (hi <= lo+8) hi = lo+8;
        Image im(n, L);
        for (int l = 0; l < L; l++) {
            const uint8_t *row = snap.frame.data() + (size_t)l*snap.geom.lineBytes;
            uint32_t *dst = &im.px[(size_t)l*n];
            for (int x = 0; x < n; x++) { int v = std::clamp((row[x]-lo)*255/(hi-lo),0,255); dst[x]=(uint32_t)v<<16|(uint32_t)v<<8|v; }
        }
        rastTex.set(im.px.data(), n, L);
    }
    void rebuild_page() {
        pageTex.clear();
        auto it = snap.pages.find(page); if (it==snap.pages.end()||it->second.empty()) return;
        const auto &subs = it->second;
        auto sit = subs.find(sub);
        if (sub == kLiveReceiving || sit == subs.end()) {
            sit = subs.end();
            for (auto candidate = subs.begin(); candidate != subs.end(); ++candidate) {
                if (candidate->first == kLiveReceiving) continue;
                if (sit == subs.end() || candidate->second.frame > sit->second.frame) sit = candidate;
            }
            if (sit == subs.end()) sit = subs.find(kLiveReceiving);
        }
        if (sit == subs.end()) return;
        const LivePage &pg = sit->second;
        const std::string chosen = csSel > 0 ? CHARSET_NAMES[csSel-1].first : wst_page_charset(snap.charset, pg.national);
        const Charset &cs = charset_table(chosen, pg.national);
        const Charset *second = chosen.rfind("cyr", 0) == 0 ? &charset_table("latin", 0) : nullptr;
        RenderOpts o; o.reveal=reveal;
        Image im = render_teletext(pg.rows, cs, second, nullptr, o);
        pageTex.set(im.px.data(), im.w, im.h);
        renderedPage=page; renderedSub=sub; renderedFrames=snap.frames;
    }

    // ------------------------------------------------------------------ draw helpers
    // Extract the station date/time from the teletext page headers (matches gui_capture.cpp on_air())
    std::string on_air()
    {
        if (!snap.hasHeader) return "";
        std::string t;
        for (int k = 8; k < 40; k++) { int c = snap.header[k] & 0x7F; t += (c >= 0x20 && c < 0x7F) ? (char)c : ' '; }
        auto dg = [&](size_t i) { return i < t.size() && t[i] >= '0' && t[i] <= '9'; };
        std::string tm, dt;
        for (size_t i = t.size(); i-- > 0;)
            if (tm.empty() && dg(i) && dg(i+1) && i+4 < t.size()+1 &&
                (t[i+2]==':'||t[i+2]=='.') && dg(i+3) && dg(i+4) &&
                (i==0||!dg(i-1)) && !(i>=2 && (t[i-1]==':'||t[i-1]=='.') && dg(i-2))) {
                tm = t.substr(i, 5);
                if ((t[i+5]==':'||t[i+5]=='.') && dg(i+6) && dg(i+7)) tm = t.substr(i, 8);
                for (size_t j = 0; j+7 < i; j++)
                    if (dg(j)&&dg(j+1)&&(t[j+2]=='/'||t[j+2]=='.'||t[j+2]=='-')&&dg(j+3)&&dg(j+4)&&t[j+5]==t[j+2]&&dg(j+6)&&dg(j+7))
                        { dt = t.substr(j, 8); break; }
            }
        return tm.empty() ? "" : (dt.empty() ? tm : dt + " " + tm);
    }

    void draw_video(Rc r) {
        if (vid.takeFrame(videoPixels)) vidTex.set(videoPixels.data(), vid.w, vid.h);
        fillr(r, IM_COL32(0,0,0,255));
        if (!vidTex.t) { text_in(r, active?"No video signal":"\xe2\x97\x8f Start to capture", DIM, NORM, 8, CENTER); return; }
        // SAA7130 pixel AR: 720 samples for 702 visible pixels on a 4:3 screen → ~1.093
        // display AR = frame_AR * pixel_AR = (4/3) / (w/h) * pixel_AR, but just use 4/3 device-independent
        double dotAR = vid.w > 0 && vid.h > 0 ? (4.0/3.0) / ((double)vid.w / vid.h) : 1.0;
        ImGui::SetCursorScreenPos(ImVec2(r.l, r.t));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, (ImU32)IM_COL32(0,0,0,255));
        ImGui::BeginChild("##vid", ImVec2(r.w(), r.h()), 0, ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoNav);
        image_fit(vidTex, ImGui::GetContentRegionAvail(), dotAR);
        ImGui::EndChild();
        ImGui::PopStyleColor();
        // Overlay: capture timer top-left, "on air" date/time bottom-right
        {
            double now = ImGui::GetTime();
            // Capture/record timer
            if (active) {
                std::string t;
                if (recording) {
                    int64_t fr = cap.decoder().recordedFrames();
                    double mb = fr * (double)snap.geom.frameBytes() / 1e6;
                    bool blink = (int64_t)(now * 2) & 1;
                    t = (blink ? "\xe2\x97\x8f REC  " : "  REC  ");
                    int s = (int)(fr / (snap.geom.pal ? 25.0 : 30.0));
                    t += fmt("%d:%02d:%02d  %.0f MB", s/3600, s/60%60, s%60, mb);
                } else {
                    static double captureStart = 0;
                    if (snap.frames <= 1) captureStart = now;
                    int s = (int)(now - captureStart);
                    t = fmt("%d:%02d:%02d", s/3600, s/60%60, s%60);
                }
                ImVec2 tpos(r.l + xg::px(8), r.t + xg::px(6));
                float tw = ImGui::CalcTextSize(t.c_str()).x + xg::px(8);
                DL()->AddRectFilled(ImVec2(tpos.x - xg::px(4), tpos.y - xg::px(2)), ImVec2(tpos.x + tw, tpos.y + xg::px(16)), IM_COL32(0,0,0,180));
                DL()->AddText(nullptr, 0, tpos, recording ? IM_COL32(220,60,60,255) : FG, t.c_str());
            }
            // On-air date/time from teletext header
            std::string air = on_air();
            if (!air.empty()) {
                std::string label = "on air " + air;
                float tw = ImGui::CalcTextSize(label.c_str()).x;
                ImVec2 tpos(r.r - tw - xg::px(12), r.b - xg::px(26));
                DL()->AddRectFilled(ImVec2(tpos.x - xg::px(4), tpos.y - xg::px(2)), ImVec2(tpos.x + tw + xg::px(4), tpos.y + xg::px(16)), IM_COL32(0,0,0,180));
                DL()->AddText(nullptr, 0, tpos, IM_COL32(255, 220, 90, 255), label.c_str());
            }
        }
    }

    void draw_raster_panel(Rc r) {
        // raster on the left part, labels on the right
        int L = snap.geom.linesPerFrame, n = snap.geom.validSamples;
        if (L<=0 || snap.frame.empty()) { fillr(r, PANEL); return; }
        rebuild_raster();
        float labW = std::min(px(380), r.w() * 0.5f);
        Rc img{r.l, r.t, r.r - labW - px(6), r.b};
        Rc lab{r.r - labW, r.t, r.r, r.b};
        fillr(r, PANEL);
        if (rastTex.t) DL()->AddImage(rastTex.id(), ImVec2(img.l, img.t), ImVec2(img.r, img.b));
        float rh = img.h() / std::max(1,L);
        bool hov = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        ImVec2 m = ImGui::GetMousePos();
        for (int l = 0; l < L; l++) {
            float y0 = img.t + l*rh, y1 = y0+rh;
            std::string kind, probe;
            int frc = cap.decoder().lineForce(l);
            int lineNo = 0;
            for (auto &ls : snap.lines)
                if (ls.index == l) { kind = ls.kind; probe = ls.probe; lineNo = ls.lineNo;
                    if (!ls.kind.empty()) break; }
            std::string display = kind;
            if (display.empty() && !probe.empty()) display = probe;
            if (display.empty()) display = "empty";
            ImU32 sc = service_colour(display);
            // colour mark (between raster and label area)
            fillr({img.r+px(2), y0+1, img.r+px(8), std::max(y0+2, y1-1)}, sc);
            // label
            if (rh >= px(9)) {
                bool live = kind=="WST teletext"||kind=="CC 608"||kind=="VPS"||kind=="WSS"||kind=="VITC";
                bool dim  = display=="empty"||display.rfind("picture",0)==0;
                std::string t = fmt("%d  ", lineNo) + (frc ? ("[hand] "+display) : display);
                ImU32 tc = dim ? DIM : live ? ACCENT2 : FG;
                if (frc) tc = ACCENT;
                text(img.r + px(14), y0 + (rh-px(11))/2, t, tc, NORM, 7);
            }
            if (hov && ImGui::IsMouseClicked(1) && m.y>=y0 && m.y<y1 && m.x>=r.l && m.x<r.r)
                ctxLine = l;
        }
    }

    void draw_captions_right(Rc r) {
        if (snap.captions.empty()) return;
        text(r.l, r.t, "Captions (CC1)", FG, BOLD, 9);
        ImGui::SetCursorScreenPos(ImVec2(r.l, r.t + px(20)));
        if (ImGui::BeginChild("##capr", ImVec2(r.w(), r.h() - px(20)), 0, 0)) {
            ImGui::PushStyleColor(ImGuiCol_Text, FG);
            ImGui::TextUnformatted(snap.captions.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::EndChild();
    }

    void nav_step(int d) {
        if (snap.list.empty()) return;
        for (int i=0;i<(int)snap.list.size();i++) if (snap.list[i].first==page) { page=snap.list[(i+d+(int)snap.list.size())%(int)snap.list.size()].first; sub=kLiveReceiving; refresh(); return; }
        page=snap.list[0].first; sub=kLiveReceiving; refresh();
    }
    void sub_step(int d) {
        auto it = snap.pages.find(page); if (it==snap.pages.end()) return;
        std::vector<int> keys; for (auto &kv:it->second) if (kv.first!=kLiveReceiving) keys.push_back(kv.first);
        if (keys.empty()) return;
        for (int i=0;i<(int)keys.size();i++) if (keys[i]==sub) { sub=keys[(i+d+(int)keys.size())%(int)keys.size()]; rebuild_page(); return; }
        sub=keys[0]; rebuild_page();
    }

    void draw_page_panel(Rc r) {
        // Page nav row
        ImGui::SetCursorScreenPos(ImVec2(r.l, r.t));
        if (ImGui::Button("\xe2\x97\x80")) nav_step(-1);  ImGui::SameLine(0,px(2));
        static char pnum[8]; snprintf(pnum, sizeof pnum, "%03X", page);
        ImGui::SetNextItemWidth(px(50));
        if (ImGui::InputText("##pn", pnum, sizeof pnum, ImGuiInputTextFlags_EnterReturnsTrue)) { int v=(int)strtol(pnum,nullptr,16); if (v>=0x100&&v<=0x8ff) { page=v; sub=kLiveReceiving; refresh(); } }
        ImGui::SameLine(0,px(2));
        if (ImGui::Button("\xe2\x96\xb6")) nav_step(1);
        ImGui::SameLine(0,px(10));
        {
            auto it = snap.pages.find(page);
            int ns = it!=snap.pages.end() ? (int)it->second.size()-(it->second.count(kLiveReceiving)?1:0) : 0;
            ImGui::BeginDisabled(ns<=1);
            if (ImGui::Button("sub \xe2\x97\x80")) sub_step(-1); ImGui::SameLine(0,px(2));
            ImGui::Text("%-6s", sub==kLiveReceiving ? "..." : fmt("%04X",sub).c_str()); ImGui::SameLine(0,px(2));
            if (ImGui::Button("sub \xe2\x96\xb6")) sub_step(1);
            ImGui::EndDisabled();
        }
        ImGui::SameLine(0,px(10));
        if (ImGui::Checkbox("Reveal", &reveal)) rebuild_page();
        ImGui::SameLine(0,px(6));
        {
            std::string csL = csSel==0 ? "Characters: auto" : CHARSET_NAMES[csSel-1].second;
            ImGui::SetNextItemWidth(px(190));
            if (ImGui::BeginCombo("##cs", csL.c_str())) {
                if (ImGui::Selectable("Automatic", csSel==0)) { csSel=0; rebuild_page(); }
                for (int i=0;i<(int)CHARSET_NAMES.size();i++) if (ImGui::Selectable(CHARSET_NAMES[i].second.c_str(), csSel==i+1)) { csSel=i+1; rebuild_page(); }
                ImGui::EndCombo();
            }
        }
        float navH = ImGui::GetCursorScreenPos().y - r.t;
        // Page image — 62% of remaining height (matches Windows: ph = (bottom-py)*62/100)
        float remH = r.h() - navH - px(2);
        float listH = remH * 0.38f;
        float pageH = remH - listH;
        Rc pageArea{r.l, r.t+navH+px(2), r.r, r.t+navH+px(2)+pageH};
        Rc listArea{r.l, pageArea.b+px(4), r.r, r.b};
        const auto &io = ImGui::GetIO();
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
            (pageArea.in(io.MousePos) || (!io.KeyShift && listArea.in(io.MousePos)))) {
            pageWheel -= io.MouseWheel;
            const int steps = static_cast<int>(pageWheel);
            pageWheel -= steps;
            for (int i = 0; i < std::abs(steps); ++i) nav_step(steps > 0 ? 1 : -1);
        }
        if (snap.frames != renderedFrames || page != renderedPage || sub != renderedSub) rebuild_page();
        fillr(pageArea, IM_COL32(0,0,0,255));
        if (pageTex.t) {
            ImGui::SetCursorScreenPos(ImVec2(pageArea.l, pageArea.t));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, (ImU32)IM_COL32(0,0,0,255));
            ImGui::BeginChild("##pg", ImVec2(pageArea.w(), pageArea.h()), 0,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNav);
            image_fit(pageTex, ImGui::GetContentRegionAvail(), 1.0);
            ImGui::EndChild();
            ImGui::PopStyleColor();
        } else text_in(pageArea, active?"Waiting for teletext...":(snap.list.empty()?"No teletext received.":"Select a page."), MUTED, NORM, 9, CENTER);
        // Page list
        text(listArea.l, listArea.t, fmt("Pages received: %zu", snap.list.size()), FG, BOLD, 9);
        ImGui::SetCursorScreenPos(ImVec2(listArea.l, listArea.t+px(20)));
        int selectedPage = 0;
        if (ImGui::BeginChild("##list", ImVec2(listArea.w(), listArea.h()-px(20)), 0, ImGuiWindowFlags_NoScrollWithMouse)) {
            if (io.KeyShift && ImGui::IsWindowHovered()) {
                const float wheel = io.MouseWheel != 0 ? io.MouseWheel : io.MouseWheelH;
                if (wheel != 0) ImGui::SetScrollY(ImGui::GetScrollY() - wheel * ImGui::GetTextLineHeightWithSpacing() * 3);
            }
            int cols = std::max(1,(int)(listArea.w()/px(44))), col=0;
            for (auto &entry : snap.list) {
                if (col && col%cols==0) col=0;
                if (col) ImGui::SameLine(0,px(2));
                ImGui::PushID(entry.first);
                bool sel = entry.first==page;
                if (sel) ImGui::PushStyleColor(ImGuiCol_Button,(ImU32)SEL);
                if (entry.second>1) ImGui::PushStyleColor(ImGuiCol_Text,ACCENT);
                std::string lbl = entry.second>1 ? fmt("%03X+",entry.first) : fmt("%03X",entry.first);
                if (ImGui::Button(lbl.c_str(),ImVec2(px(42),0))) selectedPage = entry.first;
                if (entry.second>1) ImGui::PopStyleColor();
                if (sel) ImGui::PopStyleColor();
                ImGui::PopID(); col++;
            }
        }
        ImGui::EndChild();
        if (selectedPage) { page = selectedPage; sub = kLiveReceiving; refresh(); }
    }

    void line_force_popup() {
        static int popupLine = -1;
        if (ctxLine >= 0) { popupLine = ctxLine; ctxLine = -1; ImGui::OpenPopup("##lf"); }
        if (!ImGui::BeginPopup("##lf")) return;
        int cur = popupLine>=0 ? cap.decoder().lineForce(popupLine) : 0;
        bool pal = snap.geom.pal;
        for (int i=0;i<(int)LineForce::Count;i++) {
            LineForce f = (LineForce)i;
            if (pal?(f==LineForce::SilentRadio):(f==LineForce::Teletext625||f==LineForce::Norpak||f==LineForce::TviT1||f==LineForce::TviT2||f==LineForce::TviT3)) continue;
            std::string name = lineForceName(f); if (f==LineForce::Auto) name = "Automatic";
            if (ImGui::MenuItem(name.c_str(),nullptr,cur==i) && popupLine>=0) {
                cap.decoder().setLineForce(popupLine, i);
                int lineNo=0; for (auto &ls:snap.lines) if (ls.index==popupLine){lineNo=ls.lineNo;break;}
                statusMsg = fmt("line %d: ",lineNo) + (i ? "set to "+name : "automatic");
            }
            if (f==LineForce::None) ImGui::Separator();
        }
        ImGui::EndPopup();
    }

    // ------------------------------------------------------------------ main draw
    void draw() override
    {
        // Finish the recording before a later Start reuses the decoder.
        if (active && !cap.running()) {
            std::string e = cap.error();
            if (!e.empty()&&error.empty()) error=e; else if (error.empty()) error="The device stopped.";
            do_stop();
        }

        // ---- Title ----
        header("Capture card \xe2\x80\x94 live", "the picture and the VBI decoded live; record to decode everything afterwards");

        // ---- Row 1: Device | Record | Decode | ▶ Start (right, accent) ----
        float avW = ImGui::GetContentRegionAvail().x;
        // Start/Stop button, right-aligned
        float startW = px(100);
        ImGui::SetNextItemWidth(avW - startW - px(380) - px(60));
        ImGui::BeginDisabled(active);
        ImGui::InputText("Device", device, sizeof device);
        ImGui::EndDisabled();
        ImGui::SameLine(0, px(10));
        ImGui::BeginDisabled(recording || saving);
        ImGui::SetNextItemWidth(px(200));
        ImGui::InputTextWithHint("##rec", "recording.vbi", recPath, sizeof recPath);
        ImGui::EndDisabled();
        ImGui::SameLine(0, px(4));
        if (!recording) { ImGui::BeginDisabled(!active || !recPath[0]); if (ImGui::Button("\xe2\x97\x8f Record")) do_start_record(); ImGui::EndDisabled(); }
        else { if (ImGui::Button("Stop rec")) do_stop_record(); }
        ImGui::SameLine(0, px(6));
        ImGui::BeginDisabled(lastRecording.empty());
        if (ImGui::Button("Decode the recording")) do_decode();
        ImGui::EndDisabled();
        // Push Start/Stop to the right using cursor position (not screen position)
        ImGui::SameLine();
        float rightX = ImGui::GetContentRegionMax().x - startW;
        if (rightX > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(rightX);
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Button, v4(ACCENT));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, v4(ACCENT2));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, v4(ACCENT2));
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(0,0,0,255));
            if (ImGui::Button("Stop", ImVec2(startW, 0))) do_stop();
            ImGui::PopStyleColor(4);
        } else {
            if (accent_button("Start", ImVec2(startW, 0))) do_start();
        }
        if (!error.empty()) wrapped(ACCENT, error);
        if (!recError.empty()) wrapped(ACCENT, recError);

        // ---- Row 2: Std | Line sync | Sound/Mute | GPU ----
        ImGui::BeginDisabled(active);
        ImGui::SetNextItemWidth(px(110));
        if (ImGui::BeginCombo("Std", kStds[stdSel].name)) {
            for (int i=0;i<kNStds;i++) if (ImGui::Selectable(kStds[i].name, i==stdSel)) { stdSel=i; std::string se; apply_std(kStds[i].id,se); statusMsg=std::string("standard: ")+kStds[i].name+(se.empty()?se:(" ("+se+")")); }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0, px(8));
        {
            static const char *sn[]={"Line sync: VCR","Line sync: fast track","Line sync: free run"};
            ImGui::SetNextItemWidth(px(190));
            if (ImGui::BeginCombo("##sync", sn[std::clamp(syncSel,0,2)])) { for (int i=0;i<3;i++) if (ImGui::Selectable(sn[i],syncSel==i)) do_set_sync(i); ImGui::EndCombo(); }
        }
        ImGui::SameLine(0, px(8));
        { static int vol=0; if (ImGui::Checkbox("\xf0\x9f\x94\x87 Mute", &muted)) do_set_mute(muted);
          ImGui::SameLine(0,px(4)); ImGui::SetNextItemWidth(px(90)); if (ImGui::SliderInt("##vol",&vol,-15,15,"Vol %d")) do_set_volume(vol); }
        ImGui::SameLine(0, px(14));
        { LiveVps vi=cap.decoder().vpsInfo(); if (vi.have) { ImGui::PushStyleColor(ImGuiCol_Text,ACCENT); ImGui::TextUnformatted(("VPS: "+vi.name+(vi.wssHave?fmt("  WSS: %d",vi.wssBits):"")).c_str()); ImGui::PopStyleColor(); ImGui::SameLine(0,px(10)); } }
        {
            bool gpuA = cap.decoder().gpuActive();
            ImGui::PushStyleColor(ImGuiCol_Text, gpuA?ACCENT:DIM);
            ImGui::TextUnformatted(gpuA?"\xe2\x9a\xa1 GPU: reading":cap.decoder().gpuFrames()?"\xe2\x9a\xa1 GPU: learning":"\xe2\x9a\xa1 GPU");
            ImGui::PopStyleColor();
        }

        // ---- Status / VBI info ----
        if (active || snap.frames > 0) {
            ImGui::PushStyleColor(ImGuiCol_Text, MUTED);
            ImGui::TextUnformatted(vbiInfoStr.empty() ? "VBI lines" : vbiInfoStr.c_str());
            ImGui::SameLine(0, px(14));
            ImGui::Text("%lld frames  %lld dropped  %.0f packets/s  %zu pages%s%s",
                (long long)snap.frames, (long long)snap.dropped, snap.packetsPerSecond, snap.list.size(),
                (snap.packets > 0 || snap.packetsPerSecond > 0) ? "  \xC2\xB7  " : "",
                (snap.packets > 0 || snap.packetsPerSecond > 0) ? teletext_level_name(snap.teletextLevel) : "");
            ImGui::PopStyleColor();
        }
        if (!statusMsg.empty()) { ImGui::PushStyleColor(ImGuiCol_Text,MUTED); ImGui::TextUnformatted(statusMsg.c_str()); ImGui::PopStyleColor(); }

        // ---- refresh ----
        if ((active||recording) && ImGui::GetTime() >= nextRefresh) refresh();

        // ---- main layout ----
        ImVec2 avail = ImGui::GetContentRegionAvail();
        float lw = avail.x * 0.42f;    // left column width (42%)
        float rw = avail.x - lw - px(8);

        // Left column: video → button row → VBI raster
        // Video: 4:3 within the left column width, capped at 45% of remaining height
        float vidW = lw, vidH_max = avail.y * 0.45f;
        float vidH = std::min(vidH_max, vidW * 3.0f / 4.0f);
        float vidActualW = vidH * 4.0f / 3.0f;  // may be narrower than lw

        ImVec2 p0 = ImGui::GetCursorScreenPos();

        // video
        Rc vidPane{p0.x, p0.y, p0.x + vidActualW, p0.y + vidH};
        draw_video(vidPane);

        // captions: to the right of the video at same height
        if (!snap.captions.empty() && vidActualW < lw - px(20)) {
            Rc capPane{p0.x + vidActualW + px(8), p0.y, p0.x + lw, p0.y + vidH};
            draw_captions_right(capPane);
        }

        // button row below video — use a child window so hit-testing works
        float btnY = p0.y + vidH + px(6);
        float btnH = px(28);
        ImGui::SetCursorScreenPos(ImVec2(p0.x, btnY));
        ImGui::BeginChild("##btnrow", ImVec2(lw, btnH), 0, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav);
        if (ImGui::Button("Lines\xe2\x80\xa6")) do_lines();
        ImGui::SameLine(0, px(6));
        {
            static const char *sn[]={"Line sync: VCR","Line sync: fast track","Line sync: free run"};
            ImGui::SetNextItemWidth(px(180));
            if (ImGui::BeginCombo("##sync2", sn[std::clamp(syncSel,0,2)])) { for (int i=0;i<3;i++) if (ImGui::Selectable(sn[i],syncSel==i)) do_set_sync(i); ImGui::EndCombo(); }
        }
        ImGui::SameLine(0, px(6));
        ImGui::BeginDisabled(saving);
        if (ImGui::Button("\xf0\x9f\x92\xbe Save pages")) do_save_pages();
        ImGui::EndDisabled();
        ImGui::SameLine(0, px(6));
        { size_t nF = cap.decoder().finds().size();
          ImGui::BeginDisabled(lastRecording.empty());
          if (ImGui::Button(nF?fmt("\xf0\x9f\x93\x81 Found (%zu)",nF).c_str():"\xf0\x9f\x93\x81 Found (0)")) do_services();
          ImGui::EndDisabled(); }
        ImGui::SameLine(0, px(6));
        { ImGui::BeginDisabled(lastRecording.empty());
          if (ImGui::Button("Services\xe2\x96\xbe")) do_services();
          ImGui::EndDisabled(); }
        ImGui::EndChild();

        float btnRowH = btnH + px(6);  // actual height consumed

        // VBI raster fills the rest of the left column — child window for correct hit-testing
        float rasterY = btnY + btnRowH;
        float rasterH = p0.y + avail.y - rasterY;
        ImGui::SetCursorScreenPos(ImVec2(p0.x, rasterY));
        ImGui::BeginChild("##raster", ImVec2(lw, rasterH), 0, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav);
        Rc rasterPane{ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y,
                      ImGui::GetCursorScreenPos().x + lw, ImGui::GetCursorScreenPos().y + rasterH};
        draw_raster_panel(rasterPane);
        ImGui::EndChild();

        // Right column
        ImGui::SetCursorScreenPos(ImVec2(p0.x + lw + px(8), p0.y));
        ImGui::BeginChild("##right", ImVec2(rw, avail.y), 0, ImGuiWindowFlags_NoScrollbar);
        ImVec2 rp = ImGui::GetCursorScreenPos();
        Rc rightPane{rp.x, rp.y, rp.x + (float)ImGui::GetContentRegionAvail().x, rp.y + (float)avail.y};
        draw_page_panel(rightPane);
        ImGui::EndChild();

        // right-click popup
        line_force_popup();
    }
};

} // namespace

void live_vbi_window()
{
    if (windowOpen) { ImGui::SetWindowFocus(titleLive); return; }
    auto w = std::make_unique<LiveWin>();
    w->title = titleLive;
    w->size = ImVec2(px(1400), px(900));
    windowOpen = true;
    add_window(std::move(w));
}

} // namespace xg
#endif
