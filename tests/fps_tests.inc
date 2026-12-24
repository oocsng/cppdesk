// Frame rate: the chosen rate is the one that comes out

// Made-up times: each frame works for 12 ms, then sleeps until the pacer's next wake
void testFramePacerHoldsEachRate() {
    std::cout << "[FPS] the pacer holds 15, 30, 45 and 60...\n" << std::flush;
    using namespace std::chrono;
    for (const int fps : {15, 30, 45, 60}) {
        FramePacer pacer;
        steady_clock::time_point now{hours(1)};
        auto frame = [&] {
            now += milliseconds(12);
            now = std::max(now, pacer.nextWake(now, static_cast<uint8_t>(fps)));
        };
        frame();   // the first one starts the clock
        const auto start = now;
        for (int i = 0; i < 600; ++i) frame();
        const double offMs = duration<double, std::milli>(now - start).count() - 600'000.0 / fps;
        if (std::abs(offMs) > 1.0) std::cout << "  " << fps << " FPS: off by " << offMs << " ms\n";
        TEST_ASSERT(std::abs(offMs) <= 1.0);
    }
}

void testFramePacerAfterStall() {
    std::cout << "[FPS] the pacer does not catch up after a stall...\n" << std::flush;
    using namespace std::chrono;
    const auto isAbout = [](steady_clock::duration a, double ms) { return std::abs(duration<double, std::milli>(a).count() - ms) < 0.01; };
    FramePacer pacer;
    steady_clock::time_point now{hours(1)};
    now = pacer.nextWake(now, 60);
    now = pacer.nextWake(now, 60);
    now += milliseconds(500);
    TEST_ASSERT(pacer.nextWake(now, 60) == now);
    for (int i = 0; i < 5; ++i) {
        const auto wake = pacer.nextWake(now, 60);
        TEST_ASSERT(isAbout(wake - now, 1000.0 / 60));
        now = wake;
    }
    auto wake = pacer.nextWake(now, 30);   // a new rate counts from the next frame
    TEST_ASSERT(isAbout(wake - now, 1000.0 / 30));
    now = wake;
    wake = pacer.nextWake(now, 45);
    TEST_ASSERT(isAbout(wake - now, 1000.0 / 45));

    // A frame that is only a little late is made up for, so the average holds
    now = wake + milliseconds(20);
    TEST_ASSERT(isAbout(pacer.nextWake(now, 45) - wake, 1000.0 / 45));
}

void testFrameSleepIsAccurate() {
    std::cout << "[FPS] the wait for the next frame ends on time...\n" << std::flush;
    using namespace std::chrono;
#if defined(_WIN32)
    timeBeginPeriod(1);   // as WinMain does
#endif
    FramePacer pacer;
    std::vector<double> lateMs;
    for (int i = 0; i < 60; ++i) {
        const auto due = pacer.nextWake(steady_clock::now(), 60);
        sleepUntilFrame(due);
        lateMs.push_back(std::abs(duration<double, std::milli>(steady_clock::now() - due).count()));
    }
#if defined(_WIN32)
    timeEndPeriod(1);
#endif
    std::sort(lateMs.begin(), lateMs.end());
    if (lateMs[30] >= 4.0) std::cout << "  usually off by " << lateMs[30] << " ms\n";
    TEST_ASSERT(lateMs[30] < 4.0);   // the usual frame: a busy PC may delay single ones
}

void testFps() {
    testFramePacerHoldsEachRate();
    testFramePacerAfterStall();
    testFrameSleepIsAccurate();
}
