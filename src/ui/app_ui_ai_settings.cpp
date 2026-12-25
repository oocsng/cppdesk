// The AI helper: its service, and Settings > AI helper.

#include "app_ui.hpp"
#include "theme.hpp"

namespace cppdesk {

namespace {

uint8_t noteBit(ai::Maker maker, ai::Way way) {
    return static_cast<uint8_t>(1 << (2 * static_cast<int>(maker) + static_cast<int>(way)));
}

} // namespace

bool AppUi::aiReady() const { return ai_ && ai_->ready() && !ai_->blocked() && !someoneOnThisDesk(); }

void AppUi::openAiSettings() {
    if (!ai_) return;
    closeHelp();
    if (showFileDrawer_ && drawerTab_ == DrawerTab::Diagnostics) network_.setDiagnosticsActive(false);
    showFileDrawer_ = false;   // it would lie over the page
    switchTab(ActiveTab::Settings);
    focusedField_ = FocusedField::None;
    openSettingsPage(SettingsPage::AiHelper);
    shell_->invalidate();
}

bool AppUi::aiNoteSeen(ai::Maker maker, ai::Way way) const { return (identity_.settings().aiNotesSeen & noteBit(maker, way)) != 0; }

void AppUi::setAiNoteSeen(ai::Maker maker, ai::Way way) {
    changeSettings([&](AppSettings& s) { s.aiNotesSeen |= noteBit(maker, way); });
}

void AppUi::tickAi() {
    if (!ai_) return;
    const bool someone = someoneOnThisDesk();
    if (ai_->blocked() != someone) ai_->block(someone);   // first: what it stops is among the updates below
    const ai::AiChoice choice = ai_->choice();
    if (!(identity_.settings().ai == choice)) changeSettings([&](AppSettings& s) { s.ai = choice; });
    for (const ai::AiUpdate& u : ai_->takeUpdates()) onAiUpdate(u);
}

} // namespace cppdesk
