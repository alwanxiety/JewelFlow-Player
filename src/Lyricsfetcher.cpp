#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>

#include "LyricsFetcher.hpp"
#include "LyricsMatch.hpp"
#include "TextUtils.hpp"
#include "StoragePaths.hpp"
#include "LrcUtils.hpp"
#include "Metadata.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <regex>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <iterator>

namespace fs = std::filesystem;
using TextUtils::isEscapedAt;
using TextUtils::appendUtf8Codepoint;
using TextUtils::urlEncodeUtf8;
using TextUtils::trimCopy;

// Флаг аварийной остановки: позволяет воркеру прервать сетевые попытки
// при завершении приложения, не дожидаясь всех таймаутов WinHTTP.
static std::atomic<bool> g_lyricsAbort{false};
static thread_local bool t_lyricsHttpError = false;

// Тестовый предохранитель: полностью отключает сетевые запросы без изменения боевого поведения.
static bool lyricsNetworkBlockedForTests() {
    wchar_t value[8]{};
    const DWORD length = GetEnvironmentVariableW(L"JEWELFLOW_LYRICS_OFFLINE", value, 8);
    if (length == 0 || length >= 8) return false;
    return !(length == 1 && value[0] == L'0');
}


static void replaceAllInPlace(std::string& str, const std::string& from, const std::string& to) {
    if (from.empty()) return;
    size_t pos = 0;
    while ((pos = str.find(from, pos)) != std::string::npos) {
        str.replace(pos, from.size(), to);
        pos += to.size();
    }
}


// Постоянный HTTP-клиент: один WinHTTP-сеанс и keep-alive соединения по хостам.
// Раньше на каждый запрос открывался новый сеанс — это добавляло TLS-handshake
// и заметно замедляло автопоиск (LRCLIB делает несколько запросов на трек).
#ifndef WINHTTP_OPTION_DECOMPRESSION
#define WINHTTP_OPTION_DECOMPRESSION 118
#endif
#ifndef WINHTTP_DECOMPRESSION_FLAG_ALL
#define WINHTTP_DECOMPRESSION_FLAG_ALL 0x00000003
#endif

struct LyricsHttpClient {
    std::mutex mutex;
    HINTERNET session = nullptr;
    std::unordered_map<std::wstring, HINTERNET> connects;

    ~LyricsHttpClient() {
        for (auto& kv : connects) {
            if (kv.second) WinHttpCloseHandle(kv.second);
        }
        if (session) WinHttpCloseHandle(session);
    }

    HINTERNET ensureSession() {
        if (session) return session;
        session = WinHttpOpen(
            L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
            L"(KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36 JewelFlow/2.0",
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS, 0);
        if (session) {
            WinHttpSetTimeouts(session, 2500, 2500, 4500, 4500);
            DWORD decompress = WINHTTP_DECOMPRESSION_FLAG_ALL;
            WinHttpSetOption(session, WINHTTP_OPTION_DECOMPRESSION, &decompress, sizeof(decompress));
        }
        return session;
    }

    HINTERNET ensureConnect(const std::wstring& host) {
        auto it = connects.find(host);
        if (it != connects.end()) return it->second;
        HINTERNET s = ensureSession();
        if (!s) return nullptr;
        HINTERNET c = WinHttpConnect(s, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (c) connects[host] = c;
        return c;
    }

    std::string get(const std::wstring& host, const std::wstring& pathAndQuery, const std::wstring& userAgent = L"",
                    bool* outFailed = nullptr) {
        if (outFailed) *outFailed = false;
        std::lock_guard<std::mutex> lock(mutex);
        HINTERNET connect = ensureConnect(host);
        if (!connect) {
            if (outFailed) *outFailed = true;
            return "";
        }

        bool failed = false;
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (g_lyricsAbort.load(std::memory_order_relaxed)) return "";
            if (attempt > 0) {
                for (int wait = 0; wait < 25 && !g_lyricsAbort.load(std::memory_order_relaxed); ++wait) Sleep(10);
                if (g_lyricsAbort.load(std::memory_order_relaxed)) return "";
            }

            HINTERNET request = WinHttpOpenRequest(connect, L"GET", pathAndQuery.c_str(),
                                                   nullptr, WINHTTP_NO_REFERER,
                                                   WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                   WINHTTP_FLAG_SECURE);
            if (!request) {
                failed = true;
                continue;
            }

            DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
            WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

            std::wstring headers =
                L"Accept: application/json, text/plain, */*\r\n"
                L"Accept-Language: ru-RU,ru;q=0.9,en-US;q=0.8,en;q=0.7\r\n"
                L"Accept-Encoding: gzip, deflate\r\n";
            if (!userAgent.empty()) {
                headers += L"User-Agent: " + userAgent + L"\r\n";
            }

            BOOL ok = WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(-1L),
                                         WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
            if (ok) ok = WinHttpReceiveResponse(request, nullptr);

            DWORD statusCode = 0;
            if (ok) {
                DWORD statusSize = sizeof(statusCode);
                WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
            } else {
                failed = true;
            }

            if (statusCode >= 200 && statusCode < 300) {
                std::string result;
                DWORD dwSize = 0;
                do {
                    dwSize = 0;
                    if (!WinHttpQueryDataAvailable(request, &dwSize) || dwSize == 0) break;
                    const size_t oldSize = result.size();
                    result.resize(oldSize + dwSize);
                    DWORD downloaded = 0;
                    if (!WinHttpReadData(request, result.data() + oldSize, dwSize, &downloaded)) {
                        result.resize(oldSize);
                        failed = true;
                        break;
                    }
                    result.resize(oldSize + downloaded);
                    if (result.size() > 6 * 1024 * 1024) break;
                    if (g_lyricsAbort.load(std::memory_order_relaxed)) {
                        WinHttpCloseHandle(request);
                        return "";
                    }
                } while (dwSize > 0);

                WinHttpCloseHandle(request);
                if (outFailed) *outFailed = failed;
                return result;
            }

            WinHttpCloseHandle(request);
            if (statusCode == 503 || statusCode == 429 || statusCode >= 500) {
                failed = true;
                continue;
            }
            if (statusCode >= 400 && statusCode < 500) {
                if (outFailed) *outFailed = false;
                return "";
            }
            failed = true;
        }
        if (outFailed) *outFailed = failed;
        return "";
    }
};

static LyricsHttpClient g_lyricsHttp;

static std::string httpGetUtf8(const std::wstring& host, const std::wstring& pathAndQuery, const std::wstring& userAgent = L"") {
    if (lyricsNetworkBlockedForTests()) {
        t_lyricsHttpError = true;
        return "";
    }
    bool failed = false;
    std::string result = g_lyricsHttp.get(host, pathAndQuery, userAgent, &failed);
    if (failed) t_lyricsHttpError = true;
    return result;
}

// Быстрый парсер JSON-строки по ключу (корректно обрабатывает экранирование \n, \", \\ и \uXXXX в UTF-8)

static std::string extractJsonStringField(const std::string& json, const std::string& fieldName, size_t startSearchPos = 0, size_t* outNextPos = nullptr) {
    std::string pattern = "\"" + fieldName + "\"";
    size_t pos = startSearchPos;

    while ((pos = json.find(pattern, pos)) != std::string::npos) {
        size_t colon = json.find(':', pos + pattern.size());
        if (colon == std::string::npos) break;

        size_t valStart = colon + 1;
        while (valStart < json.size() && (json[valStart] == ' ' || json[valStart] == '\t' || json[valStart] == '\r' || json[valStart] == '\n')) {
            valStart++;
        }

        if (valStart < json.size() && json.compare(valStart, 4, "null") == 0) {
            pos = valStart + 4;
            continue;
        }

        if (valStart >= json.size() || json[valStart] != '"') {
            pos = valStart + 1;
            continue;
        }

        std::string decoded;
        size_t i = valStart + 1;
        while (i < json.size()) {
            char c = json[i++];
            if (c == '"') {
                if (outNextPos) *outNextPos = i;
                if (!decoded.empty()) return decoded;
                break;
            }
            if (c == '\\' && i < json.size()) {
                char esc = json[i++];
                switch (esc) {
                    case '"':  decoded.push_back('"'); break;
                    case '\\': decoded.push_back('\\'); break;
                    case '/':  decoded.push_back('/'); break;
                    case 'b':  decoded.push_back('\b'); break;
                    case 'f':  decoded.push_back('\f'); break;
                    case 'n':  decoded.push_back('\n'); break;
                    case 'r':  break;
                    case 't':  decoded.push_back('\t'); break;
                    case 'u': {
                        if (i + 4 <= json.size()) {
                            uint32_t cp = 0;
                            try {
                                cp = static_cast<uint32_t>(std::stoul(json.substr(i, 4), nullptr, 16));
                            } catch (...) { cp = 0; }
                            i += 4;
                            // Обработка суррогатной пары UTF-16 (\uD83C\uDFB5 и т.п.)
                            if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= json.size() && json[i] == '\\' && json[i + 1] == 'u') {
                                try {
                                    uint32_t low = static_cast<uint32_t>(std::stoul(json.substr(i + 2, 4), nullptr, 16));
                                    if (low >= 0xDC00 && low <= 0xDFFF) {
                                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                                        i += 6;
                                    }
                                } catch (...) {}
                            }
                            if (cp != 0) appendUtf8Codepoint(decoded, cp);
                        }
                        break;
                    }
                    default: decoded.push_back(esc); break;
                }
            } else {
                decoded.push_back(c);
            }
        }
        pos = i;
    }
    return "";
}

static bool extractJsonBoolField(const std::string& json, const std::string& fieldName, size_t startPos = 0) {
    std::string pattern = "\"" + fieldName + "\"";
    size_t pos = json.find(pattern, startPos);
    if (pos == std::string::npos) return false;
    size_t colon = json.find(':', pos + pattern.size());
    if (colon == std::string::npos) return false;
    size_t valStart = colon + 1;
    while (valStart < json.size() && std::isspace(static_cast<unsigned char>(json[valStart]))) ++valStart;
    return json.compare(valStart, 4, "true") == 0;
}

static std::string extractJsonArrayField(const std::string& json, const std::string& fieldName) {
    std::string pattern = "\"" + fieldName + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return "";
    size_t colon = json.find(':', pos + pattern.size());
    if (colon == std::string::npos) return "";
    size_t start = json.find('[', colon + 1);
    if (start == std::string::npos) return "";
    int depth = 0;
    bool inString = false;
    for (size_t i = start; i < json.size(); ++i) {
        char c = json[i];
        bool escaped = false;
        if (c == '"') {
            size_t b = i;
            size_t count = 0;
            while (b > 0 && json[b - 1] == '\\') {
                ++count;
                --b;
            }
            escaped = (count & 1) != 0;
        }
        if (c == '"' && !escaped) {
            inString = !inString;
        } else if (!inString) {
            if (c == '[') ++depth;
            else if (c == ']') {
                --depth;
                if (depth == 0) return json.substr(start, i - start + 1);
            }
        }
    }
    return "";
}

static float extractJsonNumberField(const std::string& json, const std::string& fieldName, size_t startPos = 0) {
    std::string pattern = "\"" + fieldName + "\"";
    size_t pos = json.find(pattern, startPos);
    if (pos == std::string::npos) return 0.0f;
    size_t colon = json.find(':', pos + pattern.size());
    if (colon == std::string::npos) return 0.0f;
    size_t numStart = colon + 1;
    while (numStart < json.size() && (json[numStart] == ' ' || json[numStart] == '\t' || json[numStart] == '\r' || json[numStart] == '\n')) {
        numStart++;
    }
    if (numStart >= json.size()) return 0.0f;
    try {
        return std::stof(json.substr(numStart));
    } catch (...) {
        return 0.0f;
    }
}


static std::vector<std::string> extractJsonObjectsFromArray(const std::string& json, size_t maxObjects = 25) {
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
                    if (objects.size() >= maxObjects) break;
                }
            } else if (c == ']' && depth == 0) {
                break;
            }
        }
    }
    return objects;
}

// Полный порт очистки запроса из Workers.cpp
std::string LyricsFetcher::cleanQuery(const std::string& text) {
    std::string q = text;
    try {
        static const std::regex reUrls(R"(https?://\S+|www\.\S+)", std::regex::icase);
        static const std::regex reBrackets(R"(\[[^\]]*\])");
        static const std::regex reFeatParen(R"(\((feat|ft|prod|with)\.?[^\)]*\))", std::regex::icase);
        static const std::regex reFeatWord(R"(\b(feat|ft|prod)\b.*)", std::regex::icase);

        q = std::regex_replace(q, reUrls, "");
        q = std::regex_replace(q, reBrackets, "");
        q = std::regex_replace(q, reFeatParen, "");
        q = std::regex_replace(q, reFeatWord, "");
    } catch (...) {}
    return trimCopy(q);
}

// Извлечение основного исполнителя (при наличии нескольких через запятую, слэш, feat и т.д.)
static std::string extractPrimaryArtist(const std::string& artist) {
    std::string a = trimCopy(artist);
    size_t comma = a.find(',');
    if (comma != std::string::npos) a = a.substr(0, comma);
    size_t slash = a.find('/');
    if (slash != std::string::npos) a = a.substr(0, slash);
    size_t feat = a.find(" feat");
    if (feat != std::string::npos) a = a.substr(0, feat);
    size_t ft = a.find(" ft.");
    if (ft != std::string::npos) a = a.substr(0, ft);
    size_t amp = a.find(" & ");
    if (amp != std::string::npos) a = a.substr(0, amp);
    return trimCopy(a);
}

// Проверяет, что в позиции pos находится открывающий/закрывающий тег с именем name.
static bool htmlTagMatches(const std::string& html, size_t pos, const std::string& name, bool closing) {
    if (pos >= html.size() || html[pos] != '<') return false;
    size_t p = pos + 1;
    if (closing) {
        if (p >= html.size() || html[p] != '/') return false;
        ++p;
    }
    if (p + name.size() > html.size()) return false;
    for (size_t i = 0; i < name.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(html[p + i])) != name[i]) return false;
    }
    const char after = (p + name.size() < html.size()) ? html[p + name.size()] : '\0';
    return after == ' ' || after == '>' || after == '/' || after == '\t' || after == '\n' || after == '\r';
}

// Убирает служебные блоки Genius (кнопка авторов, переводы, реклама), помеченные
// data-exclude-from-selection="true". Иначе их текст попадает в начало текста песни.
static void stripExcludedHtmlBlocks(std::string& html) {
    const std::string marker = "data-exclude-from-selection=\"true\"";
    size_t pos = 0;
    while ((pos = html.find(marker, pos)) != std::string::npos) {
        const size_t tagStart = html.rfind('<', pos);
        if (tagStart == std::string::npos) {
            pos += marker.size();
            continue;
        }
        size_t nameEnd = tagStart + 1;
        while (nameEnd < html.size() &&
               (std::isalnum(static_cast<unsigned char>(html[nameEnd])) || html[nameEnd] == '-')) {
            ++nameEnd;
        }
        std::string name = html.substr(tagStart + 1, nameEnd - tagStart - 1);
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name.empty()) {
            pos += marker.size();
            continue;
        }

        const size_t openEnd = html.find('>', pos);
        if (openEnd == std::string::npos) break;
        if (openEnd > tagStart && html[openEnd - 1] == '/') {
            html.erase(tagStart, openEnd - tagStart + 1);
            pos = tagStart;
            continue;
        }

        int depth = 1;
        size_t cur = openEnd + 1;
        size_t closeEnd = std::string::npos;
        while (cur < html.size()) {
            const size_t nextLt = html.find('<', cur);
            if (nextLt == std::string::npos) break;
            if (htmlTagMatches(html, nextLt, name, true)) {
                const size_t gt = html.find('>', nextLt);
                if (gt == std::string::npos) break;
                if (--depth == 0) {
                    closeEnd = gt + 1;
                    break;
                }
                cur = gt + 1;
            } else if (htmlTagMatches(html, nextLt, name, false)) {
                const size_t gt = html.find('>', nextLt);
                if (gt == std::string::npos) break;
                ++depth;
                cur = gt + 1;
            } else {
                cur = nextLt + 1;
            }
        }
        if (closeEnd == std::string::npos) break;
        html.erase(tagStart, closeEnd - tagStart);
        pos = tagStart;
    }
}

// Парсер HTML страницы песни на Genius (точное извлечение всех блоков data-lyrics-container="true")
static std::string extractGeniusLyricsFromHtml(const std::string& html) {
    std::string combined;
    size_t searchPos = 0;

    while (true) {
        size_t attrPos = html.find("data-lyrics-container=\"true\"", searchPos);
        if (attrPos == std::string::npos) break;

        size_t openTagEnd = html.find('>', attrPos);
        if (openTagEnd == std::string::npos) break;

        // Находим закрывающий </div> с учётом вложенных <div>...</div> внутри контейнера Genius
        int depth = 1;
        size_t cur = openTagEnd + 1;
        while (cur < html.size() && depth > 0) {
            size_t nextLt = html.find('<', cur);
            if (nextLt == std::string::npos) break;

            if (html.compare(nextLt, 4, "<div") == 0 &&
                (nextLt + 4 < html.size() && (html[nextLt + 4] == ' ' || html[nextLt + 4] == '>'))) {
                depth++;
                cur = nextLt + 4;
            } else if (html.compare(nextLt, 6, "</div>") == 0) {
                depth--;
                if (depth == 0) {
                    std::string chunk = html.substr(openTagEnd + 1, nextLt - (openTagEnd + 1));
                    if (!combined.empty()) combined += "\n";
                    combined += chunk;
                    searchPos = nextLt + 6;
                    break;
                }
                cur = nextLt + 6;
            } else {
                cur = nextLt + 1;
            }
        }
        if (depth > 0) break;
    }

    if (combined.empty()) return "";

    stripExcludedHtmlBlocks(combined);

    // Заменяем <br> и <br/> на переносы строк и удаляем все остальные HTML-теги
    std::string noTags;
    noTags.reserve(combined.size());
    for (size_t i = 0; i < combined.size();) {
        if (combined[i] == '<') {
            size_t closeGt = combined.find('>', i);
            if (closeGt == std::string::npos) break;
            std::string tag = combined.substr(i + 1, closeGt - i - 1);
            std::transform(tag.begin(), tag.end(), tag.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (tag.rfind("br", 0) == 0) {
                noTags.push_back('\n');
            }
            i = closeGt + 1;
        } else {
            noTags.push_back(combined[i++]);
        }
    }

    replaceAllInPlace(noTags, "&amp;", "&");
    replaceAllInPlace(noTags, "&quot;", "\"");
    replaceAllInPlace(noTags, "&#x27;", "'");
    replaceAllInPlace(noTags, "&#39;", "'");
    replaceAllInPlace(noTags, "&apos;", "'");
    replaceAllInPlace(noTags, "&lt;", "<");
    replaceAllInPlace(noTags, "&gt;", ">");
    replaceAllInPlace(noTags, "&nbsp;", " ");
    replaceAllInPlace(noTags, "\r", "");

    return trimCopy(noTags);
}

static bool isLyricsMetadataLine(std::string_view line) {
    if (line.size() < 4 || line.front() != '[' || line.back() != ']') return false;
    const auto separator = line.find(':');
    if (separator == std::string_view::npos || separator > 7) return false;
    std::string key(line.substr(1, separator - 1));
    std::transform(key.begin(), key.end(), key.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return key == "ar" || key == "ti" || key == "al" || key == "au" || key == "by" ||
           key == "length" || key == "offset" || key == "re" || key == "ve" ||
           key == "source" || key == "manual" || key == "type";
}

// Парсит LRC-строки вида [mm:ss.xx] для режима караоке или разбивает обычный текст по строкам
static bool parseStrictUnsigned(const std::string& text, unsigned long long& out) {
    if (text.empty()) return false;
    unsigned long long value = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') return false;
        const unsigned digit = static_cast<unsigned>(ch - '0');
        if (value > (1000000000ULL - digit) / 10ULL) return false;
        value = value * 10ULL + digit;
    }
    out = value;
    return true;
}

static bool parseStrictSigned(const std::string& text, long long& out) {
    if (text.empty()) return false;
    size_t pos = 0;
    bool negative = false;
    if (text[pos] == '+' || text[pos] == '-') {
        negative = text[pos] == '-';
        ++pos;
    }
    if (pos >= text.size()) return false;
    unsigned long long value = 0;
    if (!parseStrictUnsigned(text.substr(pos), value) || value > 1000000000ULL) return false;
    out = negative ? -static_cast<long long>(value) : static_cast<long long>(value);
    return true;
}

static bool parseLrcTimestamp(const std::string& tag, float& outSeconds) {
    const size_t colon = tag.find(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= tag.size()) return false;
    unsigned long long minutes = 0;
    if (!parseStrictUnsigned(tag.substr(0, colon), minutes)) return false;
    const std::string secPart = tag.substr(colon + 1);
    size_t digitEnd = 0;
    while (digitEnd < secPart.size() && secPart[digitEnd] >= '0' && secPart[digitEnd] <= '9') ++digitEnd;
    if (digitEnd == 0) return false;
    unsigned long long wholeSeconds = 0;
    if (!parseStrictUnsigned(secPart.substr(0, digitEnd), wholeSeconds)) return false;
    double fraction = 0.0;
    if (digitEnd < secPart.size()) {
        const char sep = secPart[digitEnd];
        if (sep != '.' && sep != ',' && sep != ':') return false;
        if (digitEnd + 1 >= secPart.size()) return false;
        double scale = 0.1;
        for (size_t i = digitEnd + 1; i < secPart.size(); ++i) {
            const char ch = secPart[i];
            if (ch < '0' || ch > '9') return false;
            fraction += static_cast<double>(ch - '0') * scale;
            scale *= 0.1;
        }
    }
    const double total = static_cast<double>(minutes) * 60.0 +
                         static_cast<double>(wholeSeconds) + fraction;
    if (!std::isfinite(total) || total < 0.0 || total > 1.0e9) return false;
    outSeconds = static_cast<float>(total);
    return true;
}

LyricsResult LyricsFetcher::parseRawLyrics(const std::string& rawText, const std::string& sourceName) {
    LyricsResult res;
    res.sourceBadge = sourceName;
    std::string cleaned = LrcUtils::stripUtf8Bom(rawText);
    cleaned = trimCopy(cleaned);
    std::istringstream iss(cleaned);
    std::string line;
    std::vector<LyricLine> syncedLines;
    std::vector<std::string> plainLines;
    std::vector<std::string> untimedLines;
    long long offsetMs = 0;

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t pos = 0;
        std::vector<float> timestamps;
        bool metadataLine = false;
        while (pos < line.size() && line[pos] == '[') {
            const size_t close = line.find(']', pos + 1);
            if (close == std::string::npos) break;
            const std::string fullTag = line.substr(pos, close - pos + 1);
            const std::string tag = trimCopy(line.substr(pos + 1, close - pos - 1));
            std::string lower = tag;
            for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (lower.rfind("offset:", 0) == 0) {
                long long parsedOffset = 0;
                if (parseStrictSigned(trimCopy(tag.substr(7)), parsedOffset)) {
                    offsetMs = parsedOffset;
                }
                metadataLine = true;
                pos = close + 1;
                continue;
            }
            float timestamp = 0.0f;
            if (parseLrcTimestamp(tag, timestamp)) {
                timestamps.push_back(timestamp);
                pos = close + 1;
                continue;
            }
            if (isLyricsMetadataLine(fullTag)) {
                metadataLine = true;
                pos = close + 1;
                continue;
            }
            break;
        }

        std::string text = trimCopy(line.substr(pos));
        if (!timestamps.empty()) {
            if (text.empty()) text = "♪   ♪   ♪";
            for (float ts : timestamps) syncedLines.push_back({ts, text});
        } else if (!metadataLine && !isLyricsMetadataLine(line)) {
            plainLines.push_back(line);
            if (!trimCopy(line).empty()) untimedLines.push_back(line);
        }
    }

    if (!syncedLines.empty()) {
        const float offsetSeconds = static_cast<float>(offsetMs) / 1000.0f;
        for (auto& l : syncedLines) {
            l.timeSec = (std::max)(0.0f, l.timeSec + offsetSeconds);
        }
        std::stable_sort(syncedLines.begin(), syncedLines.end(),
                         [](const LyricLine& a, const LyricLine& b) { return a.timeSec < b.timeSec; });
        res.status = LyricsStatus::FoundSynced;
        res.lines = syncedLines;
        for (size_t i = 0; i < syncedLines.size(); ++i) {
            if (i) res.plainText += "\n";
            res.plainText += syncedLines[i].text;
        }
        res.untimedLines = untimedLines;
    } else {
        res.status = LyricsStatus::FoundPlain;
        for (size_t i = 0; i < plainLines.size(); ++i) {
            res.lines.push_back({-1.0f, plainLines[i]});
            if (i) res.plainText += "\n";
            res.plainText += plainLines[i];
        }
    }
    return res;
}

// Простое извлечение текста из HTML (фолбэк, если страница не Genius).
static std::string htmlToPlainLyrics(const std::string& html) {
    std::string out;
    out.reserve(html.size() / 2);
    for (size_t i = 0; i < html.size();) {
        if (html.compare(i, 7, "<script") == 0 || html.compare(i, 6, "<style") == 0) {
            const bool script = (html.compare(i, 7, "<script") == 0);
            const std::string close = script ? "</script>" : "</style>";
            size_t end = html.find(close, i);
            if (end == std::string::npos) break;
            i = end + close.size();
            continue;
        }
        if (html[i] == '<') {
            size_t gt = html.find('>', i);
            if (gt == std::string::npos) break;
            std::string tag = html.substr(i + 1, gt - i - 1);
            std::transform(tag.begin(), tag.end(), tag.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (tag.rfind("br", 0) == 0 || tag.rfind("p", 0) == 0 || tag.rfind("/p", 0) == 0 ||
                tag.rfind("div", 0) == 0 || tag.rfind("/div", 0) == 0) {
                out.push_back('\n');
            }
            i = gt + 1;
            continue;
        }
        out.push_back(html[i++]);
    }
    replaceAllInPlace(out, "&amp;", "&");
    replaceAllInPlace(out, "&quot;", "\"");
    replaceAllInPlace(out, "&#x27;", "'");
    replaceAllInPlace(out, "&#39;", "'");
    replaceAllInPlace(out, "&apos;", "'");
    replaceAllInPlace(out, "&lt;", "<");
    replaceAllInPlace(out, "&gt;", ">");
    replaceAllInPlace(out, "&nbsp;", " ");
    replaceAllInPlace(out, "\r", "");

    // Убираем пустые строки и лишние пробелы по краям.
    std::istringstream ss(out);
    std::string line;
    std::string normalized;
    while (std::getline(ss, line)) {
        std::string t = trimCopy(line);
        if (!t.empty()) {
            normalized += t;
            normalized.push_back('\n');
        }
    }
    return trimCopy(normalized);
}

static std::string decodeHtmlEntities(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size();) {
        if (input[i] != '&') {
            out.push_back(input[i++]);
            continue;
        }
        const size_t semi = input.find(';', i + 1);
        if (semi == std::string::npos || semi - i > 12) {
            out.push_back(input[i++]);
            continue;
        }
        const std::string ent = input.substr(i + 1, semi - i - 1);
        bool handled = true;
        if (ent == "amp") out.push_back('&');
        else if (ent == "quot") out.push_back('"');
        else if (ent == "apos" || ent == "#39" || ent == "#x27") out.push_back('\'');
        else if (ent == "lt") out.push_back('<');
        else if (ent == "gt") out.push_back('>');
        else if (ent == "nbsp") out.push_back(' ');
        else if (ent == "mdash") out += "\xE2\x80\x94";
        else if (ent == "ndash") out += "\xE2\x80\x93";
        else if (ent == "hellip") out += "\xE2\x80\xA6";
        else if (ent == "rsquo") out += "\xE2\x80\x99";
        else if (ent == "lsquo") out += "\xE2\x80\x98";
        else if (ent == "ldquo") out += "\xE2\x80\x9C";
        else if (ent == "rdquo") out += "\xE2\x80\x9D";
        else if (!ent.empty() && ent[0] == '#') {
            try {
                uint32_t cp = 0;
                if (ent.size() > 2 && (ent[1] == 'x' || ent[1] == 'X')) {
                    cp = static_cast<uint32_t>(std::stoul(ent.substr(2), nullptr, 16));
                } else if (ent.size() > 1) {
                    cp = static_cast<uint32_t>(std::stoul(ent.substr(1), nullptr, 10));
                }
                if (cp != 0) appendUtf8Codepoint(out, cp);
                else handled = false;
            } catch (...) { handled = false; }
        } else {
            handled = false;
        }
        if (!handled) out.append(input, i, semi - i + 1);
        i = semi + 1;
    }
    return out;
}

std::string LyricsFetcher::buildGeniusReferentsPath(const std::string& songId, int page) {
    return "/api/referents?song_id=" + urlEncodeUtf8(songId) +
           "&per_page=50&text_format=html&page=" + std::to_string(page);
}

std::string LyricsFetcher::extractGeniusSongId(const std::string& html) {
    const std::string key = "song_id";
    size_t pos = 0;
    while ((pos = html.find(key, pos)) != std::string::npos) {
        size_t colon = html.find(':', pos + key.size());
        if (colon != std::string::npos && colon - (pos + key.size()) <= 8) {
            size_t v = colon + 1;
            while (v < html.size() && (std::isspace(static_cast<unsigned char>(html[v])) || html[v] == '\\')) ++v;
            if (v < html.size() && html[v] == '"') ++v;
            const size_t digitsStart = v;
            while (v < html.size() && std::isdigit(static_cast<unsigned char>(html[v]))) ++v;
            if (v > digitsStart) return html.substr(digitsStart, v - digitsStart);
        }
        pos += key.size();
    }
    return "";
}

std::string LyricsFetcher::annotationHtmlToText(const std::string& html) {
    std::string out;
    out.reserve(html.size() / 2);
    for (size_t i = 0; i < html.size();) {
        if (html.compare(i, 7, "<script") == 0 || html.compare(i, 6, "<style") == 0) {
            const bool script = (html.compare(i, 7, "<script") == 0);
            const std::string close = script ? "</script>" : "</style>";
            size_t end = html.find(close, i);
            if (end == std::string::npos) break;
            i = end + close.size();
            continue;
        }
        if (html[i] == '<') {
            size_t gt = html.find('>', i);
            if (gt == std::string::npos) break;
            std::string tag = html.substr(i + 1, gt - i - 1);
            std::transform(tag.begin(), tag.end(), tag.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            const bool block = tag.rfind("br", 0) == 0 || tag.rfind("p", 0) == 0 ||
                               tag.rfind("/p", 0) == 0 || tag.rfind("div", 0) == 0 ||
                               tag.rfind("/div", 0) == 0 || tag.rfind("li", 0) == 0 ||
                               tag.rfind("/li", 0) == 0;
            if (block) out.push_back('\n');
            i = gt + 1;
            continue;
        }
        out.push_back(html[i++]);
    }
    out = decodeHtmlEntities(out);
    replaceAllInPlace(out, "\r", "");

    std::istringstream ss(out);
    std::string line;
    std::string normalized;
    while (std::getline(ss, line)) {
        std::string t = trimCopy(line);
        if (!t.empty()) {
            if (!normalized.empty()) normalized.push_back('\n');
            normalized += t;
        }
    }
    return normalized;
}

std::vector<LyricAnnotation> LyricsFetcher::parseGeniusReferentsJson(const std::string& json,
                                                                     int* outReferentCount) {
    std::vector<LyricAnnotation> result;
    if (outReferentCount) *outReferentCount = 0;
    const std::string referentsArr = extractJsonArrayField(json, "referents");
    if (referentsArr.empty()) return result;
    const auto referents = extractJsonObjectsFromArray(referentsArr, 100);
    if (outReferentCount) *outReferentCount = static_cast<int>(referents.size());

    for (const auto& ref : referents) {
        const std::string fragment = trimCopy(extractJsonStringField(ref, "fragment"));
        if (fragment.empty()) continue;
        const std::string annsArr = extractJsonArrayField(ref, "annotations");
        if (annsArr.empty()) continue;
        const auto anns = extractJsonObjectsFromArray(annsArr, 25);

        bool hasBest = false;
        bool bestVerified = false;
        float bestVotes = -1.0f;
        std::string bestText;
        for (const auto& ann : anns) {
            const size_t bodyPos = ann.find("\"body\"");
            std::string html = (bodyPos != std::string::npos)
                ? extractJsonStringField(ann, "html", bodyPos)
                : extractJsonStringField(ann, "html");
            std::string text = annotationHtmlToText(html);
            if (text.empty()) continue;
            const bool verified = extractJsonBoolField(ann, "verified");
            const float votes = extractJsonNumberField(ann, "votes_total");
            const bool better = !hasBest ||
                (verified && !bestVerified) ||
                (verified == bestVerified && votes > bestVotes);
            if (better) {
                hasBest = true;
                bestVerified = verified;
                bestVotes = votes;
                bestText = std::move(text);
            }
        }
        if (hasBest) {
            LyricAnnotation a;
            a.fragment = fragment;
            a.text = std::move(bestText);
            a.verified = bestVerified;
            result.push_back(std::move(a));
        }
    }
    return result;
}

static std::string normalizeAnnotationLine(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool pendingSpace = false;
    for (unsigned char c : s) {
        if (std::isspace(c)) {
            pendingSpace = !out.empty();
        } else {
            if (pendingSpace) {
                out.push_back(' ');
                pendingSpace = false;
            }
            out.push_back(static_cast<char>(std::tolower(c)));
        }
    }
    return out;
}

void LyricsFetcher::bindGeniusAnnotations(LyricsResult& result) {
    std::vector<std::string> normLines;
    normLines.reserve(result.lines.size());
    for (const auto& line : result.lines) normLines.push_back(normalizeAnnotationLine(line.text));

    for (auto& ann : result.annotations) {
        ann.lineStart = -1;
        ann.lineEnd = -1;
        std::vector<std::string> fragLines;
        std::istringstream ss(ann.fragment);
        std::string part;
        while (std::getline(ss, part)) {
            std::string n = normalizeAnnotationLine(part);
            if (!n.empty()) fragLines.push_back(std::move(n));
        }
        if (fragLines.empty()) continue;
        if (fragLines.size() == 1) {
            const std::string& f = fragLines[0];
            int found = -1;
            for (size_t i = 0; i < normLines.size(); ++i) {
                if (normLines[i] == f) { found = static_cast<int>(i); break; }
            }
            if (found < 0) {
                for (size_t i = 0; i < normLines.size(); ++i) {
                    if (!normLines[i].empty() && normLines[i].find(f) != std::string::npos) {
                        found = static_cast<int>(i);
                        break;
                    }
                }
            }
            if (found >= 0) {
                ann.lineStart = found;
                ann.lineEnd = found;
            }
        } else {
            const size_t m = fragLines.size();
            for (size_t i = 0; i + m <= normLines.size(); ++i) {
                bool match = true;
                for (size_t j = 0; j < m; ++j) {
                    if (normLines[i + j] != fragLines[j]) { match = false; break; }
                }
                if (match) {
                    ann.lineStart = static_cast<int>(i);
                    ann.lineEnd = static_cast<int>(i + m - 1);
                    break;
                }
            }
        }
    }
}

static std::string fetchGeniusWithSystemCurl(std::string path, const std::wstring& browserUA);

static std::vector<LyricAnnotation> fetchGeniusAnnotations(const std::string& songId) {
    std::vector<LyricAnnotation> result;
    if (songId.empty()) return result;
    try {
        const std::wstring browserUA =
            L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
            L"(KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36";
        for (int page = 1; page <= 3; ++page) {
            if (g_lyricsAbort.load(std::memory_order_relaxed)) break;
            const std::string path = LyricsFetcher::buildGeniusReferentsPath(songId, page);
            std::string json = httpGetUtf8(L"genius.com", MetadataParser::utf8ToWide(path), browserUA);
            if (json.empty()) json = fetchGeniusWithSystemCurl(path, browserUA);
            if (json.empty()) break;
            int referentCount = 0;
            auto batch = LyricsFetcher::parseGeniusReferentsJson(json, &referentCount);
            result.insert(result.end(), std::make_move_iterator(batch.begin()), std::make_move_iterator(batch.end()));
            if (g_lyricsAbort.load(std::memory_order_relaxed) || referentCount < 50 || page == 3) break;
            for (int wait = 0; wait < 8 && !g_lyricsAbort.load(std::memory_order_relaxed); ++wait) Sleep(10);
        }
    } catch (...) {
        return result;
    }
    return result;
}

static bool isGeniusReferentsPath(const std::string& path) {
    const std::string prefix = "/api/referents?song_id=";
    if (!path.starts_with(prefix)) return false;
    const size_t amp = path.find('&', prefix.size());
    if (amp == std::string::npos) return false;
    const std::string id = path.substr(prefix.size(), amp - prefix.size());
    if (id.empty() || id.size() > 32 ||
        id.find_first_not_of("0123456789") != std::string::npos) return false;
    const std::string tail = path.substr(amp);
    return tail == "&per_page=50&text_format=html&page=1" ||
           tail == "&per_page=50&text_format=html&page=2" ||
           tail == "&per_page=50&text_format=html&page=3";
}

static std::string fetchGeniusWithSystemCurl(std::string path, const std::wstring& browserUA) {
    if (lyricsNetworkBlockedForTests()) {
        t_lyricsHttpError = true;
        return {};
    }
    // Limit this fallback to Genius search, song pages and referents. No shell is involved.
    const bool isSearch = path.starts_with("/api/search/song?q=") && path.ends_with("&page=1");
    const bool isReferents = isGeniusReferentsPath(path);
    if (!isSearch && !isReferents) {
        const auto query = path.find('?');
        if (query != std::string::npos) path.resize(query);
    }
    if (path.size() > 1024 || path.empty() || path.front() != '/' ||
        path.find_first_not_of("/abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_%?=&.") != std::string::npos ||
        (!isSearch && !isReferents && !path.ends_with("-lyrics")) || g_lyricsAbort.load(std::memory_order_relaxed)) {
        return {};
    }

    wchar_t systemDir[MAX_PATH]{};
    const UINT systemLength = GetSystemDirectoryW(systemDir, MAX_PATH);
    if (systemLength == 0 || systemLength >= MAX_PATH) return {};
    const std::wstring curl = std::wstring(systemDir) + L"\\curl.exe";

    wchar_t tempDir[MAX_PATH]{};
    wchar_t output[MAX_PATH]{};
    const DWORD tempLength = GetTempPathW(MAX_PATH, tempDir);
    if (tempLength == 0 || tempLength >= MAX_PATH ||
        !GetTempFileNameW(tempDir, L"jfl", 0, output)) return {};

    std::wstring command = L"\"" + curl + L"\" -q --fail --silent --globoff --max-time 8 "
                           L"--max-filesize 6291456 --proto =https --user-agent \"" + browserUA +
                           L"\" --output \"" + output + L"\" -- \"https://genius.com" +
                           MetadataParser::utf8ToWide(path) + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    std::string body;
    if (CreateProcessW(curl.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                       nullptr, nullptr, &startup, &process)) {
        CloseHandle(process.hThread);
        DWORD exitCode = 1;
        if (WaitForSingleObject(process.hProcess, 9000) == WAIT_OBJECT_0) {
            GetExitCodeProcess(process.hProcess, &exitCode);
        } else {
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 250);
        }
        CloseHandle(process.hProcess);
        if (exitCode == 0) {
            std::ifstream page(fs::path(output), std::ios::binary | std::ios::ate);
            const auto length = page.tellg();
            if (length > 0 && length <= 6 * 1024 * 1024) {
                body.resize(static_cast<size_t>(length));
                page.seekg(0);
                if (!page.read(body.data(), static_cast<std::streamsize>(body.size()))) body.clear();
            }
        }
    }
    DeleteFileW(output);
    return body;
}

std::string LyricsFetcher::fetchGeniusSearchJson(const std::string& query) {
    const std::string path = "/api/search/song?q=" + urlEncodeUtf8(query) + "&page=1";
    const std::wstring ua = L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                            L"(KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36";
    auto body = httpGetUtf8(L"genius.com", MetadataParser::utf8ToWide(path), ua);
    if (body.empty()) body = fetchGeniusWithSystemCurl(path, ua);
    if (body.empty()) t_lyricsHttpError = true;
    return body;
}

bool LyricsFetcher::fetchLyricsFromUrl(const std::string& url, LyricsResult& outResult, std::string& outError) {
    outError.clear();
    std::string u = trimCopy(url);
    if (u.empty()) {
        outError = "Ссылка пустая";
        return false;
    }
    if (u.rfind("http://", 0) != 0 && u.rfind("https://", 0) != 0) {
        u = "https://" + u;
    }

    const size_t scheme = u.find("://");
    if (scheme == std::string::npos) {
        outError = "Некорректная ссылка";
        return false;
    }
    std::string rest = u.substr(scheme + 3);
    const size_t slash = rest.find('/');
    std::string host = (slash == std::string::npos) ? rest : rest.substr(0, slash);
    std::string path = (slash == std::string::npos) ? "/" : rest.substr(slash);
    const size_t portPos = host.find(':');
    if (portPos != std::string::npos) host.resize(portPos);
    const size_t fragment = path.find('#');
    if (fragment != std::string::npos) path.resize(fragment);
    if (host.empty()) {
        outError = "В ссылке нет хоста";
        return false;
    }

    std::string hostLower = host;
    std::transform(hostLower.begin(), hostLower.end(), hostLower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    const std::wstring browserUA =
        L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
        L"(KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36";
    std::string body = httpGetUtf8(MetadataParser::utf8ToWide(host),
                                   MetadataParser::utf8ToWide(path),
                                   browserUA);
    const bool isGenius = hostLower == "genius.com" ||
        (hostLower.size() > 11 && hostLower.compare(hostLower.size() - 11, 11, ".genius.com") == 0);
    if (body.empty() && isGenius) body = fetchGeniusWithSystemCurl(path, browserUA);
    if (body.empty()) {
        outError = isGenius ? "Genius не отдал страницу. Откройте ссылку в браузере или вставьте текст вручную."
                            : "Не удалось загрузить страницу";
        return false;
    }

    auto accept = [&](const std::string& text, const std::string& source) -> bool {
        std::string t = trimCopy(text);
        if (t.size() < 8) return false;
        LyricsResult r = parseRawLyrics(t, source);
        if (r.status != LyricsStatus::FoundSynced && r.status != LyricsStatus::FoundPlain) return false;
        r.manual = true;
        r.durationSearched = true;
        outResult = std::move(r);
        return true;
    };

    const bool isLrclib = hostLower.find("lrclib.net") != std::string::npos;
    const bool looksJson = !body.empty() && (body[0] == '{' || body[0] == '[');

    if (isLrclib || looksJson) {
        std::string synced = extractJsonStringField(body, "syncedLyrics");
        if (!synced.empty() && accept(synced, "LRCLIB URL")) return true;
        std::string plain = extractJsonStringField(body, "plainLyrics");
        if (!plain.empty() && accept(plain, "LRCLIB URL")) return true;

        auto objects = extractJsonObjectsFromArray(body);
        for (const auto& obj : objects) {
            std::string s = extractJsonStringField(obj, "syncedLyrics");
            if (!s.empty() && accept(s, "LRCLIB URL")) return true;
            std::string p = extractJsonStringField(obj, "plainLyrics");
            if (!p.empty() && accept(p, "LRCLIB URL")) return true;
        }
        if (isLrclib) {
            outError = "В ответе LRCLIB нет текста";
            return false;
        }
    }

    const bool looksHtml = body.find("<html") != std::string::npos ||
                           body.find("<!DOCTYPE") != std::string::npos ||
                           body.find("<div") != std::string::npos;
    if (isGenius || looksHtml) {
        std::string genius = extractGeniusLyricsFromHtml(body);
        if (!genius.empty() && accept(genius, "GENIUS URL")) {
            if (isGenius) {
                const std::string songId = extractGeniusSongId(body);
                if (!songId.empty()) {
                    outResult.geniusSongId = songId;
                    auto anns = fetchGeniusAnnotations(songId);
                    if (!anns.empty()) {
                        outResult.annotations = std::move(anns);
                        bindGeniusAnnotations(outResult);
                    }
                }
            }
            return true;
        }
        std::string plain = htmlToPlainLyrics(body);
        if (!plain.empty() && accept(plain, "URL")) return true;
    }

    if (accept(body, "URL")) return true;

    outError = "Не удалось распознать текст на странице";
    return false;
}

void LyricsFetcher::setManualLyrics(const std::wstring& widePath, const LyricsResult& result) {
    if (widePath.empty()) return;
    if (result.status != LyricsStatus::FoundSynced && result.status != LyricsStatus::FoundPlain) return;

    LyricsResult copy = result;
    copy.manual = true;
    copy.durationSearched = true;

    {
        std::lock_guard diskLock(m_diskMutex);
        saveToDiskCache(widePath, copy);
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (auto previous = m_cache.find(m_lastQueuedPath); previous != m_cache.end() &&
            previous->second.result->status == LyricsStatus::Loading) {
            m_cache.erase(previous);
        }
        storeCachedLyrics(widePath, std::make_shared<const LyricsResult>(copy));
        m_queue.clear();
        m_lastQueuedPath.clear();
        m_refresh = {};
        m_requestId.fetch_add(1);
    }
    m_cv.notify_all();
}

std::string LyricsFetcher::computePathHash(const std::wstring& path) {
    return StoragePaths::pathCacheHash(path);
}

fs::path LyricsFetcher::getLyricsCacheDir() {
    fs::path cacheDir = fs::path(StoragePaths::layout().cacheLyrics);
    std::error_code ec;
    fs::create_directories(cacheDir, ec);
    return cacheDir;
}

static std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

static void saveAnnotationsSidecar(const fs::path& lrcPath, const LyricsResult& result) {
    fs::path sidecar = lrcPath;
    sidecar.replace_extension(".annotations.json");
    std::error_code ec;
    if (result.geniusSongId.empty() || result.annotations.empty()) {
        fs::remove(sidecar, ec);
        return;
    }
    std::ofstream out(sidecar, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return;
    out << "{\"geniusSongId\":\"" << jsonEscape(result.geniusSongId) << "\",\"annotations\":[";
    for (size_t i = 0; i < result.annotations.size(); ++i) {
        const auto& a = result.annotations[i];
        if (i > 0) out << ",";
        out << "{\"fragment\":\"" << jsonEscape(a.fragment)
            << "\",\"text\":\"" << jsonEscape(a.text)
            << "\",\"verified\":" << (a.verified ? "true" : "false") << "}";
    }
    out << "]}";
}

static void loadAnnotationsSidecar(const fs::path& lrcPath, LyricsResult& result) {
    fs::path sidecar = lrcPath;
    sidecar.replace_extension(".annotations.json");
    std::error_code ec;
    if (!fs::exists(sidecar, ec)) return;
    std::ifstream in(sidecar, std::ios::binary);
    if (!in.is_open()) return;
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string json = ss.str();
    const std::string trimmed = trimCopy(json);
    if (trimmed.size() < 2 || trimmed.front() != '{' || trimmed.back() != '}') return;

    const std::string songId = extractJsonStringField(trimmed, "geniusSongId");
    const std::string annsArr = extractJsonArrayField(trimmed, "annotations");
    auto objects = extractJsonObjectsFromArray(annsArr, 1000);
    std::vector<LyricAnnotation> anns;
    for (const auto& obj : objects) {
        LyricAnnotation a;
        a.fragment = trimCopy(extractJsonStringField(obj, "fragment"));
        a.text = extractJsonStringField(obj, "text");
        a.verified = extractJsonBoolField(obj, "verified");
        if (!a.fragment.empty() && !a.text.empty()) anns.push_back(std::move(a));
    }
    if (songId.empty() && anns.empty()) return;
    result.geniusSongId = songId;
    result.annotations = std::move(anns);
    LyricsFetcher::bindGeniusAnnotations(result);
}

bool LyricsFetcher::saveToDiskCache(const std::wstring& widePath, const LyricsResult& result) {
    try {
        const fs::path cacheDir = getLyricsCacheDir();
        std::error_code ec;
        fs::create_directories(cacheDir, ec);
        fs::path cachePath = cacheDir / (computePathHash(widePath) + ".lrc");
        fs::path tempPath = cachePath;
        tempPath += L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
                    std::to_wstring(GetCurrentThreadId()) + L"." +
                    std::to_wstring(GetTickCount64()) + L".tmp";
        std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;
        out << "[by:JewelFlow]\n";
        out << "[source:" << result.sourceBadge << "]\n";
        if (result.manual) out << "[manual:1]\n";
        if (result.status == LyricsStatus::FoundSynced) {
            for (const auto& line : result.lines) {
                out << LrcUtils::formatTimestamp(line.timeSec) << line.text << "\n";
            }
            for (const auto& line : result.untimedLines) {
                out << line << "\n";
            }
        } else {
            out << "[type:plain]\n";
            out << result.plainText;
        }
        out.flush();
        const bool ok = out.good();
        out.close();
        if (!ok || !MoveFileExW(tempPath.c_str(), cachePath.c_str(),
                                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            fs::remove(tempPath, ec);
            return false;
        }
        saveAnnotationsSidecar(cachePath, result);
        return true;
    } catch (...) {
        return false;
    }
}

bool LyricsFetcher::loadFromDiskCache(const std::wstring& widePath, LyricsResult& outResult) {
    if (widePath.empty()) return false;
    try {
        fs::path cachePath = getLyricsCacheDir() / (computePathHash(widePath) + ".lrc");
        std::error_code ec;
        if (!fs::exists(cachePath, ec)) return false;

        std::ifstream in(cachePath, std::ios::binary);
        if (!in.is_open()) return false;

        std::ostringstream ss;
        ss << in.rdbuf();
        std::string content = ss.str();
        if (content.empty()) return false;

        std::string source = "CACHE";
        size_t sPos = content.find("[source:");
        if (sPos != std::string::npos) {
            size_t sEnd = content.find(']', sPos + 8);
            if (sEnd != std::string::npos) {
                source = content.substr(sPos + 8, sEnd - (sPos + 8));
            }
        }

        for (;;) {
            constexpr std::string_view karaokePrefix = "KARAOKE • ";
            constexpr std::string_view textPrefix = "TEXT • ";
            if (source.starts_with(karaokePrefix)) source.erase(0, karaokePrefix.size());
            else if (source.starts_with(textPrefix)) source.erase(0, textPrefix.size());
            else break;
        }
        outResult = parseRawLyrics(content, source);
        outResult.manual = (content.find("[manual:1]") != std::string::npos) ||
                           (source.find("MANUAL") != std::string::npos);
        if (outResult.status != LyricsStatus::FoundSynced && outResult.status != LyricsStatus::FoundPlain) {
            return false;
        }
        loadAnnotationsSidecar(cachePath, outResult);
        return true;
    } catch (...) {
        return false;
    }
}

LyricsFetcher::LyricsFetcher() {
    g_lyricsAbort.store(false, std::memory_order_relaxed);
    m_worker = std::thread(&LyricsFetcher::workerLoop, this);
}

LyricsFetcher::~LyricsFetcher() {
    shutdown();
}

void LyricsFetcher::setDownloadedLyricsProvider(std::function<std::string(const std::wstring&)> provider) {
    std::lock_guard lock(m_mutex);
    m_downloadedLyricsProvider = std::move(provider);
}

void LyricsFetcher::requestStop() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stopping) return;
        m_stopping = true;
        m_queue.clear();
        m_refresh = {};
    }
    g_lyricsAbort.store(true, std::memory_order_relaxed);
    m_requestId.fetch_add(1);
    m_cv.notify_all();
}

void LyricsFetcher::shutdown() {
    requestStop();
    if (m_worker.joinable()) {
        m_worker.join();
    }
}

void LyricsFetcher::workerLoop() {
    for (;;) {
        Request req;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this]() { return m_stopping || !m_queue.empty(); });
            if (m_stopping) return;
            req = std::move(m_queue.front());
            m_queue.pop_front();
        }
        if (m_requestId.load() != req.id) continue;
        workerFunc(req);
        std::lock_guard lock(m_mutex);
        if (m_requestId.load() == req.id) m_lastQueuedPath.clear();
    }
}

// Caller holds m_mutex. Manual edits also stay available if the disk write fails.
void LyricsFetcher::storeCachedLyrics(const std::wstring& path, std::shared_ptr<const LyricsResult> result) {
    constexpr size_t maxAutomaticEntries = 64;
    m_cache.insert_or_assign(path, CachedLyrics{std::move(result), ++m_cacheUse});
    if (m_cache.size() <= maxAutomaticEntries) return;

    size_t automaticEntries = 0;
    auto oldest = m_cache.end();
    for (auto it = m_cache.begin(); it != m_cache.end(); ++it) {
        if (it->second.result->manual) continue;
        ++automaticEntries;
        if (it->first != path && (oldest == m_cache.end() || it->second.lastUse < oldest->second.lastUse)) {
            oldest = it;
        }
    }
    if (automaticEntries > maxAutomaticEntries && oldest != m_cache.end()) m_cache.erase(oldest);
}

std::shared_ptr<const LyricsResult> LyricsFetcher::getLyrics(const std::wstring& widePath) const {
    static const auto empty = std::make_shared<const LyricsResult>();
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_cache.find(widePath);
    if (it == m_cache.end()) return empty;
    it->second.lastUse = ++m_cacheUse;
    return it->second.result;
}

void LyricsFetcher::requestLyrics(const std::wstring& widePath,
                                  const std::string& title,
                                  const std::string& artist,
                                  int durationSec,
                                  bool hasEmbeddedLyrics,
                                  bool forceRefresh) {
    if (widePath.empty()) return;
    if (forceRefresh) {
        this->forceRefresh(widePath, title, artist, durationSec, hasEmbeddedLyrics);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_refresh.outcome == LyricsRefreshOutcome::Pending && m_refresh.path == widePath) return;
        auto it = m_cache.find(widePath);

        const bool readDiskCache = it == m_cache.end();
        LyricsResult next;
        if (!readDiskCache) {
            it->second.lastUse = ++m_cacheUse;
            const auto& current = *it->second.result;
            if (current.manual || current.status == LyricsStatus::FoundSynced ||
                widePath == m_lastQueuedPath ||
                (current.status == LyricsStatus::FoundPlain && current.durationSearched) ||
                (current.status == LyricsStatus::NotFound && (durationSec <= 0 || current.durationSearched))) return;
            if (current.status == LyricsStatus::FoundPlain) {
                next = current;
            }
        }
        if (next.status != LyricsStatus::FoundPlain) {
            next.status = LyricsStatus::Loading;
            next.sourceBadge = "ПОИСК ТЕКСТА...";
        }
        if (auto previous = m_cache.find(m_lastQueuedPath); m_lastQueuedPath != widePath &&
            previous != m_cache.end() && previous->second.result->status == LyricsStatus::Loading) {
            m_cache.erase(previous);
        }
        storeCachedLyrics(widePath, std::make_shared<const LyricsResult>(std::move(next)));

        const uint64_t newId = m_requestId.fetch_add(1) + 1;
        m_queue.clear(); // актуален только последний запрос
        m_queue.push_back(Request{newId, widePath, title, artist, hasEmbeddedLyrics, durationSec, readDiskCache});
        m_lastQueuedPath = widePath;
        m_refresh = {};
    }
    m_cv.notify_one();
}

uint64_t LyricsFetcher::forceRefresh(const std::wstring& widePath,
                                     const std::string& title,
                                     const std::string& artist,
                                     int durationSec,
                                     bool hasEmbeddedLyrics) {
    if (widePath.empty()) return 0;
    uint64_t token = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stopping) return 0;
        if (m_refresh.outcome == LyricsRefreshOutcome::Pending &&
            m_refresh.path == widePath &&
            m_refresh.requestId == m_requestId.load()) {
            return 0;
        }

        bool preserveOld = false;
        std::shared_ptr<const LyricsResult> baseline;
        if (auto it = m_cache.find(widePath); it != m_cache.end() && it->second.result) {
            baseline = it->second.result;
            const auto st = baseline->status;
            preserveOld = st == LyricsStatus::FoundSynced || st == LyricsStatus::FoundPlain;
            it->second.lastUse = ++m_cacheUse;
        }
        if (auto previous = m_cache.find(m_lastQueuedPath); m_lastQueuedPath != widePath &&
            previous != m_cache.end() && previous->second.result->status == LyricsStatus::Loading) {
            m_cache.erase(previous);
        }

        token = m_requestId.fetch_add(1) + 1;
        m_queue.clear();
        Request req;
        req.id = token;
        req.widePath = widePath;
        req.title = title;
        req.artist = artist;
        req.hasEmbeddedLyrics = hasEmbeddedLyrics;
        req.durationSec = durationSec;
        req.readDiskCache = false;
        req.preserveOldOnFailure = preserveOld;
        req.refresh = true;
        req.refreshBaseline = baseline;
        m_queue.push_back(std::move(req));
        m_lastQueuedPath = widePath;
        m_refresh = RefreshState{widePath, token, LyricsRefreshOutcome::Pending};
    }
    m_cv.notify_one();
    return token;
}

LyricsRefreshStatus LyricsFetcher::getRefreshStatus(const std::wstring& widePath) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_refresh.path != widePath) return {};
    return LyricsRefreshStatus{m_refresh.requestId, m_refresh.outcome};
}

void LyricsFetcher::clearRefreshState(const std::wstring& widePath) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (widePath.empty() || m_refresh.path == widePath) m_refresh = {};
}

namespace {

struct LyricsMetrics {
    bool valid = false;
    bool synced = false;
    bool syncedValid = false;
    bool junk = false;
    bool truncated = false;
    int meaningfulLines = 0;
    int uniqueLines = 0;
    int meaningfulChars = 0;
    int uniqueChars = 0;
    int sectionCount = 0;
    int annotationCount = 0;
    int verifiedAnnotationCount = 0;
    float annotationScore = 0.0f;
    float structureScore = 0.0f;
    float contentScore = 0.0f;
};

static bool decodeUtf8Codepoint(const std::string& s, size_t& index, uint32_t& codepoint) {
    if (index >= s.size()) return false;
    const unsigned char c = static_cast<unsigned char>(s[index]);
    if (c < 0x80) {
        codepoint = c;
        ++index;
        return true;
    }
    int extra = 0;
    uint32_t value = 0;
    if ((c & 0xE0) == 0xC0) {
        extra = 1;
        value = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
        extra = 2;
        value = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
        extra = 3;
        value = c & 0x07;
    } else {
        codepoint = 0xFFFD;
        ++index;
        return true;
    }
    if (index + static_cast<size_t>(extra) >= s.size()) {
        codepoint = 0xFFFD;
        ++index;
        return true;
    }
    for (int k = 1; k <= extra; ++k) {
        const unsigned char cc = static_cast<unsigned char>(s[index + static_cast<size_t>(k)]);
        if ((cc & 0xC0) != 0x80) {
            codepoint = 0xFFFD;
            ++index;
            return true;
        }
        value = (value << 6) | (cc & 0x3F);
    }
    index += static_cast<size_t>(extra) + 1;
    codepoint = value;
    return true;
}

static bool isLyricsWordCodepoint(uint32_t cp) {
    if (cp < 128) return std::isalnum(static_cast<unsigned char>(cp)) != 0;
    if (cp >= 0x00C0 && cp <= 0x024F) return true;
    if (cp >= 0x0370 && cp <= 0x052F) return true;
    if (cp >= 0x0590 && cp <= 0x06FF) return true;
    if (cp >= 0x0900 && cp <= 0x0DFF) return true;
    if (cp >= 0x1E00 && cp <= 0x1EFF) return true;
    if (cp >= 0x3040 && cp <= 0x30FF) return true;
    if (cp >= 0x3400 && cp <= 0x9FFF) return true;
    if (cp >= 0xAC00 && cp <= 0xD7AF) return true;
    return false;
}

static std::string normalizeMetricsLine(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    bool pendingSpace = false;
    for (size_t i = 0; i < raw.size();) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v') {
            if (!out.empty()) pendingSpace = true;
            ++i;
            continue;
        }
        if (pendingSpace) {
            out.push_back(' ');
            pendingSpace = false;
        }
        out.push_back(raw[i]);
        ++i;
    }
    return out;
}

static bool isSectionHeaderText(const std::string& line) {
    if (line.size() < 3 || line.front() != '[' || line.back() != ']') return false;
    size_t i = 0;
    while (i < line.size()) {
        uint32_t cp = 0;
        if (!decodeUtf8Codepoint(line, i, cp)) break;
        if (isLyricsWordCodepoint(cp)) return true;
    }
    return false;
}

static bool isRecognizedSectionKey(const std::string& lowerKey) {
    static const char* const kSectionNames[] = {
        "verse", "chorus", "bridge", "intro", "outro", "hook", "refrain",
        "pre-chorus", "prechorus", "post-chorus", "interlude",
        "куплет", "припев", "бридж", "интро", "аутро", "хук",
        "рефрен", "интерлюдия", "переход"
    };
    for (const char* name : kSectionNames) {
        if (lowerKey.find(name) != std::string::npos) return true;
    }
    return false;
}

static bool endsWithText(const std::string& text, const char* suffix) {
    const std::string_view tail(suffix);
    return text.size() >= tail.size() && text.compare(text.size() - tail.size(), tail.size(), tail) == 0;
}

static bool isEllipsisPlaceholderLine(const std::string& line) {
    std::string t = line;
    if (t.size() >= 2 && ((t.front() == '[' && t.back() == ']') ||
                          (t.front() == '(' && t.back() == ')'))) {
        t = trimCopy(t.substr(1, t.size() - 2));
    }
    if (t.empty()) return false;
    size_t i = 0;
    bool any = false;
    while (i < t.size()) {
        if (t[i] == '.') {
            ++i;
            any = true;
            continue;
        }
        if (static_cast<unsigned char>(t[i]) == 0xE2 && i + 2 < t.size() &&
            static_cast<unsigned char>(t[i + 1]) == 0x80 &&
            static_cast<unsigned char>(t[i + 2]) == 0xA6) {
            i += 3;
            any = true;
            continue;
        }
        return false;
    }
    return any;
}

static std::vector<std::string> extractResultTextLines(const LyricsResult& r) {
    std::vector<std::string> raw;
    if (!r.lines.empty()) {
        raw.reserve(r.lines.size());
        for (const auto& line : r.lines) raw.push_back(line.text);
    } else if (!r.untimedLines.empty()) {
        raw = r.untimedLines;
    } else {
        std::istringstream ss(r.plainText);
        std::string line;
        while (std::getline(ss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            raw.push_back(line);
        }
    }
    return raw;
}

static LyricsMetrics analyzeLyricsMetrics(const LyricsResult& result, int durationSec) {
    LyricsMetrics m;
    m.synced = result.status == LyricsStatus::FoundSynced;
    if (result.status != LyricsStatus::FoundSynced && result.status != LyricsStatus::FoundPlain) {
        return m;
    }

    for (const auto& ann : result.annotations) {
        if (!trimCopy(ann.text).empty()) {
            ++m.annotationCount;
            if (ann.verified) ++m.verifiedAnnotationCount;
        }
    }
    m.annotationScore = static_cast<float>(m.annotationCount * 2 + m.verifiedAnnotationCount);

    const auto rawLines = extractResultTextLines(result);
    std::vector<std::string> uniqueLineKeys;
    std::vector<std::string> uniqueSectionKeys;
    std::string phraseText;
    std::string rawJoined;
    std::string lastNonEmpty;
    std::string lastMeaningful;
    int totalNonSpace = 0;
    int totalWordChars = 0;

    for (const auto& rawLine : rawLines) {
        const std::string line = normalizeMetricsLine(rawLine);
        if (line.empty()) continue;
        lastNonEmpty = line;
        if (!rawJoined.empty()) rawJoined.push_back('\n');
        rawJoined += line;
        if (isSectionHeaderText(line)) {
            const std::string key = LyricsMatch::detail::lowerAscii(line);
            if (key.find("truncated") != std::string::npos ||
                key.find("обрезано") != std::string::npos) {
                m.truncated = true;
            }
            if (isRecognizedSectionKey(key) &&
                std::find(uniqueSectionKeys.begin(), uniqueSectionKeys.end(), key) == uniqueSectionKeys.end()) {
                uniqueSectionKeys.push_back(key);
            }
            continue;
        }

        int nonSpace = 0;
        int wordChars = 0;
        bool allSameWord = true;
        uint32_t firstWord = 0;
        size_t i = 0;
        while (i < line.size()) {
            uint32_t cp = 0;
            if (!decodeUtf8Codepoint(line, i, cp)) break;
            if (cp == ' ') continue;
            ++nonSpace;
            if (isLyricsWordCodepoint(cp)) {
                if (wordChars == 0) firstWord = cp;
                else if (cp != firstWord) allSameWord = false;
                ++wordChars;
            }
        }
        if (wordChars == 0) continue;
        if (wordChars >= 3 && allSameWord) continue; // padding like "xxxxx"

        const std::string lowered = LyricsMatch::detail::lowerAscii(line);
        if (!phraseText.empty()) phraseText.push_back(' ');
        phraseText += lowered;
        lastMeaningful = line;
        ++m.meaningfulLines;
        m.meaningfulChars += nonSpace;
        totalNonSpace += nonSpace;
        totalWordChars += wordChars;
        if (std::find(uniqueLineKeys.begin(), uniqueLineKeys.end(), lowered) == uniqueLineKeys.end()) {
            uniqueLineKeys.push_back(lowered);
            m.uniqueChars += wordChars;
        }
    }

    m.uniqueLines = static_cast<int>(uniqueLineKeys.size());
    m.sectionCount = static_cast<int>(uniqueSectionKeys.size());
    m.structureScore = static_cast<float>(std::min(m.sectionCount, 8)) * 1.5f;

    if (isEllipsisPlaceholderLine(lastNonEmpty) ||
        endsWithText(lastMeaningful, "...") ||
        endsWithText(lastMeaningful, "\xE2\x80\xA6")) {
        m.truncated = true;
    }

    const std::string loweredRaw = LyricsMatch::detail::lowerAscii(trimCopy(rawJoined));
    if (loweredRaw.rfind("<html", 0) == 0 || loweredRaw.rfind("<!doctype", 0) == 0 ||
        loweredRaw.rfind("<script", 0) == 0 || loweredRaw.find("<script") != std::string::npos ||
        loweredRaw.find("\"lyrics\"") != std::string::npos) {
        m.junk = true;
    }
    static const char* const kJunkPhrases[] = {
        "lyrics not available", "lyrics unavailable", "no lyrics found",
        "no lyrics available", "lyrics not found", "text not found",
        "track not found", "song not found", "page not found", "404 not found",
        "truncated", "instrumental", "instrumental only", "текст песни не найден",
        "текст не найден", "текст песни отсутствует", "нет текста",
        "инструментал", "минусовка", "add lyrics", "submit lyrics",
        "this song is not available", "content unavailable"
    };
    for (const char* phrase : kJunkPhrases) {
        if (phraseText.find(phrase) != std::string::npos) {
            m.junk = true;
            break;
        }
    }
    if (m.meaningfulLines == 0 || m.uniqueChars < 2 || totalNonSpace == 0 ||
        totalWordChars * 4 < totalNonSpace) {
        m.junk = true;
    }

    const bool basicValid = !m.junk && m.meaningfulLines > 0 && m.uniqueChars >= 2;
    if (m.synced) {
        if (!result.lines.empty()) {
            bool timesOk = true;
            float previousTime = -1.0e9f;
            float minTime = 1.0e9f;
            float maxTime = -1.0e9f;
            int timedLines = 0;
            for (const auto& line : result.lines) {
                const float t = line.timeSec;
                if (!std::isfinite(t) || t < -0.001f || t > 43200.0f) {
                    timesOk = false;
                    break;
                }
                if (timedLines > 0 && t + 0.001f < previousTime) {
                    timesOk = false;
                    break;
                }
                previousTime = t;
                minTime = std::min(minTime, t);
                maxTime = std::max(maxTime, t);
                ++timedLines;
            }
            if (timedLines == 0) timesOk = false;
            if (timesOk && timedLines >= 2 && maxTime - minTime <= 0.0001f) timesOk = false;
            if (timesOk && durationSec > 0) {
                const float limit = static_cast<float>(durationSec) +
                                    std::max(15.0f, static_cast<float>(durationSec) * 0.25f);
                if (maxTime > limit || minTime > limit) timesOk = false;
            }
            m.syncedValid = timesOk && basicValid;
        } else {
            // Результаты без явных строк (например, синтетические/тестовые) проверяем по тексту.
            m.syncedValid = basicValid;
        }
    }
    m.valid = basicValid && !m.truncated && (!m.synced || m.syncedValid);
    m.contentScore = static_cast<float>(m.uniqueChars) * 2.0f;
    return m;
}

static float candidateSelectionScore(const LyricsFetchCandidate& candidate,
                                     const LyricsMatch::TrackMeta& trackMeta,
                                     LyricsMetrics* outMetrics = nullptr) {
    constexpr float kInvalidScore = -1.0e30f;
    const LyricsMetrics metrics = analyzeLyricsMetrics(candidate.result, trackMeta.durationSec);
    if (outMetrics) *outMetrics = metrics;
    if (!metrics.valid) return kInvalidScore;

    float score = metrics.contentScore +
                  std::min(metrics.structureScore, 12.0f) +
                  std::min(metrics.annotationScore, 10.0f);
    if (candidate.metadataTrusted) return score;

    const bool hasMetadata = !trimCopy(candidate.title).empty() || !trimCopy(candidate.artist).empty();
    if (!hasMetadata) return kInvalidScore;

    LyricsMatch::Candidate metaCandidate;
    metaCandidate.trackName = candidate.title;
    metaCandidate.artistName = candidate.artist;
    metaCandidate.albumName = candidate.album;
    metaCandidate.durationSec = candidate.durationSec;
    metaCandidate.hasSynced = metrics.syncedValid;
    metaCandidate.hasPlain = !metrics.synced;
    const LyricsMatch::Score match = LyricsMatch::scoreCandidate(trackMeta, metaCandidate);
    if (!match.plausible) return kInvalidScore;
    if (match.titleScore < 24.0f) return kInvalidScore;
    if (!trackMeta.artist.empty() && match.artistScore < 20.0f) return kInvalidScore;
    if (trackMeta.durationSec > 0 && candidate.durationSec > 0.0f &&
        std::fabs(candidate.durationSec - static_cast<float>(trackMeta.durationSec)) > 25.0f) {
        return kInvalidScore;
    }

    const float maxMatch = 50.0f + (trackMeta.artist.empty() ? 10.0f : 25.0f);
    const float actualMatch = match.titleScore + match.artistScore;
    score -= std::max(0.0f, maxMatch - actualMatch) * 2.0f;
    if (trackMeta.durationSec > 0 && candidate.durationSec > 0.0f) {
        score -= std::max(0.0f, 25.0f - match.durationScore) * 1.5f;
    }
    score -= std::max(0.0f, 15.0f - match.versionScore) * 3.0f;
    return score;
}

} // namespace

bool LyricsFetcher::selectBestLyricsCandidate(const std::vector<LyricsFetchCandidate>& candidates,
                                              const std::string& title,
                                              const std::string& artist,
                                              int durationSec,
                                              LyricsResult& outBest) {
    outBest = LyricsResult{};
    const LyricsMatch::TrackMeta trackMeta{title, artist, durationSec};
    struct ScoredCandidate {
        const LyricsFetchCandidate* candidate = nullptr;
        float baseScore = 0.0f;
        LyricsMetrics metrics;
    };
    std::vector<ScoredCandidate> scored;
    scored.reserve(candidates.size());
    int bestPlainChars = -1;
    for (const auto& candidate : candidates) {
        if (candidate.result.status != LyricsStatus::FoundSynced &&
            candidate.result.status != LyricsStatus::FoundPlain) {
            continue;
        }
        if (candidate.result.manual) continue;
        ScoredCandidate item;
        item.candidate = &candidate;
        item.baseScore = candidateSelectionScore(candidate, trackMeta, &item.metrics);
        if (item.baseScore < -1.0e29f) continue;
        if (!item.metrics.synced) {
            bestPlainChars = std::max(bestPlainChars, item.metrics.uniqueChars);
        }
        scored.push_back(item);
    }

    bool found = false;
    float bestScore = -1.0e29f;
    for (const auto& item : scored) {
        float score = item.baseScore;
        // Караоке-бонус только для валидного synced, который не уступает по полноте
        // лучшему обычному тексту; частичный synced не должен обходить полный plain.
        if (item.metrics.syncedValid && item.metrics.valid &&
            (bestPlainChars < 0 || item.metrics.uniqueChars >= bestPlainChars)) {
            score += 25.0f;
        }
        if (!found || score > bestScore) {
            found = true;
            bestScore = score;
            outBest = item.candidate->result;
        }
    }
    return found;
}

LyricsRefreshOutcome LyricsFetcher::classifyRefreshResult(const LyricsResult& previous,
                                                          const LyricsResult& candidate,
                                                          bool serviceError) {
    const bool candidateFound = candidate.status == LyricsStatus::FoundSynced ||
                                candidate.status == LyricsStatus::FoundPlain;
    if (!candidateFound) {
        return serviceError ? LyricsRefreshOutcome::Error : LyricsRefreshOutcome::NoChange;
    }
    const LyricsMetrics cand = analyzeLyricsMetrics(candidate, 0);
    if (!cand.valid) {
        return serviceError ? LyricsRefreshOutcome::Error : LyricsRefreshOutcome::NoChange;
    }
    if (previous.manual) return LyricsRefreshOutcome::NoChange;

    const bool previousFound = previous.status == LyricsStatus::FoundSynced ||
                               previous.status == LyricsStatus::FoundPlain;
    if (!previousFound) return LyricsRefreshOutcome::Updated;
    const LyricsMetrics prev = analyzeLyricsMetrics(previous, 0);
    if (!prev.valid) return LyricsRefreshOutcome::Updated;

    if (previous.status == LyricsStatus::FoundSynced) {
        if (candidate.status != LyricsStatus::FoundSynced) return LyricsRefreshOutcome::NoChange;
        if (!cand.syncedValid) return LyricsRefreshOutcome::NoChange;
        if (cand.uniqueChars < prev.uniqueChars) return LyricsRefreshOutcome::NoChange;
        if (cand.uniqueChars > prev.uniqueChars) return LyricsRefreshOutcome::Updated;
        if (!prev.syncedValid) return LyricsRefreshOutcome::Updated;
        if (cand.annotationScore > prev.annotationScore) return LyricsRefreshOutcome::Updated;
        if (cand.structureScore > prev.structureScore) return LyricsRefreshOutcome::Updated;
        return LyricsRefreshOutcome::NoChange;
    }

    // previous.status == FoundPlain
    if (candidate.status == LyricsStatus::FoundPlain) {
        if (cand.uniqueChars < prev.uniqueChars) return LyricsRefreshOutcome::NoChange;
        if (cand.uniqueChars > prev.uniqueChars) return LyricsRefreshOutcome::Updated;
        if (cand.annotationScore > prev.annotationScore) return LyricsRefreshOutcome::Updated;
        if (cand.structureScore > prev.structureScore) return LyricsRefreshOutcome::Updated;
        return LyricsRefreshOutcome::NoChange;
    }

    if (!cand.syncedValid) return LyricsRefreshOutcome::NoChange;
    if (prev.uniqueChars <= 0) return LyricsRefreshOutcome::Updated;
    // Неполный/частичный караоке-текст не должен вытеснять полный обычный текст.
    if (cand.uniqueChars * 10 < prev.uniqueChars * 9) return LyricsRefreshOutcome::NoChange;
    return LyricsRefreshOutcome::Updated;
}

void LyricsFetcher::workerFunc(const Request& req) {
    t_lyricsHttpError = false;
    const uint64_t reqId = req.id;
    const std::wstring& widePath = req.widePath;
    const std::string& title = req.title;
    const std::string& artist = req.artist;
    const int durationSec = req.durationSec;


    if (req.readDiskCache) {
        LyricsResult cached;
        bool loaded = false;
        {
            std::lock_guard diskLock(m_diskMutex);
            loaded = loadFromDiskCache(widePath, cached);
        }
        if (loaded) {
            const bool complete = cached.manual || cached.status == LyricsStatus::FoundSynced;
            cached.durationSearched = complete;
            auto snapshot = std::make_shared<const LyricsResult>(std::move(cached));
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_requestId.load() != reqId) return;
            storeCachedLyrics(widePath, std::move(snapshot));
            if (complete) return;
        }
    }

    if (req.refresh) {
        const auto isCancelled = [&]() { return m_requestId.load() != reqId; };
        std::vector<LyricsFetchCandidate> candidates;
        auto addCandidate = [&](LyricsResult result, std::string candTitle, std::string candArtist,
                                std::string candAlbum, float candDuration, bool trusted) {
            if (isCancelled()) return;
            if (result.status != LyricsStatus::FoundSynced && result.status != LyricsStatus::FoundPlain) return;
            LyricsFetchCandidate entry;
            entry.result = std::move(result);
            entry.title = std::move(candTitle);
            entry.artist = std::move(candArtist);
            entry.album = std::move(candAlbum);
            entry.durationSec = candDuration;
            entry.metadataTrusted = trusted;
            candidates.push_back(std::move(entry));
        };

        // 0. Локальный .lrc рядом с треком — только чтение, файл не изменяется.
        try {
            fs::path lrcPath = fs::path(widePath);
            lrcPath.replace_extension(L".lrc");
            std::error_code ec;
            if (fs::exists(lrcPath, ec)) {
                std::ifstream f(lrcPath, std::ios::binary);
                if (f.is_open()) {
                    std::ostringstream ss;
                    ss << f.rdbuf();
                    std::string content = ss.str();
                    if (!content.empty()) {
                        addCandidate(parseRawLyrics(content, "LOCAL LRC"), "", "", "", 0.0f, true);
                    }
                }
            }
        } catch (...) {}
        if (isCancelled()) return;

        // 1. Встроенный в аудиотег текст: и синхронизированный, и обычный.
        const std::string embeddedLyrics = req.hasEmbeddedLyrics
            ? MetadataParser::readEmbeddedLyrics(widePath) : std::string{};
        if (!embeddedLyrics.empty()) {
            addCandidate(parseRawLyrics(embeddedLyrics, "AUDIO TAG"), "", "", "", 0.0f, true);
        }
        if (isCancelled()) return;

        // 2. Провайдер загруженного текста (Yandex Music / кэш загрузок).
        std::function<std::string(const std::wstring&)> downloadedProvider;
        {
            std::lock_guard lock(m_mutex);
            if (isCancelled()) return;
            downloadedProvider = m_downloadedLyricsProvider;
        }
        if (downloadedProvider) {
            const auto raw = downloadedProvider(widePath);
            if (isCancelled()) return;
            if (!raw.empty()) {
                addCandidate(parseRawLyrics(raw, "YANDEX MUSIC"), "", "", "", 0.0f, true);
            }
        }
        if (isCancelled()) return;

        // 3. Очистка запроса — как в обычном поиске.
        std::string cTitle = cleanQuery(title);
        if (cTitle.empty()) cTitle = trimCopy(title);
        std::string cArtist = cleanQuery(artist);
        if (cArtist == "Unknown Artist" || cArtist == "Неизвестный исполнитель" ||
            cArtist == "Server Library" || cArtist == "Cloud Stream") {
            cArtist.clear();
        }
        if (cArtist.empty()) {
            size_t dashPos = cTitle.find(" - ");
            if (dashPos != std::string::npos) {
                std::string p0 = cleanQuery(cTitle.substr(0, dashPos));
                std::string p1 = cleanQuery(cTitle.substr(dashPos + 3));
                if (!p0.empty() && !p1.empty()) {
                    cArtist = p0;
                    cTitle = p1;
                }
            }
        }

        if (!cTitle.empty()) {
            std::string primaryArtist = extractPrimaryArtist(cArtist);
            static const std::regex releaseSuffix(
                R"(\s*(?:\(|\[|\s-\s)(?:[^()\[\]]*\s)?(?:remaster(?:ed)?|radio edit|album version|single version|live|acoustic|deluxe|sped up|slowed)(?:[^()\[\]]*)[)\]]?\s*$)");
            const auto baseTitle = trimCopy(std::regex_replace(cTitle, releaseSuffix, ""));
            const LyricsMatch::TrackMeta trackMeta{cTitle, cArtist, durationSec};

            auto addLrclibObject = [&](const std::string& obj) {
                if (isCancelled()) return;
                const std::string trackName = extractJsonStringField(obj, "trackName");
                const std::string artistName = extractJsonStringField(obj, "artistName");
                const std::string albumName = extractJsonStringField(obj, "albumName");
                const float candDuration = extractJsonNumberField(obj, "duration");
                const std::string synced = extractJsonStringField(obj, "syncedLyrics");
                const std::string plain = extractJsonStringField(obj, "plainLyrics");
                if (!synced.empty()) {
                    addCandidate(parseRawLyrics(synced, "LRCLIB"), trackName, artistName,
                                 albumName, candDuration, false);
                }
                if (!plain.empty()) {
                    addCandidate(parseRawLyrics(plain, "LRCLIB"), trackName, artistName,
                                 albumName, candDuration, false);
                }
            };
            auto addLrclibJson = [&](const std::string& json) {
                if (json.empty() || isCancelled()) return;
                const std::string trimmed = trimCopy(json);
                if (trimmed.empty()) return;
                if (trimmed.front() == '{') {
                    addLrclibObject(trimmed);
                    return;
                }
                auto objects = extractJsonObjectsFromArray(json);
                for (const auto& obj : objects) {
                    if (isCancelled()) return;
                    addLrclibObject(obj);
                }
            };
            auto fetchLrclibUrl = [&](const std::string& pathAndQuery) {
                if (isCancelled()) return;
                const std::string json = httpGetUtf8(L"lrclib.net", MetadataParser::utf8ToWide(pathAndQuery));
                if (isCancelled()) return;
                addLrclibJson(json);
            };

            // 3a. LRCLIB /api/get — точный поиск (полный исполнитель и основной исполнитель).
            {
                std::string query = "/api/get?track_name=" + urlEncodeUtf8(cTitle);
                if (!cArtist.empty()) query += "&artist_name=" + urlEncodeUtf8(cArtist);
                if (durationSec > 0) query += "&duration=" + std::to_string(durationSec);
                fetchLrclibUrl(query);
            }
            if (isCancelled()) return;
            if (!primaryArtist.empty() && primaryArtist != cArtist) {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
                if (isCancelled()) return;
                std::string query = "/api/get?track_name=" + urlEncodeUtf8(cTitle) +
                                    "&artist_name=" + urlEncodeUtf8(primaryArtist);
                if (durationSec > 0) query += "&duration=" + std::to_string(durationSec);
                fetchLrclibUrl(query);
                if (isCancelled()) return;
            }

            // 3b. LRCLIB /api/search — все варианты без раннего выхода.
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            if (isCancelled()) return;
            {
                std::string sPath1 = "/api/search?track_name=" + urlEncodeUtf8(cTitle);
                if (!cArtist.empty()) sPath1 += "&artist_name=" + urlEncodeUtf8(cArtist);
                fetchLrclibUrl(sPath1);
            }
            if (isCancelled()) return;
            if (primaryArtist != cArtist) {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
                if (isCancelled()) return;
                std::string sPathPrimary = "/api/search?track_name=" + urlEncodeUtf8(cTitle) +
                                           "&artist_name=" + urlEncodeUtf8(primaryArtist);
                fetchLrclibUrl(sPathPrimary);
                if (isCancelled()) return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            if (isCancelled()) return;
            {
                std::string searchQuery = cArtist.empty() ? cTitle : (cArtist + " " + cTitle);
                std::string sPath2 = "/api/search?q=" + urlEncodeUtf8(searchQuery);
                fetchLrclibUrl(sPath2);
            }
            if (isCancelled()) return;
            if (!baseTitle.empty() && baseTitle != cTitle) {
                const auto& searchArtist = primaryArtist.empty() ? cArtist : primaryArtist;
                std::string baseQuery = "/api/search?track_name=" + urlEncodeUtf8(baseTitle);
                if (!searchArtist.empty()) baseQuery += "&artist_name=" + urlEncodeUtf8(searchArtist);
                fetchLrclibUrl(baseQuery);
                if (isCancelled()) return;
            }

            // 3c. Genius: поиск, страница и пояснения — до финального выбора.
            {
                const auto& geniusTitle = baseTitle.empty() ? cTitle : baseTitle;
                const auto geniusQuery = cArtist.empty() ? geniusTitle : (cArtist + " " + geniusTitle);
                const std::wstring browserUA =
                    L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                    L"(KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36";
                const std::string gJson = fetchGeniusSearchJson(geniusQuery);
                if (isCancelled()) return;
                if (!gJson.empty()) {
                    struct GeniusHit {
                        std::string url;
                        std::string title;
                        std::string artist;
                        float matchScore = 0.0f;
                        bool hasMetadata = false;
                    };
                    std::vector<GeniusHit> hits;
                    auto considerHit = [&](const std::string& url, const std::string& hitTitle,
                                           const std::string& hitArtist) {
                        if (url.find("genius.com/") == std::string::npos ||
                            url.find("-lyrics") == std::string::npos) {
                            return;
                        }
                        for (const auto& existing : hits) {
                            if (existing.url == url) return;
                        }
                        GeniusHit hit;
                        hit.url = url;
                        hit.title = hitTitle;
                        hit.artist = hitArtist;
                        hit.hasMetadata = !trimCopy(hitTitle).empty() || !trimCopy(hitArtist).empty();
                        if (hit.hasMetadata) {
                            LyricsMatch::Candidate metaCandidate;
                            metaCandidate.trackName = hitTitle;
                            metaCandidate.artistName = hitArtist;
                            metaCandidate.hasPlain = true;
                            const auto sc = LyricsMatch::scoreCandidate(trackMeta, metaCandidate);
                            if (!sc.plausible) return;
                            if (sc.titleScore < 24.0f) return;
                            if (!trackMeta.artist.empty() && sc.artistScore < 20.0f) return;
                            hit.matchScore = sc.total;
                        }
                        hits.push_back(std::move(hit));
                    };

                    bool parsedHitUrl = false;
                    const std::string hitsArr = extractJsonArrayField(gJson, "hits");
                    const auto hitObjects = extractJsonObjectsFromArray(
                        hitsArr.empty() ? gJson : hitsArr, 25);
                    for (const auto& obj : hitObjects) {
                        if (isCancelled()) return;
                        const std::string url = extractJsonStringField(obj, "url");
                        if (url.empty()) continue;
                        parsedHitUrl = true;
                        const std::string hitTitle = extractJsonStringField(obj, "title");
                        const std::string hitArtist = extractJsonStringField(obj, "artist_names");
                        considerHit(url, hitTitle, hitArtist);
                    }
                    if (!parsedHitUrl) {
                        size_t searchPos = 0;
                        while (searchPos < gJson.size()) {
                            size_t nextPos = std::string::npos;
                            std::string url = extractJsonStringField(gJson, "url", searchPos, &nextPos);
                            if (url.empty() || nextPos == std::string::npos) break;
                            considerHit(url, "", "");
                            searchPos = nextPos;
                        }
                    }
                    std::stable_sort(hits.begin(), hits.end(),
                                     [](const GeniusHit& a, const GeniusHit& b) {
                                         return a.matchScore > b.matchScore;
                                     });

                    int attempts = 0;
                    for (const auto& hit : hits) {
                        if (attempts >= 3) break;
                        ++attempts;
                        if (isCancelled()) return;
                        const size_t hostPos = hit.url.find("genius.com");
                        if (hostPos == std::string::npos) continue;
                        std::string pagePath = hit.url.substr(hostPos + 10);
                        if (pagePath.empty()) pagePath = "/";
                        std::string html = httpGetUtf8(L"genius.com", MetadataParser::utf8ToWide(pagePath), browserUA);
                        if (isCancelled()) return;
                        if (html.empty()) html = fetchGeniusWithSystemCurl(pagePath, browserUA);
                        if (isCancelled()) return;
                        if (html.empty()) {
                            t_lyricsHttpError = true;
                            continue;
                        }
                        const std::string geniusLyrics = extractGeniusLyricsFromHtml(html);
                        if (geniusLyrics.empty()) continue;
                        LyricsResult geniusResult = parseRawLyrics(geniusLyrics, "GENIUS");
                        geniusResult.geniusSongId = extractGeniusSongId(html);
                        if (!geniusResult.geniusSongId.empty() &&
                            !g_lyricsAbort.load(std::memory_order_relaxed)) {
                            auto anns = fetchGeniusAnnotations(geniusResult.geniusSongId);
                            if (isCancelled() || g_lyricsAbort.load(std::memory_order_relaxed)) return;
                            if (!anns.empty()) {
                                geniusResult.annotations = std::move(anns);
                                bindGeniusAnnotations(geniusResult);
                            }
                        }
                        if (isCancelled()) return;
                        if (hit.hasMetadata) {
                            addCandidate(std::move(geniusResult), hit.title, hit.artist, "", 0.0f, false);
                        } else {
                            addCandidate(std::move(geniusResult), "", "", "", 0.0f, true);
                        }
                        break;
                    }
                }
            }
        }
        if (isCancelled()) return;

        // Финальный выбор и единственная фиксация результата ручного обновления.
        LyricsResult selected;
        const bool found = selectBestLyricsCandidate(
            candidates, cTitle, cArtist, durationSec, selected);
        if (!found) {
            selected = LyricsResult{};
            selected.status = LyricsStatus::NotFound;
            selected.sourceBadge = "ТЕКСТ НЕ НАЙДЕН";
        }
        selected.durationSearched = (durationSec > 0);
        static const LyricsResult emptyPrevious;
        const LyricsResult& baseline = req.refreshBaseline ? *req.refreshBaseline : emptyPrevious;
        LyricsRefreshOutcome outcome = classifyRefreshResult(baseline, selected, t_lyricsHttpError);
        auto snapshot = std::make_shared<const LyricsResult>(selected);
        bool saveDisk = false;
        bool publishOutcome = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_requestId.load() != reqId) return;
            auto currentIt = m_cache.find(widePath);
            const bool currentManual = currentIt != m_cache.end() && currentIt->second.result &&
                currentIt->second.result->manual;
            if (outcome == LyricsRefreshOutcome::Updated && currentManual) {
                outcome = LyricsRefreshOutcome::NoChange;
            }
            const bool refreshMatches = m_refresh.path == widePath && m_refresh.requestId == reqId;
            if (refreshMatches && outcome == LyricsRefreshOutcome::Updated) {
                // Публикуем Updated только после записи кэша на диск, чтобы
                // наблюдатель статуса не прочитал ещё не сохранённый файл.
                publishOutcome = true;
            } else if (refreshMatches) {
                m_refresh.outcome = outcome;
            }
            const bool hadFound = currentIt != m_cache.end() && currentIt->second.result &&
                (currentIt->second.result->status == LyricsStatus::FoundSynced ||
                 currentIt->second.result->status == LyricsStatus::FoundPlain ||
                 currentIt->second.result->manual);
            const bool hadNotFound = currentIt != m_cache.end() && currentIt->second.result &&
                currentIt->second.result->status == LyricsStatus::NotFound;
            if (outcome == LyricsRefreshOutcome::Updated) {
                saveDisk = true;
            } else if (!hadFound && !hadNotFound) {
                storeCachedLyrics(widePath, snapshot);
            }
        }
        if (saveDisk) {
            std::lock_guard diskLock(m_diskMutex);
            if (m_requestId.load() != reqId) return;
            if (!saveToDiskCache(widePath, *snapshot)) {
                std::lock_guard lock(m_mutex);
                if (m_requestId.load() == reqId &&
                    m_refresh.path == widePath && m_refresh.requestId == reqId) {
                    m_refresh.outcome = LyricsRefreshOutcome::Error;
                }
                return;
            }
            std::lock_guard lock(m_mutex);
            if (m_requestId.load() != reqId) return;
            storeCachedLyrics(widePath, snapshot);
            if (publishOutcome && m_refresh.path == widePath && m_refresh.requestId == reqId) {
                m_refresh.outcome = outcome;
            }
        } else if (publishOutcome) {
            std::lock_guard lock(m_mutex);
            if (m_requestId.load() == reqId &&
                m_refresh.path == widePath && m_refresh.requestId == reqId) {
                m_refresh.outcome = outcome;
            }
        }
        return;
    }

    auto commitResult = [&](LyricsResult r) {
        r.durationSearched = (durationSec > 0);
        auto snapshot = std::make_shared<const LyricsResult>(std::move(r));
        LyricsRefreshOutcome refreshOutcome = LyricsRefreshOutcome::None;
        if (req.refresh) {
            static const LyricsResult emptyPrevious;
            const LyricsResult& baseline = req.refreshBaseline ? *req.refreshBaseline : emptyPrevious;
            refreshOutcome = classifyRefreshResult(baseline, *snapshot, t_lyricsHttpError);
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_requestId.load() != reqId) return;
            if (req.refresh && m_refresh.requestId == reqId &&
                (m_refresh.outcome == LyricsRefreshOutcome::Pending ||
                 (m_refresh.outcome == LyricsRefreshOutcome::NoChange &&
                  refreshOutcome == LyricsRefreshOutcome::Updated))) {
                m_refresh.outcome = refreshOutcome;
            }
            if (req.refresh) {
                if (refreshOutcome == LyricsRefreshOutcome::NoChange ||
                    refreshOutcome == LyricsRefreshOutcome::Error) {
                    auto old = m_cache.find(widePath);
                    const bool hadFound = old != m_cache.end() && old->second.result &&
                        (old->second.result->status == LyricsStatus::FoundSynced ||
                         old->second.result->status == LyricsStatus::FoundPlain ||
                         old->second.result->manual);
                    if (hadFound) return;
                    if (snapshot->status != LyricsStatus::FoundSynced &&
                        snapshot->status != LyricsStatus::FoundPlain) {
                        storeCachedLyrics(widePath, snapshot);
                        return;
                    }
                }
            }
            if (req.preserveOldOnFailure &&
                snapshot->status != LyricsStatus::FoundSynced &&
                snapshot->status != LyricsStatus::FoundPlain) {
                auto old = m_cache.find(widePath);
                if (old != m_cache.end() && old->second.result &&
                    (old->second.result->status == LyricsStatus::FoundSynced ||
                     old->second.result->status == LyricsStatus::FoundPlain ||
                     old->second.result->manual)) {
                    return;
                }
            }
            // Если у нас уже был найден обычный текст, а новый поиск вернул NotFound (караоке не найдено),
            // сохраняем отображение обычного текста, не сбрасывая его в "ТЕКСТ НЕ НАЙДЕН"
            auto it = m_cache.find(widePath);
            if (it != m_cache.end() && it->second.result->manual && !snapshot->manual) {
                return; // Ручной текст имеет приоритет над авто-поиском.
            }
            if (it != m_cache.end() && it->second.result->status == LyricsStatus::FoundPlain && snapshot->status == LyricsStatus::NotFound) {
                if (!it->second.result->durationSearched) {
                    auto plain = std::make_shared<LyricsResult>(*it->second.result);
                    plain->durationSearched = true;
                    it->second.result = std::move(plain);
                }
                return;
            }
            storeCachedLyrics(widePath, snapshot);
        }
        if (snapshot->status == LyricsStatus::FoundSynced || snapshot->status == LyricsStatus::FoundPlain) {
            std::lock_guard diskLock(m_diskMutex);
            {
                std::lock_guard lock(m_mutex);
                const auto current = m_cache.find(widePath);
                if (current == m_cache.end() || current->second.result != snapshot) return;
            }
            saveToDiskCache(widePath, *snapshot);
        }
    };

    // 0. Локальный .lrc файл рядом с треком (высший приоритет)
    try {
        fs::path lrcPath = fs::path(widePath);
        lrcPath.replace_extension(L".lrc");
        std::error_code ec;
        if (fs::exists(lrcPath, ec)) {
            std::ifstream f(lrcPath, std::ios::binary);
            if (f.is_open()) {
                std::ostringstream ss;
                ss << f.rdbuf();
                std::string content = ss.str();
                if (!content.empty()) {
                    commitResult(parseRawLyrics(content, "LOCAL LRC"));
                    return;
                }
            }
        }
    } catch (...) {}

    // Если встроенный в ID3/FLAC текст содержит таймкоды караоке — используем сразу
    std::string fallbackPlain;
    std::string fallbackSource;
    const std::string embeddedLyrics = req.hasEmbeddedLyrics ? MetadataParser::readEmbeddedLyrics(widePath) : std::string{};
    if (!embeddedLyrics.empty()) {
        LyricsResult embRes = parseRawLyrics(embeddedLyrics, "AUDIO TAG");
        if (embRes.status == LyricsStatus::FoundSynced) {
            commitResult(embRes);
            return;
        }
        fallbackPlain = embeddedLyrics;
        fallbackSource = "AUDIO TAG";
    }

    std::function<std::string(const std::wstring&)> downloadedProvider;
    {
        std::lock_guard lock(m_mutex);
        if (m_requestId.load() != reqId) return;
        downloadedProvider = m_downloadedLyricsProvider;
    }
    if (downloadedProvider) {
        const auto raw = downloadedProvider(widePath);
        if (!raw.empty()) {
            auto lyrics = parseRawLyrics(raw, "YANDEX MUSIC");
            if (lyrics.status == LyricsStatus::FoundSynced || lyrics.status == LyricsStatus::FoundPlain) {
                commitResult(std::move(lyrics));
                return;
            }
        }
    }

    if (m_requestId.load() != reqId) return;

    // 1. Очистка запроса
    std::string cTitle = cleanQuery(title);
    if (cTitle.empty()) cTitle = trimCopy(title);
    std::string cArtist = cleanQuery(artist);

    if (cArtist == "Unknown Artist" || cArtist == "Неизвестный исполнитель" || cArtist == "Server Library" || cArtist == "Cloud Stream") {
        cArtist.clear();
    }

    if (cArtist.empty()) {
        size_t dashPos = cTitle.find(" - ");
        if (dashPos != std::string::npos) {
            std::string p0 = cleanQuery(cTitle.substr(0, dashPos));
            std::string p1 = cleanQuery(cTitle.substr(dashPos + 3));
            if (!p0.empty() && !p1.empty()) {
                cArtist = p0;
                cTitle = p1;
            }
        }
    }

    if (cTitle.empty()) {
        if (!fallbackPlain.empty()) {
            commitResult(parseRawLyrics(fallbackPlain, fallbackSource.empty() ? "AUDIO TAG" : fallbackSource));
        } else {
            LyricsResult nf;
            nf.status = LyricsStatus::NotFound;
            commitResult(nf);
        }
        return;
    }

    std::string primaryArtist = extractPrimaryArtist(cArtist);
    // Store releases often append a version to the title, while the lyrics catalog keeps the base title.
    static const std::regex releaseSuffix(
        R"(\s*(?:\(|\[|\s-\s)(?:[^()\[\]]*\s)?(?:remaster(?:ed)?|radio edit|album version|single version|live|acoustic|deluxe|sped up|slowed)(?:[^()\[\]]*)[)\]]?\s*$)",
        std::regex::icase);
    const auto baseTitle = trimCopy(std::regex_replace(cTitle, releaseSuffix, ""));
    const LyricsMatch::TrackMeta trackMeta{cTitle, cArtist, durationSec};

    struct ScoredCandidate {
        std::string synced;
        std::string plain;
        float score = -1.0f;
        bool syncedSuitable = false;
        bool hasSynced = false;
        bool hasPlain = false;
    };
    ScoredCandidate bestSynced;
    ScoredCandidate bestPlain;

    auto considerLrclibObject = [&](const std::string& obj) {
        if (m_requestId.load() != reqId) return;
        LyricsMatch::Candidate cand;
        cand.trackName = extractJsonStringField(obj, "trackName");
        cand.artistName = extractJsonStringField(obj, "artistName");
        cand.albumName = extractJsonStringField(obj, "albumName");
        cand.durationSec = extractJsonNumberField(obj, "duration");
        const std::string synced = extractJsonStringField(obj, "syncedLyrics");
        const std::string plain = extractJsonStringField(obj, "plainLyrics");
        if (synced.empty() && plain.empty()) return;

        if (!synced.empty()) {
            LyricsMatch::Candidate syncedCand = cand;
            syncedCand.hasSynced = true;
            syncedCand.hasPlain = false;
            const auto sc = LyricsMatch::scoreCandidate(trackMeta, syncedCand);
            if (sc.plausible && sc.total > bestSynced.score) {
                bestSynced.synced = synced;
                bestSynced.plain = plain;
                bestSynced.score = sc.total;
                bestSynced.syncedSuitable = sc.syncedSuitable;
                bestSynced.hasSynced = true;
                bestSynced.hasPlain = !plain.empty();
            }
        }
        if (!plain.empty()) {
            LyricsMatch::Candidate plainCand = cand;
            plainCand.hasSynced = false;
            plainCand.hasPlain = true;
            const auto sc = LyricsMatch::scoreCandidate(trackMeta, plainCand);
            if (sc.plausible && sc.total > bestPlain.score) {
                bestPlain.plain = plain;
                bestPlain.score = sc.total;
                bestPlain.hasPlain = true;
            }
        }
    };

    auto commitStrongSynced = [&]() -> bool {
        if (bestSynced.hasSynced && bestSynced.syncedSuitable && bestSynced.score >= 100.0f) {
            commitResult(parseRawLyrics(bestSynced.synced, "LRCLIB"));
            return true;
        }
        return false;
    };

    auto commitBestLrclib = [&]() -> bool {
        if (bestSynced.hasSynced && bestSynced.syncedSuitable &&
            (!bestPlain.hasPlain || bestSynced.score >= bestPlain.score)) {
            commitResult(parseRawLyrics(bestSynced.synced, "LRCLIB"));
            return true;
        }
        if (!fallbackPlain.empty()) {
            commitResult(parseRawLyrics(fallbackPlain, fallbackSource.empty() ? "LRCLIB" : fallbackSource));
            return true;
        }
        if (bestPlain.hasPlain) {
            commitResult(parseRawLyrics(bestPlain.plain, "LRCLIB"));
            return true;
        }
        if (bestSynced.hasSynced) {
            commitResult(parseRawLyrics(bestSynced.synced, "LRCLIB"));
            return true;
        }
        return false;
    };

    // 2. Запрос к https://lrclib.net/api/get (точный поиск)
    {
        std::string query = "/api/get?track_name=" + urlEncodeUtf8(cTitle);
        if (!cArtist.empty()) {
            query += "&artist_name=" + urlEncodeUtf8(cArtist);
        }
        if (durationSec > 0) {
            query += "&duration=" + std::to_string(durationSec);
        }

        std::string json = httpGetUtf8(L"lrclib.net", MetadataParser::utf8ToWide(query));
        if (m_requestId.load() != reqId) return;

        if (!json.empty()) {
            considerLrclibObject(json);
            if (commitStrongSynced()) return;
        }
    }

    // Если у трека несколько исполнителей, проверяем /api/get с primaryArtist
    if (!primaryArtist.empty() && primaryArtist != cArtist) {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        if (m_requestId.load() != reqId) return;

        std::string query = "/api/get?track_name=" + urlEncodeUtf8(cTitle) + "&artist_name=" + urlEncodeUtf8(primaryArtist);
        if (durationSec > 0) {
            query += "&duration=" + std::to_string(durationSec);
        }

        std::string json = httpGetUtf8(L"lrclib.net", MetadataParser::utf8ToWide(query));
        if (m_requestId.load() != reqId) return;

        if (!json.empty()) {
            considerLrclibObject(json);
            if (commitStrongSynced()) return;
        }
    }

    // 3. Поиск через https://lrclib.net/api/search с оценкой кандидатов по метаданным
    auto searchLrclib = [&](const std::string& queryPath) -> bool {
        if (m_requestId.load() != reqId) return false;
        std::string sJson = httpGetUtf8(L"lrclib.net", MetadataParser::utf8ToWide(queryPath));
        if (m_requestId.load() != reqId || sJson.empty()) return false;

        auto objects = extractJsonObjectsFromArray(sJson);
        if (objects.empty()) return false;
        for (const auto& obj : objects) {
            considerLrclibObject(obj);
        }
        return commitStrongSynced();
    };

    // Небольшая пауза перед поиском во избежание burst rate-limit
    std::this_thread::sleep_for(std::chrono::milliseconds(40));

    // Сначала точный поиск по имени трека и полному исполнителю
    std::string sPath1 = "/api/search?track_name=" + urlEncodeUtf8(cTitle);
    if (!cArtist.empty()) sPath1 += "&artist_name=" + urlEncodeUtf8(cArtist);
    if (searchLrclib(sPath1)) return;

    // Затем поиск по имени трека и primaryArtist (если отличается)
    if (primaryArtist != cArtist) {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        std::string sPathPrimary = "/api/search?track_name=" + urlEncodeUtf8(cTitle) + "&artist_name=" + urlEncodeUtf8(primaryArtist);
        if (searchLrclib(sPathPrimary)) return;
    }

    // Затем общий поиск по q=...
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    std::string searchQuery = cArtist.empty() ? cTitle : (cArtist + " " + cTitle);
    std::string sPath2 = "/api/search?q=" + urlEncodeUtf8(searchQuery);
    if (searchLrclib(sPath2)) return;
    if (!baseTitle.empty() && baseTitle != cTitle) {
        const auto& searchArtist = primaryArtist.empty() ? cArtist : primaryArtist;
        std::string baseQuery = "/api/search?track_name=" + urlEncodeUtf8(baseTitle);
        if (!searchArtist.empty()) baseQuery += "&artist_name=" + urlEncodeUtf8(searchArtist);
        if (searchLrclib(baseQuery)) return;
    }

    if (m_requestId.load() != reqId) return;

    // Выбираем лучшего кандидата LRCLIB: подходящее караоке имеет приоритет,
    // но при существенном расхождении длительности/версии предпочитаем обычный текст.
    if (commitBestLrclib()) return;

    // 4. Фолбэк на Genius (plain text)
    {
        const auto& geniusTitle = baseTitle.empty() ? cTitle : baseTitle;
        const auto geniusQuery = cArtist.empty() ? geniusTitle : (cArtist + " " + geniusTitle);
        std::wstring browserUA = L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36";
        const std::string gJson = fetchGeniusSearchJson(geniusQuery);
        if (m_requestId.load() != reqId) return;

        if (!gJson.empty()) {
            size_t searchPos = 0;
            std::string songUrl;
            while (searchPos < gJson.size()) {
                size_t nextPos = std::string::npos;
                std::string candidateUrl = extractJsonStringField(gJson, "url", searchPos, &nextPos);
                if (candidateUrl.empty() || nextPos == std::string::npos) break;
                if (candidateUrl.find("genius.com/") != std::string::npos &&
                    candidateUrl.find("-lyrics") != std::string::npos) {
                    songUrl = candidateUrl;
                    break;
                }
                searchPos = nextPos;
            }

            if (!songUrl.empty()) {
                size_t hostPos = songUrl.find("genius.com");
                if (hostPos != std::string::npos) {
                    std::string pagePath = songUrl.substr(hostPos + 10);
                    if (pagePath.empty()) pagePath = "/";
                    std::string html = httpGetUtf8(L"genius.com", MetadataParser::utf8ToWide(pagePath), browserUA);
                    if (m_requestId.load() != reqId) return;
                    if (html.empty()) html = fetchGeniusWithSystemCurl(pagePath, browserUA);
                    if (html.empty()) t_lyricsHttpError = true;
                    if (m_requestId.load() != reqId) return;

                    std::string geniusLyrics = extractGeniusLyricsFromHtml(html);
                    if (!geniusLyrics.empty()) {
                        LyricsResult geniusResult = parseRawLyrics(geniusLyrics, "GENIUS");
                        geniusResult.geniusSongId = extractGeniusSongId(html);
                        commitResult(geniusResult);
                        if (!geniusResult.geniusSongId.empty() &&
                            m_requestId.load() == reqId &&
                            !g_lyricsAbort.load(std::memory_order_relaxed)) {
                            auto anns = fetchGeniusAnnotations(geniusResult.geniusSongId);
                            if (!anns.empty() &&
                                m_requestId.load() == reqId &&
                                !g_lyricsAbort.load(std::memory_order_relaxed)) {
                                geniusResult.annotations = std::move(anns);
                                bindGeniusAnnotations(geniusResult);
                                commitResult(geniusResult);
                            }
                        }
                        return;
                    }
                }
            }
        }
    }

    LyricsResult notFound;
    notFound.status = LyricsStatus::NotFound;
    notFound.sourceBadge = "ТЕКСТ НЕ НАЙДЕН";
    commitResult(notFound);
}
