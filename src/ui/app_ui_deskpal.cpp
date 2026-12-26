// Deskpal: the panel beside the content, at home and in a session.

#include "app_ui.hpp"
#include "theme.hpp"

#include <algorithm>

namespace cppdesk {

namespace {
constexpr float kPanelW = 384.0f;
}

float AppUi::contentWidth() const { return panelOpen_ ? frameWidth_ - std::min(kPanelW, frameWidth_ * 0.48f) : frameWidth_; }

// The window gets wider by the panel where it can, so the content keeps its size; else the content gives way
void AppUi::togglePanel() {
    panelOpen_ = !panelOpen_;
    if (panelOpen_ && !panelWide_) panelWide_ = shell_->widenWindow(kPanelW);
    givePanelWidth();
    shell_->invalidate();
}

// Also from onTick: a maximized window can only do it once it is a window again
void AppUi::givePanelWidth() {
    if (panelWide_ && !panelOpen_ && shell_->widenWindow(-kPanelW)) panelWide_ = false;
}

void AppUi::drawPanel(const UiRect& r) {
    fillRoundRect(r, 0.0f, COL_BG_MAIN);
    fillRoundRect({ r.left, r.top, r.left + 1.0f, r.bottom }, 0.0f, COL_BORDER);
    const float top = windowButtonsWidth() > 0.0f ? theme::barHeight : 0.0f;   // the strip beside the window's own buttons drags it
    clickRegions_.push_back({ { r.left, top, r.right, r.bottom }, "deskpal_panel", []() {}, false });
}

} // namespace cppdesk
