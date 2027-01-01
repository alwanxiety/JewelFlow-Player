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
#include <thread>
#include <mutex>
#include <condition_variable>
#include <future>
#include <stdexcept>
#include <utility>

#include "AudioEngine.hpp"
#include "Animation.hpp"
#include "Metadata.hpp"
#include <chrono>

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
#include "ui/UIComponents.hpp"
#include "ui/MetadataEditorUI.hpp"
#include "ui/LyricsUI.hpp"
#include "ui/SettingsUI.hpp"
#include "ui/SearchUI.hpp"
#include "ui/PlayerUI.hpp"

#include "LibraryController.hpp"
#include "StoragePaths.hpp"
#include "ShelfSystem.hpp"

namespace fs = std::filesystem;

extern std::vector<TrackData> g_playlist;
extern std::vector<float> g_hoverWeights;
extern std::vector<int> g_visibleIndices;
extern std::deque<std::wstring> g_pendingLoadQueue;
extern std::unordered_map<std::wstring, int> g_trackPaths;
extern std::unordered_map<std::string, int> g_yandexTrackIndices;
extern std::unordered_map<std::wstring, YmCompletedDownload> g_waitingDownloads;
extern std::unordered_map<std::string, ImVec2> g_downloadOrigins;
extern std::vector<DownloadArrival> g_downloadArrivals;
extern LibraryLoader g_libraryLoader;
extern PlaylistWriter g_playlistWriter;
extern double g_playlistSaveAt;
extern CoverTextureCache g_coverTextures;
extern std::deque<int> g_texOrder;
extern uint64_t g_badgeRevision;
extern std::vector<uint8_t> g_texTracked;
extern std::vector<uint32_t> g_keepStamp;
extern uint32_t g_keepGen;
extern int g_pendingRestoreTrack;
extern std::wstring g_pendingRestorePath;
extern bool g_hasSavedTrackPath;
extern bool g_searchDirty;
extern float g_shelfScroll;
extern char g_searchQuery[256];
extern std::string g_lastSearchQuery;
extern std::wstring g_localSearchKey;
extern SearchSource g_searchSource;
extern SearchSource g_lastSearchSource;
extern int g_activePlayingTrack;
extern bool g_sortShelfByArtist;
extern PendingPlayback g_pendingPlayback;
extern CoverFetcher& g_coverFetcher;

bool requestTrackPlayback(int trackIdx, AudioEngine& audio, bool startPaused = false, bool useCrossfade = true, float seekSeconds = 0.0f, bool stopOnFailure = false);
void focusTrackOnShelf(int trackIdx, const std::vector<int>& visibleIndices);
void notifyPlaybackLibraryChanged();
void notifyPlaybackNavigationChanged();

fs::path getExeDir() {
    const std::wstring exeDir = StoragePaths::getExecutableDir();
    if (!exeDir.empty()) return fs::path(exeDir);
    return fs::current_path();
}

static fs::path getSavedPlaylistPath() {
    return fs::path(StoragePaths::layout().playlistFile);
}

static std::unordered_set<std::wstring> g_savedPlaylistPaths;
static std::unordered_set<std::wstring> g_missingSavedPlaylistPaths;
static std::vector<std::wstring> g_savedPlaylistOrder;

void forgetSavedPlaylistPath(const std::wstring& path) {
    g_savedPlaylistPaths.erase(path);
    g_missingSavedPlaylistPaths.erase(path);
}

void savePlaylistToDisk() {
    std::vector<std::wstring> current;
    current.reserve(g_playlist.size() + g_pendingLoadQueue.size());
    std::unordered_set<std::wstring> currentSet;
    for (const auto& t : g_playlist) {
        if (currentSet.insert(t.widePath).second) current.push_back(t.widePath);
    }
    for (const auto& wp : g_pendingLoadQueue) {
        const auto known = g_trackPaths.find(wp);
        if (known == g_trackPaths.end() || known->second >= 0) continue;
        if (currentSet.insert(wp).second) current.push_back(wp);
    }
    std::vector<std::wstring> paths;
    paths.reserve(current.size() + g_missingSavedPlaylistPaths.size());
    std::unordered_set<std::wstring> written;
    if (!g_missingSavedPlaylistPaths.empty() && !g_savedPlaylistOrder.empty()) {
        for (const auto& saved : g_savedPlaylistOrder) {
            if ((currentSet.contains(saved) || g_missingSavedPlaylistPaths.contains(saved)) &&
                written.insert(saved).second) {
                paths.push_back(saved);
            }
        }
    }
    for (const auto& wp : current) {
        if (written.insert(wp).second) paths.push_back(wp);
    }
    for (const auto& wp : g_missingSavedPlaylistPaths) {
        if (written.insert(wp).second) paths.push_back(wp);
    }
    g_savedPlaylistOrder = paths;
    g_playlistWriter.save(getSavedPlaylistPath(), std::move(paths));
    g_playlistSaveAt = 0.0;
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
    } else if (filename.starts_with(L"vk_") && dot != std::wstring_view::npos && dot > 3) {
        g_yandexTrackIndices.try_emplace(MetadataParser::wideToUtf8(std::wstring(filename.substr(0, dot))), index);
    }
}

void reindexPlaylist() {
    g_yandexTrackIndices.clear();
    for (size_t i = 0; i < g_playlist.size(); ++i) indexTrack(g_playlist[i], static_cast<int>(i));
}

static void appendTrack(TrackData track) {
    const int index = static_cast<int>(g_playlist.size());
    indexTrack(track, index);
    if (!track.hasRealCover) {
        track.accentColor = MetadataParser::fallbackAccent(index);
        if (!ShelfSystem::startupCacheOnly()) {
            g_coverFetcher.requestCover(track.widePath, track.artist, track.title, track.album);
        }
    }
    bool visibleAdded = false;
    if (!g_sortShelfByArtist && !g_searchDirty && (ShelfSystem::localShelfSearchIsOnline() ||
                          track.searchKeyLower.find(g_localSearchKey) != std::wstring::npos)) {
        g_visibleIndices.push_back(index);
        visibleAdded = true;
    }
    g_playlist.push_back(std::move(track));
    g_trackVisibleSlot.resize(g_playlist.size(), -1);
    if (visibleAdded) {
        g_trackVisibleSlot[index] = static_cast<int>(g_visibleIndices.size()) - 1;
    }
    if (g_sortShelfByArtist) g_searchDirty = true;
    g_hoverWeights.push_back(0.0f);
    g_texTracked.push_back(0);
}

void invalidateTrackBadge(int idx) {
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
        completed.swap(m_pendingUploads);
        bool busy = false;
        {
            std::lock_guard lock(m_mutex);
            busy = m_busy;
            if (!busy) {
                for (auto& job : m_completed) completed.push_back(std::move(job));
                m_completed.clear();
            }
        }
        std::vector<Job> leftover;
        auto& budget = sharedUploadBudget();
        for (auto& job : completed) {
            if (std::find(wanted.begin(), wanted.end(), job.index) == wanted.end()) continue;
            if (job.index < 0 || job.index >= static_cast<int>(g_playlist.size())) continue;
            auto& track = g_playlist[job.index];
            if (track.badgeTex || track.widePath != job.path ||
                track.artist != job.artist || track.title != job.title) continue;
            if (!budget.canUpload()) {
                leftover.push_back(std::move(job));
                continue;
            }
            const auto uploadStarted = std::chrono::steady_clock::now();
            const GLuint tex = MetadataParser::uploadCoverBadge(job.mask);
            budget.recordUpload(std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - uploadStarted).count());
            if (!tex) continue;
            track.badgeTex = tex;
            ++g_badgeRevision;
            g_texTracked[job.index] = 1;
            g_texOrder.push_back(job.index);
        }
        m_pendingUploads = std::move(leftover);
        std::vector<Job> batch;
        if (!busy) {
            for (int index : wanted) {
                if (index < 0 || index >= static_cast<int>(g_playlist.size())) continue;
                const auto& track = g_playlist[index];
                if (track.badgeTex) continue;
                const bool alreadyPending = std::any_of(m_pendingUploads.begin(), m_pendingUploads.end(),
                    [&](const Job& j) { return j.index == index; });
                if (alreadyPending) continue;
                batch.push_back({index, track.widePath, track.artist, track.title, {}});
                if (batch.size() == kMaxBadgeUploadsPerFrame) break;
            }
            if (!batch.empty()) {
                std::lock_guard lock(m_mutex);
                m_jobs = std::move(batch);
                m_busy = true;
                busy = true;
            }
        }
        if (busy) m_ready.notify_one();
        return busy || !m_pendingUploads.empty();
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
    std::vector<Job> m_pendingUploads;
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
bool ensureVisibleTextures(int w, int h, int activeIdx, int selectedIdx, int rouletteIdx,
                           float viewScale, float cullBleed, float shelfScrollOverride) {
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
        const float halfW = 1.40f * aspect * std::max(1.0f, viewScale);
        const float minCullX = -halfW - 1.45f - std::max(0.0f, cullBleed);
        const float maxCullX = halfW + 0.40f + std::max(0.0f, cullBleed);

        const float visualScroll = shelfScrollOverride >= 0.0f ? shelfScrollOverride : g_shelfScroll;
        int first = static_cast<int>(std::floor((minCullX + visualScroll - kShelfStartX) / kSpacing)) - 2;
        int last  = static_cast<int>(std::ceil((maxCullX + visualScroll - kShelfStartX) / kSpacing)) + 2;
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

// Локальная обложка и акцент для активного трека в доке, даже когда открыта VK-полка.
bool ensureDockActiveTexture(int activeIdx) {
    if (activeIdx < 0 || activeIdx >= static_cast<int>(g_playlist.size())) return false;
    auto& track = g_playlist[activeIdx];
    if (!track.coverImagePath.empty()) {
        const std::wstring_view paths[1] = { std::wstring_view(track.coverImagePath) };
        g_coverTextures.update(paths);
        updateTrackAccent(activeIdx);
    }
    return g_coverTextures.hasPendingWork();
}

bool ensureEditorCoverTexture() {
    if (!g_showTrackEditor || g_editorCoverPath.empty()) return false;
    const std::wstring_view paths[1] = { std::wstring_view(g_editorCoverPath) };
    g_coverTextures.update(paths);
    g_editorCoverTex = g_coverTextures.textureFor(std::wstring_view(g_editorCoverPath));
    const auto [width, height] = g_coverTextures.sourceSize(g_editorCoverPath);
    g_editorCoverW = width;
    g_editorCoverH = height;
    return g_coverTextures.hasPendingWork();
}

// Пришла новая обложка из сети: обновляем только метаданные и путь к файлу.
// Сама текстура будет загружена лениво, когда трек попадёт в видимую область.
bool applyFetchedCover(const CoverResult& item, double now, double& lastActiveTime) {
    const auto known = g_trackPaths.find(item.widePath);
    if (known == g_trackPaths.end() || known->second < 0 ||
        known->second >= static_cast<int>(g_playlist.size())) return false;
    if (item.fileUpdated) g_coverTextures.invalidate(item.cachePath);
    const int idx = known->second;
    auto& tr = g_playlist[idx];
    if (tr.widePath != item.widePath || (tr.hasRealCover && !item.forceRefresh)) return true;
    tr.hasRealCover = true;
    tr.coverImagePath = item.cachePath;
    ShelfSystem::syncVkCoverFromLocalTrack(idx, item.cachePath);
    if (g_activePlayingTrack == idx) {
        SmtcManager::instance().updateTrack(tr.title, tr.artist, tr.album, tr.coverImagePath);
    }
    lastActiveTime = now;
    return true;
}

// ------------------ РЕДАКТОР ТРЕКА: ХЕЛПЕРЫ ------------------

static bool enqueueTrackForLoad(const std::wstring& path, bool fromSavedPlaylist = false) {
    const auto normalized = normalizedTrackPath(path);
    if (normalized.empty()) return false;
    if (fromSavedPlaylist) g_savedPlaylistPaths.insert(normalized);
    if ((!fromSavedPlaylist && !isSupportedAudioExt(normalized)) ||
        !g_trackPaths.try_emplace(normalized, -1).second) return false;
    g_pendingLoadQueue.push_back(normalized);
    g_libraryLoader.addFile(normalized);
    return true;
}

void addPathOrDirectory(const fs::path& p) {
    g_libraryLoader.scan(p);
}

void queuePlaylistFromDisk() {
    std::ifstream in(getSavedPlaylistPath(), std::ios::binary);
    if (!in.is_open() && !StoragePaths::isIsolatedMode()) {
        in.open(getExeDir() / L"playlist.txt", std::ios::binary);
    }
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
            const auto normalized = normalizedTrackPath(wp);
            if (!normalized.empty()) g_savedPlaylistOrder.push_back(normalized);
            enqueueTrackForLoad(wp, true);
        }
    }
    g_pendingRestorePath = normalizedTrackPath(g_pendingRestorePath);
}

void focusTrackOnShelf(int trackIdx, const std::vector<int>& visibleIndices);

static bool applyDownloadedMetadata(TrackData& track, const YmCompletedDownload& download) {
    bool changed = false;
    if (!download.title.empty() && (track.title.empty() || track.title.starts_with("ym_") || track.title.starts_with("sc_") || track.title.starts_with("vk_"))) {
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
    std::string overrideTitle;
    std::string overrideArtist;
    if (ShelfSystem::lookupVkMetadataOverride(download.trackId, overrideTitle, overrideArtist)) {
        if (!overrideTitle.empty() && track.title != overrideTitle) {
            track.title = overrideTitle;
            changed = true;
        }
        if (!overrideArtist.empty() && track.artist != overrideArtist) {
            track.artist = overrideArtist;
            changed = true;
        }
    }
    if (changed) {
        track.searchKeyLower = MetadataParser::toLowerWide(
            MetadataParser::utf8ToWide(track.title + " " + track.artist + " " + track.album));
    }
    if (!download.coverPath.empty()) {
        std::error_code coverEc;
        const bool existingMissing = !track.coverImagePath.empty() && !fs::exists(track.coverImagePath, coverEc);
        if (!track.hasRealCover || track.coverImagePath.empty() || existingMissing) {
            track.hasRealCover = true;
            track.coverImagePath = download.coverPath;
            g_coverTextures.invalidate(download.coverPath);
            changed = true;
        }
    }
    return changed;
}

bool rebuildVisibleIndicesIfNeeded();

bool pollLibraryLoader(AudioEngine& audio, double now) {
    static double lastPollTime = -1.0;
    const double elapsed = lastPollTime < 0.0 ? (1.0 / 120.0)
        : std::clamp(now - lastPollTime, 1.0 / 240.0, 0.5);
    lastPollTime = now;
    const size_t pathBudget = static_cast<size_t>(std::clamp(elapsed * 7680.0, 16.0, 2048.0));
    const size_t parsedBudget = static_cast<size_t>(std::clamp(elapsed * 1920.0, 4.0, 512.0));
    bool addedPaths = false;
    for (const auto& path : g_libraryLoader.takeScannedPaths(pathBudget)) {
        if (enqueueTrackForLoad(path)) addedPaths = true;
    }
    if (addedPaths) g_playlistSaveAt = now + 0.35;
    if (g_playlistSaveAt > 0.0 && now >= g_playlistSaveAt) savePlaylistToDisk();

    auto parsed = g_libraryLoader.takeParsedTracks(parsedBudget);
    for (auto& result : parsed) {
        g_pendingLoadQueue.pop_front();
        auto download = g_waitingDownloads.extract(result.path);
        auto origin = download.empty() ? decltype(g_downloadOrigins)::node_type{} :
                                         g_downloadOrigins.extract(download.mapped().trackId);
        const auto known = g_trackPaths.find(result.path);
        if (known == g_trackPaths.end() || known->second >= 0) continue;
        if (!result.track) {
            if (result.path == g_pendingRestorePath) g_pendingRestorePath.clear();
            if (g_savedPlaylistPaths.contains(result.path)) {
                g_missingSavedPlaylistPaths.insert(result.path);
            }
            g_trackPaths.erase(known);
            if (!download.empty()) {
                ShelfSystem::onDownloadOutcome(download.mapped().trackId, false, false);
                showNotice("Не удалось открыть скачанный трек: " + download.mapped().title);
            }
            continue;
        }
        const int index = static_cast<int>(g_playlist.size());
        g_missingSavedPlaylistPaths.erase(result.path);
        if (!download.empty()) applyDownloadedMetadata(*result.track, download.mapped());
        appendTrack(std::move(*result.track));
        if (!download.empty()) {
            if (!g_playlist[index].coverImagePath.empty()) {
                ShelfSystem::syncVkCoverFromLocalTrack(index, g_playlist[index].coverImagePath);
            }
            if (g_sortShelfByArtist) rebuildVisibleIndicesIfNeeded();
            if (!origin.empty()) g_downloadArrivals.push_back({result.path, origin.mapped(), now});
            bool autoplayVkQueue = false;
            const bool autoplay = ShelfSystem::shouldAutoplayDownload(
                download.mapped().trackId, !origin.empty(), autoplayVkQueue,
                download.mapped().interactionSeq);
            ShelfSystem::invalidateVkDownloadedPool();
            if (autoplay) {
                ShelfSystem::setQueueSource(autoplayVkQueue
                    ? PlaybackQueueSource::Vk : PlaybackQueueSource::Local);
                requestTrackPlayback(index, audio);
                focusTrackOnShelf(index, g_visibleIndices);
            }
            g_playlistSaveAt = now + 0.35;
        } else if (result.path == g_pendingRestorePath && g_activePlayingTrack == -1 && g_pendingPlayback.path.empty()) {
            requestTrackPlayback(index, audio, true);
        }
    }
    return addedPaths || !parsed.empty();
}

bool rebuildVisibleIndicesIfNeeded() {
    const std::string localQuery = ShelfSystem::localShelfSearchQuery();
    const bool localOnline = ShelfSystem::localShelfSearchIsOnline();
    const SearchSource localTag = localOnline ? SearchSource::VK : SearchSource::Local;
    if (!g_searchDirty && g_lastSearchQuery == localQuery && g_lastSearchSource == localTag) return false;
    if (g_sortShelfByArtist && g_searchDirty && !g_pendingLoadQueue.empty()) {
        static auto s_lastSortRebuild = std::chrono::steady_clock::time_point{};
        const auto now = std::chrono::steady_clock::now();
        if (s_lastSortRebuild.time_since_epoch().count() != 0 &&
            now - s_lastSortRebuild < std::chrono::milliseconds(200)) {
            return false;
        }
        s_lastSortRebuild = now;
    }
    g_lastSearchQuery = localQuery;
    g_lastSearchSource = localTag;
    g_searchDirty = false;

    const std::vector<int> previousVisible = g_visibleIndices;
    g_visibleIndices.clear();
    if (localOnline) {
        // В режиме онлайн-поиска не скрываем локальную полку.
        for (size_t i = 0; i < g_playlist.size(); ++i) {
            g_visibleIndices.push_back(static_cast<int>(i));
        }
    } else {
        g_localSearchKey = MetadataParser::toLowerWide(MetadataParser::utf8ToWide(localQuery));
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

    rebuildVisibleSlotMap();
    if (g_visibleIndices != previousVisible) {
        ShelfSystem::bumpNavigationOrderVersion();
    }
    return true;
}

void openFileDialog(HWND hwnd) {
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

void openFolderDialog(HWND hwnd) {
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

void processDownloads(AudioEngine& audio, std::vector<PendingDownloadAnalysis>& pendingDownloadAnalyses) {
        // Завершившиеся анализы: трек попадает в коллекцию только после расчёта громкости.
        for (auto it = pendingDownloadAnalyses.begin(); it != pendingDownloadAnalyses.end();) {
            if (it->future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
                ++it;
                continue;
            }
            try {
                (void)it->future.get();
            } catch (...) {
            }
            const std::wstring path = std::move(it->path);
            it = pendingDownloadAnalyses.erase(it);
            const auto known = g_trackPaths.find(path);
            if (known != g_trackPaths.end() && known->second >= 0) continue;
            if (!enqueueTrackForLoad(path)) {
                const auto waiting = g_waitingDownloads.find(path);
                if (waiting != g_waitingDownloads.end()) {
                    g_downloadOrigins.erase(waiting->second.trackId);
                    ShelfSystem::onDownloadOutcome(waiting->second.trackId, false, false);
                    showNotice("Не удалось добавить скачанный трек «" + waiting->second.title + "»");
                    g_waitingDownloads.erase(waiting);
                }
            }
        }

        for (auto& download : YandexMusicManager::instance().pollCompletedDownloads()) {
            const auto path = normalizedTrackPath(download.localPath);
            if (!download.error.empty() || path.empty()) {
                g_downloadOrigins.erase(download.trackId);
                const auto intent = ShelfSystem::findVkDownloadIntent(download.trackId);
                const bool cancelled = intent.cancelled ||
                    download.error.find("отмен") != std::string::npos ||
                    download.error.find("Отмен") != std::string::npos;
                const bool suppress = ShelfSystem::onDownloadOutcome(download.trackId, false, cancelled);
                if (!suppress) {
                    showNotice("Не удалось скачать «" + download.title + "»: " + download.error);
                }
                continue;
            }
            const auto known = g_trackPaths.find(path);
            if (known != g_trackPaths.end() && known->second >= 0) {
                const bool hadOrigin = g_downloadOrigins.erase(download.trackId) > 0;
                const int index = known->second;
                if (applyDownloadedMetadata(g_playlist[index], download)) {
                    invalidateTrackBadge(index);
                    g_searchDirty = true;
                    rebuildVisibleIndicesIfNeeded();
                    notifyPlaybackLibraryChanged();
                }
                if (!g_playlist[index].coverImagePath.empty()) {
                    ShelfSystem::syncVkCoverFromLocalTrack(index, g_playlist[index].coverImagePath);
                }
                bool autoplayVkQueue = false;
                const bool autoplay = ShelfSystem::shouldAutoplayDownload(
                    download.trackId, hadOrigin, autoplayVkQueue,
                    download.interactionSeq);
                ShelfSystem::invalidateVkDownloadedPool();
                if (autoplay) {
                    ShelfSystem::setQueueSource(autoplayVkQueue
                        ? PlaybackQueueSource::Vk : PlaybackQueueSource::Local);
                    if (requestTrackPlayback(index, audio)) focusTrackOnShelf(index, g_visibleIndices);
                }
            } else if (known != g_trackPaths.end()) {
                g_waitingDownloads.insert_or_assign(path, std::move(download));
            } else {
                if (audio.isVolumeNormalizationEnabled()) {
                    try {
                        (void)audio.precomputeNormalizationGainAsync(path);
                    } catch (...) {
                        // Ошибка запуска анализа не должна мешать добавлению трека.
                    }
                }
                if (enqueueTrackForLoad(path)) {
                    g_waitingDownloads.insert_or_assign(path, std::move(download));
                } else {
                    g_downloadOrigins.erase(download.trackId);
                    ShelfSystem::onDownloadOutcome(download.trackId, false, false);
                    showNotice("Не удалось добавить скачанный трек «" + download.title + "»");
                }
            }
        }
}
