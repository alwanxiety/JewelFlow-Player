#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// Pure scheduling helpers shared by the main loop and regression tests.
// All rates are expressed in frames per second; low-power modes use refresh
// rate divisors so consecutive presents stay on the display's vblank grid.
namespace FramePacing {

inline constexpr double kMinRefreshHz = 24.0;
inline constexpr double kMaxRefreshHz = 1000.0;

enum class Mode { Paused = 0, Standard = 1, Panel = 2, Active = 3 };

inline double normalizeRefreshHz(double hz, double fallback = 60.0) {
    if (!std::isfinite(hz) || hz < kMinRefreshHz || hz > kMaxRefreshHz) return fallback;
    // Keep fractional refresh rates (59.940, 119.880, ...) without float noise,
    // and absorb sub-0.05 Hz EDID/API noise so exact integer rates stay exact.
    double rounded = std::round(hz * 1000.0) / 1000.0;
    const double nearest = std::round(rounded);
    if (std::abs(rounded - nearest) < 0.05) rounded = nearest;
    return rounded;
}

inline double pausedDivisor(double hz) {
    hz = normalizeRefreshHz(hz);
    return std::clamp(std::round(hz / 4.0), 1.0, 255.0);
}

inline double standardDivisor(double hz) {
    hz = normalizeRefreshHz(hz);
    // A music-idle rate in the 30..40 FPS range, aligned to vblank.
    return std::clamp(std::ceil(hz / 40.0 - 1e-3), 1.0, 255.0);
}

inline double panelDivisor(double hz) {
    hz = normalizeRefreshHz(hz);
    // Static/open panels: largest refresh divisor not exceeding 60 FPS.
    return std::clamp(std::ceil(hz / 60.0 - 1e-3), 1.0, 255.0);
}

inline double activeDivisorForCap(double hz, double capFps) {
    hz = normalizeRefreshHz(hz);
    if (!(capFps > 0.0) || capFps >= hz - 0.01) return 1.0;
    return std::clamp(std::ceil(hz / capFps - 1e-3), 1.0, 255.0);
}

inline double targetFps(Mode mode, double hz, double activeCapFps = 0.0,
                        bool miniKaraoke = false) {
    hz = normalizeRefreshHz(hz);
    if (mode == Mode::Active) return hz / activeDivisorForCap(hz, activeCapFps);
    if (mode == Mode::Paused) return hz / pausedDivisor(hz);
    if (miniKaraoke) return std::min(60.0, hz);
    if (mode == Mode::Panel) return hz / panelDivisor(hz);
    return hz / standardDivisor(hz);
}

inline bool needsSoftwarePacing(Mode mode, double hz, double activeCapFps = 0.0) {
    hz = normalizeRefreshHz(hz);
    if (mode != Mode::Active) return true;
    return activeDivisorForCap(hz, activeCapFps) > 1.0 + 0.001;
}

inline double waitLeadSeconds(double periodSeconds) {
    return std::clamp(periodSeconds * 0.25, 0.00035, 0.0015);
}

// Updates the active target after a monitor/display configuration change.
// A few identical samples are required before switching, which filters out
// transient mode-set reports without adding latency to genuine changes.
class MonitorRefreshTracker {
public:
    explicit MonitorRefreshTracker(double initialHz = 60.0)
        : current_(normalizeRefreshHz(initialHz)) {}

    double current() const { return current_; }

    bool sample(double observedHz, double nowSeconds) {
        observedHz = normalizeRefreshHz(observedHz, current_);
        if (std::abs(observedHz - current_) < 0.05) {
            pending_ = 0.0;
            pendingCount_ = 0;
            return false;
        }
        if (std::abs(observedHz - pending_) >= 0.05) {
            pending_ = observedHz;
            pendingCount_ = 1;
        } else {
            ++pendingCount_;
        }
        lastSample_ = nowSeconds;
        if (pendingCount_ >= 2) {
            current_ = pending_;
            pendingCount_ = 0;
            return true;
        }
        return false;
    }

    void force(double hz) {
        current_ = normalizeRefreshHz(hz, current_);
        pending_ = 0.0;
        pendingCount_ = 0;
    }

private:
    double current_ = 60.0;
    double pending_ = 0.0;
    int pendingCount_ = 0;
    double lastSample_ = 0.0;
};

// Automatic performance fallback for the active mode. If frames are sustained
// slower than the current active target, step to the next refresh divisor.
// Recovery waits for a long stable period and restores one step at a time.
class AdaptiveActiveCap {
public:
    void reset() {
        divisor_ = 1.0;
        slowSeconds_ = 0.0;
        goodSeconds_ = 0.0;
    }

    double divisor() const { return divisor_; }
    bool degraded() const { return divisor_ > 1.0; }

    double update(double frameSeconds, double refreshHz, bool activeMode) {
        if (!activeMode) {
            slowSeconds_ = 0.0;
            goodSeconds_ = 0.0;
            if (divisor_ > 1.0) divisor_ = 1.0; // economy transitions reset the cap
            return refreshHz;
        }
        refreshHz = normalizeRefreshHz(refreshHz);
        if (!(frameSeconds > 0.0) || frameSeconds > 0.5) return refreshHz / divisor_;

        const double period = 1.0 / (refreshHz / divisor_);
        const bool slow = frameSeconds > period * 1.30;
        if (slow) {
            slowSeconds_ += frameSeconds;
            // A single scheduling hiccup must not erase the whole recovery
            // window; only sustained slow frames should hold the degraded cap.
            goodSeconds_ = std::max(0.0, goodSeconds_ - frameSeconds * 2.0);
            if (slowSeconds_ >= 0.35 && divisor_ < 8.0) {
                ++divisor_;
                slowSeconds_ = 0.0;
                goodSeconds_ = 0.0;
            }
        } else {
            slowSeconds_ = std::max(0.0, slowSeconds_ - frameSeconds * 0.25);
            if (divisor_ > 1.0) {
                goodSeconds_ += frameSeconds;
                if (goodSeconds_ >= 6.0) {
                    --divisor_;
                    goodSeconds_ = 0.0;
                }
            } else {
                goodSeconds_ = 0.0;
            }
        }
        return refreshHz / divisor_;
    }

private:
    double divisor_ = 1.0;
    double slowSeconds_ = 0.0;
    double goodSeconds_ = 0.0;
};

} // namespace FramePacing
