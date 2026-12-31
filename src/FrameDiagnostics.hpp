#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

// Lightweight opt-in diagnostics. Nothing here runs unless F3 or the
// JEWELFLOW_TELEMETRY_FILE CSV sink is active. The ring keeps fixed storage
// and percentiles are only sorted when a summary is requested (a few times
// per second), keeping instrumentation overhead out of the frame loop.
struct FrameDiagnosticSample {
    double intervalMs = 0.0;
    double cpuMs = 0.0;
    double gpuMs = -1.0;
    double swapMs = 0.0;
    double timerLateMs = 0.0;
    double inputLatencyMs = -1.0;
    double targetFps = 60.0;
    bool activeMode = false;
    int modeId = 0;
};

struct FrameDiagnosticSummary {
    double p50 = 0.0, p95 = 0.0, p99 = 0.0, p999 = 0.0;
    double low1Fps = 0.0, low01Fps = 0.0;
    double avgCpuMs = 0.0, avgGpuMs = 0.0, avgSwapMs = 0.0;
    double avgTimerLateMs = 0.0, avgInputLatencyMs = 0.0;
    uint64_t frames = 0;
    uint64_t activeFrames = 0;
    uint64_t economyFrames = 0;
    uint64_t realDropFrames = 0;
    uint64_t missedTargetFrames = 0;
    uint64_t transitions = 0;
    uint64_t over8_33 = 0, over12 = 0, over16_67 = 0, over25 = 0, over33_33 = 0, over50 = 0;
    uint64_t modeFrames[4] = {0, 0, 0, 0};
};

class FrameDiagnostics {
public:
    static constexpr size_t kCapacity = 2048;

    void reset() {
        count_ = 0;
        next_ = 0;
        lastMode_ = -1;
        summary_ = FrameDiagnosticSummary{};
        timerLateSum_ = 0.0;
        timerLateCount_ = 0;
        for (auto& v : interval_) v = 0.0;
        for (auto& v : cpu_) v = 0.0;
        for (auto& v : gpu_) v = 0.0;
        for (auto& v : swap_) v = 0.0;
        for (auto& v : inputLatency_) v = 0.0;
        gpuValid_.fill(0);
        inputLatencyValid_.fill(0);
    }

    void record(const FrameDiagnosticSample& s) {
        auto& sum = summary_;
        ++sum.frames;
        if (s.modeId >= 0 && s.modeId < 4) ++sum.modeFrames[s.modeId];
        if (lastMode_ >= 0 && s.modeId != lastMode_) ++sum.transitions;
        lastMode_ = s.modeId;

        if (!s.activeMode) {
            // Deliberately slow economy frames are excluded from active
            // percentiles, threshold counters, lows and missed targets.
            ++sum.economyFrames;
            return;
        }
        ++sum.activeFrames;

        interval_[next_] = s.intervalMs;
        cpu_[next_] = s.cpuMs;
        swap_[next_] = s.swapMs;
        if (s.gpuMs >= 0.0) {
            gpu_[next_] = s.gpuMs;
            gpuValid_[next_] = 1;
        } else {
            gpu_[next_] = 0.0;
            gpuValid_[next_] = 0;
        }
        if (s.inputLatencyMs >= 0.0) {
            inputLatency_[next_] = s.inputLatencyMs;
            inputLatencyValid_[next_] = 1;
        } else {
            inputLatency_[next_] = 0.0;
            inputLatencyValid_[next_] = 0;
        }
        if (s.timerLateMs > 0.0) {
            timerLateSum_ += s.timerLateMs;
            ++timerLateCount_;
        }
        next_ = (next_ + 1) % kCapacity;
        count_ = std::min(count_ + 1, kCapacity);

        if (s.intervalMs > 8.33) ++sum.over8_33;
        if (s.intervalMs > 12.0) ++sum.over12;
        if (s.intervalMs > 16.67) ++sum.over16_67;
        if (s.intervalMs > 25.0) ++sum.over25;
        if (s.intervalMs > 33.33) ++sum.over33_33;
        if (s.intervalMs > 50.0) ++sum.over50;

        const double periodMs = 1000.0 / std::max(1.0, s.targetFps);
        const double tolerance = periodMs * 1.5 + 0.25;
        if (s.intervalMs > tolerance) {
            ++sum.realDropFrames;
            const long missed = std::max(0L, std::lround(s.intervalMs / periodMs) - 1L);
            sum.missedTargetFrames += static_cast<uint64_t>(missed);
        }
    }

    // Recomputes percentiles/averages over the ring. Call at UI/summary cadence.
    const FrameDiagnosticSummary& summarize() {
        auto& sum = summary_;
        if (count_ == 0) return sum;
        std::vector<double> intervals(interval_.begin(), interval_.begin() + count_);
        std::sort(intervals.begin(), intervals.end());
        const auto pct = [&](double p) {
            if (intervals.empty()) return 0.0;
            size_t idx = static_cast<size_t>(std::ceil(p * intervals.size())) - 1;
            idx = std::min(idx, intervals.size() - 1);
            return intervals[idx];
        };
        sum.p50 = pct(0.50);
        sum.p95 = pct(0.95);
        sum.p99 = pct(0.99);
        sum.p999 = pct(0.999);
        const auto worstAvg = [&](double fraction) {
            const size_t n = std::max<size_t>(1, static_cast<size_t>(std::ceil(intervals.size() * fraction)));
            double total = 0.0;
            for (size_t i = intervals.size() - n; i < intervals.size(); ++i) total += intervals[i];
            const double avg = total / static_cast<double>(n);
            return avg > 0.0 ? 1000.0 / avg : 0.0;
        };
        sum.low1Fps = worstAvg(0.01);
        sum.low01Fps = worstAvg(0.001);

        double cpu = 0.0, swap = 0.0, gpu = 0.0, input = 0.0;
        uint64_t gpuN = 0, inputN = 0;
        for (size_t i = 0; i < count_; ++i) {
            cpu += cpu_[i];
            swap += swap_[i];
            if (gpuValid_[i]) { gpu += gpu_[i]; ++gpuN; }
            if (inputLatencyValid_[i]) { input += inputLatency_[i]; ++inputN; }
        }
        sum.avgCpuMs = cpu / static_cast<double>(count_);
        sum.avgSwapMs = swap / static_cast<double>(count_);
        sum.avgGpuMs = gpuN ? gpu / static_cast<double>(gpuN) : 0.0;
        sum.avgInputLatencyMs = inputN ? input / static_cast<double>(inputN) : 0.0;
        sum.avgTimerLateMs = timerLateCount_ ? timerLateSum_ / static_cast<double>(timerLateCount_) : 0.0;
        return sum;
    }

    const FrameDiagnosticSummary& latest() const { return summary_; }

private:
    std::array<double, kCapacity> interval_{};
    std::array<double, kCapacity> cpu_{};
    std::array<double, kCapacity> gpu_{};
    std::array<double, kCapacity> swap_{};
    std::array<double, kCapacity> inputLatency_{};
    std::array<uint8_t, kCapacity> gpuValid_{};
    std::array<uint8_t, kCapacity> inputLatencyValid_{};
    size_t next_ = 0;
    size_t count_ = 0;
    int lastMode_ = -1;
    double timerLateSum_ = 0.0;
    uint64_t timerLateCount_ = 0;
    FrameDiagnosticSummary summary_{};
};
