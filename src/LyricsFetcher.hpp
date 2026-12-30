#pragma once
#include <string>
#include <vector>
#include <mutex>
#include <thread>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <unordered_map>
#include <filesystem>
#include <memory>
#include <functional>

enum class LyricsStatus {
    None,
    Loading,
    FoundSynced, // Караоке с таймкодами [mm:ss.xx] (LRCLIB / LRC)
    FoundPlain,  // Обычный текст песни (Genius / LRCLIB Plain / ID3)
    NotFound
};

enum class LyricsRefreshOutcome {
    None,
    Pending,
    Updated,
    NoChange,
    Error
};

struct LyricsRefreshStatus {
    uint64_t requestId = 0;
    LyricsRefreshOutcome outcome = LyricsRefreshOutcome::None;
};

struct LyricLine {
    float timeSec = 0.0f;
    std::string text;
};

struct LyricAnnotation {
    std::string fragment;
    std::string text;
    bool verified = false;
    int lineStart = -1;
    int lineEnd = -1;
};

struct LyricsResult {
    LyricsStatus status = LyricsStatus::None;
    std::string sourceBadge; // Например: "KARAOKE • LRCLIB", "GENIUS LYRICS", "ID3 TAG"
    std::string plainText;
    std::vector<LyricLine> lines;
    std::vector<std::string> untimedLines; // Строки без таймкодов из смешанного LRC.
    bool durationSearched = false; // Был ли уже выполнен поиск с известной длительностью
    bool manual = false;           // Текст задан вручную — авто-поиск не должен его перезаписывать
    std::string geniusSongId;
    std::vector<LyricAnnotation> annotations;
};

struct LyricsFetchCandidate {
    LyricsResult result;
    std::string title;
    std::string artist;
    std::string album;
    float durationSec = 0.0f;
    bool metadataTrusted = false; // Источник привязан к файлу трека (локальный LRC / тег / провайдер)
};

class LyricsFetcher {
public:
    LyricsFetcher();
    ~LyricsFetcher();

    LyricsFetcher(const LyricsFetcher&) = delete;
    LyricsFetcher& operator=(const LyricsFetcher&) = delete;
    void setDownloadedLyricsProvider(std::function<std::string(const std::wstring&)> provider);
    void shutdown();
    void requestStop();

    // Запускает автопоиск текста для трека (если ещё не в кэше).
    // Не блокирует вызывающий поток: запрос ставится в очередь постоянного воркера.
    void requestLyrics(const std::wstring& widePath,
                       const std::string& title,
                       const std::string& artist,
                       int durationSec,
                       bool hasEmbeddedLyrics = false,
                       bool forceRefresh = false);

    // Принудительный повторный поиск. Возвращает id запроса или 0, если запуск отклонён.
    uint64_t forceRefresh(const std::wstring& widePath,
                          const std::string& title,
                          const std::string& artist,
                          int durationSec,
                          bool hasEmbeddedLyrics = false);

    // Потокобезопасное получение текущего результата для пути трека
    std::shared_ptr<const LyricsResult> getLyrics(const std::wstring& widePath) const;

    LyricsRefreshStatus getRefreshStatus(const std::wstring& widePath) const;
    void clearRefreshState(const std::wstring& widePath = {});
    static LyricsRefreshOutcome classifyRefreshResult(const LyricsResult& previous,
                                                      const LyricsResult& candidate,
                                                      bool serviceError);
    static bool selectBestLyricsCandidate(const std::vector<LyricsFetchCandidate>& candidates,
                                          const std::string& title,
                                          const std::string& artist,
                                          int durationSec,
                                          LyricsResult& outBest);

    // Ручной импорт: загрузка и парсинг текста по URL (Genius / LRCLIB / .lrc / обычная страница).
    static std::string fetchGeniusSearchJson(const std::string& query);
    static bool fetchLyricsFromUrl(const std::string& url, LyricsResult& outResult, std::string& outError);

    // Сохраняет вручную заданный текст в память и дисковый кэш, отменяя авто-поиск.
    void setManualLyrics(const std::wstring& widePath, const LyricsResult& result);

    static std::string cleanQuery(const std::string& text);
    static LyricsResult parseRawLyrics(const std::string& rawText, const std::string& sourceName);

    static std::string extractGeniusSongId(const std::string& html);
    static std::string buildGeniusReferentsPath(const std::string& songId, int page);
    static std::string annotationHtmlToText(const std::string& html);
    static std::vector<LyricAnnotation> parseGeniusReferentsJson(const std::string& json,
                                                                 int* outReferentCount = nullptr);
    static void bindGeniusAnnotations(LyricsResult& result);

    // Персистентный дисковый кэш (lyrics_cache/)
    static std::filesystem::path getLyricsCacheDir();
    static std::string computePathHash(const std::wstring& path);
    static bool saveToDiskCache(const std::wstring& widePath, const LyricsResult& result);
    static bool loadFromDiskCache(const std::wstring& widePath, LyricsResult& outResult);

private:
    struct Request {
        uint64_t id = 0;
        std::wstring widePath;
        std::string title;
        std::string artist;
        bool hasEmbeddedLyrics = false;
        int durationSec = 0;
        bool readDiskCache = false;
        bool preserveOldOnFailure = false;
        bool refresh = false;
        std::shared_ptr<const LyricsResult> refreshBaseline;
    };

    struct RefreshState {
        std::wstring path;
        uint64_t requestId = 0;
        LyricsRefreshOutcome outcome = LyricsRefreshOutcome::None;
    };

    void workerLoop();
    void workerFunc(const Request& req);
    void storeCachedLyrics(const std::wstring& path, std::shared_ptr<const LyricsResult> result);

    struct CachedLyrics {
        std::shared_ptr<const LyricsResult> result;
        uint64_t lastUse = 0;
    };

    mutable std::mutex m_mutex;
    std::mutex m_diskMutex;
    mutable std::unordered_map<std::wstring, CachedLyrics> m_cache;
    mutable uint64_t m_cacheUse = 0;
    std::atomic<uint64_t> m_requestId{0};
    std::thread m_worker;
    std::condition_variable m_cv;
    std::deque<Request> m_queue;
    std::wstring m_lastQueuedPath;
    std::function<std::string(const std::wstring&)> m_downloadedLyricsProvider;
    RefreshState m_refresh;
    bool m_stopping = false;
};
