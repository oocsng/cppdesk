// The AI helper: its service, and Settings > AI helper.

#include "app_ui.hpp"
#include "theme.hpp"
#include "../core/secret_text.hpp"

#include <algorithm>
#include <cmath>

namespace cppdesk {

namespace {

uint8_t noteBit(ai::Maker maker, ai::Way way) {
    return static_cast<uint8_t>(1 << (2 * static_cast<int>(maker) + static_cast<int>(way)));
}

// Text that may be a key, wiped when it goes
struct WipedText {
    std::string s;
    ~WipedText() { crypto_secure_zero(s.data(), s.size()); }
};

// Why this is not a key of this maker; empty when it looks like one
std::string keyProblem(std::string_view key, ai::Maker maker) {
    const bool claude = maker == ai::Maker::Claude;
    if (key.empty()) return "There is no text on the clipboard. Copy your key first.";
    if (key.starts_with("sk-ant-admin") || key.starts_with("sk-admin-")) return "This is an admin key. It can change the whole account. Make a normal API key.";
    const bool shaped = key.size() >= 20 && key.size() <= 512 && key.starts_with("sk-") && std::all_of(key.begin(), key.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_';
    });
    if (shaped && key.starts_with("sk-ant-") != claude)
        return claude ? "This is an OpenAI key. Choose OpenAI above and paste it again." : "This is a Claude key. Choose Claude above and paste it again.";
    if (!shaped) return claude ? "This does not look like a Claude key. It starts with sk-ant-" : "This does not look like an OpenAI key. It starts with sk-";
    return {};
}

const char* keptText(ai::Kept kept) {
    switch (kept) {
        case ai::Kept::Sealed:     return "Kept on this PC, locked to your Windows account.";
        case ai::Kept::Keyring:    return "Kept in this system's keyring.";
        case ai::Kept::UntilClose: return "Kept only until you close CppDesk. This PC has no safe place for it.";
        case ai::Kept::OldKeyLeft: return "Kept only until you close CppDesk. It could not be saved.";
    }
    return "";
}

} // namespace

void AppUi::setAiService(std::unique_ptr<ai::AiService> service) {
    ai_ = std::move(service);
    if (!ai_) return;
    aiShown_ = ai_->maker();
    aiEurope_ = ai_->choice().europe;
}

bool AppUi::aiReady() const { return ai_ && ai_->ready() && !ai_->blocked() && !someoneOnThisDesk(); }

void AppUi::openAiSettings() {
    if (!ai_) return;
    closeHelp();
    switchTab(ActiveTab::Settings);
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
    if (someone) {
        const HostSessionStatus visit = snapshotHostStatus_ ? *snapshotHostStatus_ : network_.hostSessionStatus();
        if (!visit.paired && (visit.permissions & PERM_INPUT) != 0) aiVisitorHadInput_ = true;
    } else if (aiVisitorHadInput_) {
        aiVisitorHadInput_ = false;
        if (ai_->setup(ai::Maker::OpenAI).saved || ai_->setup(ai::Maker::Claude).saved) aiVisitCard_ = true;
        shell_->invalidate();
    }

    const bool open = aiPageOpen();
    if (someone || !open) {   // a key that was not tested is forgotten
        aiKey_.wipe();
        aiKeyNote_.clear();
        aiTested_ = aiListed_ = false;
        if (focusedField_ == FocusedField::AiKey) focusedField_ = FocusedField::None;
    }
    if (open && !aiPageWasOpen_ && !someone && focusedField_ == FocusedField::None && !ai_->setup(aiShown_).saved) focusedField_ = FocusedField::AiKey;
    aiPageWasOpen_ = open;
    if (open && !aiClipHeld_) {
        holdClipboard(true);
    } else if (!open && aiClipHeld_ && shell_->nowMs() - aiClipLookMs_ >= 500) {
        aiClipLookMs_ = shell_->nowMs();
        const WipedText clip{ ClipboardManager::getClipboardUtf8() };
        if (!looksLikeApiKey(clip.s) && CryptoUtils::sha256Hex(clip.s) != aiKeyHash_) holdClipboard(false);
    }
    if (open && pickOpen_ && pickId_ == "sett_ai_model" && !aiListed_ && ai_->models().size() < 2) aiListed_ = ai_->listModels();

    const ai::AiChoice choice = ai_->choice();
    if (!(identity_.settings().ai == choice)) changeSettings([&](AppSettings& s) { s.ai = choice; });
    for (const ai::AiUpdate& u : ai_->takeUpdates()) onAiUpdate(u);
}

void AppUi::onAiUpdate(const ai::AiUpdate&) {}   // the panel's

// shortcut: only notes it; the clipboard's own pause and block come from another branch and are called in these two
void AppUi::holdClipboard(bool hold) { aiClipHeld_ = hold; }
void AppUi::keepOffClipboard(const std::string& text) { aiKeyHash_ = CryptoUtils::sha256Hex(text); }

void AppUi::aiKeyChar(char16_t ch) {
    if (!ai_ || someoneOnThisDesk()) return;
    if (ch == 22) {
        pasteAiKey();
    } else if (ch == u'\r' || ch == u'\n') {
        testAiKey();
    } else if (ch == u'\b' || ch == 127 || ch == 1) {
        aiKey_.wipe();
        aiKeyNote_.clear();
    } else if (ch >= 32) {
        aiKeyNote_ = "Copy your key and paste it here. It can't be typed.";
        aiKeyNoteBad_ = false;
    }
    shell_->invalidate();
}

void AppUi::pasteAiKey() {
    const WipedText clip{ ClipboardManager::getClipboardUtf8() };
    WipedText key;
    key.s.reserve(clip.s.size());   // so that it does not grow and leave copies
    for (const char c : clip.s)
        if (c != ' ' && (c < '\t' || c > '\r')) key.s.push_back(c);
    aiKey_.wipe();
    aiKeyNote_ = keyProblem(key.s, aiShown_);
    aiKeyNoteBad_ = !aiKeyNote_.empty();
    if (!aiKeyNoteBad_ || looksLikeApiKey(clip.s)) keepOffClipboard(clip.s);
    if (aiKeyNoteBad_) return;

    aiKey_ = ai::Secret(key.s);
    const WipedText now{ ClipboardManager::getClipboardUtf8() };
    if (now.s == clip.s && !ClipboardManager::clearClipboard()) {
        aiKeyNote_ = "The key is still on the clipboard. Copy something else now.";
        aiKeyNoteBad_ = true;
    } else {
        aiKeyNote_ = onWindowsShell() ? "Taken off the clipboard. Windows may still list it: press Win+V and delete it there." : "Taken off the clipboard. A clipboard manager may still list it.";
    }
}

void AppUi::testAiKey() {
    if (!ai_ || aiKey_.empty() || someoneOnThisDesk() || ai_->blocked() || ai_->setup(aiShown_).working) return;
    aiKeyNote_.clear();
    aiTested_ = ai_->testKey(aiShown_, std::move(aiKey_), aiEurope_);
    if (!aiTested_) {
        aiKeyNote_ = "The test could not start. Paste the key again in a moment.";
        aiKeyNoteBad_ = true;
    }
}

void AppUi::showAiMaker(ai::Maker maker) {
    if (aiShown_ == maker) return;
    aiShown_ = maker;
    aiKey_.wipe();
    aiKeyNote_.clear();
    aiTested_ = aiListed_ = false;
    settingsAsk_.clear();
    if (!ai_->setup(maker).saved) return;   // only looking: the one with a key stays in use
    ai::AiChoice c = ai_->choice();
    c.maker = maker;
    c.way = ai::Way::Key;
    ai_->choose(c);
}

void AppUi::drawSettingsAi(float x, float rx, float& y) {
    if (!ai_) return;
    // Words over as many lines as they need: only this font wraps
    auto words = [this](const std::string& text, float left, float right, float& top, ui::Color color) {
        const float h = std::ceil(canvas_->measureTextBlock(text, ui::FontRole::Tooltip, right - left).y);
        canvas_->drawText(text, { left, top, right, top + h + 4.0f }, ui::FontRole::Tooltip, color, ui::HAlign::Leading, ui::VAlign::Top);
        top += h;
    };
    drawText("Ask an AI about CppDesk, or about the computer you are connected to. This is optional.", { x, y, rx, y + 20.0f }, ui::FontRole::Body, COL_TEXT_SECONDARY);
    y += 40.0f;
    if (someoneOnThisDesk() || ai_->blocked()) {
        drawGroup("", { { 52.0f, [this](const UiRect& r) {
            drawText("Not available while someone is connected to this PC", r, ui::FontRole::Body, COL_TEXT_PRIMARY);
        } } }, x, rx, y);
        return;
    }

    const bool claude = aiShown_ == ai::Maker::Claude;
    const std::string maker = claude ? "Claude" : "OpenAI", site = claude ? "Anthropic" : "OpenAI";
    const ai::AiSetup setup = ai_->setup(aiShown_);
    const ai::AiChoice choice = ai_->choice();

    std::vector<SettingRow> rows;
    rows.push_back(controlRow("Maker", 200.0f, [=, this](const UiRect& c) {
        drawSegmented(c, { { "sett_ai_openai", "OpenAI", false, [this]() { showAiMaker(ai::Maker::OpenAI); } },
                           { "sett_ai_claude", "Claude", false, [this]() { showAiMaker(ai::Maker::Claude); } } }, claude ? 1 : 0);
    }));
    if (setup.saved) {
        rows.push_back(askFirst("Key ending in " + setup.keyEnd, keptText(setup.kept), { "sett_ai_remove", "Remove", true, [this]() {
            aiTested_ = false;
            ai_->removeAccount(aiShown_);
        } }, "Remove this key from CppDesk?", "Only deleting it at " + site + " turns it off for good.", "Remove"));
    }

    // The key box, and below it what happened and how to make a good key
    std::vector<std::pair<std::string, ui::Color>> lines;
    if (!aiKeyNote_.empty()) lines.push_back({ aiKeyNote_, aiKeyNoteBad_ ? COL_DANGER_TEXT : COL_TEXT_PRIMARY });
    else if (setup.working) lines.push_back({ "Testing the key...", COL_TEXT_PRIMARY });
    else if (!setup.say.empty()) lines.push_back({ setup.say, setup.fail != ai::AiFail::None ? COL_DANGER_TEXT : COL_TEXT_PRIMARY });
    else if (aiTested_ && setup.saved) lines.push_back({ "Key accepted. The test only lists models, so it can't tell if there is credit.", COL_TEXT_PRIMARY });
    if (setup.saved && setup.kept == ai::Kept::OldKeyLeft)
        lines.push_back({ "An older key could not be removed: after a restart the old one is back. Delete that key at " + site + ", then paste this one again.", COL_WARNING });
    lines.push_back({ "Make a key only for CppDesk, with a small spending limit and an end date.", COL_TEXT_SECONDARY });
    float below = 0.0f;
    for (const auto& [text, color] : lines) below += std::ceil(canvas_->measureTextBlock(text, ui::FontRole::Tooltip, rx - x - 32.0f).y) + 6.0f;
    rows.push_back({ 58.0f + below + 6.0f, [=, this](const UiRect& r) {
        const char* const label = setup.working ? "Testing..." : "Test and save";
        const float w = std::ceil(canvas_->measureTextWidth("Test and save", ui::FontRole::Small)) + 26.0f;
        const UiRect button = { r.right - w, r.top + 14.0f, r.right, r.top + 46.0f };
        const bool ready = !aiKey_.empty() && !setup.working;
        // Always the same dots: their number would say how long the key is
        drawTextField("field_ai_key", FocusedField::AiKey, { r.left, button.top, button.left - 10.0f, button.bottom }, aiKey_.empty() ? "" : "************",
                      setup.saved ? "Paste a new key to replace it" : "Paste your " + maker + " key", true);
        drawButton("sett_ai_test", button, label, ready ? COL_PRIMARY_ACCENT : COL_SEC_BTN_BG, ready ? COL_PRIMARY_ACCENT_HV : COL_SEC_BTN_HV,
                   ready ? COL_TEXT_ON_ACCENT : COL_TEXT_MUTED, 7.0f, [this]() { testAiKey(); }, ui::FontRole::Small);
        float top = r.top + 58.0f;
        for (const auto& [text, color] : lines) {
            words(text, r.left, r.right, top, color);
            top += 6.0f;
        }
    } });
    if (!claude) {
        rows.push_back(switchRow("sett_ai_europe", "Europe", aiEurope_, [this]() {
            aiEurope_ = !aiEurope_;
            ai::AiChoice c = ai_->choice();
            c.europe = aiEurope_;
            if (ai_->setup(ai::Maker::OpenAI).saved) ai_->choose(c);
        }, "For keys of a project that keeps its data in Europe.", true));
    }
    rows.push_back(actionRow(setup.saved ? "Your keys at " + site : "No key yet?", setup.saved ? "Set a limit there, or delete a key for good." : "You pay for a key separately, even with a plan.", {
        { "sett_ai_get", setup.saved ? "Open" : "Get a key", false, [this, claude]() { shell_->openUrl(claude ? "https://platform.claude.com/settings/keys" : "https://platform.openai.com/api-keys"); } } }));
    drawGroup("Do you have an API key?", rows, x, rx, y);

    if (setup.saved && choice.maker == aiShown_) {
        const std::vector<ai::AiModel> models = ai_->models();
        const std::string& chosen = claude ? choice.claudeModel : choice.openAiModel;
        std::vector<MenuEntry> values;
        for (const ai::AiModel& m : models) {
            values.push_back({ "sett_ai_model_" + m.id, m.name, false, [this, claude, id = m.id]() {
                ai::AiChoice c = ai_->choice();
                (claude ? c.claudeModel : c.openAiModel) = id;
                ai_->choose(c);
            }, {}, chosen.empty() ? &m == &models.front() : m.id == chosen });
        }
        if (std::none_of(values.begin(), values.end(), [](const MenuEntry& e) { return e.checked; }) && !chosen.empty())
            values.push_back({ "sett_ai_model_now", chosen, false, []() {}, {}, true });   // the list was not asked for yet
        const ai::AiUsage used = ai_->usage();
        drawGroup("Questions", {
            pickRow("Model", "Which one answers.", "sett_ai_model", values),
            actionRow(std::to_string(used.questions) + (used.questions == 1 ? " question" : " questions") + " since CppDesk was started",
                      std::to_string(used.tokensIn) + " tokens sent, " + std::to_string(used.tokensOut) + " received", {
                { "sett_ai_usage", "Usage", false, [this, claude]() { shell_->openUrl(claude ? "https://platform.claude.com/usage" : "https://platform.openai.com/usage"); } } }),
        }, x, rx, y);
    }

    for (const char* line : { "A program or a visitor that controls this PC can read what you can read, and that includes the key.",
                              "AI answers can be wrong. Check before you act.", "CppDesk is not made or approved by OpenAI or Anthropic." }) {
        words(line, x, rx, y, COL_TEXT_MUTED);
        y += 4.0f;
    }
    y += 24.0f;
}

// After a visit: stays until somebody answers it, because nobody may be at this PC when the visitor leaves
void AppUi::drawAiVisitCard(float width, float height) {
    const bool on = aiVisitCard_ && !guiding();
    const float t = glideTo("ai_visit_card", on ? 100.0f : 0.0f) * 0.01f;
    if (t < 0.01f) return;
    const std::string text = "Someone controlled this PC. Replace your AI key if you do not trust them.";
    const float w = 340.0f, textH = std::ceil(canvas_->measureTextBlock(text, ui::FontRole::Tooltip, w - 36.0f).y);
    const float h = textH + 76.0f, bottom = height - 78.0f + (1.0f - t) * 12.0f;   // above the toast
    const UiRect card = { width - w - 22.0f, bottom - h, width - 22.0f, bottom };
    const size_t regions = clickRegions_.size();
    clickRegions_.push_back({ card, "ai_visit_absorb", []() {}, false });
    canvas_->pushOpacity(t);
    drawCardSurface(card, 14.0f, 1.0f);
    canvas_->drawText(text, { card.left + 18.0f, card.top + 16.0f, card.right - 18.0f, card.top + 20.0f + textH }, ui::FontRole::Tooltip, COL_TEXT_PRIMARY,
                      ui::HAlign::Leading, ui::VAlign::Top);
    const UiRect open = { card.right - 18.0f - 116.0f, card.bottom - 46.0f, card.right - 18.0f, card.bottom - 16.0f };
    drawButton("ai_visit_open", open, "Open settings", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 7.0f, [this]() {
        aiVisitCard_ = false;
        openAiSettings();
    }, ui::FontRole::Small);
    drawButton("ai_visit_close", { open.left - 8.0f - 78.0f, open.top, open.left - 8.0f, open.bottom }, "Dismiss", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY,
               7.0f, [this]() { aiVisitCard_ = false; }, ui::FontRole::Small);
    canvas_->popOpacity();
    if (!on) clickRegions_.erase(clickRegions_.begin() + static_cast<std::ptrdiff_t>(regions), clickRegions_.end());   // fading away
}

} // namespace cppdesk
