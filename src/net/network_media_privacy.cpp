#include "network_internal.hpp"
#include "../capture/virtual_display_manager.hpp"
#include "../capture/screen_blank_manager.hpp"

#if defined(_WIN32)
#include <mmsystem.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace cppdesk {

using namespace net_detail;

namespace {

#ifndef AUDCLNT_STREAMFLAGS_LOOPBACK
#define AUDCLNT_STREAMFLAGS_LOOPBACK 0x00020000
#endif
#ifndef AUDCLNT_BUFFERFLAGS_SILENT
#define AUDCLNT_BUFFERFLAGS_SILENT 0x2
#endif
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

#if defined(_WIN32)
static const CLSID CLSID_MMDeviceEnumerator_val = { 0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e } };
static const IID IID_IMMDeviceEnumerator_val = { 0xa95664d2, 0x9614, 0x4f35, { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6 } };
static const IID IID_IAudioClient_val = { 0x1cb9ad4c, 0xdbfa, 0x4c32, { 0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2 } };
static const IID IID_IAudioCaptureClient_val = { 0xc8adbd64, 0xe71e, 0x48a0, { 0xa4, 0xde, 0x18, 0x5c, 0x39, 0x5c, 0xd3, 0x17 } };
static const GUID KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_val = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
#endif

} // namespace

// ---------------- Audio Streaming & Privacy Screen Controls (v2.1.0) ----------------

void NetworkEngine::setAudioVolume(int percent) {
    audioVolumePercent_.store(std::clamp(percent, 0, 100));
    syncAudioControl();
}

int NetworkEngine::audioVolume() const {
    return audioVolumePercent_.load();
}

void NetworkEngine::setAudioMuted(bool muted) {
    audioMuted_.store(muted);
    syncAudioControl();
}

bool NetworkEngine::isAudioMuted() const {
    return audioMuted_.load();
}

void NetworkEngine::syncAudioControl() {
    AudioControlPayload p{};
    p.isMuted = audioMuted_.load() ? 1 : 0;
    p.volumePercent = static_cast<uint8_t>(std::clamp(audioVolumePercent_.load(), 0, 100));
    p.reserved[0] = 0;
    p.reserved[1] = 0;
    sendViewerEncryptedPacket(PacketType::AUDIO_CONTROL, 0, &p, sizeof(p));
}

bool NetworkEngine::isHostAudioSuspended() const {
    return hostAudioSuspended_.load();
}

void NetworkEngine::configurePrivacyCurtain(const std::string& notice, const std::string& brand, bool showId) {
    std::lock_guard<std::mutex> lk(privacyCurtainMutex_);
    privacyCurtainNotice_ = notice;
    privacyCurtainBrand_ = brand;
    privacyCurtainShowId_ = showId;
}

void NetworkEngine::configurePrivacyCloak(bool enabled, uint8_t style, const std::string& keywords) {
    {
        std::lock_guard<std::mutex> lk(privacyCloakMutex_);
        privacyCloakEnabled_ = enabled;
        privacyCloakStyle_ = style;
        privacyCloakKeywords_ = keywords;
    }
    privacyCloakGen_.fetch_add(1, std::memory_order_release);
}

void NetworkEngine::applyPrivacyCloakConfig(PrivacyCloakManager& cloak) const {
    bool enabled = false;
    uint8_t style = 0;
    std::string keywords;
    {
        std::lock_guard<std::mutex> lk(privacyCloakMutex_);
        if (privacyCloakGen_.load(std::memory_order_acquire) == 0) {
            const auto& s = identity_.settings();
            enabled = s.privacyCloakEnabled;
            style = s.privacyCloakStyle;
            keywords = s.privacyCloakKeywords;
        } else {
            enabled = privacyCloakEnabled_;
            style = privacyCloakStyle_;
            keywords = privacyCloakKeywords_;
        }
    }
    cloak.setEnabled(enabled);
    cloak.setRedactionStyle(style);
    cloak.setCustomKeywords(keywords);
}

void NetworkEngine::requestTogglePrivacyMode(ScreenBlankMode blankMode) {
    bool current = viewerPrivacyModeActive_.load();
    const auto& s = identity_.settings();
    if (!s.hardwareDpmsBlanking && blankMode == ScreenBlankMode::Unified) {
        blankMode = ScreenBlankMode::CurtainOnly;
    }

    std::string notice;
    std::string brand;
    bool showId = true;
    {
        std::lock_guard<std::mutex> lk(privacyCurtainMutex_);
        notice = !privacyCurtainNotice_.empty() ? privacyCurtainNotice_ : s.privacyCustomNotice;
        brand = !privacyCurtainBrand_.empty() ? privacyCurtainBrand_ : s.privacyBrandName;
        showId = privacyCurtainShowId_;
    }
    PrivacyModeConfigPayload p{};
    p.enable = current ? 0 : 1;
    p.acknowledge = 0;
    p.showDeskId = showId ? 1 : 0;
    p.blankMode = static_cast<uint8_t>(blankMode);
    std::snprintf(p.customNotice, sizeof(p.customNotice), "%s", notice.c_str());
    std::snprintf(p.brandName, sizeof(p.brandName), "%s", brand.c_str());
    ByteWriter w;
    w.writeBytes(&p, sizeof(p));
    sendViewerEncryptedPacket(PacketType::PRIVACY_MODE_TOGGLE, 0, w.buffer().data(), w.buffer().size());
}

bool NetworkEngine::isPrivacyModeEngaged() const {
    return viewerPrivacyModeActive_.load();
}

bool NetworkEngine::isHostPrivacyModeActive() const {
    return ScreenBlankManager::instance().isBlankActive() || hostPrivacyModeActive_.load();
}

void NetworkEngine::setHostPrivacyMode(bool enable, const std::string& notice, const std::string& brand, bool showId, ScreenBlankMode blankMode) {
    if (enable) {
        std::string activeNotice;
        std::string activeBrand;
        bool activeShowId = showId;
        {
            std::lock_guard<std::mutex> lk(privacyCurtainMutex_);
            if (!notice.empty()) privacyCurtainNotice_ = notice;
            else if (privacyCurtainNotice_.empty()) privacyCurtainNotice_ = identity_.settings().privacyCustomNotice;

            if (!brand.empty()) privacyCurtainBrand_ = brand;
            else if (privacyCurtainBrand_.empty()) privacyCurtainBrand_ = identity_.settings().privacyBrandName;

            privacyCurtainShowId_ = showId;
            activeNotice = privacyCurtainNotice_;
            activeBrand = privacyCurtainBrand_;
            activeShowId = privacyCurtainShowId_;
        }

        // Auto-provision virtual display if host is headless
        if ((blankMode == ScreenBlankMode::DpmsOnly || blankMode == ScreenBlankMode::Unified) &&
            identity_.settings().autoVirtualDisplay && VirtualDisplayManager::isHostHeadless()) {
            VirtualDisplayManager::instance().ensureHeadlessDisplay(1920, 1080, 60);
        }

        // Report privacy mode as active only if the curtain really came up (it is Windows-only).
        hostPrivacyModeActive_.store(ScreenBlankManager::instance().engageBlanking(blankMode, activeNotice, activeBrand, activeShowId, identity_.deskId()));
    } else {
        ScreenBlankManager::instance().disengageBlanking();
        hostPrivacyModeActive_.store(false);
    }
}

void NetworkEngine::startHostAudioCapture() {
    std::lock_guard<std::mutex> lk(hostAudioLifecycleMutex_);
    hostAudioActive_.store(false);
    try {
        if (hostAudioThread_.joinable()) hostAudioThread_.join();
    } catch (...) {}
    hostAudioActive_.store(true);
    hostAudioThread_ = std::thread(&NetworkEngine::hostAudioCaptureLoop, this);
}

void NetworkEngine::stopHostAudioCapture() {
    std::lock_guard<std::mutex> lk(hostAudioLifecycleMutex_);
    hostAudioActive_.store(false);
    try {
        if (hostAudioThread_.joinable()) hostAudioThread_.join();
    } catch (...) {}
}

void NetworkEngine::hostAudioCaptureLoop() {
#if defined(_WIN32)
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool coInited = SUCCEEDED(hr);

    IMMDeviceEnumerator* pEnumerator = nullptr;
    IMMDevice* pDevice = nullptr;
    IAudioClient* pAudioClient = nullptr;
    IAudioCaptureClient* pCaptureClient = nullptr;
    WAVEFORMATEX* pwfx = nullptr;

    auto cleanupCom = [&]() {
        if (pwfx) { CoTaskMemFree(pwfx); pwfx = nullptr; }
        if (pCaptureClient) { pCaptureClient->Release(); pCaptureClient = nullptr; }
        if (pAudioClient) { pAudioClient->Stop(); pAudioClient->Release(); pAudioClient = nullptr; }
        if (pDevice) { pDevice->Release(); pDevice = nullptr; }
        if (pEnumerator) { pEnumerator->Release(); pEnumerator = nullptr; }
        if (coInited) { CoUninitialize(); }
    };

    hr = CoCreateInstance(CLSID_MMDeviceEnumerator_val, nullptr, CLSCTX_ALL, IID_IMMDeviceEnumerator_val, (void**)&pEnumerator);
    if (FAILED(hr)) { cleanupCom(); return; }

    hr = pEnumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &pDevice);
    if (FAILED(hr)) { cleanupCom(); return; }

    hr = pDevice->Activate(IID_IAudioClient_val, CLSCTX_ALL, nullptr, (void**)&pAudioClient);
    if (FAILED(hr)) { cleanupCom(); return; }

    hr = pAudioClient->GetMixFormat(&pwfx);
    if (FAILED(hr) || !pwfx) { cleanupCom(); return; }

    REFERENCE_TIME hnsBufferDuration = 1000000; // 100ms
    hr = pAudioClient->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK,
        hnsBufferDuration,
        0,
        pwfx,
        nullptr
    );
    if (FAILED(hr)) { cleanupCom(); return; }

    hr = pAudioClient->GetService(IID_IAudioCaptureClient_val, (void**)&pCaptureClient);
    if (FAILED(hr)) { cleanupCom(); return; }

    hr = pAudioClient->Start();
    if (FAILED(hr)) { cleanupCom(); return; }

    bool isFloat = false;
    if (pwfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        isFloat = true;
    } else if (pwfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const WAVEFORMATEXTENSIBLE* pExt = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(pwfx);
        if (std::memcmp(&pExt->SubFormat, &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_val, sizeof(GUID)) == 0) {
            isFloat = true;
        }
    }

    uint32_t srcSampleRate = pwfx->nSamplesPerSec;
    WORD srcChannels = pwfx->nChannels;

    std::vector<int16_t> convertedPcm;
    std::vector<int16_t> resampledPcm;
    std::vector<uint8_t> audioPacketScratch;
    audioPacketScratch.reserve(sizeof(AudioChunkHeader) + 4800 * sizeof(int16_t));

    while (hostAudioActive_.load() && running_.load() && activeHostClientSock_.load() != ~uintptr_t(0)) {
        UINT32 packetLength = 0;
        hr = pCaptureClient->GetNextPacketSize(&packetLength);
        if (FAILED(hr)) break;

        if (packetLength == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            continue;
        }

        BYTE* pData = nullptr;
        UINT32 numFramesRead = 0;
        DWORD flags = 0;

        hr = pCaptureClient->GetBuffer(&pData, &numFramesRead, &flags, nullptr, nullptr);
        if (FAILED(hr)) break;

        if (numFramesRead > 0) {
            if (hostAudioSuspended_.load()) {
                pCaptureClient->ReleaseBuffer(numFramesRead);
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                AudioChunkHeader hdr{};
                hdr.sampleRate = 48000;
                hdr.channels = 2;
                hdr.bitsPerSample = 16;
                hdr.isSilent = 1;
                hdr.sampleFrames = numFramesRead;

                sendHostEncryptedPacket(PacketType::AUDIO_STREAM_CHUNK, 0, &hdr, sizeof(hdr));
            } else if (pData && srcChannels > 0) {
                bool convertedOk = false;
                convertedPcm.resize(numFramesRead * 2);
                if (isFloat) {
                    const float* fData = reinterpret_cast<const float*>(pData);
                    for (UINT32 f = 0; f < numFramesRead; ++f) {
                        float left = fData[f * srcChannels];
                        float right = (srcChannels > 1) ? fData[f * srcChannels + 1] : left;
                        convertedPcm[f * 2 + 0] = static_cast<int16_t>(std::clamp(left, -1.0f, 1.0f) * 32767.0f);
                        convertedPcm[f * 2 + 1] = static_cast<int16_t>(std::clamp(right, -1.0f, 1.0f) * 32767.0f);
                    }
                    convertedOk = true;
                } else if (pwfx->wBitsPerSample == 16) {
                    const int16_t* sData = reinterpret_cast<const int16_t*>(pData);
                    for (UINT32 f = 0; f < numFramesRead; ++f) {
                        int16_t left = sData[f * srcChannels];
                        int16_t right = (srcChannels > 1) ? sData[f * srcChannels + 1] : left;
                        convertedPcm[f * 2 + 0] = left;
                        convertedPcm[f * 2 + 1] = right;
                    }
                    convertedOk = true;
                } else if (pwfx->wBitsPerSample == 32) {
                    const int32_t* iData = reinterpret_cast<const int32_t*>(pData);
                    for (UINT32 f = 0; f < numFramesRead; ++f) {
                        int32_t left = iData[f * srcChannels] >> 16;
                        int32_t right = ((srcChannels > 1) ? iData[f * srcChannels + 1] : iData[f * srcChannels]) >> 16;
                        convertedPcm[f * 2 + 0] = static_cast<int16_t>(std::clamp<int32_t>(left, -32768, 32767));
                        convertedPcm[f * 2 + 1] = static_cast<int16_t>(std::clamp<int32_t>(right, -32768, 32767));
                    }
                    convertedOk = true;
                }

                if (!convertedOk) {
                    pCaptureClient->ReleaseBuffer(numFramesRead);
                    continue;
                }

                const int16_t* pcmToSend = convertedPcm.data();
                uint32_t finalFrames = numFramesRead;

                if (srcSampleRate != 48000 && srcSampleRate > 0) {
                    finalFrames = static_cast<uint32_t>((static_cast<uint64_t>(numFramesRead) * 48000) / srcSampleRate);
                    if (finalFrames > 0) {
                        resampledPcm.resize(finalFrames * 2);
                        for (uint32_t i = 0; i < finalFrames; ++i) {
                            double srcPos = static_cast<double>(i) * srcSampleRate / 48000.0;
                            size_t idx0 = static_cast<size_t>(srcPos);
                            size_t idx1 = std::min(idx0 + 1, static_cast<size_t>(numFramesRead - 1));
                            float frac = static_cast<float>(srcPos - idx0);

                            float l0 = convertedPcm[idx0 * 2 + 0];
                            float l1 = convertedPcm[idx1 * 2 + 0];
                            float r0 = convertedPcm[idx0 * 2 + 1];
                            float r1 = convertedPcm[idx1 * 2 + 1];

                            resampledPcm[i * 2 + 0] = static_cast<int16_t>((1.0f - frac) * l0 + frac * l1);
                            resampledPcm[i * 2 + 1] = static_cast<int16_t>((1.0f - frac) * r0 + frac * r1);
                        }
                        pcmToSend = resampledPcm.data();
                    }
                }

                if (finalFrames > 0) {
                    AudioChunkHeader hdr{};
                    hdr.sampleRate = 48000;
                    hdr.channels = 2;
                    hdr.bitsPerSample = 16;
                    hdr.isSilent = 0;
                    hdr.sampleFrames = finalFrames;

                    const size_t pcmBytes = static_cast<size_t>(finalFrames) * 2 * sizeof(int16_t);
                    audioPacketScratch.resize(sizeof(hdr) + pcmBytes);
                    std::memcpy(audioPacketScratch.data(), &hdr, sizeof(hdr));
                    std::memcpy(audioPacketScratch.data() + sizeof(hdr), pcmToSend, pcmBytes);
                    sendHostEncryptedPacket(PacketType::AUDIO_STREAM_CHUNK, 0, audioPacketScratch.data(), audioPacketScratch.size());
                }
            }
        }

        pCaptureClient->ReleaseBuffer(numFramesRead);
    }

    cleanupCom();
#else
    // Linux captures the monitor of the default output here; macOS gets its sound with the screen stream, so it has no
    // source of its own. When nothing can be captured the session carries on without sound.
    std::unique_ptr<SystemAudioSource> source = sourceFactory_ ? sourceFactory_() : makeSystemAudioSource();
    const bool capturing = source && source->start([this](const int16_t* pcm, size_t frames) { sendHostSoundChunk(pcm, frames); });
    while (hostAudioActive_.load() && running_.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    if (capturing) source->stop();
#endif
}

void NetworkEngine::sendHostSoundChunk(const int16_t* stereo48k, size_t frames) {
    if (!stereo48k || frames == 0 || hostAudioSuspended_.load() || activeHostClientSock_.load() == ~uintptr_t(0)) return;
    AudioChunkHeader hdr{};
    hdr.sampleRate = 48000;
    hdr.channels = 2;
    hdr.bitsPerSample = 16;
    hdr.isSilent = 0;
    hdr.sampleFrames = static_cast<uint32_t>(frames);
    const size_t pcmBytes = frames * 2 * sizeof(int16_t);
    thread_local std::vector<uint8_t> packet;
    packet.resize(sizeof(hdr) + pcmBytes);
    std::memcpy(packet.data(), &hdr, sizeof(hdr));
    std::memcpy(packet.data() + sizeof(hdr), stereo48k, pcmBytes);
    sendHostEncryptedPacket(PacketType::AUDIO_STREAM_CHUNK, 0, packet.data(), packet.size());
}

void NetworkEngine::initViewerAudioPlayback() {
#if defined(_WIN32)
    std::lock_guard<std::mutex> lk(audioPlaybackMutex_);
    if (hWaveOut_) return;

    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 2;
    wfx.nSamplesPerSec = 48000;
    wfx.nAvgBytesPerSec = 48000 * 2 * sizeof(int16_t);
    wfx.nBlockAlign = 2 * sizeof(int16_t);
    wfx.wBitsPerSample = 16;
    wfx.cbSize = 0;

    MMRESULT res = waveOutOpen(&hWaveOut_, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL);
    if (res != MMSYSERR_NOERROR) {
        hWaveOut_ = nullptr;
        return;
    }

    for (size_t i = 0; i < 3; ++i) {
        waveBuffers_[i].assign(8192, 0);
        std::memset(&waveHeaders_[i], 0, sizeof(WAVEHDR));
        waveHeaders_[i].lpData = reinterpret_cast<LPSTR>(waveBuffers_[i].data());
        waveHeaders_[i].dwBufferLength = static_cast<DWORD>(waveBuffers_[i].size());
    }
    currentWaveIdx_ = 0;
#else
    // The player is made when the first sound arrives; this only opens the session for it.
    std::lock_guard<std::mutex> lk(audioPlaybackMutex_);
    viewerAudioOpen_ = true;
    viewerPlayerTried_ = false;
    viewerConvert_ = audio::ConvertState{};
#endif
}

void NetworkEngine::shutdownViewerAudioPlayback() {
#if defined(_WIN32)
    std::lock_guard<std::mutex> lk(audioPlaybackMutex_);
    if (!hWaveOut_) return;

    waveOutReset(hWaveOut_);
    for (size_t i = 0; i < 3; ++i) {
        if (waveHeaders_[i].dwFlags & WHDR_PREPARED) {
            waveOutUnprepareHeader(hWaveOut_, &waveHeaders_[i], sizeof(WAVEHDR));
        }
        waveHeaders_[i].dwFlags = 0;
    }
    waveOutClose(hWaveOut_);
    hWaveOut_ = nullptr;
#else
    // Under the lock, so no sound reaches a player after this returns.
    std::lock_guard<std::mutex> lk(audioPlaybackMutex_);
    viewerAudioOpen_ = false;
    if (viewerPlayer_) {
        viewerPlayer_->stop();
        viewerPlayer_.reset();
    }
#endif
}

void NetworkEngine::enqueueViewerAudioChunk(const uint8_t* payload, size_t len) {
#if defined(_WIN32)
    if (!payload || len < sizeof(AudioChunkHeader)) return;
    if (audioMuted_.load()) return;
    int volPercent = audioVolumePercent_.load();
    if (volPercent <= 0) return;

    AudioChunkHeader hdr{};
    std::memcpy(&hdr, payload, sizeof(hdr));
    if (hdr.isSilent || hdr.sampleFrames == 0 || hdr.bitsPerSample != 16 || hdr.channels == 0) return;
    if (hdr.sampleRate < 8000 || hdr.sampleRate > 192000 || hdr.channels > 8) return;
    // waveOut is opened for 48 kHz 16-bit stereo (4 bytes per frame); drop unsupported wire formats and cap frame count.
    if (hdr.sampleRate != 48000 || hdr.channels != 2) return;

    constexpr size_t kMaxAudioFrames = 96000;
    const size_t availFrames = (len - sizeof(AudioChunkHeader)) / (2 * sizeof(int16_t));
    const size_t frames = std::min<size_t>({ static_cast<size_t>(hdr.sampleFrames), availFrames, kMaxAudioFrames });
    if (frames == 0) return;
    const size_t pcmBytes = frames * 2 * sizeof(int16_t);

    const int16_t* inSamples = reinterpret_cast<const int16_t*>(payload + sizeof(AudioChunkHeader));
    const size_t sampleCount = frames * 2;

    std::lock_guard<std::mutex> lk(audioPlaybackMutex_);
    if (!hWaveOut_) return;

    WAVEHDR& curHdr = waveHeaders_[currentWaveIdx_];
    if (curHdr.dwFlags & WHDR_PREPARED) {
        if (!(curHdr.dwFlags & WHDR_DONE)) {
            return;
        }
        waveOutUnprepareHeader(hWaveOut_, &curHdr, sizeof(WAVEHDR));
        curHdr.dwFlags = 0;
    }

    if (waveBuffers_[currentWaveIdx_].size() < pcmBytes) {
        waveBuffers_[currentWaveIdx_].resize(pcmBytes);
    }

    int16_t* outSamples = reinterpret_cast<int16_t*>(waveBuffers_[currentWaveIdx_].data());
    if (volPercent == 100) {
        std::memcpy(outSamples, inSamples, pcmBytes);
    } else {
        float volScale = volPercent / 100.0f;
        for (size_t i = 0; i < sampleCount; ++i) {
            float s = static_cast<float>(inSamples[i]) * volScale;
            outSamples[i] = static_cast<int16_t>(std::clamp(s, -32768.0f, 32767.0f));
        }
    }

    curHdr.lpData = reinterpret_cast<LPSTR>(outSamples);
    curHdr.dwBufferLength = static_cast<DWORD>(pcmBytes);
    curHdr.dwFlags = 0;

    if (waveOutPrepareHeader(hWaveOut_, &curHdr, sizeof(WAVEHDR)) == MMSYSERR_NOERROR) {
        waveOutWrite(hWaveOut_, &curHdr, sizeof(WAVEHDR));
        currentWaveIdx_ = (currentWaveIdx_ + 1) % 3;
    }
#else
    if (len < sizeof(AudioChunkHeader) || audioMuted_.load()) return;
    const int volPercent = audioVolumePercent_.load();
    if (volPercent <= 0) return;
    AudioChunkHeader hdr{};
    std::memcpy(&hdr, payload, sizeof(hdr));
    if (hdr.isSilent || hdr.sampleFrames == 0 || hdr.bitsPerSample != 16 || hdr.channels == 0) return;
    // Anything outside what a sound device does is dropped, so a broken or hostile host cannot make the viewer resample
    // (and allocate) without bound.
    if (hdr.sampleRate < 8000 || hdr.sampleRate > 192000 || hdr.channels > 8) return;
    const size_t frames = std::min<size_t>({ static_cast<size_t>(hdr.sampleFrames), (len - sizeof(hdr)) / (hdr.channels * sizeof(int16_t)), size_t{96000} });
    if (frames == 0) return;

    std::lock_guard<std::mutex> lk(audioPlaybackMutex_);
    if (!viewerAudioOpen_) return;
    if (!viewerPlayer_) {
        if (viewerPlayerTried_) return;   // it could not start this session: stay silent without retrying every chunk
        viewerPlayerTried_ = true;
        auto player = playerFactory_ ? playerFactory_() : makeAudioPlayer();
        if (!player || !player->start()) return;
        viewerPlayer_ = std::move(player);
    }

    std::vector<int16_t> samples(frames * hdr.channels);
    std::memcpy(samples.data(), payload + sizeof(hdr), samples.size() * sizeof(int16_t));
    if (hdr.channels != 2 || hdr.sampleRate != 48000) {
        std::vector<int16_t> wire;
        audio::toWire({samples.data(), frames, hdr.channels, static_cast<int>(hdr.sampleRate), audio::SampleFormat::S16, false}, viewerConvert_, wire);
        samples.swap(wire);
    }
    if (samples.empty()) return;
    if (volPercent != 100) VoiceIntercom::applyGain(samples.data(), samples.size(), static_cast<float>(volPercent) / 100.0f);
    viewerPlayer_->play(samples.data(), samples.size() / 2);
#endif
}

// ---------------- Bidirectional Voice Intercom (Feature 4) ----------------

bool NetworkEngine::startVoiceIntercom(SessionTarget target) {
    SessionTarget resolved = target;
    if (resolved == SessionTarget::Auto) {
        if (viewerActive_.load() || viewerSock_.load() != ~uintptr_t(0)) resolved = SessionTarget::Viewer;
        else if (activeHostClientSock_.load() != ~uintptr_t(0)) resolved = SessionTarget::Host;
    }
    voiceIntercomTarget_.store(resolved);
    voiceIntercom_.startPlayback(48000, 1);

    return voiceIntercom_.startCapture([this, resolved](const uint8_t* pcm, size_t bytes, uint32_t sampleRate, uint8_t channels) {
        uint8_t safeCh = std::max<uint8_t>(1, channels);
        VoiceChunkHeader hdr{};
        hdr.sampleRate = sampleRate;
        hdr.channels = safeCh;
        hdr.bitsPerSample = 16;
        hdr.flags = 0x00;
        hdr.sampleFrames = static_cast<uint32_t>(bytes / (safeCh * sizeof(int16_t)));

        thread_local std::vector<uint8_t> tl_voicePacketScratch;
        tl_voicePacketScratch.resize(sizeof(hdr) + bytes);
        std::memcpy(tl_voicePacketScratch.data(), &hdr, sizeof(hdr));
        if (bytes > 0 && pcm) {
            std::memcpy(tl_voicePacketScratch.data() + sizeof(hdr), pcm, bytes);
        }

        sendToSessionTarget(resolved, PacketType::VOICE_INTERCOM_CHUNK, 0, tl_voicePacketScratch.data(), tl_voicePacketScratch.size());
    }, 48000, 1);
}

void NetworkEngine::stopVoiceIntercom(SessionTarget target) {
    SessionTarget currentTarget = voiceIntercomTarget_.load();
    if (target != SessionTarget::Auto && currentTarget != SessionTarget::Auto && currentTarget != target) {
        return;
    }
    SessionTarget sendTarget = (target != SessionTarget::Auto) ? target : currentTarget;

    VoiceChunkHeader hdr{};
    hdr.sampleRate = 48000;
    hdr.channels = 1;
    hdr.bitsPerSample = 16;
    hdr.flags = 0x04;
    hdr.sampleFrames = 0;

    sendToSessionTarget(sendTarget, PacketType::VOICE_INTERCOM_CHUNK, 0, &hdr, sizeof(hdr));

    voiceIntercom_.stopCapture();
    voiceIntercom_.stopPlayback();
    voiceIntercomTarget_.store(SessionTarget::Auto);
    hostMicLive_.store(false);
    voiceOpenFailed_.store(false);
}

bool NetworkEngine::isVoiceIntercomActive() const {
    return voiceIntercom_.isCapturing();
}

void NetworkEngine::setVoiceIntercomMicMuted(bool muted) {
    voiceIntercom_.setMicMuted(muted);
}

bool NetworkEngine::isVoiceIntercomMicMuted() const {
    return voiceIntercom_.isMicMuted();
}

float NetworkEngine::voiceIntercomInputLevel() const {
    return voiceIntercom_.inputLevel();
}

void NetworkEngine::setVoiceInputDevice(int id) {
    bool wasMonitoring = (voiceIntercom_.isCapturing() && !viewerActive_.load() && activeHostClientSock_.load() == ~uintptr_t(0));
    voiceIntercom_.setInputDeviceId(id);
    if (wasMonitoring) {
        voiceIntercom_.stopCapture();
        voiceIntercom_.startCapture(nullptr, 48000, 1);
    }
}

void NetworkEngine::setVoiceOutputDevice(int id) {
    voiceIntercom_.setOutputDeviceId(id);
}

bool NetworkEngine::startVoiceMonitor() {
    if (voiceIntercom_.isCapturing()) return true;
    return voiceIntercom_.startCapture(nullptr, 48000, 1);
}

void NetworkEngine::stopVoiceMonitor() {
    if (!viewerActive_.load() && activeHostClientSock_.load() == ~uintptr_t(0)) {
        if (voiceIntercom_.isCapturing()) {
            voiceIntercom_.stopCapture();
        }
    }
}

bool NetworkEngine::isVoiceMonitoring() const {
    return voiceIntercom_.isCapturing();
}

void NetworkEngine::handleIncomingVoiceChunk(const uint8_t* payload, size_t len, SessionTarget source) {
    if (!payload || len < sizeof(VoiceChunkHeader)) return;
    const auto* hdr = reinterpret_cast<const VoiceChunkHeader*>(payload);

    if (hdr->flags & 0x04) {
        SessionTarget activeTarget = voiceIntercomTarget_.load();
        if (source == SessionTarget::Auto || activeTarget == SessionTarget::Auto || activeTarget == source) {
            voiceIntercom_.stopCapture();
            voiceIntercom_.stopPlayback();
            voiceIntercomTarget_.store(SessionTarget::Auto);
            hostMicLive_.store(false);
            voiceOpenFailed_.store(false);
        }
        return;
    }

    const uint8_t* pcm = payload + sizeof(VoiceChunkHeader);
    size_t pcmBytes = len - sizeof(VoiceChunkHeader);
    if (pcmBytes == 0) return;

    uint32_t srate = (hdr->sampleRate >= 8000 && hdr->sampleRate <= 96000) ? hdr->sampleRate : 48000;
    uint8_t ch = (hdr->channels == 1 || hdr->channels == 2) ? hdr->channels : 1;

    if (!voiceOpenFailed_.load() && !voiceIntercom_.isPlaying() && !voiceIntercom_.startPlayback(srate, ch)) {
        voiceOpenFailed_.store(true);
    }
    voiceIntercom_.enqueuePlaybackChunk(pcm, pcmBytes, ch);

    const bool fromHostSession = (source == SessionTarget::Host) ||
                                 (source == SessionTarget::Auto && !viewerActive_.load());
    if (fromHostSession && !voiceOpenFailed_.load() && !voiceIntercom_.isCapturing() &&
        activeHostClientSock_.load() != ~uintptr_t(0)) {
        if (startVoiceIntercom(SessionTarget::Host)) {
            hostMicLive_.store(true);
            // The permission may have been taken away while the device opened.
            if ((hostLivePermissions_.load() & PERM_INPUT) == 0) stopVoiceIntercom(SessionTarget::Host);
        } else voiceOpenFailed_.store(true);
    }
}

} // namespace cppdesk
