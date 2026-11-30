#pragma once

#include <Windows.h>

#include <array>
#include <cstring>
#include <string>
#include <string_view>

namespace aqua::telemetry {

struct PresentTelemetryIpc {
    volatile LONG sequence{};
    std::array<char, 256> message{};
};

inline void publish_present_telemetry(PresentTelemetryIpc& ipc,
                                      std::string_view message) noexcept {
    InterlockedIncrement(&ipc.sequence);
    const auto maximum_length = ipc.message.size() - 1;
    const auto length = message.size() < maximum_length
        ? message.size() : maximum_length;
    std::memcpy(ipc.message.data(), message.data(), length);
    ipc.message[length] = '\0';
    MemoryBarrier();
    InterlockedIncrement(&ipc.sequence);
}

inline bool read_present_telemetry(const PresentTelemetryIpc& ipc,
                                   std::string& message,
                                   LONG* stable_sequence = nullptr) {
    std::array<char, 256> snapshot{};
    for (int attempt = 0; attempt < 3; ++attempt) {
        const LONG before = InterlockedCompareExchange(
            const_cast<volatile LONG*>(&ipc.sequence), 0, 0);
        if ((before & 1) != 0) continue;
        std::memcpy(snapshot.data(), ipc.message.data(), snapshot.size());
        MemoryBarrier();
        const LONG after = InterlockedCompareExchange(
            const_cast<volatile LONG*>(&ipc.sequence), 0, 0);
        if (before == after && (after & 1) == 0) {
            message.assign(snapshot.data());
            if (stable_sequence != nullptr) *stable_sequence = after;
            return true;
        }
    }
    return false;
}

} // namespace aqua::telemetry
