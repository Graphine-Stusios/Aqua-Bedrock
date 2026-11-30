#pragma once

#include "aqua/hud_module_registry.hpp"
#include "aqua/hud_studio.hpp"
#include "aqua/module_registry.hpp"

#include <string>

namespace aqua::harness {

bool register_harness_modules(modules::ModuleRegistry& modules,
                              modules::HudModuleRegistry& hud_modules,
                              ui::HudStudio& hud_layout,
                              std::string& error);

} // namespace aqua::harness
