#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cppdesk::ai {

inline constexpr const char* kDeskpal = "Deskpal";   // what people read

enum class Maker : uint8_t { OpenAI, Claude };
enum class Way : uint8_t { Key, Account };

// "Continue with ChatGPT" is off until the owner of CppDesk has accepted OpenAI's "Sign in with ChatGPT Terms"
inline constexpr bool kChatGptSignInAllowed = false;
// "Run AI assistant on this PC" is off until the owner of CppDesk has decided what Anthropic's terms mean for it
inline constexpr bool kClaudeCodeAllowed = false;
// Pointing at one place on the other computer's screen; false switches the whole feature off
inline constexpr bool kPointingAllowed = true;

// How much the model thinks before it answers. None: the model has no levels
enum class Effort : uint8_t { None, Low, Medium, High, XHigh, Max };
inline constexpr const char* kEffortWords[] = { "", "low", "medium", "high", "xhigh", "max" };   // the makers' own, also in the settings file
constexpr const char* effortWord(Effort e) { return kEffortWords[static_cast<size_t>(e)]; }
constexpr Effort effortFromWord(std::string_view word) {
    for (const Effort e : { Effort::Medium, Effort::High, Effort::XHigh, Effort::Max }) if (word == effortWord(e)) return e;
    return Effort::Low;
}

struct AiModel {
    std::string id, name;
    std::vector<Effort> efforts{};   // lowest first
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
    Effort effort = Effort::Low;                 // for every model; one that does not have it takes the nearest lower one
    bool operator==(const AiChoice&) const = default;
};

struct AiPoint {
    int x = 0, y = 0, w = 0, h = 0;   // pixels of the sent picture
    std::string label;
    bool operator==(const AiPoint&) const = default;
};

namespace detail {
// Set by a thread that reads a file: true ends the reading, whose result nobody wants any more
inline thread_local const std::atomic<bool>* readStop = nullptr;
inline bool readStopped() { return readStop && readStop->load(std::memory_order_relaxed); }
}

struct AiPicture {
    std::vector<uint8_t> png;   // sent as it is
    int w = 0, h = 0;
};

constexpr size_t kMaxOwnPictures = 4;
constexpr size_t kMaxAttachments = 10;   // pictures and files of a question together
constexpr size_t kScreenRoom = 1'600'000;   // the picture of the screen can always be made to fit in this
constexpr size_t kMaxPictureBytes = 16'000'000 + kScreenRoom;   // of all pictures and PDFs of a question: a PDF of 16 MB and the screen
constexpr size_t kMaxPictureBytesOfClaudeCode = 7'000'000;   // it reads 10 MB in all, and base64 makes a third more of them
constexpr size_t maxPictureBytes(Maker maker, Way way) { return maker == Maker::Claude && way == Way::Account ? kMaxPictureBytesOfClaudeCode : kMaxPictureBytes; }

enum class FileKind : uint8_t { Picture, Pdf, Word, Excel, PowerPoint, Text };

struct AiFile {   // a file of the person; see attach.hpp
    FileKind kind = FileKind::Text;
    std::string name;   // cleaned: no path, no control characters
    std::string text;   // what was taken out of it on this PC; empty for a PDF and a picture
    std::shared_ptr<const std::vector<uint8_t>> pdf{};   // the file itself
};

struct AiTurn {
    std::string question;
    std::string untrusted;   // text of the other computer: a pasted message, its details
    std::optional<AiPicture> picture;
    std::string answer;
    std::vector<AiPicture> own{};                        // pictures of the person, at most kMaxOwnPictures
    std::optional<std::pair<int, int>> mouse{};          // in pixels of picture: where the person's mouse was last
    std::optional<AiPoint> mark{};                       // in pixels of picture: a spot the person marked, with their words
    std::vector<AiFile> files{};                         // other files of the person; with own at most kMaxAttachments
};

// NotAccepted: the maker refuses this request, whatever is in it. TooLong: not sent, the question or its text is over the limit.
// Program: Claude Code on this PC cannot be used; say has the reason. SendAgain: not sent, the person hears first that the account changed or goes on for money.
enum class AiFail : uint8_t { None, KeyWrong, KeyNoRight, NoCredit, SpendLimit, TooFast, PlanLimit, SignInAgain, NotAvailable, ModelGone,
                              Refused, CutOff, NoNetwork, Certificate, Stopped, Broken, NoLibrary, Busy, Proxy, NotAccepted, TooLong, Program, SendAgain };

enum class Subject : uint8_t { CppDesk, OtherComputer };

struct AiAsk {
    uint64_t talk = 0;              // the caller's number for the talk; comes back in every update
    Subject subject = Subject::CppDesk;
    std::string appFacts;           // CppDesk's own words: page, controls, places
    std::vector<AiTurn> turns;      // the last one is the new question, its answer empty
    bool sumUp = false;             // a note of the talk is wanted: the last turn has an empty question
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
    std::vector<std::string> next{};        // with done and fail None: up to 2 questions the person may want to ask next
    std::optional<AiPoint> point{};         // with done and fail None: one place on the sent picture, in its pixels
};

struct AiUsage {   // since CppDesk was started
    uint32_t questions = 0;
    uint64_t tokensIn = 0, tokensOut = 0;
};

struct AiPlanUsage {
    struct Limit { std::string name; float percent = 0; int64_t resetsAt = 0; };   // name: "5 hours" or "Week"; Unix seconds, 0: not known
    std::vector<Limit> limits;                                                     // never empty when there is a value
};

} // namespace cppdesk::ai
