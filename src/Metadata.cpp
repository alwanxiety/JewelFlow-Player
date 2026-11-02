#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "Metadata.hpp"
#include "CoverFetcher.hpp"
#include <filesystem>
#include <fstream>
#include <vector>
#include <algorithm>
#include <iomanip>
#include <sstream>
#include <cstring>
#include <cstdint>
#include <cwctype>
#include <cmath>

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
    const auto first = str.find_first_not_of(" \t\r\n\0");
    if (first == std::string::npos) return "";
    const auto last = str.find_last_not_of(" \t\r\n\0");
    return str.substr(first, last - first + 1);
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
    if (track.coverTex) {
        glDeleteTextures(1, &track.coverTex);
        track.coverTex = 0;
    }
    if (track.spineTex) {
        glDeleteTextures(1, &track.spineTex);
        track.spineTex = 0;
    }
    if (track.badgeTex) {
        glDeleteTextures(1, &track.badgeTex);
        track.badgeTex = 0;
    }
}

static void applySharpTextureParams(float lodBias = -0.45f) {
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
static GLuint loadTextureFromFile(const fs::path& p, glm::vec3* outAccent);
static GLuint createFallbackCover(const glm::vec3& accent);

// Общая часть: акцент по уже декодированному изображению.
static void computeAccentFromDecoded(const unsigned char* img, int w, int h, glm::vec3* outAccent) {
    if (!img || w <= 0 || h <= 0 || !outAccent) return;

    double r = 0, g = 0, b = 0;
    double weightSum = 0.0;
    const int totalPixels = w * h;
    const int step = (totalPixels > 8000) ? (totalPixels / 800) : 1;
    for (int i = 0; i < totalPixels * 4; i += step * 4) {
        const unsigned char pr = img[i];
        const unsigned char pg = img[i + 1];
        const unsigned char pb = img[i + 2];
        const int maxC = (pr > pg) ? ((pr > pb) ? pr : pb) : ((pg > pb) ? pg : pb);
        const int minC = (pr < pg) ? ((pr < pb) ? pr : pb) : ((pg < pb) ? pg : pb);
        const int sat = maxC - minC;
        if (maxC > 40 && maxC < 245 && sat > 24) {
            const double wFactor = static_cast<double>(sat);
            r += pr * wFactor;
            g += pg * wFactor;
            b += pb * wFactor;
            weightSum += wFactor;
        }
    }

    if (weightSum > 0.0) {
        glm::vec3 col(
            static_cast<float>((r / weightSum) / 255.0),
            static_cast<float>((g / weightSum) / 255.0),
            static_cast<float>((b / weightSum) / 255.0)
        );
        const float maxComp = (std::max)({col.r, col.g, col.b});
        if (maxComp > 0.01f && maxComp < 0.75f) {
            col *= (0.82f / maxComp);
        }
        *outAccent = glm::clamp(col, glm::vec3(0.15f), glm::vec3(0.98f));
    }
}

// Вычисляет акцентный цвет обложки без создания GL-текстуры.
// Нужно, чтобы парсинг метаданных не занимал видеопамять.
void MetadataParser::computeAccentFromMemory(const unsigned char* data, int size, glm::vec3* outAccent) {
    if (!data || size <= 0 || !outAccent) return;

    int w = 0, h = 0, ch = 0;
    unsigned char* img = stbi_load_from_memory(data, size, &w, &h, &ch, 4);
    if (!img) return;

    computeAccentFromDecoded(img, w, h, outAccent);
    stbi_image_free(img);
}

void MetadataParser::computeAccentFromFile(const std::wstring& path, glm::vec3* outAccent) {
    if (!outAccent) return;
    std::ifstream f(fs::path(path), std::ios::binary | std::ios::ate);
    if (!f.is_open()) return;
    const std::streamsize sz = f.tellg();
    if (sz <= 0 || sz > 32 * 1024 * 1024) return;
    f.seekg(0, std::ios::beg);
    std::vector<unsigned char> buf(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) return;
    computeAccentFromMemory(buf.data(), static_cast<int>(buf.size()), outAccent);
}

GLuint MetadataParser::uploadTextureFromMemory(const unsigned char* data, int size, glm::vec3* outAccent) {
    if (!data || size <= 0) return 0;
    stbi_set_flip_vertically_on_load(true);
    int w = 0, h = 0, ch = 0;
    unsigned char* img = stbi_load_from_memory(data, size, &w, &h, &ch, 4);
    if (!img || w <= 0 || h <= 0) {
        if (img) stbi_image_free(img);
        return 0;
    }

    if (outAccent) {
        computeAccentFromDecoded(img, w, h, outAccent);
    }

    const unsigned char* uploadPtr = img;
    std::vector<unsigned char> downscaled;
    int upW = w, upH = h;    // Ограничиваем размер текстуры: 1024px достаточно даже для режима
    // детального осмотра, но это в разы меньше видеопамяти на трек.
    if (w > 1024 || h > 1024) {
        // Сохраняем пропорции: раньше ширина и высота ограничивались
        // независимо, из-за чего неквадратные обложки растягивались.
        const float scale = (std::min)(1024.0f / static_cast<float>(w),
                                       1024.0f / static_cast<float>(h));
        upW = (std::max)(1, static_cast<int>(std::lround(w * scale)));
        upH = (std::max)(1, static_cast<int>(std::lround(h * scale)));
        downscaled.resize(static_cast<size_t>(upW * upH * 4));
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

                unsigned char* outPixel = downscaled.data() + (y * upW + x) * 4;
                for (int c = 0; c < 4; ++c) {
                    const float top = p00[c] * (1.0f - fx) + p10[c] * fx;
                    const float bot = p01[c] * (1.0f - fx) + p11[c] * fx;
                    const float val = top * (1.0f - fy) + bot * fy;
                    outPixel[c] = static_cast<unsigned char>(std::clamp(val + 0.5f, 0.0f, 255.0f));
                }
            }
        }
        uploadPtr = downscaled.data();
    }

    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, upW, upH, 0, GL_RGBA, GL_UNSIGNED_BYTE, uploadPtr);
    glGenerateMipmap(GL_TEXTURE_2D);
    applySharpTextureParams(-0.45f);

    stbi_image_free(img);
    return tex;
}

GLuint MetadataParser::uploadTextureFromFile(const std::wstring& path, glm::vec3* outAccent) {
    return loadTextureFromFile(fs::path(path), outAccent);
}

bool MetadataParser::getImageDimensions(const std::wstring& path, int* outWidth, int* outHeight) {
    if (!outWidth || !outHeight) return false;
    std::ifstream f(fs::path(path), std::ios::binary | std::ios::ate);
    if (!f.is_open()) return false;
    const std::streamsize sz = f.tellg();
    if (sz <= 0 || sz > 32 * 1024 * 1024) return false;
    f.seekg(0, std::ios::beg);
    std::vector<unsigned char> buf(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) return false;

    int w = 0, h = 0, channels = 0;
    if (!stbi_info_from_memory(buf.data(), static_cast<int>(buf.size()), &w, &h, &channels)) {
        return false;
    }
    if (w <= 0 || h <= 0) return false;
    *outWidth = w;
    *outHeight = h;
    return true;
}

GLuint MetadataParser::createFallbackCoverTexture(const glm::vec3& accent) {
    return createFallbackCover(accent);
}

static GLuint loadTextureFromFile(const fs::path& p, glm::vec3* outAccent) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f.is_open()) return 0;
    const std::streamsize sz = f.tellg();
    if (sz <= 0 || sz > 32 * 1024 * 1024) return 0;
    f.seekg(0, std::ios::beg);
    std::vector<unsigned char> buf(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) return 0;
    return MetadataParser::uploadTextureFromMemory(buf.data(), static_cast<int>(sz), outAccent);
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
static void parseId3TagData(const uint8_t* data, size_t tagSize, uint8_t version, uint8_t flags,
                            TrackData& track, std::vector<uint8_t>& coverOut) {
    const bool v22 = (version == 2);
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
        } else if (key == "USLT" || key == "SYLT") {
            std::string lyr = decodeId3Lyrics(fData, frameSize);
            if (!lyr.empty()) track.embeddedLyrics = lyr;
        } else if ((key == "APIC" || (v22 && key == "PIC")) && coverOut.empty() && frameSize > 16) {
            const bool isPic = (key == "PIC");
            const uint8_t enc = fData[0];
            size_t idx = isPic ? 5 : 1; // PIC: enc(1)+format(3)+type(1)

            if (!isPic) {
                while (idx < frameSize && fData[idx] != 0) idx++; // MIME
                idx++;
                if (idx < frameSize) idx++; // picture type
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
                    coverOut.assign(fData + idx, fData + frameSize);
                }
            }
        }

        pos += frameSize;
    }
}

// ---------------------------------------------------------------------------
// FLAC (Vorbis comments + PICTURE)
// ---------------------------------------------------------------------------
static void parseFlacTags(std::ifstream& file, TrackData& track, std::vector<uint8_t>& coverOut) {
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

        if (blockType == 4) {
            std::vector<uint8_t> buf(blockLen);
            if (file.read(reinterpret_cast<char*>(buf.data()), blockLen) && blockLen >= 8) {
                size_t off = 0;
                const uint32_t vendorLen = readLE32(buf.data());
                off += 4 + vendorLen;
                if (off + 4 <= blockLen) {
                    const uint32_t count = readLE32(buf.data() + off);
                    off += 4;
                    for (uint32_t i = 0; i < count && off + 4 <= blockLen; ++i) {
                        const uint32_t clen = readLE32(buf.data() + off);
                        off += 4;
                        if (off + clen > blockLen) break;
                        std::string comment(reinterpret_cast<const char*>(buf.data() + off), clen);
                        off += clen;
                        const auto eq = comment.find('=');
                        if (eq != std::string::npos) {
                            std::string key = comment.substr(0, eq);
                            const std::string rawVal = trimString(comment.substr(eq + 1));
                            std::transform(key.begin(), key.end(), key.begin(), ::toupper);
                            if (!rawVal.empty()) {
                                if (key == "TITLE") track.title = sanitizeDashes(rawVal);
                                else if (key == "ARTIST") track.artist = sanitizeDashes(rawVal);
                                else if (key == "ALBUM") track.album = sanitizeDashes(rawVal);
                                else if (key == "LYRICS" || key == "UNSYNCEDLYRICS") track.embeddedLyrics = rawVal;
                            }
                        }
                    }
                }
            }
        } else if (blockType == 6 && coverOut.empty()) {
            std::vector<uint8_t> buf(blockLen);
            if (file.read(reinterpret_cast<char*>(buf.data()), blockLen) && blockLen > 32) {
                size_t off = 4; // picture type
                if (off + 4 <= blockLen) {
                    const uint32_t mimeLen = readBE32(buf.data() + off);
                    off += 4 + mimeLen;
                    if (off + 4 <= blockLen) {
                        const uint32_t descLen = readBE32(buf.data() + off);
                        off += 4 + descLen + 16; // width/height/depth/colors
                        if (off + 4 <= blockLen) {
                            const uint32_t dataLen = readBE32(buf.data() + off);
                            off += 4;
                            if (off + dataLen <= blockLen && dataLen > 0) {
                                coverOut.assign(buf.data() + off, buf.data() + off + dataLen);
                            }
                        }
                    }
                }
            }
        } else {
            file.seekg(blockLen, std::ios::cur);
        }
    }
}

// ---------------------------------------------------------------------------
// OGG Vorbis comments
// ---------------------------------------------------------------------------
static void parseOggVorbisTags(std::ifstream& file, TrackData& track) {
    file.clear();
    file.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(1024 * 1024);
    file.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    buf.resize(static_cast<size_t>(file.gcount()));
    if (buf.size() < 16) return;

    size_t marker = std::string::npos;
    for (size_t i = 0; i + 7 < buf.size(); ++i) {
        if (buf[i] == 0x03 && std::memcmp(buf.data() + i + 1, "vorbis", 6) == 0) {
            marker = i + 7;
            break;
        }
    }
    if (marker == std::string::npos || marker + 4 > buf.size()) return;

    size_t p = marker;
    const uint32_t vendorLen = readLE32(buf.data() + p);
    p += 4;
    if (p + vendorLen + 4 > buf.size()) return;
    p += vendorLen;
    const uint32_t count = readLE32(buf.data() + p);
    p += 4;

    for (uint32_t i = 0; i < count && p + 4 <= buf.size(); ++i) {
        const uint32_t len = readLE32(buf.data() + p);
        p += 4;
        if (p + len > buf.size()) break;
        std::string comment(reinterpret_cast<const char*>(buf.data() + p), len);
        p += len;

        const auto eq = comment.find('=');
        if (eq == std::string::npos) continue;
        std::string key = comment.substr(0, eq);
        const std::string val = trimString(comment.substr(eq + 1));
        std::transform(key.begin(), key.end(), key.begin(), ::toupper);
        if (val.empty()) continue;

        if (key == "TITLE") track.title = sanitizeDashes(val);
        else if (key == "ARTIST") track.artist = sanitizeDashes(val);
        else if (key == "ALBUM") track.album = sanitizeDashes(val);
        else if (key == "LYRICS" || key == "UNSYNCEDLYRICS") track.embeddedLyrics = val;
    }
}

// ---------------------------------------------------------------------------
// WAV RIFF LIST/INFO
// ---------------------------------------------------------------------------
static void parseWavInfoTags(std::ifstream& file, TrackData& track) {
    file.clear();
    file.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(2 * 1024 * 1024);
    file.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    buf.resize(static_cast<size_t>(file.gcount()));
    if (buf.size() < 12) return;
    if (std::memcmp(buf.data(), "RIFF", 4) != 0 || std::memcmp(buf.data() + 8, "WAVE", 4) != 0) return;

    size_t p = 12;
    while (p + 8 <= buf.size()) {
        const uint32_t len = readLE32(buf.data() + p + 4);
        if (std::memcmp(buf.data() + p, "LIST", 4) == 0 &&
            p + 12 <= buf.size() && std::memcmp(buf.data() + p + 8, "INFO", 4) == 0) {
            size_t q = p + 12;
            const size_t end = std::min(buf.size(), p + 8 + static_cast<size_t>(len));
            while (q + 8 <= end) {
                const uint32_t slen = readLE32(buf.data() + q + 4);
                const char* id = reinterpret_cast<const char*>(buf.data() + q);
                q += 8;
                if (q + slen > end) break;
                std::string val(reinterpret_cast<const char*>(buf.data() + q), slen);
                while (!val.empty() && (val.back() == '\0' || val.back() == ' ')) val.pop_back();
                if (std::memcmp(id, "INAM", 4) == 0 && !val.empty()) track.title = sanitizeDashes(val);
                else if (std::memcmp(id, "IART", 4) == 0 && !val.empty()) track.artist = sanitizeDashes(val);
                else if (std::memcmp(id, "IPRD", 4) == 0 && !val.empty()) track.album = sanitizeDashes(val);
                q += slen + (slen & 1);
            }
            return;
        }
        p += 8 + static_cast<size_t>(len) + (len & 1);
    }
}

// ---------------------------------------------------------------------------
// Диспетчер по формату контейнера
// ---------------------------------------------------------------------------
static void parseAudioTagsAndCover(const fs::path& path, TrackData& track, std::vector<uint8_t>& coverOut) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) return;

    uint8_t header[12] = {0};
    file.read(reinterpret_cast<char*>(header), sizeof(header));
    const std::streamsize got = file.gcount();

    if (got >= 3 && std::memcmp(header, "ID3", 3) == 0) {
        const uint8_t version = header[3];
        const uint8_t flags = header[5];
        const uint32_t tagSize = readSyncSafe32(header + 6);
        if (tagSize == 0 || tagSize >= 16 * 1024 * 1024) return;
        std::vector<uint8_t> tagData(tagSize);
        file.clear();
        file.seekg(10, std::ios::beg); // тело ID3-тега начинается сразу после 10-байтового заголовка
        if (!file.read(reinterpret_cast<char*>(tagData.data()), tagSize)) return;
        parseId3TagData(tagData.data(), tagSize, version, flags, track, coverOut);
        return;
    }

    if (got >= 4 && std::memcmp(header, "fLaC", 4) == 0) {
        parseFlacTags(file, track, coverOut);
        return;
    }

    if (got >= 4 && std::memcmp(header, "OggS", 4) == 0) {
        parseOggVorbisTags(file, track);
        return;
    }

    if (got >= 4 && std::memcmp(header, "RIFF", 4) == 0) {
        parseWavInfoTags(file, track);
        return;
    }
}

GLuint MetadataParser::createCoverBottomBadgeGDI(const std::wstring& artist, const std::wstring& title, const glm::vec3& accent) {
    // 2x суперсэмплирование (1024x336) для кристально чёткого текста названия и исполнителя без мыла
    const int W = 1024, H = 336;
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
    lfTitle.lfQuality = CLEARTYPE_QUALITY;
    wcscpy_s(lfTitle.lfFaceName, L"Segoe UI");

    HFONT hFontTitle = CreateFontIndirectW(&lfTitle);
    HGDIOBJ oldFont = SelectObject(memDC, hFontTitle);

    RECT trcTitle = {56, 68, W - 56, 172};
    DrawTextW(memDC, title.c_str(), -1, &trcTitle, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    LOGFONTW lfArtist = {0};
    lfArtist.lfHeight = 52;
    lfArtist.lfWeight = FW_SEMIBOLD;
    lfArtist.lfQuality = CLEARTYPE_QUALITY;
    wcscpy_s(lfArtist.lfFaceName, L"Segoe UI");

    HFONT hFontArtist = CreateFontIndirectW(&lfArtist);
    SelectObject(memDC, hFontArtist);

    RECT trcArtist = {56, 176, W - 56, 256};
    DrawTextW(memDC, artist.c_str(), -1, &trcArtist, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    GdiFlush();

    std::vector<unsigned char> finalImg(W * H * 4);
    unsigned char* dstBase = finalImg.data();
    const unsigned char* maskRaw = static_cast<const unsigned char*>(textBits);

    uint8_t accR = static_cast<uint8_t>(std::clamp(accent.r * 255.0f, 0.0f, 255.0f));
    uint8_t accG = static_cast<uint8_t>(std::clamp(accent.g * 255.0f, 0.0f, 255.0f));
    uint8_t accB = static_cast<uint8_t>(std::clamp(accent.b * 255.0f, 0.0f, 255.0f));

    for (int y = 0; y < H; ++y) {
        int srcY = H - 1 - y;
        int gradA = (srcY * 242) / (H - 1);
        uint32_t textTintR = (srcY >= 172) ? 215 : 255;
        uint32_t textTintG = (srcY >= 172) ? 222 : 255;
        uint32_t textTintB = (srcY >= 172) ? 235 : 255;
        bool inBarRow = (srcY >= 272 && srcY <= 282);

        const unsigned char* srcRow = maskRaw + srcY * W * 4;
        unsigned char* dstRow = dstBase + y * W * 4;

        for (int x = 0; x < W; ++x) {
            if (inBarRow && x >= 56 && x <= 264) {
                dstRow[x * 4 + 0] = accR;
                dstRow[x * 4 + 1] = accG;
                dstRow[x * 4 + 2] = accB;
                dstRow[x * 4 + 3] = 255;
            } else {
                uint32_t tCov = srcRow[x * 4 + 1];
                uint32_t invCov = 255 - tCov;
                dstRow[x * 4 + 0] = static_cast<unsigned char>((10 * invCov + textTintR * tCov) >> 8);
                dstRow[x * 4 + 1] = static_cast<unsigned char>((12 * invCov + textTintG * tCov) >> 8);
                dstRow[x * 4 + 2] = static_cast<unsigned char>((18 * invCov + textTintB * tCov) >> 8);
                dstRow[x * 4 + 3] = static_cast<unsigned char>((gradA > static_cast<int>(tCov)) ? gradA : tCov);
            }
        }
    }

    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, dstBase);
    glGenerateMipmap(GL_TEXTURE_2D);
    applySharpTextureParams(-0.65f);

    SelectObject(memDC, oldFont);
    DeleteObject(hFontTitle);
    DeleteObject(hFontArtist);
    SelectObject(memDC, oldBmp);
    DeleteObject(hBmp);
    DeleteDC(memDC);
    ReleaseDC(nullptr, screenDC);

    return tex;
}

static GLuint createFallbackCover(const glm::vec3& accent) {
    const int S = 256;
    std::vector<unsigned char> img(S * S * 4);
    unsigned char* dst = img.data();

    int ar = static_cast<int>(accent.r * 215.0f);
    int ag = static_cast<int>(accent.g * 215.0f);
    int ab = static_cast<int>(accent.b * 215.0f);

    for (int y = 0; y < S; ++y) {
        for (int x = 0; x < S; ++x) {
            int t = (y * 190 + (S - 1 - x) * 65) >> 8;
            int invT = 255 - t;
            int r = (20 * invT + ar * t) >> 8;
            int g = (23 * invT + ag * t) >> 8;
            int b = (33 * invT + ab * t) >> 8;

            int dx = x - 128;
            int dy = y - 132;
            int d2 = dx * dx + dy * dy;
            if (d2 >= 100 && d2 <= 625) {
                r = static_cast<int>(accent.r * 250.0f);
                g = static_cast<int>(accent.g * 250.0f);
                b = static_cast<int>(accent.b * 250.0f);
            } else if (d2 < 100) {
                r = 18; g = 20; b = 26;
            }

            int idx = (y * S + x) * 4;
            dst[idx + 0] = static_cast<unsigned char>(r);
            dst[idx + 1] = static_cast<unsigned char>(g);
            dst[idx + 2] = static_cast<unsigned char>(b);
            dst[idx + 3] = 255;
        }
    }

    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, S, S, 0, GL_RGBA, GL_UNSIGNED_BYTE, dst);
    glGenerateMipmap(GL_TEXTURE_2D);
    applySharpTextureParams(-0.4f);

    return tex;
}

TrackData MetadataParser::parse(const std::wstring& path, int index) {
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

    static const glm::vec3 fallbackColors[] = {
        {0.95f, 0.26f, 0.42f},
        {0.22f, 0.58f, 0.96f},
        {0.18f, 0.78f, 0.56f},
        {0.96f, 0.62f, 0.18f},
        {0.66f, 0.38f, 0.94f}
    };
    t.accentColor = fallbackColors[index % 5];

    // 1. Теги и встроенная обложка (без загрузки в VRAM)
    std::vector<uint8_t> coverBytes;
    parseAudioTagsAndCover(p, t, coverBytes);

    // 2. Акцент и путь к обложке для ленивой загрузки
    bool haveCover = false;
    std::error_code ec;

    if (!coverBytes.empty()) {
        glm::vec3 acc = t.accentColor;
        computeAccentFromMemory(coverBytes.data(), static_cast<int>(coverBytes.size()), &acc);
        t.accentColor = acc;

        fs::path cachedCover = CoverFetcher::getCachedCoverPath(t.artist, t.title);
        if (!cachedCover.empty()) {
            if (!fs::exists(cachedCover, ec)) {
                fs::create_directories(cachedCover.parent_path(), ec);
                std::ofstream out(cachedCover, std::ios::binary);
                if (out.is_open()) {
                    out.write(reinterpret_cast<const char*>(coverBytes.data()),
                              static_cast<std::streamsize>(coverBytes.size()));
                }
            }
            if (fs::exists(cachedCover, ec)) {
                t.coverImagePath = cachedCover.wstring();
                haveCover = true;
            }
        }
    }

    if (!haveCover) {
        fs::path dir = p.parent_path();
        const std::wstring names[] = {
            L"cover.jpg", L"cover.png", L"folder.jpg", L"folder.png",
            L"album.jpg", L"album.png", L"front.jpg", L"front.png"
        };
        for (const auto& n : names) {
            if (fs::exists(dir / n, ec)) {
                t.coverImagePath = (dir / n).wstring();
                computeAccentFromFile(t.coverImagePath, &t.accentColor);
                haveCover = true;
                break;
            }
        }
    }

    if (!haveCover) {
        fs::path cachedCover = CoverFetcher::getCachedCoverPath(t.artist, t.title);
        if (!cachedCover.empty() && fs::exists(cachedCover, ec)) {
            t.coverImagePath = cachedCover.wstring();
            computeAccentFromFile(t.coverImagePath, &t.accentColor);
            haveCover = true;
        }
    }

    t.hasRealCover = haveCover;
    // Текстуры создаются лениво в главном потоке (см. TextureCache в main.cpp).
    t.coverTex = 0;
    t.spineTex = 0;
    t.badgeTex = 0;

    t.searchKeyLower = toLowerWide(utf8ToWide(t.title) + L" " + utf8ToWide(t.artist) + L" " + utf8ToWide(t.album));

    return t;
}
