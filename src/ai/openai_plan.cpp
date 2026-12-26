#include "maker_api.hpp"

// The same Responses API with a ChatGPT plan, as described at developers.openai.com/siwc/token-sharing-open-source. It refuses
// some fields that a key may send, wants tools in a namespace, and has its own list of models and its own faults.

namespace cppdesk::ai::detail {

namespace {

constexpr const char* kSpace = "cppdesk";

HttpRequest request(const char* method, const char* path) {
    HttpRequest r;
    r.host = Host::OpenAiApi;   // there is no European address for plans
    r.method = method;
    r.path = path;
    return r;
}

HttpRequest modelsRequest(bool) {
    HttpRequest r = request("GET", "/v1/models");
    r.maxSeconds = 30;
    return r;
}

HttpRequest askRequest(const AiAsk& ask, const std::string& model, bool, Effort effort) {
    HttpRequest r = request("POST", "/v1/responses");
    r.headers = { { "Content-Type", "application/json" }, { "Accept", "text/event-stream" } };
    r.maxSeconds = answerSeconds(effort);
    r.body = "{\"model\":" + jsonText(model) + ",\"store\":false,\"stream\":true," + openAiReasoning(effort) + ",\"instructions\":" + jsonText(rulesFor(ask.subject, ask.sumUp, sentPictureSize(ask).first > 0));
    if (ask.subject == Subject::OtherComputer) {
        r.body += std::string(",\"tool_choice\":\"none\",\"tools\":[{\"type\":\"namespace\",\"name\":\"") + kSpace + "\",\"description\":\"What CppDesk shows.\",\"tools\":[" + openAiShownTool() + "]}]";
    }
    r.body += ",\"input\":[" + openAiInput(ask, kSpace) + "]}";
    return r;
}

std::vector<AiModel> readModels(const Json& list) {   // in OpenAI's order
    std::vector<AiModel> out;
    for (const Json& m : list.at("models").items) {
        const std::string& id = m.at("slug").text;
        if (m.at("visibility").text != "list" || id.empty() || id.size() > 100 || id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:") != std::string::npos) continue;
        const std::string name = cleanText(m.at("display_name").text, 60);
        out.push_back({ id, name.empty() ? id : name });
    }
    return out;
}

// There is no key here, and no money of its own
AiFail forPlan(AiFail fail) {
    switch (fail) {
        case AiFail::KeyWrong: return AiFail::SignInAgain;
        case AiFail::KeyNoRight: return AiFail::NotAvailable;
        case AiFail::NoCredit: case AiFail::SpendLimit: return AiFail::PlanLimit;
        default: return fail;
    }
}

void readEvent(const Json& event, Reply& reply) {
    openAiApi().readEvent(event, reply);
    reply.fail = forPlan(reply.fail);
}

AiFail readError(int status, const Json& body, std::string& code) {
    if (status == 403) return AiFail::NotAvailable;   // also with {"detail": ...} and no code
    return forPlan(openAiApi().readError(status, body, code));
}

} // namespace

const MakerApi& openAiPlan() {
    static const MakerApi api{ { "gpt-6.2-sol", "GPT-6.2 Sol" }, modelsRequest, askRequest, readModels, readEvent, readError, "models" };
    return api;
}

} // namespace cppdesk::ai::detail
