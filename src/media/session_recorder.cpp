#include "session_recorder.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <algorithm>
#include <cstring>
#include <limits>

namespace cppdesk {

namespace {
constexpr uint64_t kMaxAviFileBytes = 0xFFFFFFF0ULL;
constexpr uint64_t kMaxRecorderFrameBytes = 256ULL * 1024ULL * 1024ULL;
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
        firstPartPath_ = outputPath;
        width_ = width;
        height_ = height;
        fps_ = fps;
        workerStopping_.store(false);
    }

    clockMs_ = std::move(clockMs);
    clockStartMs_ = clockMs_ ? clockMs_() : 0;
    nextSlot_ = 0;
    pendingFrame_.clear();

    sizeLimitHit_.store(false);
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

    bool newFile = false;
    if (width != width_ || height != height_) {
        const std::string next = nextPartPath();
        const std::string first = firstPartPath_;
        const int fps = fps_;
        const auto clock = clockMs_;
        stopRecording();
        if (writeFailed_.load()) return false;
        if (!startRecording(next, width, height, fps, clock)) {
            writeFailed_.store(true);
            return false;
        }
        firstPartPath_ = first;
        newFile = true;
    }

    const size_t frameBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    QueuedFrame item{ std::vector<uint8_t>(bgra, bgra + frameBytes), 0 };
    if (!clockMs_) {
        enqueue(std::move(item));
        return newFile;
    }

    const uint64_t slot = (clockMs_() - clockStartMs_) * static_cast<uint64_t>(fps_) / 1000;
    if (slot < nextSlot_) {
        pendingFrame_ = std::move(item.bgra);
        return newFile;
    }
    if (!pendingFrame_.empty() && slot > nextSlot_ && enqueue({ std::move(pendingFrame_), 0 })) ++nextSlot_;
    pendingFrame_.clear();
    item.repeatsBefore = slot - nextSlot_;
    if (enqueue(std::move(item))) nextSlot_ = slot + 1;   // a dropped frame's time is filled by the next one
    return newFile;
}

bool SessionRecorder::enqueue(QueuedFrame item) {
    {
        std::unique_lock<std::mutex> lock(queueMutex_);
        if (frameQueue_.size() >= 60) {
            queueCv_.wait_for(lock, std::chrono::milliseconds(20), [&]() {
                return frameQueue_.size() < 60 || !recording_.load() || workerStopping_.load();
            });
        }
        if (!recording_.load() || workerStopping_.load()) return false;
        if (frameQueue_.size() >= 60) {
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
        if (!pendingFrame_.empty() && enqueue({ std::move(pendingFrame_), 0 })) ++nextSlot_;
        pendingFrame_.clear();
        const uint64_t slot = (clockMs_() - clockStartMs_) * static_cast<uint64_t>(fps_) / 1000;
        if (slot > nextSlot_) enqueue({ {}, slot - nextSlot_ });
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
    strh.fccHandler = 0x20424944; // 'DIB '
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
    bih.biHeight = height; // Positive = bottom-up DIB (universal standard in AVI)
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = 0; // BI_RGB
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
    uint32_t totalFrames = static_cast<uint32_t>(frameCount_.load());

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

bool SessionRecorder::writeChunk(const uint8_t* data, uint32_t size) {
    const std::streampos pos = file_.tellp();
    if (pos < 0) {
        endFromWorker(writeFailed_);
        return false;
    }
    const uint64_t pos64 = static_cast<uint64_t>(pos);
    const uint64_t projectedIdxBytes = 8ULL + (static_cast<uint64_t>(indexEntries_.size()) + 1ULL) * sizeof(AviIndexEntry);
    if (pos64 + 8ULL + size + projectedIdxBytes > kMaxAviFileBytes) {
        // Stop cleanly before the 4 GiB RIFF/AVI 1.0 offset limit so headers stay valid.
        endFromWorker(sizeLimitHit_);
        return false;
    }

    file_.write("00dc", 4);
    file_.write(reinterpret_cast<const char*>(&size), 4);
    if (size > 0) file_.write(reinterpret_cast<const char*>(data), size);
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
    entry.offset = static_cast<uint32_t>(pos64) - moviDataOffset_;
    entry.size = size;
    indexEntries_.push_back(entry);

    frameCount_++;
    bytesWritten_ += 8ULL + size;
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
    // The UI sees recording_ go false and never calls stopRecording(), so close the file here.
    updateAviHeadersOnClose();
}

void SessionRecorder::workerLoop() {
    const uint32_t frameBytes = static_cast<uint32_t>(width_) * static_cast<uint32_t>(height_) * 4;
    const size_t rowBytes = static_cast<size_t>(width_) * 4;
    while (true) {
        QueuedFrame item;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueCv_.wait(lock, [this]() {
                return !frameQueue_.empty() || workerStopping_.load();
            });

            if (frameQueue_.empty()) {
                break;
            }
            item = std::move(frameQueue_.front());
            frameQueue_.pop();
            queueCv_.notify_one();
        }

        for (uint64_t i = 0; i < item.repeatsBefore; ++i) {
            if (!writeChunk(nullptr, 0)) return;
        }
        if (item.bgra.empty()) continue;

        // Invert vertically for bottom-up DIB in memory and write in a single call
        flippedBuffer_.resize(frameBytes);
        for (int y = 0; y < height_; ++y) {
            std::memcpy(flippedBuffer_.data() + static_cast<size_t>(y) * rowBytes,
                        item.bgra.data() + static_cast<size_t>(height_ - 1 - y) * rowBytes,
                        rowBytes);
        }
        if (!writeChunk(flippedBuffer_.data(), frameBytes)) return;
    }
}

} // namespace cppdesk
