#include "StoragePaths.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <mutex>
#include <sstream>

namespace StoragePaths {
namespace {

std::mutex g_mutex;
Layout g_layout;
bool g_initialized = false;
bool g_isolated = false;
bool g_dryRun = false;
bool g_shortcutPromptForced = false;
int g_searchAuthHintPreview = 0;

std::wstring envWide(const wchar_t* name) {
    DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return {};
    std::wstring value(needed, L'\0');
    DWORD written = GetEnvironmentVariableW(name, value.data(), needed);
    if (written == 0) return {};
    value.resize(written);
    return value;
}

void setEnvWide(const wchar_t* name, const std::wstring& value) {
    SetEnvironmentVariableW(name, value.empty() ? nullptr : value.c_str());
}

std::vector<std::wstring> commandLineArgs() {
    std::vector<std::wstring> result;
    const wchar_t* cmd = GetCommandLineW();
    if (!cmd) return result;
    const wchar_t* p = cmd;
    bool first = true;
    while (*p) {
        while (*p && iswspace(*p)) ++p;
        if (!*p) break;
        std::wstring arg;
        bool quoted = false;
        while (*p) {
            if (*p == L'"') {
                quoted = !quoted;
                ++p;
            } else if (!quoted && iswspace(*p)) {
                break;
            } else {
                arg.push_back(*p++);
            }
        }
        if (!first) result.push_back(arg);
        first = false;
    }
    return result;
}

std::wstring lowerCopy(std::wstring value) {
    for (wchar_t& ch : value) ch = static_cast<wchar_t>(towlower(ch));
    return value;
}

std::wstring absoluteNormalized(const std::wstring& path) {
    if (path.empty()) return {};
    std::error_code ec;
    std::filesystem::path p(path);
    if (p.is_relative()) {
        auto abs = std::filesystem::absolute(p, ec);
        if (!ec) p = abs;
    }
    return p.make_preferred().lexically_normal().wstring();
}

} // namespace

std::wstring getExecutablePath() {
    constexpr size_t kMaxExecutablePath = 32768;
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) return {};
        if (length < buffer.size()) {
            buffer.resize(length);
            return buffer;
        }
        if (buffer.size() >= kMaxExecutablePath) return {};
        buffer.resize((std::min)(buffer.size() * 2, kMaxExecutablePath));
    }
}

std::wstring getExecutableDir() {
    const std::wstring path = getExecutablePath();
    if (path.empty()) return {};
    return std::filesystem::path(path).parent_path().wstring();
}

std::wstring exeDir() {
    return getExecutableDir();
}

Layout makeLayout(const std::wstring& rootInput) {
    const std::wstring root = absoluteNormalized(rootInput);
    const std::filesystem::path r(root);
    Layout l;
    l.dataRoot = root;
    l.musicRoot = (r / L"Music").wstring();
    l.musicYandex = (r / L"Music" / L"Yandex").wstring();
    l.musicSoundCloud = (r / L"Music" / L"SoundCloud").wstring();
    l.musicVk = (r / L"Music" / L"VK").wstring();
    l.cacheRoot = (r / L"Cache").wstring();
    l.cacheCovers = (r / L"Cache" / L"Covers").wstring();
    l.cacheLyrics = (r / L"Cache" / L"Lyrics").wstring();
    l.cacheNormalization = (r / L"Cache" / L"Normalization").wstring();
    l.normalizationCacheFile = (r / L"Cache" / L"Normalization" / L"normalization-cache-v2.txt").wstring();
    l.databaseRoot = (r / L"Database").wstring();
    l.databaseFile = (r / L"Database" / L"library-index.sqlite").wstring();
    l.configRoot = (r / L"Config").wstring();
    l.playlistFile = (r / L"Config" / L"playlist.txt").wstring();
    l.settingsFile = (r / L"Config" / L"settings.cfg").wstring();
    l.bridgeKeyFile = (r / L"Config" / L"ym_bridge.key").wstring();
    l.migrationJournal = (r / L"Config" / L"migration-state.txt").wstring();
    l.migrationLock = (r / L"Config" / L"migration.lock").wstring();
    l.runtimeRoot = (r / L"runtime").wstring();
    return l;
}

const Layout& layoutFromRoot(const std::wstring& root) {
    std::lock_guard lock(g_mutex);
    const std::wstring normalized = absoluteNormalized(root);
    if (g_layout.dataRoot != normalized) g_layout = makeLayout(normalized);
    return g_layout;
}

void initializeFromProcess() {
    std::lock_guard lock(g_mutex);
    if (g_initialized) return;

    bool isolatedFlag = false;
    bool dryRun = false;
    bool shortcutPromptForced = false;
    int searchAuthHintPreview = 0;
    std::wstring dataDirArg;
    const auto args = commandLineArgs();
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        if (a == L"--isolated" || a == L"--test-mode") {
            isolatedFlag = true;
        } else if (a == L"--migrate-dry-run" || a == L"--dry-run") {
            dryRun = true;
        } else if (a == L"--shortcut-prompt" || a == L"--show-shortcut-prompt") {
            shortcutPromptForced = true;
        } else if (a == L"--search-auth-hint" || a == L"--auth-hint" ||
                   a == L"--search-auth-hint=vk" || a == L"--auth-hint=vk") {
            searchAuthHintPreview = 1;
        } else if (a == L"--search-auth-hint=yandex" || a == L"--auth-hint=yandex") {
            searchAuthHintPreview = 2;
        } else if (a == L"--data-dir" && i + 1 < args.size()) {
            dataDirArg = args[++i];
        } else if (a.rfind(L"--data-dir=", 0) == 0) {
            dataDirArg = a.substr(11);
        }
    }

    const std::wstring envDataDir = envWide(L"JEWELFLOW_DATA_DIR");
    const std::wstring envIsolated = envWide(L"JEWELFLOW_ISOLATED");
    const bool isolated = isolatedFlag || !envDataDir.empty() ||
        (!envIsolated.empty() && envIsolated != L"0");
    const std::wstring envDry = envWide(L"JEWELFLOW_MIGRATE_DRY_RUN");
    if (!envDry.empty() && envDry != L"0") dryRun = true;

    std::wstring root = !dataDirArg.empty() ? dataDirArg : envDataDir;
    if (root.empty()) {
        std::wstring localAppData = envWide(L"LOCALAPPDATA");
        if (localAppData.empty()) localAppData = exeDir();
        root = (std::filesystem::path(localAppData) /
                (isolated ? L"JewelFlowIsolated" : L"JewelFlow")).wstring();
    }
    root = absoluteNormalized(root);

    g_isolated = isolated;
    g_dryRun = dryRun;
    g_shortcutPromptForced = shortcutPromptForced;
    g_searchAuthHintPreview = searchAuthHintPreview;
    g_layout = makeLayout(root);

    setEnvWide(L"JEWELFLOW_DATA_DIR", g_layout.dataRoot);
    if (g_isolated) setEnvWide(L"JEWELFLOW_ISOLATED", L"1");
    setEnvWide(L"JEWELFLOW_MUSIC_YANDEX", g_layout.musicYandex);
    setEnvWide(L"JEWELFLOW_MUSIC_SOUNDCLOUD", g_layout.musicSoundCloud);
    setEnvWide(L"JEWELFLOW_MUSIC_VK", g_layout.musicVk);
    setEnvWide(L"JEWELFLOW_COVERS_DIR", g_layout.cacheCovers);
    setEnvWide(L"JEWELFLOW_CACHE_DIR", g_layout.cacheRoot);
    setEnvWide(L"JEWELFLOW_CONFIG_DIR", g_layout.configRoot);
    setEnvWide(L"JEWELFLOW_DATABASE_DIR", g_layout.databaseRoot);
    setEnvWide(L"JEWELFLOW_LYRICS_CACHE_DIR", g_layout.cacheLyrics);
    setEnvWide(L"JEWELFLOW_NORMALIZATION_DIR", g_layout.cacheNormalization);

    if (!dryRun) {
        std::error_code ec;
        for (const auto& dir : {g_layout.musicYandex, g_layout.musicSoundCloud, g_layout.musicVk,
                                g_layout.cacheCovers, g_layout.cacheLyrics,
                                g_layout.cacheNormalization, g_layout.databaseRoot,
                                g_layout.configRoot}) {
            std::filesystem::create_directories(dir, ec);
        }
    }
    g_initialized = true;
}

bool isIsolatedMode() {
    std::lock_guard lock(g_mutex);
    return g_isolated;
}

bool isDryRunRequested() {
    std::lock_guard lock(g_mutex);
    return g_dryRun;
}

bool isShortcutPromptForced() {
    std::lock_guard lock(g_mutex);
    return g_shortcutPromptForced;
}

int searchAuthHintPreview() {
    std::lock_guard lock(g_mutex);
    return g_searchAuthHintPreview;
}

const Layout& layout() {
    {
        std::lock_guard lock(g_mutex);
        if (!g_initialized) {
            // Fallback without holding the lock recursively: resolve default location.
            // initializeFromProcess() is normally called at app startup.
        } else {
            return g_layout;
        }
    }
    initializeFromProcess();
    std::lock_guard lock(g_mutex);
    return g_layout;
}

std::wstring normalizePath(const std::wstring& path) {
    if (path.empty()) return {};
    return absoluteNormalized(path);
}

std::string normalizePathKey(const std::wstring& path) {
    std::wstring normalized = normalizePath(path);
    normalized = lowerCopy(std::move(normalized));
    return wideToUtf8(normalized);
}

std::string pathCacheHash(const std::wstring& widePath) {
    uint64_t hash = 14695981039346656037ULL;
    for (wchar_t wc : widePath) {
        hash ^= static_cast<uint64_t>(static_cast<uint16_t>(wc));
        hash *= 1099511628211ULL;
    }
    std::ostringstream ss;
    ss << std::hex;
    for (int shift = 60; shift >= 0; shift -= 4) {
        ss << "0123456789abcdef"[(hash >> shift) & 0xF];
    }
    return ss.str();
}

std::string pathCacheHashForNormalized(const std::string&) {
    return {};
}

std::wstring utf8ToWide(const std::string& text) {
    if (text.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                     static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0) {
        needed = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                     static_cast<int>(text.size()), nullptr, 0);
        if (needed <= 0) return {};
    }
    std::wstring out(needed, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), needed);
    return out;
}

std::string wideToUtf8(const std::wstring& text) {
    if (text.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                     nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(needed, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
}

bool isSupportedAudioExtension(const std::wstring& filename) {
    std::filesystem::path p(filename);
    std::wstring ext = lowerCopy(p.extension().wstring());
    return ext == L".mp3" || ext == L".flac" || ext == L".ogg" || ext == L".m4a" || ext == L".wav";
}

} // namespace StoragePaths
