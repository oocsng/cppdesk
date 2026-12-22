#include "session_recorder.hpp"
#include "../capture/screen_capture.hpp"

#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <iostream>
#include <algorithm>
#include <cstring>
#include <limits>

namespace cppdesk {

namespace {
constexpr uint64_t kMaxAviFileBytes = 0xFFFFFFF0ULL;
constexpr uint64_t kMaxRecorderFrameBytes = 256ULL * 1024ULL * 1024ULL;
constexpr uint32_t kFourccMjpg = 0x47504A4D;   // 'MJPG'
constexpr int kJpegQuality = 90;               // small text stays crisp; 85 shows halos around it
constexpr size_t kMaxQueuedFrames = 8;
constexpr size_t kMaxQueuedBytes = 64ULL * 1024ULL * 1024ULL;   // 8 raw 1080p frames or 2 in 4K; stopping waits for them
constexpr uint64_t kRepeatsPerWrite = 1024;
} // namespace

SessionRecorder::SessionRecorder() = default;

SessionRecorder::~SessionRecorder() {
    stopRecording();
}

uint64_t SessionRecorder::steadyNowMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool SessionRecorder::startRecording(const std::string& outputPath, int width, int height, int fps,
                                     std::function<uint64_t()> clockMs) {
    stopRecording();
    firstPartPath_ = outputPath;
    return openRecording(outputPath, width, height, fps, std::move(clockMs));
}

bool SessionRecorder::openRecording(const std::string& outputPath, int width, int height, int fps,
                                    std::function<uint64_t()> clockMs) {
    if (width <= 0 || height <= 0) return false;
    uint64_t frameBytes64 = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4ULL;
    if (frameBytes64 == 0 || frameBytes64 > kMaxRecorderFrameBytes) return false;
    if (fps <= 0) fps = 30;

    std::filesystem::path p(outputPath);
    std::error_code ec;
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }

    file_.open(p, std::ios::binary | std::ios::trunc);   // a std::string would be read in the ANSI code page
    if (!file_.is_open()) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        while (!frameQueue_.empty()) frameQueue_.pop();
        filePath_ = outputPath;
        width_ = width;
        height_ = height;
        fps_ = fps;
        maxQueued_ = std::clamp<size_t>(kMaxQueuedBytes / static_cast<size_t>(frameBytes64), 2, kMaxQueuedFrames);
        workerStopping_.store(false);
    }

    clockMs_ = std::move(clockMs);
    clockStartMs_ = clockMs_ ? clockMs_() : 0;
    nextSlot_ = 0;
    pendingFrame_.clear();

    partStarted_.store(false);
    writeFailed_.store(false);
    frameCount_.store(0);
    droppedFrames_.store(0);
    bytesWritten_.store(0);
    startTick_ = steadyNowMs();
    indexEntries_.clear();

    writeAviHeaders(width, height, fps);

    recording_.store(true);
    workerThread_ = std::thread(&SessionRecorder::workerLoop, this);
    return true;
}

bool SessionRecorder::pushFrame(const uint8_t* bgra, int width, int height) {
    if (!recording_.load() || !bgra || width <= 0 || height <= 0) return false;

    bool newFile = partStarted_.exchange(false);
    if (width != width_ || height != height_) {
        stopRecording();
        if (writeFailed_.load()) return false;
        if (!openRecording(nextPartPath(), width, height, fps_, clockMs_)) {
            writeFailed_.store(true);
            return false;
        }
        newFile = true;
    }

    const size_t frameBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    QueuedFrame item{ std::vector<uint8_t>(bgra, bgra + frameBytes), 0 };
    if (!clockMs_) {
        enqueue(item, true);
        return newFile;
    }

    const uint64_t slot = currentSlot();
    if (slot < nextSlot_) {
        pendingFrame_ = std::move(item.bgra);
        return newFile;
    }
    if (!pendingFrame_.empty() && slot > nextSlot_) {
        QueuedFrame pending{ std::move(pendingFrame_), 0 };
        if (enqueue(pending, false)) ++nextSlot_;
    }
    pendingFrame_.clear();
    item.repeatsBefore = slot - nextSlot_;
    // Never wait here: this is the UI thread. Without room the picture stays pending and the next push fills its time.
    if (enqueue(item, false)) nextSlot_ = slot + 1;
    else pendingFrame_ = std::move(item.bgra);
    return newFile;
}

// The nearest slot, not the one before: a steady 30 fps arrives at 33, 66, 100 ms and must not share slots.
uint64_t SessionRecorder::currentSlot() const {
    return ((clockMs_() - clockStartMs_) * static_cast<uint64_t>(fps_) + 500) / 1000;
}

bool SessionRecorder::enqueue(QueuedFrame& item, bool waitForRoom) {
    {
        std::unique_lock<std::mutex> lock(queueMutex_);
        if (waitForRoom) {
            queueCv_.wait(lock, [&]() {
                return frameQueue_.size() < maxQueued_ || !recording_.load() || workerStopping_.load();
            });
        }
        if (!recording_.load() || workerStopping_.load()) return false;
        if (frameQueue_.size() >= maxQueued_) {
            droppedFrames_++;
            return false;
        }
        frameQueue_.push(std::move(item));
    }
    queueCv_.notify_one();
    return true;
}

// "Recording.avi" continues in "Recording_2.avi", "Recording_3.avi" and so on.
std::string SessionRecorder::nextPartPath() const {
    const std::filesystem::path first(firstPartPath_);
    std::error_code ec;
    for (int part = 2;; ++part) {
        const auto next = first.parent_path() /
                          (first.stem().string() + "_" + std::to_string(part) + first.extension().string());
        if (!std::filesystem::exists(next, ec)) return next.string();
    }
}

void SessionRecorder::stopRecording() {
    if (recording_.load() && clockMs_) {   // show the last picture until now
        if (!pendingFrame_.empty()) {
            QueuedFrame pending{ std::move(pendingFrame_), 0 };
            if (enqueue(pending, true)) ++nextSlot_;
            pendingFrame_.clear();
        }
        const uint64_t slot = currentSlot();
        if (slot > nextSlot_) {
            QueuedFrame repeats{ {}, slot - nextSlot_ };
            enqueue(repeats, true);
        }
    }
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        recording_.store(false);
        workerStopping_.store(true);
    }
    queueCv_.notify_all();
    try {
        if (workerThread_.joinable()) {
            workerThread_.join();
        }
    } catch (...) {}

    if (file_.is_open()) {
        updateAviHeadersOnClose();
    }
}

uint32_t SessionRecorder::elapsedSeconds() const {
    if (!recording_.load() || startTick_ == 0) return 0;
    return static_cast<uint32_t>((steadyNowMs() - startTick_) / 1000);
}

std::string SessionRecorder::currentFilePath() const {
    std::lock_guard<std::mutex> lock(queueMutex_);
    return filePath_;
}

void SessionRecorder::writeAviHeaders(int width, int height, int fps) {
    uint32_t zero = 0;
    const uint64_t frameBytes64 = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4ULL;
    const uint64_t maxBps64 = frameBytes64 * static_cast<uint64_t>(fps);
    const uint32_t frameBytes32 = static_cast<uint32_t>((std::min<uint64_t>)(frameBytes64, (std::numeric_limits<uint32_t>::max)()));
    const uint32_t maxBps32 = static_cast<uint32_t>((std::min<uint64_t>)(maxBps64, (std::numeric_limits<uint32_t>::max)()));

    // 1. RIFF Header
    file_.write("RIFF", 4);
    file_.write(reinterpret_cast<const char*>(&zero), 4); // Placeholder for riffSize
    file_.write("AVI ", 4);

    // 2. LIST 'hdrl'
    uint32_t hdrlSize = 4 + (8 + sizeof(MainAviHeader)) + (12 + (8 + sizeof(AviStreamHeader)) + (8 + sizeof(AviBmpInfoHeader)));
    file_.write("LIST", 4);
    file_.write(reinterpret_cast<const char*>(&hdrlSize), 4);
    file_.write("hdrl", 4);

    // 'avih' chunk
    MainAviHeader avih{};
    avih.dwMicroSecPerFrame = 1000000 / fps;
    avih.dwMaxBytesPerSec = maxBps32;
    avih.dwFlags = 0x810; // AVIF_HASINDEX | AVIF_TRUSTCKTYPE
    avih.dwTotalFrames = 0;
    avih.dwStreams = 1;
    avih.dwSuggestedBufferSize = frameBytes32;
    avih.dwWidth = static_cast<uint32_t>(width);
    avih.dwHeight = static_cast<uint32_t>(height);

    file_.write("avih", 4);
    uint32_t avihSize = sizeof(MainAviHeader);
    file_.write(reinterpret_cast<const char*>(&avihSize), 4);
    file_.write(reinterpret_cast<const char*>(&avih), sizeof(avih));

    // LIST 'strl'
    uint32_t strlSize = 4 + (8 + sizeof(AviStreamHeader)) + (8 + sizeof(AviBmpInfoHeader));
    file_.write("LIST", 4);
    file_.write(reinterpret_cast<const char*>(&strlSize), 4);
    file_.write("strl", 4);

    // 'strh' chunk
    AviStreamHeader strh{};
    strh.fccType = 0x73646976; // 'vids'
    strh.fccHandler = kFourccMjpg;
    strh.dwScale = 1;
    strh.dwRate = static_cast<uint32_t>(fps);
    strh.dwLength = 0;
    strh.dwSuggestedBufferSize = frameBytes32;
    strh.dwQuality = 10000;
    strh.dwSampleSize = 0; // chunk sizes vary: a repeated picture is an empty chunk
    strh.rcFrame.left = 0;
    strh.rcFrame.top = 0;
    strh.rcFrame.right = static_cast<int16_t>(width);
    strh.rcFrame.bottom = static_cast<int16_t>(height);

    file_.write("strh", 4);
    uint32_t strhSize = sizeof(AviStreamHeader);
    file_.write(reinterpret_cast<const char*>(&strhSize), 4);
    file_.write(reinterpret_cast<const char*>(&strh), sizeof(strh));

    // 'strf' chunk
    AviBmpInfoHeader bih{};
    bih.biSize = sizeof(AviBmpInfoHeader);
    bih.biWidth = width;
    bih.biHeight = height;
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = kFourccMjpg;
    bih.biSizeImage = frameBytes32;

    file_.write("strf", 4);
    uint32_t strfSize = sizeof(AviBmpInfoHeader);
    file_.write(reinterpret_cast<const char*>(&strfSize), 4);
    file_.write(reinterpret_cast<const char*>(&bih), sizeof(bih));

    // 3. LIST 'movi'
    file_.write("LIST", 4);
    moviListSizeOffset_ = static_cast<uint32_t>(file_.tellp());
    file_.write(reinterpret_cast<const char*>(&zero), 4); // Placeholder for movi size
    file_.write("movi", 4);
    moviDataOffset_ = static_cast<uint32_t>(file_.tellp());
}

void SessionRecorder::updateAviHeadersOnClose() {
    if (!file_.is_open()) return;

    std::streampos idxPos = file_.tellp();
    if (idxPos < 0 || static_cast<uint64_t>(idxPos) < moviDataOffset_ ||
        static_cast<uint64_t>(idxPos) > kMaxAviFileBytes) {
        writeFailed_.store(true);
        file_.close();
        return;
    }

    // 1. Write idx1 chunk
    uint32_t idxStart = static_cast<uint32_t>(idxPos);
    uint64_t idxSize64 = static_cast<uint64_t>(indexEntries_.size()) * sizeof(AviIndexEntry);
    if (idxSize64 > kMaxAviFileBytes - idxStart - 8ULL) {
        file_.close();
        return;
    }
    file_.write("idx1", 4);
    uint32_t idxSize = static_cast<uint32_t>(idxSize64);
    file_.write(reinterpret_cast<const char*>(&idxSize), 4);
    if (!indexEntries_.empty()) {
        file_.write(reinterpret_cast<const char*>(indexEntries_.data()), idxSize);
    }

    file_.flush();
    std::streampos endPos = file_.tellp();
    if (endPos < 8) writeFailed_.store(true);   // the headers stay unfinished, so the player scans for the frames
    if (endPos < 8 || static_cast<uint64_t>(endPos) > (std::numeric_limits<uint32_t>::max)()) {
        file_.close();
        return;
    }
    uint32_t totalFileSize = static_cast<uint32_t>(endPos);
    uint32_t riffSize = totalFileSize - 8;
    uint32_t moviSize = (idxStart - moviDataOffset_) + 4;
    uint32_t totalFrames = static_cast<uint32_t>(indexEntries_.size());   // this file's, not the whole recording's

    // 2. Patch RIFF size (offset 4)
    file_.seekp(4);
    file_.write(reinterpret_cast<const char*>(&riffSize), 4);

    // 3. Patch MainAviHeader dwTotalFrames (offset 48)
    file_.seekp(48);
    file_.write(reinterpret_cast<const char*>(&totalFrames), 4);

    // 4. Patch AviStreamHeader dwLength (offset 140)
    file_.seekp(140);
    file_.write(reinterpret_cast<const char*>(&totalFrames), 4);

    // 5. Patch movi LIST size
    file_.seekp(moviListSizeOffset_);
    file_.write(reinterpret_cast<const char*>(&moviSize), 4);

    file_.flush();
    if (!file_.good()) writeFailed_.store(true);
    file_.close();
}

bool SessionRecorder::writeChunk(const uint8_t* data, uint32_t size, uint32_t count) {
    const std::streampos pos = file_.tellp();
    if (pos < 0) {
        endFromWorker(writeFailed_);
        return false;
    }
    const uint64_t pos64 = static_cast<uint64_t>(pos);
    const uint64_t projectedIdxBytes = 8ULL + (static_cast<uint64_t>(indexEntries_.size()) + count) * sizeof(AviIndexEntry);
    if (pos64 + count * (8ULL + size + (size & 1U)) + projectedIdxBytes > maxFileBytes_) {
        if (count > 1) {   // fill this file up one by one
            while (count-- > 0) if (!writeChunk(data, size)) return false;
            return true;
        }
        if (indexEntries_.empty() || !startNextPart()) {
            endFromWorker(writeFailed_);
            return false;
        }
        // A file cannot begin with a repeat of a picture it does not hold
        return size > 0 ? writeChunk(data, size) : writeChunk(jpeg_.data(), static_cast<uint32_t>(jpeg_.size()));
    }

    for (uint32_t i = 0; i < count; ++i) {
        file_.write("00dc", 4);
        file_.write(reinterpret_cast<const char*>(&size), 4);
        if (size > 0) file_.write(reinterpret_cast<const char*>(data), size);
        if (size & 1U) file_.put('\0');   // RIFF chunks start on even offsets
    }
    file_.flush();                     // or a full disk would only show up after later chunks
    if (!file_.good()) {
        // Cut the half-written chunk off, so the index can take its place even on a full disk.
        const std::filesystem::path path(filePath_);
        std::error_code ec;
        file_.close();
        std::filesystem::resize_file(path, pos64, ec);
        file_.clear();
        file_.open(path, std::ios::binary | std::ios::in | std::ios::out);
        file_.seekp(pos);
        endFromWorker(writeFailed_);
        return false;
    }

    AviIndexEntry entry{};
    entry.ckid = 0x63643030; // '00dc'
    entry.flags = size > 0 ? 0x00000010 : 0; // AVIIF_KEYFRAME
    entry.offset = static_cast<uint32_t>(pos64) - moviDataOffset_ + 4;   // counted from the word 'movi', so the first is 4
    entry.size = size;
    for (uint32_t i = 0; i < count; ++i) {
        indexEntries_.push_back(entry);
        entry.offset += 8;   // only empty chunks are written several at a time
    }

    frameCount_ += count;
    bytesWritten_ += count * (8ULL + size);
    return true;
}

// The file is almost at the 4 GiB offset limit of AVI 1.0: finish it and go on in the next one.
bool SessionRecorder::startNextPart() {
    updateAviHeadersOnClose();
    if (writeFailed_.load()) return false;
    const std::string next = nextPartPath();
    file_.open(std::filesystem::path(next), std::ios::binary | std::ios::trunc);
    if (!file_.is_open()) return false;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        filePath_ = next;
    }
    indexEntries_.clear();
    writeAviHeaders(width_, height_, fps_);
    partStarted_.store(true);
    return true;
}

void SessionRecorder::endFromWorker(std::atomic<bool>& reason) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        reason.store(true);
        recording_.store(false);
        workerStopping_.store(true);
        while (!frameQueue_.empty()) frameQueue_.pop();
    }
    queueCv_.notify_all();   // a push may be waiting for room
    // The UI sees recording_ go false and never calls stopRecording(), so close the file here.
    updateAviHeadersOnClose();
}

void SessionRecorder::workerLoop() {
    while (true) {
        std::vector<QueuedFrame> items;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueCv_.wait(lock, [this]() {
                return !frameQueue_.empty() || workerStopping_.load();
            });

            if (frameQueue_.empty()) {
                break;
            }
            while (!frameQueue_.empty() && items.size() < 2) {
                items.push_back(std::move(frameQueue_.front()));
                frameQueue_.pop();
            }
            queueCv_.notify_one();
        }

        // One picture takes 44 ms in 4K, so when a second one waits it is encoded at the same time
        auto encode = [this](const QueuedFrame& f) { return TileCodec::encodeJpeg(f.bgra.data(), width_, height_, kJpegQuality); };
        std::future<std::vector<uint8_t>> second;
        if (items.size() > 1 && !items[1].bgra.empty()) second = std::async(encode, std::cref(items[1]));

        for (const QueuedFrame& item : items) {
            for (uint64_t left = item.repeatsBefore; left > 0;) {
                const uint64_t n = std::min(left, kRepeatsPerWrite);
                if (!writeChunk(nullptr, 0, static_cast<uint32_t>(n))) return;
                left -= n;
            }
            if (item.bgra.empty()) continue;

            jpeg_ = &item == &items[0] ? encode(item) : second.get();
            if (jpeg_.empty()) {
                endFromWorker(writeFailed_);
                return;
            }
            if (!writeChunk(jpeg_.data(), static_cast<uint32_t>(jpeg_.size()))) return;
        }
    }
}

} // namespace cppdesk
