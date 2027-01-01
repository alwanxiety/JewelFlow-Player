#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <propkey.h>
#include <shellapi.h>
#include <sddl.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <psapi.h>

#include <glad/glad.h>
#include <GLFW/glfw3.h>

#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include <imgui.h>
#include <misc/freetype/imgui_freetype.h>
#include <imgui_internal.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#include <filesystem>
#include <fstream>
#include <vector>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <tuple>
#include <unordered_set>
#include <algorithm>
#include <array>
#include <random>
#include <iomanip>
#include <sstream>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cfloat>
#include <cwctype>
#include <functional>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <future>
#include <stdexcept>
#include <utility>
#include <optional>
#include <ctime>

#include "AudioEngine.hpp"
#include "Animation.hpp"
#include "FramePacing.hpp"
#include "WinterEffects.hpp"
#include "Metadata.hpp"
#include "LibraryLoader.hpp"
#include "LyricsFetcher.hpp"
#include "LyricsLayout.hpp"
#include "CoverFetcher.hpp"
#include "CoverTextureCache.hpp"
#include "Renderer.hpp"
#include "RenderProfiler.hpp"
#include "FrameDiagnostics.hpp"
#include "Telemetry.hpp"
#include "ImGuiGLCounters.hpp"
#include "SmtcManager.hpp"
#include "YandexMusicManager.hpp"
#include "Logger.hpp"
#include "ApplicationState.hpp"
#include "ui/UIComponents.hpp"
#include "ui/MetadataEditorUI.hpp"
#include "ui/LyricsUI.hpp"
#include "ui/SettingsUI.hpp"
#include "ui/SearchUI.hpp"
#include "ui/PlayerUI.hpp"
#include "LibraryController.hpp"
#include "PlaybackController.hpp"
#include "ShelfSystem.hpp"
#include "StoragePaths.hpp"
#include "StorageMigration.hpp"
#include "FontAtlasCache.hpp"

namespace fs = std::filesystem;


#ifndef JEWELFLOW_VERSION
#error "JEWELFLOW_VERSION must be defined from CMake PROJECT_VERSION"
#endif

bool g_focusSearchInput = false;
bool g_showHotkeysDialog = false;
char g_ymTokenInput[4096] = {0};
std::string g_ymLastSearchQuery;
std::string g_ymSubmittedQuery;
bool g_onlineSearchDismissed = false;
double g_ymLastSearchTypingTime = 0.0;
SearchAuthFlowState g_searchAuthFlow;



std::vector<TrackData> g_playlist;
std::vector<float> g_hoverWeights;
// Индексы треков, у которых hover-вес сейчас анимируется (обычно 1-3 штуки).
std::vector<int> g_activeHover;
int g_lastHoverIndex = -1;
std::vector<int> g_visibleIndices;
std::vector<int> g_trackVisibleSlot;
std::vector<ImDrawList*> g_settingsForegroundDrawLists;
int findVisibleSlot(int trackIndex) {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(g_trackVisibleSlot.size())) return -1;
    const int slot = g_trackVisibleSlot[trackIndex];
    return slot >= 0 && slot < static_cast<int>(g_visibleIndices.size()) &&
           g_visibleIndices[slot] == trackIndex ? slot : -1;
}
void rebuildVisibleSlotMap() {
    g_trackVisibleSlot.assign(g_playlist.size(), -1);
    for (int slot = 0; slot < static_cast<int>(g_visibleIndices.size()); ++slot) {
        const int idx = g_visibleIndices[slot];
        if (idx >= 0 && idx < static_cast<int>(g_trackVisibleSlot.size())) g_trackVisibleSlot[idx] = slot;
    }
}
std::deque<std::wstring> g_pendingLoadQueue;
std::unordered_map<std::wstring, int> g_trackPaths; // -1 while metadata is loading.
std::unordered_map<std::string, int> g_yandexTrackIndices;
std::unordered_map<std::wstring, YmCompletedDownload> g_waitingDownloads;
std::unordered_map<std::string, ImVec2> g_downloadOrigins;
std::vector<DownloadArrival> g_downloadArrivals;
LibraryLoader g_libraryLoader;
PlaylistWriter g_playlistWriter;
double g_playlistSaveAt = 0.0;
CoverTextureCache g_coverTextures;
// Очередь индексов треков с текстурой подписи.
std::deque<int> g_texOrder;
uint64_t g_badgeRevision = 0;
// Параллельно g_playlist: 1 = текстуры трека уже учтены в g_texOrder.
std::vector<uint8_t> g_texTracked;
// Generation-метки видимого набора: без аллокаций unordered_set каждый кадр.
std::vector<uint32_t> g_keepStamp;
uint32_t g_keepGen = 0;
int g_pendingRestoreTrack = -1;
std::wstring g_pendingRestorePath;
bool g_hasSavedTrackPath = false;
bool g_searchDirty = true;

int g_selectedTrack = -1;
int g_activePlayingTrack = -1;

PendingPlayback g_pendingPlayback;
float g_shelfScroll = 0.0f;
float g_targetScroll = 0.0f;

struct EdgeArrowState {
    float visibility = 0.0f;
    float hover = 0.0f;
    float press = 0.0f;
    float clickBounce = 0.0f;
};
static EdgeArrowState g_edgeArrowLeft;
static EdgeArrowState g_edgeArrowRight;
static bool g_edgeScrollJumpActive = false;
static float g_edgeScrollJumpFrom = 0.0f;
static float g_edgeScrollJumpTo = 0.0f;
static float g_edgeScrollJumpElapsed = 0.0f;
static float g_edgeScrollJumpDuration = 0.5f;
static float g_edgeScrollJumpDir = 1.0f;
static float g_edgeScrollJumpOvershoot = 0.16f;
static float g_edgeScrollJumpTravelEnd = 0.72f;
static bool g_focusScrollActive = false;
static float g_focusScrollFrom = 0.0f;
static float g_focusScrollTo = 0.0f;
static float g_focusScrollElapsed = 0.0f;
static float g_focusScrollDuration = 0.4f;
static bool g_edgeArrowHovered = false;

static void cancelFocusScroll() {
    g_focusScrollActive = false;
}
static bool g_edgeArrowClicked = false;
static bool g_sliderHovered = false;
static bool g_sliderDragging = false;
static float g_sliderVisibility = 0.0f;
static float g_sliderHoverAnim = 0.0f;
static float g_sliderDragAnim = 0.0f;
static float g_sliderGrabOffset = 0.0f;
static float g_shelfPullbackProgress = 0.0f;

bool g_isShuffle = false;
char g_searchQuery[256] = {0};
std::string g_lastSearchQuery;
std::wstring g_localSearchKey;

SearchSource g_searchSource = SearchSource::Local;
SearchSource g_lastSearchSource = SearchSource::Local;


AAMode g_savedAAMode = AAMode::MSAA;
int g_savedMaxFps = 0;
bool g_savedReflections = true;
bool g_savedParallax = false;
bool g_lightTheme = false;
bool g_winterThemeEnabled = false;
int g_winterThemeOverride = -1;
int g_winterThemeOverrideBoundary = 0;
bool g_winterWelcomeDontShow = false;
bool g_winterWelcomePending = false;
bool g_sortShelfByArtist = false;
bool g_boldInterfaceFont = false;
int g_monitorRefreshRate = 60;

void setWinterThemeManualChoice(bool enabled) {
    WinterTheme::Date today;
    if (!WinterTheme::localToday(today)) {
        today = {2027, 1, 1};
    }
    WinterTheme::makeManualChoice(enabled, today.year, today.month, today.day,
                                  g_winterThemeOverride, g_winterThemeOverrideBoundary);
    g_winterThemeEnabled = enabled;
}

// ------------------ ДЕБАГ-МОНИТОР ПРОИЗВОДИТЕЛЬНОСТИ (F3) ------------------
static bool g_showDebugOverlay = false;
static RenderProfiler g_renderProfiler;
static float g_graphicsCacheMiB = 0.0f;
static bool g_debugOverlayFirstOpen = true;

static uint64_t g_lastGpuSampleSerial = 0;
static float g_gpuSampleAvgMs = 0.0f;

// 2. Системный замер ЦПУ и Памяти через GetProcessTimes и GetProcessMemoryInfo (совпадает с Диспетчером задач)
static uint64_t g_prevProcTime = 0;
static uint64_t g_prevWallTime = 0;
static DWORD g_numLogicalCores = 1;
static double g_lastTelemetrySampleTime = 0.0;
static int g_telemetryFrameCounter = 0;

// Отображаемые сглаженные метрики
static float g_telemetryFps = 0.0f;
static float g_telemetryFrameMs = 0.0f;
static float g_telemetryCpuPercent = 0.0f;
static float g_telemetryGpuPercent = 0.0f;
static float g_telemetryRamMb = 0.0f;

struct TimingSamples {
    std::array<float, 240> values{};
    size_t next = 0;
    size_t count = 0;
    float p95 = 0.0f;
    float p99 = 0.0f;

    void add(float milliseconds) {
        values[next] = milliseconds;
        next = (next + 1) % values.size();
        count = std::min(count + 1, values.size());
    }

    void update() {
        if (count == 0) return;
        auto sorted = values;
        std::sort(sorted.begin(), sorted.begin() + count);
        p95 = sorted[(count * 95 + 99) / 100 - 1];
        p99 = sorted[(count * 99 + 99) / 100 - 1];
    }

    void reset() { next = count = 0; p95 = p99 = 0.0f; }
};

static TimingSamples g_frameIntervals;
static TimingSamples g_cpuTimings;
static TimingSamples g_gpuTimings;
static FrameDiagnostics g_frameDiagnostics;
static double g_lastDiagSummaryTime = 0.0;

static inline uint64_t fileTimeToUint64(const FILETIME& ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return u.QuadPart;
}

static size_t mipChainBytes(int width, int height, int bytesPerPixel) {
    size_t total = 0;
    for (;;) {
        total += static_cast<size_t>(width) * static_cast<size_t>(height) *
                 static_cast<size_t>(bytesPerPixel);
        if (width == 1 && height == 1) break;
        width = std::max(1, width / 2);
        height = std::max(1, height / 2);
    }
    return total;
}

// ------------------ НАДЁЖНЫЙ БУФЕР ОБМЕНА WINDOWS (UTF-8, ВСЕ РАСКЛАДКИ) ------------------
static std::string s_clipboardBufferUtf8;

static const char* AppGetClipboardText(void*) {
    s_clipboardBufferUtf8.clear();
    for (int retry = 0; retry < 10; ++retry) {
        if (OpenClipboard(nullptr)) {
            HANDLE hData = GetClipboardData(CF_UNICODETEXT);
            if (hData) {
                const wchar_t* pText = static_cast<const wchar_t*>(GlobalLock(hData));
                if (pText) {
                    s_clipboardBufferUtf8 = MetadataParser::wideToUtf8(pText);
                    GlobalUnlock(hData);
                }
            }
            CloseClipboard();
            if (!s_clipboardBufferUtf8.empty()) {
                break;
            }
        }
        Sleep(2);
    }
    return s_clipboardBufferUtf8.c_str();
}

static void AppSetClipboardText(void*, const char* text) {
    if (!text) return;
    std::wstring wide = MetadataParser::utf8ToWide(text);
    for (int retry = 0; retry < 10; ++retry) {
        if (OpenClipboard(nullptr)) {
            EmptyClipboard();
            size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
            HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
            if (hMem) {
                void* pMem = GlobalLock(hMem);
                if (pMem) {
                    memcpy(pMem, wide.c_str(), bytes);
                    GlobalUnlock(hMem);
                    SetClipboardData(CF_UNICODETEXT, hMem);
                }
            }
            CloseClipboard();
            break;
        }
        Sleep(2);
    }
}

std::string AppGetClipboardUtf8Clean() {
    std::string clip = AppGetClipboardText(nullptr);
    if (clip.empty()) {
        const char* imClip = ImGui::GetClipboardText();
        if (imClip && imClip[0] != '\0') clip = imClip;
    }
    size_t first = clip.find_first_not_of(" \t\r\n\"'");
    if (first == std::string::npos) return "";
    size_t last = clip.find_last_not_of(" \t\r\n\"'");
    return clip.substr(first, (last - first + 1));
}

ImFont* g_fontMain = nullptr;
ImFont* g_fontMainBold = nullptr;
ImFont* g_fontSettingsBold = nullptr;
ImFont* g_fontLibraryToggle = nullptr;
ImFont* g_fontLibraryToggleBold = nullptr;
ImFont* g_fontUiSmallBold = nullptr;
ImFont* g_fontUiBadge = nullptr;
ImFont* g_fontTitleBold = nullptr;
ImFont* g_fontArtistMedium = nullptr;
ImFont* g_fontLyricsRegular = nullptr;
ImFont* g_fontLyricsRegularBold = nullptr;

// Респонсивные шрифты для Fullscreen 1080p (Medium) и Fullscreen 1440p / 4K (Large)
ImFont* g_fontMainMed = nullptr;
ImFont* g_fontTitleMed = nullptr;
ImFont* g_fontArtistMed = nullptr;
ImFont* g_fontLyricsMed = nullptr;
ImFont* g_fontLyricsMedBold = nullptr;

ImFont* g_fontMainLarge = nullptr;
ImFont* g_fontTitleLarge = nullptr;
ImFont* g_fontArtistLarge = nullptr;
ImFont* g_fontLyricsLarge = nullptr;
ImFont* g_fontLyricsLargeBold = nullptr;
ImFont* g_fontLyricsActiveRegular = nullptr;
ImFont* g_fontLyricsActiveRegularBold = nullptr;
ImFont* g_fontLyricsActiveMed = nullptr;
ImFont* g_fontLyricsActiveMedBold = nullptr;
ImFont* g_fontLyricsActiveLarge = nullptr;
ImFont* g_fontLyricsActiveLargeBold = nullptr;
LyricsFetcher& g_lyricsFetcher = *new LyricsFetcher();
CoverFetcher& g_coverFetcher = *new CoverFetcher();

RouletteState g_roulette;

static int g_contextMenuTrack = -1;
static int g_vkContextMenuTrack = -1;
static std::string g_vkContextMenuId;
static int g_vkContextMenuAccountId = 0;

static int resolveVkContextMenuTrack() {
    if (g_vkContextMenuId.empty()) return -1;
    const int shelfAccount = ShelfSystem::vkAccountId();
    const int managerAccount = YandexMusicManager::instance().getVkAccountId();
    if (g_vkContextMenuAccountId > 0 &&
        ((shelfAccount > 0 && shelfAccount != g_vkContextMenuAccountId) ||
         (managerAccount > 0 && managerAccount != g_vkContextMenuAccountId))) {
        return -1;
    }
    const int idx = ShelfSystem::vkIndexForId(g_vkContextMenuId);
    auto& tracks = ShelfSystem::vkTracks();
    if (idx < 0 || idx >= static_cast<int>(tracks.size()) ||
        tracks[idx].id != g_vkContextMenuId) {
        return -1;
    }
    g_vkContextMenuTrack = idx;
    return idx;
}
bool g_showSettingsWindow = false;
float g_settingsAnimProgress = 0.0f;
bool g_miniLyricsEnabled = true;
bool g_edgeArrowsEnabled = true;
bool g_openVkOnStartup = false;
bool g_autostartEnabled = false;
bool g_minimizeToTray = false;
bool g_autoDownloadNext = false;
bool g_dontShowFirstDownloadHint = false;
float g_settingsButtonGlow = 0.0f;
static long long g_desktopShortcutPromptNextAt = 0;
enum class ShortcutPromptPhase { Hidden, Opening, Open, Confirmed, ClosingAccept, ClosingRemind };
static ShortcutPromptPhase g_shortcutPromptPhase = ShortcutPromptPhase::Hidden;
static float g_shortcutPromptAnim = 0.0f;
static float g_shortcutPromptConfirmT = 0.0f;
static float g_shortcutPromptCloseT = 0.0f;
static bool g_shortcutPromptPending = false;
static WNDPROC g_origWndProc = nullptr;

enum class PromptKind { Shortcut, FirstDownload, WinterWelcome };
static PromptKind g_promptKind = PromptKind::Shortcut;
static bool g_firstDownloadPromptChecked = false;
static bool g_winterWelcomeChecked = false;
static std::string g_firstDownloadPendingVkId;
static VkPlayReason g_firstDownloadPendingReason = VkPlayReason::UserClick;
static bool g_firstDownloadModalRequested = false;
static AudioEngine* g_shelfAudio = nullptr;
static int g_lastFrameW = 1280;
static int g_lastFrameH = 720;

static std::wstring readEnvironmentVariableW(const wchar_t* name) {
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return {};
    std::wstring value(needed, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), needed);
    if (written == 0 || written >= needed) return {};
    value.resize(written);
    return value;
}

static constexpr UINT kTrayCallbackMessage = WM_APP + 0x51;
static constexpr UINT kTrayMenuRestoreCommand = 0x5101;
static constexpr UINT kTrayMenuExitCommand = 0x5102;
static HWND g_trayWindow = nullptr;
static HICON g_trayIconHandle = nullptr;
static bool g_trayIconOwned = false;
static bool g_trayIconAdded = false;
static bool g_trayRestoreRequested = false;
static bool g_trayExitRequested = false;
static bool g_hideToTrayRequested = false;
static bool g_forceExitRequested = false;
static bool g_hiddenToTray = false;
static UINT g_taskbarCreatedMessage = 0;
static UINT g_instanceActivateMessage = 0;
static std::wstring g_instanceWindowPropName;
static bool g_instanceActivateRequested = false;

static HICON trayIconHandle() {
    if (g_trayIconHandle) return g_trayIconHandle;
    const fs::path iconFile = getExeDir() / L"jewelflow.ico";
    if (fs::exists(iconFile)) {
        g_trayIconHandle = static_cast<HICON>(LoadImageW(
            nullptr, iconFile.c_str(), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_LOADFROMFILE));
        g_trayIconOwned = g_trayIconHandle != nullptr;
    }
    if (!g_trayIconHandle) g_trayIconHandle = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    return g_trayIconHandle;
}

static void destroyTrayIconHandle() {
    if (g_trayIconHandle && g_trayIconOwned) DestroyIcon(g_trayIconHandle);
    g_trayIconHandle = nullptr;
    g_trayIconOwned = false;
}

static bool addTrayIcon(HWND hwnd) {
    if (!hwnd) return false;
    if (g_trayIconAdded) return true;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kTrayCallbackMessage;
    nid.hIcon = trayIconHandle();
    lstrcpynW(nid.szTip, L"JewelFlow Player", _countof(nid.szTip));
    if (!Shell_NotifyIconW(NIM_ADD, &nid)) {
        g_trayWindow = nullptr;
        g_trayIconAdded = false;
        AppLog("[Tray] Shell_NotifyIconW(NIM_ADD) failed");
        return false;
    }
    g_trayWindow = hwnd;
    g_trayIconAdded = true;
    return true;
}

static void removeTrayIcon() {
    if (g_trayIconAdded && g_trayWindow) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = g_trayWindow;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
    }
    g_trayIconAdded = false;
    g_trayWindow = nullptr;
}

static void showTrayContextMenu(HWND hwnd) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, kTrayMenuRestoreCommand, L"Открыть JewelFlow");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kTrayMenuExitCommand, L"Выход");
    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

static LRESULT CALLBACK CustomBorderlessWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    bool handled = false;
    LRESULT lr = SmtcManager::instance().handleWindowMessage(hwnd, msg, wParam, lParam, handled);
    if (handled) return lr;

    if (g_instanceActivateMessage != 0 && msg == g_instanceActivateMessage) {
        g_instanceActivateRequested = true;
        return 1;
    }
    if (msg == kTrayCallbackMessage) {
        if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
            g_trayRestoreRequested = true;
        } else if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
            showTrayContextMenu(hwnd);
        }
        return 0;
    }
    if (msg == WM_COMMAND) {
        const UINT command = LOWORD(wParam);
        if (command == kTrayMenuRestoreCommand) {
            g_trayRestoreRequested = true;
            return 0;
        }
        if (command == kTrayMenuExitCommand) {
            g_trayExitRequested = true;
            return 0;
        }
    }
    if (g_taskbarCreatedMessage != 0 && msg == g_taskbarCreatedMessage) {
        if (g_hiddenToTray || g_trayIconAdded) {
            g_trayIconAdded = false;
            g_trayWindow = nullptr;
            if (!addTrayIcon(hwnd) && g_hiddenToTray) {
                g_trayRestoreRequested = true;
            }
        }
        return 0;
    }

    if (msg == WM_NCCALCSIZE && wParam == TRUE) {
        NCCALCSIZE_PARAMS* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
        if (IsZoomed(hwnd)) {
            int frameX = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
            int frameY = GetSystemMetrics(SM_CYSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
            params->rgrc[0].left   += frameX;
            params->rgrc[0].top    += frameY;
            params->rgrc[0].right  -= frameX;
            params->rgrc[0].bottom -= frameY;
        }
        return 0;
    }
    return CallWindowProcW(g_origWndProc, hwnd, msg, wParam, lParam);
}

static void applyWindows11FrameStyle(HWND hwnd) {
    if (!hwnd) return;

    g_origWndProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(CustomBorderlessWndProc))
    );

    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    style |= (WS_THICKFRAME | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    SetWindowLongPtrW(hwnd, GWL_STYLE, style);

    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));

    DWORD cornerPref = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33, &cornerPref, sizeof(cornerPref));

    COLORREF borderCol = RGB(36, 40, 52);
    DwmSetWindowAttribute(hwnd, 34, &borderCol, sizeof(borderCol));

    BOOL transitionsDisabled = FALSE;
    DwmSetWindowAttribute(hwnd, 3, &transitionsDisabled, sizeof(transitionsDisabled));

    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}


static fs::path getSavedSettingsPath() {
    return fs::path(StoragePaths::layout().settingsFile);
}

static std::string g_notice;
double g_noticeUntil = 0.0;

void showNotice(std::string message) {
    g_notice = std::move(message);
    g_noticeUntil = glfwGetTime() + 5.0;
}


void saveSettingsToDisk(const AudioEngine& audio) {
    std::ostringstream out;
    out << "volume=" << audio.getVolume() << "\n";
    out << "shuffle=" << (g_isShuffle ? 1 : 0) << "\n";
    out << "loop=" << static_cast<int>(audio.getLoopMode()) << "\n";
    out << "lastTrack=" << g_activePlayingTrack << "\n";
    const std::wstring& lastPath = g_activePlayingTrack >= 0
        ? g_playlist[g_activePlayingTrack].widePath : g_pendingRestorePath;
    out << "lastTrackPath=" << MetadataParser::wideToUtf8(lastPath) << "\n";
    out << "aa=" << static_cast<int>(g_savedAAMode) << "\n";
    out << "maxFps=" << g_savedMaxFps << "\n";
    out << "debug=" << (g_showDebugOverlay ? 1 : 0) << "\n";
    out << "reflections=" << (g_savedReflections ? 1 : 0) << "\n";
    out << "boldFont=" << (g_boldInterfaceFont ? 1 : 0) << "\n";
    out << "parallax=" << (g_savedParallax ? 1 : 0) << "\n";
    out << "lightTheme=" << (g_lightTheme ? 1 : 0) << "\n";
    out << "winterOverride=" << g_winterThemeOverride << "\n";
    out << "winterOverrideBoundary=" << g_winterThemeOverrideBoundary << "\n";
    out << "winterWelcomeDontShow=" << (g_winterWelcomeDontShow ? 1 : 0) << "\n";
    out << "sortShelfByArtist=" << (g_sortShelfByArtist ? 1 : 0) << "\n";
    out << "crossfade=" << (audio.isCrossfadeEnabled() ? 1 : 0) << "\n";
    out << "audioEnhance=" << (audio.isAudioEnhanceEnabled() ? 1 : 0) << "\n";
    out << "volumeNormalization=" << (audio.isVolumeNormalizationEnabled() ? 1 : 0) << "\n";
    out << "miniKaraoke=" << (g_miniLyricsEnabled ? 1 : 0) << "\n";
    out << "edgeArrows=" << (g_edgeArrowsEnabled ? 1 : 0) << "\n";
    out << "openVkOnStartup=" << (g_openVkOnStartup ? 1 : 0) << "\n";
    out << "autostart=" << (g_autostartEnabled ? 1 : 0) << "\n";
    out << "minimizeToTray=" << (g_minimizeToTray ? 1 : 0) << "\n";
    out << "autoDownloadNext=" << (g_autoDownloadNext ? 1 : 0) << "\n";
    out << "firstDownloadHintDontShow=" << (g_dontShowFirstDownloadHint ? 1 : 0) << "\n";
    out << "shortcutPromptNextAt=" << g_desktopShortcutPromptNextAt << "\n";
    out << "mute=" << (audio.isMuted() ? 1 : 0) << "\n";
    if (!writeTextFileAtomic(getSavedSettingsPath(), out.str())) {
        showNotice("Не удалось сохранить настройки");
    }
}

struct AudioSettingsValues {
    std::optional<float> volume;
    std::optional<LoopMode> loopMode;
    std::optional<bool> crossfade;
    std::optional<bool> audioEnhance;
    std::optional<bool> volumeNormalization;
    std::optional<bool> muted;
};

static AudioSettingsValues readSettingsFromDisk() {
    AudioSettingsValues values;
    std::ifstream in(getSavedSettingsPath(), std::ios::binary);
    if (!in.is_open() && !StoragePaths::isIsolatedMode()) {
        in.open((getExeDir() / L"settings.cfg"), std::ios::binary);
    }
    if (!in.is_open()) return values;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        try {
            if (key == "volume") values.volume = std::stof(val);
            else if (key == "shuffle") g_isShuffle = (std::stoi(val) != 0);
            else if (key == "loop") {
                int lm = std::clamp(std::stoi(val), 0, 2);
                values.loopMode = static_cast<LoopMode>(lm);
            } else if (key == "lastTrack") {
                g_pendingRestoreTrack = std::stoi(val);
            } else if (key == "lastTrackPath") {
                g_pendingRestorePath = MetadataParser::utf8ToWide(val);
                g_hasSavedTrackPath = true;
            } else if (key == "aa") {
                int aa = std::clamp(std::stoi(val), 0, 2);
                g_savedAAMode = static_cast<AAMode>(aa);
            } else if (key == "maxFps") {
                int cap = std::stoi(val);
                g_savedMaxFps = (cap == 144 || cap == 120 || cap == 75 || cap == 60) ? cap : 0;
            } else if (key == "debug") {
                g_showDebugOverlay = (std::stoi(val) != 0);
            } else if (key == "reflections") {
                g_savedReflections = (std::stoi(val) != 0);
            } else if (key == "boldFont") {
                g_boldInterfaceFont = (std::stoi(val) != 0);
            } else if (key == "parallax") {
                g_savedParallax = (std::stoi(val) != 0);
            } else if (key == "lightTheme") {
                g_lightTheme = (val == "1");
            } else if (key == "winterOverride") {
                int v = std::stoi(val);
                g_winterThemeOverride = (v == 0 || v == 1) ? v : -1;
            } else if (key == "winterOverrideBoundary") {
                g_winterThemeOverrideBoundary = std::max(0, std::stoi(val));
            } else if (key == "winterWelcomeDontShow") {
                g_winterWelcomeDontShow = (std::stoi(val) != 0);
            } else if (key == "sortShelfByArtist") {
                g_sortShelfByArtist = (val == "1");
            } else if (key == "crossfade") {
                values.crossfade = (std::stoi(val) != 0);
            } else if (key == "audioEnhance" || key == "crystalizer" || key == "limiter") {
                values.audioEnhance = (std::stoi(val) != 0);
            } else if (key == "volumeNormalization") {
                values.volumeNormalization = (std::stoi(val) != 0);
            } else if (key == "miniKaraoke") {
                g_miniLyricsEnabled = (std::stoi(val) != 0);
            } else if (key == "edgeArrows") {
                g_edgeArrowsEnabled = (std::stoi(val) != 0);
            } else if (key == "openVkOnStartup") {
                g_openVkOnStartup = (std::stoi(val) != 0);
            } else if (key == "autostart") {
                g_autostartEnabled = (std::stoi(val) != 0);
            } else if (key == "minimizeToTray") {
                g_minimizeToTray = (std::stoi(val) != 0);
            } else if (key == "autoDownloadNext") {
                g_autoDownloadNext = (std::stoi(val) != 0);
            } else if (key == "firstDownloadHintDontShow") {
                g_dontShowFirstDownloadHint = (std::stoi(val) != 0);
            } else if (key == "shortcutPromptNextAt") {
                g_desktopShortcutPromptNextAt = std::stoll(val);
            } else if (key == "mute") {
                values.muted = (std::stoi(val) != 0);
            }
        } catch (...) {}
    }
    return values;
}

static void applyAudioSettings(AudioEngine& audio, const AudioSettingsValues& values) {
    if (values.volume) audio.setVolume(*values.volume);
    if (values.loopMode) audio.setLoopMode(*values.loopMode);
    if (values.crossfade) audio.setCrossfadeEnabled(*values.crossfade);
    if (values.audioEnhance) audio.setAudioEnhanceEnabled(*values.audioEnhance);
    if (values.volumeNormalization) audio.setVolumeNormalizationEnabled(*values.volumeNormalization);
    if (values.muted) audio.setMuted(*values.muted);
}

// Запускает фоновый автопоиск текста для трека (LRCLIB Synced -> LRCLIB Plain -> Genius)


static bool g_windowNeedsRedraw = false;

namespace {
struct OcclusionRectList {
    RECT rects[64];
    int count = 0;
};

struct OcclusionSearch {
    HWND target = nullptr;
    RECT targetRect{};
    OcclusionRectList uncovered;
    bool reachedTarget = false;
    bool fullyCovered = false;
    bool overflow = false;
};

bool windowVisibleFrameRect(HWND hwnd, RECT& out) {
    RECT rect{};
    if (!GetWindowRect(hwnd, &rect)) return false;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect)))) {
        // Use the visible DWM frame bounds instead of invisible resize borders.
    }
    if (rect.right <= rect.left || rect.bottom <= rect.top) return false;
    out = rect;
    return true;
}

bool windowIsCloaked(HWND hwnd) {
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

BOOL CALLBACK occlusionEnumProc(HWND hwnd, LPARAM lp) {
    OcclusionSearch& search = *reinterpret_cast<OcclusionSearch*>(lp);
    if (hwnd == search.target) {
        search.reachedTarget = true;
        return FALSE;
    }
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
    if ((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & (WS_EX_TRANSPARENT | WS_EX_LAYERED)) != 0) return TRUE;
    if (windowIsCloaked(hwnd)) return TRUE;
    RECT cover{};
    if (!windowVisibleFrameRect(hwnd, cover)) return TRUE;
    RECT intersection{};
    if (!IntersectRect(&intersection, &cover, &search.targetRect)) return TRUE;

    OcclusionRectList next;
    for (int i = 0; i < search.uncovered.count; ++i) {
        const RECT& current = search.uncovered.rects[i];
        RECT cut{};
        auto push = [&](const RECT& r) {
            if (r.right <= r.left || r.bottom <= r.top) return;
            if (next.count >= 64) {
                search.overflow = true;
                return;
            }
            next.rects[next.count++] = r;
        };
        if (!IntersectRect(&cut, &cover, &current)) {
            push(current);
            continue;
        }
        push(RECT{current.left, current.top, current.right, cut.top});
        push(RECT{current.left, cut.bottom, current.right, current.bottom});
        push(RECT{current.left, cut.top, cut.left, cut.bottom});
        push(RECT{cut.right, cut.top, current.right, cut.bottom});
        if (search.overflow) return FALSE;
    }
    search.uncovered = next;
    if (search.uncovered.count == 0) {
        search.fullyCovered = true;
        return FALSE;
    }
    return TRUE;
}

bool isWindowFullyOccluded(HWND hwnd) {
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    OcclusionSearch search;
    search.target = hwnd;
    if (!windowVisibleFrameRect(hwnd, search.targetRect)) return false;
    search.uncovered.rects[0] = search.targetRect;
    search.uncovered.count = 1;
    EnumWindows(occlusionEnumProc, reinterpret_cast<LPARAM>(&search));
    if (search.overflow) return false;
    return search.fullyCovered || (search.reachedTarget && search.uncovered.count == 0);
}
} // namespace

static bool g_windowOccluded = false;
static double g_lastOcclusionCheckTime = 0.0;

static void dropCallback(GLFWwindow*, int count, const char** paths) {
    g_windowNeedsRedraw = true;
    for (int i = 0; i < count; ++i) {
        std::wstring wp = MetadataParser::utf8ToWide(paths[i]);
        if (!wp.empty()) {
            addPathOrDirectory(fs::path(wp));
        }
    }
}

static void scrollCallback(GLFWwindow*, double xoffset, double yoffset) {
    if (g_sliderDragging || ShelfSystem::overviewOpen()) return;
    if (!ImGui::GetIO().WantCaptureMouse && !g_roulette.active && !g_lyricsInspectMode) {
        float delta = (std::abs(xoffset) > std::abs(yoffset)) ? -static_cast<float>(xoffset) : static_cast<float>(yoffset);
        auto& visible = ShelfSystem::activeVisibleIndices();
        float& target = ShelfSystem::activeTargetScroll();
        // Плавный и информативный скролл: 1 щелчок колеса = 2 трека (0.42f)
        g_edgeScrollJumpActive = false;
        cancelFocusScroll();
        target -= delta * (kSpacing * 2.0f);
        if (!visible.empty()) {
            float maxScroll = (std::max)(0.0f, (static_cast<float>(visible.size()) - 1.0f) * kSpacing);
            const float overscroll = kSpacing * 1.5f;
            target = std::clamp(target, -overscroll, maxScroll + overscroll);
        }
        g_lastScrollTime = glfwGetTime();
        ShelfSystem::notifyVkUserScroll();
    }
}

std::string formatTime(float seconds) {
    if (seconds < 0.0f || std::isnan(seconds)) seconds = 0.0f;
    int total = static_cast<int>(seconds);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%d:%02d", total / 60, total % 60);
    return buf;
}

std::string truncateUtf8(const std::string& str, size_t maxCodepoints) {
    size_t cpCount = 0;
    size_t byteIdx = 0;
    while (byteIdx < str.size()) {
        if (cpCount == maxCodepoints) {
            return str.substr(0, byteIdx) + "...";
        }
        unsigned char c = static_cast<unsigned char>(str[byteIdx]);
        size_t charLen = 1;
        if ((c & 0x80) == 0x00) charLen = 1;
        else if ((c & 0xE0) == 0xC0) charLen = 2;
        else if ((c & 0xF0) == 0xE0) charLen = 3;
        else if ((c & 0xF8) == 0xF0) charLen = 4;

        if (byteIdx + charLen > str.size()) break;
        byteIdx += charLen;
        cpCount++;
    }
    return str;
}

static void focusLocalTrackOnShelf(int trackIdx, const std::vector<int>& visibleIndices) {
    for (size_t slot = 0; slot < visibleIndices.size(); ++slot) {
        if (visibleIndices[slot] == trackIdx) {
            const float desired = static_cast<float>(slot) * kSpacing - 0.55f;
            const float maxScroll = (std::max)(0.0f, (static_cast<float>(visibleIndices.size()) - 1.0f) * kSpacing);
            const float target = std::clamp(desired, 0.0f, maxScroll);
            if (g_focusScrollActive && std::abs(g_focusScrollTo - target) < 0.0005f) break;
            const float distance = std::abs(target - g_shelfScroll);
            if (distance < 0.0005f && std::abs(target - g_targetScroll) < 0.0005f) {
                g_focusScrollActive = false;
                g_targetScroll = target;
                break;
            }
            g_edgeScrollJumpActive = false;
            g_focusScrollActive = true;
            g_focusScrollFrom = g_shelfScroll;
            g_focusScrollTo = target;
            g_focusScrollElapsed = 0.0f;
            g_focusScrollDuration = std::clamp(0.28f + distance * 0.032f, 0.30f, 0.48f);
            g_targetScroll = target;
            break;
        }
    }
}

static void focusVkTrackOnShelf(int vkIndex) {
    auto& visible = ShelfSystem::vkVisibleIndices();
    for (size_t slot = 0; slot < visible.size(); ++slot) {
        if (visible[slot] == vkIndex) {
            const float desired = static_cast<float>(slot) * kSpacing - 0.55f;
            const float maxScroll = (std::max)(0.0f, (static_cast<float>(visible.size()) - 1.0f) * kSpacing);
            const float target = std::clamp(desired, 0.0f, maxScroll);
            float& scroll = ShelfSystem::vkShelfScroll();
            float& targetRef = ShelfSystem::vkTargetScroll();
            if (g_focusScrollActive && std::abs(g_focusScrollTo - target) < 0.0005f) break;
            const float distance = std::abs(target - scroll);
            if (distance < 0.0005f && std::abs(target - targetRef) < 0.0005f) {
                g_focusScrollActive = false;
                targetRef = target;
                break;
            }
            g_edgeScrollJumpActive = false;
            g_focusScrollActive = true;
            g_focusScrollFrom = scroll;
            g_focusScrollTo = target;
            g_focusScrollElapsed = 0.0f;
            g_focusScrollDuration = std::clamp(0.28f + distance * 0.032f, 0.30f, 0.48f);
            targetRef = target;
            break;
        }
    }
}

void focusTrackOnShelf(int trackIdx, const std::vector<int>& visibleIndices) {
    if (ShelfSystem::vkActive()) {
        const int vkIdx = ShelfSystem::vkIndexForLocalTrack(trackIdx);
        if (vkIdx >= 0) focusVkTrackOnShelf(vkIdx);
        return;
    }
    focusLocalTrackOnShelf(trackIdx, visibleIndices);
}

static void playDownloadedVkTrack(int vkIndex, int localIndex) {
    ShelfSystem::setQueueSource(PlaybackQueueSource::Vk);
    if (ShelfSystem::vkActive()) ShelfSystem::vkSelectedTrack() = vkIndex;
    if (!g_shelfAudio) return;
    if (playbackNavigationIndex() == localIndex) {
        togglePlayback(*g_shelfAudio, localIndex);
        if (ShelfSystem::vkActive()) focusVkTrackOnShelf(vkIndex);
    } else if (requestTrackPlayback(localIndex, *g_shelfAudio)) {
        if (ShelfSystem::vkActive()) focusVkTrackOnShelf(vkIndex);
    }
}

static void cancelVkDownloadsForReplacement(const std::string& keepId, bool cancelUser) {
    if (cancelUser) {
        const std::string prev = ShelfSystem::activeUserPlayDownload();
        if (!prev.empty() && prev != keepId) {
            ShelfSystem::cancelVkDownloadIntent(prev);
            YandexMusicManager::instance().cancelDownloadAsync(prev);
        }
    }
    for (const auto& autoId : ShelfSystem::activeAutoPrefetchDownloads()) {
        if (autoId == keepId) continue;
        ShelfSystem::cancelVkDownloadIntent(autoId);
        YandexMusicManager::instance().cancelDownloadAsync(autoId);
    }
}

static void startVkPlayByIndex(int vkIndex, VkPlayReason reason) {
    auto& tracks = ShelfSystem::vkTracks();
    if (vkIndex < 0 || vkIndex >= static_cast<int>(tracks.size())) return;
    const std::string id = tracks[vkIndex].id;
    int localIndex = -1;
    if (ShelfSystem::vkTrackDownloaded(id, &localIndex)) {
        playDownloadedVkTrack(vkIndex, localIndex);
        return;
    }
    const bool manual = reason != VkPlayReason::AutoNext;
    cancelVkDownloadsForReplacement(id, manual);
    const auto existing = ShelfSystem::findVkDownloadIntent(id);
    const int progress = YandexMusicManager::instance().downloadProgress(id);
    const bool alreadyActive = existing.seq != 0 || progress != -2;
    const uint64_t seq = ShelfSystem::nextInteractionSeq();
    ShelfSystem::beginVkDownloadIntent(id, vkIndex, true, manual, false, seq);
    if (alreadyActive) return;
    YmTrack track;
    track.id = id;
    track.title = tracks[vkIndex].title;
    track.artist = tracks[vkIndex].artist;
    track.album = tracks[vkIndex].album;
    track.duration = tracks[vkIndex].duration;
    ShelfSystem::noteAudioDownloadRequest();
    YandexMusicManager::instance().downloadTrackAsync(track, seq);
}

namespace ShelfSystem {
void requestVkPlayback(int vkIndex, VkPlayReason reason) {
    auto& tracks = vkTracks();
    if (vkIndex < 0 || vkIndex >= static_cast<int>(tracks.size())) return;
    if (g_shortcutPromptPhase != ShortcutPromptPhase::Hidden) return;
    const std::string id = tracks[vkIndex].id;
    int localIndex = -1;
    if (vkTrackDownloaded(id, &localIndex)) {
        playDownloadedVkTrack(vkIndex, localIndex);
        return;
    }
    const bool manual = reason != VkPlayReason::AutoNext;
    if (manual && !g_dontShowFirstDownloadHint) {
        g_firstDownloadPendingVkId = id;
        g_firstDownloadPendingReason = reason;
        g_firstDownloadPromptChecked = false;
        g_promptKind = PromptKind::FirstDownload;
        g_shortcutPromptPhase = ShortcutPromptPhase::Opening;
        g_shortcutPromptAnim = 0.0f;
        g_shortcutPromptConfirmT = 0.0f;
        g_shortcutPromptCloseT = 0.0f;
        g_firstDownloadModalRequested = false;
        return;
    }
    startVkPlayByIndex(vkIndex, reason);
}

void focusPlayingTrackOnCorrespondingShelf() {
    int localIndex = playbackNavigationIndex();
    if (localIndex < 0) localIndex = g_activePlayingTrack;
    if (localIndex < 0 || localIndex >= static_cast<int>(g_playlist.size())) return;
    if (queueSource() == PlaybackQueueSource::Vk) {
        const int vkIndex = vkIndexForLocalTrack(localIndex);
        ShelfSystem::setActiveShelf(ShelfKind::Vk);
        if (vkIndex >= 0) {
            const auto& vis = ShelfSystem::vkVisibleIndices();
            if (std::find(vis.begin(), vis.end(), vkIndex) == vis.end()) {
                if (g_searchQuery[0] != '\0') {
                    g_searchQuery[0] = '\0';
                }
                ShelfSystem::rebuildVkVisible("");
            }
            ShelfSystem::vkSelectedTrack() = vkIndex;
            focusVkTrackOnShelf(vkIndex);
        }
    } else {
        ShelfSystem::setActiveShelf(ShelfKind::Local);
        if (std::find(g_visibleIndices.begin(), g_visibleIndices.end(), localIndex) == g_visibleIndices.end()) {
            if (g_searchQuery[0] != '\0') {
                g_searchQuery[0] = '\0';
                g_searchDirty = true;
                g_lastSearchQuery.clear();
                g_lastSearchSource = SearchSource::Local;
            }
            rebuildVisibleIndicesIfNeeded();
        }
        g_selectedTrack = localIndex;
        focusLocalTrackOnShelf(localIndex, g_visibleIndices);
    }
}
} // namespace ShelfSystem


static void drawShelfOverviewOverlay(int w, int h, double now, double& lastActiveTime,
                                     float themeEase, const glm::vec3& accent,
                                     Renderer& renderer,
                                     const Renderer::ShelfRowView& localRow,
                                     const Renderer::ShelfRowView& vkRow,
                                     const ShelfSystem::OverviewPose& pose,
                                     float topBarY, float topBarH) {
    (void)themeEase;
    if (!ShelfSystem::overviewOpen() && pose.labelAlpha <= 0.001f) return;
    const float uiScale = std::clamp(std::min(static_cast<float>(w) / 1380.0f,
                                               static_cast<float>(h) / 800.0f), 1.0f, 1.12f);
    ImFont* titleFont = nullptr;
    if (uiScale >= 1.12f && g_fontTitleMed) titleFont = g_fontTitleMed;
    else if (g_fontTitleBold) titleFont = g_fontTitleBold;
    else if (g_fontTitleMed) titleFont = g_fontTitleMed;
    else titleFont = ImGui::GetFont();
    ImFont* bodyFont = g_fontMain ? g_fontMain : ImGui::GetFont();
    const float titleSize = titleFont->FontSize;
    const float subSize = bodyFont->FontSize;
    const auto summaries = ShelfSystem::shelfSummaries();
    const ImVec4 ink = ImLerp(ImVec4(0.96f, 0.98f, 1.0f, 1.0f), ImVec4(0.14f, 0.17f, 0.22f, 1.0f), themeEase);
    const ImVec4 muted = ImLerp(ImVec4(0.66f, 0.71f, 0.81f, 1.0f), ImVec4(0.35f, 0.39f, 0.46f, 1.0f), themeEase);
    const ImVec4 accent4(accent.r, accent.g, accent.b, 1.0f);
    const float alpha = std::clamp(pose.labelAlpha, 0.0f, 1.0f);

    struct RowLabel {
        const char* title = nullptr;
        std::string counts;
        float titleW = 0.0f;
        float subW = 0.0f;
        float labelX = 0.0f;
        float titleY = 0.0f;
        float subY = 0.0f;
        float blockBottom = 0.0f;
        ImVec4 labelRect;
        ImVec4 rowRect;
        float highlight = 0.0f;
    };
    RowLabel labels[2];
    const Renderer::ShelfRowView* rows[2] = {&localRow, &vkRow};
    const float minTitleY = topBarY + topBarH + 8.0f * uiScale;
    for (int i = 0; i < 2; ++i) {
        const auto& info = summaries[static_cast<size_t>(i)];
        RowLabel& lab = labels[i];
        lab.title = i == 0 ? "Локальная медиатека" : "Музыка VK";
        std::string counts = std::to_string(info.count) + " треков";
        if (i == 1) {
            if (info.downloadedCount > 0) counts += " · " + std::to_string(info.downloadedCount) + " скачано";
            if (ShelfSystem::vkHasMore() && info.count > 0) counts += " · загружено частично";
        } else if (info.downloadedCount > 0) {
            counts += " · " + std::to_string(info.downloadedCount) + " из VK";
        }
        lab.counts = std::move(counts);
        lab.titleW = titleFont->CalcTextSizeA(titleSize, FLT_MAX, 0.0f, lab.title).x;
        lab.subW = bodyFont->CalcTextSizeA(subSize, FLT_MAX, 0.0f, lab.counts.c_str()).x;
        const float approxTopY = renderer.getRowTopScreenY(rows[i]->rowY, rows[i]->pushZ);
        glm::vec4 rowRect = renderer.getRowScreenRect(*rows[i]);
        if (rowRect.z <= rowRect.x + 1.0f || rowRect.w <= rowRect.y + 1.0f) {
            rowRect = glm::vec4(24.0f * uiScale, approxTopY - 16.0f * uiScale,
                                static_cast<float>(w) - 24.0f * uiScale,
                                approxTopY + 220.0f * uiScale);
        }
        const float rowTopY = rowRect.y;
        const float labelGap = 16.0f * uiScale;
        float titleY = rowTopY - titleSize - labelGap;
        const float maxTitleY = std::max(minTitleY, static_cast<float>(h) - titleSize - 12.0f * uiScale);
        titleY = std::clamp(titleY, minTitleY, maxTitleY);
        lab.titleY = std::round(titleY);
        lab.subY = std::round(lab.titleY + titleFont->Ascent - bodyFont->Ascent);
        const float totalW = lab.titleW + 14.0f * uiScale + lab.subW;
        lab.labelX = std::round((static_cast<float>(w) - totalW) * 0.5f);
        lab.labelRect = ImVec4(lab.labelX - 10.0f * uiScale, lab.titleY - 4.0f * uiScale,
                               lab.labelX + totalW + 10.0f * uiScale,
                               lab.titleY + titleSize + 6.0f * uiScale);
        lab.rowRect = ImVec4(rowRect.x - 4.0f, rowRect.y - 4.0f, rowRect.z + 4.0f, rowRect.w + 8.0f);
        const float boxH = std::max(1.0f, rowRect.w - rowRect.y);
        lab.blockBottom = std::max(lab.labelRect.w, rowRect.w + boxH * 0.24f) + 6.0f * uiScale;
        lab.highlight = i == 0 ? pose.localHighlight : pose.vkHighlight;
    }

    const bool canInteract = ShelfSystem::overviewOpen() && pose.acceptingRowInput &&
        g_shortcutPromptPhase == ShortcutPromptPhase::Hidden &&
        !g_showSettingsWindow && !g_showTrackEditor && !g_showHotkeysDialog;
    const float topSafe = topBarY + topBarH + 2.0f * uiScale;
    const float bottomSafe = std::max(topSafe + 40.0f, static_cast<float>(h) - 112.0f * uiScale);
    // Stable split between shelves: computed from resting geometry only (push/hover
    // animation must never move the hit boundary under the cursor).
    Renderer::ShelfRowView restLocal = localRow;
    Renderer::ShelfRowView restVk = vkRow;
    restLocal.pushZ = 0.0f;
    restLocal.hoverWeights = nullptr;
    restVk.pushZ = 0.0f;
    restVk.hoverWeights = nullptr;
    const glm::vec4 restLocalRect = renderer.getRowScreenRect(restLocal);
    const glm::vec4 restVkRect = renderer.getRowScreenRect(restVk);
    float splitY = 0.0f;
    if (restLocalRect.w > restLocalRect.y + 1.0f && restVkRect.z > restVkRect.x + 1.0f) {
        splitY = (restLocalRect.w + restVkRect.y) * 0.5f;
    } else {
        splitY = (labels[0].titleY + labels[1].titleY) * 0.5f + titleSize * 0.5f;
    }
    splitY = std::clamp(splitY, topSafe + 12.0f * uiScale, std::max(topSafe + 13.0f * uiScale, bottomSafe - 12.0f * uiScale));
    if (ShelfSystem::overviewOpen()) {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        int hoverRow = -1;
        if (canInteract && ImGui::IsMousePosValid(&mouse) && !ImGui::GetIO().WantCaptureMouse) {
            if (mouse.x >= 0.0f && mouse.x <= static_cast<float>(w) &&
                mouse.y >= topSafe && mouse.y <= bottomSafe) {
                const float deadBand = 14.0f * uiScale;
                if (pose.hoverRow == 0 && mouse.y <= splitY + deadBand) hoverRow = 0;
                else if (pose.hoverRow == 1 && mouse.y >= splitY - deadBand) hoverRow = 1;
                else hoverRow = mouse.y < splitY ? 0 : 1;
            }
        }
        if (pose.acceptingRowInput) {
            if (hoverRow != pose.hoverRow) ShelfSystem::setOverviewHoverRow(hoverRow);
            if (hoverRow >= 0 && canInteract) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    ShelfSystem::selectOverviewRow(hoverRow);
                    lastActiveTime = now;
                }
            }
        }
    }

    if (alpha <= 0.001f) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    for (int i = 0; i < 2; ++i) {
        const RowLabel& lab = labels[i];
        const ImVec4 titleCol = ImLerp(ink, accent4, std::clamp(lab.highlight, 0.0f, 1.0f) * 0.92f);
        const float slide = (1.0f - alpha) * -12.0f * uiScale;
        const float textX = std::round(lab.labelX + slide);
        if (themeEase < 0.5f) {
            dl->AddText(titleFont, titleSize, ImVec2(textX + 1.0f, lab.titleY + 1.0f),
                        ImGui::ColorConvertFloat4ToU32(ImVec4(0.0f, 0.0f, 0.0f, 0.32f * alpha)), lab.title);
        }
        dl->AddText(titleFont, titleSize, ImVec2(textX, lab.titleY),
                    ImGui::ColorConvertFloat4ToU32(ImVec4(titleCol.x, titleCol.y, titleCol.z, alpha)), lab.title);
        const float subX = std::round(textX + lab.titleW + 14.0f * uiScale);
        dl->AddText(bodyFont, subSize, ImVec2(subX, lab.subY),
                    ImGui::ColorConvertFloat4ToU32(ImVec4(muted.x, muted.y, muted.z, 0.82f * alpha)),
                    lab.counts.c_str());
        if (lab.highlight > 0.001f) {
            const float lineW = lab.titleW * (0.18f + 0.82f * std::clamp(lab.highlight, 0.0f, 1.0f));
            const float lineY = std::round(lab.titleY + titleSize + 2.0f * uiScale);
            dl->AddRectFilled(ImVec2(textX, lineY), ImVec2(textX + lineW, lineY + 2.0f * uiScale),
                              ImGui::ColorConvertFloat4ToU32(ImVec4(accent4.x, accent4.y, accent4.z,
                                                                   0.82f * alpha * std::clamp(lab.highlight, 0.0f, 1.0f))),
                              1.0f * uiScale);
        }
    }
}

struct VkShelfMenuState {
    std::string headline;
    std::string detail;
    bool authOk = false;
    bool wantSync = false;
    bool wantFull = false;
    bool wantStop = false;
    bool wantRetry = false;
    bool wantLoad = false;
    bool wantSettings = false;
};

static VkShelfMenuState buildVkShelfMenuState(double now) {
    VkShelfMenuState st;
    auto& ym = YandexMusicManager::instance();
    st.authOk = ym.isVkAuthenticated() && !ym.isVkSessionExpired() &&
                !ShelfSystem::vkSessionExpired() && !ShelfSystem::vkAuthRequired();
    if (!st.authOk) {
        st.headline = ym.isVkSessionExpired()
            ? "Сессия VK истекла — войдите в аккаунт повторно"
            : "Войдите в аккаунт VK в настройках, чтобы открыть библиотеку";
        st.wantSettings = true;
        return st;
    }
    if (!ShelfSystem::vkLibraryLoaded()) {
        if (ShelfSystem::vkNeedsFullSync()) {
            st.headline = "Нет локального кэша VK";
            st.detail = "Требуется ручная полная сверка библиотеки";
            st.wantFull = true;
        } else if (ShelfSystem::vkLibraryLoading()) {
            st.headline = "Музыка VK";
            st.detail = "Загружаем библиотеку VK…";
        } else if (!ShelfSystem::vkErrorMessage().empty()) {
            st.headline = "Не удалось загрузить библиотеку VK";
            st.detail = truncateUtf8(ShelfSystem::vkErrorMessage(), 64);
            st.wantRetry = true;
        } else {
            st.headline = "Музыка VK";
            st.wantLoad = ShelfSystem::vkManualLoadRequired() || ShelfSystem::startupCacheOnly();
            if (!st.wantLoad) st.detail = "Библиотека VK ещё не загружена";
        }
        return st;
    }
    const int loaded = ShelfSystem::vkLoadedCount();
    const int total = ShelfSystem::vkTotal();
    const auto trackWord = [](int count) {
        const int mod100 = count % 100;
        const int mod10 = count % 10;
        if (mod100 >= 11 && mod100 <= 14) return "треков";
        if (mod10 == 1) return "трек";
        if (mod10 >= 2 && mod10 <= 4) return "трека";
        return "треков";
    };
    st.headline = std::to_string(loaded);
    if (total >= 0 && total != loaded) {
        st.headline += " из " + std::to_string(total) + " треков";
    } else {
        st.headline += std::string(" ") + trackWord(loaded);
    }
    const auto summaries = ShelfSystem::shelfSummaries();
    if (summaries.size() > 1 && summaries[1].downloadedCount > 0) {
        st.headline += " · " + std::to_string(summaries[1].downloadedCount) + " скачано";
    }
    if (ShelfSystem::vkSyncing()) {
        st.detail = "Синхронизация…";
        st.wantStop = true;
    } else if (ShelfSystem::vkNeedsFullSync()) {
        st.detail = "Требуется полная сверка";
        st.wantFull = true;
    } else {
        st.wantSync = true;
        st.wantFull = true;
    }
    if (g_searchSource == SearchSource::Local && g_searchQuery[0] != '\0' &&
        (ShelfSystem::vkHasMore() || !ShelfSystem::vkLibraryComplete())) {
        if (!st.detail.empty()) st.detail += " · ";
        st.detail += "поиск по загруженной части";
    }
    const double cooldown = ShelfSystem::vkCooldownRemaining(now);
    if (cooldown > 0.0) {
        if (!st.detail.empty()) st.detail += " · ";
        st.detail += "повторите через " + std::to_string(static_cast<int>(std::ceil(cooldown))) + " с";
    } else if (!ShelfSystem::vkErrorMessage().empty() && st.authOk) {
        if (!st.detail.empty()) st.detail += " · ";
        st.detail += truncateUtf8(ShelfSystem::vkErrorMessage(), 48);
        if (!ShelfSystem::vkStopped() && !ShelfSystem::vkAuthRequired() &&
            !ShelfSystem::vkSessionExpired() && !ShelfSystem::vkNeedsFullSync()) {
            st.wantRetry = true;
        }
    }
    return st;
}

static void drawVkEmptyHint(int w, int h, float themeEase) {
    if (!ShelfSystem::vkActive() || !ShelfSystem::activeVisibleIndices().empty() ||
        ShelfSystem::overviewOpen() || g_showSettingsWindow || g_shortcutPromptPhase != ShortcutPromptPhase::Hidden) return;
    auto& ym = YandexMusicManager::instance();
    const char* mainText = nullptr;
    const char* subText = nullptr;
    if (!ym.isVkAuthenticated() || ym.isVkSessionExpired() ||
        ShelfSystem::vkSessionExpired() || ShelfSystem::vkAuthRequired()) {
        mainText = (ym.isVkSessionExpired() || ShelfSystem::vkSessionExpired() ||
                    ShelfSystem::vkAuthRequired()) ? "Сессия VK истекла" : "Войдите в аккаунт VK";
        subText = "Настройки → Аккаунты";
    } else if (ShelfSystem::vkLibraryLoading()) {
        mainText = "Загружаем библиотеку VK…";
    } else if (ShelfSystem::vkNeedsFullSync() && ShelfSystem::vkLoadedCount() == 0) {
        mainText = "Нет локального кэша VK";
        subText = "ПКМ по полке → полная сверка библиотеки";
    } else if (!ShelfSystem::vkErrorMessage().empty() && ShelfSystem::vkLoadedCount() == 0) {
        mainText = "Не удалось загрузить библиотеку VK";
        subText = "Проверьте подключение или повторите попытку";
    } else if (!ShelfSystem::vkLibraryLoaded()) {
        if (ShelfSystem::startupCacheOnly() || ShelfSystem::vkManualLoadRequired()) {
            mainText = "Нет локального кэша VK";
            subText = "Нажмите ПКМ по полке, чтобы открыть меню";
        } else {
            mainText = "Музыка VK";
            subText = "Откройте полку, чтобы загрузить добавленные треки";
        }
    } else if (ShelfSystem::vkLoadedCount() == 0) {
        mainText = "В библиотеке VK пока нет добавленных треков";
    } else if (g_searchQuery[0] != '\0' && g_searchSource == SearchSource::Local) {
        mainText = "Ничего не найдено на полке VK";
        subText = "Поиск идёт по загруженной части библиотеки";
    }
    if (!mainText) return;
    ImFont* titleFont = g_fontMainMed ? g_fontMainMed : ImGui::GetFont();
    ImFont* bodyFont = g_fontMain ? g_fontMain : ImGui::GetFont();
    const ImVec4 ink = ImLerp(ImVec4(0.93f, 0.95f, 0.99f, 1.0f), ImVec4(0.15f, 0.18f, 0.24f, 1.0f), themeEase);
    const ImVec4 muted = ImLerp(ImVec4(0.64f, 0.69f, 0.79f, 1.0f), ImVec4(0.36f, 0.40f, 0.47f, 1.0f), themeEase);
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize, ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::Begin("##VkEmptyHintLayer", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                 ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float titleSize = titleFont->FontSize;
    const ImVec2 ts = titleFont->CalcTextSizeA(titleSize, FLT_MAX, 0.0f, mainText);
    const float cy = static_cast<float>(h) * 0.42f;
    dl->AddText(titleFont, titleSize,
                ImVec2(std::round((w - ts.x) * 0.5f), std::round(cy)),
                ImGui::ColorConvertFloat4ToU32(ink), mainText);
    if (subText) {
        const float bodySize = bodyFont->FontSize;
        const ImVec2 ss = bodyFont->CalcTextSizeA(bodySize, FLT_MAX, 0.0f, subText);
        dl->AddText(bodyFont, bodySize,
                    ImVec2(std::round((w - ss.x) * 0.5f), std::round(cy + ts.y + 8.0f)),
                    ImGui::ColorConvertFloat4ToU32(muted), subText);
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

static void drawVkHoverTooltip(int w, int h, double now, float themeEase, int hoverIndex,
                               Renderer& renderer) {
    if (!ShelfSystem::vkActive() || ShelfSystem::overviewOpen() || hoverIndex < 0 ||
        hoverIndex >= static_cast<int>(ShelfSystem::vkTracks().size()) ||
        g_shortcutPromptPhase != ShortcutPromptPhase::Hidden) return;
    auto& visible = ShelfSystem::vkVisibleIndices();
    int slot = -1;
    auto itVis = std::find(visible.begin(), visible.end(), hoverIndex);
    if (itVis != visible.end()) {
        slot = static_cast<int>(std::distance(visible.begin(), itVis));
    }
    if (slot < 0) return;
    auto& tracks = ShelfSystem::vkTracks();
    const auto& tr = tracks[hoverIndex];
    const auto& weights = ShelfSystem::vkHoverWeights();
    const float weight = (hoverIndex < static_cast<int>(weights.size()))
        ? std::clamp(weights[hoverIndex], 0.0f, 1.0f) : 0.0f;
    if (weight <= 0.02f) return;
    const glm::vec2 anchor = renderer.getBoxBottomScreenPos(slot, weight, ShelfSystem::vkShelfScroll());
    std::string titleText = truncateUtf8(tr.title, 34);
    std::string artistText = truncateUtf8(tr.artist, 38);
    int localIndex = -1;
    std::string statusText;
    if (ShelfSystem::vkTrackDownloaded(tr.id, &localIndex)) {
        statusText = "Скачано · доступно офлайн";
    } else if (ShelfSystem::vkTrackDownloading(tr.id)) {
        const int progress = YandexMusicManager::instance().downloadProgress(tr.id);
        statusText = progress >= 0 ? "Загрузка… " + std::to_string(progress) + "%" : "Загрузка…";
    } else {
        statusText = "Не скачано · нажмите, чтобы скачать";
    }
    ImFont* bodyFont = g_fontMain ? g_fontMain : ImGui::GetFont();
    ImFont* statusFont = g_fontUiSmallBold ? g_fontUiSmallBold : bodyFont;
    const float bodySize = bodyFont->FontSize;
    const float statusSize = statusFont->FontSize;
    const ImVec2 tsz = bodyFont->CalcTextSizeA(bodySize, FLT_MAX, 0.0f, titleText.c_str());
    const ImVec2 asz = bodyFont->CalcTextSizeA(bodySize, FLT_MAX, 0.0f, artistText.c_str());
    const ImVec2 ssz = statusFont->CalcTextSizeA(statusSize, FLT_MAX, 0.0f, statusText.c_str());
    const float popupW = std::clamp(std::max({tsz.x, asz.x, ssz.x}) + 34.0f, 170.0f, 390.0f);
    const float lineGap = 2.0f;
    const float totalTextH = bodySize + lineGap + bodySize + lineGap + 2.0f + statusSize;
    const float popupH = totalTextH + 12.0f;
    const float popX = std::clamp(anchor.x - popupW * 0.5f, 16.0f, static_cast<float>(w) - popupW - 16.0f);
    const float popY = std::min(static_cast<float>(h) - popupH - 12.0f,
                                anchor.y + 18.0f + (1.0f - weight) * 10.0f);
    ImGui::SetNextWindowPos(ImVec2(popX, popY), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(popupW, popupH), ImGuiCond_Always);
    const glm::vec3 accent3 = tr.render.accentColor;
    const auto surfaceLight = [&](float x, float y) {
        if (themeEase == 0.0f || themeEase == 1.0f) return themeEase;
        const float distance = std::hypot(x - w * 0.5f, y - h * 0.5f) / std::hypot(w * 0.5f, h * 0.5f);
        const float radius = -0.14f + 1.28f * themeEase;
        return 1.0f - Animation::smoothStep(std::clamp((distance - radius + 0.14f) / 0.28f, 0.0f, 1.0f));
    };
    const float boxHintLight = surfaceLight(popX + popupW * 0.5f, popY + popupH * 0.5f);
    const float fade = std::clamp(weight, 0.0f, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(boxHintLight, fade, true));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(accent3.r, accent3.g, accent3.b, 0.45f * fade));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16.0f);
    ImGui::Begin("##VkBoxStatusTooltip", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);
    const float startY = (popupH - totalTextH) * 0.5f;
    const ImVec4 ink = ImLerp(ImVec4(0.98f, 0.99f, 1.0f, fade), ImVec4(0.16f, 0.18f, 0.22f, fade), boxHintLight);
    const ImVec4 muted = ImLerp(ImVec4(0.68f, 0.74f, 0.84f, fade), ImVec4(0.30f, 0.34f, 0.41f, fade), boxHintLight);
    const ImVec4 statusInk = ImLerp(ImVec4(0.78f, 0.87f, 1.0f, fade), ImVec4(0.18f, 0.28f, 0.44f, fade), boxHintLight);
    ImGui::PushFont(bodyFont);
    ImGui::SetCursorPos(ImVec2((popupW - tsz.x) * 0.5f, startY));
    ImGui::TextColored(ink, "%s", titleText.c_str());
    ImGui::SetCursorPos(ImVec2((popupW - asz.x) * 0.5f, startY + bodySize + lineGap));
    ImGui::TextColored(muted, "%s", artistText.c_str());
    ImGui::PopFont();
    ImGui::PushFont(statusFont);
    ImGui::SetCursorPos(ImVec2((popupW - ssz.x) * 0.5f, startY + bodySize * 2.0f + lineGap * 2.0f + 2.0f));
    ImGui::TextColored(statusInk, "%s", statusText.c_str());
    ImGui::PopFont();
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    (void)now;
}

// ------------------ РЕНДЕР ДЕБАГ-МОНИТОРА ПРОИЗВОДИТЕЛЬНОСТИ ------------------
enum class FrameRate { Paused = 4, Standard = 30, Panel = 60, Active = 120 };

static void renderDebugOverlay(FrameRate frameRate, double targetFps, const glm::vec3& accentColor, int windowW, int windowH) {
    if (!g_showDebugOverlay) return;
    const bool isActivelyAnimating = frameRate == FrameRate::Active;

    if (g_debugOverlayFirstOpen) {
        const float x = (std::max)(16.0f, static_cast<float>(windowW) - 258.0f);
        ImGui::SetNextWindowPos(ImVec2(x, 72.0f), ImGuiCond_Appearing);
        g_debugOverlayFirstOpen = false;
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(246.0f, 0.0f), ImVec2(246.0f, FLT_MAX));

    ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(0.0f, 1.0f, true));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(accentColor.r, accentColor.g, accentColor.b, 0.35f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.96f, 0.99f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 5.0f));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                                   ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##JewelFlowDebug", nullptr, flags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 cp = ImGui::GetCursorScreenPos();

        const ImVec4 dotCol = isActivelyAnimating
            ? ImVec4(0.20f, 0.88f, 0.55f, 1.0f)
            : ImVec4(0.42f, 0.58f, 0.88f, 0.85f);
        dl->AddCircleFilled(ImVec2(cp.x + 4.0f, cp.y + 8.0f), 4.0f, ImColor(dotCol));

        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 13.0f);
        ImGui::TextColored(ImVec4(0.92f, 0.95f, 1.0f, 1.0f), "JewelFlow");
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(accentColor.r, accentColor.g, accentColor.b, 1.0f), "v%s", JEWELFLOW_VERSION);

        ImGui::Separator();

        char value[64];
        auto row = [](const char* label, const ImVec4& col, const char* text) {
            ImGui::TextColored(ImVec4(0.55f, 0.60f, 0.72f, 1.0f), "%s", label);
            ImGui::SameLine(100.0f);
            ImGui::TextColored(col, "%s", text);
        };

        const ImVec4 good(0.35f, 0.92f, 0.60f, 1.0f);
        const ImVec4 warn(1.0f, 0.82f, 0.35f, 1.0f);
        const ImVec4 bad(0.95f, 0.40f, 0.40f, 1.0f);
        const ImVec4 neutral(0.82f, 0.86f, 0.94f, 1.0f);

        std::snprintf(value, sizeof(value), "%.0f FPS  (%.1f ms)", g_telemetryFps, g_telemetryFrameMs);
        row("FPS", g_telemetryFps >= 50.0f ? good : warn, value);

        std::snprintf(value, sizeof(value), "%.1f %%", g_telemetryCpuPercent);
        row("CPU", g_telemetryCpuPercent < 2.0f ? good : (g_telemetryCpuPercent < 8.0f ? warn : bad), value);

        std::snprintf(value, sizeof(value), "%.1f %%", g_telemetryGpuPercent);
        row("GPU", g_telemetryGpuPercent < 2.0f ? good : (g_telemetryGpuPercent < 8.0f ? warn : bad), value);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Загрузка CPU при подготовке кадра, включая ожидание результатов GPU-запросов (не загрузка видеокарты).");

        const auto percentileRow = [&](const char* label, const TimingSamples& timing) {
            if (timing.p95 <= 0.0f) return;
            std::snprintf(value, sizeof(value), "%.2f / %.2f ms", timing.p95, timing.p99);
            row(label, neutral, value);
        };
        percentileRow("Frame p95/99", g_frameIntervals);
        percentileRow("CPU p95/99", g_cpuTimings);
        percentileRow("GPU p95/99", g_gpuTimings);
        const auto& diag = g_frameDiagnostics.latest();
        if (diag.frames > 0) {
            char value2[80];
            std::snprintf(value2, sizeof(value2), "%.2f / %.1f FPS", diag.p999, diag.low1Fps);
            row("P99.9/1% low", neutral, value2);
            std::snprintf(value2, sizeof(value2), "%.2f / %.2f / %.2f ms", diag.avgCpuMs, diag.avgGpuMs, diag.avgSwapMs);
            row("CPU/GPU/Swap", neutral, value2);
            std::snprintf(value2, sizeof(value2), "%.2f / %.2f ms", diag.avgTimerLateMs, diag.avgInputLatencyMs);
            row("Timer/Input", neutral, value2);
            std::snprintf(value2, sizeof(value2), "%llu / %llu / %llu",
                          static_cast<unsigned long long>(diag.realDropFrames),
                          static_cast<unsigned long long>(diag.missedTargetFrames),
                          static_cast<unsigned long long>(diag.transitions));
            row("Drops/Miss/Sw", neutral, value2);
        }

        std::snprintf(value, sizeof(value), "%.1f MB", g_telemetryRamMb);
        row("RAM", neutral, value);
        const auto& submitted = g_renderProfiler.lastCounters();
        std::snprintf(value, sizeof(value), "%u draws / %u tris", submitted.draws, submitted.triangles);
        row("Submitted", neutral, value);
        std::snprintf(value, sizeof(value), "%u binds / %u blits", submitted.textureBinds, submitted.blits);
        row("GL transfers", neutral, value);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Суммарное число вызовов glBindTexture / glBlitFramebuffer за кадр (включая ImGui, ScreenBlur и 3D-сцену).");
        std::snprintf(value, sizeof(value), "%.1f MiB (est.)", g_graphicsCacheMiB);
        row("Render cache", neutral, value);
        row("Editor FBO", neutral, submitted.backdropCached ? "hit" : "-");
        if (g_renderProfiler.hasGpuSample()) {
            constexpr const char* labels[] = {"Background", "Shadows", "Cases", "Reflections", "Badges",
                                              "Animated", "Resolve / AA", "Interface", "Editor blur"};
            const auto& timings = g_renderProfiler.gpuMs();
            for (size_t i = 0; i < timings.size(); ++i) {
                std::snprintf(value, sizeof(value), "%.3f ms", timings[i]);
                row(labels[i], neutral, timings[i] > 0.0f ? value : "-");
            }
        }

        const char* label = "";
        switch (frameRate) {
            case FrameRate::Active: label = "active"; break;
            case FrameRate::Panel: label = "panel"; break;
            case FrameRate::Standard: label = "standard"; break;
            case FrameRate::Paused: label = "paused"; break;
        }
        std::snprintf(value, sizeof(value), "%.1f FPS · %s", targetFps, label);
        row("MODE", isActivelyAnimating ? good : ImVec4(0.55f, 0.70f, 0.95f, 1.0f), value);

        ImGui::Separator();
        ImGui::TextColored(ImVec4(0.42f, 0.47f, 0.58f, 1.0f), "F3 — close");
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(3);
}


static void setStoreString(IPropertyStore* store, REFPROPERTYKEY key, const std::wstring& value) {
    if (!store) return;
    PROPVARIANT pv = {};
    pv.vt = VT_LPWSTR;
    pv.pwszVal = static_cast<LPWSTR>(CoTaskMemAlloc((value.size() + 1) * sizeof(wchar_t)));
    if (!pv.pwszVal) return;
    wcscpy_s(pv.pwszVal, value.size() + 1, value.c_str());
    store->SetValue(key, pv);
    CoTaskMemFree(pv.pwszVal);
}

static bool shortcutMatches(const fs::path& linkPath, const std::wstring& exePath, const std::wstring& workDir,
                            const std::wstring& iconPath) {
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
                                reinterpret_cast<void**>(&link)))) return false;
    bool matches = false;
    IPersistFile* persist = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&persist)))) {
        if (SUCCEEDED(persist->Load(linkPath.c_str(), STGM_READ))) {
            wchar_t pathBuf[32768] = {};
            wchar_t dirBuf[32768] = {};
            wchar_t descBuf[512] = {};
            wchar_t iconBuf[32768] = {};
            int iconIndex = -1;
            bool ok = SUCCEEDED(link->GetPath(pathBuf, _countof(pathBuf), nullptr, 0)) &&
                      lstrcmpiW(pathBuf, exePath.c_str()) == 0;
            if (ok) ok = SUCCEEDED(link->GetWorkingDirectory(dirBuf, _countof(dirBuf))) &&
                         lstrcmpiW(dirBuf, workDir.c_str()) == 0;
            if (ok) ok = SUCCEEDED(link->GetDescription(descBuf, _countof(descBuf))) &&
                         lstrcmpW(descBuf, L"JewelFlow Player") == 0;
            if (ok) ok = SUCCEEDED(link->GetIconLocation(iconBuf, _countof(iconBuf), &iconIndex)) &&
                         lstrcmpiW(iconBuf, iconPath.c_str()) == 0 && iconIndex == 0;
            matches = ok;
        }
        persist->Release();
    }
    link->Release();
    return matches;
}


static std::string shortcutStateText(const std::filesystem::path& linkPath,
                                     const std::wstring& exePath, const std::wstring& workDir,
                                     const std::wstring& iconPath, int64_t linkMtime) {
    return "version=1\nlink=" + MetadataParser::wideToUtf8(linkPath.wstring()) +
           "\ntarget=" + MetadataParser::wideToUtf8(exePath) +
           "\nworkdir=" + MetadataParser::wideToUtf8(workDir) +
           "\nicon=" + MetadataParser::wideToUtf8(iconPath) +
           "\nmtime=" + std::to_string(linkMtime) + "\n";
}

static bool shortcutStateMatches(const std::filesystem::path& linkPath,
                                 const std::filesystem::path& markerPath,
                                 const std::wstring& exePath, const std::wstring& workDir,
                                 const std::wstring& iconPath) {
    std::error_code ec;
    if (!std::filesystem::exists(linkPath, ec)) return false;
    const auto mtime = std::filesystem::last_write_time(linkPath, ec).time_since_epoch().count();
    if (ec) return false;
    std::ifstream in(markerPath, std::ios::binary);
    if (!in) return false;
    std::string actual;
    in.seekg(0, std::ios::end);
    const auto size = in.tellg();
    if (size < 0) return false;
    actual.resize(static_cast<size_t>(size));
    in.seekg(0, std::ios::beg);
    if (!in.read(actual.data(), static_cast<std::streamsize>(actual.size()))) return false;
    return actual == shortcutStateText(linkPath, exePath, workDir, iconPath,
                                       static_cast<int64_t>(mtime));
}

static void writeShortcutState(const std::filesystem::path& linkPath,
                               const std::filesystem::path& markerPath,
                               const std::wstring& exePath, const std::wstring& workDir,
                               const std::wstring& iconPath) {
    std::error_code ec;
    const auto mtime = std::filesystem::last_write_time(linkPath, ec).time_since_epoch().count();
    if (ec) return;
    const std::string text = shortcutStateText(linkPath, exePath, workDir, iconPath,
                                               static_cast<int64_t>(mtime));
    std::filesystem::create_directories(markerPath.parent_path(), ec);
    const std::filesystem::path temp = markerPath.wstring() + L".tmp_" +
                                       std::to_wstring(GetCurrentProcessId());
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out.good()) { out.close(); std::filesystem::remove(temp, ec); return; }
    }
    if (!MoveFileExW(temp.c_str(), markerPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        std::filesystem::remove(temp, ec);
    }
}

static fs::path jewelFlowDesktopShortcutPath() {
    static const fs::path cached = []() {
        wchar_t* raw = nullptr;
        fs::path desktop;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &raw)) && raw) {
            desktop = fs::path(raw);
            CoTaskMemFree(raw);
        } else {
            const std::wstring profile = readEnvironmentVariableW(L"USERPROFILE");
            if (!profile.empty()) desktop = fs::path(profile) / L"Desktop";
        }
        return desktop.empty() ? fs::path{} : desktop / L"JewelFlow Player.lnk";
    }();
    return cached;
}

static fs::path jewelFlowStartMenuShortcutPath() {
    static const fs::path cached = []() {
        const std::wstring appData = readEnvironmentVariableW(L"APPDATA");
        if (appData.empty()) return fs::path{};
        return fs::path(appData) / L"Microsoft" / L"Windows" / L"Start Menu" / L"Programs" /
               L"JewelFlow Player.lnk";
    }();
    return cached;
}

static bool g_desktopShortcutPresentCache = false;
static bool g_startMenuShortcutPresentCache = false;
static bool g_shortcutPresenceInitialized = false;

void refreshJewelFlowShortcutPresenceCache() {
    std::error_code ec;
    const bool isolated = StoragePaths::isIsolatedMode();
    const fs::path desktop = isolated ? fs::path{} : jewelFlowDesktopShortcutPath();
    const fs::path startMenu = isolated ? fs::path{} : jewelFlowStartMenuShortcutPath();
    g_desktopShortcutPresentCache = !desktop.empty() && fs::exists(desktop, ec);
    g_startMenuShortcutPresentCache = !startMenu.empty() && fs::exists(startMenu, ec);
    g_shortcutPresenceInitialized = true;
}

static bool ensureJewelFlowShortcutAt(const fs::path& linkPath, const fs::path& statePath) {
    if (linkPath.empty()) return false;
    const std::wstring exePath = StoragePaths::getExecutablePath();
    if (exePath.empty()) return false;
    const fs::path exeDir = getExeDir();
    const fs::path iconFile = exeDir / L"jewelflow.ico";
    const std::wstring iconPath = fs::exists(iconFile) ? iconFile.wstring() : exePath;
    const std::wstring workDir = exeDir.wstring();
    std::error_code ec;
    fs::create_directories(linkPath.parent_path(), ec);
    if (fs::exists(linkPath, ec)) {
        if (shortcutStateMatches(linkPath, statePath, exePath, workDir, iconPath)) return true;
        if (shortcutMatches(linkPath, exePath, workDir, iconPath)) {
            writeShortcutState(linkPath, statePath, exePath, workDir, iconPath);
            return true;
        }
    }
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
                                reinterpret_cast<void**>(&link)))) {
        return false;
    }
    link->SetPath(exePath.c_str());
    link->SetWorkingDirectory(workDir.c_str());
    link->SetDescription(L"JewelFlow Player");
    link->SetIconLocation(iconPath.c_str(), 0);
    IPropertyStore* store = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&store)))) {
        setStoreString(store, PKEY_AppUserModel_ID, L"JewelFlow.Player");
        setStoreString(store, PKEY_AppUserModel_RelaunchCommand, L"\"" + exePath + L"\"");
        setStoreString(store, PKEY_AppUserModel_RelaunchDisplayNameResource, L"JewelFlow Player");
        setStoreString(store, PKEY_AppUserModel_RelaunchIconResource, iconPath + L",0");
        store->Commit();
        store->Release();
    }
    IPersistFile* persist = nullptr;
    bool saved = false;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&persist)))) {
        saved = SUCCEEDED(persist->Save(linkPath.c_str(), TRUE));
        persist->Release();
    }
    link->Release();
    if (saved) writeShortcutState(linkPath, statePath, exePath, workDir, iconPath);
    return saved;
}

bool ensureJewelFlowStartMenuShortcut() {
    if (StoragePaths::isIsolatedMode()) return false;
    const fs::path linkPath = jewelFlowStartMenuShortcutPath();
    if (linkPath.empty()) return false;
    const fs::path statePath = fs::path(StoragePaths::layout().configRoot) / L"shortcut-state.txt";
    const bool ok = ensureJewelFlowShortcutAt(linkPath, statePath);
    refreshJewelFlowShortcutPresenceCache();
    return ok;
}

bool createJewelFlowDesktopShortcut() {
    if (StoragePaths::isIsolatedMode()) return false;
    const fs::path linkPath = jewelFlowDesktopShortcutPath();
    if (linkPath.empty()) return false;
    const fs::path statePath = fs::path(StoragePaths::layout().configRoot) / L"desktop-shortcut-state.txt";
    const bool ok = ensureJewelFlowShortcutAt(linkPath, statePath);
    refreshJewelFlowShortcutPresenceCache();
    return ok;
}

bool isJewelFlowDesktopShortcutPresent() {
    if (StoragePaths::isIsolatedMode()) return false;
    if (!g_shortcutPresenceInitialized) refreshJewelFlowShortcutPresenceCache();
    return g_desktopShortcutPresentCache;
}

bool isJewelFlowStartMenuShortcutPresent() {
    if (StoragePaths::isIsolatedMode()) return false;
    if (!g_shortcutPresenceInitialized) refreshJewelFlowShortcutPresenceCache();
    return g_startMenuShortcutPresentCache;
}

static void updateExistingJewelFlowDesktopShortcut() {
    if (StoragePaths::isIsolatedMode()) return;
    const fs::path linkPath = jewelFlowDesktopShortcutPath();
    if (linkPath.empty()) return;
    std::error_code ec;
    if (!fs::exists(linkPath, ec)) return;
    const fs::path statePath = fs::path(StoragePaths::layout().configRoot) / L"desktop-shortcut-state.txt";
    ensureJewelFlowShortcutAt(linkPath, statePath);
    refreshJewelFlowShortcutPresenceCache();
}

static std::wstring jewelFlowAutostartCommand() {
    const std::wstring exePath = StoragePaths::getExecutablePath();
    if (exePath.empty()) return {};
    return L"\"" + exePath + L"\"";
}

bool setJewelFlowAutostartEnabled(bool enabled) {
    if (StoragePaths::isIsolatedMode()) return true;
    std::wstring command;
    if (enabled) {
        command = jewelFlowAutostartCommand();
        if (command.empty()) return false;
    }
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0,
                        nullptr, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const wchar_t* valueName = L"JewelFlow Player";
    LONG result = ERROR_SUCCESS;
    if (enabled) {
        result = RegSetValueExW(key, valueName, 0, REG_SZ,
                                reinterpret_cast<const BYTE*>(command.c_str()),
                                static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    } else {
        result = RegDeleteValueW(key, valueName);
        if (result == ERROR_FILE_NOT_FOUND) result = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

static void applyJewelFlowWindowIdentity(HWND hwnd) {
    const std::wstring exePath = StoragePaths::getExecutablePath();
    if (exePath.empty()) return;
    const fs::path exeDir = getExeDir();
    const fs::path iconFile = exeDir / L"jewelflow.ico";
    const std::wstring iconPath = fs::exists(iconFile) ? iconFile.wstring() : exePath;
    IPropertyStore* store = nullptr;
    if (FAILED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&store)))) return;
    setStoreString(store, PKEY_AppUserModel_ID, L"JewelFlow.Player");
    setStoreString(store, PKEY_AppUserModel_RelaunchCommand, L"\"" + exePath + L"\"");
    setStoreString(store, PKEY_AppUserModel_RelaunchDisplayNameResource, L"JewelFlow Player");
    setStoreString(store, PKEY_AppUserModel_RelaunchIconResource, iconPath + L",0");
    store->Commit();
    store->Release();
}

static bool registryStringEquals(HKEY key, const wchar_t* name, const std::wstring& expected) {
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS) return false;
    if (type != REG_SZ || bytes != (expected.size() + 1) * sizeof(wchar_t)) return false;
    std::wstring value(expected.size() + 1, L'\0');
    DWORD size = bytes;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(value.data()), &size) != ERROR_SUCCESS) return false;
    return size == bytes && value.back() == L'\0' && std::wstring(value.c_str()) == expected;
}

static void registerJewelFlowAppIdentity() {
    HKEY key = nullptr;
    const wchar_t* subkey = L"Software\\Classes\\AppUserModelId\\JewelFlow.Player";
    LONG opened = RegOpenKeyExW(HKEY_CURRENT_USER, subkey, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key);
    if (opened != ERROR_SUCCESS) {
        if (RegCreateKeyExW(HKEY_CURRENT_USER, subkey, 0, nullptr, 0, KEY_QUERY_VALUE | KEY_SET_VALUE,
                            nullptr, &key, nullptr) != ERROR_SUCCESS) return;
    }
    const auto setString = [&](const wchar_t* name, const std::wstring& value) {
        RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                       static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    };
    const std::wstring displayName = L"JewelFlow Player";
    if (!registryStringEquals(key, L"DisplayName", displayName)) {
        setString(L"DisplayName", displayName);
    }
    const std::wstring iconPath = (getExeDir() / L"jewelflow.ico").wstring();
    if (std::filesystem::exists(iconPath) && !registryStringEquals(key, L"IconUri", iconPath)) {
        setString(L"IconUri", iconPath);
    }
    RegCloseKey(key);
}

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

struct FrameWaitResult {
    bool inputWake = false;
    bool eventWake = false;
    double latenessSeconds = 0.0;
};

struct FrameWaitTimer {
    HANDLE timer = nullptr;
    HANDLE wakeEvent = nullptr;
    FrameWaitTimer() {
        timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }
    ~FrameWaitTimer() {
        if (timer) CloseHandle(timer);
    }
    void setWakeEvent(HANDLE eventHandle) { wakeEvent = eventHandle; }
    FrameWaitResult waitUntil(double deadline, bool wakeOnInput = true) {
        FrameWaitResult result;
        for (int attempt = 0; attempt < 3; ++attempt) {
            const double remaining = deadline - glfwGetTime();
            if (remaining <= 0.00005) {
                const double now = glfwGetTime();
                result.latenessSeconds = std::max(0.0, now - deadline);
                return result;
            }
            if (!timer) {
                const DWORD ms = static_cast<DWORD>(std::ceil(remaining * 1000.0));
                if (ms > 0) Sleep(ms);
                const double now = glfwGetTime();
                result.latenessSeconds = std::max(0.0, now - deadline);
                return result;
            }
            LARGE_INTEGER due{};
            due.QuadPart = -static_cast<LONGLONG>(std::ceil(remaining * 10000000.0));
            if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
                const DWORD ms = static_cast<DWORD>(std::ceil(remaining * 1000.0));
                if (ms > 0) Sleep(ms);
                const double now = glfwGetTime();
                result.latenessSeconds = std::max(0.0, now - deadline);
                return result;
            }
            const DWORD timeoutMs = static_cast<DWORD>(std::min(1000.0,
                std::ceil(remaining * 1000.0) + 20.0));
            DWORD waitResult = WAIT_FAILED;
            if (wakeOnInput) {
                // Sleep on the high-resolution timer but wake as soon as the
                // thread receives user input or a posted/system message so
                // low-FPS modes do not delay interaction by up to 250 ms.
                // Only real input (mouse movement, wheel, clicks, keyboard)
                // short-circuits the frame budget. Posted/paint messages stay
                // queued until the scheduled frame so storms of Windows
                // messages cannot drive the renderer above its target FPS.
                HANDLE handles[2] = {timer, wakeEvent};
                const DWORD handleCount = wakeEvent ? 2u : 1u;
                waitResult = MsgWaitForMultipleObjectsEx(
                    handleCount, handles, timeoutMs,
                    QS_INPUT | QS_HOTKEY,
                    MWMO_INPUTAVAILABLE);
                if (waitResult == WAIT_OBJECT_0 + handleCount) {
                    result.inputWake = true;
                    const double now = glfwGetTime();
                    result.latenessSeconds = std::max(0.0, now - deadline);
                    return result;
                }
                if (wakeEvent && waitResult == WAIT_OBJECT_0 + 1) {
                    result.eventWake = true;
                    const double now = glfwGetTime();
                    result.latenessSeconds = std::max(0.0, now - deadline);
                    return result;
                }
            } else {
                waitResult = WaitForSingleObject(timer, timeoutMs);
            }
            if (waitResult == WAIT_OBJECT_0) {
                result.latenessSeconds = std::max(0.0, glfwGetTime() - deadline);
                return result;
            }
            if (waitResult == WAIT_FAILED) break;
            if (waitResult == WAIT_TIMEOUT) {
                const double now = glfwGetTime();
                result.latenessSeconds = std::max(0.0, now - deadline);
                return result;
            }
        }
        const double left = deadline - glfwGetTime();
        if (left > 0.00005) {
            const DWORD ms = static_cast<DWORD>(std::ceil(left * 1000.0));
            if (ms > 0) Sleep(ms);
        }
        const double now = glfwGetTime();
        result.latenessSeconds = std::max(0.0, now - deadline);
        return result;
    }
};

static double g_monitorRefreshHz = 60.0;
static double g_forcedMonitorRefreshHz = 0.0;
static double g_forcedFramerateCap = 0.0;
static double effectiveActiveFramerateCap() {
    if (g_forcedFramerateCap > 0.0) return g_forcedFramerateCap;
    return g_savedMaxFps > 0 ? static_cast<double>(g_savedMaxFps) : 0.0;
}
static FramePacing::MonitorRefreshTracker g_monitorRefreshTracker(60.0);
static FramePacing::AdaptiveActiveCap g_adaptiveActiveCap;
static bool g_monitorRefreshDirty = true;
static double g_monitorRefreshNextSample = 0.0;
static WNDPROC g_originalWndProc = nullptr;
static HANDLE g_displayChangeWakeEvent = nullptr;

static double parseEnvDouble(const wchar_t* name, double fallback) {
    const std::wstring value = readEnvironmentVariableW(name);
    if (value.empty()) return fallback;
    wchar_t* end = nullptr;
    const double parsed = std::wcstod(value.c_str(), &end);
    if (end == value.c_str() || !std::isfinite(parsed)) return fallback;
    return parsed;
}

static double queryMonitorRefreshHz(HWND hwnd, double fallback) {
    HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!monitor || !GetMonitorInfoW(monitor, &mi)) {
        return fallback;
    }
    UINT32 pathCount = 0;
    UINT32 modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) == ERROR_SUCCESS &&
        pathCount > 0) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(),
                               &modeCount, modes.data(), nullptr) == ERROR_SUCCESS) {
            for (UINT32 i = 0; i < pathCount; ++i) {
                DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
                source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
                source.header.size = sizeof(source);
                source.header.adapterId = paths[i].sourceInfo.adapterId;
                source.header.id = paths[i].sourceInfo.id;
                if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;
                if (std::wcscmp(source.viewGdiDeviceName, mi.szDevice) != 0) continue;
                const auto& rate = paths[i].targetInfo.refreshRate;
                if (rate.Denominator > 0 && rate.Numerator > 0) {
                    const double hz = static_cast<double>(rate.Numerator) /
                                      static_cast<double>(rate.Denominator);
                    if (hz >= FramePacing::kMinRefreshHz && hz <= FramePacing::kMaxRefreshHz)
                        return hz;
                }
            }
        }
    }
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsExW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm, 0) &&
        dm.dmDisplayFrequency > 1) {
        return static_cast<double>(dm.dmDisplayFrequency);
    }
    return fallback;
}

static bool updateMonitorRefreshHz(HWND hwnd, double nowSeconds) {
    if (g_forcedMonitorRefreshHz > 0.0) {
        const double forced = FramePacing::normalizeRefreshHz(g_forcedMonitorRefreshHz,
                                                              g_monitorRefreshTracker.current());
        if (std::abs(forced - g_monitorRefreshHz) >= 0.05) {
            g_monitorRefreshTracker.force(forced);
            g_monitorRefreshHz = forced;
            g_monitorRefreshRate = static_cast<int>(std::lround(forced));
            g_screenBlur.reusable = false;
            return true;
        }
        return false;
    }
    if (!g_monitorRefreshDirty || nowSeconds < g_monitorRefreshNextSample) return false;
    g_monitorRefreshNextSample = nowSeconds + 0.12;
    const double observed = queryMonitorRefreshHz(hwnd, g_monitorRefreshTracker.current());
    const bool changed = g_monitorRefreshTracker.sample(observed, nowSeconds);
    if (changed || std::abs(observed - g_monitorRefreshTracker.current()) < 0.05) {
        g_monitorRefreshDirty = std::abs(observed - g_monitorRefreshTracker.current()) >= 0.05;
    }
    if (changed) {
        g_monitorRefreshHz = g_monitorRefreshTracker.current();
        g_monitorRefreshRate = static_cast<int>(std::lround(g_monitorRefreshHz));
        g_screenBlur.reusable = false;
        return true;
    }
    return false;
}

static LRESULT CALLBACK jfDisplayAwareWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_DISPLAYCHANGE || msg == WM_SETTINGCHANGE || msg == WM_DPICHANGED ||
        msg == WM_WINDOWPOSCHANGED) {
        g_monitorRefreshDirty = true;
        if (msg == WM_DISPLAYCHANGE) g_monitorRefreshNextSample = 0.0;
        if (g_displayChangeWakeEvent) SetEvent(g_displayChangeWakeEvent);
    }
    if (g_originalWndProc) return CallWindowProcW(g_originalWndProc, hwnd, msg, wparam, lparam);
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

struct SingleInstanceMutexGuard {
    HANDLE handle = nullptr;
    ~SingleInstanceMutexGuard() {
        if (handle) CloseHandle(handle);
    }
};

static std::wstring currentUserIdentityForInstance() {
    std::wstring sid;
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        DWORD needed = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
        if (needed > 0) {
            std::vector<BYTE> buffer(needed);
            if (GetTokenInformation(token, TokenUser, buffer.data(), needed, &needed)) {
                const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
                LPWSTR sidText = nullptr;
                if (ConvertSidToStringSidW(user->User.Sid, &sidText) && sidText) {
                    sid.assign(sidText);
                    LocalFree(sidText);
                }
            }
        }
        CloseHandle(token);
    }
    if (!sid.empty()) return sid;
    std::wstring fallback = readEnvironmentVariableW(L"USERPROFILE");
    fallback += L"|";
    fallback += readEnvironmentVariableW(L"USERNAME");
    if (fallback == L"|") fallback = StoragePaths::layout().dataRoot;
    return L"U" + StoragePaths::utf8ToWide(StoragePaths::pathCacheHash(fallback));
}

static bool acquireSingleInstance(HANDLE* mutexOut) {
    std::wstring normalizedRoot = StoragePaths::layout().dataRoot;
    for (wchar_t& ch : normalizedRoot) ch = static_cast<wchar_t>(towlower(ch));
    const std::wstring rootHash = StoragePaths::utf8ToWide(StoragePaths::pathCacheHash(normalizedRoot));
    const std::wstring profileKey = currentUserIdentityForInstance() + L"." + rootHash;
    g_instanceWindowPropName = L"JewelFlow.Player.Instance.Window." + profileKey;
    const std::wstring messageName = L"JewelFlow.Player.Instance.Activate." + profileKey;
    g_instanceActivateMessage = RegisterWindowMessageW(messageName.c_str());
    const std::wstring mutexName = L"Local\\JewelFlow.Player.Instance." + profileKey;
    SetLastError(0);
    HANDLE mutex = CreateMutexW(nullptr, FALSE, mutexName.c_str());
    if (!mutex) {
        AppLog("Single instance: CreateMutexW failed; continuing without guard");
        return true;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return false;
    }
    *mutexOut = mutex;
    return true;
}

struct InstanceWindowSearch {
    const std::wstring* propName;
    HWND hwnd;
};

static BOOL CALLBACK findInstanceWindowProc(HWND hwnd, LPARAM lParam) {
    auto* search = reinterpret_cast<InstanceWindowSearch*>(lParam);
    if (GetPropW(hwnd, search->propName->c_str()) != nullptr) {
        search->hwnd = hwnd;
        return FALSE;
    }
    return TRUE;
}

static void activateExistingInstance() {
    if (g_instanceWindowPropName.empty() || g_instanceActivateMessage == 0) {
        AppLog("Single instance: activation channel unavailable");
        return;
    }
    AllowSetForegroundWindow(ASFW_ANY);
    for (int attempt = 0; attempt < 30; ++attempt) {
        InstanceWindowSearch search{&g_instanceWindowPropName, nullptr};
        EnumWindows(findInstanceWindowProc, reinterpret_cast<LPARAM>(&search));
        if (search.hwnd && PostMessageW(search.hwnd, g_instanceActivateMessage, 0, 0)) {
            return;
        }
        Sleep(50);
    }
    AppLog("Single instance: existing window not ready");
}

int runApplication() {
    AppTelemetry::instance().init();
    AppTelemetry::instance().event("start");
    StoragePaths::initializeFromProcess();
    const bool isolatedMode = StoragePaths::isIsolatedMode();
    SingleInstanceMutexGuard singleInstanceMutex;
    if (!StoragePaths::isDryRunRequested() && !acquireSingleInstance(&singleInstanceMutex.handle)) {
        activateExistingInstance();
        return 0;
    }
    AppLog("=== JewelFlow Starting ===");
    g_coverTextures.beginPlaceholderPreparation();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    timeBeginPeriod(1);
    FrameWaitTimer frameTimer;
    if (!g_displayChangeWakeEvent) {
        g_displayChangeWakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    frameTimer.setWakeEvent(g_displayChangeWakeEvent);

    if (StoragePaths::isDryRunRequested()) {
        StorageMigration::Options dryOptions;
        dryOptions.dryRun = true;
        const auto report = StorageMigration::run(dryOptions);
        std::ostringstream text;
        text << "JewelFlow migration dry-run\n"
             << "success=" << (report.success ? 1 : 0) << "\n"
             << "files_planned=" << report.filesPlanned << "\n"
             << "bytes_planned=" << report.bytesPlanned << "\n"
             << "conflicts=" << report.conflicts << "\n"
             << "skipped=" << report.filesSkipped << "\n";
        for (const auto& msg : report.messages) text << StoragePaths::wideToUtf8(msg) << "\n";
        for (const auto& pair : report.mappings) {
            text << StoragePaths::wideToUtf8(pair.first) << " -> "
                 << StoragePaths::wideToUtf8(pair.second) << "\n";
        }
        HANDLE outHandle = GetStdHandle(STD_OUTPUT_HANDLE);
        if (outHandle && outHandle != INVALID_HANDLE_VALUE) {
            const std::string data = text.str();
            DWORD written = 0;
            WriteFile(outHandle, data.data(), static_cast<DWORD>(data.size()), &written, nullptr);
        }
        wchar_t tempDir[MAX_PATH]{};
        if (GetTempPathW(MAX_PATH, tempDir) > 0) {
            const fs::path reportPath = fs::path(tempDir) / L"jewelflow-migration-dry-run.txt";
            std::ofstream rf(reportPath, std::ios::binary | std::ios::trunc);
            rf << text.str();
        }
        g_lyricsFetcher.requestStop(); g_coverFetcher.requestStop();
        SmtcManager::instance().shutdown();
        YandexMusicManager::instance().shutdown();
        timeEndPeriod(1);
        CoUninitialize();
        // Завершаем dry-run миграции без запуска GUI и без поднятия
        // остальных runtime-потоков приложения.
        ExitProcess(report.success ? 0 : 2);
    }

    StorageMigration::Options migrationOptions;
    StorageMigration::Report migrationReport;
    if (!isolatedMode) {
        migrationReport = StorageMigration::run(migrationOptions);
    }
    std::string startupNotice;
    if (!isolatedMode && migrationReport.errors > 0) {
        startupNotice = "Не удалось перенести часть музыки — старые пути сохранены";
    } else if (!isolatedMode && migrationReport.insufficientSpace) {
        startupNotice = "Недостаточно места для переноса музыки — старые пути сохранены";
    } else if (!isolatedMode && migrationReport.busy) {
        startupNotice = "Перенос музыки уже выполняется другим экземпляром JewelFlow";
    } else if (!isolatedMode && migrationReport.filesCopied > 0) {
        startupNotice = "Музыка перенесена в стабильный каталог: " +
                        std::to_string(migrationReport.filesCopied) + " файл(ов)";
    }

    if (!isolatedMode) {
        SetCurrentProcessExplicitAppUserModelID(L"JewelFlow.Player");
        registerJewelFlowAppIdentity();
        ensureJewelFlowStartMenuShortcut();
        updateExistingJewelFlowDesktopShortcut();
    } else {
    }

    // Включаем Per-Monitor V2 DPI awareness ДО инициализации GLFW и создания окна:
    // Это гарантирует, что Windows DWM никогда не будет растягивать и замыливать окно
    // билинейным апскейлингом в оконном режиме на мониторах с масштабированием 125%/150%!
    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    if (hUser32) {
        typedef BOOL (WINAPI *SetProcessDpiAwarenessContextProc)(HANDLE);
        auto setDpiAwarenessContext = (SetProcessDpiAwarenessContextProc)GetProcAddress(hUser32, "SetProcessDpiAwarenessContext");
        if (setDpiAwarenessContext) {
            setDpiAwarenessContext((HANDLE)-4); // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
        }
    }

    const AudioSettingsValues audioSettings = readSettingsFromDisk();
    {
        WinterTheme::Date today;
        if (WinterTheme::localToday(today)) {
            const WinterTheme::Evaluation winter = WinterTheme::evaluate(
                today.year, today.month, today.day,
                g_winterThemeOverride, g_winterThemeOverrideBoundary);
            g_winterThemeEnabled = winter.enabled;
            if (!winter.overrideActive && g_winterThemeOverride != -1) {
                g_winterThemeOverride = -1;
                g_winterThemeOverrideBoundary = 0;
            }
            g_winterWelcomePending = winter.enabled && !winter.overrideActive && !g_winterWelcomeDontShow;
        }
    }
    if (!isolatedMode) {
        setJewelFlowAutostartEnabled(g_autostartEnabled);
        if (StoragePaths::isShortcutPromptForced()) {
            g_shortcutPromptPending = true;
        } else if (!isJewelFlowDesktopShortcutPresent()) {
            const long long nowEpoch = static_cast<long long>(std::time(nullptr));
            if (g_desktopShortcutPromptNextAt <= 0 || nowEpoch >= g_desktopShortcutPromptNextAt) {
                g_shortcutPromptPending = true;
            }
        }
    }
    {
        const int authHintPreview = StoragePaths::searchAuthHintPreview();
        if (authHintPreview == 1 || authHintPreview == 2) {
            const AuthHintService svc = authHintPreview == 1 ? AuthHintService::VK : AuthHintService::Yandex;
            const SearchSource src = authHintPreview == 1 ? SearchSource::VK : SearchSource::Yandex;
            auto& flow = g_searchAuthFlow;
            flow = SearchAuthFlowState{};
            flow.previewService = svc;
            flow.hintVisible = true;
            flow.hintService = svc;
            flow.hintSource = src;
            strncpy_s(flow.hintQuery, sizeof(flow.hintQuery), "music", _TRUNCATE);
            g_searchSource = src;
            strncpy_s(g_searchQuery, sizeof(g_searchQuery), "music", _TRUNCATE);
            g_ymLastSearchQuery = g_searchQuery;
            g_ymSubmittedQuery = g_searchQuery;
            g_onlineSearchDismissed = false;
            g_searchDirty = true;
            g_ymLastSearchTypingTime = 0.0;
        }
    }

    AudioEngine audio;
    g_shelfAudio = &audio;
    bool audioInitOk = false;
    std::thread audioInitThread([&]() { audioInitOk = audio.init(); });
    queuePlaylistFromDisk();
    auto preloadFonts = []() {
        std::unordered_map<std::string, std::vector<unsigned char>> result;
        result.reserve(8);
        for (const char* path : {"C:\\Windows\\Fonts\\segoeui.ttf", "C:\\Windows\\Fonts\\segoeuib.ttf",
                                 "C:\\Windows\\Fonts\\seguisb.ttf", "C:\\Windows\\Fonts\\seguisym.ttf"}) {
            std::ifstream in(fs::path(path), std::ios::binary | std::ios::ate);
            if (!in) continue;
            const std::streamoff size = in.tellg();
            if (size <= 0 || size > 64 * 1024 * 1024) continue;
            std::vector<unsigned char> bytes(static_cast<size_t>(size));
            in.seekg(0);
            if (!in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) continue;
            result.emplace(path, std::move(bytes));
        }
        return result;
    };
    auto fontPreloadFuture = std::async(std::launch::async, preloadFonts);
    const fs::path fontAtlasCachePath = fs::path(StoragePaths::layout().cacheRoot) / L"ui-font-atlas.bin";
    auto fontAtlasPreloadFuture = std::async(std::launch::async, [fontAtlasCachePath]() {
        return FontAtlasCache::PreloadFile(fontAtlasCachePath);
    });

    if (!glfwInit()) {
        if (audioInitThread.joinable()) audioInitThread.join();
        YandexMusicManager::instance().shutdown();
        MessageBoxW(nullptr, L"Не удалось инициализировать графическую подсистему (GLFW).",
                    L"JewelFlow Player", MB_OK | MB_ICONERROR);
        timeEndPeriod(1);
        CoUninitialize();
        return -1;
    }
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_SAMPLES, 0);
    glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);

    GLFWwindow* window = glfwCreateWindow(1380, 800, "JewelFlow Player v" JEWELFLOW_VERSION, nullptr, nullptr);
    if (!window) {
        if (audioInitThread.joinable()) audioInitThread.join();
        YandexMusicManager::instance().shutdown();
        MessageBoxW(nullptr, L"Не удалось создать окно OpenGL 3.3. Проверьте драйвер видеокарты.",
                    L"JewelFlow Player", MB_OK | MB_ICONERROR);
        glfwTerminate();
        timeEndPeriod(1);
        CoUninitialize();
        return -1;
    }

    YandexMusicManager::instance().init(getExeDir());
    HWND hwnd = glfwGetWin32Window(window);
    g_taskbarCreatedMessage = RegisterWindowMessageW(L"TaskbarCreated");
    if (!isolatedMode) applyJewelFlowWindowIdentity(hwnd);
    applyWindows11FrameStyle(hwnd);
    if (!g_instanceWindowPropName.empty()) {
        SetPropW(hwnd, g_instanceWindowPropName.c_str(),
                 reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(1)));
    }
    if (!isolatedMode) SmtcManager::instance().init(hwnd);

    if (GLFWmonitor* primary = glfwGetPrimaryMonitor()) {
        if (const GLFWvidmode* mode = glfwGetVideoMode(primary)) {
            glfwSetWindowPos(window, (mode->width - 1380) / 2, (mode->height - 800) / 2);
            if (mode->refreshRate > 0) {
                g_monitorRefreshRate = mode->refreshRate;
            }
        }
    }
    g_forcedMonitorRefreshHz = parseEnvDouble(L"JEWELFLOW_FORCE_REFRESH_HZ", 0.0);
    g_forcedFramerateCap = parseEnvDouble(L"JEWELFLOW_FRAMERATE_CAP", 0.0);
    {
        double initialHz = queryMonitorRefreshHz(hwnd, static_cast<double>(g_monitorRefreshRate));
        if (g_forcedMonitorRefreshHz > 0.0) initialHz = g_forcedMonitorRefreshHz;
        g_monitorRefreshHz = FramePacing::normalizeRefreshHz(initialHz);
        g_monitorRefreshTracker.force(g_monitorRefreshHz);
        g_monitorRefreshRate = static_cast<int>(std::lround(g_monitorRefreshHz));
        g_monitorRefreshDirty = true;
        g_monitorRefreshNextSample = 0.0;
    }

    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);
    glfwSetDropCallback(window, dropCallback);
    glfwSetScrollCallback(window, scrollCallback);
    glfwSetWindowCloseCallback(window, [](GLFWwindow* w) {
        if (g_forceExitRequested) return;
        if (g_minimizeToTray && !StoragePaths::isIsolatedMode()) {
            glfwSetWindowShouldClose(w, GLFW_FALSE);
            g_hideToTrayRequested = true;
        }
    });
    glfwSetWindowRefreshCallback(window, [](GLFWwindow*) { g_windowNeedsRedraw = true; });
    glfwSetFramebufferSizeCallback(window, [](GLFWwindow*, int, int) { g_windowNeedsRedraw = true; });
    if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress) || !GLAD_GL_VERSION_3_3) {
        if (audioInitThread.joinable()) audioInitThread.join();
        MessageBoxW(nullptr, L"Не удалось загрузить OpenGL 3.3. Обновите драйвер видеокарты.",
                    L"JewelFlow Player", MB_OK | MB_ICONERROR);
        SmtcManager::instance().shutdown();
        YandexMusicManager::instance().shutdown();
        glfwDestroyWindow(window);
        glfwTerminate();
        timeEndPeriod(1);
        CoUninitialize();
        return -1;
    }
    glEnable(GL_MULTISAMPLE);
    AppTelemetry::instance().glInfo();
    AppTelemetry::instance().event("gl_ready");

    glClearColor(0.04f, 0.045f, 0.06f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glfwSwapBuffers(window);
    AppTelemetry::instance().event("first_swap");

    g_lyricsFetcher.setDownloadedLyricsProvider([](const std::wstring& path) {
        return YandexMusicManager::instance().fetchDownloadedLyrics(path);
    });
    if (audioInitThread.joinable()) audioInitThread.join();
    if (audioInitOk) {
        applyAudioSettings(audio, audioSettings);
    } else {
        const std::string audioError = "Не удалось инициализировать аудиодвижок — звук отключён";
        if (startupNotice.empty()) startupNotice = audioError;
        else startupNotice += " / " + audioError;
    }

    auto shutdownGraphicsStartup = [&]() {
        SmtcManager::instance().shutdown();
        YandexMusicManager::instance().shutdown();
        g_lyricsFetcher.requestStop();
        g_coverFetcher.requestStop();
        glfwDestroyWindow(window);
        glfwTerminate();
        timeEndPeriod(1);
        CoUninitialize();
    };

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;

    static ImVector<ImWchar> glyphRanges;
    ImFontGlyphRangesBuilder builder;
    builder.AddRanges(io.Fonts->GetGlyphRangesDefault());
    builder.AddRanges(io.Fonts->GetGlyphRangesCyrillic());
    static const ImWchar extraPunctuation[] = {
        0x00A0, 0x00FF, // Latin-1 Supplement (including «, », ±)
        0x2000, 0x206F, // General Punctuation (—, –, …, •, etc.)
        0x2100, 0x218F, // Letterlike Symbols (№, etc.)
        0x2190, 0x21FF, // Arrows (←, ↑, →, ↓, etc.)
        0x25A0, 0x25FF, // Geometric Shapes (■, ▶, ▼, ▲, ●, etc.)
        0x2600, 0x26FF, // Misc Symbols (♪, ♫, ⚙, etc.)
        0x2700, 0x27BF, // Dingbats (✓, ✕, ✗, etc.)
        0
    };
    builder.AddRanges(extraPunctuation);
    builder.BuildRanges(&glyphRanges);

    const char* fontPath = "C:\\Windows\\Fonts\\segoeui.ttf";
    const char* fontBoldPath = "C:\\Windows\\Fonts\\segoeuib.ttf";
    const char* fontSemiboldPath = "C:\\Windows\\Fonts\\seguisb.ttf";

    if (fs::exists(fontPath)) {
        const char* bPath = fs::exists(fontBoldPath) ? fontBoldPath : fontPath;
        const char* sbPath = fs::exists(fontSemiboldPath) ? fontSemiboldPath : bPath;

        auto fontDataCache = fontPreloadFuture.get();
        const auto fontDataFor = [&](const char* path) -> const std::vector<unsigned char>* {
            const std::string key = path ? path : "";
            if (key.empty()) return nullptr;
            const auto existing = fontDataCache.find(key);
            return existing == fontDataCache.end() ? nullptr : &existing->second;
        };

        // Единый растеризатор для всех шрифтов интерфейса: обычный hinting и
        // нативная растеризация 1:1. RasterizerDensity > 1 рассчитан на
        // соответствующее увеличение framebuffer scale; при 1:1 он даёт
        // дробные координаты глифов и срезает их верхние пиксели.
        ImFontConfig uiFontConfig;
        uiFontConfig.FontBuilderFlags = 0;
        uiFontConfig.RasterizerDensity = 1.0f;

        // Segoe UI не содержит музыкальные ноты (U+266A). Подмешиваем
        // Segoe UI Symbol, иначе ImGui рисует вместо них знак вопроса.
        const char* symbolFontPath = "C:\\Windows\\Fonts\\seguisym.ttf";
        const bool hasSymbolFont = fs::exists(symbolFontPath);
        static const ImWchar musicRanges[] = {0x2660, 0x266F, 0};
        std::unordered_map<std::string, ImFont*> fontCache;
        const auto addFont = [&](const char* path, float size, const ImWchar* ranges) -> ImFont* {
            const std::string cacheKey = std::string(path ? path : "") + "#" + std::to_string(size) +
                "#" + std::to_string(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ranges)));
            const auto cached = fontCache.find(cacheKey);
            if (cached != fontCache.end()) return cached->second;
            const auto* bytes = fontDataFor(path);
            if (!bytes || bytes->empty()) return nullptr;
            ImFontConfig fontConfig = uiFontConfig;
            fontConfig.FontDataOwnedByAtlas = false;
            if (path) {
                strncpy_s(fontConfig.Name, path, _TRUNCATE);
            }
            ImFont* font = io.Fonts->AddFontFromMemoryTTF(
                const_cast<unsigned char*>(bytes->data()), static_cast<int>(bytes->size()),
                size, &fontConfig, ranges);
            if (font && hasSymbolFont) {
                const auto* symbolBytes = fontDataFor(symbolFontPath);
                if (symbolBytes && !symbolBytes->empty()) {
                    ImFontConfig mergeConfig = uiFontConfig;
                    mergeConfig.MergeMode = true;
                    mergeConfig.FontDataOwnedByAtlas = false;
                    strncpy_s(mergeConfig.Name, symbolFontPath, _TRUNCATE);
                    io.Fonts->AddFontFromMemoryTTF(
                        const_cast<unsigned char*>(symbolBytes->data()),
                        static_cast<int>(symbolBytes->size()), size, &mergeConfig, musicRanges);
                }
            }
            fontCache.emplace(cacheKey, font);
            return font;
        };

        g_fontLibraryToggle = addFont(sbPath, 15.0f, glyphRanges.Data);
        g_fontLibraryToggleBold = addFont(bPath, 15.0f, glyphRanges.Data);
        g_fontUiSmallBold = addFont(bPath, 14.0f, glyphRanges.Data);
        g_fontUiBadge = addFont(bPath, 13.0f, glyphRanges.Data);

        // Базовые шрифты (оконный режим ~800p)
        g_fontMain = addFont(sbPath, 16.0f, glyphRanges.Data);
        g_fontMainBold = addFont(bPath, 16.0f, glyphRanges.Data);
        g_fontSettingsBold = addFont(bPath, 19.0f, glyphRanges.Data);
        g_fontTitleBold = addFont(bPath, 23.0f, glyphRanges.Data);
        g_fontArtistMedium = addFont(sbPath, 17.0f, glyphRanges.Data);
        g_fontLyricsRegular = addFont(sbPath, 24.0f, glyphRanges.Data);
        g_fontLyricsRegularBold = addFont(bPath, 24.0f, glyphRanges.Data);
        g_fontLyricsActiveRegular = addFont(sbPath, 30.0f, glyphRanges.Data);
        g_fontLyricsActiveRegularBold = addFont(bPath, 30.0f, glyphRanges.Data);

        // Средние шрифты (1080p Fullscreen)
        g_fontMainMed = addFont(sbPath, 19.0f, glyphRanges.Data);
        g_fontTitleMed = addFont(bPath, 28.0f, glyphRanges.Data);
        g_fontArtistMed = addFont(sbPath, 20.0f, glyphRanges.Data);
        g_fontLyricsMed = addFont(sbPath, 29.0f, glyphRanges.Data);
        g_fontLyricsMedBold = addFont(bPath, 29.0f, glyphRanges.Data);
        g_fontLyricsActiveMed = addFont(sbPath, 37.0f, glyphRanges.Data);
        g_fontLyricsActiveMedBold = addFont(bPath, 37.0f, glyphRanges.Data);

        // Крупные шрифты (1440p / 2560x1440 и 4K Fullscreen)
        g_fontMainLarge = addFont(sbPath, 22.0f, glyphRanges.Data);
        g_fontTitleLarge = addFont(bPath, 34.0f, glyphRanges.Data);
        g_fontArtistLarge = addFont(sbPath, 24.0f, glyphRanges.Data);
        g_fontLyricsLarge = addFont(sbPath, 35.0f, glyphRanges.Data);
        g_fontLyricsLargeBold = addFont(bPath, 35.0f, glyphRanges.Data);
        g_fontLyricsActiveLarge = addFont(sbPath, 45.0f, glyphRanges.Data);
        g_fontLyricsActiveLargeBold = addFont(bPath, 45.0f, glyphRanges.Data);
    } else {
        g_fontMain = io.Fonts->AddFontDefault();
        g_fontMainBold = g_fontMain;
        g_fontLibraryToggle = g_fontMain;
        g_fontLibraryToggleBold = g_fontMain;
        g_fontUiSmallBold = g_fontMain;
        g_fontUiBadge = g_fontMain;
        g_fontTitleBold = g_fontMain;
        g_fontArtistMedium = g_fontMain;
        g_fontLyricsRegular = g_fontMain;
        g_fontLyricsRegularBold = g_fontMainBold;
        g_fontLyricsActiveRegular = g_fontMain;
        g_fontLyricsActiveRegularBold = g_fontMainBold;

        g_fontMainMed = g_fontMain;
        g_fontTitleMed = g_fontMain;
        g_fontArtistMed = g_fontMain;
        g_fontLyricsMed = g_fontMain;
        g_fontLyricsMedBold = g_fontMainBold;
        g_fontLyricsActiveMed = g_fontMain;
        g_fontLyricsActiveMedBold = g_fontMainBold;

        g_fontMainLarge = g_fontMain;
        g_fontTitleLarge = g_fontMain;
        g_fontArtistLarge = g_fontMain;
        g_fontLyricsLarge = g_fontMain;
        g_fontLyricsLargeBold = g_fontMainBold;
        g_fontLyricsActiveLarge = g_fontMain;
        g_fontLyricsActiveLargeBold = g_fontMainBold;
    }

    const bool imguiGlfwReady = ImGui_ImplGlfw_InitForOpenGL(window, true);
    const bool imguiGlReady = imguiGlfwReady && ImGui_ImplOpenGL3_Init("#version 330");
    if (imguiGlfwReady && !g_originalWndProc) {
        g_originalWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
            hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(jfDisplayAwareWndProc)));
    }
    if (!imguiGlfwReady || !imguiGlReady) {
        MessageBoxW(nullptr, L"Не удалось инициализировать интерфейс ImGui.",
                    L"JewelFlow Player", MB_OK | MB_ICONERROR);
        if (imguiGlReady) ImGui_ImplOpenGL3_Shutdown();
        if (imguiGlfwReady) ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
        shutdownGraphicsStartup();
        return -1;
    }
    const uint64_t fontAtlasKey = FontAtlasCache::ComputeKey(*io.Fonts);
    bool fontAtlasCached = false;
    {
        FontAtlasCache::PreloadedCache preloadedAtlas = fontAtlasPreloadFuture.get();
        fontAtlasCached = FontAtlasCache::TryLoadPreloaded(*io.Fonts, fontAtlasKey, preloadedAtlas);
    }
    if (!fontAtlasCached) {
        if (io.Fonts->Build()) {
            FontAtlasCache::Save(*io.Fonts, fontAtlasKey, fontAtlasCachePath);
        }
    }
    if (!ImGui_ImplOpenGL3_CreateDeviceObjects()) {
        MessageBoxW(nullptr, L"Не удалось создать графические ресурсы ImGui.",
                    L"JewelFlow Player", MB_OK | MB_ICONERROR);
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
        shutdownGraphicsStartup();
        return -1;
    }
    // The GL texture keeps the bitmap. Keep font sources for a possible rebuild.
    io.Fonts->ClearTexData();

    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 20.0f;
    style.FrameRounding = 12.0f;
    style.GrabRounding = 9.0f;
    style.PopupRounding = 18.0f;
    style.PopupBorderSize = 1.0f;
    style.WindowBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;
    style.ItemSpacing = ImVec2(8, 6);
    style.WindowPadding = ImVec2(0, 0);

    io.GetClipboardTextFn = AppGetClipboardText;
    io.SetClipboardTextFn = AppSetClipboardText;

    Renderer renderer;
    if (!renderer.init()) {
        MessageBoxW(nullptr, L"Не удалось инициализировать рендерер JewelFlow. Проверьте драйвер видеокарты.",
                    L"JewelFlow Player", MB_OK | MB_ICONERROR);
        renderer.shutdown();
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
        shutdownGraphicsStartup();
        return -1;
    }
    g_coverTextures.init();
    ShelfSystem::init();
    ShelfSystem::prewarmRuntime();
    if (g_openVkOnStartup) {
        ShelfSystem::setStartupCacheOnly(true);
        ShelfSystem::setActiveShelf(ShelfKind::Vk);
    }
    renderer.setAAMode(g_savedAAMode);
    renderer.setReflectionsEnabled(g_savedReflections);
    renderer.setParallaxEnabled(g_savedParallax);
    float themeProgress = g_lightTheme ? 1.0f : 0.0f;
    {
        const glm::vec3 initialAccent = renderer.getCurrentAccent();
        WinterEffects::instance().initialize(g_winterThemeEnabled, Animation::smootherStep(themeProgress),
                                             initialAccent.r, initialAccent.g, initialAccent.b);
    }

    // Инициализация аппаратных таймеров OpenGL для дебаг-монитора (0% CPU оверхед)

    // Инициализация счетчиков ЦПУ (под официальную формулу Windows Task Manager)
    SYSTEM_INFO sysInfo;
    GetSystemInfo(&sysInfo);
    g_numLogicalCores = (sysInfo.dwNumberOfProcessors > 0) ? sysInfo.dwNumberOfProcessors : 1;

    FILETIME ftCreation, ftExit, ftKernel, ftUser, ftNow;
    if (GetProcessTimes(GetCurrentProcess(), &ftCreation, &ftExit, &ftKernel, &ftUser)) {
        GetSystemTimeAsFileTime(&ftNow);
        g_prevProcTime = fileTimeToUint64(ftKernel) + fileTimeToUint64(ftUser);
        g_prevWallTime = fileTimeToUint64(ftNow);
    }
    g_lastTelemetrySampleTime = glfwGetTime();

    float discFlightProgress = 0.0f;
    float hudAlpha = 0.0f;
    int hoverIndex = -1;
    int cachedPickIndex = -1;
    double lastMouseX = -1.0, lastMouseY = -1.0;
    double lastActiveTime = glfwGetTime();
    bool miniLyricsAnimating = false;
    double lastTime = glfwGetTime();
    double lastPresentedFrameStart = 0.0;
    FrameRate previousFrameRate = FrameRate::Paused;
    bool wasMeasuring = false;
    int profilerLastWidth = -1;
    int profilerLastHeight = -1;
    AAMode profilerLastAA = AAMode::MSAA;
    FileDialog fileDialog = FileDialog::None;
    bool startupScrollPending = true;
    bool windowShown = false;
    double lastPresentTime = 0.0;
    double lastLoopFrameStart = 0.0;
    double lastSwapEndTime = 0.0;
    double previousPresentInterval = 0.0;
    bool lastSwapFrameActive = false;
    double nextPacedSwapPhase = 0.0;
    double lastPacedPeriod = 0.0;
    double frameWorkEstimateSec = 0.0012;
    double frameWorkStartTime = 0.0;
    FrameRate lastFrameRate = FrameRate::Paused;
    double lastTargetFps = 60.0;
    int lastAppliedSavedMaxFps = g_savedMaxFps;
    bool lastFrameActive = false;
    bool settingsWasOpen = false;
    double nextWinterDateCheck = 0.0;
    double lastTimerLatenessMs = 0.0;
    double pendingInputWakeTime = -1.0;
    bool diagnosticsPrevActive = false;
    const auto focusWindow = [&]() {
        if (glfwGetWindowAttrib(window, GLFW_ICONIFIED) != 0 || IsIconic(hwnd)) {
            glfwRestoreWindow(window);
        }
        glfwShowWindow(window);
        glfwFocusWindow(window);
        SetForegroundWindow(hwnd);
    };
    const auto markWindowActive = [&]() {
        lastTime = glfwGetTime();
        lastActiveTime = lastTime;
        lastPresentedFrameStart = 0.0;
        lastPresentTime = 0.0;
        lastLoopFrameStart = 0.0;
        lastSwapEndTime = 0.0;
        previousPresentInterval = 0.0;
        lastSwapFrameActive = false;
        nextPacedSwapPhase = 0.0;
        lastPacedPeriod = 0.0;
        frameWorkEstimateSec = 0.0012;
        frameWorkStartTime = 0.0;
        wasMeasuring = false;
        g_windowNeedsRedraw = true;
        g_windowOccluded = false;
        g_lastOcclusionCheckTime = 0.0;
    };
    const auto hideWindowToTray = [&]() -> bool {
        if (!addTrayIcon(hwnd)) {
            g_hiddenToTray = false;
            focusWindow();
            return false;
        }
        glfwHideWindow(window);
        g_hiddenToTray = true;
        g_windowNeedsRedraw = false;
        g_windowOccluded = false;
        g_lastOcclusionCheckTime = 0.0;
        lastPresentedFrameStart = 0.0;
        wasMeasuring = false;
        return true;
    };
    const auto restoreWindowFromTray = [&]() {
        g_hiddenToTray = false;
        removeTrayIcon();
        focusWindow();
        markWindowActive();
    };

    glm::vec3 currentThemeAccent(0.52f, 0.53f, 0.55f);

    std::vector<PendingDownloadAnalysis> pendingDownloadAnalyses;

    enum class RemovalPhase { Idle, Pressed, Dragging, Returning, Removing };
    RemovalPhase removalPhase = RemovalPhase::Idle;
    Renderer::ShelfRemoval removal;
    int pressedTrack = -1;
    ImVec2 pressPosition;
    float grabOffsetX = 0.0f;
    float releaseDistance = 0.0f;
    float exitDistance = 0.0f;
    float removalZoneAlpha = 0.0f;
    float removalZoneHeat = 0.0f;
    bool removalFromDrag = false;
    double releaseTime = 0.0;
    const auto removeFromCollection = [&](int index) {
        const bool removingActiveTrack = (g_activePlayingTrack == index);
        int previousTrack = -1;
        if (removingActiveTrack && g_playlist.size() > 1) {
const int slot = findVisibleSlot(index);
            if (slot >= 0 && g_visibleIndices.size() > 1) {
                previousTrack = slot > 0 ? g_visibleIndices[slot - 1] : g_visibleIndices.back();
            }
            if (previousTrack < 0) {
                previousTrack = (index > 0) ? index - 1 : static_cast<int>(g_playlist.size()) - 1;
            }
        }
        if (g_pendingPlayback.path == g_playlist[index].widePath) {
            g_pendingPlayback = {};
            audio.cancelPendingFile();
        }
        if (removingActiveTrack) {
            stopPlayback(audio);
            g_activePlayingTrack = -1;
            g_selectedTrack = -1;
            g_lyricsInspectMode = false;
        } else if (g_activePlayingTrack > index) {
            g_activePlayingTrack--;
        }
        if (g_selectedTrack == index) g_selectedTrack = -1;
        if (g_selectedTrack > index) {
            g_selectedTrack--;
        }
        g_texOrder.erase(std::remove(g_texOrder.begin(), g_texOrder.end(), index), g_texOrder.end());
        for (auto& v : g_texOrder) {
            if (v > index) --v;
        }
        if (index >= 0 && index < static_cast<int>(g_texTracked.size())) {
            g_texTracked.erase(g_texTracked.begin() + index);
        }
        g_trackPaths.erase(g_playlist[index].widePath);
        forgetSavedPlaylistPath(g_playlist[index].widePath);
        MetadataParser::cleanup(g_playlist[index]);
        g_playlist.erase(g_playlist.begin() + index);
        reindexPlaylist();
        g_hoverWeights.erase(g_hoverWeights.begin() + index);
        std::erase(g_activeHover, index);
        for (auto& hovered : g_activeHover) {
            if (hovered > index) --hovered;
        }
        g_lastHoverIndex = -1;
        g_searchDirty = true;
        savePlaylistToDisk();
        rebuildVisibleIndicesIfNeeded();
        notifyPlaybackLibraryChanged();
        if (removingActiveTrack && previousTrack >= 0) {
            if (previousTrack > index) --previousTrack;
            if (previousTrack >= 0 && previousTrack < static_cast<int>(g_playlist.size()) &&
                requestTrackPlayback(previousTrack, audio)) {
                focusTrackOnShelf(previousTrack, g_visibleIndices);
            }
        }
    };

    while (!glfwWindowShouldClose(window)) {
        if (g_trayExitRequested) {
            g_trayExitRequested = false;
            g_forceExitRequested = true;
            removeTrayIcon();
            glfwSetWindowShouldClose(window, GLFW_TRUE);
            break;
        }
        if (g_trayRestoreRequested) {
            g_trayRestoreRequested = false;
            if (g_hiddenToTray) restoreWindowFromTray();
        }
        if (g_instanceActivateRequested && windowShown) {
            g_instanceActivateRequested = false;
            if (g_hiddenToTray) {
                restoreWindowFromTray();
            } else {
                focusWindow();
                markWindowActive();
            }
        }
        if (g_hideToTrayRequested) {
            g_hideToTrayRequested = false;
            if (g_minimizeToTray && !StoragePaths::isIsolatedMode()) {
                if (hideWindowToTray()) continue;
            }
        }
        if (fileDialog != FileDialog::None) {
            switch (std::exchange(fileDialog, FileDialog::None)) {
                case FileDialog::Tracks: openFileDialog(hwnd); break;
                case FileDialog::Folder: openFolderDialog(hwnd); break;
                case FileDialog::EditorCover: {
                    const auto image = chooseEditorImageFile(hwnd);
                    if (!image.empty()) {
                        loadEditorCoverPreview(image);
                        setEditorStatusLocked("Обложка выбрана — нажмите «Вшить обложку»", true);
                    }
                    break;
                }
                case FileDialog::VkSession: {
                    const auto session = chooseVkSessionFile(hwnd);
                    if (!session.empty()) {
                        YandexMusicManager::instance().importVkSessionAsync(session);
                    }
                    break;
                }
                case FileDialog::None: break;
            }
            // Time spent in a native file picker is outside the rendering loop.
            lastActiveTime = glfwGetTime();
            lastTime = lastActiveTime;
            lastPresentedFrameStart = 0.0;
            wasMeasuring = false;
        }
        double frameStart = glfwGetTime();

        bool isMinimized = windowShown && !g_hiddenToTray &&
            (IsIconic(hwnd) || (glfwGetWindowAttrib(window, GLFW_ICONIFIED) != 0));
        if (!windowShown || isMinimized || g_hiddenToTray) {
            g_windowOccluded = false;
            g_lastOcclusionCheckTime = 0.0;
        } else {
            const double nowCheck = glfwGetTime();
            const double checkInterval = g_windowOccluded ? 0.08 : 0.20;
            if (g_windowNeedsRedraw || g_lastOcclusionCheckTime <= 0.0 ||
                nowCheck - g_lastOcclusionCheckTime >= checkInterval) {
                g_windowOccluded = isWindowFullyOccluded(hwnd);
                g_lastOcclusionCheckTime = nowCheck;
            }
        }
        if (windowShown && (g_hiddenToTray || isMinimized || g_windowOccluded)) {
            lastPresentedFrameStart = 0.0;
            // Окно свёрнуто: ожидаем события SMTC / клики по кнопкам панели задач или таймаут 80 мс.
            // При клике в шторке Windows вызов PostMessage(hwnd, WM_NULL) мгновенно будит поток (0 мс задержки).
            glfwWaitEventsTimeout(0.08);
            double now = glfwGetTime();
            const float backgroundDt = std::clamp(static_cast<float>(now - lastTime), 0.0001f, 0.05f);
            lastTime = now;

            // 1. Приём обложек из сети (ленивая загрузка в VRAM)
            for (const auto& item : g_coverFetcher.pollCompleted()) {
                if (!item.ok) {
                    ShelfSystem::onVkCoverFallbackFailed(item.widePath);
                    continue;
                }
                if (!applyFetchedCover(item, now, lastActiveTime)) {
                    ShelfSystem::applyFetchedVkCover(item.widePath, item.cachePath,
                                                     item.forceRefresh, item.fileUpdated);
                }
            }
            processEditorJobs(audio);

            // 2. Очередь загрузки треков в фоне
            if (pollLibraryLoader(audio, now)) {
                notifyPlaybackLibraryChanged();
            }

            // 2.5. Приём завершённых онлайн-скачиваний из Яндекс Музыки
            processDownloads(audio, pendingDownloadAnalyses);

            if (rebuildVisibleIndicesIfNeeded()) notifyPlaybackNavigationChanged();

            if (g_playlistWriter.takeFailure()) showNotice("Не удалось сохранить плейлист");

            // 3. Обработка команд SMTC (Play, Pause, Next, Prev, Stop)
            processMediaActions(audio, now, lastActiveTime);
            if (applyPendingPlayback(audio, discFlightProgress)) lastActiveTime = now;
            audio.update();
            ShelfSystem::update(now, backgroundDt);

            // 4. Автоматическое переключение на следующий трек при завершении
            updateCrossfadePreload(audio, now, lastActiveTime);
            checkTrackEndAndAdvance(audio, now, lastActiveTime, &discFlightProgress);
            updateVkAutoPrefetch(audio, now);

            // 5. Синхронизация статуса воспроизведения с SMTC и миниатюрой
            SmtcManager::instance().poll();
            syncSmtcPlaybackState(audio);

            continue;
        }

        double frameInputTime = -1.0;
        double currentSwapTarget = 0.0;
        lastTimerLatenessMs = 0.0;
        // Schedule the start of frame work so that GL submission and
        // SwapBuffers land in the target vblank window. Waiting before work
        // (rather than after rendering) keeps the previous frame's present
        // complete before ImGui uploads its vertex buffer, avoiding a long
        // driver spin/block inside RenderDrawData at high refresh rates.
        {
            const double pacingPeriod = 1.0 / std::max(1.0, lastTargetFps);
            const double pacingLead = FramePacing::waitLeadSeconds(pacingPeriod);
            const double workEstimate = std::clamp(frameWorkEstimateSec, 0.0004, pacingPeriod * 0.6);
            const double currentPace = glfwGetTime();
            if (nextPacedSwapPhase <= 0.0 || std::abs(pacingPeriod - lastPacedPeriod) > 1e-6 ||
                nextPacedSwapPhase < currentPace - 0.5 * pacingPeriod) {
                nextPacedSwapPhase = currentPace + pacingPeriod;
                lastPacedPeriod = pacingPeriod;
            }
            const double desiredStart = nextPacedSwapPhase - pacingLead - workEstimate;
            currentSwapTarget = nextPacedSwapPhase - pacingLead;
            if (desiredStart > currentPace) {
                // Low-power modes wake immediately on input to return to the
                // active rate. In Active mode the remaining wait is short and
                // must stay phase-locked to vblank; input is polled at the
                // scheduled frame start instead of shifting the whole phase.
                const FrameWaitResult waitResult = frameTimer.waitUntil(desiredStart, !lastFrameActive);
                lastTimerLatenessMs = waitResult.latenessSeconds * 1000.0;
                if (waitResult.inputWake) {
                    pendingInputWakeTime = glfwGetTime();
                    nextPacedSwapPhase += pacingPeriod;
                } else if (waitResult.eventWake) {
                    g_windowNeedsRedraw = true;
                    updateMonitorRefreshHz(hwnd, glfwGetTime());
                    nextPacedSwapPhase += pacingPeriod;
                } else {
                    nextPacedSwapPhase += pacingPeriod;
                }
            } else {
                nextPacedSwapPhase = 0.0;
            }
        }
        frameWorkStartTime = glfwGetTime();
        glfwPollEvents();
        g_windowNeedsRedraw = false;

        double now = glfwGetTime();
        updateMonitorRefreshHz(hwnd, now);
        sharedUploadBudget().beginFrame(static_cast<int>(std::lround(lastTargetFps)));
        const bool inputEvent = !ImGui::GetCurrentContext()->InputEventsQueue.empty();
        if (inputEvent) {
            frameInputTime = pendingInputWakeTime > 0.0 ? pendingInputWakeTime : now;
            pendingInputWakeTime = -1.0;
        } else {
            pendingInputWakeTime = -1.0;
        }
        double rawDt = std::clamp(now - lastTime, 0.0001, 0.05);
        if (lastFrameRate != FrameRate::Active &&
            (inputEvent || now - g_lastScrollTime < 0.05)) {
            const double activeDiv = std::max(
                g_adaptiveActiveCap.divisor(),
                FramePacing::activeDivisorForCap(g_monitorRefreshHz, effectiveActiveFramerateCap()));
            const double activeFps = g_monitorRefreshHz / activeDiv;
            rawDt = std::min(rawDt, 1.0 / std::max(60.0, activeFps));
        }
        const float dt = static_cast<float>(rawDt);
        lastTime = now;
        if (now >= nextWinterDateCheck) {
            nextWinterDateCheck = now + 60.0;
            WinterTheme::Date today;
            if (WinterTheme::localToday(today)) {
                const WinterTheme::Evaluation winter = WinterTheme::evaluate(
                    today.year, today.month, today.day,
                    g_winterThemeOverride, g_winterThemeOverrideBoundary);
                if (!winter.overrideActive && g_winterThemeOverride != -1) {
                    g_winterThemeOverride = -1;
                    g_winterThemeOverrideBoundary = 0;
                }
                if (winter.enabled != g_winterThemeEnabled) {
                    g_winterThemeEnabled = winter.enabled;
                    g_screenBlur.reusable = false;
                }
            }
        }
        if (inputEvent) lastActiveTime = now;
        g_controlAnimation = {
            dt,
            Animation::followWeight(20.0f, dt),
            Animation::followWeight(28.0f, dt),
            Animation::followWeight(24.0f, dt)
        };
        const float targetSettings = g_showSettingsWindow ? 1.0f : 0.0f;
        const float settingsDuration = g_showSettingsWindow ? 0.28f : 0.21f;
        g_settingsAnimProgress = Animation::advance(g_settingsAnimProgress, targetSettings, dt / settingsDuration);

        if (g_searchAuthFlow.highlightTime > 0.0f) {
            g_searchAuthFlow.highlightTime = std::max(0.0f, g_searchAuthFlow.highlightTime - dt);
            lastActiveTime = now;
        }
        if (g_searchAuthFlow.settingsFlow) {
            auto& ym = YandexMusicManager::instance();
            if (g_searchAuthFlow.closePending) {
                if (!g_showSettingsWindow && g_settingsAnimProgress <= 0.001f) {
                    const bool shouldResume = g_searchAuthFlow.resumePending &&
                        g_searchAuthFlow.settingsQuery[0] != '\0';
                    g_searchSource = g_searchAuthFlow.settingsSource;
                    strncpy_s(g_searchQuery, sizeof(g_searchQuery), g_searchAuthFlow.settingsQuery, _TRUNCATE);
                    g_searchDirty = true;
                    g_searchAuthFlow = SearchAuthFlowState{};
                    if (shouldResume) {
                        submitYandexSearch();
                    }
                    lastActiveTime = now;
                }
            } else {
                const bool authOk = g_searchAuthFlow.settingsService == AuthHintService::VK
                    ? (ym.isVkAuthenticated() && !ym.isVkSessionExpired())
                    : ym.isAuthenticated();
                if (authOk && g_searchAuthFlow.autoClose) {
                    g_showSettingsWindow = false;
                    g_searchAuthFlow.closePending = true;
                    g_searchAuthFlow.resumePending = true;
                    g_searchAuthFlow.scrollRequested = false;
                    lastActiveTime = now;
                } else if (!g_showSettingsWindow && g_settingsAnimProgress <= 0.001f) {
                    g_searchAuthFlow.settingsFlow = false;
                    g_searchAuthFlow.closePending = false;
                    g_searchAuthFlow.resumePending = false;
                    g_searchAuthFlow.scrollRequested = false;
                    g_searchAuthFlow.highlightTime = 0.0f;
                }
            }
        }

        bool shortcutPromptAnimating = false;
        if (g_shortcutPromptPending) {
            g_shortcutPromptPending = false;
            g_promptKind = PromptKind::Shortcut;
            g_shortcutPromptPhase = ShortcutPromptPhase::Opening;
            g_shortcutPromptAnim = 0.0f;
            g_shortcutPromptConfirmT = 0.0f;
        }
        if (g_firstDownloadModalRequested && g_shortcutPromptPhase == ShortcutPromptPhase::Hidden) {
            g_firstDownloadModalRequested = false;
            g_promptKind = PromptKind::FirstDownload;
            g_shortcutPromptPhase = ShortcutPromptPhase::Opening;
            g_shortcutPromptAnim = 0.0f;
            g_shortcutPromptConfirmT = 0.0f;
            g_shortcutPromptCloseT = 0.0f;
        }
        if (g_winterWelcomePending && g_shortcutPromptPhase == ShortcutPromptPhase::Hidden &&
            !g_shortcutPromptPending && !g_firstDownloadModalRequested) {
            g_winterWelcomePending = false;
            g_promptKind = PromptKind::WinterWelcome;
            g_winterWelcomeChecked = false;
            g_shortcutPromptPhase = ShortcutPromptPhase::Opening;
            g_shortcutPromptAnim = 0.0f;
            g_shortcutPromptConfirmT = 0.0f;
            g_shortcutPromptCloseT = 0.0f;
        }
        if (g_shortcutPromptPhase == ShortcutPromptPhase::Opening) {
            g_shortcutPromptAnim = std::min(1.0f, g_shortcutPromptAnim + dt / 0.28f);
            shortcutPromptAnimating = true;
            if (g_shortcutPromptAnim >= 1.0f) {
                g_shortcutPromptAnim = 1.0f;
                g_shortcutPromptPhase = ShortcutPromptPhase::Open;
            }
        } else if (g_shortcutPromptPhase == ShortcutPromptPhase::Confirmed) {
            g_shortcutPromptConfirmT = std::min(1.0f, g_shortcutPromptConfirmT + dt / 0.66f);
            shortcutPromptAnimating = true;
            if (g_shortcutPromptConfirmT >= 1.0f) {
                g_shortcutPromptCloseT = 0.0f;
                g_shortcutPromptPhase = ShortcutPromptPhase::ClosingAccept;
            }
        } else if (g_shortcutPromptPhase == ShortcutPromptPhase::ClosingAccept) {
            g_shortcutPromptCloseT = std::min(1.0f, g_shortcutPromptCloseT + dt / 0.24f);
            shortcutPromptAnimating = true;
            if (g_shortcutPromptCloseT >= 1.0f) {
                g_shortcutPromptCloseT = 0.0f;
                g_shortcutPromptConfirmT = 0.0f;
                g_shortcutPromptAnim = 0.0f;
                g_shortcutPromptPhase = ShortcutPromptPhase::Hidden;
                if (g_promptKind != PromptKind::Shortcut) g_promptKind = PromptKind::Shortcut;
                if (g_firstDownloadModalRequested && g_shortcutPromptPhase == ShortcutPromptPhase::Hidden) {
                    g_firstDownloadModalRequested = false;
                    g_promptKind = PromptKind::FirstDownload;
                    g_shortcutPromptPhase = ShortcutPromptPhase::Opening;
                }
            }
        } else if (g_shortcutPromptPhase == ShortcutPromptPhase::ClosingRemind) {
            g_shortcutPromptCloseT = std::min(1.0f, g_shortcutPromptCloseT + dt / 0.62f);
            shortcutPromptAnimating = true;
            if (g_shortcutPromptCloseT >= 1.0f) {
                g_shortcutPromptCloseT = 0.0f;
                g_shortcutPromptAnim = 0.0f;
                g_shortcutPromptPhase = ShortcutPromptPhase::Hidden;
                if (g_promptKind != PromptKind::Shortcut) g_promptKind = PromptKind::Shortcut;
                g_settingsButtonGlow = 1.0f;
            }
        }
        if (g_settingsButtonGlow > 0.0f) {
            g_settingsButtonGlow = std::max(0.0f, g_settingsButtonGlow - dt / 0.95f);
            shortcutPromptAnimating = true;
        }

        if (g_playlistWriter.takeFailure()) showNotice("Не удалось сохранить плейлист");

        // Мгновенная обработка команд SMTC и панели задач в активном режиме
        processMediaActions(audio, now, lastActiveTime);

        // Приём завершённых онлайн-скачиваний из Яндекс Музыки
        processDownloads(audio, pendingDownloadAnalyses);

        // Асинхронный поиск в Яндекс Музыке с дебаунсом 280 мс
        if (g_searchSource != SearchSource::Local) {
            const std::string_view curQuery = g_searchQuery;
            if (curQuery != g_ymLastSearchQuery) {
                resetYandexSearch();
                g_ymLastSearchTypingTime = now;
                g_ymLastSearchQuery = curQuery;
            }
            const double searchDebounce = g_searchSource == SearchSource::VK ? 0.60 : 0.28;
            if (!g_searchAuthFlow.settingsFlow && !g_searchAuthFlow.closePending &&
                curQuery.length() >= 2 && now - g_ymLastSearchTypingTime > searchDebounce && g_ymSubmittedQuery != curQuery) {
                submitYandexSearch();
            }
        }

        const bool libraryChanged = pollLibraryLoader(audio, now);
        if (libraryChanged) {
            ShelfSystem::invalidateVkDownloadedPool();
            notifyPlaybackLibraryChanged();
        }

        // Приём завершённых фоновых загрузок обложек из сети (ленивая загрузка в VRAM)
        for (const auto& item : g_coverFetcher.pollCompleted()) {
            if (!item.ok) {
                ShelfSystem::onVkCoverFallbackFailed(item.widePath);
                continue;
            }
            if (!applyFetchedCover(item, now, lastActiveTime)) {
                ShelfSystem::applyFetchedVkCover(item.widePath, item.cachePath,
                                                 item.forceRefresh, item.fileUpdated);
            }
        }
        processEditorJobs(audio);
        if (applyPendingPlayback(audio, discFlightProgress)) lastActiveTime = now;

        int w = 1280, h = 720;
        glfwGetFramebufferSize(window, &w, &h);
        if (w <= 0 || h <= 0) continue;
        renderer.resize(w, h);
        io.FontDefault = (g_boldInterfaceFont && g_fontMainBold) ? g_fontMainBold : g_fontMain;
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        if (glfwGetWindowAttrib(window, GLFW_HOVERED) != GLFW_TRUE &&
            glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS &&
            glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_RIGHT) != GLFW_PRESS &&
            glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_MIDDLE) != GLFW_PRESS) {
            io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        }
        ImGui::NewFrame();
        if (!g_lyricsInspectMode) {
            g_annotationActiveLine = -1;
            g_annotationCardHasSnapshot = false;
            g_annotationCardSnapshot.clear();
            g_annotationCardRectValid = false;
            g_annotationCardAnim = 0.0f;
        }
        const float themeTarget = g_lightTheme ? 1.0f : 0.0f;
        const bool themeMoving = themeProgress != themeTarget;
        themeProgress = Animation::advance(themeProgress, themeTarget, dt / 0.58f);
        const float themeEase = Animation::smootherStep(themeProgress);
        renderer.setThemeProgress(themeEase);
        if (themeMoving) lastActiveTime = now;
        const auto surfaceLight = [&](float x, float y) {
            if (themeEase == 0.0f || themeEase == 1.0f) return themeEase;
            const float distance = std::hypot(x - w * 0.5f, y - h * 0.5f) / std::hypot(w * 0.5f, h * 0.5f);
            const float radius = -0.14f + 1.28f * themeEase;
            return 1.0f - Animation::smoothStep(std::clamp((distance - radius + 0.14f) / 0.28f, 0.0f, 1.0f));
        };

        double mouseX = 0.0, mouseY = 0.0;
        glfwGetCursorPos(window, &mouseX, &mouseY);
        const bool windowHovered = glfwGetWindowAttrib(window, GLFW_HOVERED) == GLFW_TRUE;
        const bool mouseInsideWindow = mouseX >= 0.0 && mouseX <= w && mouseY >= 0.0 && mouseY <= h;
        const bool pointerHovered = windowHovered && mouseInsideWindow;
        bool mouseMoved = pointerHovered &&
            (std::abs(mouseX - lastMouseX) > 0.25 || std::abs(mouseY - lastMouseY) > 0.25);
        if (mouseMoved || io.MouseDown[0] || io.MouseDown[1] || (io.MouseWheel != 0.0f && pointerHovered)) {
            lastActiveTime = now;
        }
        lastMouseX = mouseX;
        lastMouseY = mouseY;

        audio.update();
        g_lastFrameW = w;
        g_lastFrameH = h;
        ShelfSystem::update(now, dt);
        const ShelfSystem::OverviewPose overviewPose = ShelfSystem::overviewPose();
        const bool overviewActive = ShelfSystem::overviewOpen();
        Renderer::ShelfRowView overviewLocalRow;
        Renderer::ShelfRowView overviewVkRow;
        auto& activeVisible = ShelfSystem::activeVisibleIndices();
        auto& activeHoverWeights = ShelfSystem::activeHoverWeights();
        auto& activeHoverList = ShelfSystem::activeHoverList();
        int& activeLastHover = ShelfSystem::activeLastHoverIndex();
        float& activeScroll = ShelfSystem::activeShelfScroll();
        float& activeTarget = ShelfSystem::activeTargetScroll();
        int& activeSelected = ShelfSystem::activeSelectedTrack();
        const bool vkShelfActive = ShelfSystem::vkActive();
        static ShelfKind lastObservedShelf = ShelfSystem::activeShelf();
        static bool lastObservedOverview = ShelfSystem::overviewOpen();
        if (lastObservedShelf != ShelfSystem::activeShelf()) {
            lastObservedShelf = ShelfSystem::activeShelf();
            g_screenBlur.reusable = false;
            cancelFocusScroll();
            g_edgeScrollJumpActive = false;
            g_sliderDragging = false;
            removalPhase = RemovalPhase::Idle;
            removal = {};
        }
        if (lastObservedOverview != overviewActive) {
            lastObservedOverview = overviewActive;
            g_screenBlur.reusable = false;
            cancelFocusScroll();
            g_edgeScrollJumpActive = false;
            g_sliderDragging = false;
            removalPhase = RemovalPhase::Idle;
            removal = {};
        }
        const glm::vec3 overviewAccent = renderer.getCurrentAccent();
        if (overviewActive) {
            overviewLocalRow.playlist = &g_playlist;
            overviewLocalRow.covers = &g_coverTextures;
            overviewLocalRow.visibleIndices = &g_visibleIndices;
            overviewLocalRow.hoverWeights = &g_hoverWeights;
            overviewLocalRow.shelfScroll = g_shelfScroll;
            overviewLocalRow.selectedIndex = -1;
            overviewLocalRow.activePlayingIndex = -1;
            overviewLocalRow.rouletteHighlightIndex = -1;
            overviewLocalRow.rowY = 0.0f;
            overviewLocalRow.pushZ = overviewPose.localPush;
            overviewLocalRow.opacity = overviewPose.localOpacity;
            overviewLocalRow.rowHighlight = overviewPose.localHighlight;
            overviewLocalRow.highlightColor = overviewAccent;

            overviewVkRow.playlist = &ShelfSystem::vkPlaylist();
            overviewVkRow.covers = &ShelfSystem::vkCoverCache();
            overviewVkRow.visibleIndices = &ShelfSystem::vkVisibleIndices();
            overviewVkRow.hoverWeights = &ShelfSystem::vkHoverWeights();
            overviewVkRow.shelfScroll = ShelfSystem::vkShelfScroll();
            overviewVkRow.selectedIndex = -1;
            overviewVkRow.activePlayingIndex = -1;
            overviewVkRow.rouletteHighlightIndex = -1;
            overviewVkRow.rowY = -Renderer::kShelfRowGap;
            overviewVkRow.pushZ = overviewPose.vkPush;
            overviewVkRow.opacity = overviewPose.vkOpacity;
            overviewVkRow.rowHighlight = overviewPose.vkHighlight;
            overviewVkRow.highlightColor = overviewAccent;
            overviewVkRow.statusKinds = &ShelfSystem::vkStatusKinds();
            overviewVkRow.statusProgress = &ShelfSystem::vkStatusProgress();
            overviewVkRow.statusPrevKinds = &ShelfSystem::vkStatusPrevKinds();
            overviewVkRow.statusBlend = &ShelfSystem::vkStatusBlend();

            renderer.setPrimaryRowPresentation(0.0f, overviewPose.localPush,
                                                overviewPose.localOpacity, overviewPose.localHighlight,
                                                overviewAccent);
            renderer.setOverviewCamera(overviewPose.v, overviewPose.b);
        } else if (vkShelfActive) {
            renderer.setPrimaryRowPresentation(-Renderer::kShelfRowGap, 0.0f, 1.0f, 0.0f, overviewAccent);
            renderer.setOverviewCamera(0.0f, 1.0f);
        } else {
            renderer.setPrimaryRowPresentation(0.0f, 0.0f, 1.0f, 0.0f, overviewAccent);
            renderer.setOverviewCamera(0.0f, 0.0f);
        }
        const bool fullscreenWindow = IsZoomed(hwnd) != FALSE ||
            glfwGetWindowMonitor(window) != nullptr;
        const float pullbackTarget = fullscreenWindow ? 1.0f : 0.0f;
        if (g_shelfPullbackProgress != pullbackTarget) {
            g_shelfPullbackProgress = Animation::advance(g_shelfPullbackProgress, pullbackTarget, dt / 0.28f);
            if (std::abs(g_shelfPullbackProgress - pullbackTarget) <= 0.001f) {
                g_shelfPullbackProgress = pullbackTarget;
            }
            lastActiveTime = now;
        }
        renderer.setShelfPullback(g_shelfPullbackProgress);

        // Кинематографичный 3D-параллакс камеры вслед за курсором мыши:
        // Динамически оживляет акриловые грани и отражения в полу
        float normMouseX = (w > 0) ? static_cast<float>((mouseX - w * 0.5) / (w * 0.5)) : 0.0f;
        float normMouseY = (h > 0) ? static_cast<float>((mouseY - h * 0.5) / (h * 0.5)) : 0.0f;
        bool parallaxActive = !g_lyricsInspectMode && !isMinimized && pointerHovered;
        if (removalPhase == RemovalPhase::Idle) renderer.updateParallax(normMouseX, normMouseY, dt, parallaxActive);

        const bool visibleTracksChanged = rebuildVisibleIndicesIfNeeded();
        if (visibleTracksChanged) notifyPlaybackNavigationChanged();
        if (startupScrollPending) {
            if (!g_visibleIndices.empty()) {
                const float startupMaxScroll = (std::max)(0.0f,
                    (static_cast<float>(g_visibleIndices.size()) - 1.0f) * kSpacing);
                g_targetScroll = startupMaxScroll;
                g_shelfScroll = startupMaxScroll;
                g_edgeScrollJumpActive = false;
                cancelFocusScroll();
            }
            if (g_pendingLoadQueue.empty()) {
                startupScrollPending = false;
                            }
        }

        // Плавная анимация 3D-разворота бокса (Lyrics / Караоке на задней стороне)
        const int inspectTrackIdx = (g_activePlayingTrack >= 0 && g_activePlayingTrack < static_cast<int>(g_playlist.size()))
            ? g_activePlayingTrack : 0;
        const bool offscreenInspect = renderer.isInspectTrackOffscreen(
            ShelfSystem::activePlayingIndex(), activeVisible, activeScroll);
        g_inspectOffscreenBranch = offscreenInspect;
        float targetInspect = (g_lyricsInspectMode && !g_playlist.empty()) ? 1.0f : 0.0f;
        if (targetInspect == 0.0f && g_lyricsWindowProgress > 0.001f) {
            targetInspect = 1.0f;
        }
        if (g_inspectProgress != targetInspect) {
            const float duration = targetInspect == 1.0f
                ? (offscreenInspect ? 0.32f : 0.460f)
                : (offscreenInspect ? 0.27f : 0.375f);
            g_inspectProgress = Animation::advance(g_inspectProgress, targetInspect, dt / duration);
            lastActiveTime = now;
        }

        float targetFrontFlip = g_inspectShowFront ? 1.0f : 0.0f;
        if (g_inspectFrontFlip != targetFrontFlip) {
            g_inspectFrontFlip = Animation::advance(g_inspectFrontFlip, targetFrontFlip, dt / 0.30f);
            lastActiveTime = now;
        }

        if (g_roulette.active) {
            lastActiveTime = now;
            if (g_visibleIndices.empty()) {
                g_roulette.active = false;
                g_roulette.currentTrack = -1;
            } else {
                g_roulette.stepTimer += dt;
                if (g_roulette.stepTimer >= g_roulette.stepDuration) {
                    g_roulette.stepTimer -= g_roulette.stepDuration;
                    g_roulette.stepsRemaining--;

                    if (g_roulette.stepsRemaining <= 0) {
                        g_roulette.active = false;
                        int winSlot = std::clamp(g_roulette.targetSlot, 0, static_cast<int>(g_visibleIndices.size()) - 1);
                        int winTrack = g_visibleIndices[winSlot];
                        g_roulette.currentSlot = winSlot;
                        g_roulette.currentTrack = winTrack;

                        if (winTrack >= 0 && winTrack < static_cast<int>(g_playlist.size())) {
                            requestTrackPlayback(winTrack, audio);
                        }
                    } else {
                        if (g_roulette.stepsRemaining == 1) {
                            g_roulette.currentSlot = std::clamp(g_roulette.targetSlot, 0, static_cast<int>(g_visibleIndices.size()) - 1);
                        } else {
                            int lo = std::clamp(g_roulette.winSlotStart, 0, static_cast<int>(g_visibleIndices.size()) - 1);
                            int hi = std::clamp(g_roulette.winSlotEnd, lo, static_cast<int>(g_visibleIndices.size()) - 1);
                            std::uniform_int_distribution<int> localDist(lo, hi);
                            int nextSlot = localDist(getRng());
                            if (nextSlot == g_roulette.currentSlot && hi > lo) {
                                nextSlot = lo + (nextSlot + 1 - lo) % (hi - lo + 1);
                            }
                            g_roulette.currentSlot = nextSlot;
                        }
                        g_roulette.currentTrack = g_visibleIndices[g_roulette.currentSlot];

                        float progress = 1.0f - static_cast<float>(g_roulette.stepsRemaining) / static_cast<float>(g_roulette.totalSteps);
                        g_roulette.stepDuration = 0.055f + std::pow(progress, 2.3f) * 0.26f;
                    }
                }
            }
        }

        const bool edgePopupOpen = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        const bool sceneControlsAllowed = !ShelfSystem::activePlaylist().empty() && !activeVisible.empty() &&
            removalPhase == RemovalPhase::Idle && !g_roulette.active && !g_lyricsInspectMode &&
            g_inspectProgress < 0.01f && !g_showSettingsWindow && g_settingsAnimProgress <= 0.001f &&
            !g_showTrackEditor && !g_showHotkeysDialog && fileDialog == FileDialog::None &&
            g_shortcutPromptPhase == ShortcutPromptPhase::Hidden &&
            !ShelfSystem::overviewOpen() &&
            g_pendingPlayback.path.empty() && !edgePopupOpen && !io.WantTextInput;
        const bool edgeArrowsAllowed = sceneControlsAllowed && g_edgeArrowsEnabled;
        const float edgeUiScale = std::clamp(std::min(static_cast<float>(w) / 1380.0f,
                                                       static_cast<float>(h) / 800.0f), 1.0f, 1.12f);
        const float edgeDockScale = 1.0f + (edgeUiScale - 1.0f) * 0.65f;
        const float edgeTopSafe = (16.0f + 46.0f + 22.0f) * edgeUiScale;
        const float edgeDockTop = static_cast<float>(h) - (92.0f + 18.0f) * edgeDockScale - 18.0f * edgeUiScale;
        const float edgeRadius = 18.0f * edgeUiScale;
        const float edgeVisualMax = edgeRadius * 1.22f + 8.0f * edgeUiScale;
        const float edgeMargin = std::max(38.0f * edgeUiScale, edgeVisualMax + 3.0f * edgeUiScale);
        const float edgeCenterY = std::clamp((edgeTopSafe + edgeDockTop) * 0.5f,
            edgeTopSafe + edgeRadius + 6.0f * edgeUiScale,
            std::max(edgeTopSafe + edgeRadius + 6.0f * edgeUiScale,
                     edgeDockTop - edgeRadius - 6.0f * edgeUiScale));
        const float edgeRevealZone = 112.0f * edgeUiScale;
        const float edgeLeftX = edgeMargin;
        const float edgeRightX = static_cast<float>(w) - edgeMargin;
        const bool edgeLeftWant = edgeArrowsAllowed && pointerHovered && mouseX <= edgeRevealZone;
        const bool edgeRightWant = edgeArrowsAllowed && pointerHovered && mouseX >= static_cast<float>(w) - edgeRevealZone;
        const auto edgePointerIn = [&](float cx, float cy, float radius) {
            const float dx = static_cast<float>(mouseX) - cx;
            const float dy = static_cast<float>(mouseY) - cy;
            return dx * dx + dy * dy <= radius * radius;
        };
        const bool edgeLeftHover = edgeLeftWant && !io.WantCaptureMouse &&
            edgePointerIn(edgeLeftX, edgeCenterY, edgeRadius + 4.0f * edgeUiScale);
        const bool edgeRightHover = edgeRightWant && !io.WantCaptureMouse &&
            edgePointerIn(edgeRightX, edgeCenterY, edgeRadius + 4.0f * edgeUiScale);
        g_edgeArrowHovered = edgeLeftHover || edgeRightHover;
        g_edgeArrowClicked = false;
        if (g_edgeArrowHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            g_edgeArrowClicked = true;
            const bool goStart = edgeLeftHover;
            EdgeArrowState& st = goStart ? g_edgeArrowLeft : g_edgeArrowRight;
            st.clickBounce = 1.0f;
            const float maxScroll = (std::max)(0.0f, (static_cast<float>(activeVisible.size()) - 1.0f) * kSpacing);
            const float target = goStart ? 0.0f : maxScroll;
            const float direction = goStart ? -1.0f : 1.0f;
            const float distance = std::abs(target - activeScroll);
            cancelFocusScroll();
            g_edgeScrollJumpActive = true;
            g_edgeScrollJumpFrom = activeScroll;
            g_edgeScrollJumpTo = target;
            g_edgeScrollJumpElapsed = 0.0f;
            g_edgeScrollJumpDir = direction;
            g_edgeScrollJumpTravelEnd = distance < 0.04f ? 0.0f : 0.72f;
            g_edgeScrollJumpDuration = distance < 0.04f ? 0.34f
                : std::clamp(0.34f + distance * 0.055f, 0.42f, 0.85f);
            g_edgeScrollJumpOvershoot = std::min(kSpacing * 0.85f, 0.19f);
            activeTarget = target;
            lastActiveTime = now;
        }
        const auto updateEdgeArrowState = [&](EdgeArrowState& st, bool want, bool hover, bool pressed) {
            const float visTarget = want ? 1.0f : 0.0f;
            const float hoverTarget = hover ? 1.0f : 0.0f;
            const float pressTarget = pressed ? 1.0f : 0.0f;
            if (st.visibility != visTarget) {
                st.visibility = Animation::follow(st.visibility, visTarget,
                    Animation::followWeight(want ? 18.0f : 22.0f, dt), 0.001f);
            }
            st.hover = Animation::follow(st.hover, hoverTarget,
                g_controlAnimation.hoverWeight, 0.001f);
            st.press = Animation::follow(st.press, pressTarget,
                g_controlAnimation.pressWeight, 0.001f);
            if (st.clickBounce > 0.0f) {
                st.clickBounce = std::max(0.0f, st.clickBounce - dt * 4.8f);
            }
            if (st.visibility != visTarget || st.hover != hoverTarget ||
                st.press != pressTarget || st.clickBounce > 0.0f) {
                lastActiveTime = now;
            }
        };
        updateEdgeArrowState(g_edgeArrowLeft, edgeLeftWant, edgeLeftHover,
            edgeLeftHover && ImGui::IsMouseDown(ImGuiMouseButton_Left));
        updateEdgeArrowState(g_edgeArrowRight, edgeRightWant, edgeRightHover,
            edgeRightHover && ImGui::IsMouseDown(ImGuiMouseButton_Left));

        const float sliderDockRestY = static_cast<float>(h) - (92.0f + 18.0f) * edgeDockScale;
        const float sliderDpiScale = std::clamp(
            std::min(static_cast<float>(w) / 1380.0f, static_cast<float>(h) / 800.0f),
            1.0f, 1.75f);
        const float sliderMargin = 38.0f * edgeUiScale;
        const float sliderLeft = sliderMargin;
        const float sliderSpanW = std::max(1.0f, static_cast<float>(w) - 2.0f * sliderMargin);
        const float sliderThumbBaseW = 58.0f * sliderDpiScale;
        const float sliderThumbBaseH = 8.5f * sliderDpiScale;
        // Ползунок центрируется на спроецированной линии полки.
        const float sliderY = std::round(renderer.getShelfLineScreenY());
        const float sliderMaxScroll = (std::max)(0.0f,
            (static_cast<float>(activeVisible.size()) - 1.0f) * kSpacing);
        const bool sliderAllowed = sceneControlsAllowed && sliderMaxScroll > 0.001f;
        if (!sliderAllowed) g_sliderDragging = false;
        const float sliderHitHalfH = 14.0f * edgeUiScale;
        const float sliderHoverHalfH = 26.0f * edgeUiScale;
        const float sliderAreaLeft = sliderLeft - 24.0f * edgeUiScale;
        const float sliderAreaRight = sliderLeft + sliderSpanW + 24.0f * edgeUiScale;
        const bool sliderInSpan = mouseX >= sliderLeft && mouseX <= sliderLeft + sliderSpanW &&
            mouseY >= sliderY - sliderHitHalfH && mouseY <= sliderY + sliderHitHalfH;
        const bool sliderAreaHover = sliderAllowed && pointerHovered && !io.WantCaptureMouse &&
            mouseX >= sliderAreaLeft && mouseX <= sliderAreaRight &&
            mouseY >= sliderY - sliderHoverHalfH && mouseY <= sliderY + sliderHoverHalfH;
        const float sliderProgress = sliderMaxScroll > 0.001f
            ? std::clamp(activeScroll / sliderMaxScroll, 0.0f, 1.0f) : 0.0f;
        const float sliderTravel = std::max(1.0f, sliderSpanW - sliderThumbBaseW);
        const float sliderThumbX = sliderLeft + sliderProgress * sliderTravel;
        const bool sliderOnThumb = mouseX >= sliderThumbX - 8.0f * edgeUiScale &&
            mouseX <= sliderThumbX + sliderThumbBaseW + 8.0f * edgeUiScale;
        g_sliderHovered = sliderAllowed && pointerHovered && !io.WantCaptureMouse && sliderInSpan;
        if (g_sliderHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            g_sliderDragging = true;
            g_sliderGrabOffset = sliderOnThumb
                ? static_cast<float>(mouseX) - sliderThumbX
                : sliderThumbBaseW * 0.5f;
            lastActiveTime = now;
        }
        if (g_sliderDragging) {
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || !sliderAllowed) {
                g_sliderDragging = false;
            } else {
                const float thumbX = std::clamp(static_cast<float>(mouseX) - g_sliderGrabOffset,
                    sliderLeft, sliderLeft + sliderTravel);
                const float progress = (thumbX - sliderLeft) / sliderTravel;
                activeTarget = progress * sliderMaxScroll;
                g_edgeScrollJumpActive = false;
                cancelFocusScroll();
                ShelfSystem::notifyVkUserScroll();
                lastActiveTime = now;
            }
        }
        const bool sliderScrollActive = g_edgeScrollJumpActive || g_sliderDragging ||
            std::abs(activeScroll - activeTarget) > 0.001f || (now - g_lastScrollTime < 0.6);
        const bool sliderWantVisible = sliderAllowed &&
            (sliderAreaHover || g_sliderHovered || g_sliderDragging || sliderScrollActive);
        const float sliderVisTarget = sliderWantVisible ? 1.0f : 0.0f;
        if (g_sliderVisibility != sliderVisTarget) {
            g_sliderVisibility = Animation::advance(g_sliderVisibility, sliderVisTarget,
                dt / (sliderWantVisible ? 0.18f : 0.22f));
            if (std::abs(g_sliderVisibility - sliderVisTarget) <= 0.001f) {
                g_sliderVisibility = sliderVisTarget;
            }
            lastActiveTime = now;
        }
        const float sliderHoverTarget = (g_sliderHovered || g_sliderDragging) ? 1.0f : 0.0f;
        const float sliderDragTarget = g_sliderDragging ? 1.0f : 0.0f;
        g_sliderHoverAnim = Animation::follow(g_sliderHoverAnim,
            sliderHoverTarget,
            g_controlAnimation.hoverWeight, 0.001f);
        g_sliderDragAnim = Animation::follow(g_sliderDragAnim,
            sliderDragTarget,
            g_controlAnimation.pressWeight, 0.001f);
        if (g_sliderVisibility != sliderVisTarget ||
            g_sliderHoverAnim != sliderHoverTarget ||
            g_sliderDragAnim != sliderDragTarget) {
            lastActiveTime = now;
        }

        // Скролл полки мышью и плавный автоскролл у краёв (отключён, когда открыт режим осмотра задней стороны бокса)
        if (removalPhase == RemovalPhase::Idle && !io.WantCaptureMouse && !g_edgeArrowHovered && !g_edgeArrowClicked &&
            !g_sliderHovered && !g_sliderDragging && !activeVisible.empty() && !g_roulette.active && g_inspectProgress < 0.1f &&
            !ShelfSystem::overviewOpen()) {
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Right) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
                g_edgeScrollJumpActive = false;
                cancelFocusScroll();
                activeTarget -= io.MouseDelta.x * 0.0045f;
                ShelfSystem::notifyVkUserScroll();
                lastActiveTime = now;
            } else if (pointerHovered && mouseY > 85 && mouseY < h - 115) {
                float edgeZone = 85.0f;
                if (mouseX < edgeZone && mouseX >= 0) {
                    float factor = (edgeZone - static_cast<float>(mouseX)) / edgeZone;
                    g_edgeScrollJumpActive = false;
                    cancelFocusScroll();
                    activeTarget -= factor * 1.35f * dt;
                    ShelfSystem::notifyVkUserScroll();
                    lastActiveTime = now;
                } else if (mouseX > w - edgeZone && mouseX <= w) {
                    float factor = (static_cast<float>(mouseX) - (w - edgeZone)) / edgeZone;
                    g_edgeScrollJumpActive = false;
                    cancelFocusScroll();
                    activeTarget += factor * 1.35f * dt;
                    ShelfSystem::notifyVkUserScroll();
                    lastActiveTime = now;
                }
            }
        }

        const float prevShelfScroll = activeScroll;
        bool isScrolling = false;
        if (ShelfSystem::overviewOpen()) {
            g_edgeScrollJumpActive = false;
            cancelFocusScroll();
            activeTarget = activeScroll;
        } else if (removalPhase != RemovalPhase::Idle && !vkShelfActive) {
            g_edgeScrollJumpActive = false;
            cancelFocusScroll();
            activeTarget = activeScroll;
        } else if (g_sliderDragging) {
            // Direct manipulation must track the cursor 1:1 instead of running
            // through the wheel/scroll smoothing filter.
            g_edgeScrollJumpActive = false;
            cancelFocusScroll();
            activeScroll = activeTarget;
        } else if (!activeVisible.empty()) {
            float maxScroll = (std::max)(0.0f, (static_cast<float>(activeVisible.size()) - 1.0f) * kSpacing);
            const float overscroll = kSpacing * 1.5f;
            if (g_focusScrollActive) {
                g_focusScrollElapsed += dt;
                const float p = std::clamp(g_focusScrollElapsed /
                    std::max(g_focusScrollDuration, 0.01f), 0.0f, 1.0f);
                const float eased = Animation::smoothStep(p);
                activeScroll = g_focusScrollFrom + (g_focusScrollTo - g_focusScrollFrom) * eased;
                activeTarget = g_focusScrollTo;
                isScrolling = p < 1.0f;
                lastActiveTime = now;
                if (p >= 1.0f) {
                    g_focusScrollActive = false;
                    activeScroll = g_focusScrollTo;
                    activeTarget = g_focusScrollTo;
                }
            } else if (g_edgeScrollJumpActive) {
                g_edgeScrollJumpTo = std::clamp(g_edgeScrollJumpTo, 0.0f, maxScroll);
                g_edgeScrollJumpElapsed += dt;
                const float p = std::clamp(g_edgeScrollJumpElapsed /
                    std::max(g_edgeScrollJumpDuration, 0.01f), 0.0f, 1.0f);
                float value;
                if (g_edgeScrollJumpTravelEnd > 0.0f && p <= g_edgeScrollJumpTravelEnd) {
                    const float travelP = std::clamp(p / g_edgeScrollJumpTravelEnd, 0.0f, 1.0f);
                    value = g_edgeScrollJumpFrom + (g_edgeScrollJumpTo - g_edgeScrollJumpFrom) *
                        Animation::smootherStep(travelP);
                } else {
                    const float bounceP = g_edgeScrollJumpTravelEnd > 0.0f
                        ? (p - g_edgeScrollJumpTravelEnd) / (1.0f - g_edgeScrollJumpTravelEnd)
                        : p;
                    const float bump = std::sin(3.14159265f * std::clamp(bounceP, 0.0f, 1.0f));
                    value = g_edgeScrollJumpTo + g_edgeScrollJumpDir *
                        g_edgeScrollJumpOvershoot * bump * bump;
                }
                activeScroll = value;
                activeTarget = g_edgeScrollJumpTo;
                isScrolling = true;
                lastActiveTime = now;
                if (p >= 1.0f) {
                    g_edgeScrollJumpActive = false;
                    activeScroll = g_edgeScrollJumpTo;
                    activeTarget = g_edgeScrollJumpTo;
                    isScrolling = false;
                }
            } else {
                activeTarget = std::clamp(activeTarget, -overscroll, maxScroll + overscroll);

                // Мягкий возврат (rubber band / spring back) при выходе за пределы крайних обложек
                const float scrollBoundary = std::clamp(activeTarget, 0.0f, maxScroll);
                if (activeTarget != scrollBoundary) {
                    const float previousTarget = activeTarget;
                    activeTarget = Animation::follow(activeTarget, scrollBoundary,
                                                       Animation::followWeight(10.0f, dt), 0.0005f);
                    if (activeTarget != previousTarget) lastActiveTime = now;
                }

                float diffScroll = activeTarget - activeScroll;
                if (std::abs(diffScroll) > 0.0001f) {
                    activeScroll = Animation::follow(activeScroll, activeTarget,
                                                      Animation::followWeight(13.5f, dt), 0.0001f);
                    if (activeScroll != activeTarget) {
                        isScrolling = true;
                        lastActiveTime = now;
                    } else {
                        activeScroll = activeTarget;
                    }
                } else {
                    activeScroll = activeTarget;
                }
            }
        } else {
            g_edgeScrollJumpActive = false;
            cancelFocusScroll();
            activeTarget = 0.0f;
            activeScroll = 0.0f;
        }
        const float shelfScrollVelocity = dt > 1e-5f ? (activeScroll - prevShelfScroll) / dt : 0.0f;

        if (g_roulette.active) {
            hoverIndex = g_roulette.currentTrack;
        } else if (!pointerHovered || io.WantCaptureMouse || g_edgeArrowHovered || g_edgeArrowClicked ||
                   g_sliderHovered || g_sliderDragging || ShelfSystem::overviewOpen() ||
                   g_shortcutPromptPhase != ShortcutPromptPhase::Hidden ||
                   activeVisible.empty() || mouseY < 75.0 || g_inspectProgress > 0.1f) {
            hoverIndex = -1;
            cachedPickIndex = -1;
        } else if (mouseMoved || isScrolling || libraryChanged || visibleTracksChanged) {
            // Во время пролистывания полки обложки непрерывно реагируют на курсор:
            // Луч проверяется каждый кадр движения, обеспечивая живой тактильный отклик
            cachedPickIndex = renderer.pickTrack(mouseX, mouseY, activeVisible, activeHoverWeights, activeScroll);
            hoverIndex = cachedPickIndex;
        } else {
            hoverIndex = cachedPickIndex;
        }

        const float mainUiScale = std::clamp(std::min(static_cast<float>(w) / 1380.0f, static_cast<float>(h) / 800.0f), 1.0f, 1.12f);
        const float dockScale = 1.0f + (mainUiScale - 1.0f) * 0.65f;
        const float dockH = 92.0f * dockScale;
        const float dockBottom = 18.0f * dockScale;
        const float dockCoverSize = 60.0f * dockScale;
        const float dockCoverInset = 16.0f * dockScale;
        const float dockW = std::min(932.0f * dockScale, static_cast<float>(w) - 32.0f * dockScale);
        const float dockX = (w - dockW) * 0.5f;
        const float dockRestY = static_cast<float>(h) - dockH - dockBottom;
        const float zoneWidth = std::clamp(w * 0.18f, 90.0f * dockScale, 240.0f * dockScale);
        const ImVec2 zoneMin(14.0f * dockScale, 82.0f * dockScale);
        const ImVec2 zoneMax(std::min(w - 12.0f * dockScale, zoneWidth), std::max(95.0f * dockScale, dockRestY - 26.0f * dockScale));
        const auto insideZone = [&](float x, float y) {
            return x >= zoneMin.x && x <= zoneMax.x && y >= zoneMin.y && y <= zoneMax.y;
        };
        const auto captureRemovalPose = [&](int track) {
            const int slot = findVisibleSlot(track);
            if (slot < 0) return false;
            const float lift = track == g_activePlayingTrack
                ? (1.0f - std::cos(static_cast<float>(now) * 6.4f)) * 0.011f : 0.0f;
            removal = renderer.removalPose(track, slot,
                                           g_shelfScroll, g_hoverWeights[track], lift);
            return true;
        };
        const auto finishRemoval = [&](bool remove) {
            removalPhase = remove ? RemovalPhase::Removing : RemovalPhase::Returning;
            releaseTime = now;
            releaseDistance = removal.distance;
            exitDistance = renderer.removalDistance(removal, -w * 0.65f);
            lastActiveTime = now;
        };

        if (visibleTracksChanged && removal.track >= 0) {
            removal.slot = findVisibleSlot(removal.track);
        }

        if (vkShelfActive) {
            static bool vkClickPending = false;
            static ImVec2 vkClickPos;
            static std::string vkClickTrackId;
            static int vkClickTrackAccount = 0;
            if (removalPhase != RemovalPhase::Idle) removalPhase = RemovalPhase::Idle;
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && pointerHovered && !io.WantCaptureMouse &&
                !g_edgeArrowHovered && !g_edgeArrowClicked && !g_sliderHovered && !g_sliderDragging &&
                !g_roulette.active && !g_lyricsInspectMode && g_inspectProgress < 0.01f &&
                hoverIndex >= 0 && !ShelfSystem::overviewOpen() &&
                g_shortcutPromptPhase == ShortcutPromptPhase::Hidden) {
                const auto& tracks = ShelfSystem::vkTracks();
                if (hoverIndex < static_cast<int>(tracks.size())) {
                    vkClickPending = true;
                    vkClickPos = ImVec2(static_cast<float>(mouseX), static_cast<float>(mouseY));
                    vkClickTrackId = tracks[hoverIndex].id;
                    vkClickTrackAccount = ShelfSystem::vkAccountId() > 0
                        ? ShelfSystem::vkAccountId()
                        : YandexMusicManager::instance().getVkAccountId();
                }
            }
            if (vkClickPending && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                const float dx = static_cast<float>(mouseX) - vkClickPos.x;
                const float dy = static_cast<float>(mouseY) - vkClickPos.y;
                const int hoveredIndexNow = (hoverIndex >= 0 &&
                    hoverIndex < static_cast<int>(ShelfSystem::vkTracks().size()) &&
                    ShelfSystem::vkTracks()[hoverIndex].id == vkClickTrackId) ? hoverIndex : -1;
                const int resolvedIndex = ShelfSystem::vkIndexForId(vkClickTrackId);
                const int currentAccount = ShelfSystem::vkAccountId() > 0
                    ? ShelfSystem::vkAccountId()
                    : YandexMusicManager::instance().getVkAccountId();
                const bool accountMatches = vkClickTrackAccount <= 0 || currentAccount <= 0 ||
                                            vkClickTrackAccount == currentAccount;
                const auto& tracksNow = ShelfSystem::vkTracks();
                const bool idMatches = resolvedIndex >= 0 &&
                    resolvedIndex < static_cast<int>(tracksNow.size()) &&
                    tracksNow[resolvedIndex].id == vkClickTrackId;
                if (!io.WantCaptureMouse && hoveredIndexNow >= 0 && accountMatches && idMatches &&
                    dx * dx + dy * dy < 36.0f &&
                    !ShelfSystem::overviewOpen() &&
                    g_shortcutPromptPhase == ShortcutPromptPhase::Hidden) {
                    ShelfSystem::vkSelectedTrack() = resolvedIndex;
                    ShelfSystem::requestVkPlayback(resolvedIndex, VkPlayReason::UserClick);
                    lastActiveTime = now;
                }
                vkClickPending = false;
            } else if (vkClickPending && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                vkClickPending = false;
            }
        }

        if (!vkShelfActive && removalPhase == RemovalPhase::Idle && !io.WantCaptureMouse && !g_edgeArrowHovered &&
            !g_edgeArrowClicked && !g_sliderHovered && !g_sliderDragging &&
            !g_roulette.active && !g_lyricsInspectMode &&
            g_inspectProgress < 0.01f && hoverIndex >= 0 &&
            !ShelfSystem::overviewOpen() &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            removalPhase = RemovalPhase::Pressed;
            pressPosition = ImVec2(static_cast<float>(mouseX), static_cast<float>(mouseY));
            pressedTrack = hoverIndex;
        }

        bool zoneArmed = removalFromDrag && removalPhase == RemovalPhase::Removing;
        const bool shelfInterrupted = glfwGetWindowAttrib(window, GLFW_FOCUSED) == GLFW_FALSE ||
                                      g_lyricsInspectMode || g_roulette.active || vkShelfActive;
        if (!vkShelfActive && removalPhase == RemovalPhase::Pressed) {
            const float dx = static_cast<float>(mouseX) - pressPosition.x;
            const float dy = static_cast<float>(mouseY) - pressPosition.y;
            if (shelfInterrupted || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                removalPhase = RemovalPhase::Idle;
            } else if (dx <= -6.0f && -dx >= std::abs(dy) * 0.65f && captureRemovalPose(pressedTrack)) {
                grabOffsetX = renderer.removalCenter(removal, 0.0f).x - pressPosition.x;
                removalFromDrag = true;
                removalPhase = RemovalPhase::Dragging;
            } else if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                removalPhase = RemovalPhase::Idle;
                if (!io.WantCaptureMouse && hoverIndex == pressedTrack && dx * dx + dy * dy < 36.0f) {
                    ShelfSystem::setQueueSource(PlaybackQueueSource::Local);
                    if (playbackNavigationIndex() == pressedTrack) {
                        togglePlayback(audio, pressedTrack);
                        focusTrackOnShelf(pressedTrack, g_visibleIndices);
                    } else if (requestTrackPlayback(pressedTrack, audio)) {
                        focusTrackOnShelf(pressedTrack, g_visibleIndices);
                    }
                    lastActiveTime = now;
                }
            } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                removalPhase = RemovalPhase::Idle;
            }
        }

        if (!vkShelfActive && removalPhase == RemovalPhase::Dragging) {
            const float x = static_cast<float>(mouseX);
            removal.distance = renderer.removalDistance(removal, x + grabOffsetX);
            zoneArmed = removal.distance > 0.0f && insideZone(x, static_cast<float>(mouseY));
            if (shelfInterrupted || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                zoneArmed = false;
                finishRemoval(false);
            } else if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                finishRemoval(zoneArmed);
            } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                finishRemoval(false);
            }
        }

        if (!vkShelfActive && (removalPhase == RemovalPhase::Returning || removalPhase == RemovalPhase::Removing)) {
            const bool removing = removalPhase == RemovalPhase::Removing;
            const float progress = std::clamp(static_cast<float>(now - releaseTime) /
                                              (removing ? 0.42f : 0.24f), 0.0f, 1.0f);
            const float ease = Animation::smootherStep(progress);
            removal.distance = std::lerp(releaseDistance, removing ? std::max(exitDistance, releaseDistance) : 0.0f, ease);
            if (removing) {
                removal.opacity = 1.0f - glm::smoothstep(0.37f, 0.95f, progress);
                removal.gap = glm::smoothstep(0.15f, 1.0f, progress);
            }
            if (progress >= 1.0f) {
                if (removing) {
                    removeFromCollection(removal.track);
                } else {
                    const int track = removal.track;
                    const float lift = track == g_activePlayingTrack
                        ? (1.0f - std::cos(static_cast<float>(now) * 6.4f)) * 0.011f : 0.0f;
                    g_hoverWeights[track] = std::clamp((removal.lift - lift) / 0.22f, 0.0f, 1.0f);
                    if (std::find(g_activeHover.begin(), g_activeHover.end(), track) == g_activeHover.end())
                        g_activeHover.push_back(track);
                }
                removal = {};
                removalPhase = RemovalPhase::Idle;
                cachedPickIndex = -1;
                hoverIndex = -1;
            }
        }

        if (removalPhase != RemovalPhase::Idle || removalZoneAlpha > 0.0f) lastActiveTime = now;
        const bool showRemovalZone = removalFromDrag &&
            (removalPhase == RemovalPhase::Dragging || removalPhase == RemovalPhase::Removing);
        removalZoneAlpha = Animation::advance(removalZoneAlpha, showRemovalZone ? 1.0f : 0.0f, dt / 0.16f);
        removalZoneHeat = Animation::advance(removalZoneHeat, zoneArmed ? 1.0f : 0.0f, dt / 0.12f);
        if (removal.track >= 0) hoverIndex = -1;
        if (removalZoneAlpha > 0.0f) {
            auto* draw = ImGui::GetBackgroundDrawList();
            const float neutral = g_lightTheme ? 0.18f : 0.93f;
            const ImVec4 red = g_lightTheme ? ImVec4(0.82f, 0.18f, 0.22f, 1.0f) : ImVec4(0.98f, 0.36f, 0.38f, 1.0f);
            const auto ink = [&](float baseAlpha, float hotAlpha) {
                return ImGui::GetColorU32(ImLerp(ImVec4(neutral, neutral, neutral, baseAlpha * removalZoneAlpha),
                    ImVec4(red.x, red.y, red.z, hotAlpha * removalZoneAlpha), removalZoneHeat));
            };
            const float radius = std::min({10.0f, (zoneMax.x - zoneMin.x) * 0.5f, (zoneMax.y - zoneMin.y) * 0.5f});
            if (radius > 0) {
                draw->AddRectFilled(zoneMin, zoneMax, ImColor(red.x, red.y, red.z,
                                    0.075f * removalZoneAlpha * removalZoneHeat), radius);
                const ImU32 border = ink(0.32f, 0.75f);
                const float thickness = std::lerp(1.0f, 1.45f, removalZoneHeat);
                const ImVec2 corners[] = {
                    {zoneMax.x - radius, zoneMin.y + radius}, {zoneMax.x - radius, zoneMax.y - radius},
                    {zoneMin.x + radius, zoneMax.y - radius}, {zoneMin.x + radius, zoneMin.y + radius}
                };
                const auto point = [&](int corner, float segment) {
                    const float angle = (static_cast<float>(corner) - 1.0f + segment) * IM_PI * 0.5f;
                    return ImVec2(corners[corner].x + std::cos(angle) * radius,
                                  corners[corner].y + std::sin(angle) * radius);
                };
                constexpr float dash = 6.0f;
                constexpr float gap = 5.0f;
                float phase = 0.0f;
                ImVec2 previous = point(0, 0.0f);
                for (int corner = 0; corner <= 4; ++corner) {
                    for (int step = 0; step <= (corner == 4 ? 0 : 6); ++step) {
                        const ImVec2 next = point(corner % 4, step / 6.0f);
                        const ImVec2 delta(next.x - previous.x, next.y - previous.y);
                        const float length = std::hypot(delta.x, delta.y);
                        for (float offset = 0; offset < length;) {
                            const bool visible = phase < dash;
                            const float end = visible ? dash : dash + gap;
                            const float advance = std::min(length - offset, end - phase);
                            if (visible && advance > 0)
                                draw->AddLine(ImLerp(previous, next, offset / length),
                                              ImLerp(previous, next, (offset + advance) / length), border, thickness);
                            offset += advance;
                            phase += advance;
                            if (end - phase < 0.0001f) phase = visible ? dash : 0.0f;
                            if (length - offset < 0.0001f) break;
                        }
                        previous = next;
                    }
                }
            }
            const ImVec2 icon((zoneMin.x + zoneMax.x) * 0.5f, (zoneMin.y + zoneMax.y) * 0.5f);
            const auto color = ink(0.66f, 0.95f);
            draw->PathLineTo(ImVec2(icon.x - 8.0f, icon.y - 4.0f));
            draw->PathLineTo(ImVec2(icon.x - 6.5f, icon.y + 9.0f));
            draw->PathLineTo(ImVec2(icon.x + 6.5f, icon.y + 9.0f));
            draw->PathLineTo(ImVec2(icon.x + 8.0f, icon.y - 4.0f));
            draw->PathStroke(color, 0, 1.6f);
            draw->AddLine(ImVec2(icon.x - 10.0f, icon.y - 5.5f), ImVec2(icon.x + 10.0f, icon.y - 5.5f), color, 1.6f);
            draw->AddRect(ImVec2(icon.x - 3.2f, icon.y - 9.0f), ImVec2(icon.x + 3.2f, icon.y - 5.5f),
                          color, 1.5f, ImDrawFlags_RoundCornersTop, 1.5f);
            for (float x : {-2.6f, 2.6f}) {
                draw->AddLine(ImVec2(icon.x + x, icon.y - 1.3f), ImVec2(icon.x + x, icon.y + 5.7f), color, 1.2f);
            }
        }

        // Hover-анимация: в списке только реально анимируемые треки.
        // Раньше наведённый трек с весом 1.0 навсегда оставался в списке,
        // из-за чего 3D-сцена перерисовывалась каждый кадр при курсоре над полкой.
        if (hoverIndex != activeLastHover) {
            if (activeLastHover >= 0 &&
                activeLastHover < static_cast<int>(activeHoverWeights.size()) &&
                activeLastHover != hoverIndex &&
                activeHoverWeights[activeLastHover] > 0.0f &&
                std::find(activeHoverList.begin(), activeHoverList.end(), activeLastHover) == activeHoverList.end()) {
                activeHoverList.push_back(activeLastHover);
            }
            activeLastHover = hoverIndex;
        }
        if (hoverIndex >= 0 && hoverIndex < static_cast<int>(activeHoverWeights.size()) &&
            activeHoverWeights[hoverIndex] < 1.0f &&
            std::find(activeHoverList.begin(), activeHoverList.end(), hoverIndex) == activeHoverList.end()) {
            activeHoverList.push_back(hoverIndex);
        }

        const float shelfHoverWeight = activeHoverList.empty() ? 0.0f
            : Animation::followWeight(g_roulette.active ? 18.0f : 14.0f, dt);
        for (size_t k = 0; k < activeHoverList.size(); ) {
            const int idx = activeHoverList[k];
            if (idx < 0 || idx >= static_cast<int>(activeHoverWeights.size())) {
                activeHoverList[k] = activeHoverList.back();
                activeHoverList.pop_back();
                continue;
            }

            float& w = activeHoverWeights[idx];
            const float targetW = (idx == hoverIndex) ? 1.0f : 0.0f;
            w = Animation::follow(w, targetW, shelfHoverWeight);
            if (w != targetW) {
                lastActiveTime = now;
                ++k;
            } else {
                activeHoverList[k] = activeHoverList.back();
                activeHoverList.pop_back();
            }
        }

        if (g_selectedTrack != -1) {
            if (discFlightProgress < 1.0f) {
                discFlightProgress = std::min(1.0f, discFlightProgress + dt * 1.95f);
                lastActiveTime = now;
            }
        } else {
            discFlightProgress = 0.0f;
        }

        updateCrossfadePreload(audio, now, lastActiveTime);
        checkTrackEndAndAdvance(audio, now, lastActiveTime, &discFlightProgress);
        updateVkAutoPrefetch(audio, now);

        int accentSourceIdx = g_roulette.active ? g_roulette.currentTrack : g_activePlayingTrack;
        const bool accentSourceValid = accentSourceIdx >= 0 && accentSourceIdx < static_cast<int>(g_playlist.size());
        glm::vec3 targetAccent = accentSourceValid
            ? g_playlist[accentSourceIdx].accentColor
            : glm::vec3(0.52f, 0.53f, 0.55f);
        const std::wstring* accentTrackKey = accentSourceValid ? &g_playlist[accentSourceIdx].widePath : nullptr;
        currentThemeAccent = renderer.getCurrentAccent();
        if (g_winterThemeEnabled || WinterEffects::instance().isVisible()) {
            WinterEffects::instance().update(now, dt, lastFrameRate == FrameRate::Paused,
                                             g_winterThemeEnabled, themeEase,
                                             currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b);
        }
        const bool winterPopupOpen = ImGui::GetCurrentContext() &&
            ImGui::GetCurrentContext()->OpenPopupStack.Size > 0;
        const bool winterOverlayMode = g_showSettingsWindow || g_settingsAnimProgress > 0.001f ||
            g_showTrackEditor || g_editorAnim > 0.001f || g_lyricsInspectMode ||
            g_showHotkeysDialog || g_shortcutPromptPhase != ShortcutPromptPhase::Hidden ||
            g_contextMenuTrack >= 0 || g_vkContextMenuTrack >= 0 ||
            fileDialog != FileDialog::None || winterPopupOpen;
        WinterEffects::instance().setOverlayMode(winterOverlayMode);

        float targetHud = (!g_playlist.empty()) ? 1.0f : 0.0f;
        if (hudAlpha != targetHud) {
            hudAlpha = Animation::follow(hudAlpha, targetHud, Animation::followWeight(14.0f, dt));
            lastActiveTime = now;
        }

        // ------------------ АДАПТИВНАЯ ЧАСТОТА КАДРОВ ------------------
        const bool isActivelyAnimating = (now - lastActiveTime < 0.75) ||
                                         (now - g_lastScrollTime < 0.75) ||
                                         renderer.isAccentTransitioning() ||
                                         isScrolling ||
                                         g_roulette.active ||
                                         g_settingsAnimProgress != targetSettings ||
                                         overviewPose.animating ||
                                         shortcutPromptAnimating ||
                                         (g_showTrackEditor && g_editorAnim != (g_editorClosing ? 0.0f : 1.0f)) ||
                                         (discFlightProgress < 1.0f && g_selectedTrack != -1);

        // ------------------ ЗАМЕР GPU И СБОР ТЕЛЕМЕТРИИ ------------------
        const bool telemetryProfilerActive = g_showDebugOverlay || AppTelemetry::instance().enabled();
        RenderProfiler* renderProfiler = telemetryProfilerActive ? &g_renderProfiler : nullptr;
        if (renderProfiler) {
            const AAMode currentAA = renderer.getAAMode();
            if (!wasMeasuring || w != profilerLastWidth || h != profilerLastHeight ||
                currentAA != profilerLastAA) {
                g_renderProfiler.resetMeasurements();
                profilerLastWidth = w;
                profilerLastHeight = h;
                profilerLastAA = currentAA;
            }
            renderProfiler->beginFrame();
        }
        g_activeRenderProfiler = renderProfiler;
        int rouletteHi = g_roulette.active ? g_roulette.currentTrack : -1;
        bool localTexturesPending = false;
        bool vkTexturesPending = false;
        if (overviewActive) {
            const float overviewUiScale = std::clamp(std::min(static_cast<float>(w) / 1380.0f,
                                                                static_cast<float>(h) / 800.0f), 1.0f, 1.12f);
            const float edgeMargin = 24.0f * overviewUiScale;
            if (overviewLocalRow.visibleIndices) {
                overviewLocalRow.shelfScroll = renderer.overviewVisualScroll(
                    g_shelfScroll, static_cast<int>(overviewLocalRow.visibleIndices->size()),
                    overviewLocalRow.rowY, overviewLocalRow.pushZ, overviewPose.v,
                    edgeMargin, edgeMargin);
            }
            if (overviewVkRow.visibleIndices) {
                overviewVkRow.shelfScroll = renderer.overviewVisualScroll(
                    ShelfSystem::vkShelfScroll(), static_cast<int>(overviewVkRow.visibleIndices->size()),
                    overviewVkRow.rowY, overviewVkRow.pushZ, overviewPose.v,
                    edgeMargin, edgeMargin);
            }
        }

        if (overviewActive) {
            const float overviewViewScale = renderer.getViewScale();
            localTexturesPending = ensureVisibleTextures(w, h, g_activePlayingTrack, g_selectedTrack, rouletteHi,
                                                         overviewViewScale, 1.5f, overviewLocalRow.shelfScroll);
            ShelfSystem::updateVkShelf(now, dt, shelfScrollVelocity, w, h, &vkTexturesPending,
                                       overviewViewScale, 1.5f, overviewVkRow.shelfScroll);
        } else if (vkShelfActive) {
            ShelfSystem::updateVkShelf(now, dt, shelfScrollVelocity, w, h, &vkTexturesPending,
                                       renderer.getViewScale(), 0.0f);
            const bool dockPending = ensureDockActiveTexture(g_activePlayingTrack);
            const bool editorPending = ensureEditorCoverTexture();
            localTexturesPending = dockPending || editorPending;
        } else {
            localTexturesPending = ensureVisibleTextures(w, h, g_activePlayingTrack, g_selectedTrack,
                                                         rouletteHi, renderer.getViewScale(), 0.0f);
        }
        const bool visibleTexturesPending = localTexturesPending || vkTexturesPending;
        const float dockY = dockRestY + (1.0f - hudAlpha) * 45.0f * dockScale;
        const glm::vec2 dockCoverCenter(dockX + dockCoverInset + dockCoverSize * 0.5f, dockY + dockH * 0.5f);
        const auto renderShelf = [&] {
            if (overviewActive) {
                renderer.renderShelf(g_playlist, g_coverTextures, g_visibleIndices, g_hoverWeights,
                                     overviewLocalRow.shelfScroll,
                                     -1, -1, -1, 0.0f, 0.0f, 0.0f,
                                     static_cast<float>(now), targetAccent, Renderer::ShelfRemoval{},
                                     dockCoverCenter, dockCoverSize, renderProfiler,
                                     nullptr, nullptr, nullptr, nullptr, &overviewVkRow, accentTrackKey);
            } else if (vkShelfActive) {
                renderer.renderShelf(ShelfSystem::vkPlaylist(), ShelfSystem::vkCoverCache(),
                                     activeVisible, activeHoverWeights, activeScroll,
                                     activeSelected, ShelfSystem::activePlayingIndex(), -1,
                                     discFlightProgress, g_inspectProgress, g_inspectFrontFlip,
                                     static_cast<float>(now), targetAccent, removal, dockCoverCenter, dockCoverSize,
                                     renderProfiler, &ShelfSystem::vkStatusKinds(), &ShelfSystem::vkStatusProgress(),
                                     &ShelfSystem::vkStatusPrevKinds(), &ShelfSystem::vkStatusBlend(),
                                     nullptr, accentTrackKey);
            } else {
                renderer.renderShelf(g_playlist, g_coverTextures, activeVisible, activeHoverWeights, activeScroll,
                                     activeSelected, g_activePlayingTrack, rouletteHi,
                                     discFlightProgress, g_inspectProgress, g_inspectFrontFlip,
                                     static_cast<float>(now), targetAccent, removal, dockCoverCenter, dockCoverSize, renderProfiler,
                                     nullptr, nullptr, nullptr, nullptr, nullptr, accentTrackKey);
            }
        };
        // A modal editor keeps the settled backdrop while its controls are rendered live.
        const bool editorStable = !overviewActive && !overviewPose.animating &&
                                  removalPhase == RemovalPhase::Idle &&
                                  g_showTrackEditor && !g_editorClosing && g_editorAnim >= 1.0f && !themeMoving &&
                                  !libraryChanged && !visibleTracksChanged && !visibleTexturesPending &&
                                  !renderer.isAccentTransitioning() && !isScrolling;
        const bool settingsStable = !overviewActive && !overviewPose.animating &&
                                    removalPhase == RemovalPhase::Idle &&
                                    g_showSettingsWindow && g_settingsAnimProgress >= 1.0f &&
                                    g_shortcutPromptPhase == ShortcutPromptPhase::Hidden &&
                                    !g_showTrackEditor && !g_showDebugOverlay &&
                                    !renderer.hasVisiblePlayingCase() && !themeMoving && !libraryChanged &&
                                    !visibleTracksChanged && !visibleTexturesPending &&
                                    !renderer.isAccentTransitioning() && !isScrolling;
        const bool stableBackdrop = editorStable || settingsStable;
        const uint64_t activeCoverRevision = vkShelfActive
            ? ShelfSystem::vkCoverCache().revision() : g_coverTextures.revision();
        const uint64_t activeBadgeRevision = vkShelfActive
            ? ShelfSystem::vkBadgeRevision() : g_badgeRevision;
        const bool reuseBackdrop = stableBackdrop && g_screenBlur.reusable &&
                                   !WinterEffects::instance().isFading() &&
                                   g_screenBlur.w == w && g_screenBlur.h == h &&
                                   g_screenBlur.activeTrack == g_activePlayingTrack &&
                                   g_screenBlur.playing == audio.isPlaying() &&
                                   g_screenBlur.antialiasing == renderer.getAAMode() &&
                                   g_screenBlur.reflections == renderer.isReflectionsEnabled() &&
                                   g_screenBlur.coverRevision == activeCoverRevision &&
                                   g_screenBlur.badgeRevision == activeBadgeRevision;
        if (renderProfiler) renderProfiler->cachedBackdrop(reuseBackdrop);
        if (!reuseBackdrop) renderShelf();

        // Синхронизация состояния воспроизведения с SMTC и кнопками миниатюры панели задач
        syncSmtcPlaybackState(audio);

        // Переключение дебаг-монитора по горячей клавише F3 (доступно в любой момент)
        if (ImGui::IsKeyPressed(ImGuiKey_F1, false)) {
            g_showHotkeysDialog = !g_showHotkeysDialog;
            lastActiveTime = now;
        }

        if (ImGui::IsKeyPressed(ImGuiKey_F3, false)) {
            g_showDebugOverlay = !g_showDebugOverlay;
            saveSettingsToDisk(audio);
        }

        int displayTrackIdx = (g_activePlayingTrack >= 0 && g_activePlayingTrack < static_cast<int>(g_playlist.size()))
            ? g_activePlayingTrack
            : 0;

        static bool settingsAAExpanded = false;
        if (g_showSettingsWindow && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            if (!settingsAAExpanded)
                g_showSettingsWindow = false;
            lastActiveTime = now;
        }
        if (ShelfSystem::overviewOpen() && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ShelfSystem::setOverviewOpen(false);
            lastActiveTime = now;
        }
        if (!g_showSettingsWindow && g_settingsAnimProgress == 0.0f && !io.WantTextInput &&
            g_shortcutPromptPhase == ShortcutPromptPhase::Hidden && !ShelfSystem::overviewOpen()) {
            bool ctrl = io.KeyCtrl;
            bool shift = io.KeyShift;

            // Воспроизведение / Пауза: Space
            if (ImGui::IsKeyPressed(ImGuiKey_Space)) {
                const auto* navList = getNavigationList();
                togglePlayback(audio, (navList && !navList->empty()) ? navList->front() : -1);
                lastActiveTime = now;
            }

            // Следующий трек: Ctrl + Right, N, Period (>)
            if ((ctrl && ImGui::IsKeyPressed(ImGuiKey_RightArrow)) ||
                ImGui::IsKeyPressed(ImGuiKey_N) ||
                (!ctrl && ImGui::IsKeyPressed(ImGuiKey_Period))) {
                navigateNextTrack(audio);
                lastActiveTime = now;
            }

            // Предыдущий трек: Ctrl + Left, P, Comma (<)
            if ((ctrl && ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) ||
                ImGui::IsKeyPressed(ImGuiKey_P) ||
                (!ctrl && ImGui::IsKeyPressed(ImGuiKey_Comma))) {
                navigatePrevTrack(audio);
                lastActiveTime = now;
            }

            // Перемотка на ±5 сек (с Shift: ±15 сек)
            if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
                audio.seekBySeconds(shift ? -15.0f : -5.0f);
                lastActiveTime = now;
            }
            if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
                audio.seekBySeconds(shift ? 15.0f : 5.0f);
                lastActiveTime = now;
            }

            // Громкость: Up / Down
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
                audio.setVolume(audio.getVolume() + 0.05f);
                lastActiveTime = now;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
                audio.setVolume(audio.getVolume() - 0.05f);
                lastActiveTime = now;
            }

            // Заглушить звук (Mute): M
            if (ImGui::IsKeyPressed(ImGuiKey_M)) {
                audio.toggleMute();
                lastActiveTime = now;
            }

            // Случайный порядок (Shuffle): S
            if (ImGui::IsKeyPressed(ImGuiKey_S)) {
                g_isShuffle = !g_isShuffle;
                syncPlaybackNavigationState();
                saveSettingsToDisk(audio);
                lastActiveTime = now;
            }

            // Режим повтора (Repeat/Loop): Ctrl+R или T
            if ((ctrl && ImGui::IsKeyPressed(ImGuiKey_R)) || ImGui::IsKeyPressed(ImGuiKey_T)) {
                LoopMode lm = audio.getLoopMode();
                if (lm == LoopMode::All) audio.setLoopMode(LoopMode::Track);
                else if (lm == LoopMode::Track) audio.setLoopMode(LoopMode::None);
                else audio.setLoopMode(LoopMode::All);
                syncPlaybackNavigationState();
                saveSettingsToDisk(audio);
                lastActiveTime = now;
            }

            // Текст песни / Оборот бокса: L
            if (ImGui::IsKeyPressed(ImGuiKey_L) && !g_playlist.empty()) {
                g_lyricsInspectMode = !g_lyricsInspectMode;
                g_annotationActiveLine = -1;
                g_inspectShowFront = false;
                if (g_lyricsInspectMode) {
                    triggerAutoLyricsForTrack(displayTrackIdx, audio);
                }
                lastActiveTime = now;
            }

            // Рулетка случайного выбора: R (без Ctrl)
            if (!ctrl && !vkShelfActive && ImGui::IsKeyPressed(ImGuiKey_R) && !g_visibleIndices.empty()) {
                ShelfSystem::setQueueSource(PlaybackQueueSource::Local);
                startRandomRoulette(g_visibleIndices, audio);
                lastActiveTime = now;
            }

            // Добавить файлы (Ctrl+O) / папку (Ctrl+Shift+O)
            if (ctrl && ImGui::IsKeyPressed(ImGuiKey_O)) {
                fileDialog = shift ? FileDialog::Folder : FileDialog::Tracks;
                lastActiveTime = now;
            }

            // Быстрый поиск: Ctrl+F или Slash (/)
            if ((ctrl && ImGui::IsKeyPressed(ImGuiKey_F)) || ImGui::IsKeyPressed(ImGuiKey_Slash)) {
                g_focusSearchInput = true;
                lastActiveTime = now;
            }

            // Закрыть / сброс: Escape
            if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                if (ShelfSystem::overviewOpen()) {
                    ShelfSystem::setOverviewOpen(false);
                } else if (g_lyricsInspectMode && g_annotationActiveLine >= 0) {
                    g_annotationActiveLine = -1;
                } else if (g_lyricsInspectMode) {
                    g_lyricsInspectMode = false;
                } else if (g_searchQuery[0] != '\0') {
                    g_searchQuery[0] = '\0';
                    if (ShelfSystem::vkActive()) {
                        ShelfSystem::rebuildVkVisible("");
                    } else {
                        g_searchDirty = true;
                    }
                    resetYandexSearch();
                }
                lastActiveTime = now;
            }
        }

        // ================== 1. ЗАДНЯЯ СТОРОНА 3D-БОКСА: АВТОПОИСК ТЕКСТА И РЕЖИМ КАРАОКЕ ==================
        drawLyricsInspectUI(LyricsUIContext{displayTrackIdx, currentThemeAccent, renderer, audio, now, lastActiveTime, dt, w, h, targetInspect, targetFrontFlip, io});

        if (vkShelfActive) {
            drawVkHoverTooltip(w, h, now, themeEase, hoverIndex, renderer);
        } else {
            drawUnderBoxHoverPopup(UnderBoxHoverContext{w, h, themeEase, now, g_shelfScroll, hoverIndex, renderer});
        }

        const float topBarY = 16.0f * mainUiScale;
        const float topBarH = 46.0f * mainUiScale;
        const float itemH = 30.0f * mainUiScale;
        const float itemY = (topBarH - itemH) * 0.5f;
        const float leftCtrlW = 50.0f * mainUiScale;
        const float setPillX = 18.0f * mainUiScale + leftCtrlW + 6.0f * mainUiScale;
        const float setPillY = topBarY;
        drawTopLeftPills(TopPillsContext{w, h, themeEase, topBarY, topBarH, leftCtrlW, setPillX, setPillY, now, lastActiveTime, renderer, audio});



        const bool settingsOverScene = g_showSettingsWindow || g_settingsAnimProgress > 0.0f;
        bool yandexSearchPending = false;
        drawSearchUI(SearchUIContext{w, h, io, now, lastActiveTime, themeEase, topBarY, topBarH, itemH, itemY, renderer, audio, fileDialog, yandexSearchPending, overviewPose.searchAlpha});
        if (!settingsOverScene)
            drawWindowControls(WindowControlsContext{hwnd, w, h, topBarY, topBarH, themeEase, false, renderer});

        if (pointerHovered && !io.WantCaptureMouse && mouseY >= 0.0 && mouseY < 72.0) {
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                PostMessageW(hwnd, WM_SYSCOMMAND, IsZoomed(hwnd) ? SC_RESTORE : SC_MAXIMIZE, 0);
            } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                ReleaseCapture();
                SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            }
        }

        if (!vkShelfActive && !overviewActive) drawEmptyHint(w, h);
        drawVkEmptyHint(w, h, themeEase);

        const float dockVisualAlpha = hudAlpha * (1.0f - 0.38f * std::clamp(overviewPose.dockDim, 0.0f, 1.0f));
        drawPlayerDock(DockUIContext{w, h, displayTrackIdx, dockX, dockY, dockW, dockH, dockCoverSize, dockCoverInset, dockVisualAlpha, discFlightProgress, themeEase, now, lastActiveTime, renderer, audio, io});
        const bool dockVisible = hudAlpha > 0.01f && !g_playlist.empty();
        const bool miniLyricsSuppressed = settingsOverScene || g_showTrackEditor || g_showHotkeysDialog ||
            g_shortcutPromptPhase != ShortcutPromptPhase::Hidden ||
            overviewActive || overviewPose.dockDim > 0.01f ||
            fileDialog != FileDialog::None || !g_pendingPlayback.path.empty() || g_lyricsInspectMode ||
            g_inspectProgress > 0.01f ||
            ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        const int lastShelfTrackIdx = activeVisible.empty() ? -1 : activeVisible.back();
        const float lastShelfHover = (lastShelfTrackIdx >= 0 && lastShelfTrackIdx < static_cast<int>(activeHoverWeights.size()))
            ? activeHoverWeights[lastShelfTrackIdx] : 0.0f;
        miniLyricsAnimating = false;
        drawMiniLyricsUI(MiniLyricsUIContext{g_activePlayingTrack, currentThemeAccent, audio,
            renderer, activeScroll, activeTarget, shelfScrollVelocity,
            static_cast<int>(activeVisible.size()), lastShelfHover,
            now, lastActiveTime, &miniLyricsAnimating, dt, w, h, dockRestY, themeEase, miniLyricsSuppressed,
            g_sliderHovered || g_sliderDragging, io});

        const auto drawEdgeArrow = [&](const EdgeArrowState& st, bool left, float cx, float cy) {
            if (st.visibility <= 0.001f) return;
            ImDrawList* dl = ImGui::GetBackgroundDrawList();
            const float vis = Animation::smoothStep(std::clamp(st.visibility, 0.0f, 1.0f));
            const float slide = (1.0f - vis) * (left ? -6.0f : 6.0f) * edgeUiScale;
            const float bounce = std::sin(st.clickBounce * 3.14159265f);
            const float scaleFactor = (0.84f + 0.16f * vis) *
                (1.0f + st.hover * 0.08f - st.press * 0.10f + bounce * 0.10f);
            const float radius = edgeRadius * scaleFactor;
            const ImVec2 center(
                std::round(std::clamp(cx + slide, edgeVisualMax, static_cast<float>(w) - edgeVisualMax)),
                std::round(cy));
            const ImVec4 accent(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1.0f);

            dl->AddCircleFilled(center, radius + 3.0f * edgeUiScale,
                ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.16f * vis)), 48);
            dl->AddCircleFilled(center, radius + 7.0f * edgeUiScale,
                ImGui::GetColorU32(ImVec4(accent.x, accent.y, accent.z, 0.16f * st.hover * vis)), 48);

            ImVec4 surface = CalmGlassSurface(themeEase, (0.72f + 0.16f * st.hover) * vis, false);
            surface.x = surface.x * 0.90f + accent.x * 0.10f;
            surface.y = surface.y * 0.90f + accent.y * 0.10f;
            surface.z = surface.z * 0.90f + accent.z * 0.10f;
            dl->AddCircleFilled(center, radius, ImGui::GetColorU32(surface), 48);

            const ImVec4 border = CalmGlassBorder(themeEase, (0.68f + 0.24f * st.hover) * vis);
            dl->AddCircle(center, radius, ImGui::GetColorU32(border), 48, 1.25f * edgeUiScale);
            dl->AddCircle(center, radius - 1.8f * edgeUiScale,
                ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, (0.08f + 0.06f * st.hover) * vis)),
                48, 1.0f * edgeUiScale);

            const ImVec4 ink = ImLerp(ImVec4(0.93f, 0.95f, 0.98f, 1.0f),
                ImVec4(0.14f, 0.16f, 0.20f, 1.0f), themeEase);
            const ImU32 inkColor = ImGui::GetColorU32(
                ImVec4(ink.x, ink.y, ink.z, vis * (0.88f + 0.12f * st.hover)));
            const float direction = left ? -1.0f : 1.0f;
            const float shift = direction * (st.hover * 1.6f + bounce * 2.8f) * edgeUiScale;
            const ImVec2 c2(center.x + shift, center.y);
            const float iconSize = radius * 0.44f;
            const float tipX = c2.x + direction * iconSize * 0.58f;
            const float backX = c2.x - direction * iconSize * 0.46f;
            const ImVec2 chevron[3] = {
                ImVec2(backX, c2.y - iconSize * 0.78f),
                ImVec2(tipX, c2.y),
                ImVec2(backX, c2.y + iconSize * 0.78f),
            };
            dl->AddPolyline(chevron, 3, inkColor, ImDrawFlags_None, 2.4f * edgeUiScale);
        };
        drawEdgeArrow(g_edgeArrowLeft, true, edgeLeftX, edgeCenterY);
        drawEdgeArrow(g_edgeArrowRight, false, edgeRightX, edgeCenterY);

        if (g_sliderVisibility > 0.001f && sliderMaxScroll > 0.001f) {
            ImDrawList* dl = ImGui::GetBackgroundDrawList();
            const float vis = Animation::smoothStep(std::clamp(g_sliderVisibility, 0.0f, 1.0f));
            const float hover = std::clamp(g_sliderHoverAnim, 0.0f, 1.0f);
            const float drag = std::clamp(g_sliderDragAnim, 0.0f, 1.0f);
            const float thumbW = sliderThumbBaseW * (1.0f + 0.05f * hover + 0.08f * drag);
            const float thumbH = sliderThumbBaseH * (1.0f + 0.18f * hover + 0.32f * drag);
            const float progress = std::clamp(activeScroll / sliderMaxScroll, 0.0f, 1.0f);
            const float travel = std::max(1.0f, sliderSpanW - thumbW);
            float centerX = sliderLeft + thumbW * 0.5f + progress * travel;
            centerX = std::clamp(centerX, sliderLeft + thumbW * 0.5f,
                sliderLeft + sliderSpanW - thumbW * 0.5f);
            const ImVec2 center(std::round(centerX), std::round(sliderY));
            const float halfW = thumbW * 0.5f;
            const float halfH = thumbH * 0.5f;
            const float rounding = halfH;
            const ImVec4 accent(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1.0f);

            dl->AddRectFilled(
                ImVec2(center.x - halfW - 1.0f * edgeUiScale, center.y - halfH + 1.0f * edgeUiScale),
                ImVec2(center.x + halfW + 1.0f * edgeUiScale, center.y + halfH + 2.0f * edgeUiScale),
                ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.14f * vis)), rounding + 1.0f * edgeUiScale);
            const float glow = std::min(1.0f, hover + drag);
            dl->AddRectFilled(
                ImVec2(center.x - halfW - (3.0f + 0.8f * glow) * edgeUiScale,
                       center.y - halfH - (3.0f + 0.8f * glow) * edgeUiScale),
                ImVec2(center.x + halfW + (3.0f + 0.8f * glow) * edgeUiScale,
                       center.y + halfH + (3.0f + 0.8f * glow) * edgeUiScale),
                ImGui::GetColorU32(ImVec4(accent.x, accent.y, accent.z, (0.05f + 0.11f * glow) * vis)),
                rounding + (3.0f + 0.8f * glow) * edgeUiScale);
            const ImVec2 thumbMin(center.x - halfW, center.y - halfH);
            const ImVec2 thumbMax(center.x + halfW, center.y + halfH);
            const ImVec4 glassBase = GlassOverlaySurface(themeEase, currentThemeAccent);
            ImVec4 surface = glassBase;
            surface.x = surface.x * 0.76f + accent.x * 0.24f;
            surface.y = surface.y * 0.76f + accent.y * 0.24f;
            surface.z = surface.z * 0.76f + accent.z * 0.24f;
            surface.w = std::min(0.94f, (0.86f + 0.05f * hover + 0.05f * drag) * vis);
            dl->AddRectFilled(thumbMin, thumbMax,
                ImGui::GetColorU32(ImVec4(glassBase.x, glassBase.y, glassBase.z, vis)), rounding);
            dl->AddRectFilled(thumbMin, thumbMax, ImGui::GetColorU32(surface), rounding);
            ImVec4 border = CalmGlassBorder(themeEase, (1.0f + 0.25f * hover) * vis);
            border.x = border.x * 0.55f + accent.x * 0.45f;
            border.y = border.y * 0.55f + accent.y * 0.45f;
            border.z = border.z * 0.55f + accent.z * 0.45f;
            border.w = (0.42f + 0.18f * hover + 0.12f * drag) * vis;
            dl->AddRect(thumbMin, thumbMax, ImGui::GetColorU32(border),
                rounding, 0, 1.15f * edgeUiScale);
            dl->AddRectFilled(
                ImVec2(center.x - halfW + rounding * 0.45f, center.y + halfH - 2.0f * edgeUiScale),
                ImVec2(center.x + halfW - rounding * 0.45f, center.y + halfH - 1.15f * edgeUiScale),
                ImGui::GetColorU32(ImVec4(accent.x, accent.y, accent.z, (0.22f + 0.16f * hover) * vis)),
                0.5f * edgeUiScale);
        }

        if (overviewActive || overviewPose.labelAlpha > 0.001f) {
            drawShelfOverviewOverlay(w, h, now, lastActiveTime, themeEase, currentThemeAccent,
                                     renderer, overviewLocalRow, overviewVkRow, overviewPose, topBarY, topBarH);
        }

        // ------------------ 5. КЛИКИ ПО БОКСАМ И КОНТЕКСТНОЕ МЕНЮ ПО ПКМ ------------------
        if (pointerHovered && !io.WantCaptureMouse && !g_roulette.active && mouseY >= 72.0) {
            if (g_lyricsInspectMode) {
                // Клик мимо центрального бокса в режиме осмотра плавно возвращает бокс на полку
                if (g_inspectProgress > 0.0f && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && mouseY < h - 110.0) {
                    glm::vec4 br = renderer.getInspectBoxScreenRect();
                    if (mouseX < br.x - 20.0 || mouseX > br.z + 20.0 || mouseY < br.y - 50.0 || mouseY > br.w + 20.0) {
                        g_lyricsInspectMode = false;
                        lastActiveTime = now;
                    }
                }
            } else if (removalPhase == RemovalPhase::Idle && !g_edgeArrowHovered &&
                       !g_edgeArrowClicked && !g_sliderHovered && !g_sliderDragging &&
                       !ShelfSystem::overviewOpen() &&
                       ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
                       glm::length(glm::vec2(io.MouseDelta.x, io.MouseDelta.y)) < 2.0f) {
                if (vkShelfActive) {
                    if (hoverIndex >= 0 && hoverIndex < static_cast<int>(ShelfSystem::vkTracks().size())) {
                        g_vkContextMenuTrack = hoverIndex;
                        g_vkContextMenuId = ShelfSystem::vkTracks()[hoverIndex].id;
                        g_vkContextMenuAccountId = ShelfSystem::vkAccountId() > 0
                            ? ShelfSystem::vkAccountId()
                            : YandexMusicManager::instance().getVkAccountId();
                        ImGui::SetNextWindowPos(io.MousePos, ImGuiCond_Appearing);
                        ImGui::OpenPopup("VkTrackContextMenu");
                        lastActiveTime = now;
                    } else if (!(dockVisible && mouseX >= dockX && mouseX <= dockX + dockW &&
                                 mouseY >= dockY && mouseY <= dockY + dockH)) {
                        const VkShelfMenuState st = buildVkShelfMenuState(now);
                        constexpr float edgeGap = 8.0f;
                        const float lineHeight = ImGui::GetTextLineHeight();
                        const float rowHeight = lineHeight + 2.0f * kContextRowPadY + kContextRowGap;
                        int itemCount = 0;
                        if (st.wantSync) ++itemCount;
                        if (st.wantFull) ++itemCount;
                        if (st.wantStop) ++itemCount;
                        if (st.wantRetry) ++itemCount;
                        if (st.wantLoad) ++itemCount;
                        if (st.wantSettings) ++itemCount;
                        const std::string headline = truncateUtf8(st.headline, 64);
                        const std::string detail = truncateUtf8(st.detail, 72);
                        float menuContentWidth = ImGui::CalcTextSize("Музыка VK").x;
                        if (!headline.empty()) menuContentWidth = std::max(menuContentWidth, ImGui::CalcTextSize(headline.c_str()).x);
                        if (!detail.empty()) menuContentWidth = std::max(menuContentWidth, ImGui::CalcTextSize(detail.c_str()).x);
                        menuContentWidth = std::max(menuContentWidth,
                            ImGui::CalcTextSize("Синхронизировать библиотеку").x);
                        const float menuWidth = std::clamp(
                            menuContentWidth + 2.0f * (kContextMenuPadding + kContextRowPadX),
                            220.0f, std::max(220.0f, io.DisplaySize.x - 2.0f * edgeGap));
                        const int headerRows = 1 + (!headline.empty() ? 1 : 0) + (!detail.empty() ? 1 : 0);
                        const float menuHeight = 2.0f * kContextMenuPadding +
                            headerRows * (lineHeight + kContextRowGap) + lineHeight + 2.0f * kContextRowGap + 2.0f +
                            itemCount * rowHeight;
                        const ImVec2 click = io.MousePos;
                        const float maxX = std::max(edgeGap, io.DisplaySize.x - menuWidth - edgeGap);
                        const float menuX = std::clamp(click.x, edgeGap, maxX);
                        const bool aboveDock = dockVisible && menuX < dockX + dockW && menuX + menuWidth > dockX;
                        const float bottom = (aboveDock ? dockY : io.DisplaySize.y) - edgeGap;
                        const float maxY = std::max(edgeGap, bottom - menuHeight);
                        float menuY = std::clamp(click.y, edgeGap, maxY);
                        if (click.y > maxY && click.y - menuHeight >= edgeGap) {
                            menuY = std::min(click.y - menuHeight, maxY);
                        }
                        ImGui::SetNextWindowPos(ImVec2(menuX, menuY), ImGuiCond_Appearing);
                        ImGui::OpenPopup("VkShelfContextMenu");
                        lastActiveTime = now;
                    }
                    g_contextMenuTrack = -1;
                } else {
                g_contextMenuTrack = hoverIndex;
                constexpr float edgeGap = 8.0f;
                const bool onTrack = hoverIndex >= 0;
                const float rows = onTrack ? 7.0f : 3.0f;
                const float lineHeight = ImGui::GetTextLineHeight();
                const float menuHeight = 2.0f * kContextMenuPadding +
                    rows * (lineHeight + 2.0f * kContextRowPadY + kContextRowGap) +
                    (onTrack ? lineHeight + 2.0f * kContextRowGap + 2.0f : 0.0f);
                float menuContentWidth = ImGui::CalcTextSize(onTrack ? "Редактор трека"
                                                                    : "Сортировать по исполнителю").x;
                if (onTrack && hoverIndex < static_cast<int>(g_playlist.size())) {
                    const std::string title = truncateUtf8(g_playlist[hoverIndex].title, 26);
                    menuContentWidth = std::max(menuContentWidth, ImGui::CalcTextSize(title.c_str()).x);
                }
                const float menuWidth = menuContentWidth + 2.0f * (kContextMenuPadding + kContextRowPadX);
                const ImVec2 click = io.MousePos;
                const float maxX = std::max(edgeGap, io.DisplaySize.x - menuWidth - edgeGap);
                const float menuX = std::clamp(click.x, edgeGap, maxX);
                const bool aboveDock = dockVisible && menuX < dockX + dockW && menuX + menuWidth > dockX;
                const float bottom = (aboveDock ? dockY : io.DisplaySize.y) - edgeGap;
                const float maxY = std::max(edgeGap, bottom - menuHeight);
                float menuY = std::clamp(click.y, edgeGap, maxY);
                if (click.y > maxY && click.y - menuHeight >= edgeGap) {
                    menuY = std::min(click.y - menuHeight, maxY);
                }
                ImGui::SetNextWindowPos(ImVec2(menuX, menuY), ImGuiCond_Appearing);
                ImGui::OpenPopup("TrackContextMenu");
                lastActiveTime = now;
                }
            }
        }

        glm::vec3 menuAccent = (g_contextMenuTrack >= 0 && g_contextMenuTrack < static_cast<int>(g_playlist.size()))
            ? g_playlist[g_contextMenuTrack].accentColor
            : currentThemeAccent;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kContextMenuPadding, kContextMenuPadding));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 16.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, kContextRowGap));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.0f);

        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Border, CalmGlassBorder(themeEase));
        ImGui::PushStyleColor(ImGuiCol_Text, ImLerp(ImVec4(0.96f, 0.98f, 1.0f, 1.0f), ImVec4(0.13f, 0.16f, 0.22f, 1.0f), themeEase));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(menuAccent.r, menuAccent.g, menuAccent.b, 0.30f));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(menuAccent.r, menuAccent.g, menuAccent.b, 0.45f));
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(menuAccent.r, menuAccent.g, menuAccent.b, 0.18f));
        ImGui::PushStyleColor(ImGuiCol_CheckMark, ImVec4(menuAccent.r, menuAccent.g, menuAccent.b, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Separator, CalmGlassBorder(themeEase));
        if (ImGui::BeginPopup("TrackContextMenu")) {
            lastActiveTime = now;
            const ImVec2 menuMin = ImGui::GetWindowPos();
            const ImVec2 menuSize = ImGui::GetWindowSize();
            const ImVec2 menuMax(menuMin.x + menuSize.x, menuMin.y + menuSize.y);
            ImDrawList* menuDraw = ImGui::GetWindowDrawList();
            menuDraw->PushClipRect(ImVec2(menuMin.x - 1.0f, menuMin.y - 1.0f),
                                   ImVec2(menuMax.x + 1.0f, menuMax.y + 1.0f), false);
            DrawFrostedBackdrop(*menuDraw, menuMin, menuMax, 16.0f, 0, themeEase, menuAccent, w, h);
            menuDraw->AddRect(menuMin, menuMax, ImGui::GetColorU32(CalmGlassBorder(themeEase)), 16.0f, 0, 1.0f);
            menuDraw->PopClipRect();
            if (g_contextMenuTrack >= 0 && g_contextMenuTrack < static_cast<int>(g_playlist.size())) {
                const auto& ct = g_playlist[g_contextMenuTrack];
                ImGui::Indent(8.0f);
                ImGui::TextColored(ImVec4(ct.accentColor.r * (1.0f - themeEase * 0.4f), ct.accentColor.g * (1.0f - themeEase * 0.4f), ct.accentColor.b * (1.0f - themeEase * 0.4f), 1.0f), "%s", truncateUtf8(ct.title, 26).c_str());
                ImGui::Unindent(8.0f);
                ImGui::Separator();
                if (RoundedMenuItem("Воспроизвести", menuAccent)) {
                    ShelfSystem::setQueueSource(PlaybackQueueSource::Local);
                    if (requestTrackPlayback(g_contextMenuTrack, audio)) {
                        focusTrackOnShelf(g_contextMenuTrack, g_visibleIndices);
                    }
                }
                if (RoundedMenuItem("Текст песни", menuAccent)) {
                    ShelfSystem::setQueueSource(PlaybackQueueSource::Local);
                    if (g_activePlayingTrack == g_contextMenuTrack) {
                        triggerAutoLyricsForTrack(g_contextMenuTrack, audio);
                    }
                    if (g_activePlayingTrack == g_contextMenuTrack) {
                        g_lyricsInspectMode = true;
                        g_inspectShowFront = false;
                        focusTrackOnShelf(g_contextMenuTrack, g_visibleIndices);
                    } else if (requestTrackPlayback(g_contextMenuTrack, audio)) {
                        g_pendingPlayback.inspect = true;
                        focusTrackOnShelf(g_contextMenuTrack, g_visibleIndices);
                    }
                }
                if (RoundedMenuItem("Показать в проводнике", menuAccent)) {
                    std::wstring param = L"/select,\"" + ct.widePath + L"\"";
                    ShellExecuteW(hwnd, L"open", L"explorer.exe", param.c_str(), nullptr, SW_SHOWNORMAL);
                }
                if (RoundedMenuItem(ct.hasRealCover ? "Обновить обложку из сети" : "Найти обложку в сети", menuAccent)) {
                    g_coverFetcher.requestCover(ct.widePath, ct.artist, ct.title, ct.album, true);
                }
                if (RoundedMenuItem("Редактор трека", menuAccent)) {
                    const ImVec2 itemMin = ImGui::GetItemRectMin();
                    const ImVec2 itemMax = ImGui::GetItemRectMax();
                    g_editorOriginMin = ImVec2(itemMin.x, itemMin.y);
                    g_editorOriginMax = ImVec2(itemMax.x, itemMax.y);
                    openTrackEditor(g_contextMenuTrack);
                }
            }

            if (RoundedMenuItem("Сортировать по исполнителю", menuAccent, &g_sortShelfByArtist)) {
                g_sortShelfByArtist = !g_sortShelfByArtist;
                g_searchDirty = true;
                rebuildVisibleIndicesIfNeeded();
                notifyPlaybackNavigationChanged();
                if (g_contextMenuTrack >= 0) focusTrackOnShelf(g_contextMenuTrack, g_visibleIndices);
                saveSettingsToDisk(audio);
            }

            if (g_contextMenuTrack >= 0 && g_contextMenuTrack < static_cast<int>(g_playlist.size())) {
                if (RoundedMenuItem("Удалить из коллекции", menuAccent)) {
                    if (removalPhase == RemovalPhase::Idle && captureRemovalPose(g_contextMenuTrack)) {
                        removalFromDrag = false;
                        removalZoneAlpha = removalZoneHeat = 0.0f;
                        finishRemoval(true);
                    }
                    g_contextMenuTrack = -1;
                    ImGui::CloseCurrentPopup();
                }
            } else {
                if (RoundedMenuItem("+ Добавить файлы...", menuAccent)) {
                    fileDialog = FileDialog::Tracks;
                }
                if (RoundedMenuItem("+ Добавить папку...", menuAccent)) {
                    fileDialog = FileDialog::Folder;
                }
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("VkShelfContextMenu")) {
            lastActiveTime = now;
            const ImVec2 menuMin = ImGui::GetWindowPos();
            const ImVec2 menuSize = ImGui::GetWindowSize();
            const ImVec2 menuMax(menuMin.x + menuSize.x, menuMin.y + menuSize.y);
            ImDrawList* menuDraw = ImGui::GetWindowDrawList();
            menuDraw->PushClipRect(ImVec2(menuMin.x - 1.0f, menuMin.y - 1.0f),
                                   ImVec2(menuMax.x + 1.0f, menuMax.y + 1.0f), false);
            DrawFrostedBackdrop(*menuDraw, menuMin, menuMax, 16.0f, 0, themeEase, menuAccent, w, h);
            menuDraw->AddRect(menuMin, menuMax, ImGui::GetColorU32(CalmGlassBorder(themeEase)), 16.0f, 0, 1.0f);
            menuDraw->PopClipRect();
            const VkShelfMenuState st = buildVkShelfMenuState(now);
            const ImVec4 menuMuted = ImLerp(ImVec4(0.65f, 0.70f, 0.80f, 1.0f),
                                            ImVec4(0.34f, 0.38f, 0.45f, 1.0f), themeEase);
            const ImVec4 menuTitle = ImVec4(menuAccent.r * (1.0f - themeEase * 0.4f),
                                            menuAccent.g * (1.0f - themeEase * 0.4f),
                                            menuAccent.b * (1.0f - themeEase * 0.4f), 1.0f);
            const auto centeredLine = [&](const std::string& text, const ImVec4& color) {
                if (text.empty()) return;
                const float textW = ImGui::CalcTextSize(text.c_str()).x;
                const float lineX = std::max(ImGui::GetStyle().WindowPadding.x, (menuSize.x - textW) * 0.5f);
                ImGui::SetCursorPosX(std::floor(lineX));
                ImGui::TextColored(color, "%s", text.c_str());
            };
            centeredLine("Музыка VK", menuTitle);
            centeredLine(truncateUtf8(st.headline, 64), menuMuted);
            centeredLine(truncateUtf8(st.detail, 72), menuMuted);
            ImGui::Separator();
            const auto runItem = [&](const char* label, auto&& action) {
                if (RoundedMenuItem(label, menuAccent)) {
                    action();
                    ImGui::CloseCurrentPopup();
                }
            };
            if (st.wantSync) {
                runItem("Синхронизировать библиотеку", [] { ShelfSystem::startVkSync(); });
            }
            if (st.wantFull) {
                runItem("Полная сверка библиотеки", [] { ShelfSystem::startVkSync(true); });
            }
            if (st.wantStop) {
                runItem("Остановить синхронизацию", [] { ShelfSystem::cancelVkSync(); });
            }
            if (st.wantRetry) {
                runItem("Повторить синхронизацию", [] { ShelfSystem::retryVkLibrary(); });
            }
            if (st.wantLoad) {
                runItem("Загрузить библиотеку VK", [] { ShelfSystem::loadVkLibraryManually(); });
            }
            if (st.wantSettings) {
                runItem("Настройки VK…", [] { g_showSettingsWindow = true; });
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("VkTrackContextMenu")) {
            lastActiveTime = now;
            const ImVec2 menuMin = ImGui::GetWindowPos();
            const ImVec2 menuSize = ImGui::GetWindowSize();
            const ImVec2 menuMax(menuMin.x + menuSize.x, menuMin.y + menuSize.y);
            ImDrawList* menuDraw = ImGui::GetWindowDrawList();
            menuDraw->PushClipRect(ImVec2(menuMin.x - 1.0f, menuMin.y - 1.0f),
                                   ImVec2(menuMax.x + 1.0f, menuMax.y + 1.0f), false);
            DrawFrostedBackdrop(*menuDraw, menuMin, menuMax, 16.0f, 0, themeEase, menuAccent, w, h);
            menuDraw->AddRect(menuMin, menuMax, ImGui::GetColorU32(CalmGlassBorder(themeEase)), 16.0f, 0, 1.0f);
            menuDraw->PopClipRect();
            auto& vkContextTracks = ShelfSystem::vkTracks();
            const int vkContextIndex = resolveVkContextMenuTrack();
            if (vkContextIndex >= 0 && vkContextIndex < static_cast<int>(vkContextTracks.size())) {
                const auto& vt = vkContextTracks[vkContextIndex];
                const glm::vec3 vAccent = vt.render.accentColor;
                ImGui::Indent(8.0f);
                ImGui::TextColored(ImVec4(vAccent.r * (1.0f - themeEase * 0.4f),
                                          vAccent.g * (1.0f - themeEase * 0.4f),
                                          vAccent.b * (1.0f - themeEase * 0.4f), 1.0f), "%s",
                                   truncateUtf8(vt.title, 28).c_str());
                ImGui::Unindent(8.0f);
                ImGui::Separator();
                int localIndex = -1;
                const bool downloaded = ShelfSystem::vkTrackDownloaded(vt.id, &localIndex);
                const bool downloading = ShelfSystem::vkTrackDownloading(vt.id);
                const bool hasLocalTrack = downloaded && localIndex >= 0 &&
                    localIndex < static_cast<int>(g_playlist.size());
                if (downloaded) {
                    if (RoundedMenuItem("Воспроизвести", vAccent)) {
                        const int idxNow = resolveVkContextMenuTrack();
                        if (idxNow >= 0) ShelfSystem::requestVkPlayback(idxNow, VkPlayReason::UserClick);
                        ImGui::CloseCurrentPopup();
                    }
                } else {
                    if (RoundedMenuItem("Скачать и воспроизвести", vAccent)) {
                        const int idxNow = resolveVkContextMenuTrack();
                        if (idxNow >= 0) ShelfSystem::requestVkPlayback(idxNow, VkPlayReason::UserClick);
                        ImGui::CloseCurrentPopup();
                    }
                }
                if (downloading) {
                    if (RoundedMenuItem("Отменить загрузку", vAccent)) {
                        const int idxNow = resolveVkContextMenuTrack();
                        if (idxNow >= 0) {
                            const std::string trackId = vkContextTracks[idxNow].id;
                            ShelfSystem::cancelVkDownloadIntent(trackId);
                            YandexMusicManager::instance().cancelDownloadAsync(trackId);
                        }
                        ImGui::CloseCurrentPopup();
                    }
                }
                if (hasLocalTrack && !downloading) {
                    const auto& lt = g_playlist[localIndex];
                    if (RoundedMenuItem("Текст песни", vAccent)) {
                        const int idxNow = resolveVkContextMenuTrack();
                        if (idxNow >= 0) {
                            if (g_activePlayingTrack == localIndex) {
                                triggerAutoLyricsForTrack(localIndex, audio);
                                g_lyricsInspectMode = true;
                                g_inspectShowFront = false;
                                focusVkTrackOnShelf(idxNow);
                            } else {
                                ShelfSystem::requestVkPlayback(idxNow, VkPlayReason::UserClick);
                                if (!g_pendingPlayback.path.empty() && g_pendingPlayback.path == lt.widePath) {
                                    g_pendingPlayback.inspect = true;
                                }
                            }
                        }
                        ImGui::CloseCurrentPopup();
                    }
                    if (RoundedMenuItem("Показать в проводнике", vAccent)) {
                        const int idxNow = resolveVkContextMenuTrack();
                        if (idxNow >= 0) {
                            int localNow = -1;
                            if (ShelfSystem::vkTrackDownloaded(vkContextTracks[idxNow].id, &localNow) &&
                                localNow >= 0 && localNow < static_cast<int>(g_playlist.size())) {
                                std::wstring param = L"/select,\"" + g_playlist[localNow].widePath + L"\"";
                                ShellExecuteW(hwnd, L"open", L"explorer.exe", param.c_str(), nullptr, SW_SHOWNORMAL);
                            }
                        }
                        ImGui::CloseCurrentPopup();
                    }
                    if (RoundedMenuItem(lt.hasRealCover ? "Обновить обложку из сети" : "Найти обложку в сети", vAccent)) {
                        const int idxNow = resolveVkContextMenuTrack();
                        int localNow = -1;
                        if (idxNow >= 0 &&
                            ShelfSystem::vkTrackDownloaded(vkContextTracks[idxNow].id, &localNow) &&
                            localNow >= 0 && localNow < static_cast<int>(g_playlist.size())) {
                            const auto& localNowTrack = g_playlist[localNow];
                            g_coverFetcher.requestCover(localNowTrack.widePath, localNowTrack.artist,
                                                        localNowTrack.title, localNowTrack.album, true);
                        }
                        ImGui::CloseCurrentPopup();
                    }
                    if (RoundedMenuItem("Удалить из коллекции", vAccent)) {
                        const int idxNow = resolveVkContextMenuTrack();
                        int localNow = -1;
                        if (idxNow >= 0 &&
                            ShelfSystem::vkTrackDownloaded(vkContextTracks[idxNow].id, &localNow) &&
                            localNow >= 0 && localNow < static_cast<int>(g_playlist.size())) {
                            removeFromCollection(localNow);
                        }
                        g_vkContextMenuTrack = -1;
                        g_vkContextMenuId.clear();
                        g_vkContextMenuAccountId = 0;
                        ImGui::CloseCurrentPopup();
                    }
                }
                if (!downloading) {
                    if (RoundedMenuItem("Редактор трека", vAccent)) {
                        const int idxNow = resolveVkContextMenuTrack();
                        if (idxNow >= 0) {
                            const ImVec2 itemMin = ImGui::GetItemRectMin();
                            const ImVec2 itemMax = ImGui::GetItemRectMax();
                            g_editorOriginMin = ImVec2(itemMin.x, itemMin.y);
                            g_editorOriginMax = ImVec2(itemMax.x, itemMax.y);
                            openVkTrackEditor(idxNow);
                        }
                        ImGui::CloseCurrentPopup();
                    }
                }
            } else {
                g_vkContextMenuTrack = -1;
                g_vkContextMenuId.clear();
                g_vkContextMenuAccountId = 0;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor(8);
        ImGui::PopStyleVar(5);

        drawHotkeysDialog(themeEase, currentThemeAccent);

        // ------------------ МОДАЛЬНЫЕ ДИАЛОГИ РЕДАКТОРА ТРЕКА ------------------
        const ImVec4 dialogInk = ImLerp(ImVec4(0.95f, 0.96f, 0.99f, 1),
                                       ImVec4(0.14f, 0.17f, 0.22f, 1), themeEase);
        const ImVec4 dialogMuted = ImLerp(ImVec4(0.65f, 0.70f, 0.80f, 1),
                                         ImVec4(0.34f, 0.38f, 0.45f, 1), themeEase);
        const ImVec4 dialogBorder = CalmGlassBorder(themeEase);
        const auto dialogNeutral = [&](float alpha) {
            return ImLerp(ImVec4(1, 1, 1, alpha), ImVec4(0.13f, 0.16f, 0.22f, alpha), themeEase);
        };
        const auto dialogSurface = [&](const ImVec4& dark, const ImVec4& light) { return ImLerp(dark, light, themeEase); };
        ImFont* dialogTitle = g_boldInterfaceFont ? g_fontTitleBold : g_fontArtistMed;
        const ImVec4 dialogBg = CalmGlassSurface(themeEase, 1.0f, true);
        const ImVec4 dialogField = CalmGlassField(themeEase, 1.8f);
        const auto pushDialogPalette = [&] {
            ImGui::PushStyleColor(ImGuiCol_PopupBg, dialogBg);
            ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_Border, dialogBorder);
            ImGui::PushStyleColor(ImGuiCol_Separator, dialogBorder);
            ImGui::PushStyleColor(ImGuiCol_Text, dialogInk);
            ImGui::PushStyleColor(ImGuiCol_TextDisabled, dialogMuted);
            ImGui::PushStyleColor(ImGuiCol_Button, dialogNeutral(0.09f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, dialogNeutral(0.17f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, dialogNeutral(0.23f));
            ImGui::PushStyleColor(ImGuiCol_FrameBg, dialogField);
            ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, dialogNeutral(0.12f));
            ImGui::PushStyleColor(ImGuiCol_FrameBgActive, dialogNeutral(0.16f));
        };
        const auto dialogPrimary = [&](const char* label, ImVec2 size) {
            const ImVec4 base = dialogSurface(ImVec4(0.17f, 0.19f, 0.24f, 1), ImVec4(0.82f, 0.84f, 0.88f, 1));
            const ImVec4 accent(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1);
            ImGui::PushStyleColor(ImGuiCol_Button, ImLerp(base, accent, 0.25f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImLerp(base, accent, 0.38f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImLerp(base, accent, 0.48f));
            const bool pressed = ImGui::Button(label, size);
            ImGui::PopStyleColor(3);
            return pressed;
        };
        if (now < g_noticeUntil) {
            const float maxWidth = std::max(64.0f, std::min(660.0f, static_cast<float>(w) - 56.0f));
            const ImVec2 textSize = ImGui::CalcTextSize(g_notice.c_str(), nullptr, false, maxWidth);
            const ImVec2 pos((w - textSize.x) * 0.5f, (std::max)(28.0f, h - textSize.y - 132.0f));
            const float opacity = std::clamp(static_cast<float>(g_noticeUntil - now) * 4.0f, 0.0f, 1.0f);
            auto* notice = ImGui::GetForegroundDrawList();
            notice->AddRectFilled(ImVec2(pos.x - 14.0f, pos.y - 8.0f),
                                  ImVec2(pos.x + textSize.x + 14.0f, pos.y + textSize.y + 8.0f),
                                  ImColor(0.16f, 0.07f, 0.10f, 0.96f * opacity), 10.0f);
            notice->AddText(ImGui::GetFont(), ImGui::GetFontSize(), pos,
                            ImColor(1.0f, 0.86f, 0.86f, opacity), g_notice.c_str(), nullptr, maxWidth);
        }

        static bool s_editorWasOpen = false;
        g_editorForegroundDrawLists.clear();

        bool editorFinishedClosing = false;
        if (g_showTrackEditor) {
            const float editorTarget = g_editorClosing ? 0.0f : 1.0f;
            const float editorDuration = g_editorClosing ? 0.26f : 0.34f;
            g_editorAnim = Animation::advance(g_editorAnim, editorTarget, dt / editorDuration);
        } else {
            g_editorAnim = 0.0f;
        }
        const float editorEased = Animation::smoothStep(g_editorAnim);
        const float editorSurfaceAlpha = glm::smoothstep(0.0f, 0.65f, g_editorAnim);
        const float editorContentAlpha = glm::smoothstep(0.42f, 0.95f, g_editorAnim);
        const float editorDimAlpha = glm::smoothstep(0.0f, 0.55f, g_editorAnim);

        if (g_showTrackEditor && !s_editorWasOpen) {
            ImGui::OpenPopup("Редактор трека##TrackEditor");
        }
        s_editorWasOpen = g_showTrackEditor;

        const bool editorHasLocalTrack = (g_trackEditorIndex >= 0 &&
                                          g_trackEditorIndex < static_cast<int>(g_playlist.size()));
        const auto& editorVkTracks = ShelfSystem::vkTracks();
        const bool editorVirtualVk = !editorHasLocalTrack && isVkEditorVirtual();
        const int editorVkIndex = editorVirtualVk ? resolveVkEditorTrackIndex() : -1;
        const bool editorVkAvailable = editorVkIndex >= 0;
        const bool editorHasTrack = editorHasLocalTrack || editorVirtualVk;
        const TrackData* editorTrack = editorHasLocalTrack ? &g_playlist[g_trackEditorIndex] : nullptr;
        if (g_showTrackEditor) {
            const float width = std::min(840.0f, std::max(540.0f, io.DisplaySize.x - 28.0f));
            constexpr float paddingX = 20.0f;
            constexpr float paddingY = 16.0f;
            constexpr float buttonHeight = 32.0f;
            constexpr float actionGap = 6.0f;
            const float coverSide = std::clamp(std::floor((width - paddingX * 2.0f) * 0.31f), 154.0f, 238.0f);
            const float contentHeight = 166.0f + coverSide + buttonHeight * 2.0f + actionGap + 8.0f;
            const float height = std::min(contentHeight, std::max(300.0f, io.DisplaySize.y - 28.0f));
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                                    ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(paddingX, paddingY));
            ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 18.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 11.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 8.0f));
            pushDialogPalette();
            const bool editorGlassReady = g_screenBlur.ensure(w, h);

            if (ImGui::BeginPopupModal("Редактор трека##TrackEditor", &g_showTrackEditor,
                                       ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoBackground)) {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                g_editorForegroundDrawLists.push_back(dl);

                const ImVec2 finalMin = ImGui::GetWindowPos();
                const ImVec2 finalSize = ImGui::GetWindowSize();
                const ImVec2 finalMax(finalMin.x + finalSize.x, finalMin.y + finalSize.y);
                ImVec2 originMin = g_editorOriginMin;
                ImVec2 originMax = g_editorOriginMax;
                if (originMax.x <= originMin.x || originMax.y <= originMin.y) {
                    const ImVec2 center((finalMin.x + finalMax.x) * 0.5f,
                                        (finalMin.y + finalMax.y) * 0.5f);
                    originMin = center;
                    originMax = center;
                }
                const ImVec2 panelMin(originMin.x + (finalMin.x - originMin.x) * editorEased,
                                      originMin.y + (finalMin.y - originMin.y) * editorEased);
                const ImVec2 panelMax(originMax.x + (finalMax.x - originMax.x) * editorEased,
                                      originMax.y + (finalMax.y - originMax.y) * editorEased);
                const float startRounding = std::min(18.0f,
                    std::min(originMax.x - originMin.x, originMax.y - originMin.y) * 0.5f);
                const float panelRounding = startRounding + (18.0f - startRounding) * editorEased;

                dl->PushClipRect(ImVec2(0.0f, 0.0f), io.DisplaySize, false);
                if (editorDimAlpha > 0.001f) {
                    ImVec4 scrim = dialogSurface(ImVec4(0.02f, 0.025f, 0.04f, 0.50f),
                                                 ImVec4(0.06f, 0.07f, 0.10f, 0.32f));
                    scrim.w *= editorDimAlpha;
                    dl->AddRectFilled(ImVec2(0.0f, 0.0f), io.DisplaySize, ImGui::GetColorU32(scrim));
                }
                if (editorGlassReady && g_screenBlur.smallTex[0] != 0 && editorSurfaceAlpha > 0.001f) {
                    const ImVec2 uvMin(panelMin.x / io.DisplaySize.x, 1.0f - panelMin.y / io.DisplaySize.y);
                    const ImVec2 uvMax(panelMax.x / io.DisplaySize.x, 1.0f - panelMax.y / io.DisplaySize.y);
                    dl->AddImageRounded((ImTextureID)(intptr_t)g_screenBlur.smallTex[0], panelMin, panelMax,
                        uvMin, uvMax,
                        ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, editorSurfaceAlpha)),
                        panelRounding, ImDrawFlags_RoundCornersAll);
                }
                if (editorSurfaceAlpha > 0.001f) {
                    const ImVec4 panelSurface(dialogBg.x, dialogBg.y, dialogBg.z,
                                              dialogBg.w * editorSurfaceAlpha);
                    dl->AddRectFilled(panelMin, panelMax, ImGui::GetColorU32(panelSurface), panelRounding);
                    const ImVec4 panelBorder(dialogBorder.x, dialogBorder.y, dialogBorder.z,
                                             dialogBorder.w * editorSurfaceAlpha);
                    dl->AddRect(ImVec2(panelMin.x + 0.5f, panelMin.y + 0.5f),
                                ImVec2(panelMax.x - 0.5f, panelMax.y - 0.5f),
                                ImGui::GetColorU32(panelBorder), panelRounding, 0, 1.0f);
                }
                dl->PopClipRect();
                const int contentVtxBegin = dl->VtxBuffer.Size;
                ImGui::PushClipRect(panelMin, panelMax, true);
                const ImVec4 accent(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1);
                const float left = ImGui::GetCursorPosX();
                const float contentWidth = ImGui::GetContentRegionAvail().x;
                const float right = left + contentWidth;
                const float lyricsX = left + coverSide + 30.0f;
                const float lyricsWidth = right - lyricsX;

                bool busy;
                bool statusOk;
                std::string status;
                {
                    std::lock_guard<std::mutex> lock(g_editorMutex);
                    busy = g_editorBusy;
                    statusOk = g_editorStatusOk;
                    status = g_editorStatus;
                }

                if (dialogTitle) ImGui::PushFont(dialogTitle);
                ImGui::TextUnformatted("Редактор трека");
                if (dialogTitle) ImGui::PopFont();
                ImGui::SameLine(right - 28.0f);
                if (IconButton("##CloseTrackEditor", IconType::CloseWin, ImVec2(28, 28), false, accent,
                               1.0f, false, 0.0f, themeEase) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                    g_editorClosing = true;
                }
                if (editorHasTrack) {
                    constexpr float saveWidth = 100.0f;
                    const float fieldWidth = (contentWidth - saveWidth - 16.0f) * 0.5f;
                    ImGui::TextColored(dialogMuted, "Название");
                    ImGui::SameLine(left + fieldWidth + 8.0f);
                    ImGui::TextColored(dialogMuted, "Исполнитель");
                    const bool editorTrackMissing = editorVirtualVk && !editorVkAvailable;
                    ImGui::BeginDisabled(busy || editorTrackMissing);
                    ImGui::SetNextItemWidth(fieldWidth);
                    ImGui::InputText("##EditorTitle", g_editorTitle, sizeof(g_editorTitle));
                    ImGui::SameLine(0, 8.0f);
                    ImGui::SetNextItemWidth(fieldWidth);
                    ImGui::InputText("##EditorArtist", g_editorArtist, sizeof(g_editorArtist));
                    ImGui::SameLine(0, 8.0f);
                    const bool valid = std::string_view(g_editorTitle).find_first_not_of(" \t") != std::string_view::npos &&
                                       std::string_view(g_editorArtist).find_first_not_of(" \t") != std::string_view::npos;
                    const std::string currentTitle = editorTrack
                        ? editorTrack->title
                        : (editorVkAvailable ? editorVkTracks[editorVkIndex].title : std::string(g_editorTitle));
                    const std::string currentArtist = editorTrack
                        ? editorTrack->artist
                        : (editorVkAvailable ? editorVkTracks[editorVkIndex].artist : std::string(g_editorArtist));
                    const bool changed = currentTitle != g_editorTitle || currentArtist != g_editorArtist;
                    ImGui::BeginDisabled(!valid || !changed || editorTrackMissing);
                    if (dialogPrimary("Сохранить", ImVec2(saveWidth, 0))) {
                        if (editorTrack) saveEditorTrackNames(g_trackEditorIndex, audio);
                        else saveEditorVkTrackNames();
                    }
                    ImGui::EndDisabled();
                    ImGui::EndDisabled();
                }
                ImGui::Separator();

                const float sectionY = ImGui::GetCursorPosY();
                const float headingGap = ImGui::GetTextLineHeightWithSpacing();
                const float fieldsY = sectionY + headingGap + 2.0f;
                const float multilineY = fieldsY + ImGui::GetFrameHeightWithSpacing() + 2.0f;
                const float coverBottomY = fieldsY + coverSide;
                const float firstActionY = coverBottomY + 8.0f;
                const float secondActionY = firstActionY + buttonHeight + actionGap;
                const auto heading = [&](const char* label, float x) {
                    ImGui::SetCursorPos(ImVec2(x, sectionY));
                    if (g_fontMainBold) ImGui::PushFont(g_fontMainBold);
                    ImGui::TextUnformatted(label);
                    if (g_fontMainBold) ImGui::PopFont();
                };

                heading("Обложка", left);
                ImGui::SetCursorPos(ImVec2(left, fieldsY));
                const ImVec2 coverMin = ImGui::GetCursorScreenPos();
                const ImVec2 coverMax(coverMin.x + coverSide, coverMin.y + coverSide);
                ImGui::Dummy(ImVec2(coverSide, coverSide));
                dl->AddRectFilled(coverMin, coverMax, ImColor(dialogField), 12.0f);
                if (g_editorCoverTex != 0) {
                    const float imageW = g_editorCoverW > 0 ? static_cast<float>(g_editorCoverW) : coverSide;
                    const float imageH = g_editorCoverH > 0 ? static_cast<float>(g_editorCoverH) : coverSide;
                    const float fit = std::min(coverSide / imageW, coverSide / imageH);
                    const ImVec2 min(coverMin.x + (coverSide - imageW * fit) * 0.5f,
                                     coverMin.y + (coverSide - imageH * fit) * 0.5f);
                    dl->AddImageRounded((ImTextureID)(intptr_t)g_editorCoverTex, min,
                        ImVec2(min.x + imageW * fit, min.y + imageH * fit), ImVec2(0, 1), ImVec2(1, 0),
                        IM_COL32_WHITE, 12.0f);
                } else {
                    const ImVec2 size = ImGui::CalcTextSize("Нет обложки");
                    dl->AddText(ImVec2(std::round(coverMin.x + (coverSide - size.x) * 0.5f),
                                       std::round(coverMin.y + (coverSide - size.y) * 0.5f)),
                                ImColor(dialogMuted), "Нет обложки");
                }
                dl->AddRect(coverMin, coverMax, ImColor(dialogBorder), 12.0f);
                ImGui::SetCursorPos(ImVec2(left, firstActionY));
                ImGui::BeginDisabled(editorVirtualVk);
                if (ImGui::Button("Выбрать изображение…", ImVec2(coverSide, buttonHeight))) fileDialog = FileDialog::EditorCover;
                ImGui::EndDisabled();
                ImGui::SetCursorPos(ImVec2(left, secondActionY));
                ImGui::BeginDisabled(busy || editorVirtualVk || g_editorCoverTex == 0);
                if (dialogPrimary("Вшить обложку", ImVec2(coverSide, buttonHeight))) {
                    startEditorCoverEmbed(g_trackEditorIndex, audio);
                    lastActiveTime = now;
                }
                ImGui::EndDisabled();

                heading("Текст песни", lyricsX);
                ImGui::SetCursorPos(ImVec2(lyricsX, fieldsY));
                constexpr float fetchWidth = 100.0f;
                ImGui::SetNextItemWidth(lyricsWidth - fetchWidth - 8.0f);
                const bool entered = ImGui::InputTextWithHint("##EditorUrl", "Ссылка Genius или LRCLIB",
                    g_editorUrl, sizeof(g_editorUrl), ImGuiInputTextFlags_EnterReturnsTrue);
                if (ImGui::BeginPopupContextItem("##EditorUrlCtx")) {
                    if (ImGui::MenuItem("Вставить ссылку (Ctrl+V)")) {
                        const std::string clip = AppGetClipboardUtf8Clean();
                        if (!clip.empty()) strncpy_s(g_editorUrl, sizeof(g_editorUrl), clip.c_str(), _TRUNCATE);
                    }
                    if (g_editorUrl[0] && ImGui::MenuItem("Очистить")) g_editorUrl[0] = '\0';
                    ImGui::EndPopup();
                }
                ImGui::SameLine(0, 8.0f);
                const bool canFetch = !busy && !editorVirtualVk && g_editorUrl[0] != '\0';
                ImGui::BeginDisabled(!canFetch);
                if ((ImGui::Button("Загрузить", ImVec2(fetchWidth, 0)) || entered) && canFetch) {
                    startEditorUrlFetch(std::string(g_editorUrl), g_trackEditorIndex);
                    lastActiveTime = now;
                }
                ImGui::EndDisabled();

                ImGui::SetCursorPos(ImVec2(lyricsX, multilineY));
                ImFont* lyricsFont = g_fontMainMed ? g_fontMainMed : g_fontMain;
                if (lyricsFont) ImGui::PushFont(lyricsFont);
                InputEditorLyricsMultiline("##EditorLyricsText", g_editorLyrics,
                                           ImVec2(lyricsWidth, coverBottomY - multilineY),
                                           ImGuiInputTextFlags_AllowTabInput);
                const ImVec2 textMin = ImGui::GetItemRectMin();
                if (g_editorLyrics.empty() && !ImGui::IsItemActive()) {
                    dl->AddText(ImVec2(textMin.x + 10.0f, textMin.y + 8.0f), ImColor(dialogMuted),
                                "Вставьте текст песни или LRC");
                }
                if (lyricsFont) ImGui::PopFont();

                ImGui::SetCursorPos(ImVec2(lyricsX, firstActionY));
                const bool hasText = g_editorLyrics.find_first_not_of(" \t\r\n") != std::string::npos;
                ImGui::BeginDisabled(busy || editorVirtualVk || !hasText);
                if (dialogPrimary("Вшить текст", ImVec2(138, buttonHeight))) {
                    startEditorLyricsEmbed(g_trackEditorIndex, audio);
                    lastActiveTime = now;
                }
                ImGui::EndDisabled();
                ImGui::SameLine(right - 94.0f);
                ImGui::BeginDisabled(busy || !hasText);
                if (ImGui::Button("Очистить", ImVec2(94, buttonHeight))) {
                    g_editorLyrics.clear();
                    g_editorFetchedDisplay.clear();
                    g_editorFetchedResult = LyricsResult{};
                    setEditorStatusLocked("Поле текста очищено", true);
                }
                ImGui::EndDisabled();

                if (busy || !status.empty()) {
                    ImGui::SetCursorPos(ImVec2(lyricsX, secondActionY + 3.0f));
                    const ImVec4 statusColor = busy || statusOk ? dialogMuted :
                        dialogSurface(ImVec4(1.0f, 0.55f, 0.57f, 1), ImVec4(0.62f, 0.15f, 0.22f, 1));
                    ImGui::PushStyleColor(ImGuiCol_Text, statusColor);
                    ImGui::TextWrapped("%s", status.empty() ? "Обработка…" : status.c_str());
                    ImGui::PopStyleColor();
                }

                const int contentVtxEnd = dl->VtxBuffer.Size;
                ImGui::PopClipRect();
                if (editorContentAlpha < 0.999f) {
                    const int contentAlpha = static_cast<int>(
                        std::clamp(editorContentAlpha, 0.0f, 1.0f) * 255.0f);
                    for (int i = contentVtxBegin; i < contentVtxEnd; ++i) {
                        ImDrawVert& v = dl->VtxBuffer[i];
                        const ImU32 a = ((v.col >> IM_COL32_A_SHIFT) & 0xFF) * contentAlpha / 255;
                        v.col = (v.col & ~(0xFFu << IM_COL32_A_SHIFT)) |
                                (static_cast<ImU32>(a) << IM_COL32_A_SHIFT);
                    }
                }
                if (g_editorClosing && g_editorAnim <= 0.001f) {
                    editorFinishedClosing = true;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
            ImGui::PopStyleColor(12);
            ImGui::PopStyleVar(4);
        }

        SmtcManager::instance().poll();
        syncSmtcPlaybackState(audio);

        double activePacingDivisor = 1.0;
        const bool caseBobbing = !g_showTrackEditor && renderer.hasVisiblePlayingCase();
        FramePacing::Mode pacingMode = FramePacing::Mode::Paused;
        if (isActivelyAnimating || now - lastActiveTime < 0.75 ||
            fileDialog != FileDialog::None) {
            pacingMode = FramePacing::Mode::Active;
        } else if (miniLyricsAnimating || caseBobbing || g_lyricsInspectMode || g_showSettingsWindow ||
                   g_showTrackEditor || g_shortcutPromptPhase != ShortcutPromptPhase::Hidden ||
                   io.WantTextInput || now < g_noticeUntil || overviewActive) {
            pacingMode = FramePacing::Mode::Panel;
        } else if (audio.isPlaying() || !g_pendingPlayback.path.empty() || !g_pendingLoadQueue.empty() ||
                   visibleTexturesPending || yandexSearchPending || g_yandexThumbnails.hasPendingWork()) {
            pacingMode = FramePacing::Mode::Standard;
        }
        if (g_savedMaxFps != lastAppliedSavedMaxFps) {
            lastAppliedSavedMaxFps = g_savedMaxFps;
            g_adaptiveActiveCap.reset();
            nextPacedSwapPhase = 0.0;
        }
        if (pacingMode == FramePacing::Mode::Active) {
            if (lastFrameActive && previousPresentInterval > 0.0)
                g_adaptiveActiveCap.update(previousPresentInterval, g_monitorRefreshHz, true);
            else if (!lastFrameActive)
                g_adaptiveActiveCap.update(0.0, g_monitorRefreshHz, false);
        } else {
            g_adaptiveActiveCap.update(0.0, g_monitorRefreshHz, false);
        }
        activePacingDivisor = std::max(
            FramePacing::activeDivisorForCap(g_monitorRefreshHz, effectiveActiveFramerateCap()),
            g_adaptiveActiveCap.divisor());
        const double targetFps = pacingMode == FramePacing::Mode::Active
            ? g_monitorRefreshHz / activePacingDivisor
            : FramePacing::targetFps(pacingMode, g_monitorRefreshHz, 0.0, miniLyricsAnimating);
        FrameRate frameRate = FrameRate::Paused;
        switch (pacingMode) {
            case FramePacing::Mode::Active: frameRate = FrameRate::Active; break;
            case FramePacing::Mode::Panel: frameRate = FrameRate::Panel; break;
            case FramePacing::Mode::Standard: frameRate = FrameRate::Standard; break;
            case FramePacing::Mode::Paused: frameRate = FrameRate::Paused; break;
        }
        lastFrameRate = frameRate;
        lastFrameActive = pacingMode == FramePacing::Mode::Active;
        lastTargetFps = targetFps;
        if (g_showSettingsWindow && !settingsWasOpen) refreshJewelFlowShortcutPresenceCache();
        settingsWasOpen = g_showSettingsWindow;
        if (renderProfiler) g_renderProfiler.setFrameContext(now, static_cast<int>(std::lround(targetFps)));
        renderDebugOverlay(frameRate, targetFps, currentThemeAccent, w, h);
        g_settingsForegroundDrawLists.clear();
        drawSettingsScreen(SettingsUIContext{w, h, io, now, lastActiveTime, themeEase, topBarY, topBarH, leftCtrlW, setPillX, setPillY, renderer, audio, settingsAAExpanded, fileDialog, settingsStable});
        if (settingsOverScene)
            drawWindowControls(WindowControlsContext{hwnd, w, h, topBarY, topBarH, themeEase, true, renderer});

        if (g_shortcutPromptPhase != ShortcutPromptPhase::Hidden) {
            const bool downloadHint = g_promptKind == PromptKind::FirstDownload;
            const bool winterHint = g_promptKind == PromptKind::WinterWelcome;
            constexpr float kPromptW = 460.0f;
            constexpr float kPromptH = 236.0f;
            constexpr float kPromptPad = 18.0f;
            constexpr float kPromptIcon = 40.0f;
            constexpr float kPromptIconY = 16.0f;
            constexpr float kPromptTitleY = 64.0f;
            constexpr float kPromptBodyY = 96.0f;
            constexpr float kPromptBodyLineGap = 27.0f;
            constexpr float kPromptButtonH = 38.0f;
            constexpr float kPromptButtonGap = 10.0f;
            constexpr float kPromptAcceptW = 112.0f;
            constexpr float kPromptRemindW = 176.0f;
            constexpr float kPromptButtonY = kPromptH - kPromptPad - kPromptButtonH;
            constexpr float kPromptButtonsW = kPromptRemindW + kPromptButtonGap + kPromptAcceptW;
            constexpr float kPromptRemindX = (kPromptW - kPromptButtonsW) * 0.5f;
            constexpr float kPromptAcceptX = kPromptRemindX + kPromptRemindW + kPromptButtonGap;

            ImVec2 promptCenter(w * 0.5f, h * 0.5f - 6.0f);
            float promptScale = 1.0f;
            float promptAlpha = 1.0f;
            float promptOffsetY = 0.0f;
            if (g_shortcutPromptPhase == ShortcutPromptPhase::Opening) {
                const float e = Animation::smoothStep(g_shortcutPromptAnim);
                promptScale = 0.94f + 0.06f * e;
                promptAlpha = glm::smoothstep(0.0f, 0.80f, g_shortcutPromptAnim);
                promptOffsetY = (1.0f - e) * 12.0f;
            } else if (g_shortcutPromptPhase == ShortcutPromptPhase::ClosingAccept) {
                const float e = Animation::smoothStep(g_shortcutPromptCloseT);
                if (winterHint) {
                    promptScale = 1.0f;
                    promptAlpha = 1.0f - e;
                    promptOffsetY = 0.0f;
                } else {
                    promptScale = 1.0f - 0.05f * e;
                    promptAlpha = 1.0f - e;
                    promptOffsetY = e * 8.0f;
                }
            } else if (g_shortcutPromptPhase == ShortcutPromptPhase::ClosingRemind) {
                const float e = Animation::smootherStep(g_shortcutPromptCloseT);
                const float topScale = topBarH / 46.0f;
                const ImVec2 target(setPillX + leftCtrlW * 0.5f, topBarY + topBarH * 0.5f);
                const float targetScale = std::clamp((30.0f * topScale) / kPromptH, 0.09f, 0.16f);
                promptCenter.x = promptCenter.x + (target.x - promptCenter.x) * e;
                promptCenter.y = promptCenter.y + (target.y - promptCenter.y) * e;
                promptScale = 1.0f + (targetScale - 1.0f) * e;
                promptAlpha = 1.0f - glm::smoothstep(0.18f, 0.94f, g_shortcutPromptCloseT);
            }
            if (promptAlpha > 0.001f) {
                const ImVec2 panelMin(promptCenter.x - kPromptW * 0.5f * promptScale,
                                      promptCenter.y - kPromptH * 0.5f * promptScale + promptOffsetY);
                const ImVec2 panelMax(promptCenter.x + kPromptW * 0.5f * promptScale,
                                      promptCenter.y + kPromptH * 0.5f * promptScale + promptOffsetY);
                const float rounding = 22.0f * promptScale;
                ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
                ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
                ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                ImGui::Begin("##ShortcutPromptLayer", nullptr,
                    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                    ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                    ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNav);
                ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
                ImDrawList* promptDl = ImGui::GetWindowDrawList();
                const ImVec4 ink = ImLerp(ImVec4(0.95f, 0.96f, 0.99f, 1.0f), ImVec4(0.16f, 0.19f, 0.25f, 1.0f), themeEase);
                const ImVec4 muted = ImLerp(ImVec4(0.65f, 0.70f, 0.80f, 1.0f), ImVec4(0.36f, 0.40f, 0.48f, 1.0f), themeEase);
                const ImVec4 accent4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1.0f);
                const auto promptColor = [&](const ImVec4& c, float alphaMul = 1.0f) {
                    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, c.w * promptAlpha * alphaMul));
                };
                const ImVec4 scrim = ImLerp(ImVec4(0.02f, 0.025f, 0.04f, 0.38f), ImVec4(0.06f, 0.07f, 0.10f, 0.30f), themeEase);
                promptDl->AddRectFilled(ImVec2(0.0f, 0.0f), io.DisplaySize, promptColor(scrim));
                ImVec4 promptGlass = CalmGlassSurface(themeEase);
        promptGlass = ImLerp(promptGlass, ImVec4(0.925f, 0.94f, 0.965f, 0.90f), themeEase);
                promptGlass.w *= promptAlpha;
                DrawFrostedBackdropSurface(*promptDl, panelMin, panelMax, rounding, 0, promptGlass, promptAlpha, w, h);
                const ImVec4 darkPanelBorder = CalmGlassBorder(0.0f, promptAlpha * 1.35f);
        const ImVec4 lightPanelBorder(0.14f, 0.18f, 0.26f, 0.18f * promptAlpha);
        const ImVec4 border = ImLerp(darkPanelBorder, lightPanelBorder, themeEase);
                promptDl->AddRect(ImVec2(panelMin.x + 0.5f, panelMin.y + 0.5f),
                                  ImVec2(panelMax.x - 0.5f, panelMax.y - 0.5f),
                                  ImGui::GetColorU32(border), rounding, 0, 1.0f);
                const auto P = [&](float x, float y) {
                    return ImVec2(panelMin.x + x * promptScale, panelMin.y + y * promptScale);
                };
                promptDl->PushClipRect(panelMin, panelMax, true);

                const float iconLeft = (kPromptW - kPromptIcon) * 0.5f;
                const ImVec2 iconMin = P(iconLeft, kPromptIconY);
                const ImVec2 iconMax = P(iconLeft + kPromptIcon, kPromptIconY + kPromptIcon);
                promptDl->AddRectFilled(iconMin, iconMax, promptColor(ImVec4(accent4.x, accent4.y, accent4.z, 0.16f)),
                                        13.0f * promptScale);
                promptDl->AddRect(iconMin, iconMax, promptColor(ImVec4(accent4.x, accent4.y, accent4.z, 0.34f)),
                                  13.0f * promptScale, 0, 1.0f);
                const ImVec4 iconInk = ImLerp(ink, accent4, 0.55f);
                const float ix = iconLeft + 10.0f;
                const float iy = kPromptIconY + 11.0f;
                if (downloadHint) {
                    const ImU32 cloudCol = promptColor(iconInk);
                    const ImU32 arrowCol = promptColor(accent4);
                    promptDl->AddCircleFilled(P(ix + 8.0f, iy + 7.0f), 4.2f * promptScale, cloudCol, 18);
                    promptDl->AddCircleFilled(P(ix + 13.0f, iy + 5.2f), 5.0f * promptScale, cloudCol, 18);
                    promptDl->AddCircleFilled(P(ix + 17.5f, iy + 8.4f), 3.4f * promptScale, cloudCol, 16);
                    promptDl->AddRectFilled(P(ix + 4.5f, iy + 7.6f), P(ix + 19.0f, iy + 12.2f),
                                            cloudCol, 2.2f * promptScale);
                    promptDl->AddLine(P(ix + 12.0f, iy + 10.4f), P(ix + 12.0f, iy + 16.2f),
                                      arrowCol, 1.8f * promptScale);
                    promptDl->AddLine(P(ix + 12.0f, iy + 16.2f), P(ix + 8.8f, iy + 13.1f),
                                      arrowCol, 1.8f * promptScale);
                    promptDl->AddLine(P(ix + 12.0f, iy + 16.2f), P(ix + 15.2f, iy + 13.1f),
                                      arrowCol, 1.8f * promptScale);
                    promptDl->AddLine(P(ix + 7.4f, iy + 18.4f), P(ix + 16.6f, iy + 18.4f),
                                      promptColor(iconInk), 1.5f * promptScale);
                } else if (winterHint) {
                    const ImVec2 sc = P(iconLeft + 20.0f, kPromptIconY + 20.0f);
                    const float rad = 10.5f * promptScale;
                    for (int spoke = 0; spoke < 6; ++spoke) {
                        const float ang = static_cast<float>(spoke) * 1.04719755f;
                        const float cx = std::cos(ang), sy = std::sin(ang);
                        const ImVec2 pOuter(sc.x + cx * rad, sc.y + sy * rad);
                        promptDl->AddLine(sc, pOuter, promptColor(iconInk, 0.92f), 1.7f * promptScale);
                        const ImVec2 pBranch(sc.x + cx * rad * 0.66f, sc.y + sy * rad * 0.66f);
                        for (int side = -1; side <= 1; side += 2) {
                            const float ba = ang + side * 0.95f;
                            const ImVec2 pTip(pBranch.x + std::cos(ba) * 4.1f * promptScale,
                                              pBranch.y + std::sin(ba) * 4.1f * promptScale);
                            promptDl->AddLine(pBranch, pTip, promptColor(accent4, 0.86f), 1.35f * promptScale);
                        }
                    }
                    promptDl->AddCircleFilled(sc, 2.3f * promptScale, promptColor(ImVec4(0.97f, 0.99f, 1.0f, 1.0f)), 16);
                } else {
                promptDl->AddRect(P(ix, iy), P(ix + 20.0f, iy + 13.0f), promptColor(iconInk),
                                  2.0f * promptScale, 0, 1.4f * promptScale);
                promptDl->AddLine(P(ix + 10.0f, iy + 13.0f), P(ix + 10.0f, iy + 17.0f),
                                  promptColor(iconInk), 1.4f * promptScale);
                promptDl->AddLine(P(ix + 4.0f, iy + 17.0f), P(ix + 16.0f, iy + 17.0f),
                                  promptColor(iconInk), 1.4f * promptScale);
                }

                const auto centeredTextPos = [&](ImFont* font, float fontSize, const char* text, float localY) {
                    const ImVec2 extent = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text);
                    return ImVec2(std::round(panelMin.x + (kPromptW * promptScale - extent.x) * 0.5f),
                                  std::round(panelMin.y + localY * promptScale));
                };
                ImFont* titleFont = g_fontTitleBold ? g_fontTitleBold
                    : (g_fontSettingsBold ? g_fontSettingsBold
                    : (g_fontArtistMed ? g_fontArtistMed : ImGui::GetFont()));
                const float titleSize = titleFont->FontSize * promptScale;
                const char* titleText = downloadHint ? "Музыка всегда под рукой"
                    : (winterHint ? "С Новым годом!" : "Создать ярлык на рабочем столе?");
                const float titleLocalY = (downloadHint || winterHint) ? 54.0f : kPromptTitleY;
                promptDl->AddText(titleFont, titleSize,
                                  centeredTextPos(titleFont, titleSize, titleText, titleLocalY),
                                  promptColor(ink), titleText);
                ImFont* bodyFont = g_fontMainMed ? g_fontMainMed : (g_fontMain ? g_fontMain : ImGui::GetFont());
                const float bodySize = bodyFont->FontSize * promptScale;
                if (downloadHint) {
                    const char* bodyLines[4] = {
                        "При первом воспроизведении трек автоматически",
                        "скачивается и сохраняется на устройстве.",
                        "В дальнейшем его можно будет слушать даже",
                        "без подключения к интернету."
                    };
                    const float bodyStart = 84.0f;
                    const float lineGap = 22.0f;
                    for (int line = 0; line < 4; ++line) {
                        promptDl->AddText(bodyFont, bodySize,
                            centeredTextPos(bodyFont, bodySize, bodyLines[line], bodyStart + line * lineGap),
                            promptColor(muted), bodyLines[line]);
                    }
                } else if (winterHint) {
                    const char* bodyLines[3] = {
                        "Зимняя тема включена автоматически.",
                        "Если она не нужна, её можно выключить",
                        "в настройках → Интерфейс."
                    };
                    const float bodyStart = 84.0f;
                    const float lineGap = 22.0f;
                    for (int line = 0; line < 3; ++line) {
                        promptDl->AddText(bodyFont, bodySize,
                            centeredTextPos(bodyFont, bodySize, bodyLines[line], bodyStart + line * lineGap),
                            promptColor(muted), bodyLines[line]);
                    }
                } else {
                const char* bodyLine1 = "Создать ярлык на рабочем столе, чтобы";
                const char* bodyLine2 = "запускать плеер в один клик?";
                promptDl->AddText(bodyFont, bodySize,
                                  centeredTextPos(bodyFont, bodySize, bodyLine1, kPromptBodyY),
                                  promptColor(muted), bodyLine1);
                promptDl->AddText(bodyFont, bodySize,
                                  centeredTextPos(bodyFont, bodySize, bodyLine2, kPromptBodyY + kPromptBodyLineGap),
                                  promptColor(muted), bodyLine2);
                }

                const bool promptInteractive = g_shortcutPromptPhase == ShortcutPromptPhase::Open;
                const bool promptAcceptedVisual = !winterHint &&
                    (g_shortcutPromptPhase == ShortcutPromptPhase::Confirmed ||
                     g_shortcutPromptPhase == ShortcutPromptPhase::ClosingAccept);
                const float acceptMorph = promptAcceptedVisual
                    ? Animation::smoothStep(std::clamp(g_shortcutPromptConfirmT / 0.38f, 0.0f, 1.0f))
                    : 0.0f;
                const auto promptButton = [&](const char* id, const char* label, float localX,
                                              float localW, bool primary, bool acceptButton = false) {
                    const ImVec2 bMin = P(localX, kPromptButtonY);
                    const ImVec2 bMax = P(localX + localW, kPromptButtonY + kPromptButtonH);
                    bool hovered = false;
                    bool held = false;
                    bool pressed = false;
                    if (promptInteractive) {
                        ImGui::SetCursorScreenPos(bMin);
                        pressed = ImGui::InvisibleButton(id, ImVec2(bMax.x - bMin.x, bMax.y - bMin.y));
                        hovered = ImGui::IsItemHovered();
                        held = ImGui::IsItemActive();
                    }
                    const float buttonRounding = 12.0f * promptScale;
                    ImVec4 fill;
                    ImVec4 buttonBorder;
                    if (primary) {
                        const ImVec4 base = ImLerp(ImVec4(0.17f, 0.19f, 0.24f, 1.0f),
                            ImVec4(0.82f, 0.84f, 0.88f, 1.0f), themeEase);
                        const float idleMix = 0.25f + 0.10f * themeEase;
                        const float hoverMix = 0.37f + 0.10f * themeEase;
                        const float heldMix = 0.48f + 0.09f * themeEase;
                        fill = held ? ImLerp(base, accent4, heldMix)
                                : (hovered ? ImLerp(base, accent4, hoverMix) : ImLerp(base, accent4, idleMix));
                        buttonBorder = ImVec4(accent4.x, accent4.y, accent4.z, 0.52f + 0.08f * themeEase);
                        if (acceptButton && promptAcceptedVisual) {
                            fill = ImLerp(base, accent4, 0.25f + 0.10f * themeEase + 0.18f * acceptMorph);
                            buttonBorder = ImVec4(accent4.x, accent4.y, accent4.z,
                                0.52f + 0.08f * themeEase + 0.28f * acceptMorph - 0.16f * themeEase * acceptMorph);
                        }
                    } else {
                        const float neutralAlpha = held ? 0.24f : (hovered ? 0.17f : 0.09f);
                        const ImVec4 lightFill(0.18f, 0.22f, 0.30f, held ? 0.22f : (hovered ? 0.17f : 0.12f));
                        fill = ImLerp(ImVec4(1.0f, 1.0f, 1.0f, neutralAlpha), lightFill, themeEase);
                        const ImVec4 lightBorder(0.18f, 0.22f, 0.30f, held ? 0.32f : (hovered ? 0.26f : 0.20f));
                        buttonBorder = ImLerp(CalmGlassBorder(0.0f, 1.35f), lightBorder, themeEase);
                    }
                    if (acceptButton && promptAcceptedVisual && acceptMorph > 0.001f) {
                        const float glowSpread = (1.5f + 2.5f * acceptMorph) * promptScale;
                        promptDl->AddRectFilled(ImVec2(bMin.x - glowSpread, bMin.y - glowSpread),
                                                ImVec2(bMax.x + glowSpread, bMax.y + glowSpread),
                                                promptColor(accent4, 0.10f * acceptMorph),
                                                buttonRounding + glowSpread);
                    }
                    promptDl->AddRectFilled(bMin, bMax, promptColor(fill), buttonRounding);
                    promptDl->AddRect(bMin, bMax, promptColor(buttonBorder), buttonRounding, 0, 1.0f);
                    ImFont* buttonFont = g_fontSettingsBold ? g_fontSettingsBold
                        : (g_fontMainBold ? g_fontMainBold : ImGui::GetFont());
                    const float buttonFontSize = buttonFont->FontSize * promptScale;
                    float inkMinX = 1e30f, inkMaxX = -1e30f;
                    float inkMinY = 1e30f, inkMaxY = -1e30f;
                    float cursorX = 0.0f;
                    const float fontScale = buttonFontSize / buttonFont->FontSize;
                    const unsigned char* p = reinterpret_cast<const unsigned char*>(label);
                    while (*p) {
                        unsigned int c = *p;
                        if (c < 0x80) {
                            ++p;
                        } else if ((c & 0xE0) == 0xC0 && p[1]) {
                            c = ((c & 0x1F) << 6) | (p[1] & 0x3F);
                            p += 2;
                        } else if ((c & 0xF0) == 0xE0 && p[1] && p[2]) {
                            c = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
                            p += 3;
                        } else if ((c & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
                            c = ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
                            p += 4;
                        } else {
                            ++p;
                            continue;
                        }
                        if (c < 32) continue;
                        const ImFontGlyph* glyph = buttonFont->FindGlyph(static_cast<ImWchar>(c));
                        if (!glyph) continue;
                        if (glyph->Visible) {
                            inkMinX = (std::min)(inkMinX, cursorX + glyph->X0 * fontScale);
                            inkMaxX = (std::max)(inkMaxX, cursorX + glyph->X1 * fontScale);
                            inkMinY = (std::min)(inkMinY, glyph->Y0 * fontScale);
                            inkMaxY = (std::max)(inkMaxY, glyph->Y1 * fontScale);
                        }
                        cursorX += glyph->AdvanceX * fontScale;
                    }
                    ImVec2 textPos;
                    if (inkMinX <= inkMaxX && inkMinY <= inkMaxY) {
                        textPos = ImVec2(std::round((bMin.x + bMax.x) * 0.5f - (inkMinX + inkMaxX) * 0.5f),
                                         std::round((bMin.y + bMax.y) * 0.5f - (inkMinY + inkMaxY) * 0.5f));
                    } else {
                        const ImVec2 textSize = buttonFont->CalcTextSizeA(buttonFontSize, FLT_MAX, 0.0f, label);
                        textPos = ImVec2(std::round(bMin.x + (bMax.x - bMin.x - textSize.x) * 0.5f),
                                         std::round(bMin.y + (bMax.y - bMin.y - textSize.y) * 0.5f));
                    }
                    if (acceptButton && promptAcceptedVisual) {
                        const float labelFade = 1.0f - Animation::smoothStep(
                            std::clamp(acceptMorph / 0.55f, 0.0f, 1.0f));
                        if (labelFade > 0.001f) {
                            const ImVec2 labelPos(textPos.x, textPos.y + (1.0f - labelFade) * 4.0f * promptScale);
                            promptDl->AddText(buttonFont, buttonFontSize, labelPos,
                                              promptColor(ink, labelFade), label);
                        }
                        const float checkIn = Animation::smoothStep(
                            std::clamp((acceptMorph - 0.25f) / 0.75f, 0.0f, 1.0f));
                        if (checkIn > 0.001f) {
                            const ImVec2 c((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f);
                            const ImVec2 p0(c.x - 7.4f * promptScale, c.y + 0.4f * promptScale);
                            const ImVec2 p1(c.x - 2.0f * promptScale, c.y + 5.6f * promptScale);
                            const ImVec2 p2(c.x + 8.2f * promptScale, c.y - 5.4f * promptScale);
                            const ImU32 checkCol = promptColor(ImVec4(ink.x, ink.y, ink.z, 1.0f));
                            const float thickness = 2.4f * promptScale;
                            const float first = std::clamp(checkIn / 0.48f, 0.0f, 1.0f);
                            const float second = std::clamp((checkIn - 0.42f) / 0.58f, 0.0f, 1.0f);
                            if (second > 0.001f) {
                                const ImVec2 end(p1.x + (p2.x - p1.x) * second,
                                                 p1.y + (p2.y - p1.y) * second);
                                const ImVec2 points[3] = {p0, p1, end};
                                promptDl->AddPolyline(points, 3, checkCol, 0, thickness);
                            } else if (first > 0.001f) {
                                const ImVec2 end(p0.x + (p1.x - p0.x) * first,
                                                 p0.y + (p1.y - p0.y) * first);
                                const ImVec2 points[2] = {p0, end};
                                promptDl->AddPolyline(points, 2, checkCol, 0, thickness);
                            }
                        }
                    } else {
                        promptDl->AddText(buttonFont, buttonFontSize, textPos, promptColor(ink), label);
                    }
                    return pressed;
                };
                bool checkboxToggled = false;
                if (downloadHint || winterHint) {
                    ImFont* cbFont = g_fontLibraryToggle ? g_fontLibraryToggle
                        : (g_fontMain ? g_fontMain : bodyFont);
                    const float cbLocalX = 12.0f;
                    const float cbBox = 18.0f;
                    const float cbGap = 6.0f;
                    const float cbTextMax = 134.0f;
                    const float cbFontSize = cbFont->FontSize * promptScale;
                    const char* cbLabel = "Больше не показывать";
                    ImVec2 cbTextSize = cbFont->CalcTextSizeA(cbFontSize, FLT_MAX, 0.0f, cbLabel);
                    const float cbLocalY = kPromptButtonY + (kPromptButtonH - cbBox) * 0.5f;
                    const ImVec2 cbMin = P(cbLocalX, cbLocalY);
                    const ImVec2 cbMax = P(cbLocalX + cbBox, cbLocalY + cbBox);
                    const float cbRounding = 5.0f * promptScale;
                    bool cbHovered = false;
                    if (promptInteractive) {
                        ImGui::SetCursorScreenPos(P(cbLocalX - 4.0f, kPromptButtonY));
                        ImGui::InvisibleButton("##PromptDontShow", ImVec2((cbBox + cbGap + cbTextMax + 8.0f) * promptScale,
                                                                           kPromptButtonH * promptScale));
                        cbHovered = ImGui::IsItemHovered();
                        if (ImGui::IsItemClicked()) checkboxToggled = true;
                    }
                    const bool cbChecked = downloadHint ? g_firstDownloadPromptChecked : g_winterWelcomeChecked;
                    if (cbChecked) {
                        promptDl->AddRectFilled(cbMin, cbMax, promptColor(accent4, 0.88f), cbRounding);
                        const ImVec2 c((cbMin.x + cbMax.x) * 0.5f, (cbMin.y + cbMax.y) * 0.5f);
                        const ImVec2 p0(c.x - 4.2f * promptScale, c.y + 0.4f * promptScale);
                        const ImVec2 p1(c.x - 1.1f * promptScale, c.y + 3.4f * promptScale);
                        const ImVec2 p2(c.x + 4.6f * promptScale, c.y - 3.2f * promptScale);
                        const ImU32 checkCol = promptColor(ImVec4(0.98f, 0.99f, 1.0f, 1.0f));
                        const ImVec2 pts[3] = {p0, p1, p2};
                        promptDl->AddPolyline(pts, 3, checkCol, 0, 2.0f * promptScale);
                    } else {
                        ImVec4 cbFill = cbHovered ? ImVec4(1.0f, 1.0f, 1.0f, 0.22f)
                                                  : ImVec4(1.0f, 1.0f, 1.0f, 0.11f);
                        cbFill = ImLerp(cbFill, ImVec4(0.12f, 0.15f, 0.22f, cbHovered ? 0.20f : 0.12f), themeEase);
                        promptDl->AddRectFilled(cbMin, cbMax, promptColor(cbFill), cbRounding);
                        promptDl->AddRect(cbMin, cbMax, promptColor(ImLerp(CalmGlassBorder(0.0f, 2.7f),
                                                                          ImVec4(0.16f, 0.20f, 0.28f, 0.42f), themeEase)),
                                          cbRounding, 0, 1.1f * promptScale);
                    }
                    float cbInkMinY = 1e30f;
                    float cbInkMaxY = -1e30f;
                    const float cbFontScale = cbFontSize / cbFont->FontSize;
                    const unsigned char* cbP = reinterpret_cast<const unsigned char*>(cbLabel);
                    while (*cbP) {
                        unsigned int c = *cbP;
                        if (c < 0x80) {
                            ++cbP;
                        } else if ((c & 0xE0) == 0xC0 && cbP[1]) {
                            c = ((c & 0x1F) << 6) | (cbP[1] & 0x3F);
                            cbP += 2;
                        } else if ((c & 0xF0) == 0xE0 && cbP[1] && cbP[2]) {
                            c = ((c & 0x0F) << 12) | ((cbP[1] & 0x3F) << 6) | (cbP[2] & 0x3F);
                            cbP += 3;
                        } else if ((c & 0xF8) == 0xF0 && cbP[1] && cbP[2] && cbP[3]) {
                            c = ((c & 0x07) << 18) | ((cbP[1] & 0x3F) << 12) |
                                ((cbP[2] & 0x3F) << 6) | (cbP[3] & 0x3F);
                            cbP += 4;
                        } else {
                            ++cbP;
                            continue;
                        }
                        if (c < 32) continue;
                        const ImFontGlyph* glyph = cbFont->FindGlyph(static_cast<ImWchar>(c));
                        if (glyph && glyph->Visible) {
                            cbInkMinY = (std::min)(cbInkMinY, glyph->Y0 * cbFontScale);
                            cbInkMaxY = (std::max)(cbInkMaxY, glyph->Y1 * cbFontScale);
                        }
                    }
                    const float cbCenterY = (cbMin.y + cbMax.y) * 0.5f;
                    const float cbTextY = (cbInkMinY <= cbInkMaxY)
                        ? std::round(cbCenterY - (cbInkMinY + cbInkMaxY) * 0.5f)
                        : std::round(cbCenterY - cbTextSize.y * 0.5f);
                    const ImVec2 cbTextPos(std::round(cbMax.x + cbGap * promptScale), cbTextY);
                    const ImVec4 cbTextColor = cbHovered ? ink : ImLerp(muted, ink, 0.55f);
                    promptDl->AddText(cbFont, cbFontSize, cbTextPos,
                                      promptColor(cbTextColor), cbLabel);
                }
                const bool singleActionPrompt = downloadHint || winterHint;
                const bool remindPressed = singleActionPrompt ? false
                    : promptButton("##PromptRemindLater", "Напомнить позже",
                                   kPromptRemindX, kPromptRemindW, false);
                const bool acceptPressed = promptButton("##PromptAccept", "Хорошо",
                                                        singleActionPrompt ? (kPromptW - kPromptAcceptW) * 0.5f : kPromptAcceptX,
                                                        kPromptAcceptW, true, true);
                promptDl->PopClipRect();
                ImGui::End();
                ImGui::PopStyleColor();
                ImGui::PopStyleVar(2);

                if (downloadHint || winterHint) {
                    if (checkboxToggled) {
                        if (downloadHint) g_firstDownloadPromptChecked = !g_firstDownloadPromptChecked;
                        else g_winterWelcomeChecked = !g_winterWelcomeChecked;
                    }
                    if (promptInteractive && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                        if (winterHint) {
                            if (g_winterWelcomeChecked) {
                                g_winterWelcomeDontShow = true;
                                saveSettingsToDisk(audio);
                            }
                        } else {
                            g_firstDownloadPendingVkId.clear();
                            g_firstDownloadModalRequested = false;
                        }
                        g_shortcutPromptPhase = ShortcutPromptPhase::ClosingAccept;
                        g_shortcutPromptCloseT = 0.0f;
                        g_shortcutPromptConfirmT = 0.0f;
                        lastActiveTime = now;
                    }
                }
                if (acceptPressed) {
                    if (winterHint) {
                        if (g_winterWelcomeChecked) {
                            g_winterWelcomeDontShow = true;
                            saveSettingsToDisk(audio);
                        }
                        g_shortcutPromptPhase = ShortcutPromptPhase::ClosingAccept;
                        g_shortcutPromptConfirmT = 0.0f;
                        g_shortcutPromptCloseT = 0.0f;
                        lastActiveTime = now;
                    } else if (downloadHint) {
                        if (g_firstDownloadPromptChecked) {
                            g_dontShowFirstDownloadHint = true;
                            saveSettingsToDisk(audio);
                        }
                        const std::string pendingVkId = g_firstDownloadPendingVkId;
                        const VkPlayReason pendingReason = g_firstDownloadPendingReason;
                        g_firstDownloadPendingVkId.clear();
                        g_shortcutPromptPhase = ShortcutPromptPhase::Confirmed;
                        g_shortcutPromptConfirmT = 0.0f;
                        g_shortcutPromptCloseT = 0.0f;
                        if (!pendingVkId.empty()) {
                            const int pendingVk = ShelfSystem::vkIndexForId(pendingVkId);
                            if (pendingVk >= 0) startVkPlayByIndex(pendingVk, pendingReason);
                        }
                        lastActiveTime = now;
                    } else if (createJewelFlowDesktopShortcut()) {
                        g_desktopShortcutPromptNextAt = 0;
                        saveSettingsToDisk(audio);
                        g_shortcutPromptPhase = ShortcutPromptPhase::Confirmed;
                        g_shortcutPromptConfirmT = 0.0f;
                        g_shortcutPromptCloseT = 0.0f;
                    } else {
                        showNotice("Не удалось создать ярлык на рабочем столе");
                    }
                    lastActiveTime = now;
                } else if (remindPressed && !singleActionPrompt) {
                    g_desktopShortcutPromptNextAt =
                        static_cast<long long>(std::time(nullptr)) + 7LL * 24LL * 60LL * 60LL;
                    saveSettingsToDisk(audio);
                    g_shortcutPromptPhase = ShortcutPromptPhase::ClosingRemind;
                    g_shortcutPromptCloseT = 0.0f;
                    g_shortcutPromptConfirmT = 0.0f;
                    lastActiveTime = now;
                }
            }
        }

        // Красивое размытие фона под редактором вместо стандартного затемнения.
        // Сначала выясняем, получится ли подготовить blur-текстуры, чтобы не
        // оставить фон без затемнения и без размытия.
        const bool editorGlassActive = g_showTrackEditor && !g_editorForegroundDrawLists.empty() &&
                                       g_screenBlur.ensure(w, h);
        const bool settingsGlassActive = settingsStable && !g_settingsForegroundDrawLists.empty() && g_screenBlur.ensure(w, h);
        ImGui::Render();

        const auto renderInterface = [&](ImDrawData* data) {
            RenderProfiler::Scope timing(renderProfiler, RenderStage::Interface);
            ImGui_ImplOpenGL3_RenderDrawData(data);
            if (renderProfiler) {
                const auto& stats = ImGuiGLCounters::last;
                renderProfiler->addSubmitted(stats.drawCalls, stats.triangles,
                                             stats.textureBinds, stats.textureBindSkips);
            }
        };

        ImDrawData* mainDrawData = ImGui::GetDrawData();
        int foregroundStart = mainDrawData->CmdListsCount;
        for (int i = 0; i < mainDrawData->CmdListsCount; ++i) {
            ImDrawList* list = mainDrawData->CmdLists[i];
            if (std::find(g_editorForegroundDrawLists.begin(), g_editorForegroundDrawLists.end(), list) !=
                    g_editorForegroundDrawLists.end() ||
                std::find(g_settingsForegroundDrawLists.begin(), g_settingsForegroundDrawLists.end(), list) !=
                    g_settingsForegroundDrawLists.end()) {
                foregroundStart = (std::min)(foregroundStart, i);
            }
        }

        if (foregroundStart < mainDrawData->CmdListsCount &&
            (editorGlassActive || settingsGlassActive || editorFinishedClosing)) {
            ImDrawData backgroundData;
            backgroundData.Valid = true;
            backgroundData.DisplayPos = mainDrawData->DisplayPos;
            backgroundData.DisplaySize = mainDrawData->DisplaySize;
            backgroundData.FramebufferScale = mainDrawData->FramebufferScale;
            backgroundData.OwnerViewport = mainDrawData->OwnerViewport;
            if (!reuseBackdrop || editorFinishedClosing) {
                for (int i = 0; i < foregroundStart; ++i) {
                    backgroundData.AddDrawList(mainDrawData->CmdLists[i]);
                }
            }

            if (editorFinishedClosing) {
                if (reuseBackdrop) renderShelf();
                g_screenBlur.reusable = false;
                // Последний кадр закрытия: редактор уже не рисуем, сразу показываем чёткий фон.
                if (backgroundData.CmdListsCount > 0) {
                    renderInterface(&backgroundData);
                }
            } else {
                ImDrawData foregroundData;
                foregroundData.Valid = true;
                foregroundData.DisplayPos = mainDrawData->DisplayPos;
                foregroundData.DisplaySize = mainDrawData->DisplaySize;
                foregroundData.FramebufferScale = mainDrawData->FramebufferScale;
                foregroundData.OwnerViewport = mainDrawData->OwnerViewport;
                for (int i = foregroundStart; i < mainDrawData->CmdListsCount; ++i) {
                    foregroundData.AddDrawList(mainDrawData->CmdLists[i]);
                }

                if (!reuseBackdrop) {
                    if (backgroundData.CmdListsCount > 0) {
                        renderInterface(&backgroundData);
                    }
                    {
                        RenderProfiler::Scope timing(renderProfiler, RenderStage::Blur);
                        g_screenBlur.capture(true);
                    }
                    g_screenBlur.reusable = stableBackdrop && !g_editorClosing;
                    g_screenBlur.activeTrack = g_activePlayingTrack;
                    g_screenBlur.playing = audio.isPlaying();
                    g_screenBlur.antialiasing = renderer.getAAMode();
                    g_screenBlur.reflections = renderer.isReflectionsEnabled();
                    g_screenBlur.coverRevision = activeCoverRevision;
                    g_screenBlur.badgeRevision = activeBadgeRevision;
                } else {
                    RenderProfiler::Scope timing(renderProfiler, RenderStage::Blur);
                    g_screenBlur.presentSharp();
                }
                if (foregroundData.CmdListsCount > 0) {
                    renderInterface(&foregroundData);
                }
            }
        } else {
            if (reuseBackdrop) renderShelf();
            g_screenBlur.reusable = false;
            renderInterface(mainDrawData);
        }

        if (editorFinishedClosing) {
            g_showTrackEditor = false;
            g_editorClosing = false;
            g_editorAnim = 0.0f;
        }
        if (winterOverlayMode && WinterEffects::instance().renderForegroundSnow(w, h) && renderProfiler) {
            renderProfiler->draw(160);
        }

        if (renderProfiler) {
            renderProfiler->endFrame();
            // Framebuffers, ScreenBlur, cover textures/placeholders, R8 badge mip chains,
            // ImGui font atlas and the 64x64 lyrics backdrop texture.
            constexpr size_t badgeBytes = static_cast<size_t>(458727); // 1024x336 R8 mip chain
            constexpr size_t placeholderBytes = static_cast<size_t>(349524); // 256x256 RGBA8 mip chain
            constexpr int kCoverPlaceholders = static_cast<int>(CoverTextureCache::kPlaceholderCount);
            const size_t fontBytes = static_cast<size_t>(io.Fonts->TexWidth) *
                                     static_cast<size_t>(io.Fonts->TexHeight) * 4u;
            const size_t lyricsBackdropBytes = lyricsBackdropTextureBytes();
            const size_t graphicsBytes = renderer.framebufferBytes() + g_screenBlur.bytes() +
                                         g_coverTextures.textureBytesInUse() +
                                         g_yandexThumbnails.textureBytesInUse() +
                                         static_cast<size_t>(kCoverPlaceholders) * placeholderBytes +
                                         g_texOrder.size() * badgeBytes +
                                         fontBytes + lyricsBackdropBytes;
            g_graphicsCacheMiB = static_cast<float>(graphicsBytes) / (1024.0f * 1024.0f);
        }
        g_activeRenderProfiler = nullptr;
        if (g_showDebugOverlay && g_renderProfiler.hasGpuSample()) {
            const uint64_t serial = g_renderProfiler.sampleSerial();
            if (serial != g_lastGpuSampleSerial) {
                g_lastGpuSampleSerial = serial;
                float sum = 0.0f;
                for (float v : g_renderProfiler.gpuMs()) sum += v;
                if (sum > 0.0f) {
                    g_gpuTimings.add(sum);
                    g_gpuSampleAvgMs = g_gpuSampleAvgMs <= 0.0f ? sum : (g_gpuSampleAvgMs * 0.8f + sum * 0.2f);
                }
            }
        }

        if (g_showDebugOverlay) {
            if (!wasMeasuring) {
                g_frameIntervals.reset();
                g_cpuTimings.reset();
                g_gpuTimings.reset();
                lastPresentedFrameStart = 0.0;
                g_lastTelemetrySampleTime = now;
                g_telemetryFrameCounter = 0;
                g_lastGpuSampleSerial = 0;
                g_gpuSampleAvgMs = 0.0f;
                g_prevWallTime = 0;
            }
            if (lastPresentedFrameStart == 0.0) {
                g_frameIntervals.reset();
                g_cpuTimings.reset();
                g_gpuTimings.reset();
            } else {
                g_frameIntervals.add(static_cast<float>(frameStart - lastPresentedFrameStart) * 1000.0f);
            }
            lastPresentedFrameStart = frameStart;
            previousFrameRate = frameRate;
            g_cpuTimings.add(static_cast<float>(glfwGetTime() - frameStart) * 1000.0f);
            ++g_telemetryFrameCounter;
        }
        wasMeasuring = g_showDebugOverlay || AppTelemetry::instance().enabled();
        if (!windowShown) {
            windowShown = true;
            ShelfSystem::armStartupAutoSync(0.35);
            g_windowOccluded = false;
            g_lastOcclusionCheckTime = 0.0;
            glfwShowWindow(window);
            AppTelemetry::instance().event("window_shown");
            if (!startupNotice.empty()) showNotice(startupNotice);
        }
        const double frameWorkEnd = glfwGetTime();
        const double workDuration = std::max(0.0, frameWorkEnd - frameWorkStartTime);
        frameWorkEstimateSec = frameWorkEstimateSec * 0.9 + workDuration * 0.1;
        frameWorkEstimateSec = std::clamp(frameWorkEstimateSec, 0.0005, 0.05);
        if (currentSwapTarget > 0.0) {
            const double preSwapNow = glfwGetTime();
            if (currentSwapTarget - preSwapNow > 0.00015) {
                const FrameWaitResult swapWait = frameTimer.waitUntil(currentSwapTarget, false);
                lastTimerLatenessMs = std::max(lastTimerLatenessMs, swapWait.latenessSeconds * 1000.0);
            }
        }
        const double swapStart = glfwGetTime();
        lastPresentTime = swapStart;
        glfwSwapBuffers(window);
        const double swapEnd = glfwGetTime();
        if (nextPacedSwapPhase <= 0.0) {
            nextPacedSwapPhase = swapStart + 1.0 / std::max(1.0, lastTargetFps);
            lastPacedPeriod = 1.0 / std::max(1.0, lastTargetFps);
        }
        if (lastSwapEndTime > 0.0 && lastSwapFrameActive && pacingMode == FramePacing::Mode::Active)
            previousPresentInterval = swapEnd - lastSwapEndTime;
        else
            previousPresentInterval = 0.0;
        lastSwapEndTime = swapEnd;
        lastSwapFrameActive = pacingMode == FramePacing::Mode::Active;
        lastLoopFrameStart = frameStart;

        // Independent diagnostics: retained across FPS-mode changes, gated by
        // F3 or the telemetry CSV sink, and kept out of the normal frame path.
        const bool diagActive = g_showDebugOverlay || AppTelemetry::instance().enabled();
        const double frameIntervalMs = previousPresentInterval * 1000.0;
        const double frameCpuMs = std::max(0.0, frameWorkEnd - frameWorkStartTime) * 1000.0;
        double frameGpuMs = -1.0;
        if (telemetryProfilerActive && g_renderProfiler.hasGpuSample()) {
            frameGpuMs = 0.0;
            for (float v : g_renderProfiler.gpuMs()) frameGpuMs += static_cast<double>(v);
        }
        const double frameSwapMs = (swapEnd - swapStart) * 1000.0;
        const double frameInputMs = frameInputTime > 0.0 ? (swapEnd - frameInputTime) * 1000.0 : -1.0;
        const double framePeriodMs = 1000.0 / std::max(1.0, targetFps);
        const bool frameIsDrop = previousPresentInterval > 0.0 &&
                                 frameIntervalMs > framePeriodMs * 1.5 + 0.25;
        if (diagActive) {
            if (!diagnosticsPrevActive) {
                g_frameDiagnostics.reset();
                g_lastDiagSummaryTime = swapEnd - 0.5;
            }
            FrameDiagnosticSample sample;
            sample.intervalMs = frameIntervalMs;
            sample.cpuMs = frameCpuMs;
            sample.gpuMs = frameGpuMs;
            sample.swapMs = frameSwapMs;
            sample.timerLateMs = lastTimerLatenessMs;
            sample.inputLatencyMs = frameInputMs;
            sample.targetFps = targetFps;
            sample.activeMode = pacingMode == FramePacing::Mode::Active;
            sample.modeId = static_cast<int>(pacingMode);
            g_frameDiagnostics.record(sample);
            if (swapEnd - g_lastDiagSummaryTime >= (g_showDebugOverlay ? 0.45 : 1.0)) {
                const auto& sum = g_frameDiagnostics.summarize();
                if (AppTelemetry::instance().enabled()) {
                    char summary[1024];
                    std::snprintf(
                        summary, sizeof(summary),
                        "frames=%llu;active=%llu;economy=%llu;modes=%llu/%llu/%llu/%llu;"
                        "p50=%.3f;p95=%.3f;p99=%.3f;p999=%.3f;low1_fps=%.2f;low01_fps=%.2f;"
                        "avg_cpu=%.3f;avg_gpu=%.3f;avg_swap=%.3f;avg_timer_late=%.3f;avg_input=%.3f;"
                        "drops=%llu;intentional_economy=%llu;missed=%llu;transitions=%llu;"
                        "gt8_33=%llu;gt12=%llu;gt16_67=%llu;gt25=%llu;gt33_33=%llu;gt50=%llu",
                        static_cast<unsigned long long>(sum.frames),
                        static_cast<unsigned long long>(sum.activeFrames),
                        static_cast<unsigned long long>(sum.economyFrames),
                        static_cast<unsigned long long>(sum.modeFrames[0]),
                        static_cast<unsigned long long>(sum.modeFrames[1]),
                        static_cast<unsigned long long>(sum.modeFrames[2]),
                        static_cast<unsigned long long>(sum.modeFrames[3]),
                        sum.p50, sum.p95, sum.p99, sum.p999, sum.low1Fps, sum.low01Fps,
                        sum.avgCpuMs, sum.avgGpuMs, sum.avgSwapMs, sum.avgTimerLateMs, sum.avgInputLatencyMs,
                        static_cast<unsigned long long>(sum.realDropFrames),
                        static_cast<unsigned long long>(sum.economyFrames),
                        static_cast<unsigned long long>(sum.missedTargetFrames),
                        static_cast<unsigned long long>(sum.transitions),
                        static_cast<unsigned long long>(sum.over8_33),
                        static_cast<unsigned long long>(sum.over12),
                        static_cast<unsigned long long>(sum.over16_67),
                        static_cast<unsigned long long>(sum.over25),
                        static_cast<unsigned long long>(sum.over33_33),
                        static_cast<unsigned long long>(sum.over50));
                    AppTelemetry::instance().diag(summary);
                }
                g_lastDiagSummaryTime = swapEnd;
            }
        }
        diagnosticsPrevActive = diagActive;

        char frameExtra[640];
        std::snprintf(frameExtra, sizeof(frameExtra),
                      "target_fps=%.2f;mode=%d;cpu_frame_ms=%.3f;gpu_frame_ms=%.3f;"
                      "swap_ms=%.3f;timer_late_ms=%.3f;input_ms=%.3f;residual_ms=%.3f;drop=%d;"
                      "backdrop_cached=%d",
                      targetFps, static_cast<int>(pacingMode), frameCpuMs, frameGpuMs,
                      frameSwapMs, lastTimerLatenessMs, frameInputMs,
                      frameCpuMs + frameSwapMs, frameIsDrop ? 1 : 0,
                      g_renderProfiler.lastCounters().backdropCached ? 1 : 0);
        AppTelemetry::instance().frame(
            static_cast<int>(std::lround(targetFps)), vkShelfActive, overviewActive, shelfScrollVelocity, audio.isPlaying(), static_cast<double>(audio.getPlaybackPosition()),
            &g_renderProfiler, telemetryProfilerActive,
            g_coverTextures.textureBytesInUse() + g_yandexThumbnails.textureBytesInUse() +
                ShelfSystem::vkCoverBytesInUse(),
            frameExtra);

        // Периодический расчет метрик для дебаг-монитора (каждые ~0.45 сек, точно как частота обновления Диспетчера задач)
        double telemetryDt = now - g_lastTelemetrySampleTime;
        if (g_showDebugOverlay && telemetryDt >= 0.45 && g_telemetryFrameCounter > 0) {
            g_frameIntervals.update();
            g_cpuTimings.update();
            g_gpuTimings.update();
            // 1. Кадровая частота
            g_telemetryFps = static_cast<float>(g_telemetryFrameCounter / telemetryDt);
            g_telemetryFrameMs = static_cast<float>((telemetryDt / g_telemetryFrameCounter) * 1000.0);
            g_telemetryFrameCounter = 0;

            // 2. Нагрузка ГПУ (процент времени, когда 3D кремний GPU выполнял команды процесса)
            if (g_telemetryFrameMs > 0.001f) {
                double gpuPct = (static_cast<double>(g_gpuSampleAvgMs) / g_telemetryFrameMs) * 100.0;
                g_telemetryGpuPercent = static_cast<float>(std::clamp(gpuPct, 0.0, 100.0));
            }

            // 3. Нагрузка ЦПУ (официальная формула Windows Диспетчера задач: deltaProc / (deltaWall * cores))
            FILETIME ftCreation, ftExit, ftKernel, ftUser, ftNow;
            if (GetProcessTimes(GetCurrentProcess(), &ftCreation, &ftExit, &ftKernel, &ftUser)) {
                GetSystemTimeAsFileTime(&ftNow);
                uint64_t curProcTime = fileTimeToUint64(ftKernel) + fileTimeToUint64(ftUser);
                uint64_t curWallTime = fileTimeToUint64(ftNow);

                if (g_prevWallTime > 0 && curWallTime > g_prevWallTime) {
                    uint64_t deltaProc = curProcTime - g_prevProcTime;
                    uint64_t deltaWall = curWallTime - g_prevWallTime;
                    if (deltaWall > 0 && g_numLogicalCores > 0) {
                        double cpuPct = (static_cast<double>(deltaProc) / static_cast<double>(deltaWall * g_numLogicalCores)) * 100.0;
                        g_telemetryCpuPercent = static_cast<float>(std::clamp(cpuPct, 0.0, 100.0));
                    }
                }
                g_prevProcTime = curProcTime;
                g_prevWallTime = curWallTime;
            }

            // 4. Память (Working Set / Рабочий набор процесса в ОЗУ)
            PROCESS_MEMORY_COUNTERS_EX pmc;
            if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
                g_telemetryRamMb = static_cast<float>(pmc.WorkingSetSize) / (1024.0f * 1024.0f);
            }

            g_lastTelemetrySampleTime = now;
        }

    }

    AppTelemetry::instance().event("exit");
    AppTelemetry::instance().flush();
    removeTrayIcon();
    destroyTrayIconHandle();
    glfwHideWindow(window);

    if (g_playlistSaveAt > 0.0) savePlaylistToDisk();
    g_playlistWriter.finish();
    saveSettingsToDisk(audio);

    if (g_editorWriteJob) {
        stopPlayback(audio);
        while (!audio.fileLoaderIdle()) Sleep(5);
        std::exchange(g_editorWriteJob, std::function<void()>{})();
        bool editorBusy = false;
        {
            std::lock_guard<std::mutex> lock(g_editorMutex);
            editorBusy = g_editorBusy;
        }
        if (editorBusy) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (std::chrono::steady_clock::now() < deadline) {
                {
                    std::lock_guard<std::mutex> lock(g_editorMutex);
                    if (!g_editorBusy) break;
                }
                Sleep(10);
            }
        }
    }

    cleanupEditorThreads();
    clearEditorCoverPreview();
    g_renderProfiler.shutdown();
    ShelfSystem::shutdown();
    g_coverTextures.shutdown();
    g_yandexThumbnails.shutdown();
    g_shelfAudio = nullptr;

    for (auto& track : g_playlist) {
        MetadataParser::cleanup(track);
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    SmtcManager::instance().shutdown();
    g_lyricsFetcher.requestStop(); g_coverFetcher.requestStop();
    YandexMusicManager::instance().shutdown();

    // Освобождаем GL-ресурсы рендера, пока контекст OpenGL ещё жив.
    WinterEffects::instance().shutdown();
    g_screenBlur.destroy();
    renderer.shutdown();

    glfwTerminate();
    timeEndPeriod(1);
    CoUninitialize();
    return 0;
}

// Точка входа — main(). /ENTRY:mainCRTStartup задан в CMakeLists.txt,
// поэтому дублирующие WinMain/wWinMain не нужны.
