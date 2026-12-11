#pragma once
#include "live.h"
#include <string>
#include <vector>

struct LinuxVbiDevice {
    std::string path;   // e.g. "/dev/vbi0" or "/dev/dvb/adapter0/demux0"
    std::string name;   // driver card name or DVB adapter label
    bool streaming = false;
    bool dvb = false;
};

// Linux V4L2 raw VBI (read() and MMAP streaming) and Linux DVB demux live capture interface.
// start/stop are called by the owner thread.
class LinuxLiveCapture {
public:
    ~LinuxLiveCapture() { stop(); }
    static std::vector<LinuxVbiDevice> listDevices();
    bool start(const std::string& device, std::string& err);
    void stop();
    bool running() const { return active_; }
    bool record(const std::string& path, std::string& err);
    std::string error() const { std::lock_guard lock(mu_); return error_; }
    LiveDecoder& decoder() { return decoder_; }
private:
    bool startDvb(const std::string& path, int pid, std::string& err);
    LiveDecoder decoder_;
    std::thread reader_;
    std::atomic<bool> active_{false};
    bool recordable_ = false;  // negotiated layout, accessed by the owner thread
    mutable std::mutex mu_;
    std::string error_;
};
