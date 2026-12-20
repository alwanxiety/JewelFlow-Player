#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace Normalization {

struct CacheEntry {
    uint64_t size = 0;
    int64_t mtime = 0;
    float gain = 1.0f;
};

inline bool stampMatches(const CacheEntry& entry, uint64_t size, int64_t mtime) {
    return entry.size == size && entry.mtime == mtime;
}

inline bool shouldCompact(size_t diskLines, size_t entryCount, size_t appendedLines) {
    return appendedLines >= 32 && diskLines > entryCount * 2 + 16;
}

inline bool analysisCancelled(bool stopRequested, uint64_t generation,
                              uint64_t currentGeneration, bool flagCancelled,
                              bool normalizationEnabled) {
    return stopRequested || generation != currentGeneration || flagCancelled ||
           !normalizationEnabled;
}

} // namespace Normalization
