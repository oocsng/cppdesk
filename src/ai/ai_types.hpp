#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cppdesk::ai {

inline constexpr const char* kDeskpal = "Deskpal";

enum class Maker : uint8_t { OpenAI, Claude };
enum class Way : uint8_t { Key, Account };

// "Continue with ChatGPT" is off until the owner of CppDesk has accepted OpenAI's "Sign in with ChatGPT Terms"
inline constexpr bool kChatGptSignInAllowed = false;
// "Run AI assistant on this PC" is off until the owner of CppDesk has decided what Anthropic's terms mean for it
inline constexpr bool kClaudeCodeAllowed = false;

struct AiModel {
    std::string id, name;
};

// What the settings file keeps: no secret in it
struct AiChoice {
    Maker maker = Maker::OpenAI;
    Way way = Way::Key;
    std::string openAiModel, claudeModel;   // empty: the default
    bool europe = false;                    // the address for OpenAI keys of a European project
    bool openAiKey = false, claudeKey = false;   // a key is kept from an earlier run: only then is it looked for at the start
    bool chatGpt = false;                        // the same for a ChatGPT sign-in
    std::string planModel;                       // as openAiModel, with the ChatGPT account
    std::string claudeCode;                      // the version of Claude Code that passed the check; empty: not used
    std::string claudeCodeModel;                 // as openAiModel, with Claude Code
    bool operator==(const AiChoice&) const = default;
};

struct AiPicture {
    std::vector<uint8_t> png;   // sent as it is
    int w = 0, h = 0;
};

struct AiTurn {
    std::string question;
    std::string untrusted;   // text of the other computer: a pasted message, its details
    std::optional<AiPicture> picture;
    std::string answer;
};

// NotAccepted: the maker refuses this request, whatever is in it. TooLong: not sent, the question or its text is over the limit.
// Program: Claude Code on this PC cannot be used; say has the reason. SendAgain: not sent, the person sees first whose account it uses.
enum class AiFail : uint8_t { None, KeyWrong, KeyNoRight, NoCredit, SpendLimit, TooFast, PlanLimit, SignInAgain, NotAvailable, ModelGone,
                              Refused, CutOff, NoNetwork, Certificate, Stopped, Broken, NoLibrary, Busy, Proxy, NotAccepted, TooLong, Program, SendAgain };

enum class Subject : uint8_t { CppDesk, OtherComputer };

struct AiAsk {
    uint64_t talk = 0;              // the caller's number for the talk; comes back in every update
    Subject subject = Subject::CppDesk;
    std::string appFacts;           // Subject::CppDesk only: page, controls, places
    std::vector<AiTurn> turns;      // the last one is the new question, its answer empty
};

// Add moreText to the answer. The last update of a question has done set, and then:
//   fail None                a whole answer
//   fail set, unfinished     keep the text that came, marked as unfinished
//   fail set, not unfinished take the text away and leave this turn out of the next AiAsk
struct AiUpdate {
    uint64_t talk = 0;
    std::string moreText;
    bool done = false;
    bool unfinished = false;
    AiFail fail = AiFail::None;
    std::string say;                // for people; empty when nothing failed
    uint32_t tokensIn = 0, tokensOut = 0;   // with done
};

struct AiUsage {   // since CppDesk was started
    uint32_t questions = 0;
    uint64_t tokensIn = 0, tokensOut = 0;
};

} // namespace cppdesk::ai
