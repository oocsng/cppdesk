#pragma once

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/event.h>
#include <unistd.h>
#endif

#include <chrono>
#include <cstdint>
#include <thread>

namespace cppdesk {

// Times the sharing loop: frames are due exactly 1/rate apart, so a late one is made up for and the average holds.
class FramePacer {
public:
    std::chrono::steady_clock::time_point nextWake(std::chrono::steady_clock::time_point now, uint8_t fps) {
        const std::chrono::nanoseconds frame(1'000'000'000 / fps);
        due_ += frame;
        if (now - due_ > frame) due_ = now;   // the first frame, or a stall: do not bunch frames up to catch up
        return due_;
    }

private:
    std::chrono::steady_clock::time_point due_{};
};

// Waits for the pacer's next wake. On Windows the standard library's sleep usually ends 9 ms late, whatever timer
// precision the app asked for; Sleep keeps to it. It ends up to 1 ms early, which the next deadline makes up for.
// macOS puts ordinary timers together to save power, which left 40 of 60 frames; one marked critical ends on time.
inline void sleepUntilFrame(std::chrono::steady_clock::time_point due) {
#if defined(_WIN32)
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(due - std::chrono::steady_clock::now()).count();
    if (left > 0) Sleep(static_cast<DWORD>(left));
#elif defined(__APPLE__)
    struct Queue {
        int fd = kqueue();
        ~Queue() { if (fd >= 0) close(fd); }
    };
    static thread_local Queue queue;
    const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(due - std::chrono::steady_clock::now()).count();
    if (left <= 0) return;
    struct kevent64_s timer, ended;
    EV_SET64(&timer, 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_NSECONDS | NOTE_CRITICAL, left, 0, 0, 0);
    if (kevent64(queue.fd, &timer, 1, &ended, 1, 0, nullptr) != 1) std::this_thread::sleep_until(due);
#else
    std::this_thread::sleep_until(due);
#endif
}

} // namespace cppdesk
