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

// Asks the makers. Every call is for the UI thread and returns at once; the work is done on a thread of its own.
class AiService {
public:
    virtual ~AiService() = default;   // stops everything

    virtual bool ready() const = 0;   // the chosen maker has a key, or its account is signed in; stays true while blocked
    virtual AiChoice choice() const = 0;   // changes by itself after testKey and removeAccount: compare and save it in onTick
    virtual void choose(const AiChoice& c) = 0;   // another maker or model; a running question goes on with the old one
    Maker maker() const { return choice().maker; }
    Way way() const { return signInOffered() ? choice().way : Way::Key; }   // the one that is used: a plan chosen earlier may not be offered now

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

    // "Continue with ChatGPT". False: this CppDesk does not offer it, so show nothing of it.
    virtual bool signInOffered() const = 0;
    // Gives the address to open in the browser, which works once; it leads to OpenAI. Empty: not offered, blocked, signed in
    // already or busy, and account() may say why. another: not the account from last time.
    virtual std::string startSignIn(bool another) = 0;
    virtual void cancelSignIn() = 0;
    virtual void answerIsThisYou(bool yes) = 0;   // the login is kept and chosen, or ended at OpenAI and forgotten
    virtual AiAccount account() const = 0;
    virtual void signOut() = 0;                   // ended at OpenAI first, then deleted; account() says so when OpenAI did not confirm it

    virtual std::vector<AiModel> models() const = 0;   // of the chosen maker, the default first; only the default until it was asked

    // False, and nothing is sent: one is running, no key, or blocked. A question that is too long ends with TooLong.
    virtual bool ask(AiAsk ask) = 0;
    virtual void stop(uint64_t talk) = 0;   // the update with done and Stopped still comes
    virtual void stopAll() = 0;             // the key test too
    virtual std::vector<AiUpdate> takeUpdates() = 0;   // from onTick, in one place for all talks
    virtual AiUsage usage() const = 0;

    // Somebody is connected to this PC: stops everything, a sign-in too, and refuses ask(), testKey() and startSignIn()
    virtual void block(bool blocked) = 0;
    virtual bool blocked() const = 0;
};

// keys: the folder for SecretStore, for tests
std::unique_ptr<AiService> systemAiService(AiChoice choice, std::filesystem::path keys = {});

// The one table of words for what went wrong. waitSeconds: from the maker, 0 when it did not say.
// code: the maker's own name for the fault, for a report; shown only when it looks like one.
std::string failText(AiFail fail, Maker maker, int waitSeconds = 0, const std::string& code = {});

} // namespace cppdesk::ai
