#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>

#include "CoverFetcher.hpp"
#include "Metadata.hpp"
#include "LyricsFetcher.hpp"
#include "TextUtils.hpp"
#include "StoragePaths.hpp"

#include <filesystem>
#include <fstream>
#include <vector>
#include <sstream>
#include <regex>
#include <algorithm>
#include <cctype>
#include <iomanip>
#include <iostream>

namespace fs = std::filesystem;
using TextUtils::urlEncodeUtf8;
using TextUtils::trimCopy;


static std::string cleanTrackQuery(const std::string& text) {
    std::string q = trimCopy(text);
    if (q.empty()) return {};
    try {
        static const std::regex reUrls(R"(https?://\S+|www\.\S+)", std::regex::icase);
        static const std::regex reBracketService(
            R"([\(\[]\s*(?:feat\.?|ft\.?|featuring|prod\.?|produced by|official\s*(?:video|audio|lyrics?|music video)|lyric\s*video|visualizer|audio|mv)\b[^\)\]]*[\)\]])",
            std::regex::icase);
        static const std::regex reFeatSuffix(
            R"(\s+(?:feat\.?|ft\.?|featuring|prod\.?|produced by)\s+.*$)",
            std::regex::icase);
        static const std::regex reRemasterParen(
            R"([\(\[]\s*remaster(?:ed)?\s*[^\)\]]*[\)\]])",
            std::regex::icase);
        static const std::regex reDashService(
            R"(\s+-\s+(?:official\s*(?:video|audio|lyrics?|music video)|lyric\s*video|visualizer|audio|mv)\s*$)",
            std::regex::icase);
        q = std::regex_replace(q, reUrls, " ");
        q = std::regex_replace(q, reBracketService, " ");
        q = std::regex_replace(q, reRemasterParen, " ");
        q = std::regex_replace(q, reFeatSuffix, "");
        q = std::regex_replace(q, reDashService, "");
    } catch (...) {}
    // Collapse whitespace and trim, сохраняя Unicode/кириллицу без искажений.
    std::string out;
    out.reserve(q.size());
    bool space = false;
    for (unsigned char c : q) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!out.empty()) space = true;
        } else {
            if (space) { out.push_back(' '); space = false; }
            out.push_back(static_cast<char>(c));
        }
    }
    return trimCopy(out);
}

std::string CoverFetcher::cleanTrackQueryForTest(const std::string& text) {
    return cleanTrackQuery(text);
}


static std::string httpGetUtf8(const std::wstring& host, const std::wstring& pathAndQuery, const std::wstring& userAgent) {
    std::string result;
    HINTERNET hSession = WinHttpOpen(userAgent.c_str(),
                                     WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME,
                                     WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return result;

    WinHttpSetTimeouts(hSession, 4000, 4000, 5000, 5000);

    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return result;
    }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", pathAndQuery.c_str(),
                                            nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES,
                                            WINHTTP_FLAG_SECURE);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return result;
    }

    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

    BOOL bResults = WinHttpSendRequest(hRequest,
                                       L"Accept: application/json, text/plain, */*\r\n",
                                       (DWORD)-1L,
                                       WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (bResults) {
        bResults = WinHttpReceiveResponse(hRequest, nullptr);
    }

    if (bResults) {
        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);

        if (statusCode >= 200 && statusCode < 300) {
            DWORD dwSize = 0;
            do {
                dwSize = 0;
                if (!WinHttpQueryDataAvailable(hRequest, &dwSize) || dwSize == 0) break;
                std::string chunk(dwSize, 0);
                DWORD dwDownloaded = 0;
                if (WinHttpReadData(hRequest, chunk.data(), dwSize, &dwDownloaded)) {
                    chunk.resize(dwDownloaded);
                    result.append(chunk);
                } else {
                    break;
                }
            } while (dwSize > 0);
        }
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return result;
}

static std::vector<uint8_t> httpGetBinary(const std::wstring& host, const std::wstring& pathAndQuery, const std::wstring& userAgent) {
    std::vector<uint8_t> result;
    HINTERNET hSession = WinHttpOpen(userAgent.c_str(),
                                     WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME,
                                     WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return result;

    WinHttpSetTimeouts(hSession, 4500, 4500, 6000, 6000);

    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return result;
    }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", pathAndQuery.c_str(),
                                            nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES,
                                            WINHTTP_FLAG_SECURE);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return result;
    }

    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

    BOOL bResults = WinHttpSendRequest(hRequest,
                                       L"Accept: image/jpeg, image/png, image/*, */*\r\n",
                                       (DWORD)-1L,
                                       WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (bResults) {
        bResults = WinHttpReceiveResponse(hRequest, nullptr);
    }

    if (bResults) {
        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);

        if (statusCode >= 200 && statusCode < 300) {
            DWORD dwSize = 0;
            do {
                dwSize = 0;
                if (!WinHttpQueryDataAvailable(hRequest, &dwSize) || dwSize == 0) break;
                size_t curSize = result.size();
                result.resize(curSize + dwSize);
                DWORD dwDownloaded = 0;
                if (WinHttpReadData(hRequest, result.data() + curSize, dwSize, &dwDownloaded)) {
                    result.resize(curSize + dwDownloaded);
                } else {
                    result.resize(curSize);
                    break;
                }
            } while (dwSize > 0);
        }
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return result;
}

static bool parseUrlComponents(const std::string& url, std::wstring& outHost, std::wstring& outPath) {
    std::string s = url;
    if (s.rfind("https://", 0) == 0) {
        s = s.substr(8);
    } else if (s.rfind("http://", 0) == 0) {
        s = s.substr(7);
    }

    auto slashPos = s.find('/');
    if (slashPos == std::string::npos) {
        outHost = MetadataParser::utf8ToWide(s);
        outPath = L"/";
    } else {
        outHost = MetadataParser::utf8ToWide(s.substr(0, slashPos));
        outPath = MetadataParser::utf8ToWide(s.substr(slashPos));
    }
    return !outHost.empty();
}

static std::string extractJsonString(const std::string& json, const std::string& fieldName) {
    std::string pattern = "\"" + fieldName + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return "";

    size_t colon = json.find(':', pos + pattern.size());
    if (colon == std::string::npos) return "";

    size_t valStart = colon + 1;
    while (valStart < json.size() && (json[valStart] == ' ' || json[valStart] == '\t' || json[valStart] == '\r' || json[valStart] == '\n')) {
        valStart++;
    }

    if (valStart >= json.size() || json[valStart] != '"') return "";

    std::string decoded;
    size_t i = valStart + 1;
    while (i < json.size()) {
        char c = json[i++];
        if (c == '"') break;
        if (c == '\\' && i < json.size()) {
            char esc = json[i++];
            if (esc == '/') decoded.push_back('/');
            else if (esc == '\\') decoded.push_back('\\');
            else if (esc == '"') decoded.push_back('"');
            else decoded.push_back(esc);
        } else {
            decoded.push_back(c);
        }
    }
    return decoded;
}

CoverFetcher::CoverFetcher() {
    m_running = true;
    m_workerThread = std::thread(&CoverFetcher::workerLoop, this);
}

void CoverFetcher::requestStop() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_running = false;
    }
    m_cv.notify_all();
}

CoverFetcher::~CoverFetcher() {
    requestStop();
    if (m_workerThread.joinable()) {
        m_workerThread.join();
    }
}

fs::path CoverFetcher::getCoverCacheDir() {
    fs::path dir = fs::path(StoragePaths::layout().cacheCovers);
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

static std::string fnvHex(uint64_t hash) {
    std::ostringstream ss;
    ss << std::hex << std::setfill('0') << std::setw(16) << hash;
    return ss.str();
}

static bool isPureAscii(const std::string& s) {
    for (unsigned char c : s) {
        if (c >= 0x80) return false;
    }
    return true;
}

fs::path CoverFetcher::cacheEmbeddedCover(std::span<const uint8_t> bytes) {
    if (bytes.empty()) return {};
    uint64_t hash = 14695981039346656037ULL;
    for (const uint8_t byte : bytes) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    const auto path = getCoverCacheDir() / ("embedded_" + fnvHex(hash) + "_" + std::to_string(bytes.size()) + ".jpg");
    std::error_code error;
    if (fs::file_size(path, error) == bytes.size() && !error) return path;

    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (out && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return path;

    fs::remove(temporary, error);
    if (fs::file_size(path, error) == bytes.size() && !error) return path;
    return {};
}

fs::path CoverFetcher::cacheEmbeddedCover(const std::wstring& imagePath) {
    std::ifstream in(fs::path(imagePath), std::ios::binary | std::ios::ate);
    if (!in.is_open()) return {};
    const auto size = in.tellg();
    if (size <= 0 || size > 20 * 1024 * 1024) return {};
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!in.read(reinterpret_cast<char*>(bytes.data()), size)) return {};
    return cacheEmbeddedCover(bytes);
}

std::string CoverFetcher::computeTrackCoverHash(const std::string& artist, const std::string& title) {
    // Хэшируем ВСЕ байты UTF-8 (а не только ASCII alnum), иначе все
    // кириллические исполнители/названия схлопываются в один и тот же хэш.
    // Python-сторона (ym_bridge.py) считает ровно так же.
    std::string s = artist + "__" + title;
    uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<unsigned char>(c - 'A' + 'a');
        }
        hash ^= static_cast<uint64_t>(c);
        hash *= 1099511628211ULL;
    }
    return fnvHex(hash);
}

fs::path CoverFetcher::getCachedCoverPath(const std::string& artist, const std::string& title) {
    fs::path dir = fs::path(StoragePaths::layout().cacheCovers);
    fs::path modern = dir / (computeTrackCoverHash(artist, title) + ".jpg");

    // Обратная совместимость: старый алгоритм был корректен только для ASCII
    // (он выбрасывал все байты >= 0x80). Для чисто латинских имён ищем старый файл,
    // чтобы не перекачивать уже имеющиеся обложки.
    std::error_code ec;
    if (!fs::exists(modern, ec) && isPureAscii(artist + "__" + title)) {
        uint64_t legacy = 14695981039346656037ULL;
        for (unsigned char c : (artist + "__" + title)) {
            if (std::isalnum(c)) {
                legacy ^= static_cast<uint64_t>(std::tolower(c));
                legacy *= 1099511628211ULL;
            }
        }
        fs::path oldPath = dir / (fnvHex(legacy) + ".jpg");
        if (fs::exists(oldPath, ec)) {
            return oldPath;
        }
    }
    return modern;
}

void CoverFetcher::requestCover(const std::wstring& widePath,
                                const std::string& artist,
                                const std::string& title,
                                const std::string& album,
                                bool forceRefresh) {
    if (widePath.empty() || title.empty()) return;
    std::unique_lock<std::mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    if (!forceRefresh) {
        const auto negative = m_negativeUntil.find(widePath);
        if (negative != m_negativeUntil.end()) {
            if (now < negative->second) return;
            m_negativeUntil.erase(negative);
        }
    } else {
        m_negativeUntil.erase(widePath);
    }
    if (!forceRefresh && m_inFlight.count(widePath)) return;
    constexpr size_t kMaxQueue = 256;
    if (forceRefresh) {
        for (auto it = m_queue.begin(); it != m_queue.end();) {
            if (it->widePath == widePath) {
                it = m_queue.erase(it);
            } else {
                ++it;
            }
        }
        if (m_queue.size() >= kMaxQueue) {
            m_inFlight.erase(m_queue.back().widePath);
            m_queue.pop_back();
        }
        m_inFlight.insert(widePath);
        m_queue.push_front({widePath, artist, title, album, true});
    } else {
        if (m_queue.size() >= kMaxQueue) return;
        m_inFlight.insert(widePath);
        m_queue.push_back({widePath, artist, title, album, false});
    }
    m_cv.notify_one();
}

std::vector<CoverResult> CoverFetcher::pollCompleted() {
    std::unique_lock<std::mutex> lock(m_mutex);
    std::vector<CoverResult> res;
    if (!m_completed.empty()) {
        res = std::move(m_completed);
        m_completed.clear();
    }
    return res;
}

void CoverFetcher::workerLoop() {
    while (m_running) {
        RequestItem req;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this]() {
                return !m_running || !m_queue.empty();
            });
            if (!m_running) break;
            req = std::move(m_queue.front());
            m_queue.pop_front();
        }

        const auto cachePath = getCachedCoverPath(req.artist, req.title);
        bool fileUpdated = false;
        const bool ok = fetchCoverOnline(req, cachePath, fileUpdated);

        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_inFlight.erase(req.widePath);
            if (ok) {
                m_negativeUntil.erase(req.widePath);
            } else {
                m_negativeUntil[req.widePath] = std::chrono::steady_clock::now() + std::chrono::minutes(10);
            }
            m_completed.push_back({std::move(req.widePath), ok ? cachePath.wstring() : std::wstring{},
                                   req.forceRefresh, fileUpdated, ok});
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}


namespace {

std::string foldCoverText(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    bool space = false;
    for (unsigned char c : text) {
        unsigned char v = c;
        if (v >= 'A' && v <= 'Z') v = static_cast<unsigned char>(v + 32);
        if (v < 128 && std::isalnum(v) == 0) {
            if (!out.empty()) space = true;
            continue;
        }
        if (space) { out.push_back(' '); space = false; }
        out.push_back(static_cast<char>(v));
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::vector<std::string> coverTokens(const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : foldCoverText(text)) {
        if (c == ' ') {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else cur.push_back(c);
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

bool coverTextMatches(const std::string& expected, const std::string& candidate, bool required) {
    const std::string e = foldCoverText(expected);
    const std::string c = foldCoverText(candidate);
    if (e.empty()) return !required;
    if (c.empty()) return false;
    if (e == c || c.find(e) != std::string::npos || e.find(c) != std::string::npos) return true;
    const auto et = coverTokens(expected);
    const auto ct = coverTokens(candidate);
    if (et.empty() || ct.empty()) return false;
    size_t inter = 0;
    for (const auto& a : et) {
        if (std::find(ct.begin(), ct.end(), a) != ct.end()) ++inter;
    }
    const float jaccard = static_cast<float>(inter) /
        static_cast<float>(et.size() + ct.size() - inter);
    return jaccard >= 0.5f;
}

bool coverCandidateMatches(const std::string& expectedTitle, const std::string& expectedArtist,
                           const std::string& candTitle, const std::string& candArtist) {
    if (!coverTextMatches(expectedTitle, candTitle, true)) return false;
    if (!expectedArtist.empty() && !candArtist.empty() &&
        !coverTextMatches(expectedArtist, candArtist, true)) return false;
    return true;
}

std::string coverJsonString(const std::string& object, const std::string& field) {
    const std::string pattern = "\"" + field + "\"";
    size_t pos = object.find(pattern);
    if (pos == std::string::npos) return {};
    const size_t colon = object.find(':', pos + pattern.size());
    if (colon == std::string::npos) return {};
    size_t v = colon + 1;
    while (v < object.size() && (object[v] == ' ' || object[v] == '\t' || object[v] == '\r' || object[v] == '\n')) ++v;
    if (v >= object.size() || object[v] != '"') return {};
    ++v;
    std::string out;
    while (v < object.size()) {
        char c = object[v++];
        if (c == '"') break;
        if (c == '\\' && v < object.size()) {
            char e = object[v++];
            if (e == 'n') out.push_back('\n');
            else if (e == 't') out.push_back('\t');
            else out.push_back(e);
        } else out.push_back(c);
    }
    return out;
}

// Вызывает callback для каждого JSON-объекта, содержащего markerField.
template <typename Fn>
void forEachJsonObjectWithField(const std::string& json, const std::string& markerField, Fn&& fn) {
    const std::string marker = "\"" + markerField + "\"";
    size_t search = 0;
    while (true) {
        const size_t pos = json.find(marker, search);
        if (pos == std::string::npos) break;
        search = pos + marker.size();
        // Ищем начало объемлющего объекта.
        int depth = 0;
        size_t begin = std::string::npos;
        for (size_t i = pos; i-- > 0;) {
            if (json[i] == '}') ++depth;
            else if (json[i] == '{') {
                if (depth == 0) { begin = i; break; }
                --depth;
            }
        }
        if (begin == std::string::npos) continue;
        depth = 0;
        bool inStr = false;
        size_t end = std::string::npos;
        for (size_t i = begin; i < json.size(); ++i) {
            char c = json[i];
            if (c == '"' && (i == 0 || json[i - 1] != '\\')) inStr = !inStr;
            if (inStr) continue;
            if (c == '{') ++depth;
            else if (c == '}') {
                --depth;
                if (depth == 0) { end = i + 1; break; }
            }
        }
        if (end == std::string::npos) continue;
        fn(json.substr(begin, end - begin));
    }
}

std::string deezerArtistName(const std::string& object) {
    const size_t artistPos = object.find("\"artist\"");
    if (artistPos == std::string::npos) return {};
    const size_t brace = object.find('{', artistPos);
    if (brace == std::string::npos) return {};
    size_t end = object.find('}', brace + 1);
    if (end == std::string::npos) end = object.size();
    return coverJsonString(object.substr(brace, end - brace + 1), "name");
}

} // namespace

bool CoverFetcher::fetchCoverOnline(const RequestItem& req, const fs::path& cachePath, bool& fileUpdated) {
    fileUpdated = false;
    if (req.artist.empty() && req.title.empty()) return false;
    if (!req.forceRefresh) {
        std::error_code error;
        const auto size = fs::file_size(cachePath, error);
        if (!error && size > 500 && size < 20 * 1024 * 1024) return true;
    }

    std::string cleanArtist = cleanTrackQuery(req.artist);
    std::string cleanTitle = cleanTrackQuery(req.title);
    if (cleanArtist == "Unknown Artist" || cleanArtist.empty()) cleanArtist.clear();
    if (cleanTitle.empty()) cleanTitle = cleanArtist;

    const std::string originalArtist = trimCopy(req.artist);
    const std::string originalTitle = trimCopy(req.title);
    std::vector<std::string> queries;
    auto addQuery = [&](const std::string& artist, const std::string& title) {
        std::string q = artist.empty() ? title : (artist + " " + title);
        q = trimCopy(q);
        if (!q.empty() && std::find(queries.begin(), queries.end(), q) == queries.end()) queries.push_back(q);
    };
    addQuery(originalArtist, originalTitle);
    addQuery(cleanArtist, cleanTitle);
    if (queries.empty()) return false;
    const std::string primaryQuery = queries.front();

    std::string artworkUrl;
    const auto cacheImage = [&] {
        if (artworkUrl.empty()) return false;
        std::vector<uint8_t> data;
        if (!downloadBinaryFromUrl(artworkUrl, data) || data.size() < 64 || data.size() > 20 * 1024 * 1024) {
            return false;
        }
        const bool isJpeg = data.size() >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF;
        const bool isPng = data.size() >= 8 && data[0] == 0x89 && data[1] == 0x50 &&
                           data[2] == 0x4E && data[3] == 0x47 && data[4] == 0x0D &&
                           data[5] == 0x0A && data[6] == 0x1A && data[7] == 0x0A;
        if (!isJpeg && !isPng) return false;
        std::error_code ec;
        fs::create_directories(cachePath.parent_path(), ec);
        const fs::path temp = cachePath.wstring() + L".tmp_" + std::to_wstring(GetCurrentProcessId());
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
            out.flush();
            if (!out.good()) { std::error_code re; fs::remove(temp, re); return false; }
        }
        const PreparedCover probe = MetadataParser::prepareCoverFromFile(temp, false);
        if (probe.width <= 0 || probe.height <= 0 || probe.pixels.empty()) {
            std::error_code re;
            fs::remove(temp, re);
            return false;
        }
        if (!MoveFileExW(temp.c_str(), cachePath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            std::error_code re; fs::remove(temp, re);
            return false;
        }
        fileUpdated = true;
        return true;
    };
    const auto findGeniusCover = [&] {
        const auto json = LyricsFetcher::fetchGeniusSearchJson(primaryQuery);
        const auto title = extractJsonString(json, "title");
        if (title.empty()) return false;
        if (!coverCandidateMatches(req.title, req.artist, title, "")) return false;
        artworkUrl = extractJsonString(json, "song_art_image_url");
        return artworkUrl.starts_with("https://images.genius.com/") && cacheImage();
    };
    if (req.forceRefresh && findGeniusCover()) return true;
    for (const auto& query : queries) {
        if (searchItunes(query, req.title, req.artist, artworkUrl) && cacheImage()) return true;
        if (searchDeezer(query, req.title, req.artist, artworkUrl) && cacheImage()) return true;
    }
    return !req.forceRefresh && findGeniusCover();
}

bool CoverFetcher::searchItunes(const std::string& query, const std::string& expectedTitle,
                                 const std::string& expectedArtist, std::string& outArtworkUrl) {
    if (trimCopy(query).empty()) return false;
    std::wstring host = L"itunes.apple.com";
    std::wstring path = L"/search?term=" + MetadataParser::utf8ToWide(urlEncodeUtf8(query)) + L"&entity=song&limit=8";
    std::wstring ua = L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36";
    std::string json = httpGetUtf8(host, path, ua);
    if (json.empty()) return false;

    std::string found;
    forEachJsonObjectWithField(json, "trackName", [&](const std::string& obj) {
        if (!found.empty()) return;
        const std::string title = coverJsonString(obj, "trackName");
        const std::string artist = coverJsonString(obj, "artistName");
        if (!coverCandidateMatches(expectedTitle, expectedArtist, title, artist)) return;
        std::string art = coverJsonString(obj, "artworkUrl100");
        if (art.empty()) art = coverJsonString(obj, "artworkUrl60");
        if (art.empty()) return;
        auto pos = art.find("100x100bb");
        if (pos != std::string::npos) art.replace(pos, 9, "1000x1000bb");
        else {
            pos = art.find("60x60bb");
            if (pos != std::string::npos) art.replace(pos, 7, "1000x1000bb");
        }
        found = art;
    });
    if (found.empty()) return false;
    outArtworkUrl = found;
    return true;
}

bool CoverFetcher::searchDeezer(const std::string& query, const std::string& expectedTitle,
                                 const std::string& expectedArtist, std::string& outArtworkUrl) {
    if (trimCopy(query).empty()) return false;
    std::wstring host = L"api.deezer.com";
    std::wstring path = L"/search?q=" + MetadataParser::utf8ToWide(urlEncodeUtf8(query)) + L"&limit=8";
    std::wstring ua = L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36";
    std::string json = httpGetUtf8(host, path, ua);
    if (json.empty()) return false;

    std::string found;
    forEachJsonObjectWithField(json, "title", [&](const std::string& obj) {
        if (!found.empty()) return;
        const std::string title = coverJsonString(obj, "title");
        const std::string artist = deezerArtistName(obj);
        if (!coverCandidateMatches(expectedTitle, expectedArtist, title, artist)) return;
        std::string art = coverJsonString(obj, "cover_xl");
        if (art.empty()) art = coverJsonString(obj, "cover_big");
        if (art.empty()) art = coverJsonString(obj, "cover_medium");
        if (!art.empty()) found = art;
    });
    if (found.empty()) return false;
    outArtworkUrl = found;
    return true;
}

bool CoverFetcher::downloadBinaryFromUrl(const std::string& url, std::vector<uint8_t>& outData) {
    std::wstring host, path;
    if (!parseUrlComponents(url, host, path)) return false;

    std::wstring ua = L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36";
    outData = httpGetBinary(host, path, ua);
    return (outData.size() > 500);
}
