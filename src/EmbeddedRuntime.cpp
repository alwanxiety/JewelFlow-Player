#include "EmbeddedRuntime.hpp"
#include "lzma/Lzma2Dec.h"
#include "StoragePaths.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <iterator>
#include <charconv>
#include <limits>
#include <string>
#include <mutex>
#include <tlhelp32.h>
#include <vector>

namespace {
constexpr char kManifestName[] = ".jewel-manifest";
constexpr wchar_t kStateNameW[] = L".jewel-state";
constexpr char kPlaywrightManifestName[] = ".jewel-playwright-manifest";
constexpr wchar_t kPlaywrightStateNameW[] = L".jewel-playwright-state";

bool isReservedRuntimeName(const std::string& name) {
    return name == kManifestName || name == kPlaywrightManifestName ||
        name == ".jewel-state" || name == ".jewel-playwright-state";
}

struct EmbeddedEntry {
    std::string name;
    const char* data = nullptr;
    uint32_t size = 0;
};

constexpr char kRuntimeMagic[4] = {'J', 'F', 'R', '2'};
constexpr size_t kRuntimeHeaderSize = 24 + 4 + 4 + 4 + 8 + 8;
constexpr uint64_t kMaxRuntimePayloadSize = 1024ULL * 1024 * 1024;

struct CompressedRuntime {
    const char* manifest = nullptr;
    size_t manifestSize = 0;
    const char* compressed = nullptr;
    size_t compressedSize = 0;
    uint64_t payloadSize = 0;
    uint8_t algorithm = 0;
};

uint32_t readLE32(const char* p) {
    return static_cast<uint32_t>(static_cast<unsigned char>(p[0])) |
           (static_cast<uint32_t>(static_cast<unsigned char>(p[1])) << 8) |
           (static_cast<uint32_t>(static_cast<unsigned char>(p[2])) << 16) |
           (static_cast<uint32_t>(static_cast<unsigned char>(p[3])) << 24);
}

uint64_t readLE64(const char* p) {
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(static_cast<unsigned char>(p[i])) << (i * 8);
    }
    return value;
}

bool parseCompressedRuntime(const char* bytes, size_t size, CompressedRuntime& out) {
    if (!bytes || size < kRuntimeHeaderSize) return false;
    if (std::memcmp(bytes + 24, kRuntimeMagic, 4) != 0) return false;
    const uint8_t algorithm = static_cast<uint8_t>(bytes[28]);
    const uint8_t prop = static_cast<uint8_t>(bytes[29]);
    const uint32_t manifestSize = readLE32(bytes + 32);
    const uint64_t compressedSize = readLE64(bytes + 36);
    const uint64_t payloadSize = readLE64(bytes + 44);
    if (algorithm != 6 || prop != 0x16 || bytes[30] != 0 || bytes[31] != 0) return false;
    if (manifestSize == 0 || payloadSize == 0 || payloadSize > kMaxRuntimePayloadSize) return false;
    size_t offset = kRuntimeHeaderSize;
    if (manifestSize > size - offset) return false;
    const char* manifest = bytes + offset;
    offset += manifestSize;
    if (compressedSize != size - offset) return false;
    out.manifest = manifest;
    out.manifestSize = manifestSize;
    out.compressed = bytes + offset;
    out.compressedSize = static_cast<size_t>(compressedSize);
    out.payloadSize = payloadSize;
    out.algorithm = algorithm;
    return true;
}

void* lzmaAlloc(ISzAllocPtr, size_t size) { return std::malloc(size); }
void lzmaFree(ISzAllocPtr, void* address) { std::free(address); }
const ISzAlloc g_lzmaAlloc = { lzmaAlloc, lzmaFree };

bool decompressLzma2(const char* input, size_t inputSize, size_t outputSize, std::vector<char>& output) {
    output.resize(outputSize);
    SizeT destLen = outputSize;
    SizeT srcLen = inputSize;
    ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
    const SRes res = Lzma2Decode(reinterpret_cast<Byte*>(output.data()), &destLen,
                                 reinterpret_cast<const Byte*>(input), &srcLen, 0x16,
                                 LZMA_FINISH_END, &status, &g_lzmaAlloc);
    const bool finished = status == LZMA_STATUS_FINISHED_WITH_MARK ||
                          status == LZMA_STATUS_MAYBE_FINISHED_WITHOUT_MARK;
    if (res != SZ_OK || destLen != outputSize || srcLen != inputSize || !finished) {
        output.clear();
        return false;
    }
    return true;
}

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

bool parseEntries(const char* bytes, size_t size, std::vector<EmbeddedEntry>& entries) {
    if (!bytes) return false;
    size_t offset = 0;
    while (size - offset >= 6) {
        uint16_t nameSize = 0;
        uint32_t dataSize = 0;
        std::memcpy(&nameSize, bytes + offset, sizeof(nameSize));
        std::memcpy(&dataSize, bytes + offset + sizeof(nameSize), sizeof(dataSize));
        offset += 6;
        if (nameSize > size - offset || dataSize > size - offset - nameSize) return false;
        const std::string name(bytes + offset, nameSize);
        offset += nameSize;
        if (!validRelativeName(name)) return false;
        entries.push_back({name, bytes + offset, dataSize});
        offset += dataSize;
    }
    return offset == size;
}

std::string fileSha256Hex(const std::filesystem::path& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    BCRYPT_ALG_HANDLE alg = nullptr;
    std::string result;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        BCRYPT_HASH_HANDLE hash = nullptr;
        if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
            char buffer[65536];
            bool ok = true;
            for (;;) {
                DWORD read = 0;
                if (!ReadFile(file, buffer, sizeof(buffer), &read, nullptr)) {
                    ok = false;
                    break;
                }
                if (read == 0) break;
                if (BCryptHashData(hash, reinterpret_cast<PUCHAR>(buffer), read, 0) != 0) {
                    ok = false;
                    break;
                }
            }
            UCHAR digest[32]{};
            if (ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0) {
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
    }
    CloseHandle(file);
    return result;
}

std::string sha256Hex(const char* data, size_t length);

struct ManifestEntry {
    std::string hash;
    uint64_t size = 0;
    std::string name;
};

bool parseManifest(const char* data, size_t length, std::vector<ManifestEntry>& out) {
    out.clear();
    size_t pos = 0;
    while (pos < length) {
        const char* lineStart = data + pos;
        const void* nlRaw = std::memchr(lineStart, '\n', length - pos);
        if (!nlRaw) return false;
        const char* nl = static_cast<const char*>(nlRaw);
        const size_t lineLen = static_cast<size_t>(nl - lineStart);
        pos += lineLen + 1;
        if (lineLen < 67 || lineStart[64] != '\t') return false;
        std::string hash(lineStart, 64);
        if (hash.find_first_not_of("0123456789abcdef") != std::string::npos) return false;
        size_t i = 65;
        uint64_t size = 0;
        bool haveDigit = false;
        while (i < lineLen && lineStart[i] >= '0' && lineStart[i] <= '9') {
            const uint64_t digit = static_cast<uint64_t>(lineStart[i] - '0');
            if (size > (std::numeric_limits<uint64_t>::max() - digit) / 10) return false;
            size = size * 10 + digit;
            haveDigit = true;
            ++i;
        }
        if (!haveDigit || i >= lineLen || lineStart[i] != '\t') return false;
        ++i;
        std::string name(lineStart + i, lineLen - i);
        if (!validRelativeName(name) || isReservedRuntimeName(name)) return false;
        out.push_back({std::move(hash), size, std::move(name)});
    }
    return true;
}

bool verifyManifestFiles(const std::filesystem::path& runtime, const char* data, size_t length) {
    std::vector<ManifestEntry> entries;
    if (!parseManifest(data, length, entries)) return false;
    for (const auto& entry : entries) {
        const auto path = runtime / entry.name;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec) || ec) return false;
        const auto size = std::filesystem::file_size(path, ec);
        if (ec || static_cast<uint64_t>(size) != entry.size) return false;
        if (fileSha256Hex(path) != entry.hash) return false;
    }
    return true;
}

struct FileStat {
    uint64_t size = 0;
    int64_t mtime = 0;
};

bool statRegularFile(const std::filesystem::path& path, FileStat& out) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return false;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
    out.size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
    ULARGE_INTEGER ticks{};
    ticks.LowPart = data.ftLastWriteTime.dwLowDateTime;
    ticks.HighPart = data.ftLastWriteTime.dwHighDateTime;
    out.mtime = static_cast<int64_t>(ticks.QuadPart);
    return true;
}

bool verifyManifestState(const std::filesystem::path& runtime, const char* manifestData,
                         size_t manifestLength, const std::vector<ManifestEntry>& manifest,
                         bool& legacyState, const char* manifestName = kManifestName,
                         const wchar_t* stateNameW = kStateNameW) {
    legacyState = true;
    std::ifstream input(runtime / stateNameW, std::ios::binary);
    if (!input) return false;
    const std::string state((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    const std::string header = "manifest\t" + sha256Hex(manifestData, manifestLength) + "\n";
    if (state.size() < header.size() || state.compare(0, header.size(), header) != 0) return false;
    size_t pos = header.size();
    if (state.compare(pos, 7, "marker\t") == 0) {
        const size_t lineEnd = state.find('\n', pos);
        if (lineEnd == std::string::npos) return false;
        const std::string_view line(state.data() + pos + 7, lineEnd - (pos + 7));
        const size_t tab = line.find('\t');
        if (tab == std::string_view::npos) return false;
        uint64_t markerSize = 0;
        int64_t markerMtime = 0;
        const auto sres = std::from_chars(line.data(), line.data() + tab, markerSize);
        const auto mres = std::from_chars(line.data() + tab + 1, line.data() + line.size(), markerMtime);
        if (sres.ec != std::errc{} || sres.ptr != line.data() + tab ||
            mres.ec != std::errc{} || mres.ptr != line.data() + line.size()) return false;
        FileStat marker;
        if (!statRegularFile(runtime / manifestName, marker) ||
            marker.size != manifestLength || marker.mtime != markerMtime) return false;
        legacyState = false;
        pos = lineEnd + 1;
    }
    for (const auto& entry : manifest) {
        const size_t lineEnd = state.find('\n', pos);
        if (lineEnd == std::string::npos) return false;
        const size_t tab1 = state.find('\t', pos);
        if (tab1 == std::string::npos || tab1 >= lineEnd) return false;
        const size_t tab2 = state.find('\t', tab1 + 1);
        if (tab2 == std::string::npos || tab2 >= lineEnd) return false;
        int64_t mtime = 0;
        uint64_t size = 0;
        const auto mtRes = std::from_chars(state.data() + pos, state.data() + tab1, mtime);
        const auto szRes = std::from_chars(state.data() + tab1 + 1, state.data() + tab2, size);
        if (mtRes.ec != std::errc{} || mtRes.ptr != state.data() + tab1 ||
            szRes.ec != std::errc{} || szRes.ptr != state.data() + tab2) return false;
        const std::string name = state.substr(tab2 + 1, lineEnd - (tab2 + 1));
        if (name != entry.name || size != entry.size) return false;
        FileStat st;
        if (!statRegularFile(runtime / entry.name, st) || st.size != entry.size || st.mtime != mtime) return false;
        pos = lineEnd + 1;
    }
    return pos == state.size();
}

bool writeManifestState(const std::filesystem::path& runtime, const char* manifestData,
                        size_t manifestLength, const std::vector<ManifestEntry>& manifest,
                        const char* manifestName = kManifestName,
                        const wchar_t* stateNameW = kStateNameW) {
    FileStat marker;
    if (!statRegularFile(runtime / manifestName, marker)) return false;
    std::string state = "manifest\t" + sha256Hex(manifestData, manifestLength) + "\n";
    state += "marker\t";
    state += std::to_string(manifestLength);
    state.push_back('\t');
    state += std::to_string(marker.mtime);
    state.push_back('\n');
    for (const auto& entry : manifest) {
        const auto path = runtime / entry.name;
        FileStat st;
        if (!statRegularFile(path, st)) return false;
        state += std::to_string(st.mtime);
        state.push_back('\t');
        state += std::to_string(entry.size);
        state.push_back('\t');
        state += entry.name;
        state.push_back('\n');
    }
    const auto target = runtime / stateNameW;
    const auto temp = runtime / (std::wstring(stateNameW) + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp");
    {
        std::ofstream output(temp, std::ios::binary | std::ios::trunc);
        if (!output) return false;
        output.write(state.data(), static_cast<std::streamsize>(state.size()));
        output.close();
        if (!output) {
            DeleteFileW(temp.c_str());
            return false;
        }
    }
    if (!MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

bool isRuntimeVersionName(const std::string& name) {
    return name.size() == 24 &&
        name.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::wstring runtimeMutexName(const std::string& id, const wchar_t* suffix) {
    return L"Local\\JewelFlowRuntime_" + std::wstring(id.begin(), id.end()) + suffix;
}

bool runtimeMutexExists(const std::string& id, const wchar_t* suffix) {
    HANDLE handle = OpenMutexW(SYNCHRONIZE, FALSE, runtimeMutexName(id, suffix).c_str());
    if (!handle) return false;
    CloseHandle(handle);
    return true;
}

struct ScopedMutex {
    HANDLE handle = nullptr;

    explicit ScopedMutex(const std::wstring& name) {
        handle = CreateMutexW(nullptr, FALSE, name.c_str());
        if (!handle) return;
        const DWORD result = WaitForSingleObject(handle, 60000);
        if (result != WAIT_OBJECT_0 && result != WAIT_ABANDONED) {
            CloseHandle(handle);
            handle = nullptr;
        }
    }

    ~ScopedMutex() {
        if (handle) {
            ReleaseMutex(handle);
            CloseHandle(handle);
        }
    }

    ScopedMutex(const ScopedMutex&) = delete;
    ScopedMutex& operator=(const ScopedMutex&) = delete;
};

void holdRuntimeInUse(const std::string& id) {
    static std::mutex locksMutex;
    static std::vector<HANDLE> locks;
    std::lock_guard lock(locksMutex);
    HANDLE handle = CreateMutexW(nullptr, FALSE, runtimeMutexName(id, L"_Use").c_str());
    if (handle) locks.push_back(handle);
}

std::wstring lowerPath(std::wstring value) {
    for (wchar_t& ch : value) ch = static_cast<wchar_t>(towlower(ch));
    return value;
}

bool runtimeDirInUseByProcess(const std::filesystem::path& runtimeDir) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return true;
    std::wstring prefix = lowerPath(runtimeDir.lexically_normal().wstring());
    if (!prefix.empty() && prefix.back() != L'\\' && prefix.back() != L'/') prefix.push_back(L'\\');
    bool inUse = false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID == 0) continue;
            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
            if (!process) continue;
            wchar_t imagePath[32768]{};
            DWORD length = static_cast<DWORD>(std::size(imagePath));
            if (QueryFullProcessImageNameW(process, 0, imagePath, &length)) {
                const std::wstring image = lowerPath(std::wstring(imagePath, length));
                if (image.compare(0, prefix.size(), prefix) == 0) {
                    inUse = true;
                }
            }
            CloseHandle(process);
        } while (!inUse && Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return inUse;
}

constexpr char kStateName[] = ".jewel-state";

void pruneOldRuntimePayloads(const std::filesystem::path& runtimeRoot,
                             const std::filesystem::path& current) {
    std::error_code ec;
    if (!std::filesystem::is_directory(runtimeRoot, ec)) return;
    for (std::filesystem::directory_iterator it(runtimeRoot,
             std::filesystem::directory_options::skip_permission_denied, ec), end;
         it != end; it.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        std::error_code dirEc;
        if (!it->is_directory(dirEc)) continue;
        if (it->path() == current) continue;
        const std::string id = it->path().filename().string();
        if (!isRuntimeVersionName(id)) continue;
        bool hasPayload = false;
        for (const wchar_t* payload : {L"ym_bridge.exe", L"SoundCloudNetworkHelper.exe",
                                       L".jewel-manifest", L".jewel-state",
                                       L".jewel-playwright-manifest", L".jewel-playwright-state"}) {
            if (std::filesystem::exists(it->path() / payload, dirEc)) { hasPayload = true; break; }
        }
        if (!hasPayload) {
            for (const wchar_t* payloadDir : {L"_internal", L"ByeDPI", L"Zapret"}) {
                if (std::filesystem::exists(it->path() / payloadDir, dirEc)) { hasPayload = true; break; }
            }
        }
        if (!hasPayload) continue;
        if (runtimeMutexExists(id, L"_Use") || runtimeMutexExists(id, L"_Extract")) continue;
        if (runtimeDirInUseByProcess(it->path())) continue;
        for (const wchar_t* payload : {L"ym_bridge.exe", L"SoundCloudNetworkHelper.exe",
                                       L".jewel-manifest", L".jewel-state",
                                       L".jewel-playwright-manifest", L".jewel-playwright-state"}) {
            std::error_code removeEc;
            std::filesystem::remove(it->path() / payload, removeEc);
        }
        for (const wchar_t* payloadDir : {L"_internal", L"ByeDPI", L"Zapret"}) {
            std::error_code removeEc;
            std::filesystem::remove_all(it->path() / payloadDir, removeEc);
        }
        std::error_code emptyEc;
        if (std::filesystem::is_empty(it->path(), emptyEc) && !emptyEc) {
            std::error_code removeEc;
            std::filesystem::remove(it->path(), removeEc);
        }
    }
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

std::filesystem::path prepareEmbeddedRuntime(const std::atomic<bool>* cancel) {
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
    CompressedRuntime packed;
    if (!parseCompressedRuntime(bytes, size, packed)) return {};
    std::vector<ManifestEntry> manifestEntries;
    if (!parseManifest(packed.manifest, packed.manifestSize, manifestEntries)) return {};
    const auto runtime = std::filesystem::path(StoragePaths::layout().runtimeRoot) / id;
    if (cancel && cancel->load()) return {};

    holdRuntimeInUse(id);
    ScopedMutex extractLock(runtimeMutexName(id, L"_Extract"));
    if (!extractLock.handle) return {};
    try {
        bool validCached = false;
        bool legacyState = false;
        if (verifyManifestState(runtime, packed.manifest, packed.manifestSize, manifestEntries, legacyState)) {
            validCached = true;
            if (legacyState) {
                if (!matches(runtime / kManifestName, packed.manifest, packed.manifestSize) &&
                    !extract(runtime / kManifestName, packed.manifest, packed.manifestSize)) return {};
                writeManifestState(runtime, packed.manifest, packed.manifestSize, manifestEntries);
            }
        } else if (verifyManifestFiles(runtime, packed.manifest, packed.manifestSize)) {
            validCached = true;
            if (!matches(runtime / kManifestName, packed.manifest, packed.manifestSize) &&
                !extract(runtime / kManifestName, packed.manifest, packed.manifestSize)) return {};
            writeManifestState(runtime, packed.manifest, packed.manifestSize, manifestEntries);
        }
        if (!validCached) {
            if (cancel && cancel->load()) return {};
            std::vector<char> payload;
            if (!decompressLzma2(packed.compressed, packed.compressedSize,
                                static_cast<size_t>(packed.payloadSize), payload)) return {};
            if (cancel && cancel->load()) return {};
            std::vector<EmbeddedEntry> entries;
            if (!parseEntries(payload.data(), payload.size(), entries)) return {};
            for (const auto& entry : entries) {
                if (cancel && cancel->load()) return {};
                if (isReservedRuntimeName(entry.name)) return {};
                if (!extract(runtime / entry.name, entry.data, entry.size)) return {};
            }
            if (cancel && cancel->load()) return {};
            if (!extract(runtime / kManifestName, packed.manifest, packed.manifestSize)) return {};
            writeManifestState(runtime, packed.manifest, packed.manifestSize, manifestEntries);
        }
        if (cancel && cancel->load()) return {};
        pruneOldRuntimePayloads(runtime.parent_path(), runtime);
        std::lock_guard lock(cacheMutex);
        cachedRuntime = runtime;
        return runtime;
    } catch (const std::filesystem::filesystem_error&) {
    }
    return {};
}

std::filesystem::path ensureEmbeddedPlaywrightRuntime(const std::atomic<bool>* cancel) {
    static std::mutex cacheMutex;
    static std::filesystem::path cachedRuntime;
    {
        std::lock_guard lock(cacheMutex);
        if (!cachedRuntime.empty()) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(
                    cachedRuntime / L"_internal" / L"playwright" / L"driver" / L"node.exe", ec)) {
                return cachedRuntime;
            }
            cachedRuntime.clear();
        }
    }
    const auto runtime = prepareEmbeddedRuntime(cancel);
    if (runtime.empty()) return {};
    const std::string runtimeId = runtime.filename().string();
    if (!isRuntimeVersionName(runtimeId)) return {};
    if (cancel && cancel->load()) return {};

    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(502), MAKEINTRESOURCEW(10));
    if (!resource) return {};
    auto bytes = static_cast<const char*>(LockResource(LoadResource(nullptr, resource)));
    const DWORD size = SizeofResource(nullptr, resource);
    CompressedRuntime packed;
    if (!parseCompressedRuntime(bytes, size, packed)) return {};
    std::vector<ManifestEntry> manifestEntries;
    if (!parseManifest(packed.manifest, packed.manifestSize, manifestEntries)) return {};
    constexpr char kPlaywrightPrefix[] = "_internal/playwright/";
    for (const auto& entry : manifestEntries) {
        if (entry.name.rfind(kPlaywrightPrefix, 0) != 0 || isReservedRuntimeName(entry.name)) return {};
    }

    ScopedMutex extractLock(runtimeMutexName(runtimeId, L"_PlaywrightExtract"));
    if (!extractLock.handle) return {};
    try {
        bool validCached = false;
        bool legacyState = false;
        if (verifyManifestState(runtime, packed.manifest, packed.manifestSize, manifestEntries,
                                legacyState, kPlaywrightManifestName, kPlaywrightStateNameW)) {
            validCached = true;
            if (legacyState) {
                if (!matches(runtime / kPlaywrightManifestName, packed.manifest, packed.manifestSize) &&
                    !extract(runtime / kPlaywrightManifestName, packed.manifest, packed.manifestSize)) return {};
                writeManifestState(runtime, packed.manifest, packed.manifestSize, manifestEntries,
                                   kPlaywrightManifestName, kPlaywrightStateNameW);
            }
        } else if (verifyManifestFiles(runtime, packed.manifest, packed.manifestSize)) {
            validCached = true;
            if (!matches(runtime / kPlaywrightManifestName, packed.manifest, packed.manifestSize) &&
                !extract(runtime / kPlaywrightManifestName, packed.manifest, packed.manifestSize)) return {};
            writeManifestState(runtime, packed.manifest, packed.manifestSize, manifestEntries,
                               kPlaywrightManifestName, kPlaywrightStateNameW);
        }
        if (!validCached) {
            if (cancel && cancel->load()) return {};
            std::vector<char> payload;
            if (!decompressLzma2(packed.compressed, packed.compressedSize,
                                static_cast<size_t>(packed.payloadSize), payload)) return {};
            if (cancel && cancel->load()) return {};
            std::vector<EmbeddedEntry> entries;
            if (!parseEntries(payload.data(), payload.size(), entries)) return {};
            for (const auto& entry : entries) {
                if (cancel && cancel->load()) return {};
                if (entry.name.rfind(kPlaywrightPrefix, 0) != 0 || isReservedRuntimeName(entry.name)) return {};
                if (!extract(runtime / entry.name, entry.data, entry.size)) return {};
            }
            if (cancel && cancel->load()) return {};
            if (!extract(runtime / kPlaywrightManifestName, packed.manifest, packed.manifestSize)) return {};
            writeManifestState(runtime, packed.manifest, packed.manifestSize, manifestEntries,
                               kPlaywrightManifestName, kPlaywrightStateNameW);
        }
        if (cancel && cancel->load()) return {};
        std::lock_guard lock(cacheMutex);
        cachedRuntime = runtime;
        return runtime;
    } catch (const std::filesystem::filesystem_error&) {
    }
    return {};
}

std::string embeddedRuntimeFileHash(const std::string& name) {
    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(501), MAKEINTRESOURCEW(10));
    if (!resource) return {};
    auto bytes = static_cast<const char*>(LockResource(LoadResource(nullptr, resource)));
    const DWORD size = SizeofResource(nullptr, resource);
    CompressedRuntime packed;
    if (!parseCompressedRuntime(bytes, size, packed)) return {};
    std::vector<ManifestEntry> entries;
    if (!parseManifest(packed.manifest, packed.manifestSize, entries)) return {};
    for (const auto& entry : entries) {
        if (entry.name == name) return entry.hash;
    }
    return {};
}
