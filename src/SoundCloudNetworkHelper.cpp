#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#include <tlhelp32.h>
#include <array>
#include <filesystem>
#include <string>
#include <vector>

#include "ZapretHashes.generated.hpp"

namespace {
std::vector<HANDLE> g_assetLocks;

std::wstring executablePath() {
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
        const size_t doubled = buffer.size() * 2;
        buffer.resize(doubled < kMaxExecutablePath ? doubled : kMaxExecutablePath);
    }
}

void closeAssetLocks() {
    for (HANDLE handle : g_assetLocks) {
        if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
    g_assetLocks.clear();
}

bool sha256Matches(HANDLE file, const char* expected) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = false;
    if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        std::array<BYTE, 65536> buffer{};
        DWORD read = 0;
        ok = true;
        while (ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) && read > 0) {
            if (BCryptHashData(hash, buffer.data(), read, 0) != 0) {
                ok = false;
                break;
            }
        }
        std::array<UCHAR, 32> digest{};
        if (ok && BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) == 0) {
            static constexpr char hex[] = "0123456789abcdef";
            char actual[65]{};
            for (size_t i = 0; i < digest.size(); ++i) {
                actual[i * 2] = hex[digest[i] >> 4];
                actual[i * 2 + 1] = hex[digest[i] & 0x0F];
            }
            ok = _stricmp(actual, expected) == 0;
        } else {
            ok = false;
        }
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

bool validateAssets(const std::filesystem::path& directory) {
    if (kZapretAssetHashCount == 0) return false;
    for (const auto& asset : kZapretAssetHashes) {
        const auto path = directory / asset.name;
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            closeAssetLocks();
            return false;
        }
        // Держим файл открытым с FILE_SHARE_READ до конца работы helper:
        // записать или подменить его после проверки нельзя.
        g_assetLocks.push_back(file);
        if (!sha256Matches(file, asset.sha256)) {
            closeAssetLocks();
            return false;
        }
    }
    return true;
}
bool externalFilter() {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return true;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        const std::wstring name = entry.szExeFile;
        if (_wcsicmp(name.c_str(), L"winws.exe") == 0 || _wcsicmp(name.c_str(), L"winws2.exe") == 0 ||
            _wcsicmp(name.c_str(), L"goodbyedpi.exe") == 0) {
            found = true;
            break;
        }
    }
    CloseHandle(snapshot);
    return found;
}

struct Filter {
    HANDLE job = nullptr;
    HANDLE process = nullptr;

    void stop() {
        if (job) {
            TerminateJobObject(job, 0);
            CloseHandle(job);
            job = nullptr;
        }
        if (process) {
            WaitForSingleObject(process, 3000);
            CloseHandle(process);
            process = nullptr;
        }
    }

    ~Filter() { stop(); }
};

struct DriverRegistration {
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    std::filesystem::path driver;
    bool initiallyMissing = false;

    explicit DriverRegistration(const std::filesystem::path& directory) : driver(directory / L"WinDivert64.sys") {
        if (!manager) return;
        SC_HANDLE service = OpenServiceW(manager, L"WinDivert", SERVICE_QUERY_CONFIG);
        if (service) CloseServiceHandle(service);
        else initiallyMissing = GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST;
    }

    ~DriverRegistration() {
        if (!manager) return;
        if (initiallyMissing && !externalFilter()) {
            SC_HANDLE service = OpenServiceW(manager, L"WinDivert", SERVICE_QUERY_CONFIG | SERVICE_STOP | DELETE);
            if (service) {
                DWORD bytes = 0;
                QueryServiceConfigW(service, nullptr, 0, &bytes);
                if (bytes && bytes <= 65536) {
                    std::vector<BYTE> storage(bytes);
                    auto config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(storage.data());
                    if (QueryServiceConfigW(service, config, bytes, &bytes)) {
                        std::wstring path = config->lpBinaryPathName;
                        if (path.starts_with(L"\\??\\")) path.erase(0, 4);
                        if (_wcsicmp(path.c_str(), driver.c_str()) == 0) {
                            SERVICE_STATUS status{};
                            ControlService(service, SERVICE_CONTROL_STOP, &status);
                            DeleteService(service);
                        }
                    }
                }
                CloseServiceHandle(service);
            }
        }
        CloseServiceHandle(manager);
    }
};

bool launch(Filter& filter, const std::filesystem::path& directory, char profile) {
    const auto exe = directory / L"winws.exe";
    std::wstring args = L"\"" + exe.wstring() + L"\" --wf-tcp=443 --filter-tcp=443 "
                        L"--hostlist-domains=soundcloud.com,sndcdn.com,soundcloud.cloud ";
    const auto templateFile = (directory / L"tls_clienthello_www_google_com.bin").wstring();
    if (profile == '1') {
        args += L"--dpi-desync=fake,fakedsplit --dpi-desync-repeats=6 --dpi-desync-fooling=ts "
                L"--dpi-desync-fakedsplit-pattern=0x00 --dpi-desync-fake-tls=\"" +
                (directory / L"stun.bin").wstring() + L"\" --dpi-desync-fake-tls=\"" + templateFile + L"\"";
    } else if (profile == '2') {
        args += L"--dpi-desync=fake,multisplit --dpi-desync-repeats=6 --dpi-desync-fooling=badseq "
                L"--dpi-desync-badseq-increment=1000 --dpi-desync-fake-tls=\"" +
                (directory / L"stun.bin").wstring() + L"\" --dpi-desync-fake-tls=\"" + templateFile + L"\"";
    } else if (profile == '3') {
        args += L"--dpi-desync=multisplit --dpi-desync-split-pos=2 --dpi-desync-split-seqovl=652 "
                L"--dpi-desync-split-seqovl-pattern=\"" + templateFile + L"\"";
    } else {
        return false;
    }
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) return false;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        CloseHandle(job);
        return false;
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, directory.c_str(), &startup, &process)) {
        CloseHandle(job);
        return false;
    }
    const bool running = AssignProcessToJobObject(job, process.hProcess) &&
                         ResumeThread(process.hThread) != static_cast<DWORD>(-1) &&
                         WaitForSingleObject(process.hProcess, 500) == WAIT_TIMEOUT;
    CloseHandle(process.hThread);
    if (!running) {
        TerminateProcess(process.hProcess, 1);
        CloseHandle(job);
        CloseHandle(process.hProcess);
        return false;
    }
    filter.job = job;
    filter.process = process.hProcess;
    return true;
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 3 || wcslen(argv[2]) != 32) return 2;
    const auto port = wcstoul(argv[1], nullptr, 10);
    if (port == 0 || port > 65535) return 2;
    const std::wstring token(argv[2]);
    if (token.find_first_not_of(L"0123456789abcdef") != std::wstring::npos) return 2;

    const std::wstring executable = executablePath();
    if (executable.empty()) return 3;
    const auto directory = std::filesystem::path(executable).parent_path() / L"Zapret";
    if (!validateAssets(directory)) return 4;

    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 3;
    SOCKET connection = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<u_short>(port));

    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Global\\JewelFlow.SoundCloud.WinDivert");
    const bool isolated = mutex && WaitForSingleObject(mutex, 0) == WAIT_OBJECT_0;
    Filter filter;
    if (connection != INVALID_SOCKET &&
        connect(connection, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) {
        std::string auth;
        for (const wchar_t digit : token) auth.push_back(static_cast<char>(digit));
        if (send(connection, auth.data(), static_cast<int>(auth.size()), 0) == static_cast<int>(auth.size())) {
            DriverRegistration registration(directory);
            char command;
            while (recv(connection, &command, 1, 0) == 1) {
                filter.stop();
                char result = '0';
                if (command != 'S') {
                    if (!isolated || externalFilter()) result = 'C';
                    else if (!launch(filter, directory, command)) result = 'E';
                }
                if (send(connection, &result, 1, 0) != 1) break;
            }
            filter.stop();
        }
    }
    filter.stop();
    if (mutex) CloseHandle(mutex);
    closeAssetLocks();
    if (connection != INVALID_SOCKET) closesocket(connection);
    WSACleanup();
    return 0;
}
