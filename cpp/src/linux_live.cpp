#include "linux_live.h"
#include <linux/videodev2.h>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace {
struct Device {
    int fd;
    ~Device() { if (fd >= 0) close(fd); }
    bool query(unsigned long request, void* arg) const {
        int rc;
        do { rc = ioctl(fd, request, arg); } while (rc < 0 && errno == EINTR);
        return rc == 0;
    }
};
}

bool LinuxLiveCapture::start(const std::string& path, std::string& err)
{
    stop();
    recordable_ = false;
    { std::lock_guard lock(mu_); error_.clear(); }
    Device dev{open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)};
    auto fail = [&](const char* what) { err = path + ": " + what; return false; };
    if (dev.fd < 0) return fail(strerror(errno));
    v4l2_capability cap{};
    if (!dev.query(VIDIOC_QUERYCAP, &cap)) return fail(strerror(errno));
    auto caps = cap.capabilities & V4L2_CAP_DEVICE_CAPS ? cap.device_caps : cap.capabilities;
    if (!(caps & V4L2_CAP_VBI_CAPTURE) || !(caps & V4L2_CAP_READWRITE))
        return fail("requires a raw VBI node supporting read() (e.g. /dev/vbi0)");
    v4l2_format fmt{};
    fmt.type = V4L2_BUF_TYPE_VBI_CAPTURE;
    if (!dev.query(VIDIOC_G_FMT, &fmt)) return fail(strerror(errno));
    const auto& v = fmt.fmt.vbi;
    // The decoder has 64 line slots and expects two equal, field-sequential halves.
    if (v.sample_format != V4L2_PIX_FMT_GREY || v.count[0] != v.count[1] ||
        !v.count[0] || v.count[0] > 32 || v.samples_per_line < 128 || v.samples_per_line > 8192 ||
        v.sampling_rate < 1000000 || v.sampling_rate > 100000000 || (v.flags & V4L2_VBI_UNSYNC))
        return fail("unsupported VBI layout (requires synchronized, equal fields of 8-bit GREY samples)");
    v4l2_std_id stdId{};
    if (!dev.query(VIDIOC_G_STD, &stdId)) return fail("cannot determine the selected analog TV standard");
    bool pal = stdId & V4L2_STD_625_50;
    if (pal == bool(stdId & V4L2_STD_525_60)) return fail("select a 525/60 or 625/50 standard first");
    VbiGeometry g;
    g.pal = pal;
    g.lineRate = pal ? 15625.0 : 15734.264;
    g.fastRate = pal ? 444 : 364;
    g.lineSamples = v.sampling_rate / g.lineRate;
    g.samplesPerLine = g.validSamples = g.lineBytes = v.samples_per_line;
    g.linesPerFrame = 2 * v.count[0];
    const int fieldBoundary = pal ? 313 : 263;
    const int frameLines = pal ? 625 : 525;
    const int lastOffset = (int)v.count[0] - 1;
    if (v.start[0] < 1 || v.start[0] > fieldBoundary - lastOffset ||
        v.start[1] <= fieldBoundary || v.start[1] > frameLines - lastOffset)
        return fail("VBI driver did not supply usable field start lines");
    g.firstLine = g.tvFirst[0] = v.start[0];
    g.tvFirst[1] = v.start[1];
    // Use a recording preset only for a matching layout; live slicing uses the actual geometry.
    for (int i = 1; i < int(VbiFormat::Count); ++i) {
        auto p = formatGeometry(VbiFormat(i));
        if (!p.fmt && p.pal == pal && !p.skipLines && p.lineBytes == g.lineBytes &&
            p.linesPerFrame == g.linesPerFrame && g.firstLine < 40 &&
            v.start[1] == g.firstLine + fieldBoundary &&
            std::abs(p.lineSamples - g.lineSamples) < 0.01) {
            if (g.format == VbiFormat::Unknown || p.firstLine == g.firstLine) g.format = p.format;
            if (p.firstLine == g.firstLine) break;
        }
    }
    decoder_.reset(g);
    active_ = true;
    try {
        reader_ = std::thread([this, fd=dev.fd, g, interleaved=bool(v.flags & V4L2_VBI_INTERLACED)] {
            Device owned{fd};
            std::vector<uint8_t> frame(g.frameBytes()), ordered(interleaved ? frame.size() : 0);
            auto failed = [&](const char* why) { std::lock_guard lock(mu_); error_ = why; };
            pollfd p{fd, POLLIN, 0};
            while (active_) {
                int rc = poll(&p, 1, 100);
                if (rc < 0 && errno == EINTR) continue;
                if (rc < 0) { failed(strerror(errno)); break; }
                if (!rc) continue;
                if (p.revents & (POLLHUP | POLLNVAL)) { failed("VBI device disconnected"); break; }
                auto n = read(fd, frame.data(), frame.size());
                if (n < 0 && errno == EINTR) continue;
                if (n < 0 && errno == EAGAIN && !(p.revents & POLLERR)) continue;
                if (n != ssize_t(frame.size())) {
                    failed(n < 0 ? strerror(errno) : "incomplete raw VBI frame; check the device format");
                    break;
                }
                if (interleaved) {
                    int half = g.linesPerFrame / 2;
                    for (int l = 0; l < g.linesPerFrame; ++l)
                        memcpy(ordered.data() + ((l % 2) * half + l / 2) * g.lineBytes,
                               frame.data() + l * g.lineBytes, g.lineBytes);
                }
                decoder_.push(interleaved ? ordered.data() : frame.data(), g.frameBytes());
            }
            active_ = false;
        });
        dev.fd = -1; // reader owns the descriptor
    } catch (const std::system_error& e) { active_ = false; return fail(e.what()); }
    recordable_ = g.format != VbiFormat::Unknown;
    return true;
}

void LinuxLiveCapture::stop()
{
    active_ = false;
    if (reader_.joinable()) reader_.join();
    decoder_.stopWorker(true);
}

bool LinuxLiveCapture::record(const std::string& path, std::string& err)
{
    if (!path.empty()) {
        if (!running()) { err = "the VBI device is not running"; return false; }
        if (!recordable_) {
            err = "the current raw VBI layout has no recording format in Teletext Rescue";
            return false;
        }
    }
    return decoder_.record(path, err);
}
