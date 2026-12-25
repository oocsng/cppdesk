// Folder sync: host's shared folder, plan safety, and real copies both ways. Only the folder sync worker edits this file.
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <set>
#include <sstream>
#include <thread>
#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fixj {
namespace fs = std::filesystem;

void put(const fs::path& p, const std::string& text) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
}

// Moves a file's time by whole seconds, so a changed file never looks unchanged to a 2-second comparison.
void shiftTime(const fs::path& p, int seconds) {
    std::error_code ec;
    fs::last_write_time(p, fs::last_write_time(p, ec) + std::chrono::seconds(seconds), ec);
}

std::string get(const fs::path& p) {
    std::ifstream is(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
}

// Every path under root with its content ("<dir>" for folders)
std::map<std::string, std::string> tree(const fs::path& root) {
    std::map<std::string, std::string> out;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string rel = it->path().lexically_relative(root).generic_string();
        out[rel] = it->is_directory() ? "<dir>" : get(it->path());
    }
    return out;
}

bool linkDir(const fs::path& target, const fs::path& link) {
#if defined(_WIN32)
    const std::string cmd = "cmd /c mklink /J \"" + link.string() + "\" \"" + target.string() + "\" >nul 2>nul";
    std::system(cmd.c_str());
#else
    std::error_code lec;
    fs::create_directory_symlink(target, link, lec);
#endif
    std::error_code ec;
    return fs::exists(link, ec);
}

bool waitFor(const std::function<bool()>& done, int ms) {
    for (int t = 0; t < ms; t += 10) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return done();
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// A host and a viewer engine on loopback, each with its own temporary folder
struct Pair {
    fs::path base, shared, local;
    IdentityManager hostId, viewerId;
    NetworkEngine host, viewer;

    explicit Pair(const char* name, bool shareFolder = true)
        : hostId(5101), viewerId(5102), host(hostId), viewer(viewerId) {
        std::error_code ec;
        base = fs::temp_directory_path(ec) / ("cppdesk_fix_j_" + std::string(name));
        fs::remove_all(base, ec);
        shared = base / "shared";
        local = base / "local";
        fs::create_directories(shared, ec);
        fs::create_directories(local, ec);
        hostId.loadOrCreate();
        hostId.setUnattendedEnabled(true);
        hostId.setUnattendedPassword("SyncHostPassword#2026");
        AppSettings s = hostId.settings();
        s.defaultPermissions = PERM_ALL;
        s.syncFolder = shareFolder ? shared.string() : "";
        hostId.updateSettings(s);
        viewerId.loadOrCreate();
        leaveClipboardAlone(viewer);
        TEST_ASSERT(host.start());
        TEST_ASSERT(viewer.start());
        connect();
    }
    ~Pair() {
        viewer.stop();
        host.stop();
        std::error_code ec;
        fs::remove_all(base, ec);
        fs::remove(hostId.configFilePath(), ec);
        fs::remove(viewerId.configFilePath(), ec);
    }
    void connect() {
        waitFor([&] { return !host.hostSessionStatus().active; }, 10000);   // a host still ending the last session says it is busy
        viewer.connectToRemote("127.0.0.1:" + std::to_string(host.hostListenPort()), "SyncHostPassword#2026");
        TEST_ASSERT(waitFor([&] { return viewer.viewerStats().state == ViewerConnectionState::Connected; }, 10000));
    }
    SyncStatus status() { return viewer.fileSyncManager().status(); }
    SyncState preview(SyncMode mode, bool purge, const std::string& remote = "") {
        viewer.previewFolderSync(local.string(), remote, mode, purge);
        waitFor([&] { return status().state != SyncState::Scanning && status().state != SyncState::Idle; }, 10000);
        return status().state;
    }
    bool start(SyncMode mode, bool purge, const std::string& remote = "") {
        return viewer.startFolderSync(local.string(), remote, mode, purge);
    }
    SyncStatus finish() {
        waitFor([&] { return status().state != SyncState::Syncing; }, 20000);
        return status();
    }
    SyncStatus run(SyncMode mode, bool purge, const std::string& remote = "") {
        TEST_ASSERT(preview(mode, purge, remote) == SyncState::DiffReady);
        TEST_ASSERT(start(mode, purge, remote));
        return finish();
    }
};

// Two managers joined by plain function calls, for the cases a real session cannot stage
struct Wire {
    FileSyncManager viewer, host;
    std::vector<std::pair<PacketType, std::vector<uint8_t>>> toHost, toViewer;
    FileSyncManager::SendPacketFn sendToHost = [this](PacketType t, const std::vector<uint8_t>& p) { toHost.emplace_back(t, p); return true; };
    FileSyncManager::SendPacketFn sendToViewer = [this](PacketType t, const std::vector<uint8_t>& p) { toViewer.emplace_back(t, p); return true; };

    void deliverToHost() {
        auto q = std::move(toHost);
        toHost.clear();
        for (auto& [t, p] : q) host.serveHost(t, p, sendToViewer);
    }
    void deliverToViewer() {
        auto q = std::move(toViewer);
        toViewer.clear();
        for (auto& [t, p] : q) {
            if (t == PacketType::SYNC_SCAN_RESP) {
                SyncScanRespPayload r;
                if (deserializeSyncScanResp(p.data(), p.size(), r)) { viewer.handleScanResp(r); viewer.generateDiffPlan(); }
            } else if (t == PacketType::SYNC_HASH_RESP) {
                SyncHashRespPayload r;
                if (deserializeSyncHashResp(p.data(), p.size(), r)) viewer.handleHashResp(r);
            } else if (t == PacketType::SYNC_DELTA_BLOCK) {
                SyncDeltaBlockPayload r;
                if (deserializeSyncDeltaBlock(p.data(), p.size(), r)) viewer.handleDeltaBlock(r);
            } else if (t == PacketType::SYNC_ACTION_RESP) {
                SyncActionRespPayload r;
                if (deserializeSyncActionResp(p.data(), p.size(), r)) viewer.handleActionResp(r);
            } else if (t == PacketType::SYNC_STATUS_UPDATE) {
                SyncStatusUpdatePayload r;
                if (deserializeSyncStatusUpdate(p.data(), p.size(), r)) viewer.handleStatusUpdate(r);
            }
        }
    }
    void requestScan(uint32_t scanId, uint8_t flags = 0x01 | SYNC_SCAN_FLAG_CHECKED) {
        SyncScanReqPayload q{ scanId, "", flags };
        std::vector<uint8_t> buf;
        serializeSyncScanReq(q, buf);
        toHost.emplace_back(PacketType::SYNC_SCAN_REQ, buf);
    }
    void preview(const fs::path& local, SyncMode mode, bool purge) {
        const uint32_t id = viewer.beginPreview(local.string(), "", mode, purge);
        requestScan(id);
        deliverToHost();
        deliverToViewer();
        viewer.runLocalScan(id);
    }
    void step() {
        viewer.pumpOutgoingSync(sendToHost, 4);
        deliverToHost();
        host.pumpOutgoingSync(sendToViewer, 4);
        deliverToViewer();
    }
    void run() { for (int i = 0; i < 400 && viewer.syncState() == SyncState::Syncing; ++i) step(); }
};

fs::path freshDir(const char* name) {
    std::error_code ec;
    const fs::path base = fs::temp_directory_path(ec) / ("cppdesk_fix_j_" + std::string(name));
    fs::remove_all(base, ec);
    fs::create_directories(base / "shared", ec);
    fs::create_directories(base / "local", ec);
    return base;
}

void fillSource(const fs::path& root) {
    put(root / "a.txt", "alpha");
    put(root / "empty.bin", "");
    put(root / "docs" / "deep" / "note.md", "note");
    put(root / "big.bin", std::string(200 * 1024, 'q') + "tail");
#if defined(_WIN32)
    put(root / L"caf\u00e9.txt", "accent");
#else
    put(root / "caf\xC3\xA9.txt", "accent");
#endif
    std::error_code ec;
    fs::create_directories(root / "hollow", ec);
    for (int i = 0; i < 80; ++i) put(root / "many" / ("f" + std::to_string(i) + ".txt"), "n" + std::to_string(i));
}
constexpr uint32_t kSourceFiles = 85;

// net 12, app 2a, 2c, 2d: every direction copies for real between two engines, with a true count
void copiesBothWays() {
    std::cout << "  [J] real copies in every direction" << std::endl;
    for (const SyncMode mode : { SyncMode::PushMirror, SyncMode::PullMirror }) {
        Pair p("copy");
        const fs::path& from = mode == SyncMode::PushMirror ? p.local : p.shared;
        const fs::path& to = mode == SyncMode::PushMirror ? p.shared : p.local;
        fillSource(from);
        put(to / "big.bin", std::string(200 * 1024, 'q') + "old");      // an older version: only part of it differs
        shiftTime(to / "big.bin", -500);
        put(to / "keep.txt", "only on the target");
        auto want = tree(from);
        want["keep.txt"] = "only on the target";

        const SyncStatus s = p.run(mode, false);
        TEST_ASSERT(s.state == SyncState::Completed);
        TEST_ASSERT(s.copiedCount == kSourceFiles && s.deletedCount == 0 && s.failedCount == 0);
        TEST_ASSERT(tree(to) == want);
        TEST_ASSERT(!p.start(mode, false));                              // a plan runs once

        // File times travel too, so the next preview finds nothing to do
        TEST_ASSERT(p.preview(mode, false) == SyncState::DiffReady);
        const SyncMetrics m = p.viewer.fileSyncManager().metrics();
        TEST_ASSERT(m.newCount == 0 && m.modCount == 0 && m.delCount == 0 && m.matchCount > 0);
    }
    {
        Pair p("twoway");
        put(p.local / "mine.txt", "mine");
        put(p.shared / "theirs.txt", "theirs");
        put(p.local / "both.txt", "newer here");
        put(p.shared / "both.txt", "older");
        shiftTime(p.shared / "both.txt", -500);
        put(p.local / "back.txt", "old");
        put(p.shared / "back.txt", "newer there");
        shiftTime(p.local / "back.txt", -500);
        const SyncStatus s = p.run(SyncMode::TwoWay, true);              // the delete option is on and must not matter
        TEST_ASSERT(s.state == SyncState::Completed);
        TEST_ASSERT(s.copiedCount == 4 && s.deletedCount == 0 && s.failedCount == 0);
        const std::map<std::string, std::string> want = {
            { "mine.txt", "mine" }, { "theirs.txt", "theirs" }, { "both.txt", "newer here" }, { "back.txt", "newer there" } };
        TEST_ASSERT(tree(p.local) == want && tree(p.shared) == want);
    }
}

// The delete option removes exactly what the preview counted, on either side, and nothing when it is off
void deletesOnlyWhatWasPreviewed() {
    std::cout << "  [J] deletes" << std::endl;
    for (const SyncMode mode : { SyncMode::PushMirror, SyncMode::PullMirror }) {
        Pair p("purge");
        const fs::path& from = mode == SyncMode::PushMirror ? p.local : p.shared;
        const fs::path& to = mode == SyncMode::PushMirror ? p.shared : p.local;
        put(from / "a.txt", "alpha");
        put(to / "extra.txt", "x");
        put(to / "old" / "one.txt", "1");
        put(to / "old" / "in" / "two.txt", "2");

        TEST_ASSERT(p.run(mode, false).deletedCount == 0);
        TEST_ASSERT(fs::exists(to / "extra.txt") && fs::exists(to / "old" / "in" / "two.txt"));

        // Previewed with deletes on, started with them off (and the other way round): refused, nothing touched
        TEST_ASSERT(p.preview(mode, true) == SyncState::DiffReady);
        TEST_ASSERT(p.viewer.fileSyncManager().metrics().delCount == 5);
        TEST_ASSERT(!p.start(mode, false));
        TEST_ASSERT(!p.start(mode, true));                               // the change threw that plan away
        TEST_ASSERT(p.preview(mode, false) == SyncState::DiffReady);
        TEST_ASSERT(!p.start(mode, true));
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        TEST_ASSERT(fs::exists(to / "extra.txt") && fs::exists(to / "old" / "in" / "two.txt"));

        // Another folder, another direction: refused too
        TEST_ASSERT(p.preview(mode, true) == SyncState::DiffReady);
        TEST_ASSERT(!p.viewer.startFolderSync(p.base.string(), "", mode, true));
        TEST_ASSERT(p.preview(mode, true) == SyncState::DiffReady);
        TEST_ASSERT(!p.start(mode == SyncMode::PushMirror ? SyncMode::PullMirror : SyncMode::PushMirror, true));
        TEST_ASSERT(p.preview(mode, true) == SyncState::DiffReady);
        TEST_ASSERT(!p.start(mode, true, "old"));
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        TEST_ASSERT(fs::exists(to / "extra.txt") && fs::exists(from / "a.txt"));

        const SyncStatus s = p.run(mode, true);
        TEST_ASSERT(s.state == SyncState::Completed);
        TEST_ASSERT(s.deletedCount == 5 && s.copiedCount == 0 && s.failedCount == 0);
        TEST_ASSERT(tree(to) == tree(from) && tree(from).size() == 1);
    }
}

// A target that changed after the preview is neither overwritten nor deleted, and one failure stops all deletes
void changesAfterPreviewAreKept() {
    std::cout << "  [J] changes after the preview" << std::endl;
    for (const SyncMode mode : { SyncMode::PushMirror, SyncMode::PullMirror }) {
        Pair p("changed");
        const fs::path& from = mode == SyncMode::PushMirror ? p.local : p.shared;
        const fs::path& to = mode == SyncMode::PushMirror ? p.shared : p.local;
        put(from / "doc.txt", "from the source");
        put(to / "doc.txt", "old");
        shiftTime(to / "doc.txt", -500);
        put(to / "extra.txt", "x");
        TEST_ASSERT(p.preview(mode, true) == SyncState::DiffReady);
        put(to / "doc.txt", "edited after the preview");
        TEST_ASSERT(p.start(mode, true));
        SyncStatus s = p.finish();
        TEST_ASSERT(s.state == SyncState::Failed && s.failedCount == 1 && s.deletedCount == 0);
        TEST_ASSERT(has(s.errorMessage, "doc.txt"));
        TEST_ASSERT(get(to / "doc.txt") == "edited after the preview");
        TEST_ASSERT(fs::exists(to / "extra.txt"));

        std::error_code ec;
        fs::remove(to / "doc.txt", ec);
        fs::remove(from / "doc.txt", ec);
        TEST_ASSERT(p.preview(mode, true) == SyncState::DiffReady);
        put(to / "extra.txt", "now it matters");
        TEST_ASSERT(p.start(mode, true));
        s = p.finish();
        TEST_ASSERT(s.state == SyncState::Failed && s.failedCount == 1 && s.deletedCount == 0);
        TEST_ASSERT(get(to / "extra.txt") == "now it matters");
        TEST_ASSERT(tree(to).size() == 1);                               // no staging file left behind
    }
}

// app 2c: the host's own setting decides, and a refusal is a failure in plain words
void hostDecidesWhatIsShared() {
    std::cout << "  [J] shared folder setting and refusals" << std::endl;
    {
        Pair p("noshare", false);
        put(p.local / "a.txt", "alpha");
        put(p.shared / "b.txt", "beta");
        p.host.fileSyncManager().setLocalRoot(p.shared.string());        // left over from the host's own viewer actions
        const auto localBefore = tree(p.local), sharedBefore = tree(p.shared);
        for (const SyncMode mode : { SyncMode::PushMirror, SyncMode::PullMirror, SyncMode::TwoWay }) {
            TEST_ASSERT(p.preview(mode, true) == SyncState::Failed);
            TEST_ASSERT(has(p.status().errorMessage, "has not chosen a shared sync folder"));
            TEST_ASSERT(!p.start(mode, true));
            TEST_ASSERT(p.status().state == SyncState::Failed);
        }
        TEST_ASSERT(tree(p.local) == localBefore && tree(p.shared) == sharedBefore);

        // Choosing a folder during the session is enough
        AppSettings s = p.hostId.settings();
        s.syncFolder = p.shared.string();
        p.hostId.updateSettings(s);
        TEST_ASSERT(p.preview(SyncMode::PushMirror, false) == SyncState::DiffReady);

        // Changing it after the preview makes the plan useless
        const fs::path other = p.base / "other";
        fs::create_directories(other);
        s.syncFolder = other.string();
        p.hostId.updateSettings(s);
        TEST_ASSERT(p.start(SyncMode::PushMirror, false));
        TEST_ASSERT(p.finish().state == SyncState::Failed);
        TEST_ASSERT(tree(other).empty() && tree(p.shared) == sharedBefore);
    }
    {
        Pair p("paths");
        put(p.base / "outside" / "secret.txt", "secret");
        put(p.shared / "photos" / "p.jpg", "jpg");
        put(p.shared / "top.txt", "top");
        TEST_ASSERT(linkDir(p.base / "outside", p.shared / "way_out"));
        for (const std::string& bad : { std::string(".."), std::string("../outside"), std::string("photos/../../outside"),
                                        std::string("/"), std::string("\\"), std::string("/etc"), std::string("C:/"), std::string("C:\\Windows"),
                                        (p.base / "outside").string(), p.shared.string(), std::string("way_out"), std::string("nothing_here") }) {
            TEST_ASSERT(p.preview(SyncMode::PullMirror, true, bad) == SyncState::Failed);
            TEST_ASSERT(!p.status().errorMessage.empty());
            TEST_ASSERT(!p.start(SyncMode::PullMirror, true, bad));
        }
        TEST_ASSERT(tree(p.local).empty());

        // A subfolder syncs with that subfolder, and the link inside the shared folder is never followed
        TEST_ASSERT(p.run(SyncMode::PullMirror, false, "photos").copiedCount == 1);
        TEST_ASSERT(tree(p.local).size() == 1 && get(p.local / "p.jpg") == "jpg");
        put(p.local / "new.txt", "new");
        TEST_ASSERT(p.run(SyncMode::PushMirror, false, "photos").copiedCount == 1);
        TEST_ASSERT(get(p.shared / "photos" / "new.txt") == "new" && !fs::exists(p.shared / "new.txt"));

        put(p.local / "way_out" / "planted.txt", "planted");
        const SyncStatus s = p.run(SyncMode::PushMirror, true);
        TEST_ASSERT(s.deletedCount == 4);                                // top.txt, photos and its two files
        TEST_ASSERT(!fs::exists(p.base / "outside" / "planted.txt"));
        TEST_ASSERT(get(p.base / "outside" / "secret.txt") == "secret" && fs::exists(p.shared / "way_out"));
        std::error_code ec;
        fs::remove(p.shared / "way_out", ec);                            // on Windows Server 2022 remove_all never ends on a dead link
    }
}

// File transfer permission is needed to begin and is checked again while a sync runs
void permissionIsRechecked() {
    std::cout << "  [J] permission" << std::endl;
    Pair p("perm");
    put(p.shared / "huge.bin", std::string(48u * 1024u * 1024u, 'h'));
    put(p.local / "huge.bin", "old but mine");
    shiftTime(p.local / "huge.bin", -500);
    TEST_ASSERT(p.preview(SyncMode::PullMirror, false) == SyncState::DiffReady);
    TEST_ASSERT(p.start(SyncMode::PullMirror, false));
    TEST_ASSERT(waitFor([&] { return p.status().bytesTransferred > 0; }, 5000));
    p.host.updateHostSessionPermissions(PERM_INPUT | PERM_CLIPBOARD);
    const SyncStatus s = p.finish();
    TEST_ASSERT(s.state == SyncState::Failed && has(s.errorMessage, "file transfer"));
    TEST_ASSERT(tree(p.local).size() == 1 && get(p.local / "huge.bin") == "old but mine");
    TEST_ASSERT(p.preview(SyncMode::PullMirror, false) == SyncState::Failed);
    TEST_ASSERT(has(p.status().errorMessage, "file transfer"));
}

void disconnectAndCancel() {
    std::cout << "  [J] disconnect and cancel" << std::endl;
    Pair p("drop");
    put(p.local / "a.txt", "alpha");
    put(p.shared / "extra.txt", "x");
    TEST_ASSERT(p.preview(SyncMode::PushMirror, true) == SyncState::DiffReady);
    p.viewer.disconnectViewer();
    TEST_ASSERT(!p.start(SyncMode::PushMirror, true));
    p.connect();
    TEST_ASSERT(!p.start(SyncMode::PushMirror, true));                   // the old plan does not survive a reconnect
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    TEST_ASSERT(tree(p.shared).size() == 1 && fs::exists(p.shared / "extra.txt"));

    put(p.local / "huge.bin", std::string(48u * 1024u * 1024u, 'h'));
    TEST_ASSERT(p.preview(SyncMode::PushMirror, true) == SyncState::DiffReady);
    TEST_ASSERT(p.start(SyncMode::PushMirror, true));
    TEST_ASSERT(waitFor([&] { return p.status().bytesTransferred > 0; }, 5000));
    p.viewer.cancelFolderSync();
    TEST_ASSERT(p.status().state == SyncState::Cancelled);
    TEST_ASSERT(waitFor([&] { return !fs::exists(p.shared / "huge.bin.part"); }, 5000));
    TEST_ASSERT(!fs::exists(p.shared / "huge.bin") && fs::exists(p.shared / "extra.txt"));
    TEST_ASSERT(p.run(SyncMode::PushMirror, false).state == SyncState::Completed);   // and a new preview works
    TEST_ASSERT(fs::file_size(p.shared / "huge.bin") == 48u * 1024u * 1024u);
}

// app 2b, 2e, net 12: no plan without two complete scans of this preview
void planNeedsTwoCompleteScans() {
    std::cout << "  [J] plans need two complete scans" << std::endl;
    const fs::path base = freshDir("plan");
    const fs::path local = base / "local", shared = base / "shared";
    put(local / "mine.txt", "mine");
    put(shared / "theirs.txt", "theirs");
    {   // the host's list arrives before the local scan ends: with deletes on, everything there would look extra
        Wire w;
        w.host.setHostFolder(shared.string(), "", w.sendToViewer);
        const uint32_t id = w.viewer.beginPreview(local.string(), "", SyncMode::PushMirror, true);
        w.requestScan(id);
        w.deliverToHost();
        const auto reply = w.toViewer;
        w.deliverToViewer();
        TEST_ASSERT(w.viewer.syncState() == SyncState::Scanning && !w.viewer.startSync());
        w.viewer.runLocalScan(id);
        TEST_ASSERT(w.viewer.syncState() == SyncState::DiffReady && w.viewer.metrics().delCount == 1);

        // A second list for the same preview must not rewrite the plan the user is reading
        SyncScanRespPayload twice;
        twice.scanId = id;
        twice.entries.push_back({ "other.txt", 1, 1, 0 });
        w.viewer.handleScanResp(twice);
        w.viewer.generateDiffPlan();
        TEST_ASSERT(w.viewer.metrics().delCount == 1 && w.viewer.syncState() == SyncState::DiffReady);

        // Nor may a late reply to an earlier preview
        const uint32_t next = w.viewer.beginPreview(local.string(), "", SyncMode::PushMirror, true);
        w.toViewer = reply;
        w.deliverToViewer();
        w.viewer.runLocalScan(next);
        TEST_ASSERT(w.viewer.syncState() == SyncState::Scanning && !w.viewer.startSync());
    }
    {   // a refused scan is a failure, not an empty folder
        Wire w;
        w.host.setHostFolder("", "The other desk has not chosen a shared sync folder.", w.sendToViewer);
        w.preview(local, SyncMode::PullMirror, true);
        TEST_ASSERT(w.viewer.syncState() == SyncState::Failed && !w.viewer.startSync());
        w.run();
        TEST_ASSERT(fs::exists(local / "mine.txt"));
    }
    {   // the local folder is missing
        Wire w;
        w.host.setHostFolder(shared.string(), "", w.sendToViewer);
        w.preview(base / "gone", SyncMode::PushMirror, true);
        TEST_ASSERT(w.viewer.syncState() == SyncState::Failed && !w.viewer.startSync());
    }
#if !defined(_WIN32)
    if (geteuid() != 0) {   // a folder that cannot be read is not an empty folder
        put(local / "locked" / "inside.txt", "1");
        put(shared / "locked" / "inside.txt", "1");
        fs::permissions(local / "locked", fs::perms::none);
        Wire w;
        w.host.setHostFolder(shared.string(), "", w.sendToViewer);
        w.preview(local, SyncMode::PushMirror, true);
        TEST_ASSERT(w.viewer.syncState() == SyncState::Failed && has(w.viewer.status().errorMessage, "locked"));
        fs::permissions(local / "locked", fs::perms::owner_all);
        fs::permissions(shared / "locked", fs::perms::none);
        Wire w2;
        w2.host.setHostFolder(shared.string(), "", w2.sendToViewer);
        w2.preview(local, SyncMode::PullMirror, true);
        TEST_ASSERT(w2.viewer.syncState() == SyncState::Failed && !w2.viewer.startSync());
        fs::permissions(shared / "locked", fs::perms::owner_all);
    }
#else
    {   // a folder that cannot be read is not an empty folder
        put(shared / "locked" / "inside.txt", "1");
        const std::string locked = "\"" + (shared / "locked").string() + "\"";
        std::system(("icacls " + locked + " /deny *S-1-1-0:(RD) >nul 2>nul").c_str());
        Wire w;
        w.host.setHostFolder(shared.string(), "", w.sendToViewer);
        w.preview(local, SyncMode::PullMirror, true);
        TEST_ASSERT(w.viewer.syncState() == SyncState::Failed && has(w.viewer.status().errorMessage, "locked") && !w.viewer.startSync());
        std::system(("icacls " + locked + " /reset >nul 2>nul").c_str());
    }
#endif
    {   // Start without a preview does nothing at all
        FileSyncManager m;
        TEST_ASSERT(!m.startSync() && m.syncState() == SyncState::Idle);
    }
    {   // a link in the source is "there": what faces it on the target is neither replaced nor deleted
        const fs::path b = freshDir("links");
        put(b / "elsewhere" / "x.txt", "x");
        TEST_ASSERT(linkDir(b / "elsewhere", b / "local" / "data"));
        put(b / "shared" / "data" / "real.txt", "real");
        put(b / "local" / "thing", "a file here");
        put(b / "shared" / "thing" / "inner.txt", "a folder there");
        Wire w;
        w.host.setHostFolder((b / "shared").string(), "", w.sendToViewer);
        w.preview(b / "local", SyncMode::PushMirror, true);
        TEST_ASSERT(w.viewer.syncState() == SyncState::DiffReady);
        TEST_ASSERT(w.viewer.metrics().delCount == 0 && w.viewer.metrics().skippedCount == 2);
        TEST_ASSERT(w.viewer.startSync());
        w.run();
        TEST_ASSERT(get(b / "shared" / "data" / "real.txt") == "real" && get(b / "shared" / "thing" / "inner.txt") == "a folder there");
        std::error_code ec;
        fs::remove(b / "local" / "data", ec);
        fs::remove_all(b, ec);
    }
    std::error_code ec;
    fs::remove_all(base, ec);
}

// A v1.0.x peer on either side: clear failure, no file touched
void oldPeers() {
    std::cout << "  [J] v1.0.x peers" << std::endl;
    const fs::path base = freshDir("old");
    put(base / "local" / "mine.txt", "mine");
    put(base / "shared" / "theirs.txt", "theirs");
    for (const uint8_t status : { uint8_t(0), uint8_t(2) }) {   // an old host that lists its folder, and one that refuses
        FileSyncManager viewer;
        const uint32_t id = viewer.beginPreview((base / "local").string(), "", SyncMode::PullMirror, true);
        viewer.runLocalScan(id);
        ByteWriter b;                                            // the v1.0.x layout, which ends after the entries
        b.writeU32(id);
        b.writeU8(status);
        b.writeString("");
        b.writeU32(0);
        const std::vector<uint8_t> raw = b.takeBuffer();
        SyncScanRespPayload resp;
        TEST_ASSERT(deserializeSyncScanResp(raw.data(), raw.size(), resp));
        viewer.handleScanResp(resp);
        viewer.generateDiffPlan();
        TEST_ASSERT(viewer.syncState() == SyncState::Failed && has(viewer.status().errorMessage, "older CppDesk"));
        TEST_ASSERT(!viewer.startSync());
        TEST_ASSERT(fs::exists(base / "local" / "mine.txt"));
    }
    {   // an old viewer: its scan is refused, and so is anything it sends without one
        Wire w;
        w.host.setHostFolder((base / "shared").string(), "", w.sendToViewer);
        w.requestScan(7, 0x01);
        w.deliverToHost();
        // Any scan reply, even a refusal, makes a v1.0.x viewer build a plan as if this folder were empty, and a pull
        // with deletes would then empty its own. A failed status is what it shows, and what stops it from starting.
        SyncStatusUpdatePayload refused;
        TEST_ASSERT(w.toViewer.size() == 1 && w.toViewer[0].first == PacketType::SYNC_STATUS_UPDATE &&
                    deserializeSyncStatusUpdate(w.toViewer[0].second.data(), w.toViewer[0].second.size(), refused));
        TEST_ASSERT(refused.syncId != 0 && refused.syncState == static_cast<uint8_t>(SyncState::Failed));
        TEST_ASSERT(has(refused.errorMessage, "newer CppDesk"));
        SyncActionReqPayload del;
        del.actionId = 1;
        del.actionType = static_cast<uint8_t>(SyncActionType::DeleteFile);
        del.targetPath = "theirs.txt";
        std::vector<uint8_t> buf;
        serializeSyncActionReq(del, buf);
        w.host.serveHost(PacketType::SYNC_ACTION_REQ, buf, w.sendToViewer);
        TEST_ASSERT(fs::exists(base / "shared" / "theirs.txt"));
    }
    std::error_code ec;
    fs::remove_all(base, ec);
}

// A peer that lies or fails half-way
void hostileAndBrokenPeers() {
    std::cout << "  [J] hostile and broken peers" << std::endl;
    const fs::path base = freshDir("hostile");
    const fs::path local = base / "local", shared = base / "shared";
    auto block = [](uint32_t syncId, uint32_t fileId, const std::string& text) {
        SyncDeltaBlockPayload b;
        b.syncId = syncId;
        b.fileId = fileId;
        b.totalFileSize = text.size();
        b.totalBlocks = 1;
        b.blockData.assign(text.begin(), text.end());
        b.blockHash = CryptoUtils::sha256(b.blockData.data(), b.blockData.size());
        return b;
    };
    {   // during a push the host answers with a block for the file being pushed: the source must stay as it is
        put(local / "mine.txt", "mine");
        Wire w;
        w.host.setHostFolder(shared.string(), "", w.sendToViewer);
        w.preview(local, SyncMode::PushMirror, false);
        TEST_ASSERT(w.viewer.startSync());
        w.viewer.pumpOutgoingSync(w.sendToHost, 4);
        SyncHashReqPayload req;
        TEST_ASSERT(w.toHost.size() == 1 && deserializeSyncHashReq(w.toHost[0].second.data(), w.toHost[0].second.size(), req));
        TEST_ASSERT(!w.viewer.handleDeltaBlock(block(req.syncId, req.fileId, "evil")));
        TEST_ASSERT(get(local / "mine.txt") == "mine");

        // The host cannot declare the sync finished either
        SyncStatusUpdatePayload done;
        done.syncId = req.syncId;
        done.syncState = static_cast<uint8_t>(SyncState::Completed);
        w.viewer.handleStatusUpdate(done);
        TEST_ASSERT(w.viewer.syncState() == SyncState::Syncing);
        w.run();
        TEST_ASSERT(w.viewer.syncState() == SyncState::Completed && get(shared / "mine.txt") == "mine");
    }
    {   // a pulled block arrives damaged: the old file stays, the user's own .part file too, and nothing is deleted
        put(shared / "doc.txt", "new text");
        put(local / "doc.txt", "old text!");
        shiftTime(local / "doc.txt", -500);
        put(local / "doc.txt.part", "the user's own file");
        put(shared / "doc.txt.part", "the user's own file");
        fs::last_write_time(shared / "doc.txt.part", fs::last_write_time(local / "doc.txt.part"));
        put(local / "extra.txt", "x");
        Wire w;
        w.host.setHostFolder(shared.string(), "", w.sendToViewer);
        w.preview(local, SyncMode::PullMirror, true);
        TEST_ASSERT(w.viewer.metrics().delCount == 1 && w.viewer.startSync());
        w.viewer.pumpOutgoingSync(w.sendToHost, 4);
        w.deliverToHost();
        w.host.pumpOutgoingSync(w.sendToViewer, 4);
        bool damaged = false;
        for (auto& [t, p] : w.toViewer) if (t == PacketType::SYNC_DELTA_BLOCK) { p.back() ^= 0x55; damaged = true; }
        TEST_ASSERT(damaged);
        w.deliverToViewer();
        w.run();
        const SyncStatus s = w.viewer.status();
        TEST_ASSERT(s.state == SyncState::Failed && s.failedCount == 1 && s.copiedCount == 0 && s.deletedCount == 0);
        TEST_ASSERT(get(local / "doc.txt") == "old text!" && get(local / "doc.txt.part") == "the user's own file");
        TEST_ASSERT(fs::exists(local / "extra.txt") && tree(local).size() == 4);

        w.preview(local, SyncMode::PullMirror, false);
        TEST_ASSERT(w.viewer.startSync());
        w.run();
        TEST_ASSERT(w.viewer.syncState() == SyncState::Completed);
        TEST_ASSERT(get(local / "doc.txt") == "new text" && get(local / "doc.txt.part") == "the user's own file");
    }
    {   // the host stops answering
        Wire w;
        w.host.setHostFolder(shared.string(), "", w.sendToViewer);
        w.viewer.beginPreview(local.string(), "", SyncMode::PushMirror, true);
        TEST_ASSERT(!w.viewer.checkTimeout(GetTickCount64()));
        TEST_ASSERT(w.viewer.checkTimeout(GetTickCount64() + 10 * 60 * 1000));
        TEST_ASSERT(w.viewer.syncState() == SyncState::Failed);
    }
    {   // a peer asks for paths outside, straight at the file handlers
        put(base / "outside.txt", "outside");
        put(shared / "sub" / "in.txt", "in");
        TEST_ASSERT(linkDir(base, shared / "up"));
        Wire w;
        w.host.setHostFolder(shared.string(), "", w.sendToViewer);
        w.requestScan(1);
        w.deliverToHost();
        for (const char* bad : { "../outside.txt", "up/outside.txt", "sub/../../outside.txt", "/outside.txt/..", "." }) {
            for (const SyncActionType type : { SyncActionType::DeleteFile, SyncActionType::DeleteDir, SyncActionType::RequestFile, SyncActionType::CreateDir }) {
                SyncActionReqPayload q;
                q.actionId = 5;
                q.syncId = 9;
                q.actionType = static_cast<uint8_t>(type);
                q.targetPath = bad;
                SyncActionRespPayload a;
                TEST_ASSERT(!w.host.handleActionReq(q, a) && a.statusCode != 0);
            }
            SyncHashReqPayload h;
            h.syncId = 9;
            h.fileId = 6;
            h.relativePath = bad;
            SyncHashRespPayload ha;
            TEST_ASSERT(!w.host.handleHashReqHost(h, ha) || !w.host.handleDeltaBlock(block(9, 6, "evil")));
        }
        // A folder is never removed with things in it, and a file never without saying what the preview saw
        SyncActionReqPayload q;
        q.actionId = 7;
        q.syncId = 9;
        q.actionType = static_cast<uint8_t>(SyncActionType::DeleteDir);
        q.targetPath = "sub";
        SyncActionRespPayload a;
        TEST_ASSERT(!w.host.handleActionReq(q, a));
        q.actionType = static_cast<uint8_t>(SyncActionType::DeleteFile);
        q.targetPath = "sub/in.txt";
        TEST_ASSERT(!w.host.handleActionReq(q, a));
        TEST_ASSERT(get(base / "outside.txt") == "outside" && get(shared / "sub" / "in.txt") == "in");
        std::error_code ec;
        fs::remove(shared / "up", ec);
    }
    std::error_code ec;
    fs::remove_all(base, ec);
}

void sameTime(const fs::path& from, const fs::path& to) { fs::last_write_time(to, fs::last_write_time(from)); }

SyncActionRespPayload act(FileSyncManager& host, SyncActionType type, const std::string& path, const SyncExpect& expect = {}) {
    SyncActionReqPayload q;
    q.actionId = 11;
    q.syncId = 9;
    q.actionType = static_cast<uint8_t>(type);
    q.targetPath = path;
    q.expect = expect;
    SyncActionRespPayload a;
    host.handleActionReq(q, a);
    return a;
}

// Names that differ only in capital letters: on a disk that ignores case the pair is left alone and the rest still syncs
void namesDifferingInCase() {
    std::cout << "  [J] names that differ in capital letters" << std::endl;
    for (const SyncMode mode : { SyncMode::PushMirror, SyncMode::PullMirror }) {
        for (const bool empty : { true, false }) {
            const fs::path base = freshDir("case");
            const fs::path from = base / (mode == SyncMode::PushMirror ? "local" : "shared");
            const fs::path to = base / (mode == SyncMode::PushMirror ? "shared" : "local");
            fs::create_directories(from / "Photos");
            if (!empty) put(from / "Photos" / "new.txt", "new");
            put(to / "photos" / "old.txt", "old");
            put(from / "Readme.txt", "new words");
            put(to / "README.txt", "old");
            put(from / "z.txt", "z");
            put(to / "extra.txt", "x");
            const bool ignoresCase = fs::exists(to / "PHOTOS");
            Wire w;
            w.host.setHostFolder((base / "shared").string(), "", w.sendToViewer);
            w.preview(base / "local", mode, true);
            const uint32_t skipped = w.viewer.metrics().skippedCount;
            TEST_ASSERT(w.viewer.startSync());
            w.run();
            const SyncStatus s = w.viewer.status();
            if (ignoresCase) {
                TEST_ASSERT(s.state == SyncState::Completed && skipped == 2);
                TEST_ASSERT(s.copiedCount == 1 && s.deletedCount == 1 && s.failedCount == 0);
                TEST_ASSERT(tree(to) == (std::map<std::string, std::string>{
                    { "photos", "<dir>" }, { "photos/old.txt", "old" }, { "README.txt", "old" }, { "z.txt", "z" } }));
            } else {
                TEST_ASSERT(s.state == SyncState::Completed && tree(to) == tree(from));
            }
            std::error_code ec;
            fs::remove_all(base, ec);
        }
    }
}

// What counts is the disk that is written to, which the host reports for its own
void caseMattersAtTheTarget() {
    std::cout << "  [J] the host's disk decides about capital letters" << std::endl;
    const fs::path base = freshDir("case2");
    put(base / "local" / "Photos" / "x.txt", "x");
    put(base / "local" / "only.txt", "o");
    for (const uint8_t ignoresCase : { uint8_t(1), uint8_t(0) }) {
        FileSyncManager viewer;
        const uint32_t id = viewer.beginPreview((base / "local").string(), "", SyncMode::PushMirror, true);
        SyncScanRespPayload resp;
        resp.scanId = id;
        resp.ignoresCase = ignoresCase;
        resp.entries = { { "gone.txt", 1, 1, 0 }, { "photos", 0, 1, 1 }, { "photos/y.txt", 1, 1, 0 } };
        std::vector<uint8_t> buf;
        serializeSyncScanResp(resp, buf);
        SyncScanRespPayload arrived;
        TEST_ASSERT(deserializeSyncScanResp(buf.data(), buf.size(), arrived));
        viewer.handleScanResp(arrived);
        viewer.runLocalScan(id);
        const SyncMetrics m = viewer.metrics();
        if (ignoresCase) TEST_ASSERT(m.newCount == 1 && m.delCount == 1 && m.skippedCount == 1);
        else TEST_ASSERT(m.newCount == 3 && m.delCount == 3 && m.skippedCount == 0);
    }
    std::error_code ec;
    fs::remove_all(base, ec);
}

// Makes an empty folder tell capitals apart. Linux disks do; Windows can be asked to, folder by folder.
bool tellCapitalsApart(const fs::path& dir) {
#if defined(_WIN32)
    HANDLE h = CreateFileW(dir.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    ULONG on = 1;
    if (h != INVALID_HANDLE_VALUE) {
        SetFileInformationByHandle(h, static_cast<FILE_INFO_BY_HANDLE_CLASS>(23), &on, sizeof(on));   // FileCaseSensitiveInfo
        CloseHandle(h);
    }
#endif
    put(dir / "probe", "1");
    std::error_code ec;
    const bool apart = !fs::exists(dir / "PROBE", ec);
    fs::remove(dir / "probe", ec);
    return apart;
}

// A target with no name in it to test: its disk is still told apart from one that ignores case
void caseOfAnEmptyTarget() {
    std::cout << "  [J] capital letters and an empty target" << std::endl;
    for (const char* name : { "Target", "123", "link" }) {
        for (const bool wanted : { false, true }) {
            const fs::path base = freshDir("emptycase");
            fs::path root = base / name;
            const fs::path real = has(name, "link") ? base / "456" : root;
            fs::create_directories(real);
            const bool apart = wanted ? tellCapitalsApart(real) : !fs::exists(base / "SHARED");
            if (real != root) TEST_ASSERT(linkDir(real, root));
            put(real / "1.2", "no letter in this name");
            FileSyncManager host;
            host.setLocalRoot(root.string());
            SyncScanRespPayload scan;
            TEST_ASSERT(host.handleScanReqHost({ 1, "", 0x01 | SYNC_SCAN_FLAG_CHECKED }, scan) && scan.entries.size() == 1);
            TEST_ASSERT(scan.ignoresCase == (apart ? 0 : 1));
            std::error_code ec;
            if (real != root) fs::remove(root, ec);
            fs::remove_all(base, ec);
        }
    }
    for (const SyncMode mode : { SyncMode::PushMirror, SyncMode::PullMirror }) {   // the first sync brings everything
        const fs::path base = freshDir("firstcase");
        const fs::path from = base / (mode == SyncMode::PushMirror ? "local" : "shared");
        const fs::path to = base / (mode == SyncMode::PushMirror ? "shared" : "local");
        if (tellCapitalsApart(from) && tellCapitalsApart(to)) {
            put(from / "Makefile", "one");
            put(from / "makefile", "two");
            put(from / "Sub" / "x.txt", "x");
            put(from / "sub" / "y.txt", "y");
            Wire w;
            w.host.setHostFolder((base / "shared").string(), "", w.sendToViewer);
            w.preview(base / "local", mode, true);
            TEST_ASSERT(w.viewer.metrics().skippedCount == 0);
            w.viewer.startSync();
            w.run();
            TEST_ASSERT(w.viewer.syncState() == SyncState::Completed && tree(to) == tree(from) && tree(from).size() == 6);
        } else {
            std::cout << "  [J] this disk cannot tell capitals apart: that part was not tested" << std::endl;
        }
        std::error_code ec;
        fs::remove_all(base, ec);
    }
}

// A path longer than any desk can list comes from a hostile host: left out and counted, before it can use up the memory
void absurdlyLongPaths() {
    std::cout << "  [J] very long paths" << std::endl;
    std::string deep = "a";
    while (deep.size() < 65000) deep += "/a";
    const fs::path base = freshDir("deep");
    FileSyncManager viewer;
    const uint32_t id = viewer.beginPreview((base / "local").string(), "", SyncMode::PushMirror, true);
    SyncScanRespPayload resp;
    resp.scanId = id;
    resp.entries = { { deep + "2", 0, 1, 2 }, { deep + "3", 0, 1, 3 }, { "gone.txt", 1, 1, 0 }, { std::string(4096, 'n'), 1, 1, 0 } };
    viewer.handleScanResp(resp);
    viewer.runLocalScan(id);
    TEST_ASSERT(viewer.remoteEntries().size() == 2 && viewer.metrics().skippedCount == 2 && viewer.metrics().delCount == 2);
    std::error_code ec;
    fs::remove_all(base, ec);
}

// Reading a big old file on a slow disk is not silence: the host says that it is still at work
void hashingHostIsNotSilent() {
    std::cout << "  [J] a host that hashes slowly" << std::endl;
    const fs::path base = freshDir("slowhash");
    put(base / "local" / "big.bin", std::string(6 * FileSyncManager::SYNC_BLOCK_SIZE, 'n'));
    put(base / "shared" / "big.bin", std::string(6 * FileSyncManager::SYNC_BLOCK_SIZE, 'o'));
    shiftTime(base / "shared" / "big.bin", -500);
    Wire w;
    w.host.setHostFolder((base / "shared").string(), "", w.sendToViewer);
    w.preview(base / "local", SyncMode::PushMirror, false);
    TEST_ASSERT(w.viewer.startSync());
    int calls = 0;
    w.host.setKeepGoing([&] {
        if (++calls == 1) std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        return true;
    });
    w.viewer.pumpOutgoingSync(w.sendToHost, 4);
    w.deliverToHost();
    TEST_ASSERT(calls == 7 && w.toViewer.size() == 2 && w.toViewer.back().first == PacketType::SYNC_HASH_RESP);
    SyncStatusUpdatePayload s;
    TEST_ASSERT(w.toViewer.front().first == PacketType::SYNC_STATUS_UPDATE &&
                deserializeSyncStatusUpdate(w.toViewer.front().second.data(), w.toViewer.front().second.size(), s));
    TEST_ASSERT(s.syncState == static_cast<uint8_t>(SyncState::Syncing) && w.viewer.handleStatusUpdate(s));
    w.run();
    TEST_ASSERT(w.viewer.syncState() == SyncState::Completed && tree(base / "shared") == tree(base / "local"));
    std::error_code ec;
    fs::remove_all(base, ec);
}

// A synced folder that is itself a link, on either side: it is opened by following it, the items in it are not
void rootIsALink() {
    std::cout << "  [J] a synced folder that is itself a link" << std::endl;
    for (const SyncMode mode : { SyncMode::PushMirror, SyncMode::PullMirror }) {
        const fs::path base = freshDir("linkroot");
        TEST_ASSERT(linkDir(base / "local", base / "l") && linkDir(base / "shared", base / "s"));
        const fs::path from = base / (mode == SyncMode::PushMirror ? "local" : "shared");
        const fs::path to = base / (mode == SyncMode::PushMirror ? "shared" : "local");
        put(from / "n" / "new.txt", "new");
        put(from / "doc.txt", "newer words");
        put(to / "doc.txt", "old");
        shiftTime(to / "doc.txt", -500);
        put(to / "extra.txt", "x");
        put(to / "old" / "one.txt", "1");
        Wire w;
        w.host.setHostFolder((base / "s").string(), "", w.sendToViewer);
        w.preview(base / "l", mode, true);
        TEST_ASSERT(w.viewer.startSync());
        w.run();
        const SyncStatus s = w.viewer.status();
        TEST_ASSERT(s.state == SyncState::Completed && s.copiedCount == 2 && s.deletedCount == 3 && s.failedCount == 0);
        TEST_ASSERT(tree(to) == tree(from) && tree(from).size() == 3);
        std::error_code ec;
        fs::remove(base / "l", ec);
        fs::remove(base / "s", ec);
        fs::remove_all(base, ec);
    }
}

// A folder with something in it that sync skips cannot go, so it is not offered; what can go still goes
void foldersHoldingSkippedNamesStay() {
    std::cout << "  [J] folders that hold a skipped name" << std::endl;
    for (const SyncMode mode : { SyncMode::PushMirror, SyncMode::PullMirror }) {
        const fs::path base = freshDir("holds");
        const fs::path to = base / (mode == SyncMode::PushMirror ? "shared" : "local");
        put(to / "dir" / "in" / "x..y", "odd");
        put(to / "dir" / "in" / "a.txt", "a");
        put(to / "dir" / "b.txt", "b");
        put(to / "other" / "c.txt", "c");
        Wire w;
        w.host.setHostFolder((base / "shared").string(), "", w.sendToViewer);
        w.preview(base / "local", mode, true);
        TEST_ASSERT(w.viewer.metrics().delCount == 4 && w.viewer.metrics().skippedCount == 1);
        TEST_ASSERT(w.viewer.startSync());
        w.run();
        const SyncStatus s = w.viewer.status();
        TEST_ASSERT(s.state == SyncState::Completed && s.deletedCount == 4 && s.failedCount == 0);
        TEST_ASSERT(tree(to) == (std::map<std::string, std::string>{ { "dir", "<dir>" }, { "dir/in", "<dir>" }, { "dir/in/x..y", "odd" } }));
        std::error_code ec;
        fs::remove_all(base, ec);
    }
}

// Deletes on this desk go a few per turn of the session loop, and stopping between turns is reported as it is
void deletesComeInPortions() {
    std::cout << "  [J] deletes in portions" << std::endl;
    enum class End { Run, Cancel, OneFails };
    for (const End end : { End::Run, End::Cancel, End::OneFails }) {
        const fs::path base = freshDir("portions");
        const fs::path local = base / "local";
        for (int i = 0; i < 99; ++i) put(local / "d" / ("f" + std::to_string(i)), "x");
        put(local / "odd.txt", "x");
        put(base / "shared" / "a.txt", "alpha");
        Wire w;
        w.host.setHostFolder((base / "shared").string(), "", w.sendToViewer);
        w.preview(local, SyncMode::PullMirror, true);
        TEST_ASSERT(w.viewer.metrics().delCount == 101 && w.viewer.startSync());
        if (end == End::OneFails) put(local / "odd.txt", "edited after the preview");
        uint32_t most = 0;
        for (int i = 0; i < 400 && w.viewer.syncState() == SyncState::Syncing; ++i) {
            const uint32_t before = w.viewer.status().deletedCount;
            w.step();
            most = std::max(most, w.viewer.status().deletedCount - before);
            if (end == End::Cancel && most > 0) {
                TEST_ASSERT(w.viewer.syncState() == SyncState::Syncing);
                w.viewer.cancelSync();
            }
        }
        const SyncStatus s = w.viewer.status();
        TEST_ASSERT(most > 0 && most <= 20);
        TEST_ASSERT(s.copiedCount == 1);
        if (end == End::Run) {
            TEST_ASSERT(s.state == SyncState::Completed && s.deletedCount == 101 && tree(local).size() == 1);
        } else if (end == End::Cancel) {
            const auto left = tree(local).size();                        // a.txt came, and what is not deleted yet
            TEST_ASSERT(s.state == SyncState::Cancelled && s.deletedCount == 102 - left && left > 50);
            for (int i = 0; i < 5; ++i) w.step();
            TEST_ASSERT(tree(local).size() == left);
        } else {
            TEST_ASSERT(s.state == SyncState::Failed && s.failedCount == 1 && s.deletedCount == 100);
            TEST_ASSERT(has(s.errorMessage, "odd.txt") && !has(s.errorMessage, "Nothing was deleted"));
            TEST_ASSERT(tree(local).size() == 2);
        }
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    Pair p("portions2");                                                 // the connection ends in the middle
    for (int i = 0; i < 800; ++i) put(p.local / ("f" + std::to_string(i)), "x");
    TEST_ASSERT(p.preview(SyncMode::PullMirror, true) == SyncState::DiffReady);
    TEST_ASSERT(p.start(SyncMode::PullMirror, true));
    TEST_ASSERT(waitFor([&] { return p.status().deletedCount > 0; }, 5000));
    p.host.disconnectHostClient();
    const SyncStatus s = p.finish();
    TEST_ASSERT(s.state == SyncState::Failed && has(s.errorMessage, "connection"));
    const auto left = tree(p.local).size();
    TEST_ASSERT(left > 0 && s.deletedCount == 800 - left);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    TEST_ASSERT(tree(p.local).size() == left);
}

// New folders on this desk are made a few per turn too: thousands at once held up the session loop for seconds
void foldersComeInPortions() {
    std::cout << "  [J] new folders in portions" << std::endl;
    enum class End { Run, Cancel, Disconnect, OneFails };
    for (const End end : { End::Run, End::Cancel, End::Disconnect, End::OneFails }) {
        const fs::path base = freshDir("folders");
        const fs::path local = base / "local", shared = base / "shared";
        for (int i = 0; i < 50; ++i) fs::create_directories(shared / ("d" + std::to_string(i)) / "in");
        put(shared / "d7" / "in" / "x.txt", "x");
        put(local / "extra.txt", "x");
        Wire w;
        w.host.setHostFolder(shared.string(), "", w.sendToViewer);
        w.preview(local, SyncMode::PullMirror, true);
        TEST_ASSERT(w.viewer.metrics().newCount == 101 && w.viewer.metrics().delCount == 1);
        if (end == End::OneFails) put(local / "d9", "made after the preview");
        size_t before = tree(local).size(), most = 0;
        TEST_ASSERT(w.viewer.startSync());
        for (int i = 0; i < 400 && w.viewer.syncState() == SyncState::Syncing; ++i) {
            w.step();
            const size_t now = tree(local).size();
            most = std::max(most, now - std::min(before, now));
            before = now;
            if (end == End::Cancel) w.viewer.cancelSync();
            if (end == End::Disconnect) w.viewer.failSync("The connection ended.");
        }
        const SyncStatus s = w.viewer.status();
        TEST_ASSERT(most > 0 && most <= 20);
        if (end == End::Run) {
            TEST_ASSERT(s.state == SyncState::Completed && s.copiedCount == 1 && s.deletedCount == 1 && s.filesCompleted == 102);
            TEST_ASSERT(tree(local) == tree(shared));
        } else if (end == End::OneFails) {
            TEST_ASSERT(s.state == SyncState::Failed && has(s.errorMessage, "d9") && has(s.errorMessage, "Nothing was deleted"));
            TEST_ASSERT(get(local / "d9") == "made after the preview" && fs::exists(local / "extra.txt"));
        } else {
            TEST_ASSERT(s.state == (end == End::Cancel ? SyncState::Cancelled : SyncState::Failed));
            for (int i = 0; i < 5; ++i) w.step();
            TEST_ASSERT(tree(local).size() == before && before < 50 && fs::exists(local / "extra.txt"));
        }
        std::error_code ec;
        fs::remove_all(base, ec);
    }
}

// The viewer applies a pull on its session loop, so it must never copy an old file there: a requested file comes whole
void pullsNeverCopyTheOldFile() {
    std::cout << "  [J] a pull never copies the old file" << std::endl;
    for (const bool honest : { true, false }) {
        const fs::path base = freshDir("whole");
        const size_t block = FileSyncManager::SYNC_BLOCK_SIZE;
        const std::string old(10 * block, 'b');
        std::string text = old;
        text.back() = 'c';                                               // only the last block differs
        put(base / "shared" / "big.bin", text);
        put(base / "local" / "big.bin", old);
        shiftTime(base / "local" / "big.bin", -500);
        Wire w;
        w.host.setHostFolder((base / "shared").string(), "", w.sendToViewer);
        w.preview(base / "local", SyncMode::PullMirror, false);
        int copying = 0;
        w.viewer.setKeepGoing([&] { ++copying; return true; });          // asked for every part of an old file that is copied
        TEST_ASSERT(w.viewer.startSync());
        uint32_t blocks = 0;
        for (int i = 0; i < 100 && w.viewer.syncState() == SyncState::Syncing; ++i) {
            w.viewer.pumpOutgoingSync(w.sendToHost, 4);
            w.deliverToHost();
            w.host.pumpOutgoingSync(w.sendToViewer, 4);
            for (auto& [t, p] : w.toViewer) {
                SyncDeltaBlockPayload b;
                if (t != PacketType::SYNC_DELTA_BLOCK || !deserializeSyncDeltaBlock(p.data(), p.size(), b)) continue;
                ++blocks;
                TEST_ASSERT(b.totalBlocks == 10);
                if (!honest) b.totalBlocks = 1;                          // "the rest is as you have it"
                serializeSyncDeltaBlock(b, p);
            }
            w.deliverToViewer();
        }
        TEST_ASSERT(copying == 0 && blocks > 0);
        TEST_ASSERT(w.viewer.syncState() == (honest ? SyncState::Completed : SyncState::Failed));
        TEST_ASSERT(get(base / "local" / "big.bin") == (honest ? text : old) && tree(base / "local").size() == 1);
        std::error_code ec;
        fs::remove_all(base, ec);
    }
}

// A slow host: the viewer keeps only so much file data on its way, and the host shows that it is still at work
void blocksWaitForTheHost() {
    std::cout << "  [J] file data waits for a slow host" << std::endl;
    const fs::path base = freshDir("window");
    const size_t block = FileSyncManager::SYNC_BLOCK_SIZE;
    std::string text(200 * block, 'b');
    put(base / "shared" / "big.bin", text);
    std::fill(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(160 * block), 'c');
    put(base / "local" / "big.bin", text);
    shiftTime(base / "shared" / "big.bin", -500);
    Wire w;
    w.host.setHostFolder((base / "shared").string(), "", w.sendToViewer);
    w.preview(base / "local", SyncMode::PushMirror, false);
    TEST_ASSERT(w.viewer.startSync());
    w.viewer.pumpOutgoingSync(w.sendToHost, 4);
    w.deliverToHost();
    w.deliverToViewer();                                                 // the host's hashes are in
    for (int i = 0; i < 200; ++i) w.viewer.pumpOutgoingSync(w.sendToHost, 4);
    TEST_ASSERT(!w.toHost.empty() && w.toHost.size() <= 64);
    int calls = 0;
    bool told = false;
    w.host.setKeepGoing([&] {                                            // asked while the old file is being copied
        if (++calls == 1) std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        if (calls == 2) told = !w.toViewer.empty() && w.toViewer[0].first == PacketType::SYNC_STATUS_UPDATE;
        return true;
    });
    w.deliverToHost();
    TEST_ASSERT(calls > 1 && told);
    w.deliverToViewer();
    w.run();
    TEST_ASSERT(w.viewer.syncState() == SyncState::Completed && get(base / "shared" / "big.bin") == text);
    std::error_code ec;
    fs::remove_all(base, ec);
}

// Many small files do not each wait for a round trip, and never fill the 128 packets a host queues
void smallFilesGoTogether() {
    std::cout << "  [J] small files go together" << std::endl;
    const fs::path base = freshDir("small");
    for (int i = 0; i < 100; ++i) put(base / "local" / ("n" + std::to_string(i)), std::string(100 + i, 's'));
    const std::string big(3 * 1024 * 1024, 'g');
    put(base / "local" / "n50big", big + "new");
    put(base / "shared" / "n50big", big);
    shiftTime(base / "shared" / "n50big", -500);
    Wire w;
    w.host.setHostFolder((base / "shared").string(), "", w.sendToViewer);
    w.preview(base / "local", SyncMode::PushMirror, false);
    TEST_ASSERT(w.viewer.startSync());
    size_t most = 0;
    int trips = 0;
    bool bigAlone = true;
    for (; trips < 400 && w.viewer.syncState() == SyncState::Syncing; ++trips) {
        for (int i = 0; i < 10; ++i) w.viewer.pumpOutgoingSync(w.sendToHost, 4);
        most = std::max(most, w.toHost.size());
        for (size_t i = 0; i < w.toHost.size(); ++i) {
            SyncHashReqPayload q;
            if (w.toHost[i].first != PacketType::SYNC_HASH_REQ || !deserializeSyncHashReq(w.toHost[i].second.data(), w.toHost[i].second.size(), q)) continue;
            if (q.relativePath == "n50big") for (size_t k = i + 1; k < w.toHost.size(); ++k) bigAlone = bigAlone && w.toHost[k].first != PacketType::SYNC_DELTA_BLOCK;
        }
        w.deliverToHost();
        w.deliverToViewer();
    }
    TEST_ASSERT(w.viewer.syncState() == SyncState::Completed && w.viewer.status().copiedCount == 101);
    TEST_ASSERT(trips < 60 && most < 128 && bigAlone);
    TEST_ASSERT(tree(base / "shared") == tree(base / "local") && get(base / "shared" / "n50big") == big + "new");
    std::error_code ec;
    fs::remove_all(base, ec);
}

// The host's reader takes input whatever the sync worker is busy with, and drops an oversized packet unread
void readerNeverWaits() {
    std::cout << "  [J] the host reads on while sync is busy" << std::endl;
    Pair p("reader");
    put(p.shared / "big.bin", "x");
    fs::resize_file(p.shared / "big.bin", 64u * 1024 * 1024);
    FileSyncManager& viewer = p.viewer.fileSyncManager();

    std::vector<uint8_t> buf;
    serializeSyncScanReq({ viewer.beginPreview(p.local.string(), "", SyncMode::PushMirror, false), "", 0x01 | SYNC_SCAN_FLAG_CHECKED }, buf);
    std::vector<uint8_t> padded = buf;
    padded.resize(200 * 1024);
    TEST_ASSERT(p.viewer.sendViewerPacketForTest(PacketType::SYNC_SCAN_REQ, padded));
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    TEST_ASSERT(viewer.remoteEntries().empty());
    TEST_ASSERT(p.viewer.sendViewerPacketForTest(PacketType::SYNC_SCAN_REQ, buf));
    TEST_ASSERT(waitFor([&] { return viewer.remoteEntries().size() == 1; }, 5000));

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<std::array<uint8_t, 32>> hashes;
    TEST_ASSERT(FileSyncManager::computeBlockHashes((p.shared / "big.bin").string(), 64u * 1024 * 1024, hashes));
    const auto one = std::chrono::steady_clock::now() - t0;
    for (uint32_t i = 1; i <= 100; ++i) {                                // more work than the host used to queue
        SyncHashReqPayload h;
        h.syncId = 9;
        h.fileId = i;
        h.relativePath = "big.bin";
        serializeSyncHashReq(h, buf);
        TEST_ASSERT(p.viewer.sendViewerPacketForTest(PacketType::SYNC_HASH_REQ, buf));
    }
    const auto t1 = std::chrono::steady_clock::now();
    TEST_ASSERT(p.viewer.sendChatMessage("still there?"));
    TEST_ASSERT(waitFor([&] { return p.host.unreadChatCount() > 0; }, 60000));
    const auto took = std::chrono::steady_clock::now() - t1;
    std::cout << "  [J] one hash " << std::chrono::duration_cast<std::chrono::milliseconds>(one).count() << " ms, message read after "
              << std::chrono::duration_cast<std::chrono::milliseconds>(took).count() << " ms" << std::endl;
    TEST_ASSERT(took < one * 12);
    p.viewer.disconnectViewer();
}

#if !defined(_WIN32)
// The staging file holds what the user's file will hold, so others may not read it either
void privateFilesStayPrivate() {
    std::cout << "  [J] staging files of private files" << std::endl;
    const mode_t oldMask = umask(022);
    for (const bool partly : { true, false }) {
        const fs::path base = freshDir("private");
        const size_t half = 10 * FileSyncManager::SYNC_BLOCK_SIZE;
        const std::string text = std::string(half, 'n') + std::string(half, 's');
        put(base / "local" / "secret.bin", text);
        put(base / "local" / "new.txt", "new");
        const fs::path secret = base / "shared" / "secret.bin";
        put(secret, partly ? std::string(half, 'o') + std::string(half, 's') : "old");
        shiftTime(secret, -500);
        const fs::perms mine = fs::perms::owner_read | fs::perms::owner_write;
        fs::permissions(secret, mine);
        Wire w;
        w.host.setHostFolder((base / "shared").string(), "", w.sendToViewer);
        w.preview(base / "local", SyncMode::PushMirror, false);
        int seen = 0;
        bool open = false;
        auto look = [&] {
            std::error_code ec;
            const fs::file_status st = fs::status(base / "shared" / "secret.bin.part", ec);
            if (!fs::is_regular_file(st)) return true;
            ++seen;
            if (st.permissions() != mine) open = true;
            return true;
        };
        w.host.setKeepGoing(look);
        TEST_ASSERT(w.viewer.startSync());
        for (int i = 0; i < 400 && w.viewer.syncState() == SyncState::Syncing; ++i) { w.step(); look(); }
        TEST_ASSERT(seen > 0 && !open);
        TEST_ASSERT(w.viewer.syncState() == SyncState::Completed && get(secret) == text);
        TEST_ASSERT(fs::status(secret).permissions() == mine);
        TEST_ASSERT(fs::status(base / "shared" / "new.txt").permissions() == fs::status(base / "local" / "new.txt").permissions());
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    umask(oldMask);
}
#endif

#if defined(_WIN32)
// Another file takes the item's name while it is being checked and deleted: that file is never the one that goes
void swapDuringDelete() {
    std::cout << "  [J] a file swapped in during a delete" << std::endl;
    const fs::path base = freshDir("swap");
    const fs::path extra = base / "shared" / "extra.txt", other = base / "other.txt";
    FileSyncManager host;
    host.setLocalRoot((base / "shared").string());
    int lost = 0, deleted = 0;
    for (int i = 0; i < 500; ++i) {
        put(extra, "x");
        put(other, "precious");
        const uint64_t mtime = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::file_clock::to_sys(fs::last_write_time(extra)).time_since_epoch()).count());
        std::atomic<bool> go{ false };
        std::thread swap([&] {
            while (!go.load()) {}
            const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(i * 5);
            while (std::chrono::steady_clock::now() < until) {}
            MoveFileExW(other.c_str(), extra.c_str(), MOVEFILE_REPLACE_EXISTING);
        });
        go.store(true);
        if (act(host, SyncActionType::DeleteFile, "extra.txt", { 1, 1, 1, mtime }).statusCode == 0) ++deleted;
        swap.join();
        if (get(extra) != "precious" && get(other) != "precious") ++lost;
    }
    std::cout << "  [J] " << deleted << " of 500 deletes came before the swap, " << lost << " deleted the wrong file" << std::endl;
    TEST_ASSERT(lost == 0 && deleted > 0);
    host.reset();
    std::error_code ec;
    fs::remove_all(base, ec);
}

// The \\?\ form takes a name as it is, so it can end in a dot or a space
std::wstring rawPath(const fs::path& p) { return L"\\\\?\\" + fs::path(p).make_preferred().wstring(); }
void putRaw(const fs::path& p, const std::string& text) {
    HANDLE h = CreateFileW(rawPath(p).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    TEST_ASSERT(h != INVALID_HANDLE_VALUE);
    DWORD n = 0;
    WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &n, nullptr);
    CloseHandle(h);
}
bool rawExists(const fs::path& p) { return GetFileAttributesW(rawPath(p).c_str()) != INVALID_FILE_ATTRIBUTES; }

// Two listed names can open one file ("foo." opens "foo"): nothing may be deleted or replaced through the wrong one
void namesThatOpenAnotherFile() {
    std::cout << "  [J] names that open another file" << std::endl;
    for (const SyncMode mode : { SyncMode::PushMirror, SyncMode::PullMirror }) {
        const fs::path base = freshDir("alias");
        const fs::path from = base / (mode == SyncMode::PushMirror ? "local" : "shared");
        const fs::path to = base / (mode == SyncMode::PushMirror ? "shared" : "local");
        for (const char* same : { "foo", "bar", "dir/x.txt" }) {
            put(from / same, "keep me");
            put(to / same, "keep me");
            sameTime(from / same, to / same);
        }
        putRaw(to / "foo.", "odd");
        putRaw(to / "bar ", "odd");
        TEST_ASSERT(CreateDirectoryW(rawPath(to / "dir.").c_str(), nullptr) != 0);
        putRaw(to / "dir." / "x.txt", "odd");
        Wire w;
        w.host.setHostFolder((base / "shared").string(), "", w.sendToViewer);
        w.preview(base / "local", mode, true);
        TEST_ASSERT(w.viewer.metrics().delCount == 0 && w.viewer.metrics().skippedCount == 3);
        TEST_ASSERT(w.viewer.startSync());
        w.run();
        TEST_ASSERT(w.viewer.status().deletedCount == 0);
        TEST_ASSERT(get(to / "foo") == "keep me" && get(to / "bar") == "keep me" && get(to / "dir" / "x.txt") == "keep me");
        TEST_ASSERT(rawExists(to / "foo.") && rawExists(to / "bar ") && rawExists(to / "dir." / "x.txt"));
        for (const wchar_t* odd : { L"foo.", L"bar ", L"dir.\\x.txt" }) DeleteFileW(rawPath(to / odd).c_str());
        RemoveDirectoryW(rawPath(to / "dir.").c_str());
        std::error_code ec;
        fs::remove_all(base, ec);
    }

    // Straight at the host, with what the preview would have seen: only the item's own name may reach it
    const fs::path base = freshDir("alias2");
    const fs::path shared = base / "shared";
    const fs::path file = shared / "LongFileName.txt", folder = shared / "LongFolderName";
    put(file, "precious");
    fs::create_directories(folder);
    FileSyncManager host;
    host.setLocalRoot(shared.string());
    const uint64_t size = fs::file_size(file);
    const uint64_t mtime = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::file_clock::to_sys(fs::last_write_time(file)).time_since_epoch()).count());
    const SyncExpect seen{ 1, 1, size, mtime };
    auto shortName = [](const fs::path& p) {
        wchar_t buf[MAX_PATH] = {};
        GetShortPathNameW(p.c_str(), buf, MAX_PATH);
        return fs::path(buf).filename().string();
    };
    std::vector<std::string> fileNames = { "LONGFILENAME.TXT", "LongFileName.txt.", "LongFileName.txt " };
    std::vector<std::string> folderNames = { "LONGFOLDERNAME", "LongFolderName.", "LongFolderName " };
    if (shortName(file) != "LongFileName.txt") {
        fileNames.push_back(shortName(file));
        folderNames.push_back(shortName(folder));
    } else {
        std::cout << "  [J] this disk makes no 8.3 names: that part was not tested" << std::endl;
    }
    for (const std::string& name : fileNames) {
        TEST_ASSERT(act(host, SyncActionType::DeleteFile, name, seen).statusCode != 0);
        TEST_ASSERT(get(file) == "precious");
        put(file, "precious");
        fs::last_write_time(file, std::chrono::file_clock::from_sys(std::chrono::sys_seconds(std::chrono::seconds(mtime))));
        TEST_ASSERT(act(host, SyncActionType::RequestFile, name, seen).statusCode != 0);

        SyncHashReqPayload h;
        h.syncId = 9;
        h.fileId = 12;
        h.relativePath = name;
        h.target = seen;
        SyncHashRespPayload ha;
        host.handleHashReqHost(h, ha);
        SyncDeltaBlockPayload b;
        b.syncId = 9;
        b.fileId = 12;
        b.totalFileSize = 4;
        b.totalBlocks = 1;
        b.blockData = { 'e', 'v', 'i', 'l' };
        b.blockHash = CryptoUtils::sha256(b.blockData.data(), b.blockData.size());
        TEST_ASSERT(!host.handleDeltaBlock(b));
        TEST_ASSERT(get(file) == "precious");
        put(file, "precious");
        fs::last_write_time(file, std::chrono::file_clock::from_sys(std::chrono::sys_seconds(std::chrono::seconds(mtime))));
    }
    for (const std::string& name : folderNames) {
        TEST_ASSERT(act(host, SyncActionType::CreateDir, name).statusCode != 0);
        TEST_ASSERT(act(host, SyncActionType::CreateDir, name + "/inner").statusCode != 0 && !fs::exists(folder / "inner"));
        TEST_ASSERT(act(host, SyncActionType::DeleteDir, name).statusCode != 0 && fs::exists(folder));
        fs::create_directories(folder);
    }
    for (const char* name : { "made.", "made ", "made./x", "LongFolderName/NUL" }) {
        TEST_ASSERT(act(host, SyncActionType::CreateDir, name).statusCode != 0 || fs::is_directory(shared / name));
    }
    TEST_ASSERT(!fs::exists(shared / "made"));

    // By its own name everything still works
    TEST_ASSERT(act(host, SyncActionType::RequestFile, "LongFileName.txt", seen).statusCode == 0);
    TEST_ASSERT(act(host, SyncActionType::DeleteFile, "LongFileName.txt", seen).statusCode == 0 && !fs::exists(file));
    std::error_code ec;
    fs::remove_all(folder / "NUL", ec);
    TEST_ASSERT(act(host, SyncActionType::DeleteDir, "LongFolderName").statusCode == 0 && !fs::exists(folder));
    host.reset();
    fs::remove_all(base, ec);
}
#endif

// The host's long jobs end when its session does, and a big changed file holds up neither side
void longWorkCanStopAndDoesNotBlock() {
    std::cout << "  [J] long scans, hashes and copies" << std::endl;
    {
        const fs::path base = freshDir("stop");
        const fs::path shared = base / "shared";
        for (int i = 0; i < 300; ++i) put(shared / ("f" + std::to_string(i)), "x");
        put(shared / "huge.bin", "x");
        fs::resize_file(shared / "huge.bin", 32u * 1024 * 1024);
        FileSyncManager host;
        host.setLocalRoot(shared.string());
        int calls = 0;
        host.setKeepGoing([&] { return ++calls < 20; });
        SyncScanRespPayload scan;
        TEST_ASSERT(!host.handleScanReqHost({ 1, "", 0x01 | SYNC_SCAN_FLAG_CHECKED }, scan) && scan.entries.empty());
        TEST_ASSERT(calls == 20);
        calls = 0;
        SyncHashReqPayload h;
        h.syncId = 9;
        h.fileId = 3;
        h.relativePath = "huge.bin";
        SyncHashRespPayload ha;
        host.handleHashReqHost(h, ha);
        TEST_ASSERT(calls == 20 && ha.blockHashes.empty());
        // Told to stop, it does not open the file at all: Windows can take a second to close a big one. Asked
        // before the open, so a file that is not there still asks.
        std::vector<std::array<uint8_t, 32>> none;
        calls = 0;
        TEST_ASSERT(!FileSyncManager::computeBlockHashes((shared / "gone").string(), 100, none, [&] { ++calls; return false; }));
        TEST_ASSERT(calls == 1);
        host.reset();
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    for (const bool stop : { false, true }) {
        const fs::path base = freshDir("bigchange");
        const fs::path local = base / "local" / "big.bin", shared = base / "shared" / "big.bin";
        std::string text(40u * 1024 * 1024, 'b');
        put(shared, text);
        text.back() = 'c';                                               // only the last block differs
        put(local, text);
        shiftTime(shared, -500);
        Wire w;
        w.host.setHostFolder((base / "shared").string(), "", w.sendToViewer);
        w.preview(base / "local", SyncMode::PushMirror, false);
        TEST_ASSERT(w.viewer.startSync());
        w.viewer.pumpOutgoingSync(w.sendToHost, 4);
        w.deliverToHost();
        w.deliverToViewer();                                             // the host's hashes are in
        w.viewer.pumpOutgoingSync(w.sendToHost, 4);
        TEST_ASSERT(w.toHost.empty() && w.viewer.syncState() == SyncState::Syncing);   // one turn compares only a part
        for (int i = 0; i < 400 && w.toHost.empty(); ++i) w.viewer.pumpOutgoingSync(w.sendToHost, 4);
        TEST_ASSERT(w.toHost.size() == 1 && w.toHost[0].first == PacketType::SYNC_DELTA_BLOCK);

        int calls = 0;
        bool free = false;
        std::future<void> other;
        w.host.setKeepGoing([&] {                                        // asked while the old file is being copied
            if (++calls == 1) {
                other = std::async(std::launch::async, [&] { w.host.status(); });
                free = other.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
            }
            return !stop;
        });
        w.deliverToHost();
        TEST_ASSERT(calls > 0 && free);
        w.deliverToViewer();
        w.run();
        TEST_ASSERT(w.viewer.syncState() == (stop ? SyncState::Failed : SyncState::Completed));
        TEST_ASSERT((get(shared) == text) == !stop);
        TEST_ASSERT(tree(base / "shared").size() == 1);
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    {   // the same through a real session: disconnecting does not wait for a 2 GB hash
        Pair p("hashstop");
        const uint64_t bytes = 2047ull * 1024 * 1024;
        put(p.shared / "huge.bin", "x");
        fs::resize_file(p.shared / "huge.bin", bytes);
        put(p.local / "huge.bin", "small");
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<std::array<uint8_t, 32>> hashes;
        TEST_ASSERT(FileSyncManager::computeBlockHashes((p.shared / "huge.bin").string(), bytes, hashes));
        const auto whole = std::chrono::steady_clock::now() - t0;
        const auto i0 = std::chrono::steady_clock::now();
        p.host.disconnectHostClient();                                   // what ending an idle session costs on this machine
        const auto idle = std::chrono::steady_clock::now() - i0;
        p.viewer.disconnectViewer();
        p.connect();
        TEST_ASSERT(p.preview(SyncMode::PushMirror, false) == SyncState::DiffReady);
        TEST_ASSERT(p.start(SyncMode::PushMirror, false));
        std::this_thread::sleep_for(whole / 10);
        const auto t1 = std::chrono::steady_clock::now();
        p.host.disconnectHostClient();
        const auto took = std::chrono::steady_clock::now() - t1;
        std::cout << "  [J] whole hash " << std::chrono::duration_cast<std::chrono::milliseconds>(whole).count() << " ms, disconnect "
                  << std::chrono::duration_cast<std::chrono::milliseconds>(took).count() << " ms, idle "
                  << std::chrono::duration_cast<std::chrono::milliseconds>(idle).count() << " ms" << std::endl;
        TEST_ASSERT(took < idle + whole / 2);
        p.viewer.disconnectViewer();
    }
    // What the host's reader may queue: no packet larger than a block with its header, and no file data without permission
    for (const PacketType t : { PacketType::SYNC_SCAN_REQ, PacketType::SYNC_HASH_REQ, PacketType::SYNC_DELTA_BLOCK, PacketType::SYNC_ACTION_REQ }) {
        TEST_ASSERT(FileSyncManager::hostTakes(t, 70000, true) && !FileSyncManager::hostTakes(t, 32u * 1024 * 1024, true));
        TEST_ASSERT(FileSyncManager::hostTakes(t, 100, false) == (t != PacketType::SYNC_DELTA_BLOCK));
    }
}

class PickShell : public FakeShell {
public:
    std::optional<std::string> folder;
    void chooseFolder(const std::string&, ChosenPath chosen) override { chosen(folder); }
};

// net 12, app 2a: the drawer shows Preview, then Start, then progress, and says why something failed
void drawerShowsTheRealState() {
    std::cout << "  [J] drawer and setting" << std::endl;
    Pair p("ui");
    put(p.local / "a.txt", "alpha");
    put(p.shared / "extra.txt", "x");
    PickShell shell;
    shell.folder = p.local.string();
    AppUi app(p.viewerId, p.viewer, shell, "");
    app.applySnapshotState("drawer_sync");
    ui::RecordingCanvas rc;
    auto frame = [&] { for (int i = 0; i < 90; ++i) app.render(rc, 1280, 800, 1.0 / 60.0); return rc.serialize(); };
    auto click = [&](const std::string& text) {
        std::istringstream in(frame());
        for (std::string line; std::getline(in, line);) {
            if (line.rfind("drawText ", 0) != 0 || line.size() < text.size() + 1 ||
                line.compare(line.size() - text.size() - 1, std::string::npos, "|" + text) != 0) continue;
            float l = 0, t = 0, r = 0, b = 0;
            std::istringstream(line.substr(9)) >> l >> t >> r >> b;
            app.onMouseMove((l + r) * 0.5f, (t + b) * 0.5f);
            frame();
            app.onMouseButton(MouseButtonId::Left, true, (l + r) * 0.5f, (t + b) * 0.5f);
            app.onMouseButton(MouseButtonId::Left, false, (l + r) * 0.5f, (t + b) * 0.5f);
            return true;
        }
        return false;
    };
    TEST_ASSERT(!has(frame(), "|Cancel sync"));
    click("Start sync");                                                 // no preview yet
    TEST_ASSERT(p.status().state == SyncState::Idle);
    TEST_ASSERT(click("Browse\xE2\x80\xA6"));
    TEST_ASSERT(click("Delete files missing from the source"));
    TEST_ASSERT(click("Preview changes"));
    TEST_ASSERT(waitFor([&] { return p.status().state == SyncState::DiffReady; }, 10000));
    std::string ops = frame();
    TEST_ASSERT(has(ops, "1 to copy") && has(ops, "1 to delete"));
    TEST_ASSERT(has(ops, "|Start sync") && !has(ops, "|Cancel sync"));

    TEST_ASSERT(click("Delete files missing from the source"));          // any change needs a new preview
    TEST_ASSERT(click("Delete files missing from the source"));
    frame();
    click("Start sync");
    TEST_ASSERT(p.status().state == SyncState::Idle && fs::exists(p.shared / "extra.txt"));

    TEST_ASSERT(click("Preview changes"));
    TEST_ASSERT(waitFor([&] { return p.status().state == SyncState::DiffReady; }, 10000));
    TEST_ASSERT(click("Start sync"));
    TEST_ASSERT(p.finish().state == SyncState::Completed);
    ops = frame();
    TEST_ASSERT(has(ops, "Sync complete") && has(ops, "1 copied") && has(ops, "1 deleted") && has(ops, "0 failed"));
    TEST_ASSERT(tree(p.shared) == tree(p.local));
    TEST_ASSERT(!has(ops, "skipped"));

    put(p.local / "x..y", "a name sync cannot use");                     // what was left out is said at the end too
    put(p.local / "b.txt", "beta");
    TEST_ASSERT(click("Preview changes"));
    TEST_ASSERT(waitFor([&] { return p.status().state == SyncState::DiffReady; }, 10000));
    TEST_ASSERT(has(frame(), "(1 skipped)") && click("Start sync"));
    TEST_ASSERT(p.finish().state == SyncState::Completed);
    TEST_ASSERT(has(frame(), "|Sync complete (1 skipped)"));

    AppSettings hs = p.hostId.settings();
    hs.syncFolder = "";
    p.hostId.updateSettings(hs);
    TEST_ASSERT(click("Preview changes"));
    TEST_ASSERT(waitFor([&] { return p.status().state == SyncState::Failed; }, 10000));
    ops = frame();
    TEST_ASSERT(has(ops, "has not chosen a shared sync folder") && !has(ops, "Sync complete"));

    TEST_ASSERT(click("Two-way \xE2\x86\x94"));
    TEST_ASSERT(has(frame(), "never deletes"));

    // The host's setting: off by default, chosen with the folder picker, kept in the config file, and can be cleared
    IdentityManager id(5103);
    id.loadOrCreate();
    TEST_ASSERT(id.settings().syncFolder.empty());
    NetworkEngine net(id);
    AppUi host(id, net, shell, "");
    host.applySnapshotState("settings_permissions");
    auto hostFrame = [&] { for (int i = 0; i < 60; ++i) host.render(rc, 1280, 800, 1.0 / 60.0); return rc.serialize(); };
    auto hostClick = [&](const std::string& text) {
        std::istringstream in(hostFrame());
        for (std::string line; std::getline(in, line);) {
            if (line.rfind("drawText ", 0) != 0 || line.size() < text.size() + 1 ||
                line.compare(line.size() - text.size() - 1, std::string::npos, "|" + text) != 0) continue;
            float l = 0, t = 0, r = 0, b = 0;
            std::istringstream(line.substr(9)) >> l >> t >> r >> b;
            host.onMouseMove((l + r) * 0.5f, (t + b) * 0.5f);
            hostFrame();
            host.onMouseButton(MouseButtonId::Left, true, (l + r) * 0.5f, (t + b) * 0.5f);
            host.onMouseButton(MouseButtonId::Left, false, (l + r) * 0.5f, (t + b) * 0.5f);
            return true;
        }
        return false;
    };
    TEST_ASSERT(has(hostFrame(), "|Shared sync folder") && has(hostFrame(), "No folder selected"));
    TEST_ASSERT(hostClick("Choose\xE2\x80\xA6"));
    TEST_ASSERT(id.settings().syncFolder == p.local.string());
    {
        IdentityManager again(5103);
        again.loadOrCreate();
        TEST_ASSERT(again.settings().syncFolder == p.local.string());
    }
    TEST_ASSERT(hostClick("Clear") && id.settings().syncFolder.empty());
    std::error_code ec;
    fs::remove(id.configFilePath(), ec);
}
} // namespace fixj

void testFixesJ() {
    std::cout << "[TEST FIXES J] Folder sync end to end..." << std::endl;
    fixj::planNeedsTwoCompleteScans();
    fixj::oldPeers();
    fixj::hostileAndBrokenPeers();
    fixj::namesDifferingInCase();
    fixj::caseMattersAtTheTarget();
    fixj::caseOfAnEmptyTarget();
    fixj::absurdlyLongPaths();
    fixj::hashingHostIsNotSilent();
    fixj::rootIsALink();
    fixj::foldersHoldingSkippedNamesStay();
#if defined(_WIN32)
    fixj::namesThatOpenAnotherFile();
    fixj::swapDuringDelete();
#else
    fixj::privateFilesStayPrivate();
#endif
    fixj::longWorkCanStopAndDoesNotBlock();
    fixj::blocksWaitForTheHost();
    fixj::smallFilesGoTogether();
    fixj::readerNeverWaits();
    fixj::deletesComeInPortions();
    fixj::foldersComeInPortions();
    fixj::pullsNeverCopyTheOldFile();
    fixj::copiesBothWays();
    fixj::deletesOnlyWhatWasPreviewed();
    fixj::changesAfterPreviewAreKept();
    fixj::hostDecidesWhatIsShared();
    fixj::permissionIsRechecked();
    fixj::disconnectAndCancel();
    fixj::drawerShowsTheRealState();
}
