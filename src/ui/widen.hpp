#pragma once

// Where the window goes when a panel opens or closes beside its content. No platform headers, so it is testable anywhere.

#include "canvas.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

namespace cppdesk::ui {

// The window `by` wider inside `work` (the screen without its taskbar): to the right as far as there is room, the rest to the left.
// Negative: its right side comes in, but not under `least`. nullopt: not enough room, or it stays as it is.
inline std::optional<Rect> widened(Rect window, Rect work, float by, float least = 0.0f) {
    const float width = window.right - window.left;
    const float next = by < 0.0f ? std::max(width + by, std::min(width, least)) : width + by;
    if (next == width || (by > 0.0f && next > work.right - work.left)) return std::nullopt;
    if (by > 0.0f) window.left = std::min(window.left, work.right - next);
    window.right = window.left + next;
    return window;
}

// The window without and with the panel, in the platform's own pixels
struct Widening {
    Rect closed{}, open{};
    // As widened(). What was widened here and has stayed there goes back to the very place it had, also when it moved left
    bool plan(Rect window, Rect work, float by, float least = 0.0f) {
        if (by < 0.0f && window.left == open.left && window.right == open.right && window.top == open.top && window.bottom == open.bottom &&
            open.width() - closed.width() == -by) return true;
        const auto to = widened(window, work, by, least);
        if (!to) return false;
        closed = by < 0.0f ? *to : window;
        open = by < 0.0f ? window : *to;
        return true;
    }
    // With `part` (0 to 1) of the width there: whole pixels, the move to the left spread evenly over it
    Rect at(float part) const {
        const float left = closed.left + std::round((open.left - closed.left) * part);
        const float width = closed.width() + std::round((open.width() - closed.width()) * part);
        return { left, closed.top, left + width, closed.bottom };
    }
};

} // namespace cppdesk::ui
