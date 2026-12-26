#pragma once

// "Continue with ChatGPT", written from OpenAI's pages at developers.openai.com/siwc/token-sharing-open-source (read 2026-12-26).
// The parts without a thread or a lock of their own; ai_service.cpp puts them in order.

#include "ai_types.hpp"
#include "https_client.hpp"
#include "json_text.hpp"
#include "secret.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace cppdesk::ai::detail {

// Kept in a plain file, also after signing out: neither of them opens anything, and without them each sign-in would add one
// more CppDesk to the person's ChatGPT settings.
struct AppIds {
    std::string host;     // this PC, for OpenAI
    std::string client;   // given to CppDesk at the first sign-in; empty: none yet
    std::string user;     // whose client that is; empty until the first sign-in is whole
};
AppIds loadAppIds(const std::filesystem::path& folder);   // with a new host when there was none
bool saveAppIds(const std::filesystem::path& folder, const AppIds& ids);

// One sign-in, from the button to the login
struct SignInTry {
    std::string host, client, user;   // client and user empty: a new registration
    std::string state, nonce, redirect;
    Secret verifier;
    bool askConsent = false;   // the last sign-in came back without the right to use the plan
};
std::optional<SignInTry> newSignInTry(const AppIds& ids, uint16_t port, bool another, bool askConsent);
std::string signInAddress(const SignInTry& t);   // at OpenAI, for the browser

struct Callback {
    enum class Kind : uint8_t { Code, Denied, Failed, TimeUp, Stopped } kind = Kind::Stopped;
    Secret code;
    std::string client;   // empty: not said
};

std::string clientFor(const SignInTry& t, const Callback& answer);   // empty: the answer names none, or another one

// Takes the browser's answer on 127.0.0.1. The port is chosen by the system and held from open() to the end.
class SignInListener {
public:
    SignInListener() = default;
    ~SignInListener();
    SignInListener(const SignInListener&) = delete;
    SignInListener& operator=(const SignInListener&) = delete;

    bool open();
    uint16_t port() const { return port_; }
    // What the browser is started with. It works once and leads to OpenAI, so that the address there, with state and challenge,
    // is on no command line, which on Linux every user of the PC can read.
    std::string startAddress() const;
    // Blocks. Anything but the one right answer is refused and does not end the wait. The port is closed afterwards.
    Callback wait(const SignInTry& t, std::chrono::milliseconds limit, const std::atomic<bool>& stop);

private:
    std::string reply(std::string_view request, const SignInTry& t, std::optional<Callback>& out);
    void close();

    uintptr_t socket_ = ~uintptr_t(0);
    uint16_t port_ = 0;
    std::string startPath_;
    bool started_ = false;
};

struct Login {
    std::string client, user, email;
    Secret access, refresh;
    int64_t expires = 0;   // seconds since 1970, of access
};
Secret packLogin(const Login& login);
std::optional<Login> unpackLogin(const Secret& packed);

HttpRequest codeRequest(const SignInTry& t, const std::string& client, const Secret& code);
HttpRequest renewRequest(const Login& login);
HttpRequest keysRequest();
HttpRequest discoveryRequest();
std::string revokePath(const Json& discovery);   // empty: none, or not at OpenAI's sign-in host
HttpRequest revokeRequest(const std::string& path, const Login& login);

// access and refresh of an answer of the token address; false: not a whole answer, and login is as it was
bool takeTokens(const Json& answer, int64_t now, Login& login);
bool mayUsePlan(const Json& answer);
std::string tokenError(const Json& answer);      // the name of the fault
bool endsLogin(std::string_view tokenError);     // the refresh token is of no use any more

enum class TokenCheck : uint8_t { Good, Bad, Clock };   // Clock: signed by OpenAI, but not valid at the time this PC has
// Signature (RS256 only), issuer, audience, time and nonce. Sets user and email of a good one.
TokenCheck checkIdToken(std::string_view token, const Json& keys, const std::string& client, const std::string& nonce, int64_t now,
                        std::string& user, std::string& email);

// For all copies of CppDesk of this account: one renews, saves or removes the login at a time
class LoginLock {
public:
    LoginLock(const std::filesystem::path& folder, const std::atomic<bool>& stop, std::chrono::milliseconds limit = std::chrono::seconds(25));
    ~LoginLock();
    LoginLock(const LoginLock&) = delete;
    LoginLock& operator=(const LoginLock&) = delete;
    explicit operator bool() const { return held_; }

private:
    intptr_t file_ = -1;
    bool held_ = false;
};

} // namespace cppdesk::ai::detail
