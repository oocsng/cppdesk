#include "linux_updater.hpp"

#if defined(__linux__)

#include "../core/crypto_identity.hpp"
#include "../core/spawn.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

namespace cppdesk::linux_update {

namespace {

constexpr uint64_t kMaxAssetBytes = 256ULL * 1024 * 1024;

// Writes all of bytes, flushes it to disk and closes fd (also when something failed).
bool writeAndClose(int fd, const std::string& bytes) {
    size_t done = 0;
    while (done < bytes.size()) {
        const ssize_t n = write(fd, bytes.data() + done, bytes.size() - done);
        if (n > 0) done += static_cast<size_t>(n);
        else if (n == 0 || errno != EINTR) break;
    }
    const bool ok = done == bytes.size() && fsync(fd) == 0;
    return close(fd) == 0 && ok;
}

// Written beside the AppImage and renamed over it, so the file is always either the old version or the new one.
bool replaceFile(const std::string& path, const std::string& bytes) {
    struct stat old{};
    if (stat(path.c_str(), &old) != 0) return false;
    std::string temp = path + ".XXXXXX";
    const int fd = mkstemp(temp.data());
    if (fd < 0) return false;
    const bool ok = fchmod(fd, old.st_mode & 07777) == 0;
    if (writeAndClose(fd, bytes) && ok && std::rename(temp.c_str(), path.c_str()) == 0) return true;
    unlink(temp.c_str());
    return false;
}

bool installPackage(const std::string& bytes) {
    std::error_code ec;
    // apt-get takes an argument as a file only when it is a path, so it must be absolute whatever TMPDIR says.
    const std::filesystem::path tmp = std::filesystem::absolute(std::filesystem::temp_directory_path(ec), ec);
    if (ec) return false;
    std::string dir = (tmp / "cppdesk-update-XXXXXX").string();
    if (!mkdtemp(dir.data())) return false;   // mode 0700
    const std::string package = dir + "/cppdesk.deb";
    const int fd = open(package.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    const bool ok = fd >= 0 && writeAndClose(fd, bytes) &&
                    spawn::output({ "pkexec", "--disable-internal-agent", "apt-get", "install", "-y", package }).has_value();
    std::filesystem::remove_all(dir, ec);
    return ok;
}

} // namespace

Install detect(const std::string& exe, const std::string& appImage, const std::string& appDir, bool debOwned, bool havePkexec) {
    // APPIMAGE is inherited by child processes, so it is ours only if we also run from inside its APPDIR.
    if (!appImage.empty() && appImage.front() == '/' && !appDir.empty() && exe.rfind(appDir + "/", 0) == 0) {
        struct stat st{};
        const std::string folder = std::filesystem::path(appImage).parent_path().string();
        if (stat(appImage.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(folder.c_str(), W_OK) == 0) {
            return { Kind::AppImage, appImage };
        }
    }
    if (debOwned && havePkexec) return { Kind::Deb, exe };
    return {};
}

const Install& current() {
    static const Install here = []() -> Install {
#if defined(__x86_64__)   // the only architecture releases are built for
        std::error_code ec;
        const std::string exe = std::filesystem::read_symlink("/proc/self/exe", ec).string();
        const auto env = [](const char* name) {
            const char* value = std::getenv(name);
            return std::string(value ? value : "");
        };
        const bool debOwned = exe == "/usr/bin/cppdesk" &&
            spawn::output({ "dpkg-query", "-W", "-f=${Status}", "cppdesk" }) == "install ok installed";
        return detect(exe, env("APPIMAGE"), env("APPDIR"), debOwned, spawn::onPath("pkexec"));
#else
        return {};
#endif
    }();
    return here;
}

std::string assetName(Kind kind, const std::string& version) {
    // The names scripts/package_linux.sh gives the release files.
    if (kind == Kind::AppImage) return "CppDesk-x86_64.AppImage";
    if (kind == Kind::Deb) return "cppdesk_" + version + "_amd64.deb";
    return "";
}

bool download(const std::string& url, uint64_t size, const std::string& sha256, const std::string& version,
              const Progress& progress, std::string& bytes, std::string& error, const AutoUpdater::ReleaseKeys& keys) {
    bytes.clear();
    error.clear();
    std::string expected = sha256;
    for (char& c : expected) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (url.rfind("https://", 0) != 0) {
        error = "The update address doesn't use HTTPS, so it was blocked";
    } else if (expected.size() != 64 || expected.find_first_not_of("0123456789abcdef") != std::string::npos) {
        error = "The update has no valid SHA-256 checksum, so it was blocked";
    } else if (size > kMaxAssetBytes) {
        error = "The update file is larger than allowed";
    } else if (!AutoUpdater::releaseVerified(url, version, sha256, keys)) {
        error = AutoUpdater::kNotVerified;
    }
    if (!error.empty()) return false;

    const uint64_t cap = size ? size : kMaxAssetBytes;
    bool tooLarge = false;
    auto lastTime = std::chrono::steady_clock::now();
    size_t lastBytes = 0;
    double speed = 0.0;
    // No --max-time: a slow link may take as long as it needs, as long as it keeps moving. -q must come first.
    const bool fetched = spawn::stream(
        { "curl", "-q", "-f", "-s", "-L", "--proto", "=https", "--proto-redir", "=https", "--connect-timeout", "10",
          "--speed-limit", "1024", "--speed-time", "30", "--max-filesize", std::to_string(cap),
          "-A", "CppDesk-Updater", url },
        [&](const char* data, size_t n) {
            if (bytes.size() + n > cap) {
                tooLarge = true;
                return false;
            }
            bytes.append(data, n);
            const auto now = std::chrono::steady_clock::now();
            const double elapsed = std::chrono::duration<double>(now - lastTime).count();
            if (elapsed >= 0.25) {
                speed = static_cast<double>(bytes.size() - lastBytes) / elapsed;
                lastTime = now;
                lastBytes = bytes.size();
            }
            if (progress) progress(bytes.size(), size, speed);
            return true;
        });
    if (tooLarge) {
        error = "The update file is larger than allowed";
    } else if (!fetched || (size && bytes.size() != size)) {
        error = "The download was interrupted";
    } else if (CryptoUtils::toHex(CryptoUtils::sha256(bytes.data(), bytes.size()).data(), 32) != expected) {
        error = "The update doesn't match its SHA-256 checksum";
    }
    return error.empty();
}

bool install(const Install& target, const std::string& bytes, std::string& error) {
    error.clear();
    if (target.kind == Kind::AppImage && replaceFile(target.path, bytes)) return true;
    if (target.kind == Kind::Deb && installPackage(bytes)) return true;
    error = "The update was not installed";
    return false;
}

void restart(const Install& target, char* const argv[]) {
    if (target.kind != Kind::NoUpdate) {
        // Without FUSE the runtime ran us unpacked (--appimage-extract-and-run, which argv does not carry).
        const char* appDir = std::getenv("APPDIR");
        if (target.kind == Kind::AppImage && appDir &&
            std::filesystem::path(appDir).filename().string().rfind("appimage_extracted_", 0) == 0) {
            setenv("APPIMAGE_EXTRACT_AND_RUN", "1", 1);
        }
        execv(target.path.c_str(), argv);   // by path: /proc/self/exe still names the old program
    }
    execv("/proc/self/exe", argv);
}

} // namespace cppdesk::linux_update

#endif
