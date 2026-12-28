#pragma once

#include "ai_types.hpp"
#include "secret.hpp"
#include "secret_store.hpp"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace cppdesk::ai {

// How it stands with one maker's key
struct AiSetup {
    bool saved = false;             // a key is kept, and Remove has something to do; ready() says if it can be asked with
    bool working = false;           // a test or a removal is going on
    Kept kept = Kept::Sealed;       // with saved
    std::string keyEnd;             // with saved: its last 4 characters
    AiFail fail = AiFail::None;     // of the last testKey or listModels
    std::string say;                // for people, about the last thing done here; empty when there is nothing to say
};

enum class SignIn : uint8_t { None, Browser, IsThisYou, Done };

// How it stands with the ChatGPT account
struct AiAccount {
    SignIn state = SignIn::None;
    bool working = false;           // the login is being fetched, saved or ended
    std::string who;                // with IsThisYou and Done: the e-mail address of the account
    Kept kept = Kept::Sealed;       // with Done
    AiFail fail = AiFail::None;     // of the last list of models
    std::string say;                // for people, about the last thing done here; empty when there is nothing to say
};

// How it stands with Claude Code on this PC
struct AiClaudeCode {
    bool on = false;                // it passed the check and may be asked
    bool working = false;           // the check is going on
    std::string who;                // whose account it uses, as far as it says; empty until it was started
    AiFail fail = AiFail::None;     // of the last check
    std::string say;                // for people, about the last thing done here
};

// Asks the makers. Every call is for the UI thread and returns at once; the work is done on a thread of its own.
class AiService {
public:
    virtual ~AiService() = default;   // stops everything

    virtual bool ready() const = 0;   // the chosen maker has a key, or its account is signed in; stays true while blocked
    virtual AiChoice choice() const = 0;   // changes by itself after testKey and removeAccount: compare and save it in onTick
    virtual void choose(const AiChoice& c) = 0;   // another maker or model; a running question goes on with the old one
    Maker maker() const { return choice().maker; }
    Way way() const {   // the one that is used: what was chosen earlier may not be offered now
        const AiChoice c = choice();
        return (c.maker == Maker::OpenAI ? signInOffered() : claudeCodeOffered() && !c.claudeCode.empty()) ? c.way : Way::Key;
    }

    // Only lists models. A key that is accepted is kept, and its maker chosen; a refused one is forgotten and the key from
    // before stays. False: one is being tested, or blocked.
    virtual bool testKey(Maker maker, Secret key, bool europe) = 0;
    // That key is not kept, also when it is being saved just now. Neither a question nor listModels ends with it.
    virtual void stopTest(Maker maker) = 0;
    // As testKey, but with the key that is kept; false: as above, or no key. The first question after a start does it by itself.
    virtual bool listModels() = 0;
    virtual AiSetup setup(Maker maker) const = 0;
    // The key is not used from now on. When it could not be taken out of its place, setup() still has it as saved.
    virtual void removeAccount(Maker maker) = 0;
    // One AI at a time: a key, a login or Claude Code that works from now on takes away what was connected before it.
    virtual bool connected(Maker maker, Way way) const = 0;   // it has something that would be taken away
    virtual void disconnect() = 0;                            // whatever is connected; setup(), account() say how it went

    // "Continue with ChatGPT". False: this CppDesk does not offer it, so show nothing of it.
    virtual bool signInOffered() const = 0;
    // Gives the address to open in the browser, which works once; it leads to OpenAI. Empty: not offered, blocked, signed in
    // already or busy, and account() may say why. another: not the account from last time.
    virtual std::string startSignIn(bool another) = 0;
    virtual void cancelSignIn() = 0;
    virtual void answerIsThisYou(bool yes) = 0;   // the login is kept and chosen, or ended at OpenAI and forgotten
    virtual AiAccount account() const = 0;
    virtual void signOut() = 0;                   // ended at OpenAI first, then deleted; account() says so when OpenAI did not confirm it

    // "Run AI assistant on this PC": the person's own Claude Code. False: this CppDesk does not offer it, so show nothing of it.
    virtual bool claudeCodeOffered() const = 0;
    // Starts it with one short question of CppDesk's own; when that works it is chosen. False: one is going on, or blocked.
    virtual bool checkClaudeCode() = 0;
    virtual void stopClaudeCodeCheck() = 0;   // what was on before it stays on
    virtual void claudeCodeOff() = 0;
    virtual AiClaudeCode claudeCode() const = 0;

    virtual std::vector<AiModel> models() const = 0;   // of the chosen maker, the default first; only the default until it was asked

    // False, and nothing is sent: one is running, no key, or blocked. A question that is too long ends with TooLong.
    virtual bool ask(AiAsk ask) = 0;
    virtual void stop(uint64_t talk) = 0;   // the update with done and Stopped still comes
    virtual void stopAll() = 0;             // the key test too
    virtual std::vector<AiUpdate> takeUpdates() = 0;   // from onTick, in one place for all talks
    virtual AiUsage usage() const = 0;
    virtual std::optional<AiPlanUsage> planUsage() const = 0;   // the last numbers, nothing when there are none
    virtual void readPlanUsage() = 0;                           // the panel calls it when it opens; the rules decide if anything is started

    // Somebody is connected to this PC: stops everything, a sign-in too, and refuses ask(), testKey() and startSignIn()
    virtual void block(bool blocked) = 0;
    virtual bool blocked() const = 0;
};

// keys: the folder for SecretStore, for tests
std::unique_ptr<AiService> systemAiService(AiChoice choice, std::filesystem::path keys = {});

// The one table of words for what went wrong. waitSeconds: from the maker, 0 when it did not say.
// code: the maker's own name for the fault, for a report; shown only when it looks like one.
std::string failText(AiFail fail, Maker maker, int waitSeconds = 0, const std::string& code = {});
std::string codeReport(const std::string& code);       // " (code)", or nothing when it does not look like a maker's name for a fault
std::string sendAgainText(const std::string& who);   // SendAgain, when Claude Code uses another account than before
inline constexpr const char* kPaidCreditsNow = "Your plan's limit is reached, so Claude Code now uses paid credits. Nothing was sent yet. Press Send again to go on.";

} // namespace cppdesk::ai
