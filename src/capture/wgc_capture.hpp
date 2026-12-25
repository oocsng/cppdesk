#pragma once

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace cppdesk {

// Windows Graphics Capture of one monitor, for PCs that refuse desktop duplication. Without the cursor (the app draws
// its own) and, where Windows allows it, without the yellow border.
class WgcCapture {
public:
    WgcCapture();
    ~WgcCapture();

    bool start(HMONITOR monitor);
    void stop();
    bool running() const;
    HMONITOR monitor() const;   // the one being captured, null when not running

    // Waits up to 10 ms for a new picture and copies it. False when there is none since the start, or when the capture
    // has ended (the monitor or the graphics device is gone, or no first picture came within a second). Without a new one,
    // bgra, w and h are left alone.
    bool copyLatest(std::vector<uint8_t>& bgra, int& w, int& h, bool& isNew);
    void withholdPicturesForTest();   // while running

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;   // set while running
};

} // namespace cppdesk
#endif
