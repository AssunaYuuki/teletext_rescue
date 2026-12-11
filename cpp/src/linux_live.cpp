#include "linux_live.h"
#include <linux/dvb/dmx.h>
#include <linux/videodev2.h>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <system_error>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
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

uint8_t rev8(uint8_t x)
{
    uint8_t r = 0;
    for (int i = 0; i < 8; i++) if (x & (1 << i)) r |= (uint8_t)(0x80 >> i);
    return r;
}

void deinterlace(const uint8_t* src, uint8_t* dst, int linesPerFrame, int lineBytes)
{
    int half = linesPerFrame / 2;
    for (int l = 0; l < linesPerFrame; ++l)
        memcpy(dst + ((l % 2) * half + l / 2) * lineBytes, src + l * lineBytes, (size_t)lineBytes);
}
} // namespace

std::vector<LinuxVbiDevice> LinuxLiveCapture::listDevices()
{
    std::vector<LinuxVbiDevice> out;
    for (int i = 0; i < 8; ++i) {
        char p[32];
        snprintf(p, sizeof p, "/dev/vbi%d", i);
        Device dev{open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC)};
        if (dev.fd < 0) continue;
        v4l2_capability cap{};
        if (!dev.query(VIDIOC_QUERYCAP, &cap)) continue;
        auto caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
        if (!(caps & V4L2_CAP_VBI_CAPTURE)) continue;
        LinuxVbiDevice d;
        d.path = p;
        d.name = (const char*)cap.card;
        d.streaming = !(caps & V4L2_CAP_READWRITE) && (caps & V4L2_CAP_STREAMING);
        out.push_back(std::move(d));
    }
    for (int a = 0; a < 4; ++a) {
        char p[64];
        snprintf(p, sizeof p, "/dev/dvb/adapter%d/demux0", a);
        struct stat st{};
        if (stat(p, &st) == 0) {
            LinuxVbiDevice d;
            d.path = p;
            d.name = "Linux DVB adapter " + std::to_string(a) + " (use " + d.path + ":<teletext_pid>)";
            d.dvb = true;
            out.push_back(std::move(d));
        }
    }
    return out;
}

bool LinuxLiveCapture::startDvb(const std::string& path, int pid, std::string& err)
{
    Device dev{open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC)};
    auto fail = [&](const char* what) { err = path + ": " + what; return false; };
    if (dev.fd < 0) return fail(strerror(errno));

    dmx_pes_filter_params flt{};
    flt.pid = (uint16_t)pid;
    flt.input = DMX_IN_FRONTEND;
    flt.output = DMX_OUT_TAP;
    flt.pes_type = DMX_PES_TELETEXT;
    flt.flags = DMX_IMMEDIATE_START;
    if (!dev.query(DMX_SET_PES_FILTER, &flt)) return fail(strerror(errno));

    VbiGeometry g = formatGeometry(VbiFormat::Saa713xPal);
    decoder_.reset(g);
    active_ = true;
    try {
        reader_ = std::thread([this, fd = dev.fd] {
            Device owned{fd};
            std::vector<uint8_t> buf(8192);
            std::vector<uint8_t> pes;
            pollfd p{fd, POLLIN, 0};
            auto processPes = [&](const uint8_t* b, size_t n) {
                if (n < 10 || b[0] != 0 || b[1] != 0 || b[2] != 1 || b[3] != 0xBD) return;
                size_t h = 9 + b[8];
                if (h >= n) return;
                uint8_t did = b[h];
                if (!((did >= 0x10 && did <= 0x1F) || (did >= 0x99 && did <= 0x9B))) return;
                std::vector<uint8_t> pkts;
                size_t i = h + 1;
                while (i + 2 <= n) {
                    int id = b[i], len = b[i + 1];
                    if (i + 2 + (size_t)len > n) break;
                    if ((id == 0x02 || id == 0x03) && len >= 44) {
                        for (int k = 0; k < 42; ++k) pkts.push_back(rev8(b[i + 4 + k]));
                    } else if (id == 0xC0 && len >= 44) {
                        for (int k = 0; k < 42; ++k) pkts.push_back((uint8_t)(~rev8(b[i + 4 + k])));
                    }
                    i += 2 + (size_t)len;
                }
                if (!pkts.empty()) decoder_.testPackets(pkts.data(), pkts.size());
            };
            while (active_) {
                int rc = poll(&p, 1, 100);
                if (rc < 0 && errno == EINTR) continue;
                if (rc < 0) { std::lock_guard lock(mu_); error_ = strerror(errno); break; }
                if (!rc) continue;
                ssize_t n = read(fd, buf.data(), buf.size());
                if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
                if (n <= 0) break;
                pes.insert(pes.end(), buf.data(), buf.data() + n);
                // Split on PES start code 00 00 01 BD
                for (;;) {
                    size_t s0 = std::string::npos;
                    for (size_t i = 0; i + 4 <= pes.size(); ++i)
                        if (pes[i] == 0 && pes[i + 1] == 0 && pes[i + 2] == 1 && pes[i + 3] == 0xBD) { s0 = i; break; }
                    if (s0 == std::string::npos) { if (pes.size() > 65536) pes.clear(); break; }
                    if (s0 > 0) pes.erase(pes.begin(), pes.begin() + (ptrdiff_t)s0);
                    if (pes.size() < 6) break;
                    size_t plen = ((size_t)pes[4] << 8) | pes[5];
                    if (plen > 0) {
                        size_t total = 6 + plen;
                        if (pes.size() < total) break;
                        processPes(pes.data(), total);
                        pes.erase(pes.begin(), pes.begin() + (ptrdiff_t)total);
                    } else {
                        size_t s1 = std::string::npos;
                        for (size_t i = 4; i + 4 <= pes.size(); ++i)
                            if (pes[i] == 0 && pes[i + 1] == 0 && pes[i + 2] == 1 && pes[i + 3] == 0xBD) { s1 = i; break; }
                        if (s1 == std::string::npos) break;
                        processPes(pes.data(), s1);
                        pes.erase(pes.begin(), pes.begin() + (ptrdiff_t)s1);
                    }
                }
            }
            active_ = false;
        });
        dev.fd = -1;
    } catch (const std::system_error& e) { active_ = false; return fail(e.what()); }
    recordable_ = false;
    return true;
}

bool LinuxLiveCapture::start(const std::string& path, std::string& err)
{
    stop();
    recordable_ = false;
    { std::lock_guard lock(mu_); error_.clear(); }

    // Linux DVB demux path: "/dev/dvb/adapter0/demux0:100" (optional :PID, decimal or 0x hex)
    if (path.find("/dev/dvb/") != std::string::npos) {
        std::string node = path;
        int pid = 0;
        size_t col = path.rfind(':');
        if (col != std::string::npos) {
            node = path.substr(0, col);
            pid = (int)strtol(path.substr(col + 1).c_str(), nullptr, 0);
        }
        if (pid <= 0 || pid > 0x1FFF) {
            err = path + ": specify teletext PID as /dev/dvb/adapterN/demux0:<PID>";
            return false;
        }
        return startDvb(node, pid, err);
    }

    Device dev{open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC)};
    if (dev.fd < 0) dev.fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    auto fail = [&](const char* what) { err = path + ": " + what; return false; };
    if (dev.fd < 0) return fail(strerror(errno));
    v4l2_capability cap{};
    if (!dev.query(VIDIOC_QUERYCAP, &cap)) return fail(strerror(errno));
    auto caps = cap.capabilities & V4L2_CAP_DEVICE_CAPS ? cap.device_caps : cap.capabilities;
    const bool hasRead = (caps & V4L2_CAP_READWRITE) != 0;
    const bool hasStream = (caps & V4L2_CAP_STREAMING) != 0;
    if (!(caps & V4L2_CAP_VBI_CAPTURE) || (!hasRead && !hasStream))
        return fail("requires a raw VBI node supporting read() or MMAP streaming (e.g. /dev/vbi0)");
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
    const bool useMmap = !hasRead && hasStream;
    try {
        reader_ = std::thread([this, fd = dev.fd, g, interleaved = bool(v.flags & V4L2_VBI_INTERLACED), useMmap] {
            Device owned{fd};
            std::vector<uint8_t> ordered(interleaved ? (size_t)g.frameBytes() : 0);
            auto failed = [&](const char* why) { std::lock_guard lock(mu_); error_ = why; };
            pollfd p{fd, POLLIN, 0};

            if (useMmap) {
                v4l2_requestbuffers req{};
                req.count = 4;
                req.type = V4L2_BUF_TYPE_VBI_CAPTURE;
                req.memory = V4L2_MEMORY_MMAP;
                if (!owned.query(VIDIOC_REQBUFS, &req) || req.count == 0) {
                    failed("V4L2 MMAP VIDIOC_REQBUFS failed");
                    active_ = false;
                    return;
                }
                struct MapBuf { void* ptr = MAP_FAILED; size_t len = 0; };
                std::vector<MapBuf> bufs(req.count);
                bool ok = true;
                for (uint32_t i = 0; i < req.count; ++i) {
                    v4l2_buffer b{};
                    b.type = V4L2_BUF_TYPE_VBI_CAPTURE;
                    b.memory = V4L2_MEMORY_MMAP;
                    b.index = i;
                    if (!owned.query(VIDIOC_QUERYBUF, &b)) { ok = false; break; }
                    bufs[i].len = b.length;
                    bufs[i].ptr = mmap(nullptr, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, b.m.offset);
                    if (bufs[i].ptr == MAP_FAILED) { ok = false; break; }
                    if (!owned.query(VIDIOC_QBUF, &b)) { ok = false; break; }
                }
                v4l2_buf_type bt = V4L2_BUF_TYPE_VBI_CAPTURE;
                if (ok && !owned.query(VIDIOC_STREAMON, &bt)) ok = false;
                if (!ok) {
                    failed("V4L2 MMAP stream setup failed");
                } else {
                    while (active_) {
                        int rc = poll(&p, 1, 100);
                        if (rc < 0 && errno == EINTR) continue;
                        if (rc < 0) { failed(strerror(errno)); break; }
                        if (!rc) continue;
                        if (p.revents & (POLLHUP | POLLNVAL)) { failed("VBI device disconnected"); break; }
                        v4l2_buffer b{};
                        b.type = V4L2_BUF_TYPE_VBI_CAPTURE;
                        b.memory = V4L2_MEMORY_MMAP;
                        if (!owned.query(VIDIOC_DQBUF, &b)) {
                            if (errno == EAGAIN) continue;
                            failed(strerror(errno));
                            break;
                        }
                        if (b.index < bufs.size() && (int)b.bytesused >= g.frameBytes()) {
                            const uint8_t* src = static_cast<const uint8_t*>(bufs[b.index].ptr);
                            if (interleaved) {
                                deinterlace(src, ordered.data(), g.linesPerFrame, g.lineBytes);
                                decoder_.push(ordered.data(), g.frameBytes());
                            } else {
                                decoder_.push(src, g.frameBytes());
                            }
                        }
                        owned.query(VIDIOC_QBUF, &b);
                    }
                    owned.query(VIDIOC_STREAMOFF, &bt);
                }
                for (auto& mb : bufs) if (mb.ptr != MAP_FAILED) munmap(mb.ptr, mb.len);
                active_ = false;
                return;
            }

            std::vector<uint8_t> frame((size_t)g.frameBytes());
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
                if (interleaved) deinterlace(frame.data(), ordered.data(), g.linesPerFrame, g.lineBytes);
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
