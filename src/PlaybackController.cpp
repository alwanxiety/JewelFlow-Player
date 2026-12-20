#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include <algorithm>
#include <cmath>
#include <random>
#include <string>
#include <vector>

#include "AudioEngine.hpp"
#include "Metadata.hpp"
#include "LyricsFetcher.hpp"
#include "SmtcManager.hpp"
#include "ApplicationState.hpp"
#include "PlaybackController.hpp"

extern std::vector<TrackData> g_playlist;
extern std::unordered_map<std::wstring, int> g_trackPaths;
extern PendingPlayback g_pendingPlayback;
extern std::wstring g_pendingRestorePath;
extern int g_activePlayingTrack;
extern int g_selectedTrack;
extern std::vector<int> g_visibleIndices;
extern bool g_isShuffle;
extern RouletteState g_roulette;
extern LyricsFetcher g_lyricsFetcher;
extern std::wstring g_editorWritePath;
extern bool g_lyricsInspectMode;
extern bool g_inspectShowFront;

void focusTrackOnShelf(int trackIdx, const std::vector<int>& visibleIndices);
std::mt19937& getRng() {
    static std::mt19937 rng(std::random_device{}());
    return rng;
}

void triggerAutoLyricsForTrack(int trackIdx, const AudioEngine& audio) {
    if (trackIdx < 0 || trackIdx >= static_cast<int>(g_playlist.size())) return;
    const auto& tr = g_playlist[trackIdx];
    int durSec = (trackIdx == g_activePlayingTrack) ? static_cast<int>(std::round(audio.getDuration())) : 0;
    g_lyricsFetcher.requestLyrics(tr.widePath, tr.title, tr.artist, durSec, tr.hasEmbeddedLyrics);
}

bool requestTrackPlayback(int trackIdx, AudioEngine& audio, bool startPaused,
                         bool useCrossfade, float seekSeconds, bool stopOnFailure) {
    if (trackIdx < 0 || trackIdx >= static_cast<int>(g_playlist.size())) return false;
    const auto& path = g_playlist[trackIdx].widePath;
    if (path == g_editorWritePath) return false;
    if (!audio.requestFile(path)) return false;
    g_pendingPlayback = {path, startPaused, useCrossfade, stopOnFailure, seekSeconds};
    if (g_pendingRestorePath != path) g_pendingRestorePath.clear();
    return true;
}

void stopPlayback(AudioEngine& audio, bool keepDuration) {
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
        audio.cancelPendingFile();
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
        if (request.stopOnFailure) stopPlayback(audio, true);
        showNotice("Не удалось открыть трек: " + tr.title);
        return true;
    }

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

    std::uniform_int_distribution<int> slotDist(0, count - 1);
    int targetSlot = slotDist(getRng());
    if (visibleIndices[targetSlot] == g_activePlayingTrack && count > 1) {
        targetSlot = (targetSlot + 1) % count;
    }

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

int getNextTrackIndex(const std::vector<int>& activeList, bool allowWrap) {
    if (activeList.empty()) return -1;
    const int current = playbackNavigationIndex();
    if (g_isShuffle && activeList.size() > 1) {
        std::uniform_int_distribution<size_t> dis(0, activeList.size() - 1);
        int next = current;
        for (int tries = 0; tries < 8 && next == current; ++tries) {
            next = activeList[dis(getRng())];
        }
        return next;
    }
    const auto track = std::find(activeList.begin(), activeList.end(), current);
    if (track == activeList.end() || *track != current) return activeList.front();
    return std::next(track) != activeList.end() ? *std::next(track) : (allowWrap ? activeList.front() : -1);
}

int getPrevTrackIndex(const std::vector<int>& activeList) {
    if (activeList.empty()) return -1;
    const int current = playbackNavigationIndex();
    const auto track = std::find(activeList.begin(), activeList.end(), current);
    if (track == activeList.end() || *track != current) return activeList.front();
    return track != activeList.begin() ? *std::prev(track) : activeList.back();
}

void processMediaActions(AudioEngine& audio, double now, double& lastActiveTime) {
    while (true) {
        MediaAction smtcAction = SmtcManager::instance().pollAction();
        if (smtcAction == MediaAction::None) break;

        std::vector<int> fallbackIndices;
        const std::vector<int>* listToUse = &g_visibleIndices;
        if (listToUse->empty() && !g_playlist.empty()) {
            fallbackIndices.resize(g_playlist.size());
            for (size_t i = 0; i < g_playlist.size(); ++i) fallbackIndices[i] = static_cast<int>(i);
            listToUse = &fallbackIndices;
        }

        if (smtcAction == MediaAction::TogglePlayPause) {
            togglePlayback(audio, listToUse->empty() ? -1 : listToUse->front());
        } else if (smtcAction == MediaAction::Play) {
            if (!g_pendingPlayback.path.empty()) {
                g_pendingPlayback.paused = false;
            } else if (!audio.isPlaying()) {
                togglePlayback(audio, listToUse->empty() ? -1 : listToUse->front());
            }
        } else if (smtcAction == MediaAction::Pause) {
            g_pendingPlayback.paused = true;
            audio.pause();
        } else if (smtcAction == MediaAction::NextTrack) {
            int nextIdx = getNextTrackIndex(*listToUse, true);
            if (nextIdx >= 0 && requestTrackPlayback(nextIdx, audio)) {
                focusTrackOnShelf(nextIdx, g_visibleIndices);
            }
        } else if (smtcAction == MediaAction::PrevTrack) {
            if (g_pendingPlayback.path.empty() && audio.getPlaybackPosition() > 3.0f) {
                audio.seekTo(0.0f);
            } else {
                int prevIdx = getPrevTrackIndex(*listToUse);
                if (prevIdx >= 0 && requestTrackPlayback(prevIdx, audio)) {
                    focusTrackOnShelf(prevIdx, g_visibleIndices);
                }
            }
        } else if (smtcAction == MediaAction::Stop) {
            stopPlayback(audio, true);
        }
        lastActiveTime = now;
    }
}

void checkTrackEndAndAdvance(AudioEngine& audio, double now, double& lastActiveTime) {
    if (!g_pendingPlayback.path.empty() || g_activePlayingTrack == -1 || !audio.isLoaded() || !audio.isPlaying()) return;

    LoopMode lm = audio.getLoopMode();
    float pos = audio.getPlaybackPosition();
    float dur = audio.getDuration();
    float remaining = dur - pos;

    // В конце трека (за 1.8 секунды) едва заметно и очень мягко смягчаем звук (с 1.0 до 0.75)
    if (audio.isCrossfadeEnabled() && dur > 3.0f && remaining <= 1.8f && !audio.isFadeEndTriggered()) {
        audio.triggerFadeEnd();
    }

    // Трек автоматически переключается только тогда, когда он полностью доиграл до самого конца
    bool isAtEnd = audio.isEnded() || (dur > 1.0f && remaining <= 0.05f);

    if (isAtEnd) {
        audio.resetFadeEnd();
        bool useFadeIn = audio.isCrossfadeEnabled();

        if (lm == LoopMode::Track) {
            if (!requestTrackPlayback(g_activePlayingTrack, audio, false, useFadeIn, 0.0f, true)) stopPlayback(audio, true);
        } else {
            bool allowWrap = (lm == LoopMode::All);
            std::vector<int> fallbackIndices;
            const std::vector<int>* listToUse = &g_visibleIndices;
            if (listToUse->empty() && !g_playlist.empty()) {
                fallbackIndices.resize(g_playlist.size());
                for (size_t i = 0; i < g_playlist.size(); ++i) fallbackIndices[i] = static_cast<int>(i);
                listToUse = &fallbackIndices;
            }
            int nextIdx = getNextTrackIndex(*listToUse, allowWrap);
            if (nextIdx >= 0 && nextIdx < static_cast<int>(g_playlist.size())) {
                if (requestTrackPlayback(nextIdx, audio, false, useFadeIn, 0.0f, true)) {
                    focusTrackOnShelf(nextIdx, g_visibleIndices);
                } else {
                    stopPlayback(audio, true);
                }
            } else {
                stopPlayback(audio, true);
            }
        }
        lastActiveTime = now;
    }
}

void syncSmtcPlaybackState(AudioEngine& audio) {
    static bool s_lastAudioPlaying = false;
    bool curAudioPlaying = audio.isPlaying();
    if (curAudioPlaying != s_lastAudioPlaying) {
        s_lastAudioPlaying = curAudioPlaying;
        SmtcManager::instance().updatePlaybackState(curAudioPlaying);
    }
}
