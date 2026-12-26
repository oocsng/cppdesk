// Settings > AI helper: "Continue with ChatGPT".

#include "app_ui.hpp"
#include "theme.hpp"

#include <algorithm>
#include <cmath>

namespace cppdesk {

void AppUi::startChatGpt(bool another) {
    const std::string address = ai_->startSignIn(another);
    if (!address.empty()) shell_->openUrl(address);
}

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
                { "sett_gpt_start", "Continue with ChatGPT", false, [this]() { startChatGpt(false); } } }));
            rows.push_back(actionRow("Another account", "Not the one from last time.", {
                { "sett_gpt_other", "Use another account", false, [this]() { startChatGpt(true); } } }));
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
                { "sett_gpt_usage", "Manage usage", false, [this]() { shell_->openUrl("https://chatgpt.com/settings/usage"); } } }));
            if (inUse) lines.push_back({ "Questions count against your ChatGPT plan. You can set a limit for CppDesk in ChatGPT.", COL_TEXT_SECONDARY });
            break;
        }
    }

    // Only this font wraps
    const auto heightOf = [this](const std::string& text, float w) { return std::ceil(canvas_->measureTextBlock(text, ui::FontRole::Tooltip, w).y); };
    float h = 18.0f;
    for (const auto& line : lines) h += heightOf(line.first, rx - x - 32.0f) + 6.0f;
    if (!lines.empty()) rows.push_back({ h, [=, this](const UiRect& r) {
        float top = r.top + 12.0f;
        for (const auto& [text, color] : lines) {
            const float lineH = heightOf(text, r.right - r.left);
            canvas_->drawText(text, { r.left, top, r.right, top + lineH + 4.0f }, ui::FontRole::Tooltip, color, ui::HAlign::Leading, ui::VAlign::Top);
            top += lineH + 6.0f;
        }
    } });
    drawGroup("Do you have a ChatGPT plan?", rows, x, rx, y);
}

} // namespace cppdesk
