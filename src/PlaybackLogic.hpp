#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <random>
#include <string>
#include <unordered_set>
#include <vector>

namespace PlaybackLogic {

// Единая длительность автоматического кроссфейда (мс).
inline constexpr float kCrossfadeMs = 700.0f;
inline constexpr float kPreloadLeadSec = 10.0f;

struct CrossfadeTiming {
    static constexpr float kFadeMs = kCrossfadeMs;

    static float fadeSeconds() { return kFadeMs / 1000.0f; }

    static bool shouldStartPreload(float remainingSec) {
        return remainingSec > 0.05f && remainingSec <= kPreloadLeadSec;
    }

    static bool shouldStartCrossfade(float remainingSec, bool preloaded, bool enabled,
                                     bool playing, bool loaded, bool hasPending) {
        return enabled && playing && loaded && preloaded && !hasPending &&
               remainingSec > 0.05f && remainingSec <= fadeSeconds();
    }

    static bool reachedEnd(float remainingSec, bool ended, float durationSec) {
        return ended || (durationSec > 1.0f && remainingSec <= 0.05f);
    }
};

struct PreloadRules {
    static bool canStart(bool enabled, bool playing, bool loaded, bool hasPending,
                         bool ended, float remainingSec) {
        return enabled && playing && loaded && !hasPending && !ended &&
               CrossfadeTiming::shouldStartPreload(remainingSec);
    }

    static bool shouldCancel(bool crossfadeEnabled, bool hasPending,
                             bool loopMatches, bool shuffleMatches) {
        return !crossfadeEnabled || hasPending || !loopMatches || !shuffleMatches;
    }

    static bool canCommit(bool enabled, bool playing, bool loaded, bool hasPending,
                          bool preloadedReady, float remainingSec) {
        return CrossfadeTiming::shouldStartCrossfade(
            remainingSec, preloadedReady, enabled, playing, loaded, hasPending);
    }
};

// Равномерный выбор слота рулетки среди всех доступных треков, кроме текущего.
// Если текущий трек отсутствует в списке (currentSlot < 0 или вне диапазона),
// выбор идёт равномерно по всем count слотам.
inline int selectRouletteTargetSlot(int count, int currentSlot, std::mt19937& rng) {
    if (count <= 0) return -1;
    const bool excludeCurrent = currentSlot >= 0 && currentSlot < count;
    const int candidates = count - (excludeCurrent ? 1 : 0);
    if (candidates <= 0) return 0;
    std::uniform_int_distribution<int> dist(0, candidates - 1);
    int pick = dist(rng);
    if (excludeCurrent && pick >= currentSlot) ++pick;
    return pick;
}

inline int findVisibleSlot(const std::vector<int>& visibleIndices, int trackIndex) {
    for (size_t i = 0; i < visibleIndices.size(); ++i) {
        if (visibleIndices[i] == trackIndex) return static_cast<int>(i);
    }
    return -1;
}

// Полноценная перемешанная очередь (shuffle bag) с историей реально
// прослушанных композиций. Идентификаторы — устойчивые пути треков.
class ShuffleNavigator {
public:
    void reset() {
        shuffleEnabled_ = false;
        bag_.clear();
        history_.clear();
        historyPos_ = -1;
        pool_.clear();
        poolLookup_.clear();
        currentRemovedId_.clear();
        poolInitialized_ = false;
        pendingId_.clear();
        pendingHistoryTarget_ = -1;
        pendingFromBag_ = false;
        pendingFromHistory_ = false;
    }

    bool isShuffleEnabled() const { return shuffleEnabled_; }

    void setShuffleEnabled(bool enabled, const std::vector<std::wstring>& pool,
                           const std::wstring& currentId, std::mt19937& rng) {
        if (!enabled) {
            if (shuffleEnabled_) {
                bag_.clear();
                pool_.clear();
                poolLookup_.clear();
                currentRemovedId_.clear();
                poolInitialized_ = false;
                clearPending();
            }
            shuffleEnabled_ = false;
            return;
        }

        if (!shuffleEnabled_) {
            shuffleEnabled_ = true;
            pool_ = pool;
            rebuildPoolLookup();
            currentRemovedId_.clear();
            poolInitialized_ = true;
            clearPending();
            buildBag(pool, currentId, rng);
            return;
        }

        syncPool(pool, currentId, rng);
    }

    void syncPool(const std::vector<std::wstring>& pool, const std::wstring& currentId,
                  std::mt19937& rng) {
        if (!shuffleEnabled_) return;

        if (!poolInitialized_) {
            pool_ = pool;
            rebuildPoolLookup();
            currentRemovedId_.clear();
            poolInitialized_ = true;
            buildBag(pool, currentId, rng);
            return;
        }

        if (!samePoolSet(pool_, pool)) {
            // Search/filter/library mutations start a fresh bag for the new pool.
            pool_ = pool;
            rebuildPoolLookup();
            currentRemovedId_.clear();
            buildBag(pool, currentId, rng);
            return;
        }

        // Текущая композиция не должна оставаться в оставшейся части цикла.
        if (!currentId.empty()) {
            if (currentId != currentRemovedId_) {
                bag_.erase(std::remove(bag_.begin(), bag_.end(), currentId), bag_.end());
                currentRemovedId_ = currentId;
            }
        } else {
            currentRemovedId_.clear();
            if (bag_.empty() && !pool.empty()) {
                buildBag(pool, {}, rng);
            }
        }
    }

    // Удаление треков из библиотеки (индексы могли измениться, но пути устойчивы).
    void onLibraryChanged(const std::vector<std::wstring>& fullPool) {
        const std::unordered_set<std::wstring> valid(fullPool.begin(), fullPool.end());
        std::erase_if(bag_, [&](const std::wstring& id) { return valid.find(id) == valid.end(); });

        if (!history_.empty()) {
            int newPos = historyPos_;
            std::vector<std::wstring> filtered;
            filtered.reserve(history_.size());
            for (int i = 0; i < static_cast<int>(history_.size()); ++i) {
                if (valid.find(history_[i]) == valid.end()) {
                    if (i < historyPos_) --newPos;
                    continue;
                }
                filtered.push_back(history_[i]);
            }
            history_ = std::move(filtered);
            if (history_.empty()) {
                historyPos_ = -1;
            } else {
                historyPos_ = std::clamp(newPos, 0, static_cast<int>(history_.size()) - 1);
            }
        }
        if (!pendingId_.empty() && valid.find(pendingId_) == valid.end()) {
            clearPending();
        }
        if (!pendingId_.empty() && pendingHistoryTarget_ >= 0 &&
            pendingHistoryTarget_ >= static_cast<int>(history_.size())) {
            clearPending();
        }
    }

    // Не потребляет элемент очереди; используется для фоновой предзагрузки.
    std::wstring peekNext(const std::vector<std::wstring>& pool, const std::wstring& currentId,
                          bool allowWrap, std::mt19937& rng) {
        if (!shuffleEnabled_) return {};
        if (pool.empty()) return {};
        syncPool(pool, currentId, rng);

        const int forward = findHistoryForward(pool, effectiveForwardPos());
        if (forward >= 0) return history_[forward];

        if (bag_.empty()) {
            if (!allowWrap) return {};
            refillBag(pool, currentId, rng);
        }
        if (bag_.empty()) return {};
        return bag_.back();
    }

    // Потребляет следующий элемент очереди (история вперёд или bag).
    std::wstring takeNext(const std::vector<std::wstring>& pool, const std::wstring& currentId,
                          bool allowWrap, std::mt19937& rng) {
        if (!shuffleEnabled_) return {};
        if (pool.empty()) return {};
        syncPool(pool, currentId, rng);

        const int forward = findHistoryForward(pool, effectiveForwardPos());
        if (forward >= 0) {
            const std::wstring& id = history_[forward];
            setPending(id, forward, false, true);
            bag_.erase(std::remove(bag_.begin(), bag_.end(), id), bag_.end());
            return id;
        }

        if (bag_.empty()) {
            if (!allowWrap) return {};
            refillBag(pool, currentId, rng);
        }
        if (bag_.empty()) return {};
        std::wstring id = bag_.back();
        bag_.pop_back();
        setPending(id, -1, true, false);
        return id;
    }

    std::wstring takePrev(const std::vector<std::wstring>& pool, const std::wstring& currentId,
                          std::mt19937& rng) {
        if (!shuffleEnabled_) return {};
        if (pool.empty()) return {};
        syncPool(pool, currentId, rng);

        int pos = effectiveBackwardPos();
        // Быстрый Next ещё не завершился: Previous возвращает к реально
        // прослушанной композиции, которая сейчас играет.
        if (hasPendingNewTrack()) {
            pos = historyPos_ + 1;
        }

        const int back = findHistoryBackward(pool, pos - 1);
        if (back >= 0) {
            const std::wstring& id = history_[back];
            setPending(id, back, false, true);
            bag_.erase(std::remove(bag_.begin(), bag_.end(), id), bag_.end());
            return id;
        }

        // Совместимость с прежним поведением: если истории раньше нет,
        // переходим к последнему треку списка (с учётом текущего).
        std::wstring fallback;
        auto it = std::find(pool.begin(), pool.end(), currentId);
        if (it == pool.end()) {
            fallback = pool.front();
        } else if (it != pool.begin()) {
            fallback = *(it - 1);
        } else {
            fallback = pool.back();
        }
        setPending(fallback, -1, false, false);
        bag_.erase(std::remove(bag_.begin(), bag_.end(), fallback), bag_.end());
        return fallback;
    }

    void confirmRequest(const std::wstring& id) {
        if (id.empty()) return;
        if (pendingId_ != id) {
            clearPending();
            pendingId_ = id;
            pendingHistoryTarget_ = -1;
            pendingFromBag_ = false;
            pendingFromHistory_ = false;
        }
    }

    void onTrackStarted(const std::wstring& id) {
        if (id.empty()) return;

        const bool fromHistory = pendingId_ == id && pendingHistoryTarget_ >= 0 &&
                                 pendingHistoryTarget_ < static_cast<int>(history_.size()) &&
                                 history_[pendingHistoryTarget_] == id;
        if (fromHistory) {
            historyPos_ = pendingHistoryTarget_;
            clearPending();
            bag_.erase(std::remove(bag_.begin(), bag_.end(), id), bag_.end());
            return;
        }

        if (pendingId_ == id) clearPending();

        if (historyPos_ >= 0 && historyPos_ + 1 < static_cast<int>(history_.size())) {
            history_.resize(historyPos_ + 1);
        }
        if (history_.empty() || historyPos_ < 0 || history_.back() != id) {
            history_.push_back(id);
            historyPos_ = static_cast<int>(history_.size()) - 1;
        } else {
            historyPos_ = static_cast<int>(history_.size()) - 1;
        }
        bag_.erase(std::remove(bag_.begin(), bag_.end(), id), bag_.end());
    }

    void onTrackFailed(const std::wstring& id) {
        if (pendingId_ == id) clearPending();
    }

    void cancelPending() { clearPending(); }

    const std::vector<std::wstring>& history() const { return history_; }
    int historyPosition() const { return historyPos_; }
    const std::vector<std::wstring>& bag() const { return bag_; }
    bool hasPending() const { return !pendingId_.empty(); }
    const std::wstring& pendingId() const { return pendingId_; }

private:
    bool shuffleEnabled_ = false;
    std::vector<std::wstring> bag_;
    std::vector<std::wstring> history_;
    int historyPos_ = -1;
    std::vector<std::wstring> pool_;
    std::unordered_set<std::wstring> poolLookup_;
    std::wstring currentRemovedId_;
    bool poolInitialized_ = false;

    std::wstring pendingId_;
    int pendingHistoryTarget_ = -1;
    bool pendingFromBag_ = false;
    bool pendingFromHistory_ = false;

    void rebuildPoolLookup() {
        poolLookup_.clear();
        poolLookup_.reserve(pool_.size());
        for (const auto& id : pool_) poolLookup_.insert(id);
    }

    static bool samePoolSet(const std::vector<std::wstring>& a,
                            const std::vector<std::wstring>& b) {
        if (a.size() != b.size()) return false;
        if (a == b) return true;
        std::vector<const std::wstring*> sa;
        std::vector<const std::wstring*> sb;
        sa.reserve(a.size());
        sb.reserve(b.size());
        for (const auto& s : a) sa.push_back(&s);
        for (const auto& s : b) sb.push_back(&s);
        auto less = [](const std::wstring* x, const std::wstring* y) { return *x < *y; };
        std::sort(sa.begin(), sa.end(), less);
        std::sort(sb.begin(), sb.end(), less);
        for (size_t i = 0; i < sa.size(); ++i) {
            if (*sa[i] != *sb[i]) return false;
        }
        return true;
    }

    void clearPending() {
        pendingId_.clear();
        pendingHistoryTarget_ = -1;
        pendingFromBag_ = false;
        pendingFromHistory_ = false;
    }

    void setPending(const std::wstring& id, int historyTarget, bool fromBag, bool fromHistory) {
        pendingId_ = id;
        pendingHistoryTarget_ = historyTarget;
        pendingFromBag_ = fromBag;
        pendingFromHistory_ = fromHistory;
    }

    bool hasPendingNewTrack() const {
        return !pendingId_.empty() && pendingFromBag_;
    }

    int effectiveForwardPos() const {
        if (!pendingId_.empty() && pendingFromHistory_ && pendingHistoryTarget_ >= 0) {
            return pendingHistoryTarget_;
        }
        return historyPos_;
    }

    int effectiveBackwardPos() const {
        if (!pendingId_.empty() && pendingFromHistory_ && pendingHistoryTarget_ >= 0) {
            return pendingHistoryTarget_;
        }
        return historyPos_;
    }

    int findHistoryForward(const std::vector<std::wstring>& pool, int pos) const {
        (void)pool;
        if (pos < -1) return -1;
        for (int i = pos + 1; i < static_cast<int>(history_.size()); ++i) {
            if (poolLookup_.find(history_[i]) != poolLookup_.end()) return i;
        }
        return -1;
    }

    int findHistoryBackward(const std::vector<std::wstring>& pool, int pos) const {
        (void)pool;
        if (pos < 0) return -1;
        for (int i = std::min(pos, static_cast<int>(history_.size()) - 1); i >= 0; --i) {
            if (poolLookup_.find(history_[i]) != poolLookup_.end()) return i;
        }
        return -1;
    }

    void buildBag(const std::vector<std::wstring>& pool, const std::wstring& currentId,
                  std::mt19937& rng) {
        bag_.clear();
        bag_.reserve(pool.size());
        for (const auto& id : pool) {
            if (!id.empty() && id != currentId) bag_.push_back(id);
        }
        std::shuffle(bag_.begin(), bag_.end(), rng);
    }

    void refillBag(const std::vector<std::wstring>& pool, const std::wstring& currentId,
                   std::mt19937& rng) {
        buildBag(pool, currentId, rng);
        if (bag_.empty() && pool.size() == 1 && pool.front() != currentId) {
            bag_.push_back(pool.front());
        }
    }
};

} // namespace PlaybackLogic
