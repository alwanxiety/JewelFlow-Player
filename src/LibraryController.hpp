#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <filesystem>
#include <future>
#include <string>
#include <vector>

#include "ApplicationState.hpp"
#include "AudioEngine.hpp"
#include "CoverFetcher.hpp"
#include "CoverTextureCache.hpp"
#include "LibraryLoader.hpp"
#include "Metadata.hpp"

inline constexpr float kSpacing = 0.21f;
inline constexpr float kShelfStartX = -1.20f;
inline constexpr size_t kMaxCachedBadges = 48;
inline constexpr int kMaxBadgeUploadsPerFrame = 4;

struct PendingDownloadAnalysis {
    std::wstring path;
    std::future<float> future;
};

std::filesystem::path getExeDir();
void savePlaylistToDisk();
void queuePlaylistFromDisk();
void forgetSavedPlaylistPath(const std::wstring& path);
void addPathOrDirectory(const std::filesystem::path& p);
bool pollLibraryLoader(AudioEngine& audio, double now);
bool rebuildVisibleIndicesIfNeeded();
bool ensureVisibleTextures(int w, int h, int activeIdx, int selectedIdx, int rouletteIdx,
                           float viewScale = 1.0f, float cullBleed = 0.0f,
                           float shelfScrollOverride = -1.0f);
bool ensureDockActiveTexture(int activeIdx);
bool ensureEditorCoverTexture();
bool applyFetchedCover(const CoverResult& item, double now, double& lastActiveTime);
void invalidateTrackBadge(int idx);
void reindexPlaylist();
void openFileDialog(HWND hwnd);
void openFolderDialog(HWND hwnd);
void processDownloads(AudioEngine& audio, std::vector<PendingDownloadAnalysis>& pendingDownloadAnalyses);
