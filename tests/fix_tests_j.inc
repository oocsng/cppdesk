// Folder sync: host's shared folder, plan safety, and real copies both ways. Only the folder sync worker edits this file.
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <thread>
#if !defined(_WIN32)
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
    TEST_ASSERT(click("Remove files missing from the source"));
    TEST_ASSERT(click("Preview changes"));
    TEST_ASSERT(waitFor([&] { return p.status().state == SyncState::DiffReady; }, 10000));
    std::string ops = frame();
    TEST_ASSERT(has(ops, "1 to copy") && has(ops, "1 to delete"));
    TEST_ASSERT(has(ops, "|Start sync") && !has(ops, "|Cancel sync"));

    TEST_ASSERT(click("Remove files missing from the source"));          // any change needs a new preview
    TEST_ASSERT(click("Remove files missing from the source"));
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
    TEST_ASSERT(has(hostFrame(), "|Shared sync folder") && has(hostFrame(), "Not chosen"));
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
    fixj::copiesBothWays();
    fixj::deletesOnlyWhatWasPreviewed();
    fixj::changesAfterPreviewAreKept();
    fixj::hostDecidesWhatIsShared();
    fixj::permissionIsRechecked();
    fixj::disconnectAndCancel();
    fixj::drawerShowsTheRealState();
}
