#pragma once

#include "../core/protocol.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>
#include <deque>
#include <mutex>
#include <condition_variable>
#include <fstream>
#include <filesystem>
#include <memory>
#include <functional>
#include <optional>
#include <set>
#include <algorithm>
#include "shell_clipboard.hpp"

namespace cppdesk {

// Which of this PC's sessions something belongs to: Viewer = this PC views the peer, Host = the peer views this PC.
enum class SessionTarget : uint8_t { Auto = 0, Viewer = 1, Host = 2 };

enum class TransferStatus : uint8_t {
    InProgress = 0,
    Completed  = 1,
    Failed     = 2,
    Cancelled  = 3
};

struct FileTransferItem {
    uint32_t       transferId = 0;
    std::string    fileName;
    std::string    savedPath;
    uint64_t       totalBytes = 0;
    uint64_t       transferredBytes = 0;
    bool           isOutgoing = false;
    SessionTarget  session = SessionTarget::Auto;
    TransferStatus status = TransferStatus::InProgress;
    std::string    statusText;
    std::string    sha256Hex;
    double         speedBps = 0.0;
    double         etaSeconds = -1.0;
    double         avgSpeedBps = 0.0;
    uint64_t       startTimeMs = 0;

    float progressFraction() const {
        if (totalBytes == 0) return status == TransferStatus::Completed ? 1.0f : 0.0f;
        float frac = static_cast<float>(static_cast<double>(transferredBytes) / static_cast<double>(totalBytes));
        return std::clamp(frac, 0.0f, 1.0f);
    }

    static std::string formatSpeed(double bytesPerSec);
    static std::string formatEta(double etaSec);
};

struct ClipboardHistoryItem {
    uint32_t    id = 0;
    std::string text;
    std::string previewText;
    std::string typeBadge; // "URL", "Path", "Code", "Text"
    uint64_t    timestampMs = 0;
    bool        isFromRemote = false;
    size_t      charCount = 0;
};

class ClipboardHistoryManager {
public:
    ClipboardHistoryManager() = default;

    void addItem(const std::string& text, bool isFromRemote);
    std::vector<ClipboardHistoryItem> items() const;
    std::vector<ClipboardHistoryItem> search(const std::string& query) const;
    bool copyItemToClipboard(uint32_t id);
    void clear();
    bool deleteItem(uint32_t id);
    size_t count() const;

private:
    mutable std::mutex                  mutex_;
    std::vector<ClipboardHistoryItem>   items_;
    uint32_t                            nextId_ = 1;
};

// Why something copied was kept back: over MAX_CLIPBOARD_TEXT, too long for the other desk's version, an API key, marked by a
// password manager, or it was there before the session and may only have been copied again
enum class TextNotSent : uint8_t { No, TooLong, PeerOutdated, Key, Private, CopiedBefore };

// Which copy lies on the clipboard, to tell the same contents copied again from the old copy still lying there
struct ClipboardCopy {
    // Unknown: X11, the owner does not say when it copied, so the same text or files copied again are not noticed.
    // Maybe: Windows' number has risen, which it also does when the app that copied closes and hands its text over; or another
    // X11 app owns the clipboard, which may only keep what an app that has quit left behind.
    // Contents that could not be read at the start, and that a clipboard tool takes over before the next look, count as new.
    enum class Now : uint8_t { Same, Unknown, Maybe, New };
    uint64_t owner = 0;    // Windows, X11: the window that offers it, 0 for none
    uint64_t number = 0;   // Windows, macOS: the clipboard's counter; X11: when the owner copied it, 0 for unknown

    static ClipboardCopy current();
    Now now() const;
    bool mayStillBeThere() const;   // for contents that could not be read when this was noted
};

class ClipboardManager {
public:
    ClipboardManager();

    static std::string getClipboardUtf8();
    static std::string getClipboardUtf8(bool& unread);   // unread: set to true when there is text that could not be read just now
    static bool setClipboardUtf8(const std::string& utf8Text);
    static bool clearClipboard();
    // A copied picture as the bytes of a PNG or JPEG; empty: there is none
    static std::vector<uint8_t> getClipboardPicture();
    static bool getClipboardImageJpeg(std::vector<uint8_t>& outJpeg, uint32_t& outW, uint32_t& outH, int maxDim = 640);

    // Returns true if user copied new text locally (ignores changes we applied from remote)
    bool pollLocalChange(std::string& outNewText);

    // What is on the clipboard now was copied for something else: the session loops send only what is copied after it
    void startOfSession();
    // While one exists, on any thread, the session loops of every engine in this process stop, both ways.
    // What was copied meanwhile counts as seen.
    class Pause {
    public:
        Pause();
        ~Pause();
        Pause(const Pause&) = delete;
        Pause& operator=(const Pause&) = delete;
    };
    static bool syncPaused();
    // This exact text (lower-case hex of its SHA-256) is never sent by any engine in this process, nor kept in a history
    void blockText(const std::string& sha256Hex);
    // Shaped like an API key, or blocked
    static bool isKey(const std::string& text);

    // How many pauses have ended, so whoever looks at the clipboard knows that it missed one
    static uint32_t pausesEnded();

    // Counts the texts copied here or received, so a session knows that the one it is still sending has been replaced
    uint32_t copies() const { return copies_.load(); }
    // This text is about to be sent by hand: the session loops neither send it again nor go on with an older one
    void noteSentByHand(const std::string& text, bool isPassword);
    // "Copy" in the history: a new copy, also when the text was there before the session
    bool copyFromHistory(uint32_t id);
    // A password manager has marked what is on the clipboard now
    static bool holdsPassword();

    void noteTextNotSent(TextNotSent why) { textNotSent_.store(why); }
    TextNotSent takeTextNotSent() { return textNotSent_.exchange(TextNotSent::No); }   // once per text kept back

    // Apply incoming remote clipboard text and record hash to avoid echo loop. On Windows, when another program has the
    // clipboard open, pollLocalChange tries again, unless something else has been copied or has arrived since.
    void applyRemoteClipboard(const std::string& utf8Text, SessionTarget from = SessionTarget::Auto);
    void endOfSession(SessionTarget session);   // its text that still waits for the clipboard is dropped

    ClipboardHistoryManager& history() { return history_; }
    const ClipboardHistoryManager& history() const { return history_; }

private:
    void noteSeenLocked(bool newSession);
    // unreadIsThis: this is the text that could not be read at the start
    bool isOldLocked(const std::string& text, const std::string& hash, bool unreadIsThis);   // sent or received already, or from before the session
    bool readChangedLocked(std::string& text, std::string& hash, bool& isPassword);   // false when there is nothing new, or to look again
    bool acceptLocalTextLocked(std::string& text, std::string hash, bool isPassword, std::string& outNewText);
    void notePlacedLocked(std::string hash);   // this text is on both sides now

    struct NotPlaced {
        std::string   text;
        SessionTarget from;
        uint32_t      number;   // the clipboard's, when it was busy
    };

    std::mutex              mutex_;   // the session loop polls while the reader thread applies the peer's text
    uint32_t                lastSeqNumber_ = 0;
    std::string             lastAppliedHash_;
    bool                    seen_ = false;         // lastAppliedHash_ is of the text that was there before the session
    bool                    seenUnread_ = false;   // that text could not be read then: the first one read of the same copy is it
    bool                    seenSaid_ = false;     // CopiedBefore was noted for it
    ClipboardCopy           seenCopy_;
    std::optional<NotPlaced> notPlaced_;   // Windows: the newest text from the other side, while the clipboard is busy
    uint32_t                pausesSeen_;
    std::atomic<TextNotSent> textNotSent_{TextNotSent::No};
    std::atomic<uint32_t>    copies_{0};
    ClipboardHistoryManager history_;
};

#if defined(_WIN32)
// The folder shown under a screen point: the desktop, or the folder of an Explorer window.
// nullopt for any other window, a virtual folder, a failed lookup, or when it takes over 1000 ms.
std::optional<std::filesystem::path> resolveDropFolder(int screenX, int screenY);
#endif

class FileTransferManager {
public:
    using SendPacketFn = std::function<bool(PacketType, const std::vector<uint8_t>&)>;

    FileTransferManager();
    ~FileTransferManager();

    static std::string defaultReceiveDirectory();
    void setReceiveDirectory(const std::string& dirPath);
    std::string receiveDirectory() const;
    void openReceiveDirectoryInExplorer() const;

    // Queue a local file to be sent to the connected peer. The first few are offered at once, the rest when they
    // reach the front of the queue. The transfer belongs to session: only that session sends, cancels or aborts it.
    uint32_t startOutgoingFile(const std::string& filePath, const SendPacketFn& sendPacket,
                               FileOfferTarget targetHint = FileOfferTarget::DefaultDownloads,
                               float dropNx = 0.0f, float dropNy = 0.0f, SessionTarget session = SessionTarget::Auto);
    // For paths already decoded from UTF-8 (the remote file browser); a std::string path is read as the ANSI code page.
    uint32_t startOutgoingFile(const std::filesystem::path& path, const SendPacketFn& sendPacket,
                               FileOfferTarget targetHint = FileOfferTarget::DefaultDownloads,
                               float dropNx = 0.0f, float dropNy = 0.0f, SessionTarget session = SessionTarget::Auto);

    // Recursively queue a file or directory tree for transfer
    int startOutgoingPath(const std::string& path, const SendPacketFn& sendPacket,
                          FileOfferTarget targetHint = FileOfferTarget::DefaultDownloads,
                          float dropNx = 0.0f, float dropNy = 0.0f, SessionTarget session = SessionTarget::Auto);

    // Pump up to maxChunks outgoing chunks of session (called periodically by its worker); 0 sends only due cancels
    bool pumpOutgoingChunks(const SendPacketFn& sendPacket, int maxChunks = 4, SessionTarget session = SessionTarget::Auto);

    // Cancel an active outgoing or incoming transfer and notify peer (for an outgoing one, on the next pump)
    bool cancelTransfer(uint32_t transferId, const SendPacketFn& sendPacket = nullptr, SessionTarget session = SessionTarget::Auto);

    // Abort session's in-progress transfers (Auto: every session's) on disconnect and purge .part files
    void abortActiveTransfers(SessionTarget session = SessionTarget::Auto);

    // Tells the sender of transferId that its file was not taken. A v1.0 sender shows it as cancelled.
    static void sendRefusal(uint32_t transferId, const SendPacketFn& sendPacket);

    // Handle incoming file transfer packets from remote peer; a file that cannot be taken is refused through sendPacket
    // dropFolder (if an existing directory) is where the file lands; otherwise the receive directory
    void handleFileOffer(uint32_t transferId, uint64_t totalBytes, const std::string& fileName,
                         const std::filesystem::path& dropFolder = {}, const SendPacketFn& sendPacket = nullptr,
                         SessionTarget session = SessionTarget::Auto);
    void handleFileChunk(uint32_t transferId, uint64_t offset, const uint8_t* chunkData, size_t chunkLen,
                         const SendPacketFn& sendPacket = nullptr, SessionTarget session = SessionTarget::Auto);
    void handleFileComplete(uint32_t transferId, const std::string& sha256Hex,
                            const SendPacketFn& sendPacket = nullptr, SessionTarget session = SessionTarget::Auto);
    void handleFileCancel(uint32_t transferId, bool refused = false, SessionTarget session = SessionTarget::Auto);
    // Ends the files session is sending here, and tells it so (the permission went away)
    void refuseIncoming(SessionTarget session, const SendPacketFn& sendPacket);

    void clearCompleted();
    std::vector<FileTransferItem> snapshotTransfers() const;
    bool hasActiveTransfers() const;
    double aggregateActiveBandwidthBps() const;

private:
    struct IncrementalSha256;

    struct ActiveOutgoing {
        uint32_t                           transferId = 0;
        SessionTarget                      session = SessionTarget::Auto;
        bool                               offered = false;   // the file is open only once it is offered
        FileOfferTarget                    targetHint = FileOfferTarget::DefaultDownloads;
        float                              dropNx = 0.0f;
        float                              dropNy = 0.0f;
        std::filesystem::path              path;
        std::string                        fileName;
        uint64_t                           totalBytes = 0;
        uint64_t                           offset = 0;
        uint64_t                           startTimeMs = 0;
        uint64_t                           lastSampleTimeMs = 0;
        uint64_t                           lastSampleBytes = 0;
        double                             emaSpeedBps = 0.0;
        std::ifstream                      stream;
        std::unique_ptr<IncrementalSha256> hasher;
    };

    struct ActiveIncoming {
        uint32_t                           transferId = 0;
        SessionTarget                      session = SessionTarget::Auto;
        std::string                        fileName;
        std::string                        partPath;
        std::string                        savePath;
        uint64_t                           totalBytes = 0;
        uint64_t                           receivedBytes = 0;
        uint64_t                           startTimeMs = 0;
        uint64_t                           lastSampleTimeMs = 0;
        uint64_t                           lastSampleBytes = 0;
        double                             emaSpeedBps = 0.0;
        std::ofstream                      stream;
        std::unique_ptr<IncrementalSha256> hasher;
    };

    static bool openOutgoing(ActiveOutgoing& out);
    static std::vector<uint8_t> offerPacket(const ActiveOutgoing& out);
    // These return false when the file is refused or lost, which the sender must be told.
    bool acceptOffer(uint32_t transferId, uint64_t totalBytes, const std::string& fileName,
                     const std::filesystem::path& dropFolder, SessionTarget session);
    bool acceptChunk(uint32_t transferId, uint64_t offset, const uint8_t* chunkData, size_t chunkLen, SessionTarget session);
    bool acceptComplete(uint32_t transferId, const std::string& sha256Hex, SessionTarget session);
    void pushItemLocked(FileTransferItem item);
    std::optional<std::filesystem::path> freePathLocked(const std::filesystem::path& wanted) const;   // "a.txt", else "a (1).txt", ...

    mutable std::mutex                             mutex_;
    std::string                                    receiveDir_;
    uint32_t                                       nextTransferId_ = 1;
    std::vector<FileTransferItem>                  items_;
    std::vector<std::unique_ptr<ActiveOutgoing>>   outgoingQueue_;
    std::vector<std::unique_ptr<ActiveIncoming>>   incomingStreams_;
    std::vector<std::pair<SessionTarget, uint32_t>> cancelsToSend_;   // sent by the pump, so none overtakes its offer
};

class ClipboardFileTransferManager {
public:
    using SendPacketFn = std::function<bool(PacketType, const std::vector<uint8_t>&)>;

    ClipboardFileTransferManager();
    ~ClipboardFileTransferManager();

    // Offers the files on the clipboard when they were copied after the start of the session and not offered yet;
    // byHand: whatever they are, also in a pause. True when they were offered.
    bool pollLocalClipboardFiles(const SendPacketFn& sendPacket, SessionTarget session = SessionTarget::Auto, bool byHand = false);
    // As ClipboardManager::startOfSession, for files. A running session's offer stays.
    void startOfSession() { noteSeen(true); }
    // Once: files that were there before the session may have been copied again, and were not offered
    bool takeCopiedBefore() { return copiedBefore_.exchange(false); }

    // Remote peer advertised virtual clipboard files (0x37)
    void handleRemoteFileList(uint32_t transferId, const std::vector<VirtualFileEntry>& files, const SendPacketFn& sendPacket,
                              SessionTarget session = SessionTarget::Auto);

    // These three act only on files offered to or by session
    // Remote peer requested a specific file chunk (0x38)
    void handleFileRequest(uint32_t transferId, uint32_t fileIndex, uint64_t offset, uint32_t length, const SendPacketFn& sendPacket,
                           SessionTarget session = SessionTarget::Auto);

    // Incoming file chunk delivered with SHA-256 (0x39)
    void handleFileChunk(uint32_t transferId, uint32_t fileIndex, uint64_t offset, const uint8_t* data, size_t len, const uint8_t sha256[32],
                         SessionTarget session = SessionTarget::Auto);

    // Turns down a request for a file, so the paste on the other desk ends instead of waiting
    static void refuseRequest(uint32_t transferId, const SendPacketFn& sendPacket);

    // Remote peer or local user cancelled transfer (0x3A)
    void handleFileCancel(uint32_t transferId, uint32_t reasonCode = 1, SessionTarget session = SessionTarget::Auto);
    void cancelActiveTransfer(const SendPacketFn& sendPacket = nullptr);

    // Forget the files session offered or was offered (Auto: every session's) and clean up the staging directory
    void reset(SessionTarget session = SessionTarget::Auto);

    // UI Progress Pill Telemetry & Metrics
    bool isTransferActive() const;
    std::string activeFileName() const;
    float activeProgressFraction() const;
    float activeTransferRateMBs() const;
    uint64_t activeTransferredBytes() const;
    uint64_t activeTotalBytes() const;
    uint32_t activeTransferId() const;

    // Called on demand by VirtualFileStream::Read to synchronously retrieve chunk
    bool fetchChunk(uint32_t fileIndex, uint64_t offset, uint32_t length, std::vector<uint8_t>& outData);

    // Staging and conflict helpers
    std::wstring stagingDirectory() const { return stagingDir_; }
    void purgeStaging();

private:
    void noteSeen(bool newSession);
    void clearOwnOffer();   // withdraws the clipboard files this manager offered, never another manager's

    struct OutgoingState {
        uint32_t                      transferId = 0;
        SessionTarget                 session = SessionTarget::Auto;
        std::vector<VirtualFileEntry> files;
        std::vector<std::wstring>     fullPaths;
        uint64_t                      totalBytes = 0;
        std::string                   manifestHash;
    };

    struct IncomingState {
        uint32_t                      transferId = 0;
        SessionTarget                 session = SessionTarget::Auto;
        uint64_t                      offerSerial = 0;   // tells this offer from any other; peers reuse transfer ids
        std::vector<VirtualFileEntry> files;
        uint64_t                      totalBytes = 0;
        uint64_t                      transferredBytes = 0;
        uint32_t                      currentFileIndex = 0;
        std::string                   currentFileName;
        bool                          inProgress = false;
        bool                          cancelled = false;
        uint64_t                      startTimeMs = 0;
        float                         transferRateMBs = 0.0f;
    };

    static constexpr uint32_t CLIPBOARD_PIECE_BYTES = 64 * 1024;   // no version sends more at a time
    static constexpr size_t   MAX_ASK_AHEAD = 16;                  // pieces asked for and not read yet: 1 MB of memory
    static constexpr uint32_t NO_FILE = 0xFFFFFFFFu;

    struct AskedPiece {
        uint32_t             fileIndex = 0;
        uint64_t             offset = 0;
        uint32_t             length = 0;
        uint64_t             askedMs = 0;
        uint32_t             used = 0;   // bytes of data already read
        bool                 completed = false;
        bool                 failed = false;
        std::vector<uint8_t> data;
    };

    struct SharedState {
        mutable std::mutex       mutex;
        std::condition_variable  chunkCv;
        SendPacketFn             activeSendFn;
        OutgoingState            outgoing;
        IncomingState            incoming;
        std::deque<AskedPiece>   asked;               // pieces of one file, in the order they are read
        uint32_t                 readFile = NO_FILE;  // where the last read ended
        uint64_t                 readOffset = 0;
        uint64_t                 askOffset = 0;       // the next piece to ask for
        size_t                   askAhead = 1;        // how many may be asked for at once
        uint64_t                 fastestMs = 0;       // the shortest wait for a piece of this offer
        uint64_t                 lastOfferSerial = 0;
        bool                     destroyed = false;
    };

    static bool fetchChunkFromState(SharedState& st, uint64_t offerSerial, uint32_t fileIndex, uint64_t offset, uint32_t length, std::vector<uint8_t>& outData);

    std::shared_ptr<SharedState> state_;
    uint32_t                 lastSequenceNumber_ = 0;
    uint32_t                 nextTransferId_ = 1001;
    std::wstring             stagingDir_;   // this manager's own folder: engines in one process must not purge each other's
    std::atomic<uint64_t>    offerGeneration_{0};   // the clipboard offer this manager made
    std::atomic<bool>        hasActiveOffer_{false};
    // The files that were there before the session; not in SharedState, as another session may be sending its own
    bool                     seen_ = false, seenUnread_ = false;   // as in ClipboardManager
    size_t                   seenSaid_ = 0;   // how many files the list had that CopiedBefore was noted for
    std::set<std::wstring>   seenPaths_;
    ClipboardCopy            seenCopy_;
    uint32_t                 pausesSeen_;
    std::atomic<bool>        copiedBefore_{false};
};

} // namespace cppdesk
