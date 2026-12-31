// Deskpal: the panel beside the content, at home and in a session. What it says is in app_ui_ask.cpp.

#include "app_ui.hpp"
#include "help_places.hpp"
#include "text_input.hpp"
#include "theme.hpp"

#include <algorithm>
#include <cmath>

namespace cppdesk {

namespace {

constexpr float kPanelWDefault = 384.0f, kPanelWMin = 320.0f, kPanelWMax = 560.0f, kPanelBarH = 44.0f;
constexpr ui::Color kClear{ 0, 0, 0, 0 };

const HelpPlace* placeOf(const std::string& id) {
    for (const HelpPlace& p : helpPlaces()) if (p.id == id) return &p;
    return nullptr;
}

const char* effortLabel(ai::Effort e) {
    switch (e) {
        case ai::Effort::Low:    return "Low";
        case ai::Effort::Medium: return "Medium";
        case ai::Effort::High:   return "High";
        case ai::Effort::XHigh:  return "Extra high";
        case ai::Effort::Max:    return "Max";
        case ai::Effort::None:   return "";
    }
    return "";
}

ai::Effort effectiveEffort(const std::vector<ai::Effort>& has, ai::Effort wanted) {
    if (has.empty()) return ai::Effort::None;
    const auto above = std::upper_bound(has.begin(), has.end(), wanted);
    return above == has.begin() ? has.front() : *std::prev(above);
}

} // namespace

// ---- Its place

float AppUi::desiredPanelWidth() const {
    if (draggingPanelEdge_) return panelDragW_;
    const int w = identity_.settings().deskpalPanelWidth;
    return (w >= 320 && w <= 560) ? static_cast<float>(w) : kPanelWDefault;
}

// While the window's edge moves, the panel is as wide as it will be once the window is
float AppUi::panelWidth() const { return std::min(desiredPanelWidth(), (frameWidth_ + (panelGlides_ ? panelGivenW_ - panelStretched_ : 0.0f)) * 0.48f); }

// The room the panel takes from the frame
float AppUi::panelShown() const {
    if (panelGlides_) return panelStretched_ + std::round((panelWidth() - panelGivenW_) * panelT_);   // the second part: its edge was dragged
    return panelT_ >= 1.0f ? panelWidth() : std::round(panelWidth() * panelT_);
}

float AppUi::contentWidth() const { return frameWidth_ - panelShown(); }

float AppUi::besideWidth() const { return !panelOpen_ ? frameWidth_ : panelGlides_ ? contentWidth() : frameWidth_ - panelWidth(); }

// A window that has got wider keeps the theme button where it was; in one that has not, it gives way with the content
float AppUi::buttonsBeside() const { return panelWide_ ? windowButtonsWidth() : std::max(0.0f, windowButtonsWidth() - panelShown()); }

// Where the window can, its edge moves with the panel; else the content gives way and uncovers it
bool AppUi::stepPanel(float dt) {
    if (!UiPlatform::stepMotion(panelT_, panelVel_, panelOpen_ ? 1.0f : 0.0f, theme::motion::panel.omega, theme::motion::panel.zeta, dt, 0.002f, reduceMotionActive())) return false;
    if (panelGlides_) placeStretch();
    return true;
}

// The window's edge to where the panel is, in whole pixels; at either end the motion is over
void AppUi::placeStretch() {
    const float scale = shell_->dpiScale();
    const float want = panelT_ >= 1.0f ? panelGivenW_ : std::round(panelGivenW_ * panelT_ * scale) / scale;
    if (const float by = want - panelStretched_; by != 0.0f) {
        if (!shell_->stretchWindow(want / panelGivenW_, COL_BG_MAIN)) {   // it cannot follow: the rest at once, or the content gives way
            panelGlides_ = false;
            if (panelOpen_ && shell_->widenWindow(panelGivenW_ - panelStretched_)) {
                frameWidth_ += panelGivenW_ - panelStretched_;
                panelT_ = 1.0f;
                panelVel_ = 0.0f;
                return;
            }
            panelGivenW_ = panelStretched_;   // what was added is what is given back
            panelWide_ = panelStretched_ > 0.0f;
            if (!panelOpen_ && giveBackPanelWidth()) {
                frameWidth_ -= panelStretched_;
                panelT_ = panelVel_ = 0.0f;
            }
            return;
        }
        panelStretched_ = want;
        frameWidth_ += by;
    }
    if (panelT_ >= 1.0f) panelGlides_ = false;
    else if (panelT_ <= 0.0f) panelGlides_ = panelWide_ = false;
}

void AppUi::settlePanel() {
    if (!panelGlides_) return;
    panelT_ = panelOpen_ ? 1.0f : 0.0f;
    panelVel_ = 0.0f;
    placeStretch();
    shell_->invalidate();
}

void AppUi::commitPanelDrag() {
    if (!draggingPanelEdge_) return;
    draggingPanelEdge_ = false;
    const int saved = std::clamp(static_cast<int>(std::lround(panelDragW_)), 320, 560);
    changeSettings([saved](AppSettings& s) { s.deskpalPanelWidth = saved; });
}

void AppUi::closePanel() {
    if (!panelOpen_) return;
    commitPanelDrag();
    clearShownAskPoints();
    const bool had = panelFocus() || focusedField_ == FocusedField::None;
    panelOpen_ = false;
    askMenuOpen_ = false;
    planCardOpen_ = false;
    sendCard_.reset();
    askMenuT_ = askMenuVel_ = 0.0f;
    askDownOf_ = 0;
    if (had) leavePanel();   // not a box out of sight
    if (!panelGlides_ && panelWide_) {   // while it glides, it simply turns around
        if (panelT_ >= 1.0f && !reduceMotionActive() && shell_->planStretch(-panelGivenW_)) {
            panelGlides_ = true;
            panelStretched_ = panelGivenW_;
        } else if (giveBackPanelWidth()) {
            panelT_ = panelVel_ = 0.0f;   // the window is narrow at once, and the panel gone with it
        }
    }
    shell_->invalidate();
}

bool AppUi::giveBackPanelWidth() {
    if (!panelWide_) return false;
    if (shell_->widenWindow(-panelGivenW_)) {
        panelWide_ = false;
        panelCloseDeferred_ = false;
        return true;
    }
    if (frameWidth_ <= 901.0f && !shell_->windowMaximized()) {
        panelWide_ = false;   // already at minimum normal width
        panelCloseDeferred_ = false;
    } else {
        panelCloseDeferred_ = true;
    }
    return false;
}

// The window gets wider by the panel where it can, so the content keeps its size; else the content gives way
void AppUi::togglePanel() {
    if (panelOpen_) {
        closePanel();
        return;
    }
    panelOpen_ = true;
    panelCloseDeferred_ = false;
    askMenuOpen_ = false;
    planCardOpen_ = false;
    askMenuT_ = askMenuVel_ = 0.0f;
    if (ai_) ai_->readPlanUsage();
    askDownOf_ = 0;   // the box is simply where it belongs
    const float w = desiredPanelWidth();
    const float whole = std::round(w * shell_->dpiScale()) / shell_->dpiScale();   // whole pixels, so that exactly this comes back
    bool grew = false;
    if (!panelWide_ && panelT_ == 0.0f && !reduceMotionActive() && shell_->planStretch(whole)) {
        grew = panelWide_ = panelGlides_ = true;
        panelGivenW_ = whole;
        panelStretched_ = 0.0f;
        panelWideW_ = frameWidth_ + whole;
    } else if (!panelWide_ && (panelWide_ = shell_->widenWindow(w))) {
        grew = true;
        panelWideW_ = frameWidth_;
        panelGivenW_ = w;
        panelT_ = 1.0f;   // the room is there at once, and the panel in it
        panelVel_ = 0.0f;
    }
    const float widthAfter = frameWidth_ + (grew ? w : 0.0f);
    if (activeTab_ == ActiveTab::Settings && widthAfter - std::min(w, widthAfter * 0.48f) < kSettingsBeside) {
        const ActiveTab back = settingsBack_ == ActiveTab::Settings || (settingsBack_ == ActiveTab::Fleet && fleet_.size() == 0) ? ActiveTab::Dashboard : settingsBack_;
        switchTab(back);
    }
    focusPanel();
    givePanelWidth();
    shell_->invalidate();
}

// Also from onTick: a maximized or snapped window gives the width back once it is normal again, not when resized narrower
void AppUi::givePanelWidth() {
    if (!panelWide_ || panelOpen_ || panelT_ > 0.0f) return;
    if (panelCloseDeferred_ && frameWidth_ < panelWideW_ - 1.0f) return;
    if (shell_->widenWindow(-panelGivenW_)) {
        panelWide_ = false;
        panelCloseDeferred_ = false;
    }
}

void AppUi::openPanelWith(const std::string& words) {
    closeHelp();
    askIntoBox(words);
    if (!panelOpen_) togglePanel();
    else focusPanel();
    shell_->invalidate();
}

float AppUi::panelTop() const { return windowButtonsWidth() > 0.0f ? theme::barHeight : 0.0f; }

// ---- Its keyboard

bool AppUi::panelField() const {
    return focusedField_ == FocusedField::AiQuestion || focusedField_ == FocusedField::AiMessage || focusedField_ == FocusedField::AiNote || focusedField_ == FocusedField::AiMark;
}

bool AppUi::panelFocus() const { return panelOpen_ && !askChoosing_ && (panelField() || !askTab_.empty()); }

void AppUi::focusPanel() {
    if (focusedField_ == FocusedField::RemoteCanvas) network_.sendReleaseAllModifiers();   // the key-ups go to the question from here
    if (activeTab_ == ActiveTab::Fleet) fleet_.releaseModifiers(0);
    focusedField_ = panelTalk().noteOpen ? FocusedField::AiNote : FocusedField::AiQuestion;
    askTab_.clear();
}

void AppUi::leavePanel() {
    focusedField_ = panelKey() != kHelpTalk ? FocusedField::RemoteCanvas : FocusedField::None;
    askTab_.clear();
    askMenuOpen_ = false;
}

// ---- What it is made of

// The second mouse pointer, its tip at x, y; never without the tag that says what it does
void AppUi::drawPointerTag(float x, float y, const std::string& tag, float scale) {
    const ui::Transform2D before = canvas_->transform();
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, x, y) * before);
    const ui::Path arrow = softShape({ { x, y }, { x + 16.8f, y + 6.2f }, { x + 9.3f, y + 9.3f }, { x + 6.2f, y + 16.8f } }, 1.4f);
    const UiRect box = { x + 12.0f, y + 14.0f, x + 28.0f + std::ceil(canvas_->measureTextWidth(tag, ui::FontRole::Small)), y + 36.0f };
    canvas_->strokePath(arrow, COL_TEXT_ON_ACCENT, 2.0f);   // seen on any picture
    canvas_->fillPath(arrow, COL_PRIMARY_ACCENT);
    fillRoundRect(box, 7.0f, COL_PRIMARY_ACCENT);
    drawText(tag, box, ui::FontRole::Small, COL_TEXT_ON_ACCENT, ui::HAlign::Center);
    canvas_->setTransform(before);
}

// Opens and closes the panel: words where there is room for them, else the pointer alone
void AppUi::drawDeskpalButton(const std::string& id, const UiRect& r, bool words) {
    if (panelOpen_) fillRoundRect(getWidgetAnimRect(id, r), 7.0f, withAlpha(COL_PRIMARY_ACCENT, 0.12f));
    drawButton(id, r, "", kClear, withAlpha(COL_PRIMARY_ACCENT, 0.12f), COL_TEXT_ACCENT, 7.0f, [this]() { togglePanel(); });
    const UiRect at = getWidgetAnimRect(id, r);
    strokeRoundRect(at, 7.0f, COL_PRIMARY_ACCENT, 1.0f);
    const bool side = id == "side_deskpal";
    const float s = (words && !side ? 0.85f : 0.95f) * (r.height() > 0.0f ? at.height() / r.height() : 1.0f);
    const float cx = words ? at.left + (side ? 19.0f : 18.0f) : at.centerX(), cy = at.centerY();
    auto pt = [&](float px, float py) { return ui::Point{ cx + px * s, cy + py * s }; };
    canvas_->fillPath(softShape({ pt(-7.3f, -7.3f), pt(7.3f, -1.9f), pt(0.8f, 0.8f), pt(-1.9f, 7.3f) }, 1.2f * s), COL_PRIMARY_ACCENT);
    if (words) drawText(ai::kDeskpal, { at.left + (side ? 38.0f : 33.0f), at.top, at.right, at.bottom }, side ? ui::FontRole::BodyBold : ui::FontRole::Body, COL_TEXT_ACCENT);
    else activeTooltips_.push_back({ r, ai::kDeskpal, id });
}

// The pointer with its name, and the question under it. Returns where it ends.
float AppUi::drawGreeting(float x, float rx, float y) {
    drawPointerTag(x, y, ai::kDeskpal, 1.0f);
    const std::string name = identity_.displayName();
    std::string line = name.empty() ? "How can I help you?" : "How can I help, " + name + "?";
    if (!name.empty() && canvas_->measureTextWidth(line, ui::FontRole::Title) > rx - x) line = "How can I help?";   // never a cut name
    drawText(line, { x, y + 46.0f, rx, y + 82.0f }, ui::FontRole::Title, COL_TEXT_PRIMARY, ui::HAlign::Leading);
    return y + kGreetingH;
}

// One line between thin separators; a click anywhere on it does it
void AppUi::drawPanelRow(const std::string& id, const UiRect& r, const std::string& words, bool first, const char* does, std::function<void()> act) {
    if (!first) fillRoundRect({ r.left, r.top, r.right, r.top + 1.0f }, 0.0f, COL_BORDER);
    drawButton(id, { r.left - 8.0f, r.top + 3.0f, r.right + 8.0f, r.bottom - 2.0f }, "", kClear, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 7.0f, std::move(act));
    const float w = does ? std::ceil(canvas_->measureTextWidth(does, ui::FontRole::Small)) + 10.0f : 0.0f;
    std::string shown = words;
    if (canvas_->measureTextWidth(shown, ui::FontRole::Body) > r.width() - w) {
        while (!shown.empty() && canvas_->measureTextWidth(shown + "\xE2\x80\xA6", ui::FontRole::Body) > r.width() - w) textinput::popLastCodePoint(shown);
        shown += "\xE2\x80\xA6";
    }
    drawText(shown, { r.left, r.top, r.right - w, r.bottom }, ui::FontRole::Body, COL_TEXT_PRIMARY);
    if (does) drawText(does, { r.right - w, r.top, r.right, r.bottom }, ui::FontRole::Small, COL_TEXT_MUTED, ui::HAlign::Trailing);
}

// What one can start with, while there is no talk: as many as there is room for
float AppUi::drawStartRows(float x, float rx, float y, float bottom, bool measure) {
    const float top = y;
    if (panelKey() == kHelpTalk) {   // these need no AI
        for (const auto& [id, words] : { std::pair{ "connect", "Connect to another PC" }, { "send_file", "Send a file" }, { "password", "Let someone in while I am away" } }) {
            const HelpPlace* p = placeOf(id);
            if (!p || wouldEnd(*p) || y + kPanelRowH > bottom) continue;
            if (!measure) drawPanelRow(std::string("ask_show_") + id, { x, y, rx, y + kPanelRowH }, words, y == top, "Show me", [this, id = std::string(id)]() { showPlace(id); });
            y += kPanelRowH;
        }
    } else if (askSet()) {
        int n = 0;
        for (const char* words : { "Explain what I see", "Why is this PC slow?" }) {
            if (y + kPanelRowH > bottom) break;
            if (!measure) drawPanelRow("ask_row_" + std::to_string(n), { x, y, rx, y + kPanelRowH }, words, y == top, nullptr, [this, words]() {
                panelTalk().question = words;
                focusPanel();
            });
            y += kPanelRowH;
            ++n;
        }
    }
    return y;
}

// Nobody to ask yet
void AppUi::drawAskChoice(const UiRect& area) {
    const float x = area.left + 24.0f, rx = area.right - 24.0f, choiceH = ai_ ? 134.0f : 0.0f;
    const float whoRoom = ai_ ? std::ceil(canvas_->measureTextBlock(sentTo(aiShown_), ui::FontRole::Tooltip, rx - x).y) + 6.0f : 0.0f;
    const float rowsH = drawStartRows(x, rx, 0.0f, area.height() - kGreetingH - choiceH - whoRoom - 24.0f, true);
    float y = area.top + std::max(4.0f, std::floor((area.height() - kPanelBarH - kGreetingH - choiceH - whoRoom - rowsH) * 0.5f));
    y = drawGreeting(x, rx, y);
    if (ai_) {
        drawText("Choose who answers", { x, y, rx, y + 20.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY, ui::HAlign::Leading);
        const float half = (rx - x - 10.0f) * 0.5f;
        const auto pick = [&](const char* id, const char* name, ai::Maker maker, float left) {
            const bool on = aiShown_ == maker;
            const UiRect r = { left, y + 28.0f, left + half, y + 66.0f };
            drawButton(id, r, name, on ? withAlpha(COL_PRIMARY_ACCENT, 0.12f) : kClear, on ? withAlpha(COL_PRIMARY_ACCENT, 0.18f) : COL_SEC_BTN_HV, on ? COL_TEXT_ACCENT : COL_TEXT_PRIMARY, 9.0f,
                       [this, maker]() { showAiMaker(maker); }, ui::FontRole::Body);
            strokeRoundRect(getWidgetAnimRect(id, r), 9.0f, on ? COL_PRIMARY_ACCENT : COL_BORDER_ALT, 1.0f);
        };
        pick("ask_pick_claude", "Claude", ai::Maker::Claude, x);
        pick("ask_pick_openai", "ChatGPT", ai::Maker::OpenAI, rx - half);
        const std::string who = sentTo(aiShown_);
        const float whoH = std::ceil(canvas_->measureTextBlock(who, ui::FontRole::Tooltip, rx - x).y);
        drawText(who, { x, y + 74.0f, rx, y + 76.0f + whoH }, ui::FontRole::Tooltip, COL_TEXT_SECONDARY, ui::HAlign::Leading, ui::VAlign::Top);
        drawButton("ask_connect", { x, y + 82.0f + whoH, rx, y + 118.0f + whoH }, "Connect", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 9.0f, [this]() {
            askBeforeReplaceAi(aiShown_, std::nullopt, [this]() { openAiSettings(); });
        }, ui::FontRole::Body);
        y += choiceH + whoH + 6.0f;
    }
    drawStartRows(x, rx, y, area.bottom - 8.0f, false);
}

// ---- Its menus

void AppUi::openAskMenu(AskMenu menu, const UiRect& at) {
    askMenu_ = menu;
    askMenuAt_ = at;
    askMenuOpen_ = true;
    planCardOpen_ = false;
    askMenuT_ = askMenuVel_ = 0.0f;
    if (menu == AskMenu::Model && ai_->models().size() < 2 && ai_->listModels() && ai_->way() == ai::Way::Key) aiListSaid_[static_cast<int>(ai_->maker())] = true;
}

std::string ai::AiChoice::* AppUi::askModelField() const {
    const bool account = ai_->way() == ai::Way::Account;
    if (ai_->maker() == ai::Maker::OpenAI) return account ? &ai::AiChoice::planModel : &ai::AiChoice::openAiModel;
    return account ? &ai::AiChoice::claudeCodeModel : &ai::AiChoice::claudeModel;
}

// Exact under 1,000, then to the nearest 100, and from 10,000 to the nearest 1,000
std::string AppUi::roundTokens(uint64_t n) {
    const uint64_t to = n < 1000 ? 1 : n < 10000 ? 100 : 1000;
    std::string s = std::to_string((n + to / 2) / to * to);
    for (size_t i = s.size(); i > 3; i -= 3) s.insert(i - 3, 1, ',');
    return s;
}

std::vector<AppUi::MenuEntry> AppUi::askMenuItems() {
    const ai::Maker maker = ai_->maker();
    const bool openAi = maker == ai::Maker::OpenAI, account = ai_->way() == ai::Way::Account;
    std::vector<MenuEntry> items;
    if (askMenu_ == AskMenu::Maker) {
        const std::string who = openAi ? (account ? "Using your ChatGPT plan" : "Using ChatGPT with your API key") : account ? "Using Claude Code with your own account" : "Using Claude with your API key";
        items.push_back({ "askm_new", "New chat", false, [this]() {
            dropTalk(panelKey());
            focusPanel();
        }, who });
        const AskTalk& talk = panelTalk();
        const bool hasAnswer = std::any_of(talk.turns.begin(), talk.turns.end(), [](const AskTurn& a) { return !a.answer.empty(); });
        if (hasAnswer && !talk.running && !talk.pendingSend) {
            items.push_back({ "askm_sum_up", "Sum up this session", false, [this]() { sumUpAsk(panelKey()); }, who });
        }
        items.push_back({ "askm_change", "Change AI", false, [this, other = openAi ? ai::Maker::Claude : ai::Maker::OpenAI]() {
            askBeforeReplaceAi(other, std::nullopt, [this, other]() {
                aiShown_ = ai_->maker();
                showAiMaker(other);   // takes it at once when it is connected
                if (ai_->maker() != other) openAiSettings();
            });
        }, who });
        if (openAi && account) items.push_back({ "askm_usage", "Manage usage", false, [this]() { openPlanUsage(); }, who });
        items.push_back({ "askm_disconnect", "Disconnect", false, [this]() { openAskMenu(AskMenu::Disconnect, askMenuAt_); }, who });
        items.push_back({ "askm_settings", "Settings", false, [this]() { openAiSettings(); }, who });
    } else if (askMenu_ == AskMenu::Disconnect) {
        const std::string what = !account ? "Remove this key from CppDesk?" : openAi ? "Sign out of ChatGPT?" : "Stop using Claude Code here?";
        items.push_back({ "askm_cancel", "Cancel", false, []() {}, what });
        items.push_back({ "askm_yes", !account ? "Remove" : openAi ? "Sign out" : "Disconnect", true, [this, maker]() {
            aiShown_ = maker;
            aiKeyNote_.clear();
            aiTesting_ = aiAccepted_ = aiListSaid_[0] = aiListSaid_[1] = false;
            ai_->disconnect();
        }, what });
    } else if (askMenu_ == AskMenu::Plus) {
        const AskTalk& t = panelTalk();
        if (panelKey() != kHelpTalk) {
            items.push_back({ "askm_part", "Choose a part of the screen", false, [this]() { startChoosing(); } });
            // A thing with a check mark goes away by the same item
            const bool screen = t.screenOn && t.shot.what != AskWhat::Part;
            items.push_back({ "askm_screen", askName() + "'s screen", false, [this, screen]() {
                if (screen) return askTextOnly();
                AskTalk& talk = panelTalk();
                talk.screenOn = true;
                if (talk.shot.hidden.empty()) talk.shot = {};
                shell_->invalidate();
            }, {}, screen });
            items.push_back({ "askm_message", "A message from that PC", false, [this]() {
                AskTalk& talk = panelTalk();
                talk.messageOpen = !talk.messageOpen;
                if (!talk.messageOpen) talk.message.clear();   // it does not go along
                focusedField_ = talk.messageOpen ? FocusedField::AiMessage : FocusedField::AiQuestion;
                askTab_.clear();
            }, {}, t.messageOpen });
            items.push_back({ "askm_details", "Its system, memory, disk and uptime", false, [this]() { askDetails(!panelTalk().details); }, {}, t.details });
        }
        items.push_back({ "askm_own", "Files or pictures", false, [this]() { openOwnPictureDialog(); } });
    } else {
        const auto field = askModelField();
        const std::string chosen = ai_->choice().*field;
        std::string head = "Model";
        if (!account) {
            const ai::AiUsage u = ai_->usage();
            head = std::to_string(u.questions) + (u.questions == 1 ? " question, " : " questions, ") + "about " + roundTokens(u.tokensIn + u.tokensOut) + " tokens used since CppDesk was started";
        }
        const std::vector<ai::AiModel> models = ai_->models();
        const ai::AiModel* active = nullptr;
        const size_t first = items.size();
        for (const ai::AiModel& m : models) {
            const bool on = chosen.empty() ? &m == &models.front() : m.id == chosen;
            if (on) active = &m;
            items.push_back({ "askm_model_" + m.id, m.name, false, [this, field, id = m.id]() {
                ai::AiChoice c = ai_->choice();
                c.*field = id;
                ai_->choose(c);
            }, head, on });
        }
        if (!chosen.empty() && std::none_of(items.begin(), items.end(), [](const MenuEntry& e) { return e.checked; })) items.push_back({ "askm_model_now", chosen, false, []() {}, head, true });
        if (!account && items.size() > first) items[first].groupTip = kTokensTip;
        if (active && !active->efforts.empty()) {
            const ai::Effort cur = effectiveEffort(active->efforts, ai_->choice().effort);
            for (const ai::Effort e : active->efforts) {
                items.push_back({ std::string("askm_effort_") + ai::effortWord(e), effortLabel(e), false, [this, e]() {
                    ai::AiChoice c = ai_->choice();
                    c.effort = e;
                    ai_->choose(c);
                }, "Effort", e == cur });
            }
        }
    }
    return items;
}

// ---- The panel

void AppUi::drawPanel(const UiRect& r) {
    fillRoundRect(r, 0.0f, COL_BG_MAIN);
    fillRoundRect({ r.left, r.top, r.left + 1.0f, r.bottom }, 0.0f, COL_BORDER);
    const float top = panelTop();
    clickRegions_.push_back({ { r.left, top, r.right, r.bottom }, "deskpal_panel", []() {}, false });
    const UiRect edgeRect = { r.left, top, r.left + 6.0f, r.bottom };
    clickRegions_.push_back({ edgeRect, "deskpal_edge", [this]() {
        askTab_ = "deskpal_edge";
        focusedField_ = FocusedField::None;
    }, false });
    if (draggingPanelEdge_ || hoveredWidgetId_ == "deskpal_edge") {
        fillRoundRect({ r.left, top, r.left + 2.0f, r.bottom }, 0.0f, COL_PRIMARY_ACCENT);
    }
    for (auto& [no, image] : askImages_) image.second = false;
    askLargeUsed_ = false;

    const bool locked = askLocked() || someoneOnThisDesk(), set = askSet();
    const bool uses = set && !locked && ai_->ready();   // nobody is named who would not get the next question
    if (!uses || anyModalActive()) askMenuOpen_ = false;
    if (uses) {
        const std::string name = ai_->maker() == ai::Maker::OpenAI ? "ChatGPT" : "Claude";
        const UiRect at = { r.left + 14.0f, top + 7.0f, r.left + 34.0f + std::ceil(canvas_->measureTextWidth(name, ui::FontRole::Body)), top + 37.0f };
        drawButton("ask_menu", at, name, kClear, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 7.0f, [this, at]() { openAskMenu(AskMenu::Maker, at); }, ui::FontRole::Body);
    }
    drawButton("ask_close", { r.right - 44.0f, top + 7.0f, r.right - 14.0f, top + 37.0f }, "\xC3\x97", kClear, COL_SEC_BTN_HV, COL_TEXT_SECONDARY, 7.0f, [this]() { togglePanel(); });

    const UiRect area = { r.left, top + kPanelBarH, r.right, r.bottom };
    if (locked || (set && askOver())) {
        drawText(locked ? "Off while somebody is connected to this PC." : "The session has ended.", { area.left + 24.0f, area.top + 8.0f, area.right - 24.0f, area.top + 48.0f },
                 ui::FontRole::Tooltip, COL_TEXT_SECONDARY, ui::HAlign::Leading, ui::VAlign::Top);
    } else if (!set) {
        drawAskChoice(area);
    } else {
        // Another talk, the note editor or another AI: the new page fades in, the old one has gone
        AskTalk& shown = askTalk(panelKey());
        const std::string sig = std::to_string(shown.number) + (shown.noteOpen ? "n" : "") + std::to_string(static_cast<int>(ai_->maker())) + std::to_string(static_cast<int>(ai_->way()));
        if (panelT_ < 1.0f) {   // coming with the panel, nothing of its own
            askPageSig_.clear();
            askDownOf_ = 0;
        }
        if (sig != askPageSig_) askPageT_ = askPageSig_.empty() ? 1.0f : 0.0f;
        askPageSig_ = sig;
        if (askPageT_ < 1.0f) {
            askPageT_ = std::min(1.0f, askPageT_ + lastDt_ / (reduceMotionActive() ? 0.1f : 0.15f));
            inlineAnimActive_ = true;
        }
        drawFaded(askPageT_, askPageT_ >= 0.5f, [&]() { drawAskPage(area); });
    }
    for (auto it = askImages_.begin(); it != askImages_.end();) {   // what is not on the page any more
        if (!it->second.second) releaseImage(it->second.first);
        it = it->second.second ? std::next(it) : askImages_.erase(it);
    }
    if (!askLargeUsed_) {
        releaseImage(askLargeImage_);
        askLargeNo_ = 0;
    }

    if (uses && !anyModalActive() && !askMenuOpen_) {
        const auto planUsage = ai_->planUsage();
        if (planUsage && !planUsage->limits.empty() && planRingRect_.width() > 0.0f) {
            const bool ringHover = hoveredWidgetId_ == "ask_plan_ring" || hoveredWidgetId_ == "ask_plan_card";
            if (!ringHover) planCardDismissedHover_ = false;
            if (planCardOpen_ || (ringHover && !planCardDismissedHover_)) drawPlanCard(r, *planUsage);
        } else {
            planCardOpen_ = false;
            planCardDismissedHover_ = false;
        }
    } else {
        planCardOpen_ = false;
        planCardDismissedHover_ = false;
    }

    if (uses && (askMenuOpen_ || askMenuT_ > 0.004f)) {
        const std::vector<MenuEntry> items = askMenuItems();
        const bool below = askMenuAt_.bottom + 52.0f + 32.0f * static_cast<float>(items.size()) <= frameHeight_, right = askMenu_ == AskMenu::Model;
        drawPopoverMenu(items, right ? r.right - 12.0f : askMenuAt_.left, below ? askMenuAt_.bottom + 4.0f : frameHeight_, right, askMenuOpen_, askMenuT_, frameWidth_, frameHeight_, "askm_menu", askMenuAt_.top - 4.0f);
    }

    drawSendCard(r);

    if (askTab_.empty()) return;
    const auto at = std::find_if(clickRegions_.begin(), clickRegions_.end(), [this](const ClickRegion& c) { return c.id == askTab_; });
    if (at != clickRegions_.end()) {
        const bool onCard = sendCard_ && (askTab_ == "ask_ok" || askTab_ == "ask_later" || askTab_ == "ask_speech_go" || askTab_ == "ask_speech_later");
        strokeRoundRect(at->rect.inflate(2.0f, 2.0f), 9.0f, onCard ? COL_TEXT_PRIMARY : COL_BORDER_FOCUS, 2.0f);   // the card has no accent
    } else {   // it went away with what it did
        askTab_.clear();
        if (focusedField_ == FocusedField::None) focusPanel();
    }
}

} // namespace cppdesk
