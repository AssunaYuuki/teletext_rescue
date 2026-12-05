#pragma once
#include "live.h"

// Linux V4L2 raw VBI read interface. start/stop are called by the owner thread.
class LinuxLiveCapture {
public:
    ~LinuxLiveCapture() { stop(); }
    bool start(const std::string& device, std::string& err);
    void stop();
    bool running() const { return active_; }
    std::string error() const { std::lock_guard lock(mu_); return error_; }
    LiveDecoder& decoder() { return decoder_; }
private:
    LiveDecoder decoder_;
    std::thread reader_;
    std::atomic<bool> active_{false};
    mutable std::mutex mu_;
    std::string error_;
};
