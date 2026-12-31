#pragma once

// What the two makers have in common inside src/ai: the rest of the app uses ai_service.hpp.

#include "ai_service.hpp"
#include "https_client.hpp"
#include "json_text.hpp"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cppdesk::ai::detail {

constexpr size_t kMaxText = 32 * 1024;   // a question, a text of the other computer, an answer
constexpr size_t kMaxTalk = 200 * 1024;  // all text of the turns that are sent
constexpr size_t kMaxTurns = 10;
constexpr bool thinksLong(Effort e) { return e >= Effort::High; }
constexpr int answerSeconds(Effort e) { return thinksLong(e) ? 900 : 300; }

// What an answer has said so far
struct Reply {
    bool started = false;  // Claude Code only: more than one answer is one too many
    std::string text;      // as it came; whoever takes it cleans it
    bool ended = false;    // the maker said that this is the end
    AiFail fail = AiFail::None;   // with ended
    std::string code;      // the maker's own name for a fault, as it came
    uint32_t tokensIn = 0, tokensOut = 0;

    void end(AiFail why) {
        ended = true;
        fail = why;
    }
};

// One maker, or one way to it: what to send, without the key, and how to read what comes back
struct MakerApi {
    AiModel defaultModel;
    HttpRequest (*modelsRequest)(bool europe);
    HttpRequest (*askRequest)(const AiAsk& ask, const std::string& model, bool europe, Effort effort);   // effort: one that the model has
    std::vector<AiModel> (*readModels)(const Json& list);     // only known families that read pictures
    void (*readEvent)(const Json& event, Reply& reply);       // unknown events change nothing
    AiFail (*readError)(int status, const Json& body, std::string& code);   // code: the maker's own name for it, as it came
    const char* listName;                                    // where the models stand in their answer
};
const MakerApi& makerApi(Maker maker, Way way = Way::Key);
const MakerApi& openAiApi();
const MakerApi& openAiPlan();   // with a ChatGPT plan
const MakerApi& claudeApi();
const MakerApi& claudeCodeApi();   // with the person's own Claude Code, see claude_code.hpp

// What both OpenAI ones send alike. space: the namespace of the made-up tool, for a plan.
std::string openAiInput(const AiAsk& ask, const std::string& space = {});
std::string openAiShownTool();
std::string openAiReasoning(Effort effort);

// A turn as it is sent, cleaned and without keys
struct SentTurn {
    std::string question;               // with CppDesk's own words in front: facts, and where the mouse was
    std::string shown;                  // JSON about the other computer; empty: nothing was shown
    const AiPicture* picture = nullptr; // only in the newest turn that has one
    std::vector<const AiPicture*> own{};   // the person's, also only in the newest turn that has some
    std::string answer;                 // empty in the last turn only
    std::vector<std::string> files{};   // the person's text files, each as its JSON, and their PDFs: the same turn as own
    std::vector<const AiFile*> pdfs{};
};
std::vector<SentTurn> sentTurns(const AiAsk& ask);
std::pair<int, int> sentPictureSize(const AiAsk& ask);   // of the picture that goes with ask; {0, 0} when none goes
std::optional<AiPoint> sanitizeAiPoint(const AiPoint& pt, int picW, int picH);
std::optional<AiPoint> parsePointLine(std::string_view line, int picW, int picH);
bool tooLong(const AiTurn& turn);   // it would not be sent in full
bool tooManyPictures(const AiAsk& ask, size_t maxBytes = kMaxPictureBytes);
std::string tooBigSay(const AiAsk& ask);
std::string rulesFor(Subject subject, bool sumUp = false, bool hasPicture = false);

// The levels of each model family, in one place: empty for a model that is not in the table
std::vector<Effort> effortsOf(std::string_view model);
Effort effortFor(std::string_view model, Effort wanted);   // that, else the nearest lower one, else the lowest; None: the model has no levels

// What the other computer shows is given as the result of this tool, because both makers teach their models to distrust such
// results. No model may call it (tool_choice "none"), and nothing would happen if one did.
extern const char* const kShownTool;
extern const char* const kShownToolAbout;
extern const char* const kShownBefore;   // the person's words before it

std::string base64(const std::vector<uint8_t>& bytes);
std::string claudeImage(const AiPicture& picture);   // as a block of a message
std::string claudeDocument(const AiFile& pdf);

// The events of one answer, from pieces cut anywhere
class AnswerReader {
public:
    explicit AnswerReader(Maker maker, Way way = Way::Key, int picW = 0, int picH = 0) : maker_(maker), way_(way), picW_(picW), picH_(picH) {}

    std::string feed(std::string_view piece);   // text that can be shown
    bool ended() const { return reply_.ended; } // the rest is of no interest
    AiUpdate finish(const HttpResult& result);  // the last update, without its talk

private:
    void event(std::string_view data);
    std::string takeClean(bool last);
    std::string withoutNext(const std::string& text, bool last);

    Maker maker_;
    Way way_;
    int picW_ = 0, picH_ = 0;
    Reply reply_;
    std::string line_, data_, start_;   // an unfinished line, the event so far, the first bytes for an error without events
    std::string held_;                  // clean text whose last word may still turn into a key
    std::string lineStart_;             // the start of a line that may be a next question or a point
    std::string gap_;                   // blank lines, which are dropped when only next questions follow
    std::vector<std::string> next_;
    std::optional<AiPoint> point_;
    bool inLine_ = false, sawNext_ = false, sawPoint_ = false;   // inside a line of the answer; trailing lines seen
    size_t readBytes_ = 0;              // of the answer, next questions included
    bool shown_ = false, anyEvent_ = false;
};

bool realClaudeCode(const std::filesystem::path& program);   // from Anthropic, as far as this system can tell
bool runsAsAdmin();   // CppDesk itself: on Windows as administrator, else as root

struct ClaudeCodeSetup {   // tests turn it on and give a program of their own
    bool allowed = kClaudeCodeAllowed;
    std::vector<std::filesystem::path> places{};   // empty: where Anthropic's installers put it
    bool (*real)(const std::filesystem::path&) = realClaudeCode;
    bool (*asAdmin)() = runsAsAdmin;
};

// client: a fake one in tests
std::unique_ptr<AiService> makeAiService(std::unique_ptr<HttpsClient> client, AiChoice choice, std::filesystem::path keys,
                                         bool signInAllowed = kChatGptSignInAllowed, ClaudeCodeSetup claudeCode = {});

#if defined(CPPDESK_TESTS)
extern std::function<void()> afterNextSaveForTest;   // runs once on the worker, when the store has a tested key and the service does not know yet
#endif

} // namespace cppdesk::ai::detail
