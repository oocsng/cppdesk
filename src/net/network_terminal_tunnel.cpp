#include "network_internal.hpp"

#if defined(_WIN32)
#include <tlhelp32.h>
#include <psapi.h>
#include <dxgi.h>
#endif

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#if defined(_MSC_VER)
#include <intrin.h>
#elif defined(__GNUC__) || defined(__clang__)
#include <cpuid.h>
#endif
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif
#endif

namespace cppdesk {

using namespace net_detail;

// ---------------- Remote Terminal & TCP Port Forwarding (v2.1.0) ----------------

void NetworkEngine::sendTerminalCommand(const std::string& cmd) {
    if (cmd.empty()) return;
    {
        std::lock_guard<std::mutex> lk(terminalMutex_);
        terminalHistory_.push_back(cmd);
        if (terminalHistory_.size() > 50) terminalHistory_.erase(terminalHistory_.begin());
        if (!terminalLines_.empty() && terminalLines_.back().empty()) terminalLines_.back() = "> " + cmd;
        else terminalLines_.push_back("> " + cmd);
        terminalLines_.push_back("");   // the host's output starts on its own line, not after the command
        while (terminalLines_.size() > 500) terminalLines_.erase(terminalLines_.begin());
    }

    ByteWriter w;
    w.writeU8(static_cast<uint8_t>(TerminalStreamKind::StdinInput));
    w.writeU32(static_cast<uint32_t>(cmd.size()));
    w.writeBytes(cmd.data(), cmd.size());
    sendViewerEncryptedPacket(PacketType::TERMINAL_DATA, 0, w.buffer().data(), w.buffer().size());
}

void NetworkEngine::resetRemoteTerminal(bool usePowerShell) {
    ByteWriter w;
    w.writeU8(static_cast<uint8_t>(usePowerShell ? TerminalStreamKind::SwitchShell : TerminalStreamKind::ResetShell));
    w.writeU32(0);
    sendViewerEncryptedPacket(PacketType::TERMINAL_DATA, 0, w.buffer().data(), w.buffer().size());
}

std::vector<std::string> NetworkEngine::getTerminalScrollback() const {
    std::lock_guard<std::mutex> lk(terminalMutex_);
    return terminalLines_;
}

void NetworkEngine::clearTerminalScrollback() {
    std::lock_guard<std::mutex> lk(terminalMutex_);
    terminalLines_.clear();
}

void NetworkEngine::sendWhiteboardStroke(const AnnotationStroke& stroke, SessionTarget target) {
    auto payload = WhiteboardManager::serializeStroke(stroke);
    sendToSessionTarget(target, PacketType::WHITEBOARD_PACKET, 0, payload.data(), payload.size());
}

void NetworkEngine::sendWhiteboardClear(SessionTarget target) {
    auto payload = WhiteboardManager::serializeClearPacket();
    sendToSessionTarget(target, PacketType::WHITEBOARD_PACKET, 0, payload.data(), payload.size());
}

void NetworkEngine::sendWhiteboardLaser(float normX, float normY, SessionTarget target) {
    AnnotationStroke stroke{};
    stroke.tool = WhiteboardTool::LaserPointer;
    stroke.points.push_back({ normX, normY });
    auto payload = WhiteboardManager::serializeStroke(stroke);
    sendToSessionTarget(target, PacketType::WHITEBOARD_PACKET, 0, payload.data(), payload.size());
}

void NetworkEngine::stopHostTerminal() {
    std::lock_guard<std::mutex> termLk(hostTerminalMutex_);
    endHostTerminalLocked();
}

void NetworkEngine::injectHostTerminalStdin(const std::string& input) {
#if defined(_WIN32)
    std::string line = input + "\r\n";
#else
    std::string line = input + "\n";
#endif
    {
        std::lock_guard<std::mutex> lk(hostTerminalInputMutex_);
        if (!hostTerminalActive_.load()) return;
        if (hostTerminalInputBytes_ + line.size() <= MAX_TERMINAL_INPUT_QUEUE) {
            hostTerminalInputBytes_ += line.size();
            hostTerminalInput_.push_back(std::move(line));
            hostTerminalInputCv_.notify_one();
            return;
        }
    }
    static constexpr char kNotice[] = "\n[Input dropped: the running program is not reading it]\n";
    ByteWriter w;
    w.writeU8(static_cast<uint8_t>(TerminalStreamKind::StdoutChunk));
    w.writeU32(static_cast<uint32_t>(sizeof(kNotice) - 1));
    w.writeBytes(kNotice, sizeof(kNotice) - 1);
    sendHostEncryptedPacket(PacketType::TERMINAL_DATA, 0, w.buffer().data(), w.buffer().size());
}

void NetworkEngine::hostTerminalWriterLoop() {
    for (;;) {
        std::string line;
        {
            std::unique_lock<std::mutex> lk(hostTerminalInputMutex_);
            hostTerminalInputCv_.wait(lk, [this] { return !hostTerminalActive_.load() || !hostTerminalInput_.empty(); });
            if (!hostTerminalActive_.load()) return;
            line = std::move(hostTerminalInput_.front());
            hostTerminalInput_.pop_front();
            hostTerminalInputBytes_ -= line.size();
        }
#if defined(_WIN32)
        DWORD written = 0;
        WriteFile(hChildStdinWrite_, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
#else
        const char* p = line.data();
        size_t left = line.size();
        while (left > 0) {
            // The pipe does not block: a process that left the shell's group may keep it open after the shell is killed.
            pollfd pfd{ childStdinFd_, POLLOUT, 0 };
            const int pr = poll(&pfd, 1, 50);
            if (!hostTerminalActive_.load()) return;
            if (pr == 0 || (pr < 0 && errno == EINTR)) continue;
            ssize_t n = write(childStdinFd_, p, left);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n <= 0) break;   // SIGPIPE is ignored, so a shell that has exited only makes this fail
            p += n;
            left -= static_cast<size_t>(n);
        }
#endif
    }
}

#if defined(_WIN32)
void NetworkEngine::endHostTerminalLocked() {
    {
        std::lock_guard<std::mutex> lk(hostTerminalInputMutex_);
        hostTerminalActive_.store(false);
        hostTerminalInput_.clear();
        hostTerminalInputBytes_ = 0;
    }
    hostTerminalInputCv_.notify_all();
    // Before the joins: a write nobody reads returns only once every process holding the pipe is gone.
    if (hChildJob_) {
        TerminateJobObject(hChildJob_, 0);
        CloseHandle(hChildJob_);
        hChildJob_ = nullptr;
    }
    try {
        if (hostTerminalWriterThread_.joinable()) hostTerminalWriterThread_.join();
        if (hostTerminalThread_.joinable()) hostTerminalThread_.join();
    } catch (...) {}
    if (hChildStdinWrite_) {
        CloseHandle(hChildStdinWrite_);
        hChildStdinWrite_ = nullptr;
    }
    if (hChildStdoutRead_) {
        CloseHandle(hChildStdoutRead_);
        hChildStdoutRead_ = nullptr;
    }
}

void NetworkEngine::startHostTerminal(bool usePowerShell) {
    std::lock_guard<std::mutex> termLk(hostTerminalMutex_);
    endHostTerminalLocked();

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = nullptr;

    HANDLE hStdinRead = nullptr, hStdinWrite = nullptr;
    HANDLE hStdoutRead = nullptr, hStdoutWrite = nullptr;

    if (!CreatePipe(&hStdinRead, &hStdinWrite, &sa, 0)) return;
    if (!SetHandleInformation(hStdinWrite, HANDLE_FLAG_INHERIT, 0)) {
        CloseHandle(hStdinRead); CloseHandle(hStdinWrite);
        return;
    }

    if (!CreatePipe(&hStdoutRead, &hStdoutWrite, &sa, 0)) {
        CloseHandle(hStdinRead); CloseHandle(hStdinWrite);
        return;
    }
    if (!SetHandleInformation(hStdoutRead, HANDLE_FLAG_INHERIT, 0)) {
        CloseHandle(hStdinRead); CloseHandle(hStdinWrite);
        CloseHandle(hStdoutRead); CloseHandle(hStdoutWrite);
        return;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = hStdinRead;
    si.hStdOutput = hStdoutWrite;
    si.hStdError = hStdoutWrite;

    PROCESS_INFORMATION pi{};
    wchar_t cmdLine[256];
    if (usePowerShell) {
        wcscpy_s(cmdLine, L"powershell.exe -NoLogo -NoExit");
    } else {
        wcscpy_s(cmdLine, L"cmd.exe /Q /K");
    }

    // Only the pipe ends reach the shell. Sockets are inheritable, and a shell holding a copy keeps a closed listener
    // or connection open, so another engine in this process could never hang up on its host.
    HANDLE inheritOnly[2] = {hStdinRead, hStdoutWrite};
    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<uint8_t> attrBuf(attrSize);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
    const bool attrsInited = attrSize > 0 && InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize);
    STARTUPINFOEXW six{};
    six.StartupInfo = si;
    six.StartupInfo.cb = sizeof(six);
    if (attrsInited && UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inheritOnly,
                                                 sizeof(inheritOnly), nullptr, nullptr)) {
        six.lpAttributeList = attrs;
    }

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    BOOL created = job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) && CreateProcessW(
        nullptr, cmdLine, nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &six.StartupInfo, &pi
    );
    if (attrsInited) DeleteProcThreadAttributeList(attrs);
    if (created) {
        // Suspended until it is in the job, so nothing it starts can be outside.
        if (!AssignProcessToJobObject(job, pi.hProcess)) {
            TerminateProcess(pi.hProcess, 0);
            created = FALSE;
        } else {
            ResumeThread(pi.hThread);
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }

    CloseHandle(hStdinRead);
    CloseHandle(hStdoutWrite);

    if (!created) {
        CloseHandle(hStdinWrite);
        CloseHandle(hStdoutRead);
        if (job) CloseHandle(job);
        return;
    }

    hChildStdinWrite_ = hStdinWrite;
    hChildStdoutRead_ = hStdoutRead;
    hChildJob_ = job;

    hostTerminalActive_.store(true);
    hostTerminalThread_ = std::thread(&NetworkEngine::hostTerminalReaderLoop, this);
    hostTerminalWriterThread_ = std::thread(&NetworkEngine::hostTerminalWriterLoop, this);
}

void NetworkEngine::hostTerminalReaderLoop() {
    char buf[4096];
    while (hostTerminalActive_.load() && running_.load() &&
           activeHostClientSock_.load() != ~uintptr_t(0) &&
           (hostLivePermissions_.load() & PERM_INPUT) != 0) {
        if (!hChildStdoutRead_) break;
        DWORD avail = 0;
        if (PeekNamedPipe(hChildStdoutRead_, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            DWORD toRead = std::min<DWORD>(avail, sizeof(buf));
            DWORD numRead = 0;
            if (ReadFile(hChildStdoutRead_, buf, toRead, &numRead, nullptr) && numRead > 0) {
                ByteWriter w;
                w.writeU8(static_cast<uint8_t>(TerminalStreamKind::StdoutChunk));
                w.writeU32(numRead);
                w.writeBytes(buf, numRead);
                sendHostEncryptedPacket(PacketType::TERMINAL_DATA, 0, w.buffer().data(), w.buffer().size());
                continue;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}
#endif

#if !defined(_WIN32)
// The shell runs on plain pipes, as cmd.exe does on Windows: no echo and no prompt, the viewer shows each command itself.
// The Windows "PowerShell" switch has no equivalent here, so both start bash (or sh where bash is missing).
void NetworkEngine::startHostTerminal(bool /*usePowerShell*/) {
    std::lock_guard<std::mutex> termLk(hostTerminalMutex_);
    endHostTerminalLocked();

    int in[2], out[2];
    if (pipe(in) != 0) return;
    if (pipe(out) != 0) {
        close(in[0]); close(in[1]);
        return;
    }
    for (int fd : { in[0], in[1], out[0], out[1] }) fcntl(fd, F_SETFD, FD_CLOEXEC);
    fcntl(in[1], F_SETFL, O_NONBLOCK);   // our end only; the shell's end still blocks

    struct rlimit rl{};
    const int maxFd = (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY)
                          ? static_cast<int>(std::min<rlim_t>(rl.rlim_cur, 65536)) : 65536;
    const char* shell = access("/bin/bash", X_OK) == 0 ? "/bin/bash" : "/bin/sh";

    pid_t pid = fork();
    if (pid == 0) {
        // Only async-signal-safe calls between fork and exec: this process has other threads.
        setsid();   // its own process group, so stopping the terminal also ends what was started from it
        dup2(in[0], 0);
        dup2(out[1], 1);
        dup2(out[1], 2);
        for (int fd = 3; fd < maxFd; ++fd) close(fd);   // the session socket and everything else stays with us
        execl(shell, shell, static_cast<char*>(nullptr));
        _exit(127);
    }
    close(in[0]);
    close(out[1]);
    if (pid < 0) {
        close(in[1]); close(out[0]);
        return;
    }

    childStdinFd_ = in[1];
    childStdoutFd_ = out[0];
    childPid_ = pid;

    hostTerminalActive_.store(true);
    hostTerminalThread_ = std::thread(&NetworkEngine::hostTerminalReaderLoop, this);
    hostTerminalWriterThread_ = std::thread(&NetworkEngine::hostTerminalWriterLoop, this);
}

void NetworkEngine::endHostTerminalLocked() {
    {
        std::lock_guard<std::mutex> lk(hostTerminalInputMutex_);
        hostTerminalActive_.store(false);
        hostTerminalInput_.clear();
        hostTerminalInputBytes_ = 0;
    }
    hostTerminalInputCv_.notify_all();
    if (childPid_ > 0) {
        kill(-childPid_, SIGKILL);   // what was started from the shell
        kill(childPid_, SIGKILL);    // the shell itself, even if it has not reached setsid() yet
        waitpid(childPid_, nullptr, 0);
        childPid_ = -1;
    }
    try {
        if (hostTerminalWriterThread_.joinable()) hostTerminalWriterThread_.join();
        if (hostTerminalThread_.joinable()) hostTerminalThread_.join();
    } catch (...) {}
    if (childStdinFd_ >= 0) { close(childStdinFd_); childStdinFd_ = -1; }
    if (childStdoutFd_ >= 0) { close(childStdoutFd_); childStdoutFd_ = -1; }
}

void NetworkEngine::hostTerminalReaderLoop() {
    char buf[4096];
    while (hostTerminalActive_.load() && running_.load() &&
           activeHostClientSock_.load() != ~uintptr_t(0) &&
           (hostLivePermissions_.load() & PERM_INPUT) != 0) {
        pollfd pfd{ childStdoutFd_, POLLIN, 0 };
        int pr = poll(&pfd, 1, 20);
        if (pr < 0 && errno == EINTR) continue;
        if (pr <= 0) continue;
        ssize_t numRead = read(childStdoutFd_, buf, sizeof(buf));
        if (numRead < 0 && errno == EINTR) continue;
        if (numRead <= 0) break;   // the shell exited
        ByteWriter w;
        w.writeU8(static_cast<uint8_t>(TerminalStreamKind::StdoutChunk));
        w.writeU32(static_cast<uint32_t>(numRead));
        w.writeBytes(buf, static_cast<size_t>(numRead));
        sendHostEncryptedPacket(PacketType::TERMINAL_DATA, 0, w.buffer().data(), w.buffer().size());
    }
}
#endif

bool NetworkEngine::enqueueTunnelWriteLocked(ActiveTunnel& t, const uint8_t* data, size_t len, size_t& outImmediateSent) {
    outImmediateSent = 0;
    if (t.closeRequested || t.closeAfterFlush || t.sock == INVALID_SOCKET_VAL) return false;
    if (len == 0) return true;

    const size_t pending = t.writeBuf.size() - t.writeOffset;
    if (!t.connecting && pending == 0) {
        int n = send(t.sock, reinterpret_cast<const char*>(data), static_cast<int>(std::min<size_t>(len, 65536)), 0);
        if (n > 0) {
            outImmediateSent = static_cast<size_t>(n);
            data += n;
            len -= static_cast<size_t>(n);
            if (len == 0) return true;
        } else if (n == 0 || !socket_is_wouldblock(socket_errno())) {
            t.closeRequested = true;
            return false;
        }
    }

    if (pending + len > MAX_TUNNEL_WRITE_QUEUE) {
        t.closeRequested = true;
        return false;
    }
    if (t.writeOffset > 0 && t.writeOffset == t.writeBuf.size()) {
        t.writeBuf.clear();
        t.writeOffset = 0;
    } else if (t.writeOffset > 65536) {
        t.writeBuf.erase(t.writeBuf.begin(), t.writeBuf.begin() + static_cast<std::ptrdiff_t>(t.writeOffset));
        t.writeOffset = 0;
    }
    t.writeBuf.insert(t.writeBuf.end(), data, data + len);
    return true;
}

bool NetworkEngine::closeFinishedTunnelLocked(ActiveTunnel& t) {
    if (!t.closeRequested) {
        if (!t.closeAfterFlush || t.connecting || t.writeOffset < t.writeBuf.size()) return false;
        // Input left unread would turn the close into a reset, which can destroy the data just written.
        shutdown(t.sock, SD_SEND);
        char unread[16384];
        for (int i = 0; i < 64 && recv(t.sock, unread, sizeof(unread), 0) > 0; ++i) {}
    }
    socket_close(t.sock);
    return true;
}

uint32_t NetworkEngine::addPortForwardRule(uint16_t localPort, uint16_t targetPort, const std::string& desc, bool startActive) {
    std::lock_guard<std::mutex> lk(tunnelMutex_);
    PortForwardRule r;
    r.ruleId = nextRuleId_++;
    r.localPort = localPort;
    r.targetPort = targetPort;
    r.description = desc;
    r.active = startActive;
    tunnelRules_.push_back(r);

    if (startActive && viewerActive_.load()) {
        SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (ls != INVALID_SOCKET) {
            socket_set_nonblocking(ls, true);
            socket_set_nosigpipe(ls);
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = htons(localPort);
            if (bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
                listen(ls, 5) == 0) {
                tunnelListeners_.push_back({ r.ruleId, localPort, targetPort, ls, false });
            } else {
                socket_close(ls);
            }
        }
    }
    return r.ruleId;
}

void NetworkEngine::removePortForwardRule(uint32_t ruleId) {
    std::lock_guard<std::mutex> lk(tunnelMutex_);
    const bool muxRunning = viewerTunnelActive_.load();
    for (auto it = tunnelListeners_.begin(); it != tunnelListeners_.end(); ) {
        if (it->ruleId == ruleId) {
            if (muxRunning) {
                it->closeRequested = true;
                socket_shutdown(it->listenSock);
                ++it;
            } else {
                socket_close(it->listenSock);
                it = tunnelListeners_.erase(it);
            }
        } else {
            ++it;
        }
    }
    for (auto it = tunnelRules_.begin(); it != tunnelRules_.end(); ++it) {
        if (it->ruleId == ruleId) {
            tunnelRules_.erase(it);
            break;
        }
    }
}

void NetworkEngine::setPortForwardRuleActive(uint32_t ruleId, bool active) {
    std::lock_guard<std::mutex> lk(tunnelMutex_);
    const bool muxRunning = viewerTunnelActive_.load();
    for (auto& r : tunnelRules_) {
        if (r.ruleId == ruleId) {
            r.active = active;
            if (!active) {
                for (auto it = tunnelListeners_.begin(); it != tunnelListeners_.end(); ) {
                    if (it->ruleId == ruleId) {
                        if (muxRunning) {
                            it->closeRequested = true;
                            socket_shutdown(it->listenSock);
                            ++it;
                        } else {
                            socket_close(it->listenSock);
                            it = tunnelListeners_.erase(it);
                        }
                    } else {
                        ++it;
                    }
                }
            } else if (viewerActive_.load()) {
                bool alreadyListening = false;
                for (const auto& l : tunnelListeners_) {
                    if (l.ruleId == ruleId && !l.closeRequested) {
                        alreadyListening = true;
                        break;
                    }
                }
                if (!alreadyListening) {
                    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                    if (ls != INVALID_SOCKET) {
                        socket_set_nonblocking(ls, true);
                        socket_set_nosigpipe(ls);
                        sockaddr_in addr{};
                        addr.sin_family = AF_INET;
                        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                        addr.sin_port = htons(r.localPort);
                        if (bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
                            listen(ls, 5) == 0) {
                            tunnelListeners_.push_back({ r.ruleId, r.localPort, r.targetPort, ls, false });
                        } else {
                            socket_close(ls);
                        }
                    }
                }
            }
            break;
        }
    }
}

std::vector<PortForwardRule> NetworkEngine::portForwardRules() const {
    std::lock_guard<std::mutex> lk(tunnelMutex_);
    return tunnelRules_;
}

void NetworkEngine::startPortForwarding() {
    startViewerTunnelMultiplexer();
}

void NetworkEngine::stopPortForwarding() {
    stopViewerTunnelMultiplexer();
    stopHostTunnelProxy();
}

void NetworkEngine::startViewerTunnelMultiplexer() {
    std::lock_guard<std::mutex> lifeLk(viewerTunnelLifecycleMutex_);
    viewerTunnelActive_.store(false);
    try {
        if (viewerTunnelThread_.joinable()) viewerTunnelThread_.join();
    } catch (...) {}
    {
        std::lock_guard<std::mutex> lk(tunnelMutex_);
        for (auto& l : tunnelListeners_) {
            socket_close(l.listenSock);
        }
        tunnelListeners_.clear();
        for (auto& kv : viewerTunnels_) {
            socket_close(kv.second.sock);
        }
        viewerTunnels_.clear();
    }
    viewerTunnelActive_.store(true);
    viewerTunnelThread_ = std::thread(&NetworkEngine::viewerTunnelMultiplexerLoop, this);
}

void NetworkEngine::stopViewerTunnelMultiplexer() {
    std::lock_guard<std::mutex> lifeLk(viewerTunnelLifecycleMutex_);
    viewerTunnelActive_.store(false);
    try {
        if (viewerTunnelThread_.joinable()) {
            viewerTunnelThread_.join();
        }
    } catch (...) {}
    std::lock_guard<std::mutex> lk(tunnelMutex_);
    for (auto& l : tunnelListeners_) {
        socket_close(l.listenSock);
    }
    tunnelListeners_.clear();
    for (auto& kv : viewerTunnels_) {
        socket_close(kv.second.sock);
    }
    viewerTunnels_.clear();
}

void NetworkEngine::viewerTunnelMultiplexerLoop() {
    {
        std::lock_guard<std::mutex> lk(tunnelMutex_);
        for (const auto& r : tunnelRules_) {
            if (r.active) {
                bool alreadyListening = false;
                for (const auto& l : tunnelListeners_) {
                    if (l.ruleId == r.ruleId && !l.closeRequested) {
                        alreadyListening = true;
                        break;
                    }
                }
                if (alreadyListening) continue;
                SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                if (ls != INVALID_SOCKET) {
                    socket_set_nonblocking(ls, true);
                    socket_set_nosigpipe(ls);
                    sockaddr_in addr{};
                    addr.sin_family = AF_INET;
                    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                    addr.sin_port = htons(r.localPort);
                    if (bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
                        listen(ls, 5) == 0) {
                        tunnelListeners_.push_back({ r.ruleId, r.localPort, r.targetPort, ls, false });
                    } else {
                        socket_close(ls);
                    }
                }
            }
        }
    }

    std::vector<uint8_t> readBuf(16384);

    while (viewerTunnelActive_.load() && running_.load() && viewerActive_.load()) {
        struct PollItem {
            bool     isListener = false;
            uint32_t id = 0;       // ruleId or tunnelId
            uint32_t ruleId = 0;
            uint16_t targetPort = 0;
            socket_t sock = INVALID_SOCKET_VAL;
        };
        std::vector<PollItem> items;
        std::vector<pollfd_t> pollFds;
        std::vector<uint32_t> droppedTunnels;

        {
            std::lock_guard<std::mutex> lk(tunnelMutex_);
            // Sweep listeners and tunnels marked for close exclusively on this owning thread.
            for (auto it = tunnelListeners_.begin(); it != tunnelListeners_.end(); ) {
                if (it->closeRequested) {
                    socket_close(it->listenSock);
                    it = tunnelListeners_.erase(it);
                } else {
                    pollfd_t pfd{};
                    pfd.fd = it->listenSock;
                    pfd.events = POLLIN;
                    pollFds.push_back(pfd);
                    items.push_back({ true, it->ruleId, it->ruleId, it->targetPort, it->listenSock });
                    ++it;
                }
            }
            for (auto it = viewerTunnels_.begin(); it != viewerTunnels_.end(); ) {
                if (closeFinishedTunnelLocked(it->second)) {
                    if (it->second.closeRequested) droppedTunnels.push_back(it->first);
                    it = viewerTunnels_.erase(it);
                } else {
                    pollfd_t pfd{};
                    pfd.fd = it->second.sock;
                    pfd.events = it->second.closeAfterFlush ? 0 : POLLIN;
                    if (it->second.writeOffset < it->second.writeBuf.size()) {
                        pfd.events |= POLLOUT;
                    }
                    pollFds.push_back(pfd);
                    items.push_back({ false, it->second.tunnelId, it->second.ruleId, it->second.targetPort, it->second.sock });
                    ++it;
                }
            }
        }

        for (uint32_t tid : droppedTunnels) {
            TunnelCloseHeader tch{};
            tch.tunnelId = tid;
            tch.reasonCode = 2;
            sendViewerEncryptedPacket(PacketType::TUNNEL_CLOSE, 0, &tch, sizeof(tch));
        }

        if (pollFds.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }

        int res = socketPoll(pollFds.data(), pollFds.size(), 20);
        if (res <= 0) continue;

        std::vector<uint32_t> closedTunnels;
        for (size_t i = 0; i < items.size(); ++i) {
            const auto revents = pollFds[i].revents;
            if (revents == 0) continue;

            if (items[i].isListener) {
                if (revents & POLLIN) {
                    sockaddr_in clientAddr{};
                    socklen_t addrLen = sizeof(clientAddr);
                    SOCKET cs = accept(items[i].sock, reinterpret_cast<sockaddr*>(&clientAddr), &addrLen);
                    if (cs != INVALID_SOCKET) {
                        socket_set_nonblocking(cs, true);
                        socket_set_nosigpipe(cs);

                        uint32_t tid = 0;
                        bool accepted = false;
                        {
                            std::lock_guard<std::mutex> lk(tunnelMutex_);
                            if (viewerTunnels_.size() < MAX_ACTIVE_TUNNELS) {
                                tid = nextTunnelId_++;
                                ActiveTunnel at;
                                at.tunnelId = tid;
                                at.ruleId = items[i].ruleId;
                                at.sock = cs;
                                at.targetPort = items[i].targetPort;
                                viewerTunnels_.emplace(tid, std::move(at));
                                accepted = true;
                            }
                        }
                        if (!accepted) {
                            socket_close(cs);
                            continue;
                        }

                        TunnelOpenHeader toh{};
                        toh.tunnelId = tid;
                        toh.targetPort = items[i].targetPort;
                        toh.flags = 0;
                        ByteWriter w;
                        w.writeBytes(&toh, sizeof(toh));
                        sendViewerEncryptedPacket(PacketType::TUNNEL_OPEN, 0, w.buffer().data(), w.buffer().size());
                    }
                }
                continue;
            }

            // Active viewer tunnel socket
            bool tunnelFailed = false;
            if (revents & POLLOUT) {
                std::lock_guard<std::mutex> lk(tunnelMutex_);
                auto it = viewerTunnels_.find(items[i].id);
                if (it != viewerTunnels_.end() && !it->second.closeRequested) {
                    auto& t = it->second;
                    while (t.writeOffset < t.writeBuf.size()) {
                        const size_t rem = t.writeBuf.size() - t.writeOffset;
                        int n = send(t.sock, reinterpret_cast<const char*>(t.writeBuf.data() + t.writeOffset),
                                     static_cast<int>(std::min<size_t>(rem, 65536)), 0);
                        if (n > 0) {
                            t.writeOffset += static_cast<size_t>(n);
                            for (auto& r : tunnelRules_) {
                                if (r.ruleId == t.ruleId) {
                                    r.bytesTransferredIn += static_cast<size_t>(n);
                                    break;
                                }
                            }
                        } else if (n < 0 && socket_is_wouldblock(socket_errno())) {
                            break;
                        } else {
                            tunnelFailed = true;
                            break;
                        }
                    }
                    if (t.writeOffset == t.writeBuf.size()) {
                        t.writeBuf.clear();
                        t.writeOffset = 0;
                    }
                }
            }

            if ((pollFds[i].events & POLLIN) == 0) {
                if (!(revents & POLLOUT)) tunnelFailed = true;   // flushing for a peer that closed: only a dead socket ends it early
            } else if (!tunnelFailed && (revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
                int n = recv(items[i].sock, reinterpret_cast<char*>(readBuf.data()), static_cast<int>(readBuf.size()), 0);
                if (n > 0) {
                    TunnelDataHeader tdh{};
                    tdh.tunnelId = items[i].id;
                    tdh.dataLen = static_cast<uint32_t>(n);
                    ByteWriter w;
                    w.writeBytes(&tdh, sizeof(tdh));
                    w.writeBytes(readBuf.data(), n);
                    sendViewerEncryptedPacket(PacketType::TUNNEL_DATA, 0, w.buffer().data(), w.buffer().size());

                    std::lock_guard<std::mutex> lk(tunnelMutex_);
                    for (auto& r : tunnelRules_) {
                        if (r.ruleId == items[i].ruleId) {
                            r.bytesTransferredOut += static_cast<size_t>(n);
                            break;
                        }
                    }
                } else if (n < 0 && socket_is_wouldblock(socket_errno())) {
                    // Spurious wakeup on non-blocking socket; keep tunnel alive.
                } else {
                    tunnelFailed = true;
                }
            }

            if (tunnelFailed) {
                closedTunnels.push_back(items[i].id);
            }
        }

        for (uint32_t tid : closedTunnels) {
            TunnelCloseHeader tch{};
            tch.tunnelId = tid;
            tch.reasonCode = 0;
            ByteWriter w;
            w.writeBytes(&tch, sizeof(tch));
            sendViewerEncryptedPacket(PacketType::TUNNEL_CLOSE, 0, w.buffer().data(), w.buffer().size());

            std::lock_guard<std::mutex> lk(tunnelMutex_);
            auto it = viewerTunnels_.find(tid);
            if (it != viewerTunnels_.end()) {
                socket_close(it->second.sock);
                viewerTunnels_.erase(it);
            }
        }
    }
}

void NetworkEngine::startHostTunnelProxy() {
    std::lock_guard<std::mutex> lifeLk(hostTunnelLifecycleMutex_);
    hostTunnelActive_.store(false);
    try {
        if (hostTunnelThread_.joinable()) hostTunnelThread_.join();
    } catch (...) {}
    {
        std::lock_guard<std::mutex> lk(tunnelMutex_);
        for (auto& kv : hostTunnels_) {
            socket_close(kv.second.sock);
        }
        hostTunnels_.clear();
    }
    hostTunnelActive_.store(true);
    hostTunnelThread_ = std::thread(&NetworkEngine::hostTunnelProxyLoop, this);
}

void NetworkEngine::stopHostTunnelProxy() {
    std::lock_guard<std::mutex> lifeLk(hostTunnelLifecycleMutex_);
    hostTunnelActive_.store(false);
    try {
        if (hostTunnelThread_.joinable()) hostTunnelThread_.join();
    } catch (...) {}
    std::lock_guard<std::mutex> lk(tunnelMutex_);
    for (auto& kv : hostTunnels_) {
        socket_close(kv.second.sock);
    }
    hostTunnels_.clear();
}

void NetworkEngine::hostTunnelProxyLoop() {
    std::vector<uint8_t> readBuf(16384);

    while (hostTunnelActive_.load() && running_.load() &&
           activeHostClientSock_.load() != ~uintptr_t(0) &&
           (hostLivePermissions_.load() & PERM_INPUT) != 0) {
        struct PollItem {
            uint32_t tunnelId = 0;
            socket_t sock = INVALID_SOCKET_VAL;
            bool     connecting = false;
        };
        std::vector<PollItem> items;
        std::vector<pollfd_t> pollFds;
        std::vector<std::pair<uint32_t, uint8_t>> timedOutTunnels;
        const uint64_t now = nowTickMs();

        {
            std::lock_guard<std::mutex> lk(tunnelMutex_);
            for (auto it = hostTunnels_.begin(); it != hostTunnels_.end(); ) {
                auto& t = it->second;
                if (closeFinishedTunnelLocked(t)) {
                    if (t.closeRequested) timedOutTunnels.push_back({ t.tunnelId, 2 });
                    it = hostTunnels_.erase(it);
                    continue;
                }
                if (t.connecting && now - t.connectStartMs > 5000) {
                    timedOutTunnels.push_back({ t.tunnelId, 1 });
                    socket_close(t.sock);
                    it = hostTunnels_.erase(it);
                    continue;
                }
                pollfd_t pfd{};
                pfd.fd = t.sock;
                if (t.connecting) {
                    pfd.events = POLLOUT;
                } else {
                    pfd.events = t.closeAfterFlush ? 0 : POLLIN;
                    if (t.writeOffset < t.writeBuf.size()) {
                        pfd.events |= POLLOUT;
                    }
                }
                pollFds.push_back(pfd);
                items.push_back({ t.tunnelId, t.sock, t.connecting });
                ++it;
            }
        }

        for (const auto& tc : timedOutTunnels) {
            TunnelCloseHeader tch{};
            tch.tunnelId = tc.first;
            tch.reasonCode = tc.second;
            ByteWriter w;
            w.writeBytes(&tch, sizeof(tch));
            sendHostEncryptedPacket(PacketType::TUNNEL_CLOSE, 0, w.buffer().data(), w.buffer().size());
        }

        if (pollFds.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }

        int res = socketPoll(pollFds.data(), pollFds.size(), 20);
        if (res <= 0) continue;

        std::vector<std::pair<uint32_t, uint8_t>> closedTunnels;
        for (size_t i = 0; i < items.size(); ++i) {
            const auto revents = pollFds[i].revents;
            if (revents == 0) continue;

            if (items[i].connecting) {
                int soErr = 0;
#if defined(_WIN32)
                int soLen = sizeof(soErr);
#else
                socklen_t soLen = sizeof(soErr);
#endif
                getsockopt(items[i].sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &soLen);
                if (soErr != 0 || (revents & (POLLERR | POLLHUP | POLLNVAL))) {
                    closedTunnels.push_back({ items[i].tunnelId, 1 });
                } else if (revents & POLLOUT) {
                    std::lock_guard<std::mutex> lk(tunnelMutex_);
                    auto it = hostTunnels_.find(items[i].tunnelId);
                    if (it != hostTunnels_.end()) {
                        it->second.connecting = false;
                    }
                }
                continue;
            }

            bool tunnelFailed = false;
            if (revents & POLLOUT) {
                std::lock_guard<std::mutex> lk(tunnelMutex_);
                auto it = hostTunnels_.find(items[i].tunnelId);
                if (it != hostTunnels_.end() && !it->second.closeRequested) {
                    auto& t = it->second;
                    while (t.writeOffset < t.writeBuf.size()) {
                        const size_t rem = t.writeBuf.size() - t.writeOffset;
                        int n = send(t.sock, reinterpret_cast<const char*>(t.writeBuf.data() + t.writeOffset),
                                     static_cast<int>(std::min<size_t>(rem, 65536)), 0);
                        if (n > 0) {
                            t.writeOffset += static_cast<size_t>(n);
                        } else if (n < 0 && socket_is_wouldblock(socket_errno())) {
                            break;
                        } else {
                            tunnelFailed = true;
                            break;
                        }
                    }
                    if (t.writeOffset == t.writeBuf.size()) {
                        t.writeBuf.clear();
                        t.writeOffset = 0;
                    }
                }
            }

            if ((pollFds[i].events & POLLIN) == 0) {
                if (!(revents & POLLOUT)) tunnelFailed = true;   // flushing for a peer that closed: only a dead socket ends it early
            } else if (!tunnelFailed && (revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
                int n = recv(items[i].sock, reinterpret_cast<char*>(readBuf.data()), static_cast<int>(readBuf.size()), 0);
                if (n > 0) {
                    TunnelDataHeader tdh{};
                    tdh.tunnelId = items[i].tunnelId;
                    tdh.dataLen = static_cast<uint32_t>(n);
                    ByteWriter w;
                    w.writeBytes(&tdh, sizeof(tdh));
                    w.writeBytes(readBuf.data(), n);
                    sendHostEncryptedPacket(PacketType::TUNNEL_DATA, 0, w.buffer().data(), w.buffer().size());
                } else if (n < 0 && socket_is_wouldblock(socket_errno())) {
                    // Spurious wakeup on non-blocking socket; keep tunnel alive.
                } else {
                    tunnelFailed = true;
                }
            }

            if (tunnelFailed) {
                closedTunnels.push_back({ items[i].tunnelId, 0 });
            }
        }

        for (const auto& tc : closedTunnels) {
            TunnelCloseHeader tch{};
            tch.tunnelId = tc.first;
            tch.reasonCode = tc.second;
            ByteWriter w;
            w.writeBytes(&tch, sizeof(tch));
            sendHostEncryptedPacket(PacketType::TUNNEL_CLOSE, 0, w.buffer().data(), w.buffer().size());

            std::lock_guard<std::mutex> lk(tunnelMutex_);
            auto it = hostTunnels_.find(tc.first);
            if (it != hostTunnels_.end()) {
                socket_close(it->second.sock);
                hostTunnels_.erase(it);
            }
        }
    }
}

// ---------------- Remote Hardware Diagnostics & Live Process Telemetry ----------------

#if !defined(_WIN32) && !defined(__APPLE__)
namespace {

// Reads the host's real numbers from /proc and statvfs. Anything that cannot be read stays zero or empty.
void sampleLinuxDiagnostics(SystemDiagnosticsPayload& diag) {
    // CPU: share of non-idle time since the previous sample (zero on the first call).
    {
        static std::mutex s_mutex;
        static uint64_t s_prevTotal = 0, s_prevIdle = 0;
        std::ifstream stat("/proc/stat");
        std::string tag;
        uint64_t user = 0, nice = 0, sys = 0, idle = 0, iowait = 0, irq = 0, softirq = 0, steal = 0;
        if (stat >> tag >> user >> nice >> sys >> idle >> iowait >> irq >> softirq >> steal && tag == "cpu") {
            uint64_t idleAll = idle + iowait;
            uint64_t total = user + nice + sys + idleAll + irq + softirq + steal;
            std::lock_guard<std::mutex> lock(s_mutex);
            if (s_prevTotal != 0 && total > s_prevTotal) {
                double busy = static_cast<double>((total - s_prevTotal) - (idleAll - s_prevIdle));
                diag.cpuUsagePercent = static_cast<float>(std::clamp(100.0 * busy / static_cast<double>(total - s_prevTotal), 0.0, 100.0));
            }
            s_prevTotal = total;
            s_prevIdle = idleAll;
        }
    }

    // Memory
    {
        std::ifstream mem("/proc/meminfo");
        std::string key;
        uint64_t value = 0;
        std::string unit;
        uint64_t totalKb = 0, availKb = 0;
        while (mem >> key >> value) {
            std::getline(mem, unit);
            if (key == "MemTotal:") totalKb = value;
            else if (key == "MemAvailable:") availKb = value;
        }
        diag.ramTotalBytes = totalKb * 1024;
        diag.ramUsedBytes = (totalKb >= availKb ? totalKb - availKb : 0) * 1024;
    }

    // Disk: the root filesystem
    {
        struct statvfs fs{};
        if (statvfs("/", &fs) == 0) {
            diag.diskTotalBytes = static_cast<uint64_t>(fs.f_blocks) * fs.f_frsize;
            uint64_t freeBytes = static_cast<uint64_t>(fs.f_bfree) * fs.f_frsize;
            diag.diskUsedBytes = diag.diskTotalBytes >= freeBytes ? diag.diskTotalBytes - freeBytes : 0;
        }
    }

    // Processes by resident memory
    {
        const uint64_t pageSize = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
        std::vector<ProcessTelemetryItem> candidates;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator("/proc", ec)) {
            const std::string pidText = entry.path().filename().string();
            if (pidText.empty() || !std::all_of(pidText.begin(), pidText.end(), [](unsigned char c) { return std::isdigit(c); })) continue;
            ProcessTelemetryItem item;
            item.pid = static_cast<uint32_t>(std::stoul(pidText));
            std::ifstream comm(entry.path() / "comm");
            std::getline(comm, item.name);
            if (item.name.empty()) item.name = "Unknown";
            std::ifstream statm(entry.path() / "statm");
            uint64_t sizePages = 0, residentPages = 0;
            if (statm >> sizePages >> residentPages) item.workingSetBytes = residentPages * pageSize;
            candidates.push_back(std::move(item));
        }
        std::sort(candidates.begin(), candidates.end(), [](const ProcessTelemetryItem& a, const ProcessTelemetryItem& b) {
            return a.workingSetBytes > b.workingSetBytes;
        });
        diag.processes.assign(candidates.begin(), candidates.begin() + std::min<size_t>(candidates.size(), 60));
    }

    // Hardware and OS
    {
        std::ifstream cpuinfo("/proc/cpuinfo");
        std::string line;
        uint32_t cores = 0;
        while (std::getline(cpuinfo, line)) {
            if (line.rfind("model name", 0) == 0 && diag.cpuModel.empty()) {
                auto colon = line.find(':');
                if (colon != std::string::npos) diag.cpuModel = line.substr(colon + 2);
            }
            if (line.rfind("processor", 0) == 0) ++cores;
        }
        diag.cpuCores = cores != 0 ? cores : static_cast<uint32_t>(std::max(1u, std::thread::hardware_concurrency()));

        std::ifstream osRelease("/etc/os-release");
        while (std::getline(osRelease, line)) {
            if (line.rfind("PRETTY_NAME=", 0) == 0) {
                diag.osVersion = line.substr(12);
                diag.osVersion.erase(std::remove(diag.osVersion.begin(), diag.osVersion.end(), '"'), diag.osVersion.end());
            }
        }
        // shortcut: no GPU probe off Windows, so the sheet says so instead of guessing.
        diag.gpuModel = "Not detected";

        std::ifstream up("/proc/uptime");
        double seconds = 0;
        if (up >> seconds) diag.uptimeSeconds = static_cast<uint64_t>(seconds);
    }
}

} // namespace
#elif defined(__APPLE__)
namespace {

std::string macSysctlString(const char* name) {
    size_t len = 0;
    if (sysctlbyname(name, nullptr, &len, nullptr, 0) != 0 || len == 0) return {};
    std::string out(len, '\0');
    if (sysctlbyname(name, out.data(), &len, nullptr, 0) != 0) return {};
    out.resize(strnlen(out.c_str(), len));
    return out;
}

// The host's real numbers from sysctl, Mach and libproc. Anything that cannot be read stays zero or empty.
void sampleMacDiagnostics(SystemDiagnosticsPayload& diag) {
    // CPU: share of non-idle ticks since the previous sample (zero on the first call).
    {
        static std::mutex s_mutex;
        static uint64_t s_prevTotal = 0, s_prevIdle = 0;
        host_cpu_load_info_data_t load{};
        mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;
        if (host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, reinterpret_cast<host_info_t>(&load), &count) == KERN_SUCCESS) {
            const uint64_t idle = load.cpu_ticks[CPU_STATE_IDLE];
            const uint64_t total = static_cast<uint64_t>(load.cpu_ticks[CPU_STATE_USER]) + load.cpu_ticks[CPU_STATE_SYSTEM] +
                                   load.cpu_ticks[CPU_STATE_NICE] + idle;
            std::lock_guard<std::mutex> lock(s_mutex);
            if (s_prevTotal != 0 && total > s_prevTotal) {
                const double busy = static_cast<double>((total - s_prevTotal) - (idle - s_prevIdle));
                diag.cpuUsagePercent = static_cast<float>(std::clamp(100.0 * busy / static_cast<double>(total - s_prevTotal), 0.0, 100.0));
            }
            s_prevTotal = total;
            s_prevIdle = idle;
        }
    }

    // Memory: used = total minus free, inactive and speculative pages.
    {
        uint64_t total = 0;
        size_t len = sizeof(total);
        sysctlbyname("hw.memsize", &total, &len, nullptr, 0);
        diag.ramTotalBytes = total;
        vm_statistics64_data_t vm{};
        mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
        if (total != 0 && host_statistics64(mach_host_self(), HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm), &count) == KERN_SUCCESS) {
            const uint64_t availableBytes = (static_cast<uint64_t>(vm.free_count) + vm.inactive_count + vm.speculative_count) * vm_page_size;
            diag.ramUsedBytes = total > availableBytes ? total - availableBytes : 0;
        }
    }

    // Disk: the root filesystem
    {
        struct statvfs fs{};
        if (statvfs("/", &fs) == 0) {
            diag.diskTotalBytes = static_cast<uint64_t>(fs.f_blocks) * fs.f_frsize;
            const uint64_t freeBytes = static_cast<uint64_t>(fs.f_bfree) * fs.f_frsize;
            diag.diskUsedBytes = diag.diskTotalBytes >= freeBytes ? diag.diskTotalBytes - freeBytes : 0;
        }
    }

    // Processes by resident memory (libproc lists the ones this user may inspect)
    {
        std::vector<pid_t> pids(2048);
        const int bytes = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
        const int n = bytes > 0 ? bytes / static_cast<int>(sizeof(pid_t)) : 0;
        std::vector<ProcessTelemetryItem> candidates;
        for (int i = 0; i < n; ++i) {
            if (pids[i] <= 0) continue;
            proc_taskinfo info{};
            if (proc_pidinfo(pids[i], PROC_PIDTASKINFO, 0, &info, sizeof(info)) != static_cast<int>(sizeof(info))) continue;
            ProcessTelemetryItem item;
            item.pid = static_cast<uint32_t>(pids[i]);
            char name[256] = {};
            if (proc_name(pids[i], name, sizeof(name)) > 0) item.name = name;
            if (item.name.empty()) item.name = "Unknown";
            item.workingSetBytes = info.pti_resident_size;
            candidates.push_back(std::move(item));
        }
        std::sort(candidates.begin(), candidates.end(), [](const ProcessTelemetryItem& a, const ProcessTelemetryItem& b) {
            return a.workingSetBytes > b.workingSetBytes;
        });
        diag.processes.assign(candidates.begin(), candidates.begin() + std::min<size_t>(candidates.size(), 60));
    }

    // Hardware and OS
    {
        diag.cpuModel = macSysctlString("machdep.cpu.brand_string");
        int cores = 0;
        size_t len = sizeof(cores);
        sysctlbyname("hw.logicalcpu", &cores, &len, nullptr, 0);
        diag.cpuCores = cores > 0 ? static_cast<uint32_t>(cores) : static_cast<uint32_t>(std::max(1u, std::thread::hardware_concurrency()));
        const std::string os = macSysctlString("kern.osproductversion");
        diag.osVersion = os.empty() ? "macOS" : "macOS " + os;
        // shortcut: no GPU probe off Windows, so the sheet says so instead of guessing.
        diag.gpuModel = "Not detected";
        struct timeval boot{};
        len = sizeof(boot);
        int mib[2] = { CTL_KERN, KERN_BOOTTIME };
        if (sysctl(mib, 2, &boot, &len, nullptr, 0) == 0 && boot.tv_sec > 0) {
            const time_t now = std::time(nullptr);
            diag.uptimeSeconds = now > boot.tv_sec ? static_cast<uint64_t>(now - boot.tv_sec) : 0;
        }
    }
}

} // namespace
#endif

SystemDiagnosticsPayload NetworkEngine::sampleHostDiagnostics() {
    SystemDiagnosticsPayload diag{};
#if defined(_WIN32)

    // 1. CPU Usage % via GetSystemTimes
    static std::mutex s_cpuTimesMutex;
    static uint64_t s_prevIdleTime = 0;
    static uint64_t s_prevKernelTime = 0;
    static uint64_t s_prevUserTime = 0;

    std::lock_guard<std::mutex> lk(s_cpuTimesMutex);
    FILETIME idleTime{}, kernelTime{}, userTime{};
    if (GetSystemTimes(&idleTime, &kernelTime, &userTime)) {
        auto ftToU64 = [](const FILETIME& ft) -> uint64_t {
            return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
        };
        uint64_t curIdle = ftToU64(idleTime);
        uint64_t curKernel = ftToU64(kernelTime);
        uint64_t curUser = ftToU64(userTime);

        if (s_prevKernelTime > 0 || s_prevUserTime > 0) {
            uint64_t deltaIdle = (curIdle >= s_prevIdleTime) ? (curIdle - s_prevIdleTime) : 0;
            uint64_t deltaKernel = (curKernel >= s_prevKernelTime) ? (curKernel - s_prevKernelTime) : 0;
            uint64_t deltaUser = (curUser >= s_prevUserTime) ? (curUser - s_prevUserTime) : 0;
            uint64_t deltaTotal = deltaKernel + deltaUser;
            if (deltaTotal > 0 && deltaTotal >= deltaIdle) {
                diag.cpuUsagePercent = static_cast<float>((deltaTotal - deltaIdle) * 100.0 / static_cast<double>(deltaTotal));
                diag.cpuUsagePercent = std::clamp(diag.cpuUsagePercent, 0.0f, 100.0f);
            }
        } else {
            // First time sampling: short sleep to establish an initial delta
            Sleep(15);
            FILETIME i2{}, k2{}, u2{};
            if (GetSystemTimes(&i2, &k2, &u2)) {
                uint64_t curIdle2 = ftToU64(i2);
                uint64_t curKernel2 = ftToU64(k2);
                uint64_t curUser2 = ftToU64(u2);
                uint64_t deltaIdle = (curIdle2 >= curIdle) ? (curIdle2 - curIdle) : 0;
                uint64_t deltaKernel = (curKernel2 >= curKernel) ? (curKernel2 - curKernel) : 0;
                uint64_t deltaUser = (curUser2 >= curUser) ? (curUser2 - curUser) : 0;
                uint64_t deltaTotal = deltaKernel + deltaUser;
                if (deltaTotal > 0 && deltaTotal >= deltaIdle) {
                    diag.cpuUsagePercent = static_cast<float>((deltaTotal - deltaIdle) * 100.0 / static_cast<double>(deltaTotal));
                    diag.cpuUsagePercent = std::clamp(diag.cpuUsagePercent, 0.0f, 100.0f);
                }
                curIdle = curIdle2;
                curKernel = curKernel2;
                curUser = curUser2;
            }
        }
        s_prevIdleTime = curIdle;
        s_prevKernelTime = curKernel;
        s_prevUserTime = curUser;
    }

    // 2. Physical RAM Usage via GlobalMemoryStatusEx
    MEMORYSTATUSEX memStatus{};
    memStatus.dwLength = sizeof(memStatus);
    if (GlobalMemoryStatusEx(&memStatus)) {
        diag.ramTotalBytes = memStatus.ullTotalPhys;
        diag.ramUsedBytes = (memStatus.ullTotalPhys >= memStatus.ullAvailPhys)
            ? (memStatus.ullTotalPhys - memStatus.ullAvailPhys)
            : 0;
    }

    // 3. Primary Disk Space via GetDiskFreeSpaceExW
    ULARGE_INTEGER freeBytesAvail{}, totalBytes{}, totalFreeBytes{};
    if (GetDiskFreeSpaceExW(L"C:\\", &freeBytesAvail, &totalBytes, &totalFreeBytes)) {
        diag.diskTotalBytes = totalBytes.QuadPart;
        diag.diskUsedBytes = (totalBytes.QuadPart >= totalFreeBytes.QuadPart)
            ? (totalBytes.QuadPart - totalFreeBytes.QuadPart)
            : 0;
    }

    // 4. Top active processes sorted by memory usage
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(hSnap, &pe)) {
            std::vector<ProcessTelemetryItem> candidates;
            candidates.reserve(128);
            do {
                if (pe.th32ProcessID == 0) continue; // skip System Idle

                ProcessTelemetryItem item;
                item.pid = pe.th32ProcessID;

                // Convert wchar_t process name to UTF-8
                int reqSize = WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, nullptr, 0, nullptr, nullptr);
                if (reqSize > 1) {
                    std::string u8Name(reqSize - 1, '\0');
                    WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, u8Name.data(), reqSize, nullptr, nullptr);
                    item.name = std::move(u8Name);
                } else {
                    item.name = "Unknown";
                }

                // Query working set memory
                HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
                if (hProc) {
                    PROCESS_MEMORY_COUNTERS pmc{};
                    pmc.cb = sizeof(pmc);
                    if (K32GetProcessMemoryInfo(hProc, &pmc, sizeof(pmc))) {
                        item.workingSetBytes = pmc.WorkingSetSize;
                    }
                    CloseHandle(hProc);
                }
                candidates.push_back(std::move(item));
            } while (Process32NextW(hSnap, &pe));

            // Sort descending by memory usage
            std::sort(candidates.begin(), candidates.end(), [](const ProcessTelemetryItem& a, const ProcessTelemetryItem& b) {
                return a.workingSetBytes > b.workingSetBytes;
            });

            // Keep top 60
            size_t maxProcs = std::min<size_t>(candidates.size(), 60);
            diag.processes.assign(candidates.begin(), candidates.begin() + maxProcs);
        }
        CloseHandle(hSnap);
    }

    // 5. Extended Host Hardware Specs & Health Info
    static std::string s_cachedCpuModel;
    static std::string s_cachedGpuModel;
    static std::string s_cachedOsVersion;
    static uint32_t    s_cachedCpuCores = 0;
    static std::mutex  s_hwInfoMutex;

    {
        std::lock_guard<std::mutex> hwLock(s_hwInfoMutex);
        if (s_cachedCpuCores == 0) {
            // CPU brand string
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
            char cpuBrand[49] = {0};
#if defined(_MSC_VER)
            int regs[4] = {0};
            __cpuid(regs, static_cast<int>(0x80000000));
            if (static_cast<unsigned int>(regs[0]) >= 0x80000004) {
                __cpuid(reinterpret_cast<int*>(cpuBrand),      static_cast<int>(0x80000002));
                __cpuid(reinterpret_cast<int*>(cpuBrand + 16), static_cast<int>(0x80000003));
                __cpuid(reinterpret_cast<int*>(cpuBrand + 32), static_cast<int>(0x80000004));
                char* p = cpuBrand;
                while (*p == ' ') p++;
                s_cachedCpuModel = p;
            }
#elif defined(__GNUC__) || defined(__clang__)
            unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
            if (__get_cpuid(0x80000000, &eax, &ebx, &ecx, &edx) && eax >= 0x80000004) {
                __get_cpuid(0x80000002, (unsigned int*)(cpuBrand), (unsigned int*)(cpuBrand + 4), (unsigned int*)(cpuBrand + 8), (unsigned int*)(cpuBrand + 12));
                __get_cpuid(0x80000003, (unsigned int*)(cpuBrand + 16), (unsigned int*)(cpuBrand + 20), (unsigned int*)(cpuBrand + 24), (unsigned int*)(cpuBrand + 28));
                __get_cpuid(0x80000004, (unsigned int*)(cpuBrand + 32), (unsigned int*)(cpuBrand + 36), (unsigned int*)(cpuBrand + 40), (unsigned int*)(cpuBrand + 44));
                char* p = cpuBrand;
                while (*p == ' ') p++;
                s_cachedCpuModel = p;
            }
#endif
#endif
            if (s_cachedCpuModel.empty()) {
                s_cachedCpuModel = "Processor";
            }

            // CPU cores
            SYSTEM_INFO si{};
            GetSystemInfo(&si);
            s_cachedCpuCores = si.dwNumberOfProcessors > 0 ? si.dwNumberOfProcessors : 1;

            // GPU model via DXGI
            IDXGIFactory1* pFactory = nullptr;
            if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&pFactory)) && pFactory) {
                IDXGIAdapter1* pAdapter = nullptr;
                if (SUCCEEDED(pFactory->EnumAdapters1(0, &pAdapter)) && pAdapter) {
                    DXGI_ADAPTER_DESC1 desc{};
                    if (SUCCEEDED(pAdapter->GetDesc1(&desc))) {
                        int req = WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, nullptr, 0, nullptr, nullptr);
                        if (req > 1) {
                            std::string gpuStr(req - 1, '\0');
                            WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, gpuStr.data(), req, nullptr, nullptr);
                            s_cachedGpuModel = std::move(gpuStr);
                        }
                    }
                    pAdapter->Release();
                }
                pFactory->Release();
            }
            if (s_cachedGpuModel.empty()) {
                s_cachedGpuModel = "Primary Display Adapter";
            }

            // OS version via Registry
            HKEY hKey = nullptr;
            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
                wchar_t prodName[128] = {0};
                DWORD sz = sizeof(prodName) - sizeof(wchar_t);
                DWORD prodType = 0;
                if (RegQueryValueExW(hKey, L"ProductName", nullptr, &prodType, (LPBYTE)prodName, &sz) == ERROR_SUCCESS &&
                    (prodType == REG_SZ || prodType == REG_EXPAND_SZ)) {
                    prodName[(sizeof(prodName) / sizeof(wchar_t)) - 1] = L'\0';
                    wchar_t buildLab[64] = {0};
                    DWORD bsz = sizeof(buildLab) - sizeof(wchar_t);
                    DWORD buildType = 0;
                    if (RegQueryValueExW(hKey, L"CurrentBuild", nullptr, &buildType, (LPBYTE)buildLab, &bsz) == ERROR_SUCCESS &&
                        (buildType == REG_SZ || buildType == REG_EXPAND_SZ)) {
                        buildLab[(sizeof(buildLab) / sizeof(wchar_t)) - 1] = L'\0';
                    } else {
                        buildLab[0] = L'\0';
                    }
                    int req = WideCharToMultiByte(CP_UTF8, 0, prodName, -1, nullptr, 0, nullptr, nullptr);
                    if (req > 1) {
                        std::string osStr(req - 1, '\0');
                        WideCharToMultiByte(CP_UTF8, 0, prodName, -1, osStr.data(), req, nullptr, nullptr);
                        s_cachedOsVersion = std::move(osStr);
                    }
                    if (buildLab[0] != L'\0') {
                        int reqB = WideCharToMultiByte(CP_UTF8, 0, buildLab, -1, nullptr, 0, nullptr, nullptr);
                        if (reqB > 1) {
                            std::string bStr(reqB - 1, '\0');
                            WideCharToMultiByte(CP_UTF8, 0, buildLab, -1, bStr.data(), reqB, nullptr, nullptr);
                            s_cachedOsVersion += " (Build " + bStr + ")";
                        }
                    }
                }
                RegCloseKey(hKey);
            }
            if (s_cachedOsVersion.empty()) {
                s_cachedOsVersion = "Windows Workstation";
            }
        }
        diag.cpuModel = s_cachedCpuModel;
        diag.gpuModel = s_cachedGpuModel;
        diag.osVersion = s_cachedOsVersion;
        diag.cpuCores = s_cachedCpuCores;
    }

    diag.uptimeSeconds = GetTickCount64() / 1000;
#elif defined(__APPLE__)
    sampleMacDiagnostics(diag);
#else
    sampleLinuxDiagnostics(diag);
#endif

    return diag;
}

bool NetworkEngine::executeProcessKill(uint32_t pid, uint8_t callerPermissions) {
    if ((callerPermissions & PERM_INPUT) == 0) {
        return false;
    }
    if (pid <= 1 || pid == 4 || pid > static_cast<uint32_t>(INT32_MAX)) {
        return false;
    }
#if defined(_WIN32)
    const uint32_t selfPid = GetCurrentProcessId();
#else
    const uint32_t selfPid = static_cast<uint32_t>(getpid());
#endif
    if (pid == selfPid) {
        return false;
    }

#if defined(_WIN32)
    HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (!hProc) {
        return false;
    }
    BOOL success = TerminateProcess(hProc, 1);
    CloseHandle(hProc);
    return success != FALSE;
#else
    const pid_t targetPid = static_cast<pid_t>(pid);
    if (targetPid <= 1) {
        return false;
    }
    return kill(targetPid, SIGKILL) == 0;
#endif
}

void NetworkEngine::setDiagnosticsActive(bool active) {
    viewerDiagnosticsActive_.store(active);
    ByteWriter w;
    w.writeU8(active ? 1 : 0);
    sendViewerEncryptedPacket(PacketType::DIAGNOSTICS_REQ, 0, w.buffer().data(), w.buffer().size());
}

void NetworkEngine::sendProcessKill(uint32_t pid) {
    ByteWriter w;
    w.writeU32(pid);
    sendViewerEncryptedPacket(PacketType::PROCESS_KILL, 0, w.buffer().data(), w.buffer().size());
}

SystemDiagnosticsPayload NetworkEngine::latestDiagnostics() const {
    std::lock_guard<std::mutex> lk(diagnosticsMutex_);
    return latestDiagnostics_;
}

bool NetworkEngine::executeProcessLaunch(const std::string& commandLine, const std::string& workingDir,
                                        uint8_t callerPermissions, uint32_t& outPid, std::string& outError) {
    outPid = 0;
    outError.clear();
    if ((callerPermissions & PERM_INPUT) == 0) {
        outError = "Input permission denied";
        return false;
    }
    if (commandLine.empty()) {
        outError = "Empty command line";
        return false;
    }

#if defined(_WIN32)
    std::wstring wCmd = utf8ToWide(commandLine);
    std::wstring wDir = utf8ToWide(workingDir);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    std::vector<wchar_t> cmdBuf(wCmd.begin(), wCmd.end());
    cmdBuf.push_back(L'\0');

    const wchar_t* pDir = wDir.empty() ? nullptr : wDir.c_str();

    BOOL ok = CreateProcessW(
        nullptr,
        cmdBuf.data(),
        nullptr,
        nullptr,
        FALSE,
        CREATE_NEW_CONSOLE,
        nullptr,
        pDir,
        &si,
        &pi
    );

    if (!ok) {
        DWORD err = GetLastError();
        outError = "CreateProcess error: " + std::to_string(err);
        return false;
    }

    outPid = pi.dwProcessId;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
#else
    (void)workingDir;
    outError = "Not supported on non-Windows host";
    return false;
#endif
}

void NetworkEngine::sendProcessLaunch(const std::string& commandLine, const std::string& workingDir) {
    ProcessLaunchReqPayload req;
    req.launchId = static_cast<uint32_t>(GetTickCount64());
    req.commandLine = commandLine;
    req.workingDir = workingDir;
    std::vector<uint8_t> buf;
    serializeProcessLaunchReq(req, buf);
    sendViewerEncryptedPacket(PacketType::PROCESS_LAUNCH_REQ, 0, buf.data(), buf.size());
}

ProcessLaunchRespPayload NetworkEngine::latestProcessLaunchResp() const {
    std::lock_guard<std::mutex> lk(processLaunchMutex_);
    return latestProcessLaunchResp_;
}

bool NetworkEngine::hasNewProcessLaunchResp() {
    std::lock_guard<std::mutex> lk(processLaunchMutex_);
    bool val = hasNewProcessLaunchResp_;
    hasNewProcessLaunchResp_ = false;
    return val;
}

void NetworkEngine::requestRemoteFileList(const std::string& path) {
    FileBrowserListReqPayload req;
    req.requestId = static_cast<uint32_t>(GetTickCount64());
    req.path = path;
    std::vector<uint8_t> buf;
    serializeFileBrowserListReq(req, buf);
    sendViewerEncryptedPacket(PacketType::FILE_BROWSER_LIST_REQ, 0, buf.data(), buf.size());
}

void NetworkEngine::sendRemoteFileAction(uint8_t actionType, const std::string& targetPath, const std::string& newOrDestName) {
    FileBrowserActionReqPayload req;
    req.actionId = static_cast<uint32_t>(GetTickCount64());
    req.actionType = actionType;
    req.targetPath = targetPath;
    req.newOrDestName = newOrDestName;
    std::vector<uint8_t> buf;
    serializeFileBrowserActionReq(req, buf);
    sendViewerEncryptedPacket(PacketType::FILE_BROWSER_ACTION_REQ, 0, buf.data(), buf.size());
}

void NetworkEngine::sendRemoteFileDownload(const std::string& remoteFilePath, const std::string& destFileName) {
    FileBrowserDownloadReqPayload req;
    req.requestId = static_cast<uint32_t>(GetTickCount64());
    req.remoteFilePath = remoteFilePath;
    req.destFileName = destFileName;
    std::vector<uint8_t> buf;
    serializeFileBrowserDownloadReq(req, buf);
    sendViewerEncryptedPacket(PacketType::FILE_BROWSER_DOWNLOAD_REQ, 0, buf.data(), buf.size());
}

FileBrowserListRespPayload NetworkEngine::latestRemoteFileList() const {
    std::lock_guard<std::mutex> lk(fileBrowserMutex_);
    return latestRemoteFileList_;
}

bool NetworkEngine::hasNewRemoteFileList() {
    std::lock_guard<std::mutex> lk(fileBrowserMutex_);
    bool val = hasNewRemoteFileList_;
    hasNewRemoteFileList_ = false;
    return val;
}

FileBrowserActionRespPayload NetworkEngine::latestRemoteFileAction() const {
    std::lock_guard<std::mutex> lk(fileBrowserMutex_);
    return latestRemoteFileAction_;
}

bool NetworkEngine::hasNewRemoteFileAction() {
    std::lock_guard<std::mutex> lk(fileBrowserMutex_);
    bool val = hasNewRemoteFileAction_;
    hasNewRemoteFileAction_ = false;
    return val;
}

// ---------------- Virtual Display Fit & Dynamic Resolution Matching (Feature 5) ----------------

bool NetworkEngine::requestHostResolution(uint32_t width, uint32_t height, uint8_t mode) {
    ResolutionChangePayload payload{};
    payload.targetWidth = width;
    payload.targetHeight = height;
    payload.mode = mode;
    return sendViewerEncryptedPacket(PacketType::RESOLUTION_CHANGE_REQ, 0, &payload, sizeof(payload));
}

bool NetworkEngine::restoreHostResolution() {
    ResolutionChangePayload payload{};
    payload.targetWidth = 0;
    payload.targetHeight = 0;
    payload.mode = 0;
    return sendViewerEncryptedPacket(PacketType::RESOLUTION_CHANGE_REQ, 0, &payload, sizeof(payload));
}

bool NetworkEngine::isHostResolutionChanged() const {
    return displayManager_.isResolutionChanged();
}

void NetworkEngine::handleIncomingResolutionChangeReq(const uint8_t* payload, size_t len, uint8_t callerPermissions) {
    if ((callerPermissions & PERM_INPUT) == 0) {
        return;
    }
    if (!payload || len < sizeof(ResolutionChangePayload)) {
        return;
    }
    ResolutionChangePayload req{};
    std::memcpy(&req, payload, sizeof(req));
    if (req.mode == 0 || (req.targetWidth == 0 && req.targetHeight == 0)) {
        displayManager_.restoreResolution();
    } else if (req.mode == 2) {
        auto modes = DisplayResolutionManager::enumerateDisplayModes();
        auto best = DisplayResolutionManager::findBestResolutionMatch(req.targetWidth, req.targetHeight, modes);
        if (best.width > 0 && best.height > 0) {
            displayManager_.changeResolution(best.width, best.height);
        } else {
            displayManager_.changeResolution(req.targetWidth, req.targetHeight);
        }
    } else {
        displayManager_.changeResolution(req.targetWidth, req.targetHeight);
    }
}

} // namespace cppdesk
