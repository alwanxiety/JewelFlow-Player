#pragma once

#include "Metadata.hpp"
#include "CoverTextureCache.hpp"

#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

enum class ShelfKind { Local = 0, Vk = 1 };
enum class PlaybackQueueSource { Local = 0, Vk = 1 };
enum class VkPlayReason { UserClick, ManualNext, ManualPrev, AutoNext, GlobalSearch };

struct VkShelfTrack {
    std::string id;
    std::string title;
    std::string artist;
    std::string album;
    int duration = 0;
    bool hasThumbnail = false;
    TrackData render;
    int coverAttempts = 0;
    bool coverFailed = false;
    double coverFailedAt = 0.0;
    double coverNextRetryAt = 0.0;
    bool coverRequested = false;
    bool coverFallbackRequested = false;
    double coverFallbackRetryAt = 0.0;
    int coverFallbackAttempts = 0;
    double coverResolveCheckedAt = -1.0;
    bool accentFromCover = false;
    double localExistsCheckedAt = -1.0;
    bool localExists = false;
    int localIndexCache = -1;
    uint64_t localCheckRequest = 0;
    bool localCheckQueued = false;
};

struct ShelfDiagnostics {
    uint64_t metadataNetworkRequests = 0;
    uint64_t metadataCacheRequests = 0;
    uint64_t coverRequests = 0;
    uint64_t coverCancelled = 0;
    uint64_t authChecks = 0;
    uint64_t audioDownloadRequests = 0;
    uint64_t pageErrors = 0;
    uint64_t syncPolls = 0;
    uint64_t maxConcurrentCoverJobs = 0;
};

struct ShelfSummary {
    ShelfKind kind;
    const char* title;
    int count;
    int downloadedCount;
    bool active;
};

namespace ShelfLogic {
std::vector<int> filterIndices(const std::vector<std::string>& searchKeys,
                               std::string_view queryLower);
int linearNext(int current, int count, bool allowWrap, int direction);
int nextInOrderedPool(int currentLocal, const std::vector<int>& pool, bool allowWrap, int direction);
int pickShuffleIndex(const std::vector<int>& candidates, int current, std::mt19937& rng);
}

namespace ShelfSystem {

void init();
void prewarmRuntime();
void shutdown();
void update(double now, double dt);
void pumpVkResults(double now);

// Active shelf view. The Local shelf keeps using Application's existing
// globals; the VK shelf owns an independent scroll/hover/selection state.
ShelfKind activeShelf();
void setActiveShelf(ShelfKind shelf);
bool vkActive();
const std::vector<TrackData>& activePlaylist();
std::vector<int>& activeVisibleIndices();
std::vector<float>& activeHoverWeights();
float& activeShelfScroll();
float& activeTargetScroll();
int& activeSelectedTrack();
int activePlayingIndex();
int activeSelectedIndex();
std::vector<int>& activeHoverList();
int& activeLastHoverIndex();
void markActiveSearchChanged();
void setStartupCacheOnly(bool enabled);
bool startupCacheOnly();
void armStartupAutoSync(double delaySeconds = 0.35);
bool vkManualLoadRequired();
void loadVkLibraryManually();
std::string localShelfSearchQuery();
bool localShelfSearchIsOnline();

// Overview mode (real two-row spatial transition state machine)
enum class OverviewPhase { Closed, Opening, Overview, Approach, Return };
struct OverviewPose {
    OverviewPhase phase = OverviewPhase::Closed;
    float v = 0.0f;
    float b = 0.0f;
    float labelAlpha = 0.0f;
    float searchAlpha = 1.0f;
    float dockDim = 0.0f;
    float localPush = 0.0f;
    float vkPush = 0.0f;
    float localOpacity = 1.0f;
    float vkOpacity = 1.0f;
    float localHighlight = 0.0f;
    float vkHighlight = 0.0f;
    int hoverRow = -1;
    bool acceptingRowInput = false;
    bool animating = false;
};
bool overviewOpen();
void setOverviewOpen(bool open);
void selectOverviewRow(int row);
void setOverviewHoverRow(int row);
OverviewPose overviewPose();
std::vector<ShelfSummary> shelfSummaries();

// VK shelf state
const std::vector<TrackData>& vkPlaylist();
std::vector<VkShelfTrack>& vkTracks();
std::vector<int>& vkVisibleIndices();
std::vector<float>& vkHoverWeights();
float& vkShelfScroll();
float& vkTargetScroll();
int& vkSelectedTrack();
std::vector<int>& vkActiveHover();
int& vkLastHoverIndex();
std::unordered_map<std::string, int>& vkIdToIndex();

bool vkLibraryLoaded();
bool vkLibraryLoading();
bool vkLibraryComplete();
bool vkHasMore();
int vkLoadedCount();
int vkCachedCount();
int vkTotal();
int vkAccountId();
bool vkSyncing();
bool vkStopped();
bool vkSessionExpired();
bool vkAuthRequired();
double vkCooldownRemaining(double now);
const std::string& vkErrorCode();
const std::string& vkErrorMessage();

void ensureVkLibraryLoaded();
void ensureVkLibraryCachePreview();
void retryVkLibrary();
void requestNextVkPage();
void startVkSync(bool full = false);
bool vkNeedsFullSync();
void cancelVkSync();
void resetVkLibrary();
void rebuildVkVisible(std::string_view query);
std::vector<int> vkVisibleForQuery(std::string_view query);

int vkIndexForId(const std::string& id);
std::string vkIdForLocalTrack(int localIndex);
int vkIndexForLocalTrack(int localIndex);
int localIndexForVkTrack(int vkIndex);
bool vkTrackDownloaded(const std::string& id, int* localIndex = nullptr, double now = -1.0);
bool vkTrackDownloading(const std::string& id, float* progress = nullptr);

void refreshVkStatusesForVisible(double now);
void onVkLibraryChanged();
const std::vector<int>& vkStatusKinds();
const std::vector<float>& vkStatusProgress();
const std::vector<int>& vkStatusPrevKinds();
const std::vector<float>& vkStatusBlend();

// Marks recent direct user scrolling input for the VK shelf so cover loading
// can cancel stale work immediately while still settling quickly afterwards.
void notifyVkUserScroll();

// Updates covers/badges/status/prefetch while the VK shelf is active.
bool updateVkShelf(double now, double dt, double scrollVelocity, int w, int h,
                   bool* outVisibleTexturesPending = nullptr,
                   float viewScale = 1.0f, float cullBleed = 0.0f,
                   float shelfScrollOverride = -1.0f);

CoverTextureCache& vkCoverCache();
size_t vkCoverBytesInUse();
bool applyFetchedVkCover(const std::wstring& keyWide, const std::wstring& cachePath,
                         bool forceRefresh, bool fileUpdated);
void onVkCoverFallbackFailed(const std::wstring& keyWide);
void syncVkCoverFromLocalTrack(int localIndex, const std::wstring& coverPath);
void syncVkMetadataFromLocalTrack(int localIndex);
void updateVkTrackMetadata(int vkIndex, const std::string& title, const std::string& artist);
bool updateVkTrackMetadataById(const std::string& id, int expectedAccount,
                               const std::string& title, const std::string& artist);
bool lookupVkMetadataOverride(const std::string& id, std::string& title, std::string& artist);
std::wstring vkLocalCoverPath(int vkIndex);
uint64_t vkBadgeRevision();
void trimVkBadges();

// Queue source & navigation
PlaybackQueueSource queueSource();
void setQueueSource(PlaybackQueueSource source);
bool vkQueue();
const std::vector<int>& vkDownloadedLocalPool();
void invalidateVkDownloadedPool();
uint64_t vkOrderVersion();
void bumpNavigationOrderVersion();
uint64_t navigationOrderVersion();
int vkManualNextIndex(int currentVkIndex, bool forward, bool shuffle);
int vkAutoNextIndex(int currentVkIndex, bool shuffle, bool allowWrap, bool downloadedOnly);
int vkFirstIndex(bool downloadedOnly);
int vkCurrentPlayingIndex();

// Download intents / first-download hint
struct VkDownloadIntent {
    std::string trackId;
    bool playAfter = false;
    bool userSelected = false;
    bool autoPrefetch = false;
    bool cancelled = false;
    uint64_t seq = 0;
    int vkIndex = -1;
};
uint64_t nextInteractionSeq();
uint64_t currentInteractionSeq();
uint64_t nextPrefetchSeq();
void beginVkDownloadIntent(const std::string& trackId, int vkIndex, bool playAfter,
                           bool userSelected, bool autoPrefetch, uint64_t seq);
void clearVkDownloadIntent(const std::string& trackId);
void cancelVkDownloadIntent(const std::string& trackId);
VkDownloadIntent findVkDownloadIntent(const std::string& trackId);
std::string activeUserPlayDownload();
std::vector<std::string> activeAutoPrefetchDownloads();
void cancelAllAutoPrefetchIntents();

// Called by LibraryController when a bridge download finishes or is parsed.
bool shouldAutoplayDownload(const std::string& trackId, bool hasOrigin, bool& outVkQueue,
                            uint64_t requestSeq = 0);
bool onDownloadOutcome(const std::string& trackId, bool success, bool cancelled);
bool wasDownloadFailed(const std::string& trackId);
void clearDownloadFailed(const std::string& trackId);
bool wasDownloadErrorSuppressed(const std::string& trackId);
void noteDownloadErrorShown(const std::string& trackId);

// UI hooks implemented in Application.cpp
bool isFirstDownloadHintDismissed();
void requestVkPlayback(int vkIndex, VkPlayReason reason);
void focusPlayingTrackOnCorrespondingShelf();
void showFirstDownloadModalForPending();

ShelfDiagnostics diagnostics();
void resetDiagnostics();
void noteAudioDownloadRequest();

} // namespace ShelfSystem
