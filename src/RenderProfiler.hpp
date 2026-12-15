#pragma once

#include <glad/glad.h>

#include <array>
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
                timings.fill(0.0f);
                for (int i = 0; i < sample.count; ++i) {
                    GLuint64 begin = 0, end = 0;
                    glGetQueryObjectui64v(sample.ids[i * 2], GL_QUERY_RESULT, &begin);
                    glGetQueryObjectui64v(sample.ids[i * 2 + 1], GL_QUERY_RESULT, &end);
                    if (end >= begin) timings[static_cast<size_t>(sample.stages[i])] += static_cast<float>(end - begin) * 1.0e-6f;
                }
                measured = true;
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
        if (active->count) ++pending;
        active = nullptr;
    }

    void shutdown() {
        if (!initialized) return;
        for (auto& sample : ring) glDeleteQueries(static_cast<GLsizei>(sample.ids.size()), sample.ids.data());
        initialized = measured = false;
        active = nullptr;
        pending = readIndex = 0;
    }

    void draw(unsigned triangles, unsigned instances = 1) {
        ++current.draws;
        current.triangles += triangles * instances;
    }
    void bind(unsigned count = 1) { current.textureBinds += count; }
    void blit(unsigned count = 1) { current.blits += count; }
    void cachedBackdrop(bool cached) { current.backdropCached = cached; }

private:
    static constexpr int kMaxSpans = 20;
    struct Sample {
        std::array<GLuint, kMaxSpans * 2> ids{};
        std::array<RenderStage, kMaxSpans> stages{};
        int count = 0;
    };

    int start(RenderStage stage) {
        if (!active || active->count == kMaxSpans) return -1;
        const int index = active->count++;
        active->stages[index] = stage;
        glQueryCounter(active->ids[index * 2], GL_TIMESTAMP);
        return index;
    }
    void stop(int index) { glQueryCounter(active->ids[index * 2 + 1], GL_TIMESTAMP); }

    Counters current, last;
    std::array<Sample, 6> ring{};
    std::array<float, kRenderStageCount> timings{};
    Sample* active = nullptr;
    size_t readIndex = 0, pending = 0;
    uint64_t frame = 0;
    bool initialized = false, measured = false;
};
