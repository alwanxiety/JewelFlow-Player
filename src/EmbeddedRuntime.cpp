#include "EmbeddedRuntime.hpp"
#include "StoragePaths.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <mutex>

namespace {
bool matches(const std::filesystem::path& path, const char* data, size_t length) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input || input.tellg() != static_cast<std::streamoff>(length)) return false;
    input.seekg(0);
    char buffer[32768];
    while (length) {
        const auto count = std::min(length, sizeof(buffer));
        if (!input.read(buffer, count) || std::memcmp(buffer, data, count) != 0) return false;
        data += count;
        length -= count;
    }
    return true;
}

bool extract(const std::filesystem::path& path, const char* data, size_t length) {
    std::filesystem::create_directories(path.parent_path());
    if (matches(path, data, length)) return true;
    const auto temp = path.wstring() + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    {
        std::ofstream output(temp, std::ios::binary | std::ios::trunc);
        if (!output.write(data, length)) {
            output.close();
            DeleteFileW(temp.c_str());
            return false;
        }
        output.close();
        if (!output) {
            DeleteFileW(temp.c_str());
            return false;
        }
    }
    if (MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileW(temp.c_str());
    return matches(path, data, length);
}

bool validRelativeName(const std::string& name) {
    if (name.empty() || name.front() == '/' ||
        name.find("..") != std::string::npos) return false;
    return name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_. /")
        == std::string::npos;
}

std::string sha256Hex(const char* data, size_t length) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string result;
    UCHAR digest[32]{};
    if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        if (BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(data)),
                           static_cast<ULONG>(length), 0) == 0 &&
            BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0) {
            static constexpr char hex[] = "0123456789abcdef";
            result.resize(sizeof(digest) * 2);
            for (size_t i = 0; i < sizeof(digest); ++i) {
                result[i * 2] = hex[digest[i] >> 4];
                result[i * 2 + 1] = hex[digest[i] & 0x0F];
            }
        }
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return result;
}
}

std::filesystem::path prepareEmbeddedRuntime() {
    static std::mutex cacheMutex;
    static std::filesystem::path cachedRuntime;
    {
        std::lock_guard lock(cacheMutex);
        if (!cachedRuntime.empty()) {
            std::error_code ec;
            if (std::filesystem::is_directory(cachedRuntime, ec)) return cachedRuntime;
            cachedRuntime.clear();
        }
    }
    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(501), MAKEINTRESOURCEW(10));
    if (!resource) return {};
    auto bytes = static_cast<const char*>(LockResource(LoadResource(nullptr, resource)));
    const DWORD size = SizeofResource(nullptr, resource);
    constexpr size_t idSize = 24;
    if (!bytes || size <= idSize) return {};

    const std::string id(bytes, idSize);
    if (id.find_first_not_of("0123456789abcdef") != std::string::npos) return {};
    const auto runtime = std::filesystem::path(StoragePaths::layout().runtimeRoot) / id;

    try {
        size_t offset = idSize;
        while (size - offset >= 6) {
            uint16_t nameSize;
            uint32_t dataSize;
            std::memcpy(&nameSize, bytes + offset, sizeof(nameSize));
            std::memcpy(&dataSize, bytes + offset + sizeof(nameSize), sizeof(dataSize));
            offset += 6;
            if (nameSize > size - offset || dataSize > size - offset - nameSize) return {};
            const std::string name(bytes + offset, nameSize);
            offset += nameSize;
            if (!validRelativeName(name) || !extract(runtime / name, bytes + offset, dataSize)) return {};
            offset += dataSize;
        }
        if (offset == size) {
            std::lock_guard lock(cacheMutex);
            cachedRuntime = runtime;
            return runtime;
        }
    } catch (const std::filesystem::filesystem_error&) {
    }
    return {};
}

std::string embeddedRuntimeFileHash(const std::string& name) {
    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(501), MAKEINTRESOURCEW(10));
    if (!resource) return {};
    auto bytes = static_cast<const char*>(LockResource(LoadResource(nullptr, resource)));
    const DWORD size = SizeofResource(nullptr, resource);
    constexpr size_t idSize = 24;
    if (!bytes || size <= idSize) return {};

    size_t offset = idSize;
    while (size - offset >= 6) {
        uint16_t nameSize;
        uint32_t dataSize;
        std::memcpy(&nameSize, bytes + offset, sizeof(nameSize));
        std::memcpy(&dataSize, bytes + offset + sizeof(nameSize), sizeof(dataSize));
        offset += 6;
        if (nameSize > size - offset || dataSize > size - offset - nameSize) return {};
        const std::string entryName(bytes + offset, nameSize);
        offset += nameSize;
        if (entryName == name) return sha256Hex(bytes + offset, dataSize);
        offset += dataSize;
    }
    return {};
}
