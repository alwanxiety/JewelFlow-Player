#pragma once

#include "Metadata.hpp"

#include <array>
#include <chrono>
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
    std::vector<std::jthread> m_workers;
};
