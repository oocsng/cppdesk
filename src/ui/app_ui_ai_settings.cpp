// The AI helper: its service, and Settings > AI helper.

#include "app_ui.hpp"
#include "theme.hpp"
#include "../core/secret_text.hpp"

#include <algorithm>
#include <cmath>

namespace cppdesk {

namespace {

// Text that may be a key, wiped when it goes
struct WipedText {
    std::string s;
    ~WipedText() { crypto_secure_zero(s.data(), s.size()); }
};

// Why this is not a key of this maker; empty when it looks like one
std::string keyProblem(std::string_view key, ai::Maker maker) {
    const bool claude = maker == ai::Maker::Claude;
    if (key.empty()) return "There is no text on the clipboard. Copy your key first.";
    if (key.starts_with("sk-ant-admin") || key.starts_with("sk-ant-api01-") || key.starts_with("sk-admin-")) return "This is an admin key. It can change the whole account. Make a normal API key.";
    const bool shaped = key.size() >= 20 && key.size() <= 512 && key.starts_with("sk-") && std::all_of(key.begin(), key.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_';
    });
    if (shaped && key.starts_with("sk-ant-") != claude)
        return claude ? "This is an OpenAI key. Choose ChatGPT above and paste it again." : "This is a Claude key. Choose Claude above and paste it again.";
    if (!shaped) return claude ? "This does not look like a Claude key. It starts with sk-ant-" : "This does not look like an OpenAI key. It starts with sk-";
    return {};
}

const char* keptText(ai::Kept kept) {
    switch (kept) {
        case ai::Kept::Sealed:     return "Kept on this PC, locked to your Windows account.";
        case ai::Kept::Keyring:    return "Kept in this system's keyring.";
        case ai::Kept::UntilClose: return "Kept only until you close CppDesk. This PC has no safe place for it.";
        case ai::Kept::OldKeyLeft: return "Kept until you close CppDesk. Another key may still be saved: use Remove.";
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
    if (showFileDrawer_ && drawerTab_ == DrawerTab::Diagnostics) network_.setDiagnosticsActive(false);
    showFileDrawer_ = false;   // it would lie over the page
    switchTab(ActiveTab::Settings);
    if (panelOpen_ && besideWidth() < kSettingsBeside) closePanel();
    focusedField_ = FocusedField::None;
    openSettingsPage(SettingsPage::AiHelper);
    shell_->invalidate();
}

const char* AppUi::sentTo(ai::Maker maker) {
    return maker == ai::Maker::OpenAI ? "Your questions, and what you add to them, also pictures of the other screen, are sent to OpenAI, the maker of ChatGPT."
                                      : "Your questions, and what you add to them, also pictures of the other screen, are sent to Anthropic, the maker of Claude.";
}

void AppUi::tickAi() {
    if (!ai_) return;
    const bool someone = someoneOnThisDesk();
    if (ai_->blocked() != someone) ai_->block(someone);   // first: what it stops is among the updates below
    if (someone) {
        const HostSessionStatus visit = snapshotHostStatus_ ? *snapshotHostStatus_ : network_.hostSessionStatus();
        if (!visit.paired && (visit.permissions & PERM_INPUT) != 0) aiVisitorHadInput_ = true;
        if (!visit.paired && (visit.permissions & PERM_FILE_TRANSFER) != 0) aiVisitorHadFiles_ = true;
    } else if (aiVisitorHadInput_ || aiVisitorHadFiles_) {
        const bool input = std::exchange(aiVisitorHadInput_, false), code = ai_->claudeCode().on;
        aiVisitorHadFiles_ = false;
        if (code || (input && (ai_->setup(ai::Maker::OpenAI).saved || ai_->setup(ai::Maker::Claude).saved || ai_->account().state == ai::SignIn::Done))) {   // Claude Code keeps its sign-in in a plain file
            aiVisitFilesOnly_ = !input && (!aiVisitCard_ || aiVisitFilesOnly_);
            aiVisitCard_ = true;
        }
        shell_->invalidate();
    }

    // Nobody looks at a page in the tray, and a visitor cannot use it: both count as leaving it
    const bool open = aiPageOpen() && !someone && shell_->windowPresence() == ui::WindowPresence::Shown;
    const bool working = ai_->setup(aiShown_).working;
    // How it ended matters more than what was said meanwhile; a list of models has its own place
    if ((aiWorking_ || aiTesting_) && !working && !aiPasted_ && !aiListSaid_[static_cast<int>(aiShown_)]) aiKeyNote_.clear();
    if (!open) {
        forgetAiKey();
        if (focusedField_ == FocusedField::AiKey) focusedField_ = FocusedField::None;
    } else if (aiTesting_) {
        const ai::AiSetup setup = ai_->setup(aiShown_);
        aiTesting_ = setup.working;
        aiAccepted_ = !setup.working && setup.saved && setup.fail == ai::AiFail::None;
        if (aiAccepted_) aiKey_.wipe();
    }
    aiWorking_ = working;
    // Also after a test that ended while the page was left
    if (aiKey_.empty() && ai_->setup(ai::Maker::OpenAI).saved) aiEurope_ = ai_->choice().europe;
    if (someone) aiSwitchAsk_.reset();
    if (!open && !aiSwitchAsk_) aiReplaceOk_.reset();
    const auto otherConnected = [this](ai::Maker m, ai::Way w) {
        for (ai::Maker om : { ai::Maker::OpenAI, ai::Maker::Claude })
            for (ai::Way ow : { ai::Way::Key, ai::Way::Account })
                if ((om != m || ow != w) && ai_->connected(om, ow)) return true;
        return false;
    };
    if (open && !aiPageWasOpen_ && focusedField_ == FocusedField::None && !ai_->setup(aiShown_).saved && !otherConnected(aiShown_, ai::Way::Key))
        focusedField_ = FocusedField::AiKey;
    aiPageWasOpen_ = open;
    if (open && !aiClipHold_) {
        holdClipboard(true);
    } else if (!open && aiClipHold_ && shell_->nowMs() - aiClipLookMs_ >= (aiClipUnread_ < 5 ? 500u : 10000u)) {   // each look at a program that hangs takes a moment
        aiClipLookMs_ = shell_->nowMs();
        bool unread = false;
        const WipedText clip{ ClipboardManager::getClipboardUtf8(unread) };
        aiClipUnread_ = unread ? aiClipUnread_ + 1 : 0;
        if (!unread && !looksLikeApiKey(clip.s) && CryptoUtils::sha256Hex(clip.s) != aiKeyHash_) holdClipboard(false);
    }
    if (!open || !pickOpen_ || pickId_ != "sett_ai_model") aiListed_ = false;
    else if (!aiListed_ && ai_->models().size() < 2 && ai_->listModels()) {
        aiListed_ = true;
        if (ai_->way() == ai::Way::Key) aiListSaid_[static_cast<int>(aiShown_)] = true;
    }

    const ai::AiChoice choice = ai_->choice();
    if (!(identity_.settings().ai == choice)) changeSettings([&](AppSettings& s) { s.ai = choice; });
    for (const ai::AiUpdate& u : ai_->takeUpdates()) onAiUpdate(u);
}

void AppUi::holdClipboard(bool hold) {
    if (hold) aiClipHold_.emplace();
    else aiClipHold_.reset();
}
void AppUi::keepOffClipboard(const std::string& text) {
    aiKeyHash_ = CryptoUtils::sha256Hex(text);
    network_.clipboardManager().blockText(aiKeyHash_);
}

void AppUi::aiKeyChar(char16_t ch) {
    if (!ai_ || someoneOnThisDesk()) return;
    if (ch == 22 || ch >= 32) {
        if (askBeforeReplaceAi(aiShown_, ai::Way::Key, [this]() { focusedField_ = FocusedField::AiKey; })) return;
    }
    if (ch == 22) {
        pasteAiKey();
    } else if (ch == u'\r' || ch == u'\n') {
        testAiKey();
    } else if (ch == u'\b' || ch == 127 || ch == 1) {
        ai_->stopTest(aiShown_);
        forgetAiKey();
    } else if (ch >= 32) {
        aiKeyNote_ = "Copy your key and paste it here. It can't be typed.";
        aiKeyNoteBad_ = false;
    }
    shell_->invalidate();
}

void AppUi::forgetAiKey() {
    aiKey_.wipe();
    aiKeyNote_.clear();
    aiTesting_ = aiWorking_ = aiAccepted_ = aiPasted_ = false;
    if (ai_->setup(ai::Maker::OpenAI).saved) aiEurope_ = ai_->choice().europe;
}

bool AppUi::takeOffClipboard(const std::string& text) {
    const WipedText now{ ClipboardManager::getClipboardUtf8() };
    if (!now.s.empty() && now.s != text) return true;   // empty is also what a clipboard says that another program has open
    return ClipboardManager::clearClipboard();
}

void AppUi::pasteAiKey() {
    const WipedText clip{ ClipboardManager::getClipboardUtf8() };
    WipedText key;
    key.s.reserve(clip.s.size());   // so that it does not grow and leave copies
    for (const char c : clip.s)
        if (c != ' ' && (c < '\t' || c > '\r')) key.s.push_back(c);
    aiKeyNote_ = keyProblem(key.s, aiShown_);
    aiKeyNoteBad_ = !aiKeyNote_.empty();
    // By its start too: a line break in the middle, or its length, can hide the shape of a key
    if (looksLikeApiKey(clip.s) || key.s.starts_with("sk-")) keepOffClipboard(clip.s);
    if (aiKeyNoteBad_) return;   // the key that is in the box stays
    network_.clipboardManager().blockText(CryptoUtils::sha256Hex(key.s));   // copied again it may come without the line end

    aiKey_ = ai::Secret(key.s);
    ai_->stopTest(aiShown_);   // it is about the one before
    aiTesting_ = aiWorking_ = false;
    aiPasted_ = true;
    if (!takeOffClipboard(clip.s)) {
        aiKeyNote_ = "The key may still be on the clipboard. Copy something else now.";
        aiKeyNoteBad_ = true;
    } else {
        aiKeyNote_ = onWindowsShell() ? "Taken off the clipboard. Windows may still list it: press Win+V and delete it there." : "Taken off the clipboard. A clipboard manager may still list it.";
    }
}

void AppUi::testAiKey() {
    if (!ai_ || aiKey_.empty() || someoneOnThisDesk() || ai_->blocked() || ai_->setup(aiShown_).working) return;
    aiKeyNote_.clear();
    aiAccepted_ = aiPasted_ = aiListSaid_[static_cast<int>(aiShown_)] = false;
    aiTesting_ = ai_->testKey(aiShown_, ai::Secret(aiKey_.view()), aiEurope_);
    if (!aiTesting_) {
        aiKeyNote_ = "The test could not start. Try again in a moment.";
        aiKeyNoteBad_ = true;
    }
}

void AppUi::showAiMaker(ai::Maker maker) {
    if (aiShown_ == maker) return;
    ai_->stopTest(aiShown_);
    aiShown_ = maker;
    forgetAiKey();
    settingsAsk_.clear();
    if (aiReplaceOk_ && aiReplaceOk_->first != maker) aiReplaceOk_.reset();
    const bool account = maker == ai::Maker::OpenAI ? ai_->account().state == ai::SignIn::Done : ai_->claudeCode().on;
    if (!account && !ai_->setup(maker).saved) return;   // only looking: the one with a key stays in use
    const ai::AiChoice before = ai_->choice();
    ai::AiChoice c = before;
    c.maker = maker;
    c.way = account ? ai::Way::Account : ai::Way::Key;   // before the key, which costs money
    const bool couldAsk = ai_->ready();
    ai_->choose(c);
    if (couldAsk && !ai_->ready()) ai_->choose(before);   // its key is kept, but cannot be used
}

bool AppUi::askBeforeReplaceAi(ai::Maker targetMaker, std::optional<ai::Way> targetWay, std::function<void()> go) {
    if (!ai_) {
        go();
        return false;
    }
    if (aiReplaceOk_ && aiReplaceOk_->first == targetMaker && (!aiReplaceOk_->second.has_value() || aiReplaceOk_->second == targetWay)) {
        go();
        return false;
    }
    std::vector<std::string> removed;
    const auto describe = [](ai::Maker m, ai::Way w) -> const char* {
        if (m == ai::Maker::OpenAI) return w == ai::Way::Key ? "your OpenAI API key" : "your ChatGPT sign-in";
        return w == ai::Way::Key ? "your Claude API key" : "your Claude Code setup";
    };
    for (ai::Maker m : { ai::Maker::OpenAI, ai::Maker::Claude }) {
        for (ai::Way w : { ai::Way::Key, ai::Way::Account }) {
            const bool same = targetWay ? (m == targetMaker && w == *targetWay) : (m == targetMaker);
            if (!same && ai_->connected(m, w)) removed.push_back(describe(m, w));
        }
    }
    // A talk is not tied to who answered it, also after Disconnect: its newest answer says where it has been
    const bool carried = std::any_of(askTalks_.begin(), askTalks_.end(), [targetMaker](const auto& k) {
        const auto& turns = k.second.turns;
        const auto had = std::find_if(turns.rbegin(), turns.rend(), [](const AskTurn& a) { return !a.answer.empty(); });
        return had != turns.rend() && had->maker != targetMaker;
    });
    if (removed.empty() && !carried) {
        go();
        return false;
    }
    std::string oldList;
    for (size_t i = 0; i < removed.size(); ++i) {
        if (i > 0) oldList += " and ";
        oldList += removed[i];
    }
    const char* newName = targetMaker == ai::Maker::OpenAI
        ? "ChatGPT"
        : (targetWay == ai::Way::Account ? "Claude Code" : "Claude");
    std::string words;
    if (!removed.empty())
        words = std::string("CppDesk uses one AI at a time. When ") + newName + " works, " + oldList + (removed.size() > 1 ? " are" : " is") + " removed from this PC.";
    if (std::any_of(askTalks_.begin(), askTalks_.end(), [](const auto& k) { return !k.second.turns.empty(); })) {
        if (!words.empty()) words += " ";
        words += "Your open chat goes to the new AI with your next question. Choose New chat first if you do not want that.";
    }
    focusedField_ = FocusedField::None;
    aiSwitchAsk_ = AiSwitchAsk{ words, [this, targetMaker, targetWay, act = std::move(go)]() {
        aiReplaceOk_ = { targetMaker, targetWay };
        act();
    } };
    shell_->invalidate();
    return true;
}

void AppUi::drawAiSwitchModal(float width, float height) {
    if (!aiSwitchAsk_ || someoneOnThisDesk()) return;
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.32f));
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "ai_switch_scrim", [this]() {
        aiSwitchAsk_.reset();
        shell_->invalidate();
    }, false });
    const float w = std::min(440.0f, width - 32.0f);
    const float textW = w - 48.0f;
    const float textH = std::ceil(canvas_->measureTextBlock(aiSwitchAsk_->words, ui::FontRole::Tooltip, textW).y);
    const float h = std::max(148.0f, 24.0f + 26.0f + 12.0f + textH + 22.0f + 34.0f + 22.0f);
    const UiRect card = { std::floor((width - w) * 0.5f), std::floor((height - h) * 0.5f), std::floor((width + w) * 0.5f), std::floor((height + h) * 0.5f) };
    clickRegions_.push_back({ card, "ai_switch_absorb", []() {}, false });
    drawCardSurface(card, 16.0f, 1.0f);
    const float x = card.left + 24.0f, rx = card.right - 24.0f, top = card.top + 22.0f;
    drawText("Change AI", { x, top, rx, top + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    drawText(aiSwitchAsk_->words, { x, top + 36.0f, rx, top + 40.0f + textH }, ui::FontRole::Tooltip, COL_TEXT_PRIMARY, ui::HAlign::Leading, ui::VAlign::Top);
    const float goW = std::max(84.0f, std::ceil(canvas_->measureTextWidth("Go on", ui::FontRole::Small)) + 26.0f);
    const float cancelW = std::max(84.0f, std::ceil(canvas_->measureTextWidth("Cancel", ui::FontRole::Small)) + 26.0f);
    const float btnTop = card.bottom - 54.0f, btnBot = card.bottom - 20.0f;
    const UiRect cancelR = { rx - goW - 10.0f - cancelW, btnTop, rx - goW - 10.0f, btnBot };
    const UiRect goR = { rx - goW, btnTop, rx, btnBot };
    drawButton("ai_switch_cancel", cancelR, "Cancel", COL_SEC_BTN_BG, COL_SEC_BTN_HV, COL_TEXT_PRIMARY, 8.0f, [this]() {
        aiSwitchAsk_.reset();
        shell_->invalidate();
    }, ui::FontRole::Small);
    drawButton("ai_switch_go", goR, "Go on", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f, [this]() {
        if (!aiSwitchAsk_) return;
        auto go = std::move(aiSwitchAsk_->go);
        aiSwitchAsk_.reset();
        if (go) go();
        shell_->invalidate();
    }, ui::FontRole::Small);
    const UiRect focusR = aiSwitchAsk_->focusGo ? goR : cancelR;
    strokeRoundRect(focusR.inflate(3.0f, 3.0f), 10.0f, COL_BORDER_FOCUS, 2.0f);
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
    const bool inUse = setup.saved && choice.maker == aiShown_ && ai_->way() == ai::Way::Key;
    const bool usable = !inUse || ai_->ready();   // a kept key may be unreadable, or be one that could not be removed
    const bool aboutList = aiListSaid_[static_cast<int>(aiShown_)];

    if (ai_->signInOffered()) drawChatGptAccount(x, rx, y);   // whatever maker the keys below are for, so that nothing moves away under a click
    if (ai_->claudeCodeOffered()) drawClaudeCode(x, rx, y);
    std::vector<SettingRow> rows;
    rows.push_back(controlRow("Maker", 200.0f, [=, this](const UiRect& c) {
        drawSegmented(c, { { "sett_ai_claude", "Claude", false, [this]() { showAiMaker(ai::Maker::Claude); } },
                           { "sett_ai_openai", "ChatGPT", false, [this]() { showAiMaker(ai::Maker::OpenAI); } } }, claude ? 0 : 1);
    }));
    const SettingRow getKey = actionRow(setup.saved ? "Your keys at " + site : "No key yet?",
        !setup.saved ? "You pay for a key separately, even with a plan." : claude ? "See when it ends, or delete a key for good." : "Set a limit there, or delete a key for good.", {
        { "sett_ai_get", setup.saved ? "Open" : "Get a key", false, [this, claude]() { shell_->openUrl(claude ? "https://platform.claude.com/keys/api-keys" : "https://platform.openai.com/api-keys"); } } });
    if (!setup.saved) rows.push_back(getKey);
    if (setup.saved) {
        rows.push_back(askFirst(setup.keyEnd.empty() ? "Saved key" : "Key ending in " + setup.keyEnd, usable ? keptText(setup.kept) : "Kept on this PC, but CppDesk can't use it.", { "sett_ai_remove", "Remove", true, [this]() {
            aiKeyNote_.clear();   // the service's words come in its place
            aiTesting_ = aiAccepted_ = aiListSaid_[static_cast<int>(aiShown_)] = false;
            ai_->removeAccount(aiShown_);
        } }, "Remove this key from CppDesk?", "Only deleting it at " + site + " turns it off for good.", "Remove"));
    }

    // The key box, and below it what happened and how to make a good key
    std::vector<std::pair<std::string, ui::Color>> lines;
    if (!aiKeyNote_.empty()) lines.push_back({ aiKeyNote_, aiKeyNoteBad_ ? COL_DANGER_TEXT : COL_TEXT_PRIMARY });
    else if (setup.working && !aboutList) lines.push_back({ aiTesting_ ? "Testing the key..." : "One moment...", COL_TEXT_PRIMARY });
    else if (!setup.say.empty() && !aboutList) lines.push_back({ setup.say, setup.fail != ai::AiFail::None || !usable ? COL_DANGER_TEXT : COL_TEXT_PRIMARY });
    if (aiAccepted_ && aiKeyNote_.empty()) lines.push_back({ "The test only lists models, so it can't tell if there is credit.", COL_TEXT_PRIMARY });
    // Where no plan can be used instead, somebody with one must not think it is meant
    if (!(claude ? ai_->claudeCodeOffered() : ai_->signInOffered()))
        lines.push_back({ claude ? "This needs a Claude API key. A Claude plan does not include one." : "This needs an OpenAI API key. A ChatGPT plan does not include one.", COL_TEXT_SECONDARY });
    lines.push_back({ sentTo(aiShown_), COL_TEXT_SECONDARY });
    // Anthropic has no spending limit for one key, only for a workspace
    lines.push_back({ claude ? "Make a key only for CppDesk, with an end date, in a workspace with a small spending limit."
                             : "Make a key only for CppDesk, with a small spending limit and an end date.", COL_TEXT_SECONDARY });
    lines.push_back({ "Copy and paste between computers is off while this page is open.", COL_TEXT_SECONDARY });
    float below = 0.0f;
    for (const auto& [text, color] : lines) below += std::ceil(canvas_->measureTextBlock(text, ui::FontRole::Tooltip, rx - x - 32.0f).y) + 6.0f;
    rows.push_back({ 58.0f + below + 6.0f, [=, this](const UiRect& r) {
        const char* const label = aiTesting_ ? "Testing..." : "Test and save";
        const float w = std::ceil(canvas_->measureTextWidth("Test and save", ui::FontRole::Small)) + 26.0f;
        const UiRect button = { r.right - w, r.top + 14.0f, r.right, r.top + 46.0f };
        const bool ready = !aiKey_.empty() && !setup.working;
        // Always the same dots: their number would say how long the key is
        drawTextField("field_ai_key", FocusedField::AiKey, { r.left, button.top, button.left - 10.0f, button.bottom }, aiKey_.empty() ? "" : "************",
                      setup.saved ? "Paste a new key to replace it" : "Paste your " + maker + " key", true);
        if (!clickRegions_.empty() && clickRegions_.back().id == "field_ai_key") {
            clickRegions_.back().onClick = [this]() {
                askBeforeReplaceAi(aiShown_, ai::Way::Key, [this]() { focusedField_ = FocusedField::AiKey; });
            };
        }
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
            if (!aiKey_.empty() || !ai_->setup(ai::Maker::OpenAI).saved) return;   // for the key in the box, once it is accepted
            ai::AiChoice c = ai_->choice();
            c.europe = aiEurope_;
            ai_->choose(c);
        }, "For keys of a project that keeps its data in Europe.", true));
    }
    if (setup.saved) rows.push_back(getKey);
    drawGroup("Do you have an API key?", rows, x, rx, y);

    if (inUse && usable) {
        const ai::AiUsage used = ai_->usage();
        std::vector<SettingRow> questions = { aiModelRow(claude ? &ai::AiChoice::claudeModel : &ai::AiChoice::openAiModel) };
        const std::string list = !aboutList ? "" : setup.working ? "Asking for the list of models..." : setup.say;
        if (!list.empty()) {
            questions.push_back({ std::ceil(canvas_->measureTextBlock(list, ui::FontRole::Tooltip, rx - x - 32.0f).y) + 24.0f, [=, bad = setup.fail != ai::AiFail::None](const UiRect& r) {
                float top = r.top + 12.0f;
                words(list, r.left, r.right, top, bad ? COL_DANGER_TEXT : COL_TEXT_PRIMARY);
            } });
        }
        SettingRow count = actionRow(std::to_string(used.questions) + (used.questions == 1 ? " question" : " questions"),
                  "About " + roundTokens(used.tokensIn + used.tokensOut) + " tokens used since CppDesk was started", {
            { "sett_ai_usage", "Usage", false, [this, claude]() { shell_->openUrl(claude ? "https://platform.claude.com/spending/api-usage" : "https://platform.openai.com/usage"); } } });
        questions.push_back({ count.height, [this, draw = count.draw](const UiRect& r) {
            draw(r);
            activeTooltips_.push_back({ { r.left, r.top, r.right - 100.0f, r.bottom }, kTokensTip, "" });
        } });
        drawGroup("Questions", questions, x, rx, y);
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
    const bool on = aiVisitCard_ && !guiding() && !someoneOnThisDesk();   // a visitor must not take it away
    const float t = glideTo("ai_visit_card", on ? 100.0f : 0.0f) * 0.01f;
    if (t < 0.01f) return;
    const bool files = aiVisitFilesOnly_, account = !files && ai_->account().state == ai::SignIn::Done;
    const bool key = !files && (ai_->setup(ai::Maker::OpenAI).saved || ai_->setup(ai::Maker::Claude).saved);
    std::string text;
    for (const char* todo : { key ? "replace your AI key" : "", account ? "sign out of ChatGPT" : "", files || ai_->claudeCode().on ? "sign out in Claude Code with /logout and sign in again" : "" })
        if (*todo) text += (text.empty() ? "" : " and ") + std::string(todo);
    if (text.empty()) text = "replace your AI key";   // it was taken away since
    text[0] = static_cast<char>(text[0] - 32);
    text = (files ? "Someone could open files on this PC. " : "Someone controlled this PC. ") + text + " if you do not trust them.";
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
