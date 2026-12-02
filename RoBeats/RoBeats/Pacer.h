#pragma once

// Loop pacing.
//
// Sleep(1) is quantised to the 15.6 ms system tick on current Windows builds,
// even after timeBeginPeriod(1), which capped the autoplayer at ~64 Hz: far too
// slow for a rhythm game. A high-resolution waitable timer gives ~1.4 ms
// (~700 Hz) without burning a CPU core.
//
// The rate is user configurable from the UI. Timer periods are whole
// milliseconds, so the requested rate is snapped to the nearest achievable
// period: 700 Hz -> 1 ms, 500 -> 2 ms, 250 -> 4 ms, 120 -> 8 ms, 60 -> 16 ms.
// A rate of 0 means "as fast as the scheduler allows" (period 1 ms).

#include <Windows.h>

class Pacer {
public:
    Pacer() {
        timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (timer)
            Arm(periodMs);
    }

    ~Pacer() {
        if (timer)
            CloseHandle(timer);
    }

    // hz <= 0 is treated as the fastest period the timer can produce.
    void SetHz(int hz) {
        int period = hz <= 0 ? 1 : (int)((1000.0 / hz) + 0.5);
        if (period < 1)
            period = 1;
        if (period > 100)
            period = 100;
        if (period == periodMs && armed)
            return;

        periodMs = period;
        if (timer)
            Arm(periodMs);
    }

    int PeriodMs() const { return periodMs; }

    void Wait() {
        if (armed && WaitForSingleObject(timer, periodMs * 4) == WAIT_OBJECT_0)
            return;

        // Fallback (timer unavailable or lost): yield instead of sleeping a
        // full tick.
        SwitchToThread();
    }

private:
    void Arm(int period) {
        LARGE_INTEGER due{};
        due.QuadPart = -10000LL * period; // relative, 100 ns units
        armed = SetWaitableTimer(timer, &due, period, nullptr, nullptr, FALSE) != FALSE;
    }

    HANDLE timer = nullptr;
    int periodMs = 1;
    bool armed = false;
};
