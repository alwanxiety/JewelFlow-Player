#pragma once
#include <string>
#include <vector>
#include <memory>
#include <functional>
#include <filesystem>

struct YmTrack {
    std::string id;
    std::string title;
    std::string artist;
    std::string album;
    int duration = 0;
    std::wstring thumbnailKey;
};

struct YmSearchResult {
    std::vector<YmTrack> tracks;
    std::string error;
    bool pending = false;
    std::string errorCode;
    int httpStatus = 0;
};

struct YmCompletedDownload {
    std::string trackId;
    std::wstring localPath;
    std::wstring coverPath;
    std::string title;
    std::string artist;
    std::string album;
    int duration = 0;
    std::string error;
    uint64_t interactionSeq = 0;
};

struct YmVkLibraryPage {
    std::vector<YmTrack> tracks;
    int offset = 0;
    int limit = 0;
    int loadedCount = 0;
    int nextOffset = 0;
    int accountId = 0;
    int total = -1; // -1 = unknown
    bool hasMore = false;
    bool complete = false;
    bool cacheMiss = false;
    std::string source;
    std::string error;
    std::string errorCode;
    std::string message;
    int httpStatus = 0;
    double retryAfter = 0.0;
    bool sessionExpired = false;
    bool authRequired = false;
    bool vkStopped = false;
};

struct YmVkLibrarySyncInfo {
    std::string status; // idle|running|done|cancelled|error
    bool running = false;
    bool complete = false;
    bool alreadyRunning = false;
    bool cancelling = false;
    bool authRequired = false;
    bool sessionExpired = false;
    bool stopped = false;
    bool needsFullSync = false;
    bool full = false;
    bool autoSync = false;
    bool skipped = false;
    bool changed = false;
    int accountId = 0;
    int nextOffset = 0;
    int loadedCount = 0;
    int total = -1; // -1 unknown
    int pagesFetched = 0;
    int pagesSkipped = 0;
    std::string message;
    std::string code;
    double retryAfter = 0.0;
    int httpStatus = 0;
    std::string error;
};

struct YmVkLibraryStatus {
    int accountId = 0;
    int loadedCount = 0;
    int total = -1;
    int nextOffset = 0;
    bool complete = false;
    bool hasCache = false;
    bool syncing = false;
    bool stopped = false;
    std::string lastCode;
    std::string stoppedMessage;
    YmVkLibrarySyncInfo sync;
    int httpStatus = 0;
    std::string error;
};

class YandexMusicManager {
public:
    static YandexMusicManager& instance();

    void init(const std::filesystem::path& exeDir);
    void shutdown();

    // Статус авторизации
    bool isAuthenticated() const;
    std::string getUserName() const;
    bool isBridgeRunning() const;

    bool isVkAuthenticated() const;
    int getVkAccountId() const;
    std::string getVkUserName() const;
    std::string getVkAuthMessage() const;
    bool isVkAuthBusy() const;
    bool isVkSessionExpired() const;
    bool isVkAuthStateKnown() const;

    void submitTokenAsync(const std::string& tokenOrUrl, std::function<void(bool success, const std::string& msg)> onDone = nullptr);
    void logoutAsync(std::function<void()> onDone = nullptr);
    void importVkSessionAsync(const std::wstring& sessionPath, std::function<void(bool success, const std::string& msg)> onDone = nullptr);
    void logoutVkAsync(std::function<void()> onDone = nullptr);
    void startVkBrowserLoginAsync(std::function<void(bool success, const std::string& msg)> onDone = nullptr);
    void cancelVkBrowserLoginAsync();

    // Онлайн-поиск
    void searchAsync(const std::string& query, bool soundCloud = false, bool vkMusic = false);
    std::shared_ptr<const YmSearchResult> getSearchResult();
    void clearSearchResults();
    std::wstring fetchThumbnailPath(const std::wstring& trackId);
    std::string fetchDownloadedLyrics(const std::wstring& path);

    // Скачивание трека
    void downloadTrackAsync(const YmTrack& track, uint64_t interactionSeq = 0);
    void cancelDownloadAsync(const std::string& trackId);
    int downloadProgress(const std::string& trackId) const; // -2 idle, -1 waiting for size, 0–95 percent
    std::vector<YmCompletedDownload> pollCompletedDownloads();

    // VK библиотека (синхронные вызовы из рабочего потока, не из UI-потока)
    YmVkLibraryPage fetchVkLibraryPage(int offset, int limit, bool allowNetwork = true, int timeoutMs = 20000);
    YmVkLibraryPage fetchVkLibraryCacheSnapshot(int timeoutMs = 10000);
    YmVkLibrarySyncInfo startVkLibrarySync(int timeoutMs = 15000, bool full = false, bool autoSync = false);
    YmVkLibrarySyncInfo pollVkLibrarySync(int timeoutMs = 10000);
    YmVkLibrarySyncInfo cancelVkLibrarySync(int timeoutMs = 10000);
    YmVkLibraryStatus fetchVkLibraryStatus(int timeoutMs = 10000);

    // Вшивает обложку и/или текст в метаданные локального файла через мост.
    void tagLocalFileAsync(const std::wstring& audioPath,
                           const std::wstring& coverPath,
                           const std::wstring& lyricsFilePath,
                           std::function<void(bool success, const std::string& message)> onDone = nullptr,
                           const std::string& title = {}, const std::string& artist = {});

    // Статус последнего действия (для отображения в UI)
    std::string getAuthMessage() const;
    bool isAuthBusy() const;

private:
    YandexMusicManager();
    ~YandexMusicManager();

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
