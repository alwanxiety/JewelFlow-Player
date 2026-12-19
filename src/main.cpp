#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <shlobj.h>
#include <shellapi.h>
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
#include <functional>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <future>
#include <stdexcept>
#include <utility>

#include "AudioEngine.hpp"
#include "Animation.hpp"
#include "Metadata.hpp"
#include "LibraryLoader.hpp"
#include "LyricsFetcher.hpp"
#include "LyricsLayout.hpp"
#include "CoverFetcher.hpp"
#include "CoverTextureCache.hpp"
#include "Renderer.hpp"
#include "RenderProfiler.hpp"
#include "SmtcManager.hpp"
#include "YandexMusicManager.hpp"
#include "Logger.hpp"

namespace fs = std::filesystem;

#ifndef JEWELFLOW_VERSION
#define JEWELFLOW_VERSION "1.3.0"
#endif

static bool g_focusSearchInput = false;
static bool g_showHotkeysDialog = false;
static bool g_showYmAuthModal = false;
static char g_ymTokenInput[4096] = {0};
static std::string g_ymLastSearchQuery;
static std::string g_ymSubmittedQuery;
static bool g_onlineSearchDismissed = false;
static double g_ymLastSearchTypingTime = 0.0;

// ------------------ РЕДАКТОР ТРЕКА (ОБЛОЖКА / ТЕКСТ) ------------------
static bool g_showTrackEditor = false;
static int g_trackEditorIndex = -1;
static char g_editorUrl[2048] = {0};
static char g_editorLyrics[65536] = {0};
static std::wstring g_editorCoverPath;
static GLuint g_editorCoverTex = 0;
static int g_editorCoverW = 0;
static int g_editorCoverH = 0;
static std::mutex g_editorMutex;
static bool g_editorBusy = false;
static bool g_editorStatusOk = true;
static std::string g_editorStatus;
static bool g_editorFetchDone = false;
static std::vector<ImDrawList*> g_editorForegroundDrawLists;
static std::string g_editorFetchedLyrics;
static LyricsResult g_editorFetchedResult;
static LyricsResult g_editorFetchedResultPending;
static std::thread g_editorFetchThread;
static bool g_editorCoverApplyPending = false;
static std::wstring g_editorCoverApplyPath;
static int g_editorCoverApplyIndex = -1;
static std::wstring g_editorCoverApplyTrackPath;
static int g_editorFetchDoneTrack = -1;
static std::string g_editorFetchedDisplay;
static bool g_editorLyricsApplyPending = false;
static int g_editorLyricsApplyIndex = -1;
static std::wstring g_editorLyricsApplyTrackPath;
static bool g_editorLyricsApplyHasText = false;
// Плавное появление/исчезновение окна редактора.
static float g_editorAnim = 0.0f;
static bool g_editorClosing = false;
// Временная остановка воспроизведения на время записи тегов: файл нельзя
// заменить, пока плеер держит его открытым. После записи вернём трек и позицию.
static bool g_editorResumePending = false;
static int g_editorResumeTrack = -1;
static float g_editorResumePos = 0.0f;
static bool g_editorResumePaused = false;
static std::wstring g_editorWritePath;
static std::function<void()> g_editorWriteJob;

static constexpr float kSpacing = 0.21f;
static constexpr float kShelfStartX = -1.20f;
static constexpr size_t kMaxCachedBadges = 48;
static constexpr int kMaxBadgeUploadsPerFrame = 4;

static std::vector<TrackData> g_playlist;
static std::vector<float> g_hoverWeights;
// Индексы треков, у которых hover-вес сейчас анимируется (обычно 1-3 штуки).
static std::vector<int> g_activeHover;
static int g_lastHoverIndex = -1;
static std::vector<int> g_visibleIndices;
static std::deque<std::wstring> g_pendingLoadQueue;
static std::unordered_map<std::wstring, int> g_trackPaths; // -1 while metadata is loading.
static std::unordered_map<std::string, int> g_yandexTrackIndices;
static std::unordered_map<std::wstring, YmCompletedDownload> g_waitingDownloads;
struct DownloadArrival {
    std::wstring path;
    ImVec2 origin;
    double started;
};
static std::unordered_map<std::string, ImVec2> g_downloadOrigins;
static std::vector<DownloadArrival> g_downloadArrivals;
static LibraryLoader g_libraryLoader;
static PlaylistWriter g_playlistWriter;
static double g_playlistSaveAt = 0.0;
static CoverTextureCache g_coverTextures;
// Очередь индексов треков с текстурой подписи.
static std::deque<int> g_texOrder;
static uint64_t g_badgeRevision = 0;
// Параллельно g_playlist: 1 = текстуры трека уже учтены в g_texOrder.
static std::vector<uint8_t> g_texTracked;
// Generation-метки видимого набора: без аллокаций unordered_set каждый кадр.
static std::vector<uint32_t> g_keepStamp;
static uint32_t g_keepGen = 0;
static int g_pendingRestoreTrack = -1;
static std::wstring g_pendingRestorePath;
static bool g_hasSavedTrackPath = false;
static bool g_searchDirty = true;

static int g_selectedTrack = -1;
static int g_activePlayingTrack = -1;
struct PendingPlayback {
    std::wstring path;
    bool paused = false;
    bool crossfade = true;
    bool stopOnFailure = false;
    float seekSeconds = 0.0f;
    bool inspect = false;
};
static PendingPlayback g_pendingPlayback;
static float g_shelfScroll = 0.0f;
static float g_targetScroll = 0.0f;
static bool g_isShuffle = false;
static char g_searchQuery[256] = {0};
static std::string g_lastSearchQuery;
static std::wstring g_localSearchKey;

enum class SearchSource {
    Local,
    Yandex,
    SoundCloud
};
static SearchSource g_searchSource = SearchSource::Local;
static SearchSource g_lastSearchSource = SearchSource::Local;
static CoverTextureCache g_yandexThumbnails([](const std::wstring& key) {
    const auto path = key.starts_with(L"ym:") ? YandexMusicManager::instance().fetchThumbnailPath(key.substr(3)) : key;
    return path.empty() ? PreparedCover{} : MetadataParser::prepareCoverFromFile(path, false, 128);
}, 8 * 1024 * 1024);

static void resetYandexSearch() {
    g_ymLastSearchQuery.clear();
    g_ymSubmittedQuery.clear();
    YandexMusicManager::instance().clearSearchResults();
}

static void submitYandexSearch() {
    g_ymLastSearchQuery = g_searchQuery;
    g_onlineSearchDismissed = false;
    g_ymSubmittedQuery = g_searchQuery;
    YandexMusicManager::instance().searchAsync(g_ymSubmittedQuery, g_searchSource == SearchSource::SoundCloud);
}

// Состояние 3D-разворота бокса задней стороной (режим Lyrics / Караоке)
static bool g_lyricsInspectMode = false;
static int g_annotationActiveLine = -1;
static ImVec2 g_annotationCardRectMin(0.0f, 0.0f);
static ImVec2 g_annotationCardRectMax(0.0f, 0.0f);
static bool g_annotationCardRectValid = false;
static ImVec2 g_annotationAnchor(0.0f, 0.0f);
static bool g_annotationAnchorValid = false;
static double g_annotationHoverTime = 0.0;
static float g_annotationCardAnim = 0.0f;
static bool g_annotationCardHasSnapshot = false;
static std::vector<LyricAnnotation> g_annotationCardSnapshot;
static bool g_annotationCardAnyVerified = false;
static bool g_inspectShowFront = false;
static float g_inspectProgress = 0.0f;
static float g_inspectFrontFlip = 0.0f;
static double g_lastScrollTime = 0.0;
static AAMode g_savedAAMode = AAMode::MSAA;
static bool g_savedReflections = true;
static bool g_savedParallax = false;
static bool g_lightTheme = false;
static bool g_sortShelfByArtist = false;
static bool g_boldInterfaceFont = false;
static int g_monitorRefreshRate = 60;

// ------------------ ДЕБАГ-МОНИТОР ПРОИЗВОДИТЕЛЬНОСТИ (F3) ------------------
static bool g_showDebugOverlay = false;
static RenderProfiler g_renderProfiler;
static float g_graphicsCacheMiB = 0.0f;
static bool g_debugOverlayFirstOpen = true;

// Read completed GPU timers without waiting on an in-flight frame.
static constexpr int kGpuQueryCount = 8;
static GLuint g_gpuQueries[kGpuQueryCount] = {0};
static bool g_gpuQueryInFlight[kGpuQueryCount] = {false};
static int g_gpuQueryWriteIdx = 0;
static bool g_gpuQueriesInitialized = false;
static uint64_t g_accumGpuTimeNs = 0;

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

static inline uint64_t fileTimeToUint64(const FILETIME& ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return u.QuadPart;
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

static std::string AppGetClipboardUtf8Clean() {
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

static ImFont* g_fontMain = nullptr;
static ImFont* g_fontMainBold = nullptr;
static ImFont* g_fontSettingsBold = nullptr;
static ImFont* g_fontLibraryToggle = nullptr;
static ImFont* g_fontLibraryToggleBold = nullptr;
static ImFont* g_fontUiSmallBold = nullptr;
static ImFont* g_fontUiBadge = nullptr;
static ImFont* g_fontTitleBold = nullptr;
static ImFont* g_fontArtistMedium = nullptr;
static ImFont* g_fontLyricsRegular = nullptr;
static ImFont* g_fontLyricsRegularBold = nullptr;

// Респонсивные шрифты для Fullscreen 1080p (Medium) и Fullscreen 1440p / 4K (Large)
static ImFont* g_fontMainMed = nullptr;
static ImFont* g_fontTitleMed = nullptr;
static ImFont* g_fontArtistMed = nullptr;
static ImFont* g_fontLyricsMed = nullptr;
static ImFont* g_fontLyricsMedBold = nullptr;

static ImFont* g_fontMainLarge = nullptr;
static ImFont* g_fontTitleLarge = nullptr;
static ImFont* g_fontArtistLarge = nullptr;
static ImFont* g_fontLyricsLarge = nullptr;
static ImFont* g_fontLyricsLargeBold = nullptr;
static ImFont* g_fontLyricsActiveRegular = nullptr;
static ImFont* g_fontLyricsActiveRegularBold = nullptr;
static ImFont* g_fontLyricsActiveMed = nullptr;
static ImFont* g_fontLyricsActiveMedBold = nullptr;
static ImFont* g_fontLyricsActiveLarge = nullptr;
static ImFont* g_fontLyricsActiveLargeBold = nullptr;
static LyricsFetcher g_lyricsFetcher;
static CoverFetcher g_coverFetcher;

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
} static g_roulette;

static int g_contextMenuTrack = -1;
static bool g_showSettingsWindow = false;
static float g_settingsAnimProgress = 0.0f;
static WNDPROC g_origWndProc = nullptr;

static std::mt19937& getRng() {
    static std::mt19937 rng(std::random_device{}());
    return rng;
}

static LRESULT CALLBACK CustomBorderlessWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    bool handled = false;
    LRESULT lr = SmtcManager::instance().handleWindowMessage(hwnd, msg, wParam, lParam, handled);
    if (handled) return lr;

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

static fs::path getExeDir() {
    wchar_t exePath[MAX_PATH] = {0};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
        return fs::path(exePath).parent_path();
    }
    return fs::current_path();
}

static fs::path getSavedPlaylistPath() {
    return getExeDir() / L"playlist.txt";
}

static fs::path getSavedSettingsPath() {
    return getExeDir() / L"settings.cfg";
}

static std::string g_notice;
static double g_noticeUntil = 0.0;

static void showNotice(std::string message) {
    g_notice = std::move(message);
    g_noticeUntil = glfwGetTime() + 5.0;
}

static void savePlaylistToDisk() {
    std::vector<std::wstring> paths;
    paths.reserve(g_playlist.size() + g_pendingLoadQueue.size());
    for (const auto& t : g_playlist) {
        paths.push_back(t.widePath);
    }
    for (const auto& wp : g_pendingLoadQueue) {
        const auto known = g_trackPaths.find(wp);
        if (known == g_trackPaths.end() || known->second >= 0) continue;
        paths.push_back(wp);
    }
    g_playlistWriter.save(getSavedPlaylistPath(), std::move(paths));
    g_playlistSaveAt = 0.0;
}

static void saveSettingsToDisk(const AudioEngine& audio) {
    std::ofstream out(getSavedSettingsPath(), std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return;
    out << "volume=" << audio.getVolume() << "\n";
    out << "shuffle=" << (g_isShuffle ? 1 : 0) << "\n";
    out << "loop=" << static_cast<int>(audio.getLoopMode()) << "\n";
    out << "lastTrack=" << g_activePlayingTrack << "\n";
    const std::wstring& lastPath = g_activePlayingTrack >= 0
        ? g_playlist[g_activePlayingTrack].widePath : g_pendingRestorePath;
    out << "lastTrackPath=" << MetadataParser::wideToUtf8(lastPath) << "\n";
    out << "aa=" << static_cast<int>(g_savedAAMode) << "\n";
    out << "debug=" << (g_showDebugOverlay ? 1 : 0) << "\n";
    out << "reflections=" << (g_savedReflections ? 1 : 0) << "\n";
    out << "boldFont=" << (g_boldInterfaceFont ? 1 : 0) << "\n";
    out << "parallax=" << (g_savedParallax ? 1 : 0) << "\n";
    out << "lightTheme=" << (g_lightTheme ? 1 : 0) << "\n";
    out << "sortShelfByArtist=" << (g_sortShelfByArtist ? 1 : 0) << "\n";
    out << "crossfade=" << (audio.isCrossfadeEnabled() ? 1 : 0) << "\n";
    out << "audioEnhance=" << (audio.isAudioEnhanceEnabled() ? 1 : 0) << "\n";
}

static void loadSettingsFromDisk(AudioEngine& audio) {
    std::ifstream in(getSavedSettingsPath(), std::ios::binary);
    if (!in.is_open()) return;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        try {
            if (key == "volume") audio.setVolume(std::stof(val));
            else if (key == "shuffle") g_isShuffle = (std::stoi(val) != 0);
            else if (key == "loop") {
                int lm = std::clamp(std::stoi(val), 0, 2);
                audio.setLoopMode(static_cast<LoopMode>(lm));
            } else if (key == "lastTrack") {
                g_pendingRestoreTrack = std::stoi(val);
            } else if (key == "lastTrackPath") {
                g_pendingRestorePath = MetadataParser::utf8ToWide(val);
                g_hasSavedTrackPath = true;
            } else if (key == "aa") {
                int aa = std::clamp(std::stoi(val), 0, 2);
                g_savedAAMode = static_cast<AAMode>(aa);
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
            } else if (key == "sortShelfByArtist") {
                g_sortShelfByArtist = (val == "1");
            } else if (key == "crossfade") {
                audio.setCrossfadeEnabled(std::stoi(val) != 0);
            } else if (key == "audioEnhance" || key == "crystalizer" || key == "limiter") {
                audio.setAudioEnhanceEnabled(std::stoi(val) != 0);
            }
        } catch (...) {}
    }
}

// Запускает фоновый автопоиск текста для трека (LRCLIB Synced -> LRCLIB Plain -> Genius)
static void triggerAutoLyricsForTrack(int trackIdx, const AudioEngine& audio) {
    if (trackIdx < 0 || trackIdx >= static_cast<int>(g_playlist.size())) return;
    const auto& tr = g_playlist[trackIdx];
    int durSec = (trackIdx == g_activePlayingTrack) ? static_cast<int>(std::round(audio.getDuration())) : 0;
    g_lyricsFetcher.requestLyrics(tr.widePath, tr.title, tr.artist, durSec, tr.hasEmbeddedLyrics);
}

static bool requestTrackPlayback(int trackIdx, AudioEngine& audio, bool startPaused = false,
                                 bool useCrossfade = true, float seekSeconds = 0.0f, bool stopOnFailure = false) {
    if (trackIdx < 0 || trackIdx >= static_cast<int>(g_playlist.size())) return false;
    const auto& path = g_playlist[trackIdx].widePath;
    if (path == g_editorWritePath) return false;
    if (!audio.requestFile(path)) return false;
    g_pendingPlayback = {path, startPaused, useCrossfade, stopOnFailure, seekSeconds};
    if (g_pendingRestorePath != path) g_pendingRestorePath.clear();
    return true;
}

static void stopPlayback(AudioEngine& audio, bool keepDuration = false) {
    g_pendingPlayback = {};
    audio.stop(keepDuration);
}

static void togglePlayback(AudioEngine& audio, int fallbackTrack) {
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

static bool applyPendingPlayback(AudioEngine& audio, float& discFlightProgress) {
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

static std::wstring normalizedTrackPath(const std::wstring& path) {
    return fs::path(path).lexically_normal().make_preferred().wstring();
}

static void indexTrack(const TrackData& track, int index) {
    g_trackPaths[track.widePath] = index;
    const auto slash = track.widePath.find_last_of(L"/\\");
    std::wstring_view filename(track.widePath);
    if (slash != std::wstring::npos) filename.remove_prefix(slash + 1);
    const auto dot = filename.rfind(L'.');
    if (filename.starts_with(L"ym_") && dot != std::wstring_view::npos && dot > 3) {
        g_yandexTrackIndices.try_emplace(MetadataParser::wideToUtf8(std::wstring(filename.substr(3, dot - 3))), index);
    } else if (filename.starts_with(L"sc_") && dot != std::wstring_view::npos && dot > 3) {
        g_yandexTrackIndices.try_emplace(MetadataParser::wideToUtf8(std::wstring(filename.substr(0, dot))), index);
    }
}

static void reindexPlaylist() {
    g_yandexTrackIndices.clear();
    for (size_t i = 0; i < g_playlist.size(); ++i) indexTrack(g_playlist[i], static_cast<int>(i));
}

static void appendTrack(TrackData track) {
    const int index = static_cast<int>(g_playlist.size());
    indexTrack(track, index);
    if (!track.hasRealCover) {
        track.accentColor = MetadataParser::fallbackAccent(index);
        g_coverFetcher.requestCover(track.widePath, track.artist, track.title, track.album);
    }
    if (!g_sortShelfByArtist && !g_searchDirty && (g_lastSearchSource != SearchSource::Local ||
                          track.searchKeyLower.find(g_localSearchKey) != std::wstring::npos)) {
        g_visibleIndices.push_back(index);
    }
    g_playlist.push_back(std::move(track));
    if (g_sortShelfByArtist) g_searchDirty = true;
    g_hoverWeights.push_back(0.0f);
    g_texTracked.push_back(0);
}

static void invalidateTrackBadge(int idx) {
    auto& tr = g_playlist[idx];
    if (tr.badgeTex) {
        glDeleteTextures(1, &tr.badgeTex);
        tr.badgeTex = 0;
        ++g_badgeRevision;
    }
    if (!g_texTracked[idx]) return;
    g_texTracked[idx] = 0;
    g_texOrder.erase(std::remove(g_texOrder.begin(), g_texOrder.end(), idx), g_texOrder.end());
}

static void updateTrackAccent(int idx) {
    auto& tr = g_playlist[idx];
    if (!tr.coverImagePath.empty()) {
        const auto accent = g_coverTextures.accentFor(tr.coverImagePath);
        if (accent && *accent != tr.accentColor) {
            tr.accentColor = *accent;
        }
    }
}

class BadgeRasterWorker {
public:
    struct Job {
        int index;
        std::wstring path;
        std::string artist;
        std::string title;
        PreparedCover mask;
    };

    bool update(const std::vector<int>& wanted) {
        std::vector<Job> completed;
        {
            std::lock_guard lock(m_mutex);
            if (m_busy) return true;
            completed.swap(m_completed);
        }
        for (auto& job : completed) {
            if (std::find(wanted.begin(), wanted.end(), job.index) == wanted.end()) continue;
            auto& track = g_playlist[job.index];
            if (track.badgeTex || track.widePath != job.path ||
                track.artist != job.artist || track.title != job.title) continue;
            track.badgeTex = MetadataParser::uploadCoverBadge(job.mask);
            if (!track.badgeTex) continue;
            ++g_badgeRevision;
            g_texTracked[job.index] = 1;
            g_texOrder.push_back(job.index);
        }
        std::vector<Job> batch;
        for (int index : wanted) {
            const auto& track = g_playlist[index];
            if (track.badgeTex) continue;
            batch.push_back({index, track.widePath, track.artist, track.title, {}});
            if (batch.size() == kMaxBadgeUploadsPerFrame) break;
        }
        if (batch.empty()) return false;
        {
            std::lock_guard lock(m_mutex);
            m_jobs = std::move(batch);
            m_busy = true;
        }
        m_ready.notify_one();
        return true;
    }

private:
    void run(std::stop_token stop) {
        while (!stop.stop_requested()) {
            std::vector<Job> batch;
            {
                std::unique_lock lock(m_mutex);
                if (!m_ready.wait(lock, stop, [this] { return !m_jobs.empty(); })) return;
                batch.swap(m_jobs);
            }
            for (auto& job : batch) {
                job.mask = MetadataParser::rasterizeCoverBadge(
                    MetadataParser::utf8ToWide(job.artist), MetadataParser::utf8ToWide(job.title));
            }
            std::lock_guard lock(m_mutex);
            m_completed = std::move(batch);
            m_busy = false;
        }
    }

    std::mutex m_mutex;
    std::condition_variable_any m_ready;
    std::vector<Job> m_jobs;
    std::vector<Job> m_completed;
    bool m_busy = false;
    std::jthread m_worker{[this](std::stop_token stop) { run(stop); }};
};

static void trimBadgeCache() {
    if (g_texOrder.size() <= kMaxCachedBadges) return;

    for (auto it = g_texOrder.begin();
         it != g_texOrder.end() && g_texOrder.size() > kMaxCachedBadges; ) {
        const int idx = *it;
        const bool keep = (idx >= 0 && idx < static_cast<int>(g_keepStamp.size()) &&
                           g_keepStamp[idx] == g_keepGen);
        if (keep) {
            ++it;
            continue;
        }
        it = g_texOrder.erase(it);
        if (idx >= 0 && idx < static_cast<int>(g_texTracked.size())) {
            g_texTracked[idx] = 0;
        }
        if (idx < 0 || idx >= static_cast<int>(g_playlist.size())) continue;

        auto& tr = g_playlist[idx];
        if (tr.badgeTex) {
            glDeleteTextures(1, &tr.badgeTex);
            tr.badgeTex = 0;
            ++g_badgeRevision;
        }

    }
}

// Запрашивает обложки на один кадр вперёд. Активные боксы обслуживаются первыми.
static bool ensureVisibleTextures(int w, int h, int activeIdx, int selectedIdx, int rouletteIdx) {
    ++g_keepGen;
    if (g_keepGen == 0) {
        std::fill(g_keepStamp.begin(), g_keepStamp.end(), 0u);
        g_keepGen = 1;
    }
    if (g_keepStamp.size() < g_playlist.size()) {
        g_keepStamp.resize(g_playlist.size(), 0u);
    }

    static std::vector<int> wantedTracks;
    static std::vector<std::wstring_view> wantedPaths;
    wantedTracks.clear();
    wantedPaths.clear();
    auto touch = [&](int idx) {
        if (idx < 0 || idx >= static_cast<int>(g_playlist.size())) return;
        if (g_keepStamp[idx] == g_keepGen) return;
        g_keepStamp[idx] = g_keepGen;
        wantedTracks.push_back(idx);
        wantedPaths.push_back(g_playlist[idx].coverImagePath);
    };

    touch(activeIdx);
    touch(selectedIdx);
    touch(rouletteIdx);
    if (activeIdx < 0) touch(0);

    if (!g_visibleIndices.empty() && w > 0 && h > 0) {
        const float aspect = static_cast<float>(w) / static_cast<float>(h);
        const float halfW = 1.40f * aspect;
        const float minCullX = -halfW - 1.45f;
        const float maxCullX = halfW + 0.40f;

        int first = static_cast<int>(std::floor((minCullX + g_shelfScroll - kShelfStartX) / kSpacing)) - 2;
        int last  = static_cast<int>(std::ceil((maxCullX + g_shelfScroll - kShelfStartX) / kSpacing)) + 2;
        first = std::max(0, first);
        last = std::min(static_cast<int>(g_visibleIndices.size()) - 1, last);

        for (int slot = first; slot <= last; ++slot) {
            touch(g_visibleIndices[slot]);
        }
    }

    if (g_showTrackEditor && !g_editorCoverPath.empty()) {
        wantedPaths.insert(wantedPaths.begin(), g_editorCoverPath);
    }
    g_coverTextures.update(wantedPaths);
    if (g_showTrackEditor) {
        g_editorCoverTex = g_coverTextures.textureFor(std::wstring_view(g_editorCoverPath));
        const auto [width, height] = g_coverTextures.sourceSize(g_editorCoverPath);
        g_editorCoverW = width;
        g_editorCoverH = height;
    }
    for (const int idx : wantedTracks) updateTrackAccent(idx);
    static BadgeRasterWorker badgeWorker;
    const bool badgesPending = badgeWorker.update(wantedTracks);
    trimBadgeCache();
    return g_coverTextures.hasPendingWork() || badgesPending;
}

// Пришла новая обложка из сети: обновляем только метаданные и путь к файлу.
// Сама текстура будет загружена лениво, когда трек попадёт в видимую область.
static void applyFetchedCover(const CoverResult& item, double now, double& lastActiveTime) {
    if (item.fileUpdated) g_coverTextures.invalidate(item.cachePath);
    for (size_t i = 0; i < g_playlist.size(); ++i) {
        auto& tr = g_playlist[i];
        if (tr.widePath != item.widePath || (tr.hasRealCover && !item.forceRefresh)) continue;

        const int idx = static_cast<int>(i);
        tr.hasRealCover = true;
        tr.coverImagePath = item.cachePath;


        if (g_activePlayingTrack == idx) {
            SmtcManager::instance().updateTrack(tr.title, tr.artist, tr.album, tr.coverImagePath);
        }
        lastActiveTime = now;
        break;
    }
}

// ------------------ РЕДАКТОР ТРЕКА: ХЕЛПЕРЫ ------------------

static void setEditorStatusLocked(const std::string& text, bool ok) {
    std::lock_guard<std::mutex> lock(g_editorMutex);
    g_editorStatus = text;
    g_editorStatusOk = ok;
    g_editorBusy = false;
}

static void clearEditorCoverPreview() {
    g_editorCoverTex = 0;
    g_editorCoverPath.clear();
    g_editorCoverW = 0;
    g_editorCoverH = 0;
}

static void loadEditorCoverPreview(const std::wstring& path) {
    clearEditorCoverPreview();
    std::error_code ec;
    if (path.empty() || !fs::exists(path, ec)) return;
    g_editorCoverPath = path;
}

static std::wstring chooseEditorImageFile(HWND hwnd) {
    wchar_t buf[32768] = {0};
    OPENFILENAMEW ofn = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"Изображения (*.jpg;*.jpeg;*.png;*.webp;*.bmp)\0*.jpg;*.jpeg;*.png;*.webp;*.bmp\0Все файлы (*.*)\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = sizeof(buf) / sizeof(wchar_t);
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    ofn.lpstrTitle = L"Выберите обложку для трека";
    if (GetOpenFileNameW(&ofn)) return std::wstring(buf);
    return L"";
}

static std::wstring g_editorLyricsToRead;
static std::future<std::string> g_editorEmbeddedRead;
static uint64_t g_editorReadGeneration = 0;
static uint64_t g_editorReadingGeneration = 0;

static char g_editorTitle[1024]{};
static char g_editorArtist[1024]{};
static std::optional<std::tuple<std::wstring, std::string, std::string>> g_editorMetadataApplied;

static void openTrackEditor(int idx) {
    if (idx < 0 || idx >= static_cast<int>(g_playlist.size())) return;
    g_trackEditorIndex = idx;
    g_editorUrl[0] = '\0';

    const auto& tr = g_playlist[idx];
    strncpy_s(g_editorTitle, sizeof(g_editorTitle), tr.title.c_str(), _TRUNCATE);
    strncpy_s(g_editorArtist, sizeof(g_editorArtist), tr.artist.c_str(), _TRUNCATE);
    std::string current;
    ++g_editorReadGeneration;
    g_editorLyricsToRead.clear();
    const auto cached = g_lyricsFetcher.getLyrics(tr.widePath);
    if (cached->status == LyricsStatus::FoundSynced || cached->status == LyricsStatus::FoundPlain) {
        current = cached->plainText;
    } else if (tr.hasEmbeddedLyrics) {
        g_editorLyricsToRead = tr.widePath;
    }
    if (current.empty()) {
        g_editorLyrics[0] = '\0';
    } else {
        strncpy_s(g_editorLyrics, sizeof(g_editorLyrics), current.c_str(), _TRUNCATE);
    }

    {
        std::lock_guard<std::mutex> lock(g_editorMutex);
        g_editorBusy = false;
        g_editorStatus.clear();
        g_editorStatusOk = true;
        g_editorFetchDone = false;
        g_editorFetchDoneTrack = -1;
        g_editorFetchedResult = LyricsResult{};
        g_editorFetchedResultPending = LyricsResult{};
        g_editorCoverApplyPending = false;
        g_editorCoverApplyTrackPath.clear();
        g_editorLyricsApplyPending = false;
        g_editorLyricsApplyTrackPath.clear();
    }
    g_editorFetchedDisplay.clear();
    loadEditorCoverPreview(tr.coverImagePath);
    g_editorClosing = false;
    g_editorAnim = 0.0f;
    g_showTrackEditor = true;
}

// Переводит найденный караоке-результат в обычный LRC для вшивания в теги.
static std::string serializeLyricsLrc(const LyricsResult& result) {
    if (result.status != LyricsStatus::FoundSynced) return result.plainText;
    std::ostringstream out;
    out << "[re:JewelFlow]\n";
    for (const auto& line : result.lines) {
        const float time = (std::max)(0.0f, line.timeSec);
        const int mins = static_cast<int>(time) / 60;
        const float sec = time - static_cast<float>(mins * 60);
        std::ostringstream secStream;
        secStream << std::fixed << std::setprecision(2) << sec;
        std::string secText = secStream.str();
        if (sec < 10.0f) secText = "0" + secText;
        out << "[" << (mins < 10 ? "0" : "") << mins << ":" << secText << "]" << line.text << "\n";
    }
    return out.str();
}

static void startEditorUrlFetch(const std::string& url, int trackIdx) {
    if (url.empty()) {
        setEditorStatusLocked("Вставьте ссылку на страницу с текстом", false);
        return;
    }
    if (g_editorFetchThread.joinable()) {
        g_editorFetchThread.join();
    }
    {
        std::lock_guard<std::mutex> lock(g_editorMutex);
        g_editorBusy = true;
        g_editorStatusOk = true;
        g_editorStatus = "Загружаю и разбираю текст по ссылке…";
    }
    g_editorFetchThread = std::thread([url, trackIdx]() {
        LyricsResult result;
        std::string error;
        const bool ok = LyricsFetcher::fetchLyricsFromUrl(url, result, error);
        std::lock_guard<std::mutex> lock(g_editorMutex);
        g_editorBusy = false;
        if (trackIdx != g_trackEditorIndex) {
            return; // Пока грузили, открыли редактор другого трека.
        }
        if (ok) {
            g_editorFetchDone = true;
            g_editorFetchDoneTrack = trackIdx;
            g_editorFetchedResultPending = result;
            g_editorFetchedLyrics = result.plainText;
            g_editorStatusOk = true;
            g_editorStatus = "Текст найден · " + result.sourceBadge;
        } else {
            g_editorStatusOk = false;
            g_editorStatus = error.empty() ? "Не удалось распознать текст по ссылке" : error;
        }
    });
}

static void stopPlaybackForEditorTagging(int trackIdx, AudioEngine& audio) {
    const auto& path = g_playlist[trackIdx].widePath;
    g_editorWritePath = path;
    if (g_pendingPlayback.path == path) {
        g_pendingPlayback = {};
        audio.cancelPendingFile();
    }
    if (trackIdx != g_activePlayingTrack || !audio.isLoaded()) return;
    g_editorResumePending = false;
    g_editorResumeTrack = trackIdx;
    g_editorResumePos = audio.getPlaybackPosition();
    g_editorResumePaused = !audio.isPlaying();
    stopPlayback(audio);
    g_activePlayingTrack = -1;
    g_selectedTrack = trackIdx;
}

static void saveEditorTrackNames(int index, AudioEngine& audio) {
    const std::wstring path = g_playlist[index].widePath;
    const std::string title = g_editorTitle;
    const std::string artist = g_editorArtist;
    {
        std::lock_guard lock(g_editorMutex);
        g_editorBusy = true;
        g_editorStatus = "Сохраняю название и исполнителя…";
    }
    stopPlaybackForEditorTagging(index, audio);
    g_editorWriteJob = [path, title, artist] {
        YandexMusicManager::instance().tagLocalFileAsync(path, {}, {},
            [path, title, artist](bool ok, const std::string& message) {
                std::lock_guard lock(g_editorMutex);
                g_editorBusy = false;
                g_editorStatusOk = ok;
                g_editorResumePending = true;
                g_editorStatus = ok ? "Название и исполнитель сохранены" : message;
                if (ok) g_editorMetadataApplied.emplace(path, title, artist);
            }, title, artist);
    };
}

static void startEditorCoverEmbed(int trackIdx, AudioEngine& audio) {
    if (trackIdx < 0 || trackIdx >= static_cast<int>(g_playlist.size())) return;
    if (g_editorCoverPath.empty()) {
        setEditorStatusLocked("Сначала выберите изображение обложки", false);
        return;
    }
    const auto& tr = g_playlist[trackIdx];

    {
        std::lock_guard<std::mutex> lock(g_editorMutex);
        g_editorBusy = true;
        g_editorStatusOk = true;
        g_editorStatus = "Вшиваю обложку в метаданные…";
    }

    stopPlaybackForEditorTagging(trackIdx, audio);

    const std::wstring coverPath = g_editorCoverPath;
    const std::wstring audioPath = tr.widePath;
    g_editorWriteJob = [trackIdx, coverPath, audioPath] {
        YandexMusicManager::instance().tagLocalFileAsync(
        audioPath, coverPath, L"",
        [trackIdx, coverPath, audioPath](bool ok, const std::string& message) {
            std::wstring appliedCover = coverPath;
            if (ok) {
                const auto cached = CoverFetcher::cacheEmbeddedCover(coverPath);
                if (!cached.empty()) appliedCover = cached.wstring();
            }
            std::lock_guard<std::mutex> lock(g_editorMutex);
            g_editorBusy = false;
            g_editorStatusOk = ok;
            g_editorResumePending = true;
            if (ok) {
                g_editorCoverApplyPending = true;
                g_editorCoverApplyPath = std::move(appliedCover);
                g_editorCoverApplyIndex = trackIdx;
                g_editorCoverApplyTrackPath = audioPath;
                g_editorStatus = "Обложка вшита в метаданные";
            } else {
                g_editorStatus = "Не удалось вшить обложку: " +
                                 (message.empty() ? std::string("нет ответа от моста") : message);
            }
            });
    };
}

static void startEditorLyricsEmbed(int trackIdx, AudioEngine& audio) {
    if (trackIdx < 0 || trackIdx >= static_cast<int>(g_playlist.size())) return;
    std::string text = g_editorLyrics;
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) {
        setEditorStatusLocked("Текст песни пуст", false);
        return;
    }

    auto& tr = g_playlist[trackIdx];
    LyricsResult result;
    const bool useFetched =
        (g_editorFetchedResult.status == LyricsStatus::FoundSynced ||
         g_editorFetchedResult.status == LyricsStatus::FoundPlain) &&
        !g_editorFetchedDisplay.empty() &&
        text == g_editorFetchedDisplay;
    if (useFetched) {
        result = g_editorFetchedResult;
    } else {
        LyricsResult existing;
        bool hasExisting = false;
        if (auto snap = g_lyricsFetcher.getLyrics(tr.widePath);
            snap && snap->status == LyricsStatus::FoundPlain) {
            existing = *snap;
            hasExisting = true;
        } else if (LyricsFetcher::loadFromDiskCache(tr.widePath, existing) &&
                   existing.status == LyricsStatus::FoundPlain) {
            hasExisting = true;
        }
        if (hasExisting && existing.plainText == text &&
            (!existing.geniusSongId.empty() || !existing.annotations.empty())) {
            result = std::move(existing);
        } else {
            result = LyricsFetcher::parseRawLyrics(text, "MANUAL");
        }
    }
    if (result.status != LyricsStatus::FoundSynced && result.status != LyricsStatus::FoundPlain) {
        setEditorStatusLocked("Не удалось распознать текст песни", false);
        return;
    }
    result.manual = true;
    g_lyricsFetcher.setManualLyrics(tr.widePath, result);

    const std::string embedText = (result.status == LyricsStatus::FoundSynced)
        ? serializeLyricsLrc(result) : text;
    const fs::path tempPath = LyricsFetcher::getLyricsCacheDir() /
        ("manual_" + LyricsFetcher::computePathHash(tr.widePath) + "_" +
         std::to_string(GetTickCount64()) + ".lrc");
    {
        std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            setEditorStatusLocked("Не удалось создать временный файл текста", false);
            return;
        }
        out.write(embedText.data(), static_cast<std::streamsize>(embedText.size()));
    }

    {
        std::lock_guard<std::mutex> lock(g_editorMutex);
        g_editorBusy = true;
        g_editorStatusOk = true;
        g_editorStatus = "Вшиваю текст в метаданные…";
    }

    stopPlaybackForEditorTagging(trackIdx, audio);

    const std::wstring tempWide = tempPath.wstring();
    const std::wstring audioPath = tr.widePath;
    g_editorWriteJob = [trackIdx, tempWide, audioPath, embedText] {
        YandexMusicManager::instance().tagLocalFileAsync(
        audioPath, L"", tempWide,
        [trackIdx, tempWide, audioPath, embedText](bool ok, const std::string& message) {
            std::error_code removeEc;
            fs::remove(fs::path(tempWide), removeEc);
            std::lock_guard<std::mutex> lock(g_editorMutex);
            g_editorBusy = false;
            g_editorStatusOk = ok;
            g_editorResumePending = true;
            if (ok) {
                g_editorLyricsApplyPending = true;
                g_editorLyricsApplyIndex = trackIdx;
                g_editorLyricsApplyTrackPath = audioPath;
                g_editorLyricsApplyHasText = !embedText.empty();
                g_editorStatus = "Текст вшит в метаданные";
            } else {
                g_editorStatus = "Не удалось вшить текст: " +
                                 (message.empty() ? std::string("нет ответа от моста") : message);
            }
            });
    };
}

// Применяет результаты фоновых задач редактора в главном потоке (OpenGL + UI).
static void processEditorJobs(AudioEngine& audio) {
    if (g_editorEmbeddedRead.valid() &&
        g_editorEmbeddedRead.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            const auto text = g_editorEmbeddedRead.get();
            if (g_showTrackEditor && g_editorReadingGeneration == g_editorReadGeneration &&
                g_editorLyrics[0] == '\0' && g_editorFetchedDisplay.empty()) {
                strncpy_s(g_editorLyrics, sizeof(g_editorLyrics), text.c_str(), _TRUNCATE);
            }
        } catch (const std::exception&) {
            // Metadata read failures leave the editable field available.
        }
    }
    if (g_showTrackEditor && !g_editorEmbeddedRead.valid() && !g_editorLyricsToRead.empty()) {
        g_editorReadingGeneration = g_editorReadGeneration;
        g_editorEmbeddedRead = std::async(std::launch::async, MetadataParser::readEmbeddedLyrics,
                                         std::move(g_editorLyricsToRead));
        g_editorLyricsToRead.clear();
    }
    if (g_editorWriteJob && audio.fileLoaderIdle()) {
        std::exchange(g_editorWriteJob, std::function<void()>{})();
    }
    if (!g_editorWritePath.empty()) {
        std::lock_guard lock(g_editorMutex);
        if (!g_editorBusy) g_editorWritePath.clear();
    }
    bool fetchReady = false;
    int fetchTrack = -1;
    std::string fetchedText;
    LyricsResult fetchedResult;
    {
        std::lock_guard<std::mutex> lock(g_editorMutex);
        if (g_editorFetchDone) {
            fetchReady = true;
            fetchTrack = g_editorFetchDoneTrack;
            fetchedText = g_editorFetchedLyrics;
            fetchedResult = g_editorFetchedResultPending;
            g_editorFetchDone = false;
        }
    }
    if (fetchReady && g_showTrackEditor && fetchTrack == g_trackEditorIndex &&
        fetchTrack >= 0 && fetchTrack < static_cast<int>(g_playlist.size())) {
        g_editorFetchedResult = fetchedResult;
        g_editorFetchedDisplay = fetchedText;
        strncpy_s(g_editorLyrics, sizeof(g_editorLyrics), fetchedText.c_str(), _TRUNCATE);
    }

    decltype(g_editorMetadataApplied) names;
    {
        std::lock_guard lock(g_editorMutex);
        names.swap(g_editorMetadataApplied);
    }
    if (names) {
        const auto& [path, title, artist] = *names;
        const auto found = g_trackPaths.find(path);
        if (found != g_trackPaths.end() && found->second >= 0) {
            const int index = found->second;
            auto& track = g_playlist[index];
            track.title = title;
            track.artist = artist;
            track.searchKeyLower = MetadataParser::toLowerWide(
                MetadataParser::utf8ToWide(title + " " + artist + " " + track.album));
            invalidateTrackBadge(index);
            g_searchDirty = true;
        }
    }

    bool coverReady = false;
    int coverIdx = -1;
    std::wstring coverPath;
    std::wstring coverAudioPath;
    {
        std::lock_guard<std::mutex> lock(g_editorMutex);
        if (g_editorCoverApplyPending) {
            coverReady = true;
            coverIdx = g_editorCoverApplyIndex;
            coverPath = g_editorCoverApplyPath;
            coverAudioPath = g_editorCoverApplyTrackPath;
            g_editorCoverApplyPending = false;
        }
    }
    if (coverReady && coverIdx >= 0 && coverIdx < static_cast<int>(g_playlist.size()) &&
        g_playlist[coverIdx].widePath == coverAudioPath) {
        auto& tr = g_playlist[coverIdx];
        tr.coverImagePath = coverPath;
        tr.hasRealCover = true;
        g_coverTextures.invalidate(coverPath);

        if (coverIdx == g_activePlayingTrack) {
            SmtcManager::instance().updateTrack(tr.title, tr.artist, tr.album, tr.coverImagePath);
        }
        if (coverIdx == g_trackEditorIndex && g_editorCoverTex == 0) {
            loadEditorCoverPreview(coverPath);
        }
    }

    bool lyricsReady = false;
    int lyricsIdx = -1;
    std::wstring lyricsAudioPath;
    bool hasEmbeddedLyrics = false;
    {
        std::lock_guard<std::mutex> lock(g_editorMutex);
        if (g_editorLyricsApplyPending) {
            lyricsReady = true;
            lyricsIdx = g_editorLyricsApplyIndex;
            lyricsAudioPath = g_editorLyricsApplyTrackPath;
            hasEmbeddedLyrics = g_editorLyricsApplyHasText;
            g_editorLyricsApplyPending = false;
        }
    }
    if (lyricsReady && lyricsIdx >= 0 && lyricsIdx < static_cast<int>(g_playlist.size()) &&
        g_playlist[lyricsIdx].widePath == lyricsAudioPath) {
        g_playlist[lyricsIdx].hasEmbeddedLyrics = hasEmbeddedLyrics;
    }

    bool resumePlayback = false;
    int resumeIdx = -1;
    float resumePos = 0.0f;
    bool resumePaused = false;
    {
        std::lock_guard<std::mutex> lock(g_editorMutex);
        if (g_editorResumePending) {
            resumePlayback = true;
            resumeIdx = g_editorResumeTrack;
            resumePos = g_editorResumePos;
            resumePaused = g_editorResumePaused;
            g_editorResumePending = false;
            g_editorResumeTrack = -1;
        }
    }
    if (resumePlayback && resumeIdx >= 0 && resumeIdx < static_cast<int>(g_playlist.size()) &&
        g_activePlayingTrack == -1 && g_pendingPlayback.path.empty()) {
        requestTrackPlayback(resumeIdx, audio, resumePaused, false, resumePos);
    }
}

static bool enqueueTrackForLoad(const std::wstring& path, bool fromSavedPlaylist = false) {
    const auto normalized = normalizedTrackPath(path);
    if (normalized.empty() || (!fromSavedPlaylist && !isSupportedAudioExt(normalized)) ||
        !g_trackPaths.try_emplace(normalized, -1).second) return false;
    g_pendingLoadQueue.push_back(normalized);
    g_libraryLoader.addFile(normalized);
    return true;
}

static void addPathOrDirectory(const fs::path& p) {
    g_libraryLoader.scan(p);
}

static void queuePlaylistFromDisk() {
    std::ifstream in(getSavedPlaylistPath(), std::ios::binary);
    if (!in.is_open()) return;
    std::string line;
    int index = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        std::wstring wp = MetadataParser::utf8ToWide(line);
        if (!g_hasSavedTrackPath && index == g_pendingRestoreTrack) {
            g_pendingRestorePath = wp;
        }
        ++index;
        if (!wp.empty()) {
            enqueueTrackForLoad(wp, true);
        }
    }
    g_pendingRestorePath = normalizedTrackPath(g_pendingRestorePath);
}

static void focusTrackOnShelf(int trackIdx, const std::vector<int>& visibleIndices);

static bool applyDownloadedMetadata(TrackData& track, const YmCompletedDownload& download) {
    bool changed = false;
    if (!download.title.empty() && (track.title.empty() || track.title.starts_with("ym_") || track.title.starts_with("sc_"))) {
        track.title = download.title;
        changed = true;
    }
    if (!download.artist.empty() && (track.artist.empty() || track.artist == "Unknown Artist")) {
        track.artist = download.artist;
        changed = true;
    }
    if (!download.album.empty() && track.album.empty()) {
        track.album = download.album;
        changed = true;
    }
    if (changed) {
        track.searchKeyLower = MetadataParser::toLowerWide(
            MetadataParser::utf8ToWide(track.title + " " + track.artist + " " + track.album));
    }
    if (!download.coverPath.empty() && !track.hasRealCover) {
        track.hasRealCover = true;
        track.coverImagePath = download.coverPath;
        g_coverTextures.invalidate(download.coverPath);
    }
    return changed;
}

static bool rebuildVisibleIndicesIfNeeded();

static bool pollLibraryLoader(AudioEngine& audio, double now) {
    bool addedPaths = false;
    for (const auto& path : g_libraryLoader.takeScannedPaths(64)) {
        if (enqueueTrackForLoad(path)) addedPaths = true;
    }
    if (addedPaths) g_playlistSaveAt = now + 0.35;
    if (g_playlistSaveAt > 0.0 && now >= g_playlistSaveAt) savePlaylistToDisk();

    auto parsed = g_libraryLoader.takeParsedTracks(16);
    for (auto& result : parsed) {
        g_pendingLoadQueue.pop_front();
        auto download = g_waitingDownloads.extract(result.path);
        auto origin = download.empty() ? decltype(g_downloadOrigins)::node_type{} :
                                         g_downloadOrigins.extract(download.mapped().trackId);
        const auto known = g_trackPaths.find(result.path);
        if (known == g_trackPaths.end() || known->second >= 0) continue;
        if (!result.track) {
            if (result.path == g_pendingRestorePath) g_pendingRestorePath.clear();
            g_trackPaths.erase(known);
            if (!download.empty()) showNotice("Не удалось открыть скачанный трек: " + download.mapped().title);
            continue;
        }
        const int index = static_cast<int>(g_playlist.size());
        if (!download.empty()) applyDownloadedMetadata(*result.track, download.mapped());
        appendTrack(std::move(*result.track));
        if (!download.empty()) {
            if (g_sortShelfByArtist) rebuildVisibleIndicesIfNeeded();
            if (!origin.empty()) g_downloadArrivals.push_back({result.path, origin.mapped(), now});
            requestTrackPlayback(index, audio);
            focusTrackOnShelf(index, g_visibleIndices);
            g_playlistSaveAt = now + 0.35;
        } else if (result.path == g_pendingRestorePath && g_activePlayingTrack == -1 && g_pendingPlayback.path.empty()) {
            requestTrackPlayback(index, audio, true);
        }
    }
    return addedPaths || !parsed.empty();
}

static bool rebuildVisibleIndicesIfNeeded() {
    if (!g_searchDirty && g_lastSearchQuery == g_searchQuery && g_lastSearchSource == g_searchSource) return false;
    g_lastSearchQuery = g_searchQuery;
    g_lastSearchSource = g_searchSource;
    g_searchDirty = false;

    g_visibleIndices.clear();
    if (g_searchSource != SearchSource::Local) {
        // В режиме онлайн-поиска Яндекс Музыки не скрываем локальную полку
        for (size_t i = 0; i < g_playlist.size(); ++i) {
            g_visibleIndices.push_back(static_cast<int>(i));
        }
    } else {
        g_localSearchKey = MetadataParser::toLowerWide(MetadataParser::utf8ToWide(g_searchQuery));
        for (size_t i = 0; i < g_playlist.size(); ++i) {
            if (g_playlist[i].searchKeyLower.find(g_localSearchKey) != std::wstring::npos) {
                g_visibleIndices.push_back(static_cast<int>(i));
            }
        }
    }

    if (g_sortShelfByArtist) {
        std::stable_sort(g_visibleIndices.begin(), g_visibleIndices.end(), [](int left, int right) {
            const TrackData& a = g_playlist[left];
            const TrackData& b = g_playlist[right];
            return std::tie(a.artist, a.title) < std::tie(b.artist, b.title);
        });
    }

    return true;
}

static void openFileDialog(HWND hwnd) {
    wchar_t buf[32768] = {0};
    OPENFILENAMEW ofn = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"Audio Files (*.mp3;*.flac;*.wav;*.ogg;*.m4a)\0*.mp3;*.flac;*.wav;*.ogg;*.m4a\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = sizeof(buf) / sizeof(wchar_t);
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_ALLOWMULTISELECT | OFN_NOCHANGEDIR;

    if (GetOpenFileNameW(&ofn)) {
        bool addedAny = false;
        wchar_t* ptr = ofn.lpstrFile;
        std::wstring dir = ptr;
        ptr += dir.length() + 1;
        if (*ptr == L'\0') {
            addedAny = enqueueTrackForLoad(dir);
        } else {
            while (*ptr != L'\0') {
                if (enqueueTrackForLoad(dir + L"\\" + ptr)) {
                    addedAny = true;
                }
                ptr += wcslen(ptr) + 1;
            }
        }
        if (addedAny) {
            savePlaylistToDisk();
        }
    }
}

static void openFolderDialog(HWND hwnd) {
    BROWSEINFOW bi = {0};
    bi.hwndOwner = hwnd;
    bi.lpszTitle = L"Выберите папку с музыкой (MP3 / FLAC / WAV / OGG / M4A):";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_NONEWFOLDERBUTTON;
    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
    if (pidl != nullptr) {
        wchar_t path[MAX_PATH] = {0};
        if (SHGetPathFromIDListW(pidl, path)) {
            addPathOrDirectory(fs::path(path));
        }
        CoTaskMemFree(pidl);
    }
}

static bool g_windowNeedsRedraw = false;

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
    if (!ImGui::GetIO().WantCaptureMouse && !g_roulette.active && !g_lyricsInspectMode) {
        float delta = (std::abs(xoffset) > std::abs(yoffset)) ? -static_cast<float>(xoffset) : static_cast<float>(yoffset);
        // Плавный и информативный скролл: 1 щелчок колеса = 2 трека (0.42f)
        g_targetScroll -= delta * (kSpacing * 2.0f);
        if (!g_visibleIndices.empty()) {
            float maxScroll = (std::max)(0.0f, (static_cast<float>(g_visibleIndices.size()) - 1.0f) * kSpacing);
            const float overscroll = kSpacing * 1.5f;
            g_targetScroll = std::clamp(g_targetScroll, -overscroll, maxScroll + overscroll);
        }
        g_lastScrollTime = glfwGetTime();
    }
}

static std::string formatTime(float seconds) {
    if (seconds < 0.0f || std::isnan(seconds)) seconds = 0.0f;
    int total = static_cast<int>(seconds);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%d:%02d", total / 60, total % 60);
    return buf;
}

static std::string truncateUtf8(const std::string& str, size_t maxCodepoints) {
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

static void focusTrackOnShelf(int trackIdx, const std::vector<int>& visibleIndices) {
    for (size_t slot = 0; slot < visibleIndices.size(); ++slot) {
        if (visibleIndices[slot] == trackIdx) {
            float desired = static_cast<float>(slot) * kSpacing - 0.55f;
            float maxScroll = (std::max)(0.0f, (static_cast<float>(visibleIndices.size()) - 1.0f) * kSpacing);
            g_targetScroll = std::clamp(desired, -0.35f, maxScroll + 0.35f);
            break;
        }
    }
}

static void startRandomRoulette(const std::vector<int>& visibleIndices, AudioEngine& audio) {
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

static int playbackNavigationIndex() {
    const auto pending = g_trackPaths.find(g_pendingPlayback.path);
    return pending != g_trackPaths.end() && pending->second >= 0 ? pending->second : g_activePlayingTrack;
}

static int getNextTrackIndex(const std::vector<int>& activeList, bool allowWrap) {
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

static int getPrevTrackIndex(const std::vector<int>& activeList) {
    if (activeList.empty()) return -1;
    const int current = playbackNavigationIndex();
    const auto track = std::find(activeList.begin(), activeList.end(), current);
    if (track == activeList.end() || *track != current) return activeList.front();
    return track != activeList.begin() ? *std::prev(track) : activeList.back();
}

static void processMediaActions(AudioEngine& audio, double now, double& lastActiveTime) {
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

static void checkTrackEndAndAdvance(AudioEngine& audio, double now, double& lastActiveTime) {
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

static void syncSmtcPlaybackState(AudioEngine& audio) {
    static bool s_lastAudioPlaying = false;
    bool curAudioPlaying = audio.isPlaying();
    if (curAudioPlaying != s_lastAudioPlaying) {
        s_lastAudioPlaying = curAudioPlaying;
        SmtcManager::instance().updatePlaybackState(curAudioPlaying);
    }
}

static bool CustomScrubber(const char* label, float* value, float max_val, float width, float height, const ImVec4& accentColor, bool seekOnRelease = false, bool* outIsDragging = nullptr, float lightSurface = 0.0f) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;

    ImGuiContext& g = *GImGui;
    const ImGuiID id = window->GetID(label);

    ImVec2 pos = window->DC.CursorPos;
    ImVec2 size(width, height);
    const ImRect bb(pos, ImVec2(pos.x + size.x, pos.y + size.y));
    ImGui::ItemSize(bb, 0.0f);
    if (!ImGui::ItemAdd(bb, id)) return false;

    bool hovered = false, held = false;
    ImGui::ButtonBehavior(bb, id, &hovered, &held);

    if (outIsDragging) {
        *outIsDragging = held;
    }

    float norm = (max_val > 0.0f) ? std::clamp(*value / max_val, 0.0f, 1.0f) : 0.0f;
    if (held && max_val > 0.0f) {
        float mouseX = g.IO.MousePos.x;
        norm = std::clamp((mouseX - bb.Min.x) / bb.GetWidth(), 0.0f, 1.0f);
        *value = norm * max_val;
    }

    float trackH = (hovered || held) ? 5.0f : 4.0f;
    float trackY = bb.Min.y + (bb.GetHeight() - trackH) * 0.5f;
    ImDrawList* drawList = window->DrawList;

    drawList->AddRectFilled(
        ImVec2(bb.Min.x, trackY),
        ImVec2(bb.Max.x, trackY + trackH),
        ImColor(ImLerp(ImVec4(1, 1, 1, 45.0f / 255.0f), ImVec4(0.14f, 0.17f, 0.23f, 0.35f), lightSurface)),
        trackH * 0.5f
    );

    float fillW = bb.GetWidth() * norm;
    if (fillW > 1.0f) {
        drawList->AddRectFilled(
            ImVec2(bb.Min.x, trackY),
            ImVec2(bb.Min.x + fillW, trackY + trackH),
            ImColor(accentColor),
            trackH * 0.5f
        );
    }

    float thumbR = (hovered || held) ? 6.0f : 4.5f;
    drawList->AddCircleFilled(
        ImVec2(bb.Min.x + fillW, trackY + trackH * 0.5f),
        thumbR,
        ImColor(1.0f, 1.0f, 1.0f, accentColor.w)
    );
    if (lightSurface > 0.0f) {
        drawList->AddCircle(ImVec2(bb.Min.x + fillW, trackY + trackH * 0.5f), thumbR,
                            ImColor(0.16f, 0.16f, 0.16f, 0.38f * lightSurface * accentColor.w));
    }

    if (seekOnRelease) {
        return ImGui::IsItemDeactivated();
    }
    return held;
}

enum class IconType { Play, Pause, Prev, Next, Shuffle, Repeat, Volume, Mute, Dice, Lyrics, Settings, Minimize, Maximize, Restore, Refresh, CloseWin };

static void drawTriangle(ImDrawList* drawList, ImVec2 a, ImVec2 b, ImVec2 c, ImU32 color) {
    // ImGui's convex-fill AA fringe expects clockwise vertices in screen coordinates.
    if ((b.x - a.x) * (c.y - a.y) < (b.y - a.y) * (c.x - a.x)) std::swap(b, c);
    drawList->AddTriangleFilled(a, b, c, color);
}

static ImVec4 CalmGlassSurface(float light, float opacity, bool modal);
static ImVec4 CalmGlassBorder(float light, float opacity);

static void showItemTooltip(const char* text) {
    static ImGuiID hoveredItem = 0;
    static int lastHoverFrame = -2;
    static double hoverStart = 0.0;
    static bool dismissed = false;

    const int frame = ImGui::GetFrameCount();
    const double now = ImGui::GetTime();
    const ImGuiID item = ImGui::GetItemID();
    if (hoveredItem != item || lastHoverFrame < frame - 1) {
        hoveredItem = item;
        hoverStart = now;
        dismissed = false;
    }
    lastHoverFrame = frame;
    dismissed = dismissed || ImGui::IsMouseDown(ImGuiMouseButton_Left) || ImGui::IsItemActive();
    if (dismissed) return;

    constexpr float delay = 0.12f;
    constexpr float fadeDuration = 0.18f;
    const float opacity = Animation::smoothStep(std::clamp(
        (static_cast<float>(now - hoverStart) - delay) / fadeDuration, 0.0f, 1.0f));
    if (opacity <= 0.0f) return;
    ImFont* tipFont = g_fontUiSmallBold ? g_fontUiSmallBold : ImGui::GetFont();
    ImGui::PushFont(tipFont);
    const ImVec2 padding(7.0f, 4.0f);
    const ImVec2 viewport = ImGui::GetIO().DisplaySize;
    const ImVec2 itemMin = ImGui::GetItemRectMin();
    const ImVec2 itemMax = ImGui::GetItemRectMax();
    const ImVec2 textSize = ImGui::CalcTextSize(text);
    const ImVec2 tooltipSize(textSize.x + padding.x * 2.0f, textSize.y + padding.y * 2.0f);
    constexpr float edge = 8.0f;
    constexpr float gap = 12.0f;
    float posX = itemMin.x + (itemMax.x - itemMin.x - tooltipSize.x) * 0.5f;
    float posY = itemMax.y + gap;
    if (posY + tooltipSize.y > viewport.y - edge)
        posY = itemMin.y - tooltipSize.y - gap;
    posX = std::clamp(posX, edge, std::max(edge, viewport.x - tooltipSize.x - edge));
    posY = std::clamp(posY, edge, std::max(edge, viewport.y - tooltipSize.y - edge));
    const float alpha = opacity * ImGui::GetStyle().Alpha;
    ImGui::SetNextWindowPos(ImVec2(std::round(posX), std::round(posY)), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    if (ImGui::BeginTooltip()) {
        ImGui::Dummy(tooltipSize);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 winPos = ImGui::GetWindowPos();
        const float light = g_lightTheme ? 1.0f : 0.0f;
        const ImVec4 bg = CalmGlassSurface(light, 1.0f, true);
        const ImVec4 border = CalmGlassBorder(light, 1.0f);
        dl->AddRectFilled(winPos, ImVec2(winPos.x + tooltipSize.x, winPos.y + tooltipSize.y),
                          ImGui::ColorConvertFloat4ToU32(ImVec4(bg.x, bg.y, bg.z, bg.w * alpha)), 10.0f);
        dl->AddRect(winPos, ImVec2(winPos.x + tooltipSize.x, winPos.y + tooltipSize.y),
                    ImGui::ColorConvertFloat4ToU32(ImVec4(border.x, border.y, border.z, border.w * alpha)),
                    10.0f, 0, 1.0f);
        const ImVec4 textCol = g_lightTheme ? ImVec4(0.14f, 0.16f, 0.20f, 1) : ImVec4(0.95f, 0.96f, 0.98f, 1);
        dl->AddText(tipFont, tipFont->FontSize,
                    ImVec2(std::round(winPos.x + (tooltipSize.x - textSize.x) * 0.5f),
                           std::round(winPos.y + (tooltipSize.y - textSize.y) * 0.5f)),
                    ImGui::ColorConvertFloat4ToU32(ImVec4(textCol.x, textCol.y, textCol.z, textCol.w * alpha)),
                    text);
        ImGui::EndTooltip();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
}

struct ButtonAnimState {
    float hover = 0.0f;
    float press = 0.0f;
    float clickBounce = 0.0f;
    float repeatAnim = 0.0f;
    float diceToss = 0.0f;
    float shuffleAnim = 0.0f;
    float muteAnim = 0.0f;
    bool prevActive = false;
};
struct ControlAnimationFrame {
    float dt = 0.0f;
    float hoverWeight = 0.0f;
    float pressWeight = 0.0f;
    float toggleWeight = 0.0f;
};

static ControlAnimationFrame g_controlAnimation;
static std::unordered_map<ImGuiID, ButtonAnimState> s_btnAnimMap;

struct ToggleAnimState {
    float progress = 0.0f;
    float hover = 0.0f;
    float press = 0.0f;
    bool initialized = false;
};
static std::unordered_map<ImGuiID, ToggleAnimState> s_toggleAnimMap;

static const ImVec4 kToggleThumbColor(0.95f, 0.96f, 0.98f, 1.0f);

static ImVec4 ToggleTrackColor(float lightSurface, float alpha = 1.0f) {
    return ImLerp(ImVec4(0.17f, 0.19f, 0.23f, alpha),
                  ImVec4(0.73f, 0.74f, 0.77f, alpha), lightSurface);
}

static bool AnimatedToggle(const char* strId, bool* v, const ImVec4& accent, float alpha, float lightSurface) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;

    const ImGuiID id = window->GetID(strId);
    ImVec2 pos = window->DC.CursorPos;
    const float w = 46.0f;
    const float h = 24.0f;
    const ImRect bb(pos, ImVec2(pos.x + w, pos.y + h));
    ImGui::ItemSize(bb, 0.0f);
    if (!ImGui::ItemAdd(bb, id)) return false;

    bool hovered = false, held = false;
    bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

    if (pressed) {
        *v = !(*v);
    }

    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }


    ToggleAnimState& st = s_toggleAnimMap[id];
    if (!st.initialized) {
        st.progress = *v ? 1.0f : 0.0f;
        st.initialized = true;
    }

    float targetProg = *v ? 1.0f : 0.0f;
    float targetHover = hovered ? 1.0f : 0.0f;
    float targetPress = held ? 1.0f : 0.0f;

    st.progress = Animation::follow(st.progress, targetProg, g_controlAnimation.toggleWeight);
    st.hover = Animation::follow(st.hover, targetHover, g_controlAnimation.hoverWeight);
    st.press = Animation::follow(st.press, targetPress, g_controlAnimation.pressWeight);

    ImDrawList* dl = window->DrawList;
    float r = h * 0.5f;

    // Opaque matte colors keep the thumb and track distinct in both themes.
    const ImVec4 off = ToggleTrackColor(lightSurface, alpha);
    const ImVec4 on = ImLerp(off, ImVec4(accent.x, accent.y, accent.z, alpha), 0.83f);
    const ImVec4 track = ImLerp(ImLerp(off, on, st.progress),
                                ImVec4(1.0f, 1.0f, 1.0f, alpha), st.hover * 0.055f);
    const ImVec4 border = ImLerp(ImVec4(1, 1, 1, 0.14f * alpha),
                                 ImVec4(0, 0, 0, 0.16f * alpha), lightSurface);
    dl->AddRectFilled(bb.Min, bb.Max, ImColor(track), r);
    dl->AddRect(bb.Min, bb.Max, ImColor(border), r);
    const ImVec2 thumb(bb.Min.x + r + (w - h) * st.progress, bb.Min.y + r);
    dl->AddCircleFilled(thumb, r - 3.5f - 0.65f * st.press,
                        ImColor(kToggleThumbColor.x, kToggleThumbColor.y, kToggleThumbColor.z, alpha));

    return pressed;
}

static bool IconButton(const char* idStr, IconType icon, ImVec2 size, bool activeState, const ImVec4& accent, float alpha, bool primary = false, float extraVal = 0.0f, float lightSurface = 0.0f, bool dockStyle = false) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;

    const ImGuiID id = window->GetID(idStr);
    ImVec2 pos = window->DC.CursorPos;
    const ImRect bb(pos, ImVec2(pos.x + size.x, pos.y + size.y));
    ImGui::ItemSize(bb, 0.0f);
    if (!ImGui::ItemAdd(bb, id)) return false;

    bool hovered = false, held = false;
    bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

    const float dt = g_controlAnimation.dt;
    double now = ImGui::GetTime();

    ButtonAnimState& st = s_btnAnimMap[id];
    float targetHover = hovered ? 1.0f : 0.0f;
    float targetPress = held ? 1.0f : 0.0f;

    // Лаконичные, быстрые и аккуратные переходы
    st.hover = Animation::follow(st.hover, targetHover, g_controlAnimation.hoverWeight);
    st.press = Animation::follow(st.press, targetPress, g_controlAnimation.pressWeight);
    st.clickBounce = std::max(0.0f, st.clickBounce - 13.0f * dt);
    st.repeatAnim = std::max(0.0f, st.repeatAnim - 4.5f * dt);
    st.diceToss = std::max(0.0f, st.diceToss - 3.8f * dt);
    st.shuffleAnim = std::max(0.0f, st.shuffleAnim - 5.0f * dt);
    st.muteAnim = std::max(0.0f, st.muteAnim - 5.0f * dt);

    if (activeState && !st.prevActive && icon == IconType::Repeat) {
        st.repeatAnim = 1.0f;
    }
    if (activeState && icon == IconType::Dice && st.diceToss <= 0.001f) {
        st.diceToss = 1.0f;
    }
    st.prevActive = activeState;

    if (pressed) {
        st.clickBounce = 1.0f;
        if (icon == IconType::Repeat) {
            st.repeatAnim = 1.0f;
        } else if (icon == IconType::Dice) {
            st.diceToss = 1.0f;
        } else if (icon == IconType::Shuffle) {
            st.shuffleAnim = 1.0f;
        } else if (icon == IconType::Volume || icon == IconType::Mute) {
            st.muteAnim = 1.0f;
        }
    }

    ImDrawList* dl = window->DrawList;
    ImVec2 c(std::floor((bb.Min.x + bb.Max.x) * 0.5f), std::floor((bb.Min.y + bb.Max.y) * 0.5f));

    const bool isCloseBtn = icon == IconType::CloseWin;
    const bool isWindowControl = isCloseBtn || icon == IconType::Minimize ||
                                 icon == IconType::Maximize || icon == IconType::Restore;

    // Микро-смещения для приятного тактильного отклика (аккуратные и сдержанные)
    if (icon == IconType::Prev) {
        c.x -= 1.2f * st.hover;
    } else if (icon == IconType::Next) {
        c.x += 1.2f * st.hover;
    }

    // Физика подбрасывания кубика (Dice Toss) для кнопки рулетки
    if (icon == IconType::Dice && st.diceToss > 0.001f) {
        float p = 1.0f - st.diceToss;
        // Параболическая траектория подбрасывания вверх и приземления
        float tossY = -7.5f * std::sin(p * 3.14159265f);
        // Микро-отскок при приземлении
        if (p > 0.82f) {
            tossY += std::sin((p - 0.82f) / 0.18f * 3.14159265f) * 1.5f;
        }
        c.y += tossY;
    }

    // Расчёт коэффициента масштабирования (scale) с лаконичной физикой
    float bounce = std::sin(st.clickBounce * 3.14159265f) * 0.035f;
    float scale = 1.0f + st.hover * 0.045f - st.press * 0.06f + bounce;
    if (primary) scale *= 1.0f + st.hover * 0.02f;
    if (isCloseBtn) scale = 1.0f - 0.08f * st.press;
    if (dockStyle && size.y >= 32.0f) scale *= 1.10f;

    // Угол поворота иконки (только аккуратные наклоны, без бесконечной прокрутки)
    float iconAngle = 0.0f;
    if (icon == IconType::Dice) {
        if (st.diceToss > 0.001f) {
            float p = 1.0f - st.diceToss;
            // Естественный наклон кости в полёте (без вращения пропеллером)
            iconAngle = std::sin(p * 6.2831853f) * 0.20f;
        } else if (hovered) {
            iconAngle = std::sin(static_cast<float>(now) * 6.0f) * 0.06f;
        }
    } else if (icon == IconType::Settings) {
        iconAngle = Animation::smoothStep(g_settingsAnimProgress) * 3.14159265f + st.hover * 0.15f;
    }

    // Мягкий аккуратный ореол за кнопкой
    if (!dockStyle && !isCloseBtn && (st.hover > 0.01f || activeState)) {
        float glowR = (size.y * 0.5f) * (1.0f + st.hover * 0.20f);
        ImVec4 gCol = activeState
            ? ImVec4(accent.x, accent.y, accent.z, 0.22f * alpha)
            : ImVec4(accent.x, accent.y, accent.z, 0.14f * st.hover * alpha);
        dl->AddCircleFilled(c, glowR, ImColor(gCol), 24);
    }

    // Фоновая подложка кнопки с анимированным масштабированием
    ImVec2 curMin(c.x - size.x * 0.5f * scale, c.y - size.y * 0.5f * scale);
    ImVec2 curMax(c.x + size.x * 0.5f * scale, c.y + size.y * 0.5f * scale);

    if (primary) {
        const ImVec4 idle(0.95f, 0.96f, 0.98f, 0.95f * alpha);
        const ImVec4 hover(1, 1, 1, alpha);
        const ImVec4 press(0.88f, 0.90f, 0.95f, alpha);
        const ImVec4 bg = ImLerp(ImLerp(idle, hover, st.hover), press, st.press);
        dl->AddCircleFilled(c, size.y * 0.5f * scale, ImColor(bg), 32);
    } else if (isWindowControl) {
        const float opacity = (0.25f * st.hover + 0.12f * st.press) * alpha;
        if (opacity > 0.005f) {
            const ImVec4 pastel = ImLerp(ImVec4(0.78f, 0.81f, 0.88f, opacity),
                                         ImVec4(accent.x, accent.y, accent.z, opacity), 0.40f);
            dl->AddRectFilled(curMin, curMax, ImColor(pastel), size.y * 0.42f * scale);
        }
    } else if (dockStyle) {
        const float hoverAlpha = st.hover * 0.045f + st.press * 0.035f;
        const ImVec4 bg = activeState
            ? ImVec4(accent.x, accent.y, accent.z, (0.13f + hoverAlpha) * alpha)
            : ImLerp(ImVec4(1, 1, 1, hoverAlpha * alpha),
                     ImVec4(0.10f, 0.13f, 0.18f, hoverAlpha * alpha), lightSurface);
        const ImVec2 min(c.x - size.x * 0.5f + 2.0f, c.y - size.y * 0.5f + 2.0f);
        const ImVec2 max(c.x + size.x * 0.5f - 2.0f, c.y + size.y * 0.5f - 2.0f);
        dl->AddRectFilled(min, max, ImColor(bg), (size.y - 4.0f) * 0.5f);
    } else {
        const float bgAlpha = held ? 0.32f : (hovered ? 0.22f : (activeState ? 0.16f : 0.08f * st.hover));
        const ImVec4 bg = activeState ? ImVec4(accent.x, accent.y, accent.z, bgAlpha * alpha * 1.55f)
            : ImLerp(ImVec4(1, 1, 1, bgAlpha * alpha),
                     ImVec4(0.10f, 0.13f, 0.18f, bgAlpha * alpha), lightSurface);
        if (bgAlpha > 0.005f) {
            dl->AddRectFilled(curMin, curMax, ImColor(bg), size.y * 0.42f * scale);
        }
    }

    ImU32 fg = primary
        ? ImColor(ImVec4(0.07f, 0.08f, 0.11f, alpha))
        : (activeState ? ImColor(ImLerp(ImVec4(accent.x, accent.y, accent.z, alpha),
                                        ImVec4(accent.x * 0.68f, accent.y * 0.68f, accent.z * 0.68f, alpha), lightSurface))
                       : ImColor(ImLerp(ImVec4(0.92f, 0.94f, 0.98f, (0.80f + 0.20f * st.hover) * alpha),
                                        ImVec4(0.12f, 0.15f, 0.21f, alpha), lightSurface)));

    auto xform = [&](const ImVec2& pt) -> ImVec2 {
        if (std::abs(iconAngle) < 0.001f && std::abs(scale - 1.0f) < 0.001f) {
            return pt;
        }
        float cosA = std::cos(iconAngle);
        float sinA = std::sin(iconAngle);
        float dx = (pt.x - c.x) * scale;
        float dy = (pt.y - c.y) * scale;
        return ImVec2(c.x + dx * cosA - dy * sinA, c.y + dx * sinA + dy * cosA);
    };

    auto drawTransformedRect = [&](ImVec2 minP, ImVec2 maxP, ImU32 col, float rounding = 0.0f) {
        if (std::abs(iconAngle) < 0.001f) {
            dl->AddRectFilled(xform(minP), xform(maxP), col, rounding * scale);
        } else {
            ImVec2 p0 = xform(minP);
            ImVec2 p1 = xform(ImVec2(maxP.x, minP.y));
            ImVec2 p2 = xform(maxP);
            ImVec2 p3 = xform(ImVec2(minP.x, maxP.y));
            dl->AddQuadFilled(p0, p1, p2, p3, col);
        }
    };

    auto drawTransformedRectStroke = [&](ImVec2 minP, ImVec2 maxP, ImU32 col, float rounding = 0.0f, float thick = 1.0f) {
        if (std::abs(iconAngle) < 0.001f) {
            dl->AddRect(xform(minP), xform(maxP), col, rounding * scale, 0, thick * scale);
        } else {
            ImVec2 p0 = xform(minP);
            ImVec2 p1 = xform(ImVec2(maxP.x, minP.y));
            ImVec2 p2 = xform(maxP);
            ImVec2 p3 = xform(ImVec2(minP.x, maxP.y));
            dl->AddQuad(p0, p1, p2, p3, col, thick * scale);
        }
    };

    switch (icon) {
        case IconType::Play: {
            drawTriangle(dl,
                xform(ImVec2(c.x - 3.5f, c.y - 6.5f)),
                xform(ImVec2(c.x - 3.5f, c.y + 6.5f)),
                xform(ImVec2(c.x + 6.5f, c.y)),
                fg
            );
            break;
        }
        case IconType::Pause: {
            drawTransformedRect(ImVec2(c.x - 5.5f, c.y - 6.0f), ImVec2(c.x - 2.0f, c.y + 6.0f), fg, 1.2f);
            drawTransformedRect(ImVec2(c.x + 2.0f, c.y - 6.0f), ImVec2(c.x + 5.5f, c.y + 6.0f), fg, 1.2f);
            break;
        }
        case IconType::Prev: {
            drawTransformedRect(ImVec2(c.x - 6.5f, c.y - 5.5f), ImVec2(c.x - 4.5f, c.y + 5.5f), fg, 1.0f);
            drawTriangle(dl,
                xform(ImVec2(c.x + 5.5f, c.y - 5.5f)),
                xform(ImVec2(c.x + 5.5f, c.y + 5.5f)),
                xform(ImVec2(c.x - 2.0f, c.y)),
                fg
            );
            break;
        }
        case IconType::Next: {
            drawTriangle(dl,
                xform(ImVec2(c.x - 5.5f, c.y - 5.5f)),
                xform(ImVec2(c.x - 5.5f, c.y + 5.5f)),
                xform(ImVec2(c.x + 2.0f, c.y)),
                fg
            );
            drawTransformedRect(ImVec2(c.x + 4.5f, c.y - 5.5f), ImVec2(c.x + 6.5f, c.y + 5.5f), fg, 1.0f);
            break;
        }
        case IconType::Shuffle: {
            float shAnim = st.shuffleAnim;
            float shP = (shAnim > 0.001f) ? std::sin((1.0f - shAnim) * 3.14159265f) : 0.0f;
            float flex = shP * 1.5f;
            float dart = shP * 1.8f;

            // Две элегантно перекрещивающиеся линии с плавным тактильным изгибом при нажатии
            dl->AddLine(xform(ImVec2(c.x - 6.5f, c.y - 4.0f)), xform(ImVec2(c.x + 4.5f + dart, c.y + 4.0f + flex)), fg, 1.8f * scale);
            dl->AddLine(xform(ImVec2(c.x - 6.5f, c.y + 4.0f)), xform(ImVec2(c.x + 4.5f + dart, c.y - 4.0f - flex)), fg, 1.8f * scale);

            // Стрелки на концах перекрестий
            float topArrX = c.x + 4.5f + dart;
            float topArrY = c.y - 4.0f - flex;
            drawTriangle(dl,
                xform(ImVec2(topArrX - 3.2f, topArrY - 2.8f)),
                xform(ImVec2(topArrX + 2.4f, topArrY)),
                xform(ImVec2(topArrX - 3.2f, topArrY + 2.8f)),
                fg
            );

            float botArrX = c.x + 4.5f + dart;
            float botArrY = c.y + 4.0f + flex;
            drawTriangle(dl,
                xform(ImVec2(botArrX - 3.2f, botArrY - 2.8f)),
                xform(ImVec2(botArrX + 2.4f, botArrY)),
                xform(ImVec2(botArrX - 3.2f, botArrY + 2.8f)),
                fg
            );
            break;
        }
        case IconType::Repeat: {
            // Элегантная закруглённая контурная петля
            constexpr float halfW = 6.5f;
            constexpr float halfH = 4.5f;
            drawTransformedRectStroke(ImVec2(c.x - halfW, c.y - halfH),
                                      ImVec2(c.x + halfW, c.y + halfH), fg, 3.8f, 1.8f);

            // Анимация стрелочек внутри кнопки при нажатии (лаконичный импульсный сдвиг по циклу)
            float shift = 0.0f;
            float arrowScale = 1.0f;
            if (st.repeatAnim > 0.001f) {
                float p = 1.0f - st.repeatAnim;
                float impulse = std::sin(p * 3.14159265f);
                shift = impulse * 3.2f;
                arrowScale = 1.0f + impulse * 0.20f;
            }

            // Стрелка сверху, указывающая направо (по часовой стрелке)
            float topX = c.x + 4.0f + shift;
            float topY = c.y - halfH;
            drawTriangle(dl,
                xform(ImVec2(topX - 3.5f * arrowScale, topY - 3.0f * arrowScale)),
                xform(ImVec2(topX + 1.2f * arrowScale, topY)),
                xform(ImVec2(topX - 3.5f * arrowScale, topY + 3.0f * arrowScale)),
                fg
            );

            // Стрелка снизу, указывающая налево
            float botX = c.x - 4.0f - shift;
            float botY = c.y + halfH;
            drawTriangle(dl,
                xform(ImVec2(botX + 3.5f * arrowScale, botY - 3.0f * arrowScale)),
                xform(ImVec2(botX - 1.2f * arrowScale, botY)),
                xform(ImVec2(botX + 3.5f * arrowScale, botY + 3.0f * arrowScale)),
                fg
            );
            break;
        }
        case IconType::Volume:
        case IconType::Mute: {
            const float pulse = std::sin(st.muteAnim * 3.14159265f);
            auto point = [&](float x, float y) { return xform(ImVec2(c.x + x, c.y + y)); };
            const float left = -7.3f - pulse * 0.6f;
            dl->PathLineTo(point(left, -2.5f));
            dl->PathLineTo(point(left + 3.0f, -2.5f));
            dl->PathLineTo(point(left + 6.0f, -5.7f));
            dl->PathLineTo(point(left + 6.0f, 5.7f));
            dl->PathLineTo(point(left + 3.0f, 2.5f));
            dl->PathLineTo(point(left, 2.5f));
            dl->PathStroke(fg, ImDrawFlags_Closed, 1.6f * scale);

            if (icon == IconType::Mute) {
                dl->AddLine(point(2.4f, -2.3f), point(7.0f, 2.3f), fg, 1.6f * scale);
                dl->AddLine(point(7.0f, -2.3f), point(2.4f, 2.3f), fg, 1.6f * scale);
            } else {
                if (extraVal > 0.01f)
                    dl->AddBezierQuadratic(point(1.7f, -2.8f), point(4.0f, 0), point(1.7f, 2.8f), fg, 1.6f * scale);
                if (extraVal > 0.40f)
                    dl->AddBezierQuadratic(point(4.5f, -5.4f), point(9.0f, 0), point(4.5f, 5.4f), fg, 1.6f * scale);
            }
            break;
        }
        case IconType::Dice: {
            drawTransformedRectStroke(ImVec2(c.x - 7.0f, c.y - 7.0f), ImVec2(c.x + 7.0f, c.y + 7.0f), fg, 3.0f, 1.8f);

            // Определение грани кости (при подбрасывании грани динамично сменяются в воздухе)
            int pipFace = 5;
            if (st.diceToss > 0.001f) {
                float p = 1.0f - st.diceToss;
                if (p < 0.82f) {
                    int phase = static_cast<int>(p * 18.0f) % 4;
                    if (phase == 0) pipFace = 2;
                    else if (phase == 1) pipFace = 4;
                    else if (phase == 2) pipFace = 3;
                    else pipFace = 6;
                }
            }

            auto drawDot = [&](float dx, float dy) {
                dl->AddCircleFilled(xform(ImVec2(c.x + dx, c.y + dy)), 1.35f * scale, fg);
            };

            if (pipFace == 1 || pipFace == 3 || pipFace == 5) {
                drawDot(0.0f, 0.0f);
            }
            if (pipFace >= 2) {
                drawDot( 3.2f, -3.2f);
                drawDot(-3.2f,  3.2f);
            }
            if (pipFace >= 4) {
                drawDot(-3.2f, -3.2f);
                drawDot( 3.2f,  3.2f);
            }
            if (pipFace == 6) {
                drawDot(-3.2f,  0.0f);
                drawDot( 3.2f,  0.0f);
            }
            break;
        }
        case IconType::Lyrics: {
            drawTransformedRectStroke(ImVec2(c.x - 6.5f, c.y - 7.0f), ImVec2(c.x + 6.5f, c.y + 7.0f), fg, 2.2f, 1.6f);
            dl->AddLine(xform(ImVec2(c.x - 3.5f, c.y - 3.2f)), xform(ImVec2(c.x + 3.5f, c.y - 3.2f)), fg, 1.6f * scale);
            dl->AddLine(xform(ImVec2(c.x - 3.5f, c.y + 0.0f)), xform(ImVec2(c.x + 2.0f, c.y + 0.0f)), fg, 1.6f * scale);
            dl->AddLine(xform(ImVec2(c.x - 3.5f, c.y + 3.2f)), xform(ImVec2(c.x + 3.5f, c.y + 3.2f)), fg, 1.6f * scale);
            break;
        }
        case IconType::Settings: {
            float rOuter = 5.2f;
            float rInner = 2.4f;
            dl->AddCircle(c, rOuter * scale, fg, 20, 1.6f * scale);
            dl->AddCircleFilled(c, rInner * scale, ImColor(ImVec4(accent.x, accent.y, accent.z, (activeState ? 0.95f : 0.35f) * alpha)), 16);

            for (int k = 0; k < 6; ++k) {
                float toothAngle = k * (3.14159265f / 3.0f);
                float ct = std::cos(toothAngle);
                float stA = std::sin(toothAngle);
                ImVec2 tBase(c.x + ct * (rOuter - 0.5f), c.y + stA * (rOuter - 0.5f));
                ImVec2 tTip (c.x + ct * (rOuter + 2.6f), c.y + stA * (rOuter + 2.6f));
                dl->AddLine(xform(tBase), xform(tTip), fg, 2.4f * scale);
            }
            break;
        }
        case IconType::Minimize: {
            dl->AddLine(xform(ImVec2(c.x - 5.5f, c.y + 1.0f)), xform(ImVec2(c.x + 5.5f, c.y + 1.0f)), fg, 1.8f * scale);
            break;
        }
        case IconType::Maximize: {
            drawTransformedRectStroke(ImVec2(c.x - 5.0f, c.y - 5.0f), ImVec2(c.x + 5.0f, c.y + 5.0f), fg, 1.5f, 1.6f);
            break;
        }
        case IconType::Restore: {
            drawTransformedRectStroke(ImVec2(c.x - 3.0f, c.y - 5.5f), ImVec2(c.x + 5.5f, c.y + 3.0f), fg, 1.2f, 1.5f);
            drawTransformedRectStroke(ImVec2(c.x - 5.5f, c.y - 3.0f), ImVec2(c.x + 3.0f, c.y + 5.5f), fg, 1.2f, 1.5f);
            break;
        }
        case IconType::Refresh: {
            constexpr float radius = 5.2f;
            for (int step = 0; step <= 16; ++step) {
                const float angle = 1.04f + static_cast<float>(step) * (5.24f / 16.0f);
                dl->PathLineTo(xform(ImVec2(c.x + radius * std::cos(angle),
                                           c.y + radius * std::sin(angle))));
            }
            dl->PathStroke(fg, 0, 1.6f * scale);
            dl->PathLineTo(xform(ImVec2(c.x + 5.2f, c.y - 4.2f)));
            dl->PathLineTo(xform(ImVec2(c.x + 5.2f, c.y)));
            dl->PathLineTo(xform(ImVec2(c.x + 0.8f, c.y)));
            dl->PathStroke(fg, 0, 1.6f * scale);
            break;
        }
        case IconType::CloseWin: {
            dl->AddLine(xform(ImVec2(c.x - 5.0f, c.y - 5.0f)), xform(ImVec2(c.x + 5.0f, c.y + 5.0f)), fg, 1.8f * scale);
            dl->AddLine(xform(ImVec2(c.x + 5.0f, c.y - 5.0f)), xform(ImVec2(c.x - 5.0f, c.y + 5.0f)), fg, 1.8f * scale);
            break;
        }
    }

    return pressed;
}

static int findTrackByYmId(const std::string& ymId) {
    const auto found = g_yandexTrackIndices.find(ymId);
    return found == g_yandexTrackIndices.end() ? -1 : found->second;
}


// Единый спокойный материал для всех панелей: лёгкое полупрозрачное стекло,
// без тяжёлых теней и многослойных обводок.
static ImVec4 CalmGlassSurface(float light, float opacity = 1.0f, bool modal = false) {
    ImVec4 c = ImLerp(ImVec4(0.055f, 0.063f, 0.094f, modal ? 0.74f : 0.38f),
                      ImVec4(0.961f, 0.965f, 0.973f, modal ? 0.70f : 0.40f), light);
    c.w *= opacity;
    return c;
}

static ImVec4 CalmGlassBorder(float light, float opacity = 1.0f) {
    ImVec4 c = ImLerp(ImVec4(1.0f, 1.0f, 1.0f, 0.08f),
                      ImVec4(0.10f, 0.12f, 0.16f, 0.08f), light);
    c.w *= opacity;
    return c;
}

static ImVec4 GlassOverlaySurface(float light, const glm::vec3& accent) {
    const ImVec4 dark(accent.r * 0.05f + 0.06f, accent.g * 0.05f + 0.07f, accent.b * 0.05f + 0.09f, 0.80f);
    const ImVec4 bright(accent.r * 0.05f + 0.82f, accent.g * 0.05f + 0.83f, accent.b * 0.05f + 0.85f, 0.80f);
    return ImLerp(dark, bright, light);
}

static ImVec4 SettingsGlassSurface(float light, const glm::vec3& accent) {
    constexpr float kAccentTint = 0.015f;
    const ImVec4 dark(0.082f + accent.r * kAccentTint, 0.082f + accent.g * kAccentTint,
                      0.082f + accent.b * kAccentTint, 0.95f);
    const ImVec4 bright(0.865f + accent.r * kAccentTint, 0.865f + accent.g * kAccentTint,
                        0.865f + accent.b * kAccentTint, 0.90f);
    return ImLerp(dark, bright, light);
}

static ImVec4 MatteSurface(float light, float opacity = 1.0f) {
    ImVec4 c = ImLerp(ImVec4(0.064f, 0.073f, 0.094f, 1.0f),
                      ImVec4(0.935f, 0.942f, 0.952f, 1.0f), light);
    c.w *= opacity;
    return c;
}

static ImVec4 CalmGlassField(float light, float opacity = 1.0f) {
    ImVec4 c = ImLerp(ImVec4(1.0f, 1.0f, 1.0f, 0.055f),
                      ImVec4(0.12f, 0.15f, 0.20f, 0.045f), light);
    c.w *= opacity;
    return c;
}

static bool DrawYandexAuthButton(const char* idStr, ImVec2 size, bool isAuthenticated, const std::string& userName, float alpha, float lightSurface) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;

    const ImGuiID id = window->GetID(idStr);
    ImVec2 pos = window->DC.CursorPos;
    const ImRect bb(pos, ImVec2(pos.x + size.x, pos.y + size.y));
    ImGui::ItemSize(bb, 0.0f);
    if (!ImGui::ItemAdd(bb, id)) return false;

    bool hovered = false, held = false;
    bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

    ImDrawList* dl = window->DrawList;
    ImVec2 c((bb.Min.x + bb.Max.x) * 0.5f, (bb.Min.y + bb.Max.y) * 0.5f);

    const ImVec4 bgCol = CalmGlassField(lightSurface, alpha * (held ? 2.0f : (hovered ? 1.5f : 1.0f)));
    const ImVec4 borderCol = CalmGlassBorder(lightSurface, alpha * (hovered || held ? 1.6f : 1.0f));
    float rounding = size.y * 0.44f;
    dl->AddRectFilled(bb.Min, bb.Max, ImColor(bgCol), rounding);
    dl->AddRect(bb.Min, bb.Max, ImColor(borderCol), rounding, 0, 1.0f);

    // Фирменный круг Яндекс (красный) по центру кнопки
    ImVec2 iconCenter(c.x, c.y);
    float iconRadius = 8.5f;
    ImVec4 ymRed = ImVec4(0.988f, 0.235f, 0.118f, 1.0f * alpha);
    dl->AddCircleFilled(iconCenter, iconRadius, ImColor(ymRed), 24);

    // Буква "Я" внутри круга
    if (g_fontUiBadge) {
        const char* letter = "Я";
        const float fontSize = g_fontUiBadge->FontSize;
        ImVec2 textSz = g_fontUiBadge->CalcTextSizeA(fontSize, FLT_MAX, -1.0f, letter);
        dl->AddText(g_fontUiBadge, fontSize,
                    ImVec2(iconCenter.x - textSz.x * 0.5f, iconCenter.y - textSz.y * 0.5f - 0.5f),
                    ImColor(1.0f, 1.0f, 1.0f, 1.0f * alpha), letter);
    }

    // Мини-индикатор статуса авторизации в правом нижнем углу кнопки
    ImVec2 badgePos(bb.Max.x - 5.5f, bb.Max.y - 5.5f);
    float badgeR = 3.8f;

    // Тёмный контур подложки вокруг индикатора
    dl->AddCircleFilled(badgePos, badgeR + 1.2f, ImColor(0.06f, 0.07f, 0.10f, 1.0f * alpha), 16);

    if (isAuthenticated) {
        // Зелёная точка со стилизованной векторной галочкой
        ImVec4 greenCol = ImVec4(0.18f, 0.85f, 0.44f, 1.0f * alpha);
        dl->AddCircleFilled(badgePos, badgeR, ImColor(greenCol), 16);

        ImU32 checkCol = ImColor(1.0f, 1.0f, 1.0f, 1.0f * alpha);
        dl->AddLine(ImVec2(badgePos.x - 1.6f, badgePos.y + 0.1f),
                    ImVec2(badgePos.x - 0.3f, badgePos.y + 1.4f), checkCol, 1.2f);
        dl->AddLine(ImVec2(badgePos.x - 0.3f, badgePos.y + 1.4f),
                    ImVec2(badgePos.x + 1.6f, badgePos.y - 1.2f), checkCol, 1.2f);
    } else {
        // Красная точка со стилизованным векторным крестиком
        ImVec4 redCol = ImVec4(0.88f, 0.28f, 0.28f, 0.95f * alpha);
        dl->AddCircleFilled(badgePos, badgeR, ImColor(redCol), 16);

        ImU32 crossCol = ImColor(1.0f, 1.0f, 1.0f, 0.95f * alpha);
        dl->AddLine(ImVec2(badgePos.x - 1.2f, badgePos.y - 1.2f),
                    ImVec2(badgePos.x + 1.2f, badgePos.y + 1.2f), crossCol, 1.1f);
        dl->AddLine(ImVec2(badgePos.x - 1.2f, badgePos.y + 1.2f),
                    ImVec2(badgePos.x + 1.2f, badgePos.y - 1.2f), crossCol, 1.1f);
    }

    if (hovered) {
        if (isAuthenticated) {
            std::string tip = "Яндекс Музыка: " + (userName.empty() ? std::string("Подключено") : userName) + "\nНажмите для управления аккаунтом";
            showItemTooltip(tip.c_str());
        } else {
            showItemTooltip("Яндекс Музыка: Не авторизован\nНажмите для входа в аккаунт");
        }
    }

    return pressed;
}

static void DrawPanelDepth(ImVec2 min, ImVec2 max, float rounding, float light, float opacity,
                           bool joinedAtTop = false) {
    if (opacity <= 0.01f || max.x - min.x < 12.0f || max.y - min.y < 12.0f) return;

    const ImDrawFlags corners = joinedAtTop ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersAll;
    ImDrawList* panel = ImGui::GetWindowDrawList();
    // Одна едва заметная рамка; никаких теней, градиентов и внутренних полос.
    panel->PushClipRect(ImVec2(min.x, min.y + (joinedAtTop ? 1.0f : 0.0f)), max, false);
    panel->AddRect(ImVec2(min.x + 0.5f, min.y + 0.5f),
                   ImVec2(max.x - 0.5f, max.y - 0.5f),
                   ImColor(CalmGlassBorder(light, opacity)),
                   rounding, corners, 1.0f);
    panel->PopClipRect();
}

static void DrawMatteFinish(ImDrawList&, ImVec2, ImVec2, float, float, float,
                            ImDrawFlags = ImDrawFlags_RoundCornersAll, bool = false) {
    // Плоское полупрозрачное стекло: без градиентов и внутренних теней.
}

static void DrawWindowMaterial(float light, float opacity = 1.0f) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImRect bounds = window->Rect();
    ImDrawList& draw = *window->DrawList;
    // Keep ImGui's scrollbar above the finish when the window needs to scroll.
    const ImVec2 materialClip(bounds.Max.x - window->ScrollbarSizes.x, bounds.Max.y - window->ScrollbarSizes.y);
    draw.PushClipRect(bounds.Min, materialClip, false);
    DrawMatteFinish(draw, bounds.Min, bounds.Max, window->WindowRounding, light, opacity);
    draw.PopClipRect();
    DrawPanelDepth(bounds.Min, bounds.Max, window->WindowRounding, light, opacity);
}

static constexpr float kSearchSegmentWidth = 82.0f;
static constexpr float kSearchToggleWidth = kSearchSegmentWidth * 3.0f;

static bool DrawSearchSourceToggle(SearchSource& source, const ImVec4& accent, float itemH, float lightSurface) {
    bool changed = false;
    const float segmentWidth = kSearchSegmentWidth;
    const float totalW = kSearchToggleWidth;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImGui::PushID("##SearchSourceToggleWidget");
    bool clicked = ImGui::InvisibleButton("##ToggleBtn", ImVec2(totalW, itemH));
    bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();

    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }

    if (clicked) {
        const float localX = ImGui::GetIO().MousePos.x - p.x;
        const int index = std::clamp(static_cast<int>(localX / segmentWidth), 0, 2);
        const auto next = static_cast<SearchSource>(index);
        changed = source != next;
        source = next;
    }

    static float s_toggleAnim = 0.0f;
    const float targetAnim = static_cast<float>(source);
    s_toggleAnim = Animation::follow(s_toggleAnim, targetAnim, g_controlAnimation.toggleWeight);

    const float rounding = 12.0f;
    const ImVec2 pMax(p.x + totalW, p.y + itemH);
    const ImVec4 border = CalmGlassBorder(lightSurface);
    dl->AddRectFilled(p, pMax, ImColor(CalmGlassField(lightSurface)), rounding);
    const float thumbX = p.x + s_toggleAnim * segmentWidth;
    const ImVec4 thumbColor = ImLerp(ImLerp(ToggleTrackColor(0.0f), accent, 0.32f),
                                     ImVec4(accent.x, accent.y, accent.z, 0.24f), lightSurface);
    dl->AddRectFilled(ImVec2(thumbX, p.y), ImVec2(thumbX + segmentWidth, pMax.y), ImColor(thumbColor), rounding);
    dl->AddRect(p, pMax, ImColor(border), rounding);

    ImFont* font = g_boldInterfaceFont ? g_fontLibraryToggleBold : g_fontLibraryToggle;
    if (!font) font = ImGui::GetFont();
    const float fontSize = font->FontSize;
    // Share one baseline so descenders do not shift an entire label.
    const ImFontGlyph* cap = font->FindGlyphNoFallback(0x041B); // Л
    const float capCenter = cap ? (cap->Y0 + cap->Y1) * 0.5f : fontSize * 0.5f;
    const float textY = std::round(p.y + itemH * 0.5f - capCenter);
    const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
    const auto drawLabel = [&](const char* label, float centerX) {
        float inkLeft = FLT_MAX;
        float inkRight = -FLT_MAX;
        float advance = 0.0f;
        for (const char* ch = label; *ch;) {
            unsigned int codepoint = 0;
            ch += ImTextCharFromUtf8(&codepoint, ch, nullptr);
            const ImFontGlyph* glyph = font->FindGlyph(static_cast<ImWchar>(codepoint));
            if (!glyph) continue;
            if (glyph->Visible) {
                inkLeft = std::min(inkLeft, advance + glyph->X0);
                inkRight = std::max(inkRight, advance + glyph->X1);
            }
            advance += glyph->AdvanceX;
        }
        const float inkCenterX = (inkLeft <= inkRight ? inkLeft + inkRight : advance) * 0.5f;
        const ImVec2 pos(std::round(centerX - inkCenterX), textY);
        dl->AddText(font, fontSize, pos, ink, label);
    };
    drawLabel("Локально", p.x + segmentWidth * 0.5f);
    drawLabel("Яндекс", p.x + segmentWidth * 1.5f);
    drawLabel("SoundCloud", p.x + segmentWidth * 2.5f);

    return changed;
}

// ------------------ РЕНДЕР ДЕБАГ-МОНИТОРА ПРОИЗВОДИТЕЛЬНОСТИ ------------------
enum class FrameRate { Paused = 4, Standard = 30, Panel = 60, Active = 120 };

static void renderDebugOverlay(FrameRate frameRate, const glm::vec3& accentColor, int windowW, int windowH) {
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

        const auto percentileRow = [&](const char* label, const TimingSamples& timing) {
            if (timing.p95 <= 0.0f) return;
            std::snprintf(value, sizeof(value), "%.2f / %.2f ms", timing.p95, timing.p99);
            row(label, neutral, value);
        };
        percentileRow("Frame p95/99", g_frameIntervals);
        percentileRow("CPU p95/99", g_cpuTimings);
        percentileRow("GPU p95/99", g_gpuTimings);

        std::snprintf(value, sizeof(value), "%.1f MB", g_telemetryRamMb);
        row("RAM", neutral, value);
        const auto& submitted = g_renderProfiler.lastCounters();
        std::snprintf(value, sizeof(value), "%u draws / %u tris", submitted.draws, submitted.triangles);
        row("Submitted", neutral, value);
        std::snprintf(value, sizeof(value), "%u binds / %u blits", submitted.textureBinds, submitted.blits);
        row("GL transfers", neutral, value);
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
        std::snprintf(value, sizeof(value), "%d FPS · %s", static_cast<int>(frameRate), label);
        row("MODE", isActivelyAnimating ? good : ImVec4(0.55f, 0.70f, 0.95f, 1.0f), value);

        ImGui::Separator();
        ImGui::TextColored(ImVec4(0.42f, 0.47f, 0.58f, 1.0f), "F3 — close");
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(3);
}

// ------------------ РАЗМЫТИЕ ФОНА ПОД МОДАЛЬНЫМ РЕДАКТОРОМ ------------------
// Дешёвый frosted-glass blur: захватываем уже нарисованный фон (3D + UI)
// в текстуру, несколько раз уменьшаем и возвращаем обратно с GL_LINEAR.
// Такой подход не требует отдельного шейдера и хорошо смотрится на тёмной теме.
struct ScreenBlur {
    static constexpr int kLevels = 4;
    GLuint smallFBO[kLevels] = {};
    GLuint smallTex[kLevels] = {};
    int w = 0;
    int h = 0;
    int sw[kLevels] = {};
    int sh[kLevels] = {};
    bool reusable = false;
    int activeTrack = -1;
    bool playing = false;
    AAMode antialiasing = AAMode::MSAA;
    bool reflections = true;
    uint64_t coverRevision = 0;
    uint64_t badgeRevision = 0;

    size_t bytes() const {
        size_t total = 0;
        for (int i = 0; i < kLevels; ++i)
            total += static_cast<size_t>(sw[i]) * sh[i];
        return 4 * total;
    }

    void destroy() {
        for (int i = 0; i < kLevels; ++i) {
            if (smallFBO[i]) glDeleteFramebuffers(1, &smallFBO[i]);
            if (smallTex[i]) glDeleteTextures(1, &smallTex[i]);
        }
        for (int i = 0; i < kLevels; ++i) {
            smallFBO[i] = 0;
            smallTex[i] = 0;
            sw[i] = 0;
            sh[i] = 0;
        }
        w = 0;
        h = 0;
        reusable = false;
    }

    bool makeTarget(GLuint* tex, GLuint* fbo, int tw, int th) {
        glGenTextures(1, tex);
        glBindTexture(GL_TEXTURE_2D, *tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glGenFramebuffers(1, fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
        const bool ok = (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return ok;
    }

    bool ensure(int width, int height) {
        if (width <= 0 || height <= 0) return false;
        if (w == width && h == height && smallFBO[0] != 0) return true;
        destroy();
        w = width;
        h = height;
        const int divisors[kLevels] = {4, 8, 16, 32};
        for (int i = 0; i < kLevels; ++i) {
            sw[i] = (std::max)(1, w / divisors[i]);
            sh[i] = (std::max)(1, h / divisors[i]);
            if (!makeTarget(&smallTex[i], &smallFBO[i], sw[i], sh[i])) {
                destroy();
                return false;
            }
        }
        glBindTexture(GL_TEXTURE_2D, 0);
        return true;
    }

    void blit(GLuint readFbo, int rw, int rh, GLuint drawFbo, int dw, int dh) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, drawFbo);
        glBlitFramebuffer(0, 0, rw, rh, 0, 0, dw, dh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }

    void disableBlitClipping() {
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDisable(GL_BLEND);
    }

    void capture() {
        disableBlitClipping();
        // The default back buffer has zero samples. Downsample it directly.
        blit(0, w, h, smallFBO[0], sw[0], sh[0]);
        for (int i = 1; i < kLevels; ++i)
            blit(smallFBO[i - 1], sw[i - 1], sh[i - 1], smallFBO[i], sw[i], sh[i]);

        // Вверх по пирамиде: результат остаётся в smallTex[0].
        for (int i = kLevels - 2; i >= 0; --i)
            blit(smallFBO[i + 1], sw[i + 1], sh[i + 1], smallFBO[i], sw[i], sh[i]);
    }

    void present() {
        disableBlitClipping();
        blit(smallFBO[0], sw[0], sh[0], 0, w, h);

        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
};

static ScreenBlur g_screenBlur;

static void DrawFrostedBackdropSurface(ImDrawList& draw, const ImVec2& pMin, const ImVec2& pMax,
                                       float rounding, ImDrawFlags flags, const ImVec4& surface,
                                       float imageAlpha, int fbWidth, int fbHeight) {
    const ImVec2 viewport = ImGui::GetIO().DisplaySize;
    if (viewport.x > 0.0f && viewport.y > 0.0f && imageAlpha > 0.001f && g_screenBlur.ensure(fbWidth, fbHeight)) {
        const ImVec2 uvMin(pMin.x / viewport.x, 1.0f - pMin.y / viewport.y);
        const ImVec2 uvMax(pMax.x / viewport.x, 1.0f - pMax.y / viewport.y);
        draw.AddCallback([](const ImDrawList*, const ImDrawCmd*) {
            g_screenBlur.capture();
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }, nullptr);
        draw.AddCallback(ImDrawCallback_ResetRenderState, nullptr);
        draw.AddImageRounded((ImTextureID)(intptr_t)g_screenBlur.smallTex[0], pMin, pMax, uvMin, uvMax,
                             ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, imageAlpha)), rounding, flags);
    }
    draw.AddRectFilled(pMin, pMax, ImGui::GetColorU32(surface), rounding, flags);
}

// Матовое стекло для выпадающих панелей: размываем уже нарисованный фон и кладём сверху тонировку.
static void DrawFrostedBackdrop(ImDrawList& draw, const ImVec2& pMin, const ImVec2& pMax,
                                float rounding, ImDrawFlags flags, float light, const glm::vec3& accent,
                                int fbWidth, int fbHeight) {
    DrawFrostedBackdropSurface(draw, pMin, pMax, rounding, flags, GlassOverlaySurface(light, accent),
                               1.0f, fbWidth, fbHeight);
}

static constexpr float kContextRowPadX = 8.0f;
static constexpr float kContextRowPadY = 4.0f;
static constexpr float kContextMenuPadding = 7.0f;
static constexpr float kContextRowGap = 2.0f;

static bool RoundedMenuItem(const char* label, const glm::vec3& accent, const bool* check = nullptr) {
    const ImVec2 textSize = ImGui::CalcTextSize(label);
    const ImVec2 rowSize(std::max(ImGui::GetContentRegionAvail().x, textSize.x + kContextRowPadX * 2.0f + (check ? 20.0f : 0.0f)),
                         textSize.y + kContextRowPadY * 2.0f);
    const ImVec4 clear(0, 0, 0, 0);
    ImGui::PushStyleColor(ImGuiCol_Header, clear);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, clear);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, clear);
    ImGui::PushStyleColor(ImGuiCol_Text, clear);
    const bool pressed = ImGui::Selectable(label, false, ImGuiSelectableFlags_NoPadWithHalfSpacing, rowSize);
    ImGui::PopStyleColor(4);

    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool active = ImGui::IsItemActive();
    if (active || ImGui::IsItemHovered()) {
        dl->AddRectFilled(min, max, ImColor(accent.r, accent.g, accent.b, active ? 0.28f : 0.17f), 7.0f);
    }
    const ImVec2 textPos(std::round(min.x + kContextRowPadX), std::round((min.y + max.y - textSize.y) * 0.5f));
    const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
    dl->AddText(textPos, ink, label);
    if (check && *check) {
        const float x = max.x - kContextRowPadX - 10.0f;
        const float y = (min.y + max.y) * 0.5f;
        dl->PathLineTo(ImVec2(x, y));
        dl->PathLineTo(ImVec2(x + 3.0f, y + 3.0f));
        dl->PathLineTo(ImVec2(x + 9.0f, y - 3.0f));
        dl->PathStroke(ink, 0, 1.6f);
    }
    return pressed;
}

int main() {
    AppLog("=== JewelFlow Starting ===");
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    timeBeginPeriod(1);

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

    if (!glfwInit()) {
        timeEndPeriod(1);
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
        glfwTerminate();
        timeEndPeriod(1);
        return -1;
    }

    HWND hwnd = glfwGetWin32Window(window);
    applyWindows11FrameStyle(hwnd);
    SmtcManager::instance().init(hwnd);
    YandexMusicManager::instance().init(getExeDir());
    g_lyricsFetcher.setDownloadedLyricsProvider([](const std::wstring& path) {
        return YandexMusicManager::instance().fetchDownloadedLyrics(path);
    });

    if (GLFWmonitor* primary = glfwGetPrimaryMonitor()) {
        if (const GLFWvidmode* mode = glfwGetVideoMode(primary)) {
            glfwSetWindowPos(window, (mode->width - 1380) / 2, (mode->height - 800) / 2);
            if (mode->refreshRate > 0) {
                g_monitorRefreshRate = mode->refreshRate;
            }
        }
    }

    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);
    glfwSetDropCallback(window, dropCallback);
    glfwSetScrollCallback(window, scrollCallback);
    glfwSetWindowRefreshCallback(window, [](GLFWwindow*) { g_windowNeedsRedraw = true; });
    glfwSetFramebufferSizeCallback(window, [](GLFWwindow*, int, int) { g_windowNeedsRedraw = true; });
    gladLoadGLLoader((GLADloadproc)glfwGetProcAddress);
    glEnable(GL_MULTISAMPLE);

    glClearColor(0.04f, 0.045f, 0.06f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glfwSwapBuffers(window);
    glfwShowWindow(window);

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
        const auto addFont = [&](const char* path, float size, const ImWchar* ranges) -> ImFont* {
            ImFont* font = io.Fonts->AddFontFromFileTTF(path, size, &uiFontConfig, ranges);
            if (font && hasSymbolFont) {
                ImFontConfig mergeConfig = uiFontConfig;
                mergeConfig.MergeMode = true;
                io.Fonts->AddFontFromFileTTF(symbolFontPath, size, &mergeConfig, musicRanges);
            }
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

    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 330");
    if (ImGui_ImplOpenGL3_CreateDeviceObjects()) {
        // The GL texture keeps the bitmap. Keep font sources for a possible rebuild.
        io.Fonts->ClearTexData();
    }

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

    AudioEngine audio;
    audio.init();

    Renderer renderer;
    renderer.init();
    g_coverTextures.init();

    loadSettingsFromDisk(audio);
    queuePlaylistFromDisk();
    renderer.setAAMode(g_savedAAMode);
    renderer.setReflectionsEnabled(g_savedReflections);
    renderer.setParallaxEnabled(g_savedParallax);
    float themeProgress = g_lightTheme ? 1.0f : 0.0f;

    // Инициализация аппаратных таймеров OpenGL для дебаг-монитора (0% CPU оверхед)
    if (GLAD_GL_VERSION_3_3 && glGenQueries != nullptr) {
        glGenQueries(kGpuQueryCount, g_gpuQueries);
        g_gpuQueriesInitialized = true;
    }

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
    double lastTime = glfwGetTime();
    double lastPresentedFrameStart = 0.0;
    FrameRate previousFrameRate = FrameRate::Paused;
    bool wasMeasuring = false;
    enum class FileDialog { None, Tracks, Folder, EditorCover };
    FileDialog fileDialog = FileDialog::None;

    glm::vec3 currentThemeAccent(0.95f, 0.26f, 0.42f);

    auto processDownloads = [&] {
        for (auto& download : YandexMusicManager::instance().pollCompletedDownloads()) {
            const auto path = normalizedTrackPath(download.localPath);
            if (!download.error.empty() || path.empty()) {
                g_downloadOrigins.erase(download.trackId);
                showNotice("Не удалось скачать «" + download.title + "»: " + download.error);
                continue;
            }
            const auto known = g_trackPaths.find(path);
            if (known != g_trackPaths.end() && known->second >= 0) {
                g_downloadOrigins.erase(download.trackId);
                const int index = known->second;
                if (applyDownloadedMetadata(g_playlist[index], download)) {
                    invalidateTrackBadge(index);
                    g_searchDirty = true;
                    rebuildVisibleIndicesIfNeeded();
                }
                if (requestTrackPlayback(index, audio)) focusTrackOnShelf(index, g_visibleIndices);
            } else if (known != g_trackPaths.end() || enqueueTrackForLoad(path)) {
                g_waitingDownloads.insert_or_assign(path, std::move(download));
            }
        }
    };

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
        if (g_pendingPlayback.path == g_playlist[index].widePath) {
            g_pendingPlayback = {};
            audio.cancelPendingFile();
        }
        if (g_activePlayingTrack == index) {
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
    };

    while (!glfwWindowShouldClose(window)) {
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
                case FileDialog::None: break;
            }
            // Time spent in a native file picker is outside the rendering loop.
            lastActiveTime = glfwGetTime();
            lastTime = lastActiveTime;
            lastPresentedFrameStart = 0.0;
            wasMeasuring = false;
        }
        double frameStart = glfwGetTime();

        bool isMinimized = IsIconic(hwnd) || (glfwGetWindowAttrib(window, GLFW_ICONIFIED) != 0);
        if (isMinimized) {
            lastPresentedFrameStart = 0.0;
            // Окно свёрнуто: ожидаем события SMTC / клики по кнопкам панели задач или таймаут 80 мс.
            // При клике в шторке Windows вызов PostMessage(hwnd, WM_NULL) мгновенно будит поток (0 мс задержки).
            glfwWaitEventsTimeout(0.08);
            double now = glfwGetTime();
            lastTime = now;

            // 1. Приём обложек из сети (ленивая загрузка в VRAM)
            for (const auto& item : g_coverFetcher.pollCompleted()) {
                applyFetchedCover(item, now, lastActiveTime);
            }
            processEditorJobs(audio);

            // 2. Очередь загрузки треков в фоне
            if (pollLibraryLoader(audio, now)) lastActiveTime = now;

            // 2.5. Приём завершённых онлайн-скачиваний из Яндекс Музыки
            processDownloads();

            rebuildVisibleIndicesIfNeeded();

            // 3. Обработка команд SMTC (Play, Pause, Next, Prev, Stop)
            processMediaActions(audio, now, lastActiveTime);
            if (applyPendingPlayback(audio, discFlightProgress)) lastActiveTime = now;
            audio.update();

            // 4. Автоматическое переключение на следующий трек при завершении
            checkTrackEndAndAdvance(audio, now, lastActiveTime);

            // 5. Синхронизация статуса воспроизведения с SMTC и миниатюрой
            syncSmtcPlaybackState(audio);

            continue;
        }

        glfwPollEvents();
        g_windowNeedsRedraw = false;

        double now = glfwGetTime();
        float dt = std::clamp(static_cast<float>(now - lastTime), 0.0001f, 0.05f);
        lastTime = now;
        if (!ImGui::GetCurrentContext()->InputEventsQueue.empty()) lastActiveTime = now;
        g_controlAnimation = {
            dt,
            Animation::followWeight(20.0f, dt),
            Animation::followWeight(28.0f, dt),
            Animation::followWeight(24.0f, dt)
        };
        const float targetSettings = g_showSettingsWindow ? 1.0f : 0.0f;
        const float settingsDuration = g_showSettingsWindow ? 0.28f : 0.21f;
        g_settingsAnimProgress = Animation::advance(g_settingsAnimProgress, targetSettings, dt / settingsDuration);

        // Мгновенная обработка команд SMTC и панели задач в активном режиме
        processMediaActions(audio, now, lastActiveTime);

        // Приём завершённых онлайн-скачиваний из Яндекс Музыки
        processDownloads();

        // Асинхронный поиск в Яндекс Музыке с дебаунсом 280 мс
        if (g_searchSource != SearchSource::Local) {
            const std::string_view curQuery = g_searchQuery;
            if (curQuery != g_ymLastSearchQuery) {
                resetYandexSearch();
                g_ymLastSearchTypingTime = now;
                g_ymLastSearchQuery = curQuery;
            }
            if (curQuery.length() >= 2 && now - g_ymLastSearchTypingTime > 0.28 && g_ymSubmittedQuery != curQuery) {
                submitYandexSearch();
            }
        }

        const bool libraryChanged = pollLibraryLoader(audio, now);
        if (libraryChanged) lastActiveTime = now;

        // Приём завершённых фоновых загрузок обложек из сети (ленивая загрузка в VRAM)
        for (const auto& item : g_coverFetcher.pollCompleted()) {
            applyFetchedCover(item, now, lastActiveTime);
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
        bool mouseMoved = (std::abs(mouseX - lastMouseX) > 0.25 || std::abs(mouseY - lastMouseY) > 0.25);
        if (mouseMoved || io.MouseDown[0] || io.MouseDown[1] || io.MouseWheel != 0.0f) {
            lastActiveTime = now;
        }
        lastMouseX = mouseX;
        lastMouseY = mouseY;

        audio.update();

        // Кинематографичный 3D-параллакс камеры вслед за курсором мыши:
        // Динамически оживляет акриловые грани и отражения в полу
        float normMouseX = (w > 0) ? static_cast<float>((mouseX - w * 0.5) / (w * 0.5)) : 0.0f;
        float normMouseY = (h > 0) ? static_cast<float>((mouseY - h * 0.5) / (h * 0.5)) : 0.0f;
        bool parallaxActive = !g_lyricsInspectMode && !isMinimized && (mouseX >= 0 && mouseX <= w && mouseY >= 0 && mouseY <= h);
        if (removalPhase == RemovalPhase::Idle) renderer.updateParallax(normMouseX, normMouseY, dt, parallaxActive);

        const bool visibleTracksChanged = rebuildVisibleIndicesIfNeeded();

        // Плавная анимация 3D-разворота бокса (Lyrics / Караоке на задней стороне)
        float targetInspect = (g_lyricsInspectMode && !g_playlist.empty()) ? 1.0f : 0.0f;
        if (g_inspectProgress != targetInspect) {
            const float duration = targetInspect == 1.0f ? 0.38f : 0.32f;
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

        // Скролл полки мышью и плавный автоскролл у краёв (отключён, когда открыт режим осмотра задней стороны бокса)
        if (removalPhase == RemovalPhase::Idle && !io.WantCaptureMouse && !g_visibleIndices.empty() && !g_roulette.active && g_inspectProgress < 0.1f) {
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Right) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
                g_targetScroll -= io.MouseDelta.x * 0.0045f;
                lastActiveTime = now;
            } else if (mouseY > 85 && mouseY < h - 115) {
                float edgeZone = 85.0f;
                if (mouseX < edgeZone && mouseX >= 0) {
                    float factor = (edgeZone - static_cast<float>(mouseX)) / edgeZone;
                    g_targetScroll -= factor * 1.35f * dt;
                    lastActiveTime = now;
                } else if (mouseX > w - edgeZone && mouseX <= w) {
                    float factor = (static_cast<float>(mouseX) - (w - edgeZone)) / edgeZone;
                    g_targetScroll += factor * 1.35f * dt;
                    lastActiveTime = now;
                }
            }
        }

        bool isScrolling = false;
        if (removalPhase != RemovalPhase::Idle) {
            g_targetScroll = g_shelfScroll;
        } else if (!g_visibleIndices.empty()) {
            float maxScroll = (std::max)(0.0f, (static_cast<float>(g_visibleIndices.size()) - 1.0f) * kSpacing);
            const float overscroll = kSpacing * 1.5f;
            g_targetScroll = std::clamp(g_targetScroll, -overscroll, maxScroll + overscroll);

            // Мягкий возврат (rubber band / spring back) при выходе за пределы крайних обложек
            const float scrollBoundary = std::clamp(g_targetScroll, 0.0f, maxScroll);
            if (g_targetScroll != scrollBoundary) {
                g_targetScroll = Animation::follow(g_targetScroll, scrollBoundary,
                                                   Animation::followWeight(10.0f, dt), 0.0005f);
            }

            float diffScroll = g_targetScroll - g_shelfScroll;
            if (std::abs(diffScroll) > 0.0001f) {
                g_shelfScroll = Animation::follow(g_shelfScroll, g_targetScroll,
                                                  Animation::followWeight(13.5f, dt), 0.0001f);
                isScrolling = true;
                lastActiveTime = now;
            } else {
                g_shelfScroll = g_targetScroll;
            }
        } else {
            g_targetScroll = 0.0f;
            g_shelfScroll = 0.0f;
        }

        if (g_roulette.active) {
            hoverIndex = g_roulette.currentTrack;
        } else if (io.WantCaptureMouse || g_visibleIndices.empty() || mouseY < 75.0 || g_inspectProgress > 0.1f) {
            hoverIndex = -1;
            cachedPickIndex = -1;
        } else if (mouseMoved || isScrolling || libraryChanged || visibleTracksChanged) {
            // Во время пролистывания полки обложки непрерывно реагируют на курсор:
            // Луч проверяется каждый кадр движения, обеспечивая живой тактильный отклик
            cachedPickIndex = renderer.pickTrack(mouseX, mouseY, g_visibleIndices, g_hoverWeights, g_shelfScroll);
            hoverIndex = cachedPickIndex;
        } else {
            hoverIndex = cachedPickIndex;
        }

        constexpr float dockH = 92.0f;
        constexpr float dockBottom = 18.0f;
        constexpr float dockCoverSize = 60.0f;
        constexpr float dockCoverInset = 16.0f;
        const float dockW = std::min(932.0f, static_cast<float>(w) - 32.0f);
        const float dockX = (w - dockW) * 0.5f;
        const float dockRestY = static_cast<float>(h) - dockH - dockBottom;
        const float zoneWidth = std::clamp(w * 0.18f, 90.0f, 240.0f);
        const ImVec2 zoneMin(14.0f, 82.0f);
        const ImVec2 zoneMax(std::min(w - 12.0f, zoneWidth), std::max(95.0f, dockRestY - 26.0f));
        const auto insideZone = [&](float x, float y) {
            return x >= zoneMin.x && x <= zoneMax.x && y >= zoneMin.y && y <= zoneMax.y;
        };
        const auto captureRemovalPose = [&](int track) {
            const auto slot = std::find(g_visibleIndices.begin(), g_visibleIndices.end(), track);
            if (slot == g_visibleIndices.end()) return false;
            const float lift = track == g_activePlayingTrack
                ? (1.0f - std::cos(static_cast<float>(now) * 6.4f)) * 0.011f : 0.0f;
            removal = renderer.removalPose(track, static_cast<int>(slot - g_visibleIndices.begin()),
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
            const auto slot = std::find(g_visibleIndices.begin(), g_visibleIndices.end(), removal.track);
            removal.slot = slot == g_visibleIndices.end() ? -1 : static_cast<int>(slot - g_visibleIndices.begin());
        }

        if (removalPhase == RemovalPhase::Idle && !io.WantCaptureMouse && !g_roulette.active &&
            !g_lyricsInspectMode && g_inspectProgress < 0.01f && hoverIndex >= 0 &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            removalPhase = RemovalPhase::Pressed;
            pressPosition = ImVec2(static_cast<float>(mouseX), static_cast<float>(mouseY));
            pressedTrack = hoverIndex;
        }

        bool zoneArmed = removalFromDrag && removalPhase == RemovalPhase::Removing;
        const bool shelfInterrupted = glfwGetWindowAttrib(window, GLFW_FOCUSED) == GLFW_FALSE ||
                                      g_lyricsInspectMode || g_roulette.active;
        if (removalPhase == RemovalPhase::Pressed) {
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

        if (removalPhase == RemovalPhase::Dragging) {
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

        if (removalPhase == RemovalPhase::Returning || removalPhase == RemovalPhase::Removing) {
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
        if (hoverIndex != g_lastHoverIndex) {
            if (g_lastHoverIndex >= 0 &&
                g_lastHoverIndex < static_cast<int>(g_hoverWeights.size()) &&
                g_lastHoverIndex != hoverIndex &&
                g_hoverWeights[g_lastHoverIndex] > 0.0f &&
                std::find(g_activeHover.begin(), g_activeHover.end(), g_lastHoverIndex) == g_activeHover.end()) {
                g_activeHover.push_back(g_lastHoverIndex);
            }
            g_lastHoverIndex = hoverIndex;
        }
        if (hoverIndex >= 0 && hoverIndex < static_cast<int>(g_hoverWeights.size()) &&
            g_hoverWeights[hoverIndex] < 1.0f &&
            std::find(g_activeHover.begin(), g_activeHover.end(), hoverIndex) == g_activeHover.end()) {
            g_activeHover.push_back(hoverIndex);
        }

        const float shelfHoverWeight = g_activeHover.empty() ? 0.0f
            : Animation::followWeight(g_roulette.active ? 18.0f : 14.0f, dt);
        for (size_t k = 0; k < g_activeHover.size(); ) {
            const int idx = g_activeHover[k];
            if (idx < 0 || idx >= static_cast<int>(g_hoverWeights.size())) {
                g_activeHover[k] = g_activeHover.back();
                g_activeHover.pop_back();
                continue;
            }

            float& w = g_hoverWeights[idx];
            const float targetW = (idx == hoverIndex) ? 1.0f : 0.0f;
            w = Animation::follow(w, targetW, shelfHoverWeight);
            if (w != targetW) {
                lastActiveTime = now;
                ++k;
            } else {
                g_activeHover[k] = g_activeHover.back();
                g_activeHover.pop_back();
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

        checkTrackEndAndAdvance(audio, now, lastActiveTime);

        int accentSourceIdx = g_roulette.active ? g_roulette.currentTrack : g_activePlayingTrack;
        glm::vec3 targetAccent = (accentSourceIdx >= 0 && accentSourceIdx < static_cast<int>(g_playlist.size()))
            ? g_playlist[accentSourceIdx].accentColor
            : glm::vec3(0.95f, 0.26f, 0.42f);
        currentThemeAccent = renderer.getCurrentAccent();

        float targetHud = (!g_playlist.empty()) ? 1.0f : 0.0f;
        if (hudAlpha != targetHud) {
            hudAlpha = Animation::follow(hudAlpha, targetHud, Animation::followWeight(14.0f, dt));
        }

        // ------------------ АДАПТИВНАЯ ЧАСТОТА КАДРОВ ------------------
        const bool isActivelyAnimating = (now - lastActiveTime < 0.75) ||
                                         (now - g_lastScrollTime < 0.75) ||
                                         renderer.isAccentTransitioning() ||
                                         isScrolling ||
                                         g_roulette.active ||
                                         g_settingsAnimProgress != targetSettings ||
                                         (g_showTrackEditor && g_editorAnim != (g_editorClosing ? 0.0f : 1.0f)) ||
                                         (discFlightProgress < 1.0f && g_selectedTrack != -1) ||
                                         !g_pendingLoadQueue.empty();

        // ------------------ ЗАМЕР GPU И СБОР ТЕЛЕМЕТРИИ ------------------
        if (g_gpuQueriesInitialized && g_showDebugOverlay) {
            // Собираем завершённые замеры GPU из кольцевого буфера без ожидания процессора
            for (int i = 0; i < kGpuQueryCount; ++i) {
                if (g_gpuQueryInFlight[i]) {
                    GLint available = 0;
                    glGetQueryObjectiv(g_gpuQueries[i], GL_QUERY_RESULT_AVAILABLE, &available);
                    if (available) {
                        GLuint64 elapsedNs = 0;
                        glGetQueryObjectui64v(g_gpuQueries[i], GL_QUERY_RESULT, &elapsedNs);
                        g_accumGpuTimeNs += elapsedNs;
                        g_gpuTimings.add(static_cast<float>(elapsedNs) / 1.0e6f);
                        g_gpuQueryInFlight[i] = false;
                    }
                }
            }
        }

        bool gpuQueryActive = false;
        if (g_gpuQueriesInitialized && g_showDebugOverlay && !g_gpuQueryInFlight[g_gpuQueryWriteIdx]) {
            glBeginQuery(GL_TIME_ELAPSED, g_gpuQueries[g_gpuQueryWriteIdx]);
            g_gpuQueryInFlight[g_gpuQueryWriteIdx] = true;
            gpuQueryActive = true;
        }

        RenderProfiler* renderProfiler = g_showDebugOverlay ? &g_renderProfiler : nullptr;
        if (renderProfiler) renderProfiler->beginFrame();
        int rouletteHi = g_roulette.active ? g_roulette.currentTrack : -1;
        const bool visibleTexturesPending = ensureVisibleTextures(w, h, g_activePlayingTrack, g_selectedTrack, rouletteHi);

        const float dockY = dockRestY + (1.0f - hudAlpha) * 45.0f;
        const glm::vec2 dockCoverCenter(dockX + dockCoverInset + dockCoverSize * 0.5f, dockY + dockH * 0.5f);
        const auto renderShelf = [&] {
            renderer.renderShelf(g_playlist, g_coverTextures, g_visibleIndices, g_hoverWeights, g_shelfScroll,
                                 g_selectedTrack, g_activePlayingTrack, rouletteHi,
                                 discFlightProgress, g_inspectProgress, g_inspectFrontFlip,
                                 static_cast<float>(now), targetAccent, removal, dockCoverCenter, dockCoverSize, renderProfiler);
        };
        // A modal editor keeps the settled backdrop while its controls are rendered live.
        const bool stableBackdrop = removalPhase == RemovalPhase::Idle &&
                                    g_showTrackEditor && !g_editorClosing && g_editorAnim >= 1.0f && !themeMoving &&
                                    !libraryChanged && !visibleTracksChanged && !visibleTexturesPending &&
                                    !renderer.isAccentTransitioning() && !isScrolling;
        const bool reuseBackdrop = stableBackdrop && g_screenBlur.reusable &&
                                   g_screenBlur.w == w && g_screenBlur.h == h &&
                                   g_screenBlur.activeTrack == g_activePlayingTrack &&
                                   g_screenBlur.playing == audio.isPlaying() &&
                                   g_screenBlur.antialiasing == renderer.getAAMode() &&
                                   g_screenBlur.reflections == renderer.isReflectionsEnabled() &&
                                   g_screenBlur.coverRevision == g_coverTextures.revision() &&
                                   g_screenBlur.badgeRevision == g_badgeRevision;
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
            lastActiveTime = now;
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
        if (!g_showSettingsWindow && g_settingsAnimProgress == 0.0f && !io.WantTextInput) {
            bool ctrl = io.KeyCtrl;
            bool shift = io.KeyShift;

            // Воспроизведение / Пауза: Space
            if (ImGui::IsKeyPressed(ImGuiKey_Space)) {
                togglePlayback(audio, g_visibleIndices.empty() ? -1 : g_visibleIndices.front());
                lastActiveTime = now;
            }

            // Следующий трек: Ctrl + Right, N, Period (>)
            if ((ctrl && ImGui::IsKeyPressed(ImGuiKey_RightArrow)) ||
                ImGui::IsKeyPressed(ImGuiKey_N) ||
                (!ctrl && ImGui::IsKeyPressed(ImGuiKey_Period))) {
                const auto& listToUse = g_visibleIndices.empty() ? std::vector<int>{displayTrackIdx} : g_visibleIndices;
                int nextIdx = getNextTrackIndex(listToUse, true);
                if (nextIdx >= 0 && requestTrackPlayback(nextIdx, audio)) {
                    focusTrackOnShelf(nextIdx, g_visibleIndices);
                }
                lastActiveTime = now;
            }

            // Предыдущий трек: Ctrl + Left, P, Comma (<)
            if ((ctrl && ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) ||
                ImGui::IsKeyPressed(ImGuiKey_P) ||
                (!ctrl && ImGui::IsKeyPressed(ImGuiKey_Comma))) {
                if (g_pendingPlayback.path.empty() && audio.getPlaybackPosition() > 3.0f) {
                    audio.seekTo(0.0f);
                } else {
                    const auto& listToUse = g_visibleIndices.empty() ? std::vector<int>{displayTrackIdx} : g_visibleIndices;
                    int prevIdx = getPrevTrackIndex(listToUse);
                    if (prevIdx >= 0 && requestTrackPlayback(prevIdx, audio)) {
                        focusTrackOnShelf(prevIdx, g_visibleIndices);
                    }
                }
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
                saveSettingsToDisk(audio);
                lastActiveTime = now;
            }

            // Режим повтора (Repeat/Loop): Ctrl+R или T
            if ((ctrl && ImGui::IsKeyPressed(ImGuiKey_R)) || ImGui::IsKeyPressed(ImGuiKey_T)) {
                LoopMode lm = audio.getLoopMode();
                if (lm == LoopMode::All) audio.setLoopMode(LoopMode::Track);
                else if (lm == LoopMode::Track) audio.setLoopMode(LoopMode::None);
                else audio.setLoopMode(LoopMode::All);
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
            if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_R) && !g_visibleIndices.empty()) {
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
                if (g_lyricsInspectMode && g_annotationActiveLine >= 0) {
                    g_annotationActiveLine = -1;
                } else if (g_lyricsInspectMode) {
                    g_lyricsInspectMode = false;
                } else if (g_searchQuery[0] != '\0') {
                    g_searchQuery[0] = '\0';
                    g_searchDirty = true;
                    resetYandexSearch();
                }
                lastActiveTime = now;
            }
        }

        // ================== 1. ЗАДНЯЯ СТОРОНА 3D-БОКСА: АВТОПОИСК ТЕКСТА И РЕЖИМ КАРАОКЕ ==================
        const float backAlpha = glm::smoothstep(0.60f, 1.0f, g_inspectProgress)
                              * (1.0f - glm::smoothstep(0.0f, 0.16f, g_inspectFrontFlip));
        if (backAlpha > 0.0f && !g_playlist.empty()) {
            const auto& curTrack = g_playlist[displayTrackIdx];
            glm::vec4 boxRect = renderer.getInspectBoxScreenRect();
            float boxW = boxRect.z - boxRect.x;
            float boxH = boxRect.w - boxRect.y;

            if (boxW > 120.0f && boxH > 120.0f) {
                auto lyricsSnapshot = g_lyricsFetcher.getLyrics(curTrack.widePath);
                if (lyricsSnapshot->status == LyricsStatus::None) {
                    triggerAutoLyricsForTrack(displayTrackIdx, audio);
                    lyricsSnapshot = g_lyricsFetcher.getLyrics(curTrack.widePath);
                }
                const auto& lyr = *lyricsSnapshot;

                // Определение масштаба: 0 = стандарт (оконный ~800p), 1 = средний (1080p), 2 = крупный (1440p QHD / 4K)
                int scaleTier = 0;
                if (boxH >= 860.0f) {
                    scaleTier = 2;
                } else if (boxH >= 650.0f) {
                    scaleTier = 1;
                }

                ImFont* fontBase = (scaleTier == 2 && g_fontMainLarge) ? g_fontMainLarge :
                                   (scaleTier == 1 && g_fontMainMed) ? g_fontMainMed : g_fontMain;
                ImFont* fontTitle = (scaleTier == 2 && g_fontTitleLarge) ? g_fontTitleLarge :
                                    (scaleTier == 1 && g_fontTitleMed) ? g_fontTitleMed : g_fontTitleBold;
                ImFont* fontArtist = (scaleTier == 2 && g_fontArtistLarge) ? g_fontArtistLarge :
                                     (scaleTier == 1 && g_fontArtistMed) ? g_fontArtistMed : g_fontArtistMedium;
                ImFont* fontLyrics = g_boldInterfaceFont
                    ? (scaleTier == 2 ? g_fontLyricsLargeBold : scaleTier == 1 ? g_fontLyricsMedBold : g_fontLyricsRegularBold)
                    : (scaleTier == 2 ? g_fontLyricsLarge : scaleTier == 1 ? g_fontLyricsMed : g_fontLyricsRegular);
                ImFont* fontLyricsActive = g_boldInterfaceFont
                    ? (scaleTier == 2 ? g_fontLyricsActiveLargeBold : scaleTier == 1 ? g_fontLyricsActiveMedBold : g_fontLyricsActiveRegularBold)
                    : (scaleTier == 2 ? g_fontLyricsActiveLarge : scaleTier == 1 ? g_fontLyricsActiveMed : g_fontLyricsActiveRegular);

                ImGui::SetNextWindowPos(ImVec2(boxRect.x, boxRect.y), ImGuiCond_Always);
                ImGui::SetNextWindowSize(ImVec2(boxW, boxH), ImGuiCond_Always);

                ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f)); // Прозрачный — лежит прямо на 3D-грани бокса!
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.45f * backAlpha));
                ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.75f * backAlpha));
                ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.95f * backAlpha));

                ImGui::Begin("##BackOfBoxLyricsSurface", nullptr,
                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);
                if (fontBase) ImGui::PushFont(fontBase);

                ImDrawList* bdl = ImGui::GetWindowDrawList();
                ImVec2 wp = ImGui::GetWindowPos();

                float hdrGradH = (scaleTier == 2) ? 96.0f : ((scaleTier == 1) ? 82.0f : 68.0f);
                float padX = (scaleTier == 2) ? 22.0f : ((scaleTier == 1) ? 18.0f : 16.0f);

                // Полупрозрачная затемнённая подложка-градиент под шапкой
                bdl->AddRectFilledMultiColor(
                    ImVec2(wp.x, wp.y),
                    ImVec2(wp.x + boxW, wp.y + hdrGradH),
                    ImColor(0.02f, 0.03f, 0.05f, 0.65f * backAlpha),
                    ImColor(0.02f, 0.03f, 0.05f, 0.65f * backAlpha),
                    ImColor(0.0f, 0.0f, 0.0f, 0.0f),
                    ImColor(0.0f, 0.0f, 0.0f, 0.0f)
                );
                // Тонкая акцентная линия-разделитель под шапкой
                bdl->AddLine(
                    ImVec2(wp.x + padX, wp.y + hdrGradH),
                    ImVec2(wp.x + boxW - padX, wp.y + hdrGradH),
                    ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.28f * backAlpha),
                    1.0f
                );

                // Верхняя шапка заднего вкладыша: номер трека, название, артист
                char trkNumBuf[32];
                std::snprintf(trkNumBuf, sizeof(trkNumBuf), "TRACK %02d", displayTrackIdx + 1);
                float trkNumY = (scaleTier == 2) ? 9.0f : ((scaleTier == 1) ? 8.0f : 7.0f);
                bdl->AddText(
                    ImVec2(wp.x + padX + 2.0f, wp.y + trkNumY),
                    ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.90f * backAlpha),
                    trkNumBuf
                );

                int maxTitleLen = (boxW > 950.0f) ? 48 : ((boxW > 680.0f) ? 36 : 24);
                int maxArtistLen = (boxW > 950.0f) ? 54 : ((boxW > 680.0f) ? 40 : 28);
                std::string hdrTitle = truncateUtf8(curTrack.title, maxTitleLen);
                std::string hdrArtist = truncateUtf8(curTrack.artist, maxArtistLen);

                const float btnSz = (scaleTier == 2) ? 30.0f : ((scaleTier == 1) ? 26.0f : 24.0f);
                const float closeBtnX = boxW - btnSz - (scaleTier == 2 ? 16.0f : 12.0f);
                const float btnY = (scaleTier == 2) ? 12.0f : ((scaleTier == 1) ? 11.0f : 10.0f);
                const float retryBtnX = closeBtnX - btnSz - 6.0f;
                const ImVec2 buttonSize(btnSz, btnSz);
                const ImVec4 buttonAccent(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1.0f);

                ImGui::SetCursorPos(ImVec2(closeBtnX, btnY));
                if (IconButton("##CloseInspectBox", IconType::CloseWin, buttonSize, false, buttonAccent, backAlpha)) {
                    g_lyricsInspectMode = false;
                    g_annotationActiveLine = -1;
                    lastActiveTime = now;
                }
                if (ImGui::IsItemHovered()) showItemTooltip("Закрыть текст песни");

                ImGui::SetCursorPos(ImVec2(retryBtnX, btnY));
                if (IconButton("##RetryLyrics", IconType::Refresh, buttonSize, false, buttonAccent, backAlpha)) {
                    int durSec = static_cast<int>(std::round(audio.getDuration()));
                    g_lyricsFetcher.forceRefresh(curTrack.widePath, curTrack.title, curTrack.artist, durSec, curTrack.hasEmbeddedLyrics);
                    lastActiveTime = now;
                }
                if (ImGui::IsItemHovered()) showItemTooltip("Найти текст заново");

                // Бейдж режима (KARAOKE • LRCLIB / TEXT • GENIUS)
                std::string badgeStr = lyr.sourceBadge.empty() ? "LYRICS" : lyr.sourceBadge;
                ImVec2 bSz = ImGui::CalcTextSize(badgeStr.c_str());
                float pillW = bSz.x + (scaleTier == 2 ? 28.0f : 22.0f);
                float pillH = (scaleTier == 2) ? 28.0f : ((scaleTier == 1) ? 24.0f : 22.0f);
                float pillX = retryBtnX - pillW - (scaleTier == 2 ? 10.0f : 8.0f);
                float pillY = btnY + (btnSz - pillH) * 0.5f;

                ImVec4 pillBg = (lyr.status == LyricsStatus::FoundSynced)
                    ? ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.22f * backAlpha)
                    : ImVec4(1.0f, 1.0f, 1.0f, 0.08f * backAlpha);
                bdl->AddRectFilled(ImVec2(wp.x + pillX, wp.y + pillY),
                                   ImVec2(wp.x + pillX + pillW, wp.y + pillY + pillH),
                                   ImColor(pillBg), pillH * 0.5f);
                bdl->AddRect(ImVec2(wp.x + pillX, wp.y + pillY),
                             ImVec2(wp.x + pillX + pillW, wp.y + pillY + pillH),
                             ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.55f * backAlpha), pillH * 0.5f);

                // Пульсирующая точка синхронизации караоке
                if (lyr.status == LyricsStatus::FoundSynced) {
                    float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(now) * 5.0f);
                    float dotRadius = (scaleTier == 2) ? 3.5f : 3.0f;
                    float dotX = wp.x + pillX + (scaleTier == 2 ? 12.0f : 9.0f);
                    bdl->AddCircleFilled(
                        ImVec2(dotX, wp.y + pillY + pillH * 0.5f),
                        dotRadius,
                        ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, (0.6f + 0.4f * pulse) * backAlpha)
                    );
                }

                ImGui::SetCursorPos(ImVec2(pillX + (lyr.status == LyricsStatus::FoundSynced ? (scaleTier == 2 ? 20.0f : 16.0f) : 10.0f), pillY + (pillH - bSz.y) * 0.5f));
                ImGui::TextColored(ImVec4(0.96f, 0.98f, 1.0f, backAlpha), "%s", badgeStr.c_str());

                // Заголовок трека с тенью
                float titleY = (scaleTier == 2) ? 28.0f : ((scaleTier == 1) ? 24.0f : 21.0f);
                float artistY = (scaleTier == 2) ? 66.0f : ((scaleTier == 1) ? 54.0f : 45.0f);
                float titleX = padX + 2.0f;

                if (fontTitle) ImGui::PushFont(fontTitle);
                ImGui::SetCursorPos(ImVec2(titleX + 1.0f, titleY + 1.0f));
                ImGui::TextColored(ImVec4(0.01f, 0.02f, 0.04f, 0.70f * backAlpha), "%s", hdrTitle.c_str());
                ImGui::SetCursorPos(ImVec2(titleX, titleY));
                ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, backAlpha), "%s", hdrTitle.c_str());
                if (fontTitle) ImGui::PopFont();

                // Исполнитель
                if (fontArtist) ImGui::PushFont(fontArtist);
                ImGui::SetCursorPos(ImVec2(titleX + 1.0f, artistY + 1.0f));
                ImGui::TextColored(ImVec4(0.01f, 0.02f, 0.04f, 0.50f * backAlpha), "%s", hdrArtist.c_str());
                ImGui::SetCursorPos(ImVec2(titleX, artistY));
                ImGui::TextColored(ImVec4(0.78f, 0.83f, 0.92f, 0.95f * backAlpha), "%s", hdrArtist.c_str());
                if (fontArtist) ImGui::PopFont();

                // Область прокрутки текста на задней крышке бокса
                float contentTop = (scaleTier == 2) ? 104.0f : ((scaleTier == 1) ? 88.0f : 72.0f);
                float footerH = (scaleTier == 2) ? 44.0f : ((scaleTier == 1) ? 38.0f : 34.0f);
                float contentH = boxH - contentTop - footerH;

                // Аккуратная полупрозрачная подложка под текст для идеальной читаемости
                float platePadX = (scaleTier == 2) ? 20.0f : ((scaleTier == 1) ? 16.0f : 14.0f);
                float plateTop = contentTop - 4.0f;
                float plateBottom = boxH - footerH + 4.0f;
                ImVec2 plateMin(wp.x + platePadX, wp.y + plateTop);
                ImVec2 plateMax(wp.x + boxW - platePadX, wp.y + plateBottom);
                float plateRounding = (scaleTier == 2) ? 18.0f : 14.0f;

                const float plateOpacity = 0.30f;

                // 1. Мягкая объёмная тень подложки
                bdl->AddRectFilled(
                    ImVec2(plateMin.x - 2.0f, plateMin.y),
                    ImVec2(plateMax.x + 2.0f, plateMax.y + 4.0f),
                    ImColor(0.0f, 0.0f, 0.0f, (plateOpacity * 0.60f) * backAlpha),
                    plateRounding + 2.0f
                );

                // 2. Полупрозрачная тонированная основа (Dark Frosted Glass)
                bdl->AddRectFilled(
                    plateMin,
                    plateMax,
                    ImColor(0.035f, 0.042f, 0.058f, plateOpacity * backAlpha),
                    plateRounding
                );

                // 3. Вертикальный градиент глубины (чуть светлее сверху, глубже снизу)
                bdl->AddRectFilledMultiColor(
                    plateMin,
                    plateMax,
                    ImColor(0.04f, 0.05f, 0.07f, (plateOpacity * 0.40f) * backAlpha),
                    ImColor(0.04f, 0.05f, 0.07f, (plateOpacity * 0.40f) * backAlpha),
                    ImColor(0.015f, 0.02f, 0.03f, (plateOpacity * 0.80f) * backAlpha),
                    ImColor(0.015f, 0.02f, 0.03f, (plateOpacity * 0.80f) * backAlpha)
                );

                // 4. Тонкая аккуратная рамка по периметру
                bdl->AddRect(
                    plateMin,
                    plateMax,
                    ImColor(1.0f, 1.0f, 1.0f, 0.09f * backAlpha),
                    plateRounding,
                    0,
                    1.0f
                );

                // 5. Деликатный световой блик на верхней кромке подложки
                bdl->AddLine(
                    ImVec2(plateMin.x + plateRounding, plateMin.y + 0.5f),
                    ImVec2(plateMax.x - plateRounding, plateMin.y + 0.5f),
                    ImColor(1.0f, 1.0f, 1.0f, 0.20f * backAlpha),
                    1.0f
                );

                ImGui::SetCursorPos(ImVec2(platePadX, contentTop));

                static std::wstring lyricsScrollPath;
                static LyricsStatus lyricsScrollStatus = LyricsStatus::None;
                static float manualScrollTarget = 0.0f;
                static float manualScrollFrom = 0.0f;
                static double manualScrollStarted = 0.0;
                static double lyricsManualUntil = 0.0;
                static bool followingKaraoke = false;
                static float autoScrollFrom = 0.0f;
                static float autoScrollTarget = 0.0f;
                static double autoScrollStarted = 0.0;
                static float autoScrollDuration = 0.25f;
                const bool lyricsReady = lyr.status == LyricsStatus::FoundPlain || lyr.status == LyricsStatus::FoundSynced;
                if (lyricsScrollPath != curTrack.widePath || (lyricsReady && lyricsScrollStatus != lyr.status)) {
                    lyricsScrollPath = curTrack.widePath;
                    lyricsScrollStatus = lyr.status;
                    g_annotationActiveLine = -1;
                    g_annotationCardHasSnapshot = false;
                    g_annotationCardSnapshot.clear();
                    g_annotationCardRectValid = false;
                    g_annotationCardAnim = 0.0f;
                    manualScrollTarget = manualScrollFrom = 0.0f;
                    manualScrollStarted = now;
                    followingKaraoke = false;
                    lyricsManualUntil = 0.0;
                    ImGui::SetNextWindowScroll(ImVec2(0, 0));
                }

                if (lyr.status == LyricsStatus::FoundPlain && g_annotationActiveLine >= 0) {
                    bool activeValid = false;
                    for (const auto& ann : lyr.annotations) {
                        if (ann.lineStart >= 0 && ann.lineStart <= g_annotationActiveLine &&
                            ann.lineEnd >= g_annotationActiveLine) {
                            activeValid = true;
                            break;
                        }
                    }
                    if (!activeValid) g_annotationActiveLine = -1;
                }
                if (lyr.status != LyricsStatus::FoundPlain) {
                    g_annotationCardHasSnapshot = false;
                    g_annotationCardSnapshot.clear();
                    g_annotationCardRectValid = false;
                    g_annotationCardAnim = 0.0f;
                }
                ImGui::BeginChild("##LyricsScrollRegion", ImVec2(boxW - platePadX * 2.0f, contentH), false,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                const float regionW = ImGui::GetContentRegionAvail().x;
                static LyricsLayout lyricsLayout;
                const bool syncedLyrics = lyr.status == LyricsStatus::FoundSynced;
                float karaokeScroll = -1.0f;
                float wrapWidth = regionW - 24.0f;
                // Reuse layout across nearby widths while the back of the box is moving.
                if (g_inspectProgress != targetInspect || g_inspectFrontFlip != targetFrontFlip) {
                    wrapWidth = std::floor(wrapWidth / 24.0f) * 24.0f;
                }
                ImFont* regular = fontLyrics ? fontLyrics : ImGui::GetFont();
                ImFont* headingFont = fontTitle ? fontTitle : ImGui::GetFont();
                int activeKaraokeIdx = -1;
                if (syncedLyrics && !lyr.lines.empty()) {
                    const float curSec = audio.getPlaybackPosition();
                    const auto nextLine = std::upper_bound(lyr.lines.begin(), lyr.lines.end(), curSec + 0.12f,
                        [](float time, const LyricLine& line) { return time < line.timeSec; });
                    activeKaraokeIdx = static_cast<int>(nextLine - lyr.lines.begin()) - 1;
                }
                if (!lyr.lines.empty()) {
                    lyricsLayout.update(lyricsSnapshot, std::max(1.0f, std::floor(wrapWidth)), scaleTier,
                                        regular, headingFont, activeKaraokeIdx,
                                        fontLyricsActive ? fontLyricsActive : regular);
                }

                if (lyr.status == LyricsStatus::Loading) {
                    lastActiveTime = now;
                    float midY = contentH * 0.42f;
                    const char* loadMsg = "Автопоиск текста (LRCLIB / Genius)...";
                    if (fontLyrics) ImGui::PushFont(fontLyrics);
                    ImVec2 mSz = ImGui::CalcTextSize(loadMsg);
                    ImGui::SetCursorPos(ImVec2((regionW - mSz.x) * 0.5f, midY));
                    ImGui::TextColored(ImVec4(0.88f, 0.92f, 0.98f, backAlpha), "%s", loadMsg);
                    if (fontLyrics) ImGui::PopFont();

                    // Анимированный индикатор волн поиска
                    ImDrawList* cdl = ImGui::GetWindowDrawList();
                    ImVec2 cwp = ImGui::GetWindowPos();
                    float waveBaseX = cwp.x + regionW * 0.5f - (scaleTier == 2 ? 34.0f : 24.0f);
                    float waveBaseY = cwp.y + midY + (scaleTier == 2 ? 56.0f : 44.0f);
                    float bSpacing = (scaleTier == 2) ? 15.0f : 11.0f;
                    float bWidth = (scaleTier == 2) ? 7.0f : 5.0f;
                    for (int b = 0; b < 5; ++b) {
                        float hWave = (scaleTier == 2 ? 8.0f : 6.0f) + (scaleTier == 2 ? 16.0f : 12.0f) * std::abs(std::sin(static_cast<float>(now) * 6.0f + b * 0.9f));
                        cdl->AddRectFilled(
                            ImVec2(waveBaseX + b * bSpacing, waveBaseY - hWave),
                            ImVec2(waveBaseX + b * bSpacing + bWidth, waveBaseY + hWave),
                            ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, backAlpha),
                            2.5f
                        );
                    }
                } else if (lyr.status == LyricsStatus::NotFound || lyr.status == LyricsStatus::None || lyr.lines.empty()) {
                    float midY = contentH * 0.42f;
                    const char* nfMsg = (lyr.status == LyricsStatus::None) ? "Загрузка информации о тексте..." : "Текст для этого трека не найден";
                    if (fontLyrics) ImGui::PushFont(fontLyrics);
                    ImVec2 mSz = ImGui::CalcTextSize(nfMsg);
                    ImGui::SetCursorPos(ImVec2((regionW - mSz.x) * 0.5f, midY));
                    ImGui::TextColored(ImVec4(0.72f, 0.76f, 0.85f, backAlpha), "%s", nfMsg);
                    if (fontLyrics) ImGui::PopFont();
                } else if (lyr.status == LyricsStatus::FoundSynced) {
                    // --- РЕЖИМ КАРАОКЕ С ТАЙМКОДАМИ И КЛИКОМ ДЛЯ ПЕРЕМОТКИ ---
                    const int activeIdx = activeKaraokeIdx;

                    ImGui::Dummy(ImVec2(1.0f, contentH * 0.35f));
                    const float originY = ImGui::GetCursorPosY();
                    const ImVec2 origin = ImGui::GetCursorScreenPos();
                    ImDrawList* cdl = ImGui::GetWindowDrawList();
                    const auto [first, end] = lyricsLayout.visibleRows(cdl->GetClipRectMin().y - origin.y - 4.0f,
                                                                     cdl->GetClipRectMax().y - origin.y + 4.0f);

                    for (int i = first; i < end; ++i) {
                        bool isCurrent = (i == activeIdx);
                        int dist = (activeIdx >= 0) ? std::abs(i - activeIdx) : i;
                        const auto& row = lyricsLayout.row(i);
                        const float rowH = row.height;
                        ImGui::SetCursorPosY(originY + lyricsLayout.offset(i));

                        ImGui::PushID(i);
                        ImVec2 rowScreenPos = ImGui::GetCursorScreenPos();
                        if (ImGui::InvisibleButton("##KaraokeLineBtn", ImVec2(regionW, rowH))) {
                            float dur = audio.getDuration();
                            if (dur > 0.0f) {
                                audio.seekTo(std::clamp(lyr.lines[i].timeSec / dur, 0.0f, 1.0f));
                            }
                        }
                        bool lineHovered = ImGui::IsItemHovered();
                        ImGui::PopID();

                        if (!isCurrent && lineHovered) {
                            cdl->AddRectFilled(
                                ImVec2(rowScreenPos.x + 8.0f, rowScreenPos.y + 1.0f),
                                ImVec2(rowScreenPos.x + regionW - 8.0f, rowScreenPos.y + rowH - 1.0f),
                                ImColor(1.0f, 1.0f, 1.0f, 0.05f * backAlpha),
                                6.0f
                            );
                        }

                        float lineAlpha = isCurrent
                            ? 1.0f
                            : (lineHovered ? 0.95f : std::clamp(0.82f - static_cast<float>(dist) * 0.08f, 0.35f, 0.78f));

                        ImVec4 textCol = isCurrent
                            ? ImVec4(1.0f, 1.0f, 1.0f, backAlpha)
                            : ImVec4(0.88f, 0.92f, 0.98f, lineAlpha * backAlpha);

                        const float textY = rowScreenPos.y + (rowH - row.text.y) * 0.5f - 2.0f;
                        lyricsLayout.drawCentered(cdl, i, regular, rowScreenPos.x + regionW * 0.5f,
                                                  textY, ImColor(textCol));
                    }

                    ImGui::SetCursorPosY(originY + lyricsLayout.offset(static_cast<int>(lyr.lines.size())));
                    ImGui::Dummy(ImVec2(1.0f, contentH * 0.40f));

                    if (activeIdx >= 0) {
                        karaokeScroll = originY + lyricsLayout.offset(activeIdx) +
                                        lyricsLayout.row(activeIdx).height * 0.5f - contentH * 0.45f;
                        karaokeScroll = std::max(0.0f, karaokeScroll);
                    }
                } else {
                    // --- ОБЫЧНЫЙ ТЕКСТ ПЕСНИ (GENIUS / LRCLIB PLAIN) ---
                    ImGui::Dummy(ImVec2(1.0f, 8.0f));
                    ImDrawList* cdl = ImGui::GetWindowDrawList();
                    const float originY = ImGui::GetCursorPosY();
                    const ImVec2 origin = ImGui::GetCursorScreenPos();
                    const ImVec2 savedCursor = ImGui::GetCursorPos();
                    const auto [first, end] = lyricsLayout.visibleRows(cdl->GetClipRectMin().y - origin.y,
                                                                     cdl->GetClipRectMax().y - origin.y);
                    const bool mouseOverCard = g_annotationCardRectValid &&
                        ImGui::IsMouseHoveringRect(g_annotationCardRectMin, g_annotationCardRectMax);
                    int hoveredLine = -1;
                    for (int i = first; i < end; ++i) {
                        const std::string& txt = lyr.lines[i].text;
                        if (txt.empty()) continue;
                        const auto& row = lyricsLayout.row(i);
                        const bool annotated = std::any_of(lyr.annotations.begin(), lyr.annotations.end(),
                            [i](const LyricAnnotation& a) {
                                return a.lineStart >= 0 && a.lineStart <= i && a.lineEnd >= i;
                            });
                        const float centerX = origin.x + regionW * 0.5f;
                        const float rowW = std::min(std::max(row.text.x + 28.0f, 80.0f), std::max(1.0f, regionW - 8.0f));
                        const ImVec2 rowMin(centerX - rowW * 0.5f, origin.y + row.offset);
                        const ImVec2 rowMax(centerX + rowW * 0.5f, origin.y + row.offset + row.height);
                        bool hovered = false;
                        if (annotated) {
                            ImGui::PushID(i);
                            ImGui::SetCursorScreenPos(rowMin);
                            ImGui::InvisibleButton("##annLine", ImVec2(std::max(1.0f, rowW), std::max(1.0f, row.height)));
                            hovered = ImGui::IsItemHovered() && !mouseOverCard;
                            ImGui::PopID();
                        }
                        if (hovered) {
                            hoveredLine = i;
                            g_annotationActiveLine = i;
                            g_annotationHoverTime = now;
                            g_annotationAnchor = ImVec2(centerX + row.text.x * 0.5f + 6.0f,
                                                        rowMin.y + row.height * 0.5f);
                            g_annotationAnchorValid = true;
                            lastActiveTime = now;
                        } else if (annotated && g_annotationActiveLine == i) {
                            g_annotationAnchor = ImVec2(centerX + row.text.x * 0.5f + 6.0f,
                                                        rowMin.y + row.height * 0.5f);
                            g_annotationAnchorValid = true;
                        }
                        const bool active = annotated && g_annotationActiveLine == i;
                        if (annotated) {
                            const float bgAlpha = active ? 0.12f : (hovered ? 0.09f : 0.045f);
                            cdl->AddRectFilled(rowMin, rowMax,
                                ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b,
                                        bgAlpha * backAlpha), 10.0f);
                            const float markerX = std::clamp(centerX - row.text.x * 0.5f - 11.0f,
                                                             rowMin.x + 5.0f, rowMax.x - 5.0f);
                            const float markerH = std::max(14.0f, row.height - 12.0f);
                            const float markerY = rowMin.y + (row.height - markerH) * 0.5f;
                            cdl->AddRectFilled(ImVec2(markerX - 1.0f, markerY),
                                               ImVec2(markerX + 1.0f, markerY + markerH),
                                               ImColor(currentThemeAccent.r, currentThemeAccent.g,
                                                       currentThemeAccent.b, (hovered || active ? 0.85f : 0.55f) * backAlpha),
                                               1.0f);
                        }
                        ImFont* font = row.heading ? headingFont : regular;
                        const float textY = origin.y + row.offset + (row.heading ? 10.0f : 0.0f);
                        const ImColor color = row.heading
                            ? ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, backAlpha)
                            : ImColor(0.94f, 0.96f, 1.0f, 0.95f * backAlpha);
                        lyricsLayout.drawCentered(cdl, i, font, centerX, textY, color);
                        if (row.heading) {
                            const float lineHalfWidth = std::min(row.text.x + 16.0f, regionW - 24.0f) * 0.5f;
                            const float lineY = textY + row.text.y + 5.0f;
                            cdl->AddLine(ImVec2(centerX - lineHalfWidth, lineY), ImVec2(centerX + lineHalfWidth, lineY),
                                         ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.50f * backAlpha),
                                         scaleTier == 2 ? 2.0f : 1.5f);
                        }
                    }
                    if (hoveredLine < 0 && g_annotationActiveLine >= 0) {
                        if (mouseOverCard) {
                            g_annotationHoverTime = now;
                        } else if (now - g_annotationHoverTime > 0.12) {
                            g_annotationActiveLine = -1;
                        }
                    }
                    ImGui::SetCursorPos(savedCursor);
                    ImGui::SetCursorPosY(originY + lyricsLayout.offset(static_cast<int>(lyr.lines.size())));
                    ImGui::Dummy(ImVec2(1.0f, 20.0f));
                }

                const float scrollMax = ImGui::GetScrollMaxY();
                const float currentScroll = ImGui::GetScrollY();
                if (ImGui::IsWindowHovered() && io.MouseWheel != 0.0f && scrollMax > 0.0f) {
                    if (followingKaraoke || now >= lyricsManualUntil) {
                        manualScrollTarget = currentScroll;
                    }
                    const float step = std::clamp(contentH * 0.132f, 39.6f, 83.6f);
                    manualScrollFrom = currentScroll;
                    manualScrollTarget -= io.MouseWheel * step;
                    manualScrollStarted = now;
                    lyricsManualUntil = now + 2.2;
                    followingKaraoke = false;
                }

                float nextScroll = currentScroll;
                if (karaokeScroll >= 0.0f && now >= lyricsManualUntil) {
                    const float target = std::round(std::clamp(karaokeScroll, 0.0f, scrollMax));
                    if (!followingKaraoke || target != autoScrollTarget) {
                        autoScrollFrom = currentScroll;
                        autoScrollTarget = target;
                        autoScrollStarted = now;
                        autoScrollDuration = std::clamp(
                            0.22f + std::abs(target - currentScroll) * 0.00055f, 0.22f, 0.48f);
                        followingKaraoke = true;
                    }
                    const float progress = std::clamp(
                        static_cast<float>(now - autoScrollStarted) / autoScrollDuration, 0.0f, 1.0f);
                    nextScroll = ImLerp(autoScrollFrom, autoScrollTarget, Animation::smoothStep(progress));
                } else {
                    if (followingKaraoke) {
                        manualScrollTarget = manualScrollFrom = currentScroll;
                        followingKaraoke = false;
                    }
                    manualScrollTarget = std::clamp(manualScrollTarget, 0.0f, scrollMax);
                    constexpr float manualScrollDuration = 0.18f;
                    const float progress = std::clamp(
                        static_cast<float>(now - manualScrollStarted) / manualScrollDuration, 0.0f, 1.0f);
                    const float remaining = 1.0f - progress;
                    nextScroll = ImLerp(manualScrollFrom, manualScrollTarget, 1.0f - remaining * remaining);
                }
                nextScroll = std::round(std::clamp(nextScroll, 0.0f, scrollMax));
                if (nextScroll != currentScroll) {
                    ImGui::SetScrollY(nextScroll);
                    lastActiveTime = now;
                }
                ImGui::EndChild();

                // Градиентные затухания сверху и снизу области прокрутки (растворение в матовую бумагу вкладыша)
                float fadeH = (scaleTier == 2) ? 38.0f : ((scaleTier == 1) ? 30.0f : 26.0f);
                float scrollContentTop = wp.y + contentTop;
                float scrollContentBot = wp.y + contentTop + contentH;
                // Верхний fade
                bdl->AddRectFilledMultiColor(
                    ImVec2(wp.x + 12.0f, scrollContentTop),
                    ImVec2(wp.x + boxW - 12.0f, scrollContentTop + fadeH),
                    ImColor(0.038f, 0.042f, 0.056f, 0.95f * backAlpha),
                    ImColor(0.038f, 0.042f, 0.056f, 0.95f * backAlpha),
                    ImColor(0.038f, 0.042f, 0.056f, 0.0f),
                    ImColor(0.038f, 0.042f, 0.056f, 0.0f)
                );
                // Нижний fade
                bdl->AddRectFilledMultiColor(
                    ImVec2(wp.x + 12.0f, scrollContentBot - fadeH),
                    ImVec2(wp.x + boxW - 12.0f, scrollContentBot),
                    ImColor(0.038f, 0.042f, 0.056f, 0.0f),
                    ImColor(0.038f, 0.042f, 0.056f, 0.0f),
                    ImColor(0.038f, 0.042f, 0.056f, 0.95f * backAlpha),
                    ImColor(0.038f, 0.042f, 0.056f, 0.95f * backAlpha)
                );

                // Аутентичный нижний колонтитул коллекционного CD-вкладыша
                float footerY = wp.y + boxH - footerH;

                // Линия-разделитель над футером
                bdl->AddLine(
                    ImVec2(wp.x + platePadX, footerY + 2.0f),
                    ImVec2(wp.x + boxW - platePadX, footerY + 2.0f),
                    ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.22f * backAlpha),
                    1.0f
                );

                // Левая часть: компакт-диск аудио спецификация
                float durSecTotal = audio.getDuration();
                char timeBuf[64];
                if (durSecTotal > 0.0f) {
                    int m = static_cast<int>(durSecTotal) / 60;
                    int s = static_cast<int>(durSecTotal) % 60;
                    std::snprintf(timeBuf, sizeof(timeBuf), "COMPACT DISC DIGITAL AUDIO • [%02d:%02d] STEREO", m, s);
                } else {
                    std::snprintf(timeBuf, sizeof(timeBuf), "COMPACT DISC DIGITAL AUDIO • STEREO");
                }
                bdl->AddText(
                    ImVec2(wp.x + platePadX + 2.0f, footerY + (scaleTier == 2 ? 12.0f : 9.0f)),
                    ImColor(0.68f, 0.74f, 0.86f, 0.65f * backAlpha),
                    timeBuf
                );

                // Правая часть: аутентичный процедурный штрих-код (CD Barcode)
                float bcW = (scaleTier == 2) ? 96.0f : ((scaleTier == 1) ? 82.0f : 72.0f);
                float bcH = (scaleTier == 2) ? 19.0f : ((scaleTier == 1) ? 17.0f : 15.0f);
                float bcX = wp.x + boxW - bcW - platePadX - 2.0f;
                float bcY = footerY + (scaleTier == 2 ? 10.0f : 8.0f);

                // Светлая подложка под штрихкодом
                bdl->AddRectFilled(
                    ImVec2(bcX - 3.0f, bcY - 1.0f),
                    ImVec2(bcX + bcW + 3.0f, bcY + bcH + 7.0f),
                    ImColor(0.92f, 0.94f, 0.98f, 0.75f * backAlpha),
                    2.0f
                );

                // Вертикальные полоски штрихкода (реалистичные чередующиеся штрихи)
                static const float s_barPattern[] = {
                    2.0f, 1.0f, 1.5f, 2.0f, 1.0f, 1.0f, 2.5f, 1.0f, 1.5f, 2.0f,
                    1.0f, 2.0f, 1.5f, 1.0f, 2.0f, 1.0f, 1.0f, 2.5f, 1.0f, 1.5f,
                    2.0f, 1.0f, 1.0f, 2.0f, 1.5f, 2.0f, 1.0f, 1.0f, 2.0f, 1.5f
                };
                float curBarX = bcX;
                float barScale = (scaleTier == 2) ? 1.33f : ((scaleTier == 1) ? 1.14f : 1.0f);
                float barSpacing = (scaleTier == 2) ? 1.2f : 0.9f;
                for (size_t b = 0; b < sizeof(s_barPattern)/sizeof(s_barPattern[0]); ++b) {
                    float wBar = s_barPattern[b] * barScale;
                    if (b % 2 == 0) {
                        bdl->AddRectFilled(
                            ImVec2(curBarX, bcY),
                            ImVec2(curBarX + wBar, bcY + bcH),
                            ImColor(0.05f, 0.05f, 0.08f, 0.85f * backAlpha)
                        );
                    }
                    curBarX += wBar + barSpacing;
                    if (curBarX > bcX + bcW) break;
                }
                // Цифры под штрихкодом
                bdl->AddText(
                    ImVec2(bcX + 2.0f, bcY + bcH - (scaleTier == 2 ? 1.0f : 2.0f)),
                    ImColor(0.08f, 0.08f, 0.12f, 0.80f * backAlpha),
                    "4 012968 0041"
                );

                if (fontBase) ImGui::PopFont();
                ImGui::End();
                ImGui::PopStyleColor(7);

                bool annotationCardLive = false;
                if (lyr.status == LyricsStatus::FoundPlain && g_annotationActiveLine >= 0 &&
                    g_annotationAnchorValid) {
                    g_annotationCardSnapshot.clear();
                    g_annotationCardAnyVerified = false;
                    for (const auto& ann : lyr.annotations) {
                        if (ann.lineStart >= 0 && ann.lineStart <= g_annotationActiveLine &&
                            ann.lineEnd >= g_annotationActiveLine) {
                            g_annotationCardSnapshot.push_back(ann);
                            if (ann.verified) g_annotationCardAnyVerified = true;
                        }
                    }
                    if (!g_annotationCardSnapshot.empty()) {
                        annotationCardLive = true;
                        g_annotationCardHasSnapshot = true;
                    } else {
                        g_annotationActiveLine = -1;
                        g_annotationCardSnapshot.clear();
                    }
                }

                if (annotationCardLive) {
                    ImFont* bodyFont = g_fontMainMed ? g_fontMainMed : (g_fontMain ? g_fontMain : ImGui::GetFont());
                    ImFont* smallFont = g_fontUiSmallBold ? g_fontUiSmallBold : bodyFont;
                    const ImVec2 disp = ImGui::GetIO().DisplaySize;
                    const float padX = 16.0f, padY = 12.0f;
                    float cardW = 360.0f;
                    cardW = std::min(cardW, std::max(1.0f, disp.x - 24.0f));
                    const float wrapW = std::max(80.0f, cardW - padX * 2.0f);
                    auto measure = [&](ImFont* f, const std::string& s) -> float {
                        if (!f || s.empty()) return 0.0f;
                        return f->CalcTextSizeA(f->FontSize, 1e9f, wrapW, s.c_str()).y;
                    };
                    const float headerH = g_annotationCardAnyVerified
                        ? (smallFont->FontSize + 5.0f)
                        : smallFont->FontSize;
                    float estimatedH = padY * 2.0f + headerH + 4.0f;
                    for (size_t ai = 0; ai < g_annotationCardSnapshot.size(); ++ai) {
                        if (ai > 0) estimatedH += 12.0f;
                        const auto& ann = g_annotationCardSnapshot[ai];
                        estimatedH += measure(smallFont, ann.fragment) + 2.0f + measure(bodyFont, ann.text);
                    }
                    const float maxH = std::max(1.0f, disp.y - 24.0f);
                    const float cardH = std::min(std::max(estimatedH + 10.0f, 76.0f), maxH);
                    float cardX = g_annotationAnchor.x + 18.0f;
                    float cardY = g_annotationAnchor.y - cardH * 0.45f;
                    cardX = std::clamp(cardX, 10.0f, std::max(10.0f, disp.x - cardW - 10.0f));
                    cardY = std::clamp(cardY, 10.0f, std::max(10.0f, disp.y - cardH - 10.0f));
                    g_annotationCardRectMin = ImVec2(cardX, cardY);
                    g_annotationCardRectMax = ImVec2(cardX + cardW, cardY + cardH);
                    g_annotationCardRectValid = true;
                } else {
                    g_annotationCardRectValid = false;
                }

                if (g_annotationCardHasSnapshot) {
                    const float target = annotationCardLive ? 1.0f : 0.0f;
                    g_annotationCardAnim = Animation::follow(g_annotationCardAnim, target,
                                                             Animation::followWeight(18.0f, dt));
                    const float appear = Animation::smoothStep(std::clamp(g_annotationCardAnim, 0.0f, 1.0f));
                    const ImVec4 cardAcc(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1.0f);
                    const float cardAlpha = backAlpha * appear;
                    const float cardW = g_annotationCardRectMax.x - g_annotationCardRectMin.x;
                    const float cardH = g_annotationCardRectMax.y - g_annotationCardRectMin.y;
                    const float padX = 16.0f, padY = 12.0f;
                    const ImVec2 cardPos(g_annotationCardRectMin.x + (1.0f - appear) * 8.0f,
                                         g_annotationCardRectMin.y + (1.0f - appear) * 2.0f);
                    ImGui::SetNextWindowPos(cardPos);
                    ImGui::SetNextWindowSize(ImVec2(cardW, cardH));
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 18.0f);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, padY));
                    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 2.0f));
                    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(cardAcc.x, cardAcc.y, cardAcc.z, 0.34f * cardAlpha));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.945f, 0.962f, 1.0f, 0.97f * cardAlpha));
                    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ImVec4(cardAcc.x, cardAcc.y, cardAcc.z, 0.35f * cardAlpha));
                    if (ImGui::Begin("##GeniusAnnotationCard", nullptr,
                                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoNav |
                                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground |
                                     ImGuiWindowFlags_Tooltip)) {
                        ImDrawList* adl = ImGui::GetWindowDrawList();
                        const ImVec2 wpos = ImGui::GetWindowPos();
                        const ImVec2 wsize = ImGui::GetWindowSize();
                        adl->AddRectFilled(wpos, ImVec2(wpos.x + wsize.x, wpos.y + wsize.y),
                                           ImColor(CalmGlassSurface(0.0f, cardAlpha, true)), 18.0f);
                        adl->AddRect(wpos, ImVec2(wpos.x + wsize.x, wpos.y + wsize.y),
                                     ImColor(cardAcc.x, cardAcc.y, cardAcc.z, 0.34f * cardAlpha),
                                     18.0f, 0, 1.0f);
                        if (appear > 0.002f) {
                            const ImVec2 headerOrigin = ImGui::GetCursorScreenPos();
                            if (g_fontUiSmallBold) ImGui::PushFont(g_fontUiSmallBold);
                            ImGui::TextColored(ImVec4(cardAcc.x, cardAcc.y, cardAcc.z, 0.95f * cardAlpha), "ПОЯСНЕНИЕ");
                            const ImVec2 titleMin = ImGui::GetItemRectMin();
                            const ImVec2 titleSize = ImGui::GetItemRectSize();
                            float headerH = titleSize.y;
                            if (g_annotationCardAnyVerified) {
                                const char* badgeText = "Verified";
                                const ImVec2 ts = ImGui::CalcTextSize(badgeText);
                                const float bw = ts.x + 14.0f;
                                const float bh = ts.y + 5.0f;
                                const ImVec2 bp(titleMin.x + titleSize.x + 8.0f,
                                                titleMin.y + (titleSize.y - bh) * 0.5f);
                                adl->AddRectFilled(bp, ImVec2(bp.x + bw, bp.y + bh),
                                                   ImColor(cardAcc.x, cardAcc.y, cardAcc.z, 0.14f * cardAlpha), bh * 0.5f);
                                adl->AddRect(bp, ImVec2(bp.x + bw, bp.y + bh),
                                             ImColor(cardAcc.x, cardAcc.y, cardAcc.z, 0.38f * cardAlpha), bh * 0.5f,
                                             0, 1.0f);
                                adl->AddText(ImVec2(bp.x + 7.0f, bp.y + 2.5f),
                                             ImColor(std::min(1.0f, cardAcc.x + 0.12f),
                                                     std::min(1.0f, cardAcc.y + 0.12f),
                                                     std::min(1.0f, cardAcc.z + 0.12f), 0.95f * cardAlpha),
                                             badgeText);
                                headerH = std::max(headerH, bh);
                            }
                            if (g_fontUiSmallBold) ImGui::PopFont();

                            const float closeSz = 24.0f;
                            ImGui::SetCursorScreenPos(ImVec2(wpos.x + wsize.x - padX - closeSz,
                                                             wpos.y + padY - 5.0f));
                            if (IconButton("##CloseAnnotationCard", IconType::CloseWin, ImVec2(closeSz, closeSz),
                                           false, cardAcc, cardAlpha)) {
                                g_annotationActiveLine = -1;
                                annotationCardLive = false;
                            }
                            ImGui::SetCursorScreenPos(ImVec2(headerOrigin.x, headerOrigin.y + headerH + 4.0f));

                            for (size_t ai = 0; ai < g_annotationCardSnapshot.size(); ++ai) {
                                const LyricAnnotation& ann = g_annotationCardSnapshot[ai];
                                if (ai > 0) ImGui::Dummy(ImVec2(1.0f, 8.0f));
                                if (!ann.fragment.empty()) {
                                    if (g_fontUiSmallBold) ImGui::PushFont(g_fontUiSmallBold);
                                    ImGui::PushTextWrapPos(0.0f);
                                    ImGui::TextColored(ImVec4(cardAcc.x, cardAcc.y, cardAcc.z, 0.86f * cardAlpha),
                                                       "%s", ann.fragment.c_str());
                                    ImGui::PopTextWrapPos();
                                    if (g_fontUiSmallBold) ImGui::PopFont();
                                }
                                if (g_fontMainMed) ImGui::PushFont(g_fontMainMed);
                                ImGui::PushTextWrapPos(0.0f);
                                ImGui::TextUnformatted(ann.text.c_str());
                                ImGui::PopTextWrapPos();
                                if (g_fontMainMed) ImGui::PopFont();
                            }
                        }
                    }
                    ImGui::End();
                    ImGui::PopStyleColor(4);
                    ImGui::PopStyleVar(4);

                    if (!annotationCardLive && g_annotationCardAnim < 0.01f) {
                        g_annotationCardHasSnapshot = false;
                        g_annotationCardSnapshot.clear();
                        g_annotationCardRectValid = false;
                        g_annotationCardAnim = 0.0f;
                    }
                }
            }
        }

        // ------------------ 2. ВСПЛЫВАЮЩЕЕ ОКНО ПРЯМО ПОД БОКСОМ + КУРСОР РУЛЕТКИ ------------------
        int bestHoverSlot = -1;
        float bestHoverWeight = 0.04f;
        if (g_inspectProgress < 0.1f) {
            auto considerHover = [&](int index) {
                if (index < 0 || index >= static_cast<int>(g_hoverWeights.size()) ||
                    g_hoverWeights[index] <= bestHoverWeight) return;
                const auto slot = std::find(g_visibleIndices.begin(), g_visibleIndices.end(), index);
                if (slot != g_visibleIndices.end() && *slot == index) {
                    bestHoverWeight = g_hoverWeights[index];
                    bestHoverSlot = static_cast<int>(slot - g_visibleIndices.begin());
                }
            };
            considerHover(hoverIndex);
            for (int index : g_activeHover) considerHover(index);
        }

        if (bestHoverSlot != -1) {
            int rIdx = g_visibleIndices[bestHoverSlot];
            const auto& ht = g_playlist[rIdx];
            float alpha = std::clamp(bestHoverWeight, 0.0f, 1.0f);

            if (g_roulette.active) {
                glm::vec2 topAnchor = renderer.getBoxTopScreenPos(bestHoverSlot, bestHoverWeight, g_shelfScroll);
                ImDrawList* bgDl = ImGui::GetBackgroundDrawList();
                float bounce = std::sin(static_cast<float>(now) * 18.0f) * 4.0f;
                ImVec2 tip(topAnchor.x, topAnchor.y - 10.0f + bounce);
                ImU32 ptrCol = ImColor(ht.accentColor.r, ht.accentColor.g, ht.accentColor.b, 1.0f);
                drawTriangle(bgDl,
                    ImVec2(tip.x - 11.0f, tip.y - 16.0f),
                    ImVec2(tip.x + 11.0f, tip.y - 16.0f),
                    tip,
                    ptrCol
                );
                bgDl->AddCircleFilled(ImVec2(tip.x, tip.y - 20.0f), 4.5f, ImColor(1.0f, 1.0f, 1.0f, 0.95f));
            }

            glm::vec2 anchor = renderer.getBoxBottomScreenPos(bestHoverSlot, bestHoverWeight, g_shelfScroll);
            std::string titleText = truncateUtf8(ht.title, 30);
            std::string artistText = truncateUtf8(ht.artist, 32);

            ImVec2 tSz = ImGui::CalcTextSize(titleText.c_str());
            ImVec2 aSz = ImGui::CalcTextSize(artistText.c_str());
            float popupW = std::clamp((std::max)(tSz.x, aSz.x) + 32.0f, 160.0f, 360.0f);
            float popupH = 52.0f;

            float popX = std::clamp(anchor.x - popupW * 0.5f, 16.0f, static_cast<float>(w) - popupW - 16.0f);
            float popY = anchor.y + 18.0f + (1.0f - alpha) * 10.0f;

            ImGui::SetNextWindowPos(ImVec2(popX, popY), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(popupW, popupH), ImGuiCond_Always);

            const float boxHintLight = surfaceLight(popX + popupW * 0.5f, popY + popupH * 0.5f);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(boxHintLight, alpha, true));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(ht.accentColor.r, ht.accentColor.g, ht.accentColor.b, 0.45f * alpha));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16.0f);

            ImGui::Begin("##UnderBoxHoverPopup", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);

            float lineH = ImGui::GetTextLineHeight();
            float totalTextH = lineH * 2.0f + 2.0f;
            float startY = (popupH - totalTextH) * 0.5f;

            ImGui::SetCursorPos(ImVec2((popupW - tSz.x) * 0.5f, startY));
            ImGui::TextColored(ImLerp(ImVec4(0.98f, 0.99f, 1.0f, alpha), ImVec4(0.16f, 0.18f, 0.22f, alpha), boxHintLight), "%s", titleText.c_str());

            ImGui::SetCursorPos(ImVec2((popupW - aSz.x) * 0.5f, startY + lineH + 2.0f));
            ImGui::TextColored(ImLerp(ImVec4(0.68f, 0.74f, 0.84f, alpha), ImVec4(0.16f, 0.18f, 0.22f, alpha), boxHintLight), "%s", artistText.c_str());

            ImGui::End();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(2);
        }

        // ------------------ 3. ВЕРХНЯЯ ОБЛАСТЬ: ЛЕВАЯ КНОПКА РУЛЕТКИ + ЦЕНТРАЛЬНЫЙ ПОИСК + КНОПКИ ОКНА СПРАВА ------------------
        const float topBarY = 16.0f;
        const float topBarH = 46.0f;
        const float itemH = 30.0f;
        const float itemY = (topBarH - itemH) * 0.5f;

        const float leftCtrlW = 50.0f;
        ImGui::SetNextWindowPos(ImVec2(18.0f, topBarY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(leftCtrlW, topBarH), ImGuiCond_Always);
        const float rouletteLight = surfaceLight(18.0f + leftCtrlW * 0.5f, topBarY + topBarH * 0.5f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(rouletteLight));
        ImGui::PushStyleColor(ImGuiCol_Border, CalmGlassBorder(rouletteLight));
        ImGui::Begin("##RouletteControlsPill", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoScrollbar);
        {
            DrawWindowMaterial(rouletteLight);
            const float btnW = 32.0f;
            const float btnH = 30.0f;
            const float bx = (leftCtrlW - btnW) * 0.5f;
            const float by = (topBarH - btnH) * 0.5f;
            glm::vec3 rAcc = renderer.getAccentAtScreenPos(glm::vec2(25.0f + bx, topBarY + by));
            ImVec4 accCol(rAcc.r, rAcc.g, rAcc.b, 1.0f);

            ImGui::SetCursorPos(ImVec2(bx, by));
            if (IconButton("##TopRouletteBtn", IconType::Dice, ImVec2(btnW, btnH), g_roulette.active, accCol, 1.0f, false, 0.0f, rouletteLight)) {
                startRandomRoulette(g_visibleIndices, audio);
            }
            if (ImGui::IsItemHovered()) {
                showItemTooltip("Случайный трек");
            }
        }
        ImGui::End();
        ImGui::PopStyleColor(2);

        const float setPillX = 18.0f + leftCtrlW + 6.0f;
        const float setPillY = topBarY;
        ImGui::SetNextWindowPos(ImVec2(setPillX, setPillY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(leftCtrlW, topBarH), ImGuiCond_Always);
        const float gearLight = surfaceLight(setPillX + leftCtrlW * 0.5f, setPillY + topBarH * 0.5f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(gearLight));
        ImGui::PushStyleColor(ImGuiCol_Border, CalmGlassBorder(gearLight));
        ImGui::Begin("##SettingsControlsPill", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoScrollbar);
        {
            DrawWindowMaterial(gearLight);
            const float btnW = 32.0f;
            const float btnH = 30.0f;
            const float bx = (leftCtrlW - btnW) * 0.5f;
            const float by = (topBarH - btnH) * 0.5f;
            glm::vec3 sAcc = renderer.getAccentAtScreenPos(glm::vec2(setPillX + bx + btnW * 0.5f, setPillY + by + btnH * 0.5f));
            ImVec4 accCol(sAcc.r, sAcc.g, sAcc.b, 1.0f);

            ImGui::SetCursorPos(ImVec2(bx, by));
            if (IconButton("##TopSettingsBtn", IconType::Settings, ImVec2(btnW, btnH), g_showSettingsWindow, accCol, 1.0f, false, 0.0f, gearLight)) {
                g_showSettingsWindow = !g_showSettingsWindow;
                lastActiveTime = now;
            }
            if (ImGui::IsItemHovered()) {
                showItemTooltip("Настройки");
            }
        }
        ImGui::End();
        ImGui::PopStyleColor(2);


        // ------------------ ОКНО НАСТРОЕК ------------------
        const auto drawSettingsScreen = [&] {
            if (!g_showSettingsWindow)
                settingsAAExpanded = false;
            if (!g_showSettingsWindow && g_settingsAnimProgress <= 0.0f) return;
            const ImVec2 viewport = io.DisplaySize;
            if (viewport.y <= 0.0f || viewport.x <= 0.0f) return;
            const float progress = g_settingsAnimProgress;
            const float reveal = Animation::smoothStep(progress);
            const float surfaceAlpha = glm::smoothstep(0.0f, 0.65f, progress);
            const ImVec2 origin(setPillX + leftCtrlW * 0.5f, topBarY + topBarH * 0.5f);
            const ImVec2 start = ImLerp(origin, ImVec2(0, 0), reveal);
            const ImVec2 end = ImLerp(origin, viewport, reveal);
            const float rounding = 18.0f * (1.0f - reveal);
            const float settingsLight = themeEase;
            const glm::vec3 setAcc = renderer.getAccentAtScreenPos(glm::vec2(viewport.x * 0.5f, viewport.y * 0.5f));
            const ImVec4 accent(setAcc.r, setAcc.g, setAcc.b, 1.0f);
            const ImVec4 ink = ImLerp(ImVec4(0.94f, 0.95f, 0.97f, 1), ImVec4(0.12f, 0.14f, 0.18f, 1), settingsLight);
            const ImVec4 muted = ImLerp(ImVec4(0.65f, 0.69f, 0.75f, 1), ImVec4(0.36f, 0.40f, 0.47f, 1), settingsLight);

            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(viewport);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
            ImGui::Begin("##PlayerSettingsScreen", nullptr,
                ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
            ImDrawList* backdrop = ImGui::GetWindowDrawList();
            // Матовое стекло как у островков: нейтрально-серое, с едва заметным акцентом и плотнее панелей.
            ImVec4 settingsGlass = SettingsGlassSurface(settingsLight, setAcc);
            settingsGlass.w *= surfaceAlpha;
            DrawFrostedBackdropSurface(*backdrop, start, end, rounding, 0, settingsGlass, surfaceAlpha, w, h);

            const float contentAlpha = glm::smoothstep(0.42f, 0.95f, progress);
            if (contentAlpha > 0.0f) {
                const float pageWidth = std::min(840.0f, std::max(1.0f, viewport.x - 48.0f));
                const float pageLeft = (viewport.x - pageWidth) * 0.5f;
                const float contentOffset = 12.0f * (1.0f - reveal);
                ImFont* settingsFont = g_boldInterfaceFont ? g_fontSettingsBold : g_fontMainMed;
                ImGui::PushFont(settingsFont ? settingsFont : ImGui::GetFont());
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, contentAlpha);
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 10.0f));
                ImGui::PushStyleColor(ImGuiCol_Text, ink);
                ImGui::PushClipRect(start, end, true);
                ImGui::SetCursorPos(ImVec2(pageLeft, 20.0f + contentOffset));
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(accent.x, accent.y, accent.z, 0.14f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(accent.x, accent.y, accent.z, 0.22f));
                if (ImGui::Button("‹  Назад", ImVec2(92.0f, 34.0f))) {
                    g_showSettingsWindow = false;
                    lastActiveTime = now;
                }
                ImGui::PopStyleColor(3);
                ImGui::SetCursorPos(ImVec2(pageLeft, 66.0f + contentOffset));
                ImGui::BeginChild("##SettingsList", ImVec2(pageWidth, 0));
                ImGui::PushFont(g_fontTitleLarge ? g_fontTitleLarge : ImGui::GetFont());
                ImGui::TextUnformatted("Настройки");
                ImGui::PopFont();
                const float contentWidth = ImGui::GetContentRegionAvail().x;
                const float contentRight = ImGui::GetCursorPosX() + contentWidth;
                const auto category = [](const char* title) {
                    ImGui::Dummy(ImVec2(0, 12.0f));
                    ImGui::PushFont(g_fontTitleBold ? g_fontTitleBold : ImGui::GetFont());
                    ImGui::TextUnformatted(title);
                    ImGui::PopFont();
                };
                auto settingsRow = [&](const char* label, const char* description, float controlWidth) {
                    ImGui::BeginGroup();
                    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 3.0f));
                    ImGui::AlignTextToFramePadding();
                    ImGui::PushTextWrapPos(std::max(1.0f, contentRight - controlWidth - 16.0f));
                    ImGui::TextUnformatted(label);
                    if (description) {
                        ImGui::PushFont(g_fontMain ? g_fontMain : ImGui::GetFont());
                        ImGui::TextColored(muted, "%s", description);
                        ImGui::PopFont();
                    }
                    ImGui::PopTextWrapPos();
                    ImGui::PopStyleVar();
                    ImGui::EndGroup();
                    if (controlWidth > 0.0f)
                        ImGui::SameLine(contentRight - controlWidth);
                };
                auto settingsToggle = [&](const char* label, const char* description, const char* id, bool& value) {
                    settingsRow(label, description, 46.0f);
                    return AnimatedToggle(id, &value, accent, contentAlpha, settingsLight);
                };

                category("Интерфейс");
                if (settingsToggle("Светлая тема", nullptr, "##LightThemeToggle", g_lightTheme)) {
                    g_screenBlur.reusable = false;
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }
                if (settingsToggle("Жирный шрифт интерфейса", nullptr, "##BoldToggle", g_boldInterfaceFont)) {
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }

                category("Графика");
                constexpr const char* aaLabels[] = {"2x MSAA", "FXAA", "Выкл."};
                constexpr AAMode aaModes[] = {AAMode::MSAA, AAMode::FXAA, AAMode::Off};
                const AAMode curAA = renderer.getAAMode();
                const char* aaPreview = curAA == AAMode::MSAA ? aaLabels[0] :
                    curAA == AAMode::FXAA ? aaLabels[1] : aaLabels[2];
                const float comboWidth = std::min(160.0f, contentWidth);
                const bool inlineAA = contentWidth >= 310.0f;
                const ImVec4 border = CalmGlassBorder(settingsLight);
                const ImVec4 island = CalmGlassSurface(settingsLight);
                const ImVec4 matte = [&] {
                    ImVec4 c = SettingsGlassSurface(settingsLight, setAcc);
                    c.w = 1.0f;
                    return c;
                }();
                ImVec4 field = ImLerp(matte, island, island.w);
                field.w = 1.0f; // Match the island over the settings surface without showing controls through the menu.
                const ImVec4 hover = ImLerp(field, ink, 0.09f);
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 8.0f));
                settingsRow("Сглаживание сцены", nullptr, inlineAA ? comboWidth : 0.0f);
                if (!inlineAA)
                    ImGui::SetCursorPosX(contentRight - comboWidth);
                ImGui::PushStyleColor(ImGuiCol_Button, field);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hover);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, hover);
                ImGui::PushStyleColor(ImGuiCol_Border, border);
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12.0f);
                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
                ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
                auto drawAAButton = [&](float width) {
                    const bool pressed = ImGui::Button("##Antialiasing", ImVec2(width, ImGui::GetFrameHeight()));
                    const ImRect row(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                    const ImVec2 textPos(row.Min.x + ImGui::GetStyle().FramePadding.x,
                        row.GetCenter().y - ImGui::GetTextLineHeight() * 0.5f - 1.0f);
                    ImGui::RenderTextClipped(textPos, row.Max, aaPreview, nullptr, nullptr, ImVec2(0, 0), &row);
                    if (comboWidth >= 100.0f) {
                        for (int i = 0; i < 3; ++i)
                            ImGui::GetWindowDrawList()->AddCircleFilled(
                                ImVec2(row.Max.x - 24.0f + 5.0f * i, row.GetCenter().y),
                                1.35f, ImGui::GetColorU32(muted));
                    }
                    return pressed;
                };
                if (drawAAButton(comboWidth))
                    ImGui::OpenPopup("##AntialiasingOptions");
                const ImRect trigger(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());

                const float rowHeight = trigger.GetHeight();
                const float optionsHeight = IM_ARRAYSIZE(aaLabels) * rowHeight;
                const bool above = trigger.Max.y + optionsHeight > io.DisplaySize.y &&
                                   trigger.Min.y >= optionsHeight;
                ImGui::SetNextWindowPos(ImVec2(trigger.Min.x, above ? trigger.Min.y - optionsHeight : trigger.Min.y));
                ImGui::SetNextWindowSize(ImVec2(comboWidth, rowHeight + optionsHeight));
                ImGui::PushStyleColor(ImGuiCol_PopupBg, field);
                ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 12.0f);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
                if (ImGui::BeginPopup("##AntialiasingOptions")) {
                    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
                    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                    const auto drawHeader = [&] {
                        if (drawAAButton(-FLT_MIN))
                            ImGui::CloseCurrentPopup();
                    };
                    if (!above)
                        drawHeader();
                    for (int i = 0; i < IM_ARRAYSIZE(aaLabels); ++i) {
                        const bool selected = aaModes[i] == curAA;
                        if (ImGui::Button(aaLabels[i], ImVec2(-FLT_MIN, rowHeight))) {
                            if (!selected) {
                                renderer.setAAMode(aaModes[i]);
                                g_savedAAMode = aaModes[i];
                                saveSettingsToDisk(audio);
                                lastActiveTime = now;
                            }
                            ImGui::CloseCurrentPopup();
                        }
                        if (selected && comboWidth >= 100.0f) {
                            const ImRect row(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                            ImGui::RenderCheckMark(ImGui::GetWindowDrawList(),
                                ImVec2(row.Max.x - 22.0f, row.GetCenter().y - 5.5f),
                                ImGui::GetColorU32(ink), 11.0f);
                        }
                    }
                    if (above)
                        drawHeader();
                    ImGui::PopStyleColor();
                    ImGui::PopStyleVar();
                    ImGui::EndPopup();
                }
                settingsAAExpanded = ImGui::IsPopupOpen("##AntialiasingOptions");
                ImGui::PopStyleVar(7);
                ImGui::PopStyleColor();
                ImGui::PopStyleColor(4);
                ImGui::PopStyleVar();
                bool reflOn = renderer.isReflectionsEnabled();
                if (settingsToggle("Отражения под боксами", nullptr, "##ReflToggle", reflOn)) {
                    renderer.setReflectionsEnabled(reflOn);
                    g_savedReflections = reflOn;
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }


                bool parallaxOn = renderer.isParallaxEnabled();
                if (settingsToggle("Параллакс камеры", "Слегка сдвигает сцену вслед за курсором.", "##ParallaxToggle", parallaxOn)) {
                    renderer.setParallaxEnabled(parallaxOn);
                    g_savedParallax = parallaxOn;
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }


                category("Звук");
                bool crossfadeOn = audio.isCrossfadeEnabled();
                if (settingsToggle("Плавный переход между треками", "Накладывает начало следующего трека на конец текущего.", "##CrossfadeToggle", crossfadeOn)) {
                    audio.setCrossfadeEnabled(crossfadeOn);
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }


                bool enhanceOn = audio.isAudioEnhanceEnabled();
                if (settingsToggle("Улучшение звука", "Добавляет ясности звучанию и ограничивает пики громкости.", "##AudioEnhanceToggle", enhanceOn)) {
                    audio.setAudioEnhanceEnabled(enhanceOn);
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }
                if (ImGui::IsItemHovered()) {
                    showItemTooltip("Студийный Crystalizer (воздух и прозрачность) + 32-bit Soft Limiter (защита от клиппинга)");
                }
                ImGui::Dummy(ImVec2(0, 20.0f));
                ImGui::EndChild();
                ImGui::PopClipRect();
                ImGui::PopStyleColor();
                ImGui::PopStyleVar(3);
                ImGui::PopFont();
            }
            ImGui::End();
            ImGui::PopStyleVar(2);
        };

        static float yandexDropdownHeight = 0.0f;
        static float dropdownFrom = 0.0f;
        static float dropdownTarget = 0.0f;
        static double dropdownStarted = 0.0;
        static std::shared_ptr<const YmSearchResult> dropdownResult;
        static std::string dropdownQuery;
        static bool resetDropdownScroll = false;
        const float topBarW = 890.0f;
        ImGui::SetNextWindowPos(ImVec2((w - topBarW) * 0.5f, topBarY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(topBarW, topBarH), ImGuiCond_Always);

        glm::vec3 topBarAcc = renderer.getAccentAtScreenPos(glm::vec2(w * 0.5f, topBarY + topBarH * 0.5f));

        const float topLight = surfaceLight(w * 0.5f, topBarY + topBarH * 0.5f);
        const ImVec4 topInk(0.14f, 0.17f, 0.22f, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(topLight));
        ImGui::PushStyleColor(ImGuiCol_Border, CalmGlassBorder(topLight));
        ImGui::PushStyleColor(ImGuiCol_Text, ImLerp(ImVec4(0.95f, 0.96f, 0.99f, 1.0f), topInk, topLight));
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImLerp(ImVec4(0.64f, 0.68f, 0.76f, 1.0f), ImVec4(0.34f, 0.38f, 0.44f, 1.0f), topLight));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(topBarAcc.r, topBarAcc.g, topBarAcc.b, 0.85f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(topBarAcc.r, topBarAcc.g, topBarAcc.b, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(topBarAcc.r * 0.8f, topBarAcc.g * 0.8f, topBarAcc.b * 0.8f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, CalmGlassField(topLight));

        float fontH = ImGui::GetFontSize();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, (itemH - fontH) * 0.5f));

        ImGui::Begin("TopBarClean", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
        DrawWindowMaterial(topLight);

        float curX = 10.0f;
        ImVec4 accCol(topBarAcc.r, topBarAcc.g, topBarAcc.b, 1.0f);

        ImGui::SetCursorPos(ImVec2(curX, itemY));
        ImGui::PushStyleColor(ImGuiCol_Button, CalmGlassField(topLight));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, CalmGlassField(topLight, 1.8f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, CalmGlassField(topLight, 2.4f));
        if (ImGui::Button("+ Файлы", ImVec2(74.0f, itemH))) {
            fileDialog = FileDialog::Tracks;
        }
        ImGui::PopStyleColor(3);
        curX += 74.0f + 6.0f;

        ImGui::SetCursorPos(ImVec2(curX, itemY));
        ImGui::PushStyleColor(ImGuiCol_Button, CalmGlassField(topLight));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, CalmGlassField(topLight, 1.8f));
        if (ImGui::Button("+ Папка", ImVec2(74.0f, itemH))) {
            fileDialog = FileDialog::Folder;
        }
        ImGui::PopStyleColor(2);
        curX += 74.0f + 8.0f;

        bool ymAuth = YandexMusicManager::instance().isAuthenticated();
        std::string ymUser = YandexMusicManager::instance().getUserName();
        const float ymBtnW = 34.0f;

        const float toggleW = kSearchToggleWidth;

        char countBuf[32];
        std::snprintf(countBuf, sizeof(countBuf), "%zu / %zu",
                      g_visibleIndices.size(), g_playlist.size() + g_pendingLoadQueue.size());
        std::string countStr = countBuf;
        ImVec2 countSz = ImGui::CalcTextSize(countStr.c_str());

        bool hasClearBtn = (g_searchQuery[0] != '\0');
        float rightReserved = (hasClearBtn ? 32.0f : 0.0f) + toggleW + 8.0f + ymBtnW + 10.0f + countSz.x + 18.0f;
        float searchW = topBarW - curX - rightReserved;
        if (searchW < 120.0f) searchW = 120.0f;

        ImGui::SetCursorPos(ImVec2(curX, itemY));
        const bool attachedSearch = yandexDropdownHeight >= 2.0f;
        const ImVec4 searchBorder = CalmGlassBorder(topLight);
        constexpr float searchRadius = 12.0f;
        if (attachedSearch) {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 min = ImGui::GetCursorScreenPos();
            const float panelTop = min.y + itemH - 1.0f;
            const float barBottom = ImGui::GetWindowPos().y + ImGui::GetWindowHeight();
            const float joinBottom = std::min(barBottom, panelTop + std::floor(yandexDropdownHeight));
            const ImVec2 joinMax(min.x + searchW, joinBottom);
            // Paint through the top bar's lower border, even when it is above the results in draw order.
            dl->PushClipRect(min, joinMax, false);
            DrawFrostedBackdrop(*dl, min, joinMax, searchRadius, ImDrawFlags_RoundCornersTop,
                                topLight, topBarAcc, w, h);
            const ImVec2 borderMax(joinMax.x, joinMax.y + 2.0f);
            dl->AddRect(min, borderMax, ImColor(searchBorder), searchRadius, ImDrawFlags_RoundCornersTop);
            dl->PopClipRect();
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
        }

        ImGui::SetNextItemWidth(searchW);
        if (g_focusSearchInput) {
            ImGui::SetKeyboardFocusHere();
            g_focusSearchInput = false;
        }
        const char* searchHint = g_searchSource == SearchSource::SoundCloud ? "Поиск в SoundCloud…" :
            g_searchSource == SearchSource::Yandex ? "Поиск в Яндекс Музыке…" : "Поиск по медиатеке…";
        if (ImGui::InputTextWithHint("##SearchInput", searchHint, g_searchQuery, sizeof(g_searchQuery), ImGuiInputTextFlags_EnterReturnsTrue)) {
            g_searchDirty = true;
            if (g_searchSource != SearchSource::Local && g_searchQuery[0] != '\0') {
                submitYandexSearch();
            }
        } else if (ImGui::IsItemEdited()) {
            g_searchDirty = true;
        }

        const ImVec2 searchMin = ImGui::GetItemRectMin();
        const ImVec2 searchMax = ImGui::GetItemRectMax();
        if (!attachedSearch)
            ImGui::GetWindowDrawList()->AddRect(searchMin, searchMax, ImColor(searchBorder), searchRadius, 0, 1.0f);
        const bool searchActive = ImGui::IsItemActive();
        if (attachedSearch) ImGui::PopStyleColor();
        if (ImGui::IsItemClicked()) g_onlineSearchDismissed = false;
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0, 0, 0, 0));
        if (ImGui::BeginPopupContextItem("##SearchInputCtx")) {
            const ImVec2 ctxMin = ImGui::GetWindowPos();
            const ImVec2 ctxSize = ImGui::GetWindowSize();
            const ImVec2 ctxMax(ctxMin.x + ctxSize.x, ctxMin.y + ctxSize.y);
            const float ctxRounding = ImGui::GetStyle().PopupRounding;
            ImDrawList* ctxDraw = ImGui::GetWindowDrawList();
            DrawFrostedBackdrop(*ctxDraw, ctxMin, ctxMax, ctxRounding, 0, topLight, topBarAcc, w, h);
            ctxDraw->AddRect(ctxMin, ctxMax, ImGui::GetColorU32(CalmGlassBorder(topLight)), ctxRounding, 0, 1.0f);
            if (ImGui::MenuItem("Вставить (Ctrl+V)")) {
                std::string clip = AppGetClipboardUtf8Clean();
                if (!clip.empty()) {
                    strncpy_s(g_searchQuery, sizeof(g_searchQuery), clip.c_str(), _TRUNCATE);
                    g_searchDirty = true;
                    if (g_searchSource != SearchSource::Local && g_searchQuery[0] != '\0') {
                        submitYandexSearch();
                    }
                }
            }
            if (g_searchQuery[0] != '\0') {
                if (ImGui::MenuItem("Очистить")) {
                    g_searchQuery[0] = '\0';
                    g_searchDirty = true;
                    resetYandexSearch();
                }
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();

        if (searchActive && (ImGui::GetIO().KeyCtrl || (GetAsyncKeyState(VK_CONTROL) & 0x8000)) &&
            (ImGui::IsKeyPressed(ImGuiKey_V) || (GetAsyncKeyState(0x56) & 0x0001))) {
            std::string clip = AppGetClipboardUtf8Clean();
            if (!clip.empty()) {
                strncpy_s(g_searchQuery, sizeof(g_searchQuery), clip.c_str(), _TRUNCATE);
                g_searchDirty = true;
                if (g_searchSource != SearchSource::Local && g_searchQuery[0] != '\0') {
                    submitYandexSearch();
                }
            }
        }

        curX += searchW + 6.0f;

        if (hasClearBtn) {
            ImGui::SetCursorPos(ImVec2(curX, itemY));
            if (IconButton("##ClearSearch", IconType::CloseWin, ImVec2(24.0f, itemH), false, ImVec4(1.0f, 1.0f, 1.0f, 0.75f), 1.0f, false, 0.0f, topLight)) {
                g_searchQuery[0] = '\0';
                g_searchDirty = true;
                resetYandexSearch();
            }
            curX += 24.0f + 6.0f;
        }

        // Переключатель источника поиска (Локально / Яндекс) — СПРАВА от строки поиска
        ImGui::SetCursorPos(ImVec2(curX, itemY));
        if (DrawSearchSourceToggle(g_searchSource, accCol, itemH, topLight)) {
            g_searchDirty = true;
            lastActiveTime = now;
            resetYandexSearch();
            if (g_searchSource != SearchSource::Local && g_searchQuery[0] != '\0') {
                submitYandexSearch();
            }
        }
        curX += toggleW + 8.0f;

        // Кнопка Яндекс Музыки (аккуратная круглая иконка со статусом)
        ImGui::SetCursorPos(ImVec2(curX, itemY));
        if (DrawYandexAuthButton("##YmTopAuthBtn", ImVec2(ymBtnW, itemH), ymAuth, ymUser, 1.0f, topLight)) {
            g_showYmAuthModal = true;
        }

        ImGui::SetCursorPos(ImVec2(topBarW - countSz.x - 14.0f, (topBarH - countSz.y) * 0.5f));
        ImGui::TextColored(ImLerp(ImVec4(0.65f, 0.70f, 0.80f, 1.0f), topInk, topLight), "%s", countStr.c_str());

        ImGui::End();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(8);

        // Results use the search field's exact bounds and share its surface.
        constexpr float rowH = 46.0f;
        constexpr float rowGap = 4.0f;
        const bool hasOnlineQuery = g_searchSource != SearchSource::Local && !g_ymSubmittedQuery.empty() &&
                                    g_ymSubmittedQuery == g_searchQuery;
        if (hasOnlineQuery && attachedSearch && !g_onlineSearchDismissed &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            const ImVec2 toolbarMin((w - topBarW) * 0.5f, topBarY);
            const ImVec2 toolbarMax(toolbarMin.x + topBarW, toolbarMin.y + topBarH);
            const ImVec2 resultsMin(searchMin.x, searchMax.y - 1.0f);
            const ImVec2 resultsMax(searchMax.x, resultsMin.y + std::floor(yandexDropdownHeight));
            const bool overToolbar = ImGui::IsMouseHoveringRect(toolbarMin, toolbarMax, false);
            const bool overResults = ImGui::IsMouseHoveringRect(resultsMin, resultsMax, false);
            g_onlineSearchDismissed = !overToolbar && !overResults;
        }
        const bool showYandexResults = hasOnlineQuery && !g_onlineSearchDismissed;
        bool yandexSearchPending = false;
        float targetDropdownHeight = 0.0f;
        if (showYandexResults) {
            if (dropdownQuery != g_ymSubmittedQuery) {
                dropdownQuery = g_ymSubmittedQuery;
                resetDropdownScroll = true;
            }
            dropdownResult = YandexMusicManager::instance().getSearchResult();
            yandexSearchPending = dropdownResult->pending;
            const float headerHeight = ImGui::GetTextLineHeight() + 17.0f;
            const float room = std::clamp(io.DisplaySize.y - searchMax.y - 24.0f, 0.0f, 364.0f);
            float contentHeight = headerHeight;
            if (!dropdownResult->tracks.empty()) {
                contentHeight += static_cast<float>(dropdownResult->tracks.size()) * (rowH + rowGap) + 10.0f;
            } else if (!dropdownResult->error.empty()) {
                contentHeight += ImGui::CalcTextSize(dropdownResult->error.c_str(), nullptr, false,
                                                      searchMax.x - searchMin.x - 24.0f).y + 8.0f;
            }
            targetDropdownHeight = std::min(room, contentHeight);
        }
        if (targetDropdownHeight != dropdownTarget) {
            dropdownFrom = yandexDropdownHeight;
            dropdownTarget = targetDropdownHeight;
            dropdownStarted = now;
        }
        const float duration = dropdownTarget > dropdownFrom ? 0.23f : 0.17f;
        const float progress = std::clamp(static_cast<float>(now - dropdownStarted) / duration, 0.0f, 1.0f);
        const float remaining = 1.0f - progress;
        const float nextDropdownHeight = ImLerp(dropdownFrom, dropdownTarget, 1.0f - remaining * remaining);
        if (nextDropdownHeight != yandexDropdownHeight) lastActiveTime = now;
        yandexDropdownHeight = nextDropdownHeight;
        if (!showYandexResults && yandexDropdownHeight < 2.0f) {
            dropdownResult.reset();
            dropdownQuery.clear();
        }

        static std::vector<std::wstring_view> visibleThumbnails;
        visibleThumbnails.clear();
        if (attachedSearch && yandexDropdownHeight >= 2.0f && dropdownResult) {
            auto& yandex = YandexMusicManager::instance();
            const auto& ymResults = dropdownResult->tracks;
            const auto& searchError = dropdownResult->error;
            const ImVec2 panelMin(searchMin.x, searchMax.y - 1.0f);
            const ImVec2 panelSize(searchMax.x - searchMin.x, std::floor(yandexDropdownHeight));
            ImGui::SetNextWindowPos(panelMin, ImGuiCond_Always);
            ImGui::SetNextWindowSize(panelSize, ImGuiCond_Always);

            const auto resultsInk = [&](const ImVec4& dark) {
                return ImLerp(dark, ImVec4(0.17f, 0.19f, 0.23f, dark.w), topLight);
            };
            const ImVec4 muted = ImLerp(ImVec4(0.68f, 0.73f, 0.83f, 1),
                                        ImVec4(0.35f, 0.39f, 0.46f, 1), topLight);
            ImGui::PushStyleColor(ImGuiCol_Text, resultsInk(ImVec4(0.94f, 0.96f, 1, 1)));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 8));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, rowGap));
            ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 7.0f);
            ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNavFocus |
                ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings |
                ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
            if (!showYandexResults) flags |= ImGuiWindowFlags_NoInputs;

            ImGui::Begin("##YmOnlineSearchResultsDropdown", nullptr, flags);
            ImGuiWindow* resultsWindow = ImGui::GetCurrentWindow();
            if (ImGuiWindow* lyricsWindow = ImGui::FindWindowByName("##BackOfBoxLyricsSurface")) {
                ImGui::BringWindowToDisplayBehind(lyricsWindow, resultsWindow);
            }
            ImDrawList* panel = ImGui::GetWindowDrawList();
            const ImVec2 panelMax(panelMin.x + panelSize.x, panelMin.y + panelSize.y);
            const float panelBgTop = std::max(panelMin.y, topBarY + topBarH);
            panel->PushClipRect(panelMin, panelMax, false);
            DrawFrostedBackdrop(*panel, ImVec2(panelMin.x, panelBgTop), panelMax, searchRadius,
                                ImDrawFlags_RoundCornersBottom, topLight, topBarAcc, w, h);
            DrawMatteFinish(*panel, ImVec2(panelMin.x, std::max(panelMin.y, topBarY + topBarH - 1.0f)),
                            panelMax, searchRadius, topLight, 1.0f, ImDrawFlags_RoundCornersBottom, true);
            panel->PushClipRect(ImVec2(panelMin.x, panelMin.y + 1.0f), panelMax, true);
            panel->AddRect(panelMin, panelMax, ImColor(searchBorder), searchRadius, ImDrawFlags_RoundCornersBottom);
            panel->PopClipRect();
            panel->PopClipRect();
            DrawPanelDepth(panelMin, panelMax, searchRadius, topLight,
                           std::min(yandexDropdownHeight / 30.0f, 1.0f), true);

            ImGui::Indent(4.0f);
            if (dropdownResult->pending) {
                ImGui::TextColored(muted, "%s", g_searchSource == SearchSource::SoundCloud ? "Поиск в SoundCloud…" : "Поиск в Яндекс Музыке…");
            } else if (!searchError.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, muted);
                ImGui::TextWrapped("%s", searchError.c_str());
                ImGui::PopStyleColor();
            } else if (ymResults.empty()) {
                ImGui::TextColored(muted, "Ничего не найдено");
            } else {
                ImGui::TextColored(muted, "Найдено: %d", static_cast<int>(ymResults.size()));
            }
            ImGui::Unindent(4.0f);

            if (!ymResults.empty() && ImGui::GetContentRegionAvail().y >= 4.0f) {
                if (resetDropdownScroll) {
                    ImGui::SetNextWindowScroll(ImVec2(0, 0));
                    resetDropdownScroll = false;
                }
                if (ImGui::BeginChild("##YmTrackListScroll", ImVec2(0, 0))) {
                    ImGuiListClipper clipper;
                    clipper.Begin(static_cast<int>(ymResults.size()), rowH + rowGap);
                    while (clipper.Step()) {
                        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                            const auto& track = ymResults[row];
                            const int shelfIndex = findTrackByYmId(track.id);
                            const bool onShelf = shelfIndex >= 0;
                            const int progress = yandex.downloadProgress(track.id);
                            const bool downloading = progress >= -1;
                            ImGui::PushID(track.id.c_str());
                            const float width = ImGui::GetContentRegionAvail().x;
                            const ImVec2 pos = ImGui::GetCursorScreenPos();
                            const bool clicked = ImGui::InvisibleButton("##RowClick", ImVec2(width, rowH));
                            const bool hovered = ImGui::IsItemHovered();
                            ImDrawList* dl = ImGui::GetWindowDrawList();
                            const ImVec4 rowBg = ImLerp(ImVec4(1, 1, 1, hovered ? 0.10f : 0.035f),
                                ImVec4(0.13f, 0.16f, 0.22f, hovered ? 0.12f : 0.045f), topLight);
                            dl->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + rowH), ImColor(rowBg), 10.0f);

                            constexpr float artworkSize = 32.0f;
                            const ImVec2 artMin(pos.x + 7.0f, pos.y + (rowH - artworkSize) * 0.5f);
                            const ImVec2 artMax(artMin.x + artworkSize, artMin.y + artworkSize);
                            if (!track.thumbnailKey.empty()) visibleThumbnails.emplace_back(track.thumbnailKey);
                            const GLuint thumb = g_yandexThumbnails.textureFor(std::wstring_view(track.thumbnailKey));
                            if (thumb != 0) {
                                dl->AddImageRounded((ImTextureID)(intptr_t)thumb, artMin, artMax,
                                    ImVec2(0, 1), ImVec2(1, 0), IM_COL32_WHITE, 5.0f);
                            } else {
                                dl->AddRectFilled(artMin, artMax, ImColor(rowBg), 5.0f);
                                const ImVec2 center((artMin.x + artMax.x) * 0.5f, (artMin.y + artMax.y) * 0.5f);
                                dl->AddCircle(center, 7.0f, ImColor(muted), 16, 1.2f);
                                dl->AddCircleFilled(center, 1.5f, ImColor(muted));
                            }

                            const std::string action = downloading ? (progress < 0 ? "…" : std::to_string(progress) + "%") :
                                (onShelf ? "На полке" : "Скачать");
                            const ImVec2 actionText = ImGui::CalcTextSize(action.c_str());
                            constexpr float chipWidth = 82.0f;
                            const float chipX = pos.x + width - chipWidth - 7.0f;
                            const std::string duration = formatTime(static_cast<float>(track.duration));
                            const ImVec2 durSize = ImGui::CalcTextSize(duration.c_str());
                            const float durX = chipX - durSize.x - 9.0f;
                            const float textLeft = artMax.x + 8.0f;
                            const bool showDuration = durX - textLeft > 68.0f;
                            const float textRight = (showDuration ? durX : chipX) - 8.0f;
                            const auto drawLabel = [&](const std::string& label, float y, const ImVec4& color) {
                                if (textRight <= textLeft) return;
                                ImGui::PushStyleColor(ImGuiCol_Text, color);
                                ImGui::RenderTextEllipsis(dl, ImVec2(textLeft, y),
                                    ImVec2(textRight, y + ImGui::GetFontSize()), textRight, textRight,
                                    label.data(), label.data() + label.size(), nullptr);
                                ImGui::PopStyleColor();
                            };
                            drawLabel(track.title, pos.y + 5.0f, resultsInk(ImVec4(0.95f, 0.97f, 1, 1)));
                            const std::string subtitle = track.album.empty() ? track.artist : track.artist + " · " + track.album;
                            drawLabel(subtitle, pos.y + 24.0f, muted);
                            if (showDuration) {
                                dl->AddText(ImVec2(durX, pos.y + (rowH - durSize.y) * 0.5f),
                                            ImColor(muted), duration.c_str());
                            }

                            const ImVec4 chipBg = hovered && !onShelf && !downloading
                                ? ImVec4(topBarAcc.r, topBarAcc.g, topBarAcc.b, 0.27f)
                                : ImLerp(ImVec4(1, 1, 1, 0.08f), ImVec4(0.13f, 0.16f, 0.22f, 0.09f), topLight);
                            const ImVec2 chipMin(chipX, pos.y + (rowH - 26.0f) * 0.5f);
                            dl->AddRectFilled(chipMin, ImVec2(chipMin.x + chipWidth, chipMin.y + 26.0f),
                                              ImColor(chipBg), 8.0f);
                            if (downloading) {
                                const float innerWidth = chipWidth - 14.0f;
                                const float x = chipMin.x + 7.0f;
                                const float y = chipMin.y + 22.0f;
                                dl->AddRectFilled(ImVec2(x, y), ImVec2(x + innerWidth, y + 2.0f), ImColor(muted.x, muted.y, muted.z, 0.20f), 1.0f);
                                const float left = progress < 0 ? static_cast<float>(std::fmod(now, 0.9) / 0.9) * (innerWidth - 14.0f) : 0.0f;
                                const float right = progress < 0 ? left + 14.0f : innerWidth * (progress / 100.0f);
                                dl->AddRectFilled(ImVec2(x + left, y), ImVec2(x + right, y + 2.0f),
                                                 ImColor(topBarAcc.r, topBarAcc.g, topBarAcc.b, 0.95f), 1.0f);
                                lastActiveTime = now;
                            }
                            dl->AddText(ImVec2(chipMin.x + (chipWidth - actionText.x) * 0.5f,
                                               chipMin.y + (26.0f - actionText.y) * 0.5f - (downloading ? 2.0f : 0.0f)),
                                        ImColor(onShelf ? muted : resultsInk(ImVec4(0.93f, 0.95f, 1, 1))), action.c_str());

                            if (clicked && showYandexResults) {
                                if (onShelf) {
                                    if (requestTrackPlayback(shelfIndex, audio)) {
                                        focusTrackOnShelf(shelfIndex, g_visibleIndices);
                                    }
                                } else if (!downloading) {
                                    g_downloadOrigins[track.id] = ImVec2((artMin.x + artMax.x) * 0.5f,
                                                                           (artMin.y + artMax.y) * 0.5f);
                                    yandex.downloadTrackAsync(track);
                                }
                            }
                            ImGui::PopID();
                        }
                    }
                }
                ImGui::EndChild();
            }
            ImGui::End();
            ImGui::PopStyleVar(4);
            ImGui::PopStyleColor(3);
        }
        g_yandexThumbnails.update(visibleThumbnails);

        std::erase_if(g_downloadArrivals, [&](const DownloadArrival& arrival) { return now - arrival.started >= 0.58; });
        if (!g_showTrackEditor && !g_showYmAuthModal) {
            for (const auto& arrival : g_downloadArrivals) {
                const auto track = g_trackPaths.find(arrival.path);
                if (track == g_trackPaths.end() || track->second < 0) continue;
                const auto position = std::find(g_visibleIndices.begin(), g_visibleIndices.end(), track->second);
                if (position == g_visibleIndices.end()) continue;
                const int slot = static_cast<int>(position - g_visibleIndices.begin());
                const glm::vec2 top = renderer.getBoxTopScreenPos(slot, 0.0f, g_shelfScroll);
                const glm::vec2 bottom = renderer.getBoxBottomScreenPos(slot, 0.0f, g_shelfScroll);
                const float progress = static_cast<float>((now - arrival.started) / 0.58);
                const float ease = Animation::smoothStep(progress);
                const ImVec2 center(ImLerp(arrival.origin.x, (top.x + bottom.x) * 0.5f, ease),
                                    ImLerp(arrival.origin.y, (top.y + bottom.y) * 0.5f, ease) -
                                        std::sin(progress * 3.14159265f) * 24.0f);
                const float radius = ImLerp(16.0f, 28.0f, ease);
                const ImVec2 min(center.x - radius, center.y - radius);
                const ImVec2 max(center.x + radius, center.y + radius);
                const float opacity = 1.0f - Animation::smoothStep(std::clamp((progress - 0.55f) / 0.45f, 0.0f, 1.0f));
                const TrackData& item = g_playlist[track->second];
                ImDrawList* dl = ImGui::GetForegroundDrawList();
                const GLuint cover = g_coverTextures.textureFor(item);
                if (cover) {
                    dl->AddImageRounded((ImTextureID)(intptr_t)cover, min, max, ImVec2(0, 1), ImVec2(1, 0),
                                        ImColor(1.0f, 1.0f, 1.0f, opacity), 6.0f);
                }
                dl->AddRect(min, max, ImColor(item.accentColor.r, item.accentColor.g, item.accentColor.b, opacity), 6.0f);
                lastActiveTime = now;
            }
        }

        // Правая капсула управления окном
        const auto drawWindowControls = [&](bool aboveSettings) {
            const float winCtrlW = 126.0f;
            ImGui::SetNextWindowPos(ImVec2(static_cast<float>(w) - winCtrlW - 18.0f, topBarY), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(winCtrlW, topBarH), ImGuiCond_Always);
            float windowLight = surfaceLight(w - 18.0f - winCtrlW * 0.5f, topBarY + topBarH * 0.5f);
            if (aboveSettings)
                windowLight = ImLerp(windowLight, themeEase, Animation::smoothStep(g_settingsAnimProgress));
            ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(windowLight));
            ImGui::PushStyleColor(ImGuiCol_Border, CalmGlassBorder(windowLight));
            ImGui::Begin("##WindowControlsPill", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoScrollbar);
            if (aboveSettings)
                ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
            DrawWindowMaterial(windowLight);
            const float btnW = 32.0f;
            const float btnH = 30.0f;
            const float by = (topBarH - btnH) * 0.5f;
            glm::vec3 winBtnAcc = renderer.getAccentAtScreenPos(glm::vec2(static_cast<float>(w) - 60.0f, by + btnH * 0.5f));
            ImVec4 accCol(winBtnAcc.r, winBtnAcc.g, winBtnAcc.b, 1.0f);

            ImGui::SetCursorPos(ImVec2(9.0f, by));
            if (IconButton("##WinMin", IconType::Minimize, ImVec2(btnW, btnH), false, accCol, 1.0f, false, 0.0f, windowLight)) {
                PostMessageW(hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
            }

            bool isMax = (IsZoomed(hwnd) != FALSE);
            ImGui::SetCursorPos(ImVec2(9.0f + btnW + 6.0f, by));
            if (IconButton("##WinMax", isMax ? IconType::Restore : IconType::Maximize, ImVec2(btnW, btnH), false, accCol, 1.0f, false, 0.0f, windowLight)) {
                PostMessageW(hwnd, WM_SYSCOMMAND, isMax ? SC_RESTORE : SC_MAXIMIZE, 0);
            }

            ImGui::SetCursorPos(ImVec2(9.0f + (btnW + 6.0f) * 2.0f, by));
            if (IconButton("##WinClose", IconType::CloseWin, ImVec2(btnW, btnH), false, accCol, 1.0f, false, 0.0f, windowLight)) {
                PostMessageW(hwnd, WM_SYSCOMMAND, SC_CLOSE, 0);
            }
            ImGui::End();
            ImGui::PopStyleColor(2);
        };
        const bool settingsOverScene = g_showSettingsWindow || g_settingsAnimProgress > 0.0f;
        if (!settingsOverScene)
            drawWindowControls(false);

        if (!io.WantCaptureMouse && mouseY >= 0.0 && mouseY < 72.0) {
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                PostMessageW(hwnd, WM_SYSCOMMAND, IsZoomed(hwnd) ? SC_RESTORE : SC_MAXIMIZE, 0);
            } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                ReleaseCapture();
                SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            }
        }

        // Подсказка на пустом экране
        if (g_playlist.empty() && g_pendingLoadQueue.empty()) {
            float hintW = 440.0f, hintH = 88.0f;
            ImGui::SetNextWindowPos(ImVec2((w - hintW) * 0.5f, (h - hintH) * 0.45f), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(hintW, hintH), ImGuiCond_Always);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(0.0f));
            ImGui::PushStyleColor(ImGuiCol_Border, CalmGlassBorder(0.0f));
            ImGui::Begin("EmptyHint", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove);
            DrawWindowMaterial(0.0f);

            const char* line1 = "Перетащите аудиофайлы или папку с музыкой в окно";
            const char* line2 = "или нажмите «+ Файлы» / «+ Папка» на верхней панели";
            ImVec2 s1 = ImGui::CalcTextSize(line1);
            ImVec2 s2 = ImGui::CalcTextSize(line2);
            float blockH = s1.y + s2.y + 6.0f;
            float sy = (hintH - blockH) * 0.5f;

            ImGui::SetCursorPos(ImVec2((hintW - s1.x) * 0.5f, sy));
            ImGui::TextColored(ImVec4(0.95f, 0.96f, 0.99f, 1.0f), "%s", line1);
            ImGui::SetCursorPos(ImVec2((hintW - s2.x) * 0.5f, sy + s1.y + 6.0f));
            ImGui::TextColored(ImVec4(0.58f, 0.64f, 0.74f, 1.0f), "%s", line2);

            ImGui::End();
            ImGui::PopStyleColor(2);
        }

        // ================== 4. НИЖНИЙ БАР ПЛЕЕРА ==================
        const bool dockVisible = hudAlpha > 0.01f && !g_playlist.empty();
        if (dockVisible) {

            glm::vec3 dockAccent = renderer.getAccentAtScreenPos(glm::vec2(dockX + dockW * 0.5f, dockY + dockH * 0.5f));
            ImVec4 barBgColor(
                dockAccent.r * 0.10f + 0.06f,
                dockAccent.g * 0.10f + 0.07f,
                dockAccent.b * 0.10f + 0.09f,
                0.58f * hudAlpha
            );
            ImVec4 barBorderColor(
                dockAccent.r * 0.32f + 0.36f,
                dockAccent.g * 0.32f + 0.36f,
                dockAccent.b * 0.32f + 0.36f,
                0.14f * hudAlpha
            );
            ImVec4 accentRGBA(dockAccent.r, dockAccent.g, dockAccent.b, hudAlpha);

            auto getUICol = [&](float localX, float localY) -> ImVec4 {
                glm::vec3 c = renderer.getAccentAtScreenPos(glm::vec2(dockX + localX, dockY + localY));
                return ImVec4(c.r, c.g, c.b, hudAlpha);
            };

            ImGui::SetNextWindowPos(ImVec2(dockX, dockY), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(dockW, dockH), ImGuiCond_Always);

            const ImVec4 lightBarBg(dockAccent.r * 0.10f + 0.82f, dockAccent.g * 0.10f + 0.83f,
                                    dockAccent.b * 0.10f + 0.85f, 0.38f * hudAlpha);
            const float dockLight = surfaceLight(w * 0.5f, dockY + dockH * 0.5f);
            const ImVec4 dockInk(0.16f, 0.19f, 0.25f, hudAlpha);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImLerp(barBgColor, lightBarBg, dockLight));
            ImGui::PushStyleColor(ImGuiCol_Border, barBorderColor);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, hudAlpha));

            ImGui::Begin("LiquidGlassDockBar", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);
            DrawWindowMaterial(dockLight, hudAlpha);

            const auto& curTrack = g_playlist[displayTrackIdx];
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImVec2 winPos = ImGui::GetWindowPos();

            // Старт трека: миниатюра в доке быстро проявляется по альфе, без паузы и пустого слота.
            const bool dockStartFade = discFlightProgress > 0.0f && discFlightProgress < 0.995f &&
                                       !g_lyricsInspectMode && displayTrackIdx == g_selectedTrack;
            const float coverReveal = dockStartFade ? glm::smoothstep(0.0f, 0.24f, discFlightProgress) : 1.0f;
            const float coverSz = dockCoverSize;
            const float coverX = dockCoverInset;
            const float coverY = (dockH - coverSz) * 0.5f;

            ImGui::SetCursorPos(ImVec2(coverX, coverY));
            ImGui::InvisibleButton("##RoundedCoverBtn", ImVec2(coverSz, coverSz));
            if (ImGui::IsItemClicked()) {
                // Клик по обложке в док-баре выдвигает 3D-бокс и переворачивает его задней крышкой с текстом песни!
                g_lyricsInspectMode = !g_lyricsInspectMode;
                g_inspectShowFront = false;
                triggerAutoLyricsForTrack(displayTrackIdx, audio);
                focusTrackOnShelf(displayTrackIdx, g_visibleIndices);
            }
            if (const GLuint coverTexture = g_coverTextures.textureFor(curTrack)) {
                ImVec2 pMin(winPos.x + coverX, winPos.y + coverY);
                ImVec2 pMax(pMin.x + coverSz, pMin.y + coverSz);
                dl->AddImageRounded(
                    (ImTextureID)(intptr_t)coverTexture,
                    pMin,
                    pMax,
                    ImVec2(0, 1),
                    ImVec2(1, 0),
                    ImColor(1.0f, 1.0f, 1.0f, hudAlpha * coverReveal),
                    12.0f
                );
                dl->AddRect(pMin, pMax, ImColor(1.0f, 1.0f, 1.0f, 0.22f * hudAlpha * coverReveal), 12.0f, 0, 1.0f);
            }

            const float centerAxisX = dockW * 0.5f;
            const float row1CenterY = 29.0f;
            const float row2CenterY = 67.0f;
            const float secBtnSz = 32.0f;
            const float mainBtnSz = 36.0f;
            const float btnGap = 6.0f;
            const float totalBtnsW = secBtnSz * 5.0f + mainBtnSz + btnGap * 5.0f;
            const float textX = coverX + coverSz + 16.0f;
            const float textRight = centerAxisX - totalBtnsW * 0.5f - 10.0f;
            auto drawTrackLine = [&](const std::string& text, float x, float centerY, const ImVec4& color) {
                if (x >= textRight || text.empty()) return;
                const float right = std::floor(winPos.x + textRight);
                const ImVec2 pos(std::round(winPos.x + x), std::round(winPos.y + centerY - ImGui::GetFontSize() * 0.5f));
                ImGui::PushStyleColor(ImGuiCol_Text, color);
                ImGui::RenderTextEllipsis(dl, pos, ImVec2(right, pos.y + ImGui::GetFontSize()),
                                          right, right, text.c_str(), text.c_str() + text.size(), nullptr);
                ImGui::PopStyleColor();
            };

            const float coverCenterY = coverY + coverSz * 0.5f;
            const float trackLineOffset = (ImGui::GetTextLineHeight() + 4.0f) * 0.5f;
            const bool useSemiboldTitle = !g_boldInterfaceFont && g_fontArtistMedium;
            if (useSemiboldTitle) ImGui::PushFont(g_fontArtistMedium);
            drawTrackLine(curTrack.title, textX, coverCenterY - trackLineOffset,
                          ImLerp(ImVec4(0.98f, 0.99f, 1.0f, hudAlpha), dockInk, dockLight));
            if (useSemiboldTitle) ImGui::PopFont();
            drawTrackLine(curTrack.artist, textX, coverCenterY + trackLineOffset,
                          ImLerp(ImVec4(0.70f, 0.76f, 0.86f, hudAlpha),
                                 ImVec4(0.30f, 0.34f, 0.41f, hudAlpha), dockLight));
            float bx = centerAxisX - totalBtnsW * 0.5f;

            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - secBtnSz * 0.5f));
            if (IconButton("##ShuffleBtn", IconType::Shuffle, ImVec2(secBtnSz, secBtnSz), g_isShuffle, getUICol(bx + secBtnSz * 0.5f, row1CenterY), hudAlpha, false, 0.0f, dockLight, true)) {
                g_isShuffle = !g_isShuffle;
            }
            bx += secBtnSz + btnGap;

            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - secBtnSz * 0.5f));
            if (IconButton("##PrevBtn", IconType::Prev, ImVec2(secBtnSz, secBtnSz), false, getUICol(bx + secBtnSz * 0.5f, row1CenterY), hudAlpha, false, 0.0f, dockLight, true)) {
                if (g_pendingPlayback.path.empty() && audio.getPlaybackPosition() > 3.0f) {
                    audio.seekTo(0.0f);
                } else {
                    const auto& listToUse = g_visibleIndices.empty() ? std::vector<int>{displayTrackIdx} : g_visibleIndices;
                    int prevIdx = getPrevTrackIndex(listToUse);
                    if (prevIdx >= 0 && requestTrackPlayback(prevIdx, audio)) {
                        focusTrackOnShelf(prevIdx, g_visibleIndices);
                    }
                }
            }
            bx += secBtnSz + btnGap;

            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - mainBtnSz * 0.5f));
            IconType playIcon = audio.isPlaying() ? IconType::Pause : IconType::Play;
            if (IconButton("##PlayPauseBtn", playIcon, ImVec2(mainBtnSz, mainBtnSz), false, getUICol(bx + mainBtnSz * 0.5f, row1CenterY), hudAlpha, true, 0.0f, dockLight)) {
                togglePlayback(audio, displayTrackIdx);
            }
            bx += mainBtnSz + btnGap;

            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - secBtnSz * 0.5f));
            if (IconButton("##NextBtn", IconType::Next, ImVec2(secBtnSz, secBtnSz), false, getUICol(bx + secBtnSz * 0.5f, row1CenterY), hudAlpha, false, 0.0f, dockLight, true)) {
                const auto& listToUse = g_visibleIndices.empty() ? std::vector<int>{displayTrackIdx} : g_visibleIndices;
                int nextIdx = getNextTrackIndex(listToUse, true);
                if (nextIdx >= 0 && requestTrackPlayback(nextIdx, audio)) {
                    focusTrackOnShelf(nextIdx, g_visibleIndices);
                }
            }
            bx += secBtnSz + btnGap;

            LoopMode lm = audio.getLoopMode();
            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - secBtnSz * 0.5f));
            ImVec4 loopCol = getUICol(bx + secBtnSz * 0.5f, row1CenterY);
            if (IconButton("##LoopBtn", IconType::Repeat, ImVec2(secBtnSz, secBtnSz), lm != LoopMode::None, loopCol, hudAlpha, false, 0.0f, dockLight, true)) {
                if (lm == LoopMode::All) audio.setLoopMode(LoopMode::Track);
                else if (lm == LoopMode::Track) audio.setLoopMode(LoopMode::None);
                else audio.setLoopMode(LoopMode::All);
                lastActiveTime = now;
            }
            if (lm == LoopMode::Track) {
                ImVec2 rMin = ImGui::GetItemRectMin();
                ImFont* font = g_fontUiSmallBold ? g_fontUiSmallBold : ImGui::GetFont();
                const float fontSize = font->FontSize;
                const ImVec2 textSize = font->CalcTextSizeA(fontSize, FLT_MAX, -1.0f, "1");
                const ImVec2 pos(std::round(rMin.x + (secBtnSz - textSize.x) * 0.5f),
                                 std::round(rMin.y + (secBtnSz - textSize.y) * 0.5f));
                const ImVec4 ink = ImLerp(loopCol, ImVec4(loopCol.x * 0.68f, loopCol.y * 0.68f,
                                                         loopCol.z * 0.68f, loopCol.w), dockLight);
                dl->AddText(font, fontSize, pos, ImColor(ink), "1");
            }
            bx += secBtnSz + btnGap;

            // Кнопка «Оборот бокса / Текст песни (Караоке)» в нижнем баре
            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - secBtnSz * 0.5f));
            if (IconButton("##LyricsFlipBtn", IconType::Lyrics, ImVec2(secBtnSz, secBtnSz), g_lyricsInspectMode, getUICol(bx + secBtnSz * 0.5f, row1CenterY), hudAlpha, false, 0.0f, dockLight, true)) {
                g_lyricsInspectMode = !g_lyricsInspectMode;
                g_inspectShowFront = false;
                if (g_lyricsInspectMode) {
                    triggerAutoLyricsForTrack(displayTrackIdx, audio);
                }
            }

            const float barW = 260.0f;
            const float barH = 16.0f;
            const float barX = centerAxisX - barW * 0.5f;

            static bool s_isScrubbing = false;
            static float s_scrubTime = 0.0f;

            float curSec = audio.getPlaybackPosition();
            float totSec = audio.getDuration();
            if (!s_isScrubbing) {
                s_scrubTime = curSec;
            }

            std::string curTimeStr = formatTime(s_isScrubbing ? s_scrubTime : curSec);
            std::string totTimeStr = formatTime(totSec);

            ImVec2 curTimeSz = ImGui::CalcTextSize(curTimeStr.c_str());
            ImVec2 totTimeSz = ImGui::CalcTextSize(totTimeStr.c_str());

            ImGui::SetCursorPos(ImVec2(barX - curTimeSz.x - 10.0f, row2CenterY - curTimeSz.y * 0.5f));
            ImGui::TextColored(ImLerp(getUICol(barX - curTimeSz.x * 0.5f, row2CenterY), dockInk, dockLight * 0.65f), "%s", curTimeStr.c_str());

            ImGui::SetCursorPos(ImVec2(barX, row2CenterY - barH * 0.5f));
            if (CustomScrubber("##CenteredScrubber", &s_scrubTime, totSec, barW, barH, getUICol(barX + barW * 0.5f, row2CenterY), true, &s_isScrubbing, dockLight)) {
                audio.seekTo((totSec > 0.0f) ? (s_scrubTime / totSec) : 0.0f);
            }

            ImGui::SetCursorPos(ImVec2(barX + barW + 10.0f, row2CenterY - totTimeSz.y * 0.5f));
            ImGui::TextColored(ImLerp(ImVec4(0.75f, 0.80f, 0.88f, hudAlpha), dockInk, dockLight), "%s", totTimeStr.c_str());

            const float rightCenterY = dockH * 0.5f;
            const float volBarW = 86.0f;
            const float volBarH = 16.0f;
            const float muteBtnSz = 30.0f;
            const float rightPad = 22.0f;

            float volBarX = dockW - rightPad - volBarW;
            float muteBtnX = volBarX - 8.0f - muteBtnSz;

            float curVol = audio.isMuted() ? 0.0f : audio.getVolume();
            IconType volIcon = (audio.isMuted() || curVol <= 0.001f) ? IconType::Mute : IconType::Volume;

            ImGui::SetCursorPos(ImVec2(muteBtnX, rightCenterY - muteBtnSz * 0.5f));
            if (IconButton("##MuteBtn", volIcon, ImVec2(muteBtnSz, muteBtnSz), audio.isMuted(), getUICol(muteBtnX + muteBtnSz * 0.5f, rightCenterY), hudAlpha, false, curVol, dockLight, true)) {
                audio.toggleMute();
            }

            ImGui::SetCursorPos(ImVec2(volBarX, rightCenterY - volBarH * 0.5f));
            float vol = curVol;
            if (CustomScrubber("##VolScrubber", &vol, 1.0f, volBarW, volBarH, getUICol(volBarX + volBarW * 0.5f, rightCenterY), false, nullptr, dockLight)) {
                audio.setVolume(vol);
            }

            ImGui::End();
            ImGui::PopStyleColor(3);
        }

        // ------------------ 5. КЛИКИ ПО БОКСАМ И КОНТЕКСТНОЕ МЕНЮ ПО ПКМ ------------------
        if (!io.WantCaptureMouse && !g_roulette.active && mouseY >= 72.0) {
            if (g_lyricsInspectMode) {
                // Клик мимо центрального бокса в режиме осмотра плавно возвращает бокс на полку
                if (g_inspectProgress > 0.0f && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && mouseY < h - 110.0) {
                    glm::vec4 br = renderer.getInspectBoxScreenRect();
                    if (mouseX < br.x - 20.0 || mouseX > br.z + 20.0 || mouseY < br.y - 50.0 || mouseY > br.w + 20.0) {
                        g_lyricsInspectMode = false;
                        lastActiveTime = now;
                    }
                }
            } else if (removalPhase == RemovalPhase::Idle && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
                       glm::length(glm::vec2(io.MouseDelta.x, io.MouseDelta.y)) < 2.0f) {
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
            DrawFrostedBackdrop(*menuDraw, menuMin, menuMax, 16.0f, 0, themeEase, menuAccent, w, h);
            menuDraw->AddRect(menuMin, menuMax, ImGui::GetColorU32(CalmGlassBorder(themeEase)), 16.0f, 0, 1.0f);
            if (g_contextMenuTrack >= 0 && g_contextMenuTrack < static_cast<int>(g_playlist.size())) {
                const auto& ct = g_playlist[g_contextMenuTrack];
                ImGui::Indent(8.0f);
                ImGui::TextColored(ImVec4(ct.accentColor.r * (1.0f - themeEase * 0.4f), ct.accentColor.g * (1.0f - themeEase * 0.4f), ct.accentColor.b * (1.0f - themeEase * 0.4f), 1.0f), "%s", truncateUtf8(ct.title, 26).c_str());
                ImGui::Unindent(8.0f);
                ImGui::Separator();
                if (RoundedMenuItem("Воспроизвести", menuAccent)) {
                    if (requestTrackPlayback(g_contextMenuTrack, audio)) {
                        focusTrackOnShelf(g_contextMenuTrack, g_visibleIndices);
                    }
                }
                if (RoundedMenuItem("Текст песни", menuAccent)) {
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
                    openTrackEditor(g_contextMenuTrack);
                }
            }

            if (RoundedMenuItem("Сортировать по исполнителю", menuAccent, &g_sortShelfByArtist)) {
                g_sortShelfByArtist = !g_sortShelfByArtist;
                g_searchDirty = true;
                rebuildVisibleIndicesIfNeeded();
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
        ImGui::PopStyleColor(8);
        ImGui::PopStyleVar(5);

        // ------------------ ДИАЛОГ С ГОРАЧИМИ КЛАВИШАМИ ------------------
        static bool s_hotkeysWasOpen = false;
        if (g_showHotkeysDialog && !s_hotkeysWasOpen) {
            ImGui::OpenPopup("Горячие клавиши##Modal");
        }
        s_hotkeysWasOpen = g_showHotkeysDialog;
        ImGui::SetNextWindowSize(ImVec2(500.0f, 480.0f), ImGuiCond_Appearing);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f, 16.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 18.0f);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, CalmGlassSurface(themeEase, 1.0f, true));
        ImGui::PushStyleColor(ImGuiCol_Border, CalmGlassBorder(themeEase));
        if (ImGui::BeginPopupModal("Горячие клавиши##Modal", &g_showHotkeysDialog, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
            DrawWindowMaterial(themeEase);
            ImGui::TextColored(ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1.0f), "Горячие клавиши Jewel Box Player");
            ImGui::Separator();
            ImGui::Spacing();

            auto drawShortcutRow = [&](const char* keys, const char* desc) {
                const ImVec4 keyInk = ImLerp(ImVec4(0.42f, 0.82f, 1.0f, 1.0f), ImVec4(0.12f, 0.38f, 0.68f, 1.0f), themeEase);
                const ImVec4 descInk = ImLerp(ImVec4(0.92f, 0.94f, 0.98f, 1.0f), ImVec4(0.14f, 0.17f, 0.22f, 1.0f), themeEase);
                ImGui::TextColored(keyInk, "%-22s", keys);
                ImGui::SameLine(190.0f);
                ImGui::TextColored(descInk, "%s", desc);
            };

            drawShortcutRow("Пробел", "Воспроизведение / Пауза");
            drawShortcutRow("Ctrl + ->  /  N  /  .", "Следующий трек");
            drawShortcutRow("Ctrl + <-  /  P  /  ,", "Предыдущий трек");
            drawShortcutRow("<-  /  ->", "Перемотка на ±5 сек (с Shift: ±15 сек)");
            drawShortcutRow("Вверх  /  Вниз", "Громкость ±5%");
            drawShortcutRow("M", "Включить / выключить звук");
            drawShortcutRow("S", "Случайный порядок (Shuffle)");
            drawShortcutRow("Ctrl + R  /  T", "Циклический повтор (Трек / Всё / Выкл)");
            drawShortcutRow("L", "Текст песни (Оборот 3D-бокса)");
            drawShortcutRow("R", "Рулетка случайного выбора");
            drawShortcutRow("Ctrl + F  /  /", "Быстрый поиск");
            drawShortcutRow("Ctrl + O", "Добавить файлы в коллекцию");
            drawShortcutRow("Ctrl + Shift + O", "Добавить папку в коллекцию");
            drawShortcutRow("F1", "Эта справка по горячим клавишам");
            drawShortcutRow("F3", "Дебаг-монитор производительности");
            drawShortcutRow("Esc", "Закрыть текст / сбросить поиск");

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            ImGui::TextColored(ImLerp(ImVec4(0.68f, 0.74f, 0.85f, 0.95f), ImVec4(0.34f, 0.38f, 0.45f, 0.95f), themeEase),
                               "Медиаклавиши клавиатуры/гарнитуры и шторка SMTC работают глобально.");

            ImGui::Spacing();
            float btnW = 110.0f;
            ImGui::SetCursorPosX((500.0f - btnW) * 0.5f);
            if (ImGui::Button("Закрыть", ImVec2(btnW, 30.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                g_showHotkeysDialog = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);

        // ------------------ МОДАЛЬНОЕ ОКНО АВТОРИЗАЦИИ ЯНДЕКС МУЗЫКИ ------------------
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
            ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg,
                                  dialogSurface(ImVec4(0.02f, 0.025f, 0.04f, 0.50f), ImVec4(0.06f, 0.07f, 0.10f, 0.32f)));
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
        if (g_showYmAuthModal) {
            if (!ImGui::IsPopupOpen("Яндекс Музыка##AuthModal")) ImGui::OpenPopup("Яндекс Музыка##AuthModal");
            const float yandexWidth = std::min(480.0f, std::max(320.0f, io.DisplaySize.x - 24.0f));
            ImGui::SetNextWindowSize(ImVec2(yandexWidth, 0.0f), ImGuiCond_Always);
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                                    ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20.0f, 18.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 11.0f);
            pushDialogPalette();
            ImVec4 ymDialogBg = CalmGlassSurface(themeEase, 1.0f, true);
            ymDialogBg.w = 0.94f;
            ImGui::PushStyleColor(ImGuiCol_PopupBg, ymDialogBg);
            ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 18.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 8.0f));

            if (ImGui::BeginPopupModal("Яндекс Музыка##AuthModal", &g_showYmAuthModal,
                                       ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar)) {
                DrawWindowMaterial(themeEase);
                const float width = ImGui::GetWindowWidth();
                const ImVec4 accent(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1);
                const auto close = [&] {
                    g_showYmAuthModal = false;
                    ImGui::CloseCurrentPopup();
                };

                if (dialogTitle) ImGui::PushFont(dialogTitle);
                ImGui::TextUnformatted("Яндекс Музыка");
                if (dialogTitle) ImGui::PopFont();
                ImGui::SameLine(width - 48.0f);
                if (IconButton("##CloseYmModal", IconType::CloseWin, ImVec2(28, 28), false, accent,
                               1.0f, false, 0.0f, themeEase) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                    close();
                }
                auto& yandex = YandexMusicManager::instance();
                if (yandex.isAuthenticated()) {
                    g_ymTokenInput[0] = '\0';
                    const std::string user = yandex.getUserName();
                    if (!user.empty()) ImGui::TextUnformatted(user.c_str());
                    ImGui::TextColored(dialogMuted, "%s", user.empty() ? "Вход сохранён" : "Аккаунт подключён");
                    ImGui::Spacing();
                    if (ImGui::Button("Выйти из аккаунта", ImVec2(156, 34))) yandex.logoutAsync();
                    ImGui::SameLine(width - 114.0f);
                    if (dialogPrimary("Готово", ImVec2(94, 34))) close();
                } else {
                    ImGui::TextWrapped("Войдите в Яндекс и скопируйте ссылку из адресной строки после входа.");
                    if (ImGui::Button("Открыть вход в Яндекс", ImVec2(0, 34))) {
                        ShellExecuteW(nullptr, L"open",
                            L"https://oauth.yandex.ru/authorize?response_type=token&client_id=23cabbbdc6cd418abb4b39c32c41195d",
                            nullptr, nullptr, SW_SHOWNORMAL);
                    }
                    ImGui::Spacing();
                    constexpr float pasteWidth = 94.0f;
                    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - pasteWidth - ImGui::GetStyle().ItemSpacing.x);
                    const bool entered = ImGui::InputTextWithHint("##YmTokenIn", "Ссылка или токен", g_ymTokenInput,
                        sizeof(g_ymTokenInput), ImGuiInputTextFlags_EnterReturnsTrue);
                    const bool tokenActive = ImGui::IsItemActive();
                    const auto pasteToken = [] {
                        const std::string clip = AppGetClipboardUtf8Clean();
                        if (!clip.empty()) strncpy_s(g_ymTokenInput, sizeof(g_ymTokenInput), clip.c_str(), _TRUNCATE);
                    };
                    if (ImGui::BeginPopupContextItem("##YmTokenCtx")) {
                        if (ImGui::MenuItem("Вставить (Ctrl+V)")) pasteToken();
                        if (g_ymTokenInput[0] && ImGui::MenuItem("Очистить")) g_ymTokenInput[0] = '\0';
                        ImGui::EndPopup();
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Вставить", ImVec2(pasteWidth, 0))) pasteToken();
                    if (tokenActive && (io.KeyCtrl || (GetAsyncKeyState(VK_CONTROL) & 0x8000)) &&
                        (ImGui::IsKeyPressed(ImGuiKey_V) || (GetAsyncKeyState(0x56) & 0x0001))) {
                        pasteToken();
                    }
                    const bool busy = yandex.isAuthBusy();
                    const std::string authMessage = yandex.getAuthMessage();
                    if (busy) {
                        ImGui::TextColored(dialogMuted, "Подключение…");
                    } else if (!authMessage.empty()) {
                        ImGui::PushStyleColor(ImGuiCol_Text, dialogMuted);
                        ImGui::TextWrapped("%s", authMessage.c_str());
                        ImGui::PopStyleColor();
                    }

                    const bool canSubmit = g_ymTokenInput[0] != '\0' && !busy;
                    ImGui::BeginDisabled(!canSubmit);
                    if ((dialogPrimary("Подключить", ImVec2(132, 34)) || entered) && canSubmit) {
                        yandex.submitTokenAsync(g_ymTokenInput);
                    }
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    if (ImGui::Button("Отмена", ImVec2(94, 34))) close();
                }

                ImGui::EndPopup();
            }
            ImGui::PopStyleColor(13);
            ImGui::PopStyleVar(4);
        }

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
            const float editorDuration = g_editorClosing ? 0.18f : 0.24f;
            g_editorAnim = Animation::advance(g_editorAnim, editorTarget, dt / editorDuration);
        } else {
            g_editorAnim = 0.0f;
        }
        const float editorEased = Animation::smoothStep(g_editorAnim);

        if (g_showTrackEditor && !s_editorWasOpen) {
            ImGui::OpenPopup("Редактор трека##TrackEditor");
        }
        s_editorWasOpen = g_showTrackEditor;

        bool editorHasTrack = (g_trackEditorIndex >= 0 &&
                               g_trackEditorIndex < static_cast<int>(g_playlist.size()));
        const TrackData* editorTrack = editorHasTrack ? &g_playlist[g_trackEditorIndex] : nullptr;
        if (g_showTrackEditor) {
            const float width = std::min(840.0f, std::max(540.0f, io.DisplaySize.x - 28.0f));
            constexpr float paddingX = 20.0f;
            constexpr float paddingY = 16.0f;
            constexpr float buttonHeight = 32.0f;
            constexpr float actionGap = 6.0f;
            const float coverSide = std::clamp(std::floor((width - paddingX * 2.0f) * 0.31f), 154.0f, 238.0f);
            const float contentHeight = 166.0f + coverSide + buttonHeight * 2.0f + actionGap + 8.0f;
            const float height = std::min(contentHeight, std::max(300.0f, io.DisplaySize.y - 28.0f));
            const float slide = (1.0f - editorEased) * 18.0f;
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f + slide),
                                    ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(paddingX, paddingY));
            ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 18.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 11.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 8.0f));
            pushDialogPalette();

            if (ImGui::BeginPopupModal("Редактор трека##TrackEditor", &g_showTrackEditor,
                                       ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings)) {
                DrawWindowMaterial(themeEase, editorEased);
                ImDrawList* dl = ImGui::GetWindowDrawList();
                g_editorForegroundDrawLists.push_back(dl);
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
                if (editorTrack) {
                    constexpr float saveWidth = 100.0f;
                    const float fieldWidth = (contentWidth - saveWidth - 16.0f) * 0.5f;
                    ImGui::TextColored(dialogMuted, "Название");
                    ImGui::SameLine(left + fieldWidth + 8.0f);
                    ImGui::TextColored(dialogMuted, "Исполнитель");
                    ImGui::BeginDisabled(busy);
                    ImGui::SetNextItemWidth(fieldWidth);
                    ImGui::InputText("##EditorTitle", g_editorTitle, sizeof(g_editorTitle));
                    ImGui::SameLine(0, 8.0f);
                    ImGui::SetNextItemWidth(fieldWidth);
                    ImGui::InputText("##EditorArtist", g_editorArtist, sizeof(g_editorArtist));
                    ImGui::SameLine(0, 8.0f);
                    const bool valid = std::string_view(g_editorTitle).find_first_not_of(" \t") != std::string_view::npos &&
                                       std::string_view(g_editorArtist).find_first_not_of(" \t") != std::string_view::npos;
                    const bool changed = editorTrack->title != g_editorTitle || editorTrack->artist != g_editorArtist;
                    ImGui::BeginDisabled(!valid || !changed);
                    if (dialogPrimary("Сохранить", ImVec2(saveWidth, 0))) {
                        saveEditorTrackNames(g_trackEditorIndex, audio);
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
                if (ImGui::Button("Выбрать изображение…", ImVec2(coverSide, buttonHeight))) fileDialog = FileDialog::EditorCover;
                ImGui::SetCursorPos(ImVec2(left, secondActionY));
                ImGui::BeginDisabled(busy || g_editorCoverTex == 0);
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
                const bool canFetch = !busy && g_editorUrl[0] != '\0';
                ImGui::BeginDisabled(!canFetch);
                if ((ImGui::Button("Загрузить", ImVec2(fetchWidth, 0)) || entered) && canFetch) {
                    startEditorUrlFetch(std::string(g_editorUrl), g_trackEditorIndex);
                    lastActiveTime = now;
                }
                ImGui::EndDisabled();

                ImGui::SetCursorPos(ImVec2(lyricsX, multilineY));
                ImFont* lyricsFont = g_fontMainMed ? g_fontMainMed : g_fontMain;
                if (lyricsFont) ImGui::PushFont(lyricsFont);
                ImGui::InputTextMultiline("##EditorLyricsText", g_editorLyrics, sizeof(g_editorLyrics),
                                          ImVec2(lyricsWidth, coverBottomY - multilineY),
                                          ImGuiInputTextFlags_AllowTabInput);
                const ImVec2 textMin = ImGui::GetItemRectMin();
                if (g_editorLyrics[0] == '\0' && !ImGui::IsItemActive()) {
                    dl->AddText(ImVec2(textMin.x + 10.0f, textMin.y + 8.0f), ImColor(dialogMuted),
                                "Вставьте текст песни или LRC");
                }
                if (lyricsFont) ImGui::PopFont();

                ImGui::SetCursorPos(ImVec2(lyricsX, firstActionY));
                const bool hasText = std::string_view(g_editorLyrics).find_first_not_of(" \t\r\n") != std::string_view::npos;
                ImGui::BeginDisabled(busy || !hasText);
                if (dialogPrimary("Вшить текст", ImVec2(138, buttonHeight))) {
                    startEditorLyricsEmbed(g_trackEditorIndex, audio);
                    lastActiveTime = now;
                }
                ImGui::EndDisabled();
                ImGui::SameLine(right - 94.0f);
                ImGui::BeginDisabled(!hasText);
                if (ImGui::Button("Очистить", ImVec2(94, buttonHeight))) {
                    g_editorLyrics[0] = '\0';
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

                if (g_editorClosing && g_editorAnim <= 0.01f) {
                    editorFinishedClosing = true;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
            ImGui::PopStyleColor(12);
            ImGui::PopStyleVar(4);
        }

        syncSmtcPlaybackState(audio);

        FrameRate frameRate = FrameRate::Paused;
        const bool caseBobbing = !g_showTrackEditor && renderer.hasVisiblePlayingCase();
        if (isActivelyAnimating || now - lastActiveTime < 0.75 || fileDialog != FileDialog::None) {
            frameRate = FrameRate::Active;
        } else if (caseBobbing || g_lyricsInspectMode || g_showSettingsWindow || g_showTrackEditor ||
                   g_showYmAuthModal || io.WantTextInput || now < g_noticeUntil) {
            frameRate = FrameRate::Panel;
        } else if (audio.isPlaying() || !g_pendingPlayback.path.empty() || visibleTexturesPending ||
                   yandexSearchPending || g_yandexThumbnails.hasPendingWork()) {
            frameRate = FrameRate::Standard;
        }
        renderDebugOverlay(frameRate, currentThemeAccent, w, h);
        drawSettingsScreen();
        if (settingsOverScene)
            drawWindowControls(true);

        // Красивое размытие фона под редактором вместо стандартного затемнения.
        // Сначала выясняем, получится ли подготовить blur-текстуры, чтобы не
        // оставить фон без затемнения и без размытия.
        const bool editorGlassActive = g_showTrackEditor && !g_editorForegroundDrawLists.empty() &&
                                       g_screenBlur.ensure(w, h);
        ImGui::Render();

        const auto renderInterface = [&](ImDrawData* data) {
            RenderProfiler::Scope timing(renderProfiler, RenderStage::Interface);
            if (renderProfiler) {
                for (const ImDrawList* list : data->CmdLists) {
                    for (const ImDrawCmd& cmd : list->CmdBuffer) {
                        if (cmd.UserCallback || cmd.ClipRect.z <= cmd.ClipRect.x ||
                            cmd.ClipRect.w <= cmd.ClipRect.y) continue;
                        renderProfiler->draw(cmd.ElemCount / 3);
                        renderProfiler->bind();
                    }
                }
            }
            ImGui_ImplOpenGL3_RenderDrawData(data);
        };

        ImDrawData* mainDrawData = ImGui::GetDrawData();
        int foregroundStart = mainDrawData->CmdListsCount;
        if (!g_editorForegroundDrawLists.empty()) {
            for (int i = 0; i < mainDrawData->CmdListsCount; ++i) {
                if (std::find(g_editorForegroundDrawLists.begin(), g_editorForegroundDrawLists.end(),
                              mainDrawData->CmdLists[i]) != g_editorForegroundDrawLists.end()) {
                    foregroundStart = (std::min)(foregroundStart, i);
                }
            }
        }

        if (foregroundStart < mainDrawData->CmdListsCount &&
            (editorGlassActive || editorFinishedClosing)) {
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
                // Плавно проявляем/скрываем всё содержимое редактора через альфу вершин.
                if (editorEased < 0.999f) {
                    const int animAlpha = static_cast<int>(
                        std::clamp(editorEased, 0.0f, 1.0f) * 255.0f);
                    for (int i = foregroundStart; i < mainDrawData->CmdListsCount; ++i) {
                        ImDrawList* dl = mainDrawData->CmdLists[i];
                        for (ImDrawVert& v : dl->VtxBuffer) {
                            const ImU32 a = ((v.col >> IM_COL32_A_SHIFT) & 0xFF) * animAlpha / 255;
                            v.col = (v.col & ~(0xFFu << IM_COL32_A_SHIFT)) |
                                    (static_cast<ImU32>(a) << IM_COL32_A_SHIFT);
                        }
                    }
                }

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
                        g_screenBlur.capture();
                        if (renderProfiler) renderProfiler->blit(5);
                    }
                    g_screenBlur.reusable = stableBackdrop && !g_editorClosing;
                    g_screenBlur.activeTrack = g_activePlayingTrack;
                    g_screenBlur.playing = audio.isPlaying();
                    g_screenBlur.antialiasing = renderer.getAAMode();
                    g_screenBlur.reflections = renderer.isReflectionsEnabled();
                    g_screenBlur.coverRevision = g_coverTextures.revision();
                    g_screenBlur.badgeRevision = g_badgeRevision;
                }
                {
                    RenderProfiler::Scope timing(renderProfiler, RenderStage::Blur);
                    g_screenBlur.present();
                    if (renderProfiler) renderProfiler->blit();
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

        if (renderProfiler) {
            renderProfiler->endFrame();
            // Includes the R8 badge mip chain; excludes the swapchain and driver overhead.
            constexpr size_t badgeBytes = 458752;
            const size_t graphicsBytes = renderer.framebufferBytes() + g_screenBlur.bytes() +
                                         g_coverTextures.textureBytesInUse() + g_texOrder.size() * badgeBytes;
            g_graphicsCacheMiB = static_cast<float>(graphicsBytes) / (1024.0f * 1024.0f);
        }
        if (gpuQueryActive) {
            glEndQuery(GL_TIME_ELAPSED);
            g_gpuQueryWriteIdx = (g_gpuQueryWriteIdx + 1) % kGpuQueryCount;
        }

        if (g_showDebugOverlay) {
            if (!wasMeasuring) {
                g_frameIntervals.reset();
                g_cpuTimings.reset();
                g_gpuTimings.reset();
                lastPresentedFrameStart = 0.0;
                g_lastTelemetrySampleTime = now;
                g_telemetryFrameCounter = 0;
                g_accumGpuTimeNs = 0;
                g_prevWallTime = 0;
            }
            if (frameRate != previousFrameRate || lastPresentedFrameStart == 0.0) {
                g_frameIntervals.reset();
            } else {
                g_frameIntervals.add(static_cast<float>(frameStart - lastPresentedFrameStart) * 1000.0f);
            }
            lastPresentedFrameStart = frameStart;
            previousFrameRate = frameRate;
            g_cpuTimings.add(static_cast<float>(glfwGetTime() - frameStart) * 1000.0f);
            ++g_telemetryFrameCounter;
        }
        wasMeasuring = g_showDebugOverlay;
        glfwSwapBuffers(window);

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
            double intervalNs = telemetryDt * 1.0e9;
            if (intervalNs > 0.0) {
                double gpuPct = (static_cast<double>(g_accumGpuTimeNs) / intervalNs) * 100.0;
                g_telemetryGpuPercent = static_cast<float>(std::clamp(gpuPct, 0.0, 100.0));
            }
            g_accumGpuTimeNs = 0;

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

        const double nextFrameTime = frameStart + 1.0 / static_cast<int>(frameRate);
        if (frameRate == FrameRate::Paused) {
            // Windows can wake GLFW for unrelated messages. Keep waiting until a redraw is needed.
            while (!g_windowNeedsRedraw && ImGui::GetCurrentContext()->InputEventsQueue.empty() &&
                   !glfwWindowShouldClose(window) && !IsIconic(hwnd) &&
                   !SmtcManager::instance().hasPendingAction()) {
                const double remaining = nextFrameTime - glfwGetTime();
                if (remaining < 0.001) break;
                glfwWaitEventsTimeout(remaining);
            }
            // Resume animation with a normal frame step after a long wait.
            lastTime = std::max(lastTime, glfwGetTime() - 1.0 / 60.0);
        } else {
            const double remaining = nextFrameTime - glfwGetTime();
            if (remaining >= 0.001) Sleep(static_cast<DWORD>(remaining * 1000.0));
        }
    }

    if (g_gpuQueriesInitialized && glDeleteQueries != nullptr) {
        glDeleteQueries(kGpuQueryCount, g_gpuQueries);
        g_gpuQueriesInitialized = false;
    }

    if (g_playlistSaveAt > 0.0) savePlaylistToDisk();
    g_playlistWriter.finish();
    saveSettingsToDisk(audio);

    if (g_editorWriteJob) {
        stopPlayback(audio);
        while (!audio.fileLoaderIdle()) Sleep(5);
        std::exchange(g_editorWriteJob, std::function<void()>{})();
    }

    if (g_editorFetchThread.joinable()) {
        g_editorFetchThread.join();
    }
    clearEditorCoverPreview();
    g_renderProfiler.shutdown();
    g_coverTextures.shutdown();
    g_yandexThumbnails.shutdown();

    for (auto& track : g_playlist) {
        MetadataParser::cleanup(track);
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    SmtcManager::instance().shutdown();
    g_lyricsFetcher.shutdown();
    YandexMusicManager::instance().shutdown();

    // Освобождаем GL-ресурсы рендера, пока контекст OpenGL ещё жив.
    g_screenBlur.destroy();
    renderer.shutdown();

    glfwTerminate();
    timeEndPeriod(1);
    CoUninitialize();
    return 0;
}

// Точка входа — main(). /ENTRY:mainCRTStartup задан в CMakeLists.txt,
// поэтому дублирующие WinMain/wWinMain не нужны.
