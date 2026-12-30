#pragma once

#include <string>
#include <vector>

namespace StoragePaths {

struct Layout {
    std::wstring dataRoot;
    std::wstring musicRoot;
    std::wstring musicYandex;
    std::wstring musicSoundCloud;
    std::wstring musicVk;
    std::wstring cacheRoot;
    std::wstring cacheCovers;
    std::wstring cacheLyrics;
    std::wstring cacheNormalization;
    std::wstring normalizationCacheFile;
    std::wstring databaseRoot;
    std::wstring databaseFile;
    std::wstring configRoot;
    std::wstring playlistFile;
    std::wstring settingsFile;
    std::wstring bridgeKeyFile;
    std::wstring migrationJournal;
    std::wstring migrationLock;
    std::wstring runtimeRoot;
};

void initializeFromProcess();
bool isIsolatedMode();
bool isDryRunRequested();
bool isShortcutPromptForced();
int searchAuthHintPreview();
const Layout& layout();
Layout makeLayout(const std::wstring& root);
const Layout& layoutFromRoot(const std::wstring& root);

std::wstring getExecutablePath();
std::wstring getExecutableDir();
std::wstring exeDir();
std::wstring normalizePath(const std::wstring& path);
std::string normalizePathKey(const std::wstring& path);
std::string pathCacheHash(const std::wstring& widePath);
std::string pathCacheHashForNormalized(const std::string& normalizedKey);
std::wstring utf8ToWide(const std::string& text);
std::string wideToUtf8(const std::wstring& text);
bool isSupportedAudioExtension(const std::wstring& filename);

} // namespace StoragePaths
