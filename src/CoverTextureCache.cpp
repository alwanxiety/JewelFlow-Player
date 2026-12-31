#include "CoverTextureCache.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <future>
#include <unordered_set>
#include <utility>

namespace {

constexpr size_t kMaxCachedEntries = 128;
constexpr size_t kMaxDecodedCovers = 8;
constexpr size_t kDecodedQueueBudget = 8 * 1024 * 1024;
constexpr size_t kMaxUploadsPerFrame = 8;

size_t textureBytes(int width, int height) {
    size_t bytes = 0;
    while (width > 1 || height > 1) {
        bytes += static_cast<size_t>(width) * height * 4;
        width = std::max(1, width / 2);
        height = std::max(1, height / 2);
    }
    return bytes + 4;
}

}

CoverTextureCache::PlaceholderPool::~PlaceholderPool() {
    for (GLuint id : ids) {
        if (id) glDeleteTextures(1, &id);
    }
}

CoverTextureCache::CoverTextureCache(Prepare prepare, size_t budget, size_t workerCount)
    : m_prepare(std::move(prepare)), m_budget(budget) {
    if (workerCount == 0) {
        const unsigned hw = std::thread::hardware_concurrency();
        workerCount = std::clamp<size_t>((static_cast<size_t>(hw) + 1) / 2, 2, 4);
    }
    m_workerCount = std::max<size_t>(1, workerCount);
    m_workers.reserve(m_workerCount);
}

void CoverTextureCache::startWorkersLocked() {
    if (m_workersStarted || m_shutdown || m_workerCount == 0) return;
    m_workersStarted = true;
    for (size_t i = 0; i < m_workerCount; ++i) {
        m_workers.emplace_back([this](std::stop_token stop) { run(stop); });
    }
}

void CoverTextureCache::beginPlaceholderPreparation() {
    if (m_placeholderStarted) return;
    m_placeholderStarted = true;
    if (!m_placeholderPool) {
        m_placeholderPool = std::make_shared<PlaceholderPool>();
    }
    for (size_t i = 0; i < kPlaceholderCount; ++i) {
        m_placeholderJobs[i] = std::async(std::launch::async, [i]() {
            return MetadataParser::prepareFallbackCover(MetadataParser::fallbackAccent(static_cast<int>(i)));
        });
    }
}

bool CoverTextureCache::sharePlaceholdersFrom(const CoverTextureCache& source) {
    if (m_placeholderStarted || m_placeholderPool || !source.m_placeholderPool || !source.m_placeholdersReady) {
        return false;
    }
    m_placeholderPool = source.m_placeholderPool;
    m_placeholderStarted = true;
    m_placeholderBorrowed = true;
    m_placeholdersReady = true;
    return true;
}

void CoverTextureCache::init() {
    beginPlaceholderPreparation();
    if (m_placeholderBorrowed) return;
    for (size_t i = 0; i < kPlaceholderCount; ++i) {
        m_placeholderPool->ids[i] = MetadataParser::uploadPreparedCover(m_placeholderJobs[i].get());
    }
    m_placeholdersReady = true;
}

GLuint CoverTextureCache::textureFor(const TrackData& track) const {
    if (const auto cover = textureFor(std::wstring_view(track.coverImagePath))) return cover;
    if (!m_placeholderPool) return 0;

    const auto& placeholders = m_placeholderPool->ids;
    GLuint closest = placeholders.front();
    float distance = 4.0f;
    for (size_t i = 0; i < placeholders.size(); ++i) {
        const auto diff = MetadataParser::fallbackAccent(static_cast<int>(i)) - track.accentColor;
        const float candidate = glm::dot(diff, diff);
        if (candidate < distance) {
            distance = candidate;
            closest = placeholders[i];
        }
    }
    return closest;
}

GLuint CoverTextureCache::textureFor(std::wstring_view path) const {
    const auto it = m_textures.find(path);
    return it == m_textures.end() ? 0 : it->second.id;
}

std::optional<glm::vec3> CoverTextureCache::accentFor(const std::wstring& path) const {
    const auto it = m_textures.find(path);
    return it == m_textures.end() ? std::nullopt : it->second.accent;
}

std::pair<int, int> CoverTextureCache::sourceSize(std::wstring_view path) const {
    const auto it = m_textures.find(path);
    if (it == m_textures.end()) return {};
    return {it->second.sourceWidth, it->second.sourceHeight};
}

void CoverTextureCache::update(std::span<const std::wstring_view> paths) {
    {
        std::lock_guard lock(m_mutex);
        if (m_shutdown) return;
    }
    ++m_frame;
    m_missing.clear();
    std::unordered_set<std::wstring_view> seen;
    seen.reserve(paths.size());
    for (const auto path : paths) {
        if (path.empty()) continue;
        auto it = m_textures.find(path);
        if (it != m_textures.end() && !it->second.id &&
            std::chrono::steady_clock::now() >= it->second.retryAt) {
            m_textures.erase(it);
            it = m_textures.end();
        }
        if (it != m_textures.end()) {
            it->second.lastFrame = m_frame;
        } else if (seen.insert(path).second) {
            m_missing.push_back(path);
        }
    }

    const std::unordered_set<std::wstring_view> wanted(m_missing.begin(), m_missing.end());
    std::vector<Decoded> uploads;
    uploads.reserve(kMaxUploadsPerFrame);
    auto& uploadBudget = sharedUploadBudget();
    if (m_workRequested || !m_missing.empty()) {
        {
            std::lock_guard lock(m_mutex);
            std::erase_if(m_decoded, [&](const Decoded& entry) { return !wanted.contains(entry.path); });
            for (auto& entry : m_decoding) {
                if (!wanted.contains(entry.path)) entry.discard = true;
                else entry.discard = false;
            }
            for (const auto path : m_missing) {
                if (uploads.size() >= kMaxUploadsPerFrame) break;
                const auto it = std::find_if(m_decoded.begin(), m_decoded.end(),
                    [&](const Decoded& entry) { return entry.path == path; });
                if (it != m_decoded.end()) {
                    uploads.push_back(std::move(*it));
                    m_decoded.erase(it);
                }
            }
            const auto hasDecoded = [&](std::wstring_view path) {
                return std::any_of(m_decoded.begin(), m_decoded.end(),
                    [&](const Decoded& entry) { return entry.path == path; });
            };
            m_jobs.clear();
            for (const auto path : m_missing) {
                const bool inUploads = std::any_of(uploads.begin(), uploads.end(),
                    [&](const Decoded& entry) { return entry.path == path; });
                const bool inFlights = std::any_of(m_decoding.begin(), m_decoding.end(),
                    [&](const InFlight& entry) { return entry.path == path; });
                if (inUploads || inFlights || hasDecoded(path)) continue;
                m_jobs.emplace_back(path);
            }
            size_t activeDecoding = 0;
            for (const auto& entry : m_decoding) if (!entry.discard) ++activeDecoding;
            m_workRequested = !m_missing.empty() || !m_decoded.empty() || activeDecoding > 0 || !m_jobs.empty();
            if (!m_jobs.empty()) startWorkersLocked();
        }
        m_ready.notify_all();
    }

    std::vector<Decoded> leftover;
    size_t uploadedCount = 0;
    for (auto& item : uploads) {
        if (!uploadBudget.canUpload()) {
            leftover.push_back(std::move(item));
            continue;
        }
        const auto uploadStarted = std::chrono::steady_clock::now();
        const GLuint id = MetadataParser::uploadPreparedCover(item.cover);
        uploadBudget.recordUpload(
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - uploadStarted).count());
        const size_t bytes = id ? textureBytes(item.cover.width, item.cover.height) : 0;
        m_textureBytes += bytes;
        if (id) ++m_revision;
        if (id) {
            m_failedAttempts.erase(item.path);
        }
        const int attempts = id ? 0 : std::min(255, static_cast<int>(m_failedAttempts[item.path]) + 1);
        const uint8_t failures = static_cast<uint8_t>(attempts);
        if (!id) m_failedAttempts[item.path] = failures;
        const auto nowPoint = std::chrono::steady_clock::now();
        const int shift = std::min(std::max(0, attempts - 1), 5);
        const auto retryAt = id
            ? std::chrono::steady_clock::time_point::max()
            : nowPoint + std::chrono::seconds(std::min(600, 15 << shift));
        std::erase(m_missing, std::wstring_view(item.path));
        m_textures.emplace(std::move(item.path), Texture{id, bytes, m_frame, item.cover.accent, retryAt,
                                                        item.cover.sourceWidth, item.cover.sourceHeight});
        ++uploadedCount;
    }
    if (!leftover.empty()) {
        std::lock_guard lock(m_mutex);
        for (auto it = leftover.rbegin(); it != leftover.rend(); ++it) {
            m_decoded.push_front(std::move(*it));
        }
    }
    if (uploadedCount > 0 || !leftover.empty()) {
        std::lock_guard lock(m_mutex);
        size_t activeDecoding = 0;
        for (const auto& entry : m_decoding) if (!entry.discard) ++activeDecoding;
        m_workRequested = !m_missing.empty() || !m_decoded.empty() || activeDecoding > 0 || !m_jobs.empty();
    }
    trim();
}

void CoverTextureCache::trim() {
    while (m_textureBytes > m_budget || m_textures.size() > kMaxCachedEntries) {
        auto oldest = m_textures.end();
        for (auto it = m_textures.begin(); it != m_textures.end(); ++it) {
            if (it->second.lastFrame != m_frame && (oldest == m_textures.end() ||
                it->second.lastFrame < oldest->second.lastFrame)) oldest = it;
        }
        // Keep the current frame intact even if an unusually wide window needs more textures.
        if (oldest == m_textures.end()) return;
        if (oldest->second.id) {
            glDeleteTextures(1, &oldest->second.id);
            ++m_revision;
        }
        m_textureBytes -= oldest->second.bytes;
        m_textures.erase(oldest);
    }
}

void CoverTextureCache::invalidate(const std::wstring& path) {
    const auto it = m_textures.find(path);
    if (it != m_textures.end()) {
        if (it->second.id) {
            glDeleteTextures(1, &it->second.id);
            ++m_revision;
        }
        m_textureBytes -= it->second.bytes;
        m_textures.erase(it);
    }
    m_failedAttempts.erase(path);
    std::lock_guard lock(m_mutex);
    std::erase(m_jobs, path);
    std::erase_if(m_decoded, [&](const Decoded& item) { return item.path == path; });
    for (auto& entry : m_decoding) {
        if (entry.path == path) entry.discard = true;
    }
}

void CoverTextureCache::run(std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::wstring path;
        {
            std::unique_lock lock(m_mutex);
            if (!m_ready.wait(lock, stop, [this] {
                    if (m_jobs.empty()) return false;
                    size_t activeDecoding = 0;
                    for (const auto& entry : m_decoding) if (!entry.discard) ++activeDecoding;
                    if (m_decoded.size() + activeDecoding >= kMaxDecodedCovers) return false;
                    size_t queuedBytes = 0;
                    for (const auto& entry : m_decoded) queuedBytes += entry.cover.pixels.size();
                    return queuedBytes < kDecodedQueueBudget;
                }) ||
                stop.stop_requested()) return;
            path = std::move(m_jobs.front());
            m_jobs.pop_front();
            m_decoding.push_back({path, false});
        }

        PreparedCover cover;
        try {
            cover = m_prepare ? m_prepare(path) : MetadataParser::prepareCoverFromFile(path, true);
        } catch (const std::exception&) {
            // A bad image must not kill the worker or be retried every frame.
        }
        {
            std::lock_guard lock(m_mutex);
            const auto it = std::find_if(m_decoding.begin(), m_decoding.end(),
                [&](const InFlight& entry) { return entry.path == path; });
            const bool discard = it != m_decoding.end() && it->discard;
            if (it != m_decoding.end()) m_decoding.erase(it);
            if (!discard && !m_shutdown) m_decoded.push_back({std::move(path), std::move(cover)});
        }
        m_ready.notify_all();
    }
}

void CoverTextureCache::shutdown() {
    std::vector<std::jthread> workers;
    {
        std::lock_guard lock(m_mutex);
        if (m_shutdown) return;
        m_shutdown = true;
        workers.swap(m_workers);
        m_jobs.clear();
        m_decoded.clear();
        m_decoding.clear();
        m_workRequested = false;
    }
    for (auto& worker : workers) worker.request_stop();
    m_ready.notify_all();
    for (auto& worker : workers) if (worker.joinable()) worker.join();
    for (auto& [path, texture] : m_textures) {
        if (texture.id) glDeleteTextures(1, &texture.id);
    }
    m_textures.clear();
    m_failedAttempts.clear();
    m_textureBytes = 0;
    m_placeholderPool.reset();
    m_placeholdersReady = false;
}
