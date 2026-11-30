#pragma once

#include <cstdint>
#include <string_view>

namespace aqua::input {

enum class EventType {
    pointer_move,
    pointer_down,
    pointer_up,
    scroll,
    key_down,
    key_up,
    text_input
};

enum class MouseButton {
    none,
    left,
    right
};

enum class Key {
    other,
    escape,
    enter,
    backspace,
    tab
};

struct Event {
    EventType type{};
    MouseButton button{MouseButton::none};
    Key key{Key::other};
    float x{};
    float y{};
    float scroll_delta{};
    std::uint32_t key_code{};
    bool control{};
    bool alt{};
    bool shift{};
    std::string_view text;
};

} // namespace aqua::input
