#pragma once

#include "Metadata.hpp"

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

bool isSupportedAudioExt(const std::filesystem::path& path);
bool writeTextFileAtomic(const std::filesystem::path& target, const std::string& data);

class LibraryLoader {
public:
    struct ParsedTrack {
        std::wstring path;
        std::optional<TrackData> track;
    };

    void addFile(const std::wstring& path);
    void scan(const std::filesystem::path& path);
    std::vector<std::wstring> takeScannedPaths(size_t limit);
    std::vector<ParsedTrack> takeParsedTracks(size_t limit);

private:
    struct Job {
        std::filesystem::path path;
        bool scan;
    };

    void enqueue(Job job);
    void run(std::stop_token stop);
    bool publishPaths(std::vector<std::wstring>& paths, std::stop_token stop);

    std::mutex m_mutex;
    std::condition_variable_any m_ready;
    std::deque<Job> m_jobs;
    std::deque<std::wstring> m_scannedPaths;
    std::deque<ParsedTrack> m_parsedTracks;
    std::jthread m_worker{[this](std::stop_token stop) { run(stop); }};
};

class PlaylistWriter {
public:
    ~PlaylistWriter() { finish(); }
    void save(std::filesystem::path file, std::vector<std::wstring> paths);
    void finish();
    bool takeFailure() {
        std::lock_guard<std::mutex> lock(m_mutex);
        const bool failed = m_writeFailed;
        m_writeFailed = false;
        return failed;
    }

private:
    struct Save {
        std::filesystem::path file;
        std::vector<std::wstring> paths;
    };

    void run(std::stop_token stop);
    std::mutex m_mutex;
    std::condition_variable_any m_ready;
    std::optional<Save> m_pending;
    bool m_writeFailed = false;
    std::jthread m_worker{[this](std::stop_token stop) { run(stop); }};
};
