#include "StorageMigration.hpp"
#include "StoragePaths.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsqlite/winsqlite3.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace StorageMigration {
namespace fs = std::filesystem;

namespace {

// ------------------------------ SHA-256 ------------------------------
class Sha256 {
public:
    Sha256() { reset(); }
    void reset() {
        h_ = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
              0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
        total_ = 0;
        bufferSize_ = 0;
    }
    void update(const uint8_t* data, size_t len) {
        total_ += len;
        size_t i = 0;
        if (bufferSize_ > 0) {
            while (i < len && bufferSize_ < 64) buffer_[bufferSize_++] = data[i++];
            if (bufferSize_ == 64) { transform(buffer_); bufferSize_ = 0; }
        }
        while (i + 64 <= len) {
            transform(data + i);
            i += 64;
        }
        while (i < len) buffer_[bufferSize_++] = data[i++];
    }
    std::string finalHex() {
        const uint64_t bits = total_ * 8;
        const uint8_t pad = 0x80;
        update(&pad, 1);
        uint8_t zero = 0;
        while (bufferSize_ != 56) update(&zero, 1);
        uint8_t lenBytes[8];
        for (int i = 0; i < 8; ++i) lenBytes[7 - i] = static_cast<uint8_t>(bits >> (i * 8));
        update(lenBytes, 8);
        static const char* hex = "0123456789abcdef";
        std::string out;
        out.reserve(64);
        for (uint32_t word : h_) {
            for (int shift = 28; shift >= 0; shift -= 4) out.push_back(hex[(word >> shift) & 0xFu]);
        }
        return out;
    }
private:
    static uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }
    void transform(const uint8_t* block) {
        static const uint32_t k[64] = {
            0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
            0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
            0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
            0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
            0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
            0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
            0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
            0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t(block[i*4]) << 24) | (uint32_t(block[i*4+1]) << 16) |
                   (uint32_t(block[i*4+2]) << 8) | uint32_t(block[i*4+3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i-15], 7) ^ rotr(w[i-15], 18) ^ (w[i-15] >> 3);
            const uint32_t s1 = rotr(w[i-2], 17) ^ rotr(w[i-2], 19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        uint32_t a=h_[0], b=h_[1], c=h_[2], d=h_[3], e=h_[4], f=h_[5], g=h_[6], h=h_[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ (~e & g);
            const uint32_t t1 = h + s1 + ch + k[i] + w[i];
            const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = s0 + maj;
            h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h_[0]+=a; h_[1]+=b; h_[2]+=c; h_[3]+=d; h_[4]+=e; h_[5]+=f; h_[6]+=g; h_[7]+=h;
    }
    std::array<uint32_t, 8> h_{};
    uint64_t total_ = 0;
    uint8_t buffer_[64]{};
    size_t bufferSize_ = 0;
};

std::string sha256File(const std::wstring& path) {
    std::ifstream in(fs::path(path), std::ios::binary);
    if (!in.is_open()) return {};
    Sha256 sha;
    char buf[64 * 1024];
    while (in) {
        in.read(buf, sizeof(buf));
        const std::streamsize n = in.gcount();
        if (n > 0) sha.update(reinterpret_cast<const uint8_t*>(buf), static_cast<size_t>(n));
    }
    if (in.bad()) return {};
    return sha.finalHex();
}

bool fileExists(const std::wstring& path) {
    std::error_code ec;
    return fs::is_regular_file(fs::path(path), ec);
}

uint64_t fileSize(const std::wstring& path) {
    std::error_code ec;
    auto n = fs::file_size(fs::path(path), ec);
    return ec ? 0 : static_cast<uint64_t>(n);
}

int64_t fileMtime(const std::wstring& path) {
    std::error_code ec;
    auto t = fs::last_write_time(fs::path(path), ec);
    if (ec) return 0;
    return static_cast<int64_t>(t.time_since_epoch().count());
}

bool samePathKey(const std::wstring& a, const std::wstring& b) {
    return StoragePaths::normalizePathKey(a) == StoragePaths::normalizePathKey(b);
}

bool writeTextAtomic(const std::wstring& path, const std::string& data) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::wstring temp = path + L".tmp_" + std::to_wstring(GetCurrentProcessId());
    {
        std::ofstream out(fs::path(temp), std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        out.flush();
        if (!out.good()) return false;
    }
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

std::string readTextFile(const std::wstring& path) {
    std::ifstream in(fs::path(path), std::ios::binary);
    if (!in.is_open()) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool copyFileAtomic(const std::wstring& source, const std::wstring& target, bool overwrite) {
    std::error_code ec;
    fs::create_directories(fs::path(target).parent_path(), ec);
    const std::wstring temp = target + L".jewelflow_tmp_" +
        std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(fileSize(source));
    {
        std::ifstream in(fs::path(source), std::ios::binary);
        std::ofstream out(fs::path(temp), std::ios::binary | std::ios::trunc);
        if (!in.is_open() || !out.is_open()) return false;
        char buf[64 * 1024];
        while (in) {
            in.read(buf, sizeof(buf));
            const std::streamsize n = in.gcount();
            if (n > 0) out.write(buf, n);
        }
        if (in.bad() || !out.good()) {
            out.close();
            DeleteFileW(temp.c_str());
            return false;
        }
        out.flush();
    }
    if (!MoveFileExW(temp.c_str(), target.c_str(),
                     overwrite ? (MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
                               : MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

uint64_t freeBytesAt(const std::wstring& path, const Options& options) {
    if (options.freeSpaceProvider) return options.freeSpaceProvider(path);
    std::error_code ec;
    fs::path p(path);
    while (!p.empty() && !fs::exists(p, ec)) {
        auto parent = p.parent_path();
        if (parent == p) break;
        p = parent;
    }
    ULARGE_INTEGER freeAvail{};
    if (!GetDiskFreeSpaceExW(p.c_str(), &freeAvail, nullptr, nullptr)) return UINT64_MAX;
    return static_cast<uint64_t>(freeAvail.QuadPart);
}

bool backupIfNotExists(const std::wstring& source, const std::wstring& backupDir,
                       const std::wstring& backupName) {
    if (!fileExists(source)) return true;
    std::error_code ec;
    fs::create_directories(fs::path(backupDir), ec);
    const std::wstring dest = (fs::path(backupDir) / backupName).wstring();
    if (fileExists(dest)) return true;
    return copyFileAtomic(source, dest, false);
}

std::wstring baseLower(const std::wstring& path) {
    std::wstring name = fs::path(path).filename().wstring();
    for (wchar_t& c : name) c = static_cast<wchar_t>(towlower(c));
    return name;
}

bool hasAudioPrefix(const std::wstring& baseLowerName) {
    return baseLowerName.rfind(L"ym_", 0) == 0 || baseLowerName.rfind(L"sc_", 0) == 0 ||
           baseLowerName.rfind(L"vk_", 0) == 0;
}

bool isCoverFile(const std::wstring& path) {
    std::wstring ext = fs::path(path).extension().wstring();
    for (wchar_t& c : ext) c = static_cast<wchar_t>(towlower(c));
    return ext == L".jpg" || ext == L".jpeg" || ext == L".png" || ext == L".webp";
}

void collectFilesRecursive(const std::wstring& dir, std::vector<std::wstring>& out) {
    std::error_code ec;
    if (!fs::is_directory(fs::path(dir), ec)) return;
    std::vector<std::wstring> pending;
    pending.push_back(dir);
    while (!pending.empty()) {
        std::wstring current = std::move(pending.back());
        pending.pop_back();
        std::wstring pattern = current;
        if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/') pattern.push_back(L'\\');
        pattern.push_back(L'*');
        WIN32_FIND_DATAW data{};
        HANDLE handle = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data,
                                         FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (handle == INVALID_HANDLE_VALUE) continue;
        do {
            if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) continue;
            std::wstring full = current;
            if (!full.empty() && full.back() != L'\\' && full.back() != L'/') full.push_back(L'\\');
            full += data.cFileName;
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!(data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) pending.push_back(std::move(full));
            } else if (!(data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                out.push_back(std::move(full));
            }
        } while (FindNextFileW(handle, &data));
        FindClose(handle);
    }
}

struct JournalEntry {
    bool done = false;
    std::string hash;
    uint64_t size = 0;
    std::wstring source;
    std::wstring target;
    int64_t mtime = 0;
};

struct Journal {
    std::map<std::string, JournalEntry> entries;
    std::string lastStatus = "none";

    void load(const std::wstring& path) {
        const std::string text = readTextFile(path);
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("last_status=", 0) == 0) {
                lastStatus = line.substr(12);
                continue;
            }
            if (line.rfind("done\t", 0) != 0) continue;
            std::vector<std::string> fields;
            size_t start = 0;
            while (true) {
                size_t tab = line.find('\t', start);
                if (tab == std::string::npos) { fields.push_back(line.substr(start)); break; }
                fields.push_back(line.substr(start, tab - start));
                start = tab + 1;
            }
            if (fields.size() < 6) continue;
            JournalEntry e;
            e.done = true;
            e.hash = fields[1];
            try { e.size = std::stoull(fields[2]); } catch (...) { continue; }
            e.source = StoragePaths::utf8ToWide(fields[3]);
            e.target = StoragePaths::utf8ToWide(fields[4]);
            try { e.mtime = std::stoll(fields[5]); } catch (...) { e.mtime = 0; }
            entries[StoragePaths::normalizePathKey(e.source)] = e;
            entries[StoragePaths::normalizePathKey(e.target)] = e;
        }
    }

    bool save(const std::wstring& path) const {
        std::ostringstream out;
        out << "version=1\n";
        out << "last_status=" << lastStatus << "\n";
        std::set<std::string> written;
        for (const auto& kv : entries) {
            const JournalEntry& e = kv.second;
            if (!e.done) continue;
            std::string srcKey = StoragePaths::normalizePathKey(e.source);
            if (!written.insert(srcKey).second) continue;
            out << "done\t" << e.hash << "\t" << e.size << "\t"
                << StoragePaths::wideToUtf8(e.source) << "\t"
                << StoragePaths::wideToUtf8(e.target) << "\t" << e.mtime << "\n";
        }
        return writeTextAtomic(path, out.str());
    }
};

struct Job {
    enum class Kind { Audio, Cover };
    Kind kind = Kind::Audio;
    std::wstring source;
    std::wstring target;
    std::string sourceKey;
    uint64_t size = 0;
    std::string sha;
    bool reused = false;
    bool failed = false;
};

std::wstring routeTargetDir(const Job::Kind kind, const std::wstring& source,
                            const StoragePaths::Layout& layout) {
    if (kind == Job::Kind::Cover) return layout.cacheCovers;
    const std::wstring base = baseLower(source);
    if (base.rfind(L"ym_", 0) == 0) return layout.musicYandex;
    if (base.rfind(L"sc_", 0) == 0) return layout.musicSoundCloud;
    if (base.rfind(L"vk_", 0) == 0) return layout.musicVk;
    std::wstring parent = baseLower(fs::path(source).parent_path().filename().wstring());
    if (parent.find(L"vk") != std::wstring::npos) return layout.musicVk;
    if (parent.find(L"soundcloud") != std::wstring::npos) return layout.musicSoundCloud;
    return layout.musicYandex;
}

std::wstring uniqueCandidateName(const std::wstring& basename, int suffix) {
    if (suffix <= 1) return basename;
    fs::path p(basename);
    return p.stem().wstring() + L"__" + std::to_wstring(suffix) + p.extension().wstring();
}

bool loadPlaylistReferences(const StoragePaths::Layout& layout, const std::wstring& exeDir,
                            std::vector<std::wstring>& playlistLines,
                            std::vector<std::pair<std::wstring, std::wstring>>& aliases) {
    std::wstring path = fileExists(layout.playlistFile) ? layout.playlistFile :
                        (fs::path(exeDir) / L"playlist.txt").wstring();
    if (!fileExists(path)) return false;
    const std::string text = readTextFile(path);
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        playlistLines.push_back(StoragePaths::utf8ToWide(line));
    }
    return true;
}

void addReferencedAliases(const std::wstring& path,
                          std::unordered_map<std::string, std::vector<std::wstring>>& aliases) {
    if (path.empty()) return;
    const std::string key = StoragePaths::normalizePathKey(path);
    auto& list = aliases[key];
    if (std::find(list.begin(), list.end(), path) == list.end()) list.push_back(path);
}

bool pathInKnownLegacyRoot(const std::wstring& path, const StoragePaths::Layout& layout,
                           const std::wstring& exeDir) {
    const std::string key = StoragePaths::normalizePathKey(path);
    auto startsWith = [&](const std::wstring& root) {
        if (root.empty()) return false;
        const std::string rootKey = StoragePaths::normalizePathKey(root);
        if (rootKey.empty() || key.size() < rootKey.size()) return false;
        if (key.compare(0, rootKey.size(), rootKey) != 0) return false;
        if (key.size() == rootKey.size()) return true;
        return rootKey.back() == '\\' || key[rootKey.size()] == '\\';
    };
    return startsWith(layout.runtimeRoot) || startsWith(layout.musicRoot) ||
           startsWith(layout.cacheRoot) || startsWith(layout.dataRoot + L"\\VK") ||
           startsWith((fs::path(exeDir) / L"yandex_cache").wstring()) ||
           startsWith((fs::path(exeDir) / L"covers_cache").wstring()) ||
           startsWith((fs::path(exeDir) / L"lyrics_cache").wstring());
}

std::vector<std::wstring> runtimeSubdirs(const std::wstring& runtimeRoot) {
    std::vector<std::wstring> result;
    std::error_code ec;
    if (!fs::is_directory(fs::path(runtimeRoot), ec)) return result;
    for (fs::directory_iterator it(fs::path(runtimeRoot), fs::directory_options::skip_permission_denied, ec), end;
         it != end; it.increment(ec)) {
        if (ec) { ec.clear(); continue; }
        std::error_code fec;
        if (it->is_directory(fec)) result.push_back(it->path().wstring());
    }
    std::sort(result.begin(), result.end());
    return result;
}

void collectLegacySources(const StoragePaths::Layout& layout, const std::wstring& exeDir,
                          std::vector<std::wstring>& audioSources,
                          std::vector<std::wstring>& coverSources,
                          std::vector<std::wstring>& lyricsDirs,
                          std::vector<std::wstring>& keySources) {
    std::vector<std::wstring> runtimeDirs = runtimeSubdirs(layout.runtimeRoot);
    const auto exeRuntime = runtimeSubdirs((fs::path(exeDir) / L"runtime").wstring());
    runtimeDirs.insert(runtimeDirs.end(), exeRuntime.begin(), exeRuntime.end());

    std::vector<std::wstring> dirsToScanAudio;
    std::vector<std::wstring> dirsToScanCovers;
    const std::wstring exeYandex = (fs::path(exeDir) / L"yandex_cache").wstring();
    const std::wstring exeCovers = (fs::path(exeDir) / L"covers_cache").wstring();
    const std::wstring exeLyrics = (fs::path(exeDir) / L"lyrics_cache").wstring();
    const std::wstring rootYandex = (fs::path(layout.dataRoot) / L"yandex_cache").wstring();
    const std::wstring rootCovers = (fs::path(layout.dataRoot) / L"covers_cache").wstring();
    const std::wstring vkCache = (fs::path(layout.dataRoot) / L"VK" / L"cache").wstring();
    const std::wstring vkCovers = (fs::path(layout.dataRoot) / L"VK" / L"covers").wstring();

    dirsToScanAudio.push_back(exeYandex);
    dirsToScanAudio.push_back(rootYandex);
    dirsToScanAudio.push_back(vkCache);
    dirsToScanCovers.push_back(exeCovers);
    dirsToScanCovers.push_back(rootCovers);
    dirsToScanCovers.push_back(vkCovers);
    if (fs::is_directory(fs::path(exeLyrics))) lyricsDirs.push_back(exeLyrics);
    const std::wstring rootLyrics = (fs::path(layout.dataRoot) / L"lyrics_cache").wstring();
    if (fs::is_directory(fs::path(rootLyrics))) lyricsDirs.push_back(rootLyrics);

    for (const auto& rd : runtimeDirs) {
        dirsToScanAudio.push_back((fs::path(rd) / L"yandex_cache").wstring());
        dirsToScanCovers.push_back((fs::path(rd) / L"covers_cache").wstring());
        const std::wstring rl = (fs::path(rd) / L"lyrics_cache").wstring();
        if (fs::is_directory(fs::path(rl))) lyricsDirs.push_back(rl);
        const std::wstring key = (fs::path(rd) / L"ym_bridge.key").wstring();
        if (fileExists(key)) keySources.push_back(key);
    }
    const std::wstring exeKey = (fs::path(exeDir) / L"ym_bridge.key").wstring();
    if (fileExists(exeKey)) keySources.push_back(exeKey);
    const std::wstring rootKey = (fs::path(layout.dataRoot) / L"ym_bridge.key").wstring();
    if (fileExists(rootKey)) keySources.push_back(rootKey);

    std::unordered_set<std::string> seenAudio;
    for (const auto& dir : dirsToScanAudio) {
        std::vector<std::wstring> files;
        collectFilesRecursive(dir, files);
        for (const auto& file : files) {
            if (!StoragePaths::isSupportedAudioExtension(file)) continue;
            const std::wstring base = baseLower(file);
            if (!hasAudioPrefix(base)) continue;
            const std::string key = StoragePaths::normalizePathKey(file);
            if (seenAudio.insert(key).second) audioSources.push_back(file);
        }
    }
    std::unordered_set<std::string> seenCovers;
    for (const auto& dir : dirsToScanCovers) {
        std::vector<std::wstring> files;
        collectFilesRecursive(dir, files);
        for (const auto& file : files) {
            if (!isCoverFile(file)) continue;
            const std::string key = StoragePaths::normalizePathKey(file);
            if (seenCovers.insert(key).second) coverSources.push_back(file);
        }
    }
}

bool copyDatabaseWithSqliteBackup(const std::wstring& source, const std::wstring& target) {
    std::error_code ec;
    fs::create_directories(fs::path(target).parent_path(), ec);
    sqlite3* src = nullptr;
    sqlite3* dst = nullptr;
    bool ok = false;
    const std::string srcUtf8 = StoragePaths::wideToUtf8(source);
    const std::string dstUtf8 = StoragePaths::wideToUtf8(target);
    if (sqlite3_open_v2(srcUtf8.c_str(), &src, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
        if (src) { sqlite3_close(src); src = nullptr; }
        if (sqlite3_open_v2(srcUtf8.c_str(), &src, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
            if (src) sqlite3_close(src);
            return false;
        }
    }
    if (sqlite3_open_v2(dstUtf8.c_str(), &dst, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        if (src) sqlite3_close(src);
        if (dst) sqlite3_close(dst);
        return false;
    }
    sqlite3_backup* backup = sqlite3_backup_init(dst, "main", src, "main");
    if (backup) {
        const int rc = sqlite3_backup_step(backup, -1);
        sqlite3_backup_finish(backup);
        ok = (rc == SQLITE_DONE);
    }
    sqlite3_close(dst);
    sqlite3_close(src);
    return ok;
}

bool updateDatabasePaths(const std::wstring& dbPath,
                         const std::unordered_map<std::string, std::wstring>& audioMap,
                         const std::unordered_map<std::string, std::wstring>& coverMap) {
    if (!fileExists(dbPath)) return true;
    sqlite3* db = nullptr;
    const std::string utf8 = StoragePaths::wideToUtf8(dbPath);
    if (sqlite3_open_v2(utf8.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return false;
    }
    bool ok = true;
    sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
    sqlite3_stmt* select = nullptr;
    std::vector<std::pair<std::string, std::string>> updates;
    if (sqlite3_prepare_v2(db, "SELECT path, cover FROM tracks_v1", -1, &select, nullptr) == SQLITE_OK) {
        while (sqlite3_step(select) == SQLITE_ROW) {
            const char* p = reinterpret_cast<const char*>(sqlite3_column_text(select, 0));
            const char* c = reinterpret_cast<const char*>(sqlite3_column_text(select, 1));
            if (p) {
                const std::wstring wide = StoragePaths::utf8ToWide(p);
                const auto it = audioMap.find(StoragePaths::normalizePathKey(wide));
                if (it != audioMap.end() && it->second != wide) {
                    updates.push_back({std::string(p), StoragePaths::wideToUtf8(it->second)});
                }
            }
            if (c) {
                const std::wstring wide = StoragePaths::utf8ToWide(c);
                const auto it = coverMap.find(StoragePaths::normalizePathKey(wide));
                if (it != coverMap.end() && it->second != wide) {
                    sqlite3_stmt* upd = nullptr;
                    if (sqlite3_prepare_v2(db, "UPDATE tracks_v1 SET cover=?1 WHERE cover=?2", -1, &upd, nullptr) == SQLITE_OK) {
                        const std::string nv = StoragePaths::wideToUtf8(it->second);
                        sqlite3_bind_text(upd, 1, nv.c_str(), -1, SQLITE_TRANSIENT);
                        sqlite3_bind_text(upd, 2, c, -1, SQLITE_TRANSIENT);
                        sqlite3_step(upd);
                        sqlite3_finalize(upd);
                    }
                }
            }
        }
        sqlite3_finalize(select);
    }
    for (const auto& pair : updates) {
        sqlite3_stmt* upd = nullptr;
        if (sqlite3_prepare_v2(db, "UPDATE OR IGNORE tracks_v1 SET path=?1 WHERE path=?2", -1, &upd, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(upd, 1, pair.second.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(upd, 2, pair.first.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(upd) != SQLITE_DONE) ok = false;
            sqlite3_finalize(upd);
        } else {
            ok = false;
        }
    }
    sqlite3_exec(db, ok ? "COMMIT" : "ROLLBACK", nullptr, nullptr, nullptr);
    sqlite3_close(db);
    return ok;
}

} // namespace

std::string sha256FileForTest(const std::wstring& path) {
    return sha256File(path);
}

std::string fileStampString(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) return "0\t0\t0";
    if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return "0\t0\t0";
    const uint64_t size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    const int64_t mtime = (static_cast<int64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) |
                          info.ftLastWriteTime.dwLowDateTime;
    return "1\t" + std::to_string(size) + "\t" + std::to_string(mtime);
}

std::string legacySourcesFingerprint(const std::vector<std::wstring>& audioSources,
                                     const std::vector<std::wstring>& coverSources,
                                     const std::vector<std::wstring>& lyricsDirs,
                                     const std::vector<std::wstring>& keySources) {
    std::vector<std::string> items;
    items.reserve(audioSources.size() + coverSources.size() + keySources.size() + 32);
    auto addFile = [&](char tag, const std::wstring& path) {
        items.push_back(std::string(1, tag) + "\t" + StoragePaths::normalizePathKey(path) + "\t" + fileStampString(path));
    };
    for (const auto& p : audioSources) addFile('A', p);
    for (const auto& p : coverSources) addFile('C', p);
    for (const auto& p : keySources) addFile('K', p);
    for (const auto& dir : lyricsDirs) {
        std::error_code ec;
        if (!fs::is_directory(fs::path(dir), ec)) continue;
        std::vector<std::string> files;
        for (fs::recursive_directory_iterator it(fs::path(dir), fs::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            std::error_code fileEc;
            if (!it->is_regular_file(fileEc)) continue;
            const std::wstring p = it->path().wstring();
            files.push_back(StoragePaths::normalizePathKey(p) + "\t" + fileStampString(p));
        }
        std::sort(files.begin(), files.end());
        for (const auto& f : files) items.push_back("L\t" + f);
    }
    std::sort(items.begin(), items.end());
    uint64_t hash = 14695981039346656037ULL;
    for (const auto& item : items) {
        for (unsigned char c : item) {
            hash ^= c;
            hash *= 1099511628211ULL;
        }
        hash ^= 0xFFu;
        hash *= 1099511628211ULL;
    }
    static constexpr char hex[] = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 0; i < 16; ++i) out[i] = hex[(hash >> ((15 - i) * 4)) & 0xF];
    return out;
}

bool loadMigrationMarker(const StoragePaths::Layout& layout, const std::wstring& exeDir,
                         std::unordered_map<std::string, std::string>& fields) {
    const std::wstring markerPath = layout.migrationJournal + L".complete";
    if (!fileExists(markerPath) || !fileExists(layout.migrationJournal)) return false;
    std::istringstream in(readTextFile(markerPath));
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        fields[line.substr(0, eq)] = line.substr(eq + 1);
    }
    const auto version = fields["version"];
    if (version != "1" && version != "2") return false;
    if (fields["data_root"] != StoragePaths::normalizePathKey(layout.dataRoot)) return false;
    if (fields["exe_dir"] != StoragePaths::normalizePathKey(exeDir)) return false;
    if (fields["journal"] != fileStampString(layout.migrationJournal)) return false;
    return true;
}

bool fastPathCommonValid(const StoragePaths::Layout& layout, const std::wstring& exeDir,
                         const std::vector<std::wstring>& keySources) {
    if (!fileExists(layout.bridgeKeyFile) && !keySources.empty()) return false;
    const std::wstring legacyDb = (fs::path(exeDir) / L"library-index.sqlite").wstring();
    if (!fileExists(layout.databaseFile) && fileExists(legacyDb)) return false;
    return true;
}

bool migrationFastPathValid(const StoragePaths::Layout& layout, const std::wstring& exeDir,
                            const std::vector<std::wstring>& keySources,
                            const std::string& currentFingerprint,
                            const std::unordered_map<std::string, std::string>& fields) {
    if (fields.at("version") != "2") return false;
    if (fields.at("sources") != currentFingerprint) return false;
    return fastPathCommonValid(layout, exeDir, keySources);
}

// One-time migration from v1 marker: previous fingerprint included current Cache/Lyrics,
// so verify discovered legacy entries against the completed journal instead of rescanning it.
bool migrationLegacyFastPathValid(const StoragePaths::Layout& layout, const std::wstring& exeDir,
                                  const std::vector<std::wstring>& keySources,
                                  const std::vector<std::wstring>& audioSources,
                                  const std::vector<std::wstring>& coverSources,
                                  const std::vector<std::wstring>& lyricsDirs) {
    if (!fastPathCommonValid(layout, exeDir, keySources)) return false;
    Journal journal;
    journal.load(layout.migrationJournal);
    if (journal.lastStatus != "success") return false;
    auto sourceDone = [&](const std::wstring& source) {
        const auto it = journal.entries.find(StoragePaths::normalizePathKey(source));
        if (it == journal.entries.end() || !it->second.done || it->second.target.empty()) return false;
        if (!fileExists(it->second.target)) return false;
        return fileSize(source) == it->second.size && fileSize(it->second.target) == it->second.size;
    };
    for (const auto& source : audioSources) {
        if (!sourceDone(source)) return false;
    }
    for (const auto& source : coverSources) {
        if (!sourceDone(source)) return false;
    }
    for (const auto& dir : lyricsDirs) {
        std::vector<std::wstring> files;
        collectFilesRecursive(dir, files);
        for (const auto& file : files) {
            const std::wstring name = fs::path(file).filename().wstring();
            if (!fileExists((fs::path(layout.cacheLyrics) / name).wstring())) return false;
        }
    }
    return true;
}

void writeMigrationFastPathMarker(const StoragePaths::Layout& layout, const std::wstring& exeDir,
                                  const std::string& sourceFingerprint) {
    std::string marker;
    marker += "version=2\n";
    marker += "data_root=" + StoragePaths::normalizePathKey(layout.dataRoot) + "\n";
    marker += "exe_dir=" + StoragePaths::normalizePathKey(exeDir) + "\n";
    marker += "journal=" + fileStampString(layout.migrationJournal) + "\n";
    marker += "sources=" + sourceFingerprint + "\n";
    writeTextAtomic(layout.migrationJournal + L".complete", marker);
}

bool isMigrationNeeded(const Options& options) {
    const StoragePaths::Layout l = options.dataRootOverride.empty()
        ? StoragePaths::layout()
        : StoragePaths::makeLayout(options.dataRootOverride);
    const std::wstring exeDir = options.exeDirOverride.empty() ? StoragePaths::exeDir() : options.exeDirOverride;
    if (fileExists((fs::path(exeDir) / L"playlist.txt").wstring()) && !fileExists(l.playlistFile)) return true;
    if (fileExists((fs::path(exeDir) / L"settings.cfg").wstring()) && !fileExists(l.settingsFile)) return true;
    std::vector<std::wstring> audio, covers, lyrics, keys;
    collectLegacySources(l, exeDir, audio, covers, lyrics, keys);
    return !audio.empty() || !covers.empty();
}

Report run(const Options& options) {
    Report report;
    report.dryRun = options.dryRun || StoragePaths::isDryRunRequested();
    const StoragePaths::Layout layout = options.dataRootOverride.empty()
        ? StoragePaths::layout()
        : StoragePaths::makeLayout(options.dataRootOverride);
    const std::wstring exeDir = options.exeDirOverride.empty() ? StoragePaths::exeDir() : options.exeDirOverride;
    const auto started = std::chrono::steady_clock::now();
    auto progress = [&](size_t done, size_t total, const std::wstring& path) {
        if (options.progress) options.progress(done, total, path);
    };

    std::vector<std::wstring> playlistLines;
    std::vector<std::pair<std::wstring, std::wstring>> aliasPairs;
    std::unordered_map<std::string, std::vector<std::wstring>> referencedAliases;
    const std::wstring playlistSource = fileExists(layout.playlistFile)
        ? layout.playlistFile : (fs::path(exeDir) / L"playlist.txt").wstring();
    if (fileExists(playlistSource)) {
        const std::string text = readTextFile(playlistSource);
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const std::wstring wide = StoragePaths::utf8ToWide(line);
            addReferencedAliases(wide, referencedAliases);
        }
    }
    const std::wstring settingsSource = fileExists(layout.settingsFile)
        ? layout.settingsFile : (fs::path(exeDir) / L"settings.cfg").wstring();
    if (fileExists(settingsSource)) {
        std::istringstream in(readTextFile(settingsSource));
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("lastTrackPath=", 0) == 0) {
                addReferencedAliases(StoragePaths::utf8ToWide(line.substr(14)), referencedAliases);
            }
        }
    }

    std::vector<std::wstring> audioSources, coverSources, lyricsDirs, keySources;
    collectLegacySources(layout, exeDir, audioSources, coverSources, lyricsDirs, keySources);
    // Добавляем явно упомянутые в библиотеке/настройках старые файлы, если они
    // находятся в известных каталогах JewelFlow (локальные файлы пользователя не трогаем).
    {
        std::unordered_set<std::string> seen;
        for (const auto& a : audioSources) seen.insert(StoragePaths::normalizePathKey(a));
        for (const auto& kv : referencedAliases) {
            for (const auto& p : kv.second) {
                if (!fileExists(p) || !StoragePaths::isSupportedAudioExtension(p)) continue;
                if (!pathInKnownLegacyRoot(p, layout, exeDir)) continue;
                if (seen.insert(kv.first).second) audioSources.push_back(p);
            }
        }
    }
    std::sort(audioSources.begin(), audioSources.end());
    std::sort(coverSources.begin(), coverSources.end());

    const std::string currentSourceFingerprint = legacySourcesFingerprint(audioSources, coverSources, lyricsDirs, keySources);
    if (!report.dryRun) {
        std::unordered_map<std::string, std::string> markerFields;
        const bool markerHeaderValid = loadMigrationMarker(layout, exeDir, markerFields);
        if (markerHeaderValid) {
            if (migrationFastPathValid(layout, exeDir, keySources, currentSourceFingerprint, markerFields)) {
                report.success = true;
                return report;
            }
            if (markerFields["version"] == "1" &&
                migrationLegacyFastPathValid(layout, exeDir, keySources, audioSources, coverSources, lyricsDirs)) {
                writeMigrationFastPathMarker(layout, exeDir, currentSourceFingerprint);
                report.success = true;
                return report;
            }
        }
        std::error_code markerEc;
        fs::remove(layout.migrationJournal + L".complete", markerEc);
    }

    Journal journal;
    journal.load(layout.migrationJournal);

    std::vector<Job> audioJobs, coverJobs;
    std::unordered_map<std::string, size_t> plannedAudioTargets, plannedCoverTargets;
    auto allJobs = [&]() -> std::vector<Job*> {
        std::vector<Job*> v;
        for (auto& j : audioJobs) v.push_back(&j);
        for (auto& j : coverJobs) v.push_back(&j);
        return v;
    };

    bool planFailed = false;
    auto planSources = [&](const std::vector<std::wstring>& sources, Job::Kind kind,
                           std::vector<Job>& jobs,
                           std::unordered_map<std::string, size_t>& plannedTargets) {
        for (const auto& source : sources) {
            std::error_code ec;
            if (!fileExists(source)) continue;
            Job job;
            job.kind = kind;
            job.source = source;
            job.sourceKey = StoragePaths::normalizePathKey(source);
            job.size = fileSize(source);
            progress(0, 0, source);

            auto journalIt = journal.entries.find(job.sourceKey);
            if (journalIt != journal.entries.end() && journalIt->second.done) {
                const JournalEntry& je = journalIt->second;
                if (fileExists(je.target) && je.size == job.size && fileSize(je.target) == je.size &&
                    fileMtime(je.target) == je.mtime) {
                    job.target = je.target;
                    job.sha = je.hash;
                    job.reused = true;
                    jobs.push_back(std::move(job));
                    continue;
                }
            }

            const std::wstring targetDir = routeTargetDir(kind, source, layout);
            const std::wstring basename = fs::path(source).filename().wstring();
            int suffix = 1;
            bool placed = false;
            while (!placed && suffix < 10000) {
                const std::wstring candidate = (fs::path(targetDir) / uniqueCandidateName(basename, suffix)).wstring();
                const std::string targetKey = StoragePaths::normalizePathKey(candidate);
                auto planned = plannedTargets.find(targetKey);
                if (planned != plannedTargets.end()) {
                    Job& existing = jobs[planned->second];
                    if (existing.size == job.size) {
                        if (job.sha.empty()) job.sha = sha256File(source);
                        if (existing.sha.empty()) existing.sha = sha256File(existing.source);
                        if (!job.sha.empty() && job.sha == existing.sha) {
                            job.target = existing.target;
                            job.reused = true;
                            placed = true;
                            break;
                        }
                    }
                    if (suffix == 1) report.conflicts++;
                    ++suffix;
                    continue;
                }
                if (fileExists(candidate)) {
                    if (job.sha.empty()) job.sha = sha256File(source);
                    const std::string targetSha = sha256File(candidate);
                    if (!job.sha.empty() && job.sha == targetSha && fileSize(candidate) == job.size) {
                        job.target = candidate;
                        job.reused = true;
                        placed = true;
                        break;
                    }
                    if (suffix == 1) report.conflicts++;
                    ++suffix;
                    continue;
                }
                job.target = candidate;
                placed = true;
            }
            if (!placed) {
                report.errors++;
                report.messages.push_back(L"Не удалось подобрать свободное имя для: " + source);
                planFailed = true;
                continue;
            }
            const std::string targetKey = StoragePaths::normalizePathKey(job.target);
            const size_t idx = jobs.size();
            if (!job.reused) {
                plannedTargets[targetKey] = idx;
                report.filesPlanned++;
                report.bytesPlanned += job.size;
            } else {
                report.filesSkipped++;
            }
            jobs.push_back(std::move(job));
        }
    };

    planSources(audioSources, Job::Kind::Audio, audioJobs, plannedAudioTargets);
    planSources(coverSources, Job::Kind::Cover, coverJobs, plannedCoverTargets);
    (void)allJobs;

    if (!report.dryRun) {
        std::error_code ec;
        for (const auto& dir : {layout.musicYandex, layout.musicSoundCloud, layout.musicVk,
                                layout.cacheCovers, layout.cacheLyrics, layout.cacheNormalization,
                                layout.databaseRoot, layout.configRoot}) {
            fs::create_directories(fs::path(dir), ec);
        }
    }

    const std::wstring spaceCheckPath = fs::is_directory(fs::path(layout.musicRoot)) ? layout.musicRoot : layout.dataRoot;
    report.freeBytes = freeBytesAt(spaceCheckPath, options);
    if (report.freeBytes != UINT64_MAX && report.freeBytes < report.bytesPlanned) {
        report.insufficientSpace = true;
        report.messages.push_back(L"Недостаточно свободного места для переноса музыки");
        journal.lastStatus = "failed_no_space";
        if (!report.dryRun && fileExists(layout.migrationJournal)) journal.save(layout.migrationJournal);
        report.success = false;
        return report;
    }

    if (report.dryRun) {
        for (const auto& j : audioJobs) report.mappings.push_back({j.source, j.target});
        report.success = report.errors == 0;
        report.messages.push_back(L"Файлов к переносу: " + std::to_wstring(report.filesPlanned) +
            L", байт: " + std::to_wstring(report.bytesPlanned) +
            L", конфликтов: " + std::to_wstring(report.conflicts));
        return report;
    }

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\JewelFlowStorageMigrationLock");
    if (!mutex) {
        report.busy = true;
        return report;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        report.busy = true;
        report.messages.push_back(L"Миграция уже выполняется другим экземпляром JewelFlow");
        return report;
    }
    struct MutexGuard {
        HANDLE h;
        ~MutexGuard() { if (h) { ReleaseMutex(h); CloseHandle(h); } }
    } guard{mutex};

    const std::wstring backupDir = (fs::path(layout.configRoot) / L"backups").wstring();
    backupIfNotExists((fs::path(exeDir) / L"playlist.txt").wstring(), backupDir, L"legacy_playlist.txt");
    backupIfNotExists((fs::path(exeDir) / L"settings.cfg").wstring(), backupDir, L"legacy_settings.cfg");
    backupIfNotExists((fs::path(exeDir) / L"library-index.sqlite").wstring(), backupDir, L"legacy_library-index.sqlite");
    backupIfNotExists((fs::path(exeDir) / L"normalization-cache-v2.txt").wstring(), backupDir, L"legacy_normalization-cache-v2.txt");

    auto processJobs = [&](std::vector<Job>& jobs, size_t& copiedCount) {
        for (Job& job : jobs) {
            if (job.reused || job.failed) continue;
            if (options.abortAfterCopies > 0 && copiedCount >= options.abortAfterCopies) {
                report.interrupted = true;
                break;
            }
            progress(copiedCount, report.filesPlanned, job.source);
            if (!options.failSourcePath.empty() &&
                StoragePaths::normalizePathKey(options.failSourcePath) == job.sourceKey) {
                job.failed = true;
                report.errors++;
                report.messages.push_back(L"Ошибка чтения исходного файла: " + job.source);
                continue;
            }
            const uint64_t sourceSizeBefore = fileSize(job.source);
            const int64_t sourceMtimeBefore = fileMtime(job.source);
            const std::string shaBefore = sha256File(job.source);
            if (shaBefore.empty() || sourceSizeBefore != job.size) {
                job.failed = true;
                report.errors++;
                report.messages.push_back(L"Источник недоступен или повреждён: " + job.source);
                continue;
            }
            std::error_code ec;
            fs::create_directories(fs::path(job.target).parent_path(), ec);
            const std::wstring temp = job.target + L".jewelflow_tmp_" +
                std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(copiedCount);
            bool copyOk = false;
            {
                std::ifstream in(fs::path(job.source), std::ios::binary);
                std::ofstream out(fs::path(temp), std::ios::binary | std::ios::trunc);
                if (in.is_open() && out.is_open()) {
                    char buf[64 * 1024];
                    while (in) {
                        in.read(buf, sizeof(buf));
                        const std::streamsize n = in.gcount();
                        if (n > 0) out.write(buf, n);
                    }
                    out.flush();
                    copyOk = !in.bad() && out.good();
                }
            }
            if (!copyOk) {
                DeleteFileW(temp.c_str());
                job.failed = true;
                report.errors++;
                report.messages.push_back(L"Не удалось скопировать файл: " + job.source);
                continue;
            }
            const uint64_t targetSize = fileSize(temp);
            const std::string shaTarget = sha256File(temp);
            const std::string shaAfter = sha256File(job.source);
            const bool sourceStable = shaAfter == shaBefore && fileSize(job.source) == sourceSizeBefore &&
                                      fileMtime(job.source) == sourceMtimeBefore;
            bool published = targetSize == job.size && shaTarget == shaBefore && sourceStable;
            if (published) {
                HANDLE hSrc = CreateFileW(job.source.c_str(), GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
                HANDLE hTmp = CreateFileW(temp.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
                if (hSrc != INVALID_HANDLE_VALUE && hTmp != INVALID_HANDLE_VALUE) {
                    FILETIME creation{}, access{}, write{};
                    if (GetFileTime(hSrc, &creation, &access, &write)) SetFileTime(hTmp, &creation, &access, &write);
                }
                if (hSrc != INVALID_HANDLE_VALUE) CloseHandle(hSrc);
                if (hTmp != INVALID_HANDLE_VALUE) CloseHandle(hTmp);
            }
            if (published) {
                if (!MoveFileExW(temp.c_str(), job.target.c_str(), MOVEFILE_WRITE_THROUGH)) {
                    const DWORD err = GetLastError();
                    if (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS) {
                        if (fileSize(job.target) == job.size && sha256File(job.target) == shaBefore) {
                            DeleteFileW(temp.c_str());
                            job.reused = true;
                            job.sha = shaBefore;
                            published = true;
                        } else {
                            DeleteFileW(temp.c_str());
                            published = false;
                        }
                    } else {
                        DeleteFileW(temp.c_str());
                        published = false;
                    }
                }
            } else {
                DeleteFileW(temp.c_str());
            }
            if (!published) {
                job.failed = true;
                report.errors++;
                report.messages.push_back(L"Проверка целостности копии не пройдена: " + job.source);
                continue;
            }
            if (!job.reused) {
                report.filesCopied++;
                report.bytesCopied += job.size;
                copiedCount++;
            }
            job.sha = shaBefore;
            if (!job.reused) {
                // copy mtime of source to target through handle was done before publish
            }
            JournalEntry je;
            je.done = true;
            je.hash = job.sha;
            je.size = job.size;
            je.source = job.source;
            je.target = job.target;
            je.mtime = fileMtime(job.target);
            journal.entries[job.sourceKey] = je;
            journal.lastStatus = "in_progress";
            journal.save(layout.migrationJournal);
        }
    };

    size_t copiedAudio = 0, copiedCovers = 0;
    processJobs(audioJobs, copiedAudio);
    if (!report.interrupted) processJobs(coverJobs, copiedCovers);
    // ?????????????????? ?????????? ????? ???? ????????? ? ???????, ?????
    // ??? ????????? ??????? ?? ?????????????? ?? ????????.
    for (auto* list : {&audioJobs, &coverJobs}) {
        for (const auto& job : *list) {
            if (job.failed || job.target.empty() || job.sha.empty()) continue;
            if (journal.entries.find(job.sourceKey) != journal.entries.end()) continue;
            JournalEntry je;
            je.done = true;
            je.hash = job.sha;
            je.size = job.size;
            je.source = job.source;
            je.target = job.target;
            je.mtime = fileMtime(job.target);
            journal.entries[job.sourceKey] = je;
        }
    }
    if (report.interrupted || options.abortBeforePathUpdate) {
        report.interrupted = true;
        report.success = false;
        journal.lastStatus = "interrupted";
        journal.save(layout.migrationJournal);
        report.messages.push_back(L"Миграция прервана; исходные файлы и старые пути сохранены");
        return report;
    }

    // Строим итоговые карты путей для обновления библиотеки/настроек/кэшей.
    std::unordered_map<std::string, std::wstring> audioMap, coverMap;
    std::vector<std::pair<std::wstring, std::wstring>> audioPairs;
    for (const auto& j : audioJobs) {
        if (j.failed || j.target.empty()) continue;
        audioMap[j.sourceKey] = j.target;
        audioPairs.push_back({j.source, j.target});
        report.mappings.push_back({j.source, j.target});
        for (const auto& alias : referencedAliases[j.sourceKey]) {
            if (alias != j.source) audioMap[StoragePaths::normalizePathKey(alias)] = j.target;
        }
    }
    for (const auto& j : coverJobs) {
        if (j.failed || j.target.empty()) continue;
        coverMap[j.sourceKey] = j.target;
    }

    // Кэш текстов: сохраняем все старые файлы и перепривязываем ключи к новым путям аудио.
    std::unordered_set<std::string> blockedAudio;
    auto migrateCacheFile = [&](const std::wstring& source, const std::wstring& target, bool& copyError) {
        if (!fileExists(source)) return;
        if (fileExists(target)) {
            if (fileSize(source) != fileSize(target) || sha256File(source) != sha256File(target)) {
                report.conflicts++;
            }
            return;
        }
        if (!copyFileAtomic(source, target, false)) {
            copyError = true;
            report.errors++;
            report.messages.push_back(L"Не удалось перенести кэш: " + source);
        }
    };
    // 1) Копируем старые файлы lyrics_cache в новый каталог (без перезаписи чужих).
    for (const auto& dir : lyricsDirs) {
        std::vector<std::wstring> files;
        collectFilesRecursive(dir, files);
        for (const auto& file : files) {
            const std::wstring name = fs::path(file).filename().wstring();
            const std::wstring target = (fs::path(layout.cacheLyrics) / name).wstring();
            if (StoragePaths::normalizePathKey(file) == StoragePaths::normalizePathKey(target)) continue;
            bool ignoredErr = false;
            migrateCacheFile(file, target, ignoredErr);
        }
    }
    // 2) Для каждого перенесённого аудио создаём/копируем LRC и annotations по новому хэшу.
    for (const auto& j : audioJobs) {
        if (j.failed || j.target.empty()) continue;
        const std::wstring newHash = StoragePaths::utf8ToWide(StoragePaths::pathCacheHash(j.target));
        const std::wstring newLrc = (fs::path(layout.cacheLyrics) / (newHash + L".lrc")).wstring();
        const std::wstring newAnn = (fs::path(layout.cacheLyrics) / (newHash + L".annotations.json")).wstring();
        std::vector<std::wstring> oldPaths = referencedAliases[j.sourceKey];
        if (oldPaths.empty() || std::find(oldPaths.begin(), oldPaths.end(), j.source) == oldPaths.end()) {
            oldPaths.push_back(j.source);
        }
        bool aliasFailed = false;
        for (const auto& oldPath : oldPaths) {
            const std::wstring oldHash = StoragePaths::utf8ToWide(StoragePaths::pathCacheHash(oldPath));
            const std::wstring oldLrcName = oldHash + L".lrc";
            const std::wstring oldAnnName = oldHash + L".annotations.json";
            std::wstring oldLrc;
            std::wstring oldAnn;
            for (const auto& dir : lyricsDirs) {
                if (oldLrc.empty() && fileExists((fs::path(dir) / oldLrcName).wstring()))
                    oldLrc = (fs::path(dir) / oldLrcName).wstring();
                if (oldAnn.empty() && fileExists((fs::path(dir) / oldAnnName).wstring()))
                    oldAnn = (fs::path(dir) / oldAnnName).wstring();
            }
            if (oldLrc.empty() && fileExists((fs::path(layout.cacheLyrics) / oldLrcName).wstring()))
                oldLrc = (fs::path(layout.cacheLyrics) / oldLrcName).wstring();
            if (oldAnn.empty() && fileExists((fs::path(layout.cacheLyrics) / oldAnnName).wstring()))
                oldAnn = (fs::path(layout.cacheLyrics) / oldAnnName).wstring();
            // ВАЖНО: новые файлы не должны совпадать с исходными по имени.
            if (!oldLrc.empty() && StoragePaths::normalizePathKey(oldLrc) != StoragePaths::normalizePathKey(newLrc)) {
                if (!fileExists(newLrc)) {
                    if (!copyFileAtomic(oldLrc, newLrc, false)) { aliasFailed = true; }
                } else if (sha256File(oldLrc) != sha256File(newLrc)) {
                    report.conflicts++;
                }
            }
            if (!oldAnn.empty() && StoragePaths::normalizePathKey(oldAnn) != StoragePaths::normalizePathKey(newAnn)) {
                if (!fileExists(newAnn)) {
                    if (!copyFileAtomic(oldAnn, newAnn, false)) { aliasFailed = true; }
                }
            }
        }
        if (aliasFailed) {
            blockedAudio.insert(j.sourceKey);
            report.errors++;
            report.messages.push_back(L"Не удалось сохранить кэш текста для: " + j.source);
        }
    }
    for (const auto& key : blockedAudio) audioMap.erase(key);
    // Убираем заблокированные пути из mappings
    report.mappings.erase(std::remove_if(report.mappings.begin(), report.mappings.end(),
        [&](const auto& p) { return blockedAudio.count(StoragePaths::normalizePathKey(p.first)) > 0; }),
        report.mappings.end());

    // 3) normalization cache: копируем и переписываем ключи абсолютных путей.
    {
        const std::wstring oldNorm = (fs::path(exeDir) / L"normalization-cache-v2.txt").wstring();
        if (fileExists(oldNorm) && !fileExists(layout.normalizationCacheFile)) {
            copyFileAtomic(oldNorm, layout.normalizationCacheFile, false);
        }
        if (fileExists(layout.normalizationCacheFile)) {
            const std::string content = readTextFile(layout.normalizationCacheFile);
            std::istringstream in(content);
            std::vector<std::string> lines;
            std::unordered_map<std::string, size_t> lastIndex;
            bool changed = false;
            std::string line;
            while (std::getline(in, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) continue;
                const size_t t1 = line.find('\t');
                const size_t t2 = t1 == std::string::npos ? std::string::npos : line.find('\t', t1 + 1);
                const size_t t3 = t2 == std::string::npos ? std::string::npos : line.find('\t', t2 + 1);
                if (t3 == std::string::npos) {
                    lines.push_back(line);
                    continue;
                }
                std::string pathUtf8 = line.substr(t3 + 1);
                const std::wstring pathWide = StoragePaths::utf8ToWide(pathUtf8);
                auto it = audioMap.find(StoragePaths::normalizePathKey(pathWide));
                const std::wstring newPath = (it != audioMap.end()) ? it->second : pathWide;
                const std::string newPathUtf8 = StoragePaths::wideToUtf8(newPath);
                const std::string key = StoragePaths::normalizePathKey(newPath);
                std::string rebuilt = line.substr(0, t3 + 1) + newPathUtf8;
                if (newPathUtf8 != pathUtf8) changed = true;
                const auto existing = lastIndex.find(key);
                if (existing != lastIndex.end()) {
                    lines[existing->second] = std::move(rebuilt);
                    changed = true;
                } else {
                    lastIndex.emplace(key, lines.size());
                    lines.push_back(std::move(rebuilt));
                }
            }
            if (changed) {
                std::ostringstream out;
                for (const auto& kept : lines) out << kept << "\n";
                backupIfNotExists(layout.normalizationCacheFile, backupDir, L"normalization-cache-v2.txt.bak");
                writeTextAtomic(layout.normalizationCacheFile, out.str());
            }
        }
    }

    // 4) playlist.txt и settings.cfg: только новые пути, старые файлы не изменяем.
    auto rewritePathLines = [&](const std::wstring& source, const std::wstring& target,
                                bool settingsMode) -> bool {
        if (!fileExists(source)) return true;
        const std::string text = readTextFile(source);
        std::istringstream in(text);
        std::ostringstream out;
        std::string line;
        bool changed = false;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (settingsMode) {
                if (line.rfind("lastTrackPath=", 0) == 0) {
                    const std::wstring oldPath = StoragePaths::utf8ToWide(line.substr(14));
                    const auto it = audioMap.find(StoragePaths::normalizePathKey(oldPath));
                    if (it != audioMap.end()) {
                        out << "lastTrackPath=" << StoragePaths::wideToUtf8(it->second) << "\n";
                        changed = true;
                        continue;
                    }
                }
                out << line << "\n";
            } else {
                const std::wstring oldPath = StoragePaths::utf8ToWide(line);
                const auto it = audioMap.find(StoragePaths::normalizePathKey(oldPath));
                if (it != audioMap.end()) {
                    out << StoragePaths::wideToUtf8(it->second) << "\n";
                    changed = true;
                } else {
                    out << line << "\n";
                }
            }
        }
        if (!fileExists(target) || changed) {
            if (fileExists(target)) backupIfNotExists(target, backupDir, settingsMode ? L"settings.cfg.bak" : L"playlist.txt.bak");
            if (!writeTextAtomic(target, out.str())) return false;
        }
        return true;
    };
    const std::wstring legacyPlaylist = (fs::path(exeDir) / L"playlist.txt").wstring();
    if (fileExists(layout.playlistFile)) {
        if (!rewritePathLines(layout.playlistFile, layout.playlistFile, false)) {
            report.errors++; report.messages.push_back(L"Не удалось обновить playlist.txt");
        }
    } else if (fileExists(legacyPlaylist)) {
        backupIfNotExists(legacyPlaylist, backupDir, L"legacy_playlist.txt");
        if (!rewritePathLines(legacyPlaylist, layout.playlistFile, false)) {
            report.errors++; report.messages.push_back(L"Не удалось создать playlist.txt");
        }
    }
    const std::wstring legacySettings = (fs::path(exeDir) / L"settings.cfg").wstring();
    if (fileExists(layout.settingsFile)) {
        if (!rewritePathLines(layout.settingsFile, layout.settingsFile, true)) {
            report.errors++; report.messages.push_back(L"Не удалось обновить settings.cfg");
        }
    } else if (fileExists(legacySettings)) {
        backupIfNotExists(legacySettings, backupDir, L"legacy_settings.cfg");
        if (!rewritePathLines(legacySettings, layout.settingsFile, true)) {
            report.errors++; report.messages.push_back(L"Не удалось создать settings.cfg");
        }
    }

    // 5) SQLite: корректная копия через sqlite3_backup (учитывает WAL) и обновление ключей.
    {
        const std::wstring legacyDb = (fs::path(exeDir) / L"library-index.sqlite").wstring();
        bool dbOk = true;
        if (fileExists(legacyDb) && !fileExists(layout.databaseFile)) {
            backupIfNotExists(legacyDb, backupDir, L"legacy_library-index.sqlite");
            dbOk = copyDatabaseWithSqliteBackup(legacyDb, layout.databaseFile);
        }
        if (dbOk && fileExists(layout.databaseFile)) {
            backupIfNotExists(layout.databaseFile, backupDir, L"library-index.sqlite.bak");
            dbOk = updateDatabasePaths(layout.databaseFile, audioMap, coverMap);
        }
        if (!dbOk) {
            report.errors++;
            report.messages.push_back(L"Не удалось обновить library-index.sqlite");
        }
    }

    // 6) Ключ локального HTTP-моста: переносим первый найденный в Config.
    if (!fileExists(layout.bridgeKeyFile)) {
        for (const auto& key : keySources) {
            if (fileExists(key) && fileSize(key) > 0) {
                if (copyFileAtomic(key, layout.bridgeKeyFile, false)) break;
            }
        }
    }

    report.success = report.errors == 0;
    journal.lastStatus = report.success ? "success" : "failed";
    journal.save(layout.migrationJournal);
    if (!report.dryRun && report.success) {
        writeMigrationFastPathMarker(layout, exeDir, currentSourceFingerprint);
    }
    progress(report.filesCopied, report.filesPlanned, L"");
    (void)started;
    return report;
}

} // namespace StorageMigration
