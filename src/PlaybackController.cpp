#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "AudioEngine.hpp"
#include "Metadata.hpp"
#include "LyricsFetcher.hpp"
#include "SmtcManager.hpp"
#include "ApplicationState.hpp"
#include "PlaybackController.hpp"
#include "PlaybackLogic.hpp"
#include "ShelfLogic.hpp"
#include "ShelfSystem.hpp"
#include "YandexMusicManager.hpp"

extern std::vector<TrackData> g_playlist;
extern std::unordered_map<std::wstring, int> g_trackPaths;
extern PendingPlayback g_pendingPlayback;
extern std::wstring g_pendingRestorePath;
extern int g_activePlayingTrack;
extern int g_selectedTrack;
extern std::vector<int> g_visibleIndices;
extern bool g_isShuffle;
extern RouletteState g_roulette;
extern LyricsFetcher& g_lyricsFetcher;
extern std::wstring g_editorWritePath;
extern bool g_lyricsInspectMode;
extern bool g_inspectShowFront;

void focusTrackOnShelf(int trackIdx, const std::vector<int>& visibleIndices);

std::mt19937& getRng() {
    static std::mt19937 rng(std::random_device{}());
    return rng;
}

namespace {

PlaybackLogic::ShuffleNavigator g_shuffleNavigator;
PlaybackLogic::ShuffleNavigator g_vkShuffleNavigator;
std::vector<int> g_fullLibraryNavList;

struct PreloadState {
    std::wstring path;
    int trackIdx = -1;
    LoopMode loopMode = LoopMode::All;
    bool shuffle = false;
    uint64_t orderVersion = 0;
};
PreloadState g_preload;
bool g_preloadCancelNeeded = false;

struct VkPrefetchState {
    std::string activeId;
    std::string preparedId;
    int sourceTrackIdx = -1;
    std::string failedForPlayingId;
    bool cacheValid = false;
    std::string cachedForCurrent;
    std::string cachedNextId;
    int cachedNextVk = -1;
    LoopMode cachedLoop = LoopMode::All;
    bool cachedShuffle = false;
    size_t cachedLibrarySize = 0;
    uint64_t cachedOrderVersion = 0;
};
VkPrefetchState g_vkPrefetch;

std::wstring vkWideId(const std::string& id) {
    return std::wstring(id.begin(), id.end());
}

std::vector<std::wstring> vkFullPool() {
    std::vector<std::wstring> pool;
    const auto& tracks = ShelfSystem::vkTracks();
    pool.reserve(tracks.size());
    // Порядок отображения: старые слева, новые справа (API-индексы по убыванию).
    for (int i : ShelfLogic::displayOrderFromApi(static_cast<int>(tracks.size()))) {
        pool.push_back(vkWideId(tracks[i].id));
    }
    return pool;
}

std::string vkCurrentId() {
    return ShelfSystem::vkIdForLocalTrack(playbackNavigationIndex());
}

void syncVkShuffleState() {
    if (!g_isShuffle || !ShelfSystem::vkQueue()) {
        g_vkShuffleNavigator.setShuffleEnabled(false, {}, {}, getRng());
        return;
    }
    const auto pool = vkFullPool();
    const std::wstring current = vkWideId(vkCurrentId());
    g_vkShuffleNavigator.setShuffleEnabled(true, pool, current, getRng());
}

int vkPoolIndexFromShuffleId(const std::wstring& id) {
    return ShelfSystem::vkIndexForId(MetadataParser::wideToUtf8(id));
}

int vkShufflePick(bool forward, bool allowWrap, bool consume) {
    const auto pool = vkFullPool();
    if (pool.empty()) return -1;
    const std::wstring current = vkWideId(vkCurrentId());
    g_vkShuffleNavigator.setShuffleEnabled(true, pool, current, getRng());
    std::wstring nextId;
    if (forward) {
        nextId = consume ? g_vkShuffleNavigator.takeNext(pool, current, allowWrap, getRng())
                         : g_vkShuffleNavigator.peekNext(pool, current, allowWrap, getRng());
    } else {
        nextId = g_vkShuffleNavigator.takePrev(pool, current, getRng());
    }
    if (consume) g_vkPrefetch.cacheValid = false;
    if (nextId.empty()) return -1;
    const int idx = vkPoolIndexFromShuffleId(nextId);
    if (idx < 0) {
        if (consume) g_vkShuffleNavigator.onTrackFailed(nextId);
        return -1;
    }
    return idx;
}

int vkAutoNextCandidate(bool allowWrap, bool consume) {
    if (ShelfSystem::vkTracks().empty()) return -1;
    if (g_isShuffle) return vkShufflePick(true, allowWrap, consume);
    return ShelfSystem::vkAutoNextIndex(ShelfSystem::vkCurrentPlayingIndex(), false, allowWrap, false);
}

int vkManualNextCandidate(bool forward) {
    if (ShelfSystem::vkTracks().empty()) return -1;
    if (g_isShuffle) return vkShufflePick(forward, true, true);
    return ShelfSystem::vkManualNextIndex(ShelfSystem::vkCurrentPlayingIndex(), forward, false);
}

bool handleVkManualNavigation(AudioEngine&, bool forward) {
    const int nextVk = vkManualNextCandidate(forward);
    if (nextVk < 0) return false;
    ShelfSystem::requestVkPlayback(nextVk, forward ? VkPlayReason::ManualNext : VkPlayReason::ManualPrev);
    return true;
}

std::vector<std::wstring> poolFromList(const std::vector<int>& activeList) {
    std::vector<std::wstring> pool;
    pool.reserve(activeList.size());
    for (int idx : activeList) {
        if (idx >= 0 && idx < static_cast<int>(g_playlist.size())) {
            pool.push_back(g_playlist[idx].widePath);
        }
    }
    return pool;
}

int indexForPath(const std::wstring& path, const std::vector<int>& activeList) {
    if (path.empty()) return -1;
    for (int idx : activeList) {
        if (idx >= 0 && idx < static_cast<int>(g_playlist.size()) &&
            g_playlist[idx].widePath == path) {
            return idx;
        }
    }
    return -1;
}

std::wstring navigationCurrentId() {
    const int idx = playbackNavigationIndex();
    if (idx >= 0 && idx < static_cast<int>(g_playlist.size())) {
        return g_playlist[idx].widePath;
    }
    return {};
}

void resetPreloadStateNoCancel() {
    g_preload = {};
    g_preloadCancelNeeded = false;
}

void invalidatePreloadState() {
    if (!g_preload.path.empty()) g_preloadCancelNeeded = true;
    g_preload = {};
}

void syncShuffleStateForList(const std::vector<int>& list) {
    if (!g_isShuffle) {
        g_shuffleNavigator.setShuffleEnabled(false, {}, {}, getRng());
        return;
    }
    const auto pool = poolFromList(list);
    g_shuffleNavigator.setShuffleEnabled(true, pool, navigationCurrentId(), getRng());
}

int previewNextTrackIndex(const std::vector<int>& activeList, bool allowWrap);

void validatePreloadForNavigation() {
    if (g_preload.path.empty()) return;
    const uint64_t orderVersion = ShelfSystem::navigationOrderVersion();
    if (ShelfLogic::preloadOrderStale(g_preload.orderVersion, orderVersion,
                                      g_preload.loopMode == LoopMode::Track)) {
        invalidatePreloadState();
        return;
    }
    int candidateIdx = -1;
    if (g_preload.loopMode == LoopMode::Track) {
        candidateIdx = g_activePlayingTrack;
    } else {
        const auto* list = getNavigationList();
        if (!list || list->empty()) {
            invalidatePreloadState();
            return;
        }
        candidateIdx = previewNextTrackIndex(*list, g_preload.loopMode == LoopMode::All);
    }
    if (candidateIdx < 0 || candidateIdx >= static_cast<int>(g_playlist.size()) ||
        g_playlist[candidateIdx].widePath != g_preload.path) {
        invalidatePreloadState();
    } else {
        g_preload.trackIdx = candidateIdx;
        g_preload.orderVersion = orderVersion;
    }
}

int previewNextTrackIndex(const std::vector<int>& activeList, bool allowWrap) {
    if (activeList.empty()) return -1;
    if (ShelfSystem::vkQueue() && g_autoDownloadNext) {
        const int nextVk = vkAutoNextCandidate(allowWrap, false);
        if (nextVk < 0) return -1;
        return ShelfSystem::localIndexForVkTrack(nextVk);
    }
    if (g_isShuffle) {
        const auto pool = poolFromList(activeList);
        const std::wstring current = navigationCurrentId();
        g_shuffleNavigator.setShuffleEnabled(true, pool, current, getRng());
        if (pool.size() == 1 && pool.front() == current) {
            return allowWrap ? activeList.front() : -1;
        }
        const std::wstring nextId = g_shuffleNavigator.peekNext(pool, current, allowWrap, getRng());
        return indexForPath(nextId, activeList);
    }
    const int current = playbackNavigationIndex();
    const auto track = std::find(activeList.begin(), activeList.end(), current);
    if (track == activeList.end()) return activeList.front();
    const auto next = std::next(track);
    if (next != activeList.end()) return *next;
    return allowWrap ? activeList.front() : -1;
}

bool commitPreloadedPlayback(AudioEngine& audio, int nextIdx, bool useCrossfade,
                             float* discFlightProgress) {
    if (nextIdx < 0 || nextIdx >= static_cast<int>(g_playlist.size())) return false;
    const std::wstring& path = g_playlist[nextIdx].widePath;
    if (path.empty() || path == g_editorWritePath) return false;
    if (!g_pendingPlayback.path.empty()) return false;
    if (!audio.isFilePreloaded(path)) return false;

    g_shuffleNavigator.confirmRequest(path);
    resetPreloadStateNoCancel();
    g_pendingPlayback = {path, false, useCrossfade, true, 0.0f};
    float dummyProgress = 0.0f;
    float& progress = discFlightProgress ? *discFlightProgress : dummyProgress;
    const bool handled = applyPendingPlayback(audio, progress);
    if (!handled) {
        if (!g_pendingPlayback.path.empty()) {
            g_pendingPlayback = {};
            g_shuffleNavigator.onTrackFailed(path);
            audio.cancelPreloadedFile();
        }
        return false;
    }
    if (g_activePlayingTrack == nextIdx) {
        focusTrackOnShelf(nextIdx, g_visibleIndices);
    }
    return true;
}

} // namespace

void triggerAutoLyricsForTrack(int trackIdx, const AudioEngine& audio) {
    if (trackIdx < 0 || trackIdx >= static_cast<int>(g_playlist.size())) return;
    const auto& tr = g_playlist[trackIdx];
    int durSec = (trackIdx == g_activePlayingTrack) ? static_cast<int>(std::round(audio.getDuration())) : 0;
    g_lyricsFetcher.requestLyrics(tr.widePath, tr.title, tr.artist, durSec, tr.hasEmbeddedLyrics);
}

static bool requestTrackPlaybackImpl(int trackIdx, AudioEngine& audio, bool startPaused,
                                     bool useCrossfade, float seekSeconds, bool stopOnFailure,
                                     bool bumpSeq) {
    if (trackIdx < 0 || trackIdx >= static_cast<int>(g_playlist.size())) {
        g_shuffleNavigator.cancelPending();
        return false;
    }
    if (bumpSeq) ShelfSystem::nextInteractionSeq();
    const auto& path = g_playlist[trackIdx].widePath;
    if (path == g_editorWritePath) {
        g_shuffleNavigator.onTrackFailed(path);
        return false;
    }
    if (!audio.requestFile(path)) {
        g_shuffleNavigator.onTrackFailed(path);
        return false;
    }
    g_shuffleNavigator.confirmRequest(path);
    if (ShelfSystem::vkQueue() && g_isShuffle) {
        const std::string vkId = ShelfSystem::vkIdForLocalTrack(trackIdx);
        if (!vkId.empty()) g_vkShuffleNavigator.confirmRequest(vkWideId(vkId));
    }
    resetPreloadStateNoCancel();
    g_pendingPlayback = {path, startPaused, useCrossfade, stopOnFailure, seekSeconds};
    if (g_pendingRestorePath != path) g_pendingRestorePath.clear();
    return true;
}

bool requestTrackPlayback(int trackIdx, AudioEngine& audio, bool startPaused,
                         bool useCrossfade, float seekSeconds, bool stopOnFailure) {
    return requestTrackPlaybackImpl(trackIdx, audio, startPaused, useCrossfade,
                                    seekSeconds, stopOnFailure, true);
}

static void stopPlaybackInternal(AudioEngine& audio, bool keepDuration) {
    g_shuffleNavigator.cancelPending();
    resetPreloadStateNoCancel();
    g_pendingPlayback = {};
    audio.stop(keepDuration);
}

void stopPlayback(AudioEngine& audio, bool keepDuration) {
    ShelfSystem::nextInteractionSeq();
    stopPlaybackInternal(audio, keepDuration);
}

void togglePlayback(AudioEngine& audio, int fallbackTrack) {
    ShelfSystem::nextInteractionSeq();
    if (!g_pendingPlayback.path.empty()) {
        g_pendingPlayback.paused = !g_pendingPlayback.paused;
        if (g_pendingPlayback.paused) audio.pause();
    } else if (audio.isLoaded()) {
        audio.togglePlayPause();
    } else {
        requestTrackPlaybackImpl(g_activePlayingTrack >= 0 ? g_activePlayingTrack : fallbackTrack,
                                 audio, false, false, 0.0f, false, false);
    }
}

bool applyPendingPlayback(AudioEngine& audio, float& discFlightProgress) {
    if (g_pendingPlayback.path.empty()) return false;
    const auto known = g_trackPaths.find(g_pendingPlayback.path);
    if (known == g_trackPaths.end() || known->second < 0) {
        g_shuffleNavigator.onTrackFailed(g_pendingPlayback.path);
        audio.cancelPendingFile();
        resetPreloadStateNoCancel();
        g_pendingPlayback = {};
        return false;
    }
    const auto result = audio.finishFile(g_pendingPlayback.paused, g_pendingPlayback.crossfade);
    if (result == TrackLoad::Pending) return false;
    const auto request = std::exchange(g_pendingPlayback, PendingPlayback{});
    const int trackIdx = known->second;
    const auto& tr = g_playlist[trackIdx];
    g_pendingRestorePath.clear();
    if (result == TrackLoad::Failed) {
        g_shuffleNavigator.onTrackFailed(request.path);
        if (ShelfSystem::vkQueue() && g_isShuffle) {
            const std::string vkId = ShelfSystem::vkIdForLocalTrack(trackIdx);
            if (!vkId.empty()) g_vkShuffleNavigator.onTrackFailed(vkWideId(vkId));
        }
        resetPreloadStateNoCancel();
        if (request.stopOnFailure) stopPlaybackInternal(audio, true);
        showNotice("Не удалось открыть трек: " + tr.title);
        return true;
    }

    g_shuffleNavigator.onTrackStarted(request.path);
    if (ShelfSystem::vkQueue()) {
        const std::string vkId = ShelfSystem::vkIdForLocalTrack(trackIdx);
        if (!vkId.empty()) {
            if (g_isShuffle) g_vkShuffleNavigator.onTrackStarted(vkWideId(vkId));
            const int vkIdx = ShelfSystem::vkIndexForId(vkId);
            if (vkIdx >= 0 && ShelfSystem::vkActive()) ShelfSystem::vkSelectedTrack() = vkIdx;
        }
    }
    resetPreloadStateNoCancel();
    g_activePlayingTrack = trackIdx;
    g_selectedTrack = trackIdx;
    if (request.inspect) {
        g_lyricsInspectMode = true;
        g_inspectShowFront = false;
    }
    discFlightProgress = request.paused ? 1.0f : 0.0f;
    if (request.seekSeconds > 0.05f && audio.getDuration() > 0.01f) {
        audio.seekTo(std::clamp(request.seekSeconds / audio.getDuration(), 0.0f, 0.999f));
    }
    if (!ShelfSystem::startupCacheOnly() || !request.paused) {
        triggerAutoLyricsForTrack(trackIdx, audio);
    }

    SmtcManager::instance().updateTrack(tr.title, tr.artist, tr.album, tr.coverImagePath);
    SmtcManager::instance().updatePlaybackState(!request.paused);
    return true;
}

void startRandomRoulette(const std::vector<int>& visibleIndices, AudioEngine& audio) {
    if (visibleIndices.empty()) return;
    g_lyricsInspectMode = false;
    int count = static_cast<int>(visibleIndices.size());
    if (count == 1) {
        int onlyIdx = visibleIndices[0];
        requestTrackPlayback(onlyIdx, audio);
        focusTrackOnShelf(onlyIdx, visibleIndices);
        return;
    }

    int activeSlot = -1;
    for (int i = 0; i < count; ++i) {
        if (visibleIndices[i] == g_activePlayingTrack) {
            activeSlot = i;
            break;
        }
    }
    int targetSlot = PlaybackLogic::selectRouletteTargetSlot(count, activeSlot, getRng());

    int halfWindow = 5;
    int winStart = std::max(0, targetSlot - halfWindow);
    int winEnd = std::min(count - 1, winStart + 10);
    winStart = std::max(0, winEnd - 10);

    int centerSlot = (winStart + winEnd) / 2;
    focusTrackOnShelf(visibleIndices[centerSlot], visibleIndices);

    std::uniform_int_distribution<int> stepDist(13, 17);
    g_roulette.active = true;
    g_roulette.targetSlot = targetSlot;
    g_roulette.winSlotStart = winStart;
    g_roulette.winSlotEnd = winEnd;
    g_roulette.totalSteps = stepDist(getRng());
    g_roulette.stepsRemaining = g_roulette.totalSteps;
    g_roulette.stepTimer = 0.0f;
    g_roulette.stepDuration = 0.06f;

    g_roulette.currentSlot = winStart + (targetSlot + 1 - winStart) % std::max(1, winEnd - winStart + 1);
    g_roulette.currentTrack = visibleIndices[g_roulette.currentSlot];
}

int playbackNavigationIndex() {
    const auto pending = g_trackPaths.find(g_pendingPlayback.path);
    return pending != g_trackPaths.end() && pending->second >= 0 ? pending->second : g_activePlayingTrack;
}

const std::vector<int>* getNavigationList() {
    if (ShelfSystem::queueSource() == PlaybackQueueSource::Vk) {
        return &ShelfSystem::vkDownloadedLocalPool();
    }
    if (!g_visibleIndices.empty()) return &g_visibleIndices;
    if (g_playlist.empty()) return &g_visibleIndices;
    static size_t lastNavSize = 0;
    static uint64_t lastNavVersion = 0;
    const uint64_t version = ShelfSystem::navigationOrderVersion();
    if (g_fullLibraryNavList.size() != g_playlist.size() ||
        lastNavSize != g_playlist.size() || lastNavVersion != version) {
        g_fullLibraryNavList.resize(g_playlist.size());
        std::iota(g_fullLibraryNavList.begin(), g_fullLibraryNavList.end(), 0);
        lastNavSize = g_playlist.size();
        lastNavVersion = version;
    }
    return &g_fullLibraryNavList;
}

int getNextTrackIndex(const std::vector<int>& activeList, bool allowWrap) {
    if (activeList.empty()) return -1;
    if (g_isShuffle) {
        const auto pool = poolFromList(activeList);
        const std::wstring current = navigationCurrentId();
        g_shuffleNavigator.setShuffleEnabled(true, pool, current, getRng());
        if (pool.size() == 1 && pool.front() == current) {
            return allowWrap ? activeList.front() : -1;
        }
        const std::wstring nextId = g_shuffleNavigator.takeNext(pool, current, allowWrap, getRng());
        if (nextId.empty()) return -1;
        const int idx = indexForPath(nextId, activeList);
        if (idx >= 0) return idx;
        g_shuffleNavigator.onTrackFailed(nextId);
        return -1;
    }

    g_shuffleNavigator.setShuffleEnabled(false, {}, {}, getRng());
    const int current = playbackNavigationIndex();
    const auto track = std::find(activeList.begin(), activeList.end(), current);
    if (track == activeList.end() || *track != current) return activeList.front();
    return std::next(track) != activeList.end() ? *std::next(track) : (allowWrap ? activeList.front() : -1);
}

int getPrevTrackIndex(const std::vector<int>& activeList) {
    if (activeList.empty()) return -1;
    if (g_isShuffle) {
        const auto pool = poolFromList(activeList);
        const std::wstring current = navigationCurrentId();
        g_shuffleNavigator.setShuffleEnabled(true, pool, current, getRng());
        const std::wstring prevId = g_shuffleNavigator.takePrev(pool, current, getRng());
        if (!prevId.empty()) {
            const int idx = indexForPath(prevId, activeList);
            if (idx >= 0) return idx;
            g_shuffleNavigator.onTrackFailed(prevId);
        }
    } else {
        g_shuffleNavigator.setShuffleEnabled(false, {}, {}, getRng());
    }
    const int current = playbackNavigationIndex();
    const auto track = std::find(activeList.begin(), activeList.end(), current);
    if (track == activeList.end() || *track != current) return activeList.front();
    return track != activeList.begin() ? *std::prev(track) : activeList.back();
}

bool navigateNextTrack(AudioEngine& audio) {
    if (ShelfSystem::queueSource() == PlaybackQueueSource::Vk) {
        return handleVkManualNavigation(audio, true);
    }
    const auto* list = getNavigationList();
    if (!list || list->empty()) return false;
    const int nextIdx = getNextTrackIndex(*list, true);
    if (nextIdx >= 0 && requestTrackPlayback(nextIdx, audio)) {
        focusTrackOnShelf(nextIdx, g_visibleIndices);
        return true;
    }
    return false;
}

bool navigatePrevTrack(AudioEngine& audio) {
    if (g_pendingPlayback.path.empty() && audio.getPlaybackPosition() > 3.0f) {
        audio.seekTo(0.0f);
        return true;
    }
    if (ShelfSystem::queueSource() == PlaybackQueueSource::Vk) {
        return handleVkManualNavigation(audio, false);
    }
    const auto* list = getNavigationList();
    if (!list || list->empty()) return false;
    const int prevIdx = getPrevTrackIndex(*list);
    if (prevIdx >= 0 && requestTrackPlayback(prevIdx, audio)) {
        focusTrackOnShelf(prevIdx, g_visibleIndices);
        return true;
    }
    return false;
}

void notifyPlaybackLibraryChanged() {
    ShelfSystem::bumpNavigationOrderVersion();
    static size_t lastLibrarySize = 0;
    if (g_playlist.size() < lastLibrarySize) {
        std::vector<std::wstring> fullPool;
        fullPool.reserve(g_playlist.size());
        for (const auto& tr : g_playlist) fullPool.push_back(tr.widePath);
        g_shuffleNavigator.onLibraryChanged(fullPool);
    }
    lastLibrarySize = g_playlist.size();
    ShelfSystem::invalidateVkDownloadedPool();
    if (ShelfSystem::vkQueue()) syncVkShuffleState();
    validatePreloadForNavigation();
}

void notifyPlaybackNavigationChanged() {
    ShelfSystem::bumpNavigationOrderVersion();
    validatePreloadForNavigation();
}

void syncPlaybackNavigationState() {
    invalidatePreloadState();
    const auto* list = getNavigationList();
    if (list) syncShuffleStateForList(*list);
    syncVkShuffleState();
}

void updateCrossfadePreload(AudioEngine& audio, double, double&) {
    if (g_preloadCancelNeeded) {
        if (g_pendingPlayback.path.empty()) audio.cancelPreloadedFile();
        g_preloadCancelNeeded = false;
    }
    if (!audio.isCrossfadeEnabled()) {
        if (!g_preload.path.empty()) {
            if (g_pendingPlayback.path.empty()) audio.cancelPreloadedFile();
            g_preload = {};
        }
        return;
    }
    if (!g_pendingPlayback.path.empty()) {
        resetPreloadStateNoCancel();
        return;
    }
    if (g_activePlayingTrack < 0 || !audio.isLoaded()) {
        if (!g_preload.path.empty()) audio.cancelPreloadedFile();
        g_preload = {};
        return;
    }
    if (audio.getState() == PlaybackState::Paused) return;
    if (!audio.isPlaying()) {
        if (!g_preload.path.empty()) audio.cancelPreloadedFile();
        g_preload = {};
        return;
    }

    const LoopMode lm = audio.getLoopMode();
    const uint64_t orderVersion = ShelfSystem::navigationOrderVersion();
    if (!g_preload.path.empty() &&
        ShelfLogic::preloadOrderStale(g_preload.orderVersion, orderVersion,
                                      g_preload.loopMode == LoopMode::Track)) {
        audio.cancelPreloadedFile();
        g_preload = {};
    }
    if (!g_preload.path.empty() && PlaybackLogic::PreloadRules::shouldCancel(
            true, false, g_preload.loopMode == lm, g_preload.shuffle == g_isShuffle)) {
        audio.cancelPreloadedFile();
        g_preload = {};
    }
    if (!g_preload.path.empty()) return;

    const float dur = audio.getDuration();
    const float pos = audio.getPlaybackPosition();
    if (dur <= 0.01f) return;
    const float remaining = dur - pos;
    if (!PlaybackLogic::PreloadRules::canStart(audio.isCrossfadeEnabled(), audio.isPlaying(),
            audio.isLoaded(), !g_pendingPlayback.path.empty(), audio.isEnded(), remaining)) return;

    int candidateIdx = -1;
    if (lm == LoopMode::Track) {
        candidateIdx = g_activePlayingTrack;
    } else {
        const auto* list = getNavigationList();
        if (!list || list->empty()) return;
        candidateIdx = previewNextTrackIndex(*list, lm == LoopMode::All);
    }
    if (candidateIdx < 0 || candidateIdx >= static_cast<int>(g_playlist.size())) return;
    const auto& path = g_playlist[candidateIdx].widePath;
    if (path.empty() || path == g_editorWritePath) return;
    if (!audio.preloadFile(path)) return;
    g_preload.path = path;
    g_preload.trackIdx = candidateIdx;
    g_preload.loopMode = lm;
    g_preload.shuffle = g_isShuffle;
    g_preload.orderVersion = orderVersion;
    g_preloadCancelNeeded = false;
}

void processMediaActions(AudioEngine& audio, double now, double& lastActiveTime) {
    while (true) {
        MediaAction smtcAction = SmtcManager::instance().pollAction();
        if (smtcAction == MediaAction::None) break;

        const auto* listToUse = getNavigationList();
        const int fallbackTrack = (listToUse && !listToUse->empty()) ? listToUse->front() : -1;

        if (smtcAction == MediaAction::TogglePlayPause) {
            togglePlayback(audio, fallbackTrack);
        } else if (smtcAction == MediaAction::Play) {
            if (!g_pendingPlayback.path.empty()) {
                g_pendingPlayback.paused = false;
            } else if (!audio.isPlaying()) {
                togglePlayback(audio, fallbackTrack);
            }
        } else if (smtcAction == MediaAction::Pause) {
            g_pendingPlayback.paused = true;
            audio.pause();
        } else if (smtcAction == MediaAction::NextTrack) {
            navigateNextTrack(audio);
        } else if (smtcAction == MediaAction::PrevTrack) {
            navigatePrevTrack(audio);
        } else if (smtcAction == MediaAction::Stop) {
            stopPlayback(audio, true);
        }
        lastActiveTime = now;
    }
}

void checkTrackEndAndAdvance(AudioEngine& audio, double now, double& lastActiveTime,
                             float* discFlightProgress) {
    if (!g_pendingPlayback.path.empty() || g_activePlayingTrack == -1 || !audio.isLoaded() || !audio.isPlaying()) return;

    const LoopMode lm = audio.getLoopMode();
    const float pos = audio.getPlaybackPosition();
    const float dur = audio.getDuration();
    const float remaining = dur - pos;
    const bool crossfadeOn = audio.isCrossfadeEnabled();

    const bool preloadReady = !g_preload.path.empty() && g_preload.trackIdx >= 0 &&
        g_preload.trackIdx < static_cast<int>(g_playlist.size()) &&
        g_playlist[g_preload.trackIdx].widePath == g_preload.path &&
        audio.isFilePreloaded(g_preload.path);

    if (PlaybackLogic::PreloadRules::canCommit(
            crossfadeOn, audio.isPlaying(), audio.isLoaded(),
            !g_pendingPlayback.path.empty(), preloadReady, remaining)) {
        int previewIdx = -1;
        if (lm == LoopMode::Track) {
            previewIdx = g_activePlayingTrack;
        } else {
            const auto* list = getNavigationList();
            if (list && !list->empty()) previewIdx = previewNextTrackIndex(*list, lm == LoopMode::All);
        }
        if (previewIdx >= 0 && previewIdx < static_cast<int>(g_playlist.size()) &&
            g_playlist[previewIdx].widePath == g_preload.path && audio.isFilePreloaded(g_preload.path)) {
            int nextIdx = previewIdx;
            if (lm != LoopMode::Track && !(ShelfSystem::vkQueue() && g_autoDownloadNext)) {
                const auto* list = getNavigationList();
                if (list) nextIdx = getNextTrackIndex(*list, lm == LoopMode::All);
            }
            if (nextIdx == previewIdx &&
                commitPreloadedPlayback(audio, nextIdx, true, discFlightProgress)) {
                lastActiveTime = now;
                return;
            }
        }
        invalidatePreloadState();
    }

    const bool isAtEnd = PlaybackLogic::CrossfadeTiming::reachedEnd(remaining, audio.isEnded(), dur);
    if (!isAtEnd) return;

    audio.resetFadeEnd();
    const bool useFadeIn = crossfadeOn;
    int nextIdx = -1;
    if (lm == LoopMode::Track) {
        nextIdx = g_activePlayingTrack;
    } else if (ShelfSystem::vkQueue() && g_autoDownloadNext) {
        const int nextVk = vkAutoNextCandidate(lm == LoopMode::All, true);
        if (nextVk >= 0) {
            const int local = ShelfSystem::localIndexForVkTrack(nextVk);
            if (local >= 0) {
                nextIdx = local;
            } else {
                const auto& tracks = ShelfSystem::vkTracks();
                const std::string nextId = nextVk < static_cast<int>(tracks.size())
                    ? tracks[nextVk].id : std::string();
                if (!nextId.empty() && ShelfSystem::wasDownloadFailed(nextId)) {
                    ShelfSystem::clearDownloadFailed(nextId);
                    const auto* list = getNavigationList();
                    if (list && !list->empty()) nextIdx = getNextTrackIndex(*list, lm == LoopMode::All);
                } else {
                    ShelfSystem::requestVkPlayback(nextVk, VkPlayReason::AutoNext);
                    stopPlaybackInternal(audio, true);
                    lastActiveTime = now;
                    return;
                }
            }
        }
    } else {
        const auto* list = getNavigationList();
        if (list && !list->empty()) nextIdx = getNextTrackIndex(*list, lm == LoopMode::All);
    }
    if (nextIdx < 0 || nextIdx >= static_cast<int>(g_playlist.size())) {
        stopPlaybackInternal(audio, true);
        lastActiveTime = now;
        return;
    }

    const std::wstring& nextPath = g_playlist[nextIdx].widePath;
    if (g_preload.path == nextPath && audio.isFilePreloaded(nextPath)) {
        if (commitPreloadedPlayback(audio, nextIdx, useFadeIn, discFlightProgress)) {
            lastActiveTime = now;
            return;
        }
    }
    if (requestTrackPlaybackImpl(nextIdx, audio, false, useFadeIn, 0.0f, true, false)) {
        focusTrackOnShelf(nextIdx, g_visibleIndices);
    } else {
        stopPlaybackInternal(audio, true);
    }
    lastActiveTime = now;
}

void updateVkAutoPrefetch(AudioEngine& audio, double now) {
    (void)now;
    auto cancelActiveAuto = [&]() {
        if (g_vkPrefetch.activeId.empty()) return;
        const std::string id = g_vkPrefetch.activeId;
        g_vkPrefetch.activeId.clear();
        const auto intent = ShelfSystem::findVkDownloadIntent(id);
        if (intent.seq != 0 && intent.autoPrefetch && !intent.playAfter && !intent.cancelled) {
            ShelfSystem::cancelVkDownloadIntent(id);
            YandexMusicManager::instance().cancelDownloadAsync(id);
        }
    };
    if (!g_autoDownloadNext || !ShelfSystem::vkQueue()) {
        cancelActiveAuto();
        g_vkPrefetch.preparedId.clear();
        g_vkPrefetch.sourceTrackIdx = -1;
        g_vkPrefetch.failedForPlayingId.clear();
        return;
    }
    const int currentVk = ShelfSystem::vkCurrentPlayingIndex();
    if (currentVk < 0 || g_activePlayingTrack < 0 || !g_pendingPlayback.path.empty() ||
        !audio.isLoaded() || (!audio.isPlaying() && audio.getState() != PlaybackState::Paused) ||
        audio.isEnded()) {
        cancelActiveAuto();
        return;
    }
    const std::string currentId = ShelfSystem::vkIdForLocalTrack(g_activePlayingTrack);
    if (g_vkPrefetch.sourceTrackIdx != g_activePlayingTrack) {
        if (!g_vkPrefetch.preparedId.empty() && g_vkPrefetch.preparedId == currentId) {
            g_vkPrefetch.preparedId.clear();
        }
        g_vkPrefetch.sourceTrackIdx = g_activePlayingTrack;
        g_vkPrefetch.failedForPlayingId.clear();
    }
    if (!g_vkPrefetch.activeId.empty()) {
        const std::string activeId = g_vkPrefetch.activeId;
        const auto intent = ShelfSystem::findVkDownloadIntent(activeId);
        int local = -1;
        const bool downloaded = ShelfSystem::vkTrackDownloaded(activeId, &local, -1.0);
        if (downloaded) {
            g_vkPrefetch.activeId.clear();
        } else if (intent.seq == 0) {
            if (ShelfSystem::wasDownloadFailed(activeId)) {
                g_vkPrefetch.failedForPlayingId = currentId;
            }
            g_vkPrefetch.activeId.clear();
        } else if (!intent.autoPrefetch || intent.playAfter || intent.cancelled) {
            g_vkPrefetch.activeId.clear();
        }
    }
    const LoopMode lm = audio.getLoopMode();
    if (lm == LoopMode::Track) {
        cancelActiveAuto();
        g_vkPrefetch.preparedId.clear();
        return;
    }
    const std::string userPlay = ShelfSystem::activeUserPlayDownload();
    if (!userPlay.empty()) {
        if (!g_vkPrefetch.activeId.empty() && g_vkPrefetch.activeId != userPlay) cancelActiveAuto();
        if (g_vkPrefetch.activeId != userPlay) return;
    }
    const bool allowWrap = (lm == LoopMode::All);
    const size_t libSize = ShelfSystem::vkTracks().size();
    const uint64_t orderVersion = ShelfSystem::vkOrderVersion();
    if (g_vkPrefetch.cacheValid &&
        (g_vkPrefetch.cachedForCurrent != currentId ||
         g_vkPrefetch.cachedLoop != lm ||
         g_vkPrefetch.cachedShuffle != g_isShuffle ||
         g_vkPrefetch.cachedLibrarySize != libSize ||
         g_vkPrefetch.cachedOrderVersion != orderVersion)) {
        g_vkPrefetch.cacheValid = false;
    }
    int nextVk = -1;
    std::string nextId;
    if (g_vkPrefetch.cacheValid) {
        nextVk = g_vkPrefetch.cachedNextVk;
        nextId = g_vkPrefetch.cachedNextId;
    } else {
        nextVk = vkAutoNextCandidate(allowWrap, false);
        if (nextVk >= 0 && nextVk < static_cast<int>(ShelfSystem::vkTracks().size())) {
            nextId = ShelfSystem::vkTracks()[nextVk].id;
        }
        g_vkPrefetch.cacheValid = true;
        g_vkPrefetch.cachedForCurrent = currentId;
        g_vkPrefetch.cachedNextVk = nextVk;
        g_vkPrefetch.cachedNextId = nextId;
        g_vkPrefetch.cachedLoop = lm;
        g_vkPrefetch.cachedShuffle = g_isShuffle;
        g_vkPrefetch.cachedLibrarySize = libSize;
        g_vkPrefetch.cachedOrderVersion = orderVersion;
    }
    if (nextVk < 0 || nextVk == currentVk) {
        cancelActiveAuto();
        g_vkPrefetch.preparedId.clear();
        return;
    }
    if (g_vkPrefetch.preparedId == nextId || g_vkPrefetch.activeId == nextId) return;
    if (g_vkPrefetch.failedForPlayingId == currentId) return;
    const auto& nextTrack = ShelfSystem::vkTracks()[nextVk];
    if (!g_vkPrefetch.preparedId.empty() && g_vkPrefetch.preparedId != nextId) {
        g_vkPrefetch.preparedId.clear();
    }
    if (!g_vkPrefetch.activeId.empty() && g_vkPrefetch.activeId != nextId) {
        cancelActiveAuto();
    }
    if (ShelfSystem::localIndexForVkTrack(nextVk) >= 0) {
        if (!g_vkPrefetch.activeId.empty() && g_vkPrefetch.activeId != nextId) cancelActiveAuto();
        g_vkPrefetch.preparedId = nextId;
        return;
    }
    if (!g_vkPrefetch.preparedId.empty() && g_vkPrefetch.preparedId == nextId) {
        g_vkPrefetch.preparedId.clear();
    }
    if (ShelfSystem::wasDownloadFailed(nextId)) {
        g_vkPrefetch.failedForPlayingId = currentId;
        return;
    }
    const auto existing = ShelfSystem::findVkDownloadIntent(nextId);
    const int progress = YandexMusicManager::instance().downloadProgress(nextId);
    if (existing.seq != 0 || progress != -2) return;
    const uint64_t seq = ShelfSystem::nextPrefetchSeq();
    ShelfSystem::beginVkDownloadIntent(nextId, nextVk, false, false, true, seq);
    g_vkPrefetch.activeId = nextId;
    YmTrack track;
    track.id = nextId;
    track.title = nextTrack.title;
    track.artist = nextTrack.artist;
    track.album = nextTrack.album;
    track.duration = nextTrack.duration;
    ShelfSystem::noteAudioDownloadRequest();
    YandexMusicManager::instance().downloadTrackAsync(track, seq);
}

void syncSmtcPlaybackState(AudioEngine& audio) {
    static bool s_lastAudioPlaying = false;
    bool curAudioPlaying = audio.isPlaying();
    if (curAudioPlaying != s_lastAudioPlaying) {
        s_lastAudioPlaying = curAudioPlaying;
        SmtcManager::instance().updatePlaybackState(curAudioPlaying);
    }
}
