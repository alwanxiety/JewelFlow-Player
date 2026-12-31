#pragma once

#include "Metadata.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <span>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

// One adaptive upload budget shared by all cover, thumbnail and badge caches.
// It is reset once per frame using the current target FPS, so 240 Hz frames
// spend far less time on uploads than 30-60 Hz frames while guaranteeing that
// pending work makes progress every frame.
class SharedUploadBudget {
public:
    void beginFrame(int targetFps) {
        const double fps = targetFps > 0 ? static_cast<double>(targetFps) : 60.0;
        const double frameMs = 1000.0 / fps;
        budgetMs_ = std::clamp(frameMs * 0.18, 0.35, 1.25);
        maxUploads_ = fps >= 200.0 ? 2 : (fps >= 100.0 ? 4 : 8);
        usedMs_ = 0.0;
        uploads_ = 0;
    }
    bool canUpload() const {
        if (uploads_ == 0) return true;
        if (uploads_ >= maxUploads_) return false;
        return usedMs_ < budgetMs_;
    }
    void recordUpload(double milliseconds) {
        ++uploads_;
        if (milliseconds > 0.0) usedMs_ += milliseconds;
    }
    double budgetMs() const { return budgetMs_; }
    double usedMs() const { return usedMs_; }
    int uploads() const { return uploads_; }
    int maxUploads() const { return maxUploads_; }
    void resetForTests() { uploads_ = 0; usedMs_ = 0.0; budgetMs_ = 1.0; maxUploads_ = 8; }

private:
    double budgetMs_ = 1.0;
    double usedMs_ = 0.0;
    int uploads_ = 0;
    int maxUploads_ = 8;
};

inline SharedUploadBudget& sharedUploadBudget() {
    static SharedUploadBudget budget;
    return budget;
}

class CoverTextureCache {
public:
    static constexpr size_t kPlaceholderCount = 8;
    using Prepare = std::function<PreparedCover(const std::wstring&)>;
    explicit CoverTextureCache(Prepare prepare = {}, size_t budget = 128 * 1024 * 1024, size_t workerCount = 0);
    void init();
    void beginPlaceholderPreparation();
    bool sharePlaceholdersFrom(const CoverTextureCache& source);
    void update(std::span<const std::wstring_view> paths);
    size_t textureBytesInUse() const { return m_textureBytes; }
    uint64_t revision() const { return m_revision; }
    bool hasPendingWork() const { return m_workRequested; }
    void invalidate(const std::wstring& path);
    void shutdown();

    GLuint textureFor(const TrackData& track) const;
    GLuint textureFor(std::wstring_view path) const;
    std::pair<int, int> sourceSize(std::wstring_view path) const;
    std::optional<glm::vec3> accentFor(const std::wstring& path) const;

private:
    struct PathHash {
        using is_transparent = void;
        size_t operator()(std::wstring_view path) const { return std::hash<std::wstring_view>{}(path); }
    };

    struct Texture {
        GLuint id;
        size_t bytes;
        uint64_t lastFrame;
        std::optional<glm::vec3> accent;
        std::chrono::steady_clock::time_point retryAt;
        int sourceWidth;
        int sourceHeight;
    };

    struct Decoded {
        std::wstring path;
        PreparedCover cover;
    };

    struct InFlight {
        std::wstring path;
        bool discard = false;
    };

    struct PlaceholderPool {
        std::array<GLuint, kPlaceholderCount> ids{};
        ~PlaceholderPool();
    };

    void run(std::stop_token stop);
    void startWorkersLocked();
    void trim();

    std::unordered_map<std::wstring, Texture, PathHash, std::equal_to<>> m_textures;
    std::unordered_map<std::wstring, uint8_t> m_failedAttempts;
    std::shared_ptr<PlaceholderPool> m_placeholderPool;
    std::array<std::future<PreparedCover>, kPlaceholderCount> m_placeholderJobs;
    bool m_placeholderStarted = false;
    bool m_placeholderBorrowed = false;
    bool m_placeholdersReady = false;
    size_t m_textureBytes = 0;
    uint64_t m_frame = 0;
    uint64_t m_revision = 0;
    std::vector<std::wstring_view> m_missing;
    bool m_workRequested = false;

    std::mutex m_mutex;
    std::condition_variable_any m_ready;
    std::deque<std::wstring> m_jobs;
    std::deque<Decoded> m_decoded;
    std::vector<InFlight> m_decoding;
    Prepare m_prepare;
    const size_t m_budget;
    size_t m_workerCount = 0;
    bool m_workersStarted = false;
    bool m_shutdown = false;
    std::vector<std::jthread> m_workers;
};
