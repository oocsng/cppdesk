#include "ai_service.hpp"

namespace cppdesk::ai {

std::unique_ptr<AiService> systemAiService(AiChoice, std::filesystem::path) { return nullptr; }   // comes with the makers

std::string failText(AiFail fail, Maker maker, int waitSeconds) {
    const std::string who = maker == Maker::OpenAI ? "OpenAI" : "Anthropic";
    std::string wait = " Try again in a moment.";
    if (waitSeconds > 90) wait = " Try again in about " + std::to_string((waitSeconds + 59) / 60) + " minutes.";
    else if (waitSeconds > 0) wait = " Try again in " + std::to_string(waitSeconds) + " seconds.";
    switch (fail) {
        case AiFail::None: return "";
        case AiFail::KeyWrong: return who + " does not accept this key. It is wrong, off or expired. Make a new one and delete the old one.";
        case AiFail::KeyNoRight: return "This key may not do that. Make a key for one project or workspace that may list models and ask them.";
        case AiFail::NoCredit: return "There is no credit left for this key. Add credit at " + who + ".";
        case AiFail::SpendLimit: return "The spending limit of this key or its account is reached. You can change it at " + who + ".";
        case AiFail::TooFast: return "Too many questions or too much text in a short time." + wait;
        case AiFail::PlanLimit: return "The limit of your plan is reached.";
        case AiFail::SignInAgain: return "Your sign-in has ended. Sign in again.";
        case AiFail::NotAvailable: return who + " does not offer this for your account or in your country.";
        case AiFail::ModelGone: return "This model is not there any more, or not for this key. Choose another one in Settings.";
        case AiFail::Refused: return "The AI did not answer this question. Ask it in another way.";
        case AiFail::CutOff: return "The answer was too long and was cut off.";
        case AiFail::NoNetwork: return "No connection to " + who + ", or it broke off. Check the network and try again.";
        case AiFail::Certificate: return "The connection to " + who + " is not safe, so nothing was sent. Check the clock of this PC, and whether a "
                                         "security program or the network looks into connections.";
        case AiFail::Stopped: return "Stopped.";
        case AiFail::Broken: return who + " sent an answer that CppDesk cannot use. Try again later.";
        case AiFail::NoLibrary: return "CppDesk needs the system's libcurl for this, 7.66 or newer. Install or update the package libcurl4 (on Fedora: libcurl).";
        case AiFail::Proxy: return "The proxy of this network wants a password, and CppDesk cannot give it one. Ask the people who run the network.";
        case AiFail::Busy: return who + " is busy." + wait;
    }
    return "";
}

} // namespace cppdesk::ai
