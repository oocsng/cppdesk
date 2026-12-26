#pragma once

#include "secret.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace cppdesk::ai {

// UntilClose: on Linux also when the keyring could not be reached; an older one may then still be in it
// OldKeyLeft: until close too, but an older one could not be taken out of its place and is back after a restart
enum class Kept : uint8_t { Sealed, Keyring, UntilClose, OldKeyLeft };

// CppDesk's own folder for AI things: %LOCALAPPDATA%\CppDesk\ai, ~/.cppdesk/ai elsewhere. Only Windows keeps secrets in it.
std::filesystem::path aiFolder();

// Where keys and logins stay: "openai-key", "claude-key", "chatgpt-login". Never written unsealed. Without a safe place
// (macOS, or Linux without a keyring) a secret is kept in memory until CppDesk closes, for every SecretStore in it.
// On Linux a locked keyring asks for its password and the call waits for that, so do not call from the UI thread.
class SecretStore {
public:
    // Empty: %LOCALAPPDATA%\CppDesk\ai on Windows, the keyring on Linux. A folder of one's own is for tests: outside
    // Windows it means memory only, so a test cannot touch the user's keyring.
    explicit SecretStore(std::filesystem::path folder = {});

    Kept save(const std::string& name, const Secret& value);
    // Nothing: not there, damaged, or sealed by another account; or, with unknown set, it could not be looked at now
    std::optional<Secret> load(const std::string& name, bool* unknown = nullptr);
    // True: nothing is left. False: something is, or that is not known; unknown says which.
    bool remove(const std::string& name, bool* unknown = nullptr);

    void forget(const std::string& name);   // only what is kept until CppDesk closes

    // From any thread, for good: a call that waits for the keyring or for its password ends at once, later ones fail
    void cancel();

private:
    std::filesystem::path folder_;
    bool system_;   // the user's own place, not a test's folder
    std::shared_ptr<void> cancel_;   // Linux: a GCancellable
};

} // namespace cppdesk::ai
