// Settings > AI helper: "Continue with ChatGPT" and "Run AI assistant on this PC".

#include "app_ui.hpp"
#include "theme.hpp"

#include <algorithm>
#include <cmath>

namespace cppdesk {

void AppUi::startChatGpt(bool another) {
    const std::string address = ai_->startSignIn(another);
    if (!address.empty()) shell_->openUrl(address);
}

void AppUi::openPlanUsage() { shell_->openUrl("https://chatgpt.com/settings/usage"); }

// The model of the maker and way in use; mine: where its choice is kept
AppUi::SettingRow AppUi::aiModelRow(std::string ai::AiChoice::* mine) {
    const std::vector<ai::AiModel> models = ai_->models();
    const std::string chosen = ai_->choice().*mine;
    std::vector<MenuEntry> values;
    for (const ai::AiModel& m : models) {
        values.push_back({ "sett_ai_model_" + m.id, m.name, false, [this, mine, id = m.id]() {
            ai::AiChoice c = ai_->choice();
            c.*mine = id;
            ai_->choose(c);
        }, {}, chosen.empty() ? &m == &models.front() : m.id == chosen });
    }
    if (std::none_of(values.begin(), values.end(), [](const MenuEntry& e) { return e.checked; }) && !chosen.empty())
        values.push_back({ "sett_ai_model_now", chosen, false, []() {}, {}, true });   // the list was not asked for yet
    return pickRow("Model", "Which one answers.", "sett_ai_model", values);
}

// Words over as many lines as they need, below the rows of a group
AppUi::SettingRow AppUi::aiLinesRow(std::vector<std::pair<std::string, ui::Color>> lines, float width) {
    // Only this font wraps
    const auto heightOf = [this](const std::string& text, float w) { return std::ceil(canvas_->measureTextBlock(text, ui::FontRole::Tooltip, w).y); };
    float h = 18.0f;
    for (const auto& line : lines) h += heightOf(line.first, width - 32.0f) + 6.0f;
    return { h, [=, this](const UiRect& r) {
        float top = r.top + 12.0f;
        for (const auto& [text, color] : lines) {
            const float lineH = heightOf(text, r.right - r.left);
            canvas_->drawText(text, { r.left, top, r.right, top + lineH + 4.0f }, ui::FontRole::Tooltip, color, ui::HAlign::Leading, ui::VAlign::Top);
            top += lineH + 6.0f;
        }
    } };
}

void AppUi::drawChatGptAccount(float x, float rx, float& y) {
    const ai::AiAccount account = ai_->account();
    const ai::AiChoice choice = ai_->choice();
    const bool inUse = choice.maker == ai::Maker::OpenAI && choice.way == ai::Way::Account;
    std::vector<SettingRow> rows;
    std::vector<std::pair<std::string, ui::Color>> lines;
    if (!account.say.empty()) lines.push_back({ account.say, account.fail != ai::AiFail::None ? COL_DANGER_TEXT : COL_TEXT_PRIMARY });

    switch (account.state) {
        case ai::SignIn::None:
            if (account.working) {
                rows.push_back(actionRow("ChatGPT", "One moment...", {}));
                break;
            }
            rows.push_back(actionRow("Use your ChatGPT plan", "You sign in with your browser.", {
                { "sett_gpt_start", "Continue with ChatGPT", false, [this]() {
                    askBeforeReplaceAi(ai::Maker::OpenAI, ai::Way::Account, [this]() { startChatGpt(false); });
                } } }));
            rows.push_back(actionRow("Another account", "Not the one from last time.", {
                { "sett_gpt_other", "Use another account", false, [this]() {
                    askBeforeReplaceAi(ai::Maker::OpenAI, ai::Way::Account, [this]() { startChatGpt(true); });
                } } }));
            // Said before the first sign-in: what is sent, to whom, and how to stop
            lines.push_back({ "Your questions, and what you add to them, are sent to OpenAI under your ChatGPT plan. They may be used for training unless you turn that off in ChatGPT, and they count against your plan.", COL_TEXT_SECONDARY });
            lines.push_back({ "For other people's screens an API key is the better choice.", COL_TEXT_SECONDARY });
            lines.push_back({ "To stop, sign out here, or disconnect CppDesk in ChatGPT: Settings > Security and login > Sign in with ChatGPT.", COL_TEXT_SECONDARY });
            break;
        case ai::SignIn::Browser:
            rows.push_back(actionRow(account.working ? "Signing in..." : "Go on in your browser", "CppDesk waits 5 minutes.", {
                { "sett_gpt_cancel", "Cancel", false, [this]() { ai_->cancelSignIn(); } } }));
            lines.push_back({ "If ChatGPT says that this is not available, press Cancel and use an API key.", COL_TEXT_SECONDARY });
            lines.push_back({ "Never send the address in your browser to anyone.", COL_TEXT_SECONDARY });
            break;
        case ai::SignIn::IsThisYou:
            rows.push_back(actionRow("Is this you?", account.who, account.working ? std::vector<MenuEntry>{} : std::vector<MenuEntry>{
                { "sett_gpt_no", "No", false, [this]() { ai_->answerIsThisYou(false); } },
                { "sett_gpt_yes", "Yes, use it", false, [this]() { ai_->answerIsThisYou(true); } } }));
            lines.push_back({ "Only say yes if this is your own ChatGPT account.", COL_TEXT_SECONDARY });
            break;
        case ai::SignIn::Done: {
            rows.push_back(askFirst("Signed in to ChatGPT", account.who, { "sett_gpt_out", "Sign out", true, [this]() { ai_->signOut(); } },
                "Sign out of ChatGPT?", "To use your plan again, you sign in again.", "Sign out"));
            if (!inUse || ai_->setup(aiShown_).saved) {
                rows.push_back(controlRow("Answer with", 220.0f, [=, this](const UiRect& c) {
                    const auto use = [this](ai::Way way) {
                        ai::AiChoice next = ai_->choice();
                        next.maker = way == ai::Way::Account ? ai::Maker::OpenAI : aiShown_;
                        next.way = way;
                        ai_->choose(next);
                    };
                    drawSegmented(c, { { "sett_gpt_plan", "ChatGPT plan", false, [use]() { use(ai::Way::Account); } },
                                       { "sett_gpt_key", "API key", false, [use]() { use(ai::Way::Key); } } }, inUse ? 0 : 1);
                }));
            }
            if (inUse) rows.push_back(aiModelRow(&ai::AiChoice::planModel));
            const uint32_t asked = ai_->usage().questions;
            rows.push_back(actionRow(inUse ? "Using your ChatGPT plan" : "Your ChatGPT plan", std::to_string(asked) + (asked == 1 ? " question" : " questions") + " since CppDesk was started", {
                { "sett_gpt_usage", "Manage usage", false, [this]() { openPlanUsage(); } } }));
            if (inUse) lines.push_back({ "Questions count against your ChatGPT plan. You can set a limit for CppDesk in ChatGPT.", COL_TEXT_SECONDARY });
            break;
        }
    }

    if (!lines.empty()) rows.push_back(aiLinesRow(std::move(lines), rx - x));
    drawGroup("Do you have a ChatGPT plan?", rows, x, rx, y);
}

void AppUi::drawClaudeCode(float x, float rx, float& y) {
    const ai::AiClaudeCode code = ai_->claudeCode();
    const bool inUse = code.on && ai_->maker() == ai::Maker::Claude && ai_->way() == ai::Way::Account;
    std::vector<MenuEntry> buttons;
    if (code.working) buttons.push_back({ "sett_code_cancel", "Cancel", false, [this]() { ai_->stopClaudeCodeCheck(); } });
    else buttons.push_back({ "sett_code_check", code.on ? "Check again" : "Check", false, [this]() {
        askBeforeReplaceAi(ai::Maker::Claude, ai::Way::Account, [this]() { ai_->checkClaudeCode(); });
    } });
    if (code.on && !code.working) buttons.push_back({ "sett_code_off", "Turn off", false, [this]() { ai_->claudeCodeOff(); } });
    std::vector<SettingRow> rows{ actionRow("Run AI assistant on this PC", "Runs Claude Code on this PC with your own account.", buttons) };
    std::vector<std::pair<std::string, ui::Color>> lines;
    if (code.working) lines.push_back({ "One moment...", COL_TEXT_PRIMARY });
    else if (!code.say.empty()) lines.push_back({ code.say, code.fail != ai::AiFail::None ? COL_DANGER_TEXT : COL_TEXT_PRIMARY });
    const std::pair<std::string, ui::Color> others{ "If you or your employer set up another address or rules in Claude Code, they hold here too, and others may see your questions.", COL_TEXT_SECONDARY };
    if (code.on) {
        if (!code.who.empty()) lines.push_back({ "It uses " + code.who + ".", COL_TEXT_PRIMARY });
        if (!inUse || ai_->setup(aiShown_).saved) {
            rows.push_back(controlRow("Answer with", 220.0f, [=, this](const UiRect& c) {
                const auto use = [this](ai::Way way) {
                    ai::AiChoice next = ai_->choice();
                    next.maker = way == ai::Way::Account ? ai::Maker::Claude : aiShown_;
                    next.way = way;
                    ai_->choose(next);
                    if (way == ai::Way::Account) showAiMaker(ai::Maker::Claude);
                };
                drawSegmented(c, { { "sett_code_use", "Claude Code", false, [use]() { use(ai::Way::Account); } },
                                   { "sett_code_key", "API key", false, [use]() { use(ai::Way::Key); } } }, inUse ? 0 : 1);
            }));
        }
        if (inUse) rows.push_back(aiModelRow(&ai::AiChoice::claudeCodeModel));
        lines.push_back(others);
        lines.push_back({ "Turn off, and CppDesk does not start Claude Code any more. Your sign-in there stays as it is.", COL_TEXT_SECONDARY });
        lines.push_back({ "To sign out of your account itself, open Claude Code and type /logout. CppDesk never does that.", COL_TEXT_SECONDARY });
    } else {   // said before the first start: what is started, what is sent, to whom, and who else may see it
        lines.push_back({ "You need Claude Code from Anthropic on this PC, and to be signed in there. CppDesk does not install it and never sees your sign-in. Check starts it and asks it one short question.", COL_TEXT_SECONDARY });
        lines.push_back({ "Your questions, and what you add to them, are sent to Anthropic under your own account, and they count against your plan. On a personal plan your Claude setting decides if they may be used for training and kept up to 5 years.", COL_TEXT_SECONDARY });
        lines.push_back(others);
        lines.push_back({ "For other people's screens an API key is the better choice.", COL_TEXT_SECONDARY });
    }
    rows.push_back(aiLinesRow(std::move(lines), rx - x));
    drawGroup("Do you have a Claude plan?", rows, x, rx, y);
}

// OpenAI's guidelines for apps want this said in a window of its own after the first sign-in, and never again
bool AppUi::planWindowOpen() const {
    return aiPageOpen() && !someoneOnThisDesk() && !guiding() && ai_->maker() == ai::Maker::OpenAI && ai_->way() == ai::Way::Account && ai_->account().state == ai::SignIn::Done && !identity_.settings().aiPlanSaid;
}

void AppUi::closePlanWindow() {
    if (planWindowOpen()) changeSettings([](AppSettings& s) { s.aiPlanSaid = true; });
    shell_->invalidate();
}

void AppUi::drawPlanWindow(float width, float height) {
    const float t = glideTo("gpt_plan_window", planWindowOpen() ? 100.0f : 0.0f) * 0.01f;
    if (t < 0.01f || someoneOnThisDesk()) return;
    fillRoundRect({ 0.0f, 0.0f, width, height }, 0.0f, rgba(0, 0, 0, 0.30f * t));
    clickRegions_.push_back({ { 0.0f, 0.0f, width, height }, "gpt_plan_scrim", [this]() { closePlanWindow(); }, false });
    const float w = 440.0f, h = 178.0f;
    const UiRect card = { (width - w) * 0.5f, (height - h) * 0.5f, (width + w) * 0.5f, (height + h) * 0.5f };
    clickRegions_.push_back({ card, "gpt_plan_absorb", []() {}, false });
    const float scale = 0.96f + 0.04f * t;
    canvas_->setTransform(ui::Transform2D::scale(scale, scale, card.centerX(), card.centerY()));
    canvas_->pushOpacity(t);
    drawCardSurface(card, 18.0f, 1.0f);
    const float x = card.left + 26.0f, rx = card.right - 26.0f, top = card.top + 22.0f;
    drawText("You're using your ChatGPT plan", { x, top, rx, top + 26.0f }, ui::FontRole::Heading, COL_TEXT_PRIMARY);
    drawText("What you ask the AI helper now uses your ChatGPT plan.", { x, top + 36.0f, rx, top + 56.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    drawText("You can manage your usage in ChatGPT settings.", { x, top + 58.0f, rx, top + 78.0f }, ui::FontRole::Small, COL_TEXT_SECONDARY);
    drawButton("gpt_plan_ok", { rx - 100.0f, card.bottom - 56.0f, rx, card.bottom - 22.0f }, "Got it", COL_PRIMARY_ACCENT, COL_PRIMARY_ACCENT_HV, COL_TEXT_ON_ACCENT, 8.0f,
               [this]() { closePlanWindow(); }, ui::FontRole::Small);
    canvas_->popOpacity();
    canvas_->setTransform(ui::Transform2D::identity());
}

} // namespace cppdesk
