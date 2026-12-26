#pragma once

// Where the window goes when a panel opens or closes beside its content. No platform headers, so it is testable anywhere.

#include "canvas.hpp"

#include <algorithm>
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

} // namespace cppdesk::ui
