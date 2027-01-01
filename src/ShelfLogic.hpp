#pragma once

#include <algorithm>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace ShelfLogic {

inline std::vector<int> filterIndices(const std::vector<std::string>& searchKeys,
                                      std::string_view queryLower) {
    std::vector<int> out;
    out.reserve(searchKeys.size());
    if (queryLower.empty()) {
        for (int i = 0; i < static_cast<int>(searchKeys.size()); ++i) out.push_back(i);
        return out;
    }
    std::string q(queryLower);
    for (char& ch : q) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    for (int i = 0; i < static_cast<int>(searchKeys.size()); ++i) {
        std::string key = searchKeys[i];
        for (char& ch : key) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (key.find(q) != std::string::npos) out.push_back(i);
    }
    return out;
}

inline int linearNext(int current, int count, bool allowWrap, int direction) {
    if (count <= 0) return -1;
    if (current < 0 || current >= count) return direction >= 0 ? 0 : count - 1;
    int next = current + (direction >= 0 ? 1 : -1);
    if (next >= count) return allowWrap ? 0 : -1;
    if (next < 0) return allowWrap ? count - 1 : -1;
    return next;
}

inline int nextInOrderedPool(int currentLocal, const std::vector<int>& pool, bool allowWrap, int direction) {
    if (pool.empty()) return -1;
    auto it = std::find(pool.begin(), pool.end(), currentLocal);
    if (it == pool.end()) return direction >= 0 ? pool.front() : pool.back();
    if (direction >= 0) {
        auto next = std::next(it);
        if (next != pool.end()) return *next;
        return allowWrap ? pool.front() : -1;
    }
    if (it != pool.begin()) return *std::prev(it);
    return allowWrap ? pool.back() : -1;
}

// VK API/кэш хранят новые треки первыми (index 0), а полка показывает
// старые слева и новые справа: display slot 0 = самый старый (API count-1).
inline std::vector<int> displayOrderFromApi(int count) {
    std::vector<int> out;
    if (count <= 0) return out;
    out.reserve(static_cast<size_t>(count));
    for (int i = count - 1; i >= 0; --i) out.push_back(i);
    return out;
}

inline int displaySlotForApiIndex(int apiIndex, int count) {
    if (count <= 0 || apiIndex < 0 || apiIndex >= count) return -1;
    return count - 1 - apiIndex;
}

inline int apiIndexForDisplaySlot(int slot, int count) {
    if (count <= 0 || slot < 0 || slot >= count) return -1;
    return count - 1 - slot;
}

inline int shelfManualNextIndex(int currentApi, int count, bool forward, bool allowWrap) {
    if (count <= 0) return -1;
    if (currentApi < 0 || currentApi >= count) {
        return forward ? count - 1 : 0;
    }
    const int slot = count - 1 - currentApi;
    const int nextSlot = linearNext(slot, count, allowWrap, forward ? 1 : -1);
    return nextSlot < 0 ? -1 : count - 1 - nextSlot;
}

inline bool isCurrentInteraction(uint64_t seq, uint64_t current) {
    return seq != 0 && seq == current;
}

inline float anchorScrollWithResidual(int newSlot, float residual, float spacing, float maxScroll) {
    const float value = static_cast<float>(newSlot) * spacing + residual;
    return std::clamp(value, 0.0f, maxScroll);
}

inline bool preloadOrderStale(uint64_t storedVersion, uint64_t currentVersion, bool loopTrack) {
    return !loopTrack && storedVersion != currentVersion;
}

inline bool vkCoverResolveDue(double checkedAt, double now, double ttlSeconds = 20.0) {
    if (checkedAt < 0.0 || now < checkedAt) return true;
    return now - checkedAt >= ttlSeconds;
}

inline double vkCoverBackoffSeconds(int attempts, double baseSeconds, double capSeconds) {
    const int exponent = std::clamp(attempts - 1, 0, 5);
    const double value = baseSeconds * static_cast<double>(1 << exponent);
    return std::min(capSeconds, value);
}

// Startup automatic VK check is one-shot, but must wait for both the local
// bridge and its auth state to be published. This keeps "not known yet" and
// "auth operation in progress" separate from "confirmed no auth".
enum class StartupAutoSyncDecision {
    AlreadyHandled,
    WaitBridge,
    WaitAuthState,
    WaitAuthBusy,
    WaitDelay,
    WaitOwnerBusy,
    SkipNoAuth,
    SkipBlocked,
    SkipCooldown,
    SkipAlreadyBusy,
    Start
};

inline StartupAutoSyncDecision decideStartupAutoSync(
    bool armed, bool attempted, double now, double notBefore,
    bool bridgeRunning, bool authStateKnown, bool authBusy, bool authConfirmed,
    bool sessionExpired, bool authBlocked, bool stopped, bool autoBlocked,
    bool cooldownActive, bool syncBusy, bool initialOrPageBusy) {
    if (!armed || attempted) return StartupAutoSyncDecision::AlreadyHandled;
    if (!bridgeRunning) return StartupAutoSyncDecision::WaitBridge;
    if (!authStateKnown) return StartupAutoSyncDecision::WaitAuthState;
    if (authBusy) return StartupAutoSyncDecision::WaitAuthBusy;
    if (now < notBefore) return StartupAutoSyncDecision::WaitDelay;
    if (sessionExpired || authBlocked || stopped || autoBlocked) {
        return StartupAutoSyncDecision::SkipBlocked;
    }
    if (!authConfirmed) return StartupAutoSyncDecision::SkipNoAuth;
    if (cooldownActive) return StartupAutoSyncDecision::SkipCooldown;
    if (syncBusy) return StartupAutoSyncDecision::SkipAlreadyBusy;
    if (initialOrPageBusy) return StartupAutoSyncDecision::WaitOwnerBusy;
    return StartupAutoSyncDecision::Start;
}

inline bool canAttemptVkCachePreview(bool loaded, bool initialRequested,
                                     bool initialInFlight, bool pageInFlight,
                                     bool alreadyAttempted) {
    return !loaded && !initialRequested && !initialInFlight &&
           !pageInFlight && !alreadyAttempted;
}

inline bool shouldAutoPaginateVk(bool vkActive, bool overviewOpen, bool loaded, bool syncing,
                                 bool pageInFlight, bool initialInFlight, bool hasMore,
                                 bool autoBlocked, bool locallyFiltered, bool cooldownOk,
                                 bool cacheFilled, int firstVisibleSlot, bool fastScroll,
                                 bool timeOk) {
    return vkActive && !overviewOpen && loaded && !syncing && !pageInFlight &&
           !initialInFlight && hasMore && !autoBlocked && !locallyFiltered &&
           cooldownOk && cacheFilled && firstVisibleSlot <= 5 && !fastScroll && timeOk;
}

inline int pickShuffleIndex(const std::vector<int>& candidates, int current, std::mt19937& rng) {
    if (candidates.empty()) return -1;
    std::vector<int> pool;
    pool.reserve(candidates.size());
    for (int idx : candidates) {
        if (idx != current) pool.push_back(idx);
    }
    if (pool.empty()) pool = candidates;
    std::uniform_int_distribution<size_t> dist(0, pool.size() - 1);
    return pool[dist(rng)];
}

} // namespace ShelfLogic
