// The Help panel ("Find in CppDesk"), and showing one place with the tour's box.

#include "help_places.hpp"
#include "theme.hpp"
#include "vk_codes.hpp"

#include <algorithm>
#include <cmath>

namespace cppdesk {

void AppUi::openHelp() {
    if (showHelp_ || guiding() || answerNeeded()) return;
    if (focusedField_ == FocusedField::RemoteCanvas) network_.sendReleaseAllModifiers();   // the key-ups go to the search box from here
    showHelp_ = true;
    helpFocus_ = focusedField_;
    focusedField_ = FocusedField::HelpSearch;
    helpQuery_.clear();
    helpSel_ = -1;
    widgetAnims_["help_list"].toggleInitialized = false;   // no slide from the last search
    userMenu_ = false;
    shell_->invalidate();
}

void AppUi::closeHelp() {
    if (!showHelp_) return;
    showHelp_ = false;
    if (focusedField_ == FocusedField::HelpSearch) focusedField_ = helpFocus_;
    shell_->invalidate();
}

void AppUi::openGuide() {
    closeHelp();
    shell_->openUrl("https://github.com/oocsng/cppdesk#readme");
}

// Every key press while the panel is open; letters arrive as text
void AppUi::helpKey(uint16_t vk) {
    const std::vector<const HelpPlace*> found = placesFor(helpQuery_);
    const int guide = static_cast<int>(found.size()), ask = guide + 1;   // they come after the last result
    if (vk == VK_ESCAPE || vk == VK_F1) {
        closeHelp();
    } else if (vk == VK_DOWN || (vk == VK_TAB && !shell_->isKeyDown(VK_SHIFT))) {
        helpSel_ = std::min(helpSel_ + 1, ask);
    } else if (vk == VK_UP || vk == VK_TAB) {
        helpSel_ = std::max(helpSel_ - 1, found.empty() ? -1 : 0);
    } else if (vk == VK_RETURN) {
        if (helpSel_ >= 0 && helpSel_ < guide) showPlace(found[static_cast<size_t>(helpSel_)]->id);
        else if (helpSel_ == guide) openGuide();
        else if (helpSel_ == ask) openPanelWith(helpQuery_);
    } else {
        return;
    }
    if (vk == VK_ESCAPE || vk == VK_F1 || vk == VK_RETURN) guideKeyHeld_ = vk;   // held, it must not reach what comes next
    shell_->invalidate();
}

// What is in Deskpal is offered where its control is there to be lit
bool AppUi::offered(const HelpPlace& p) const {
    if (p.group != ai::kDeskpal) return true;
    if (p.id == "panel_width") return ai_ != nullptr;
    if (!askSet()) return false;
    if (p.id == "speak") return shell_->has(ui::Capability::Dictation);
    if (p.id == "change_ai") return ai_->ready();
    if (!p.inSession) return true;
    // There is no drawing of a session's panel
    if (!liveSession() || askEnded()) return false;
    const auto at = askTalks_.find(sessionTabs_.activeTabId());
    return p.id != "hide_part" || at == askTalks_.end() || at->second.screenOn;
}

std::vector<const HelpPlace*> AppUi::placesFor(const std::string& words) const {
    std::vector<const HelpPlace*> found = findPlaces(words);
    std::erase_if(found, [this](const HelpPlace* p) { return !offered(*p); });
    return found;
}

ActiveTab AppUi::tabOf(const HelpPlace& p) const {
    if (p.group == "Files" || p.group == "Chat" || p.group == "Tools" || (p.group == ai::kDeskpal && !p.inSession)) return activeTab_;   // the panel opens over any page
    if (!p.inSession) return p.tab;
    if (liveSession()) return ActiveTab::RemoteSession;
    return activeTab_ == ActiveTab::RemoteSession ? ActiveTab::Dashboard : activeTab_;   // the sample, as in the tour: nothing can be sent
}

// Leaving a session or the grid ends these (switchTab)
const char* AppUi::wouldEnd(const HelpPlace& p) const {
    if (tabOf(p) == activeTab_) return nullptr;
    if (activeTab_ == ActiveTab::Fleet && fleet_.size() > 0) return "Showing it would close the group.";
    if (activeTab_ != ActiveTab::RemoteSession) return nullptr;
    if (snapshotSessionBusy_ || sessionRecorder_.isRecording()) return "Showing it would end your recording.";
    return network_.isVoiceIntercomActive() ? "Showing it would end the intercom." : nullptr;
}

// At once: while the box fades it still counts as a dialog, and the click or the drop would be lost
void AppUi::leavePlace() {
    endTour();
    tourAnimT_ = tourAnimVel_ = 0.0f;
}

void AppUi::showPlace(const std::string& id) {
    const auto& places = helpPlaces();
    const auto at = std::find_if(places.begin(), places.end(), [&](const HelpPlace& p) { return p.id == id; });
    if (at == places.end() || !offered(*at) || answerNeeded() || wouldEnd(*at)) return;
    const HelpPlace& p = *at;
    endTour();
    closeHelp();
    settingsAsk_.clear();
    homeGridSelect_ = homeMenu_ = homeMore_ = userMenu_ = sideOpen_ = false;

    const bool panel = p.group == "Files" || p.group == "Chat" || p.group == "Tools";
    const bool deskpal = p.group == ai::kDeskpal;
    const bool live = liveSession();
    if (p.inSession && live && isFullscreen_) toggleFullscreen();   // the bar is not there in full screen
    switchTab(tabOf(p));
    if (activeTab_ == ActiveTab::Settings && !deskpal && panelOpen_ && besideWidth() < kSettingsBeside) closePanel();
    tourSample_ = p.inSession && !live;
    const bool inSession = tourSample_ || (live && activeTab_ == ActiveTab::RemoteSession);

    if (drawerTab_ == DrawerTab::Diagnostics) network_.setDiagnosticsActive(false);
    endAsk_ = {};
    showFileDrawer_ = panel;
    if (panel) {
        drawerTab_ = p.group == "Files" ? DrawerTab::FilesAndClip : p.group == "Chat" ? DrawerTab::LiveChat : DrawerTab::RemoteTerminal;
        drawerAnimT_ = 1.0f;   // no slide: the opening goes where things are
        drawerAnimVel_ = 0.0f;
    }
    if (deskPopover_) closeDeskPopover();
    deskPopover_ = p.group == "This desk";
    sessMore_ = p.group == "More";
    focusedField_ = live && inSession ? FocusedField::RemoteCanvas : FocusedField::None;
    if (deskpal && !panelOpen_) togglePanel();

    const std::string& first = p.regions.front();
    if (deskPopover_ || first == "user_panel" || first.starts_with("side_")) {
        if (identity_.settings().sidebarCollapsed) changeSettings([](AppSettings& s) { s.sidebarCollapsed = false; });
        sideScroll_ = first.starts_with("side_desks_") ? 0.0f : 1.0e6f;   // the tools are the last rows
    }
    const bool sidebar = !inSession && (activeTab_ == ActiveTab::Settings || !identity_.settings().sidebarCollapsed);
    widgetAnims_["side_page"].toggleT = sidebar ? theme::sidebarWidth : 0.0f;
    if (activeTab_ == ActiveTab::Settings && !p.inSession && !panel) {
        openSettingsPage(p.page);
        settingsScrollOffset_ = settingsScrollTarget_ = settingsScrollVel_ = 0.0f;
        settingsJump_ = p.group;
    }

    helpPlace_ = &p;
    tourStep_ = tourDrawn_ = 0;
    tourBefore_ = -1;
    tourStepT_ = 1.0f;
    tourStepVel_ = 0.0f;
    tourW_ = 0.0f;
    shell_->invalidate();
}

void AppUi::drawHelp(float width, float height, float progress) {
    const float alpha = std::clamp(progress, 0.0f, 1.0f);
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * alpha));
    const size_t regions = clickRegions_.size();
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "help_scrim", [this]() { closeHelp(); }, false });

    const std::vector<const HelpPlace*> found = placesFor(helpQuery_);
    const float mw = std::min(600.0f, width - 24.0f), rowH = 50.0f, head = 116.0f, foot = 60.0f;
    const float rowsH = rowH * static_cast<float>(found.size());
    const float listH = glideTo("help_list", found.empty() ? 44.0f : rowsH);
    const float top = std::floor((height - head - 6.0f * rowH - foot) * 0.5f);   // the search box stays put while the list grows
    const UiRect card = { (width - mw) * 0.5f, top, (width + mw) * 0.5f, top + head + listH + foot };
    clickRegions_.push_back({ card, "help_absorb", []() {}, false });

    const float scale = 0.96f + 0.04f * progress;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, card.centerX(), card.centerY()));
    canvas_->pushOpacity(alpha);   // the dialog and its words fade as one
    drawCardSurface(card, 20.0f, 1.0f);

    const float mx = card.left + 24.0f, mrx = card.right - 24.0f;
    float my = card.top + 20.0f;
    drawText("Help", { mx, my, mrx - 40.0f, my + 28.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    drawButton("help_close", { mrx - 28.0f, my, mrx, my + 28.0f }, "\xC3\x97", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 14.0f,
               [this]() { closeHelp(); }, ui::FontRole::Heading);
    my += 42.0f;
    drawTextField("field_help_search", FocusedField::HelpSearch, { mx, my, mrx, my + 38.0f }, helpQuery_, "What are you looking for?", false);
    my = card.top + head;

    canvas_->pushClip({ card.left, my, card.right, my + listH });
    if (found.empty()) {
        const bool typed = helpQuery_.find_first_not_of(' ') != std::string::npos;
        drawText(typed ? std::string("Nothing found. Try another word, read the guide or ask ") + ai::kDeskpal + "." : "For example: send a file, password, sound",
                 { mx, my, mrx, my + 44.0f }, ui::FontRole::Body, typed ? COL_TEXT_SECONDARY : COL_TEXT_MUTED);
    }
    for (size_t i = 0; i < found.size(); ++i) {
        const HelpPlace& p = *found[i];
        const float y = my + rowH * static_cast<float>(i);
        const bool on = helpSel_ == static_cast<int>(i);   // what Enter shows
        const UiRect row = { mx - 12.0f, y + 1.0f, mrx + 12.0f, y + rowH - 1.0f };
        const UiRect show = { row.right - 90.0f, row.centerY() - 15.0f, row.right - 12.0f, row.centerY() + 15.0f };
        if (on) fillRoundRect(row, 10.0f, COL_BG_SELECTED);
        drawText(p.title, { row.left + 12.0f, y + 5.0f, show.left - 12.0f, y + 26.0f }, ui::FontRole::BodyBold, COL_TEXT_PRIMARY);
        drawText(p.how, { row.left + 12.0f, y + 25.0f, show.left - 12.0f, y + 44.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
        if (const char* why = wouldEnd(p)) {   // in place of the button
            drawText(why, { show.right - 250.0f, y + 5.0f, show.right, y + 26.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY, ui::HAlign::Trailing);
            continue;
        }
        drawButton("help_show_" + p.id, show, "Show me", on ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG, on ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   on ? COL_TEXT_ON_ACCENT : COL_TEXT_PRIMARY, 7.0f, [this, id = p.id]() { showPlace(id); }, ui::FontRole::Small);
    }
    canvas_->popClip();
    my = card.top + head + listH;

    fillRoundRect({ mx, my + 6.0f, mrx, my + 7.0f }, 0.0f, COL_BORDER);
    const std::string guide = "Read the guide";
    const float guideW = std::ceil(canvas_->measureTextWidth(guide, ui::FontRole::Small)) + 24.0f;
    const bool on = helpSel_ == static_cast<int>(found.size());
    drawButton("help_guide", { mx - 12.0f, my + 17.0f, mx - 12.0f + guideW, my + 47.0f }, guide, on ? COL_BG_SELECTED : ui::Color{ 0, 0, 0, 0 }, COL_SEC_BTN_HV,
               COL_TEXT_ACCENT, 7.0f, [this]() { openGuide(); }, ui::FontRole::Small);
    const std::string ask = std::string("Ask ") + ai::kDeskpal;
    const UiRect r = { mrx - std::ceil(canvas_->measureTextWidth(ask, ui::FontRole::Small)) - 24.0f, my + 17.0f, mrx, my + 47.0f };
    drawButton("help_ask", r, ask, COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, [this]() { openPanelWith(helpQuery_); }, ui::FontRole::Small);
    if (helpSel_ > static_cast<int>(found.size())) strokeRoundRect(r.inflate(3.0f, 3.0f), 10.0f, COL_BORDER_FOCUS, 2.0f);

    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
    if (!showHelp_) clickRegions_.erase(clickRegions_.begin() + static_cast<std::ptrdiff_t>(regions), clickRegions_.end());   // fading away
}

} // namespace cppdesk
