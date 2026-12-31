#include "maker_api.hpp"
#include "attach.hpp"

#include <algorithm>
#include <array>

// The Messages API, as described at platform.claude.com. No temperature, top_p or top_k: newer models refuse them.

namespace cppdesk::ai::detail {

std::string claudeImage(const AiPicture& picture) { return "{\"type\":\"image\",\"source\":{\"type\":\"base64\",\"media_type\":\"image/png\",\"data\":\"" + base64(picture.png) + "\"}}"; }
std::string claudeDocument(const AiFile& pdf) {
    return "{\"type\":\"document\",\"source\":{\"type\":\"base64\",\"media_type\":\"application/pdf\",\"data\":\"" + base64(*pdf.pdf) + "\"},\"title\":" + jsonText(cleanName(pdf.name)) + "}";
}

namespace {

HttpRequest request(const char* method, const char* path) {
    HttpRequest r;
    r.host = Host::AnthropicApi;
    r.method = method;
    r.path = path;
    r.headers = { { "anthropic-version", "2026-10-21" } };
    return r;
}

HttpRequest modelsRequest(bool) {
    HttpRequest r = request("GET", "/v1/models?limit=1000");
    r.maxSeconds = 30;
    return r;
}

std::string textBlock(const std::string& text) { return "{\"type\":\"text\",\"text\":" + jsonText(text) + "}"; }
std::string message(const char* role, const std::string& blocks) {
    return std::string("{\"role\":\"") + role + "\",\"content\":[" + blocks + "]}";
}

HttpRequest askRequest(const AiAsk& ask, const std::string& model, bool, Effort effort) {
    std::string messages;
    const std::vector<SentTurn> turns = sentTurns(ask);
    for (size_t i = 0; i < turns.size(); ++i) {
        const SentTurn& t = turns[i];
        if (i > 0) messages += ',';
        std::string shown;
        if (!t.shown.empty()) {
            const std::string id = "shown_" + std::to_string(i);
            messages += message("user", textBlock(kShownBefore)) + "," +
                        message("assistant", "{\"type\":\"tool_use\",\"id\":\"" + id + "\",\"name\":\"" + kShownTool + "\",\"input\":{}}") + ",";
            shown = "{\"type\":\"tool_result\",\"tool_use_id\":\"" + id + "\",\"content\":[" + textBlock(t.shown);
            if (t.picture) shown += "," + claudeImage(*t.picture);
            shown += "]},";
        }
        for (const AiFile* f : t.pdfs) shown += claudeDocument(*f) + ",";
        for (const std::string& f : t.files) shown += textBlock(f) + ",";
        for (const AiPicture* p : t.own) shown += claudeImage(*p) + ",";
        messages += message("user", shown + textBlock(t.question));
        if (!t.answer.empty()) messages += "," + message("assistant", textBlock(t.answer));
    }
    HttpRequest r = request("POST", "/v1/messages");
    r.headers.push_back({ "Content-Type", "application/json" });
    r.maxSeconds = answerSeconds(effort);
    // max_tokens counts what the model thinks too; the length of the answer is limited by CppDesk
    r.body = "{\"model\":" + jsonText(model) + ",\"max_tokens\":" + (thinksLong(effort) ? "64000" : "16000") + ",\"stream\":true,\"system\":" + jsonText(rulesFor(ask.subject, ask.sumUp, sentPictureSize(ask).first > 0));
    if (effort != Effort::None) r.body += std::string(",\"output_config\":{\"effort\":\"") + effortWord(effort) + "\"}";   // a model without levels refuses the field
    if (ask.subject == Subject::OtherComputer) {
        r.body += std::string(",\"tool_choice\":{\"type\":\"none\"},\"tools\":[{\"name\":\"") + kShownTool + "\",\"description\":" +
                  jsonText(kShownToolAbout) + ",\"input_schema\":{\"type\":\"object\",\"properties\":{}}}]";
    }
    r.body += ",\"messages\":[" + messages + "]}";
    return r;
}

std::vector<AiModel> readModels(const Json& list) {
    static constexpr std::array<std::string_view, 4> kLines{ "haiku", "sonnet", "opus", "fable" };
    std::vector<AiModel> out;
    for (const Json& m : list.at("data").items) {
        const std::string& id = m.at("id").text;
        const bool plainId = !id.empty() && id.size() <= 100 && id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-") == std::string::npos;
        if (!plainId || m.at("lifecycle").text != "active" || !m.at("capabilities").at("image_input").at("supported").yes) continue;
        if (std::find(kLines.begin(), kLines.end(), m.at("line").text) == kLines.end()) continue;
        const std::string name = cleanText(m.at("display_name").text, 60);
        out.push_back({ id, name.empty() ? id : name });
    }
    return out;   // in the order of the maker
}

bool startsWith(std::string_view text, std::string_view lower) {   // capitals count as small letters
    return text.size() >= lower.size() && std::equal(lower.begin(), lower.end(), text.begin(), [](char l, char c) { return l == (c >= 'A' && c <= 'Z' ? c + 32 : c); });
}

AiFail failOf(int status, const Json& error, std::string& name) {
    const std::string &type = error.at("type").text, &code = error.at("details").at("error_code").text, &message = error.at("message").text;
    const auto names = [&](std::string_view part) { return message.find(part) != std::string::npos; };
    name = code.empty() ? type : code;
    if (code.ends_with("spend_limit_reached") || startsWith(message, "you have reached your specified")) return AiFail::SpendLimit;
    if (startsWith(message, "your credit balance is too low")) return AiFail::NoCredit;   // comes as an invalid_request_error
    if (code == "ramp_limit_exceeded") return AiFail::TooFast;
    if (code == "linked_billing_required" || type == "billing_error") return AiFail::NoCredit;
    if (status == 400 && names("PDF")) name = "pdf";   // too many pages for the model, a password, damaged
    if (names("anthropic-workspace-id")) return AiFail::KeyNoRight;
    if (names("must have data retention enabled")) return AiFail::NotAvailable;
    if (type == "authentication_error" || status == 401) return AiFail::KeyWrong;
    if (type == "permission_error") return AiFail::KeyNoRight;
    if (type == "not_found_error") return AiFail::ModelGone;
    if (type == "rate_limit_error" || status == 429) return AiFail::TooFast;
    if (type == "overloaded_error" || type == "api_error" || type == "timeout_error" || status >= 500) return AiFail::Busy;
    const bool refused = status == 413 || (status == 400 && error.kind == Json::Kind::Object);
    return refused ? AiFail::NotAccepted : AiFail::Broken;
}

AiFail readError(int status, const Json& body, std::string& code) { return failOf(status, body.at("error"), code); }

void readEvent(const Json& event, Reply& reply) {
    const std::string& type = event.at("type").text;
    if (type == "content_block_delta") {
        if (event.at("delta").at("type").text == "text_delta") reply.text += event.at("delta").at("text").text;
    } else if (type == "message_start") {
        reply.tokensIn = event.at("message").at("usage").at("input_tokens").count();
    } else if (type == "message_delta") {
        if (const uint32_t out = event.at("usage").at("output_tokens").count()) reply.tokensOut = out;
        const std::string& why = event.at("delta").at("stop_reason").text;
        if (why == "refusal") reply.end(AiFail::Refused);
        else if (why == "max_tokens" || why == "model_context_window_exceeded") reply.end(AiFail::CutOff);
    } else if (type == "message_stop") {
        reply.end(AiFail::None);
    } else if (type == "error") {
        reply.end(failOf(200, event.at("error"), reply.code));
    }
}

} // namespace

const MakerApi& claudeApi() {
    static const MakerApi api{ { "claude-sonnet-5-6", "Claude Sonnet 5.6" }, modelsRequest, askRequest, readModels, readEvent, readError, "data" };
    return api;
}

} // namespace cppdesk::ai::detail
