#pragma once

#include <glad/glad.h>
#include <imgui.h>
#include <glm/glm.hpp>

#include <string>
#include <unordered_map>
#include <vector>

#include "Renderer.hpp"

enum class SearchSource {
    Local,
    Yandex,
    SoundCloud,
    VK
};

enum class AuthHintService { None, VK, Yandex };

struct SearchAuthFlowState {
    bool hintVisible = false;
    AuthHintService hintService = AuthHintService::None;
    char hintQuery[256] = {};
    SearchSource hintSource = SearchSource::Local;
    bool settingsFlow = false;
    AuthHintService settingsService = AuthHintService::None;
    char settingsQuery[256] = {};
    SearchSource settingsSource = SearchSource::Local;
    bool closePending = false;
    bool resumePending = false;
    bool scrollRequested = false;
    float highlightTime = 0.0f;
    AuthHintService previewService = AuthHintService::None;
    bool autoClose = true;
};

extern SearchAuthFlowState g_searchAuthFlow;

struct PendingPlayback {
    std::wstring path;
    bool paused = false;
    bool crossfade = true;
    bool stopOnFailure = false;
    float seekSeconds = 0.0f;
    bool inspect = false;
};

enum class FileDialog { None, Tracks, Folder, EditorCover, VkSession };

struct DownloadArrival {
    std::wstring path;
    ImVec2 origin;
    double started;
};

struct RouletteState {
    bool active = false;
    int targetSlot = 0;
    int winSlotStart = 0;
    int winSlotEnd = 0;
    int currentSlot = -1;
    int currentTrack = -1;
    int stepsRemaining = 0;
    int totalSteps = 0;
    float stepTimer = 0.0f;
    float stepDuration = 0.06f;
};

// Shared namespace-scope state. Definitions live in main.cpp and are moved
// together with their owning modules stage by stage.
extern bool g_focusSearchInput;
extern bool g_showHotkeysDialog;
extern char g_ymTokenInput[4096];
extern std::string g_ymLastSearchQuery;
extern std::string g_ymSubmittedQuery;
extern bool g_onlineSearchDismissed;
extern double g_ymLastSearchTypingTime;

extern std::unordered_map<std::string, int> g_yandexTrackIndices;

extern bool g_lightTheme;
extern bool g_sortShelfByArtist;
extern bool g_boldInterfaceFont;
extern bool g_openVkOnStartup;
extern int g_monitorRefreshRate;

extern ImFont* g_fontMain;
extern ImFont* g_fontMainBold;
extern ImFont* g_fontSettingsBold;
extern ImFont* g_fontLibraryToggle;
extern ImFont* g_fontLibraryToggleBold;
extern ImFont* g_fontUiSmallBold;
extern ImFont* g_fontTitleBold;
extern ImFont* g_fontArtistMedium;
extern ImFont* g_fontMainMed;
extern ImFont* g_fontTitleMed;
extern ImFont* g_fontArtistMed;
extern ImFont* g_fontMainLarge;
extern ImFont* g_fontTitleLarge;
extern ImFont* g_fontArtistLarge;
extern ImFont* g_fontUiBadge;

extern bool g_showSettingsWindow;
extern float g_settingsAnimProgress;
extern bool g_miniLyricsEnabled;
extern bool g_edgeArrowsEnabled;
extern bool g_autostartEnabled;
extern bool g_minimizeToTray;
extern bool g_autoDownloadNext;
extern bool g_dontShowFirstDownloadHint;
extern float g_settingsButtonGlow;
extern double g_noticeUntil;

void showNotice(std::string message);
extern std::vector<int> g_trackVisibleSlot;
int findVisibleSlot(int trackIndex);
void rebuildVisibleSlotMap();
bool ensureJewelFlowStartMenuShortcut();
bool createJewelFlowDesktopShortcut();
bool isJewelFlowDesktopShortcutPresent();
bool isJewelFlowStartMenuShortcutPresent();
void refreshJewelFlowShortcutPresenceCache();
bool setJewelFlowAutostartEnabled(bool enabled);
