#define NOMINMAX
#include "Logger.hpp"
#include "LibraryLoader.hpp"
#include "StoragePaths.hpp"

#include <algorithm>
#include <cwctype>
#include <exception>
#include <fstream>
#include <iterator>
#include <utility>
#include <winsqlite/winsqlite3.h>

namespace fs = std::filesystem;

constexpr size_t kScanBatchSize = 64;
constexpr size_t kMaxScannedPathsQueued = 2048;
constexpr size_t kMaxParsedTracks = 512;

namespace {

class MetadataIndex {
public:
    ~MetadataIndex() {
        sqlite3_finalize(m_read);
        sqlite3_finalize(m_write);
        if (m_db) sqlite3_close(m_db);
    }

    TrackData load(const fs::path& path) {
        std::error_code error;
        const auto modified = fs::last_write_time(path, error);
        if (error) return MetadataParser::parse(path.wstring(), 0);
        const auto size = fs::file_size(path, error);
        if (error) return MetadataParser::parse(path.wstring(), 0);
        const auto widePath = path.wstring();
        const auto key = MetadataParser::wideToUtf8(widePath);
        const auto stamp = modified.time_since_epoch().count();
        open();

        if (m_read) {
            sqlite3_bind_text(m_read, 1, key.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(m_read, 2, stamp);
            sqlite3_bind_int64(m_read, 3, size);
            if (sqlite3_step(m_read) == SQLITE_ROW) {
                const auto text = [this](int column) {
                    const auto* bytes = sqlite3_column_text(m_read, column);
                    return bytes ? std::string(reinterpret_cast<const char*>(bytes), sqlite3_column_bytes(m_read, column))
                                 : std::string{};
                };
                TrackData hit;
                hit.widePath = widePath;
                hit.filePath = key;
                hit.title = text(0);
                hit.artist = text(1);
                hit.album = text(2);
                hit.formatBadge = text(3);
                hit.hasEmbeddedLyrics = sqlite3_column_int(m_read, 4) != 0;
                hit.coverImagePath = MetadataParser::utf8ToWide(text(5));
                hit.accentColor = MetadataParser::fallbackAccent(0);
                sqlite3_reset(m_read);
                if (hit.coverImagePath.empty() || fs::exists(hit.coverImagePath, error)) {
                    hit.searchKeyLower = MetadataParser::toLowerWide(
                        MetadataParser::utf8ToWide(hit.title + " " + hit.artist + " " + hit.album));
                    MetadataParser::resolveCoverPath(hit);
                    return hit;
                }
            }
            sqlite3_reset(m_read);
        }

        auto track = MetadataParser::parse(widePath, 0, false);
        if (m_write && fs::last_write_time(path, error) == modified && !error &&
            fs::file_size(path, error) == size && !error) {
            const auto cover = MetadataParser::wideToUtf8(track.coverImagePath);
            const auto bindText = [this](int column, const std::string& value) {
                sqlite3_bind_text(m_write, column, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT);
            };
            bindText(1, key);
            sqlite3_bind_int64(m_write, 2, stamp);
            sqlite3_bind_int64(m_write, 3, size);
            bindText(4, track.title);
            bindText(5, track.artist);
            bindText(6, track.album);
            bindText(7, track.formatBadge);
            bindText(8, track.embeddedLyrics);
            bindText(9, cover);
            sqlite3_step(m_write);
            sqlite3_reset(m_write);
        }
        std::string{}.swap(track.embeddedLyrics);
        MetadataParser::resolveCoverPath(track);
        return track;
    }

private:
    void open() {
        if (m_opened) return;
        m_opened = true;
        const auto path = fs::path(StoragePaths::layout().databaseFile);
        if (sqlite3_open16(path.c_str(), &m_db) != SQLITE_OK) return;
        sqlite3_busy_timeout(m_db, 50);
        sqlite3_exec(m_db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; PRAGMA cache_size=-512;", nullptr, nullptr, nullptr);
        if (sqlite3_exec(m_db,
            "CREATE TABLE IF NOT EXISTS tracks_v1(path TEXT PRIMARY KEY, modified INTEGER, size INTEGER,"
            " title TEXT, artist TEXT, album TEXT, format TEXT, lyrics TEXT, cover TEXT) WITHOUT ROWID;",
            nullptr, nullptr, nullptr) != SQLITE_OK) return;
        sqlite3_prepare_v2(m_db,
            "SELECT title,artist,album,format,lyrics<>'',cover FROM tracks_v1 WHERE path=? AND modified=? AND size=?;",
            -1, &m_read, nullptr);
        sqlite3_prepare_v2(m_db, "INSERT OR REPLACE INTO tracks_v1 VALUES(?,?,?,?,?,?,?,?,?);",
                           -1, &m_write, nullptr);
    }

    bool m_opened = false;
    sqlite3* m_db = nullptr;
    sqlite3_stmt* m_read = nullptr;
    sqlite3_stmt* m_write = nullptr;
};

}

bool isSupportedAudioExt(const fs::path& path) {
    std::wstring ext = path.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
    return ext == L".mp3" || ext == L".flac" || ext == L".wav" || ext == L".ogg" || ext == L".m4a";
}

bool writeTextFileAtomic(const fs::path& target, const std::string& data) {
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    const fs::path temp = target.wstring() + L".tmp_" + std::to_wstring(GetCurrentProcessId());
    {
        std::ofstream file(temp, std::ios::binary | std::ios::trunc);
        if (!file.is_open()) return false;
        file.write(data.data(), static_cast<std::streamsize>(data.size()));
        file.flush();
        if (!file.good()) {
            file.close();
            DeleteFileW(temp.c_str());
            return false;
        }
    }
    if (!MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

void LibraryLoader::enqueue(Job job) {
    {
        std::lock_guard lock(m_mutex);
        m_jobs.push_back(std::move(job));
    }
    m_ready.notify_one();
}

void LibraryLoader::addFile(const std::wstring& path) {
    enqueue({path, false});
}

void LibraryLoader::scan(const fs::path& path) {
    enqueue({path, true});
}

std::vector<std::wstring> LibraryLoader::takeScannedPaths(size_t limit) {
    std::vector<std::wstring> paths;
    {
        std::lock_guard lock(m_mutex);
        paths.reserve(std::min(limit, m_scannedPaths.size()));
        while (paths.size() < limit && !m_scannedPaths.empty()) {
            paths.push_back(std::move(m_scannedPaths.front()));
            m_scannedPaths.pop_front();
        }
    }
    if (!paths.empty()) m_ready.notify_one();
    return paths;
}

std::vector<LibraryLoader::ParsedTrack> LibraryLoader::takeParsedTracks(size_t limit) {
    std::vector<ParsedTrack> tracks;
    {
        std::lock_guard lock(m_mutex);
        tracks.reserve(std::min(limit, m_parsedTracks.size()));
        while (tracks.size() < limit && !m_parsedTracks.empty()) {
            tracks.push_back(std::move(m_parsedTracks.front()));
            m_parsedTracks.pop_front();
        }
    }
    if (!tracks.empty()) m_ready.notify_one();
    return tracks;
}

bool LibraryLoader::publishPaths(std::vector<std::wstring>& paths, std::stop_token stop) {
    if (paths.empty()) return true;
    std::unique_lock lock(m_mutex);
    if (!m_ready.wait(lock, stop, [&] { return m_scannedPaths.size() + paths.size() <= kMaxScannedPathsQueued; })) return false;
    m_scannedPaths.insert(m_scannedPaths.end(), std::make_move_iterator(paths.begin()),
                          std::make_move_iterator(paths.end()));
    paths.clear();
    return true;
}

void LibraryLoader::run(std::stop_token stop) {
    MetadataIndex index;
    while (!stop.stop_requested()) {
        Job job;
        {
            std::unique_lock lock(m_mutex);
            if (!m_ready.wait(lock, stop, [this] { return !m_jobs.empty(); }) || stop.stop_requested()) return;
            job = std::move(m_jobs.front());
            m_jobs.pop_front();
        }

        std::error_code error;
        if (job.scan) {
            std::vector<std::wstring> paths;
            paths.reserve(kScanBatchSize);
            if (fs::is_directory(job.path, error)) {
                fs::recursive_directory_iterator it(job.path, fs::directory_options::skip_permission_denied, error);
                const fs::recursive_directory_iterator end;
                while (it != end && !stop.stop_requested()) {
                    std::error_code entryError;
                    if (it->is_regular_file(entryError) && isSupportedAudioExt(it->path())) {
                        paths.push_back(it->path().wstring());
                        if (paths.size() == kScanBatchSize && !publishPaths(paths, stop)) return;
                    }
                    it.increment(error);
                }
            } else if (fs::is_regular_file(job.path, error) && isSupportedAudioExt(job.path)) {
                paths.push_back(job.path.wstring());
            }
            if (!publishPaths(paths, stop)) return;
        } else {
            ParsedTrack result{job.path.wstring(), std::nullopt};
            if (fs::is_regular_file(job.path, error)) {
                try {
                    result.track = index.load(job.path);
                } catch (const std::exception&) {
                    // A file that disappears during import must not stop the worker.
                }
            }
            std::unique_lock lock(m_mutex);
            if (!m_ready.wait(lock, stop, [this] { return m_parsedTracks.size() < kMaxParsedTracks; })) return;
            m_parsedTracks.push_back(std::move(result));
        }
    }
}

void PlaylistWriter::save(fs::path file, std::vector<std::wstring> paths) {
    {
        std::lock_guard lock(m_mutex);
        m_pending = Save{std::move(file), std::move(paths)};
    }
    m_ready.notify_one();
}

void PlaylistWriter::finish() {
    if (!m_worker.joinable()) return;
    m_worker.request_stop();
    m_ready.notify_all();
    m_worker.join();
}

void PlaylistWriter::run(std::stop_token stop) {
    for (;;) {
        Save save;
        {
            std::unique_lock lock(m_mutex);
            // При завершении сначала дописываем уже поставленную в очередь запись,
            // иначе последний save() перед выходом из приложения может потеряться.
            m_ready.wait(lock, stop, [this] { return m_pending.has_value(); });
            if (!m_pending.has_value()) return;
            save = std::move(*m_pending);
            m_pending.reset();
        }
        auto temporary = save.file;
        temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        for (const auto& path : save.paths) {
            const auto line = MetadataParser::wideToUtf8(path);
            if (!line.empty()) out << line << '\n';
        }
        out.close();
        if (!out || !MoveFileExW(temporary.c_str(), save.file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            std::error_code error;
            fs::remove(temporary, error);
            AppLog("[LibraryLoader] Failed to save playlist");
            std::lock_guard<std::mutex> lock(m_mutex);
            m_writeFailed = true;
        }
    }
}
