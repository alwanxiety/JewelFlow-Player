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

enum class LyricsStatus {
    None,
    Loading,
    FoundSynced, // Караоке с таймкодами [mm:ss.xx] (LRCLIB / LRC)
    FoundPlain,  // Обычный текст песни (Genius / LRCLIB Plain / ID3)
    NotFound
};

struct LyricLine {
    float timeSec = 0.0f;
    std::string text;
};

struct LyricsResult {
    LyricsStatus status = LyricsStatus::None;
    std::string sourceBadge; // Например: "KARAOKE • LRCLIB", "GENIUS LYRICS", "ID3 TAG"
    std::string plainText;
    std::vector<LyricLine> lines;
    bool durationSearched = false; // Был ли уже выполнен поиск с известной длительностью
    bool manual = false;           // Текст задан вручную — авто-поиск не должен его перезаписывать
};

class LyricsFetcher {
public:
    LyricsFetcher();
    ~LyricsFetcher();

    LyricsFetcher(const LyricsFetcher&) = delete;
    LyricsFetcher& operator=(const LyricsFetcher&) = delete;

    // Запускает автопоиск текста для трека (если ещё не в кэше).
    // Не блокирует вызывающий поток: запрос ставится в очередь постоянного воркера.
    void requestLyrics(const std::wstring& widePath,
                       const std::string& title,
                       const std::string& artist,
                       int durationSec,
                       const std::string& embeddedLyrics = "");

    // Принудительный повторный поиск
    void forceRefresh(const std::wstring& widePath,
                      const std::string& title,
                      const std::string& artist,
                      int durationSec,
                      const std::string& embeddedLyrics = "");

    // Потокобезопасное получение текущего результата для пути трека
    LyricsResult getLyrics(const std::wstring& widePath) const;

    // Ручной импорт: загрузка и парсинг текста по URL (Genius / LRCLIB / .lrc / обычная страница).
    static bool fetchLyricsFromUrl(const std::string& url, LyricsResult& outResult, std::string& outError);

    // Сохраняет вручную заданный текст в память и дисковый кэш, отменяя авто-поиск.
    void setManualLyrics(const std::wstring& widePath, const LyricsResult& result);

    static std::string cleanQuery(const std::string& text);
    static LyricsResult parseRawLyrics(const std::string& rawText, const std::string& sourceName);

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
        std::string embeddedLyrics;
        int durationSec = 0;
    };

    void workerLoop();
    void workerFunc(const Request& req);

    mutable std::mutex m_mutex;
    std::unordered_map<std::wstring, LyricsResult> m_cache;
    std::atomic<uint64_t> m_requestId{0};
    std::thread m_worker;
    std::condition_variable m_cv;
    std::deque<Request> m_queue;
    std::wstring m_lastQueuedPath;
    bool m_stopping = false;
};
