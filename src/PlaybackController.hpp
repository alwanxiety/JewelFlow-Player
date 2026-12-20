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
int getNextTrackIndex(const std::vector<int>& activeList, bool allowWrap);
int getPrevTrackIndex(const std::vector<int>& activeList);
void processMediaActions(AudioEngine& audio, double now, double& lastActiveTime);
void checkTrackEndAndAdvance(AudioEngine& audio, double now, double& lastActiveTime);
void syncSmtcPlaybackState(AudioEngine& audio);