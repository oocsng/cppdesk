#pragma once

// Starting helper programs (xdg-open, zenity, notify-send) on POSIX without a shell: arguments are passed as
// argv, so nothing in them is ever interpreted.

#if !defined(_WIN32)

#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <vector>

extern char** environ;

namespace cppdesk::spawn {

inline std::vector<char*> argvOf(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    return argv;
}

// The child keeps only stdin, stdout and stderr: a helper such as a browser started by xdg-open can outlive
// CppDesk, and must not hold on to its sockets or its single-instance lock.
inline void closeInheritedFds(posix_spawn_file_actions_t* actions) {
#if defined(__APPLE__)
    // No closefrom on macOS: spawnp() below closes everything by default; keep the three standard streams.
    for (int fd = 0; fd < 3; ++fd) posix_spawn_file_actions_addinherit_np(actions, fd);
#else
    posix_spawn_file_actions_addclosefrom_np(actions, 3);
#endif
}

inline int spawnp(pid_t* pid, const char* file, const posix_spawn_file_actions_t* actions, char* const argv[]) {
#if defined(__APPLE__)
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);
    const int rc = posix_spawnp(pid, file, actions, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);
    return rc;
#else
    return posix_spawnp(pid, file, actions, nullptr, argv, environ);
#endif
}

// Starts the program found on PATH and reaps it in the background. False if it could not start.
inline bool detached(const std::vector<std::string>& args) {
    if (args.empty()) return false;
    std::vector<char*> argv = argvOf(args);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    closeInheritedFds(&actions);
    pid_t pid = 0;
    const int rc = spawnp(&pid, argv[0], &actions, argv.data());
    posix_spawn_file_actions_destroy(&actions);
    if (rc != 0) return false;
    std::thread([pid] {
        int status = 0;
        while (waitpid(pid, &status, 0) == -1 && errno == EINTR) {}
    }).detach();
    return true;
}

// Runs the program to completion, handing its standard output to onData as it arrives. False if it could not
// start, exited with a non-zero status, or onData returned false, which stops it.
inline bool stream(const std::vector<std::string>& args, const std::function<bool(const char*, size_t)>& onData) {
    if (args.empty()) return false;
    int fds[2];
    if (pipe(fds) != 0) return false;
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    closeInheritedFds(&actions);   // after the dup2, so the pipe ends above 2 close too
    std::vector<char*> argv = argvOf(args);
    pid_t pid = 0;
    const int rc = spawnp(&pid, argv[0], &actions, argv.data());
    posix_spawn_file_actions_destroy(&actions);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        return false;
    }
    bool stopped = false;
    char buf[65536];
    for (;;) {
        const ssize_t n = read(fds[0], buf, sizeof(buf));
        if (n > 0) {
            if (!onData(buf, static_cast<size_t>(n))) {
                stopped = true;
                kill(pid, SIGKILL);
                break;
            }
        } else if (n == -1 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
    close(fds[0]);
    int status = 0;
    pid_t w;
    do {
        w = waitpid(pid, &status, 0);
    } while (w == -1 && errno == EINTR);
    return !stopped && w == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

// Runs the program to completion and returns its standard output; nullopt if it could not start or exited
// with a non-zero status (a cancelled dialog).
inline std::optional<std::string> output(const std::vector<std::string>& args) {
    std::string out;
    if (!stream(args, [&](const char* data, size_t n) { out.append(data, n); return true; })) return std::nullopt;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

// True when the program exists on PATH.
inline bool onPath(const std::string& program) {
    const char* path = std::getenv("PATH");
    if (!path) return false;
    std::string p(path);
    size_t start = 0;
    while (start <= p.size()) {
        const size_t end = p.find(':', start);
        const std::string dir = p.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!dir.empty()) {
            const std::string full = dir + "/" + program;
            struct stat st{};
            if (stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(full.c_str(), X_OK) == 0) return true;
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return false;
}

} // namespace cppdesk::spawn

#endif
