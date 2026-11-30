#pragma once

#include "aqua/clickgui.hpp"
#include "aqua/module_registry.hpp"

#include <filesystem>
#include <string>

namespace aqua::harness {

struct ConfigResult {
    bool ok{};
    bool file_found{};
    std::string message;
};

class ConfigStore {
public:
    explicit ConfigStore(std::filesystem::path path);

    ConfigResult save(const modules::ModuleRegistry& modules, const ui::ClickGui& gui) const;
    ConfigResult load(modules::ModuleRegistry& modules, ui::ClickGui& gui) const;
    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

} // namespace aqua::harness
