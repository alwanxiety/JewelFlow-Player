#include <map>
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <shellapi.h>
#include <bcrypt.h>

#include "YandexMusicManager.hpp"
#include "EmbeddedRuntime.hpp"
#include "Metadata.hpp"
#include "StoragePaths.hpp"
#include "TextUtils.hpp"

#include <iostream>
#include <cstdio>
#include <sstream>
#include <iomanip>
#include <fstream>
#include <thread>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <random>
#include <utility>
#include <set>
#include <algorithm>
#include <filesystem>
#include <vector>
#include <cwchar>

namespace fs = std::filesystem;
using TextUtils::isEscapedAt;
using TextUtils::appendUtf8Codepoint;
using TextUtils::urlEncodeUtf8;

namespace {


static int findFreeLocalPort() {
    WSADATA wsaData{};
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) return 19840;

    int resultPort = 19840;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s != INVALID_SOCKET) {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
            int addrLen = sizeof(addr);
            if (getsockname(s, reinterpret_cast<sockaddr*>(&addr), &addrLen) == 0) {
                resultPort = ntohs(addr.sin_port);
            }
        }
        closesocket(s);
    }
    WSACleanup();
    return resultPort;
}

static std::string httpRequestLocalUtf8(int port, const wchar_t* method, const std::wstring& pathAndQuery,
                                        const std::string* body, int timeoutMs, const std::wstring& bridgeKey,
                                        int* statusOut = nullptr, bool readErrorBody = false) {
    std::string result;
    if (statusOut) *statusOut = 0;
    HINTERNET hSession = WinHttpOpen(L"JewelFlow/1.0",
                                     WINHTTP_ACCESS_TYPE_NO_PROXY,
                                     WINHTTP_NO_PROXY_NAME,
                                     WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return result;

    WinHttpSetTimeouts(hSession, 2000, 2000, timeoutMs, timeoutMs);

    HINTERNET hConnect = WinHttpConnect(hSession, L"127.0.0.1", static_cast<INTERNET_PORT>(port), 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return result;
    }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, method, pathAndQuery.c_str(),
                                            nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return result;
    }

    std::wstring headers = L"Accept: application/json\r\n";
    if (body) {
        headers += L"Content-Type: application/json; charset=utf-8\r\n";
    }
    if (!bridgeKey.empty()) {
        headers += L"X-JewelFlow-Key: " + bridgeKey + L"\r\n";
    }

    BOOL bResults = FALSE;
    if (body) {
        bResults = WinHttpSendRequest(hRequest,
                                      headers.c_str(),
                                      static_cast<DWORD>(-1),
                                      const_cast<char*>(body->data()),
                                      static_cast<DWORD>(body->size()),
                                      static_cast<DWORD>(body->size()), 0);
    } else {
        bResults = WinHttpSendRequest(hRequest,
                                      headers.c_str(),
                                      static_cast<DWORD>(-1),
                                      WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    }
    if (bResults) {
        bResults = WinHttpReceiveResponse(hRequest, nullptr);
    }

    if (bResults) {
        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
        if (statusOut) *statusOut = static_cast<int>(statusCode);

        if (statusCode >= 200 || (readErrorBody && statusCode >= 100)) {
            DWORD dwSize = 0;
            do {
                dwSize = 0;
                if (!WinHttpQueryDataAvailable(hRequest, &dwSize) || dwSize == 0) break;
                std::vector<char> buf(dwSize);
                DWORD dwDownloaded = 0;
                if (WinHttpReadData(hRequest, buf.data(), dwSize, &dwDownloaded) && dwDownloaded > 0) {
                    result.append(buf.data(), dwDownloaded);
                }
            } while (dwSize > 0);
        }
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return result;
}

static std::string httpGetLocalUtf8(int port, const std::wstring& pathAndQuery, int timeoutMs,
                                    const std::wstring& bridgeKey, int* statusOut = nullptr,
                                    bool readErrorBody = false) {
    return httpRequestLocalUtf8(port, L"GET", pathAndQuery, nullptr, timeoutMs, bridgeKey,
                                statusOut, readErrorBody);
}

static std::string httpPostLocalUtf8(int port, const std::wstring& pathAndQuery, const std::string& body,
                                     int timeoutMs, const std::wstring& bridgeKey) {
    return httpRequestLocalUtf8(port, L"POST", pathAndQuery, &body, timeoutMs, bridgeKey);
}

static std::string jsonEscapeUtf8(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (unsigned char c : value) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}



static std::string extractJsonString(const std::string& json, const std::string& fieldName, size_t startPos = 0) {
    std::string pattern = "\"" + fieldName + "\"";
    size_t pos = json.find(pattern, startPos);
    if (pos == std::string::npos) return "";
    size_t colon = json.find(':', pos + pattern.size());
    if (colon == std::string::npos) return "";

    size_t valStart = json.find('"', colon + 1);
    if (valStart == std::string::npos) return "";
    valStart++;

    std::string decoded;
    decoded.reserve(32);
    for (size_t i = valStart; i < json.size(); ++i) {
        char c = json[i];
        // Экранированные кавычки уже поглощены веткой обработки '\\' ниже,
        // поэтому любая встреченная здесь кавычка — закрывающая.
        if (c == '"') {
            return decoded;
        }
        if (c == '\\' && i + 1 < json.size()) {
            char esc = json[++i];
            switch (esc) {
                case '"':  decoded.push_back('"'); break;
                case '\\': decoded.push_back('\\'); break;
                case '/':  decoded.push_back('/'); break;
                case 'b':  decoded.push_back('\b'); break;
                case 'f':  decoded.push_back('\f'); break;
                case 'n':  decoded.push_back('\n'); break;
                case 'r':  decoded.push_back('\r'); break;
                case 't':  decoded.push_back('\t'); break;
                case 'u': {
                    if (i + 4 < json.size()) {
                        std::string hexStr = json.substr(i + 1, 4);
                        i += 4;
                        try {
                            uint32_t cp = static_cast<uint32_t>(std::stoul(hexStr, nullptr, 16));
                            if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < json.size() && json[i + 1] == '\\' && json[i + 2] == 'u') {
                                std::string lowHex = json.substr(i + 3, 4);
                                try {
                                    uint32_t low = static_cast<uint32_t>(std::stoul(lowHex, nullptr, 16));
                                    if (low >= 0xDC00 && low <= 0xDFFF) {
                                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                                        i += 6;
                                    }
                                } catch (...) {}
                            }
                            if (cp != 0) appendUtf8Codepoint(decoded, cp);
                        } catch (...) {}
                    }
                    break;
                }
                default: decoded.push_back(esc); break;
            }
        } else {
            decoded.push_back(c);
        }
    }
    return decoded;
}

static int extractJsonInt(const std::string& json, const std::string& fieldName, size_t startPos = 0) {
    std::string pattern = "\"" + fieldName + "\"";
    size_t pos = json.find(pattern, startPos);
    if (pos == std::string::npos) return 0;
    size_t colon = json.find(':', pos + pattern.size());
    if (colon == std::string::npos) return 0;
    size_t numStart = colon + 1;
    while (numStart < json.size() && (json[numStart] == ' ' || json[numStart] == '\t' || json[numStart] == '\r' || json[numStart] == '\n')) {
        numStart++;
    }
    if (numStart >= json.size()) return 0;
    try {
        return std::stoi(json.substr(numStart));
    } catch (...) {
        return 0;
    }
}

static bool extractJsonBool(const std::string& json, const std::string& fieldName, size_t startPos = 0) {
    std::string pattern = "\"" + fieldName + "\"";
    size_t pos = json.find(pattern, startPos);
    if (pos == std::string::npos) return false;
    size_t colon = json.find(':', pos + pattern.size());
    if (colon == std::string::npos) return false;
    size_t valStart = colon + 1;
    while (valStart < json.size() && (json[valStart] == ' ' || json[valStart] == '\t' || json[valStart] == '\r' || json[valStart] == '\n')) {
        valStart++;
    }
    if (valStart + 4 <= json.size() && json.compare(valStart, 4, "true") == 0) return true;
    return false;
}

static double extractJsonDouble(const std::string& json, const std::string& fieldName, size_t startPos = 0) {
    std::string pattern = "\"" + fieldName + "\"";
    size_t pos = json.find(pattern, startPos);
    if (pos == std::string::npos) return 0.0;
    size_t colon = json.find(':', pos + pattern.size());
    if (colon == std::string::npos) return 0.0;
    size_t numStart = colon + 1;
    while (numStart < json.size() && (json[numStart] == ' ' || json[numStart] == '\t' ||
                                      json[numStart] == '\r' || json[numStart] == '\n')) {
        numStart++;
    }
    if (numStart >= json.size()) return 0.0;
    try {
        return std::stod(json.substr(numStart));
    } catch (...) {
        return 0.0;
    }
}

static long long steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

static std::vector<std::string> extractJsonObjects(const std::string& json) {
    std::vector<std::string> objects;
    size_t arrayStart = json.find('[');
    if (arrayStart == std::string::npos) return objects;

    int depth = 0;
    bool inString = false;
    size_t objStart = std::string::npos;

    for (size_t i = arrayStart; i < json.size(); ++i) {
        char c = json[i];
        if (c == '"' && !isEscapedAt(json, i)) {
            inString = !inString;
        } else if (!inString) {
            if (c == '{') {
                if (depth == 0) objStart = i;
                depth++;
            } else if (c == '}') {
                depth--;
                if (depth == 0 && objStart != std::string::npos) {
                    objects.push_back(json.substr(objStart, i - objStart + 1));
                    objStart = std::string::npos;
                    if (objects.size() >= 512) break;
                }
            } else if (c == ']' && depth == 0) {
                break;
            }
        }
    }
    return objects;
}

static bool extractJsonValueStart(const std::string& json, const std::string& fieldName, size_t& valuePos) {
    const std::string pattern = "\"" + fieldName + "\"";
    const size_t pos = json.find(pattern);
    if (pos == std::string::npos) return false;
    const size_t colon = json.find(':', pos + pattern.size());
    if (colon == std::string::npos) return false;
    size_t p = colon + 1;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) {
        p++;
    }
    if (p >= json.size()) return false;
    valuePos = p;
    return true;
}

static bool extractJsonNullableInt(const std::string& json, const std::string& fieldName, int& out) {
    size_t pos = 0;
    if (!extractJsonValueStart(json, fieldName, pos)) return false;
    if (json.compare(pos, 4, "null") == 0) return false;
    try {
        out = std::stoi(json.substr(pos));
        return true;
    } catch (...) {
        return false;
    }
}

static std::vector<std::string> extractJsonObjectArrayField(const std::string& json, const std::string& fieldName) {
    std::vector<std::string> objects;
    size_t valuePos = 0;
    if (!extractJsonValueStart(json, fieldName, valuePos)) return objects;
    if (json[valuePos] != '[') return objects;
    int depth = 0;
    bool inString = false;
    size_t objStart = std::string::npos;
    for (size_t i = valuePos; i < json.size(); ++i) {
        const char c = json[i];
        if (c == '"' && !isEscapedAt(json, i)) {
            inString = !inString;
        } else if (!inString) {
            if (c == '{') {
                if (depth == 0) objStart = i;
                depth++;
            } else if (c == '}') {
                if (depth > 0) {
                    depth--;
                    if (depth == 0 && objStart != std::string::npos) {
                        objects.push_back(json.substr(objStart, i - objStart + 1));
                        objStart = std::string::npos;
                        // Batch cache export can legitimately contain 10k+ items.
                        if (objects.size() >= 200000) break;
                    }
                }
            } else if (c == ']' && depth == 0) {
                break;
            }
        }
    }
    return objects;
}

static std::string extractJsonObjectField(const std::string& json, const std::string& fieldName) {
    size_t valuePos = 0;
    if (!extractJsonValueStart(json, fieldName, valuePos)) return "";
    if (json[valuePos] != '{') return "";
    int depth = 0;
    bool inString = false;
    for (size_t i = valuePos; i < json.size(); ++i) {
        const char c = json[i];
        if (c == '"' && !isEscapedAt(json, i)) {
            inString = !inString;
        } else if (!inString) {
            if (c == '{') {
                depth++;
            } else if (c == '}') {
                depth--;
                if (depth == 0) return json.substr(valuePos, i - valuePos + 1);
            }
        }
    }
    return "";
}

static YmVkLibrarySyncInfo parseVkSyncInfo(const std::string& json, int httpStatus) {
    YmVkLibrarySyncInfo info;
    info.httpStatus = httpStatus;
    if (json.empty()) {
        info.error = "Нет ответа от локального моста VK";
        return info;
    }
    info.status = extractJsonString(json, "status");
    info.running = extractJsonBool(json, "running");
    info.complete = extractJsonBool(json, "complete");
    info.alreadyRunning = extractJsonBool(json, "already_running");
    info.cancelling = extractJsonBool(json, "cancelling");
    info.authRequired = extractJsonBool(json, "auth_required");
    info.sessionExpired = extractJsonBool(json, "session_expired") || extractJsonBool(json, "vk_session_expired");
    info.stopped = extractJsonBool(json, "stopped") || extractJsonBool(json, "vk_stopped");
    info.needsFullSync = extractJsonBool(json, "needs_full_sync");
    info.full = extractJsonBool(json, "full");
    info.autoSync = extractJsonBool(json, "auto");
    info.skipped = extractJsonBool(json, "skipped");
    info.changed = extractJsonBool(json, "changed");
    info.accountId = extractJsonInt(json, "account_id");
    info.nextOffset = extractJsonInt(json, "next_offset");
    info.loadedCount = extractJsonInt(json, "loaded_count");
    int total = 0;
    info.total = extractJsonNullableInt(json, "total", total) ? total : -1;
    info.pagesFetched = extractJsonInt(json, "pages_fetched");
    info.pagesSkipped = extractJsonInt(json, "pages_skipped");
    info.message = extractJsonString(json, "message");
    if (info.message.empty()) info.message = extractJsonString(json, "vk_stopped_message");
    info.code = extractJsonString(json, "code");
    if (info.code.empty()) info.code = extractJsonString(json, "vk_last_code");
    if (info.code == "VK_STOPPED") info.stopped = true;
    info.retryAfter = extractJsonDouble(json, "retry_after");

    const std::string errorField = extractJsonString(json, "error");
    if (!errorField.empty() || info.status == "error" || httpStatus >= 400) {
        if (!info.message.empty()) info.error = info.message;
        else if (!errorField.empty()) info.error = errorField;
        else if (info.code == "VK_STOPPED") info.error = "VK ограничил доступ к музыке";
        else if (info.code == "AUTH_REQUIRED" || httpStatus == 401) info.error = "Требуется авторизация VK";
        else if (info.code == "RATE_LIMITED" || httpStatus == 429) info.error = "VK временно ограничил частоту запросов. Повторите позже.";
        else info.error = "Не удалось синхронизировать библиотеку VK";
    }
    if (info.status.empty() && info.error.empty()) {
        info.error = "Некорректный ответ локального моста VK";
    }
    return info;
}

bool processStillRunning(DWORD pid) {
    if (pid == 0) return false;
    HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return GetLastError() == ERROR_ACCESS_DENIED;
    const DWORD wait = WaitForSingleObject(process, 0);
    CloseHandle(process);
    return wait == WAIT_TIMEOUT;
}

void removeStaleBridgeTempDirs(const fs::path& root) {
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return;
    const DWORD selfPid = GetCurrentProcessId();
    for (fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         it != end; it.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        std::error_code dirEc;
        if (!it->is_directory(dirEc)) continue;
        const std::wstring name = it->path().filename().wstring();
        if (name.empty()) continue;
        wchar_t* endPtr = nullptr;
        const unsigned long pid = std::wcstoul(name.c_str(), &endPtr, 10);
        if (pid == 0 || !endPtr || *endPtr != L'\0') continue;
        const DWORD processId = static_cast<DWORD>(pid);
        if (processId == selfPid || processStillRunning(processId)) continue;
        std::error_code removeEc;
        fs::remove_all(it->path(), removeEc);
    }
}

std::vector<wchar_t> buildBridgeEnvironment(const fs::path& tempDir) {
    std::vector<std::wstring> entries;
    if (LPWCH block = GetEnvironmentStringsW()) {
        for (const wchar_t* p = block; *p; p += std::wcslen(p) + 1) {
            std::wstring entry(p);
            const size_t eq = entry.find(L'=');
            if (eq != std::wstring::npos) {
                const std::wstring name = entry.substr(0, eq);
                if (_wcsicmp(name.c_str(), L"TEMP") == 0 ||
                    _wcsicmp(name.c_str(), L"TMP") == 0 ||
                    _wcsicmp(name.c_str(), L"TMPDIR") == 0) {
                    continue;
                }
            }
            entries.push_back(std::move(entry));
        }
        FreeEnvironmentStringsW(block);
    }
    const std::wstring dir = tempDir.wstring();
    entries.push_back(L"TEMP=" + dir);
    entries.push_back(L"TMP=" + dir);
    entries.push_back(L"TMPDIR=" + dir);
    const auto envName = [](const std::wstring& entry) {
        const size_t eq = entry.find(L'=');
        return eq == std::wstring::npos ? entry : entry.substr(0, eq);
    };
    std::sort(entries.begin(), entries.end(), [&](const std::wstring& a, const std::wstring& b) {
        return _wcsicmp(envName(a).c_str(), envName(b).c_str()) < 0;
    });
    std::vector<wchar_t> result;
    size_t total = 1;
    for (const auto& entry : entries) total += entry.size() + 1;
    result.reserve(total);
    for (const auto& entry : entries) {
        result.insert(result.end(), entry.begin(), entry.end());
        result.push_back(L'\0');
    }
    result.push_back(L'\0');
    return result;
}

} // anonymous namespace

// Общий секрет C++ <-> Python-моста. Файл создаётся приложением до запуска моста,
// мост читает его и требует заголовок X-JewelFlow-Key. Это блокирует CSRF-запросы
// из браузера и обращения сторонних локальных процессов.
static std::wstring loadOrCreateBridgeKey(const fs::path& dir) {
    fs::path keyPath = dir / "ym_bridge.key";
    std::string key;
    {
        std::ifstream in(keyPath, std::ios::binary);
        if (in) std::getline(in, key);
    }

    if (key.size() < 32) {
        std::random_device rd;
        std::ostringstream ss;
        ss << std::hex << std::setfill('0');
        for (int i = 0; i < 8; ++i) {
            ss << std::setw(8) << rd();
        }
        key = ss.str();

        std::error_code ec;
        fs::create_directories(keyPath.parent_path(), ec);
        std::ofstream out(keyPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return L"";
        out << key;
        out.flush();
        if (!out.good()) return L"";
    }

    return key.size() >= 32 ? MetadataParser::utf8ToWide(key) : std::wstring();
}

static std::string fileSha256Hex(const fs::path& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    BCRYPT_ALG_HANDLE alg = nullptr;
    std::string result;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        BCRYPT_HASH_HANDLE hash = nullptr;
        if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
            char buffer[65536];
            DWORD read = 0;
            bool ok = true;
            while (ReadFile(file, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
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

struct YandexMusicManager::Impl {
    fs::path exeDir;
    fs::path dataDir;
    fs::path runtimeDir;
    std::atomic<bool> isBridgeRunning{false};
    std::atomic<bool> isAuthenticated{false};
    std::string userName;
    std::string authMessage;
    std::atomic<bool> isAuthBusy{false};
    std::atomic<bool> isVkAuthenticated{false};
    std::string vkUserName;
    std::string vkAuthMessage;
    std::atomic<bool> isVkAuthBusy{false};
    std::atomic<bool> isVkSessionExpired{false};
    std::atomic<bool> isVkAuthStateKnown{false};
    std::atomic<uint64_t> authEpoch{0};
    std::atomic<uint64_t> vkAuthEpoch{0};
    std::atomic<long long> vkCooldownUntilMs{0};
    std::atomic<int> vkAccountId{0};
    bool vkLocalAuthActive = false;
    mutable std::mutex authMutex;

    std::atomic<uint64_t> searchSeq{0};
    std::shared_ptr<const YmSearchResult> searchResult = std::make_shared<const YmSearchResult>();
    mutable std::mutex searchMutex;

    std::map<std::string, int> downloadProgress;
    std::vector<YmCompletedDownload> completedDownloads;
    mutable std::mutex downloadMutex;

    std::atomic<bool> shutdownRequested{false};
    std::mutex statusWaitMutex;
    std::condition_variable statusWaitCv;
    std::thread initThread;
    std::thread statusThread;
    std::wstring bridgeKey;
    int bridgePort = 19840;
    HANDLE bridgeJob = nullptr;
    HANDLE bridgeProcess = nullptr;
    fs::path bridgeTempDir;

    // Управление фоновыми задачами без detach(): shutdown забирает все потоки
    // и дожидается их завершения до разрушения Impl.
    struct AsyncTask {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::mutex taskMutex;
    std::vector<AsyncTask> tasks;
    bool shuttingDown = false;
    bool shutdownDone = false;

    template <typename Fn>
    void runAsync(Fn&& fn) {
        std::lock_guard<std::mutex> lock(taskMutex);
        if (shuttingDown) return;
        for (auto it = tasks.begin(); it != tasks.end();) {
            if (it->done->load()) {
                if (it->thread.joinable()) it->thread.join();
                it = tasks.erase(it);
            } else {
                ++it;
            }
        }
        auto done = std::make_shared<std::atomic<bool>>(false);
        std::thread worker([task = std::forward<Fn>(fn), done]() mutable {
            try {
                task();
            } catch (...) {
                // Фоновые задачи не должны ронять приложение
            }
            done->store(true);
        });
        tasks.push_back({std::move(worker), std::move(done)});
    }

    void closeBridgeHandles() {
        if (bridgeProcess) {
            CloseHandle(bridgeProcess);
            bridgeProcess = nullptr;
        }
        if (bridgeJob) {
            CloseHandle(bridgeJob);
            bridgeJob = nullptr;
        }
    }

    void cleanupBridgeTemp() {
        if (bridgeTempDir.empty()) return;
        std::error_code ec;
        fs::remove_all(bridgeTempDir, ec);
        bridgeTempDir.clear();
    }

    bool spawnBridge(const std::wstring& cmdLine, const std::wstring& cwd) {
        const fs::path tempRoot = fs::path(StoragePaths::layout().cacheRoot) / L"BridgeTemp";
        std::error_code ec;
        fs::create_directories(tempRoot, ec);
        removeStaleBridgeTempDirs(tempRoot);
        bridgeTempDir = tempRoot / std::to_wstring(GetCurrentProcessId());
        std::error_code removeEc;
        fs::remove_all(bridgeTempDir, removeEc);
        fs::create_directories(bridgeTempDir, ec);
        if (!fs::is_directory(bridgeTempDir, ec)) bridgeTempDir.clear();
        std::vector<wchar_t> envBlock = bridgeTempDir.empty()
            ? std::vector<wchar_t>{}
            : buildBridgeEnvironment(bridgeTempDir);
        LPVOID envPtr = envBlock.empty() ? nullptr : envBlock.data();

        std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
        cmdBuf.push_back(L'\0');
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        const DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED |
            (envPtr ? CREATE_UNICODE_ENVIRONMENT : 0);
        if (!CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE, flags, envPtr,
                            cwd.c_str(), &si, &pi)) {
            return false;
        }
        if (!bridgeJob) {
            bridgeJob = CreateJobObjectW(nullptr, nullptr);
            if (bridgeJob) {
                JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
                limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
                if (!SetInformationJobObject(bridgeJob, JobObjectExtendedLimitInformation,
                                             &limits, sizeof(limits))) {
                    CloseHandle(bridgeJob);
                    bridgeJob = nullptr;
                }
            }
        }
        if (!bridgeJob || !AssignProcessToJobObject(bridgeJob, pi.hProcess) ||
            ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            if (bridgeJob) {
                CloseHandle(bridgeJob);
                bridgeJob = nullptr;
            }
            return false;
        }
        CloseHandle(pi.hThread);
        bridgeProcess = pi.hProcess;
        return true;
    }

    void launchBridgeProcess() {
        std::wstring dirArg = dataDir.wstring();
        std::string helperHash = embeddedRuntimeFileHash("SoundCloudNetworkHelper.exe");
        if (helperHash.empty()) {
            const fs::path helperPath = (runtimeDir.empty() ? exeDir : runtimeDir) / "SoundCloudNetworkHelper.exe";
            helperHash = fileSha256Hex(helperPath);
        }
        std::wstring helperArg;
        if (helperHash.size() == 64) {
            helperArg = L" --helper-sha256 " + MetadataParser::utf8ToWide(helperHash);
        }

        // Test hook: allow an isolated local mock bridge executable for integration tests.
        wchar_t* bridgeOverrideRaw = nullptr;
        if (_wdupenv_s(&bridgeOverrideRaw, nullptr, L"JEWELFLOW_BRIDGE_EXE") == 0 && bridgeOverrideRaw) {
            const fs::path overridePath(bridgeOverrideRaw);
            free(bridgeOverrideRaw);
            std::error_code overrideEc;
            if (!overridePath.empty() && fs::is_regular_file(overridePath, overrideEc)) {
                std::wstring cmdLine = L"\"" + overridePath.wstring() + L"\" --port " +
                                       std::to_wstring(bridgePort) + L" --portable-data" + helperArg;
                if (spawnBridge(cmdLine, dirArg)) return;
            }
        }

        // 1. Приоритет №1: Автономный скомпилированный бинарник ym_bridge.exe
        // (содержит всё окружение и библиотеки yandex-music, не требует установленного Python у пользователя)
        fs::path bridgeExe = (runtimeDir.empty() ? exeDir : runtimeDir) / "ym_bridge.exe";
        if (!fs::exists(bridgeExe)) {
            bridgeExe = fs::current_path() / "ym_bridge.exe";
        }
        if (!fs::exists(bridgeExe)) {
            bridgeExe = fs::current_path() / "dist" / "ym_bridge.exe";
        }
        if (!fs::exists(bridgeExe)) {
            bridgeExe = fs::current_path() / "dist" / "ym_bridge" / "ym_bridge.exe";
        }

        if (fs::exists(bridgeExe)) {
            std::wstring cmdLine = L"\"" + bridgeExe.wstring() + L"\" --port " +
                                   std::to_wstring(bridgePort) + L" --portable-data" + helperArg;
            if (spawnBridge(cmdLine, dirArg)) return;
        }

        // 2. Приоритет №2 (режим разработки): Исходный скрипт ym_bridge.py через локальный интерпретатор Python
        fs::path scriptPath = exeDir / "ym_bridge.py";
        if (!fs::exists(scriptPath)) {
            scriptPath = fs::current_path() / "ym_bridge.py";
        }
        if (!fs::exists(scriptPath)) {
            scriptPath = fs::path("ym_bridge.py");
        }

        if (fs::exists(scriptPath)) {
            std::wstring scriptArg = L"\"" + scriptPath.wstring() + L"\"";
            std::vector<std::wstring> candidates;

            wchar_t* localAppData = nullptr;
            if (_wdupenv_s(&localAppData, nullptr, L"LOCALAPPDATA") == 0 && localAppData) {
                fs::path pyRoot = fs::path(localAppData) / L"Programs" / L"Python";
                std::error_code ec;
                if (fs::exists(pyRoot, ec)) {
                    for (const auto& entry : fs::directory_iterator(pyRoot, ec)) {
                        if (entry.is_directory(ec)) {
                            fs::path pw = entry.path() / L"pythonw.exe";
                            if (fs::exists(pw, ec)) candidates.push_back(pw.wstring());
                            fs::path p = entry.path() / L"python.exe";
                            if (fs::exists(p, ec)) candidates.push_back(p.wstring());
                        }
                    }
                }
                free(localAppData);
            }

            candidates.push_back(L"pythonw.exe");
            candidates.push_back(L"pyw.exe");
            candidates.push_back(L"python.exe");
            candidates.push_back(L"py.exe");

            for (const auto& launcher : candidates) {
                std::wstring cmdLine = L"\"" + launcher + L"\" " + scriptArg +
                                       L" --port " + std::to_wstring(bridgePort) + L" --portable-data" + helperArg;
                if (spawnBridge(cmdLine, dirArg)) return;
            }
        }
    }

    void queryStatusDirect() {
        const uint64_t epoch = authEpoch.load();
        const uint64_t vkEpoch = vkAuthEpoch.load();
        std::string json = httpGetLocalUtf8(bridgePort, L"/status", 100, bridgeKey);
        if (!json.empty()) {
            const bool auth = extractJsonBool(json, "authenticated");
            const std::string user = extractJsonString(json, "user");
            const bool vkAuth = extractJsonBool(json, "vk_authenticated");
            const int vkAccount = extractJsonInt(json, "vk_account_id");
            const std::string vkUser = extractJsonString(json, "vk_user");
            const std::string vkMessage = extractJsonString(json, "vk_message");
            const bool vkBusy = extractJsonBool(json, "vk_busy");
            const bool vkExpired = extractJsonBool(json, "vk_session_expired");
            const double vkRetryAfter = extractJsonDouble(json, "vk_retry_after");
            bool vkApplied = false;
            {
                std::lock_guard<std::mutex> lock(authMutex);
                if (authEpoch.load() == epoch) {
                    isAuthenticated = auth;
                    userName = user;
                    if (auth) {
                        authMessage = "Авторизован как: " + (user.empty() ? std::string("Пользователь") : user);
                    } else {
                        authMessage = "";
                    }
                }
                if (vkAuthEpoch.load() == vkEpoch && !vkLocalAuthActive) {
                    isVkAuthenticated = vkAuth;
                    if (vkAccount > 0) vkAccountId = vkAccount;
                    vkUserName = vkUser;
                    vkAuthMessage = vkMessage;
                    isVkAuthBusy = vkBusy;
                    isVkSessionExpired = vkExpired;
                    vkApplied = true;
                    if (vkRetryAfter > 0.0) {
                        const long long untilMs = steadyNowMs() +
                            static_cast<long long>(vkRetryAfter * 1000.0);
                        if (untilMs > vkCooldownUntilMs.load()) vkCooldownUntilMs.store(untilMs);
                    }
                }
            }
            // Publish readiness only after auth fields are visible to readers.
            isVkAuthStateKnown.store(true);
            isBridgeRunning.store(true);
            (void)vkApplied;
        }
    }
};

YandexMusicManager& YandexMusicManager::instance() {
    static YandexMusicManager s_instance;
    return s_instance;
}

YandexMusicManager::YandexMusicManager() : m_impl(std::make_unique<Impl>()) {}

YandexMusicManager::~YandexMusicManager() {
    shutdown();
}

void YandexMusicManager::init(const fs::path& exeDir) {
    if (!m_impl) return;
    m_impl->exeDir = exeDir;
    m_impl->dataDir = fs::path(StoragePaths::layout().dataRoot);
    m_impl->bridgeKey = loadOrCreateBridgeKey(fs::path(StoragePaths::layout().configRoot));
    if (m_impl->bridgeKey.size() < 32) {
        OutputDebugStringW(L"JewelFlow: cannot create bridge key; music bridge disabled\n");
        return;
    }
    m_impl->bridgePort = findFreeLocalPort();
    m_impl->initThread = std::thread([this]() {
        m_impl->runtimeDir = prepareEmbeddedRuntime(&m_impl->shutdownRequested);
        if (m_impl->shutdownRequested.load()) return;
        m_impl->launchBridgeProcess();
        if (m_impl->shutdownRequested.load()) {
            m_impl->closeBridgeHandles();
            m_impl->cleanupBridgeTemp();
            return;
        }
        m_impl->statusThread = std::thread([this]() {
            const auto waitUnlessStopping = [this](std::chrono::milliseconds duration) {
                std::unique_lock<std::mutex> lock(m_impl->statusWaitMutex);
                return m_impl->statusWaitCv.wait_for(lock, duration, [this]() {
                    return m_impl->shutdownRequested.load();
                });
            };
            for (int i = 0; i < 60 && !m_impl->shutdownRequested; ++i) {
                m_impl->queryStatusDirect();
                if (m_impl->isBridgeRunning && !m_impl->isVkAuthBusy) break;
                if (waitUnlessStopping(std::chrono::milliseconds(i < 20 ? 50 : 300))) return;
            }
            while (!m_impl->shutdownRequested) {
                if (waitUnlessStopping(std::chrono::milliseconds(10000))) return;
                if (!m_impl->shutdownRequested) m_impl->queryStatusDirect();
            }
        });
    });
}

void YandexMusicManager::shutdown() {
    if (!m_impl) return;
    std::vector<Impl::AsyncTask> pending;
    {
        std::lock_guard<std::mutex> lock(m_impl->taskMutex);
        if (m_impl->shutdownDone) return;
        m_impl->shuttingDown = true;
        m_impl->shutdownRequested = true;
        pending.swap(m_impl->tasks);
    }
    m_impl->statusWaitCv.notify_all();
    if (m_impl->initThread.joinable()) {
        m_impl->initThread.join();
    }
    if (!m_impl->bridgeKey.empty() && m_impl->bridgeProcess) {
        httpGetLocalUtf8(m_impl->bridgePort, L"/shutdown", 80, m_impl->bridgeKey);
    }
    if (m_impl->bridgeProcess && WaitForSingleObject(m_impl->bridgeProcess, 160) == WAIT_TIMEOUT) {
        TerminateProcess(m_impl->bridgeProcess, 1);
        WaitForSingleObject(m_impl->bridgeProcess, 30);
    }
    m_impl->closeBridgeHandles();
    m_impl->cleanupBridgeTemp();
    if (m_impl->statusThread.joinable()) {
        m_impl->statusThread.join();
    }
    for (auto& task : pending) {
        if (task.thread.joinable()) task.thread.join();
    }
    std::lock_guard<std::mutex> lock(m_impl->taskMutex);
    m_impl->shutdownDone = true;
}

bool YandexMusicManager::isAuthenticated() const {
    return m_impl ? m_impl->isAuthenticated.load() : false;
}

std::string YandexMusicManager::getUserName() const {
    if (!m_impl) return "";
    std::lock_guard<std::mutex> lock(m_impl->authMutex);
    return m_impl->userName;
}

bool YandexMusicManager::isBridgeRunning() const {
    return m_impl ? m_impl->isBridgeRunning.load() : false;
}

bool YandexMusicManager::isVkAuthenticated() const {
    return m_impl ? m_impl->isVkAuthenticated.load() : false;
}

int YandexMusicManager::getVkAccountId() const {
    return m_impl ? m_impl->vkAccountId.load() : 0;
}

std::string YandexMusicManager::getVkUserName() const {
    if (!m_impl) return "";
    std::lock_guard<std::mutex> lock(m_impl->authMutex);
    return m_impl->vkUserName;
}

std::string YandexMusicManager::getVkAuthMessage() const {
    if (!m_impl) return "";
    std::lock_guard<std::mutex> lock(m_impl->authMutex);
    return m_impl->vkAuthMessage;
}

bool YandexMusicManager::isVkAuthBusy() const {
    return m_impl ? m_impl->isVkAuthBusy.load() : false;
}

bool YandexMusicManager::isVkSessionExpired() const {
    return m_impl ? m_impl->isVkSessionExpired.load() : false;
}

bool YandexMusicManager::isVkAuthStateKnown() const {
    return m_impl ? m_impl->isVkAuthStateKnown.load() : false;
}

void YandexMusicManager::importVkSessionAsync(const std::wstring& sessionPath,
                                              std::function<void(bool, const std::string&)> onDone) {
    if (!m_impl) return;
    uint64_t epoch;
    {
        std::lock_guard<std::mutex> lock(m_impl->authMutex);
        epoch = m_impl->vkAuthEpoch.fetch_add(1) + 1;
        m_impl->vkLocalAuthActive = true;
        m_impl->isVkAuthBusy = true;
        m_impl->vkAuthMessage = "Проверка файла сессии VK...";
        m_impl->vkCooldownUntilMs.store(0);
    }
    m_impl->runAsync([this, sessionPath, onDone, epoch]() {
        const std::string encoded = urlEncodeUtf8(MetadataParser::wideToUtf8(sessionPath));
        const std::wstring path = L"/vk/auth?path=" + MetadataParser::utf8ToWide(encoded);
        int httpStatus = 0;
        const std::string resp = httpGetLocalUtf8(m_impl->bridgePort, path, 20000,
                                                   m_impl->bridgeKey, &httpStatus, true);
        bool success = false;
        bool stale = false;
        std::string msg;
        {
            std::lock_guard<std::mutex> lock(m_impl->authMutex);
            if (m_impl->vkAuthEpoch.load() != epoch) {
                stale = true;
            } else if (!resp.empty()) {
                if (extractJsonString(resp, "status") == "ok") {
                    success = true;
                    const bool auth = extractJsonBool(resp, "authenticated");
                    const std::string user = extractJsonString(resp, "user");
                    const int account = extractJsonInt(resp, "account_id");
                    m_impl->isVkAuthenticated = auth;
                    m_impl->isVkSessionExpired = extractJsonBool(resp, "vk_session_expired");
                    if (auth && account > 0) m_impl->vkAccountId.store(account);
                    m_impl->vkUserName = user;
                    m_impl->vkAuthMessage = auth
                        ? ("Успешно авторизован VK как: " + (user.empty() ? std::string("аккаунт VK") : user))
                        : "Не удалось подтвердить сессию VK";
                    if (auth) {
                        m_impl->isVkSessionExpired = false;
                        m_impl->vkCooldownUntilMs.store(0);
                    }
                    msg = m_impl->vkAuthMessage;
                } else {
                    std::string err = extractJsonString(resp, "message");
                    if (err.empty()) err = "Не удалось авторизоваться VK";
                    if (extractJsonBool(resp, "vk_session_expired") ||
                        extractJsonBool(resp, "session_expired")) {
                        m_impl->isVkAuthenticated = false;
                        m_impl->isVkSessionExpired = true;
                        m_impl->vkUserName.clear();
                    }
                    m_impl->vkAuthMessage = err;
                    msg = err;
                }
                m_impl->vkLocalAuthActive = false;
                m_impl->isVkAuthBusy = false;
            } else {
                msg = "Нет ответа от локального моста VK Music (127.0.0.1:" +
                      std::to_string(m_impl->bridgePort) + ")";
                m_impl->vkAuthMessage = msg;
                m_impl->vkLocalAuthActive = false;
                m_impl->isVkAuthBusy = false;
            }
        }
        if (stale) msg = "Импорт сессии VK отменён";
        if (onDone) onDone(success, msg);
    });
}

void YandexMusicManager::logoutVkAsync(std::function<void()> onDone) {
    if (!m_impl) return;
    uint64_t epoch;
    {
        std::lock_guard<std::mutex> lock(m_impl->authMutex);
        epoch = m_impl->vkAuthEpoch.fetch_add(1) + 1;
        m_impl->vkLocalAuthActive = true;
        m_impl->isVkAuthenticated = false;
        m_impl->isVkSessionExpired = false;
        m_impl->isVkAuthBusy = false;
        m_impl->vkUserName.clear();
        m_impl->vkAccountId.store(0);
        m_impl->vkAuthMessage = "Вы вышли из аккаунта VK";
        m_impl->vkCooldownUntilMs.store(0);
    }
    m_impl->runAsync([this, onDone, epoch]() {
        httpGetLocalUtf8(m_impl->bridgePort, L"/vk/logout", 5000, m_impl->bridgeKey);
        {
            std::lock_guard<std::mutex> lock(m_impl->authMutex);
            if (m_impl->vkAuthEpoch.load() == epoch) {
                m_impl->vkAuthEpoch.fetch_add(1);
                m_impl->vkLocalAuthActive = false;
                m_impl->isVkAuthenticated = false;
                m_impl->isVkSessionExpired = false;
                m_impl->isVkAuthBusy = false;
                m_impl->vkUserName.clear();
                m_impl->vkAccountId.store(0);
                m_impl->vkAuthMessage = "Вы вышли из аккаунта VK";
                m_impl->vkCooldownUntilMs.store(0);
            }
        }
        if (onDone) onDone();
    });
}

void YandexMusicManager::startVkBrowserLoginAsync(std::function<void(bool success, const std::string& msg)> onDone) {
    if (!m_impl) return;
    uint64_t epoch;
    {
        std::lock_guard<std::mutex> lock(m_impl->authMutex);
        epoch = m_impl->vkAuthEpoch.fetch_add(1) + 1;
        m_impl->vkLocalAuthActive = true;
        m_impl->isVkAuthBusy = true;
        m_impl->vkAuthMessage = "Открываю окно входа VK...";
        m_impl->vkCooldownUntilMs.store(0);
    }
    m_impl->runAsync([this, onDone, epoch]() {
        if (ensureEmbeddedPlaywrightRuntime(&m_impl->shutdownRequested).empty()) {
            std::string msg = "Не удалось подготовить компонент входа VK";
            bool stale = false;
            {
                std::lock_guard<std::mutex> lock(m_impl->authMutex);
                if (m_impl->vkAuthEpoch.load() != epoch) {
                    stale = true;
                } else {
                    m_impl->vkAuthMessage = msg;
                    m_impl->isVkAuthBusy = false;
                    m_impl->vkLocalAuthActive = false;
                }
            }
            if (onDone) onDone(false, stale ? "Вход VK отменён" : msg);
            return;
        }
        bool stale = false;
        {
            std::lock_guard<std::mutex> lock(m_impl->authMutex);
            stale = (m_impl->vkAuthEpoch.load() != epoch);
        }
        if (stale) {
            if (onDone) onDone(false, "Вход VK отменён");
            return;
        }
        int httpStatus = 0;
        std::string resp = httpGetLocalUtf8(m_impl->bridgePort, L"/vk/login", 15000,
                                             m_impl->bridgeKey, &httpStatus, true);
        bool started = !resp.empty() && extractJsonString(resp, "status") == "ok";
        if (!started) {
            std::string msg = extractJsonString(resp, "message");
            if (msg.empty()) {
                msg = resp.empty() ? "Нет ответа от локального моста VK" : "Не удалось запустить вход VK через браузер";
            }
            stale = false;
            {
                std::lock_guard<std::mutex> lock(m_impl->authMutex);
                if (m_impl->vkAuthEpoch.load() != epoch) {
                    stale = true;
                } else {
                    m_impl->vkAuthMessage = msg;
                    m_impl->isVkAuthBusy = false;
                    m_impl->vkLocalAuthActive = false;
                }
            }
            if (onDone) onDone(false, stale ? "Вход VK отменён" : msg);
            return;
        }
        bool authenticated = extractJsonBool(resp, "authenticated");
        std::string user = extractJsonString(resp, "user");
        std::string statusMsg = extractJsonString(resp, "message");
        bool busy = extractJsonBool(resp, "busy");
        stale = false;
        {
            std::lock_guard<std::mutex> lock(m_impl->authMutex);
            if (m_impl->vkAuthEpoch.load() != epoch) {
                stale = true;
            } else {
                m_impl->isVkAuthenticated = authenticated;
                m_impl->isVkSessionExpired = extractJsonBool(resp, "vk_session_expired");
                m_impl->vkUserName = user;
                if (!statusMsg.empty()) m_impl->vkAuthMessage = statusMsg;
                m_impl->isVkAuthBusy = true;
            }
        }
        if (stale) {
            if (onDone) onDone(false, "Вход VK отменён");
            return;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(15);
        while (!m_impl->shutdownRequested && busy && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            if (m_impl->shutdownRequested) break;
            {
                std::lock_guard<std::mutex> lock(m_impl->authMutex);
                if (m_impl->vkAuthEpoch.load() != epoch) {
                    stale = true;
                    break;
                }
            }
            std::string st = httpGetLocalUtf8(m_impl->bridgePort, L"/status", 500, m_impl->bridgeKey);
            if (st.empty()) continue;
            const bool nextAuth = extractJsonBool(st, "vk_authenticated");
            const int nextAccount = extractJsonInt(st, "vk_account_id");
            const std::string nextUser = extractJsonString(st, "vk_user");
            const std::string nextMsg = extractJsonString(st, "vk_message");
            const bool nextBusy = extractJsonBool(st, "vk_busy");
            {
                std::lock_guard<std::mutex> lock(m_impl->authMutex);
                if (m_impl->vkAuthEpoch.load() != epoch) {
                    stale = true;
                    break;
                }
                authenticated = nextAuth;
                user = nextUser;
                statusMsg = nextMsg;
                busy = nextBusy;
                m_impl->isVkAuthenticated = authenticated;
                if (nextAccount > 0) m_impl->vkAccountId.store(nextAccount);
                m_impl->isVkSessionExpired = extractJsonBool(st, "vk_session_expired");
                m_impl->vkUserName = user;
                if (!statusMsg.empty()) m_impl->vkAuthMessage = statusMsg;
                m_impl->isVkAuthBusy = true;
            }
        }
        if (stale) {
            if (onDone) onDone(false, "Вход VK отменён");
            return;
        }
        if (busy) {
            statusMsg = "Время ожидания входа VK истекло";
        } else if (authenticated && statusMsg.empty()) {
            statusMsg = user.empty() ? "Аккаунт VK подключён" : ("Успешно авторизован VK как: " + user);
        } else if (!authenticated && statusMsg.empty()) {
            statusMsg = "Вход VK не выполнен";
        }
        {
            std::lock_guard<std::mutex> lock(m_impl->authMutex);
            if (m_impl->vkAuthEpoch.load() != epoch) {
                stale = true;
            } else {
                m_impl->isVkAuthenticated = authenticated;
                if (authenticated) {
                    m_impl->isVkSessionExpired = false;
                    m_impl->vkCooldownUntilMs.store(0);
                }
                m_impl->vkUserName = user;
                m_impl->vkAuthMessage = statusMsg;
                m_impl->isVkAuthBusy = false;
                m_impl->vkLocalAuthActive = false;
            }
        }
        if (stale) {
            if (onDone) onDone(false, "Вход VK отменён");
            return;
        }
        if (onDone) onDone(authenticated, statusMsg);
    });
}

void YandexMusicManager::cancelVkBrowserLoginAsync() {
    if (!m_impl) return;
    uint64_t epoch;
    {
        std::lock_guard<std::mutex> lock(m_impl->authMutex);
        epoch = m_impl->vkAuthEpoch.fetch_add(1) + 1;
        m_impl->vkLocalAuthActive = true;
        m_impl->isVkAuthBusy = false;
        m_impl->vkAuthMessage = "Отмена входа VK...";
    }
    m_impl->runAsync([this, epoch]() {
        int httpStatus = 0;
        const std::string resp = httpGetLocalUtf8(m_impl->bridgePort, L"/vk/login/cancel", 5000,
                                                   m_impl->bridgeKey, &httpStatus, true);
        {
            std::lock_guard<std::mutex> lock(m_impl->authMutex);
            if (m_impl->vkAuthEpoch.load() == epoch) {
                m_impl->vkLocalAuthActive = false;
                m_impl->isVkAuthBusy = false;
                std::string msg = extractJsonString(resp, "message");
                if (msg.empty()) msg = "Вход отменён";
                if (!resp.empty() && extractJsonString(resp, "status") == "ok") {
                    m_impl->isVkAuthenticated = extractJsonBool(resp, "authenticated");
                    m_impl->isVkSessionExpired = extractJsonBool(resp, "vk_session_expired");
                    m_impl->vkUserName = extractJsonString(resp, "user");
                }
                m_impl->vkAuthMessage = msg;
            }
        }
    });
}

void YandexMusicManager::cancelDownloadAsync(const std::string& trackId) {
    if (!m_impl || trackId.empty()) return;
    m_impl->runAsync([this, trackId]() {
        const std::wstring path = L"/vk/download/cancel?id=" +
                                  MetadataParser::utf8ToWide(urlEncodeUtf8(trackId));
        httpGetLocalUtf8(m_impl->bridgePort, path, 4000, m_impl->bridgeKey);
    });
}

void YandexMusicManager::submitTokenAsync(const std::string& tokenOrUrl, std::function<void(bool success, const std::string& msg)> onDone) {
    if (!m_impl) return;
    m_impl->isAuthBusy = true;
    {
        std::lock_guard<std::mutex> lock(m_impl->authMutex);
        m_impl->authMessage = "Проверка токена в Яндекс Музыке...";
    }
    const uint64_t epoch = m_impl->authEpoch.fetch_add(1) + 1;

    m_impl->runAsync([this, tokenOrUrl, onDone, epoch]() {
        const std::string body = std::string("{\"token\":\"") + jsonEscapeUtf8(tokenOrUrl) +
            "\",\"generation\":" + std::to_string(epoch) + "}";
        std::string resp;
        if (m_impl->authEpoch.load() == epoch) {
            resp = httpPostLocalUtf8(m_impl->bridgePort, L"/auth", body, 15000, m_impl->bridgeKey);
        }

        bool success = false;
        std::string msg;

        if (!resp.empty()) {
            std::string st = extractJsonString(resp, "status");
            if (st == "ok") {
                bool auth = extractJsonBool(resp, "authenticated");
                std::string user = extractJsonString(resp, "user");
                {
                    std::lock_guard<std::mutex> lock(m_impl->authMutex);
                    if (m_impl->authEpoch.load() != epoch) {
                        m_impl->authMessage = "Авторизация отменена";
                        msg = m_impl->authMessage;
                    } else {
                        success = true;
                        m_impl->isAuthenticated = auth;
                        m_impl->userName = user;
                        m_impl->authMessage = "Успешно авторизован как: " + user;
                        msg = m_impl->authMessage;
                    }
                }
            } else {
                std::string err = extractJsonString(resp, "message");
                if (err.empty()) err = "Не удалось авторизоваться";
                {
                    std::lock_guard<std::mutex> lock(m_impl->authMutex);
                    m_impl->authMessage = err;
                    msg = err;
                }
            }
        } else {
            std::lock_guard<std::mutex> lock(m_impl->authMutex);
            if (m_impl->authEpoch.load() != epoch) {
                msg = "Авторизация отменена";
            } else {
                msg = "Нет ответа от локального моста Яндекс Музыки (127.0.0.1:" +
                      std::to_string(m_impl->bridgePort) + ")";
            }
            m_impl->authMessage = msg;
        }

        m_impl->isAuthBusy = false;
        if (onDone) {
            onDone(success, msg);
        }
    });
}

void YandexMusicManager::logoutAsync(std::function<void()> onDone) {
    if (!m_impl) return;
    const uint64_t generation = m_impl->authEpoch.fetch_add(1) + 1;
    m_impl->runAsync([this, onDone, generation]() {
        const std::wstring path = L"/logout?generation=" + std::to_wstring(generation);
        std::string resp = httpGetLocalUtf8(m_impl->bridgePort, path, 5000, m_impl->bridgeKey);
        std::string message;
        if (resp.empty()) {
            message = "Нет ответа от локального моста Яндекс Музыки — выход выполнен локально";
        } else {
            std::string st = extractJsonString(resp, "status");
            if (st == "ok") {
                message = "Вы вышли из аккаунта";
            } else {
                message = extractJsonString(resp, "message");
                if (message.empty()) message = "Не удалось полностью удалить сохранённый токен Яндекса";
            }
        }
        {
            std::lock_guard<std::mutex> lock(m_impl->authMutex);
            m_impl->isAuthenticated = false;
            m_impl->userName = "";
            m_impl->authMessage = message;
        }
        if (onDone) onDone();
    });
}

void YandexMusicManager::searchAsync(const std::string& query, bool soundCloud, bool vkMusic) {
    if (!m_impl) return;

    if (query.empty()) {
        clearSearchResults();
        return;
    }

    uint64_t seq;
    {
        std::lock_guard<std::mutex> lock(m_impl->searchMutex);
        seq = ++m_impl->searchSeq;
        m_impl->searchResult = std::make_shared<const YmSearchResult>(YmSearchResult{{}, {}, true});
    }

    m_impl->runAsync([this, query, seq, soundCloud, vkMusic]() {
        // The packaged bridge can still be unpacking when the first query is submitted.
        for (int attempt = 0; attempt < 30 && !m_impl->isBridgeRunning; ++attempt) {
            if (m_impl->shutdownRequested || seq != m_impl->searchSeq) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
        if (m_impl->shutdownRequested || seq != m_impl->searchSeq) return;

        if (vkMusic) {
            const long long untilMs = m_impl->vkCooldownUntilMs.load();
            if (untilMs > 0 && steadyNowMs() < untilMs) {
                std::lock_guard<std::mutex> lock(m_impl->searchMutex);
                if (seq == m_impl->searchSeq) {
                    m_impl->searchResult = std::make_shared<const YmSearchResult>(YmSearchResult{
                        {}, "VK временно ограничил частоту запросов. Повторите позже.", false,
                        "RATE_LIMITED", 429});
                }
                return;
            }
        }

        std::string encoded = urlEncodeUtf8(query);
        std::wstring path;
        if (vkMusic) {
            path = L"/vk/search?q=" + MetadataParser::utf8ToWide(encoded) + L"&limit=20";
        } else {
            path = (soundCloud ? L"/soundcloud/search?q=" : L"/search?q=") + MetadataParser::utf8ToWide(encoded);
        }
        const int timeoutMs = vkMusic ? 45000 : (soundCloud ? 90000 : 26000);
        const uint64_t vkEpoch = m_impl->vkAuthEpoch.load();
        int httpStatus = 0;
        std::string resp = vkMusic
            ? httpGetLocalUtf8(m_impl->bridgePort, path, timeoutMs, m_impl->bridgeKey, &httpStatus, true)
            : httpGetLocalUtf8(m_impl->bridgePort, path, timeoutMs, m_impl->bridgeKey);

        if (seq != m_impl->searchSeq) {
            // Устаревший запрос — игнорируем
            return;
        }

        std::vector<YmTrack> parsedTracks;
        std::string error;
        std::string errorCode;
        if (!resp.empty() && resp[0] == '[') {
            auto objs = extractJsonObjects(resp);
            parsedTracks.reserve(objs.size());
            for (const auto& obj : objs) {
                YmTrack t;
                t.id = extractJsonString(obj, "id");
                t.title = extractJsonString(obj, "title");
                t.artist = extractJsonString(obj, "artist");
                t.album = extractJsonString(obj, "album");
                t.duration = extractJsonInt(obj, "duration");
                t.thumbnailKey = MetadataParser::utf8ToWide(extractJsonString(obj, "thumb_path"));
                if (t.thumbnailKey.empty() && extractJsonBool(obj, "has_thumbnail")) {
                    t.thumbnailKey = L"ym:" + MetadataParser::utf8ToWide(t.id);
                }
                if (!t.id.empty() && !t.title.empty()) {
                    parsedTracks.push_back(std::move(t));
                }
            }
        } else {
            error = extractJsonString(resp, "message");
            if (error.empty()) error = "Нет ответа от локального моста поиска";
            if (vkMusic) {
                errorCode = extractJsonString(resp, "code");
                if (errorCode == "RATE_LIMITED") {
                    const double retryAfter = extractJsonDouble(resp, "retry_after");
                    if (retryAfter > 0.0 && m_impl->vkAuthEpoch.load() == vkEpoch) {
                        const long long untilMs = steadyNowMs() +
                            static_cast<long long>(retryAfter * 1000.0);
                        if (untilMs > m_impl->vkCooldownUntilMs.load()) {
                            m_impl->vkCooldownUntilMs.store(untilMs);
                        }
                    }
                }
            }
        }

        std::lock_guard<std::mutex> lock(m_impl->searchMutex);
        if (seq == m_impl->searchSeq) {
            m_impl->searchResult = std::make_shared<const YmSearchResult>(YmSearchResult{
                std::move(parsedTracks), std::move(error), false,
                std::move(errorCode), vkMusic ? httpStatus : 0});
        }
    });
}

std::shared_ptr<const YmSearchResult> YandexMusicManager::getSearchResult() {
    static const auto empty = std::make_shared<const YmSearchResult>();
    if (!m_impl) return empty;
    std::lock_guard<std::mutex> lock(m_impl->searchMutex);
    return m_impl->searchResult;
}

void YandexMusicManager::clearSearchResults() {
    if (!m_impl) return;
    std::lock_guard<std::mutex> lock(m_impl->searchMutex);
    m_impl->searchSeq++;
    m_impl->searchResult = std::make_shared<const YmSearchResult>();
}

std::wstring YandexMusicManager::fetchThumbnailPath(const std::wstring& trackId) {
    if (!m_impl || trackId.empty() || m_impl->shutdownRequested) return {};
    const auto encoded = urlEncodeUtf8(MetadataParser::wideToUtf8(trackId));
    const auto request = L"/thumbnail?id=" + MetadataParser::utf8ToWide(encoded);
    const auto timeout = trackId.starts_with(L"sc_") ? 25000 :
                              (trackId.starts_with(L"vk_") ? 20000 : 4500);
    const auto response = httpGetLocalUtf8(m_impl->bridgePort, request, timeout, m_impl->bridgeKey);
    return MetadataParser::utf8ToWide(extractJsonString(response, "thumb_path"));
}

std::string YandexMusicManager::fetchDownloadedLyrics(const std::wstring& path) {
    if (!m_impl || m_impl->shutdownRequested) return {};
    const auto stem = fs::path(path).stem().wstring();
    if (!stem.starts_with(L"ym_") || stem.size() <= 3 ||
        stem.find_first_not_of(L"0123456789", 3) != std::wstring::npos) return {};
    const auto request = L"/lyrics?id=" + stem.substr(3);
    const auto response = httpGetLocalUtf8(m_impl->bridgePort, request, 7000, m_impl->bridgeKey);
    return extractJsonString(response, "lyrics");
}

void YandexMusicManager::downloadTrackAsync(const YmTrack& track, uint64_t interactionSeq) {
    if (!m_impl || track.id.empty()) return;

    {
        std::lock_guard<std::mutex> lock(m_impl->downloadMutex);
        if (m_impl->downloadProgress.count(track.id)) {
            // Уже скачивается
            return;
        }
        m_impl->downloadProgress.emplace(track.id, -1);
    }

    m_impl->runAsync([this, track, interactionSeq]() {
        const bool soundCloud = track.id.starts_with("sc_");
        const bool vkMusic = track.id.starts_with("vk_");
        std::wstring path = (vkMusic ? L"/vk/download?id=" :
                             (soundCloud ? L"/soundcloud/download?id=" : L"/download/status?id=")) +
                            MetadataParser::utf8ToWide(urlEncodeUtf8(track.id));
        const std::wstring pollPath = path;
        if (vkMusic) path += L"&start=1";
        std::string resp = httpGetLocalUtf8(m_impl->bridgePort, path, 4000, m_impl->bridgeKey);
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(5);
            while (!m_impl->shutdownRequested && std::chrono::steady_clock::now() < deadline &&
                   extractJsonString(resp, "status") == "pending") {
                {
                    std::lock_guard<std::mutex> lock(m_impl->downloadMutex);
                    m_impl->downloadProgress[track.id] = extractJsonInt(resp, "progress");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                if (m_impl->shutdownRequested) return;
                resp = httpGetLocalUtf8(m_impl->bridgePort, pollPath, 4000, m_impl->bridgeKey);
            }
            if (extractJsonString(resp, "status") == "pending") {
                resp = R"({"status":"error","message":"Истекло время скачивания трека"})";
            }
        }

        YmCompletedDownload completed;
        completed.trackId = track.id;
        completed.title = track.title;
        if (!resp.empty()) {
            std::string st = extractJsonString(resp, "status");
            if (st == "ok") {
                std::string filePath = extractJsonString(resp, "path");
                std::string coverFilePath = extractJsonString(resp, "cover_path");
                std::string respTitle = extractJsonString(resp, "title");
                std::string respArtist = extractJsonString(resp, "artist");
                std::string respAlbum = extractJsonString(resp, "album");
                int respDur = extractJsonInt(resp, "duration");
                if (respDur <= 0) respDur = track.duration;
                if (!filePath.empty()) {
                    std::wstring widePath = MetadataParser::utf8ToWide(filePath);
                    std::wstring wideCover = MetadataParser::utf8ToWide(coverFilePath);
                    std::error_code error;
                    if (fs::is_regular_file(widePath, error)) {
                        completed = {
                            track.id,
                            widePath,
                            wideCover,
                            respTitle.empty() ? track.title : respTitle,
                            respArtist.empty() ? track.artist : respArtist,
                            respAlbum.empty() ? track.album : respAlbum,
                            respDur, {}
                        };
                    }
                }
            }
        }

        if (completed.localPath.empty()) {
            completed.error = extractJsonString(resp, "message");
            if (completed.error.empty()) {
                completed.error = resp.empty() ? "Нет ответа от музыкального каталога" : "Файл трека не получен";
            }
        }
        completed.interactionSeq = interactionSeq;
        {
            std::lock_guard<std::mutex> lock(m_impl->downloadMutex);
            m_impl->completedDownloads.push_back(std::move(completed));
            m_impl->downloadProgress.erase(track.id);
        }
    });
}

int YandexMusicManager::downloadProgress(const std::string& trackId) const {
    if (!m_impl) return -2;
    std::lock_guard<std::mutex> lock(m_impl->downloadMutex);
    const auto it = m_impl->downloadProgress.find(trackId);
    return it != m_impl->downloadProgress.end() ? it->second : -2;
}

void YandexMusicManager::tagLocalFileAsync(const std::wstring& audioPath,
                                           const std::wstring& coverPath,
                                           const std::wstring& lyricsFilePath,
                                           std::function<void(bool, const std::string&)> onDone, const std::string& title, const std::string& artist) {
    if (!m_impl) return;
    m_impl->runAsync([this, audioPath, coverPath, lyricsFilePath, onDone, title, artist]() {
        std::string q = "/tag?path=" + urlEncodeUtf8(MetadataParser::wideToUtf8(audioPath));
        if (!coverPath.empty()) {
            q += "&cover=" + urlEncodeUtf8(MetadataParser::wideToUtf8(coverPath));
        }
        if (!lyricsFilePath.empty()) {
            q += "&lyrics_file=" + urlEncodeUtf8(MetadataParser::wideToUtf8(lyricsFilePath));
        }

        if (!title.empty()) q += "&title=" + urlEncodeUtf8(title);
        if (!artist.empty()) q += "&artist=" + urlEncodeUtf8(artist);
        std::string resp = httpGetLocalUtf8(m_impl->bridgePort, MetadataParser::utf8ToWide(q), 30000, m_impl->bridgeKey);
        bool ok = false;
        std::string msg;
        if (!resp.empty()) {
            ok = (extractJsonString(resp, "status") == "ok");
            msg = extractJsonString(resp, "message");
            if (ok && msg.empty()) msg = "Готово";
        } else {
            msg = "Нет ответа от локального моста (ym_bridge.exe)";
        }
        if (!ok && msg.find("Неизвестный эндпоинт") != std::string::npos) {
            msg = "Запущен старый ym_bridge.exe. Перезапустите плеер или распакуйте архив заново.";
        }
        if (onDone) onDone(ok, msg);
    });
}

std::vector<YmCompletedDownload> YandexMusicManager::pollCompletedDownloads() {
    if (!m_impl) return {};
    std::lock_guard<std::mutex> lock(m_impl->downloadMutex);
    std::vector<YmCompletedDownload> result = std::move(m_impl->completedDownloads);
    m_impl->completedDownloads.clear();
    return result;
}

static YmVkLibraryPage parseVkLibraryPagePayload(const std::string& resp, int httpStatus,
                                                 int defaultOffset, int defaultLimit) {
    YmVkLibraryPage page;
    page.httpStatus = httpStatus;

    const std::string status = extractJsonString(resp, "status");
    const std::string errorField = extractJsonString(resp, "error");
    std::string message = extractJsonString(resp, "message");
    const std::string vkStoppedMessage = extractJsonString(resp, "vk_stopped_message");
    const std::string vkLastCode = extractJsonString(resp, "vk_last_code");
    const std::string code = extractJsonString(resp, "code");
    if (message.empty()) message = vkStoppedMessage;
    if (message.empty()) message = errorField;

    page.errorCode = code;
    page.retryAfter = extractJsonDouble(resp, "retry_after");
    page.sessionExpired = extractJsonBool(resp, "session_expired") || extractJsonBool(resp, "vk_session_expired");
    page.authRequired = extractJsonBool(resp, "auth_required");
    page.vkStopped = extractJsonBool(resp, "vk_stopped") || code == "VK_STOPPED" || vkLastCode == "VK_STOPPED";
    page.cacheMiss = extractJsonBool(resp, "cache_miss");
    page.message = message;

    if (status != "ok") {
        std::string err = message;
        if (err.empty()) {
            if (page.vkStopped || code == "VK_STOPPED") err = "VK ограничил доступ к музыке";
            else if (code == "AUTH_REQUIRED" || httpStatus == 401 || page.sessionExpired) err = "Требуется авторизация VK";
            else if (code == "RATE_LIMITED" || httpStatus == 429) err = "VK временно ограничил частоту запросов. Повторите позже.";
            else err = "Не удалось загрузить библиотеку VK";
        }
        page.error = err;
        page.message = err;
        return page;
    }

    int parsed = 0;
    page.offset = extractJsonNullableInt(resp, "offset", parsed) ? parsed : defaultOffset;
    page.limit = extractJsonNullableInt(resp, "limit", parsed) ? parsed : defaultLimit;
    page.total = extractJsonNullableInt(resp, "total", parsed) ? parsed : -1;
    page.loadedCount = extractJsonInt(resp, "loaded_count");
    page.hasMore = extractJsonBool(resp, "has_more");
    page.complete = extractJsonBool(resp, "complete");
    page.source = extractJsonString(resp, "source");
    page.accountId = extractJsonInt(resp, "account_id");

    auto items = extractJsonObjectArrayField(resp, "items");
    if (items.empty()) items = extractJsonObjectArrayField(resp, "tracks");
    page.tracks.reserve(items.size());
    for (const auto& item : items) {
        YmTrack track;
        track.id = extractJsonString(item, "id");
        if (track.id.empty()) continue;
        track.title = extractJsonString(item, "title");
        track.artist = extractJsonString(item, "artist");
        track.album = extractJsonString(item, "album");
        track.duration = extractJsonInt(item, "duration");
        if (extractJsonBool(item, "has_thumbnail")) {
            track.thumbnailKey = L"ym:" + MetadataParser::utf8ToWide(track.id);
        }
        page.tracks.push_back(std::move(track));
    }
    if (extractJsonNullableInt(resp, "next_offset", parsed)) {
        page.nextOffset = parsed;
    } else {
        page.nextOffset = page.offset + static_cast<int>(page.tracks.size());
    }
    return page;
}

YmVkLibraryPage YandexMusicManager::fetchVkLibraryPage(int offset, int limit, bool allowNetwork, int timeoutMs) {
    YmVkLibraryPage page;
    if (!m_impl || !m_impl->isBridgeRunning.load() || m_impl->shutdownRequested.load()) {
        page.error = (m_impl && m_impl->shutdownRequested.load()) ? "Мост останавливается" : "Мост ещё не запущен";
        return page;
    }

    const int bridgePort = m_impl->bridgePort;
    const std::wstring bridgeKey = m_impl->bridgeKey;
    std::wstring path = L"/vk/library/page?offset=" + std::to_wstring(offset) +
                        L"&limit=" + std::to_wstring(limit);
    if (!allowNetwork) path += L"&cache_only=1";

    int httpStatus = 0;
    const std::string resp = httpGetLocalUtf8(bridgePort, path, timeoutMs, bridgeKey, &httpStatus, true);
    if (resp.empty()) {
        page.httpStatus = httpStatus;
        page.error = "Нет ответа от локального моста VK";
        return page;
    }
    return parseVkLibraryPagePayload(resp, httpStatus, offset, limit);
}

YmVkLibraryPage YandexMusicManager::fetchVkLibraryCacheSnapshot(int timeoutMs) {
    YmVkLibraryPage page;
    if (!m_impl || !m_impl->isBridgeRunning.load() || m_impl->shutdownRequested.load()) {
        page.error = (m_impl && m_impl->shutdownRequested.load()) ? "Мост останавливается" : "Мост ещё не запущен";
        return page;
    }
    const int bridgePort = m_impl->bridgePort;
    const std::wstring bridgeKey = m_impl->bridgeKey;
    int httpStatus = 0;
    const std::string resp = httpGetLocalUtf8(bridgePort, L"/vk/library/export", timeoutMs, bridgeKey, &httpStatus, true);
    if (resp.empty()) {
        page.httpStatus = httpStatus;
        page.error = "Нет ответа от локального моста VK";
        return page;
    }
    return parseVkLibraryPagePayload(resp, httpStatus, 0, 100);
}

YmVkLibrarySyncInfo YandexMusicManager::startVkLibrarySync(int timeoutMs, bool full, bool autoSync) {
    if (!m_impl || !m_impl->isBridgeRunning.load() || m_impl->shutdownRequested.load()) {
        YmVkLibrarySyncInfo info;
        info.error = (m_impl && m_impl->shutdownRequested.load()) ? "Мост останавливается" : "Мост ещё не запущен";
        return info;
    }
    const int bridgePort = m_impl->bridgePort;
    const std::wstring bridgeKey = m_impl->bridgeKey;
    int httpStatus = 0;
    std::wstring path = L"/vk/library/sync?start=1";
    if (full) path += L"&full=1";
    if (autoSync) path += L"&auto=1";
    const std::string resp = httpGetLocalUtf8(bridgePort, path, timeoutMs, bridgeKey, &httpStatus, true);
    return parseVkSyncInfo(resp, httpStatus);
}

YmVkLibrarySyncInfo YandexMusicManager::pollVkLibrarySync(int timeoutMs) {
    if (!m_impl || !m_impl->isBridgeRunning.load() || m_impl->shutdownRequested.load()) {
        YmVkLibrarySyncInfo info;
        info.error = (m_impl && m_impl->shutdownRequested.load()) ? "Мост останавливается" : "Мост ещё не запущен";
        return info;
    }
    const int bridgePort = m_impl->bridgePort;
    const std::wstring bridgeKey = m_impl->bridgeKey;
    int httpStatus = 0;
    const std::string resp = httpGetLocalUtf8(bridgePort, L"/vk/library/sync", timeoutMs, bridgeKey, &httpStatus, true);
    return parseVkSyncInfo(resp, httpStatus);
}

YmVkLibrarySyncInfo YandexMusicManager::cancelVkLibrarySync(int timeoutMs) {
    if (!m_impl || !m_impl->isBridgeRunning.load() || m_impl->shutdownRequested.load()) {
        YmVkLibrarySyncInfo info;
        info.error = (m_impl && m_impl->shutdownRequested.load()) ? "Мост останавливается" : "Мост ещё не запущен";
        return info;
    }
    const int bridgePort = m_impl->bridgePort;
    const std::wstring bridgeKey = m_impl->bridgeKey;
    int httpStatus = 0;
    const std::string resp = httpGetLocalUtf8(bridgePort, L"/vk/library/sync/cancel", timeoutMs, bridgeKey, &httpStatus, true);
    return parseVkSyncInfo(resp, httpStatus);
}

YmVkLibraryStatus YandexMusicManager::fetchVkLibraryStatus(int timeoutMs) {
    YmVkLibraryStatus status;
    if (!m_impl || !m_impl->isBridgeRunning.load() || m_impl->shutdownRequested.load()) {
        status.error = (m_impl && m_impl->shutdownRequested.load()) ? "Мост останавливается" : "Мост ещё не запущен";
        return status;
    }
    const int bridgePort = m_impl->bridgePort;
    const std::wstring bridgeKey = m_impl->bridgeKey;
    int httpStatus = 0;
    const std::string resp = httpGetLocalUtf8(bridgePort, L"/vk/library/status", timeoutMs, bridgeKey, &httpStatus, true);
    status.httpStatus = httpStatus;
    if (resp.empty()) {
        status.error = "Нет ответа от локального моста VK";
        return status;
    }

    const std::string responseStatus = extractJsonString(resp, "status");
    status.accountId = extractJsonInt(resp, "account_id");
    status.loadedCount = extractJsonInt(resp, "loaded_count");
    int total = 0;
    status.total = extractJsonNullableInt(resp, "total", total) ? total : -1;
    status.nextOffset = extractJsonInt(resp, "next_offset");
    status.complete = extractJsonBool(resp, "complete");
    status.hasCache = extractJsonBool(resp, "has_cache");
    status.syncing = extractJsonBool(resp, "syncing");
    status.stopped = extractJsonBool(resp, "stopped") || extractJsonBool(resp, "vk_stopped");
    status.lastCode = extractJsonString(resp, "last_code");
    if (status.lastCode.empty()) status.lastCode = extractJsonString(resp, "vk_last_code");
    status.stoppedMessage = extractJsonString(resp, "stopped_message");
    if (status.stoppedMessage.empty()) status.stoppedMessage = extractJsonString(resp, "vk_stopped_message");

    const std::string syncJson = extractJsonObjectField(resp, "sync");
    status.sync = parseVkSyncInfo(syncJson.empty() ? resp : syncJson, httpStatus);

    if (responseStatus != "ok" || (httpStatus != 0 && httpStatus >= 400)) {
        std::string err = extractJsonString(resp, "message");
        if (err.empty()) err = extractJsonString(resp, "error");
        if (err.empty()) {
            if (httpStatus == 401) err = "Требуется авторизация VK";
            else if (httpStatus == 429) err = "VK временно ограничил частоту запросов. Повторите позже.";
            else err = "Не удалось получить состояние библиотеки VK";
        }
        status.error = err;
    }
    return status;
}

std::string YandexMusicManager::getAuthMessage() const {
    if (!m_impl) return "";
    std::lock_guard<std::mutex> lock(m_impl->authMutex);
    return m_impl->authMessage;
}

bool YandexMusicManager::isAuthBusy() const {
    return m_impl ? m_impl->isAuthBusy.load() : false;
}
