#pragma once

#include "../core/protocol.hpp"

#include <array>
#include <string>
#include <string_view>
#include <functional>
#include <vector>
#include <memory>
#include <mutex>

namespace cppdesk {

struct UpdateInfo {
    bool checkSucceeded = false;
    bool success = false; // Compatibility alias
    bool updateRequired = false;
    bool mandatory = false;   // an important release: the app locks until it is installed
    std::string currentVersion = CPP_DESK_VERSION;
    std::string latestVersion;
    std::string downloadUrl = "https://github.com/oocsng/cppdesk/releases/latest";
    std::string releaseUrl = "https://github.com/oocsng/cppdesk/releases/latest"; // Compatibility alias
    std::string directDownloadUrl; // Direct URL to CppDesk.exe asset
    std::string releaseNotes;
    std::string errorMessage;
    uint64_t assetSizeBytes = 0;
    std::string assetSha256; // lower-case hex from the GitHub asset digest; empty when the release has none
};

using UpdateProgressCallback = std::function<void(uint64_t downloadedBytes, uint64_t totalBytes, double speedBps)>;

class AutoUpdater {
public:
    // Synchronizes async updater callbacks with caller lifetime to prevent post-destruction callbacks.
    struct CallbackGate {
        std::mutex mutex;
        bool alive = true;

        void invalidate() {
            std::lock_guard<std::mutex> lk(mutex);
            alive = false;
        }

        bool isAlive() {
            std::lock_guard<std::mutex> lk(mutex);
            return alive;
        }

        template <typename Fn>
        bool runIfAlive(Fn&& fn) {
            std::lock_guard<std::mutex> lk(mutex);
            if (!alive) return false;
            fn();
            return true;
        }
    };

    // Aborts any active WinHTTP sessions started by AutoUpdater.
    static void cancelPendingOperations();

    // Creates a unique staging path inside a user-private directory under %LOCALAPPDATA%\CppDesk\updates.
    static std::wstring createStagingExePath();

    // Parses a semantic version string (e.g. "3.0.0", "v3.1.2") into major, minor, patch
    static bool parseVersionTriad(const std::string& verStr, int& major, int& minor, int& patch);

    // Returns true if candidateVer > baselineVer according to semantic versioning
    static bool isNewerVersion(const std::string& candidateVer, const std::string& baselineVer);

    // True when the release notes name an oldest allowed version that current is below. For an important release, put
    // <!-- cppdesk-required: 1.1.3 --> on a line of its own in its notes, and keep it in the notes of every later one:
    // the app only reads the newest release.
    static bool mustUpdate(const std::string& releaseNotes, const std::string& current, const std::string& latest);

    // Synchronous query of the GitHub Releases API (WinHTTP on Windows, the curl program elsewhere)
    static UpdateInfo queryLatestReleaseSync(
        const std::string& repoOwner = "oocsng",
        const std::string& repoName = "cppdesk",
        const std::string& currentVersion = CPP_DESK_VERSION);

    // Asynchronous background query (calls onComplete on background thread)
    static void checkForUpdatesAsync(
        std::function<void(const UpdateInfo&)> onComplete,
        const std::string& repoOwner = "oocsng",
        const std::string& repoName = "cppdesk",
        const std::string& currentVersion = CPP_DESK_VERSION,
        std::shared_ptr<CallbackGate> gate = nullptr);

    // Overload accepting (repoOwner, repoName, currentVersion, onComplete)
    static void checkForUpdatesAsync(
        const std::string& repoOwner,
        const std::string& repoName,
        const std::string& currentVersion,
        std::function<void(const UpdateInfo&)> onComplete,
        std::shared_ptr<CallbackGate> gate = nullptr) {
        checkForUpdatesAsync(std::move(onComplete), repoOwner, repoName, currentVersion, std::move(gate));
    }

    // Simple JSON value extractor helper
    static std::string extractJsonString(const std::string& json, const std::string& key);

    // Extract direct asset download URL from release JSON
    // outSha256 receives the asset's "sha256:<hex>" digest as lower-case hex, or "" when absent or malformed
    static std::string extractAssetDownloadUrl(const std::string& json, const std::string& assetName = "CppDesk.exe", uint64_t* outSize = nullptr, std::string* outSha256 = nullptr);

    // The owner's release signing keys: ECDSA P-256 public keys as X || Y in hex, made with scripts/new-release-key.ps1.
    // The second slot is for a later key. Once one is set, a release without a valid SHA256SUMS.txt.sig is not installed.
    using ReleaseKeys = std::array<std::string_view, 2>;
    static constexpr ReleaseKeys kReleaseKeys = { "", "" };
    static constexpr const char* kNotVerified = "This update could not be verified. Download it from the CppDesk page.";

    static constexpr const char* kNoAnswer = "The download server didn't respond. Try again.";
    static constexpr const char* kInterrupted = "The download was interrupted";
    // True for errors that pressing the update button again can solve.
    static bool canRetry(const std::string& error);

    // Reads one small file of the release into body.
    enum class Fetched { Ok, Missing, Failed };   // Missing: the server answered that there is no such file
    using FetchFile = std::function<Fetched(const std::string& url, std::string& body)>;
    // Splits what curl -w "%{http_code}" printed into the file, byte for byte, and the answer. succeeded: curl's exit status.
    static Fetched curlAnswer(std::string printed, bool succeeded, std::string& body);
    // Empty when version is newer than this program, the SHA256SUMS.txt beside url is signed by one of keys, belongs to
    // version and lists url's file with sha256; else kNotVerified or kNoAnswer. While no key is set it is always empty and
    // nothing is read. SHA256SUMS.txt.sig holds one or two signatures (r || s), two while a key is being changed.
    static std::string releaseError(const std::string& url, const std::string& version, const std::string& sha256,
                                    const ReleaseKeys& keys = kReleaseKeys, const FetchFile& fetch = nullptr);

    // Asynchronous asset downloader with progress reporting.
    // Requires HTTPS and a valid 64-hex expectedSha256; refuses missing digests and non-HTTPS URLs.
    static void downloadUpdateAssetAsync(
        const std::string& downloadUrl,
        const std::wstring& targetPath,
        UpdateProgressCallback onProgress,
        std::function<void(bool success, const std::string& error)> onComplete,
        const std::string& expectedSha256 = "",
        const std::string& version = "",
        std::shared_ptr<CallbackGate> gate = nullptr,
        const ReleaseKeys& keys = kReleaseKeys);

    // True when the file's SHA-256 equals expectedHex (case-insensitive). False for an empty expectation or unreadable file.
    static bool fileMatchesSha256(const std::wstring& filePath, const std::string& expectedHex);

    // Validates PE binary integrity (DOS and NT headers)
    static bool validatePeBinary(const std::wstring& filePath);

    // Applies self-update: waits for previous instance PID, replaces target binary, and optionally launches updated app
    static int applySelfUpdateAndRestart(
        const std::wstring& sourceExePath,
        const std::wstring& targetExePath,
        uint32_t waitPid,
        bool launchAfter = true);

    // Convenience overload using current module executable as source
    static int applySelfUpdateAndRestart(const std::wstring& targetExePath, uint32_t waitPid);

    // Spawns detached helper and triggers process replacement
    static bool launchSelfUpdate(const std::wstring& newExePath, const std::wstring& currentExePath);
};

} // namespace cppdesk
