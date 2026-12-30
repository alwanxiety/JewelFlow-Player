#pragma once

#include <random>
#include <vector>

#include "ApplicationState.hpp"
#include "AudioEngine.hpp"

std::mt19937& getRng();
int playbackNavigationIndex();
void triggerAutoLyricsForTrack(int trackIdx, const AudioEngine& audio);
bool requestTrackPlayback(int trackIdx, AudioEngine& audio, bool startPaused = false,
                          bool useCrossfade = true, float seekSeconds = 0.0f, bool stopOnFailure = false);
void stopPlayback(AudioEngine& audio, bool keepDuration = false);
void togglePlayback(AudioEngine& audio, int fallbackTrack);
bool applyPendingPlayback(AudioEngine& audio, float& discFlightProgress);
void startRandomRoulette(const std::vector<int>& visibleIndices, AudioEngine& audio);
const std::vector<int>* getNavigationList();
int getNextTrackIndex(const std::vector<int>& activeList, bool allowWrap);
int getPrevTrackIndex(const std::vector<int>& activeList);
bool navigateNextTrack(AudioEngine& audio);
bool navigatePrevTrack(AudioEngine& audio);
void notifyPlaybackLibraryChanged();
void notifyPlaybackNavigationChanged();
void syncPlaybackNavigationState();
void updateCrossfadePreload(AudioEngine& audio, double now, double& lastActiveTime);
void updateVkAutoPrefetch(AudioEngine& audio, double now);
void processMediaActions(AudioEngine& audio, double now, double& lastActiveTime);
void checkTrackEndAndAdvance(AudioEngine& audio, double now, double& lastActiveTime,
                             float* discFlightProgress = nullptr);
void syncSmtcPlaybackState(AudioEngine& audio);
