#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace StorageMigration {

struct Options {
    std::wstring dataRootOverride;
    std::wstring exeDirOverride;
    bool dryRun = false;
    std::function<void(size_t, size_t, const std::wstring&)> progress;
    std::function<uint64_t(const std::wstring&)> freeSpaceProvider;
    size_t abortAfterCopies = 0;          // test hook: 0 = disabled
    bool abortBeforePathUpdate = false;   // test hook
    std::wstring failSourcePath;          // test hook: simulate copy failure for this source
};

struct Report {
    bool success = false;
    bool busy = false;
    bool dryRun = false;
    bool insufficientSpace = false;
    bool interrupted = false;
    size_t filesPlanned = 0;
    size_t filesCopied = 0;
    size_t filesSkipped = 0;
    size_t conflicts = 0;
    size_t errors = 0;
    uint64_t bytesPlanned = 0;
    uint64_t bytesCopied = 0;
    uint64_t freeBytes = 0;
    std::vector<std::wstring> messages;
    std::vector<std::pair<std::wstring, std::wstring>> mappings;
};

bool isMigrationNeeded(const Options& options = {});
Report run(const Options& options = {});

// Used by tests and by the app during startup.
std::string sha256FileForTest(const std::wstring& path);

} // namespace StorageMigration
