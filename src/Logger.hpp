#pragma once
#include <string>
#include <fstream>
#include <mutex>
#include <chrono>
#include <iomanip>
#include <sstream>
#include <filesystem>

#include "StoragePaths.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

// Потокобезопасный файловый логгер.
// Пишет рядом с исполняемым файлом (а не в текущую рабочую директорию),
// держит файл открытым и ротирует его при превышении 5 МБ.
class AppLogger {
public:
    static AppLogger& instance() {
        static AppLogger s_instance;
        return s_instance;
    }

    void log(const std::string& msg) {
        std::lock_guard<std::mutex> lock(m_mutex);
        ensureOpen();
        if (!m_file.is_open()) return;

        auto now = std::chrono::system_clock::now();
        auto in_time_t = std::chrono::system_clock::to_time_t(now);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;

        std::tm tm_buf{};
#if defined(_WIN32)
        localtime_s(&tm_buf, &in_time_t);
#else
        localtime_r(&in_time_t, &tm_buf);
#endif

        std::ostringstream ss;
        ss << "[" << std::put_time(&tm_buf, "%Y-%m-%d %H:%M:%S") << "."
           << std::setfill('0') << std::setw(3) << ms.count() << "] "
           << msg << "\n";

        m_file << ss.str();
        m_file.flush();
    }

private:
    AppLogger() = default;

    static std::filesystem::path logPath() {
#if defined(_WIN32)
        const std::wstring exeDir = StoragePaths::getExecutableDir();
        if (!exeDir.empty()) {
            return std::filesystem::path(exeDir) / L"jewelflow.log";
        }
#endif
        return std::filesystem::current_path() / "jewelflow.log";
    }

    void ensureOpen() {
        if (m_file.is_open()) {
            constexpr std::streamoff kMaxLogSize = 5 * 1024 * 1024;
            if (m_file.tellp() < kMaxLogSize) return;

            m_file.close();
            std::error_code ec;
            std::filesystem::path rotated = m_path;
            rotated += ".1";
            std::filesystem::remove(rotated, ec);
            std::filesystem::rename(m_path, rotated, ec);
        }

        if (m_path.empty()) m_path = logPath();

        std::error_code ec;
        std::filesystem::create_directories(m_path.parent_path(), ec);
        m_file.open(m_path, std::ios::app | std::ios::binary);
    }

    std::mutex m_mutex;
    std::ofstream m_file;
    std::filesystem::path m_path;
};

inline void AppLog(const std::string& msg) {
    AppLogger::instance().log(msg);
}
