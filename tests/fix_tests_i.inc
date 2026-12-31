// Regression tests for file transfer and clipboard fixes. Only this fix worker edits this file.

#if !defined(_WIN32)
#include <csignal>
#include <sys/resource.h>
#endif

namespace {

bool fixIWait(const std::function<bool()>& pred, int ms) {
    const auto t0 = std::chrono::steady_clock::now();
    while (!pred()) {
        if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(ms)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

// Packets on their way to one manager, delivered in order when the test says so.
struct FixIWire {
    std::deque<std::pair<PacketType, std::vector<uint8_t>>> packets;
    FileTransferManager::SendPacketFn sender() {
        return [this](PacketType t, const std::vector<uint8_t>& p) { packets.emplace_back(t, p); return true; };
    }
    void deliver(FileTransferManager& to, FixIWire& replies, SessionTarget session) {
        while (!packets.empty()) {
            auto [type, p] = std::move(packets.front());
            packets.pop_front();
            ByteReader r(p);
            const uint32_t id = r.readU32();
            if (type == PacketType::FILE_OFFER) {
                const uint64_t size = r.readU64();
                to.handleFileOffer(id, size, r.readString(), {}, replies.sender(), session);
            } else if (type == PacketType::FILE_CHUNK) {
                const uint64_t offset = r.readU64();
                const uint32_t len = r.readU32();
                to.handleFileChunk(id, offset, r.currentPtr(), len, replies.sender(), session);
            } else if (type == PacketType::FILE_COMPLETE) {
                to.handleFileComplete(id, r.readString(), replies.sender(), session);
            } else if (type == PacketType::FILE_CANCEL) {
                to.handleFileCancel(id, r.hasRemaining(1) && r.readU8() == 1, session);
            }
        }
    }
};

int fixICount(const FileTransferManager& m, TransferStatus st, bool outgoing) {
    int n = 0;
    for (const auto& i : m.snapshotTransfers()) n += i.status == st && i.isOutgoing == outgoing;
    return n;
}

TransferStatus fixIStatus(const FileTransferManager& m, uint32_t id, bool outgoing) {
    for (const auto& i : m.snapshotTransfers()) if (i.transferId == id && i.isOutgoing == outgoing) return i.status;
    return TransferStatus::InProgress;
}

void fixIMakeFile(const std::filesystem::path& p, uintmax_t size) {
    std::ofstream(p, std::ios::binary) << "x";
    std::error_code ec;
    std::filesystem::resize_file(p, size, ec);
}

// A TCP hop between two engines that can be slowed down or cut, like a real link.
class FixILink {
public:
    // rcvBuf: a slow link holds little on the way; loopback by itself would take a megabyte at once
    explicit FixILink(uint16_t target, int rcvBuf = 0) : target_(target), rcvBuf_(rcvBuf) {
        listener_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        limitBuffer(listener_);
        sockaddr_in a = loopback(0);
        ::bind(listener_, reinterpret_cast<sockaddr*>(&a), sizeof(a));
        ::listen(listener_, 4);
        socklen_t len = sizeof(a);
        ::getsockname(listener_, reinterpret_cast<sockaddr*>(&a), &len);
        port_ = ntohs(a.sin_port);
        acceptor_ = std::thread([this] {
            for (;;) {
                const socket_t in = ::accept(listener_, nullptr, nullptr);
                if (in == INVALID_SOCKET_VAL || stop_.load()) { socket_close(in); return; }
                const socket_t out = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                sockaddr_in t = loopback(target_);
                limitBuffer(out);
                limitBuffer(in);
                if (::connect(out, reinterpret_cast<sockaddr*>(&t), sizeof(t)) != 0) { socket_close(in); socket_close(out); continue; }
                std::lock_guard<std::mutex> lk(m_);
                sockets_.push_back(in);
                sockets_.push_back(out);
                pumps_.emplace_back([this, in, out] { pump(in, out); });
                pumps_.emplace_back([this, in, out] { pump(out, in); });
            }
        });
    }
    ~FixILink() {
        stop_.store(true);
        const socket_t wake = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a = loopback(port_);
        ::connect(wake, reinterpret_cast<sockaddr*>(&a), sizeof(a));
        acceptor_.join();
        socket_close(wake);
        cut();
        for (auto& t : pumps_) t.join();
        for (socket_t s : sockets_) closesocket(s);
        socket_close(listener_);
    }
    void cut() {
        std::lock_guard<std::mutex> lk(m_);
        for (socket_t s : sockets_) socket_shutdown(s);
    }
    std::string address() const { return "127.0.0.1:" + std::to_string(port_); }
    std::atomic<int> msPer64K{0};

private:
    void limitBuffer(socket_t s) const {
        if (rcvBuf_) setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvBuf_), sizeof(rcvBuf_));
    }
    static sockaddr_in loopback(uint16_t port) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(port);
        return a;
    }
    void pump(socket_t from, socket_t to) {
        std::vector<char> buf(64 * 1024);
        for (;;) {
            const int n = static_cast<int>(::recv(from, buf.data(), static_cast<int>(buf.size()), 0));
            if (n <= 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(msPer64K.load() * n / (64 * 1024)));
            for (int sent = 0; sent < n;) {
                const int k = static_cast<int>(::send(to, buf.data() + sent, n - sent, 0));
                if (k <= 0) { sent = -1; break; }
                sent += k;
            }
        }
        socket_shutdown(from);
        socket_shutdown(to);
    }
    uint16_t target_, port_ = 0;
    int rcvBuf_;
    socket_t listener_ = INVALID_SOCKET_VAL;
    std::atomic<bool> stop_{false};
    std::mutex m_;
    std::vector<socket_t> sockets_;
    std::vector<std::thread> pumps_;
    std::thread acceptor_;
};

#if defined(_WIN32)
bool fixICopyFile(const std::wstring& path) {
    const size_t bytes = sizeof(DROPFILES) + (path.size() + 2) * sizeof(wchar_t);
    for (int attempt = 0; attempt < 100; ++attempt) {
        const OpenedClipboard clipboard;
        if (!clipboard) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }
        HGLOBAL mem = GlobalAlloc(GHND, bytes);
        auto* drop = static_cast<DROPFILES*>(GlobalLock(mem));
        drop->pFiles = sizeof(DROPFILES);
        drop->fWide = TRUE;
        std::memcpy(drop + 1, path.data(), path.size() * sizeof(wchar_t));
        GlobalUnlock(mem);
        EmptyClipboard();
        return SetClipboardData(CF_HDROP, mem) != nullptr;
    }
    return false;
}
#endif

// app 3: every file of a large drop arrives; a file that is not taken shows as failed on the sender
void testFixesI_ManyFilesAndRefusals(const std::filesystem::path& base) {
    namespace fs = std::filesystem;
    constexpr int kFiles = 600;   // more than one process may hold open on Windows
    fs::create_directories(base / "many");
    fs::create_directories(base / "many_in");
    for (int i = 0; i < kFiles; ++i) std::ofstream(base / "many" / ("f" + std::to_string(i) + ".txt")) << "file " << i;

    FileTransferManager sender, receiver;
    receiver.setReceiveDirectory((base / "many_in").string());
    FixIWire toReceiver, toSender;
    const int queued = sender.startOutgoingPath((base / "many").string(), toReceiver.sender(),
                                                FileOfferTarget::DefaultDownloads, 0.0f, 0.0f, SessionTarget::Viewer);
    TEST_ASSERT(queued == kFiles);
    for (int i = 0; i < 5000 && sender.hasActiveTransfers(); ++i) {
        toReceiver.deliver(receiver, toSender, SessionTarget::Host);
        toSender.deliver(sender, toReceiver, SessionTarget::Viewer);
        sender.pumpOutgoingChunks(toReceiver.sender(), 4, SessionTarget::Viewer);
    }
    toReceiver.deliver(receiver, toSender, SessionTarget::Host);
    toSender.deliver(sender, toReceiver, SessionTarget::Viewer);
    int arrived = 0;
    for (int i = 0; i < kFiles; ++i) {
        std::ifstream in(base / "many_in" / ("f" + std::to_string(i) + ".txt"));
        std::string word;
        int n = -1;
        if (in >> word >> n && n == i) ++arrived;
    }
    TEST_ASSERT(arrived == kFiles);
    TEST_ASSERT(fixICount(sender, TransferStatus::Failed, true) == 0 && fixICount(receiver, TransferStatus::Failed, false) == 0);

    // Refused: the receiver's 10 slots are taken. The whole file is on its way before the refusal comes back.
    for (uint32_t i = 1; i <= 10; ++i) receiver.handleFileOffer(i, 100, "slot" + std::to_string(i), {}, nullptr, SessionTarget::Host);
    const uint32_t id = sender.startOutgoingFile((base / "many" / "f1.txt").string(), toReceiver.sender(),
                                                 FileOfferTarget::DefaultDownloads, 0.0f, 0.0f, SessionTarget::Viewer);
    sender.pumpOutgoingChunks(toReceiver.sender(), 4, SessionTarget::Viewer);
    toReceiver.deliver(receiver, toSender, SessionTarget::Host);
    toSender.deliver(sender, toReceiver, SessionTarget::Viewer);
    TEST_ASSERT(id != 0 && fixIStatus(sender, id, true) == TransferStatus::Failed);

    // A v1.0 receiver's plain cancel (id only) still ends the transfer, and still reads as cancelled
    const uint32_t id2 = sender.startOutgoingFile((base / "many" / "f2.txt").string(), toReceiver.sender(),
                                                  FileOfferTarget::DefaultDownloads, 0.0f, 0.0f, SessionTarget::Viewer);
    sender.handleFileCancel(id2, false, SessionTarget::Viewer);
    TEST_ASSERT(fixIStatus(sender, id2, true) == TransferStatus::Cancelled && !sender.hasActiveTransfers());
}

// app 4: both directions at once; cancelling the upload leaves the download alone, also against a v1.0 host
void testFixesI_CancelOneDirection(const std::filesystem::path& base, bool oldHost) {
    namespace fs = std::filesystem;
    const fs::path in = base / (oldHost ? "cancel_old" : "cancel_new");
    fs::create_directories(in / "v");
    fs::create_directories(in / "h");
    fixIMakeFile(in / "up.bin", 900000);
    fixIMakeFile(in / "down.bin", 900000);
    FileTransferManager viewer, host;
    viewer.setReceiveDirectory((in / "v").string());
    host.setReceiveDirectory((in / "h").string());
    const SessionTarget hostSide = oldHost ? SessionTarget::Auto : SessionTarget::Host;   // Auto numbers from 1, as v1.0 does
    FixIWire toHost, toViewer;
    const uint32_t up = viewer.startOutgoingFile((in / "up.bin").string(), toHost.sender(),
                                                 FileOfferTarget::DefaultDownloads, 0.0f, 0.0f, SessionTarget::Viewer);
    const uint32_t down = host.startOutgoingFile((in / "down.bin").string(), toViewer.sender(),
                                                 FileOfferTarget::DefaultDownloads, 0.0f, 0.0f, hostSide);
    auto turn = [&] {
        viewer.pumpOutgoingChunks(toHost.sender(), 4, SessionTarget::Viewer);
        host.pumpOutgoingChunks(toViewer.sender(), 4, hostSide);
        toHost.deliver(host, toViewer, hostSide);
        toViewer.deliver(viewer, toHost, SessionTarget::Viewer);
    };
    turn();
    TEST_ASSERT(viewer.cancelTransfer(up, toHost.sender(), SessionTarget::Viewer));
    for (int i = 0; i < 20; ++i) turn();
    TEST_ASSERT(fs::exists(in / "v" / "down.bin") && !fs::exists(in / "h" / "up.bin"));
    TEST_ASSERT(fixIStatus(host, down, true) == TransferStatus::Completed);
    TEST_ASSERT(fixIStatus(viewer, up, true) == TransferStatus::Cancelled);
    TEST_ASSERT(!viewer.hasActiveTransfers() && !host.hasActiveTransfers());
}

// net 9: a file goes out on its own session only, and only that session's end aborts it
void testFixesI_TransferBelongsToSession(const std::filesystem::path& base) {
    fixIMakeFile(base / "for_c.bin", 300000);
    FileTransferManager mgr;
    FixIWire toC, toA;
    const uint32_t id = mgr.startOutgoingFile((base / "for_c.bin").string(), toC.sender(),
                                              FileOfferTarget::DefaultDownloads, 0.0f, 0.0f, SessionTarget::Viewer);
    mgr.pumpOutgoingChunks(toA.sender(), 4, SessionTarget::Host);
    TEST_ASSERT(toA.packets.empty());
    TEST_ASSERT(!mgr.cancelTransfer(id, toA.sender(), SessionTarget::Host));
    mgr.handleFileCancel(id, false, SessionTarget::Host);   // A must not be able to stop C's file either
    mgr.abortActiveTransfers(SessionTarget::Host);
    TEST_ASSERT(fixIStatus(mgr, id, true) == TransferStatus::InProgress);
    for (int i = 0; i < 5; ++i) mgr.pumpOutgoingChunks(toC.sender(), 4, SessionTarget::Viewer);
    TEST_ASSERT(fixIStatus(mgr, id, true) == TransferStatus::Completed && toA.packets.empty());
}

std::string fixIRead(const std::filesystem::path& p) {
    std::ifstream is(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
}

// rv2 2: the last bytes of a file never reach the disk; it must not be shown as verified
void testFixesI_LastWriteFails(const std::filesystem::path& base) {
    namespace fs = std::filesystem;
    fs::create_directories(base / "full");
    FileTransferManager mgr;
    mgr.setReceiveDirectory((base / "full").string());
    FixIWire toSender;
    const std::vector<uint8_t> data(1024 * 1024 + 500, 'd');
    const auto sha = CryptoUtils::sha256(data.data(), data.size());
    std::string hex;
    for (uint8_t b : sha) { char two[3]; std::snprintf(two, sizeof(two), "%02x", b); hex += two; }
    mgr.handleFileOffer(5, data.size(), "disk.bin", {}, toSender.sender(), SessionTarget::Host);
    mgr.handleFileChunk(5, 0, data.data(), 1024 * 1024, toSender.sender(), SessionTarget::Host);
#if defined(_WIN32)
    HANDLE h = CreateFileW((base / "full" / "disk.bin.part").c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    TEST_ASSERT(h != INVALID_HANDLE_VALUE && LockFile(h, 0, 0, MAXDWORD, 0));   // stands in for a full disk
#else
    rlimit before{};
    getrlimit(RLIMIT_FSIZE, &before);
    const auto oldHandler = std::signal(SIGXFSZ, SIG_IGN);
    const rlimit small{ 1024 * 1024, before.rlim_max };
    setrlimit(RLIMIT_FSIZE, &small);
#endif
    mgr.handleFileChunk(5, 1024 * 1024, data.data() + 1024 * 1024, 500, toSender.sender(), SessionTarget::Host);
    TEST_ASSERT(toSender.packets.empty());   // still in the stream's buffer (under 1 KB in every libstdc++), so nothing has failed yet
    mgr.handleFileComplete(5, hex, toSender.sender(), SessionTarget::Host);
#if defined(_WIN32)
    CloseHandle(h);
#else
    setrlimit(RLIMIT_FSIZE, &before);
    std::signal(SIGXFSZ, oldHandler);
#endif
    TEST_ASSERT(fixIStatus(mgr, 5, false) == TransferStatus::Failed);
    TEST_ASSERT(toSender.packets.size() == 1 && toSender.packets[0].first == PacketType::FILE_CANCEL);
    TEST_ASSERT(fs::is_empty(base / "full"));
}

// rv2 7: the user saves a file under the same name while one is arriving
void testFixesI_NameTakenMeanwhile(const std::filesystem::path& base) {
    namespace fs = std::filesystem;
    fs::create_directories(base / "taken");
    fs::create_directories(base / "taken_src");
    std::ofstream(base / "taken_src" / "report.txt") << "received";
    FileTransferManager sender, receiver;
    receiver.setReceiveDirectory((base / "taken").string());
    FixIWire toReceiver, toSender;
    sender.startOutgoingFile((base / "taken_src" / "report.txt").string(), toReceiver.sender(),
                             FileOfferTarget::DefaultDownloads, 0.0f, 0.0f, SessionTarget::Viewer);
    toReceiver.deliver(receiver, toSender, SessionTarget::Host);
    std::ofstream(base / "taken" / "report.txt") << "the user's own";
    for (int i = 0; i < 5; ++i) sender.pumpOutgoingChunks(toReceiver.sender(), 4, SessionTarget::Viewer);
    toReceiver.deliver(receiver, toSender, SessionTarget::Host);
    TEST_ASSERT(fixIRead(base / "taken" / "report.txt") == "the user's own");
    TEST_ASSERT(fixIRead(base / "taken" / "report (1).txt") == "received");
    const auto items = receiver.snapshotTransfers();
    TEST_ASSERT(items.size() == 1 && items[0].status == TransferStatus::Completed && items[0].fileName == "report (1).txt");
    TEST_ASSERT(items.size() == 1 && fs::path(items[0].savedPath).filename() == "report (1).txt");
    TEST_ASSERT(!fs::exists(base / "taken" / "report.txt.part") && toSender.packets.empty());
}

// rv2 5 and 9: this PC views one desk and is viewed by another; copied files belong to one of the two
void testFixesI_ClipboardBelongsToSession(const std::filesystem::path& base) {
    const std::vector<VirtualFileEntry> files = { { 0, L"theirs.bin", 4, 0x80 } };
    {
        IdentityManager id(4924);
        id.setConfigPathForTest(base / "two.ini");
        id.loadOrCreate();
        NetworkEngine net(id);
        auto& clip = net.clipboardFileTransferManager();
        auto send = [](PacketType, const std::vector<uint8_t>&) { return true; };
        clip.handleRemoteFileList(61, files, send, SessionTarget::Viewer);
        net.disconnectHostClient();
        TEST_ASSERT(clip.activeTransferId() == 61);
        net.disconnectViewer();
        TEST_ASSERT(clip.activeTransferId() == 0);
        clip.handleRemoteFileList(62, files, send, SessionTarget::Host);
        net.disconnectViewer();
        TEST_ASSERT(clip.activeTransferId() == 62);
        net.disconnectHostClient();
        TEST_ASSERT(clip.activeTransferId() == 0);
    }
    {   // the other peer uses the same number: neither its data nor its cancel counts
        ClipboardFileTransferManager mgr;
        mgr.handleRemoteFileList(1002, files, [&mgr](PacketType t, const std::vector<uint8_t>&) {
            if (t != PacketType::CLIPBOARD_FILE_REQUEST) return true;
            for (const auto& [text, session] : { std::pair{ "evil", SessionTarget::Host }, std::pair{ "good", SessionTarget::Viewer } }) {
                const auto sha = CryptoUtils::sha256(text, 4);
                mgr.handleFileChunk(1002, 0, 0, reinterpret_cast<const uint8_t*>(text), 4, sha.data(), session);
            }
            return true;
        }, SessionTarget::Viewer);
        mgr.handleFileCancel(1002, 1, SessionTarget::Host);
        std::vector<uint8_t> out;
        TEST_ASSERT(mgr.fetchChunk(0, 0, 4, out) && std::string(out.begin(), out.end()) == "good");
        mgr.handleFileCancel(1002, 1, SessionTarget::Viewer);
        TEST_ASSERT(!mgr.fetchChunk(0, 0, 4, out));
    }
#if defined(_WIN32)
    {   // files offered to one peer are not handed to the other
        fixIMakeFile(base / "offered.txt", 5);
        ClipboardFileTransferManager mgr;
        FixIWire toViewed, toOther;
        TEST_ASSERT(fixICopyFile((base / "offered.txt").wstring()));
        for (int i = 0; i < 50 && toViewed.packets.empty(); ++i) {
            mgr.pollLocalClipboardFiles(toViewed.sender(), SessionTarget::Viewer);
            if (toViewed.packets.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        uint32_t tid = 0;
        std::vector<VirtualFileEntry> offered;
        TEST_ASSERT(toViewed.packets.size() == 1 &&
                    deserializeClipboardFileList(toViewed.packets[0].second.data(), toViewed.packets[0].second.size(), tid, offered));
        mgr.handleFileRequest(tid, 0, 0, 5, toOther.sender(), SessionTarget::Host);
        TEST_ASSERT(toOther.packets.empty());
        mgr.handleFileRequest(tid, 0, 0, 5, toViewed.sender(), SessionTarget::Viewer);
        TEST_ASSERT(toViewed.packets.size() == 2);
        ClipboardManager::setClipboardUtf8("");
    }
#endif
}

void testFixesI_Sessions(const std::filesystem::path& base) {
    namespace fs = std::filesystem;
    fs::create_directories(base / "h_in");
    fs::create_directories(base / "v_in");
    IdentityManager hostId(4921), viewerId(4922);
    hostId.setConfigPathForTest(base / "host.ini");
    viewerId.setConfigPathForTest(base / "viewer.ini");
    TEST_ASSERT(hostId.loadOrCreate() && viewerId.loadOrCreate());
    hostId.setUnattendedEnabled(true);
    hostId.setUnattendedPassword("FixI#2026pass");
    NetworkEngine hostNet(hostId), viewerNet(viewerId);
    hostNet.fileTransferManager().setReceiveDirectory((base / "h_in").string());
    viewerNet.fileTransferManager().setReceiveDirectory((base / "v_in").string());
    hostNet.setHostSendTimeoutForTest(2500);
    TEST_ASSERT(hostNet.start() && viewerNet.start());
    FixILink link(hostId.listenPort());
    auto connected = [&] {
        return viewerNet.viewerStats().state == ViewerConnectionState::Connected && hostNet.hostSessionStatus().active;
    };
    TEST_ASSERT(viewerNet.connectToRemote(link.address(), "FixI#2026pass"));
    TEST_ASSERT(fixIWait(connected, 15000));

    // net 3: 40 MB to the viewer over a link of about 1.6 MB/s. The session outlives the backlog.
    {
        fixIMakeFile(base / "big.bin", 40u * 1024 * 1024);
        link.msPer64K = 40;
        const uint32_t id = hostNet.sendFile((base / "big.bin").string(), FileOfferTarget::DefaultDownloads, 0.0f, 0.0f, SessionTarget::Host);
        TEST_ASSERT(id != 0);
        const bool dropped = fixIWait([&] { return !hostNet.hostSessionStatus().active; }, 4000);   // longer than the send timeout
        TEST_ASSERT(!dropped);
        link.msPer64K = 0;
        TEST_ASSERT(fixIWait([&] { return fs::exists(base / "v_in" / "big.bin"); }, 60000));
        TEST_ASSERT(fixIWait(connected, 15000));
    }

    // app 3: a host that does not allow file transfer says so
    {
        fixIMakeFile(base / "denied.bin", 1000);
        hostNet.updateHostSessionPermissions(PERM_ALL & ~PERM_FILE_TRANSFER);
        const uint32_t id = viewerNet.sendFile((base / "denied.bin").string());
        TEST_ASSERT(fixIWait([&] { return fixIStatus(viewerNet.fileTransferManager(), id, true) == TransferStatus::Failed; }, 5000));
        hostNet.updateHostSessionPermissions(PERM_ALL);
    }

    // rv2 8: the permission goes away while a file is arriving
    {
        link.msPer64K = 40;
        const uint32_t id = viewerNet.sendFile((base / "big.bin").string());
        auto& arriving = hostNet.fileTransferManager();
        TEST_ASSERT(fixIWait([&] { return fs::exists(base / "h_in" / "big.bin.part") && arriving.hasActiveTransfers(); }, 5000));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        hostNet.updateHostSessionPermissions(PERM_ALL & ~PERM_FILE_TRANSFER);
        TEST_ASSERT(fixIWait([&] { return !arriving.hasActiveTransfers() && !fs::exists(base / "h_in" / "big.bin.part"); }, 3000));
        link.msPer64K = 0;
        TEST_ASSERT(fixIWait([&] { return fixIStatus(viewerNet.fileTransferManager(), id, true) == TransferStatus::Failed; }, 15000));
        // One accepted at the very moment the permission went away: the end of that file finds and refuses it
        TEST_ASSERT(!arriving.hasActiveTransfers());
        arriving.handleFileOffer(9001, 1000, "late.bin", {}, [](PacketType, const std::vector<uint8_t>&) { return true; }, SessionTarget::Host);
        TEST_ASSERT(arriving.hasActiveTransfers());
        ByteWriter complete;
        complete.writeU32(9001);
        complete.writeString("");
        TEST_ASSERT(viewerNet.sendViewerPacketForTest(PacketType::FILE_COMPLETE, complete.takeBuffer()));
        TEST_ASSERT(fixIWait([&] { return !arriving.hasActiveTransfers(); }, 5000));
        hostNet.updateHostSessionPermissions(PERM_ALL);
        TEST_ASSERT(fixIWait(connected, 5000));
    }

    // net 8: the link breaks in the middle of an upload and the viewer reconnects by itself
    {
        link.msPer64K = 40;
        fixIMakeFile(base / "next.bin", 3000000);
        const uint32_t id = viewerNet.sendFile((base / "big.bin").string());
        const uint32_t next = viewerNet.sendFile((base / "next.bin").string());   // offered, waiting behind the first
        TEST_ASSERT(id != 0 && next != 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        link.cut();
        link.msPer64K = 0;
        TEST_ASSERT(fixIWait([&] { return viewerNet.viewerStats().state == ViewerConnectionState::Reconnecting; }, 5000));
        TEST_ASSERT(fixIWait(connected, 20000));
        auto& files = viewerNet.fileTransferManager();
        TEST_ASSERT(fixIWait([&] { return !files.hasActiveTransfers(); }, 30000));
        TEST_ASSERT(!fs::exists(base / "h_in" / "big.bin") && !fs::exists(base / "h_in" / "next.bin"));
        TEST_ASSERT(fixIStatus(files, id, true) != TransferStatus::Completed);
        // "Interrupted", or a send error when the break shows while its offer goes out
        const TransferStatus ended = fixIStatus(files, next, true);
        TEST_ASSERT(ended == TransferStatus::Cancelled || ended == TransferStatus::Failed);
    }

    // app 1: the files a viewer offered are gone from the host once that viewer is
    {
        std::vector<uint8_t> list;
        serializeClipboardFileList(77, { { 0, L"offered.bin", 4096, 0x80 } }, list);
        TEST_ASSERT(viewerNet.sendViewerPacketForTest(PacketType::CLIPBOARD_FILE_LIST, list));
        auto& clip = hostNet.clipboardFileTransferManager();
        TEST_ASSERT(fixIWait([&] { return clip.activeTransferId() == 77; }, 5000));
        viewerNet.disconnectViewer();
        TEST_ASSERT(fixIWait([&] { return hostNet.hostSessionSlotFreeForTest() && clip.activeTransferId() == 0; }, 8000));
        if (clip.activeTransferId() == 0) {   // else the paste below would run on the ended session's stack
            std::vector<uint8_t> out;
            TEST_ASSERT(!clip.fetchChunk(0, 0, 4096, out));
        }
    }
    viewerNet.stop();
    hostNet.stop();
}

// A paste asks for the next pieces before it needs them, and takes only what it asked for
void testFixesI_PasteAsksAhead() {
    const uint32_t piece = 64 * 1024, size = 40 * piece + 1234;
    std::vector<uint8_t> file(size);
    for (size_t i = 0; i < file.size(); ++i) file[i] = static_cast<uint8_t>(i * 31 + i / 251);
    const std::vector<VirtualFileEntry> files = { { 0, L"big.bin", size, 0x80 }, { 1, L"other.bin", size, 0x80 } };

    ClipboardFileTransferManager mgr;
    std::mutex m;
    std::condition_variable cv;
    std::deque<ClipboardFileRequestHeader> wanted;
    bool stop = false, wrongRequest = false;
    size_t most = 0, asked = 0;
    enum class Peer { Honest, BadHash, TooLong, Unasked, Short } peer = Peer::Honest;
    auto answer = [&](const ClipboardFileRequestHeader& r, Peer how) {
        const auto from = file.begin() + static_cast<std::ptrdiff_t>(r.offset);
        std::vector<uint8_t> data(from, from + static_cast<std::ptrdiff_t>(std::min<uint64_t>(r.length, size - r.offset)));
        if (how == Peer::Short) data.resize(100);
        if (how == Peer::TooLong) data.resize(r.length + 1);
        auto sha = CryptoUtils::sha256(data.data(), data.size());
        if (how == Peer::BadHash) sha[0] ^= 1;
        mgr.handleFileChunk(500, r.fileIndex, r.offset, data.data(), data.size(), sha.data());
    };
    std::thread other([&] {
        std::unique_lock<std::mutex> lock(m);
        for (;;) {
            cv.wait(lock, [&] { return stop || !wanted.empty(); });
            if (stop) return;
            lock.unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));   // the way there and back
            lock.lock();
            if (wanted.empty()) continue;
            const ClipboardFileRequestHeader r = wanted.front();
            wanted.pop_front();
            const Peer how = peer;
            lock.unlock();
            if (how == Peer::Unasked) {
                const std::vector<uint8_t> evil(r.length, 0xEE);
                const auto sha = CryptoUtils::sha256(evil.data(), evil.size());
                mgr.handleFileChunk(500, 1, r.offset, evil.data(), evil.size(), sha.data());              // another file
                mgr.handleFileChunk(500, 0, r.offset + 17 * piece, evil.data(), evil.size(), sha.data()); // beyond what may be asked for
                mgr.handleFileChunk(499, 0, r.offset, evil.data(), evil.size(), sha.data());              // another offer
                answer(r, Peer::Honest);
                mgr.handleFileChunk(500, 0, r.offset, evil.data(), evil.size(), sha.data());              // a second answer
            } else {
                answer(r, how);
            }
            lock.lock();
        }
    });
    auto send = [&](PacketType t, const std::vector<uint8_t>& p) {
        ClipboardFileRequestHeader r{};
        if (t != PacketType::CLIPBOARD_FILE_REQUEST || p.size() != sizeof(r)) return true;
        std::memcpy(&r, p.data(), sizeof(r));
        std::lock_guard<std::mutex> lock(m);
        if (r.transferId != 500 || r.length == 0 || r.length > piece || r.offset + r.length > size) wrongRequest = true;
        wanted.push_back(r);
        ++asked;
        most = std::max(most, wanted.size());
        cv.notify_all();
        return true;
    };
    auto peerIs = [&](Peer how) {
        std::lock_guard<std::mutex> lock(m);
        peer = how;
        wanted.clear();
        most = asked = 0;
    };
    auto readsWhole = [&](uint32_t step) {
        std::vector<uint8_t> got, part;
        while (got.size() < size && mgr.fetchChunk(0, got.size(), step, part) && !part.empty()) {
            // As before: never more than 64 KB at a time, and never less while there is more
            if (part.size() != std::min<size_t>({ step, piece, size - got.size() })) return false;
            got.insert(got.end(), part.begin(), part.end());
        }
        return got == file;
    };

    mgr.handleRemoteFileList(500, files, send);
    for (const uint32_t step : { piece, 1024u * 1024, 40000u, 4096u }) {
        peerIs(Peer::Honest);
        TEST_ASSERT(readsWhole(step));
        std::lock_guard<std::mutex> lock(m);
        TEST_ASSERT(most > 1 && most <= 16);
        TEST_ASSERT(asked == 41 && !wrongRequest);
    }
    peerIs(Peer::Unasked);
    TEST_ASSERT(readsWhole(piece));
    std::vector<uint8_t> out;
    for (const Peer bad : { Peer::BadHash, Peer::TooLong }) {
        peerIs(bad);
        TEST_ASSERT(!mgr.fetchChunk(0, 0, piece, out));
        peerIs(Peer::Honest);
        TEST_ASSERT(mgr.fetchChunk(0, 0, piece, out) && out.size() == piece);
    }
    // A look at one place asks for that place only
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    peerIs(Peer::Honest);
    TEST_ASSERT(mgr.fetchChunk(0, 20 * piece + 5, 10, out) && std::equal(out.begin(), out.end(), file.begin() + 20 * piece + 5) && out.size() == 10);
    { std::lock_guard<std::mutex> lock(m); TEST_ASSERT(asked == 1); }
    // The file got shorter over there
    peerIs(Peer::Short);
    TEST_ASSERT(mgr.fetchChunk(1, 0, piece, out) && out.size() == 100);
    // Two readers at once may fail, but neither is ever given the other's bytes
    peerIs(Peer::Honest);
    std::atomic<int> wrong{0};
    auto reads = [&](uint64_t from) {
        std::vector<uint8_t> part;
        for (uint64_t at = from; at < from + 15 * piece; at += piece) {
            if (mgr.fetchChunk(0, at, piece, part) && !std::equal(part.begin(), part.end(), file.begin() + static_cast<std::ptrdiff_t>(at))) ++wrong;
        }
    };
    std::thread second([&] { reads(20 * piece); });
    reads(0);
    second.join();
    TEST_ASSERT(wrong == 0);
    // A cancel ends it, also for pieces that are already here
    peerIs(Peer::Honest);
    TEST_ASSERT(mgr.fetchChunk(0, 0, piece, out) && mgr.fetchChunk(0, piece, piece, out));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    mgr.handleFileCancel(500);
    TEST_ASSERT(!mgr.fetchChunk(0, 2 * piece, piece, out));
    {
        std::lock_guard<std::mutex> lock(m);
        stop = true;
    }
    cv.notify_all();
    other.join();
}

// An empty clipboard is nothing new to send
bool fixIEmptyClipboard() {
#if defined(_WIN32)
    return fixIWait([] {
        const OpenedClipboard clipboard;
        return clipboard && EmptyClipboard() != 0;
    }, 2000);
#else
    return ClipboardManager::setClipboardUtf8("");
#endif
}

// Windows refuses the clipboard for a moment while anything else has it open
bool fixICopyText(const std::string& text) {
    return fixIWait([&] { return ClipboardManager::setClipboardUtf8(text); }, 2000);
}

// Every session and the window read the clipboard on their own thread, often at the same moment
void testFixesI_ClipboardFromManyThreads() {
    std::atomic<int> wrong{0};
    auto readFromFour = [&wrong](const std::string& text, int times) {
        TEST_ASSERT(fixICopyText(text));
        std::vector<std::thread> readers;
        for (int t = 0; t < 4; ++t) {
            readers.emplace_back([&] {
                for (int i = 0; i < times; ++i) wrong += ClipboardManager::getClipboardUtf8() != text;
            });
        }
        for (auto& t : readers) t.join();
    };
    readFromFour(std::string(MAX_CLIPBOARD_TEXT, 'm'), 100);
    // The first reads after a copy are the delicate ones: the Mac rebuilds what it knows of the pasteboard in them
    for (int copy = 0; copy < 50; ++copy) readFromFour("copy " + std::to_string(copy), 2);
    TEST_ASSERT(wrong == 0);
}

// Copied text over 64 KB: whole in both directions over a slow link, and only to a desk new enough to read it
void testFixesI_LongClipboard(const std::filesystem::path& base) {
    const auto copy = fixICopyText;
    IdentityManager hostId(4925), viewerId(4926);
    hostId.setConfigPathForTest(base / "long_host.ini");
    viewerId.setConfigPathForTest(base / "long_viewer.ini");
    TEST_ASSERT(hostId.loadOrCreate() && viewerId.loadOrCreate());
    hostId.setUnattendedEnabled(true);
    hostId.setUnattendedPassword("FixI#2026pass");
    {
        NetworkEngine hostNet(hostId), viewerNet(viewerId);
#if defined(__APPLE__)
        constexpr int faster = 1;   // it shows only every few seconds that a slow link still takes data
#else
        constexpr int faster = 8;   // than in the app: the link and the times that belong to it
#endif
        for (NetworkEngine* net : { &hostNet, &viewerNet }) {
            net->setHostSendTimeoutForTest(10000 / faster);
            net->setViewerSendTimeoutForTest(10000 / faster);
            net->setClipboardLookForTest(100);
        }
        TEST_ASSERT(copy("before connecting"));
        TEST_ASSERT(hostNet.start() && viewerNet.start());
        FixILink link(hostId.listenPort(), 64 * 1024);
        auto connected = [&] {
            return viewerNet.viewerStats().state == ViewerConnectionState::Connected && hostNet.hostSessionStatus().active;
        };
        TEST_ASSERT(viewerNet.connectToRemote(link.address(), "FixI#2026pass"));
        TEST_ASSERT(fixIWait(connected, 15000));
        link.msPer64K = 2000 / faster;   // in the app's time about 32 KB/s: a megabyte takes well over the 10 s send timeout
        // Both engines read this machine's one clipboard: the receiver has sync off until the clipboard holds
        // something else, so the text can only come back over the link.
        // A text still on its way would overwrite the next copy: it lands while neither side applies anything.
        auto settle = [&] {
            hostNet.setClipboardSyncEnabled(false);
            viewerNet.setClipboardSyncEnabled(false);
            std::this_thread::sleep_for(std::chrono::milliseconds(faster == 1 ? 2000 : 500));
        };
        char fill = 'h';
        for (auto [from, to] : { std::pair{ &hostNet, &viewerNet }, std::pair{ &viewerNet, &hostNet } }) {
            for (const bool byLoop : { true, false }) {   // picked up by the session loop, then pushed by hand
                const std::string megabyte(MAX_CLIPBOARD_TEXT, fill++);
                settle();
                from->setClipboardSyncEnabled(byLoop);
                const uint32_t had = from->clipboardManager().copies();
                TEST_ASSERT(copy(megabyte));
                if (byLoop) {   // the loop may sit in a picture on the slow link for a while
                    TEST_ASSERT(fixIWait([&] { return from->clipboardManager().copies() != had; }, 60000));
                    TEST_ASSERT(fixIEmptyClipboard());   // nothing newer to send instead
                } else {
                    TEST_ASSERT(from->pushLocalClipboardNow());
                    TEST_ASSERT(copy("copied while it travels " + std::string(1, fill)));
                }
                to->setClipboardSyncEnabled(true);
                const bool arrived = fixIWait([&] { return ClipboardManager::getClipboardUtf8() == megabyte; }, 240000);
                if (!arrived) std::cout << "  not sent, because: " << static_cast<int>(from->clipboardManager().takeTextNotSent()) << std::endl;
                TEST_ASSERT(arrived);
                TEST_ASSERT(connected());
            }
            const std::string after = "after the megabyte " + std::string(1, fill++);
            TEST_ASSERT(copy(after));
            TEST_ASSERT(from->pushLocalClipboardNow());
            TEST_ASSERT(copy("copied last " + std::string(1, fill)));
            TEST_ASSERT(fixIWait([&] { return ClipboardManager::getClipboardUtf8() == after; }, 120000));
            TEST_ASSERT(connected());
        }
        viewerNet.stop();
        hostNet.stop();
    }

    const std::string longText(200000, 'o'), shortText = "short for the old desk";
    // True when the short text arrives and nothing before it read as empty, which is how a long one would read there
    auto onlyShortArrives = [&](FixHWire& wire) {
        bool nothingLong = true;
        const bool arrived = wire.waitFor(PacketType::CLIPBOARD_TEXT, 5000, [&](const std::vector<uint8_t>& p) {
            ByteReader r(p);
            const std::string got = r.readString();
            nothingLong = nothingLong && !got.empty();
            return got == shortText;
        });
        return arrived && nothingLong;
    };
    {   // this PC viewed by a v1.0.3 desk: long text is held back and reported, short text still arrives
        FixHHost host(4975);
        TEST_ASSERT(host.net->start());
        FixHWire v;
        TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort(), 400000001ULL, 0, {}, "1.0.3"));
        auto& clip = host.net->clipboardManager();
        TEST_ASSERT(copy(longText));
        TEST_ASSERT(!host.net->pushLocalClipboardNow());
        TEST_ASSERT(clip.takeTextNotSent() == TextNotSent::PeerOutdated);
        host.net->setClipboardSyncEnabled(true);   // the session loop finds the next one
        TEST_ASSERT(copy(longText + "!"));
        TEST_ASSERT(fixIWait([&] { return clip.takeTextNotSent() == TextNotSent::PeerOutdated; }, 5000));
        TEST_ASSERT(copy(shortText));
        TEST_ASSERT(onlyShortArrives(v));
    }
    {   // this PC viewing a desk that names no version
        FixHListener listener;
        FixHHost me(4976);
        me.net->setClipboardSyncEnabled(true);
        TEST_ASSERT(me.net->start());
        TEST_ASSERT(copy("before the old desk"));
        TEST_ASSERT(me.net->connectToRemote("127.0.0.1:" + std::to_string(listener.port), "pw"));
        FixHWire host;
        const uintptr_t s = listener.accept(8000);
        uint8_t mode = 0;
        std::string digest;
        TEST_ASSERT(s != ~uintptr_t(0) && host.loginAsHost(s, 500000025ULL, AuthResultCode::Accepted, mode, digest));
        TEST_ASSERT(fixIWait([&] { return me.net->viewerStats().state == ViewerConnectionState::Connected; }, 8000));
        auto& clip = me.net->clipboardManager();
        TEST_ASSERT(copy(longText));
        TEST_ASSERT(fixIWait([&] { return clip.takeTextNotSent() == TextNotSent::PeerOutdated; }, 5000));
        TEST_ASSERT(!me.net->pushLocalClipboardNow() && clip.takeTextNotSent() == TextNotSent::PeerOutdated);
        TEST_ASSERT(copy(shortText));
        TEST_ASSERT(onlyShortArrives(host));
    }
    ClipboardManager::setClipboardUtf8("");
}

// The session loop sends one piece a turn, and gives up a waiting text for a newer copy or when sending is turned off
void testFixesI_LongClipboardPieces() {
    FixHHost host(4977);
    NetworkEngine& net = *host.net;
    net.setHostIdleTimeoutForTest(120000);
    net.setClipboardLookForTest(100);
    net.setHostLoopHookForTest([] { std::this_thread::sleep_for(std::chrono::milliseconds(120)); });   // a look at the clipboard every turn
    TEST_ASSERT(net.start());
    FixHWire v;
    TEST_ASSERT(v.loginAsViewer(net.hostListenPort()));
    constexpr int kPieces = 16;
    auto longText = [](char c) { return std::string(MAX_CLIPBOARD_TEXT, c); };
    auto pieces = [&v](int ms) {
        int n = 0;
        v.waitFor(PacketType::CLIPBOARD_TEXT, ms, [&](const std::vector<uint8_t>&) { ++n; return false; });
        return n;
    };
    auto begins = [&](char c) { return fixICopyText(longText(c)) && v.waitFor(PacketType::CLIPBOARD_TEXT, 5000); };
    auto givenUp = [&] { pieces(500); return pieces(500) == 0; };   // the rest would take two seconds

    net.setClipboardSyncEnabled(true);
    TEST_ASSERT(begins('p'));
    TEST_ASSERT(fixICopyText("a newer short copy"));
    int before = 1;
    TEST_ASSERT(v.waitFor(PacketType::CLIPBOARD_TEXT, 5000, [&](const std::vector<uint8_t>& p) {
        ByteReader r(p);
        if (r.readString() == "a newer short copy") return true;
        ++before;
        return false;
    }));
    TEST_ASSERT(before < kPieces);

    TEST_ASSERT(begins('q'));
    TEST_ASSERT(fixICopyText(std::string(MAX_CLIPBOARD_TEXT + 1, 'x')));
    TEST_ASSERT(givenUp());

    TEST_ASSERT(begins('r'));
    net.setClipboardSyncEnabled(false);
    TEST_ASSERT(givenUp());
    net.setClipboardSyncEnabled(true);
    TEST_ASSERT(pieces(500) == 0);

    TEST_ASSERT(begins('s'));
    net.updateHostSessionPermissions(PERM_ALL & ~PERM_CLIPBOARD);
    TEST_ASSERT(givenUp());
    net.updateHostSessionPermissions(PERM_ALL);
    TEST_ASSERT(pieces(500) == 0);

    TEST_ASSERT(begins('u'));   // text copied on the other desk meanwhile is newer too
    ByteWriter theirs;
    theirs.writeString("copied on the other desk");
    TEST_ASSERT(v.send(PacketType::CLIPBOARD_TEXT, theirs.buffer()));
    TEST_ASSERT(givenUp());
    TEST_ASSERT(ClipboardManager::getClipboardUtf8() == "copied on the other desk");

    // Sent by hand: every piece at once, and the loop does not send the text a second time. It may have begun to when it
    // looked at the clipboard between the copy and the push: one piece more, and the text still arrives whole.
    TEST_ASSERT(fixICopyText(longText('t')));
    auto pushed = std::async(std::launch::async, [&] { return net.pushLocalClipboardNow(); });
    ClipboardTextAssembler assembler;
    int sent = 0, whole = 0;
    v.waitFor(PacketType::CLIPBOARD_TEXT, 4000, [&](const std::vector<uint8_t>& p) {
        ByteReader r(p);
        ++sent;
        if (assembler.read(r) == longText('t')) ++whole;
        return false;
    });
    TEST_ASSERT(sent == kPieces || sent == kPieces + 1);
    TEST_ASSERT(whole == 1);
    TEST_ASSERT(pushed.get());
    ClipboardManager::setClipboardUtf8("");
}

void testFixesI_Clipboard(const std::filesystem::path& base) {
    // app 10: ending a session leaves what the user copied since
    {
        ClipboardFileTransferManager mgr;
        mgr.handleRemoteFileList(1, { { 0, L"peer.bin", 10, 0x80 } }, [](PacketType, const std::vector<uint8_t>&) { return true; });
        TEST_ASSERT(ClipboardManager::setClipboardUtf8("the user's own text"));
        mgr.reset();
        TEST_ASSERT(ClipboardManager::getClipboardUtf8() == "the user's own text");
    }

    // Wire: short text as in v1.0.3; long text goes in pieces, which read as empty there
    for (size_t n : { size_t(1), size_t(65535), size_t(65536), MAX_CLIPBOARD_TEXT }) {
        std::string text(n, ' ');
        for (size_t i = 0; i < n; ++i) text[i] = static_cast<char>('a' + i % 23);
        ClipboardTextSender out{ text, 7 };
        ClipboardTextAssembler in;
        std::string got;
        size_t packets = 0;
        while (out.pending()) {
            const auto p = out.next();
            ByteReader old(p), now(p);
            TEST_ASSERT(old.readString() == (n <= 65535 ? text : ""));
            TEST_ASSERT(p.size() == (n <= 65535 ? 2 + n : 14 + std::min(FILE_CHUNK_SIZE, n - packets * FILE_CHUNK_SIZE)));
            TEST_ASSERT(got.empty());
            got = in.read(now);
            ++packets;
        }
        TEST_ASSERT(got == text);
        TEST_ASSERT(packets == (n <= 65535 ? 1 : (n + FILE_CHUNK_SIZE - 1) / FILE_CHUNK_SIZE));
    }
    TEST_ASSERT(!peerTakesLongClipboardText("") && !peerTakesLongClipboardText("1.0.3"));
    TEST_ASSERT(peerTakesLongClipboardText("1.0.4") && peerTakesLongClipboardText("1.1.0"));
    {   // what the receiver ignores leaves the text in hand whole
        auto piece = [](size_t total, size_t offset, uint32_t id, const std::string& bytes) {
            ByteWriter w;
            w.writeU16(0);
            w.writeU32(static_cast<uint32_t>(total));
            w.writeU32(static_cast<uint32_t>(offset));
            w.writeU32(id);
            w.writeBytes(bytes.data(), bytes.size());
            return w.takeBuffer();
        };
        ClipboardTextAssembler in;
        auto read = [&in](const std::vector<uint8_t>& p) {
            ByteReader r(p);
            return in.read(r);
        };
        const std::string a(FILE_CHUNK_SIZE, 'a'), b(100, 'b'), z(FILE_CHUNK_SIZE, 'z');
        const size_t total = a.size() + b.size(), at = a.size();
        TEST_ASSERT(read(piece(total, 0, 1, a)).empty());
        TEST_ASSERT(read(piece(total, at - 1, 1, b)).empty());       // wrong offset
        TEST_ASSERT(read(piece(total, at, 2, b)).empty());           // wrong id
        TEST_ASSERT(read(piece(total + 1, at, 1, b)).empty());       // wrong total
        TEST_ASSERT(read(piece(total, at, 1, b + "x")).empty());     // past the total
        for (const auto& first : { piece(MAX_CLIPBOARD_TEXT + 1, 0, 9, a), piece(65535, 0, 9, b),   // total out of bounds
                                   piece(total, 0, 9, ""), piece(total, 0, 9, a + "x") })            // piece out of bounds
            TEST_ASSERT(read(first).empty());
        TEST_ASSERT(read(piece(total, at, 1, b)) == a + b);
        TEST_ASSERT(read(piece(total, at, 1, b)).empty());           // nothing left to finish
        // two texts interleaved: the later one is the one kept
        TEST_ASSERT(read(piece(total, 0, 3, a)).empty());
        TEST_ASSERT(read(piece(total, 0, 4, z)).empty());
        TEST_ASSERT(read(piece(total, at, 3, b)).empty());
        TEST_ASSERT(read(piece(total, at, 4, b)) == z + b);
        // a piece of an older text that arrives late does not disturb the newer one
        TEST_ASSERT(read(piece(total, 0, 6, z)).empty());
        TEST_ASSERT(read(piece(total, 0, 5, a)).empty());
        TEST_ASSERT(read(piece(total, at, 6, b)) == z + b);
        // a short text drops an unfinished long one
        TEST_ASSERT(read(piece(total, 0, 7, a)).empty());
        ByteWriter shortText;
        shortText.writeString("short");
        TEST_ASSERT(read(shortText.takeBuffer()) == "short");
        TEST_ASSERT(read(piece(total, at, 7, b)).empty());
    }

    // net 6: text over 1 MB is kept back and reported once; the longest that fits goes out whole
    {
        IdentityManager id(4923);
        id.setConfigPathForTest(base / "clip.ini");
        id.loadOrCreate();
        NetworkEngine net(id);
        ClipboardManager& clip = net.clipboardManager();
        std::string got;
        TEST_ASSERT(ClipboardManager::setClipboardUtf8(std::string(MAX_CLIPBOARD_TEXT + 1, 'a')));
        TEST_ASSERT(!clip.pollLocalChange(got) && got.empty());
        TEST_ASSERT(clip.takeTextNotSent() == TextNotSent::TooLong);
        TEST_ASSERT(clip.takeTextNotSent() == TextNotSent::No);
        TEST_ASSERT(!clip.pollLocalChange(got) && clip.takeTextNotSent() == TextNotSent::No);
        TEST_ASSERT(!net.pushLocalClipboardNow() && clip.takeTextNotSent() == TextNotSent::TooLong);
        TEST_ASSERT(ClipboardManager::setClipboardUtf8(std::string(MAX_CLIPBOARD_TEXT, 'b')));
        TEST_ASSERT(clip.pollLocalChange(got) && got == std::string(MAX_CLIPBOARD_TEXT, 'b'));
        TEST_ASSERT(clip.takeTextNotSent() == TextNotSent::No);
        TEST_ASSERT(net.pushLocalClipboardNow());
        // Large texts stay out of the history, whichever side they come from
        const size_t kept = clip.history().count();
        clip.history().addItem(std::string(256 * 1024 + 1, 'c'), true);
        TEST_ASSERT(clip.history().count() == kept);
    }

#if defined(_WIN32)
    // app 5: a paste that is still reading when the peer copies something else stops, rather than read on in the new file
    {
        ClipboardFileTransferManager mgr;
        auto answer = [&mgr](PacketType t, const std::vector<uint8_t>& p) {
            if (t != PacketType::CLIPBOARD_FILE_REQUEST) return true;
            ClipboardFileRequestHeader req{};
            std::memcpy(&req, p.data(), sizeof(req));
            const std::vector<uint8_t> data(req.length, static_cast<uint8_t>(req.transferId));
            const auto sha = CryptoUtils::sha256(data.data(), data.size());
            mgr.handleFileChunk(req.transferId, req.fileIndex, req.offset, data.data(), data.size(), sha.data());
            return true;
        };
        std::thread([&] {   // plays Explorer
            TEST_ASSERT(SUCCEEDED(OleInitialize(nullptr)));
            IDataObject* pasted = nullptr;
            FORMATETC want{ static_cast<CLIPFORMAT>(ShellClipboard::getFileContentsFormat()), nullptr, DVASPECT_CONTENT, 0, TYMED_ISTREAM };
            STGMEDIUM got{};
            for (int attempt = 0; attempt < 50 && !got.pstm; ++attempt) {   // another program may hold the clipboard for a moment
                if (attempt > 0) std::this_thread::sleep_for(std::chrono::milliseconds(50));
                mgr.handleRemoteFileList(1, { { 0, L"first.bin", 8192, 0x80 } }, answer);
                if (pasted) pasted->Release();
                pasted = nullptr;
                if (SUCCEEDED(OleGetClipboard(&pasted)) && FAILED(pasted->GetData(&want, &got))) got.pstm = nullptr;
            }
            if (got.pstm) {
                uint8_t buf[4096] = {};
                ULONG n = 0;
                TEST_ASSERT(got.pstm->Read(buf, sizeof(buf), &n) == S_OK && n == sizeof(buf) && buf[0] == 1);
                mgr.handleRemoteFileList(2, { { 0, L"second.bin", 8192, 0x80 } }, answer);
                n = 0;
                TEST_ASSERT(FAILED(got.pstm->Read(buf, sizeof(buf), &n)) && n == 0);
                ReleaseStgMedium(&got);
            } else {
                TEST_ASSERT(!"the offered file could not be opened");
            }
            if (pasted) pasted->Release();
            OleUninitialize();
        }).join();
    }

    // app 6: a copy is offered again after something else was copied, and when only the folder differs
    {
        std::filesystem::create_directories(base / "a");
        std::filesystem::create_directories(base / "b");
        fixIMakeFile(base / "a" / "same.txt", 5);
        fixIMakeFile(base / "b" / "same.txt", 5);
        ClipboardFileTransferManager mgr;
        int offers = 0;
        auto poll = [&] {
            mgr.pollLocalClipboardFiles([&](PacketType t, const std::vector<uint8_t>&) { offers += t == PacketType::CLIPBOARD_FILE_LIST; return true; });
        };
        // Another program may hold the clipboard for a moment, so poll as the session does until the offer goes out.
        auto pollUntil = [&](int wanted) {
            for (int i = 0; i < 50 && offers < wanted; ++i) {
                poll();
                if (offers < wanted) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        };
        TEST_ASSERT(fixICopyFile((base / "a" / "same.txt").wstring()));
        pollUntil(1);
        TEST_ASSERT(offers == 1);
        ClipboardManager::setClipboardUtf8("something else");
        poll();
        TEST_ASSERT(fixICopyFile((base / "a" / "same.txt").wstring()));
        pollUntil(2);
        TEST_ASSERT(offers == 2);
        TEST_ASSERT(fixICopyFile((base / "b" / "same.txt").wstring()));
        pollUntil(3);
        TEST_ASSERT(offers == 3);

        // A copy made while another program holds the clipboard open is offered once that program lets go.
        auto whileHeld = [](const std::function<void()>& body) {
            std::promise<bool> held;
            std::promise<void> release;
            std::thread holder([&] {
                // Opened for a window: with none, Windows lets other threads of this process open it too.
                HWND owner = CreateWindowW(L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
                bool open = false;
                for (int i = 0; i < 100 && !(open = OpenClipboard(owner) != 0); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
                held.set_value(open);
                release.get_future().wait();
                if (open) CloseClipboard();
                DestroyWindow(owner);
            });
            TEST_ASSERT(held.get_future().get());
            body();
            release.set_value();
            holder.join();
        };
        TEST_ASSERT(fixICopyFile((base / "a" / "same.txt").wstring()));
        whileHeld([&] { poll(); TEST_ASSERT(offers == 3); });
        pollUntil(4);
        TEST_ASSERT(offers == 4);

        ClipboardManager text;
        std::string got;
        TEST_ASSERT(ClipboardManager::setClipboardUtf8("copied while busy"));
        whileHeld([&] { TEST_ASSERT(!text.pollLocalChange(got)); });
        for (int i = 0; i < 50 && got.empty(); ++i) {
            text.pollLocalChange(got);
            if (got.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        TEST_ASSERT(got == "copied while busy");
        ClipboardManager::setClipboardUtf8("");
    }
#endif
}

} // namespace

void testFixesI() {
    std::cout << "[TEST FIXES I] File transfer and clipboard..." << std::endl;
    const PrivateClipboard clipboard;
    const auto base = std::filesystem::temp_directory_path() / "cppdesk_fix_tests_i";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    testFixesI_ManyFilesAndRefusals(base);
    testFixesI_CancelOneDirection(base, false);
    testFixesI_CancelOneDirection(base, true);
    testFixesI_TransferBelongsToSession(base);
    testFixesI_LastWriteFails(base);
    testFixesI_NameTakenMeanwhile(base);
    testFixesI_Sessions(base);
    testFixesI_ClipboardBelongsToSession(base);
    testFixesI_PasteAsksAhead();
    testFixesI_ClipboardFromManyThreads();
    testFixesI_Clipboard(base);
    testFixesI_LongClipboard(base);
    testFixesI_LongClipboardPieces();
    std::filesystem::remove_all(base, ec);
}
