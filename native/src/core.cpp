#include "aqua/core.hpp"
namespace aqua {
    std::string_view version() noexcept { return "0.1.0"; }
    bool runtime_supported() noexcept { return false; } // Fail closed until validated.
}
