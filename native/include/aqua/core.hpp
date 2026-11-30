#pragma once
#include <string_view>
namespace aqua {
    // Phase 1 native boundary. Keep game-specific integration out of this
    // library until target builds and supported extension points are verified.
    std::string_view version() noexcept;
    bool runtime_supported() noexcept;
}
