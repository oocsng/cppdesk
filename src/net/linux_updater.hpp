#pragma once

// In-app updates on Linux: the AppImage replaces its own file, the .deb is installed with the system's admin prompt.

#if defined(__linux__)

#include "updater.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace cppdesk::linux_update {

enum class Kind { NoUpdate, AppImage, Deb };   // not "None": X11 defines that as a macro
struct Install { Kind kind = Kind::NoUpdate; std::string path; };   // the file to replace and restart

// NoUpdate: this copy cannot update itself (a source build, a read-only folder, no pkexec).
Install detect(const std::string& exe, const std::string& appImage, const std::string& appDir, bool debOwned, bool havePkexec);
const Install& current();                                        // detect() for this process, worked out once
std::string assetName(Kind kind, const std::string& version);    // "" for NoUpdate

using Progress = std::function<void(uint64_t done, uint64_t total, double bytesPerSec)>;
// Fetches url into memory; true only when it came over HTTPS, matches sha256 and passes AutoUpdater::releaseVerified
// for version. size is 0 when unknown.
bool download(const std::string& url, uint64_t size, const std::string& sha256, const std::string& version,
              const Progress& progress, std::string& bytes, std::string& error,
              const AutoUpdater::ReleaseKeys& keys = AutoUpdater::kReleaseKeys);
// Puts the downloaded release in place; on failure the installed version is left as it was.
bool install(const Install& target, const std::string& bytes, std::string& error);
// Replaces this process with the installed program, or with the running one if that cannot be started. Returns
// only when every start failed.
void restart(const Install& target, char* const argv[]);

} // namespace cppdesk::linux_update

#endif
