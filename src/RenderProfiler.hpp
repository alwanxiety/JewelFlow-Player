#pragma once

#include <glad/glad.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

enum class RenderStage : uint8_t { Background, Shadows, Cases, Reflections, Badges, Animated, Resolve, Interface, Blur, Count };
inline constexpr size_t kRenderStageCount = static_cast<size_t>(RenderStage::Count);

class RenderProfiler {
public:
    struct Counters {
        unsigned draws = 0;
        unsigned triangles = 0;
        unsigned textureBinds = 0;
        unsigned blits = 0;
        bool backdropCached = false;
        unsigned textureBindSkips = 0;
    };

    class Scope {
    public:
        Scope(RenderProfiler* profiler, RenderStage stage)
            : profiler(profiler), index(profiler ? profiler->start(stage) : -1) {}
        ~Scope() {
            if (index >= 0) profiler->stop(index);
        }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        RenderProfiler* profiler;
        int index;
    };

    const Counters& lastCounters() const { return last; }
    const std::array<float, kRenderStageCount>& gpuMs() const { return timings; }
    bool hasGpuSample() const { return measured; }
    uint64_t sampleSerial() const { return serial; }

    void setFrameContext(double timeSeconds, int fps) {
        currentTime = timeSeconds;
        const int mode = modeIndexForFps(fps);
        if (mode != currentMode) {
            currentMode = mode;
            refreshDisplay();
        }
    }

    // Invalidates the current measurement epoch (AA switch, FBO/window resize, F3 reopen).
    // In-flight timestamp queries are drained non-blockingly and discarded by epoch.
    void resetMeasurements() {
        ++epoch;
        for (auto& s : modeStats) s = {};
        timings.fill(0.0f);
        measured = false;
    }

    void beginFrame() {
        current = {};
        if (glQueryCounter == nullptr) return;
        if (!initialized) {
            for (auto& sample : ring) glGenQueries(static_cast<GLsizei>(sample.ids.size()), sample.ids.data());
            initialized = true;
        }
        // Only check the oldest sample and only publish when its last timestamp is ready.
        if (pending) {
            auto& sample = ring[readIndex];
            GLint available = 0;
            glGetQueryObjectiv(sample.ids[(sample.count - 1) * 2 + 1], GL_QUERY_RESULT_AVAILABLE, &available);
            if (available) {
                std::array<float, kRenderStageCount> sampleTimings{};
                for (int i = 0; i < sample.count; ++i) {
                    GLuint64 begin = 0, end = 0;
                    glGetQueryObjectui64v(sample.ids[i * 2], GL_QUERY_RESULT, &begin);
                    glGetQueryObjectui64v(sample.ids[i * 2 + 1], GL_QUERY_RESULT, &end);
                    if (end >= begin) {
                        sampleTimings[static_cast<size_t>(sample.stages[i])] +=
                            static_cast<float>(end - begin) * 1.0e-6f;
                    }
                }
                if (sample.epoch == epoch) {
                    auto& stats = modeStats[static_cast<size_t>(sample.modeIndex)];
                    const double dt = sample.time - stats.lastTime;
                    const float alpha = (!stats.hasValue || dt <= 0.0 || dt > 4.0)
                        ? 1.0f
                        : static_cast<float>(1.0 - std::exp(-dt / kSmoothTauSeconds));
                    for (size_t i = 0; i < kRenderStageCount; ++i) {
                        stats.ema[i] = stats.hasValue
                            ? stats.ema[i] + (sampleTimings[i] - stats.ema[i]) * alpha
                            : sampleTimings[i];
                    }
                    stats.hasValue = true;
                    stats.lastTime = sample.time;
                    ++serial;
                    refreshDisplay();
                }
                --pending;
                readIndex = (readIndex + 1) % ring.size();
            }
        }
        if (++frame % 12 == 0 && pending < ring.size()) {
            active = &ring[(readIndex + pending) % ring.size()];
            active->count = 0;
        }
    }

    void endFrame() {
        last = current;
        if (!active) return;
        if (active->count) {
            active->epoch = epoch;
            active->modeIndex = currentMode;
            active->time = currentTime;
            ++pending;
        }
        active = nullptr;
    }

    void shutdown() {
        if (!initialized) return;
        for (auto& sample : ring) glDeleteQueries(static_cast<GLsizei>(sample.ids.size()), sample.ids.data());
        initialized = measured = false;
        active = nullptr;
        pending = readIndex = 0;
        for (auto& s : modeStats) s = {};
        timings.fill(0.0f);
    }

    void draw(unsigned triangles, unsigned instances = 1) {
        ++current.draws;
        current.triangles += triangles * instances;
    }
    void bind(unsigned count = 1) { current.textureBinds += count; }
    void blit(unsigned count = 1) { current.blits += count; }
    void cachedBackdrop(bool cached) { current.backdropCached = cached; }
    void addSubmitted(unsigned draws, unsigned triangles, unsigned binds, unsigned skippedBinds = 0) {
        current.draws += draws;
        current.triangles += triangles;
        current.textureBinds += binds;
        current.textureBindSkips += skippedBinds;
    }

private:
    static constexpr int kMaxSpans = 20;
    static constexpr double kSmoothTauSeconds = 0.75;
    struct Sample {
        std::array<GLuint, kMaxSpans * 2> ids{};
        std::array<RenderStage, kMaxSpans> stages{};
        int count = 0;
        uint64_t epoch = 0;
        int modeIndex = 0;
        double time = 0.0;
    };
    struct ModeStats {
        bool hasValue = false;
        double lastTime = 0.0;
        std::array<float, kRenderStageCount> ema{};
    };

    static int modeIndexForFps(int fps) {
        switch (fps) {
            case 4: return 0;
            case 30: return 1;
            case 60: return 2;
            case 120: return 3;
            default: return 4;
        }
    }

    void refreshDisplay() {
        const auto& stats = modeStats[static_cast<size_t>(currentMode)];
        measured = stats.hasValue;
        timings = stats.hasValue ? stats.ema : std::array<float, kRenderStageCount>{};
    }

    int start(RenderStage stage) {
        if (!active || active->count == kMaxSpans) return -1;
        const int index = active->count++;
        active->stages[index] = stage;
        glQueryCounter(active->ids[index * 2], GL_TIMESTAMP);
        return index;
    }
    void stop(int index) { glQueryCounter(active->ids[index * 2 + 1], GL_TIMESTAMP); }

    Counters current, last;
    std::array<Sample, 2> ring{};
    uint64_t serial = 0;
    std::array<ModeStats, 5> modeStats{};
    std::array<float, kRenderStageCount> timings{};
    Sample* active = nullptr;
    size_t readIndex = 0, pending = 0;
    uint64_t frame = 0;
    uint64_t epoch = 1;
    int currentMode = 0;
    double currentTime = 0.0;
    bool initialized = false, measured = false;
};

inline RenderProfiler* g_activeRenderProfiler = nullptr;
