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
    std::string getVkUserName() const;
    std::string getVkAuthMessage() const;
    bool isVkAuthBusy() const;
    bool isVkSessionExpired() const;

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
    void downloadTrackAsync(const YmTrack& track);
    void cancelDownloadAsync(const std::string& trackId);
    int downloadProgress(const std::string& trackId) const; // -2 idle, -1 waiting for size, 0–95 percent
    std::vector<YmCompletedDownload> pollCompletedDownloads();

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
