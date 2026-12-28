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
                                        const std::string* body, int timeoutMs, const std::wstring& bridgeKey) {
    std::string result;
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

        if (statusCode >= 200) {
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

static std::string httpGetLocalUtf8(int port, const std::wstring& pathAndQuery, int timeoutMs, const std::wstring& bridgeKey) {
    return httpRequestLocalUtf8(port, L"GET", pathAndQuery, nullptr, timeoutMs, bridgeKey);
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
                    if (objects.size() >= 50) break;
                }
            } else if (c == ']' && depth == 0) {
                break;
            }
        }
    }
    return objects;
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
    std::atomic<bool> vkPlaywrightNeeded{false};
    std::atomic<uint64_t> authEpoch{0};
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

    void queryStatusDirect(bool playwrightReady = false) {
        const uint64_t epoch = authEpoch.load();
        std::string json = httpGetLocalUtf8(bridgePort,
                                            playwrightReady ? L"/status?vk_playwright_ready=1" : L"/status",
                                            100, bridgeKey);
        if (!json.empty()) {
            isBridgeRunning.store(true);
            bool auth = extractJsonBool(json, "authenticated");
            std::string user = extractJsonString(json, "user");
            bool vkAuth = extractJsonBool(json, "vk_authenticated");
            std::string vkUser = extractJsonString(json, "vk_user");
            std::string vkMessage = extractJsonString(json, "vk_message");
            bool vkBusy = extractJsonBool(json, "vk_busy");
            bool vkNeed = extractJsonBool(json, "vk_playwright_needed");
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
                isVkAuthenticated = vkAuth;
                vkUserName = vkUser;
                vkAuthMessage = vkMessage;
                isVkAuthBusy = vkBusy;
                vkPlaywrightNeeded = vkNeed;
            }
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
            bool playwrightExtractionAttempted = false;
            const auto preparePlaywrightIfNeeded = [&]() {
                if (m_impl->shutdownRequested.load() || !m_impl->isBridgeRunning.load() ||
                    !m_impl->vkPlaywrightNeeded.load() || playwrightExtractionAttempted) {
                    return;
                }
                playwrightExtractionAttempted = true;
                if (ensureEmbeddedPlaywrightRuntime(&m_impl->shutdownRequested).empty()) {
                    if (!m_impl->shutdownRequested.load()) {
                        std::lock_guard<std::mutex> lock(m_impl->authMutex);
                        m_impl->vkAuthMessage = "Не удалось подготовить компонент входа VK";
                    }
                } else if (!m_impl->shutdownRequested.load()) {
                    m_impl->queryStatusDirect(true);
                    m_impl->vkPlaywrightNeeded.store(false);
                }
            };
            for (int i = 0; i < 60 && !m_impl->shutdownRequested; ++i) {
                m_impl->queryStatusDirect();
                preparePlaywrightIfNeeded();
                if (m_impl->isBridgeRunning && !m_impl->isVkAuthBusy &&
                    !m_impl->vkPlaywrightNeeded.load()) break;
                if (waitUnlessStopping(std::chrono::milliseconds(i < 20 ? 50 : 300))) return;
            }
            while (!m_impl->shutdownRequested) {
                if (waitUnlessStopping(std::chrono::milliseconds(10000))) return;
                if (!m_impl->shutdownRequested) {
                    m_impl->queryStatusDirect();
                    preparePlaywrightIfNeeded();
                }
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

void YandexMusicManager::importVkSessionAsync(const std::wstring& sessionPath,
                                              std::function<void(bool, const std::string&)> onDone) {
    if (!m_impl) return;
    m_impl->isVkAuthBusy = true;
    {
        std::lock_guard<std::mutex> lock(m_impl->authMutex);
        m_impl->vkAuthMessage = "Проверка файла сессии VK...";
    }
    m_impl->runAsync([this, sessionPath, onDone]() {
        const std::string encoded = urlEncodeUtf8(MetadataParser::wideToUtf8(sessionPath));
        const std::wstring path = L"/vk/auth?path=" + MetadataParser::utf8ToWide(encoded);
        const std::string resp = httpGetLocalUtf8(m_impl->bridgePort, path, 20000, m_impl->bridgeKey);
        bool success = false;
        std::string msg;
        if (!resp.empty()) {
            if (extractJsonString(resp, "status") == "ok") {
                success = true;
                const bool auth = extractJsonBool(resp, "authenticated");
                const std::string user = extractJsonString(resp, "user");
                {
                    std::lock_guard<std::mutex> lock(m_impl->authMutex);
                    m_impl->isVkAuthenticated = auth;
                    m_impl->vkUserName = user;
                    m_impl->vkAuthMessage = auth
                        ? ("Успешно авторизован VK как: " + (user.empty() ? std::string("аккаунт VK") : user))
                        : "Не удалось подтвердить сессию VK";
                    msg = m_impl->vkAuthMessage;
                }
            } else {
                std::string err = extractJsonString(resp, "message");
                if (err.empty()) err = "Не удалось авторизоваться VK";
                {
                    std::lock_guard<std::mutex> lock(m_impl->authMutex);
                    m_impl->vkAuthMessage = err;
                    msg = err;
                }
            }
        } else {
            msg = "Нет ответа от локального моста VK Music (127.0.0.1:" +
                  std::to_string(m_impl->bridgePort) + ")";
            std::lock_guard<std::mutex> lock(m_impl->authMutex);
            m_impl->vkAuthMessage = msg;
        }
        m_impl->isVkAuthBusy = false;
        if (onDone) onDone(success, msg);
    });
}

void YandexMusicManager::logoutVkAsync(std::function<void()> onDone) {
    if (!m_impl) return;
    m_impl->runAsync([this, onDone]() {
        httpGetLocalUtf8(m_impl->bridgePort, L"/vk/logout", 5000, m_impl->bridgeKey);
        {
            std::lock_guard<std::mutex> lock(m_impl->authMutex);
            m_impl->isVkAuthenticated = false;
            m_impl->vkUserName.clear();
            m_impl->vkAuthMessage = "Вы вышли из аккаунта VK";
        }
        if (onDone) onDone();
    });
}

void YandexMusicManager::startVkBrowserLoginAsync(std::function<void(bool success, const std::string& msg)> onDone) {
    if (!m_impl) return;
    m_impl->isVkAuthBusy = true;
    {
        std::lock_guard<std::mutex> lock(m_impl->authMutex);
        m_impl->vkAuthMessage = "Открываю окно входа VK...";
    }
    m_impl->runAsync([this, onDone]() {
        if (ensureEmbeddedPlaywrightRuntime(&m_impl->shutdownRequested).empty()) {
            std::string msg = "Не удалось подготовить компонент входа VK";
            {
                std::lock_guard<std::mutex> lock(m_impl->authMutex);
                m_impl->vkAuthMessage = msg;
            }
            m_impl->isVkAuthBusy = false;
            if (onDone) onDone(false, msg);
            return;
        }
        std::string resp = httpGetLocalUtf8(m_impl->bridgePort, L"/vk/login", 15000, m_impl->bridgeKey);
        bool started = !resp.empty() && extractJsonString(resp, "status") == "ok";
        if (!started) {
            std::string msg = extractJsonString(resp, "message");
            if (msg.empty()) {
                msg = resp.empty() ? "Нет ответа от локального моста VK" : "Не удалось запустить вход VK через браузер";
            }
            {
                std::lock_guard<std::mutex> lock(m_impl->authMutex);
                m_impl->vkAuthMessage = msg;
            }
            m_impl->isVkAuthBusy = false;
            if (onDone) onDone(false, msg);
            return;
        }
        bool authenticated = extractJsonBool(resp, "authenticated");
        std::string user = extractJsonString(resp, "user");
        std::string statusMsg = extractJsonString(resp, "message");
        bool busy = extractJsonBool(resp, "busy");
        {
            std::lock_guard<std::mutex> lock(m_impl->authMutex);
            m_impl->isVkAuthenticated = authenticated;
            m_impl->vkUserName = user;
            if (!statusMsg.empty()) m_impl->vkAuthMessage = statusMsg;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(15);
        while (!m_impl->shutdownRequested && busy && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            if (m_impl->shutdownRequested) break;
            std::string st = httpGetLocalUtf8(m_impl->bridgePort, L"/status", 500, m_impl->bridgeKey);
            if (st.empty()) continue;
            authenticated = extractJsonBool(st, "vk_authenticated");
            user = extractJsonString(st, "vk_user");
            statusMsg = extractJsonString(st, "vk_message");
            busy = extractJsonBool(st, "vk_busy");
            {
                std::lock_guard<std::mutex> lock(m_impl->authMutex);
                m_impl->isVkAuthenticated = authenticated;
                m_impl->vkUserName = user;
                if (!statusMsg.empty()) m_impl->vkAuthMessage = statusMsg;
            }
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
            m_impl->isVkAuthenticated = authenticated;
            m_impl->vkUserName = user;
            m_impl->vkAuthMessage = statusMsg;
        }
        m_impl->isVkAuthBusy = false;
        if (onDone) onDone(authenticated, statusMsg);
    });
}

void YandexMusicManager::cancelVkBrowserLoginAsync() {
    if (!m_impl) return;
    {
        std::lock_guard<std::mutex> lock(m_impl->authMutex);
        m_impl->vkAuthMessage = "Отмена входа VK...";
    }
    m_impl->runAsync([this]() {
        httpGetLocalUtf8(m_impl->bridgePort, L"/vk/login/cancel", 5000, m_impl->bridgeKey);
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

        std::string encoded = urlEncodeUtf8(query);
        std::wstring path;
        if (vkMusic) {
            path = L"/vk/search?q=" + MetadataParser::utf8ToWide(encoded) + L"&limit=30";
        } else {
            path = (soundCloud ? L"/soundcloud/search?q=" : L"/search?q=") + MetadataParser::utf8ToWide(encoded);
        }
        const int timeoutMs = vkMusic ? 45000 : (soundCloud ? 90000 : 26000);
        std::string resp = httpGetLocalUtf8(m_impl->bridgePort, path, timeoutMs, m_impl->bridgeKey);

        if (seq != m_impl->searchSeq) {
            // Устаревший запрос — игнорируем
            return;
        }

        std::vector<YmTrack> parsedTracks;
        std::string error;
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
        }

        std::lock_guard<std::mutex> lock(m_impl->searchMutex);
        if (seq == m_impl->searchSeq) {
            m_impl->searchResult = std::make_shared<const YmSearchResult>(YmSearchResult{
                std::move(parsedTracks), std::move(error), false});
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

void YandexMusicManager::downloadTrackAsync(const YmTrack& track) {
    if (!m_impl || track.id.empty()) return;

    {
        std::lock_guard<std::mutex> lock(m_impl->downloadMutex);
        if (m_impl->downloadProgress.count(track.id)) {
            // Уже скачивается
            return;
        }
        m_impl->downloadProgress.emplace(track.id, -1);
    }

    m_impl->runAsync([this, track]() {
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

std::string YandexMusicManager::getAuthMessage() const {
    if (!m_impl) return "";
    std::lock_guard<std::mutex> lock(m_impl->authMutex);
    return m_impl->authMessage;
}

bool YandexMusicManager::isAuthBusy() const {
    return m_impl ? m_impl->isAuthBusy.load() : false;
}
