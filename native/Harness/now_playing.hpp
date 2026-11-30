#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

namespace aqua::harness {

struct NowPlayingInfo {
    bool available{false};
    std::string title;
    std::string artist;
};

class NowPlayingMonitor {
public:
    NowPlayingMonitor();
    ~NowPlayingMonitor();

    NowPlayingMonitor(const NowPlayingMonitor&) = delete;
    NowPlayingMonitor& operator=(const NowPlayingMonitor&) = delete;

    NowPlayingInfo snapshot() const;

private:
    void worker();

    mutable std::mutex mutex_;
    NowPlayingInfo info_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

} // namespace aqua::harness
