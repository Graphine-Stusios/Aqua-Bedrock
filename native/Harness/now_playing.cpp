#include "now_playing.hpp"

#include <Windows.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>

#include <chrono>

namespace aqua::harness {
namespace {

std::string to_utf8(const winrt::hstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(
        CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()),
        nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()),
        result.data(), size, nullptr, nullptr);
    return result;
}

} // namespace

NowPlayingMonitor::NowPlayingMonitor()
    : thread_(&NowPlayingMonitor::worker, this) {}

NowPlayingMonitor::~NowPlayingMonitor() {
    stop_.store(true, std::memory_order_relaxed);
    if (thread_.joinable()) thread_.join();
}

NowPlayingInfo NowPlayingMonitor::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return info_;
}

void NowPlayingMonitor::worker() {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);

    while (!stop_.load(std::memory_order_relaxed)) {
        NowPlayingInfo next{};
        try {
            const auto manager = winrt::Windows::Media::Control::
                GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
            if (manager) {
                const auto session = manager.GetCurrentSession();
                if (session) {
                    const auto props = session.TryGetMediaPropertiesAsync().get();
                    if (props) {
                        next.title = to_utf8(props.Title());
                        next.artist = to_utf8(props.Artist());
                        next.source_app = to_utf8(session.SourceAppUserModelId());
                        next.available = !next.title.empty();
                    }
                }
            }
        } catch (...) {
            next = {};
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            info_ = std::move(next);
        }

        for (int i = 0; i < 10 && !stop_.load(std::memory_order_relaxed); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    winrt::uninit_apartment();
}

} // namespace aqua::harness
