#include "maker_api.hpp"
#include "attach.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <initializer_list>

// The Responses API, as described at developers.openai.com. store is always false, and nothing refers to an earlier answer.

namespace cppdesk::ai::detail {

namespace {

HttpRequest request(const char* method, const char* path, bool europe) {
    HttpRequest r;
    r.host = europe ? Host::OpenAiEuropeApi : Host::OpenAiApi;
    r.method = method;
    r.path = path;
    return r;
}

HttpRequest modelsRequest(bool europe) {
    HttpRequest r = request("GET", "/v1/models?limit=1000", europe);
    r.maxSeconds = 30;
    return r;
}

std::string said(const char* role, const std::string& text) {
    return std::string("{\"role\":\"") + role + "\",\"content\":" + jsonText(text) + "}";
}

std::string image(const AiPicture& p) { return "{\"type\":\"input_image\",\"detail\":\"high\",\"image_url\":\"data:image/png;base64," + base64(p.png) + "\"}"; }

} // namespace

std::string openAiInput(const AiAsk& ask, const std::string& space) {
    std::string input;
    const std::vector<SentTurn> turns = sentTurns(ask);
    for (size_t i = 0; i < turns.size(); ++i) {
        const SentTurn& t = turns[i];
        if (i > 0) input += ',';
        if (!t.shown.empty()) {
            const std::string id = "shown_" + std::to_string(i);
            input += said("user", kShownBefore) + ",{\"type\":\"function_call\",\"call_id\":\"" + id + "\",\"name\":\"" + kShownTool +
                     (space.empty() ? "" : "\",\"namespace\":\"" + space) + "\",\"arguments\":\"{}\"},{\"type\":\"function_call_output\",\"call_id\":\"" + id +
                     "\",\"output\":[{\"type\":\"input_text\",\"text\":" + jsonText(t.shown) + "}";
            if (t.picture) input += "," + image(*t.picture);
            input += "]},";
        }
        if (t.own.empty() && t.pdfs.empty() && t.files.empty()) {
            input += said("user", t.question);
        } else {
            input += "{\"role\":\"user\",\"content\":[";
            for (const AiFile* f : t.pdfs) input += "{\"type\":\"input_file\",\"filename\":" + jsonText(cleanName(f->name)) + ",\"file_data\":\"data:application/pdf;base64," + base64(*f->pdf) + "\"},";
            for (const std::string& f : t.files) input += "{\"type\":\"input_text\",\"text\":" + jsonText(f) + "},";
            for (const AiPicture* p : t.own) input += image(*p) + ",";
            input += "{\"type\":\"input_text\",\"text\":" + jsonText(t.question) + "}]}";
        }
        if (!t.answer.empty()) input += "," + said("assistant", t.answer);
    }
    return input;
}

std::string openAiReasoning(Effort effort) { return std::string("\"reasoning\":{\"effort\":\"") + (effort == Effort::None ? "low" : effortWord(effort)) + "\"}"; }

std::string openAiShownTool() {
    return std::string("{\"type\":\"function\",\"name\":\"") + kShownTool + "\",\"description\":" + jsonText(kShownToolAbout) +
           ",\"strict\":true,\"parameters\":{\"type\":\"object\",\"properties\":{},\"required\":[],\"additionalProperties\":false}}";
}

namespace {

HttpRequest askRequest(const AiAsk& ask, const std::string& model, bool europe, Effort effort) {
    HttpRequest r = request("POST", "/v1/responses", europe);
    r.headers = { { "Content-Type", "application/json" }, { "Accept", "text/event-stream" } };
    r.maxSeconds = answerSeconds(effort);
    // max_output_tokens counts what the model thinks too; the length of the answer is limited by CppDesk
    r.body = "{\"model\":" + jsonText(model) + ",\"max_output_tokens\":" + (thinksLong(effort) ? "64000" : "25000") + ",\"store\":false,\"stream\":true," + openAiReasoning(effort) +
             ",\"instructions\":" + jsonText(rulesFor(ask.subject, ask.sumUp, sentPictureSize(ask).first > 0));
    if (ask.subject == Subject::OtherComputer) {
        r.body += ",\"tool_choice\":\"none\",\"tools\":[" + openAiShownTool() + "]";
    }
    r.body += ",\"input\":[" + openAiInput(ask) + "]}";
    return r;
}

// "gpt-6-luna", "gpt-5.6-terra": the families that read pictures, without dated copies and special versions
std::string nameOf(const std::string& id) {
    static constexpr std::array<std::string_view, 4> kFamilies{ "sol", "luna", "terra", "astra" };
    if (!id.starts_with("gpt-")) return "";
    const size_t dash = id.find('-', 4);
    if (dash == std::string::npos || dash > 12) return "";
    const std::string number = id.substr(4, dash - 4), family = id.substr(dash + 1);
    if (number.find_first_not_of("0123456789.") != std::string::npos || std::atoi(number.c_str()) < 5) return "";
    if (std::find(kFamilies.begin(), kFamilies.end(), family) == kFamilies.end()) return "";
    std::string name = "GPT-" + number + " " + family;
    name[name.size() - family.size()] -= 'a' - 'A';
    return name;
}

std::vector<AiModel> readModels(const Json& list) {
    std::vector<AiModel> out;
    for (const Json& m : list.at("data").items) {
        const std::string& id = m.at("id").text;
        const std::string name = nameOf(id);
        if (!name.empty() && m.at("shutdown_date").kind == Json::Kind::Null) out.push_back({ id, name });
    }
    std::sort(out.begin(), out.end(), [](const AiModel& a, const AiModel& b) { return a.name > b.name; });   // newest first
    return out;
}

AiFail failOf(int status, const Json& error, std::string& name) {
    const std::string &code = error.at("code").text, &type = error.at("type").text;
    name = code.empty() ? type : code;
    const auto is = [&](std::initializer_list<std::string_view> names) {
        return std::any_of(names.begin(), names.end(), [&](std::string_view n) { return code == n || type == n; });
    };
    if (is({ "organization_spend_limit_exceeded", "project_spend_limit_exceeded", "api_key_spend_limit_exceeded",
             "organization_usage_limit_exceeded" })) return AiFail::SpendLimit;   // before its type, which is insufficient_quota too
    if (is({ "credit_balance_exhausted", "insufficient_quota" })) return AiFail::NoCredit;
    if (is({ "rate_limit_exceeded", "slow_down" })) return AiFail::TooFast;
    if (is({ "subscription_sharing_usage_limit_exceeded" })) return AiFail::PlanLimit;
    if (is({ "subscription_sharing_usage_unavailable", "subscription_sharing_user_unavailable" })) return AiFail::Busy;
    if (is({ "subscription_sharing_user_not_eligible" })) return AiFail::NotAvailable;
    if (is({ "model_not_found" })) return AiFail::ModelGone;
    if (is({ "cyber_policy", "invalid_prompt", "bio_policy", "misalignment_policy_violation", "image_content_policy_violation" })) return AiFail::Refused;
    if (is({ "server_is_overloaded", "server_error" })) return AiFail::Busy;
    if (is({ "data_residency_mismatch" })) return AiFail::KeyWrong;   // its words name the switch for Europe
    if (status == 401) return AiFail::KeyWrong;
    if (status == 429) return AiFail::TooFast;
    if (status >= 500) return AiFail::Busy;
    if (status == 403 && error.kind == Json::Kind::Object) {
        return (code + error.at("message").text).find("ountry") != std::string::npos ? AiFail::NotAvailable : AiFail::KeyNoRight;
    }
    const bool refused = status == 413 || (status == 400 && error.kind == Json::Kind::Object);
    return refused ? AiFail::NotAccepted : AiFail::Broken;
}

AiFail readError(int status, const Json& body, std::string& code) { return failOf(status, body.at("error"), code); }

void readEvent(const Json& event, Reply& reply) {
    const std::string& type = event.at("type").text;
    const Json& response = event.at("response");
    if (type == "response.output_text.delta") {
        reply.text += event.at("delta").text;
        return;
    }
    if (type.starts_with("response.refusal.")) return reply.end(AiFail::Refused);
    if (type == "error") {   // the fields are in the event itself, or one level down
        return reply.end(failOf(200, event.at("error").kind == Json::Kind::Object ? event.at("error") : event, reply.code));
    }
    if (type != "response.completed" && type != "response.incomplete" && type != "response.failed") return;
    reply.tokensIn = response.at("usage").at("input_tokens").count();
    reply.tokensOut = response.at("usage").at("output_tokens").count();
    if (type == "response.completed") return reply.end(AiFail::None);
    if (type == "response.failed") return reply.end(failOf(200, response.at("error"), reply.code));
    reply.end(response.at("incomplete_details").at("reason").text == "content_filter" ? AiFail::Refused : AiFail::CutOff);
}

} // namespace

const MakerApi& openAiApi() {
    static const MakerApi api{ { "gpt-6-luna", "GPT-6 Luna" }, modelsRequest, askRequest, readModels, readEvent, readError, "data" };
    return api;
}

} // namespace cppdesk::ai::detail
