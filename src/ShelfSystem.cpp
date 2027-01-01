#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include "ShelfSystem.hpp"
#include "ShelfLogic.hpp"

#include "ApplicationState.hpp"
#include "YandexMusicManager.hpp"
#include "StoragePaths.hpp"
#include "CoverFetcher.hpp"
#include "LibraryLoader.hpp"
#include "Telemetry.hpp"

#include <glad/glad.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <iterator>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <utility>

namespace fs = std::filesystem;

extern std::vector<TrackData> g_playlist;
extern std::vector<int> g_visibleIndices;
extern std::vector<float> g_hoverWeights;
extern std::vector<int> g_activeHover;
extern int g_lastHoverIndex;
extern float g_shelfScroll;
extern float g_targetScroll;
extern int g_selectedTrack;
extern int g_activePlayingTrack;
extern char g_searchQuery[256];
extern bool g_searchDirty;
extern std::string g_lastSearchQuery;
extern SearchSource g_searchSource;
extern SearchSource g_lastSearchSource;
extern std::unordered_map<std::wstring, int> g_trackPaths;
extern PendingPlayback g_pendingPlayback;
extern CoverFetcher& g_coverFetcher;
extern CoverTextureCache g_coverTextures;

using ShelfSystem::OverviewPhase;
using ShelfSystem::OverviewPose;

namespace ShelfSystem {
void requestVkMetaOverridesLoad(int accountId);
void processVkMetaOverrideEvents();
}

namespace {

constexpr float kVkSpacing = 0.21f;
constexpr float kVkShelfStartX = -1.20f;

double steadyNowSec() {
    return static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count()) / 1.0e6;
}

struct VkState {
    std::vector<TrackData> playlist;
    std::vector<VkShelfTrack> tracks;
    std::unordered_map<std::string, int> idToIndex;
    std::vector<int> visible;
    std::vector<float> hoverWeights;
    std::vector<int> activeHover;
    int lastHoverIndex = -1;
    float scroll = 0.0f;
    float targetScroll = 0.0f;
    int selected = -1;
    std::vector<int> statusKinds;
    std::vector<float> statusProgress;
    std::vector<int> statusPrevKinds;
    std::vector<float> statusBlend;
    std::vector<double> statusChangeAt;
    std::vector<uint8_t> statusInitialized;

    bool loaded = false;
    bool initialRequested = false;
    bool initialInFlight = false;
    bool pageInFlight = false;
    bool cacheFillBlocked = false;
    int cacheFillBlockedAtCount = -1;
    bool hasMore = false;
    bool complete = false;
    int cachedCount = 0;
    int total = -1;
    int accountId = 0;

    bool syncing = false;
    bool reloadAfterSync = false;
    bool reloadInFlight = false;
    bool syncStartInFlight = false;
    bool syncPollInFlight = false;
    bool syncCancelInFlight = false;
    double nextSyncPollAt = 0.0;
    double nextPageAllowedAt = 0.0;
    double lastVkScrollTime = -10.0;
    double lastVkUserActionTime = -10.0;
    double lastVkVisibleChangeTime = -10.0;
    int lastVkVisibleFirst = -1;
    int lastVkVisibleLast = -1;
    float lastObservedScroll = 0.0f;

    std::string errorCode;
    std::string errorMessage;
    bool sessionExpired = false;
    bool authRequired = false;
    bool stopped = false;
    bool autoBlocked = false;
    bool authBlocked = false;
    bool antiAbuseBlocked = false;
    bool needsFullSync = false;
    bool cachePreviewAttempted = false;
    bool startupCacheOnly = false;
    bool startupAutoSyncArmed = false;
    bool startupAutoSyncAttempted = false;
    double startupAutoSyncAfter = 0.0;
    bool manualLoadRequired = false;
    bool bridgeRetry = false;
    int bridgeRetryCount = 0;
    double bridgeRetryAt = 0.0;
    double cooldownUntil = 0.0;

    std::string savedQuery;
    SearchSource savedSource = SearchSource::Local;
    uint64_t generation = 0;
    uint64_t orderVersion = 1;
};

VkState g_vk;
ShelfKind g_activeShelf = ShelfKind::Local;
PlaybackQueueSource g_queueSource = PlaybackQueueSource::Local;

struct VkScrollAnchor {
    bool valid = false;
    bool preferRightEdge = false;
    std::string id;
    float residual = 0.0f;
};

bool vkLocallyFiltered() {
    return g_activeShelf == ShelfKind::Vk && g_searchSource == SearchSource::Local &&
           g_searchQuery[0] != '\0';
}

VkScrollAnchor captureVkScrollAnchor() {
    VkScrollAnchor anchor;
    const int count = static_cast<int>(g_vk.visible.size());
    if (count <= 0) return anchor;
    int slot = static_cast<int>(std::floor(g_vk.scroll / kVkSpacing));
    slot = std::clamp(slot, 0, count - 1);
    const int idx = g_vk.visible[slot];
    if (idx < 0 || idx >= static_cast<int>(g_vk.tracks.size())) return anchor;
    const std::string& id = g_vk.tracks[idx].id;
    if (id.empty()) return anchor;
    anchor.valid = true;
    anchor.id = id;
    anchor.residual = g_vk.scroll - static_cast<float>(slot) * kVkSpacing;
    return anchor;
}

void restoreVkScrollAnchor(const VkScrollAnchor& anchor, bool wasEmpty) {
    const int count = static_cast<int>(g_vk.visible.size());
    if (count <= 0) {
        g_vk.scroll = 0.0f;
        g_vk.targetScroll = 0.0f;
        return;
    }
    const float maxScroll = (static_cast<float>(count) - 1.0f) * kVkSpacing;
    if (wasEmpty || anchor.preferRightEdge) {
        // Первое заполнение полки или пользователь был на правом краю:
        // показываем новые треки справа.
        g_vk.scroll = maxScroll;
        g_vk.targetScroll = maxScroll;
        return;
    }
    if (anchor.valid) {
        for (int slot = 0; slot < count; ++slot) {
            const int idx = g_vk.visible[slot];
            if (idx >= 0 && idx < static_cast<int>(g_vk.tracks.size()) &&
                g_vk.tracks[idx].id == anchor.id) {
                const float restored = ShelfLogic::anchorScrollWithResidual(
                    slot, anchor.residual, kVkSpacing, maxScroll);
                g_vk.scroll = restored;
                g_vk.targetScroll = restored;
                return;
            }
        }
    }
    g_vk.scroll = std::clamp(g_vk.scroll, 0.0f, maxScroll);
    g_vk.targetScroll = std::clamp(g_vk.targetScroll, 0.0f, maxScroll);
}

uint64_t g_vkVisibleRebuildCount = 0;
uint64_t g_vkNavOrderBumpCount = 0;
double g_lastVkStatsDiagAt = 0.0;

void vkDiag(const char* text) {
    if (!AppTelemetry::instance().enabled()) return;
    AppTelemetry::instance().diag(text);
    AppTelemetry::instance().flush();
}

void rebuildVkVisibleCore(std::string_view query, const VkScrollAnchor& anchor, bool wasEmpty) {
    ++g_vkVisibleRebuildCount;
    g_vk.savedQuery = std::string(query);
    const std::string effective = (g_activeShelf == ShelfKind::Vk && g_searchSource == SearchSource::Local)
        ? std::string(query) : std::string();
    const std::vector<int> oldVisible = g_vk.visible;
    std::vector<int> nextVisible = ShelfSystem::vkVisibleForQuery(effective);
    const bool orderChanged = nextVisible != oldVisible;
    g_vk.visible = std::move(nextVisible);
    if (orderChanged) {
        g_vk.orderVersion++;
        ShelfSystem::bumpNavigationOrderVersion();
    }
    if (g_vk.selected >= 0 &&
        std::find(g_vk.visible.begin(), g_vk.visible.end(), g_vk.selected) == g_vk.visible.end()) {
        g_vk.selected = -1;
    }
    if (!g_vk.hoverWeights.empty()) std::fill(g_vk.hoverWeights.begin(), g_vk.hoverWeights.end(), 0.0f);
    g_vk.activeHover.clear();
    g_vk.lastHoverIndex = -1;
    restoreVkScrollAnchor(anchor, wasEmpty);
}

struct ShelfAnimFloat {
    float value = 0.0f;
    float from = 0.0f;
    float target = 0.0f;
    float elapsed = 0.0f;
    float duration = 0.2f;
    explicit ShelfAnimFloat(float initial = 0.0f)
        : value(initial), from(initial), target(initial) {}
    void setTarget(float next, float dur = 0.2f) {
        if (value == next && target == next) return;
        from = value;
        target = next;
        elapsed = 0.0f;
        duration = std::max(0.01f, dur);
    }
    void snap(float v) { value = from = target = v; elapsed = 0.0f; }
    void update(float dt) {
        if (value == target) return;
        elapsed += dt;
        const float t = std::clamp(elapsed / duration, 0.0f, 1.0f);
        const float s = t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
        value = from + (target - from) * s;
        if (t >= 1.0f) value = target;
    }
    bool moving() const { return value != target; }
};

OverviewPhase g_overviewPhase = OverviewPhase::Closed;
float g_ovV = 0.0f;
float g_ovB = 0.0f;
float g_ovFromV = 0.0f;
float g_ovFromB = 0.0f;
float g_ovToV = 0.0f;
float g_ovToB = 0.0f;
double g_ovElapsed = 0.0;
double g_ovDuration = 0.62;
int g_overviewReturnB = 0;
int g_overviewTargetRow = -1;
int g_overviewHoverRow = -1;
ShelfAnimFloat g_localPush(0.0f);
ShelfAnimFloat g_vkPush(0.0f);
ShelfAnimFloat g_localOpacity(1.0f);
ShelfAnimFloat g_vkOpacity(1.0f);
ShelfAnimFloat g_localHighlight(0.0f);
ShelfAnimFloat g_vkHighlight(0.0f);

inline float smoothstepEdge(float edge0, float edge1, float x) {
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline int activeShelfBetweenB() {
    return g_activeShelf == ShelfKind::Vk ? 1 : 0;
}

inline void startOverviewTransition(OverviewPhase phase, float toV, float toB, double duration) {
    g_overviewPhase = phase;
    g_ovFromV = g_ovV;
    g_ovFromB = g_ovB;
    g_ovToV = toV;
    g_ovToB = toB;
    g_ovElapsed = 0.0;
    g_ovDuration = duration;
}

inline void applyOverviewHoverTargets(int row, float pushDur = 0.2f, float dimDur = 0.2f) {
    if (row == 0) {
        g_localPush.setTarget(0.32f, pushDur);
        g_vkPush.setTarget(0.0f, pushDur);
        g_localOpacity.setTarget(1.0f, dimDur);
        g_vkOpacity.setTarget(0.75f, dimDur);
        g_localHighlight.setTarget(1.0f, dimDur);
        g_vkHighlight.setTarget(0.0f, dimDur);
    } else if (row == 1) {
        g_localPush.setTarget(0.0f, pushDur);
        g_vkPush.setTarget(0.32f, pushDur);
        g_localOpacity.setTarget(0.75f, dimDur);
        g_vkOpacity.setTarget(1.0f, dimDur);
        g_localHighlight.setTarget(0.0f, dimDur);
        g_vkHighlight.setTarget(1.0f, dimDur);
    } else {
        g_localPush.setTarget(0.0f, pushDur);
        g_vkPush.setTarget(0.0f, pushDur);
        g_localOpacity.setTarget(1.0f, dimDur);
        g_vkOpacity.setTarget(1.0f, dimDur);
        g_localHighlight.setTarget(0.0f, dimDur);
        g_vkHighlight.setTarget(0.0f, dimDur);
    }
}

inline void applyOverviewTransitionFocus(int targetRow, float fadeDur) {
    g_localPush.setTarget(0.0f, 0.29f);
    g_vkPush.setTarget(0.0f, 0.29f);
    g_localOpacity.setTarget(targetRow == 0 ? 1.0f : 0.0f, fadeDur);
    g_vkOpacity.setTarget(targetRow == 1 ? 1.0f : 0.0f, fadeDur);
    g_localHighlight.setTarget(0.0f, 0.29f);
    g_vkHighlight.setTarget(0.0f, 0.29f);
}

inline void snapOverviewPresentation() {
    g_localPush.snap(0.0f);
    g_vkPush.snap(0.0f);
    g_localOpacity.snap(1.0f);
    g_vkOpacity.snap(1.0f);
    g_localHighlight.snap(0.0f);
    g_vkHighlight.snap(0.0f);
}

std::string g_localSavedQuery;
SearchSource g_localSavedSource = SearchSource::Local;

struct VkPageOutcome {
    YmVkLibraryPage page;
    bool allowNetwork = true;
    bool initial = false;
    bool cacheFill = false;
    uint64_t generation = 0;
};

struct VkSyncOutcome {
    enum class Kind { Start, Poll, Cancel } kind = Kind::Start;
    YmVkLibrarySyncInfo info;
    uint64_t generation = 0;
};

struct VkReloadOutcome {
    std::vector<YmTrack> tracks;
    int loadedCount = 0;
    bool complete = false;
    int total = -1;
    int accountId = 0;
    bool valid = false;
    uint64_t generation = 0;
};

struct VkCoverOutcome {
    int index = -1;
    std::string id;
    std::wstring path;
};

std::mutex g_resultMutex;
std::vector<VkPageOutcome> g_pageResults;
std::vector<VkSyncOutcome> g_syncResults;
std::vector<VkReloadOutcome> g_reloadResults;

std::atomic<uint64_t> g_coverRequestsAtomic{0};
std::atomic<uint64_t> g_coverCancelledAtomic{0};
std::atomic<uint64_t> g_coverConcurrentAtomic{0};
std::atomic<uint64_t> g_maxCoverConcurrentAtomic{0};
ShelfDiagnostics g_diag;

std::atomic<uint64_t> g_interactionSeq{1};
std::atomic<uint64_t> g_prefetchSeq{1};
std::atomic<uint64_t> g_navigationOrderVersion{1};
std::unordered_map<std::string, ShelfSystem::VkDownloadIntent> g_intents;
using VkMetaOverrideMap = std::unordered_map<std::string, std::pair<std::string, std::string>>;
VkMetaOverrideMap g_vkMetaOverrides;
int g_vkMetaOverridesAccount = 0;
bool g_vkMetaOverridesLoaded = false;
bool g_vkMetaOverridesLoading = false;
bool g_vkMetaOverridesAttempted = false;
uint64_t g_vkMetaOverridesLoadGeneration = 0;
struct VkMetaOverrideLoadResult {
    int accountId = 0;
    uint64_t generation = 0;
    VkMetaOverrideMap overrides;
    bool ok = false;
};
std::mutex g_vkMetaEventMutex;
std::vector<VkMetaOverrideLoadResult> g_vkMetaLoadResults;
std::mutex g_vkMetaSaveMutex;
uint64_t g_vkMetaSaveSeq = 0;
std::unordered_map<int, uint64_t> g_vkMetaSavedSeq;
std::unordered_set<std::string> g_failedDownloads;
std::unordered_set<std::string> g_suppressedErrorIds;
std::vector<int> g_vkDownloadedPool;
bool g_vkPoolDirty = true;
bool g_summaryDirty = true;
double g_summaryCacheAt = -10.0;
int g_summaryLocalCount = 0;
int g_summaryLocalVkCount = 0;
int g_summaryVkCount = 0;
int g_summaryVkDownloaded = 0;

struct WorkerThread {
    std::thread thread;
    std::shared_ptr<std::atomic<bool>> done;
};
std::mutex g_workersMutex;
std::vector<WorkerThread> g_workers;
std::atomic<bool> g_shutdownRequested{false};

template <typename Fn>
void runTrackedAsync(Fn&& fn) {
    std::lock_guard lock(g_workersMutex);
    for (auto it = g_workers.begin(); it != g_workers.end();) {
        if (it->done && it->done->load()) {
            if (it->thread.joinable()) it->thread.join();
            it = g_workers.erase(it);
        } else {
            ++it;
        }
    }
    if (g_shutdownRequested.load()) return;
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread t([task = std::forward<Fn>(fn), done]() mutable {
        try { task(); } catch (...) {}
        done->store(true);
    });
    g_workers.push_back({std::move(t), std::move(done)});
}

void joinWorkers() {
    std::lock_guard lock(g_workersMutex);
    for (auto& w : g_workers) {
        if (w.thread.joinable()) w.thread.join();
    }
    g_workers.clear();
}

class VkPoolCheckWorker {
public:
    struct Result {
        std::string id;
        int vkIndex = -1;
        int localIndex = -1;
        std::wstring path;
        bool exists = false;
        uint64_t requestId = 0;
    };

    bool request(int vkIndex, const std::string& id, int localIndex,
                 const std::wstring& path, uint64_t requestId) {
        std::lock_guard lock(m_mutex);
        if (m_queued.contains(id) || m_queue.size() + m_running >= 256) return false;
        m_queued.insert(id);
        m_queue.push_back({id, vkIndex, localIndex, path, false, requestId});
        startLocked();
        m_cv.notify_one();
        return true;
    }

    void takeResults(std::vector<Result>& out) {
        std::lock_guard lock(m_mutex);
        out.swap(m_results);
    }

    void stop() {
        std::vector<std::jthread> workers;
        {
            std::lock_guard lock(m_mutex);
            workers.swap(m_workers);
            m_started = false;
            m_queue.clear();
            m_queued.clear();
            m_running = 0;
            m_results.clear();
        }
        for (auto& w : workers) w.request_stop();
        m_cv.notify_all();
        for (auto& w : workers) if (w.joinable()) w.join();
    }

private:
    void startLocked() {
        if (m_started) return;
        m_started = true;
        m_workers.emplace_back([this](std::stop_token stop) { run(stop); });
    }

    void run(std::stop_token stop) {
        while (!stop.stop_requested()) {
            Result job;
            {
                std::unique_lock lock(m_mutex);
                if (!m_cv.wait(lock, stop, [this] { return !m_queue.empty(); })) return;
                job = std::move(m_queue.front());
                m_queue.pop_front();
                ++m_running;
            }
            std::error_code ec;
            job.exists = std::filesystem::is_regular_file(job.path, ec) && !ec;
            {
                std::lock_guard lock(m_mutex);
                m_queued.erase(job.id);
                --m_running;
                if (!stop.stop_requested()) m_results.push_back(std::move(job));
            }
            m_cv.notify_all();
        }
    }

    std::mutex m_mutex;
    std::condition_variable_any m_cv;
    std::deque<Result> m_queue;
    std::unordered_set<std::string> m_queued;
    std::vector<Result> m_results;
    size_t m_running = 0;
    bool m_started = false;
    std::vector<std::jthread> m_workers;
};

VkPoolCheckWorker g_vkPoolCheckWorker;

void processVkPoolCheckResults(double now) {
    std::vector<VkPoolCheckWorker::Result> results;
    g_vkPoolCheckWorker.takeResults(results);
    for (const auto& res : results) {
        if (res.vkIndex < 0 || res.vkIndex >= static_cast<int>(g_vk.tracks.size())) continue;
        auto& tr = g_vk.tracks[res.vkIndex];
        if (tr.id != res.id || tr.localCheckRequest != res.requestId) continue;
        tr.localCheckQueued = false;
        const bool changed = tr.localExists != res.exists ||
                             tr.localIndexCache != res.localIndex ||
                             tr.localExistsCheckedAt < 0.0;
        tr.localExists = res.exists;
        tr.localIndexCache = res.exists ? res.localIndex : -1;
        tr.localExistsCheckedAt = now;
        if (changed) {
            g_vkPoolDirty = true;
            g_summaryDirty = true;
        }
    }
}

class VkCoverWorker {
public:
    void start() {
        std::lock_guard lock(m_mutex);
        startLocked();
    }

    void stop() {
        std::vector<std::jthread> workers;
        {
            std::lock_guard lock(m_mutex);
            workers.swap(m_workers);
            m_started = false;
            m_queue.clear();
            m_queuedIds.clear();
            m_runningIds.clear();
            m_results.clear();
            m_wantedOrder.clear();
            m_wantedSet.clear();
        }
        for (auto& w : workers) w.request_stop();
        m_cv.notify_all();
        for (auto& w : workers) {
            if (w.joinable()) w.join();
        }
    }

    void setWanted(const std::vector<std::pair<int, std::string>>& ordered) {
        std::lock_guard lock(m_mutex);
        m_wantedOrder = ordered;
        m_wantedSet.clear();
        m_wantedSet.reserve(ordered.size());
        for (const auto& [idx, id] : ordered) {
            (void)idx;
            m_wantedSet.insert(id);
        }
        auto it = m_queue.begin();
        while (it != m_queue.end()) {
            if (!m_wantedSet.contains(it->id)) {
                m_queuedIds.erase(it->id);
                g_coverCancelledAtomic.fetch_add(1);
                it = m_queue.erase(it);
            } else {
                ++it;
            }
        }
    }

    void clearQueue() {
        std::lock_guard lock(m_mutex);
        g_coverCancelledAtomic.fetch_add(m_queue.size());
        m_queue.clear();
        m_queuedIds.clear();
        m_wantedOrder.clear();
        m_wantedSet.clear();
    }

    bool enqueue(int index, const std::string& id) {
        std::lock_guard lock(m_mutex);
        if (!m_wantedSet.contains(id)) return false;
        if (m_queuedIds.contains(id) || m_runningIds.contains(id)) return false;
        if (m_queue.size() + m_runningIds.size() >= 16) return false;
        m_queue.push_back({index, id});
        m_queuedIds.insert(id);
        startLocked();
        m_cv.notify_one();
        return true;
    }

    void takeResults(std::vector<VkCoverOutcome>& out) {
        std::lock_guard lock(m_mutex);
        out.swap(m_results);
    }

    bool hasPendingWork() const {
        std::lock_guard lock(m_mutex);
        return !m_queue.empty() || !m_runningIds.empty() || !m_results.empty();
    }

    size_t wantedCount() const {
        std::lock_guard lock(m_mutex);
        return m_wantedOrder.size();
    }

private:
    struct Job { int index; std::string id; };

    void startLocked() {
        if (m_started) return;
        m_started = true;
        for (int i = 0; i < 2; ++i) {
            m_workers.emplace_back([this](std::stop_token stop) { run(stop); });
        }
    }

    void run(std::stop_token stop) {
        while (!stop.stop_requested()) {
            Job job;
            {
                std::unique_lock lock(m_mutex);
                if (!m_cv.wait(lock, stop, [this] { return !m_queue.empty(); })) return;
                job = std::move(m_queue.front());
                m_queue.pop_front();
                m_queuedIds.erase(job.id);
                if (!m_wantedSet.contains(job.id)) {
                    g_coverCancelledAtomic.fetch_add(1);
                    continue;
                }
                m_runningIds.insert(job.id);
                const uint64_t active = g_coverConcurrentAtomic.fetch_add(1) + 1;
                uint64_t prevMax = g_maxCoverConcurrentAtomic.load();
                while (active > prevMax &&
                       !g_maxCoverConcurrentAtomic.compare_exchange_weak(prevMax, active)) {
                }
            }
            g_coverRequestsAtomic.fetch_add(1);
            std::wstring path = YandexMusicManager::instance().fetchThumbnailPath(
                MetadataParser::utf8ToWide(job.id));
            {
                std::lock_guard lock(m_mutex);
                m_runningIds.erase(job.id);
                g_coverConcurrentAtomic.fetch_sub(1);
                if (!m_wantedSet.contains(job.id) || stop.stop_requested()) {
                    g_coverCancelledAtomic.fetch_add(1);
                } else {
                    m_results.push_back({job.index, job.id, std::move(path)});
                }
            }
        }
    }

    mutable std::mutex m_mutex;
    std::condition_variable_any m_cv;
    std::deque<Job> m_queue;
    std::unordered_set<std::string> m_queuedIds;
    std::unordered_set<std::string> m_runningIds;
    std::vector<std::pair<int, std::string>> m_wantedOrder;
    std::unordered_set<std::string> m_wantedSet;
    std::vector<VkCoverOutcome> m_results;
    bool m_started = false;
    std::vector<std::jthread> m_workers;
};

VkCoverWorker g_coverWorker;
std::unique_ptr<CoverTextureCache> g_vkCovers;
bool g_vkRuntimeStarted = false;

class VkBadgeWorker {
public:
    struct Job {
        int index;
        std::string id;
        std::string artist;
        std::string title;
        PreparedCover mask;
    };

    bool update(const std::vector<int>& wanted, std::vector<VkShelfTrack>& tracks,
                uint64_t& revision) {
        std::vector<Job> completed;
        completed.swap(m_pendingUploads);
        bool busy = false;
        {
            std::lock_guard lock(m_mutex);
            busy = m_busy;
            if (!busy) {
                for (auto& job : m_completed) completed.push_back(std::move(job));
                m_completed.clear();
            }
        }
        std::vector<Job> leftover;
        auto& budget = sharedUploadBudget();
        for (auto& job : completed) {
            if (std::find(wanted.begin(), wanted.end(), job.index) == wanted.end()) continue;
            if (job.index < 0 || job.index >= static_cast<int>(tracks.size())) continue;
            if (tracks[job.index].id != job.id) continue;
            auto& tr = tracks[job.index];
            if (tr.render.badgeTex) continue;
            if (tr.title != job.title || tr.artist != job.artist) continue;
            if (!budget.canUpload()) {
                leftover.push_back(std::move(job));
                continue;
            }
            const auto uploadStarted = std::chrono::steady_clock::now();
            const GLuint tex = MetadataParser::uploadCoverBadge(job.mask);
            budget.recordUpload(std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - uploadStarted).count());
            if (!tex) continue;
            tr.render.badgeTex = tex;
            revision++;
        }
        m_pendingUploads = std::move(leftover);
        std::vector<Job> batch;
        if (!busy) {
            for (int index : wanted) {
                if (index < 0 || index >= static_cast<int>(tracks.size())) continue;
                const auto& tr = tracks[index];
                if (tr.render.badgeTex) continue;
                const bool alreadyPending = std::any_of(m_pendingUploads.begin(), m_pendingUploads.end(),
                    [&](const Job& j) { return j.index == index; });
                if (alreadyPending) continue;
                batch.push_back({index, tr.id, tr.artist, tr.title, {}});
                if (batch.size() == 4) break;
            }
            if (!batch.empty()) {
                std::lock_guard lock(m_mutex);
                m_jobs = std::move(batch);
                m_busy = true;
                busy = true;
                startLocked();
            }
        }
        if (busy) m_ready.notify_one();
        return busy || !m_pendingUploads.empty();
    }

    void start() {
        std::lock_guard lock(m_mutex);
        startLocked();
    }

    void shutdown() {
        std::jthread worker;
        {
            std::lock_guard lock(m_mutex);
            worker = std::move(m_worker);
            m_jobs.clear();
            m_completed.clear();
            m_pendingUploads.clear();
            m_busy = false;
        }
        if (!worker.joinable()) return;
        worker.request_stop();
        m_ready.notify_all();
        worker.join();
    }

private:
    void startLocked() {
        if (m_worker.joinable()) return;
        m_worker = std::jthread([this](std::stop_token stop) { run(stop); });
    }

    void run(std::stop_token stop) {
        while (!stop.stop_requested()) {
            std::vector<Job> batch;
            {
                std::unique_lock lock(m_mutex);
                if (!m_ready.wait(lock, stop, [this] { return !m_jobs.empty(); })) return;
                batch.swap(m_jobs);
            }
            for (auto& job : batch) {
                job.mask = MetadataParser::rasterizeCoverBadge(
                    MetadataParser::utf8ToWide(job.artist), MetadataParser::utf8ToWide(job.title));
            }
            {
                std::lock_guard lock(m_mutex);
                if (stop.stop_requested()) return;
                m_completed = std::move(batch);
                m_busy = false;
            }
        }
    }

    std::mutex m_mutex;
    std::condition_variable_any m_ready;
    std::vector<Job> m_jobs;
    std::vector<Job> m_completed;
    std::vector<Job> m_pendingUploads;
    bool m_busy = false;
    std::jthread m_worker;
};

VkBadgeWorker g_vkBadgeWorker;
std::vector<int> g_vkBadgeOrder;
std::vector<uint8_t> g_vkBadgeTracked;
std::vector<uint32_t> g_vkKeepStamp;
uint32_t g_vkKeepGen = 0;
uint64_t g_vkBadgeRevision = 0;

void ensureVkRuntimeStarted() {
    if (g_vkRuntimeStarted) return;
    g_vkRuntimeStarted = true;
    if (!g_vkCovers) {
        g_vkCovers = std::make_unique<CoverTextureCache>(CoverTextureCache::Prepare{}, 16 * 1024 * 1024, 2);
        g_vkCovers->sharePlaceholdersFrom(g_coverTextures);
        g_vkCovers->init();
    }
}

void deleteAllVkBadges() {
    if (g_vk.playlist.size() == g_vk.tracks.size()) {
        for (size_t i = 0; i < g_vk.tracks.size(); ++i) {
            if (g_vk.tracks[i].render.badgeTex) {
                glDeleteTextures(1, &g_vk.tracks[i].render.badgeTex);
                g_vk.tracks[i].render.badgeTex = 0;
                g_vk.playlist[i].badgeTex = 0;
                g_vkBadgeRevision++;
            }
        }
    } else {
        for (auto& tr : g_vk.tracks) {
            if (tr.render.badgeTex) {
                glDeleteTextures(1, &tr.render.badgeTex);
                tr.render.badgeTex = 0;
                g_vkBadgeRevision++;
            }
        }
        for (auto& p : g_vk.playlist) p.badgeTex = 0;
    }
    g_vkBadgeOrder.clear();
    std::fill(g_vkBadgeTracked.begin(), g_vkBadgeTracked.end(), 0);
}

void trimVkBadgesInternal() {
    if (g_vkBadgeOrder.size() <= 48) return;
    // Determine wanted stamp by last visible set generation (caller marks via g_vkKeepStamp).
    for (auto it = g_vkBadgeOrder.begin();
         it != g_vkBadgeOrder.end() && g_vkBadgeOrder.size() > 48;) {
        const int idx = *it;
        const bool keep = idx >= 0 && idx < static_cast<int>(g_vkKeepStamp.size()) &&
                          g_vkKeepStamp[idx] == g_vkKeepGen;
        if (keep) { ++it; continue; }
        it = g_vkBadgeOrder.erase(it);
        if (idx < 0 || idx >= static_cast<int>(g_vk.tracks.size())) continue;
        if (idx < static_cast<int>(g_vkBadgeTracked.size())) g_vkBadgeTracked[idx] = 0;
        auto& tr = g_vk.tracks[idx];
        if (tr.render.badgeTex) {
            glDeleteTextures(1, &tr.render.badgeTex);
            tr.render.badgeTex = 0;
            if (idx < static_cast<int>(g_vk.playlist.size())) g_vk.playlist[idx].badgeTex = 0;
            g_vkBadgeRevision++;
        }
    }
}

void pushRenderToPlaylist(int index) {
    if (index < 0 || index >= static_cast<int>(g_vk.tracks.size()) ||
        index >= static_cast<int>(g_vk.playlist.size())) return;
    const auto& r = g_vk.tracks[index].render;
    auto& p = g_vk.playlist[index];
    p.title = r.title;
    p.artist = r.artist;
    p.album = r.album;
    p.searchKeyLower = r.searchKeyLower;
    p.coverImagePath = r.coverImagePath;
    p.accentColor = r.accentColor;
    p.badgeTex = r.badgeTex;
    p.hasRealCover = r.hasRealCover;
}

std::wstring cachedVkCoverFile(const std::string& id) {
    if (id.rfind("vk_", 0) != 0) return {};
    const std::wstring raw = MetadataParser::utf8ToWide(id.substr(3));
    if (raw.empty()) return {};
    std::wstring covers = StoragePaths::layout().cacheCovers;
    if (covers.empty()) return {};
    std::error_code ec;
    const fs::path path = fs::path(covers) / (L"vk_cover_" + raw + L".jpg");
    if (!fs::is_regular_file(path, ec) || ec) return {};
    const auto size = fs::file_size(path, ec);
    if (ec || size <= 100) return {};
    return path.wstring();
}

void resolveVkCachedCover(VkShelfTrack& tr, double now) {
    if (tr.render.hasRealCover || !tr.render.coverImagePath.empty()) return;
    if (!ShelfLogic::vkCoverResolveDue(tr.coverResolveCheckedAt, now, 20.0)) return;
    tr.coverResolveCheckedAt = now;
    std::wstring cachedCover = cachedVkCoverFile(tr.id);
    if (cachedCover.empty() && !tr.render.title.empty()) {
        std::error_code ec;
        const fs::path cachedOnline = CoverFetcher::getCachedCoverPath(tr.render.artist, tr.render.title);
        if (!cachedOnline.empty() && fs::is_regular_file(cachedOnline, ec) &&
            fs::file_size(cachedOnline, ec) > 100) {
            cachedCover = cachedOnline.wstring();
        }
    }
    if (!cachedCover.empty()) {
        tr.render.coverImagePath = cachedCover;
        tr.render.hasRealCover = true;
        tr.coverResolveCheckedAt = -1.0;
        tr.coverAttempts = 0;
        tr.coverFailed = false;
        tr.coverNextRetryAt = 0.0;
        tr.coverFailedAt = 0.0;
    }
}

void appendVkTrack(const YmTrack& item) {
    if (item.id.empty()) return;
    g_summaryDirty = true;
    auto found = g_vk.idToIndex.find(item.id);
    if (found != g_vk.idToIndex.end()) {
        auto& tr = g_vk.tracks[found->second];
        if (tr.title.empty()) tr.title = item.title;
        if (tr.artist.empty()) tr.artist = item.artist;
        if (tr.album.empty()) tr.album = item.album;
        if (item.duration > 0) tr.duration = item.duration;
        const bool hadThumb = tr.hasThumbnail;
        tr.hasThumbnail = tr.hasThumbnail || !item.thumbnailKey.empty();
        if (!hadThumb && tr.hasThumbnail) {
            tr.coverResolveCheckedAt = -1.0;
            tr.coverNextRetryAt = 0.0;
        }
        tr.render.title = tr.title;
        tr.render.artist = tr.artist;
        tr.render.album = tr.album;
        tr.render.searchKeyLower = MetadataParser::toLowerWide(
            MetadataParser::utf8ToWide(tr.title + " " + tr.artist + " " + tr.album));
        pushRenderToPlaylist(found->second);
        return;
    }
    const int index = static_cast<int>(g_vk.tracks.size());
    std::string displayTitle = item.title;
    std::string displayArtist = item.artist;
    if (auto ov = g_vkMetaOverrides.find(item.id); ov != g_vkMetaOverrides.end()) {
        if (!ov->second.first.empty()) displayTitle = ov->second.first;
        if (!ov->second.second.empty()) displayArtist = ov->second.second;
    }
    TrackData render;
    render.title = displayTitle;
    render.artist = displayArtist;
    render.album = item.album;
    render.searchKeyLower = MetadataParser::toLowerWide(
        MetadataParser::utf8ToWide(displayTitle + " " + displayArtist + " " + item.album));
    render.accentColor = MetadataParser::fallbackAccent(index);
    VkShelfTrack tr;
    tr.id = item.id;
    tr.title = displayTitle;
    tr.artist = displayArtist;
    tr.album = item.album;
    tr.duration = item.duration;
    tr.hasThumbnail = !item.thumbnailKey.empty();
    tr.render = render;
    g_vk.idToIndex[item.id] = index;
    g_vk.tracks.push_back(std::move(tr));
    g_vk.playlist.push_back(std::move(render));
    g_vk.hoverWeights.push_back(0.0f);
    g_vk.statusKinds.push_back(1);
    g_vk.statusProgress.push_back(0.0f);
    g_vk.statusPrevKinds.push_back(1);
    g_vk.statusBlend.push_back(1.0f);
    g_vk.statusChangeAt.push_back(-100.0);
    g_vk.statusInitialized.push_back(0);
    g_vkBadgeTracked.push_back(0);
    g_vkKeepStamp.push_back(0);
    g_vkPoolDirty = true;
}

void scheduleInitialLoad();
void requestPageAsync(int offset, bool allowNetwork, bool initial, bool cacheFill);
void requestSyncPollAsync();
void runCacheFillIfNeeded();
void applySyncInfo(const YmVkLibrarySyncInfo& info, bool fromStart);
void applyPageOutcome(VkPageOutcome& outcome);
void applyVkReloadOutcome(VkReloadOutcome& outcome);
void startVkCacheReload();

void runCacheFillIfNeeded() {
    if (g_vk.pageInFlight || g_vk.initialInFlight || g_vk.reloadAfterSync || g_vk.reloadInFlight ||
        g_vk.syncing || g_vk.syncStartInFlight) return;
    if (g_vk.cacheFillBlocked && g_vk.cacheFillBlockedAtCount == g_vk.cachedCount) return;
    if (g_vk.tracks.size() < static_cast<size_t>(std::max(0, g_vk.cachedCount))) {
        const int offset = static_cast<int>(g_vk.tracks.size());
        g_vk.cacheFillBlocked = false;
        requestPageAsync(offset, false, false, true);
    }
}

void scheduleInitialLoad() {
    if (g_vk.startupCacheOnly) {
        ShelfSystem::ensureVkLibraryCachePreview();
        return;
    }
    if (g_vk.syncing || g_vk.syncStartInFlight || g_vk.reloadInFlight ||
        g_vk.initialInFlight || g_vk.pageInFlight) return;
    const auto& ym = YandexMusicManager::instance();
    if (!ym.isBridgeRunning()) {
        g_vk.bridgeRetry = true;
        g_vk.bridgeRetryAt = steadyNowSec() + 0.6;
        g_vk.errorCode.clear();
        g_vk.errorMessage = "Мост ещё не запущен";
        return;
    }
    if (!ym.isVkAuthenticated() || ym.isVkSessionExpired()) {
        return;
    }
    g_vk.initialInFlight = true;
    g_vk.initialRequested = true;
    const uint64_t gen = g_vk.generation;
    runTrackedAsync([gen]() {
        VkPageOutcome outcome;
        outcome.initial = true;
        outcome.allowNetwork = true;
        outcome.generation = gen;
        outcome.page = YandexMusicManager::instance().fetchVkLibraryPage(0, 100, true, 20000);
        std::lock_guard lock(g_resultMutex);
        g_pageResults.push_back(std::move(outcome));
    });
}

void requestPageAsync(int offset, bool allowNetwork, bool initial, bool cacheFill) {
    const auto& ym = YandexMusicManager::instance();
    if (!ym.isBridgeRunning()) {
        g_vk.bridgeRetry = true;
        g_vk.bridgeRetryAt = steadyNowSec() + 0.6;
        return;
    }
    g_vk.pageInFlight = true;
    if (initial) g_vk.initialInFlight = true;
    const uint64_t gen = g_vk.generation;
    runTrackedAsync([offset, allowNetwork, initial, cacheFill, gen]() {
        VkPageOutcome outcome;
        outcome.initial = initial;
        outcome.allowNetwork = allowNetwork;
        outcome.cacheFill = cacheFill;
        outcome.generation = gen;
        outcome.page = YandexMusicManager::instance().fetchVkLibraryPage(
            offset, 100, allowNetwork, allowNetwork ? 20000 : 8000);
        std::lock_guard lock(g_resultMutex);
        g_pageResults.push_back(std::move(outcome));
    });
}

void requestSyncPollAsync() {
    if (g_vk.syncPollInFlight) return;
    g_vk.syncPollInFlight = true;
    const uint64_t gen = g_vk.generation;
    runTrackedAsync([gen]() {
        VkSyncOutcome outcome;
        outcome.kind = VkSyncOutcome::Kind::Poll;
        outcome.generation = gen;
        outcome.info = YandexMusicManager::instance().pollVkLibrarySync(8000);
        std::lock_guard lock(g_resultMutex);
        g_syncResults.push_back(std::move(outcome));
    });
}

void clearVkAuthFailureFlags() {
    const bool hadAuth = g_vk.sessionExpired || g_vk.authRequired || g_vk.authBlocked;
    g_vk.sessionExpired = false;
    g_vk.authRequired = false;
    g_vk.authBlocked = false;
    g_vk.autoBlocked = g_vk.antiAbuseBlocked;
    if (g_vk.errorCode == "AUTH_REQUIRED" || g_vk.errorCode == "SESSION_EXPIRED" ||
        (hadAuth && g_vk.errorCode.empty())) {
        g_vk.errorCode.clear();
        g_vk.errorMessage.clear();
    }
    g_vk.bridgeRetry = false;
    g_vk.bridgeRetryCount = 0;
}

void syncVkAuthState() {
    const auto& ym = YandexMusicManager::instance();
    if (!ym.isVkAuthenticated() || ym.isVkSessionExpired()) return;
    if (g_vk.sessionExpired || g_vk.authRequired || g_vk.authBlocked) {
        clearVkAuthFailureFlags();
    }
    const int account = ym.getVkAccountId();
    if (account > 0) {
        if (g_vk.accountId != 0 && g_vk.accountId != account) {
            ShelfSystem::resetVkLibrary();
            g_vk.accountId = account;
            ShelfSystem::requestVkMetaOverridesLoad(account);
            if (g_activeShelf == ShelfKind::Vk) ShelfSystem::ensureVkLibraryLoaded();
        } else if (g_vk.accountId == 0) {
            g_vk.accountId = account;
            ShelfSystem::requestVkMetaOverridesLoad(account);
        } else {
            ShelfSystem::requestVkMetaOverridesLoad(account);
        }
    }
}

void applyPageError(const YmVkLibraryPage& page) {
    const std::string err = !page.error.empty() ? page.error : page.message;
    g_vk.errorCode = page.errorCode;
    g_vk.errorMessage = err;
    if (g_vk.errorMessage.empty() && !page.errorCode.empty()) g_vk.errorMessage = page.errorCode;
    if (g_vk.errorMessage.empty()) g_vk.errorMessage = "Ошибка загрузки библиотеки VK";
    g_vk.sessionExpired = g_vk.sessionExpired || page.sessionExpired;
    g_vk.authRequired = g_vk.authRequired || page.authRequired;
    g_vk.stopped = g_vk.stopped || page.vkStopped;
    if (page.retryAfter > 0.0) g_vk.cooldownUntil = steadyNowSec() + page.retryAfter;
    const bool authFailure = page.sessionExpired || page.authRequired ||
        page.httpStatus == 401 || g_vk.errorCode == "AUTH_REQUIRED";
    const bool antiAbuseFailure = g_vk.errorCode == "RATE_LIMITED" ||
        g_vk.errorCode == "ACCESS_DENIED" || g_vk.errorCode == "CAPTCHA" ||
        g_vk.errorCode == "ACCOUNT_BLOCKED" || g_vk.errorCode == "VK_STOPPED" ||
        page.vkStopped || page.httpStatus == 403;
    if (authFailure) g_vk.authBlocked = true;
    if (antiAbuseFailure) g_vk.antiAbuseBlocked = true;
    if (authFailure || antiAbuseFailure) g_vk.autoBlocked = true;
    if (g_vk.errorMessage.find("Мост") != std::string::npos ||
        g_vk.errorMessage.find("мост") != std::string::npos) {
        g_vk.bridgeRetry = true;
        g_vk.bridgeRetryCount++;
        g_vk.bridgeRetryAt = steadyNowSec() + 0.7;
    }
    g_diag.pageErrors++;
}

void startVkCacheReload() {
    if (g_vk.reloadInFlight) return;
    g_vk.reloadInFlight = true;
    const uint64_t gen = g_vk.generation;
    runTrackedAsync([gen]() {
        VkReloadOutcome outcome;
        outcome.generation = gen;
        auto& ym = YandexMusicManager::instance();
        YmVkLibraryPage page = ym.fetchVkLibraryCacheSnapshot(12000);
        bool ok = page.error.empty() && page.errorCode.empty() && page.httpStatus < 400 && !page.cacheMiss;
        if (!ok && page.httpStatus == 404) {
            // Compatibility fallback for an older bridge without the batch export route.
            YmVkLibraryPage fallback;
            int offset = 0;
            bool complete = true;
            bool failed = false;
            for (int guard = 0; guard < 1024 && !g_shutdownRequested.load(); ++guard) {
                const YmVkLibraryPage part = ym.fetchVkLibraryPage(offset, 100, false, 8000);
                if (!part.error.empty() || !part.errorCode.empty() || part.httpStatus >= 400 ||
                    part.cacheMiss || part.tracks.empty()) {
                    failed = true;
                    break;
                }
                if (part.accountId != 0) {
                    if (fallback.accountId != 0 && fallback.accountId != part.accountId) {
                        failed = true;
                        break;
                    }
                    fallback.accountId = part.accountId;
                }
                fallback.loadedCount = std::max(fallback.loadedCount, part.loadedCount);
                fallback.complete = part.complete;
                complete = complete && part.complete;
                if (part.total >= 0) fallback.total = part.total;
                for (const auto& item : part.tracks) {
                    if (!item.id.empty()) fallback.tracks.push_back(item);
                }
                const int next = part.nextOffset > offset ? part.nextOffset
                    : offset + static_cast<int>(part.tracks.size());
                if (next <= offset) {
                    failed = true;
                    break;
                }
                offset = next;
                if (fallback.loadedCount > 0 && offset >= fallback.loadedCount) break;
                if (!part.hasMore) break;
            }
            if (!failed && fallback.accountId != 0 &&
                (fallback.loadedCount == 0 ||
                 static_cast<int>(fallback.tracks.size()) >= fallback.loadedCount)) {
                fallback.complete = complete;
                page = std::move(fallback);
                ok = true;
            }
        }
        if (ok && page.accountId != 0) outcome.accountId = page.accountId;
        if (ok) {
            outcome.loadedCount = page.loadedCount > 0 ? page.loadedCount
                                                       : static_cast<int>(page.tracks.size());
            outcome.complete = page.complete;
            if (page.total >= 0) outcome.total = page.total;
            if (outcome.complete && outcome.loadedCount > 0 &&
                static_cast<int>(page.tracks.size()) < outcome.loadedCount) {
                ok = false;
            }
        }
        if (ok) {
            outcome.tracks.reserve(page.tracks.size());
            for (const auto& item : page.tracks) {
                if (!item.id.empty()) outcome.tracks.push_back(item);
            }
            outcome.valid = true;
        }
        if (!g_shutdownRequested.load()) {
            std::lock_guard lock(g_resultMutex);
            g_reloadResults.push_back(std::move(outcome));
        }
    });
}

void applyVkReloadOutcome(VkReloadOutcome& outcome) {
    if (outcome.generation != g_vk.generation) return;
    g_vk.reloadInFlight = false;
    if (!outcome.valid) {
        char diag[192]{};
        std::snprintf(diag, sizeof(diag),
            "vk_reload_failed tracks=%zu visible=%zu complete=%d has_more=%d cached=%d",
            g_vk.tracks.size(), g_vk.visible.size(), g_vk.complete ? 1 : 0,
            g_vk.hasMore ? 1 : 0, g_vk.cachedCount);
        vkDiag(diag);
        return;
    }
    if (outcome.accountId != 0 && g_vk.accountId != 0 && outcome.accountId != g_vk.accountId) return;

    VkScrollAnchor scrollAnchor = captureVkScrollAnchor();
    if (!g_vk.visible.empty()) {
        const float oldMaxScroll = (static_cast<float>(g_vk.visible.size()) - 1.0f) * kVkSpacing;
        if (g_vk.scroll >= oldMaxScroll - kVkSpacing) scrollAnchor.preferRightEdge = true;
    }
    const bool visibleWasEmpty = g_vk.visible.empty();
    std::string selectedId;
    if (g_vk.selected >= 0 && g_vk.selected < static_cast<int>(g_vk.tracks.size())) {
        selectedId = g_vk.tracks[g_vk.selected].id;
    }
    const float preservedScroll = g_vk.scroll;
    const float preservedTarget = g_vk.targetScroll;

    std::unordered_map<std::string, VkShelfTrack> old;
    old.reserve(g_vk.tracks.size());
    for (auto& tr : g_vk.tracks) {
        if (!tr.id.empty()) old.emplace(tr.id, std::move(tr));
    }
    g_vk.tracks.clear();
    g_vk.playlist.clear();
    g_vk.idToIndex.clear();
    g_vk.visible.clear();
    const size_t upcomingCount = outcome.tracks.size();
    g_vk.tracks.reserve(upcomingCount);
    g_vk.playlist.reserve(upcomingCount);
    g_vk.idToIndex.reserve(upcomingCount);
    g_vk.hoverWeights.clear();
    g_vk.activeHover.clear();
    g_vk.lastHoverIndex = -1;
    g_vk.statusKinds.clear();
    g_vk.statusProgress.clear();
    g_vk.statusPrevKinds.clear();
    g_vk.statusBlend.clear();
    g_vk.statusChangeAt.clear();
    g_vk.statusInitialized.clear();
    g_vkBadgeOrder.clear();
    g_vkBadgeTracked.clear();
    g_vkKeepStamp.clear();

    for (const auto& item : outcome.tracks) {
        if (item.id.empty() || g_vk.idToIndex.find(item.id) != g_vk.idToIndex.end()) continue;
        appendVkTrack(item);
        if (g_vk.tracks.empty()) continue;
        auto it = old.find(item.id);
        if (it == old.end()) continue;
        VkShelfTrack& nt = g_vk.tracks.back();
        VkShelfTrack& ot = it->second;
        nt.render.badgeTex = ot.render.badgeTex;
        ot.render.badgeTex = 0;
        if (!ot.render.coverImagePath.empty()) {
            nt.render.coverImagePath = ot.render.coverImagePath;
            nt.render.hasRealCover = ot.render.hasRealCover;
        }
        nt.render.accentColor = ot.render.accentColor;
        nt.hasThumbnail = nt.hasThumbnail || ot.hasThumbnail;
        nt.coverRequested = ot.coverRequested;
        nt.coverFallbackRequested = ot.coverFallbackRequested;
        nt.coverFallbackRetryAt = ot.coverFallbackRetryAt;
        nt.coverFallbackAttempts = ot.coverFallbackAttempts;
        nt.coverResolveCheckedAt = ot.coverResolveCheckedAt;
        nt.accentFromCover = ot.accentFromCover;
        nt.coverAttempts = ot.coverAttempts;
        nt.coverFailed = ot.coverFailed;
        nt.coverFailedAt = ot.coverFailedAt;
        nt.coverNextRetryAt = ot.coverNextRetryAt;
        pushRenderToPlaylist(static_cast<int>(g_vk.tracks.size()) - 1);
        old.erase(it);
    }
    for (auto& pair : old) {
        if (pair.second.render.badgeTex) {
            glDeleteTextures(1, &pair.second.render.badgeTex);
            pair.second.render.badgeTex = 0;
            ++g_vkBadgeRevision;
        }
    }
    old.clear();

    if (outcome.accountId != 0) {
        g_vk.accountId = outcome.accountId;
        ShelfSystem::requestVkMetaOverridesLoad(outcome.accountId);
    }
    g_vk.loaded = true;
    g_vk.initialRequested = true;
    g_vk.initialInFlight = false;
    g_vk.pageInFlight = false;
    g_vk.cacheFillBlocked = false;
    clearVkAuthFailureFlags();
    const int itemCount = static_cast<int>(g_vk.tracks.size());
    g_vk.cachedCount = outcome.loadedCount > 0 ? outcome.loadedCount : itemCount;
    if (outcome.complete) {
        g_vk.complete = true;
        g_vk.hasMore = false;
        g_vk.total = outcome.total >= 0 ? outcome.total : itemCount;
    } else {
        g_vk.complete = false;
        g_vk.hasMore = true;
        if (outcome.total >= 0) g_vk.total = outcome.total;
    }
    g_vk.nextPageAllowedAt = steadyNowSec() + 0.3;
    if (!selectedId.empty()) {
        auto it = g_vk.idToIndex.find(selectedId);
        g_vk.selected = it == g_vk.idToIndex.end() ? -1 : it->second;
    } else {
        g_vk.selected = -1;
    }
    if (itemCount == 0) {
        g_vk.scroll = 0.0f;
        g_vk.targetScroll = 0.0f;
    } else {
        g_vk.scroll = preservedScroll;
        g_vk.targetScroll = preservedTarget;
    }
    g_vkPoolDirty = true;
    g_summaryDirty = true;
    rebuildVkVisibleCore(g_activeShelf == ShelfKind::Vk ? g_searchQuery : g_vk.savedQuery,
                         scrollAnchor, visibleWasEmpty);
    runCacheFillIfNeeded();
    int overrideMatches = 0;
    for (const auto& tr : g_vk.tracks) {
        if (g_vkMetaOverrides.find(tr.id) != g_vkMetaOverrides.end()) ++overrideMatches;
    }
    char diag[384]{};
    std::snprintf(diag, sizeof(diag),
        "vk_reload tracks=%d visible=%zu complete=%d has_more=%d cached=%d selected=%d account=%d total=%d "
        "scroll_before=%.3f scroll_after=%.3f overrides=%d title0=%s",
        itemCount, g_vk.visible.size(), g_vk.complete ? 1 : 0, g_vk.hasMore ? 1 : 0,
        g_vk.cachedCount, g_vk.selected, g_vk.accountId, g_vk.total,
        preservedScroll, g_vk.scroll, overrideMatches,
        g_vk.tracks.empty() ? "" : g_vk.tracks[0].title.c_str());
    vkDiag(diag);
}

void applyPageOutcome(VkPageOutcome& outcome) {
    if (outcome.generation != g_vk.generation) return;
    const auto& page = outcome.page;
    g_vk.pageInFlight = false;
    if (outcome.initial) g_vk.initialInFlight = false;
    if (g_vk.reloadAfterSync && !outcome.initial) return;
    if (page.cacheMiss && !outcome.allowNetwork && outcome.initial) {
        // Overview cache preview / startup: no cache yet; do not hit network.
        g_vk.initialRequested = false;
        g_vk.initialInFlight = false;
        g_vk.loaded = false;
        g_vk.cachePreviewAttempted = true;
        if (g_vk.startupCacheOnly) g_vk.manualLoadRequired = true;
        return;
    }
    const bool hasError = !page.error.empty() || !page.errorCode.empty() ||
        (page.httpStatus >= 400);
    if (hasError) {
        if (outcome.cacheFill && !outcome.allowNetwork) {
            g_vk.cacheFillBlocked = true;
            g_vk.cacheFillBlockedAtCount = g_vk.cachedCount;
            return;
        }
        const bool authFailure = page.authRequired || page.sessionExpired ||
            page.httpStatus == 401 || page.errorCode == "AUTH_REQUIRED";
        if ((outcome.initial && !outcome.allowNetwork) || authFailure) {
            g_vk.initialRequested = false;
            g_vk.initialInFlight = false;
        }
        applyPageError(page);
        return;
    }
    if (page.cacheMiss && outcome.cacheFill && !outcome.allowNetwork) {
        g_vk.cacheFillBlocked = true;
        g_vk.cacheFillBlockedAtCount = g_vk.cachedCount;
        return;
    }
    if (page.accountId != 0 && g_vk.accountId != 0 && page.accountId != g_vk.accountId) {
        ShelfSystem::resetVkLibrary();
        // The new account cache may still be usable for this very page.
        g_vk.accountId = page.accountId;
        ShelfSystem::requestVkMetaOverridesLoad(page.accountId);
        for (const auto& item : page.tracks) appendVkTrack(item);
        g_vk.loaded = true;
    } else {
        if (page.accountId != 0) {
            g_vk.accountId = page.accountId;
            ShelfSystem::requestVkMetaOverridesLoad(page.accountId);
        }
        for (const auto& item : page.tracks) appendVkTrack(item);
        g_vk.loaded = true;
    }
    if (page.source == "network") g_diag.metadataNetworkRequests++;
    else g_diag.metadataCacheRequests++;
    if (page.total >= 0) g_vk.total = page.total;
    g_vk.complete = g_vk.complete || page.complete;
    g_vk.cachedCount = std::max(g_vk.cachedCount, page.loadedCount);
    if (page.complete) g_vk.hasMore = false;
    else if (page.hasMore || page.nextOffset > static_cast<int>(g_vk.tracks.size())) g_vk.hasMore = true;
    g_vk.stopped = false;
    g_vk.errorCode.clear();
    g_vk.errorMessage.clear();
    clearVkAuthFailureFlags();
    g_vk.cacheFillBlocked = false;
    g_vkPoolDirty = true;
    g_summaryDirty = true;
    ShelfSystem::rebuildVkVisible(g_activeShelf == ShelfKind::Vk ? g_searchQuery : g_vk.savedQuery);
    if (!g_vk.reloadAfterSync) runCacheFillIfNeeded();
    int pageOverrides = 0;
    for (const auto& tr : g_vk.tracks) {
        if (g_vkMetaOverrides.find(tr.id) != g_vkMetaOverrides.end()) ++pageOverrides;
    }
    char diag[320]{};
    std::snprintf(diag, sizeof(diag),
        "vk_page tracks=%zu visible=%zu complete=%d has_more=%d cached=%d account=%d overrides=%d title0=%s",
        g_vk.tracks.size(), g_vk.visible.size(), g_vk.complete ? 1 : 0, g_vk.hasMore ? 1 : 0,
        g_vk.cachedCount, g_vk.accountId, pageOverrides,
        g_vk.tracks.empty() ? "" : g_vk.tracks[0].title.c_str());
    vkDiag(diag);
}

void applySyncInfo(const YmVkLibrarySyncInfo& info, bool fromStart) {
    if (info.autoSync && info.skipped) {
        g_vk.syncing = false;
        g_vk.reloadAfterSync = false;
        g_vk.nextSyncPollAt = 0.0;
        if (info.accountId != 0) g_vk.accountId = info.accountId;
        char diag[192]{};
        std::snprintf(diag, sizeof(diag),
            "vk_sync status=skipped running=0 complete=%d changed=0 loaded=%d total=%d code=%s auto=1 skipped=1 tracks=%zu cached=%d",
            info.complete ? 1 : 0, info.loadedCount, info.total, info.code.c_str(),
            g_vk.tracks.size(), g_vk.cachedCount);
        vkDiag(diag);
        return;
    }
    if (info.accountId != 0) {
        if (g_vk.accountId != 0 && info.accountId != g_vk.accountId) {
            ShelfSystem::resetVkLibrary();
        }
        g_vk.accountId = info.accountId;
        ShelfSystem::requestVkMetaOverridesLoad(info.accountId);
    }
    const bool running = info.running || info.status == "running";
    g_vk.syncing = running;
    if (!running) {
        if (info.total >= 0) g_vk.total = info.total;
        if (info.loadedCount > g_vk.cachedCount) {
            g_vk.cachedCount = info.loadedCount;
            g_vk.cacheFillBlocked = false;
        }
        if (info.status == "done" || (info.status == "idle" && info.complete)) {
            if (info.complete) {
                g_vk.complete = true;
                g_vk.hasMore = false;
                g_vk.cachedCount = std::max(g_vk.cachedCount, info.loadedCount);
            } else {
                // An incremental head check may finish successfully while the
                // disk cache is still incomplete. Keep pagination/fill state intact.
                g_vk.complete = false;
                if (g_vk.cachedCount > static_cast<int>(g_vk.tracks.size()) ||
                    (info.total >= 0 && info.loadedCount >= 0 && info.loadedCount < info.total)) {
                    g_vk.hasMore = true;
                }
            }
        }
    }
    if (info.status == "done" && info.complete) {
        g_vk.needsFullSync = false;
    } else if (info.needsFullSync || info.code == "FULL_SYNC_REQUIRED") {
        g_vk.needsFullSync = true;
    }
    if (info.code == "AUTH_REQUIRED" || info.authRequired || info.sessionExpired) {
        g_vk.authRequired = g_vk.authRequired || info.authRequired || info.sessionExpired;
        g_vk.sessionExpired = g_vk.sessionExpired || info.sessionExpired || info.authRequired;
        g_vk.authBlocked = true;
        g_vk.autoBlocked = true;
        if (!info.code.empty()) g_vk.errorCode = info.code;
        if (!info.message.empty()) g_vk.errorMessage = info.message;
    } else if (info.stopped || info.code == "VK_STOPPED") {
        g_vk.stopped = true;
        g_vk.antiAbuseBlocked = true;
        g_vk.autoBlocked = true;
        if (!info.code.empty()) g_vk.errorCode = info.code;
        if (!info.message.empty()) g_vk.errorMessage = info.message;
    } else if (info.status == "error") {
        g_vk.errorCode = info.code.empty() ? "SYNC_ERROR" : info.code;
        g_vk.errorMessage = !info.message.empty() ? info.message :
            (!info.error.empty() ? info.error : "Ошибка синхронизации библиотеки VK");
        if (info.retryAfter > 0.0) g_vk.cooldownUntil = steadyNowSec() + info.retryAfter;
        if (info.code == "RATE_LIMITED" || info.code == "ACCESS_DENIED" ||
            info.code == "CAPTCHA" || info.code == "ACCOUNT_BLOCKED") {
            g_vk.antiAbuseBlocked = true;
            g_vk.autoBlocked = true;
        }
    } else if (fromStart || info.status == "running" || info.status == "done") {
        if (info.status != "running") {
            g_vk.errorCode.clear();
            g_vk.errorMessage.clear();
            if (info.status == "done" && info.complete) clearVkAuthFailureFlags();
        }
    }
    if (g_vk.syncing) g_vk.nextSyncPollAt = steadyNowSec() + 0.45;
    const bool terminal = !running &&
        (info.status == "done" || info.status == "cancelled" || info.status == "error" ||
         info.status == "idle" || info.status == "skipped");
    if (terminal && g_vk.reloadAfterSync) {
        g_vk.reloadAfterSync = false;
        if (info.changed || info.full) startVkCacheReload();
    }
    if (!g_vk.reloadAfterSync && !g_vk.reloadInFlight && !g_vk.syncing &&
        g_vk.tracks.size() < static_cast<size_t>(std::max(0, g_vk.cachedCount))) {
        runCacheFillIfNeeded();
    }
    if (terminal || fromStart || info.status == "error") {
        char diag[320]{};
        std::snprintf(diag, sizeof(diag),
            "vk_sync status=%s running=%d complete=%d changed=%d loaded=%d total=%d code=%s auto=%d skipped=%d tracks=%zu cached=%d",
            info.status.c_str(), running ? 1 : 0, info.complete ? 1 : 0, info.changed ? 1 : 0,
            info.loadedCount, info.total, info.code.c_str(), info.autoSync ? 1 : 0,
            info.skipped ? 1 : 0, g_vk.tracks.size(), g_vk.cachedCount);
        vkDiag(diag);
    }
}

void rebuildVkPoolIfNeeded() {
    processVkPoolCheckResults(steadyNowSec());
    if (!g_vkPoolDirty) return;
    g_vkDownloadedPool.clear();
    const double now = steadyNowSec();
    // Порядок очереди совпадает с полкой: старые слева, новые справа.
    for (int i : ShelfLogic::displayOrderFromApi(static_cast<int>(g_vk.tracks.size()))) {
        int localIndex = -1;
        if (ShelfSystem::vkTrackDownloaded(g_vk.tracks[i].id, &localIndex, now)) {
            g_vkDownloadedPool.push_back(localIndex);
        }
    }
    g_vkPoolDirty = false;
}

void processStartupAutoSync() {
    const auto& ym = YandexMusicManager::instance();
    const double now = steadyNowSec();
    const ShelfLogic::StartupAutoSyncDecision decision = ShelfLogic::decideStartupAutoSync(
        g_vk.startupAutoSyncArmed,
        g_vk.startupAutoSyncAttempted,
        now,
        g_vk.startupAutoSyncAfter,
        ym.isBridgeRunning(),
        ym.isVkAuthStateKnown(),
        ym.isVkAuthBusy(),
        ym.isVkAuthenticated() && !ym.isVkSessionExpired(),
        ym.isVkSessionExpired() || g_vk.sessionExpired,
        g_vk.authRequired,
        g_vk.stopped,
        g_vk.autoBlocked,
        g_vk.cooldownUntil > now,
        g_vk.syncing || g_vk.syncStartInFlight || g_vk.reloadInFlight,
        g_vk.initialInFlight || g_vk.pageInFlight);
    switch (decision) {
    case ShelfLogic::StartupAutoSyncDecision::AlreadyHandled:
    case ShelfLogic::StartupAutoSyncDecision::WaitBridge:
    case ShelfLogic::StartupAutoSyncDecision::WaitAuthState:
    case ShelfLogic::StartupAutoSyncDecision::WaitAuthBusy:
    case ShelfLogic::StartupAutoSyncDecision::WaitDelay:
    case ShelfLogic::StartupAutoSyncDecision::WaitOwnerBusy:
        return;
    case ShelfLogic::StartupAutoSyncDecision::SkipNoAuth:
    case ShelfLogic::StartupAutoSyncDecision::SkipBlocked:
    case ShelfLogic::StartupAutoSyncDecision::SkipCooldown:
    case ShelfLogic::StartupAutoSyncDecision::SkipAlreadyBusy:
        g_vk.startupAutoSyncAttempted = true;
        return;
    case ShelfLogic::StartupAutoSyncDecision::Start:
        break;
    }
    g_vk.startupAutoSyncAttempted = true;
    g_vk.syncStartInFlight = true;
    g_vk.reloadAfterSync = true;
    g_vk.errorCode.clear();
    g_vk.errorMessage.clear();
    const uint64_t gen = g_vk.generation;
    runTrackedAsync([gen]() {
        VkSyncOutcome outcome;
        outcome.kind = VkSyncOutcome::Kind::Start;
        outcome.generation = gen;
        outcome.info = YandexMusicManager::instance().startVkLibrarySync(12000, false, true);
        std::lock_guard lock(g_resultMutex);
        g_syncResults.push_back(std::move(outcome));
    });
}

} // namespace



namespace ShelfSystem {

void init() {
    g_shutdownRequested.store(false);
}

void prewarmRuntime() {
    ensureVkRuntimeStarted();
}

void shutdown() {
    g_shutdownRequested.store(true);
    g_vkPoolCheckWorker.stop();
    g_coverWorker.stop();
    joinWorkers();
    deleteAllVkBadges();
    g_vkBadgeWorker.shutdown();
    if (g_vkCovers) {
        g_vkCovers->shutdown();
        g_vkCovers.reset();
    }
    g_vkRuntimeStarted = false;
}

void requestVkCoverFallback(VkShelfTrack& tr) {
    if (g_vk.startupCacheOnly) return;
    if (tr.coverFallbackRequested || tr.render.hasRealCover || !tr.render.coverImagePath.empty()) return;
    if (tr.title.empty()) return;
    const double now = steadyNowSec();
    if (tr.coverFallbackRetryAt > now) return;
    tr.coverFallbackRequested = true;
    g_coverFetcher.requestCover(MetadataParser::utf8ToWide(tr.id), tr.artist, tr.title, tr.album);
}

void pumpVkResults(double now) {
    std::vector<VkPageOutcome> pages;
    std::vector<VkSyncOutcome> syncs;
    std::vector<VkReloadOutcome> reloads;
    std::vector<VkCoverOutcome> covers;
    {
        std::lock_guard lock(g_resultMutex);
        pages.swap(g_pageResults);
        syncs.swap(g_syncResults);
        reloads.swap(g_reloadResults);
    }
    g_coverWorker.takeResults(covers);
    for (auto& s : syncs) {
        if (s.generation != g_vk.generation) continue;
        if (s.kind == VkSyncOutcome::Kind::Start) g_vk.syncStartInFlight = false;
        else if (s.kind == VkSyncOutcome::Kind::Poll) {
            g_vk.syncPollInFlight = false;
            g_diag.syncPolls++;
        } else {
            g_vk.syncCancelInFlight = false;
        }
        applySyncInfo(s.info, s.kind == VkSyncOutcome::Kind::Start);
    }
    for (auto& r : reloads) {
        applyVkReloadOutcome(r);
    }
    for (auto& p : pages) {
        if (p.generation != g_vk.generation) continue;
        applyPageOutcome(p);
    }
    for (auto& c : covers) {
        if (c.index < 0 || c.index >= static_cast<int>(g_vk.tracks.size())) continue;
        auto& tr = g_vk.tracks[c.index];
        if (tr.id != c.id) continue;
        tr.coverRequested = false;
        if (!c.path.empty()) {
            if (tr.render.coverImagePath != c.path) {
                tr.render.coverImagePath = c.path;
                tr.render.hasRealCover = true;
                pushRenderToPlaylist(c.index);
            }
            tr.coverAttempts = 0;
            tr.coverFailed = false;
            tr.coverFailedAt = 0.0;
            tr.coverNextRetryAt = 0.0;
            tr.coverFallbackRequested = false;
            tr.coverFallbackRetryAt = 0.0;
            tr.coverFallbackAttempts = 0;
            tr.coverResolveCheckedAt = -1.0;
        } else {
            tr.coverAttempts++;
            tr.coverFailedAt = now;
            const double delay = ShelfLogic::vkCoverBackoffSeconds(tr.coverAttempts, 15.0, 300.0);
            tr.coverNextRetryAt = now + delay;
            if (tr.coverAttempts >= 3) tr.coverFailed = true;
            requestVkCoverFallback(tr);
        }
    }

    // Automatic bridge-ready retry for the initial explicit VK open (local wait only).
    if (g_vk.bridgeRetry && g_vk.bridgeRetryCount < 8 &&
        steadyNowSec() >= g_vk.bridgeRetryAt && !g_vk.initialInFlight && !g_vk.pageInFlight) {
        g_vk.bridgeRetry = false;
        if (!g_vk.startupCacheOnly && !g_vk.loaded && g_activeShelf == ShelfKind::Vk &&
        !g_vk.syncing && !g_vk.syncStartInFlight && !g_vk.reloadInFlight) scheduleInitialLoad();
    }
}

void update(double now, double dt) {
    if (g_overviewPhase == OverviewPhase::Opening ||
        g_overviewPhase == OverviewPhase::Approach ||
        g_overviewPhase == OverviewPhase::Return) {
        g_ovElapsed += std::max(0.0, dt);
        const float t = std::clamp(static_cast<float>(g_ovElapsed / std::max(0.01, g_ovDuration)), 0.0f, 1.0f);
        const float s = t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
        g_ovV = g_ovFromV + (g_ovToV - g_ovFromV) * s;
        g_ovB = g_ovFromB + (g_ovToB - g_ovFromB) * s;
        if (t >= 1.0f) {
            g_ovV = g_ovToV;
            g_ovB = g_ovToB;
            if (g_overviewPhase == OverviewPhase::Opening) {
                g_overviewPhase = OverviewPhase::Overview;
                g_ovV = 1.0f;
                g_ovB = 0.5f;
                g_ovElapsed = 0.0;
            } else if (g_overviewPhase == OverviewPhase::Approach) {
                const int targetRow = g_overviewTargetRow;
                const ShelfKind targetKind = targetRow == 1 ? ShelfKind::Vk : ShelfKind::Local;
                if (g_activeShelf != targetKind) ShelfSystem::setActiveShelf(targetKind);
                g_overviewPhase = OverviewPhase::Closed;
                g_ovV = 0.0f;
                g_ovB = targetRow == 1 ? 1.0f : 0.0f;
                g_overviewReturnB = targetRow == 1 ? 1 : 0;
                g_overviewHoverRow = -1;
                g_overviewTargetRow = -1;
                snapOverviewPresentation();
            } else if (g_overviewPhase == OverviewPhase::Return) {
                g_overviewPhase = OverviewPhase::Closed;
                g_ovV = 0.0f;
                g_ovB = static_cast<float>(g_overviewReturnB);
                g_overviewHoverRow = -1;
                g_overviewTargetRow = -1;
                snapOverviewPresentation();
            }
        }
    }
    g_localPush.update(static_cast<float>(dt));
    g_vkPush.update(static_cast<float>(dt));
    g_localOpacity.update(static_cast<float>(dt));
    g_vkOpacity.update(static_cast<float>(dt));
    g_localHighlight.update(static_cast<float>(dt));
    g_vkHighlight.update(static_cast<float>(dt));

    processVkPoolCheckResults(now);
    if (g_vk.syncing && !g_vk.syncPollInFlight && !g_vk.syncStartInFlight &&
        steadyNowSec() >= g_vk.nextSyncPollAt) {
        requestSyncPollAsync();
    }
    pumpVkResults(now);
    ShelfSystem::processVkMetaOverrideEvents();
    syncVkAuthState();
    processStartupAutoSync();
    if ((g_overviewPhase == OverviewPhase::Opening || g_overviewPhase == OverviewPhase::Overview) &&
        !g_vk.autoBlocked &&
        ShelfLogic::canAttemptVkCachePreview(g_vk.loaded, g_vk.initialRequested,
            g_vk.initialInFlight, g_vk.pageInFlight, g_vk.cachePreviewAttempted)) {
        const auto& ym = YandexMusicManager::instance();
        if (ym.isBridgeRunning() && ym.isVkAuthenticated() && !ym.isVkSessionExpired()) {
            ensureVkLibraryCachePreview();
        }
    }
    if (AppTelemetry::instance().enabled()) {
        const double statsNow = steadyNowSec();
        if (statsNow - g_lastVkStatsDiagAt >= 1.0) {
            g_lastVkStatsDiagAt = statsNow;
            char stats[256]{};
            std::snprintf(stats, sizeof(stats),
                "vk_stats tracks=%zu visible=%zu rebuilds=%llu nav=%llu complete=%d has_more=%d cached=%d",
                g_vk.tracks.size(), g_vk.visible.size(),
                static_cast<unsigned long long>(g_vkVisibleRebuildCount),
                static_cast<unsigned long long>(g_vkNavOrderBumpCount),
                g_vk.complete ? 1 : 0, g_vk.hasMore ? 1 : 0, g_vk.cachedCount);
            vkDiag(stats);
        }
    }
    if (g_activeShelf == ShelfKind::Vk && !g_vk.loaded && !g_vk.initialRequested &&
        !g_vk.initialInFlight && !g_vk.pageInFlight && !g_vk.autoBlocked &&
        vkCooldownRemaining(0.0) <= 0.0) {
        const auto& ym = YandexMusicManager::instance();
        if (ym.isBridgeRunning() && ym.isVkAuthenticated() && !ym.isVkSessionExpired()) {
            ensureVkLibraryLoaded();
        }
    }
}

ShelfKind activeShelf() { return g_activeShelf; }

void setActiveShelf(ShelfKind shelf) {
    if (shelf == ShelfKind::Vk) ensureVkRuntimeStarted();
    if (g_activeShelf == shelf) {
        if (g_overviewPhase == OverviewPhase::Closed) {
            g_ovV = 0.0f;
            g_ovB = static_cast<float>(activeShelfBetweenB());
            snapOverviewPresentation();
        }
        if (shelf == ShelfKind::Vk) ensureVkLibraryLoaded();
        return;
    }
    if (g_activeShelf == ShelfKind::Local) {
        g_localSavedQuery = g_searchQuery;
        g_localSavedSource = g_searchSource;
    } else {
        g_vk.savedQuery = g_searchQuery;
        g_vk.savedSource = g_searchSource;
    }
    g_activeShelf = shelf;
    if (shelf == ShelfKind::Vk) {
        g_searchSource = g_vk.savedSource;
        std::snprintf(g_searchQuery, sizeof(g_searchQuery), "%s", g_vk.savedQuery.c_str());
        g_vk.activeHover.clear();
        g_vk.lastHoverIndex = -1;
        rebuildVkVisible(g_searchQuery);
        ensureVkLibraryLoaded();
    } else {
        g_searchSource = g_localSavedSource;
        std::snprintf(g_searchQuery, sizeof(g_searchQuery), "%s", g_localSavedQuery.c_str());
        g_searchDirty = true;
        g_lastSearchQuery.clear();
        g_lastSearchSource = SearchSource::Local;
    }
    if (g_overviewPhase == OverviewPhase::Closed) {
        g_ovV = 0.0f;
        g_ovB = static_cast<float>(activeShelfBetweenB());
        snapOverviewPresentation();
    }
}

bool vkActive() { return g_activeShelf == ShelfKind::Vk; }

const std::vector<TrackData>& activePlaylist() {
    return g_activeShelf == ShelfKind::Vk ? g_vk.playlist : g_playlist;
}

std::vector<int>& activeVisibleIndices() {
    return g_activeShelf == ShelfKind::Vk ? g_vk.visible : g_visibleIndices;
}

std::vector<float>& activeHoverWeights() {
    return g_activeShelf == ShelfKind::Vk ? g_vk.hoverWeights : g_hoverWeights;
}

float& activeShelfScroll() {
    return g_activeShelf == ShelfKind::Vk ? g_vk.scroll : g_shelfScroll;
}

float& activeTargetScroll() {
    return g_activeShelf == ShelfKind::Vk ? g_vk.targetScroll : g_targetScroll;
}

int& activeSelectedTrack() {
    return g_activeShelf == ShelfKind::Vk ? g_vk.selected : g_selectedTrack;
}

std::vector<int>& activeHoverList() {
    return g_activeShelf == ShelfKind::Vk ? g_vk.activeHover : g_activeHover;
}

int& activeLastHoverIndex() {
    return g_activeShelf == ShelfKind::Vk ? g_vk.lastHoverIndex : g_lastHoverIndex;
}

int activePlayingIndex() {
    if (g_activeShelf == ShelfKind::Vk) return vkCurrentPlayingIndex();
    return g_activePlayingTrack;
}

int activeSelectedIndex() {
    return g_activeShelf == ShelfKind::Vk ? g_vk.selected : g_selectedTrack;
}

void markActiveSearchChanged() {
    if (g_activeShelf == ShelfKind::Vk) {
        rebuildVkVisible(g_searchQuery);
    } else {
        g_searchDirty = true;
    }
}

void setStartupCacheOnly(bool enabled) {
    g_vk.startupCacheOnly = enabled;
    if (enabled) {
        g_vk.manualLoadRequired = false;
        g_vk.cachePreviewAttempted = false;
    }
}

bool startupCacheOnly() { return g_vk.startupCacheOnly; }
void armStartupAutoSync(double delaySeconds) {
    if (g_vk.startupAutoSyncArmed || g_vk.startupAutoSyncAttempted) return;
    g_vk.startupAutoSyncArmed = true;
    g_vk.startupAutoSyncAfter = steadyNowSec() + std::max(0.0, delaySeconds);
}
bool vkManualLoadRequired() { return g_vk.manualLoadRequired; }

void loadVkLibraryManually() {
    g_vk.startupCacheOnly = false;
    g_vk.manualLoadRequired = false;
    g_vk.cachePreviewAttempted = false;
    retryVkLibrary();
}

std::string localShelfSearchQuery() {
    return g_activeShelf == ShelfKind::Vk ? g_localSavedQuery : std::string(g_searchQuery);
}

bool localShelfSearchIsOnline() {
    const SearchSource source = g_activeShelf == ShelfKind::Vk ? g_localSavedSource : g_searchSource;
    return source != SearchSource::Local;
}

bool overviewOpen() { return g_overviewPhase != OverviewPhase::Closed; }

void setOverviewOpen(bool open) {
    if (open) {
        if (g_overviewPhase != OverviewPhase::Closed) return;
        ensureVkRuntimeStarted();
        g_overviewReturnB = activeShelfBetweenB();
        ensureVkLibraryCachePreview();
        g_overviewHoverRow = -1;
        g_overviewTargetRow = -1;
        snapOverviewPresentation();
        applyOverviewHoverTargets(-1);
        startOverviewTransition(OverviewPhase::Opening, 1.0f, 0.5f, 0.62);
    } else {
        if (g_overviewPhase == OverviewPhase::Closed) return;
        g_overviewHoverRow = -1;
        g_overviewTargetRow = -1;
        applyOverviewTransitionFocus(g_overviewReturnB, 0.62f);
        startOverviewTransition(OverviewPhase::Return, 0.0f,
                                static_cast<float>(g_overviewReturnB), 0.62);
    }
}

void selectOverviewRow(int row) {
    if (g_overviewPhase != OverviewPhase::Overview) return;
    if (row != 0 && row != 1) return;
    g_overviewTargetRow = row;
    g_overviewHoverRow = -1;
    applyOverviewTransitionFocus(row, 0.56f);
    startOverviewTransition(OverviewPhase::Approach, 0.0f, row == 1 ? 1.0f : 0.0f, 0.56);
}

void setOverviewHoverRow(int row) {
    if (g_overviewPhase != OverviewPhase::Overview) return;
    if (row < 0 || row > 1) row = -1;
    if (g_overviewHoverRow == row) return;
    g_overviewHoverRow = row;
    applyOverviewHoverTargets(row);
}

OverviewPose overviewPose() {
    OverviewPose pose;
    pose.phase = g_overviewPhase;
    pose.v = g_ovV;
    pose.b = g_ovB;
    pose.labelAlpha = smoothstepEdge(0.66f, 1.0f, g_ovV);
    pose.searchAlpha = 1.0f - smoothstepEdge(0.15f, 0.55f, g_ovV);
    pose.dockDim = smoothstepEdge(0.0f, 1.0f, g_ovV);
    pose.localPush = g_localPush.value;
    pose.vkPush = g_vkPush.value;
    pose.localOpacity = g_localOpacity.value;
    pose.vkOpacity = g_vkOpacity.value;
    pose.localHighlight = g_localHighlight.value;
    pose.vkHighlight = g_vkHighlight.value;
    pose.hoverRow = g_overviewHoverRow;
    pose.acceptingRowInput = g_overviewPhase == OverviewPhase::Overview;
    pose.animating = g_overviewPhase != OverviewPhase::Closed ||
        g_localPush.moving() || g_vkPush.moving() ||
        g_localOpacity.moving() || g_vkOpacity.moving() ||
        g_localHighlight.moving() || g_vkHighlight.moving();
    return pose;
}

std::vector<ShelfSummary> shelfSummaries() {
    const double now = steadyNowSec();
    if (g_summaryDirty || now - g_summaryCacheAt > 1.5) {
        g_summaryDirty = false;
        g_summaryCacheAt = now;
        g_summaryLocalCount = static_cast<int>(g_playlist.size());
        g_summaryVkCount = static_cast<int>(g_vk.tracks.size());
        int localVk = 0;
        int vkDownloaded = 0;
        for (const auto& entry : g_yandexTrackIndices) {
            if (entry.first.rfind("vk_", 0) != 0) continue;
            ++localVk;
            if (g_vk.idToIndex.contains(entry.first)) ++vkDownloaded;
        }
        g_summaryLocalVkCount = localVk;
        g_summaryVkDownloaded = vkDownloaded;
    }
    std::vector<ShelfSummary> result;
    result.reserve(2);
    result.push_back({ShelfKind::Local, "Локальная медиатека",
                      g_summaryLocalCount, g_summaryLocalVkCount,
                      g_activeShelf == ShelfKind::Local});
    result.push_back({ShelfKind::Vk, "Музыка VK",
                      g_summaryVkCount, g_summaryVkDownloaded,
                      g_activeShelf == ShelfKind::Vk});
    return result;
}

const std::vector<TrackData>& vkPlaylist() { return g_vk.playlist; }
std::vector<VkShelfTrack>& vkTracks() { return g_vk.tracks; }
std::vector<int>& vkVisibleIndices() { return g_vk.visible; }
std::vector<float>& vkHoverWeights() { return g_vk.hoverWeights; }
float& vkShelfScroll() { return g_vk.scroll; }
float& vkTargetScroll() { return g_vk.targetScroll; }
int& vkSelectedTrack() { return g_vk.selected; }
std::vector<int>& vkActiveHover() { return g_vk.activeHover; }
int& vkLastHoverIndex() { return g_vk.lastHoverIndex; }
std::unordered_map<std::string, int>& vkIdToIndex() { return g_vk.idToIndex; }

bool vkLibraryLoaded() { return g_vk.loaded; }
bool vkLibraryLoading() { return g_vk.initialInFlight || g_vk.pageInFlight; }
bool vkLibraryComplete() { return g_vk.complete; }
bool vkHasMore() {
    return g_vk.hasMore || g_vk.tracks.size() < static_cast<size_t>(std::max(0, g_vk.cachedCount));
}
int vkLoadedCount() { return static_cast<int>(g_vk.tracks.size()); }
int vkCachedCount() { return g_vk.cachedCount; }
int vkTotal() { return g_vk.total; }
int vkAccountId() { return g_vk.accountId; }
bool vkSyncing() { return g_vk.syncing || g_vk.syncStartInFlight || g_vk.reloadInFlight; }
bool vkStopped() { return g_vk.stopped; }
bool vkSessionExpired() { return g_vk.sessionExpired; }
bool vkAuthRequired() { return g_vk.authRequired; }
double vkCooldownRemaining(double now) {
    (void)now;
    const double remaining = g_vk.cooldownUntil - steadyNowSec();
    return remaining > 0.0 ? remaining : 0.0;
}
const std::string& vkErrorCode() { return g_vk.errorCode; }
const std::string& vkErrorMessage() { return g_vk.errorMessage; }
bool vkNeedsFullSync() { return g_vk.needsFullSync || g_vk.errorCode == "FULL_SYNC_REQUIRED"; }

void ensureVkLibraryCachePreview() {
    ensureVkRuntimeStarted();
    if (g_vk.syncing || g_vk.syncStartInFlight || g_vk.reloadInFlight) return;
    if (!ShelfLogic::canAttemptVkCachePreview(g_vk.loaded, g_vk.initialRequested,
            g_vk.initialInFlight, g_vk.pageInFlight, g_vk.cachePreviewAttempted)) return;
    const auto& ym = YandexMusicManager::instance();
    if (!ym.isBridgeRunning() || !ym.isVkAuthenticated() || ym.isVkSessionExpired()) return;
    g_vk.cachePreviewAttempted = true;
    g_vk.initialInFlight = true;
    g_vk.initialRequested = true;
    const uint64_t gen = g_vk.generation;
    runTrackedAsync([gen]() {
        VkPageOutcome outcome;
        outcome.initial = true;
        outcome.allowNetwork = false;
        outcome.generation = gen;
        outcome.page = YandexMusicManager::instance().fetchVkLibraryPage(0, 100, false, 6000);
        std::lock_guard lock(g_resultMutex);
        g_pageResults.push_back(std::move(outcome));
    });
}

void ensureVkLibraryLoaded() {
    ensureVkRuntimeStarted();
    if (g_vk.syncing || g_vk.syncStartInFlight || g_vk.reloadInFlight) return;
    if (g_vk.loaded || g_vk.initialRequested || g_vk.initialInFlight || g_vk.pageInFlight) return;
    if (g_vk.startupCacheOnly) {
        if (!g_vk.manualLoadRequired) ensureVkLibraryCachePreview();
        return;
    }
    const auto& ym = YandexMusicManager::instance();
    if (!ym.isVkAuthenticated() || ym.isVkSessionExpired()) return;
    if (g_vk.autoBlocked || vkCooldownRemaining(0.0) > 0.0) return;
    scheduleInitialLoad();
}

void retryVkLibrary() {
    if (vkCooldownRemaining(0.0) > 0.0) return;
    if (g_vk.sessionExpired || g_vk.authRequired || g_vk.stopped) return;
    if (g_vk.syncing || g_vk.syncStartInFlight || g_vk.reloadInFlight) return;
    g_vk.startupCacheOnly = false;
    g_vk.manualLoadRequired = false;
    g_vk.cachePreviewAttempted = false;
    if (g_vk.needsFullSync || g_vk.errorCode == "FULL_SYNC_REQUIRED") {
        startVkSync(true);
        return;
    }
    g_vk.errorCode.clear();
    g_vk.errorMessage.clear();
    g_vk.autoBlocked = false;
    if (!g_vk.loaded) {
        g_vk.initialRequested = false;
        scheduleInitialLoad();
    } else if (!g_vk.pageInFlight && !g_vk.syncing) {
        if (g_vk.tracks.size() < static_cast<size_t>(std::max(0, g_vk.cachedCount))) {
            g_vk.cacheFillBlocked = false;
            runCacheFillIfNeeded();
        } else if (g_vk.hasMore) {
            requestNextVkPage();
        }
    }
}

void requestNextVkPage() {
    if (g_vk.startupCacheOnly) return;
    const double now = steadyNowSec();
    if (!g_vk.loaded || g_vk.pageInFlight || g_vk.initialInFlight || g_vk.syncing ||
        g_vk.syncStartInFlight || g_vk.reloadAfterSync || g_vk.reloadInFlight ||
        g_vk.autoBlocked || vkCooldownRemaining(now) > 0.0 || g_vk.stopped ||
        g_vk.sessionExpired || g_vk.authRequired) return;
    if (vkLocallyFiltered()) return;
    if (g_vk.tracks.size() < static_cast<size_t>(std::max(0, g_vk.cachedCount))) {
        g_vk.cacheFillBlocked = false;
        runCacheFillIfNeeded();
        return;
    }
    if (!g_vk.hasMore) return;
    if (now < g_vk.nextPageAllowedAt) return;
    g_vk.nextPageAllowedAt = now + 0.35;
    requestPageAsync(static_cast<int>(g_vk.tracks.size()), true, false, false);
}

void startVkSync(bool full) {
    const double now = steadyNowSec();
    if (g_vk.syncing || g_vk.syncStartInFlight || g_vk.reloadInFlight) return;
    if (vkCooldownRemaining(now) > 0.0) return;
    if (g_vk.sessionExpired || g_vk.authRequired || g_vk.stopped) return;
    g_vk.startupCacheOnly = false;
    g_vk.manualLoadRequired = false;
    const auto& ym = YandexMusicManager::instance();
    if (!ym.isBridgeRunning() || !ym.isVkAuthenticated() || ym.isVkSessionExpired()) return;
    g_vk.syncStartInFlight = true;
    g_vk.reloadAfterSync = true;
    if (full) g_vk.needsFullSync = true;
    g_vk.errorCode.clear();
    g_vk.errorMessage.clear();
    const uint64_t gen = g_vk.generation;
    runTrackedAsync([gen, full]() {
        VkSyncOutcome outcome;
        outcome.kind = VkSyncOutcome::Kind::Start;
        outcome.generation = gen;
        outcome.info = YandexMusicManager::instance().startVkLibrarySync(12000, full);
        std::lock_guard lock(g_resultMutex);
        g_syncResults.push_back(std::move(outcome));
    });
}

void cancelVkSync() {
    if (!g_vk.syncing || g_vk.syncCancelInFlight) return;
    g_vk.syncCancelInFlight = true;
    const uint64_t gen = g_vk.generation;
    runTrackedAsync([gen]() {
        VkSyncOutcome outcome;
        outcome.kind = VkSyncOutcome::Kind::Cancel;
        outcome.generation = gen;
        outcome.info = YandexMusicManager::instance().cancelVkLibrarySync(8000);
        std::lock_guard lock(g_resultMutex);
        g_syncResults.push_back(std::move(outcome));
    });
}

void resetVkLibrary() {
    deleteAllVkBadges();
    const uint64_t nextGen = g_vk.generation + 1;
    const uint64_t nextOrderVersion = g_vk.orderVersion + 1;
    const bool keepStartupArmed = g_vk.startupAutoSyncArmed;
    const bool keepStartupAttempted = g_vk.startupAutoSyncAttempted;
    const double keepStartupAfter = g_vk.startupAutoSyncAfter;
    g_vk = VkState{};
    g_vk.generation = nextGen;
    g_vk.orderVersion = nextOrderVersion;
    g_vk.startupAutoSyncArmed = keepStartupArmed;
    g_vk.startupAutoSyncAttempted = keepStartupAttempted;
    g_vk.startupAutoSyncAfter = keepStartupAfter;
    ++g_vkMetaOverridesLoadGeneration;
    g_vkMetaOverrides.clear();
    g_vkMetaOverridesAccount = 0;
    g_vkMetaOverridesLoaded = false;
    g_vkMetaOverridesLoading = false;
    g_vkMetaOverridesAttempted = false;
    bumpNavigationOrderVersion();
    g_intents.clear();
    g_failedDownloads.clear();
    g_suppressedErrorIds.clear();
    g_vkDownloadedPool.clear();
    g_vkPoolDirty = true;
    g_summaryDirty = true;
    g_coverWorker.clearQueue();
}

void rebuildVkVisible(std::string_view query) {
    const VkScrollAnchor anchor = captureVkScrollAnchor();
    const bool wasEmpty = g_vk.visible.empty();
    rebuildVkVisibleCore(query, anchor, wasEmpty);
}

std::vector<int> vkVisibleForQuery(std::string_view query) {
    const std::wstring key = MetadataParser::toLowerWide(MetadataParser::utf8ToWide(std::string(query)));
    std::vector<int> out;
    if (key.empty()) {
        // API/кэш хранят новые треки первыми; на полке старые слева, новые справа.
        return ShelfLogic::displayOrderFromApi(static_cast<int>(g_vk.tracks.size()));
    }
    for (int i = static_cast<int>(g_vk.tracks.size()) - 1; i >= 0; --i) {
        if (g_vk.tracks[i].render.searchKeyLower.find(key) != std::wstring::npos) out.push_back(i);
    }
    return out;
}

int vkIndexForId(const std::string& id) {
    auto it = g_vk.idToIndex.find(id);
    return it == g_vk.idToIndex.end() ? -1 : it->second;
}

std::string vkIdForLocalTrack(int localIndex) {
    if (localIndex < 0 || localIndex >= static_cast<int>(g_playlist.size())) return {};
    const fs::path p(g_playlist[localIndex].widePath);
    const std::wstring stem = p.stem().wstring();
    if (stem.rfind(L"vk_", 0) != 0) return {};
    return MetadataParser::wideToUtf8(stem);
}

int vkIndexForLocalTrack(int localIndex) {
    return vkIndexForId(vkIdForLocalTrack(localIndex));
}

int localIndexForVkTrack(int vkIndex) {
    if (vkIndex < 0 || vkIndex >= static_cast<int>(g_vk.tracks.size())) return -1;
    int local = -1;
    if (vkTrackDownloaded(g_vk.tracks[vkIndex].id, &local, steadyNowSec())) return local;
    return -1;
}

bool vkTrackDownloaded(const std::string& id, int* localIndex, double now) {
    if (id.empty()) return false;
    auto it = g_yandexTrackIndices.find(id);
    if (it == g_yandexTrackIndices.end()) return false;
    const int idx = it->second;
    if (idx < 0 || idx >= static_cast<int>(g_playlist.size())) return false;
    const double nowSec = now >= 0.0 ? now : steadyNowSec();
    const int vkIdx = vkIndexForId(id);
    bool exists = true;
    if (vkIdx >= 0) {
        auto& tr = g_vk.tracks[vkIdx];
        const bool stale = tr.localIndexCache != idx || tr.localExistsCheckedAt < 0.0 ||
                           nowSec - tr.localExistsCheckedAt > 2.0 || nowSec < tr.localExistsCheckedAt;
        if (stale) {
            if (!tr.localCheckQueued) {
                tr.localCheckRequest++;
                tr.localCheckQueued = true;
                if (!g_vkPoolCheckWorker.request(vkIdx, id, idx, g_playlist[idx].widePath,
                                                 tr.localCheckRequest)) {
                    tr.localCheckQueued = false;
                }
            }
        }
        exists = tr.localExists && tr.localIndexCache == idx;
    }
    if (!exists) return false;
    if (localIndex) *localIndex = idx;
    return true;
}

bool vkTrackDownloading(const std::string& id, float* progress) {
    auto intent = findVkDownloadIntent(id);
    const int prog = YandexMusicManager::instance().downloadProgress(id);
    const bool active = prog != -2 || (intent.seq != 0 && !intent.cancelled);
    if (!active) return false;
    if (progress) {
        if (prog >= 0) *progress = std::clamp(prog / 100.0f, 0.02f, 0.99f);
        else *progress = 0.04f;
    }
    return true;
}

void onVkLibraryChanged() {
    g_vkPoolDirty = true;
    g_summaryDirty = true;
    if (g_activeShelf == ShelfKind::Vk) rebuildVkVisible(g_searchQuery);
}

void refreshVkStatusesForVisible(double now) {
    updateVkShelf(now, 0.016, 0.0, 1, 1);
}

const std::vector<int>& vkStatusKinds() { return g_vk.statusKinds; }
const std::vector<float>& vkStatusProgress() { return g_vk.statusProgress; }
const std::vector<int>& vkStatusPrevKinds() { return g_vk.statusPrevKinds; }
const std::vector<float>& vkStatusBlend() { return g_vk.statusBlend; }

void notifyVkUserScroll() {
    g_vk.lastVkUserActionTime = steadyNowSec();
}

bool updateVkShelf(double now, double dt, double scrollVelocity, int w, int h,
                   bool* outVisibleTexturesPending, float viewScale, float cullBleed,
                   float shelfScrollOverride) {
    ensureVkRuntimeStarted();
    (void)dt;
    if (outVisibleTexturesPending) *outVisibleTexturesPending = false;
    const double steadyNow = steadyNowSec();
    if (std::abs(scrollVelocity) > 0.2) {
        g_vk.lastVkScrollTime = steadyNow;
    }
    g_vk.lastObservedScroll = g_vk.scroll;

    const int visibleCount = static_cast<int>(g_vk.visible.size());
    int first = 0, last = -1;
    if (visibleCount > 0 && w > 0 && h > 0) {
        const float aspect = static_cast<float>(w) / static_cast<float>(h);
        const float halfW = 1.40f * aspect * std::max(1.0f, viewScale);
        const float minCullX = -halfW - 1.45f - std::max(0.0f, cullBleed);
        const float maxCullX = halfW + 0.40f + std::max(0.0f, cullBleed);
        const float visualScroll = shelfScrollOverride >= 0.0f ? shelfScrollOverride : g_vk.scroll;
        first = static_cast<int>(std::floor((minCullX + visualScroll - kVkShelfStartX) / kVkSpacing)) - 2;
        last = static_cast<int>(std::ceil((maxCullX + visualScroll - kVkShelfStartX) / kVkSpacing)) + 2;
        first = std::max(0, first);
        last = std::min(visibleCount - 1, last);
    }
    if (first != g_vk.lastVkVisibleFirst || last != g_vk.lastVkVisibleLast) {
        g_vk.lastVkVisibleFirst = first;
        g_vk.lastVkVisibleLast = last;
        g_vk.lastVkVisibleChangeTime = steadyNow;
    }
    // Do not let the tiny exponential tail of a finished scroll keep resetting
    // the fast-scroll timer. Use real motion, recent user input and visible
    // box stability instead, so covers start loading promptly after one notch.
    const bool fastScroll = std::abs(scrollVelocity) > 1.3 ||
        (steadyNow - g_vk.lastVkUserActionTime) < 0.10 ||
        (steadyNow - g_vk.lastVkVisibleChangeTime) < 0.06;
    std::vector<int> visibleTracks;
    if (last >= first) {
        visibleTracks.reserve(static_cast<size_t>(last - first + 1));
        for (int slot = first; slot <= last; ++slot) visibleTracks.push_back(g_vk.visible[slot]);
    }
    const int playing = vkCurrentPlayingIndex();
    const int selected = g_vk.selected;

    std::vector<std::pair<int, std::string>> wantedOrder;
    const size_t wantedCap = viewScale > 1.05f ? 160u : 48u;
    auto addWanted = [&](int idx) {
        if (idx < 0 || idx >= static_cast<int>(g_vk.tracks.size())) return;
        if (std::find_if(wantedOrder.begin(), wantedOrder.end(),
                         [&](const auto& p) { return p.first == idx; }) != wantedOrder.end()) return;
        if (wantedOrder.size() >= wantedCap) return;
        wantedOrder.push_back({idx, g_vk.tracks[idx].id});
    };
    addWanted(selected);
    addWanted(playing);
    for (int idx : visibleTracks) addWanted(idx);
    const int neighborSlots = 4;
    if (visibleCount > 0 && last >= first) {
        for (int slot = std::max(0, first - neighborSlots);
             slot <= std::min(visibleCount - 1, last + neighborSlots); ++slot) {
            if (slot < first || slot > last) addWanted(g_vk.visible[slot]);
        }
    }

    for (const auto& entry : wantedOrder) {
        const int idx = entry.first;
        auto& tr = g_vk.tracks[idx];
        const bool hadCover = tr.render.hasRealCover || !tr.render.coverImagePath.empty();
        resolveVkCachedCover(tr, steadyNow);
        if (!tr.render.hasRealCover && tr.render.coverImagePath.empty()) {
            int local = -1;
            if (vkTrackDownloaded(tr.id, &local, steadyNow) && local >= 0 &&
                local < static_cast<int>(g_playlist.size())) {
                const auto& localTrack = g_playlist[local];
                if (localTrack.hasRealCover && !localTrack.coverImagePath.empty()) {
                    tr.render.coverImagePath = localTrack.coverImagePath;
                    tr.render.hasRealCover = true;
                    tr.coverResolveCheckedAt = -1.0;
                    tr.coverAttempts = 0;
                    tr.coverFailed = false;
                    tr.coverNextRetryAt = 0.0;
                }
            }
        }
        if (!hadCover && (tr.render.hasRealCover || !tr.render.coverImagePath.empty())) {
            pushRenderToPlaylist(idx);
        }
    }

    if (fastScroll || ShelfSystem::overviewOpen() || g_vk.startupCacheOnly) {
        g_coverWorker.clearQueue();
    } else {
        g_coverWorker.setWanted(wantedOrder);
        for (const auto& entry : wantedOrder) {
            const int idx = entry.first;
            auto& tr = g_vk.tracks[idx];
            if (!tr.render.coverImagePath.empty() || tr.render.hasRealCover) continue;
            if (!tr.hasThumbnail) {
                requestVkCoverFallback(tr);
                continue;
            }
            if (tr.coverAttempts > 0 && now < tr.coverNextRetryAt) {
                requestVkCoverFallback(tr);
                continue;
            }
            int local = -1;
            if (vkTrackDownloaded(tr.id, &local, steadyNow) && local >= 0 &&
                local < static_cast<int>(g_playlist.size())) {
                const auto& localTrack = g_playlist[local];
                if (localTrack.hasRealCover && !localTrack.coverImagePath.empty()) {
                    tr.render.coverImagePath = localTrack.coverImagePath;
                    tr.render.hasRealCover = true;
                    pushRenderToPlaylist(idx);
                    continue;
                }
            }
            if (g_coverWorker.enqueue(idx, tr.id)) tr.coverRequested = true;
        }
    }

    std::vector<std::wstring_view> wantedPaths;
    wantedPaths.reserve(wantedOrder.size());
    for (const auto& entry : wantedOrder) {
        const auto& tr = g_vk.tracks[entry.first];
        if (!tr.render.coverImagePath.empty()) wantedPaths.push_back(tr.render.coverImagePath);
    }
    if (g_vkCovers) {
        g_vkCovers->update(wantedPaths);
        for (const auto& entry : wantedOrder) {
            const int idx = entry.first;
            auto& tr = g_vk.tracks[idx];
            if (tr.render.coverImagePath.empty()) continue;
            if (auto accent = g_vkCovers->accentFor(tr.render.coverImagePath)) {
                tr.accentFromCover = true;
                if (*accent != tr.render.accentColor) {
                    tr.render.accentColor = *accent;
                    pushRenderToPlaylist(idx);
                }
            }
        }
    }

    // Status arrays for visible/selected/playing only.
    std::vector<int> statusWanted = visibleTracks;
    if (selected >= 0) statusWanted.push_back(selected);
    if (playing >= 0) statusWanted.push_back(playing);
    std::sort(statusWanted.begin(), statusWanted.end());
    statusWanted.erase(std::unique(statusWanted.begin(), statusWanted.end()), statusWanted.end());
    {
        const size_t n = g_vk.tracks.size();
        if (g_vk.statusKinds.size() != n) g_vk.statusKinds.resize(n, 1);
        if (g_vk.statusProgress.size() != n) g_vk.statusProgress.resize(n, 0.0f);
        if (g_vk.statusPrevKinds.size() != n) g_vk.statusPrevKinds.resize(n, 1);
        if (g_vk.statusBlend.size() != n) g_vk.statusBlend.resize(n, 1.0f);
        if (g_vk.statusChangeAt.size() != n) g_vk.statusChangeAt.resize(n, -100.0);
        if (g_vk.statusInitialized.size() != n) g_vk.statusInitialized.resize(n, 0);
        for (int idx : statusWanted) {
            if (idx < 0 || idx >= static_cast<int>(n)) continue;
            auto& tr = g_vk.tracks[idx];
            int local = -1;
            const bool downloaded = vkTrackDownloaded(tr.id, &local, steadyNow);
            float progress = 0.0f;
            const bool downloading = !downloaded && vkTrackDownloading(tr.id, &progress);
            const int newKind = downloaded ? 2 : (downloading ? 3 : 1);
            const float newProgress = downloaded ? 1.0f : (downloading ? progress : 0.0f);
            if (!g_vk.statusInitialized[idx]) {
                g_vk.statusKinds[idx] = newKind;
                g_vk.statusProgress[idx] = newProgress;
                g_vk.statusPrevKinds[idx] = newKind;
                g_vk.statusBlend[idx] = 1.0f;
                g_vk.statusChangeAt[idx] = now;
                g_vk.statusInitialized[idx] = 1;
            } else {
                if (newKind != g_vk.statusKinds[idx]) {
                    g_vk.statusPrevKinds[idx] = g_vk.statusKinds[idx];
                    g_vk.statusChangeAt[idx] = now;
                    g_vk.statusBlend[idx] = 0.0f;
                    g_vk.statusKinds[idx] = newKind;
                }
                g_vk.statusProgress[idx] = newProgress;
                if (g_vk.statusBlend[idx] < 1.0f) {
                    const double elapsed = now - g_vk.statusChangeAt[idx];
                    g_vk.statusBlend[idx] = static_cast<float>(
                        std::clamp(elapsed / 0.45, 0.0, 1.0));
                }
            }
            if (downloaded && local >= 0 && local < static_cast<int>(g_playlist.size())) {
                const auto& localTrack = g_playlist[local];
                if (tr.render.coverImagePath.empty() && localTrack.hasRealCover &&
                    !localTrack.coverImagePath.empty()) {
                    tr.render.coverImagePath = localTrack.coverImagePath;
                    tr.render.hasRealCover = true;
                    pushRenderToPlaylist(idx);
                }
                if (!tr.accentFromCover && localTrack.hasRealCover &&
                    localTrack.accentColor != MetadataParser::fallbackAccent(local) &&
                    localTrack.accentColor != tr.render.accentColor) {
                    tr.render.accentColor = localTrack.accentColor;
                    tr.accentFromCover = true;
                    pushRenderToPlaylist(idx);
                }
            }
        }
    }

    // Badges for visible boxes only (bounded uploads per update).
    ++g_vkKeepGen;
    if (g_vkKeepGen == 0) {
        std::fill(g_vkKeepStamp.begin(), g_vkKeepStamp.end(), 0u);
        g_vkKeepGen = 1;
    }
    if (g_vkKeepStamp.size() < g_vk.tracks.size()) g_vkKeepStamp.resize(g_vk.tracks.size(), 0u);
    std::vector<int> badgeWanted = visibleTracks;
    if (selected >= 0) badgeWanted.push_back(selected);
    if (playing >= 0) badgeWanted.push_back(playing);
    std::sort(badgeWanted.begin(), badgeWanted.end());
    badgeWanted.erase(std::unique(badgeWanted.begin(), badgeWanted.end()), badgeWanted.end());
    for (int idx : badgeWanted) {
        if (idx >= 0 && idx < static_cast<int>(g_vkKeepStamp.size())) g_vkKeepStamp[idx] = g_vkKeepGen;
    }
    const bool badgesPending = g_vkBadgeWorker.update(badgeWanted, g_vk.tracks, g_vkBadgeRevision);
    for (int idx : badgeWanted) {
        if (idx < 0 || idx >= static_cast<int>(g_vk.tracks.size())) continue;
        if (g_vk.tracks[idx].render.badgeTex && idx < static_cast<int>(g_vk.playlist.size()) &&
            g_vk.playlist[idx].badgeTex != g_vk.tracks[idx].render.badgeTex) {
            g_vk.playlist[idx].badgeTex = g_vk.tracks[idx].render.badgeTex;
        }
    }
    trimVkBadgesInternal();

    // On-demand pagination at the left (oldest) edge only after scroll settles.
    if (!g_vk.startupCacheOnly && visibleCount > 0 && ShelfLogic::shouldAutoPaginateVk(
            g_activeShelf == ShelfKind::Vk, ShelfSystem::overviewOpen(),
            g_vk.loaded, g_vk.syncing, g_vk.pageInFlight, g_vk.initialInFlight, g_vk.hasMore,
            g_vk.autoBlocked, vkLocallyFiltered(), vkCooldownRemaining(steadyNow) <= 0.0,
            g_vk.tracks.size() >= static_cast<size_t>(std::max(0, g_vk.cachedCount)),
            first, fastScroll, steadyNow >= g_vk.nextPageAllowedAt)) {
        requestNextVkPage();
    }

    const bool pending = (g_vkCovers && g_vkCovers->hasPendingWork()) || badgesPending || g_coverWorker.hasPendingWork();
    if (outVisibleTexturesPending) *outVisibleTexturesPending = pending;
    return pending;
}

CoverTextureCache& vkCoverCache() {
    if (!g_vkCovers) ensureVkRuntimeStarted();
    return *g_vkCovers;
}
size_t vkCoverBytesInUse() { return g_vkCovers ? g_vkCovers->textureBytesInUse() : 0; }

bool applyFetchedVkCover(const std::wstring& keyWide, const std::wstring& cachePath,
                         bool forceRefresh, bool fileUpdated) {
    const std::string id = MetadataParser::wideToUtf8(keyWide);
    auto it = g_vk.idToIndex.find(id);
    if (it == g_vk.idToIndex.end()) return false;
    const int idx = it->second;
    if (idx < 0 || idx >= static_cast<int>(g_vk.tracks.size())) return true;
    if (cachePath.empty()) return true;
    auto& tr = g_vk.tracks[idx];
    if ((forceRefresh || fileUpdated) && g_vkCovers) g_vkCovers->invalidate(cachePath);
    if (!forceRefresh && !fileUpdated && tr.render.hasRealCover && !tr.render.coverImagePath.empty()) return true;
    tr.render.coverImagePath = cachePath;
    tr.render.hasRealCover = true;
    tr.coverFallbackRequested = false;
    tr.coverFallbackRetryAt = 0.0;
    tr.coverFallbackAttempts = 0;
    tr.coverAttempts = 0;
    tr.coverFailed = false;
    tr.coverFailedAt = 0.0;
    tr.coverNextRetryAt = 0.0;
    tr.coverResolveCheckedAt = -1.0;
    tr.accentFromCover = false;
    pushRenderToPlaylist(idx);
    return true;
}

void onVkCoverFallbackFailed(const std::wstring& keyWide) {
    const std::string id = MetadataParser::wideToUtf8(keyWide);
    auto it = g_vk.idToIndex.find(id);
    if (it == g_vk.idToIndex.end()) return;
    const int idx = it->second;
    if (idx < 0 || idx >= static_cast<int>(g_vk.tracks.size())) return;
    auto& tr = g_vk.tracks[idx];
    if (tr.render.hasRealCover && !tr.render.coverImagePath.empty()) return;
    tr.coverFallbackRequested = false;
    tr.coverFallbackAttempts++;
    const double delay = ShelfLogic::vkCoverBackoffSeconds(tr.coverFallbackAttempts, 10.0, 300.0);
    tr.coverFallbackRetryAt = steadyNowSec() + delay;
}

void syncVkCoverFromLocalTrack(int localIndex, const std::wstring& coverPath) {
    if (coverPath.empty()) return;
    const int vkIdx = vkIndexForLocalTrack(localIndex);
    if (vkIdx < 0 || vkIdx >= static_cast<int>(g_vk.tracks.size())) return;
    auto& tr = g_vk.tracks[vkIdx];
    const bool same = tr.render.coverImagePath == coverPath && tr.render.hasRealCover;
    if (g_vkCovers) g_vkCovers->invalidate(coverPath);
    if (same) return;
    tr.render.coverImagePath = coverPath;
    tr.render.hasRealCover = true;
    tr.coverFallbackRequested = false;
    tr.coverFallbackRetryAt = 0.0;
    tr.coverFallbackAttempts = 0;
    tr.coverAttempts = 0;
    tr.coverFailed = false;
    tr.coverFailedAt = 0.0;
    tr.coverNextRetryAt = 0.0;
    tr.coverResolveCheckedAt = -1.0;
    tr.accentFromCover = false;
    pushRenderToPlaylist(vkIdx);
}

static void invalidateVkBadgeForIndex(int vkIdx) {
    if (vkIdx < 0 || vkIdx >= static_cast<int>(g_vk.tracks.size())) return;
    auto& tr = g_vk.tracks[vkIdx];
    if (tr.render.badgeTex) {
        glDeleteTextures(1, &tr.render.badgeTex);
        tr.render.badgeTex = 0;
        g_vkBadgeRevision++;
    }
    if (vkIdx < static_cast<int>(g_vk.playlist.size())) g_vk.playlist[vkIdx].badgeTex = 0;
    if (vkIdx < static_cast<int>(g_vkBadgeTracked.size())) g_vkBadgeTracked[vkIdx] = 0;
}

static void refreshVkVisibleForMetadataChange() {
    const std::string query = g_activeShelf == ShelfKind::Vk ? std::string(g_searchQuery) : g_vk.savedQuery;
    rebuildVkVisible(query);
    g_vkPoolDirty = true;
    g_summaryDirty = true;
}

static fs::path vkMetaOverridesPath(int accountId) {
    return fs::path(StoragePaths::layout().dataRoot) / L"VK" / L"library" /
           (L"meta_overrides_" + std::to_wstring(accountId) + L".json");
}

static std::string vkJsonEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    static constexpr char hex[] = "0123456789abcdef";
    for (unsigned char ch : value) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20) {
                out += "\\u00";
                out.push_back(hex[(ch >> 4) & 0xF]);
                out.push_back(hex[ch & 0xF]);
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    return out;
}

static void appendUtf8Codepoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

static std::string vkJsonUnescape(const std::string& raw, size_t begin, size_t end) {
    std::string out;
    out.reserve(end - begin);
    for (size_t i = begin; i < end; ++i) {
        char ch = raw[i];
        if (ch != '\\' || i + 1 >= end) {
            out.push_back(ch);
            continue;
        }
        char esc = raw[++i];
        switch (esc) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
            if (i + 4 >= end) break;
            uint32_t cp = 0;
            bool valid = true;
            for (int k = 1; k <= 4; ++k) {
                const char h = raw[i + k];
                cp <<= 4;
                if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(h - 'a' + 10);
                else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(h - 'A' + 10);
                else { valid = false; break; }
            }
            i += 4;
            if (valid) appendUtf8Codepoint(out, cp);
            break;
        }
        default: out.push_back(esc); break;
        }
    }
    return out;
}

static bool vkJsonExtractString(const std::string& object, const std::string& key, std::string& out) {
    const std::string needle = "\"" + key + "\"";
    size_t search = 0;
    while ((search = object.find(needle, search)) != std::string::npos) {
        size_t pos = search + needle.size();
        while (pos < object.size() && std::isspace(static_cast<unsigned char>(object[pos]))) ++pos;
        if (pos >= object.size() || object[pos] != ':') {
            search += needle.size();
            continue;
        }
        ++pos;
        while (pos < object.size() && std::isspace(static_cast<unsigned char>(object[pos]))) ++pos;
        if (pos >= object.size() || object[pos] != '"') return false;
        const size_t begin = ++pos;
        bool escaped = false;
        for (; pos < object.size(); ++pos) {
            const char ch = object[pos];
            if (escaped) {
                escaped = false;
                continue;
            }
            if (ch == '\\') {
                escaped = true;
                continue;
            }
            if (ch == '"') {
                out = vkJsonUnescape(object, begin, pos);
                return true;
            }
        }
        return false;
    }
    return false;
}

static bool parseVkMetaOverridesJson(const std::string& text, int expectedAccount,
                                     VkMetaOverrideMap& out) {
    out.clear();
    const size_t accountPos = text.find("\"account_id\"");
    if (accountPos != std::string::npos) {
        size_t pos = text.find(':', accountPos);
        if (pos != std::string::npos) {
            ++pos;
            while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
            char* end = nullptr;
            const long parsed = std::strtol(text.c_str() + pos, &end, 10);
            if (end && end != text.c_str() + pos && expectedAccount > 0 &&
                parsed != expectedAccount) {
                return false;
            }
        }
    }
    size_t pos = text.find("\"overrides\"");
    if (pos == std::string::npos) return true;
    pos = text.find('[', pos);
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < text.size()) {
        while (pos < text.size() &&
               (std::isspace(static_cast<unsigned char>(text[pos])) || text[pos] == ',')) {
            ++pos;
        }
        if (pos >= text.size()) break;
        if (text[pos] == ']') break;
        if (text[pos] != '{') {
            ++pos;
            continue;
        }
        const size_t objStart = pos;
        bool inString = false;
        bool escaped = false;
        size_t objEnd = std::string::npos;
        for (size_t i = pos + 1; i < text.size(); ++i) {
            const char ch = text[i];
            if (inString) {
                if (escaped) escaped = false;
                else if (ch == '\\') escaped = true;
                else if (ch == '"') inString = false;
            } else if (ch == '"') {
                inString = true;
            } else if (ch == '}') {
                objEnd = i;
                break;
            }
        }
        if (objEnd == std::string::npos) return false;
        const std::string object = text.substr(objStart, objEnd - objStart + 1);
        std::string id;
        std::string title;
        std::string artist;
        if (vkJsonExtractString(object, "id", id) && !id.empty()) {
            vkJsonExtractString(object, "title", title);
            vkJsonExtractString(object, "artist", artist);
            if (!title.empty() || !artist.empty()) out[id] = {title, artist};
        }
        pos = objEnd + 1;
    }
    return true;
}

static std::string serializeVkMetaOverrides(int accountId, const VkMetaOverrideMap& overrides) {
    std::vector<std::pair<std::string, std::pair<std::string, std::string>>> ordered;
    ordered.reserve(overrides.size());
    for (const auto& entry : overrides) ordered.push_back(entry);
    std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
        return a.first < b.first;
    });
    std::string out = "{\n  \"version\": 1,\n  \"account_id\": ";
    out += std::to_string(accountId);
    out += ",\n  \"overrides\": [";
    for (size_t i = 0; i < ordered.size(); ++i) {
        out += i == 0 ? "\n    " : ",\n    ";
        out += "{\"id\":\"";
        out += vkJsonEscape(ordered[i].first);
        out += "\",\"title\":\"";
        out += vkJsonEscape(ordered[i].second.first);
        out += "\",\"artist\":\"";
        out += vkJsonEscape(ordered[i].second.second);
        out += "\"}";
    }
    if (!ordered.empty()) out += "\n  ";
    out += "]\n}\n";
    return out;
}

static bool readVkMetaOverridesFile(int accountId, VkMetaOverrideMap& out) {
    out.clear();
    if (accountId <= 0) return false;
    std::error_code ec;
    const fs::path path = vkMetaOverridesPath(accountId);
    if (!fs::exists(path, ec)) return !ec;
    if (!fs::is_regular_file(path, ec) || ec) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.empty()) return false;
    return parseVkMetaOverridesJson(text, accountId, out);
}

static bool writeVkMetaOverridesFile(int accountId, const VkMetaOverrideMap& overrides) {
    if (accountId <= 0) return false;
    return writeTextFileAtomic(vkMetaOverridesPath(accountId),
                               serializeVkMetaOverrides(accountId, overrides));
}

static int currentVkMetaAccountId() {
    return g_vk.accountId > 0 ? g_vk.accountId
                              : YandexMusicManager::instance().getVkAccountId();
}

static bool applyVkMetaOverridesToTracks() {
    if (g_vk.tracks.empty()) return false;
    bool changed = false;
    int appliedCount = 0;
    for (int i = 0; i < static_cast<int>(g_vk.tracks.size()); ++i) {
        auto& tr = g_vk.tracks[i];
        const auto it = g_vkMetaOverrides.find(tr.id);
        if (it == g_vkMetaOverrides.end()) continue;
        const std::string& nextTitle = it->second.first.empty() ? tr.title : it->second.first;
        const std::string& nextArtist = it->second.second.empty() ? tr.artist : it->second.second;
        if (nextTitle == tr.title && nextArtist == tr.artist) continue;
        tr.title = nextTitle;
        tr.artist = nextArtist;
        tr.render.title = nextTitle;
        tr.render.artist = nextArtist;
        tr.render.searchKeyLower = MetadataParser::toLowerWide(
            MetadataParser::utf8ToWide(nextTitle + " " + nextArtist + " " + tr.album));
        invalidateVkBadgeForIndex(i);
        pushRenderToPlaylist(i);
        changed = true;
        ++appliedCount;
    }
    if (changed) refreshVkVisibleForMetadataChange();
    if (appliedCount > 0) {
        std::string firstTitle;
        for (const auto& tr : g_vk.tracks) {
            if (g_vkMetaOverrides.find(tr.id) != g_vkMetaOverrides.end()) {
                firstTitle = tr.title;
                break;
            }
        }
        char diag[320]{};
        std::snprintf(diag, sizeof(diag), "vk_overrides applied=%d account=%d total=%zu title0=%s",
                      appliedCount, g_vkMetaOverridesAccount, g_vkMetaOverrides.size(),
                      firstTitle.c_str());
        vkDiag(diag);
    }
    return changed;
}

static void ensureVkMetaOverridesLoadedSync(int accountId) {
    if (accountId <= 0) return;
    if (g_vkMetaOverridesAccount == accountId && g_vkMetaOverridesLoaded) return;
    ++g_vkMetaOverridesLoadGeneration;
    g_vkMetaOverridesAccount = accountId;
    g_vkMetaOverridesLoading = false;
    g_vkMetaOverridesAttempted = true;
    VkMetaOverrideMap loaded;
    if (readVkMetaOverridesFile(accountId, loaded)) {
        g_vkMetaOverrides = std::move(loaded);
        g_vkMetaOverridesLoaded = true;
    } else {
        g_vkMetaOverrides.clear();
        g_vkMetaOverridesLoaded = false;
    }
}

static void scheduleVkMetaOverridesSave(int accountId) {
    if (accountId <= 0) return;
    const VkMetaOverrideMap snapshot = g_vkMetaOverrides;
    uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lock(g_vkMetaSaveMutex);
        seq = ++g_vkMetaSaveSeq;
    }
    runTrackedAsync([accountId, seq, snapshot]() {
        std::lock_guard<std::mutex> lock(g_vkMetaSaveMutex);
        const auto done = g_vkMetaSavedSeq.find(accountId);
        if (done != g_vkMetaSavedSeq.end() && seq <= done->second) return;
        if (writeVkMetaOverridesFile(accountId, snapshot)) {
            g_vkMetaSavedSeq[accountId] = seq;
        } else {
            std::fprintf(stderr, "JewelFlow: failed to save VK metadata overrides\n");
        }
    });
}

void requestVkMetaOverridesLoad(int accountId) {
    if (accountId <= 0) return;
    if (g_vkMetaOverridesAccount == accountId &&
        (g_vkMetaOverridesAttempted || g_vkMetaOverridesLoading || g_vkMetaOverridesLoaded)) {
        return;
    }
    if (g_vkMetaOverridesAccount != accountId) g_vkMetaOverrides.clear();
    g_vkMetaOverridesAccount = accountId;
    g_vkMetaOverridesLoaded = false;
    g_vkMetaOverridesLoading = true;
    g_vkMetaOverridesAttempted = true;
    const uint64_t gen = ++g_vkMetaOverridesLoadGeneration;
    runTrackedAsync([accountId, gen]() {
        VkMetaOverrideLoadResult result;
        result.accountId = accountId;
        result.generation = gen;
        result.ok = readVkMetaOverridesFile(accountId, result.overrides);
        std::lock_guard<std::mutex> lock(g_vkMetaEventMutex);
        g_vkMetaLoadResults.push_back(std::move(result));
    });
}

void processVkMetaOverrideEvents() {
    std::vector<VkMetaOverrideLoadResult> results;
    {
        std::lock_guard<std::mutex> lock(g_vkMetaEventMutex);
        results.swap(g_vkMetaLoadResults);
    }
    for (auto& result : results) {
        if (result.generation != g_vkMetaOverridesLoadGeneration ||
            result.accountId != g_vkMetaOverridesAccount) {
            continue;
        }
        g_vkMetaOverridesLoading = false;
        if (!result.ok) {
            g_vkMetaOverridesLoaded = false;
            char diag[160]{};
            std::snprintf(diag, sizeof(diag), "vk_overrides load_failed account=%d", result.accountId);
            vkDiag(diag);
            continue;
        }
        g_vkMetaOverrides = std::move(result.overrides);
        g_vkMetaOverridesLoaded = true;
        {
            char diag[160]{};
            std::snprintf(diag, sizeof(diag), "vk_overrides loaded account=%d count=%zu",
                          result.accountId, g_vkMetaOverrides.size());
            vkDiag(diag);
        }
        applyVkMetaOverridesToTracks();
    }
}

bool updateVkTrackMetadataById(const std::string& id, int expectedAccount,
                               const std::string& title, const std::string& artist) {
    if (id.empty() || title.empty() || artist.empty()) return false;
    const int currentAccount = currentVkMetaAccountId();
    if (expectedAccount > 0 && currentAccount > 0 && expectedAccount != currentAccount) return false;
    const int account = currentAccount > 0 ? currentAccount : expectedAccount;
    if (account > 0) {
        if (g_vkMetaOverridesAccount != account || !g_vkMetaOverridesLoaded) {
            ensureVkMetaOverridesLoadedSync(account);
            applyVkMetaOverridesToTracks();
        }
    }
    const int vkIdx = vkIndexForId(id);
    if (vkIdx < 0 || vkIdx >= static_cast<int>(g_vk.tracks.size())) return false;
    auto& tr = g_vk.tracks[vkIdx];
    if (tr.id != id) return false;
    if (title == tr.title && artist == tr.artist) return true;
    tr.title = title;
    tr.artist = artist;
    tr.render.title = title;
    tr.render.artist = artist;
    tr.render.searchKeyLower = MetadataParser::toLowerWide(
        MetadataParser::utf8ToWide(title + " " + artist + " " + tr.album));
    g_vkMetaOverrides[tr.id] = {title, artist};
    if (account > 0) scheduleVkMetaOverridesSave(account);
    invalidateVkBadgeForIndex(vkIdx);
    pushRenderToPlaylist(vkIdx);
    refreshVkVisibleForMetadataChange();
    {
        char diag[512]{};
        std::snprintf(diag, sizeof(diag),
            "vk_override_applied id=%s account=%d title=%s artist=%s",
            id.c_str(), account, title.c_str(), artist.c_str());
        vkDiag(diag);
    }
    // If the track finished downloading while its cloud editor was open,
    // reflect the edit in the matching local item as well.
    const auto localIt = g_yandexTrackIndices.find(id);
    if (localIt != g_yandexTrackIndices.end()) {
        const int localIdx = localIt->second;
        if (localIdx >= 0 && localIdx < static_cast<int>(g_playlist.size())) {
            auto& local = g_playlist[localIdx];
            local.title = title;
            local.artist = artist;
            local.searchKeyLower = MetadataParser::toLowerWide(
                MetadataParser::utf8ToWide(title + " " + artist + " " + local.album));
            g_searchDirty = true;
        }
    }
    return true;
}

void updateVkTrackMetadata(int vkIndex, const std::string& title, const std::string& artist) {
    if (vkIndex < 0 || vkIndex >= static_cast<int>(g_vk.tracks.size())) return;
    updateVkTrackMetadataById(g_vk.tracks[vkIndex].id, currentVkMetaAccountId(), title, artist);
}

void syncVkMetadataFromLocalTrack(int localIndex) {
    if (localIndex < 0 || localIndex >= static_cast<int>(g_playlist.size())) return;
    const int vkIdx = vkIndexForLocalTrack(localIndex);
    if (vkIdx < 0 || vkIdx >= static_cast<int>(g_vk.tracks.size())) return;
    const auto& local = g_playlist[localIndex];
    auto& tr = g_vk.tracks[vkIdx];
    bool changed = false;
    if (tr.title != local.title) { tr.title = local.title; changed = true; }
    if (tr.artist != local.artist) { tr.artist = local.artist; changed = true; }
    if (tr.album != local.album) { tr.album = local.album; changed = true; }
    if (tr.render.title != local.title) { tr.render.title = local.title; changed = true; }
    if (tr.render.artist != local.artist) { tr.render.artist = local.artist; changed = true; }
    if (tr.render.album != local.album) { tr.render.album = local.album; changed = true; }
    const std::wstring key = MetadataParser::toLowerWide(
        MetadataParser::utf8ToWide(local.title + " " + local.artist + " " + local.album));
    if (tr.render.searchKeyLower != key) { tr.render.searchKeyLower = key; changed = true; }
    if (!changed) return;
    const int account = currentVkMetaAccountId();
    if (account > 0) {
        if (g_vkMetaOverridesAccount != account || !g_vkMetaOverridesLoaded) {
            ensureVkMetaOverridesLoadedSync(account);
        }
    }
    g_vkMetaOverrides[tr.id] = {local.title, local.artist};
    if (account > 0) scheduleVkMetaOverridesSave(account);
    invalidateVkBadgeForIndex(vkIdx);
    pushRenderToPlaylist(vkIdx);
    refreshVkVisibleForMetadataChange();
}

bool lookupVkMetadataOverride(const std::string& id, std::string& title, std::string& artist) {
    const int current = currentVkMetaAccountId();
    if (current > 0 && g_vkMetaOverridesAccount > 0 && current != g_vkMetaOverridesAccount) {
        return false;
    }
    auto it = g_vkMetaOverrides.find(id);
    if (it == g_vkMetaOverrides.end()) return false;
    title = it->second.first;
    artist = it->second.second;
    return !title.empty() || !artist.empty();
}

std::wstring vkLocalCoverPath(int vkIndex) {
    if (vkIndex < 0 || vkIndex >= static_cast<int>(g_vk.tracks.size())) return {};
    const auto& tr = g_vk.tracks[vkIndex];
    if (!tr.render.coverImagePath.empty()) return tr.render.coverImagePath;
    std::wstring cached = cachedVkCoverFile(tr.id);
    if (!cached.empty()) return cached;
    if (!tr.render.title.empty()) {
        std::error_code ec;
        const fs::path online = CoverFetcher::getCachedCoverPath(tr.render.artist, tr.render.title);
        if (!online.empty() && fs::is_regular_file(online, ec) &&
            fs::file_size(online, ec) > 100) {
            return online.wstring();
        }
    }
    return {};
}
uint64_t vkBadgeRevision() { return g_vkBadgeRevision; }
void trimVkBadges() { trimVkBadgesInternal(); }

PlaybackQueueSource queueSource() { return g_queueSource; }
void setQueueSource(PlaybackQueueSource source) {
    if (g_queueSource != source) {
        g_queueSource = source;
        g_vkPoolDirty = true;
        bumpNavigationOrderVersion();
    }
}
bool vkQueue() { return g_queueSource == PlaybackQueueSource::Vk; }

const std::vector<int>& vkDownloadedLocalPool() {
    rebuildVkPoolIfNeeded();
    return g_vkDownloadedPool;
}

uint64_t vkOrderVersion() { return g_vk.orderVersion; }
void invalidateVkDownloadedPool() {
    g_vkPoolDirty = true;
    g_summaryDirty = true;
    bumpNavigationOrderVersion();
}

void bumpNavigationOrderVersion() {
    g_navigationOrderVersion.fetch_add(1);
    ++g_vkNavOrderBumpCount;
}
uint64_t navigationOrderVersion() { return g_navigationOrderVersion.load(); }

int vkCurrentPlayingIndex() {
    int localIdx = -1;
    if (!g_pendingPlayback.path.empty()) {
        auto it = g_trackPaths.find(g_pendingPlayback.path);
        if (it != g_trackPaths.end() && it->second >= 0) localIdx = it->second;
    }
    if (localIdx < 0) localIdx = g_activePlayingTrack;
    return vkIndexForLocalTrack(localIdx);
}

int vkManualNextIndex(int currentVkIndex, bool forward, bool shuffle) {
    const int count = static_cast<int>(g_vk.tracks.size());
    if (count == 0) return -1;
    if (shuffle) {
        std::vector<int> all(count);
        for (int i = 0; i < count; ++i) all[i] = i;
        static std::mt19937 rng{std::random_device{}()};
        const int pick = ShelfLogic::pickShuffleIndex(all, currentVkIndex, rng);
        return pick >= 0 ? pick : currentVkIndex;
    }
    // На полке старые слева, новые справа: вперёд = вправо = к новым.
    return ShelfLogic::shelfManualNextIndex(currentVkIndex, count, forward, true);
}

int vkAutoNextIndex(int currentVkIndex, bool shuffle, bool allowWrap, bool downloadedOnly) {
    const int count = static_cast<int>(g_vk.tracks.size());
    if (count == 0) return -1;
    auto isCandidate = [&](int idx) {
        if (!downloadedOnly) return true;
        return vkTrackDownloaded(g_vk.tracks[idx].id, nullptr, steadyNowSec());
    };
    if (shuffle) {
        std::vector<int> candidates = ShelfLogic::displayOrderFromApi(count);
        std::erase_if(candidates, [&](int i) { return !isCandidate(i); });
        if (candidates.empty()) return -1;
        if (candidates.size() == 1) {
            if (candidates[0] == currentVkIndex && !allowWrap) return -1;
            return candidates[0];
        }
        if (!allowWrap && !downloadedOnly) {
            // Repeat one/none: shuffle with no wrap still picks among remaining
            // unplayed candidate behavior is approximated by excluding current.
        }
        static std::mt19937 rng{std::random_device{}()};
        return ShelfLogic::pickShuffleIndex(candidates, currentVkIndex, rng);
    }
    const int currentSlot = ShelfLogic::displaySlotForApiIndex(currentVkIndex, count);
    if (currentSlot < 0) {
        for (int slot = 0; slot < count; ++slot) {
            const int pos = ShelfLogic::apiIndexForDisplaySlot(slot, count);
            if (isCandidate(pos)) return pos;
        }
        return -1;
    }
    for (int step = 1; step <= count; ++step) {
        int slot = currentSlot + step;
        if (slot >= count) {
            if (!allowWrap) break;
            slot %= count;
        }
        if (slot == currentSlot && step < count) continue;
        const int pos = ShelfLogic::apiIndexForDisplaySlot(slot, count);
        if (isCandidate(pos)) return pos;
    }
    return -1;
}

int vkFirstIndex(bool downloadedOnly) {
    const int count = static_cast<int>(g_vk.tracks.size());
    const double now = steadyNowSec();
    for (int slot = 0; slot < count; ++slot) {
        const int i = ShelfLogic::apiIndexForDisplaySlot(slot, count);
        if (!downloadedOnly || vkTrackDownloaded(g_vk.tracks[i].id, nullptr, now)) return i;
    }
    return -1;
}

std::string activeUserPlayDownload() {
    std::string found;
    uint64_t best = 0;
    const uint64_t current = currentInteractionSeq();
    for (const auto& [id, intent] : g_intents) {
        if (!intent.userSelected || !intent.playAfter || intent.cancelled) continue;
        if (!ShelfLogic::isCurrentInteraction(intent.seq, current)) continue;
        if (best == 0 || intent.seq > best) { best = intent.seq; found = id; }
    }
    return found;
}

std::vector<std::string> activeAutoPrefetchDownloads() {
    std::vector<std::string> result;
    for (const auto& [id, intent] : g_intents) {
        if (intent.autoPrefetch && !intent.playAfter && !intent.cancelled) result.push_back(id);
    }
    return result;
}

void cancelAllAutoPrefetchIntents() {
    for (auto& [id, intent] : g_intents) {
        if (intent.autoPrefetch && !intent.playAfter) intent.cancelled = true;
    }
}

uint64_t nextInteractionSeq() { return g_interactionSeq.fetch_add(1) + 1; }
uint64_t currentInteractionSeq() { return g_interactionSeq.load(); }
uint64_t nextPrefetchSeq() {
    return (uint64_t{1} << 63) | (g_prefetchSeq.fetch_add(1) + 1);
}

void beginVkDownloadIntent(const std::string& trackId, int vkIndex, bool playAfter,
                           bool userSelected, bool autoPrefetch, uint64_t seq) {
    if (trackId.empty()) return;
    VkDownloadIntent intent;
    intent.trackId = trackId;
    intent.vkIndex = vkIndex;
    intent.playAfter = playAfter;
    intent.userSelected = userSelected;
    intent.autoPrefetch = autoPrefetch;
    intent.seq = seq;
    g_intents[trackId] = intent;
    g_failedDownloads.erase(trackId);
}

void clearVkDownloadIntent(const std::string& trackId) {
    g_intents.erase(trackId);
    g_vkPoolDirty = true;
}

void cancelVkDownloadIntent(const std::string& trackId) {
    auto it = g_intents.find(trackId);
    if (it != g_intents.end()) it->second.cancelled = true;
}

ShelfSystem::VkDownloadIntent findVkDownloadIntent(const std::string& trackId) {
    auto it = g_intents.find(trackId);
    return it == g_intents.end() ? VkDownloadIntent{} : it->second;
}

bool shouldAutoplayDownload(const std::string& trackId, bool hasOrigin, bool& outVkQueue,
                            uint64_t requestSeq) {
    outVkQueue = false;
    const uint64_t current = currentInteractionSeq();
    auto it = g_intents.find(trackId);
    if (it != g_intents.end()) {
        const auto intent = it->second;
        g_intents.erase(it);
        if (intent.cancelled) return false;
        g_vkPoolDirty = true;
        g_summaryDirty = true;
        if (intent.autoPrefetch && !intent.playAfter) return false;
        if (intent.playAfter && !ShelfLogic::isCurrentInteraction(intent.seq, current)) return false;
        outVkQueue = intent.playAfter &&
            (intent.userSelected || g_queueSource == PlaybackQueueSource::Vk);
        return intent.playAfter;
    }
    if (requestSeq != 0 && requestSeq != current) return false;
    const bool isVkTrack = trackId.rfind("vk_", 0) == 0;
    if (isVkTrack) return hasOrigin;
    return true; // preserve existing global-search download autoplay for Yandex/SoundCloud
}

bool onDownloadOutcome(const std::string& trackId, bool success, bool cancelled) {
    bool suppressNotice = false;
    bool cancelledOutcome = cancelled;
    auto it = g_intents.find(trackId);
    if (it != g_intents.end()) {
        const bool wasCancelled = it->second.cancelled || cancelled;
        if (!success && wasCancelled) {
            cancelledOutcome = true;
            suppressNotice = true;
            g_suppressedErrorIds.insert(trackId);
        }
        g_intents.erase(it);
    } else if (!success && cancelled) {
        suppressNotice = true;
        g_suppressedErrorIds.insert(trackId);
    }
    if (!success && !cancelledOutcome) g_failedDownloads.insert(trackId);
    else if (success) g_failedDownloads.erase(trackId);
    g_vkPoolDirty = true;
    g_summaryDirty = true;
    return suppressNotice;
}

bool wasDownloadFailed(const std::string& trackId) {
    return g_failedDownloads.contains(trackId);
}
void clearDownloadFailed(const std::string& trackId) { g_failedDownloads.erase(trackId); }
bool wasDownloadErrorSuppressed(const std::string& trackId) {
    return g_suppressedErrorIds.contains(trackId);
}
void noteDownloadErrorShown(const std::string& trackId) { g_suppressedErrorIds.erase(trackId); }

bool isFirstDownloadHintDismissed() { return g_dontShowFirstDownloadHint; }

void showFirstDownloadModalForPending() {}

ShelfDiagnostics diagnostics() {
    ShelfDiagnostics d = g_diag;
    d.coverRequests = g_coverRequestsAtomic.load();
    d.coverCancelled = g_coverCancelledAtomic.load();
    d.maxConcurrentCoverJobs = g_maxCoverConcurrentAtomic.load();
    return d;
}

void resetDiagnostics() {
    g_diag = {};
    g_coverRequestsAtomic.store(0);
    g_coverCancelledAtomic.store(0);
    g_maxCoverConcurrentAtomic.store(0);
}

void noteAudioDownloadRequest() {
    g_diag.audioDownloadRequests++;
}

} // namespace ShelfSystem
