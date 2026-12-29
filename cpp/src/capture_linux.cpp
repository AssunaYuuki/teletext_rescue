// Live raw VBI capture on Linux:
//   - V4L2 raw VBI devices (/dev/vbi0 .. /dev/vbi7) via <linux/videodev2.h>
//     (bttv, saa7134, cx88, cx23885, ivtv, cx18, em28xx, ...)
//   - Linux DVB demux devices (/dev/dvb/adapterN/demux0) via <linux/dvb/dmx.h>
//   - Replay of recorded .vbi files at TV frame rate (same interface as src/capture.cpp on Windows)
#include "capture.h"
#include "t42replay.h"
#include "pal18.h"
#include "ui/util.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

#ifdef __linux__
#include <errno.h>
#include <fcntl.h>
#include <linux/dvb/dmx.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

// Standard bits compatible with captureStandards() across platforms
constexpr long kStdNtscM   = 0x00000001;
constexpr long kStdPalB    = 0x00000010;
constexpr long kStdPalG    = 0x00000040;
constexpr long kStdPalI    = 0x00000100;
constexpr long kStdPalDK   = 0x00000020;
constexpr long kStdSecamDK = 0x00002000;
constexpr long kStdSecamL  = 0x00008000;

#ifdef __linux__
int xioctl(int fd, unsigned long req, void* arg)
{
    int r;
    do { r = ioctl(fd, req, arg); } while (r == -1 && errno == EINTR);
    return r;
}

v4l2_std_id toV4l2Std(long bit)
{
    switch (bit) {
    case kStdNtscM:   return V4L2_STD_NTSC_M;
    case kStdPalB:    return V4L2_STD_PAL_B;
    case kStdPalG:    return V4L2_STD_PAL_G;
    case kStdPalI:    return V4L2_STD_PAL_I;
    case kStdPalDK:   return V4L2_STD_PAL_DK;
    case kStdSecamDK: return V4L2_STD_SECAM_DK;
    case kStdSecamL:  return V4L2_STD_SECAM_L;
    default:          return V4L2_STD_PAL_B;
    }
}

long fromV4l2Std(v4l2_std_id id)
{
    if (id & V4L2_STD_NTSC)     return kStdNtscM;
    if (id & V4L2_STD_SECAM_L)  return kStdSecamL;
    if (id & V4L2_STD_SECAM_DK) return kStdSecamDK;
    if (id & V4L2_STD_PAL_DK)   return kStdPalDK;
    if (id & V4L2_STD_PAL_I)    return kStdPalI;
    if (id & V4L2_STD_PAL_G)    return kStdPalG;
    return kStdPalB;
}

long maskFromV4l2Std(v4l2_std_id id)
{
    long m = 0;
    if (id & V4L2_STD_NTSC)     m |= kStdNtscM;
    if (id & V4L2_STD_PAL_B)    m |= kStdPalB;
    if (id & V4L2_STD_PAL_G)    m |= kStdPalG;
    if (id & V4L2_STD_PAL_I)    m |= kStdPalI;
    if (id & V4L2_STD_PAL_DK)   m |= kStdPalDK;
    if (id & V4L2_STD_SECAM_DK) m |= kStdSecamDK;
    if (id & V4L2_STD_SECAM_L)  m |= kStdSecamL;
    return m ? m : (kStdPalB | kStdSecamDK | kStdNtscM);
}

// European CCIR / OIRT channel -> frequency in MHz (for V4L2 tuner VIDIOC_S_FREQUENCY)
double channelFreqMHz(long ch, bool ntsc)
{
    if (ntsc) {
        if (ch >= 2 && ch <= 4)  return 55.25 + (ch - 2) * 6.0;
        if (ch >= 5 && ch <= 6)  return 77.25 + (ch - 5) * 6.0;
        if (ch >= 7 && ch <= 13) return 175.25 + (ch - 7) * 6.0;
        if (ch >= 14 && ch <= 69) return 471.25 + (ch - 14) * 6.0;
        return 55.25;
    }
    if (ch >= 2 && ch <= 4)  return 48.25 + (ch - 2) * 7.0;
    if (ch >= 5 && ch <= 12) return 175.25 + (ch - 5) * 7.0;
    if (ch >= 21 && ch <= 69) return 471.25 + (ch - 21) * 8.0;
    return 175.25;
}

struct LinuxDevEntry {
    std::string path;
    std::string name;
    bool vbi = false;
    bool dvb = false;
};

std::vector<LinuxDevEntry> scanLinuxDevices()
{
    std::vector<LinuxDevEntry> out;
    for (int i = 0; i < 8; i++) {
        std::string p = fmt("/dev/vbi%d", i);
        int fd = ::open(p.c_str(), O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        v4l2_capability cap{};
        if (xioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
            uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
            bool ok = (caps & V4L2_CAP_VBI_CAPTURE) != 0;
            std::string label = fmt("%s (%s)", (const char*)cap.card, p.c_str());
            out.push_back({p, label, ok, false});
        }
        ::close(fd);
    }
    for (int a = 0; a < 4; a++) {
        std::string p = fmt("/dev/dvb/adapter%d/demux0", a);
        struct stat st{};
        if (stat(p.c_str(), &st) == 0) {
            out.push_back({p, fmt("Linux DVB adapter %d (%s)", a, p.c_str()), true, true});
        }
    }
    return out;
}
#endif

} // namespace

std::vector<CaptureDeviceInfo> captureDevices()
{
    std::vector<CaptureDeviceInfo> out;
#ifdef __linux__
    for (const auto& d : scanLinuxDevices()) out.push_back({d.name, d.vbi});
#endif
    return out;
}

std::vector<std::string> audioInputs() { return {}; }

const std::vector<CaptureStandard>& captureStandards()
{
    static const std::vector<CaptureStandard> kStd = {
        {kStdPalB,    "PAL B"},
        {kStdPalG,    "PAL G"},
        {kStdPalI,    "PAL I"},
        {kStdPalDK,   "PAL D/K"},
        {kStdSecamDK, "SECAM D/K"},
        {kStdSecamL,  "SECAM L"},
        {kStdNtscM,   "NTSC M"},
    };
    return kStd;
}

struct Capture::Impl {
    bool opened = false;
    bool isFile = false;
    bool isDvb = false;
    std::atomic<bool> run{false};
    std::atomic<int64_t> fields{0}, lostFields{0}, loops{0};
    std::thread th;

    std::string devPath;
    int fd = -1;
    std::unique_ptr<T42Replay> t42;
    VbiFile vf;

    VbiGeometry geom;
    VbiFormat wantLayout = VbiFormat::Unknown;
    VbiFormat connLayout = VbiFormat::Unknown;
    std::string vbiInfoStr;

    std::vector<std::string> inputNames;
    std::vector<bool> inputTuner;
    int curInput = 0;
    long curStd = kStdPalB;
    long suppStd = kStdPalB | kStdSecamDK | kStdNtscM;
    bool tuner = false;
    long curChan = 21;
    int wantFirstLine = 0, wantLastLine = 0;
    int connFirstLine = 0, connLastLine = 0;
    bool interlaced = false;
    int v4l2Count[2] = {0, 0};
    int v4l2Start[2] = {0, 0};
    uint32_t v4l2Spl = 0;
    uint32_t v4l2Rate = 0;
    std::string audioSrc;
    bool muted = false;

#ifdef __linux__
    bool queryV4l2Format(std::string& err)
    {
        if (fd < 0) return false;
        v4l2_format f{};
        f.type = V4L2_BUF_TYPE_VBI_CAPTURE;
        if (xioctl(fd, VIDIOC_G_FMT, &f) != 0) {
            err = fmt("VIDIOC_G_FMT failed: %s", strerror(errno));
            return false;
        }
        if (wantFirstLine > 0 && wantLastLine >= wantFirstLine) {
            int cnt = wantLastLine - wantFirstLine + 1;
            bool pal = (curStd != kStdNtscM);
            f.fmt.vbi.start[0] = wantFirstLine;
            f.fmt.vbi.start[1] = wantFirstLine + (pal ? 313 : 263);
            f.fmt.vbi.count[0] = cnt;
            f.fmt.vbi.count[1] = cnt;
            xioctl(fd, VIDIOC_S_FMT, &f);
            xioctl(fd, VIDIOC_G_FMT, &f);
        }
        const auto& v = f.fmt.vbi;
        v4l2Spl = v.samples_per_line;
        v4l2Rate = v.sampling_rate;
        v4l2Start[0] = v.start[0];
        v4l2Start[1] = v.start[1];
        v4l2Count[0] = (int)v.count[0];
        v4l2Count[1] = (int)v.count[1];
        interlaced = (v.flags & V4L2_VBI_INTERLACED) != 0;
        connFirstLine = v4l2Start[0];
        connLastLine = v4l2Start[0] + std::max(0, v4l2Count[0] - 1);

        bool pal = (curStd != kStdNtscM) || (v4l2Start[1] > 290);
        int perField = std::max(v4l2Count[0], v4l2Count[1]);
        if (perField <= 0 || v4l2Spl == 0 || v4l2Rate == 0) {
            err = "V4L2 driver returned empty VBI geometry";
            return false;
        }

        geom = VbiGeometry{};
        geom.pal = pal;
        geom.fmt = 0;   // 8-bit unsigned samples
        geom.samplesPerLine = (int)v4l2Spl;
        geom.validSamples = (int)v4l2Spl;
        geom.lineBytes = (int)v4l2Spl;
        geom.storedPerField = perField;
        geom.linesPerFrame = v4l2Count[0] + v4l2Count[1];
        geom.lineRate = pal ? 15625.0 : (15734.265734);
        geom.lineSamples = (double)v4l2Rate / geom.lineRate;
        geom.fastRate = pal ? 444.0 : 364.0;
        geom.firstLine = v4l2Start[0];
        geom.tvFirst[0] = v4l2Start[0];
        geom.tvFirst[1] = v4l2Start[1] ? v4l2Start[1] : (v4l2Start[0] + (pal ? 313 : 263));
        geom.format = wantLayout != VbiFormat::Unknown ? wantLayout : (pal ? VbiFormat::Saa713xPal : VbiFormat::Bt8x8);
        connLayout = geom.format;

        vbiInfoStr = fmt("V4L2 lines %d-%d / %d-%d, %.2f MHz, %u samples%s",
                         v4l2Start[0], v4l2Start[0] + std::max(0, v4l2Count[0] - 1),
                         v4l2Start[1], v4l2Start[1] + std::max(0, v4l2Count[1] - 1),
                         v4l2Rate / 1e6, v4l2Spl, interlaced ? " (interlaced)" : "");
        return true;
    }
#endif
};

Capture::Capture() : d(new Impl) {}
Capture::~Capture() { close(); }

bool Capture::open(int index, std::string& err)
{
    close();
#ifdef __linux__
    auto devs = scanLinuxDevices();
    if (index < 0 || index >= (int)devs.size()) { err = "invalid capture device index"; return false; }
    const auto& dev = devs[index];
    d->devPath = dev.path;
    d->isDvb = dev.dvb;
    if (dev.dvb) {
        d->fd = ::open(dev.path.c_str(), O_RDWR | O_NONBLOCK);
        if (d->fd < 0) { err = fmt("cannot open %s: %s", dev.path.c_str(), strerror(errno)); return false; }
        d->vbiInfoStr = "Linux DVB demux (" + dev.path + ")";
        d->opened = true;
        return true;
    }
    d->fd = ::open(dev.path.c_str(), O_RDWR | O_NONBLOCK);
    if (d->fd < 0) d->fd = ::open(dev.path.c_str(), O_RDONLY | O_NONBLOCK);
    if (d->fd < 0) {
        err = fmt("cannot open %s: %s", dev.path.c_str(), strerror(errno));
        return false;
    }
    // Enumerate video inputs
    d->inputNames.clear(); d->inputTuner.clear();
    for (uint32_t i = 0; i < 16; i++) {
        v4l2_input inp{}; inp.index = i;
        if (xioctl(d->fd, VIDIOC_ENUMINPUT, &inp) != 0) break;
        d->inputNames.push_back((const char*)inp.name);
        d->inputTuner.push_back(inp.type == V4L2_INPUT_TYPE_TUNER);
        if (inp.type == V4L2_INPUT_TYPE_TUNER) d->tuner = true;
    }
    int curIn = 0;
    if (xioctl(d->fd, VIDIOC_G_INPUT, &curIn) == 0) d->curInput = curIn;

    v4l2_std_id stdId = 0;
    if (xioctl(d->fd, VIDIOC_G_STD, &stdId) == 0) d->curStd = fromV4l2Std(stdId);
    v4l2_standard st{};
    v4l2_std_id allStd = 0;
    for (st.index = 0; xioctl(d->fd, VIDIOC_ENUMSTD, &st) == 0; st.index++) allStd |= st.id;
    d->suppStd = maskFromV4l2Std(allStd);

    if (!d->queryV4l2Format(err)) { ::close(d->fd); d->fd = -1; return false; }
    d->opened = true;
    return true;
#else
    (void)index;
    err = "hardware VBI capture is supported on Windows (DirectShow) and Linux (V4L2 / DVB); use Open .vbi file to replay recordings";
    return false;
#endif
}

bool Capture::isT42() const { return d->t42 != nullptr; }

bool Capture::openFile(const std::string& path, std::string& err, VbiFormat force)
{
    close();
    if (ends_with_i(path, ".t42")) {
        auto stream = std::make_unique<T42Replay>();
        if (!stream->open(path, err)) return false;
        d->geom = stream->geom; d->vbiInfoStr = stream->info;
        d->opened = d->isFile = true;
        d->t42 = std::move(stream);
        return true;
    }
    if (force == VbiFormat::Unknown && !exists(path + ".info") && confirmedPal18(path))
        force = VbiFormat::Cx23885Pal;
    if (force == VbiFormat::Unknown && !exists(path + ".info")) {
        int64_t size = 0;
        if (FILE* f = fopen(path.c_str(), "rb")) { fseeko(f, 0, SEEK_END); size = ftello(f); fclose(f); }
        const auto left = formatsBySamples(path, candidateFormats(size));
        if (!left.empty()) force = left[0];
    }
    if (!d->vf.open(path, err, force)) return false;
    d->geom = d->vf.geom();
    d->isFile = true;
    d->opened = true;
    d->connLayout = d->geom.format;
    d->vbiInfoStr = fmt("file: %s, %d lines/frame, %d samples/line",
                        formatName(d->geom.format), d->geom.linesPerFrame, d->geom.samplesPerLine);
    return true;
}

bool Capture::isFile() const { return d->isFile; }
int64_t Capture::loops() const { return d->loops.load(); }

void Capture::close()
{
    stop();
#ifdef __linux__
    if (d->fd >= 0) { ::close(d->fd); d->fd = -1; }
#endif
    d->vf.close();
    d->t42.reset();
    d->opened = false;
    d->isFile = false;
    d->isDvb = false;
}

bool Capture::isOpen() const { return d->opened; }
std::vector<std::string> Capture::inputs() const { return d->inputNames; }
int Capture::input() const { return d->curInput; }

bool Capture::setInput(int i)
{
#ifdef __linux__
    if (d->fd < 0 || d->isDvb || i < 0 || i >= (int)d->inputNames.size()) return false;
    if (xioctl(d->fd, VIDIOC_S_INPUT, &i) != 0) return false;
    d->curInput = i;
    return true;
#else
    (void)i; return false;
#endif
}

bool Capture::isTunerInput(int i) const { return i >= 0 && i < (int)d->inputTuner.size() && d->inputTuner[i]; }
long Capture::standard() const { return d->curStd; }
long Capture::standards() const { return d->suppStd; }

bool Capture::setStandard(long bit)
{
#ifdef __linux__
    if (d->fd < 0 || d->isDvb) return false;
    v4l2_std_id id = toV4l2Std(bit);
    if (xioctl(d->fd, VIDIOC_S_STD, &id) != 0) return false;
    d->curStd = bit;
    std::string e;
    d->queryV4l2Format(e);
    return true;
#else
    (void)bit; return false;
#endif
}

bool Capture::hasTuner() const { return d->tuner; }
long Capture::channel() const { return d->curChan; }

bool Capture::setChannel(long ch)
{
#ifdef __linux__
    if (d->fd < 0 || !d->tuner) return false;
    v4l2_tuner t{}; t.index = 0;
    if (xioctl(d->fd, VIDIOC_G_TUNER, &t) != 0) return false;
    double mhz = channelFreqMHz(ch, d->curStd == kStdNtscM);
    double step = (t.capability & V4L2_TUNER_CAP_LOW) ? 16000.0 : 16.0;
    v4l2_frequency fq{};
    fq.tuner = 0;
    fq.type = V4L2_TUNER_ANALOG_TV;
    fq.frequency = (uint32_t)(mhz * step + 0.5);
    if (xioctl(d->fd, VIDIOC_S_FREQUENCY, &fq) != 0) return false;
    d->curChan = ch;
    return true;
#else
    (void)ch; return false;
#endif
}

bool Capture::locked() const
{
#ifdef __linux__
    if (d->fd < 0 || !d->tuner) return true;
    v4l2_tuner t{}; t.index = 0;
    if (xioctl(d->fd, VIDIOC_G_TUNER, &t) == 0) return t.signal > 0;
#endif
    return d->opened;
}

std::vector<std::pair<int, int>> Capture::pictureSizes() const { return {}; }
void Capture::setPictureSize(int, int) {}
void Capture::setLayout(VbiFormat f) { d->wantLayout = f; if (f != VbiFormat::Unknown) { d->geom.format = f; d->connLayout = f; } }
VbiFormat Capture::layout() const { return d->connLayout; }
VbiFormat Capture::wantedLayout() const { return d->wantLayout; }
std::pair<int, int> Capture::pictureSize() const { return {0, 0}; }
void Capture::setVbiLines(int first, int last) { d->wantFirstLine = first; d->wantLastLine = last; }
std::pair<int, int> Capture::vbiLines() const { return {d->connFirstLine, d->connLastLine}; }
bool Capture::bt8x8() const { return false; }
int Capture::syncMode(int) const { return -1; }
bool Capture::setSyncMode(int, int) { return false; }
bool Capture::cardAudio() const { return false; }
void Capture::setAudio(const std::string& s) { d->audioSrc = s; }
const std::string& Capture::audio() const { return d->audioSrc; }
bool Capture::audioPlaying() const { return false; }
LiveSound Capture::soundStatus(bool) const { return {}; }
void Capture::setMute(bool m) { d->muted = m; }
bool Capture::muted() const { return d->muted; }

bool Capture::run(std::string& err)
{
    if (!d->opened) { err = "capture device not opened"; return false; }
    if (d->run.load()) return true;
    d->run = true;
    d->fields = 0;
    d->lostFields = 0;
    d->loops = 0;

    if (d->isFile) {
        d->th = std::thread([this]() {
            if (d->t42) return d->t42->play(d->run, d->fields, d->loops, onPackets);
            const double fps = d->geom.pal ? 25.0 : (30000.0 / 1001.0);
            const auto period = std::chrono::microseconds((int64_t)(1e6 / fps));
            std::vector<uint8_t> buf;
            int64_t f = 0;
            auto nextT = std::chrono::steady_clock::now();
            while (d->run.load()) {
                if (d->vf.read(f, 1, buf) <= 0) {
                    f = 0;
                    d->loops++;
                    continue;
                }
                d->fields += 2;
                if (onFrame && !buf.empty()) onFrame(buf.data());
                f++;
                if (f >= d->geom.frames) { f = 0; d->loops++; }
                nextT += period;
                auto now = std::chrono::steady_clock::now();
                if (nextT > now) std::this_thread::sleep_until(nextT);
                else nextT = now;
            }
        });
        return true;
    }

#ifdef __linux__
    if (d->isDvb) {
        err = "Linux DVB live stream: select a V4L2 /dev/vbi* device for raw VBI capture, or open a recorded .ts file";
        d->run = false;
        return false;
    }
    d->th = std::thread([this]() {
        const size_t frameSz = (size_t)d->geom.frameBytes();
        std::vector<uint8_t> raw(frameSz), deint(frameSz);
        while (d->run.load()) {
            pollfd pfd{};
            pfd.fd = d->fd;
            pfd.events = POLLIN;
            int pr = ::poll(&pfd, 1, 200);
            if (pr <= 0) continue;
            size_t got = 0;
            while (got < frameSz && d->run.load()) {
                ssize_t n = ::read(d->fd, raw.data() + got, frameSz - got);
                if (n > 0) got += (size_t)n;
                else if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
                    pollfd p2{d->fd, POLLIN, 0};
                    if (::poll(&p2, 1, 100) <= 0) break;
                } else break;
            }
            if (got != frameSz) { d->lostFields++; continue; }
            d->fields += 2;
            const uint8_t* outPtr = raw.data();
            if (d->interlaced && d->v4l2Count[0] == d->v4l2Count[1]) {
                // De-interlace alternating F1/F2 lines into [F1 lines..., F2 lines...]
                const size_t lb = (size_t)d->geom.lineBytes;
                const int per = d->v4l2Count[0];
                for (int i = 0; i < per; i++) {
                    memcpy(deint.data() + (size_t)i * lb, raw.data() + (size_t)(2 * i) * lb, lb);
                    memcpy(deint.data() + (size_t)(per + i) * lb, raw.data() + (size_t)(2 * i + 1) * lb, lb);
                }
                outPtr = deint.data();
            }
            if (onFrame) onFrame(outPtr);
        }
    });
    return true;
#else
    err = "not supported on this platform";
    d->run = false;
    return false;
#endif
}

void Capture::stop()
{
    d->run = false;
    if (d->th.joinable()) d->th.join();
}

bool Capture::running() const { return d->run.load(); }
const VbiGeometry& Capture::geom() const { return d->geom; }
std::string Capture::vbiInfo() const { return d->vbiInfoStr; }
int64_t Capture::fields() const { return d->fields.load(); }
int64_t Capture::lostFields() const { return d->lostFields.load(); }
