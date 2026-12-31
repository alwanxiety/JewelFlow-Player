#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#include <wincodec.h>
#include <wrl/client.h>
#include "Metadata.hpp"
#include "CoverFetcher.hpp"
#include "StoragePaths.hpp"
#include <filesystem>
#include <fstream>
#include <vector>
#include <algorithm>
#include <iomanip>
#include <sstream>
#include <cstring>
#include <memory>
#include <cstdio>
#include <cstdint>
#include <cctype>
#include <cwctype>
#include <cmath>
#include <span>
#include <string_view>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

namespace fs = std::filesystem;

#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif

#ifndef GL_TEXTURE_LOD_BIAS
#define GL_TEXTURE_LOD_BIAS 0x8501
#endif

std::wstring MetadataParser::utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return L"";
    int sz = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (sz <= 0) return L"";
    std::wstring res(sz, 0);
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), res.data(), sz);
    return res;
}

std::string MetadataParser::wideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return "";
    int sz = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (sz <= 0) return "";
    std::string res(sz, 0);
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), res.data(), sz, nullptr, nullptr);
    return res;
}

std::wstring MetadataParser::toLowerWide(const std::wstring& str) {
    if (str.empty()) return L"";
    std::wstring res = str;
    CharLowerBuffW(res.data(), static_cast<DWORD>(res.size()));
    return res;
}

static std::string trimString(const std::string& str) {
    const auto isTrimChar = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\0';
    };
    size_t first = 0;
    size_t last = str.size();
    while (first < last && isTrimChar(static_cast<unsigned char>(str[first]))) ++first;
    while (last > first && isTrimChar(static_cast<unsigned char>(str[last - 1]))) --last;
    return str.substr(first, last - first);
}

static std::string sanitizeDashes(const std::string& s) {
    std::string out = s;
    auto replaceAll = [&](const std::string& from, const std::string& to) {
        size_t pos = 0;
        while ((pos = out.find(from, pos)) != std::string::npos) {
            out.replace(pos, from.length(), to);
            pos += to.length();
        }
    };
    replaceAll("\xE2\x80\x94", "-");
    replaceAll("\xE2\x80\x93", "-");
    replaceAll("\xE2\x88\x92", "-");
    return out;
}

void MetadataParser::cleanup(TrackData& track) {
    if (track.badgeTex) {
        glDeleteTextures(1, &track.badgeTex);
        track.badgeTex = 0;
    }
}

static void applyCoverTextureParams(float lodBias = 0.0f) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, lodBias);

    static float s_maxAniso = -1.0f;
    if (s_maxAniso < 0.0f) {
        s_maxAniso = 1.0f;
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &s_maxAniso);
    }
    if (s_maxAniso > 1.0f) {
        glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, (std::min)(s_maxAniso, 16.0f));
    }
}

// Определения ниже — нужны для функций, объявленных в заголовке раньше.
static PreparedCover prepareFallbackCoverPixels(const glm::vec3& accent);

// Общая часть: акцент по уже декодированному изображению.
static bool computeAccentFromDecoded(const unsigned char* img, int w, int h, glm::vec3* outAccent) {
    if (!img || w <= 0 || h <= 0 || !outAccent) return false;

    double r = 0, g = 0, b = 0;
    double weightSum = 0.0;
    double coverage = 0.0, chromaticCoverage = 0.0, luminance = 0.0;
    const int totalPixels = w * h;
    const int step = (totalPixels > 8000) ? (totalPixels / 800) : 1;
    for (int i = 0; i < totalPixels * 4; i += step * 4) {
        const double opacity = img[i + 3] / 255.0;
        if (opacity < 0.10) continue;
        const unsigned char pr = img[i];
        const unsigned char pg = img[i + 1];
        const unsigned char pb = img[i + 2];
        const int maxC = (pr > pg) ? ((pr > pb) ? pr : pb) : ((pg > pb) ? pg : pb);
        const int minC = (pr < pg) ? ((pr < pb) ? pr : pb) : ((pg < pb) ? pg : pb);
        const int sat = maxC - minC;
        coverage += opacity;
        luminance += (0.2126 * pr + 0.7152 * pg + 0.0722 * pb) * opacity;
        if (maxC > 40 && sat > 24) {
            chromaticCoverage += opacity;
            const double wFactor = sat * opacity;
            r += pr * wFactor;
            g += pg * wFactor;
            b += pb * wFactor;
            weightSum += wFactor;
        }
    }

    if (weightSum > 0.0 && chromaticCoverage >= coverage * 0.025) {
        glm::vec3 col(
            static_cast<float>((r / weightSum) / 255.0),
            static_cast<float>((g / weightSum) / 255.0),
            static_cast<float>((b / weightSum) / 255.0)
        );
        const float maxComp = (std::max)({col.r, col.g, col.b});
        if (maxComp > 0.01f && maxComp < 0.75f) {
            col *= (0.82f / maxComp);
        }
        col = glm::clamp(col, glm::vec3(0.15f), glm::vec3(0.98f));
        const auto [low, high] = std::minmax({col.r, col.g, col.b});
        const float chroma = high - low;
        // Only compress vivid colors. Mixing toward gray keeps the cover hue.
        const float soften = glm::smoothstep(0.45f, 0.80f, chroma) * 0.50f;
        const float brightness = glm::dot(col, glm::vec3(0.2126f, 0.7152f, 0.0722f));
        const float gray = std::clamp(brightness + 0.15f, 0.54f, 0.68f);
        *outAccent = glm::mix(col, glm::vec3(gray), soften);
        return true;
    }
    if (coverage > 0.0) {
        const float tone = std::clamp(static_cast<float>(luminance / (coverage * 255.0)), 0.38f, 0.72f);
        *outAccent = glm::vec3(tone);
        return true;
    }
    return false;
}

static PreparedCover prepareDecodedCover(const unsigned char* img, int w, int h,
                                         bool measureAccent, int maxDimension) {
    PreparedCover cover;
    if (!img || w <= 0 || h <= 0) return cover;

    glm::vec3 accent;
    if (measureAccent && computeAccentFromDecoded(img, w, h, &accent)) cover.accent = accent;

    int upW = w, upH = h;
    if (w > maxDimension || h > maxDimension) {
        // Сохраняем пропорции: раньше ширина и высота ограничивались
        // независимо, из-за чего неквадратные обложки растягивались.
        const float scale = static_cast<float>(maxDimension) / std::max(w, h);
        upW = (std::max)(1, static_cast<int>(std::lround(w * scale)));
        upH = (std::max)(1, static_cast<int>(std::lround(h * scale)));
        cover.pixels.resize(static_cast<size_t>(upW) * upH * 4);
        const float scaleX = static_cast<float>(w) / static_cast<float>(upW);
        const float scaleY = static_cast<float>(h) / static_cast<float>(upH);
        for (int y = 0; y < upH; ++y) {
            const float srcY = (static_cast<float>(y) + 0.5f) * scaleY - 0.5f;
            const int y0 = std::clamp(static_cast<int>(std::floor(srcY)), 0, h - 1);
            const int y1 = std::clamp(y0 + 1, 0, h - 1);
            const float fy = srcY - std::floor(srcY);

            for (int x = 0; x < upW; ++x) {
                const float srcX = (static_cast<float>(x) + 0.5f) * scaleX - 0.5f;
                const int x0 = std::clamp(static_cast<int>(std::floor(srcX)), 0, w - 1);
                const int x1 = std::clamp(x0 + 1, 0, w - 1);
                const float fx = srcX - std::floor(srcX);

                const unsigned char* p00 = img + (y0 * w + x0) * 4;
                const unsigned char* p10 = img + (y0 * w + x1) * 4;
                const unsigned char* p01 = img + (y1 * w + x0) * 4;
                const unsigned char* p11 = img + (y1 * w + x1) * 4;

                unsigned char* outPixel = cover.pixels.data() + (y * upW + x) * 4;
                for (int c = 0; c < 4; ++c) {
                    const float top = p00[c] * (1.0f - fx) + p10[c] * fx;
                    const float bot = p01[c] * (1.0f - fx) + p11[c] * fx;
                    const float val = top * (1.0f - fy) + bot * fy;
                    outPixel[c] = static_cast<unsigned char>(std::clamp(val + 0.5f, 0.0f, 255.0f));
                }
            }
        }
    } else {
        cover.pixels.assign(img, img + static_cast<size_t>(w) * h * 4);
    }
    cover.width = upW;
    cover.height = upH;
    cover.sourceWidth = w;
    cover.sourceHeight = h;
    return cover;
}

GLuint MetadataParser::uploadPreparedCover(const PreparedCover& cover) {
    if (cover.pixels.empty()) return 0;
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, cover.width, cover.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, cover.pixels.data());
    glGenerateMipmap(GL_TEXTURE_2D);
    applyCoverTextureParams();

    return tex;
}

GLuint MetadataParser::uploadTextureFromMemory(const unsigned char* data, int size, glm::vec3* outAccent) {
    if (!data || size <= 0) return 0;
    stbi_set_flip_vertically_on_load_thread(true);
    int w = 0, h = 0;
    const std::unique_ptr<unsigned char, decltype(&stbi_image_free)> image(
        stbi_load_from_memory(data, size, &w, &h, nullptr, 4), stbi_image_free);
    const auto cover = prepareDecodedCover(image.get(), w, h, outAccent != nullptr, 1024);
    if (cover.accent) *outAccent = *cover.accent;
    return uploadPreparedCover(cover);
}

GLuint MetadataParser::uploadTextureFromFile(const std::wstring& path, glm::vec3* outAccent) {
    const auto cover = prepareCoverFromFile(path, outAccent != nullptr);
    if (cover.accent) *outAccent = *cover.accent;
    return uploadPreparedCover(cover);
}

static std::unique_ptr<FILE, decltype(&fclose)> openCoverFile(const std::wstring& path) {
    FILE* handle = nullptr;
    _wfopen_s(&handle, path.c_str(), L"rb");
    std::unique_ptr<FILE, decltype(&fclose)> file(handle, fclose);
    if (!file || fseek(file.get(), 0, SEEK_END) != 0) return {nullptr, fclose};
    const long size = ftell(file.get());
    if (size <= 0 || size > 32 * 1024 * 1024 || fseek(file.get(), 0, SEEK_SET) != 0) {
        return {nullptr, fclose};
    }
    return file;
}

bool MetadataParser::getImageDimensions(const std::wstring& path, int* outWidth, int* outHeight) {
    if (!outWidth || !outHeight) return false;
    const auto file = openCoverFile(path);
    if (!file) return false;

    int w = 0, h = 0, channels = 0;
    if (!stbi_info_from_file(file.get(), &w, &h, &channels)) {
        return false;
    }
    if (w <= 0 || h <= 0) return false;
    *outWidth = w;
    *outHeight = h;
    return true;
}

PreparedCover MetadataParser::prepareFallbackCover(const glm::vec3& accent) {
    return prepareFallbackCoverPixels(accent);
}

GLuint MetadataParser::createFallbackCoverTexture(const glm::vec3& accent) {
    return uploadPreparedCover(prepareFallbackCoverPixels(accent));
}

static PreparedCover decodeScaledJpeg(const std::wstring& path, bool measureAccent, int maxDimension) {
    struct Apartment {
        HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    } apartment;
    if (FAILED(apartment.result) && apartment.result != RPC_E_CHANGED_MODE) return {};

    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapSourceTransform> transform;
    UINT originalW = 0, originalH = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&originalW, &originalH)) ||
        std::max(originalW, originalH) / 2 < static_cast<UINT>(maxDimension) ||
        FAILED(frame.As(&transform))) return {};

    const double ratio = static_cast<double>(maxDimension) / std::max(originalW, originalH);
    UINT w = std::max(1u, static_cast<UINT>(std::lround(originalW * ratio)));
    UINT h = std::max(1u, static_cast<UINT>(std::lround(originalH * ratio)));
    const UINT targetW = w, targetH = h;
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    if (FAILED(transform->GetClosestSize(&w, &h)) || w < targetW || h < targetH ||
        (w >= originalW && h >= originalH) ||
        FAILED(transform->GetClosestPixelFormat(&format)) || format != GUID_WICPixelFormat24bppBGR) return {};

    const size_t byteCount = static_cast<size_t>(w) * h * 4;
    if (byteCount > UINT_MAX) return {};
    std::vector<unsigned char> decoded(byteCount);
    if (FAILED(transform->CopyPixels(nullptr, w, h, &format, WICBitmapTransformRotate0,
                                     w * 4, static_cast<UINT>(decoded.size()), decoded.data()))) return {};
    for (UINT y = 0; y < h; ++y) {
        auto* row = decoded.data() + static_cast<size_t>(y) * w * 4;
        for (UINT x = w; x-- > 0;) {
            const auto b = row[x * 3], g = row[x * 3 + 1], r = row[x * 3 + 2];
            row[x * 4] = r;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = b;
            row[x * 4 + 3] = 255;
        }
    }
    for (UINT y = 0; y < h / 2; ++y) {
        auto* top = decoded.data() + static_cast<size_t>(y) * w * 4;
        auto* bottom = decoded.data() + static_cast<size_t>(h - 1 - y) * w * 4;
        std::swap_ranges(top, top + w * 4, bottom);
    }
    auto cover = prepareDecodedCover(decoded.data(), static_cast<int>(w), static_cast<int>(h), measureAccent, maxDimension);
    cover.sourceWidth = static_cast<int>(originalW);
    cover.sourceHeight = static_cast<int>(originalH);
    return cover;
}

PreparedCover MetadataParser::prepareCoverFromFile(const std::wstring& path, bool measureAccent, int maxDimension) {
    const auto file = openCoverFile(path);
    if (!file) return {};

    const int first = fgetc(file.get()), second = fgetc(file.get());
    if (first == 0xff && second == 0xd8) {
        int width = 0, height = 0;
        rewind(file.get());
        if (stbi_info_from_file(file.get(), &width, &height, nullptr) &&
            std::max(width, height) / 2 >= maxDimension) {
            auto cover = decodeScaledJpeg(path, measureAccent, maxDimension);
            if (!cover.pixels.empty()) return cover;
        }
    }
    rewind(file.get());
    stbi_set_flip_vertically_on_load_thread(true);
    int w = 0, h = 0;
    const std::unique_ptr<unsigned char, decltype(&stbi_image_free)> image(
        stbi_load_from_file(file.get(), &w, &h, nullptr, 4), stbi_image_free);
    return prepareDecodedCover(image.get(), w, h, measureAccent, maxDimension);
}

static std::string decodeRawStringWithEncoding(const uint8_t* payload, size_t len, uint8_t encoding, bool sanitize = true) {
    if (!payload || len == 0) return "";
    if (encoding == 0) {
        int wlen = MultiByteToWideChar(1251, 0, reinterpret_cast<const char*>(payload), static_cast<int>(len), nullptr, 0);
        if (wlen <= 0) return "";
        std::wstring wstr(wlen, 0);
        MultiByteToWideChar(1251, 0, reinterpret_cast<const char*>(payload), static_cast<int>(len), wstr.data(), wlen);
        if (!wstr.empty() && wstr.back() == L'\0') wstr.pop_back();
        std::string res = trimString(MetadataParser::wideToUtf8(wstr));
        return sanitize ? sanitizeDashes(res) : res;
    } else if (encoding == 1 || encoding == 2) {
        if (len < 2) return "";
        bool bigEndian = (encoding == 2);
        size_t offset = 0;
        if (encoding == 1) {
            if (payload[0] == 0xFE && payload[1] == 0xFF) {
                bigEndian = true;
                offset = 2;
            } else if (payload[0] == 0xFF && payload[1] == 0xFE) {
                bigEndian = false;
                offset = 2;
            }
        }
        size_t charCount = (len - offset) / 2;
        std::wstring wstr;
        wstr.reserve(charCount);
        for (size_t i = 0; i < charCount; ++i) {
            uint8_t b0 = payload[offset + i * 2];
            uint8_t b1 = payload[offset + i * 2 + 1];
            wchar_t ch = bigEndian ? static_cast<wchar_t>((b0 << 8) | b1)
                                   : static_cast<wchar_t>((b1 << 8) | b0);
            if (ch == L'\0') break;
            wstr.push_back(ch);
        }
        std::string res = trimString(MetadataParser::wideToUtf8(wstr));
        return sanitize ? sanitizeDashes(res) : res;
    } else if (encoding == 3) {
        std::string s(reinterpret_cast<const char*>(payload), len);
        auto nullPos = s.find('\0');
        if (nullPos != std::string::npos) s.resize(nullPos);
        std::string res = trimString(s);
        return sanitize ? sanitizeDashes(res) : res;
    }
    return "";
}

static std::string decodeId3Text(const uint8_t* data, size_t size) {
    if (!data || size < 2) return "";
    return decodeRawStringWithEncoding(data + 1, size - 1, data[0], true);
}

// Декодирование встроенного текста песни из фрейма USLT / SYLT / ULT
static std::string decodeId3Lyrics(const uint8_t* payload, size_t size) {
    if (!payload || size < 5) return "";
    uint8_t enc = payload[0];
    size_t offset = 4; // 1 байт кодировки + 3 байта языка (например "eng", "rus")

    if (enc == 1 || enc == 2) {
        while (offset + 1 < size) {
            if (payload[offset] == 0 && payload[offset + 1] == 0) {
                offset += 2;
                break;
            }
            offset += 2;
        }
    } else {
        while (offset < size) {
            if (payload[offset] == 0) {
                offset += 1;
                break;
            }
            offset++;
        }
    }

    if (offset >= size) return "";
    return decodeRawStringWithEncoding(payload + offset, size - offset, enc, false);
}

static std::string decodeId3Sylt(const uint8_t* payload, size_t size) {
    if (!payload || size < 7) return "";
    const uint8_t enc = payload[0];
    const uint8_t timestampFormat = payload[4];
    if (timestampFormat != 2) return ""; // only millisecond timestamps are convertible here
    size_t offset = 6;
    auto skipTerminated = [&]() {
        if (enc == 1 || enc == 2) {
            while (offset + 1 < size) {
                if (payload[offset] == 0 && payload[offset + 1] == 0) { offset += 2; return; }
                offset += 2;
            }
            offset = size;
        } else {
            while (offset < size) {
                if (payload[offset++] == 0) return;
            }
        }
    };
    skipTerminated(); // content descriptor
    std::string out;
    while (offset < size) {
        const size_t textStart = offset;
        skipTerminated();
        if (textStart >= size || offset > size) break;
        const size_t textLen = offset - textStart;
        std::string text = decodeRawStringWithEncoding(payload + textStart, textLen, enc, false);
        if (offset + 4 > size) break;
        const uint32_t ms = (static_cast<uint32_t>(payload[offset]) << 24) |
                            (static_cast<uint32_t>(payload[offset + 1]) << 16) |
                            (static_cast<uint32_t>(payload[offset + 2]) << 8) |
                             static_cast<uint32_t>(payload[offset + 3]);
        offset += 4;
        if (text.empty()) continue;
        const uint32_t totalSeconds = ms / 1000u;
        char stamp[32];
        std::snprintf(stamp, sizeof(stamp), "[%02u:%02u.%02u]",
                      static_cast<unsigned>(totalSeconds / 60u),
                      static_cast<unsigned>(totalSeconds % 60u),
                      static_cast<unsigned>((ms % 1000u) / 10u));
        out += stamp;
        out += text;
        out.push_back('\n');
    }
    return out;
}

static uint32_t readSyncSafe32(const uint8_t* b) {
    return ((b[0] & 0x7F) << 21) | ((b[1] & 0x7F) << 14) | ((b[2] & 0x7F) << 7) | (b[3] & 0x7F);
}

static uint32_t readBE32(const uint8_t* b) {
    return (static_cast<uint32_t>(b[0]) << 24) |
           (static_cast<uint32_t>(b[1]) << 16) |
           (static_cast<uint32_t>(b[2]) << 8)  |
            static_cast<uint32_t>(b[3]);
}

static uint32_t readLE32(const uint8_t* b) {
    return static_cast<uint32_t>(b[0]) |
          (static_cast<uint32_t>(b[1]) << 8) |
          (static_cast<uint32_t>(b[2]) << 16) |
          (static_cast<uint32_t>(b[3]) << 24);
}

// ---------------------------------------------------------------------------
// ID3v2.2 / v2.3 / v2.4
// ---------------------------------------------------------------------------
static void offerCoverPicture(uint32_t pictureType, const uint8_t* bytes, size_t length,
                              std::vector<uint8_t>* cover, bool& coverIsFront) {
    if (!cover || !bytes || length == 0) return;
    if (pictureType == 3) {
        cover->assign(bytes, bytes + length);
        coverIsFront = true;
    } else if (cover->empty() && !coverIsFront) {
        cover->assign(bytes, bytes + length);
    }
}

static void parseId3TagData(const uint8_t* data, size_t tagSize, uint8_t version, uint8_t flags,
                            TrackData& track, std::vector<uint8_t>* coverOut, bool& coverIsFront) {
    const bool v22 = (version == 2);
    bool hasUslt = false;
    const size_t frameHeaderSize = v22 ? 6 : 10;

    size_t pos = 0;
    if (version >= 3 && (flags & 0x40) && tagSize >= 4) {
        const uint32_t extSize = (version == 4) ? readSyncSafe32(data) : readBE32(data);
        pos += (version == 4) ? extSize : (extSize + 4);
    }
    if (pos >= tagSize) return;

    while (pos + frameHeaderSize <= tagSize) {
        if (data[pos] == 0) break;

        char frameId[5] = {0};
        frameId[0] = static_cast<char>(data[pos]);
        frameId[1] = static_cast<char>(data[pos + 1]);
        frameId[2] = static_cast<char>(data[pos + 2]);
        if (!v22) frameId[3] = static_cast<char>(data[pos + 3]);

        uint32_t frameSize = 0;
        if (v22) {
            frameSize = (static_cast<uint32_t>(data[pos + 3]) << 16) |
                        (static_cast<uint32_t>(data[pos + 4]) << 8) |
                         static_cast<uint32_t>(data[pos + 5]);
        } else if (version == 4) {
            frameSize = readSyncSafe32(data + pos + 4);
        } else {
            frameSize = readBE32(data + pos + 4);
        }
        pos += frameHeaderSize;

        if (frameSize == 0 || pos + frameSize > tagSize) break;
        const uint8_t* fData = data + pos;

        std::string key = frameId;
        if (v22) {
            if (key == "TT2") key = "TIT2";
            else if (key == "TP1") key = "TPE1";
            else if (key == "TAL") key = "TALB";
            else if (key == "ULT") key = "USLT";
        }

        if (key == "TIT2") {
            std::string val = decodeId3Text(fData, frameSize);
            if (!val.empty()) track.title = val;
        } else if (key == "TPE1") {
            std::string val = decodeId3Text(fData, frameSize);
            if (!val.empty()) track.artist = val;
        } else if (key == "TALB") {
            std::string val = decodeId3Text(fData, frameSize);
            if (!val.empty()) track.album = val;
        } else if (key == "USLT") {
            std::string lyr = decodeId3Lyrics(fData, frameSize);
            if (!lyr.empty()) {
                track.embeddedLyrics = std::move(lyr);
                hasUslt = true;
            }
        } else if (key == "SYLT") {
            if (!hasUslt) {
                std::string lyr = decodeId3Sylt(fData, frameSize);
                if (!lyr.empty()) track.embeddedLyrics = std::move(lyr);
            }
        } else if ((key == "APIC" || (v22 && key == "PIC")) && coverOut && frameSize > 16 && !coverIsFront) {
            const bool isPic = (key == "PIC");
            const uint8_t enc = fData[0];
            size_t idx = isPic ? 5 : 1; // PIC: enc(1)+format(3)+type(1)
            uint8_t pictureType = 0;

            if (isPic) {
                pictureType = fData[4];
            } else {
                while (idx < frameSize && fData[idx] != 0) idx++; // MIME
                idx++;
                if (idx < frameSize) pictureType = fData[idx++]; // picture type
            }

            if (idx < frameSize) {
                if (enc == 1 || enc == 2) {
                    while (idx + 1 < frameSize && !(fData[idx] == 0 && fData[idx + 1] == 0)) idx += 2;
                    idx += 2;
                } else {
                    while (idx < frameSize && fData[idx] != 0) idx++;
                    idx++;
                }
                if (idx < frameSize) {
                    offerCoverPicture(pictureType, fData + idx, frameSize - idx, coverOut, coverIsFront);
                }
            }
        }

        pos += frameSize;
    }
}

// ---------------------------------------------------------------------------
// FLAC (Vorbis comments + PICTURE)
// ---------------------------------------------------------------------------
static void readFlacPicture(std::span<const uint8_t> block, std::vector<uint8_t>& cover, bool& coverIsFront) {
    if (block.size() < 32) return;
    const uint32_t pictureType = readBE32(block.data());
    const uint32_t mime = readBE32(block.data() + 4);
    if (mime > block.size() - 8) return;
    block = block.subspan(8 + mime);
    if (block.size() < 24) return;
    const uint32_t description = readBE32(block.data());
    if (description > block.size() - 24) return;
    block = block.subspan(20 + description);
    const uint32_t length = readBE32(block.data());
    if (length > 0 && length <= block.size() - 4) {
        offerCoverPicture(pictureType, block.data() + 4, length, &cover, coverIsFront);
    }
}

static void readVorbisComments(std::span<const uint8_t> data, TrackData& track, std::vector<uint8_t>* cover, bool& coverIsFront) {
    if (data.size() < 8) return;
    const uint32_t vendor = readLE32(data.data());
    if (vendor > data.size() - 8) return;
    data = data.subspan(4 + vendor);
    const uint32_t count = readLE32(data.data());
    data = data.subspan(4);
    for (uint32_t i = 0; i < count && data.size() >= 4; ++i) {
        const uint32_t length = readLE32(data.data());
        data = data.subspan(4);
        if (length > data.size()) break;
        const std::string_view comment(reinterpret_cast<const char*>(data.data()), length);
        data = data.subspan(length);
        const auto equal = comment.find('=');
        if (equal == std::string_view::npos) continue;
        std::string key(comment.substr(0, equal));
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
        if (key == "METADATA_BLOCK_PICTURE" && (!cover || coverIsFront)) continue;
        const std::string value = trimString(std::string(comment.substr(equal + 1)));
        if (value.empty()) continue;
        if (key == "TITLE") track.title = sanitizeDashes(value);
        else if (key == "ARTIST") track.artist = sanitizeDashes(value);
        else if (key == "ALBUM") track.album = sanitizeDashes(value);
        else if (key == "LYRICS" || key == "UNSYNCEDLYRICS") track.embeddedLyrics = value;
        else if (key == "METADATA_BLOCK_PICTURE" && cover) {
            const auto encodedSize = static_cast<DWORD>(value.size());
            DWORD length = 0;
            if (CryptStringToBinaryA(value.data(), encodedSize, CRYPT_STRING_BASE64, nullptr, &length, nullptr, nullptr)) {
                std::vector<uint8_t> picture(length);
                if (CryptStringToBinaryA(value.data(), encodedSize, CRYPT_STRING_BASE64, picture.data(), &length, nullptr, nullptr)) {
                    readFlacPicture(std::span(picture).first(length), *cover, coverIsFront);
                }
            }
        }
    }
}

static void parseFlacTags(std::ifstream& file, TrackData& track, std::vector<uint8_t>* coverOut, bool& coverIsFront) {
    file.seekg(4, std::ios::beg);
    bool isLast = false;
    while (!isLast && file.good()) {
        uint8_t bh[4] = {0};
        if (!file.read(reinterpret_cast<char*>(bh), 4)) break;
        isLast = (bh[0] & 0x80) != 0;
        const uint8_t blockType = bh[0] & 0x7F;
        const uint32_t blockLen = (static_cast<uint32_t>(bh[1]) << 16) |
                                  (static_cast<uint32_t>(bh[2]) << 8)  |
                                   static_cast<uint32_t>(bh[3]);

        if (blockLen == 0 || blockLen > 16 * 1024 * 1024) {
            file.seekg(blockLen, std::ios::cur);
            continue;
        }

        if (blockType == 4 || (blockType == 6 && coverOut && !coverIsFront)) {
            std::vector<uint8_t> buf(blockLen);
            if (file.read(reinterpret_cast<char*>(buf.data()), blockLen)) {
                if (blockType == 4) readVorbisComments(buf, track, coverOut, coverIsFront);
                else readFlacPicture(buf, *coverOut, coverIsFront);
            }
        } else {
            file.seekg(blockLen, std::ios::cur);
        }
    }
}

// ---------------------------------------------------------------------------
// OGG Vorbis comments
// ---------------------------------------------------------------------------
static void parseOggVorbisTags(std::ifstream& file, TrackData& track, std::vector<uint8_t>* cover, bool& coverIsFront) {
    file.clear();
    file.seekg(0, std::ios::beg);
    std::vector<uint8_t> packet;
    bool identificationRead = false;
    uint32_t streamSerial = 0;
    uint8_t header[27];
    while (file.read(reinterpret_cast<char*>(header), sizeof(header))) {
        if (std::memcmp(header, "OggS", 4) != 0 || header[4] != 0) return;
        const auto serial = readLE32(header + 14);
        if (!identificationRead && packet.empty()) streamSerial = serial;
        uint8_t sizes[255];
        if (!file.read(reinterpret_cast<char*>(sizes), header[26])) return;
        for (size_t i = 0; i < header[26]; ++i) {
            const size_t bytes = sizes[i];
            if (serial != streamSerial) {
                file.seekg(static_cast<std::streamoff>(bytes), std::ios::cur);
                continue;
            }
            const size_t offset = packet.size();
            if (offset + bytes > 32U * 1024 * 1024) return;
            packet.resize(offset + bytes);
            if (bytes && !file.read(reinterpret_cast<char*>(packet.data() + offset), bytes)) return;
            if (bytes == 255) continue;

            if (packet.size() < 7 || std::memcmp(packet.data() + 1, "vorbis", 6) != 0) return;
            if (identificationRead) {
                if (packet[0] == 3) readVorbisComments(std::span(packet).subspan(7), track, cover, coverIsFront);
                return;
            }
            if (packet[0] != 1) return;
            identificationRead = true;
            packet.clear();
        }
    }
}

// ---------------------------------------------------------------------------
// WAV RIFF LIST/INFO
// ---------------------------------------------------------------------------
static void parseWavInfoTags(std::ifstream& file, TrackData& track) {
    file.clear();
    file.seekg(0, std::ios::end);
    const auto fileSize = file.tellg();
    if (fileSize < 12) return;
    file.seekg(0, std::ios::beg);

    uint8_t riff[12];
    if (!file.read(reinterpret_cast<char*>(riff), sizeof(riff)) ||
        std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) return;
    const auto end = std::min<uint64_t>(static_cast<uint64_t>(fileSize), 8ull + readLE32(riff + 4));

    for (uint64_t offset = 12; offset + 8 <= end;) {
        uint8_t chunk[8];
        file.seekg(static_cast<std::streamoff>(offset));
        if (!file.read(reinterpret_cast<char*>(chunk), sizeof(chunk))) return;
        const uint64_t size = readLE32(chunk + 4);
        const uint64_t data = offset + sizeof(chunk);
        if (size > end - data) return;
        offset = data + size + (size & 1);
        if (size < 4 || std::memcmp(chunk, "LIST", 4) != 0) continue;

        char kind[4];
        if (!file.read(kind, sizeof(kind))) return;
        if (std::memcmp(kind, "INFO", 4) != 0) continue;
        const uint64_t listEnd = data + size;
        for (uint64_t field = data + sizeof(kind); field + 8 <= listEnd;) {
            file.seekg(static_cast<std::streamoff>(field));
            if (!file.read(reinterpret_cast<char*>(chunk), sizeof(chunk))) return;
            const uint64_t fieldSize = readLE32(chunk + 4);
            field += sizeof(chunk);
            if (fieldSize > listEnd - field) return;
            std::string* target = nullptr;
            if (std::memcmp(chunk, "INAM", 4) == 0) target = &track.title;
            else if (std::memcmp(chunk, "IART", 4) == 0) target = &track.artist;
            else if (std::memcmp(chunk, "IPRD", 4) == 0) target = &track.album;
            if (target && fieldSize > 0 && fieldSize <= 2 * 1024 * 1024) {
                std::string value(static_cast<size_t>(fieldSize), '\0');
                if (!file.read(value.data(), static_cast<std::streamsize>(fieldSize))) return;
                while (!value.empty() && (value.back() == '\0' || value.back() == ' ')) value.pop_back();
                if (!value.empty()) *target = sanitizeDashes(value);
            }
            field += fieldSize + (fieldSize & 1);
        }
        return;
    }
}

// ---------------------------------------------------------------------------
// Диспетчер по формату контейнера
// ---------------------------------------------------------------------------
template <typename Visit>
static void scanMp4Atoms(std::ifstream& file, uint64_t begin, uint64_t end, Visit visit) {
    while (begin <= end && end - begin >= 8) {
        uint8_t header[16];
        file.clear();
        file.seekg(static_cast<std::streamoff>(begin));
        if (!file.read(reinterpret_cast<char*>(header), 8)) return;
        uint64_t size = readBE32(header);
        uint64_t headerSize = 8;
        if (size == 1) {
            if (end - begin < sizeof(header) || !file.read(reinterpret_cast<char*>(header + 8), 8)) return;
            size = (static_cast<uint64_t>(readBE32(header + 8)) << 32) | readBE32(header + 12);
            headerSize = sizeof(header);
        } else if (size == 0) {
            size = end - begin;
        }
        if (size < headerSize || size > end - begin) return;
        const std::string_view type(reinterpret_cast<const char*>(header + 4), 4);
        visit(type, begin + headerSize, begin + size);
        begin += size;
    }
}

static void parseMp4Tags(std::ifstream& file, uint64_t length, TrackData& track, std::vector<uint8_t>* cover) {
    std::string albumArtist;
    bool hasArtist = false;
    auto readMetadata = [&](uint64_t begin, uint64_t end) {
        if (end - begin < 4) return;
        scanMp4Atoms(file, begin + 4, end, [&](std::string_view type, uint64_t start, uint64_t finish) {
            if (type != "ilst") return;
            scanMp4Atoms(file, start, finish, [&](std::string_view name, uint64_t item, uint64_t itemEnd) {
                std::string* text = nullptr;
                if (name == "\xA9" "nam") text = &track.title;
                else if (name == "\xA9" "ART") text = &track.artist;
                else if (name == "aART") text = &albumArtist;
                else if (name == "\xA9" "alb") text = &track.album;
                else if (name == "\xA9" "lyr") text = &track.embeddedLyrics;
                if (!text && (!cover || name != "covr")) return;

                scanMp4Atoms(file, item, itemEnd, [&](std::string_view dataType, uint64_t data, uint64_t dataEnd) {
                    if (dataType != "data" || dataEnd - data <= 8) return;
                    const auto count = static_cast<size_t>(dataEnd - data - 8);
                    if (count > (text ? 2U : 20U) * 1024 * 1024) return;
                    file.seekg(static_cast<std::streamoff>(data));
                    uint8_t info[8];
                    if (!file.read(reinterpret_cast<char*>(info), sizeof(info))) return;
                    const uint32_t format = readBE32(info) & 0x00FFFFFF;
                    if (text && format == 1) {
                        std::string value(count, '\0');
                        if (file.read(value.data(), static_cast<std::streamsize>(count))) {
                            *text = std::move(value);
                            hasArtist |= text == &track.artist;
                        }
                    } else if (!text && cover && cover->empty() && (format == 13 || format == 14)) {
                        cover->resize(count);
                        if (!file.read(reinterpret_cast<char*>(cover->data()), static_cast<std::streamsize>(count))) {
                            cover->clear();
                        }
                    }
                });
            });
        });
    };
    scanMp4Atoms(file, 0, length, [&](std::string_view type, uint64_t begin, uint64_t end) {
        if (type != "moov") return;
        scanMp4Atoms(file, begin, end, [&](std::string_view child, uint64_t start, uint64_t finish) {
            if (child == "meta") readMetadata(start, finish);
            if (child != "udta") return;
            scanMp4Atoms(file, start, finish, [&](std::string_view userTag, uint64_t tagStart, uint64_t tagEnd) {
                if (userTag == "meta") readMetadata(tagStart, tagEnd);
            });
        });
    });
    if (!hasArtist && !albumArtist.empty()) track.artist = std::move(albumArtist);
}

static void parseAudioTagsAndCover(const fs::path& path, TrackData& track, std::vector<uint8_t>* coverOut) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) return;

    uint8_t header[12] = {0};
    file.read(reinterpret_cast<char*>(header), sizeof(header));
    const std::streamsize got = file.gcount();

    bool coverIsFront = false;
    if (got >= 3 && std::memcmp(header, "ID3", 3) == 0) {
        const uint8_t version = header[3];
        const uint8_t flags = header[5];
        const uint32_t tagSize = readSyncSafe32(header + 6);
        if (tagSize == 0 || tagSize >= 16 * 1024 * 1024) return;
        std::vector<uint8_t> tagData(tagSize);
        file.clear();
        file.seekg(10, std::ios::beg); // тело ID3-тега начинается сразу после 10-байтового заголовка
        if (!file.read(reinterpret_cast<char*>(tagData.data()), tagSize)) return;
        parseId3TagData(tagData.data(), tagSize, version, flags, track, coverOut, coverIsFront);
        return;
    }

    if (got >= 4 && std::memcmp(header, "fLaC", 4) == 0) {
        parseFlacTags(file, track, coverOut, coverIsFront);
        return;
    }

    if (got >= 4 && std::memcmp(header, "OggS", 4) == 0) {
        parseOggVorbisTags(file, track, coverOut, coverIsFront);
        return;
    }

    if (got >= 4 && std::memcmp(header, "RIFF", 4) == 0) {
        parseWavInfoTags(file, track);
        return;
    }
    if (MetadataParser::toLowerWide(path.extension().wstring()) == L".m4a") {
        std::error_code error;
        const auto length = fs::file_size(path, error);
        if (!error) parseMp4Tags(file, length, track, coverOut);
    }
}

PreparedCover MetadataParser::rasterizeCoverBadge(const std::wstring& artist, const std::wstring& title) {
    // 2x суперсэмплирование (1024x336) для кристально чёткого текста названия и исполнителя без мыла
    const int W = 1024, H = 336;
    std::vector<unsigned char> coverage(W * H);
    BITMAPINFO bmi = {0};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = W;
    bmi.bmiHeader.biHeight = -H;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* textBits = nullptr;
    HDC screenDC = GetDC(nullptr);
    HDC memDC = CreateCompatibleDC(screenDC);
    HBITMAP hBmp = CreateDIBSection(memDC, &bmi, DIB_RGB_COLORS, &textBits, nullptr, 0);
    if (!memDC || !hBmp || !textBits) {
        if (hBmp) DeleteObject(hBmp);
        if (memDC) DeleteDC(memDC);
        if (screenDC) ReleaseDC(nullptr, screenDC);
        return {};
    }
    HGDIOBJ oldBmp = SelectObject(memDC, hBmp);

    HBRUSH blackBrush = CreateSolidBrush(RGB(0, 0, 0));
    RECT fullRect = {0, 0, W, H};
    FillRect(memDC, &fullRect, blackBrush);
    DeleteObject(blackBrush);

    SetBkMode(memDC, TRANSPARENT);
    SetTextColor(memDC, RGB(255, 255, 255));

    LOGFONTW lfTitle = {0};
    lfTitle.lfHeight = 80;
    lfTitle.lfWeight = FW_EXTRABOLD;
    lfTitle.lfQuality = ANTIALIASED_QUALITY;
    wcscpy_s(lfTitle.lfFaceName, L"Segoe UI");

    HFONT hFontTitle = CreateFontIndirectW(&lfTitle);
    HGDIOBJ oldFont = SelectObject(memDC, hFontTitle);

    RECT trcTitle = {56, 68, W - 56, 172};
    DrawTextW(memDC, title.c_str(), -1, &trcTitle, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    LOGFONTW lfArtist = {0};
    lfArtist.lfHeight = 52;
    lfArtist.lfWeight = FW_SEMIBOLD;
    lfArtist.lfQuality = ANTIALIASED_QUALITY;
    wcscpy_s(lfArtist.lfFaceName, L"Segoe UI");

    HFONT hFontArtist = CreateFontIndirectW(&lfArtist);
    SelectObject(memDC, hFontArtist);

    RECT trcArtist = {56, 176, W - 56, 256};
    DrawTextW(memDC, artist.c_str(), -1, &trcArtist, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    GdiFlush();

    const auto* mask = static_cast<const unsigned char*>(textBits);
    for (int y = 0; y < H; ++y) {
        const auto* row = mask + (H - 1 - y) * W * 4;
        for (int x = 0; x < W; ++x) coverage[y * W + x] = row[x * 4 + 1];
    }

    SelectObject(memDC, oldFont);
    DeleteObject(hFontTitle);
    DeleteObject(hFontArtist);
    SelectObject(memDC, oldBmp);
    DeleteObject(hBmp);
    DeleteDC(memDC);
    ReleaseDC(nullptr, screenDC);

    return {std::move(coverage), W, H};
}

GLuint MetadataParser::uploadCoverBadge(const PreparedCover& badge) {
    if (badge.pixels.empty()) return 0;
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, badge.width, badge.height, 0, GL_RED, GL_UNSIGNED_BYTE, badge.pixels.data());
    glGenerateMipmap(GL_TEXTURE_2D);
    applyCoverTextureParams(-0.35f);
    return tex;
}

static PreparedCover prepareFallbackCoverPixels(const glm::vec3& accent) {
    const int S = 256;
    std::vector<unsigned char> img(static_cast<size_t>(S) * S * 4);
    constexpr int kSamples = 3;
    const float ar = accent.r * 255.0f;
    const float ag = accent.g * 255.0f;
    const float ab = accent.b * 255.0f;
    const float lum = std::clamp(0.299f * accent.r + 0.587f * accent.g + 0.114f * accent.b, 0.0f, 1.0f);
    const float accentLift = 0.72f + 0.28f * lum;
    const float diskRadius = 86.0f;
    const float labelRadius = 31.0f;
    const float holeRadius = 10.0f;
    const float lightAngle = -2.28f;

    const auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
    const auto clamp01 = [](float v) { return std::clamp(v, 0.0f, 1.0f); };
    const auto smooth = [&](float edge0, float edge1, float v) {
        const float t = clamp01((v - edge0) / (edge1 - edge0));
        return t * t * (3.0f - 2.0f * t);
    };

    for (int y = 0; y < S; ++y) {
        for (int x = 0; x < S; ++x) {
            float accR = 0.0f, accG = 0.0f, accB = 0.0f;
            for (int sy = 0; sy < kSamples; ++sy) {
                for (int sx = 0; sx < kSamples; ++sx) {
                    const float px = static_cast<float>(x) + (static_cast<float>(sx) + 0.5f) / kSamples;
                    const float py = static_cast<float>(y) + (static_cast<float>(sy) + 0.5f) / kSamples;
                    const float nx = px / S;
                    const float ny = py / S;

                    // Матовая коробка: глубокий графитовый градиент с мягким акцентным отсветом.
                    const float bgT = clamp01(0.18f + ny * 0.66f + (1.0f - nx) * 0.16f);
                    float r = lerp(19.0f, 34.0f, bgT);
                    float g = lerp(22.0f, 39.0f, bgT);
                    float b = lerp(30.0f, 52.0f, bgT);
                    const float glowDx = nx - 0.24f;
                    const float glowDy = ny - 0.18f;
                    const float glow = std::exp(-(glowDx * glowDx * 7.5f + glowDy * glowDy * 6.5f));
                    r += ar * 0.085f * glow;
                    g += ag * 0.085f * glow;
                    b += ab * 0.085f * glow;

                    const float dx = px - 128.0f;
                    const float dy = py - 128.0f;
                    const float radius = std::sqrt(dx * dx + dy * dy);

                    if (radius < diskRadius + 1.2f) {
                        const float edgeAlpha = 1.0f - smooth(diskRadius - 0.6f, diskRadius + 1.0f, radius);
                        const float theta = std::atan2(dy, dx);
                        const float lightSide = 0.5f + 0.5f * std::cos(theta - lightAngle);
                        const float shade = clamp01(1.0f - 0.38f * (dx * 0.42f + dy * 0.58f) / diskRadius);
                        float dr = ar * accentLift * (0.58f + 0.46f * shade);
                        float dg = ag * accentLift * (0.58f + 0.46f * shade);
                        float db = ab * accentLift * (0.58f + 0.46f * shade);
                        // Лёгкий тёплый/холодный сдвиг для живости.
                        dr += 16.0f * lightSide;
                        dg += 15.0f * lightSide;
                        db += 20.0f * lightSide;

                        // Дорожки: тонкие концентрические кольца на рабочей поверхности.
                        const float grooveBand = smooth(labelRadius + 2.0f, labelRadius + 7.0f, radius) *
                                                 (1.0f - smooth(diskRadius - 6.0f, diskRadius - 1.0f, radius));
                        const float groove = std::sin((radius - labelRadius) * 2.35f) * grooveBand;
                        dr -= groove * 5.5f;
                        dg -= groove * 5.5f;
                        db -= groove * 5.5f;

                        // Мягкие радужные блики: два широких сектора + узкий глянцевый лепесток.
                        const float sheenA = 0.5f + 0.5f * std::cos(theta * 2.0f - 0.75f);
                        const float sheenB = 0.5f + 0.5f * std::cos(theta * 3.0f + 1.1f);
                        const float ringMask = grooveBand * (0.35f + 0.65f * smooth(labelRadius + 4.0f, diskRadius - 6.0f, radius) *
                                                              (1.0f - smooth(diskRadius - 8.0f, diskRadius, radius)));
                        const float sheen = (std::pow(sheenA, 2.4f) * 0.75f + std::pow(sheenB, 3.0f) * 0.45f) * ringMask;
                        dr += (46.0f + ar * 0.18f) * sheen;
                        dg += (44.0f + ag * 0.18f) * sheen;
                        db += (54.0f + ab * 0.18f) * sheen;

                        const float gloss = std::pow(std::max(0.0f, std::cos(theta - lightAngle)), 10.0f) *
                                            grooveBand * 0.55f;
                        dr += 70.0f * gloss;
                        dg += 70.0f * gloss;
                        db += 78.0f * gloss;

                        // Центральная этикетка/ступица.
                        if (radius < labelRadius + 1.4f) {
                            const float labBlend = 1.0f - smooth(labelRadius - 0.8f, labelRadius + 1.4f, radius);
                            const float hubShade = 0.58f + 0.30f * lightSide;
                            const float lr = std::min(255.0f, ar * 0.62f + 62.0f) * hubShade;
                            const float lg = std::min(255.0f, ag * 0.62f + 62.0f) * hubShade;
                            const float lb = std::min(255.0f, ab * 0.62f + 68.0f) * hubShade;
                            dr = lerp(dr, lr, labBlend);
                            dg = lerp(dg, lg, labBlend);
                            db = lerp(db, lb, labBlend);
                            const float labRing = (1.0f - smooth(0.0f, 1.5f, std::abs(radius - labelRadius + 2.0f))) * 0.45f;
                            dr = lerp(dr, dr * 0.55f + 10.0f, labRing);
                            dg = lerp(dg, dg * 0.55f + 10.0f, labRing);
                            db = lerp(db, db * 0.55f + 12.0f, labRing);
                        }

                        // Внешний кант диска: светлый сверху-слева, тёмный снизу-справа.
                        const float rimBand = smooth(diskRadius - 2.2f, diskRadius - 1.2f, radius) * edgeAlpha;
                        const float rimLight = 0.5f + 0.5f * std::cos(theta - lightAngle);
                        dr = lerp(dr, lerp(24.0f, 225.0f, rimLight), rimBand * 0.55f);
                        dg = lerp(dg, lerp(27.0f, 230.0f, rimLight), rimBand * 0.55f);
                        db = lerp(db, lerp(36.0f, 240.0f, rimLight), rimBand * 0.55f);

                        // Центральное отверстие.
                        if (radius < holeRadius + 1.2f) {
                            const float holeBlend = 1.0f - smooth(holeRadius - 0.7f, holeRadius + 1.0f, radius);
                            const float hr = 12.0f + 6.0f * lightSide;
                            const float hg = 14.0f + 6.0f * lightSide;
                            const float hb = 20.0f + 8.0f * lightSide;
                            dr = lerp(dr, hr, holeBlend);
                            dg = lerp(dg, hg, holeBlend);
                            db = lerp(db, hb, holeBlend);
                            const float holeRing = (1.0f - smooth(0.0f, 1.5f, std::abs(radius - holeRadius - 0.5f))) * 0.55f;
                            dr = lerp(dr, 20.0f, holeRing * 0.45f);
                            dg = lerp(dg, 23.0f, holeRing * 0.45f);
                            db = lerp(db, 32.0f, holeRing * 0.45f);
                        }

                        r = lerp(r, dr, edgeAlpha);
                        g = lerp(g, dg, edgeAlpha);
                        b = lerp(b, db, edgeAlpha);
                    }

                    accR += r;
                    accG += g;
                    accB += b;
                }
            }
            const float inv = 1.0f / static_cast<float>(kSamples * kSamples);
            const size_t idx = (static_cast<size_t>(y) * S + x) * 4;
            img[idx + 0] = static_cast<unsigned char>(std::clamp(std::lround(accR * inv), 0L, 255L));
            img[idx + 1] = static_cast<unsigned char>(std::clamp(std::lround(accG * inv), 0L, 255L));
            img[idx + 2] = static_cast<unsigned char>(std::clamp(std::lround(accB * inv), 0L, 255L));
            img[idx + 3] = 255;
        }
    }

    PreparedCover cover;
    cover.width = S;
    cover.height = S;
    cover.sourceWidth = S;
    cover.sourceHeight = S;
    cover.pixels = std::move(img);
    return cover;
}

glm::vec3 MetadataParser::fallbackAccent(int index) {
    static const glm::vec3 colors[] = {
        {0.30f, 0.56f, 0.86f},
        {0.24f, 0.68f, 0.72f},
        {0.40f, 0.70f, 0.44f},
        {0.86f, 0.66f, 0.30f},
        {0.88f, 0.50f, 0.28f},
        {0.84f, 0.38f, 0.40f},
        {0.80f, 0.40f, 0.66f},
        {0.54f, 0.42f, 0.86f}
    };
    constexpr int count = static_cast<int>(sizeof(colors) / sizeof(colors[0]));
    return colors[((index % count) + count) % count];
}

TrackData MetadataParser::parse(const std::wstring& path, int index, bool resolveCover) {
    TrackData t;
    t.widePath = path;
    t.filePath = wideToUtf8(path);

    fs::path p(path);
    std::wstring stem = p.stem().wstring();
    std::wstring ext = p.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towupper);
    if (!ext.empty() && ext[0] == L'.') ext.erase(0, 1);
    t.formatBadge = wideToUtf8(ext.empty() ? L"AUDIO" : ext);

    std::string rawStem = sanitizeDashes(wideToUtf8(stem));
    t.title = trimString(rawStem);
    t.artist = "Unknown Artist";

    size_t dashPos = rawStem.find(" - ");
    if (dashPos != std::string::npos) {
        std::string candArtist = trimString(rawStem.substr(0, dashPos));
        std::string candTitle = trimString(rawStem.substr(dashPos + 3));
        if (!candArtist.empty() && !candTitle.empty()) {
            t.artist = candArtist;
            t.title = candTitle;
        }
    } else if ((dashPos = rawStem.find('-')) != std::string::npos) {
        std::string candArtist = trimString(rawStem.substr(0, dashPos));
        std::string candTitle = trimString(rawStem.substr(dashPos + 1));
        if (!candArtist.empty() && !candTitle.empty()) {
            t.artist = candArtist;
            t.title = candTitle;
        }
    }

    t.accentColor = fallbackAccent(index);

    // 1. Теги и встроенная обложка (без загрузки в VRAM)
    std::vector<uint8_t> coverBytes;
    parseAudioTagsAndCover(p, t, &coverBytes);
    t.hasEmbeddedLyrics = !t.embeddedLyrics.empty();

    if (!coverBytes.empty()) {
        const auto cachedCover = CoverFetcher::cacheEmbeddedCover(coverBytes);
        if (!cachedCover.empty()) t.coverImagePath = cachedCover.wstring();
    }
    t.searchKeyLower = toLowerWide(utf8ToWide(t.title) + L" " + utf8ToWide(t.artist) + L" " + utf8ToWide(t.album));
    if (resolveCover) resolveCoverPath(t);
    return t;
}

std::string MetadataParser::readEmbeddedLyrics(const std::wstring& path) {
    TrackData tags;
    parseAudioTagsAndCover(fs::path(path), tags, nullptr);
    return std::move(tags.embeddedLyrics);
}

void MetadataParser::resolveCoverPath(TrackData& t) {
    bool haveCover = !t.coverImagePath.empty();
    std::error_code ec;

    if (!haveCover) {
        const auto dir = fs::path(t.widePath).parent_path();
        const std::wstring names[] = {
            L"cover.jpg", L"cover.png", L"folder.jpg", L"folder.png",
            L"album.jpg", L"album.png", L"front.jpg", L"front.png"
        };
        for (const auto& n : names) {
            if (fs::exists(dir / n, ec)) {
                t.coverImagePath = (dir / n).wstring();
                haveCover = true;
                break;
            }
        }
    }

    if (!haveCover) {
        const fs::path trackPath(t.widePath);
        const std::wstring stem = trackPath.stem().wstring();
        if (stem.rfind(L"vk_", 0) == 0) {
            const std::wstring covers = StoragePaths::layout().cacheCovers;
            if (!covers.empty()) {
                const fs::path vkCover = fs::path(covers) / (L"vk_cover_" + stem.substr(3) + L".jpg");
                if (fs::is_regular_file(vkCover, ec)) {
                    t.coverImagePath = vkCover.wstring();
                    haveCover = true;
                }
            }
        }
    }

    if (!haveCover) {
        fs::path cachedCover = CoverFetcher::getCachedCoverPath(t.artist, t.title);
        if (!cachedCover.empty() && fs::exists(cachedCover, ec)) {
            t.coverImagePath = cachedCover.wstring();
            haveCover = true;
        }
    }

    t.hasRealCover = haveCover;
}
