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
std::vector<int> g_fullLibraryNavList;

struct PreloadState {
    std::wstring path;
    int trackIdx = -1;
    LoopMode loopMode = LoopMode::All;
    bool shuffle = false;
};
PreloadState g_preload;
bool g_preloadCancelNeeded = false;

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
    }
}

int previewNextTrackIndex(const std::vector<int>& activeList, bool allowWrap) {
    if (activeList.empty()) return -1;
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

bool requestTrackPlayback(int trackIdx, AudioEngine& audio, bool startPaused,
                         bool useCrossfade, float seekSeconds, bool stopOnFailure) {
    if (trackIdx < 0 || trackIdx >= static_cast<int>(g_playlist.size())) {
        g_shuffleNavigator.cancelPending();
        return false;
    }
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
    resetPreloadStateNoCancel();
    g_pendingPlayback = {path, startPaused, useCrossfade, stopOnFailure, seekSeconds};
    if (g_pendingRestorePath != path) g_pendingRestorePath.clear();
    return true;
}

void stopPlayback(AudioEngine& audio, bool keepDuration) {
    g_shuffleNavigator.cancelPending();
    resetPreloadStateNoCancel();
    g_pendingPlayback = {};
    audio.stop(keepDuration);
}

void togglePlayback(AudioEngine& audio, int fallbackTrack) {
    if (!g_pendingPlayback.path.empty()) {
        g_pendingPlayback.paused = !g_pendingPlayback.paused;
        if (g_pendingPlayback.paused) audio.pause();
    } else if (audio.isLoaded()) {
        audio.togglePlayPause();
    } else {
        requestTrackPlayback(g_activePlayingTrack >= 0 ? g_activePlayingTrack : fallbackTrack, audio,
                             false, false);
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
        resetPreloadStateNoCancel();
        if (request.stopOnFailure) stopPlayback(audio, true);
        showNotice("Не удалось открыть трек: " + tr.title);
        return true;
    }

    g_shuffleNavigator.onTrackStarted(request.path);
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
    triggerAutoLyricsForTrack(trackIdx, audio);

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
    if (!g_visibleIndices.empty()) return &g_visibleIndices;
    if (g_playlist.empty()) return &g_visibleIndices;
    if (g_fullLibraryNavList.size() != g_playlist.size()) {
        g_fullLibraryNavList.resize(g_playlist.size());
        std::iota(g_fullLibraryNavList.begin(), g_fullLibraryNavList.end(), 0);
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
    static size_t lastLibrarySize = 0;
    if (g_playlist.size() < lastLibrarySize) {
        std::vector<std::wstring> fullPool;
        fullPool.reserve(g_playlist.size());
        for (const auto& tr : g_playlist) fullPool.push_back(tr.widePath);
        g_shuffleNavigator.onLibraryChanged(fullPool);
    }
    lastLibrarySize = g_playlist.size();
    validatePreloadForNavigation();
}

void notifyPlaybackNavigationChanged() {
    validatePreloadForNavigation();
}

void syncPlaybackNavigationState() {
    invalidatePreloadState();
    const auto* list = getNavigationList();
    if (list) syncShuffleStateForList(*list);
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
            if (lm != LoopMode::Track) {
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
    } else {
        const auto* list = getNavigationList();
        if (list && !list->empty()) nextIdx = getNextTrackIndex(*list, lm == LoopMode::All);
    }
    if (nextIdx < 0 || nextIdx >= static_cast<int>(g_playlist.size())) {
        stopPlayback(audio, true);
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
    if (requestTrackPlayback(nextIdx, audio, false, useFadeIn, 0.0f, true)) {
        focusTrackOnShelf(nextIdx, g_visibleIndices);
    } else {
        stopPlayback(audio, true);
    }
    lastActiveTime = now;
}

void syncSmtcPlaybackState(AudioEngine& audio) {
    static bool s_lastAudioPlaying = false;
    bool curAudioPlaying = audio.isPlaying();
    if (curAudioPlaying != s_lastAudioPlaying) {
        s_lastAudioPlaying = curAudioPlaying;
        SmtcManager::instance().updatePlaybackState(curAudioPlaying);
    }
}
