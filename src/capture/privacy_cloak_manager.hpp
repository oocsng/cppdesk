#pragma once

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include "../core/win_compat.hpp"
#endif
#include <atomic>
#include <vector>
#include <string>
#include <mutex>
#include <cstdint>
#include <memory>

namespace cppdesk {

class PrivacyCloakManager {
public:
    PrivacyCloakManager();
    ~PrivacyCloakManager();

    static const std::vector<std::wstring>& defaultSensitiveKeywords();

    void setEnabled(bool enabled) {
        std::lock_guard<std::mutex> lock(mutex_);
        enabled_ = enabled;
    }
    bool isEnabled() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return enabled_;
    }

    void setCustomKeywords(const std::string& commaSeparated);
    std::string customKeywords() const;

    void setRedactionStyle(uint8_t style) {
        std::lock_guard<std::mutex> lock(mutex_);
        redactionStyle_ = style;
    }
    uint8_t redactionStyle() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return redactionStyle_;
    }

    // Tests window title against sensitive patterns (case-insensitive)
    bool matchesSensitiveTitle(const std::wstring& title) const;

    // What to cover in a picture, in screen space
    struct Cover {
        std::vector<RECT> rects;
        bool lingers = false;   // some of it is for windows that are no longer there
        bool skip = false;      // no cover is sure to hide them: drop the picture
    };
    // Call before taking a picture. Follows the sensitive windows from then on while the cloak is enabled; the first call
    // waits until it can speak for the recent past.
    void watch();
    // Counts the milliseconds Windows' compositor has worked, while a cover lingers. 0 when the cloak is not in use.
    uint64_t clock() const;
    // Call after taking a picture. since is the clock() from just before it was taken.
    Cover cover(uint64_t since);
    void stopCompositorClockForTest(bool stop) { clockStopped_ = stop; }

    // Redacts sensitive rectangles directly within raw BGRA capture frame
    void redactCaptureBuffer(
        uint8_t* bgra,
        int width,
        int height,
        int monitorX,
        int monitorY,
        const std::vector<RECT>& sensitiveRects) const;

private:
    bool enabled_ = true;
    uint8_t redactionStyle_ = 0; // 0 = Solid Charcoal, 1 = Mosaic
    std::vector<std::wstring> keywords_;
    mutable std::mutex mutex_;
    std::atomic<bool> clockStopped_{ false };
    class WindowWatch;
    std::unique_ptr<WindowWatch> watch_;   // Windows only, while in use; for the capturing thread alone
};

} // namespace cppdesk
