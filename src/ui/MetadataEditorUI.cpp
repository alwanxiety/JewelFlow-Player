#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <propkey.h>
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
#include <atomic>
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
#include "ApplicationState.hpp"
#include "ShelfSystem.hpp"
#include "ui/UIComponents.hpp"


#include "MetadataEditorUI.hpp"
#include "LrcUtils.hpp"

namespace fs = std::filesystem;

extern std::vector<TrackData> g_playlist;
extern std::unordered_map<std::wstring, int> g_trackPaths;
extern int g_activePlayingTrack;
extern int g_selectedTrack;
extern PendingPlayback g_pendingPlayback;
extern bool g_searchDirty;
extern LyricsFetcher& g_lyricsFetcher;
extern CoverTextureCache g_coverTextures;
bool requestTrackPlayback(int trackIdx, AudioEngine& audio, bool startPaused = false, bool useCrossfade = true, float seekSeconds = 0.0f, bool stopOnFailure = false);
void stopPlayback(AudioEngine& audio, bool keepDuration = false);
void invalidateTrackBadge(int idx);

// ------------------ РЕДАКТОР ТРЕКА (ОБЛОЖКА / ТЕКСТ) ------------------
bool g_showTrackEditor = false;
int g_trackEditorIndex = -1;
int g_trackEditorVkIndex = -1;
std::string g_trackEditorVkId;
int g_trackEditorVkAccount = 0;
char g_editorUrl[2048] = {0};
std::string g_editorLyrics;
std::wstring g_editorCoverPath;
GLuint g_editorCoverTex = 0;
int g_editorCoverW = 0;
int g_editorCoverH = 0;
std::mutex g_editorMutex;
bool g_editorBusy = false;
bool g_editorStatusOk = true;
std::string g_editorStatus;
bool g_editorFetchDone = false;
std::vector<ImDrawList*> g_editorForegroundDrawLists;
std::string g_editorFetchedLyrics;
LyricsResult g_editorFetchedResult;
LyricsResult g_editorFetchedResultPending;
std::thread g_editorFetchThread;
std::vector<std::thread> g_editorRetiredFetchThreads;
bool g_editorCoverApplyPending = false;
std::wstring g_editorCoverApplyPath;
int g_editorCoverApplyIndex = -1;
std::wstring g_editorCoverApplyTrackPath;
int g_editorFetchDoneTrack = -1;
std::string g_editorFetchedDisplay;
bool g_editorLyricsApplyPending = false;
int g_editorLyricsApplyIndex = -1;
std::wstring g_editorLyricsApplyTrackPath;
bool g_editorLyricsApplyHasText = false;
// Плавное появление/исчезновение окна редактора.
float g_editorAnim = 0.0f;
bool g_editorClosing = false;
ImVec2 g_editorOriginMin(0.0f, 0.0f);
ImVec2 g_editorOriginMax(0.0f, 0.0f);
// Временная остановка воспроизведения на время записи тегов: файл нельзя
// заменить, пока плеер держит его открытым. После записи вернём трек и позицию.
bool g_editorResumePending = false;
int g_editorResumeTrack = -1;
float g_editorResumePos = 0.0f;
bool g_editorResumePaused = false;
std::wstring g_editorWritePath;
std::function<void()> g_editorWriteJob;
static std::atomic<uint64_t> g_editorOpenGeneration{0};
static std::atomic<uint64_t> g_editorFetchGeneration{0};
static LyricsResult g_editorInitialLyricsResult;
static std::string g_editorInitialLyricsText;
static LyricsResult g_editorLyricsApplyResult;
static std::wstring g_editorResumePath;


void setEditorStatusLocked(const std::string& text, bool ok) {
    std::lock_guard<std::mutex> lock(g_editorMutex);
    g_editorStatus = text;
    g_editorStatusOk = ok;
}

void clearEditorCoverPreview() {
    g_editorCoverTex = 0;
    g_editorCoverPath.clear();
    g_editorCoverW = 0;
    g_editorCoverH = 0;
}

void loadEditorCoverPreview(const std::wstring& path) {
    clearEditorCoverPreview();
    std::error_code ec;
    if (path.empty() || !fs::exists(path, ec)) return;
    g_editorCoverPath = path;
}

std::wstring chooseEditorImageFile(HWND hwnd) {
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

std::wstring chooseVkSessionFile(HWND hwnd) {
    wchar_t buf[32768] = {0};
    OPENFILENAMEW ofn = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"Файл сессии VK (*.dat)\0*.dat\0Все файлы (*.*)\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = sizeof(buf) / sizeof(wchar_t);
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    ofn.lpstrTitle = L"Выберите файл сессии VK (session.dat)";
    if (GetOpenFileNameW(&ofn)) return std::wstring(buf);
    return L"";
}

std::wstring g_editorLyricsToRead;
std::future<std::string> g_editorEmbeddedRead;
uint64_t g_editorReadGeneration = 0;
uint64_t g_editorReadingGeneration = 0;

char g_editorTitle[1024]{};
char g_editorArtist[1024]{};
std::optional<std::tuple<std::wstring, std::string, std::string>> g_editorMetadataApplied;

static std::string readEditorSidecarLyrics(const std::wstring& audioPath) {
    if (audioPath.empty()) return {};
    std::error_code ec;
    fs::path lrcPath(audioPath);
    lrcPath.replace_extension(L".lrc");
    if (!fs::is_regular_file(lrcPath, ec)) return {};
    std::ifstream in(lrcPath, std::ios::binary);
    if (!in.is_open()) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static int findLocalTrackIndexForVkId(const std::string& id) {
    if (id.empty()) return -1;
    const auto check = [&](int idx) {
        if (idx < 0 || idx >= static_cast<int>(g_playlist.size())) return false;
        const std::string stem = MetadataParser::wideToUtf8(
            fs::path(g_playlist[idx].widePath).stem().wstring());
        return stem == id;
    };
    auto it = g_yandexTrackIndices.find(id);
    if (it != g_yandexTrackIndices.end() && check(it->second)) return it->second;
    for (int i = 0; i < static_cast<int>(g_playlist.size()); ++i) {
        if (check(i)) return i;
    }
    return -1;
}

void openTrackEditor(int idx) {
    if (idx < 0 || idx >= static_cast<int>(g_playlist.size())) return;
    {
        std::lock_guard<std::mutex> lock(g_editorMutex);
        g_trackEditorIndex = idx;
        g_trackEditorVkIndex = -1;
        g_trackEditorVkId.clear();
        g_trackEditorVkAccount = 0;
        ++g_editorOpenGeneration;
        ++g_editorFetchGeneration;
        g_editorInitialLyricsResult = LyricsResult{};
        g_editorInitialLyricsText.clear();
        g_editorLyricsApplyResult = LyricsResult{};
    }
    g_editorUrl[0] = '\0';

    const auto& tr = g_playlist[idx];
    strncpy_s(g_editorTitle, sizeof(g_editorTitle), tr.title.c_str(), _TRUNCATE);
    strncpy_s(g_editorArtist, sizeof(g_editorArtist), tr.artist.c_str(), _TRUNCATE);
    std::string current;
    ++g_editorReadGeneration;
    g_editorLyricsToRead.clear();
    const auto cached = g_lyricsFetcher.getLyrics(tr.widePath);
    if (cached && (cached->status == LyricsStatus::FoundSynced || cached->status == LyricsStatus::FoundPlain)) {
        current = cached->plainText;
        g_editorInitialLyricsResult = *cached;
        g_editorInitialLyricsText = current;
    }
    if (current.empty()) {
        LyricsResult diskResult;
        if (LyricsFetcher::loadFromDiskCache(tr.widePath, diskResult) &&
            (diskResult.status == LyricsStatus::FoundSynced || diskResult.status == LyricsStatus::FoundPlain)) {
            current = diskResult.plainText;
            g_editorInitialLyricsResult = diskResult;
            g_editorInitialLyricsText = current;
        }
    }
    if (current.empty()) {
        std::string sidecar = readEditorSidecarLyrics(tr.widePath);
        if (!sidecar.empty()) {
            current = sidecar;
            LyricsResult parsed = LyricsFetcher::parseRawLyrics(sidecar, "LOCAL LRC");
            if (parsed.status == LyricsStatus::FoundSynced || parsed.status == LyricsStatus::FoundPlain) {
                g_editorInitialLyricsResult = std::move(parsed);
                g_editorInitialLyricsText = current;
            }
        }
    }
    g_editorLyrics = current;
    std::error_code fileEc;
    const bool localFileExists = fs::is_regular_file(tr.widePath, fileEc);
    if (g_editorLyrics.empty() && (tr.hasEmbeddedLyrics || localFileExists)) {
        g_editorLyricsToRead = tr.widePath;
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

static int editorVkAccountId() {
    const int shelfAccount = ShelfSystem::vkAccountId();
    if (shelfAccount > 0) return shelfAccount;
    return YandexMusicManager::instance().getVkAccountId();
}

int resolveVkEditorTrackIndex() {
    if (g_trackEditorIndex >= 0 || g_trackEditorVkId.empty()) {
        g_trackEditorVkIndex = -1;
        return -1;
    }
    const int shelfAccount = ShelfSystem::vkAccountId();
    if (g_trackEditorVkAccount > 0 && shelfAccount > 0 && shelfAccount != g_trackEditorVkAccount) {
        g_trackEditorVkIndex = -1;
        return -1;
    }
    const int managerAccount = YandexMusicManager::instance().getVkAccountId();
    if (g_trackEditorVkAccount > 0 && managerAccount > 0 && managerAccount != g_trackEditorVkAccount) {
        g_trackEditorVkIndex = -1;
        return -1;
    }
    const int idx = ShelfSystem::vkIndexForId(g_trackEditorVkId);
    auto& tracks = ShelfSystem::vkTracks();
    if (idx >= 0 && idx < static_cast<int>(tracks.size()) &&
        tracks[idx].id == g_trackEditorVkId) {
        g_trackEditorVkIndex = idx;
        return idx;
    }
    g_trackEditorVkIndex = -1;
    return -1;
}

bool isVkEditorVirtual() {
    return g_trackEditorIndex < 0 && !g_trackEditorVkId.empty();
}

void openVkTrackEditor(int vkIndex) {
    auto& tracks = ShelfSystem::vkTracks();
    if (vkIndex < 0 || vkIndex >= static_cast<int>(tracks.size())) return;
    const std::string id = tracks[vkIndex].id;
    const int localIndex = findLocalTrackIndexForVkId(id);
    if (localIndex >= 0) {
        openTrackEditor(localIndex);
        if (g_editorCoverPath.empty()) {
            const std::wstring cachedCover = ShelfSystem::vkLocalCoverPath(vkIndex);
            if (!cachedCover.empty()) loadEditorCoverPreview(cachedCover);
        }
        return;
    }
    const std::string title = tracks[vkIndex].title;
    const std::string artist = tracks[vkIndex].artist;
    const int account = editorVkAccountId();
    {
        std::lock_guard<std::mutex> lock(g_editorMutex);
        g_trackEditorIndex = -1;
        g_trackEditorVkIndex = vkIndex;
        g_trackEditorVkId = id;
        g_trackEditorVkAccount = account;
        ++g_editorOpenGeneration;
        ++g_editorFetchGeneration;
        g_editorInitialLyricsResult = LyricsResult{};
        g_editorInitialLyricsText.clear();
        g_editorLyricsApplyResult = LyricsResult{};
        g_editorFetchDone = false;
        g_editorFetchDoneTrack = -1;
        g_editorFetchedResult = LyricsResult{};
        g_editorFetchedResultPending = LyricsResult{};
        g_editorCoverApplyPending = false;
        g_editorCoverApplyTrackPath.clear();
        g_editorLyricsApplyPending = false;
        g_editorLyricsApplyTrackPath.clear();
    }
    g_editorUrl[0] = '\0';
    strncpy_s(g_editorTitle, sizeof(g_editorTitle), title.c_str(), _TRUNCATE);
    strncpy_s(g_editorArtist, sizeof(g_editorArtist), artist.c_str(), _TRUNCATE);
    ++g_editorReadGeneration;
    g_editorLyricsToRead.clear();
    g_editorLyrics.clear();
    g_editorFetchedDisplay.clear();
    loadEditorCoverPreview(ShelfSystem::vkLocalCoverPath(vkIndex));
    {
        std::lock_guard<std::mutex> lock(g_editorMutex);
        g_editorBusy = false;
        g_editorStatus = "Трек не скачан — можно изменить название и исполнителя";
        g_editorStatusOk = true;
    }
    g_editorClosing = false;
    g_editorAnim = 0.0f;
    g_showTrackEditor = true;
}

bool saveEditorVkTrackNames() {
    if (!isVkEditorVirtual()) return false;
    const int vkIndex = resolveVkEditorTrackIndex();
    if (vkIndex < 0) {
        const int currentAccount = editorVkAccountId();
        const bool accountChanged = g_trackEditorVkAccount > 0 && currentAccount > 0 &&
                                    currentAccount != g_trackEditorVkAccount;
        setEditorStatusLocked(accountChanged
            ? "Аккаунт VK изменён — трек недоступен для редактирования"
            : "Трек удалён из библиотеки VK", false);
        return false;
    }
    const std::string title(g_editorTitle);
    const std::string artist(g_editorArtist);
    if (title.find_first_not_of(" \t") == std::string::npos ||
        artist.find_first_not_of(" \t") == std::string::npos) {
        setEditorStatusLocked("Название и исполнитель не могут быть пустыми", false);
        return false;
    }
    if (!ShelfSystem::updateVkTrackMetadataById(g_trackEditorVkId, g_trackEditorVkAccount,
                                                title, artist)) {
        setEditorStatusLocked("Не удалось сохранить трек — он больше недоступен", false);
        return false;
    }
    setEditorStatusLocked("Название и исполнитель сохранены", true);
    return true;
}

// Переводит найденный караоке-результат в обычный LRC для вшивания в теги.
std::string serializeLyricsLrc(const LyricsResult& result) {
    if (result.status != LyricsStatus::FoundSynced) return result.plainText;
    std::ostringstream out;
    out << "[re:JewelFlow]\n";
    for (const auto& line : result.lines) {
        out << LrcUtils::formatTimestamp(line.timeSec) << line.text << "\n";
    }
    for (const auto& line : result.untimedLines) {
        out << line << "\n";
    }
    return out.str();
}

namespace {
int editorLyricsResizeCallback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* text = static_cast<std::string*>(data->UserData);
        text->resize(data->BufTextLen);
        data->Buf = text->data();
    }
    return 0;
}
}

bool InputEditorLyricsMultiline(const char* label, std::string& text, const ImVec2& size,
                                ImGuiInputTextFlags flags) {
    text.reserve(text.size() + 64);
    return ImGui::InputTextMultiline(label, text.data(), text.capacity() + 1, size,
                                     flags | ImGuiInputTextFlags_CallbackResize,
                                     &editorLyricsResizeCallback, &text);
}

static void markEditorResumeIfInterrupted(int trackIdx, const std::wstring& path) {
    if (g_editorResumeTrack == trackIdx && g_editorResumePath == path) {
        g_editorResumePending = true;
    }
}

void cleanupEditorThreads() {
    if (g_editorFetchThread.joinable()) g_editorFetchThread.join();
    for (auto& thread : g_editorRetiredFetchThreads) {
        if (thread.joinable()) thread.join();
    }
    g_editorRetiredFetchThreads.clear();
}

void startEditorUrlFetch(const std::string& url, int trackIdx) {
    if (url.empty()) {
        setEditorStatusLocked("Вставьте ссылку на страницу с текстом", false);
        return;
    }
    if (g_editorFetchThread.joinable()) {
        g_editorRetiredFetchThreads.push_back(std::move(g_editorFetchThread));
    }
    const uint64_t requestGeneration = g_editorFetchGeneration.fetch_add(1) + 1;
    const uint64_t openGeneration = g_editorOpenGeneration.load();
    {
        std::lock_guard<std::mutex> lock(g_editorMutex);
        g_editorBusy = true;
        g_editorStatusOk = true;
        g_editorStatus = "Загружаю и разбираю текст по ссылке…";
    }
    g_editorFetchThread = std::thread([url, trackIdx, requestGeneration, openGeneration]() {
        LyricsResult result;
        std::string error;
        const bool ok = LyricsFetcher::fetchLyricsFromUrl(url, result, error);
        std::lock_guard<std::mutex> lock(g_editorMutex);
        if (requestGeneration != g_editorFetchGeneration.load() ||
            openGeneration != g_editorOpenGeneration.load() ||
            trackIdx != g_trackEditorIndex) {
            return;
        }
        g_editorBusy = false;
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

void stopPlaybackForEditorTagging(int trackIdx, AudioEngine& audio) {
    const auto& path = g_playlist[trackIdx].widePath;
    g_editorWritePath = path;
    g_editorResumePending = false;
    g_editorResumeTrack = -1;
    g_editorResumePath.clear();
    if (g_pendingPlayback.path == path) {
        g_pendingPlayback = {};
        audio.cancelPendingFile();
    }
    if (trackIdx != g_activePlayingTrack || !audio.isLoaded()) return;
    g_editorResumePath = path;
    g_editorResumeTrack = trackIdx;
    g_editorResumePos = audio.getPlaybackPosition();
    g_editorResumePaused = !audio.isPlaying();
    stopPlayback(audio);
    g_activePlayingTrack = -1;
    g_selectedTrack = trackIdx;
}

void saveEditorTrackNames(int index, AudioEngine& audio) {
    const std::wstring path = g_playlist[index].widePath;
    const std::string title = g_editorTitle;
    const std::string artist = g_editorArtist;
    {
        std::lock_guard lock(g_editorMutex);
        g_editorBusy = true;
        g_editorStatus = "Сохраняю название и исполнителя…";
    }
    stopPlaybackForEditorTagging(index, audio);
    g_editorWriteJob = [path, title, artist, index] {
        YandexMusicManager::instance().tagLocalFileAsync(path, {}, {},
            [path, title, artist, index](bool ok, const std::string& message) {
                std::lock_guard lock(g_editorMutex);
                g_editorBusy = false;
                g_editorStatusOk = ok;
                markEditorResumeIfInterrupted(index, path);
                g_editorStatus = ok ? "Название и исполнитель сохранены" : message;
                if (ok) g_editorMetadataApplied.emplace(path, title, artist);
            }, title, artist);
    };
}

void startEditorCoverEmbed(int trackIdx, AudioEngine& audio) {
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
            markEditorResumeIfInterrupted(trackIdx, audioPath);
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

void startEditorLyricsEmbed(int trackIdx, AudioEngine& audio) {
    if (trackIdx < 0 || trackIdx >= static_cast<int>(g_playlist.size())) return;
    std::string text = g_editorLyrics;
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) {
        setEditorStatusLocked("Текст песни пуст", false);
        return;
    }

    auto& tr = g_playlist[trackIdx];
    LyricsResult result;
    const bool unchangedInitial =
        !g_editorInitialLyricsText.empty() && text == g_editorInitialLyricsText &&
        (g_editorInitialLyricsResult.status == LyricsStatus::FoundSynced ||
         g_editorInitialLyricsResult.status == LyricsStatus::FoundPlain);
    const bool useFetched =
        (g_editorFetchedResult.status == LyricsStatus::FoundSynced ||
         g_editorFetchedResult.status == LyricsStatus::FoundPlain) &&
        !g_editorFetchedDisplay.empty() &&
        text == g_editorFetchedDisplay;
    if (unchangedInitial) {
        result = g_editorInitialLyricsResult;
    } else if (useFetched) {
        result = g_editorFetchedResult;
    } else {
        LyricsResult existing;
        bool hasExisting = false;
        if (auto snap = g_lyricsFetcher.getLyrics(tr.widePath);
            snap && (snap->status == LyricsStatus::FoundSynced || snap->status == LyricsStatus::FoundPlain)) {
            existing = *snap;
            hasExisting = true;
        } else if (LyricsFetcher::loadFromDiskCache(tr.widePath, existing) &&
                   (existing.status == LyricsStatus::FoundSynced || existing.status == LyricsStatus::FoundPlain)) {
            hasExisting = true;
        }
        if (hasExisting && existing.plainText == text &&
            (!existing.geniusSongId.empty() || !existing.annotations.empty() || existing.status == LyricsStatus::FoundSynced)) {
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
        out.flush();
        const bool writeOk = out.good();
        out.close();
        if (!writeOk) {
            std::error_code removeEc;
            fs::remove(tempPath, removeEc);
            setEditorStatusLocked("Failed to write lyrics file", false);
            return;
        }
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
    g_editorWriteJob = [trackIdx, tempWide, audioPath, embedText, result] {
        YandexMusicManager::instance().tagLocalFileAsync(
        audioPath, L"", tempWide,
        [trackIdx, tempWide, audioPath, embedText, result](bool ok, const std::string& message) {
            std::error_code removeEc;
            fs::remove(fs::path(tempWide), removeEc);
            std::lock_guard<std::mutex> lock(g_editorMutex);
            g_editorBusy = false;
            g_editorStatusOk = ok;
            markEditorResumeIfInterrupted(trackIdx, audioPath);
            if (ok) {
                g_editorLyricsApplyPending = true;
                g_editorLyricsApplyIndex = trackIdx;
                g_editorLyricsApplyTrackPath = audioPath;
                g_editorLyricsApplyHasText = !embedText.empty();
                g_editorLyricsApplyResult = result;
                g_editorStatus = "Текст вшит в метаданные";
            } else {
                g_editorStatus = "Не удалось вшить текст: " +
                                 (message.empty() ? std::string("нет ответа от моста") : message);
            }
            });
    };
}

// Применяет результаты фоновых задач редактора в главном потоке (OpenGL + UI).
void processEditorJobs(AudioEngine& audio) {
    if (g_editorEmbeddedRead.valid() &&
        g_editorEmbeddedRead.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            const auto text = g_editorEmbeddedRead.get();
            if (g_showTrackEditor && g_editorReadingGeneration == g_editorReadGeneration &&
                g_editorLyrics.empty() && g_editorFetchedDisplay.empty()) {
                g_editorLyrics = text;
                if (!text.empty()) {
                    LyricsResult parsed = LyricsFetcher::parseRawLyrics(text, "AUDIO TAG");
                    if (parsed.status == LyricsStatus::FoundSynced ||
                        parsed.status == LyricsStatus::FoundPlain) {
                        g_editorInitialLyricsResult = std::move(parsed);
                        g_editorInitialLyricsText = g_editorLyrics;
                    }
                }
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
        g_editorLyrics = fetchedText;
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
            ShelfSystem::syncVkMetadataFromLocalTrack(index);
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
        ShelfSystem::syncVkCoverFromLocalTrack(coverIdx, coverPath);

        if (coverIdx == g_activePlayingTrack) {
            SmtcManager::instance().updateTrack(tr.title, tr.artist, tr.album, tr.coverImagePath);
        }
        if (coverIdx == g_trackEditorIndex) {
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
        if (g_editorLyricsApplyResult.status == LyricsStatus::FoundSynced ||
            g_editorLyricsApplyResult.status == LyricsStatus::FoundPlain) {
            g_lyricsFetcher.setManualLyrics(lyricsAudioPath, g_editorLyricsApplyResult);
        }
        g_editorLyricsApplyResult = LyricsResult{};
        g_playlist[lyricsIdx].hasEmbeddedLyrics = hasEmbeddedLyrics;
    }

    bool resumePlayback = false;
    std::wstring resumePath;
    float resumePos = 0.0f;
    bool resumePaused = false;
    {
        std::lock_guard<std::mutex> lock(g_editorMutex);
        if (g_editorResumePending) {
            resumePlayback = true;
            resumePath = g_editorResumePath;
            resumePos = g_editorResumePos;
            resumePaused = g_editorResumePaused;
            g_editorResumePending = false;
            g_editorResumeTrack = -1;
            g_editorResumePath.clear();
        }
    }
    if (resumePlayback && !resumePath.empty() &&
        g_activePlayingTrack == -1 && g_pendingPlayback.path.empty()) {
        const auto foundResume = g_trackPaths.find(resumePath);
        if (foundResume != g_trackPaths.end() && foundResume->second >= 0 &&
            foundResume->second < static_cast<int>(g_playlist.size()) &&
            g_playlist[foundResume->second].widePath == resumePath) {
            requestTrackPlayback(foundResume->second, audio, resumePaused, false, resumePos);
        }
    }
}
