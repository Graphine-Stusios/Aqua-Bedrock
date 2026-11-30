#pragma once

#include "aqua/input_event.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace aqua::input {

class InputState {
public:
    bool press_key(std::uint32_t key) noexcept {
        return transition(keys_down_, key, true);
    }

    bool release_key(std::uint32_t key) noexcept {
        return transition(keys_down_, key, false);
    }

    bool is_key_down(std::uint32_t key) const noexcept {
        return key < keys_down_.size() && keys_down_[key];
    }

    bool press_mouse_button(MouseButton button) noexcept {
        const auto index = button_index(button);
        if (index >= mouse_down_.size() || mouse_down_[index]) return false;
        mouse_down_[index] = true;
        return true;
    }

    bool release_mouse_button(MouseButton button) noexcept {
        const auto index = button_index(button);
        if (index >= mouse_down_.size() || !mouse_down_[index]) return false;
        mouse_down_[index] = false;
        return true;
    }

    bool is_mouse_button_down(MouseButton button) const noexcept {
        const auto index = button_index(button);
        return index < mouse_down_.size() && mouse_down_[index];
    }

    bool any_mouse_button_down() const noexcept {
        return mouse_down_[0] || mouse_down_[1];
    }

    const std::array<bool, 256>& keys_down() const noexcept {
        return keys_down_;
    }

    void release_all() noexcept {
        keys_down_.fill(false);
        mouse_down_.fill(false);
    }

private:
    static constexpr std::size_t button_index(MouseButton button) noexcept {
        switch (button) {
        case MouseButton::left: return 0;
        case MouseButton::right: return 1;
        case MouseButton::none: return 2;
        }
        return 2;
    }

    static bool transition(std::array<bool, 256>& states, std::uint32_t key, bool down) noexcept {
        if (key >= states.size() || states[key] == down) return false;
        states[key] = down;
        return true;
    }

    std::array<bool, 256> keys_down_{};
    std::array<bool, 2> mouse_down_{};
};

} // namespace aqua::input
