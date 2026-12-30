#pragma once

#include <algorithm>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace ShelfLogic {

inline std::vector<int> filterIndices(const std::vector<std::string>& searchKeys,
                                      std::string_view queryLower) {
    std::vector<int> out;
    out.reserve(searchKeys.size());
    if (queryLower.empty()) {
        for (int i = 0; i < static_cast<int>(searchKeys.size()); ++i) out.push_back(i);
        return out;
    }
    std::string q(queryLower);
    for (char& ch : q) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    for (int i = 0; i < static_cast<int>(searchKeys.size()); ++i) {
        std::string key = searchKeys[i];
        for (char& ch : key) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (key.find(q) != std::string::npos) out.push_back(i);
    }
    return out;
}

inline int linearNext(int current, int count, bool allowWrap, int direction) {
    if (count <= 0) return -1;
    if (current < 0 || current >= count) return direction >= 0 ? 0 : count - 1;
    int next = current + (direction >= 0 ? 1 : -1);
    if (next >= count) return allowWrap ? 0 : -1;
    if (next < 0) return allowWrap ? count - 1 : -1;
    return next;
}

inline int nextInOrderedPool(int currentLocal, const std::vector<int>& pool, bool allowWrap, int direction) {
    if (pool.empty()) return -1;
    auto it = std::find(pool.begin(), pool.end(), currentLocal);
    if (it == pool.end()) return direction >= 0 ? pool.front() : pool.back();
    if (direction >= 0) {
        auto next = std::next(it);
        if (next != pool.end()) return *next;
        return allowWrap ? pool.front() : -1;
    }
    if (it != pool.begin()) return *std::prev(it);
    return allowWrap ? pool.back() : -1;
}

inline int pickShuffleIndex(const std::vector<int>& candidates, int current, std::mt19937& rng) {
    if (candidates.empty()) return -1;
    std::vector<int> pool;
    pool.reserve(candidates.size());
    for (int idx : candidates) {
        if (idx != current) pool.push_back(idx);
    }
    if (pool.empty()) pool = candidates;
    std::uniform_int_distribution<size_t> dist(0, pool.size() - 1);
    return pool[dist(rng)];
}

} // namespace ShelfLogic
