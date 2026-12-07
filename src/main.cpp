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
#include "SmtcManager.hpp"
#include "YandexMusicManager.hpp"
#include "Logger.hpp"

namespace fs = std::filesystem;

#ifndef JEWELFLOW_VERSION
#define JEWELFLOW_VERSION "1.1.0"
#endif

static bool g_focusSearchInput = false;
static bool g_showHotkeysDialog = false;
static bool g_showYmAuthModal = false;
static char g_ymTokenInput[4096] = {0};
static std::string g_ymLastSearchQuery;
static std::string g_ymSubmittedQuery;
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
static LibraryLoader g_libraryLoader;
static PlaylistWriter g_playlistWriter;
static double g_playlistSaveAt = 0.0;
static CoverTextureCache g_coverTextures;
// Очередь индексов треков с текстурой подписи.
static std::deque<int> g_texOrder;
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
    Yandex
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
    g_ymSubmittedQuery = g_searchQuery;
    YandexMusicManager::instance().searchAsync(g_ymSubmittedQuery);
}

// Состояние 3D-разворота бокса задней стороной (режим Lyrics / Караоке)
static bool g_lyricsInspectMode = false;
static bool g_inspectShowFront = false;
static float g_inspectProgress = 0.0f;
static float g_inspectFrontFlip = 0.0f;
static double g_lastScrollTime = 0.0;
static AAMode g_savedAAMode = AAMode::MSAA;
static bool g_savedReflections = true;
static bool g_savedParallax = false;
static bool g_lightTheme = false;
static bool g_boldInterfaceFont = false;
static int g_monitorRefreshRate = 60;

// ------------------ ДЕБАГ-МОНИТОР ПРОИЗВОДИТЕЛЬНОСТИ (F3) ------------------
static bool g_showDebugOverlay = false;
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
static ImFont* g_fontTitleBold = nullptr;
static ImFont* g_fontArtistMedium = nullptr;
static ImFont* g_fontLyricsRegular = nullptr;
static ImFont* g_fontKaraokeBold = nullptr;

// Респонсивные шрифты для Fullscreen 1080p (Medium) и Fullscreen 1440p / 4K (Large)
static ImFont* g_fontMainMed = nullptr;
static ImFont* g_fontTitleMed = nullptr;
static ImFont* g_fontArtistMed = nullptr;
static ImFont* g_fontLyricsMed = nullptr;
static ImFont* g_fontKaraokeMed = nullptr;

static ImFont* g_fontMainLarge = nullptr;
static ImFont* g_fontTitleLarge = nullptr;
static ImFont* g_fontArtistLarge = nullptr;
static ImFont* g_fontLyricsLarge = nullptr;
static ImFont* g_fontKaraokeLarge = nullptr;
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
    if (!g_searchDirty && (g_lastSearchSource == SearchSource::Yandex ||
                          track.searchKeyLower.find(g_localSearchKey) != std::wstring::npos)) {
        g_visibleIndices.push_back(index);
    }
    g_playlist.push_back(std::move(track));
    g_hoverWeights.push_back(0.0f);
    g_texTracked.push_back(0);
}

static void invalidateTrackBadge(int idx) {
    auto& tr = g_playlist[idx];
    if (tr.badgeTex) {
        glDeleteTextures(1, &tr.badgeTex);
        tr.badgeTex = 0;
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

static void openTrackEditor(int idx) {
    if (idx < 0 || idx >= static_cast<int>(g_playlist.size())) return;
    g_trackEditorIndex = idx;
    g_editorUrl[0] = '\0';

    const auto& tr = g_playlist[idx];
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

    LyricsResult result;
    const bool useFetched = (g_editorFetchedResult.status == LyricsStatus::FoundSynced) &&
                            !g_editorFetchedDisplay.empty() &&
                            text == g_editorFetchedDisplay;
    if (useFetched) {
        result = g_editorFetchedResult;
    } else {
        result = LyricsFetcher::parseRawLyrics(text, "MANUAL");
    }
    if (result.status != LyricsStatus::FoundSynced && result.status != LyricsStatus::FoundPlain) {
        setEditorStatusLocked("Не удалось распознать текст песни", false);
        return;
    }
    result.manual = true;

    auto& tr = g_playlist[trackIdx];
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
    if (!download.title.empty() && (track.title.empty() || track.title.starts_with("ym_"))) {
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
    if (g_searchSource == SearchSource::Yandex) {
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
    const auto track = std::lower_bound(activeList.begin(), activeList.end(), current);
    if (track == activeList.end() || *track != current) return activeList.front();
    return std::next(track) != activeList.end() ? *std::next(track) : (allowWrap ? activeList.front() : -1);
}

static int getPrevTrackIndex(const std::vector<int>& activeList) {
    if (activeList.empty()) return -1;
    const int current = playbackNavigationIndex();
    const auto track = std::lower_bound(activeList.begin(), activeList.end(), current);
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

enum class IconType { Play, Pause, Prev, Next, Shuffle, Repeat, Volume, Mute, Dice, Lyrics, Settings, Minimize, Maximize, Restore, CloseWin };

static void drawTriangle(ImDrawList* drawList, ImVec2 a, ImVec2 b, ImVec2 c, ImU32 color) {
    // ImGui's convex-fill AA fringe expects clockwise vertices in screen coordinates.
    if ((b.x - a.x) * (c.y - a.y) < (b.y - a.y) * (c.x - a.x)) std::swap(b, c);
    drawList->AddTriangleFilled(a, b, c, color);
}

static void showItemTooltip(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_PopupBg, g_lightTheme ? ImVec4(0.96f, 0.96f, 0.96f, 0.97f) : ImVec4(0.08f, 0.09f, 0.12f, 0.97f));
    ImGui::PushStyleColor(ImGuiCol_Text, g_lightTheme ? ImVec4(0.14f, 0.16f, 0.20f, 1) : ImVec4(0.95f, 0.96f, 0.98f, 1));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(9.0f, 6.0f));
    ImGui::SetTooltip("%s", text);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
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

static bool AnimatedToggle(const char* strId, bool* v, const ImVec4& accent, float alpha = 1.0f) {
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

    // Плавное перетекание цвета дорожки тумблера: тёмный графит -> яркий динамический акцент
    ImVec4 offBg(0.18f, 0.20f, 0.26f, 0.90f * alpha);
    ImVec4 onBg(accent.x, accent.y, accent.z, 0.90f * alpha);
    ImVec4 curBg(
        offBg.x + (onBg.x - offBg.x) * st.progress,
        offBg.y + (onBg.y - offBg.y) * st.progress,
        offBg.z + (onBg.z - offBg.z) * st.progress,
        offBg.w + (onBg.w - offBg.w) * st.progress
    );

    if (st.hover > 0.01f) {
        curBg.x = std::min(1.0f, curBg.x + 0.06f * st.hover);
        curBg.y = std::min(1.0f, curBg.y + 0.06f * st.hover);
        curBg.z = std::min(1.0f, curBg.z + 0.06f * st.hover);
    }

    // Мягкий неоновый ореол вокруг активного тумблера
    if (st.progress > 0.01f || st.hover > 0.01f) {
        float glowA = (st.progress * 0.30f + st.hover * 0.12f) * alpha;
        dl->AddRectFilled(
            ImVec2(bb.Min.x - 2.0f, bb.Min.y - 2.0f),
            ImVec2(bb.Max.x + 2.0f, bb.Max.y + 2.0f),
            ImColor(accent.x, accent.y, accent.z, glowA * 0.35f),
            r + 2.0f
        );
    }

    // Фоновая подложка дорожки
    dl->AddRectFilled(bb.Min, bb.Max, ImColor(curBg), r);

    // Тонкая окантовка дорожки
    ImVec4 borderCol(
        0.28f + (accent.x - 0.28f) * st.progress,
        0.32f + (accent.y - 0.32f) * st.progress,
        0.40f + (accent.z - 0.40f) * st.progress,
        (0.35f + 0.25f * st.hover) * alpha
    );
    dl->AddRect(bb.Min, bb.Max, ImColor(borderCol), r, 0, 1.0f);

    // Тонкий световой блик на верхней кромке дорожки для объёма
    dl->AddLine(
        ImVec2(bb.Min.x + r * 0.6f, bb.Min.y + 1.0f),
        ImVec2(bb.Max.x - r * 0.6f, bb.Min.y + 1.0f),
        ImColor(1.0f, 1.0f, 1.0f, (0.18f + 0.10f * st.progress) * alpha),
        1.0f
    );

    // Круглый бегунок (Knob)
    float knobRadius = r - 2.8f;
    float startX = bb.Min.x + r;
    float endX = bb.Max.x - r;
    float knobX = startX + (endX - startX) * st.progress;
    float knobY = bb.Min.y + r;

    // При зажатии бегунок слегка удлиняется (тактильный физический отклик)
    float stretch = st.press * 2.8f;
    float kLeft = knobX - knobRadius - (st.progress < 0.5f ? 0.0f : stretch);
    float kRight = knobX + knobRadius + (st.progress >= 0.5f ? 0.0f : stretch);
    ImVec2 kMin(kLeft, knobY - knobRadius);
    ImVec2 kMax(kRight, knobY + knobRadius);

    // Мягкая тень под бегунком
    dl->AddRectFilled(
        ImVec2(kMin.x, kMin.y + 1.2f),
        ImVec2(kMax.x, kMax.y + 1.6f),
        ImColor(0.0f, 0.0f, 0.0f, 0.38f * alpha),
        knobRadius
    );

    // Белоснежный круглый бегунок
    dl->AddRectFilled(kMin, kMax, ImColor(0.98f, 0.99f, 1.0f, 0.98f * alpha), knobRadius);
    dl->AddRect(kMin, kMax, ImColor(1.0f, 1.0f, 1.0f, 0.85f * alpha), knobRadius, 0, 1.0f);

    // Мягкий объёмный блик на верхней части бегунка
    dl->AddLine(
        ImVec2(kMin.x + 3.0f, kMin.y + 1.0f),
        ImVec2(kMax.x - 3.0f, kMin.y + 1.0f),
        ImColor(1.0f, 1.0f, 1.0f, 0.65f * alpha),
        1.0f
    );

    return pressed;
}

static bool IconButton(const char* idStr, IconType icon, ImVec2 size, bool activeState, const ImVec4& accent, float alpha, bool primary = false, float extraVal = 0.0f, float lightSurface = 0.0f) {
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

    bool isCloseBtn = (icon == IconType::CloseWin);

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
    } else if (icon == IconType::CloseWin) {
        iconAngle = st.hover * 0.785398f; // Аккуратный поворот на 45 градусов
    }

    // Мягкий аккуратный ореол за кнопкой
    if (st.hover > 0.01f || activeState) {
        float glowR = (size.y * 0.5f) * (1.0f + st.hover * 0.20f);
        ImVec4 gCol = activeState
            ? ImVec4(accent.x, accent.y, accent.z, 0.22f * alpha)
            : (isCloseBtn ? ImVec4(0.92f, 0.20f, 0.25f, 0.20f * st.hover * alpha)
                          : ImVec4(accent.x, accent.y, accent.z, 0.14f * st.hover * alpha));
        dl->AddCircleFilled(c, glowR, ImColor(gCol), 24);
    }

    // Фоновая подложка кнопки с анимированным масштабированием
    ImVec2 curMin(c.x - size.x * 0.5f * scale, c.y - size.y * 0.5f * scale);
    ImVec2 curMax(c.x + size.x * 0.5f * scale, c.y + size.y * 0.5f * scale);

    if (primary) {
        const ImVec4 idle = ImLerp(ImVec4(0.95f, 0.96f, 0.98f, 0.95f * alpha),
                                   ImVec4(0.77f, 0.77f, 0.77f, alpha), lightSurface);
        const ImVec4 hover = ImLerp(ImVec4(1, 1, 1, alpha), ImVec4(0.84f, 0.84f, 0.84f, alpha), lightSurface);
        const ImVec4 press = ImLerp(ImVec4(0.88f, 0.90f, 0.95f, alpha), ImVec4(0.69f, 0.69f, 0.69f, alpha), lightSurface);
        const ImVec4 bg = ImLerp(ImLerp(idle, hover, st.hover), press, st.press);
        dl->AddCircleFilled(c, size.y * 0.5f * scale, ImColor(bg), 32);
    } else {
        float bgAlpha = held ? 0.32f : (hovered ? 0.22f : (activeState ? 0.16f : 0.08f * st.hover));
        ImVec4 bg = isCloseBtn && (hovered || held)
            ? (held ? ImVec4(0.82f, 0.18f, 0.24f, 0.95f * alpha) : ImVec4(0.92f, 0.24f, 0.30f, 0.88f * alpha))
            : (activeState ? ImVec4(accent.x, accent.y, accent.z, bgAlpha * alpha * 1.55f)
                           : ImLerp(ImVec4(1.0f, 1.0f, 1.0f, bgAlpha * alpha),
                                    ImVec4(0.10f, 0.13f, 0.18f, bgAlpha * alpha), lightSurface));
        if (bgAlpha > 0.005f || isCloseBtn) {
            dl->AddRectFilled(curMin, curMax, ImColor(bg), size.y * 0.42f * scale);
        }
    }

    ImU32 fg = primary
        ? ImColor(ImVec4(0.07f, 0.08f, 0.11f, alpha))
        : (activeState ? ImColor(ImLerp(ImVec4(accent.x, accent.y, accent.z, alpha),
                                        ImVec4(accent.x * 0.68f, accent.y * 0.68f, accent.z * 0.68f, alpha), lightSurface))
                       : (isCloseBtn && (hovered || held)
                           ? ImColor(ImVec4(1.0f, 1.0f, 1.0f, alpha))
                           : ImColor(ImLerp(ImVec4(0.92f, 0.94f, 0.98f, (hovered ? 1.0f : 0.80f) * alpha),
                                            ImVec4(0.12f, 0.15f, 0.21f, alpha), lightSurface))));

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
            drawTransformedRectStroke(ImVec2(c.x - 6.5f, c.y - 4.5f), ImVec2(c.x + 6.5f, c.y + 4.5f), fg, 3.8f, 1.8f);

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
            float topY = c.y - 4.5f;
            drawTriangle(dl,
                xform(ImVec2(topX - 3.5f * arrowScale, topY - 3.0f * arrowScale)),
                xform(ImVec2(topX + 1.2f * arrowScale, topY)),
                xform(ImVec2(topX - 3.5f * arrowScale, topY + 3.0f * arrowScale)),
                fg
            );

            // Стрелка снизу, указывающая налево
            float botX = c.x - 4.0f - shift;
            float botY = c.y + 4.5f;
            drawTriangle(dl,
                xform(ImVec2(botX + 3.5f * arrowScale, botY - 3.0f * arrowScale)),
                xform(ImVec2(botX - 1.2f * arrowScale, botY)),
                xform(ImVec2(botX + 3.5f * arrowScale, botY + 3.0f * arrowScale)),
                fg
            );
            break;
        }
        case IconType::Volume: {
            float mAnim = st.muteAnim;
            float mPulse = (mAnim > 0.001f) ? std::sin((1.0f - mAnim) * 3.14159265f) : 0.0f;
            float recoil = -mPulse * 1.2f;

            // Корпус динамика (базовый прямоугольник + конус рупора)
            drawTransformedRect(ImVec2(c.x - 6.5f + recoil, c.y - 2.5f), ImVec2(c.x - 3.2f + recoil, c.y + 2.5f), fg, 0.8f);
            drawTriangle(dl,
                xform(ImVec2(c.x - 3.2f + recoil, c.y - 2.5f)),
                xform(ImVec2(c.x - 0.5f + recoil, c.y - 5.5f)),
                xform(ImVec2(c.x - 0.5f + recoil, c.y + 5.5f)),
                fg
            );
            drawTriangle(dl,
                xform(ImVec2(c.x - 3.2f + recoil, c.y - 2.5f)),
                xform(ImVec2(c.x - 0.5f + recoil, c.y + 5.5f)),
                xform(ImVec2(c.x - 3.2f + recoil, c.y + 2.5f)),
                fg
            );

            // Динамические звуковые волны (1, 2 или 3 дуги в зависимости от громкости)
            float volVal = extraVal;
            float rip = mPulse * 0.8f;

            // 1-я волна: при громкости > 0%
            if (volVal > 0.01f) {
                dl->AddBezierQuadratic(
                    xform(ImVec2(c.x + 1.8f + rip, c.y - 3.0f)),
                    xform(ImVec2(c.x + 3.6f + rip, c.y)),
                    xform(ImVec2(c.x + 1.8f + rip, c.y + 3.0f)),
                    fg, 1.5f * scale
                );
            }
            // 2-я волна: при громкости > 33%
            if (volVal > 0.33f) {
                dl->AddBezierQuadratic(
                    xform(ImVec2(c.x + 3.8f + rip * 1.3f, c.y - 4.8f)),
                    xform(ImVec2(c.x + 6.2f + rip * 1.3f, c.y)),
                    xform(ImVec2(c.x + 3.8f + rip * 1.3f, c.y + 4.8f)),
                    fg, 1.5f * scale
                );
            }
            // 3-я волна: при высокой громкости > 66%
            if (volVal > 0.66f) {
                dl->AddBezierQuadratic(
                    xform(ImVec2(c.x + 5.8f + rip * 1.6f, c.y - 6.5f)),
                    xform(ImVec2(c.x + 8.8f + rip * 1.6f, c.y)),
                    xform(ImVec2(c.x + 5.8f + rip * 1.6f, c.y + 6.5f)),
                    fg, 1.5f * scale
                );
            }
            break;
        }
        case IconType::Mute: {
            float mAnim = st.muteAnim;
            float mPulse = (mAnim > 0.001f) ? std::sin((1.0f - mAnim) * 3.14159265f) : 0.0f;
            float recoil = -mPulse * 1.2f;

            // Корпус динамика
            drawTransformedRect(ImVec2(c.x - 6.5f + recoil, c.y - 2.5f), ImVec2(c.x - 3.2f + recoil, c.y + 2.5f), fg, 0.8f);
            drawTriangle(dl,
                xform(ImVec2(c.x - 3.2f + recoil, c.y - 2.5f)),
                xform(ImVec2(c.x - 0.5f + recoil, c.y - 5.5f)),
                xform(ImVec2(c.x - 0.5f + recoil, c.y + 5.5f)),
                fg
            );
            drawTriangle(dl,
                xform(ImVec2(c.x - 3.2f + recoil, c.y - 2.5f)),
                xform(ImVec2(c.x - 0.5f + recoil, c.y + 5.5f)),
                xform(ImVec2(c.x - 3.2f + recoil, c.y + 2.5f)),
                fg
            );

            // Чёткий аккуратный крестик (mute 'x')
            float xSz = 2.4f * (1.0f + mPulse * 0.25f);
            float xMid = c.x + 4.2f;
            dl->AddLine(xform(ImVec2(xMid - xSz, c.y - xSz)), xform(ImVec2(xMid + xSz, c.y + xSz)), fg, 1.7f * scale);
            dl->AddLine(xform(ImVec2(xMid + xSz, c.y - xSz)), xform(ImVec2(xMid - xSz, c.y + xSz)), fg, 1.7f * scale);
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


static bool DrawYandexAuthButton(const char* idStr, ImVec2 size, bool isAuthenticated, const std::string& userName, float alpha) {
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

    float bgAlpha = held ? 0.32f : (hovered ? 0.22f : 0.12f);
    ImVec4 bgCol = ImVec4(1.0f, 1.0f, 1.0f, bgAlpha * alpha);
    ImVec4 borderCol = hovered ? ImVec4(1.0f, 1.0f, 1.0f, 0.32f * alpha)
                               : ImVec4(1.0f, 1.0f, 1.0f, 0.14f * alpha);

    float rounding = size.y * 0.44f;
    dl->AddRectFilled(bb.Min, bb.Max, ImColor(bgCol), rounding);
    dl->AddRect(bb.Min, bb.Max, ImColor(borderCol), rounding, 0, 1.0f);

    // Фирменный круг Яндекс (красный) по центру кнопки
    ImVec2 iconCenter(c.x, c.y);
    float iconRadius = 8.5f;
    ImVec4 ymRed = ImVec4(0.988f, 0.235f, 0.118f, 1.0f * alpha);
    dl->AddCircleFilled(iconCenter, iconRadius, ImColor(ymRed), 24);

    // Буква "Я" внутри круга
    if (g_fontMainBold) {
        const char* letter = "Я";
        ImVec2 textSz = g_fontMainBold->CalcTextSizeA(12.5f, FLT_MAX, -1.0f, letter);
        dl->AddText(g_fontMainBold, 12.5f,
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

static bool DrawSearchSourceToggle(SearchSource& source, const ImVec4& accent, float itemH, float lightSurface) {
    bool changed = false;
    const float halfW = 72.0f;
    const float totalW = halfW * 2.0f; // 144.0f
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImGui::PushID("##SearchSourceToggleWidget");
    bool clicked = ImGui::InvisibleButton("##ToggleBtn", ImVec2(totalW, itemH));
    bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();

    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }

    float mouseRelX = ImGui::GetIO().MousePos.x - p.x;
    bool hoverLeft = hovered && (mouseRelX < halfW);
    bool hoverRight = hovered && (mouseRelX >= halfW);

    if (clicked) {
        if (mouseRelX < halfW) {
            if (source != SearchSource::Local) {
                source = SearchSource::Local;
                changed = true;
            }
        } else {
            if (source != SearchSource::Yandex) {
                source = SearchSource::Yandex;
                changed = true;
            }
        }
    }

    static float s_toggleAnim = 0.0f;
    float targetAnim = (source == SearchSource::Yandex) ? 1.0f : 0.0f;
    s_toggleAnim = Animation::follow(s_toggleAnim, targetAnim, g_controlAnimation.toggleWeight);

    float rounding = itemH * 0.44f;
    ImVec2 pMax(p.x + totalW, p.y + itemH);

    // Фоновая подложка капсулы переключателя
    dl->AddRectFilled(p, pMax, ImColor(ImLerp(ImVec4(0.06f, 0.07f, 0.10f, 0.90f),
                                            ImVec4(0.98f, 0.985f, 0.99f, 0.76f), lightSurface)), rounding);
    dl->AddRect(p, pMax, ImColor(ImLerp(ImVec4(1, 1, 1, 0.12f),
                                      ImVec4(0.18f, 0.21f, 0.26f, 0.23f), lightSurface)), rounding, 0, 1.0f);

    // Скользящая акцентная плашка переключателя
    const float pad = 2.0f;
    const float pillW = halfW - pad * 2.0f;
    const float pillH = itemH - pad * 2.0f;
    float pillX = p.x + pad + s_toggleAnim * halfW;
    float pillY = p.y + pad;
    ImVec2 pillMin(pillX, pillY);
    ImVec2 pillMax(pillX + pillW, pillY + pillH);
    float pillRounding = pillH * 0.44f;

    ImU32 pillBgCol = ImColor(accent.x, accent.y, accent.z, 0.38f);
    ImU32 pillBorderCol = ImColor(accent.x, accent.y, accent.z, 0.65f);
    dl->AddRectFilled(pillMin, pillMax, pillBgCol, pillRounding);
    dl->AddRect(pillMin, pillMax, pillBorderCol, pillRounding, 0, 1.0f);

    // Мягкий блик на верхней кромке плашки для объёма
    dl->AddLine(ImVec2(pillMin.x + pillRounding * 0.6f, pillMin.y + 1.0f),
                ImVec2(pillMax.x - pillRounding * 0.6f, pillMin.y + 1.0f),
                ImColor(1.0f, 1.0f, 1.0f, 0.25f), 1.0f);

    // Рендер надписей строго математически по центрам обеих половинок
    ImFont* font = (g_boldInterfaceFont && g_fontMainBold) ? g_fontMainBold : (g_fontMain ? g_fontMain : ImGui::GetFont());
    const char* label1 = "Локально";
    const char* label2 = "Яндекс";
    ImVec2 sz1 = font->CalcTextSizeA(14.0f, FLT_MAX, -1.0f, label1);
    ImVec2 sz2 = font->CalcTextSizeA(14.0f, FLT_MAX, -1.0f, label2);

    ImVec2 c1(p.x + halfW * 0.5f, p.y + itemH * 0.5f);
    ImVec2 c2(p.x + halfW + halfW * 0.5f, p.y + itemH * 0.5f);

    ImVec2 tPos1(std::round(c1.x - sz1.x * 0.5f), std::round(c1.y - sz1.y * 0.5f - 0.5f));
    ImVec2 tPos2(std::round(c2.x - sz2.x * 0.5f), std::round(c2.y - sz2.y * 0.5f - 0.5f));

    float activeRatio1 = 1.0f - s_toggleAnim;
    float activeRatio2 = s_toggleAnim;

    const ImVec4 activeCol = ImLerp(ImVec4(1, 1, 1, 1), ImVec4(0.10f, 0.12f, 0.17f, 1), lightSurface);
    const ImVec4 inactiveInk(0.27f, 0.30f, 0.36f, 1);
    ImVec4 mutedCol(0.60f, 0.65f, 0.75f, 0.85f);
    if (hoverLeft && source != SearchSource::Local) mutedCol = ImVec4(0.80f, 0.85f, 0.95f, 0.95f);
    const ImVec4 col1 = ImLerp(ImLerp(mutedCol, inactiveInk, lightSurface), activeCol, activeRatio1);

    ImVec4 mutedCol2(0.60f, 0.65f, 0.75f, 0.85f);
    if (hoverRight && source != SearchSource::Yandex) mutedCol2 = ImVec4(0.80f, 0.85f, 0.95f, 0.95f);
    const ImVec4 col2 = ImLerp(ImLerp(mutedCol2, inactiveInk, lightSurface), activeCol, activeRatio2);

    dl->AddText(font, 14.0f, tPos1, ImColor(col1), label1);
    dl->AddText(font, 14.0f, tPos2, ImColor(col2), label2);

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

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.055f, 0.065f, 0.095f, 0.94f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(accentColor.r, accentColor.g, accentColor.b, 0.35f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.96f, 0.99f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f);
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
    GLuint captureFBO = 0;
    GLuint captureTex = 0;
    GLuint smallFBO[3] = {0, 0, 0};
    GLuint smallTex[3] = {0, 0, 0};
    int w = 0;
    int h = 0;
    int sw[3] = {0, 0, 0};
    int sh[3] = {0, 0, 0};
    bool reusable = false;
    int activeTrack = -1;
    bool playing = false;

    void destroy() {
        if (captureFBO) glDeleteFramebuffers(1, &captureFBO);
        if (captureTex) glDeleteTextures(1, &captureTex);
        for (int i = 0; i < 3; ++i) {
            if (smallFBO[i]) glDeleteFramebuffers(1, &smallFBO[i]);
            if (smallTex[i]) glDeleteTextures(1, &smallTex[i]);
        }
        captureFBO = 0;
        captureTex = 0;
        for (int i = 0; i < 3; ++i) {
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
        if (w == width && h == height && captureFBO != 0) return true;
        destroy();
        w = width;
        h = height;
        if (!makeTarget(&captureTex, &captureFBO, w, h)) {
            destroy();
            return false;
        }
        const int divisors[3] = {4, 8, 16};
        for (int i = 0; i < 3; ++i) {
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
        // Захватываем уже готовый фон: 3D-сцену + весь UI без редактора.
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, captureFBO);
        glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);

        // Вниз: full -> 1/4 -> 1/8 -> 1/16.
        blit(captureFBO, w, h, smallFBO[0], sw[0], sh[0]);
        blit(smallFBO[0], sw[0], sh[0], smallFBO[1], sw[1], sh[1]);
        blit(smallFBO[1], sw[1], sh[1], smallFBO[2], sw[2], sh[2]);

        // Вверх: 1/16 -> 1/8 -> 1/4. Последний уровень можно использовать повторно.
        blit(smallFBO[2], sw[2], sh[2], smallFBO[1], sw[1], sh[1]);
        blit(smallFBO[1], sw[1], sh[1], smallFBO[0], sw[0], sh[0]);
    }

    void present() {
        disableBlitClipping();
        blit(smallFBO[0], sw[0], sh[0], 0, w, h);

        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
};

static ScreenBlur g_screenBlur;

// Пункт меню с аккуратным скруглённым ховером.
// ImGui::Selectable рисует прямоугольную подсветку, поэтому её мы гасим
// и рисуем свою — мягкую, с закруглением и акцентной рамкой.
static bool RoundedMenuItem(const char* label, const glm::vec3& accent) {
    const ImVec2 itemPos = ImGui::GetCursorScreenPos();
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    const bool pressed = ImGui::Selectable(label, false, ImGuiSelectableFlags_None);
    ImGui::PopStyleColor(4);

    const ImVec2 itemMin = ImGui::GetItemRectMin();
    const ImVec2 itemMax = ImGui::GetItemRectMax();
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rounding = 7.0f;
    if (hovered || active) {
        dl->AddRectFilled(itemMin, itemMax,
                          ImColor(accent.r, accent.g, accent.b, active ? 0.38f : 0.20f), rounding);
        dl->AddRect(itemMin, itemMax,
                    ImColor(accent.r, accent.g, accent.b, active ? 0.52f : 0.26f),
                    rounding, 0, 1.0f);
    }

    const ImVec2 textSize = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(itemPos.x, itemPos.y + (itemMax.y - itemMin.y - textSize.y) * 0.5f),
                ImGui::GetColorU32(ImGuiCol_Text), label);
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

        // Базовые шрифты (оконный режим ~800p)
        g_fontMain = io.Fonts->AddFontFromFileTTF(fontPath, 16.0f, nullptr, glyphRanges.Data);
        g_fontMainBold = io.Fonts->AddFontFromFileTTF(bPath, 16.0f, nullptr, glyphRanges.Data);
        g_fontTitleBold = io.Fonts->AddFontFromFileTTF(bPath, 23.0f, nullptr, glyphRanges.Data);
        g_fontArtistMedium = io.Fonts->AddFontFromFileTTF(sbPath, 17.0f, nullptr, glyphRanges.Data);
        g_fontLyricsRegular = io.Fonts->AddFontFromFileTTF(fontPath, 24.0f, nullptr, glyphRanges.Data);
        g_fontKaraokeBold = io.Fonts->AddFontFromFileTTF(bPath, 30.0f, nullptr, glyphRanges.Data);

        // Средние шрифты (1080p Fullscreen)
        g_fontMainMed = io.Fonts->AddFontFromFileTTF(fontPath, 19.0f, nullptr, glyphRanges.Data);
        g_fontTitleMed = io.Fonts->AddFontFromFileTTF(bPath, 28.0f, nullptr, glyphRanges.Data);
        g_fontArtistMed = io.Fonts->AddFontFromFileTTF(sbPath, 20.0f, nullptr, glyphRanges.Data);
        g_fontLyricsMed = io.Fonts->AddFontFromFileTTF(fontPath, 29.0f, nullptr, glyphRanges.Data);
        g_fontKaraokeMed = io.Fonts->AddFontFromFileTTF(bPath, 37.0f, nullptr, glyphRanges.Data);

        // Крупные шрифты (1440p / 2560x1440 и 4K Fullscreen)
        g_fontMainLarge = io.Fonts->AddFontFromFileTTF(fontPath, 22.0f, nullptr, glyphRanges.Data);
        g_fontTitleLarge = io.Fonts->AddFontFromFileTTF(bPath, 34.0f, nullptr, glyphRanges.Data);
        g_fontArtistLarge = io.Fonts->AddFontFromFileTTF(sbPath, 24.0f, nullptr, glyphRanges.Data);
        g_fontLyricsLarge = io.Fonts->AddFontFromFileTTF(fontPath, 35.0f, nullptr, glyphRanges.Data);
        g_fontKaraokeLarge = io.Fonts->AddFontFromFileTTF(bPath, 45.0f, nullptr, glyphRanges.Data);
    } else {
        g_fontMain = io.Fonts->AddFontDefault();
        g_fontMainBold = g_fontMain;
        g_fontTitleBold = g_fontMain;
        g_fontArtistMedium = g_fontMain;
        g_fontLyricsRegular = g_fontMain;
        g_fontKaraokeBold = g_fontMain;

        g_fontMainMed = g_fontMain;
        g_fontTitleMed = g_fontMain;
        g_fontArtistMed = g_fontMain;
        g_fontLyricsMed = g_fontMain;
        g_fontKaraokeMed = g_fontMain;

        g_fontMainLarge = g_fontMain;
        g_fontTitleLarge = g_fontMain;
        g_fontArtistLarge = g_fontMain;
        g_fontLyricsLarge = g_fontMain;
        g_fontKaraokeLarge = g_fontMain;
    }

    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 22.0f;
    style.FrameRounding = 12.0f;
    style.GrabRounding = 8.0f;
    style.PopupRounding = 16.0f;
    style.PopupBorderSize = 1.0f;
    style.WindowBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;
    style.ItemSpacing = ImVec2(8, 6);
    style.WindowPadding = ImVec2(0, 0);

    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 330");
    if (ImGui_ImplOpenGL3_CreateDeviceObjects()) {
        // The GL texture keeps the bitmap. Keep font sources for a possible rebuild.
        io.Fonts->ClearTexData();
    }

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
                showNotice("Не удалось скачать «" + download.title + "»: " + download.error);
                continue;
            }
            const auto known = g_trackPaths.find(path);
            if (known != g_trackPaths.end() && known->second >= 0) {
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
        const float settingsDuration = g_showSettingsWindow ? 0.20f : 0.16f;
        g_settingsAnimProgress = Animation::advance(g_settingsAnimProgress, targetSettings, dt / settingsDuration);

        // Мгновенная обработка команд SMTC и панели задач в активном режиме
        processMediaActions(audio, now, lastActiveTime);

        // Приём завершённых онлайн-скачиваний из Яндекс Музыки
        processDownloads();

        // Асинхронный поиск в Яндекс Музыке с дебаунсом 280 мс
        if (g_searchSource == SearchSource::Yandex) {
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
        renderer.updateParallax(normMouseX, normMouseY, dt, parallaxActive);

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
        if (!io.WantCaptureMouse && !g_visibleIndices.empty() && !g_roulette.active && g_inspectProgress < 0.1f) {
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
        if (!g_visibleIndices.empty()) {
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

        int rouletteHi = g_roulette.active ? g_roulette.currentTrack : -1;
        const bool visibleTexturesPending = ensureVisibleTextures(w, h, g_activePlayingTrack, g_selectedTrack, rouletteHi);

        const auto renderShelf = [&] {
            renderer.renderShelf(g_playlist, g_coverTextures, g_visibleIndices, g_hoverWeights, g_shelfScroll,
                                 g_selectedTrack, g_activePlayingTrack, rouletteHi,
                                 discFlightProgress, g_inspectProgress, g_inspectFrontFlip,
                                 static_cast<float>(now), targetAccent);
        };
        // A modal editor keeps the settled backdrop while its controls are rendered live.
        const bool stableBackdrop = g_showTrackEditor && !g_editorClosing && g_editorAnim >= 1.0f && !themeMoving &&
                                    !libraryChanged && !visibleTracksChanged && !visibleTexturesPending &&
                                    !renderer.isAccentTransitioning() && !isScrolling;
        const bool reuseBackdrop = stableBackdrop && g_screenBlur.reusable &&
                                   g_screenBlur.w == w && g_screenBlur.h == h &&
                                   g_screenBlur.activeTrack == g_activePlayingTrack &&
                                   g_screenBlur.playing == audio.isPlaying();
        if (!reuseBackdrop) renderShelf();

        io.FontDefault = (g_boldInterfaceFont && g_fontMainBold) ? g_fontMainBold : g_fontMain;
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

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

        if (!io.WantTextInput) {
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
                if (g_showSettingsWindow) {
                    g_showSettingsWindow = false;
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
                ImFont* fontLyrics = (scaleTier == 2 && g_fontLyricsLarge) ? g_fontLyricsLarge :
                                     (scaleTier == 1 && g_fontLyricsMed) ? g_fontLyricsMed : g_fontLyricsRegular;
                ImFont* fontKaraoke = (scaleTier == 2 && g_fontKaraokeLarge) ? g_fontKaraokeLarge :
                                      (scaleTier == 1 && g_fontKaraokeMed) ? g_fontKaraokeMed : g_fontKaraokeBold;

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

                // Кнопка закрытия [X] в правом верхнем углу прямо на карте
                float btnSz = (scaleTier == 2) ? 30.0f : ((scaleTier == 1) ? 26.0f : 24.0f);
                float closeBtnX = boxW - btnSz - (scaleTier == 2 ? 16.0f : 12.0f);
                float btnY = (scaleTier == 2) ? 12.0f : ((scaleTier == 1) ? 11.0f : 10.0f);
                ImVec4 buttonText = ImGui::GetStyleColorVec4(ImGuiCol_Text);
                buttonText.w *= backAlpha;
                ImGui::PushStyleColor(ImGuiCol_Text, buttonText);
                ImGui::SetCursorPos(ImVec2(closeBtnX, btnY));
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1.0f, 1.0f, 1.0f, 0.08f * backAlpha));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.88f, 0.22f, 0.28f, 0.85f * backAlpha));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.75f, 0.15f, 0.20f, 0.95f * backAlpha));
                if (ImGui::Button("X##CloseInspectBox", ImVec2(btnSz, btnSz))) {
                    g_lyricsInspectMode = false;
                }
                ImGui::PopStyleColor(3);

                // Кнопка повторного поиска текста [R]
                float retryBtnX = closeBtnX - btnSz - 6.0f;
                ImGui::SetCursorPos(ImVec2(retryBtnX, btnY));
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1.0f, 1.0f, 1.0f, 0.07f * backAlpha));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.70f * backAlpha));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.90f * backAlpha));
                if (ImGui::Button("R##RetryLyrics", ImVec2(btnSz, btnSz))) {
                    int durSec = static_cast<int>(std::round(audio.getDuration()));
                    g_lyricsFetcher.forceRefresh(curTrack.widePath, curTrack.title, curTrack.artist, durSec, curTrack.hasEmbeddedLyrics);
                }
                ImGui::PopStyleColor(4);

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
                const bool lyricsReady = lyr.status == LyricsStatus::FoundPlain || lyr.status == LyricsStatus::FoundSynced;
                if (lyricsScrollPath != curTrack.widePath || (lyricsReady && lyricsScrollStatus != lyr.status)) {
                    lyricsScrollPath = curTrack.widePath;
                    lyricsScrollStatus = lyr.status;
                    ImGui::SetNextWindowScroll(ImVec2(0, 0));
                }
                ImGui::BeginChild("##LyricsScrollRegion", ImVec2(boxW - platePadX * 2.0f, contentH), false, ImGuiWindowFlags_NoScrollbar);
                float regionW = ImGui::GetWindowWidth() - 16.0f;
                static LyricsLayout lyricsLayout;
                const bool syncedLyrics = lyr.status == LyricsStatus::FoundSynced;
                float wrapWidth = regionW - (syncedLyrics ? 24.0f : 20.0f);
                // Reuse layout across nearby widths while the back of the box is moving.
                if (g_inspectProgress != targetInspect || g_inspectFrontFlip != targetFrontFlip) {
                    wrapWidth = std::floor(wrapWidth / 24.0f) * 24.0f;
                }
                ImFont* regular = fontLyrics ? fontLyrics : ImGui::GetFont();
                ImFont* activeFont = fontKaraoke ? fontKaraoke : ImGui::GetFont();
                ImFont* headingFont = fontTitle ? fontTitle : ImGui::GetFont();
                const float fontScale = ImGui::GetFontSize() / ImGui::GetFont()->FontSize;
                if (!lyr.lines.empty()) {
                    lyricsLayout.update(lyricsSnapshot, std::max(1.0f, std::floor(wrapWidth)), scaleTier,
                                        regular, activeFont, headingFont, fontScale);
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
                    float curSec = audio.getPlaybackPosition();
                    const auto nextLine = std::upper_bound(lyr.lines.begin(), lyr.lines.end(), curSec + 0.12f,
                        [](float time, const LyricLine& line) { return time < line.timeSec; });
                    const int activeIdx = static_cast<int>(nextLine - lyr.lines.begin()) - 1;

                    ImGui::Dummy(ImVec2(1.0f, contentH * 0.35f));
                    const float originY = ImGui::GetCursorPosY();
                    const ImVec2 origin = ImGui::GetCursorScreenPos();
                    ImDrawList* cdl = ImGui::GetWindowDrawList();
                    const auto [first, end] = lyricsLayout.visibleRows(cdl->GetClipRectMin().y - origin.y - 4.0f,
                                                                     cdl->GetClipRectMax().y - origin.y + 4.0f, activeIdx);

                    for (int i = first; i < end; ++i) {
                        bool isCurrent = (i == activeIdx);
                        int dist = (activeIdx >= 0) ? std::abs(i - activeIdx) : i;
                        ImFont* curFont = isCurrent ? activeFont : regular;
                        const std::string& txt = lyr.lines[i].text;
                        const auto& row = lyricsLayout.row(i);
                        const ImVec2 wrapSz = isCurrent ? row.activeText : row.text;
                        const float rowH = isCurrent ? row.activeHeight : row.height;
                        ImGui::SetCursorPosY(originY + lyricsLayout.offset(i, activeIdx));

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

                        if (isCurrent) {
                            float nextTime = (i + 1 < static_cast<int>(lyr.lines.size()))
                                ? lyr.lines[i + 1].timeSec
                                : (lyr.lines[i].timeSec + 5.0f);
                            float segDur = std::max(0.4f, nextTime - lyr.lines[i].timeSec);
                            float segProg = std::clamp((curSec - lyr.lines[i].timeSec) / segDur, 0.0f, 1.0f);

                            // Эфирный горизонтальный градиентный ореол за поющей строкой
                            float bloomH = rowH + 6.0f;
                            float bloomY = rowScreenPos.y - 3.0f;
                            float midX = rowScreenPos.x + regionW * 0.5f;
                            float glowHalfW = std::min(regionW * 0.46f, wrapSz.x * 0.60f + 36.0f);

                            cdl->AddRectFilledMultiColor(
                                ImVec2(midX - glowHalfW, bloomY),
                                ImVec2(midX, bloomY + bloomH),
                                ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.0f),
                                ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.22f * backAlpha),
                                ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.22f * backAlpha),
                                ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.0f)
                            );
                            cdl->AddRectFilledMultiColor(
                                ImVec2(midX, bloomY),
                                ImVec2(midX + glowHalfW, bloomY + bloomH),
                                ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.22f * backAlpha),
                                ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.0f),
                                ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.0f),
                                ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.22f * backAlpha)
                            );

                            // Изящная лазерная полоска прогресса строки непосредственно под напечатанным текстом
                            float barW = std::min(wrapSz.x + 12.0f, regionW - 24.0f);
                            float barX = rowScreenPos.x + (regionW - barW) * 0.5f;
                            float barThickness = (scaleTier == 2) ? 3.0f : 2.0f;
                            float dotRadius = (scaleTier == 2) ? 3.5f : 2.5f;
                            float barY = rowScreenPos.y + rowH - barThickness;

                            cdl->AddRectFilled(
                                ImVec2(barX, barY),
                                ImVec2(barX + barW, barY + barThickness),
                                ImColor(1.0f, 1.0f, 1.0f, 0.12f * backAlpha),
                                1.0f
                            );
                            float progW = barW * segProg;
                            if (progW > 1.0f) {
                                cdl->AddRectFilled(
                                    ImVec2(barX, barY),
                                    ImVec2(barX + progW, barY + barThickness),
                                    ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.95f * backAlpha),
                                    1.0f
                                );
                                cdl->AddCircleFilled(
                                    ImVec2(barX + progW, barY + barThickness * 0.5f),
                                    dotRadius,
                                    ImColor(1.0f, 1.0f, 1.0f, 0.95f * backAlpha)
                                );
                            }
                        } else if (lineHovered) {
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

                        float textX = std::max(12.0f, (regionW - wrapSz.x) * 0.5f);
                        const float textY = rowScreenPos.y + (rowH - wrapSz.y) * 0.5f - (isCurrent ? 2.0f : 0.0f);
                        cdl->AddText(curFont, curFont->FontSize * fontScale, ImVec2(rowScreenPos.x + textX, textY),
                                     ImColor(textCol), txt.data(), txt.data() + txt.size(), lyricsLayout.textWidth());
                    }

                    ImGui::SetCursorPosY(originY + lyricsLayout.offset(static_cast<int>(lyr.lines.size()), activeIdx));
                    ImGui::Dummy(ImVec2(1.0f, contentH * 0.40f));

                    // Плавная автопрокрутка караоке к текущей строке (если пользователь не крутит колесо вручную)
                    if (activeIdx >= 0 && io.MouseWheel == 0.0f) {
                        const float activeLineCenterY = originY + lyricsLayout.offset(activeIdx, activeIdx) +
                                                        lyricsLayout.row(activeIdx).activeHeight * 0.5f;
                        const float targetScrollY = std::clamp(std::round(activeLineCenterY - contentH * 0.45f),
                                                               0.0f, ImGui::GetScrollMaxY());
                        const float curScrollY = ImGui::GetScrollY();
                        if (curScrollY != targetScrollY) {
                            float newScrollY = Animation::follow(curScrollY, targetScrollY,
                                                                 Animation::followWeight(8.0f, dt), 1.0f);
                            // ImGui округляет прокрутку до пикселя: короткий шаг иначе теряется.
                            if (std::abs(newScrollY - curScrollY) < 0.5f) {
                                newScrollY = Animation::advance(curScrollY, targetScrollY, 1.0f);
                            }
                            ImGui::SetScrollY(newScrollY);
                        }
                    }
                } else {
                    // --- ОБЫЧНЫЙ ТЕКСТ ПЕСНИ (GENIUS / LRCLIB PLAIN) ---
                    ImGui::Dummy(ImVec2(1.0f, 8.0f));
                    ImDrawList* cdl = ImGui::GetWindowDrawList();
                    const float originY = ImGui::GetCursorPosY();
                    const ImVec2 origin = ImGui::GetCursorScreenPos();
                    const auto [first, end] = lyricsLayout.visibleRows(cdl->GetClipRectMin().y - origin.y,
                                                                     cdl->GetClipRectMax().y - origin.y, -1);
                    for (int i = first; i < end; ++i) {
                        const std::string& txt = lyr.lines[i].text;
                        if (txt.empty()) continue;
                        const auto& row = lyricsLayout.row(i);
                        ImFont* font = row.heading ? headingFont : regular;
                        const float centerX = origin.x + regionW * 0.5f;
                        const float textX = centerX - row.text.x * 0.5f;
                        const float textY = origin.y + row.offset + (row.heading ? 10.0f : 0.0f);
                        const ImColor color = row.heading
                            ? ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, backAlpha)
                            : ImColor(0.94f, 0.96f, 1.0f, 0.95f * backAlpha);
                        cdl->AddText(font, font->FontSize * fontScale, ImVec2(textX, textY), color,
                                     txt.data(), txt.data() + txt.size(), lyricsLayout.textWidth());
                        if (row.heading) {
                            const float lineHalfWidth = std::min(row.text.x + 24.0f, regionW - 20.0f) * 0.5f;
                            const float lineY = textY + row.text.y + 5.0f;
                            cdl->AddLine(ImVec2(centerX - lineHalfWidth, lineY), ImVec2(centerX + lineHalfWidth, lineY),
                                         ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.50f * backAlpha),
                                         scaleTier == 2 ? 2.0f : 1.5f);
                        }
                    }
                    ImGui::SetCursorPosY(originY + lyricsLayout.offset(static_cast<int>(lyr.lines.size()), -1));
                    ImGui::Dummy(ImVec2(1.0f, 20.0f));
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
            }
        }

        // ------------------ 2. ВСПЛЫВАЮЩЕЕ ОКНО ПРЯМО ПОД БОКСОМ + КУРСОР РУЛЕТКИ ------------------
        int bestHoverSlot = -1;
        float bestHoverWeight = 0.04f;
        if (g_inspectProgress < 0.1f) {
            auto considerHover = [&](int index) {
                if (index < 0 || index >= static_cast<int>(g_hoverWeights.size()) ||
                    g_hoverWeights[index] <= bestHoverWeight) return;
                const auto slot = std::lower_bound(g_visibleIndices.begin(), g_visibleIndices.end(), index);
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
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImLerp(ImVec4(0.08f, 0.09f, 0.13f, 0.94f * alpha), ImVec4(0.97f, 0.97f, 0.97f, 0.94f * alpha), boxHintLight));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(ht.accentColor.r, ht.accentColor.g, ht.accentColor.b, 0.65f * alpha));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f);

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

        // Левая капсула: кнопка случайного включения песни (Рулетка), стилизованная точно так же, как кнопки управления окном
        const float leftCtrlW = 50.0f;
        ImGui::SetNextWindowPos(ImVec2(18.0f, topBarY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(leftCtrlW, topBarH), ImGuiCond_Always);
        const float rouletteLight = surfaceLight(18.0f + leftCtrlW * 0.5f, topBarY + topBarH * 0.5f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImLerp(ImVec4(0.09f, 0.10f, 0.14f, 0.88f), ImVec4(0.97f, 0.98f, 0.99f, 0.65f), rouletteLight));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.10f));
        ImGui::Begin("##RouletteControlsPill", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoScrollbar);
        {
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

        // Вторая левая капсула: кнопка Настроек (Шестерёнка), прямо под кнопкой рулетки
        const float setPillX = 18.0f + leftCtrlW + 4.0f;
        const float setPillY = topBarY;
        ImGui::SetNextWindowPos(ImVec2(setPillX, setPillY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(leftCtrlW, topBarH), ImGuiCond_Always);
        const float gearLight = surfaceLight(setPillX + leftCtrlW * 0.5f, setPillY + topBarH * 0.5f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImLerp(ImVec4(0.09f, 0.10f, 0.14f, 0.88f), ImVec4(0.97f, 0.98f, 0.99f, 0.65f), gearLight));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.10f));
        ImGui::Begin("##SettingsControlsPill", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoScrollbar);
        {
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


        // ------------------ ПЛАВНО ВСПЛЫВАЮЩЕЕ ОКНО НАСТРОЕК ------------------
        if (g_settingsAnimProgress > 0.005f) {
            const float setEase = Animation::smoothStep(g_settingsAnimProgress);
            float setWinW = 380.0f;
            float setWinH = 382.0f;
            float startX = 18.0f + leftCtrlW + 10.0f;
            float curWinX = startX - (1.0f - setEase) * 20.0f;
            float curWinY = topBarY + topBarH + 8.0f;

            ImGui::SetNextWindowPos(ImVec2(curWinX, curWinY), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(setWinW, setWinH), ImGuiCond_Always);

            glm::vec3 setAcc = renderer.getAccentAtScreenPos(glm::vec2(curWinX + setWinW * 0.5f, curWinY + setWinH * 0.5f));

            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 18.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f, 16.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f, 9.0f));

            const float settingsLight = surfaceLight(curWinX + setWinW * 0.5f, curWinY + setWinH * 0.5f);
            const ImVec4 settingsInk = ImLerp(ImVec4(0.85f, 0.88f, 0.95f, setEase), ImVec4(0.13f, 0.16f, 0.22f, setEase), settingsLight);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImLerp(ImVec4(0.08f, 0.09f, 0.13f, 0.96f * setEase),
                                  ImVec4(0.96f, 0.97f, 0.98f, 0.74f * setEase),
                                  settingsLight));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(setAcc.r, setAcc.g, setAcc.b, 0.40f * setEase));
            ImGui::PushStyleColor(ImGuiCol_Text, ImLerp(ImVec4(0.95f, 0.97f, 1.0f, setEase), settingsInk, settingsLight));

            ImGui::Begin("##PlayerSettingsFlyout", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);
            {
                ImDrawList* sdl = ImGui::GetWindowDrawList();
                ImVec2 swp = ImGui::GetWindowPos();
                float scrollY = ImGui::GetScrollY();

                // Шапка настроек
                ImGui::SetCursorPos(ImVec2(18.0f, 14.0f));
                ImGui::TextColored(ImLerp(ImVec4(setAcc.r, setAcc.g, setAcc.b, setEase), settingsInk, settingsLight), "НАСТРОЙКИ");

                // Кнопка закрытия [X]
                ImGui::SetCursorPos(ImVec2(setWinW - 32.0f, 10.0f));
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1.0f, 1.0f, 1.0f, 0.08f * setEase));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.88f, 0.22f, 0.28f, 0.85f * setEase));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.75f, 0.15f, 0.20f, 0.95f * setEase));
                if (ImGui::Button("X##CloseSettings", ImVec2(22.0f, 22.0f))) {
                    g_showSettingsWindow = false;
                    lastActiveTime = now;
                }
                ImGui::PopStyleColor(3);

                // Акцентная линия разделителя — синхронно перемещается при скролле настроек
                sdl->AddLine(
                    ImVec2(swp.x + 16.0f, swp.y + 40.0f - scrollY),
                    ImVec2(swp.x + setWinW - 16.0f, swp.y + 40.0f - scrollY),
                    ImColor(setAcc.r, setAcc.g, setAcc.b, 0.25f * setEase),
                    1.0f
                );

                ImGui::SetCursorPosY(48.0f);

                // 1. Сглаживание (Anti-aliasing)
                ImGui::TextColored(settingsInk, "Сглаживание сцены:");
                AAMode curAA = renderer.getAAMode();
                const float segW = (setWinW - 36.0f - 12.0f) / 3.0f;
                const float segH = 26.0f;

                auto renderSegBtn = [&](const char* label, const char* id, bool isSel, AAMode targetMode) {
                    ImVec4 btnBg = isSel
                        ? ImVec4(setAcc.r, setAcc.g, setAcc.b, 0.85f * setEase)
                        : ImLerp(ImVec4(1.0f, 1.0f, 1.0f, 0.07f * setEase), ImVec4(0.12f, 0.15f, 0.20f, 0.12f * setEase), settingsLight);
                    ImVec4 textCol = isSel
                        ? ImVec4(1.0f, 1.0f, 1.0f, setEase)
                        : ImLerp(ImVec4(0.78f, 0.82f, 0.90f, 0.85f * setEase), settingsInk, settingsLight);

                    ImGui::PushStyleColor(ImGuiCol_Button, btnBg);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, isSel ? btnBg : ImVec4(setAcc.r, setAcc.g, setAcc.b, 0.35f * setEase));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(setAcc.r, setAcc.g, setAcc.b, 0.95f * setEase));
                    ImGui::PushStyleColor(ImGuiCol_Text, textCol);
                    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);

                    if (ImGui::Button(id, ImVec2(segW, segH))) {
                        renderer.setAAMode(targetMode);
                        g_savedAAMode = targetMode;
                                saveSettingsToDisk(audio);
                        lastActiveTime = now;
                    }
                    ImGui::PopStyleVar();
                    ImGui::PopStyleColor(4);
                };

                renderSegBtn("2x MSAA", "2x MSAA##AA_MSAA", curAA == AAMode::MSAA, AAMode::MSAA);
                ImGui::SameLine(0, 6.0f);
                renderSegBtn("FXAA", "FXAA##AA_FXAA", curAA == AAMode::FXAA, AAMode::FXAA);
                ImGui::SameLine(0, 6.0f);
                renderSegBtn("Выкл", "Выкл##AA_OFF", curAA == AAMode::Off, AAMode::Off);

                ImGui::Spacing();

                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(settingsInk, "Светлая тема:");
                ImGui::SameLine(setWinW - 66.0f);
                if (AnimatedToggle("##LightThemeToggle", &g_lightTheme, ImVec4(setAcc.r, setAcc.g, setAcc.b, 1.0f), setEase)) {
                    g_screenBlur.reusable = false;
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }
                ImGui::Spacing();

                // 2. Отражения под боксами
                bool reflOn = renderer.isReflectionsEnabled();
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(settingsInk, "Отражения под боксами:");
                ImGui::SameLine(setWinW - 66.0f);
                if (AnimatedToggle("##ReflToggle", &reflOn, ImVec4(setAcc.r, setAcc.g, setAcc.b, 1.0f), setEase)) {
                    renderer.setReflectionsEnabled(reflOn);
                    g_savedReflections = reflOn;
                        saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }

                ImGui::Spacing();

                // 3. Жирный шрифт интерфейса
                bool boldOn = g_boldInterfaceFont;
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(settingsInk, "Жирный шрифт интерфейса:");
                ImGui::SameLine(setWinW - 66.0f);
                if (AnimatedToggle("##BoldToggle", &boldOn, ImVec4(setAcc.r, setAcc.g, setAcc.b, 1.0f), setEase)) {
                    g_boldInterfaceFont = boldOn;
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }

                ImGui::Spacing();

                // 4. Параллакс камеры
                bool parallaxOn = renderer.isParallaxEnabled();
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(settingsInk, "Параллакс камеры:");
                ImGui::SameLine(setWinW - 66.0f);
                if (AnimatedToggle("##ParallaxToggle", &parallaxOn, ImVec4(setAcc.r, setAcc.g, setAcc.b, 1.0f), setEase)) {
                    renderer.setParallaxEnabled(parallaxOn);
                    g_savedParallax = parallaxOn;
                        saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }

                ImGui::Spacing();

                // 5. Плавный переход между треками
                bool crossfadeOn = audio.isCrossfadeEnabled();
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(settingsInk, "Плавный переход между треками:");
                ImGui::SameLine(setWinW - 66.0f);
                if (AnimatedToggle("##CrossfadeToggle", &crossfadeOn, ImVec4(setAcc.r, setAcc.g, setAcc.b, 1.0f), setEase)) {
                    audio.setCrossfadeEnabled(crossfadeOn);
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }

                ImGui::Spacing();

                // 6. Улучшение звука (Студийный Crystalizer + 32-bit Soft Limiter)
                bool enhanceOn = audio.isAudioEnhanceEnabled();
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(settingsInk, "Улучшение звука:");
                ImGui::SameLine(setWinW - 66.0f);
                if (AnimatedToggle("##AudioEnhanceToggle", &enhanceOn, ImVec4(setAcc.r, setAcc.g, setAcc.b, 1.0f), setEase)) {
                    audio.setAudioEnhanceEnabled(enhanceOn);
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }
                if (ImGui::IsItemHovered()) {
                    showItemTooltip("Студийный Crystalizer (воздух и прозрачность) + 32-bit Soft Limiter (защита от клиппинга)");
                }
            }
            ImGui::End();
            ImGui::PopStyleColor(3);
            ImGui::PopStyleVar(3);

            // Клик снаружи закрывает окно
            if (ImGui::IsMouseClicked(0)) {
                ImVec2 m = io.MousePos;
                bool inSetWin = (m.x >= curWinX && m.x <= curWinX + setWinW && m.y >= curWinY && m.y <= curWinY + setWinH);
                bool inSetPill = (m.x >= setPillX && m.x <= setPillX + leftCtrlW && m.y >= setPillY && m.y <= setPillY + topBarH);
                if (!inSetWin && !inSetPill) {
                    g_showSettingsWindow = false;
                    lastActiveTime = now;
                }
            }
        }

        const float topBarW = 890.0f;
        ImGui::SetNextWindowPos(ImVec2((w - topBarW) * 0.5f, topBarY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(topBarW, topBarH), ImGuiCond_Always);

        glm::vec3 topBarAcc = renderer.getAccentAtScreenPos(glm::vec2(w * 0.5f, topBarY + topBarH * 0.5f));

        const float topLight = surfaceLight(w * 0.5f, topBarY + topBarH * 0.5f);
        const ImVec4 topInk(0.14f, 0.17f, 0.22f, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImLerp(ImVec4(0.09f, 0.10f, 0.14f, 0.90f),
                              ImVec4(0.82f + 0.14f * topBarAcc.r, 0.83f + 0.14f * topBarAcc.g, 0.85f + 0.14f * topBarAcc.b, 0.63f), topLight));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.12f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImLerp(ImVec4(0.95f, 0.96f, 0.99f, 1.0f), topInk, topLight));
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImLerp(ImVec4(0.52f, 0.56f, 0.65f, 1.0f), ImVec4(0.28f, 0.32f, 0.38f, 1.0f), topLight));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(topBarAcc.r, topBarAcc.g, topBarAcc.b, 0.85f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(topBarAcc.r, topBarAcc.g, topBarAcc.b, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(topBarAcc.r * 0.8f, topBarAcc.g * 0.8f, topBarAcc.b * 0.8f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImLerp(ImVec4(1.0f, 1.0f, 1.0f, 0.08f), ImVec4(0.12f, 0.15f, 0.20f, 0.08f), topLight));

        float fontH = ImGui::GetFontSize();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, (itemH - fontH) * 0.5f));

        ImGui::Begin("TopBarClean", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

        float curX = 10.0f;
        ImVec4 accCol(topBarAcc.r, topBarAcc.g, topBarAcc.b, 1.0f);

        ImGui::SetCursorPos(ImVec2(curX, itemY));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
        if (ImGui::Button("+ Файлы", ImVec2(74.0f, itemH))) {
            fileDialog = FileDialog::Tracks;
        }
        ImGui::PopStyleColor();
        curX += 74.0f + 6.0f;

        ImGui::SetCursorPos(ImVec2(curX, itemY));
        ImGui::PushStyleColor(ImGuiCol_Button, ImLerp(ImVec4(1.0f, 1.0f, 1.0f, 0.10f), ImVec4(0.12f, 0.15f, 0.20f, 0.10f), topLight));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImLerp(ImVec4(1.0f, 1.0f, 1.0f, 0.20f), ImVec4(0.12f, 0.15f, 0.20f, 0.20f), topLight));
        if (ImGui::Button("+ Папка", ImVec2(74.0f, itemH))) {
            fileDialog = FileDialog::Folder;
        }
        ImGui::PopStyleColor(2);
        curX += 74.0f + 8.0f;

        bool ymAuth = YandexMusicManager::instance().isAuthenticated();
        std::string ymUser = YandexMusicManager::instance().getUserName();
        const float ymBtnW = 34.0f;

        const float toggleW = 144.0f;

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
        ImGui::SetNextItemWidth(searchW);
        if (g_focusSearchInput) {
            ImGui::SetKeyboardFocusHere();
            g_focusSearchInput = false;
        }
        const char* searchHint = (g_searchSource == SearchSource::Yandex)
            ? "Поиск в Яндекс Музыке..."
            : "Поиск по медиатеке...";
        if (ImGui::InputTextWithHint("##SearchInput", searchHint, g_searchQuery, sizeof(g_searchQuery), ImGuiInputTextFlags_EnterReturnsTrue)) {
            g_searchDirty = true;
            if (g_searchSource == SearchSource::Yandex && g_searchQuery[0] != '\0') {
                submitYandexSearch();
            }
        } else if (ImGui::IsItemEdited()) {
            g_searchDirty = true;
        }

        bool searchActive = ImGui::IsItemActive();
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImLerp(ImGui::GetStyleColorVec4(ImGuiCol_PopupBg),
                                                    ImVec4(0.95f, 0.96f, 0.98f, 0.97f), topLight));
        if (ImGui::BeginPopupContextItem("##SearchInputCtx")) {
            if (ImGui::MenuItem("Вставить (Ctrl+V)")) {
                std::string clip = AppGetClipboardUtf8Clean();
                if (!clip.empty()) {
                    strncpy_s(g_searchQuery, sizeof(g_searchQuery), clip.c_str(), _TRUNCATE);
                    g_searchDirty = true;
                    if (g_searchSource == SearchSource::Yandex && g_searchQuery[0] != '\0') {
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

        if (searchActive && (ImGui::GetIO().KeyCtrl || (GetAsyncKeyState(VK_CONTROL) & 0x8000)) &&
            (ImGui::IsKeyPressed(ImGuiKey_V) || (GetAsyncKeyState(0x56) & 0x0001))) {
            std::string clip = AppGetClipboardUtf8Clean();
            if (!clip.empty()) {
                strncpy_s(g_searchQuery, sizeof(g_searchQuery), clip.c_str(), _TRUNCATE);
                g_searchDirty = true;
                if (g_searchSource == SearchSource::Yandex && g_searchQuery[0] != '\0') {
                    submitYandexSearch();
                }
            }
        }

        ImVec2 searchMin = ImGui::GetItemRectMin();
        ImVec2 searchMax = ImGui::GetItemRectMax();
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
            if (g_searchSource == SearchSource::Yandex && g_searchQuery[0] != '\0') {
                submitYandexSearch();
            }
        }
        curX += toggleW + 8.0f;

        // Кнопка Яндекс Музыки (аккуратная круглая иконка со статусом)
        ImGui::SetCursorPos(ImVec2(curX, itemY));
        if (DrawYandexAuthButton("##YmTopAuthBtn", ImVec2(ymBtnW, itemH), ymAuth, ymUser, 1.0f)) {
            g_showYmAuthModal = true;
        }

        ImGui::SetCursorPos(ImVec2(topBarW - countSz.x - 14.0f, (topBarH - countSz.y) * 0.5f));
        ImGui::TextColored(ImLerp(ImVec4(0.65f, 0.70f, 0.80f, 1.0f), topInk, topLight), "%s", countStr.c_str());

        ImGui::End();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(8);

        // ------------------ ОНЛАЙН-РЕЗУЛЬТАТЫ ЯНДЕКС МУЗЫКИ (ВСПЛЫВАЮЩИЙ СПИСОК) ------------------
        bool yandexSearchPending = false;
        static std::vector<std::wstring_view> visibleThumbnails;
        visibleThumbnails.clear();
        if (g_searchSource == SearchSource::Yandex && !g_ymSubmittedQuery.empty() && g_ymSubmittedQuery == g_searchQuery) {
            auto& yandex = YandexMusicManager::instance();
            const auto result = yandex.getSearchResult();
            const auto& ymResults = result->tracks;
            yandexSearchPending = result->pending;
            const auto& searchError = result->error;
            float popupW = std::clamp(searchMax.x - searchMin.x + 160.0f, 540.0f, 720.0f);
            float popupH = std::clamp(64.0f + static_cast<float>(ymResults.size()) * 48.0f, 100.0f, 400.0f);

            ImGui::SetNextWindowPos(ImVec2(searchMin.x - 30.0f, searchMax.y + 8.0f), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(popupW, popupH), ImGuiCond_Always);

            const float resultsLight = surfaceLight(searchMin.x - 30.0f + popupW * 0.5f, searchMax.y + 8.0f + popupH * 0.5f);
            const auto resultsInk = [&](const ImVec4& dark) { return ImLerp(dark, ImVec4(0.17f, 0.19f, 0.23f, dark.w), resultsLight); };
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImLerp(ImVec4(0.08f, 0.09f, 0.13f, 0.96f), ImVec4(0.96f, 0.96f, 0.96f, 0.97f), resultsLight));
            ImGui::PushStyleColor(ImGuiCol_Text, resultsInk(ImVec4(0.94f, 0.96f, 1, 1)));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.40f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));

            ImGuiWindowFlags ddFlags = ImGuiWindowFlags_NoTitleBar |
                                      ImGuiWindowFlags_NoResize |
                                      ImGuiWindowFlags_NoMove |
                                      ImGuiWindowFlags_NoFocusOnAppearing |
                                      ImGuiWindowFlags_NoNavFocus |
                                      ImGuiWindowFlags_NoBringToFrontOnFocus;

            ImGui::Begin("##YmOnlineSearchResultsDropdown", nullptr, ddFlags);

            ImDrawList* ddl = ImGui::GetWindowDrawList();
            ImVec2 dropHeaderP = ImGui::GetCursorScreenPos();

            // Круглая иконка Яндекса в шапке выпадающего списка
            ImVec2 dIconC(dropHeaderP.x + 10.0f, dropHeaderP.y + 10.0f);
            ddl->AddCircleFilled(dIconC, 8.5f, ImColor(0.988f, 0.235f, 0.118f, 1.0f), 24);
            if (g_fontMainBold) {
                const char* letter = "Я";
                ImVec2 tSz = g_fontMainBold->CalcTextSizeA(12.5f, FLT_MAX, -1.0f, letter);
                ddl->AddText(g_fontMainBold, 12.5f,
                             ImVec2(dIconC.x - tSz.x * 0.5f, dIconC.y - tSz.y * 0.5f - 0.5f),
                             ImColor(1.0f, 1.0f, 1.0f, 1.0f), letter);
            }

            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 26.0f);
            ImGui::TextColored(resultsInk(ImVec4(0.98f, 0.99f, 1.0f, 1.0f)), "Яндекс Музыка");
            ImGui::SameLine();
            if (yandexSearchPending) {
                float pulse = 0.5f + 0.5f * sinf(static_cast<float>(glfwGetTime()) * 5.0f);
                ImVec4 pulseCol = ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.6f + 0.4f * pulse);
                ImGui::TextColored(ImLerp(pulseCol, ImVec4(pulseCol.x * 0.59f, pulseCol.y * 0.59f, pulseCol.z * 0.59f, pulseCol.w), resultsLight), "Поиск по каталогу...");
            } else if (!searchError.empty()) {
                ImGui::TextColored(resultsInk(ImVec4(0.98f, 0.60f, 0.56f, 1.0f)), "Ошибка поиска");
                ImGui::TextWrapped("%s", searchError.c_str());
            } else if (ymResults.empty()) {
                ImGui::TextColored(resultsInk(ImVec4(0.60f, 0.65f, 0.78f, 1)), "Ничего не найдено");
            } else {
                ImGui::TextColored(resultsInk(ImVec4(0.60f, 0.65f, 0.78f, 1.0f)), "(найдено: %d)", static_cast<int>(ymResults.size()));
            }

            ImGui::SameLine(popupW - 140.0f);
            ImGui::TextColored(resultsInk(ImVec4(0.48f, 0.52f, 0.64f, 0.90f)), "[Esc] Закрыть");

            ImGui::Separator();
            ImGui::Spacing();

            ImGui::BeginChild("##YmTrackListScroll", ImVec2(0, 0), false, ImGuiWindowFlags_AlwaysVerticalScrollbar);
            constexpr float rowH = 50.0f;
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(ymResults.size()), rowH + ImGui::GetStyle().ItemSpacing.y);
            while (clipper.Step()) {
                for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const auto& t = ymResults[row];
                int shelfIdx = findTrackByYmId(t.id);
                bool onShelf = (shelfIdx >= 0);
                bool isDownloading = YandexMusicManager::instance().isTrackDownloading(t.id);
                std::string durStr = formatTime(static_cast<float>(t.duration));

                std::string itemTitle = truncateUtf8(t.title, 34);
                std::string itemArtist = truncateUtf8(t.artist + (t.album.empty() ? "" : " - " + t.album), 38);

                std::string rowId = "##ym_track_" + t.id;
                ImGui::PushID(rowId.c_str());

                float availW = ImGui::GetContentRegionAvail().x;
                ImVec2 rowPos = ImGui::GetCursorScreenPos();

                bool rowClicked = ImGui::InvisibleButton("##RowClick", ImVec2(availW, rowH));
                bool isRowHovered = ImGui::IsItemHovered();

                ImDrawList* listDl = ImGui::GetWindowDrawList();

                // Отрисовка фона строки с эффектом подсветки при наведении
                if (isRowHovered) {
                    listDl->AddRectFilled(rowPos, ImVec2(rowPos.x + availW, rowPos.y + rowH),
                                          ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.16f), 8.0f);
                    listDl->AddRect(rowPos, ImVec2(rowPos.x + availW, rowPos.y + rowH),
                                    ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.32f), 8.0f, 0, 1.0f);
                } else {
                    listDl->AddRectFilled(rowPos, ImVec2(rowPos.x + availW, rowPos.y + rowH),
                                          ImColor(ImLerp(ImVec4(1, 1, 1, 0.025f), ImVec4(0.12f, 0.14f, 0.17f, 0.055f), resultsLight)), 8.0f);
                }

                // Загрузка миниатюры обложки при наличии
                if (!t.thumbnailKey.empty()) visibleThumbnails.emplace_back(t.thumbnailKey);
                const GLuint thumbTex = g_yandexThumbnails.textureFor(std::wstring_view(t.thumbnailKey));

                // Обложка трека (38x38 со скруглением)
                ImVec2 thumbMin(rowPos.x + 8.0f, rowPos.y + (rowH - 38.0f) * 0.5f);
                ImVec2 thumbMax(thumbMin.x + 38.0f, thumbMin.y + 38.0f);
                if (thumbTex != 0) {
                    listDl->AddImageRounded((ImTextureID)(intptr_t)thumbTex, thumbMin, thumbMax,
                                           ImVec2(0, 1), ImVec2(1, 0), IM_COL32_WHITE, 6.0f);
                    listDl->AddRect(thumbMin, thumbMax, ImColor(1.0f, 1.0f, 1.0f, 0.14f), 6.0f, 0, 1.0f);
                } else {
                    listDl->AddRectFilled(thumbMin, thumbMax, ImColor(0.11f, 0.13f, 0.18f, 0.95f), 6.0f);
                    listDl->AddRect(thumbMin, thumbMax, ImColor(1.0f, 1.0f, 1.0f, 0.10f), 6.0f, 0, 1.0f);
                    ImVec2 discC(thumbMin.x + 19.0f, thumbMin.y + 19.0f);
                    listDl->AddCircleFilled(discC, 12.0f, ImColor(0.18f, 0.20f, 0.28f, 1.0f), 24);
                    listDl->AddCircleFilled(discC, 3.5f, ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.85f), 16);
                }

                // Текст названия и исполнителя
                float textLeft = rowPos.x + 56.0f;
                if (g_fontMainBold) {
                    listDl->AddText(g_fontMainBold, 15.0f, ImVec2(textLeft, rowPos.y + 7.0f),
                                    ImColor(resultsInk(ImVec4(0.96f, 0.98f, 1.0f, 1.0f))), itemTitle.c_str());
                } else {
                    listDl->AddText(ImVec2(textLeft, rowPos.y + 7.0f),
                                    ImColor(resultsInk(ImVec4(0.96f, 0.98f, 1.0f, 1.0f))), itemTitle.c_str());
                }

                listDl->AddText(ImVec2(textLeft, rowPos.y + 27.0f),
                                ImColor(resultsInk(ImVec4(0.65f, 0.70f, 0.82f, 0.92f))), itemArtist.c_str());

                // Длительность трека
                ImVec2 durSz = ImGui::CalcTextSize(durStr.c_str());
                float rightMargin = 12.0f;
                float btnW = 96.0f;
                float durX = rowPos.x + availW - rightMargin - btnW - 14.0f - durSz.x;
                listDl->AddText(ImVec2(durX, rowPos.y + (rowH - durSz.y) * 0.5f),
                                ImColor(resultsInk(ImVec4(0.55f, 0.60f, 0.72f, 1.0f))), durStr.c_str());

                // Кнопка статуса справа
                ImVec2 btnMin(rowPos.x + availW - rightMargin - btnW, rowPos.y + (rowH - 28.0f) * 0.5f);
                ImVec2 btnMax(btnMin.x + btnW, btnMin.y + 28.0f);

                if (isDownloading) {
                    listDl->AddRectFilled(btnMin, btnMax, ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.35f), 14.0f);
                    listDl->AddRect(btnMin, btnMax, ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.65f), 14.0f, 0, 1.0f);
                    const char* txt = "Загрузка...";
                    ImVec2 txtSz = ImGui::CalcTextSize(txt);
                    listDl->AddText(ImVec2(btnMin.x + (btnW - txtSz.x) * 0.5f, btnMin.y + (28.0f - txtSz.y) * 0.5f),
                                    ImColor(resultsInk(ImVec4(1, 1, 1, 1))), txt);
                } else if (onShelf) {
                    listDl->AddRectFilled(btnMin, btnMax, ImColor(0.18f, 0.75f, 0.40f, 0.25f), 14.0f);
                    listDl->AddRect(btnMin, btnMax, ImColor(0.25f, 0.85f, 0.45f, 0.50f), 14.0f, 0, 1.0f);
                    const char* txt = "На полке";
                    ImVec2 txtSz = ImGui::CalcTextSize(txt);
                    listDl->AddText(ImVec2(btnMin.x + (btnW - txtSz.x) * 0.5f, btnMin.y + (28.0f - txtSz.y) * 0.5f),
                                    ImColor(ImLerp(ImVec4(0.40f, 0.95f, 0.55f, 1), ImVec4(0.10f, 0.38f, 0.20f, 1), resultsLight)), txt);
                } else {
                    ImU32 btnBg = isRowHovered ? ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.35f)
                                               : ImColor(ImLerp(ImVec4(1, 1, 1, 0.08f), ImVec4(0.12f, 0.14f, 0.17f, 0.09f), resultsLight));
                    listDl->AddRectFilled(btnMin, btnMax, btnBg, 14.0f);
                    listDl->AddRect(btnMin, btnMax, ImColor(1.0f, 1.0f, 1.0f, 0.16f), 14.0f, 0, 1.0f);
                    const char* txt = "Скачать";
                    ImVec2 txtSz = ImGui::CalcTextSize(txt);
                    listDl->AddText(ImVec2(btnMin.x + (btnW - txtSz.x) * 0.5f, btnMin.y + (28.0f - txtSz.y) * 0.5f),
                                    ImColor(resultsInk(ImVec4(0.92f, 0.95f, 1.0f, 1.0f))), txt);
                }

                if (rowClicked) {
                    if (onShelf) {
                        if (requestTrackPlayback(shelfIdx, audio)) {
                            focusTrackOnShelf(shelfIdx, g_visibleIndices);
                        }
                    } else if (!isDownloading) {
                        YandexMusicManager::instance().downloadTrackAsync(t);
                    }
                }

                    ImGui::PopID();
                }
            }
            ImGui::EndChild();
            g_yandexThumbnails.update(visibleThumbnails);

            ImGui::End();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(3);
        } else {
            g_yandexThumbnails.update({});
        }


        // Правая капсула управления окном
        const float winCtrlW = 126.0f;
        ImGui::SetNextWindowPos(ImVec2(static_cast<float>(w) - winCtrlW - 18.0f, topBarY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(winCtrlW, topBarH), ImGuiCond_Always);
        const float windowLight = surfaceLight(w - 18.0f - winCtrlW * 0.5f, topBarY + topBarH * 0.5f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImLerp(ImVec4(0.09f, 0.10f, 0.14f, 0.88f), ImVec4(0.97f, 0.98f, 0.99f, 0.65f), windowLight));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.10f));
        ImGui::Begin("##WindowControlsPill", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoScrollbar);
        {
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
        }
        ImGui::End();
        ImGui::PopStyleColor(2);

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
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.09f, 0.10f, 0.14f, 0.88f));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.10f));
            ImGui::Begin("EmptyHint", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove);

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
        if (hudAlpha > 0.01f && !g_playlist.empty()) {
            const float dockW = std::min(880.0f, static_cast<float>(w) - 32.0f);
            const float dockH = 84.0f;
            const float slideY = (1.0f - hudAlpha) * 45.0f;
            const float dockX = (w - dockW) * 0.5f;
            const float dockY = static_cast<float>(h) - dockH - 18.0f + slideY;

            glm::vec3 dockAccent = renderer.getAccentAtScreenPos(glm::vec2(dockX + dockW * 0.5f, dockY + dockH * 0.5f));
            ImVec4 barBgColor(
                dockAccent.r * 0.14f + 0.06f,
                dockAccent.g * 0.14f + 0.07f,
                dockAccent.b * 0.14f + 0.09f,
                0.92f * hudAlpha
            );
            ImVec4 barBorderColor(
                dockAccent.r * 0.55f + 0.30f,
                dockAccent.g * 0.55f + 0.30f,
                dockAccent.b * 0.55f + 0.30f,
                0.35f * hudAlpha
            );
            ImVec4 accentRGBA(dockAccent.r, dockAccent.g, dockAccent.b, hudAlpha);

            auto getUICol = [&](float localX, float localY) -> ImVec4 {
                glm::vec3 c = renderer.getAccentAtScreenPos(glm::vec2(dockX + localX, dockY + localY));
                return ImVec4(c.r, c.g, c.b, hudAlpha);
            };

            ImGui::SetNextWindowPos(ImVec2(dockX, dockY), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(dockW, dockH), ImGuiCond_Always);

            const ImVec4 lightBarBg(dockAccent.r * 0.14f + 0.82f, dockAccent.g * 0.14f + 0.83f,
                                    dockAccent.b * 0.14f + 0.85f, 0.54f * hudAlpha);
            const float dockLight = surfaceLight(w * 0.5f, dockY + dockH * 0.5f);
            const ImVec4 dockInk(0.16f, 0.19f, 0.25f, hudAlpha);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImLerp(barBgColor, lightBarBg, dockLight));
            ImGui::PushStyleColor(ImGuiCol_Border, barBorderColor);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, hudAlpha));

            ImGui::Begin("LiquidGlassDockBar", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);

            const auto& curTrack = g_playlist[displayTrackIdx];
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImVec2 winPos = ImGui::GetWindowPos();

            const float coverSz = 56.0f;
            const float coverX = 16.0f;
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
                    ImColor(1.0f, 1.0f, 1.0f, hudAlpha),
                    12.0f
                );
                dl->AddRect(pMin, pMax, ImColor(1.0f, 1.0f, 1.0f, 0.22f * hudAlpha), 12.0f, 0, 1.0f);
            }

            float lineH = ImGui::GetTextLineHeight();
            float textBlockH = lineH * 2.0f + 4.0f;
            float textStartY = (dockH - textBlockH) * 0.5f;
            float textX = coverX + coverSz + 14.0f;

            float eqWidth = 18.0f;
            ImVec2 eqBase(winPos.x + textX, winPos.y + textStartY + lineH - 2.0f);
            for (int b = 0; b < 4; ++b) {
                float barRatio = audio.isPlaying()
                    ? (0.28f + 0.72f * std::abs(std::sin(static_cast<float>(now) * (5.5f + b * 1.7f) + b * 1.1f)))
                    : 0.22f;
                float bh = barRatio * (lineH - 3.0f);
                float bx = eqBase.x + b * 4.2f;
                dl->AddRectFilled(ImVec2(bx, eqBase.y - bh), ImVec2(bx + 2.8f, eqBase.y), ImColor(getUICol(textX + b * 4.2f, textStartY)), 1.2f);
            }

            std::string safeTitle = truncateUtf8(curTrack.title, 20);
            std::string subLine = truncateUtf8(curTrack.artist, 20) + "  |  " + curTrack.formatBadge;

            ImGui::SetCursorPos(ImVec2(textX + eqWidth + 4.0f, textStartY));
            ImGui::TextColored(ImLerp(ImVec4(0.98f, 0.99f, 1.0f, hudAlpha), dockInk, dockLight), "%s", safeTitle.c_str());

            ImGui::SetCursorPos(ImVec2(textX, textStartY + lineH + 4.0f));
            ImGui::TextColored(ImLerp(ImVec4(0.70f, 0.76f, 0.86f, hudAlpha), dockInk, dockLight), "%s", subLine.c_str());

            // Центральные кнопки (Shuffle, Prev, Play/Pause, Next, Repeat, Roulette, Lyrics Back-of-Box)
            const float centerAxisX = dockW * 0.5f;
            const float row1CenterY = 26.0f;
            const float secBtnSz = 30.0f;
            const float mainBtnSz = 36.0f;
            const float btnGap = 8.0f;
            const float totalBtnsW = secBtnSz * 5.0f + mainBtnSz + btnGap * 5.0f;
            float bx = centerAxisX - totalBtnsW * 0.5f;

            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - secBtnSz * 0.5f));
            if (IconButton("##ShuffleBtn", IconType::Shuffle, ImVec2(secBtnSz, secBtnSz), g_isShuffle, getUICol(bx + secBtnSz * 0.5f, row1CenterY), hudAlpha, false, 0.0f, dockLight)) {
                g_isShuffle = !g_isShuffle;
            }
            bx += secBtnSz + btnGap;

            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - secBtnSz * 0.5f));
            if (IconButton("##PrevBtn", IconType::Prev, ImVec2(secBtnSz, secBtnSz), false, getUICol(bx + secBtnSz * 0.5f, row1CenterY), hudAlpha, false, 0.0f, dockLight)) {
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
            if (IconButton("##NextBtn", IconType::Next, ImVec2(secBtnSz, secBtnSz), false, getUICol(bx + secBtnSz * 0.5f, row1CenterY), hudAlpha, false, 0.0f, dockLight)) {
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
            if (IconButton("##LoopBtn", IconType::Repeat, ImVec2(secBtnSz, secBtnSz), lm != LoopMode::None, loopCol, hudAlpha, false, 0.0f, dockLight)) {
                if (lm == LoopMode::All) audio.setLoopMode(LoopMode::Track);
                else if (lm == LoopMode::Track) audio.setLoopMode(LoopMode::None);
                else audio.setLoopMode(LoopMode::All);
                lastActiveTime = now;
            }
            if (lm == LoopMode::Track) {
                ImVec2 rMin = ImGui::GetItemRectMin();
                dl->AddText(ImVec2(rMin.x + 12.0f, rMin.y + 7.0f), ImColor(loopCol), "1");
            }
            bx += secBtnSz + btnGap;

            // Кнопка «Оборот бокса / Текст песни (Караоке)» в нижнем баре
            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - secBtnSz * 0.5f));
            if (IconButton("##LyricsFlipBtn", IconType::Lyrics, ImVec2(secBtnSz, secBtnSz), g_lyricsInspectMode, getUICol(bx + secBtnSz * 0.5f, row1CenterY), hudAlpha, false, 0.0f, dockLight)) {
                g_lyricsInspectMode = !g_lyricsInspectMode;
                g_inspectShowFront = false;
                if (g_lyricsInspectMode) {
                    triggerAutoLyricsForTrack(displayTrackIdx, audio);
                }
            }

            const float row2CenterY = 61.0f;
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
            if (IconButton("##MuteBtn", volIcon, ImVec2(muteBtnSz, muteBtnSz), audio.isMuted(), getUICol(muteBtnX + muteBtnSz * 0.5f, rightCenterY), hudAlpha, false, curVol, dockLight)) {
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
            } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hoverIndex != -1 && !g_playlist.empty()) {
                int targetIdx = std::clamp(hoverIndex, 0, static_cast<int>(g_playlist.size()) - 1);
                if (playbackNavigationIndex() == targetIdx) {
                    togglePlayback(audio, targetIdx);
                    focusTrackOnShelf(targetIdx, g_visibleIndices);
                } else if (requestTrackPlayback(targetIdx, audio)) {
                    focusTrackOnShelf(targetIdx, g_visibleIndices);
                }
                lastActiveTime = now;
            } else if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
                       glm::length(glm::vec2(io.MouseDelta.x, io.MouseDelta.y)) < 2.0f) {
                g_contextMenuTrack = hoverIndex;
                ImGui::OpenPopup("TrackContextMenu");
                lastActiveTime = now;
            }
        }

        glm::vec3 menuAccent = (g_contextMenuTrack >= 0 && g_contextMenuTrack < static_cast<int>(g_playlist.size()))
            ? g_playlist[g_contextMenuTrack].accentColor
            : currentThemeAccent;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 12.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 18.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.5f);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f, 7.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);

        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImLerp(ImVec4(0.08f, 0.09f, 0.13f, 0.97f), ImVec4(0.95f, 0.96f, 0.98f, 0.97f), themeEase));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(menuAccent.r, menuAccent.g, menuAccent.b, 0.45f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImLerp(ImVec4(0.96f, 0.98f, 1.0f, 1.0f), ImVec4(0.13f, 0.16f, 0.22f, 1.0f), themeEase));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(menuAccent.r, menuAccent.g, menuAccent.b, 0.30f));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(menuAccent.r, menuAccent.g, menuAccent.b, 0.45f));
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(menuAccent.r, menuAccent.g, menuAccent.b, 0.18f));
        ImGui::PushStyleColor(ImGuiCol_CheckMark, ImVec4(menuAccent.r, menuAccent.g, menuAccent.b, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(menuAccent.r, menuAccent.g, menuAccent.b, 0.30f));
        if (ImGui::BeginPopup("TrackContextMenu")) {
            lastActiveTime = now;
            if (g_contextMenuTrack >= 0 && g_contextMenuTrack < static_cast<int>(g_playlist.size())) {
                const auto& ct = g_playlist[g_contextMenuTrack];
                ImGui::TextColored(ImVec4(ct.accentColor.r * (1.0f - themeEase * 0.4f), ct.accentColor.g * (1.0f - themeEase * 0.4f), ct.accentColor.b * (1.0f - themeEase * 0.4f), 1.0f), "%s", truncateUtf8(ct.title, 26).c_str());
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
                if (RoundedMenuItem("Редактор трека: обложка и текст…", menuAccent)) {
                    openTrackEditor(g_contextMenuTrack);
                }
                ImGui::Separator();
            }

            if (RoundedMenuItem("Сортировать по исполнителю", menuAccent)) {
                std::wstring curPlayPath = (g_activePlayingTrack >= 0) ? g_playlist[g_activePlayingTrack].widePath : L"";
                std::sort(g_playlist.begin(), g_playlist.end(), [](const TrackData& a, const TrackData& b) {
                    if (a.artist != b.artist) return a.artist < b.artist;
                    return a.title < b.title;
                });
                reindexPlaylist();
                // После сортировки текстуры «переехали» вместе с треками:
                // перестраиваем LRU-порядок под новые индексы.
                g_activeHover.clear();
                g_lastHoverIndex = -1;
                std::fill(g_hoverWeights.begin(), g_hoverWeights.end(), 0.0f);
                g_texOrder.clear();
                g_texTracked.assign(g_playlist.size(), 0);
                for (size_t i = 0; i < g_playlist.size(); ++i) {
                    if (g_playlist[i].badgeTex) {
                        g_texOrder.push_back(static_cast<int>(i));
                        g_texTracked[i] = 1;
                    }
                }
                g_activePlayingTrack = -1;
                for (size_t i = 0; i < g_playlist.size(); ++i) {
                    if (g_playlist[i].widePath == curPlayPath) {
                        g_activePlayingTrack = static_cast<int>(i);
                        break;
                    }
                }
                g_selectedTrack = g_activePlayingTrack;
                g_searchDirty = true;
                savePlaylistToDisk();
            }

            if (g_contextMenuTrack >= 0 && g_contextMenuTrack < static_cast<int>(g_playlist.size())) {
                ImGui::Separator();
                if (RoundedMenuItem("Удалить из коллекции", menuAccent)) {
                    if (g_activePlayingTrack == g_contextMenuTrack) {
                        stopPlayback(audio);
                        g_activePlayingTrack = -1;
                        g_selectedTrack = -1;
                        g_lyricsInspectMode = false;
                    } else if (g_activePlayingTrack > g_contextMenuTrack) {
                        g_activePlayingTrack--;
                    }
                    if (g_selectedTrack > g_contextMenuTrack) {
                        g_selectedTrack--;
                    }
                    g_texOrder.erase(std::remove(g_texOrder.begin(), g_texOrder.end(), g_contextMenuTrack), g_texOrder.end());
                    for (auto& v : g_texOrder) {
                        if (v > g_contextMenuTrack) --v;
                    }
                    if (g_contextMenuTrack >= 0 && g_contextMenuTrack < static_cast<int>(g_texTracked.size())) {
                        g_texTracked.erase(g_texTracked.begin() + g_contextMenuTrack);
                    }
                    g_trackPaths.erase(g_playlist[g_contextMenuTrack].widePath);
                    MetadataParser::cleanup(g_playlist[g_contextMenuTrack]);
                    g_playlist.erase(g_playlist.begin() + g_contextMenuTrack);
                    reindexPlaylist();
                    g_hoverWeights.erase(g_hoverWeights.begin() + g_contextMenuTrack);
                    g_activeHover.clear();
                    g_lastHoverIndex = -1;
                    std::fill(g_hoverWeights.begin(), g_hoverWeights.end(), 0.0f);
                        g_searchDirty = true;
                    savePlaylistToDisk();
                    g_contextMenuTrack = -1;
                }
            } else {
                ImGui::Separator();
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
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16.0f);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.09f, 0.10f, 0.14f, 0.98f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.18f));
        if (ImGui::BeginPopupModal("Горячие клавиши##Modal", &g_showHotkeysDialog, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
            ImGui::TextColored(ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1.0f), "Горячие клавиши Jewel Box Player");
            ImGui::Separator();
            ImGui::Spacing();

            auto drawShortcutRow = [](const char* keys, const char* desc) {
                ImGui::TextColored(ImVec4(0.42f, 0.82f, 1.0f, 1.0f), "%-22s", keys);
                ImGui::SameLine(190.0f);
                ImGui::TextColored(ImVec4(0.92f, 0.94f, 0.98f, 1.0f), "%s", desc);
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
            ImGui::TextColored(ImVec4(0.68f, 0.74f, 0.85f, 0.95f), "Медиаклавиши клавиатуры/гарнитуры и шторка SMTC работают глобально.");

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
        if (g_showYmAuthModal) {
            ImGui::OpenPopup("Яндекс Музыка##AuthModal");
        }
        ImGui::SetNextWindowSize(ImVec2(560.0f, 440.0f), ImGuiCond_Appearing);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 22.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 18.0f);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.08f, 0.09f, 0.13f, 0.98f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.40f));

        if (ImGui::BeginPopupModal("Яндекс Музыка##AuthModal", &g_showYmAuthModal,
                                   ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar)) {
            ImDrawList* mdl = ImGui::GetWindowDrawList();
            ImVec2 mMin = ImGui::GetWindowPos();

            // Кастомный верхний заголовок
            ImVec2 ymIconC(mMin.x + 36.0f, mMin.y + 36.0f);
            mdl->AddCircleFilled(ymIconC, 12.0f, ImColor(0.988f, 0.247f, 0.114f, 1.0f), 24);
            if (g_fontMainBold) {
                const char* letter = "Я";
                ImVec2 tSz = g_fontMainBold->CalcTextSizeA(18.0f, FLT_MAX, -1.0f, letter);
                mdl->AddText(g_fontMainBold, 18.0f, ImVec2(ymIconC.x - tSz.x * 0.5f, ymIconC.y - tSz.y * 0.5f - 1.0f),
                             ImColor(1.0f, 1.0f, 1.0f, 1.0f), letter);
            }

            ImGui::SetCursorPos(ImVec2(56.0f, 18.0f));
            if (g_fontTitleBold) ImGui::PushFont(g_fontTitleBold);
            ImGui::TextColored(ImVec4(0.98f, 0.99f, 1.0f, 1.0f), "Яндекс Музыка");
            if (g_fontTitleBold) ImGui::PopFont();

            // Кнопка закрытия окна (крестик) в правом верхнем углу
            ImGui::SetCursorPos(ImVec2(560.0f - 42.0f, 18.0f));
            if (IconButton("##CloseYmModal", IconType::CloseWin, ImVec2(28.0f, 28.0f), false, ImVec4(1.0f, 1.0f, 1.0f, 0.75f), 1.0f) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                g_showYmAuthModal = false;
                ImGui::CloseCurrentPopup();
            }

            ImGui::SetCursorPos(ImVec2(56.0f, 44.0f));
            ImGui::TextColored(ImVec4(0.60f, 0.65f, 0.78f, 1.0f), "Интеграция каталога, обложек и прямого скачивания на 3D-полку");

            ImGui::SetCursorPosY(74.0f);
            ImGui::Separator();
            ImGui::Spacing();

            bool isAuth = YandexMusicManager::instance().isAuthenticated();
            std::string uName = YandexMusicManager::instance().getUserName();

            if (isAuth) {
                // Карточка подключённого профиля
                ImVec2 cardP = ImGui::GetCursorScreenPos();
                float cardW = ImGui::GetContentRegionAvail().x;
                float cardH = 150.0f;

                mdl->AddRectFilled(cardP, ImVec2(cardP.x + cardW, cardP.y + cardH),
                                  ImColor(0.10f, 0.22f, 0.16f, 0.40f), 14.0f);
                mdl->AddRect(cardP, ImVec2(cardP.x + cardW, cardP.y + cardH),
                             ImColor(0.20f, 0.85f, 0.45f, 0.40f), 14.0f, 0, 1.2f);

                // Зелёная статусная точка с галочкой
                ImVec2 statBadgeC(cardP.x + 28.0f, cardP.y + 32.0f);
                mdl->AddCircleFilled(statBadgeC, 10.0f, ImColor(0.18f, 0.82f, 0.42f, 1.0f), 20);
                mdl->AddLine(ImVec2(statBadgeC.x - 4.0f, statBadgeC.y + 0.5f),
                             ImVec2(statBadgeC.x - 1.0f, statBadgeC.y + 3.5f), ImColor(1.0f, 1.0f, 1.0f, 1.0f), 1.8f);
                mdl->AddLine(ImVec2(statBadgeC.x - 1.0f, statBadgeC.y + 3.5f),
                             ImVec2(statBadgeC.x + 4.5f, statBadgeC.y - 3.0f), ImColor(1.0f, 1.0f, 1.0f, 1.0f), 1.8f);

                mdl->AddText(ImVec2(cardP.x + 48.0f, cardP.y + 24.0f),
                             ImColor(0.35f, 0.92f, 0.50f, 1.0f), "Аккаунт успешно подключён!");

                std::string userDisplay = "Пользователь: " + (uName.empty() ? std::string("Активен") : uName);
                if (g_fontMainBold) {
                    mdl->AddText(g_fontMainBold, 17.0f, ImVec2(cardP.x + 22.0f, cardP.y + 56.0f),
                                 ImColor(0.96f, 0.98f, 1.0f, 1.0f), userDisplay.c_str());
                } else {
                    mdl->AddText(ImVec2(cardP.x + 22.0f, cardP.y + 56.0f),
                                 ImColor(0.96f, 0.98f, 1.0f, 1.0f), userDisplay.c_str());
                }

                // Информационные бейджи преимуществ
                float bX = cardP.x + 22.0f;
                float bY = cardP.y + 95.0f;
                const char* tags[] = { "MP3 320 kbps", "HD Обложки", "Авто-кэш", "Тексты песен" };
                for (const char* tg : tags) {
                    ImVec2 tSz = ImGui::CalcTextSize(tg);
                    mdl->AddRectFilled(ImVec2(bX, bY), ImVec2(bX + tSz.x + 16.0f, bY + 26.0f),
                                       ImColor(1.0f, 1.0f, 1.0f, 0.08f), 13.0f);
                    mdl->AddRect(ImVec2(bX, bY), ImVec2(bX + tSz.x + 16.0f, bY + 26.0f),
                                 ImColor(1.0f, 1.0f, 1.0f, 0.12f), 13.0f, 0, 1.0f);
                    mdl->AddText(ImVec2(bX + 8.0f, bY + (26.0f - tSz.y) * 0.5f),
                                 ImColor(0.80f, 0.85f, 0.95f, 1.0f), tg);
                    bX += tSz.x + 24.0f;
                }

                ImGui::Dummy(ImVec2(0, cardH + 16.0f));

                ImGui::TextColored(ImVec4(0.68f, 0.74f, 0.85f, 1.0f),
                                   "Вам доступен полный каталог Яндекс Музыки прямо в поисковой строке плеера.");
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                // Кнопки выхода и закрытия
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.22f, 0.25f, 0.20f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.92f, 0.25f, 0.30f, 0.50f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.70f, 0.70f, 1.0f));
                if (ImGui::Button("Выйти из аккаунта", ImVec2(160.0f, 34.0f))) {
                    YandexMusicManager::instance().logoutAsync();
                }
                ImGui::PopStyleColor(3);

                ImGui::SameLine();
                ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 144.0f);
                if (ImGui::Button("Готово", ImVec2(120.0f, 34.0f))) {
                    g_showYmAuthModal = false;
                    ImGui::CloseCurrentPopup();
                }
            } else {
                // Шаг 1: Авторизация в браузере
                ImVec2 card1P = ImGui::GetCursorScreenPos();
                float cardW = ImGui::GetContentRegionAvail().x;
                float card1H = 92.0f;

                mdl->AddRectFilled(card1P, ImVec2(card1P.x + cardW, card1P.y + card1H),
                                  ImColor(1.0f, 1.0f, 1.0f, 0.04f), 12.0f);
                mdl->AddRect(card1P, ImVec2(card1P.x + cardW, card1P.y + card1H),
                             ImColor(1.0f, 1.0f, 1.0f, 0.10f), 12.0f, 0, 1.0f);

                // Номер шага 1
                ImVec2 b1C(card1P.x + 24.0f, card1P.y + 24.0f);
                mdl->AddCircleFilled(b1C, 10.0f, ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.40f), 20);
                mdl->AddText(ImVec2(b1C.x - 3.5f, b1C.y - 7.0f), ImColor(1.0f, 1.0f, 1.0f, 1.0f), "1");

                mdl->AddText(ImVec2(card1P.x + 42.0f, card1P.y + 16.0f),
                             ImColor(0.95f, 0.98f, 1.0f, 1.0f), "Шаг 1: Авторизуйтесь в Яндексе через браузер");

                ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + 42.0f, ImGui::GetCursorPosY() + 42.0f));
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.988f, 0.247f, 0.114f, 0.85f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.35f, 0.20f, 1.0f));
                if (ImGui::Button("Открыть страницу входа Яндекс", ImVec2(cardW - 60.0f, 32.0f))) {
                    ShellExecuteW(nullptr, L"open",
                        L"https://oauth.yandex.ru/authorize?response_type=token&client_id=23cabbbdc6cd418abb4b39c32c41195d",
                        nullptr, nullptr, SW_SHOWNORMAL);
                }
                ImGui::PopStyleColor(2);

                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 26.0f);

                // Шаг 2: Ввод ссылки / токена
                ImVec2 card2P = ImGui::GetCursorScreenPos();
                float card2H = 110.0f;

                mdl->AddRectFilled(card2P, ImVec2(card2P.x + cardW, card2P.y + card2H),
                                  ImColor(1.0f, 1.0f, 1.0f, 0.04f), 12.0f);
                mdl->AddRect(card2P, ImVec2(card2P.x + cardW, card2P.y + card2H),
                             ImColor(1.0f, 1.0f, 1.0f, 0.10f), 12.0f, 0, 1.0f);

                // Номер шага 2
                ImVec2 b2C(card2P.x + 24.0f, card2P.y + 24.0f);
                mdl->AddCircleFilled(b2C, 10.0f, ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.40f), 20);
                mdl->AddText(ImVec2(b2C.x - 3.5f, b2C.y - 7.0f), ImColor(1.0f, 1.0f, 1.0f, 1.0f), "2");

                mdl->AddText(ImVec2(card2P.x + 42.0f, card2P.y + 16.0f),
                             ImColor(0.95f, 0.98f, 1.0f, 1.0f), "Шаг 2: Вставьте URL или токен из адресной строки");

                ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + 42.0f, ImGui::GetCursorPosY() + 42.0f));
                float ymPasteW = 95.0f;
                ImGui::SetNextItemWidth(cardW - 60.0f - ymPasteW - 8.0f);
                bool ymTokenEnter = ImGui::InputTextWithHint("##YmTokenIn", "Вставьте https://music.yandex.ru/#access_token=... или токен",
                                         g_ymTokenInput, sizeof(g_ymTokenInput), ImGuiInputTextFlags_EnterReturnsTrue);
                bool ymTokenActive = ImGui::IsItemActive();

                // Контекстное меню ПКМ
                if (ImGui::BeginPopupContextItem("##YmTokenCtx")) {
                    if (ImGui::MenuItem("Вставить (Ctrl+V)")) {
                        std::string clip = AppGetClipboardUtf8Clean();
                        if (!clip.empty()) {
                            strncpy_s(g_ymTokenInput, sizeof(g_ymTokenInput), clip.c_str(), _TRUNCATE);
                        }
                    }
                    if (g_ymTokenInput[0] != '\0') {
                        if (ImGui::MenuItem("Очистить")) {
                            g_ymTokenInput[0] = '\0';
                        }
                    }
                    ImGui::EndPopup();
                }

                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1.0f, 1.0f, 1.0f, 0.08f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.85f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1.0f));
                if (ImGui::Button("Вставить##YmPasteBtn", ImVec2(ymPasteW, 30.0f))) {
                    std::string clip = AppGetClipboardUtf8Clean();
                    if (!clip.empty()) {
                        strncpy_s(g_ymTokenInput, sizeof(g_ymTokenInput), clip.c_str(), _TRUNCATE);
                    }
                }
                ImGui::PopStyleColor(3);

                // Дополнительный перехват Ctrl+V для любых раскладок клавиатуры (включая русскую)
                if (ymTokenActive && (ImGui::GetIO().KeyCtrl || (GetAsyncKeyState(VK_CONTROL) & 0x8000)) &&
                    (ImGui::IsKeyPressed(ImGuiKey_V) || (GetAsyncKeyState(0x56) & 0x0001))) {
                    std::string clip = AppGetClipboardUtf8Clean();
                    if (!clip.empty()) {
                        strncpy_s(g_ymTokenInput, sizeof(g_ymTokenInput), clip.c_str(), _TRUNCATE);
                    }
                }

                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 38.0f);

                // Статусное сообщение
                std::string authMsg = YandexMusicManager::instance().getAuthMessage();
                bool busy = YandexMusicManager::instance().isAuthBusy();
                if (busy) {
                    ImGui::TextColored(ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1.0f), "Проверка токена в сервисе Яндекс Музыки...");
                } else if (!authMsg.empty()) {
                    ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.35f, 1.0f), "%s", authMsg.c_str());
                } else {
                    ImGui::TextColored(ImVec4(0.55f, 0.60f, 0.72f, 1.0f), "Токен хранится локально в файле ym_token.txt на вашем ПК.");
                }

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                // Кнопки сохранения и отмены
                bool canSubmit = (g_ymTokenInput[0] != '\0') && !busy;
                if (!canSubmit) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1.0f, 1.0f, 1.0f, 0.08f));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f, 0.5f, 0.5f, 1.0f));
                }
                if ((ImGui::Button("Сохранить и подключить", ImVec2(200.0f, 34.0f)) || ymTokenEnter) && canSubmit) {
                    YandexMusicManager::instance().submitTokenAsync(g_ymTokenInput);
                }
                // Поле очищаем в UI-потоке после успешной авторизации,
                // а не в фоновом колбэке (иначе была бы гонка данных).
                if (g_ymTokenInput[0] != '\0' && YandexMusicManager::instance().isAuthenticated()) {
                    g_ymTokenInput[0] = '\0';
                }
                if (!canSubmit) {
                    ImGui::PopStyleColor(2);
                }

                ImGui::SameLine();
                if (ImGui::Button("Отмена", ImVec2(110.0f, 34.0f))) {
                    g_showYmAuthModal = false;
                    ImGui::CloseCurrentPopup();
                }
            }

            ImGui::EndPopup();
        }
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);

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
        // Оформление редактора использует приглушённый акцент играющего трека.
        const glm::vec3 rawEditorAccent = currentThemeAccent;
        const float editorLum = rawEditorAccent.r * 0.299f + rawEditorAccent.g * 0.587f + rawEditorAccent.b * 0.114f;
        glm::vec3 calmEditorAccent = glm::mix(glm::vec3(editorLum), rawEditorAccent, 0.58f);
        calmEditorAccent = glm::mix(calmEditorAccent, glm::vec3(0.60f, 0.66f, 0.78f), 0.32f);
        glm::vec3 editorAccent = glm::mix(rawEditorAccent, calmEditorAccent, 0.90f);
        const auto editorInk = [&](const ImVec4& dark) { return ImLerp(dark, ImVec4(0.15f, 0.18f, 0.24f, dark.w), themeEase); };
        const auto editorSurface = [&](const ImVec4& dark, const ImVec4& light) { return ImLerp(dark, light, themeEase); };
        const ImVec4 editorAcc(editorAccent.r * (1.0f - themeEase * 0.40f), editorAccent.g * (1.0f - themeEase * 0.40f), editorAccent.b * (1.0f - themeEase * 0.40f), 1.0f);

        const ImVec4 editorMuted = editorInk(ImVec4(0.55f, 0.60f, 0.70f, 1.0f));
        const ImVec4 editorMutedDim = editorInk(ImVec4(0.47f, 0.52f, 0.62f, 0.92f));
        const float editorWinW = 920.0f;
        const float editorWinH = 610.0f;
        const float editorCardTop = 118.0f;
        const float editorCardH = 466.0f;
        const float editorLeftW = 330.0f;
        const float editorRightX = 368.0f;
        const float editorRightW = editorWinW - editorRightX - 24.0f;

        if (g_showTrackEditor) {
            const ImVec2 editorDisplaySize = ImGui::GetIO().DisplaySize;
            const float editorSlide = (1.0f - editorEased) * 18.0f;
            ImGui::SetNextWindowPos(
                ImVec2(editorDisplaySize.x * 0.5f, editorDisplaySize.y * 0.5f + editorSlide),
                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        }
        ImGui::SetNextWindowSize(ImVec2(editorWinW, editorWinH), ImGuiCond_Appearing);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 26.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 26.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 8.0f));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, editorSurface(ImVec4(0.030f, 0.038f, 0.058f, 0.78f), ImVec4(0.95f, 0.96f, 0.98f, 0.93f)));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(editorAccent.r, editorAccent.g, editorAccent.b, 0.20f));
        ImGui::PushStyleColor(ImGuiCol_Text, editorInk(ImVec4(0.94f, 0.96f, 1.0f, 1.0f)));
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImLerp(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), ImVec4(0.32f, 0.36f, 0.42f, 1.0f), themeEase));

        if (ImGui::BeginPopupModal("Редактор трека##TrackEditor", &g_showTrackEditor,
                                   ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoTitleBar)) {
            ImDrawList* edl = ImGui::GetWindowDrawList();
            const ImVec2 winPos = ImGui::GetWindowPos();
            const ImVec2 winSize = ImGui::GetWindowSize();
            g_editorForegroundDrawLists.push_back(edl);

            bool editorBusy = false;
            bool editorStatusOk = true;
            std::string editorStatus;
            {
                std::lock_guard<std::mutex> lock(g_editorMutex);
                editorBusy = g_editorBusy;
                editorStatusOk = g_editorStatusOk;
                editorStatus = g_editorStatus;
            }

            // Мягкое акцентное свечение сверху.
            edl->AddRectFilledMultiColor(
                winPos, ImVec2(winPos.x + winSize.x, winPos.y + 136.0f),
                ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.08f),
                ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.04f),
                ImColor(0.0f, 0.0f, 0.0f, 0.0f),
                ImColor(0.0f, 0.0f, 0.0f, 0.0f));

            const std::string editorSubtitle = editorBusy
                ? (editorStatus.empty() ? std::string("Обработка…") : editorStatus)
                : (editorStatus.empty()
                       ? std::string("Обложка и текст сохраняются прямо в метаданные файла")
                       : editorStatus);
            const ImVec4 editorSubtitleColor = editorBusy
                ? editorInk(ImVec4(0.90f, 0.93f, 1.0f, 1.0f))
                : (editorStatus.empty()
                       ? editorMutedDim
                       : (editorStatusOk ? ImVec4(0.46f, 0.82f, 0.60f, 1.0f)
                                         : ImVec4(0.95f, 0.48f, 0.52f, 1.0f)));

            ImGui::SetCursorPos(ImVec2(24.0f, 18.0f));
            if (g_fontTitleBold) ImGui::PushFont(g_fontTitleBold);
            ImGui::TextColored(editorInk(ImVec4(0.92f, 0.94f, 0.98f, 1.0f)), "Редактор трека");
            if (g_fontTitleBold) ImGui::PopFont();

            ImGui::SetCursorPos(ImVec2(24.0f, 52.0f));
            if (editorTrack) {
                if (g_fontMainBold) ImGui::PushFont(g_fontMainBold);
                ImGui::TextColored(editorAcc, "%s", truncateUtf8(editorTrack->title, 42).c_str());
                if (g_fontMainBold) ImGui::PopFont();
                ImGui::SameLine(0.0f, 6.0f);
                ImGui::TextColored(editorMuted, "· %s", truncateUtf8(editorTrack->artist, 36).c_str());
            } else {
                ImGui::TextColored(editorMuted, "Трек не выбран");
            }
            ImGui::SetCursorPos(ImVec2(24.0f, 74.0f));
            ImGui::TextColored(editorSubtitleColor, "%s",
                               truncateUtf8(editorSubtitle, 92).c_str());

            // Бейдж формата файла.
            const std::string editorFormat =
                (editorTrack && !editorTrack->formatBadge.empty()) ? editorTrack->formatBadge : "AUDIO";
            const ImVec2 formatTextSize = ImGui::CalcTextSize(editorFormat.c_str());
            const float formatBadgeW = formatTextSize.x + 22.0f;
            const ImVec2 formatMax(winPos.x + winSize.x - 84.0f, winPos.y + 47.0f);
            const ImVec2 formatMin(formatMax.x - formatBadgeW, formatMax.y - 26.0f);
            edl->AddRectFilled(formatMin, formatMax,
                               ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.05f), 9.0f);
            edl->AddRect(formatMin, formatMax,
                         ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.14f), 9.0f, 0, 1.0f);
            edl->AddText(ImVec2(formatMin.x + 11.0f, formatMin.y + (26.0f - formatTextSize.y) * 0.5f),
                         ImColor(editorInk(ImVec4(0.72f, 0.78f, 0.88f, 0.90f))), editorFormat.c_str());

            ImGui::SetCursorPos(ImVec2(winSize.x - 46.0f, 20.0f));
            if (IconButton("##CloseTrackEditor", IconType::CloseWin, ImVec2(28.0f, 28.0f),
                           false, ImVec4(1.0f, 1.0f, 1.0f, 0.78f), 1.0f, false, 0.0f, themeEase) ||
                ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                g_editorClosing = true;
            }

            edl->AddLine(ImVec2(winPos.x + 24.0f, winPos.y + 108.0f),
                         ImVec2(winPos.x + winSize.x - 24.0f, winPos.y + 108.0f),
                         ImColor(1.0f, 1.0f, 1.0f, 0.06f), 1.0f);
            edl->AddLine(ImVec2(winPos.x + 24.0f, winPos.y + 108.0f),
                         ImVec2(winPos.x + 190.0f, winPos.y + 108.0f),
                         ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.16f), 1.4f);

            // ---------- Левая колонка: обложка ----------
            auto drawEditorSectionIcon = [&](ImDrawList* dl, const ImVec2& p, bool cover) {
                const ImVec2 p2(p.x + 24.0f, p.y + 24.0f);
                dl->AddRectFilled(p, p2,
                                  ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.08f), 8.0f);
                dl->AddRect(p, p2,
                            ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.16f), 8.0f, 0, 1.0f);
                const ImU32 ink = ImColor(editorInk(ImVec4(0.86f, 0.91f, 1.0f, 0.92f)));
                if (cover) {
                    dl->AddRect(ImVec2(p.x + 7.0f, p.y + 8.0f), ImVec2(p.x + 17.0f, p.y + 17.0f),
                                ink, 2.0f, 0, 1.3f);
                    dl->AddCircleFilled(ImVec2(p.x + 10.2f, p.y + 11.2f), 1.4f, ink, 8);
                    dl->AddLine(ImVec2(p.x + 7.8f, p.y + 15.8f), ImVec2(p.x + 11.2f, p.y + 12.6f),
                                ink, 1.2f);
                    dl->AddLine(ImVec2(p.x + 11.2f, p.y + 12.6f), ImVec2(p.x + 16.4f, p.y + 16.0f),
                                ink, 1.2f);
                } else {
                    for (int i = 0; i < 3; ++i) {
                        const float y = p.y + 8.0f + static_cast<float>(i) * 4.2f;
                        const float x2 = p.x + 17.0f - static_cast<float>(i) * 2.6f;
                        dl->AddLine(ImVec2(p.x + 7.0f, y), ImVec2(x2, y), ink,
                                    1.2f + (i == 0 ? 0.3f : 0.0f));
                    }
                }
            };

            const ImVec2 coverCardMin(winPos.x + 24.0f, winPos.y + editorCardTop);
            const ImVec2 coverCardMax(coverCardMin.x + editorLeftW, coverCardMin.y + editorCardH);
            edl->AddRectFilled(coverCardMin, coverCardMax, ImColor(editorSurface(ImVec4(0.075f, 0.085f, 0.115f, 0.42f), ImVec4(1.0f, 1.0f, 1.0f, 0.62f))), 18.0f);
            edl->AddRect(coverCardMin, coverCardMax,
                         ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.09f), 18.0f, 0, 1.0f);
            edl->AddLine(ImVec2(coverCardMin.x + 14.0f, coverCardMin.y + 1.2f),
                         ImVec2(coverCardMax.x - 14.0f, coverCardMin.y + 1.2f),
                         ImColor(1.0f, 1.0f, 1.0f, 0.03f), 1.0f);

            ImGui::SetCursorPos(ImVec2(24.0f, editorCardTop));
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 18.0f);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::BeginChild("##EditorCoverCol", ImVec2(editorLeftW, editorCardH), false,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            {
                ImDrawList* cdl = ImGui::GetWindowDrawList();
                g_editorForegroundDrawLists.push_back(cdl);
                const ImVec2 cp = ImGui::GetWindowPos();

                drawEditorSectionIcon(cdl, ImVec2(cp.x + 18.0f, cp.y + 14.0f), true);
                ImGui::SetCursorPos(ImVec2(50.0f, 16.0f));
                if (g_fontMainBold) ImGui::PushFont(g_fontMainBold);
                ImGui::TextColored(editorInk(ImVec4(0.86f, 0.90f, 0.97f, 1.0f)), "ОБЛОЖКА");
                if (g_fontMainBold) ImGui::PopFont();
                ImGui::SetCursorPos(ImVec2(18.0f, 38.0f));
                ImGui::TextColored(editorMutedDim, "JPG / PNG · лучше квадрат 1000×1000");

                ImGui::SetCursorPos(ImVec2(22.0f, 58.0f));
                ImGui::InvisibleButton("##EditorCoverPreview", ImVec2(286.0f, 286.0f));
                const ImVec2 imgMin = ImGui::GetItemRectMin();
                const ImVec2 imgMax = ImGui::GetItemRectMax();
                cdl->AddRectFilled(ImVec2(imgMin.x - 6.0f, imgMin.y - 6.0f),
                                   ImVec2(imgMax.x + 6.0f, imgMax.y + 6.0f),
                                   ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.025f), 20.0f);
                cdl->AddRectFilled(ImVec2(imgMin.x - 2.0f, imgMin.y - 2.0f),
                                   ImVec2(imgMax.x + 2.0f, imgMax.y + 2.0f),
                                   ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.04f), 18.0f);
                cdl->AddRectFilled(imgMin, imgMax, ImColor(0.020f, 0.025f, 0.038f, 0.62f), 16.0f);

                if (g_editorCoverTex != 0) {
                    const ImVec2 boxMin(imgMin.x + 4.0f, imgMin.y + 4.0f);
                    const ImVec2 boxMax(imgMax.x - 4.0f, imgMax.y - 4.0f);
                    const float boxW = boxMax.x - boxMin.x;
                    const float boxH = boxMax.y - boxMin.y;
                    const float imgW = (g_editorCoverW > 0) ? static_cast<float>(g_editorCoverW) : boxW;
                    const float imgH = (g_editorCoverH > 0) ? static_cast<float>(g_editorCoverH) : boxH;
                    const float fit = (std::min)(boxW / imgW, boxH / imgH);
                    const float drawW = imgW * fit;
                    const float drawH = imgH * fit;
                    const ImVec2 c((boxMin.x + boxMax.x) * 0.5f, (boxMin.y + boxMax.y) * 0.5f);
                    const ImVec2 drawMin(c.x - drawW * 0.5f, c.y - drawH * 0.5f);
                    const ImVec2 drawMax(c.x + drawW * 0.5f, c.y + drawH * 0.5f);
                    cdl->AddImageRounded((ImTextureID)(intptr_t)g_editorCoverTex,
                                         drawMin, drawMax,
                                         ImVec2(0.0f, 1.0f), ImVec2(1.0f, 0.0f),
                                         ImColor(1.0f, 1.0f, 1.0f, 1.0f), 13.0f);

                    if (g_editorCoverW > 0 && g_editorCoverH > 0) {
                        char dimText[48];
                        std::snprintf(dimText, sizeof(dimText), "%d × %d", g_editorCoverW, g_editorCoverH);
                        const ImVec2 dimSize = ImGui::CalcTextSize(dimText);
                        const ImVec2 pillMax(imgMax.x - 10.0f, imgMax.y - 10.0f);
                        const ImVec2 pillMin(pillMax.x - dimSize.x - 16.0f, pillMax.y - 22.0f);
                        cdl->AddRectFilled(pillMin, pillMax, ImColor(0.02f, 0.025f, 0.04f, 0.74f), 7.0f);
                        cdl->AddRect(pillMin, pillMax, ImColor(1.0f, 1.0f, 1.0f, 0.13f), 7.0f, 0, 1.0f);
                        cdl->AddText(ImVec2(pillMin.x + 8.0f, pillMin.y + (22.0f - dimSize.y) * 0.5f),
                                     ImColor(0.82f, 0.87f, 0.97f, 0.95f), dimText);
                    }
                } else {
                    const ImVec2 c((imgMin.x + imgMax.x) * 0.5f, (imgMin.y + imgMax.y) * 0.5f);
                    cdl->AddCircle(c, 44.0f,
                                   ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.12f), 48, 2.0f);
                    cdl->AddCircle(c, 31.0f,
                                   ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.06f), 40, 1.4f);
                    cdl->AddCircleFilled(c, 8.0f,
                                         ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.20f), 24);
                    cdl->AddLine(ImVec2(c.x - 6.0f, c.y), ImVec2(c.x + 6.0f, c.y),
                                 ImColor(1.0f, 1.0f, 1.0f, 0.55f), 2.0f);
                    cdl->AddLine(ImVec2(c.x, c.y - 6.0f), ImVec2(c.x, c.y + 6.0f),
                                 ImColor(1.0f, 1.0f, 1.0f, 0.55f), 2.0f);
                    const char* emptyTitle = "НЕТ ОБЛОЖКИ";
                    const char* emptyHint = "выберите изображение ниже";
                    const ImVec2 titleSize = ImGui::CalcTextSize(emptyTitle);
                    const ImVec2 hintSize = ImGui::CalcTextSize(emptyHint);
                    cdl->AddText(ImVec2(c.x - titleSize.x * 0.5f, c.y + 62.0f),
                                 ImColor(0.64f, 0.70f, 0.82f, 0.95f), emptyTitle);
                    cdl->AddText(ImVec2(c.x - hintSize.x * 0.5f, c.y + 82.0f),
                                 ImColor(0.45f, 0.51f, 0.64f, 0.95f), emptyHint);
                }
                cdl->AddRect(imgMin, imgMax,
                             ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.12f), 16.0f, 0, 1.0f);

                ImGui::SetCursorPos(ImVec2(22.0f, 358.0f));
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1.0f, 1.0f, 1.0f, 0.04f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                      ImVec4(editorAccent.r, editorAccent.g, editorAccent.b, 0.14f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                                      ImVec4(editorAccent.r, editorAccent.g, editorAccent.b, 0.22f));
                ImGui::PushStyleColor(ImGuiCol_Text, editorInk(ImVec4(0.80f, 0.85f, 0.93f, 1.0f)));
                if (ImGui::Button("Выбрать изображение…", ImVec2(286.0f, 36.0f))) {
                    fileDialog = FileDialog::EditorCover;
                }
                ImGui::PopStyleColor(4);

                ImGui::SetCursorPos(ImVec2(22.0f, 404.0f));
                const bool canEmbedCover = !editorBusy && g_editorCoverTex != 0;
                if (!canEmbedCover) ImGui::BeginDisabled();
                ImGui::PushStyleColor(ImGuiCol_Button,
                                      ImVec4(editorAccent.r, editorAccent.g, editorAccent.b, 0.48f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                      ImVec4(editorAccent.r, editorAccent.g, editorAccent.b, 0.66f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                                      ImVec4(editorAccent.r * 0.72f, editorAccent.g * 0.72f,
                                             editorAccent.b * 0.72f, 0.38f));
                ImGui::PushStyleColor(ImGuiCol_Text, editorInk(ImVec4(1.0f, 1.0f, 1.0f, 1.0f)));
                if (ImGui::Button("Вшить обложку", ImVec2(286.0f, 38.0f))) {
                    startEditorCoverEmbed(g_trackEditorIndex, audio);
                    lastActiveTime = now;
                }
                ImGui::PopStyleColor(4);
                if (!canEmbedCover) ImGui::EndDisabled();
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();

            // ---------- Правая колонка: текст ----------
            const ImVec2 textCardMin(winPos.x + editorRightX, winPos.y + editorCardTop);
            const ImVec2 textCardMax(textCardMin.x + editorRightW, textCardMin.y + editorCardH);
            edl->AddRectFilled(textCardMin, textCardMax, ImColor(editorSurface(ImVec4(0.075f, 0.085f, 0.115f, 0.42f), ImVec4(1.0f, 1.0f, 1.0f, 0.62f))), 18.0f);
            edl->AddRect(textCardMin, textCardMax,
                         ImColor(editorAccent.r, editorAccent.g, editorAccent.b, 0.09f), 18.0f, 0, 1.0f);
            edl->AddLine(ImVec2(textCardMin.x + 14.0f, textCardMin.y + 1.2f),
                         ImVec2(textCardMax.x - 14.0f, textCardMin.y + 1.2f),
                         ImColor(1.0f, 1.0f, 1.0f, 0.03f), 1.0f);

            ImGui::SetCursorPos(ImVec2(editorRightX, editorCardTop));
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 18.0f);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::BeginChild("##EditorLyricsCol", ImVec2(editorRightW, editorCardH), false,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            {
                ImDrawList* cdl = ImGui::GetWindowDrawList();
                g_editorForegroundDrawLists.push_back(cdl);
                const ImVec2 cp = ImGui::GetWindowPos();
                const float innerW = editorRightW - 36.0f;

                drawEditorSectionIcon(cdl, ImVec2(cp.x + 18.0f, cp.y + 14.0f), false);
                ImGui::SetCursorPos(ImVec2(50.0f, 16.0f));
                if (g_fontMainBold) ImGui::PushFont(g_fontMainBold);
                ImGui::TextColored(editorInk(ImVec4(0.86f, 0.90f, 0.97f, 1.0f)), "ТЕКСТ ПЕСНИ");
                if (g_fontMainBold) ImGui::PopFont();
                ImGui::SetCursorPos(ImVec2(18.0f, 38.0f));
                ImGui::TextColored(editorMutedDim, "Genius / LRCLIB или готовый текст / LRC");

                ImGui::SetCursorPos(ImVec2(18.0f, 64.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 7.0f));
                ImGui::PushStyleColor(ImGuiCol_FrameBg, editorSurface(ImVec4(0.020f, 0.027f, 0.045f, 0.50f), ImVec4(0.83f, 0.86f, 0.90f, 0.62f)));
                ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(1.0f, 1.0f, 1.0f, 0.045f));
                ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(1.0f, 1.0f, 1.0f, 0.060f));
                ImGui::PushStyleColor(ImGuiCol_Border,
                                      ImVec4(editorAccent.r, editorAccent.g, editorAccent.b, 0.10f));
                ImGui::SetNextItemWidth(innerW - 126.0f);
                bool urlEnter = ImGui::InputTextWithHint(
                    "##EditorUrl", "https://genius.com/...   или   https://lrclib.net/...",
                    g_editorUrl, sizeof(g_editorUrl),
                    ImGuiInputTextFlags_EnterReturnsTrue);
                if (ImGui::BeginPopupContextItem("##EditorUrlCtx")) {
                    if (ImGui::MenuItem("Вставить ссылку (Ctrl+V)")) {
                        std::string clip = AppGetClipboardUtf8Clean();
                        if (!clip.empty()) {
                            strncpy_s(g_editorUrl, sizeof(g_editorUrl), clip.c_str(), _TRUNCATE);
                        }
                    }
                    if (g_editorUrl[0] != '\0' && ImGui::MenuItem("Очистить")) {
                        g_editorUrl[0] = '\0';
                    }
                    ImGui::EndPopup();
                }
                ImGui::PopStyleColor(4);
                ImGui::PopStyleVar();

                ImGui::SameLine(0.0f, 8.0f);
                const bool canFetchUrl = !editorBusy && g_editorUrl[0] != '\0';
                if (!canFetchUrl) ImGui::BeginDisabled();
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 7.0f));
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1.0f, 1.0f, 1.0f, 0.05f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                      ImVec4(editorAccent.r, editorAccent.g, editorAccent.b, 0.28f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                                      ImVec4(editorAccent.r, editorAccent.g, editorAccent.b, 0.42f));
                if (ImGui::Button("Загрузить##EditorFetchBtn", ImVec2(118.0f, 0.0f)) ||
                    (canFetchUrl && urlEnter)) {
                    startEditorUrlFetch(std::string(g_editorUrl), g_trackEditorIndex);
                    lastActiveTime = now;
                }
                ImGui::PopStyleColor(3);
                ImGui::PopStyleVar();
                if (!canFetchUrl) ImGui::EndDisabled();

                const bool fetchedSynced = !editorBusy &&
                    g_editorFetchedResult.status == LyricsStatus::FoundSynced &&
                    !g_editorFetchedDisplay.empty() &&
                    std::string(g_editorLyrics) == g_editorFetchedDisplay;
                ImGui::SetCursorPos(ImVec2(18.0f, 104.0f));
                if (fetchedSynced) {
                    ImGui::TextColored(ImVec4(0.42f, 0.86f, 0.62f, 1.0f),
                                       "Караоке-таймкоды найдены и сохранятся при вшивании");
                } else {
                    ImGui::TextColored(editorMutedDim,
                                       "Можно вставить чистый текст или LRC с таймкодами [mm:ss.xx]");
                }

                ImGui::SetCursorPos(ImVec2(18.0f, 128.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 10.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12.0f);
                ImGui::PushStyleColor(ImGuiCol_FrameBg, editorSurface(ImVec4(0.020f, 0.027f, 0.045f, 0.50f), ImVec4(0.83f, 0.86f, 0.90f, 0.62f)));
                ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(1.0f, 1.0f, 1.0f, 0.045f));
                ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(1.0f, 1.0f, 1.0f, 0.060f));
                ImGui::PushStyleColor(ImGuiCol_Border,
                                      ImVec4(editorAccent.r, editorAccent.g, editorAccent.b, 0.10f));
                ImGui::InputTextMultiline("##EditorLyricsText", g_editorLyrics,
                                          sizeof(g_editorLyrics),
                                          ImVec2(innerW, 266.0f),
                                          ImGuiInputTextFlags_AllowTabInput);
                const ImVec2 textAreaMin = ImGui::GetItemRectMin();
                const bool textAreaActive = ImGui::IsItemActive();
                ImGui::PopStyleColor(4);
                ImGui::PopStyleVar(2);

                if (g_editorLyrics[0] == '\0' && !textAreaActive) {
                    cdl->AddText(ImVec2(textAreaMin.x + 12.0f, textAreaMin.y + 10.0f),
                                 ImColor(editorInk(ImVec4(0.50f, 0.56f, 0.69f, 0.60f))),
                                 "Вставьте текст песни сюда…");
                    cdl->AddText(ImVec2(textAreaMin.x + 12.0f, textAreaMin.y + 30.0f),
                                 ImColor(editorInk(ImVec4(0.42f, 0.48f, 0.61f, 0.55f))),
                                 "Обычный текст или LRC с таймкодами");
                }

                ImGui::SetCursorPos(ImVec2(18.0f, 408.0f));
                const bool hasLyricsText = std::string(g_editorLyrics).find_first_not_of(" \t\r\n") != std::string::npos;
                const bool canEmbedLyrics = !editorBusy && hasLyricsText;
                if (!canEmbedLyrics) ImGui::BeginDisabled();
                ImGui::PushStyleColor(ImGuiCol_Button,
                                      ImVec4(editorAccent.r, editorAccent.g, editorAccent.b, 0.48f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                      ImVec4(editorAccent.r, editorAccent.g, editorAccent.b, 0.66f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                                      ImVec4(editorAccent.r * 0.72f, editorAccent.g * 0.72f,
                                             editorAccent.b * 0.72f, 0.38f));
                ImGui::PushStyleColor(ImGuiCol_Text, editorInk(ImVec4(1.0f, 1.0f, 1.0f, 1.0f)));
                if (ImGui::Button("Вшить текст", ImVec2(200.0f, 38.0f))) {
                    startEditorLyricsEmbed(g_trackEditorIndex, audio);
                    lastActiveTime = now;
                }
                ImGui::PopStyleColor(4);
                if (!canEmbedLyrics) ImGui::EndDisabled();

                ImGui::SetCursorPos(ImVec2(editorRightW - 110.0f, 408.0f));
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1.0f, 1.0f, 1.0f, 0.04f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                      ImVec4(editorAccent.r, editorAccent.g, editorAccent.b, 0.14f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                                      ImVec4(editorAccent.r, editorAccent.g, editorAccent.b, 0.22f));
                ImGui::PushStyleColor(ImGuiCol_Text, editorInk(ImVec4(0.80f, 0.85f, 0.93f, 1.0f)));
                if (ImGui::Button("Очистить", ImVec2(92.0f, 38.0f))) {
                    g_editorLyrics[0] = '\0';
                    g_editorFetchedDisplay.clear();
                    g_editorFetchedResult = LyricsResult{};
                    setEditorStatusLocked("Поле текста очищено", true);
                }
                ImGui::PopStyleColor(4);

                cdl->AddText(ImVec2(cp.x + 318.0f - ImGui::CalcTextSize("в тег файла").x * 0.5f, cp.y + 420.0f),
                             ImColor(editorInk(ImVec4(0.44f, 0.50f, 0.62f, 0.60f))),
                             "в тег файла");
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();

            if (g_editorClosing && g_editorAnim <= 0.01f) {
                editorFinishedClosing = true;
                ImGui::CloseCurrentPopup();
            }

            ImGui::EndPopup();

        }
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(5);


        syncSmtcPlaybackState(audio);

        // UI actions can start animations after the scene has been drawn.
        FrameRate frameRate = FrameRate::Paused;
        const bool caseBobbing = !g_showTrackEditor && renderer.hasVisiblePlayingCase();
        if (isActivelyAnimating || caseBobbing || now - lastActiveTime < 0.75 || fileDialog != FileDialog::None) {
            frameRate = FrameRate::Active;
        } else if (g_lyricsInspectMode || g_showSettingsWindow || g_showTrackEditor ||
                   g_showYmAuthModal || io.WantTextInput || now < g_noticeUntil) {
            frameRate = FrameRate::Panel;
        } else if (audio.isPlaying() || !g_pendingPlayback.path.empty() || visibleTexturesPending ||
                   yandexSearchPending || g_yandexThumbnails.hasPendingWork()) {
            frameRate = FrameRate::Standard;
        }
        renderDebugOverlay(frameRate, currentThemeAccent, w, h);

        // Красивое размытие фона под редактором вместо стандартного затемнения.
        // Сначала выясняем, получится ли подготовить blur-текстуры, чтобы не
        // оставить фон без затемнения и без размытия.
        const bool editorGlassActive = g_showTrackEditor && !g_editorForegroundDrawLists.empty() &&
                                       g_screenBlur.ensure(w, h);
        ImVec4 savedModalDim = ImGui::GetStyle().Colors[ImGuiCol_ModalWindowDimBg];
        if (editorGlassActive) {
            ImGui::GetStyle().Colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        }

        ImGui::Render();
        ImGui::GetStyle().Colors[ImGuiCol_ModalWindowDimBg] = savedModalDim;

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
                    ImGui_ImplOpenGL3_RenderDrawData(&backgroundData);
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
                        ImGui_ImplOpenGL3_RenderDrawData(&backgroundData);
                    }
                    g_screenBlur.capture();
                    g_screenBlur.reusable = stableBackdrop && !g_editorClosing;
                    g_screenBlur.activeTrack = g_activePlayingTrack;
                    g_screenBlur.playing = audio.isPlaying();
                }
                g_screenBlur.present();
                if (foregroundData.CmdListsCount > 0) {
                    ImGui_ImplOpenGL3_RenderDrawData(&foregroundData);
                }
            }
        } else {
            if (reuseBackdrop) renderShelf();
            g_screenBlur.reusable = false;
            ImGui_ImplOpenGL3_RenderDrawData(mainDrawData);
        }

        if (editorFinishedClosing) {
            g_showTrackEditor = false;
            g_editorClosing = false;
            g_editorAnim = 0.0f;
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
