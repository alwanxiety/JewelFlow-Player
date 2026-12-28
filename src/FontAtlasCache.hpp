#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "imgui.h"
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace FontAtlasCache {

constexpr uint32_t kMagic = 0x4146464Au; // "JFFA"
constexpr uint32_t kFormatVersion = 1;
constexpr uint64_t kMaxCacheFileBytes = 64ull * 1024 * 1024;

inline uint64_t hashBytes(uint64_t h, const void* data, size_t len) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= bytes[i];
        h *= 1099511628211ULL;
    }
    return h;
}

template <typename T>
inline uint64_t hashPod(uint64_t h, const T& value) {
    return hashBytes(h, &value, sizeof(T));
}

inline uint64_t ComputeKey(ImFontAtlas& atlas) {
    uint64_t h = 1469598103934665603ULL;
    static const char kVersion[] = IMGUI_VERSION;
    h = hashBytes(h, kVersion, sizeof(kVersion));
    h = hashPod(h, kFormatVersion);
    h = hashPod(h, atlas.Flags);
    h = hashPod(h, atlas.TexDesiredWidth);
    h = hashPod(h, atlas.TexGlyphPadding);
    h = hashPod(h, atlas.FontBuilderFlags);
    const int fontCount = atlas.Fonts.Size;
    const int configCount = atlas.ConfigData.Size;
    h = hashPod(h, fontCount);
    h = hashPod(h, configCount);
    std::unordered_set<const ImWchar*> hashedRanges;
    for (int i = 0; i < atlas.ConfigData.Size; ++i) {
        const ImFontConfig& cfg = atlas.ConfigData[i];
        h = hashPod(h, cfg.FontNo);
        h = hashPod(h, cfg.SizePixels);
        h = hashPod(h, cfg.OversampleH);
        h = hashPod(h, cfg.OversampleV);
        h = hashPod(h, cfg.PixelSnapH);
        h = hashPod(h, cfg.GlyphExtraSpacing.x);
        h = hashPod(h, cfg.GlyphExtraSpacing.y);
        h = hashPod(h, cfg.GlyphOffset.x);
        h = hashPod(h, cfg.GlyphOffset.y);
        h = hashPod(h, cfg.GlyphMinAdvanceX);
        h = hashPod(h, cfg.GlyphMaxAdvanceX);
        h = hashPod(h, cfg.MergeMode);
        h = hashPod(h, cfg.FontBuilderFlags);
        h = hashPod(h, cfg.RasterizerMultiply);
        h = hashPod(h, cfg.RasterizerDensity);
        h = hashPod(h, cfg.EllipsisChar);
        h = hashPod(h, cfg.FontDataSize);
        if (cfg.FontData && cfg.FontDataSize > 0) {
            const auto* bytes = static_cast<const unsigned char*>(cfg.FontData);
            const size_t size = static_cast<size_t>(cfg.FontDataSize);
            const size_t head = std::min<size_t>(size, 4096);
            const size_t tail = std::min<size_t>(size, 4096);
            h = hashBytes(h, bytes, head);
            if (size > head) h = hashBytes(h, bytes + size - tail, tail);
            if (size > head + tail) h = hashBytes(h, bytes + size / 2, std::min<size_t>(1024, size - size / 2));
        }
        if (cfg.GlyphRanges && hashedRanges.insert(cfg.GlyphRanges).second) {
            const ImWchar* r = cfg.GlyphRanges;
            for (int guard = 0; guard < 65536; ++guard) {
                const ImWchar begin = r[0];
                h = hashPod(h, begin);
                if (begin == 0) break;
                const ImWchar end = r[1];
                h = hashPod(h, end);
                r += 2;
            }
        }
    }
    return h;
}

class Writer {
public:
    std::vector<unsigned char> data;
    template <typename T> void pod(const T& value) { raw(&value, sizeof(T)); }
    void raw(const void* p, size_t n) {
        if (!n) return;
        const auto* b = static_cast<const unsigned char*>(p);
        data.insert(data.end(), b, b + n);
    }
};

class Reader {
public:
    Reader(const unsigned char* data, size_t size) : p_(data), remaining_(size) {}
    bool ok = true;
    size_t remaining() const { return remaining_; }
    template <typename T> bool pod(T& value) { return raw(&value, sizeof(T)); }
    bool raw(void* out, size_t n) {
        if (!ok || remaining_ < n) { ok = false; return false; }
        if (n) std::memcpy(out, p_, n);
        p_ += n;
        remaining_ -= n;
        return true;
    }
    template <typename T> bool vec(std::vector<T>& out, size_t maxCount) {
        uint32_t n = 0;
        if (!pod(n) || n > maxCount) { ok = false; return false; }
        const size_t bytes = static_cast<size_t>(n) * sizeof(T);
        if (!ok || remaining_ < bytes) { ok = false; return false; }
        out.resize(n);
        if (bytes) raw(out.data(), bytes);
        return ok;
    }
private:
    const unsigned char* p_;
    size_t remaining_;
};

struct FontSnapshot {
    float fallbackAdvanceX = 0.0f;
    float fontSize = 0.0f;
    float ellipsisWidth = 0.0f;
    float ellipsisCharStep = 0.0f;
    float scale = 1.0f;
    float ascent = 0.0f;
    float descent = 0.0f;
    int32_t metricsTotalSurface = 0;
    int32_t fallbackGlyphIndex = -1;
    ImWchar fallbackChar = 0;
    ImWchar ellipsisChar = 0;
    int16_t ellipsisCharCount = 0;
    uint8_t dirtyLookupTables = 0;
    std::vector<float> indexAdvanceX;
    std::vector<ImWchar> indexLookup;
    std::vector<ImFontGlyph> glyphs;
    std::vector<ImU8> used4kPagesMap;
};

struct RectSnapshot {
    unsigned short width = 0, height = 0, x = 0, y = 0;
    unsigned int glyphId = 0;
    float glyphAdvanceX = 0.0f;
    float offsetX = 0.0f, offsetY = 0.0f;
    int32_t fontIndex = -1;
};

struct Snapshot {
    int32_t texWidth = 0, texHeight = 0;
    uint8_t pixelsUseColors = 0;
    float uvScaleX = 0.0f, uvScaleY = 0.0f;
    float whiteX = 0.0f, whiteY = 0.0f;
    std::vector<ImVec4> uvLines;
    int32_t packIdMouseCursors = 0, packIdLines = 0;
    std::vector<FontSnapshot> fonts;
    std::vector<RectSnapshot> rects;
    std::vector<unsigned char> alpha8;
};

inline void writeFont(Writer& w, const ImFont& f) {
    w.pod(f.FallbackAdvanceX);
    w.pod(f.FontSize);
    w.pod(f.EllipsisWidth);
    w.pod(f.EllipsisCharStep);
    w.pod(f.Scale);
    w.pod(f.Ascent);
    w.pod(f.Descent);
    const int32_t metrics = f.MetricsTotalSurface;
    w.pod(metrics);
    int32_t fallbackIndex = -1;
    if (f.FallbackGlyph && f.Glyphs.Data &&
        f.FallbackGlyph >= f.Glyphs.Data && f.FallbackGlyph < f.Glyphs.Data + f.Glyphs.Size) {
        fallbackIndex = static_cast<int32_t>(f.FallbackGlyph - f.Glyphs.Data);
    }
    w.pod(fallbackIndex);
    w.pod(f.FallbackChar);
    w.pod(f.EllipsisChar);
    w.pod(f.EllipsisCharCount);
    const uint8_t dirty = f.DirtyLookupTables ? 1 : 0;
    w.pod(dirty);
    w.pod(static_cast<uint32_t>(f.IndexAdvanceX.Size));
    w.raw(f.IndexAdvanceX.Data, static_cast<size_t>(f.IndexAdvanceX.Size) * sizeof(float));
    w.pod(static_cast<uint32_t>(f.IndexLookup.Size));
    w.raw(f.IndexLookup.Data, static_cast<size_t>(f.IndexLookup.Size) * sizeof(ImWchar));
    w.pod(static_cast<uint32_t>(f.Glyphs.Size));
    w.raw(f.Glyphs.Data, static_cast<size_t>(f.Glyphs.Size) * sizeof(ImFontGlyph));
    w.pod(static_cast<uint32_t>(sizeof(f.Used4kPagesMap)));
    w.raw(f.Used4kPagesMap, sizeof(f.Used4kPagesMap));
}

inline bool readFont(Reader& r, FontSnapshot& f) {
    if (!r.pod(f.fallbackAdvanceX) || !r.pod(f.fontSize) || !r.pod(f.ellipsisWidth) ||
        !r.pod(f.ellipsisCharStep) || !r.pod(f.scale) || !r.pod(f.ascent) ||
        !r.pod(f.descent) || !r.pod(f.metricsTotalSurface) ||
        !r.pod(f.fallbackGlyphIndex) || !r.pod(f.fallbackChar) ||
        !r.pod(f.ellipsisChar) || !r.pod(f.ellipsisCharCount) ||
        !r.pod(f.dirtyLookupTables)) return false;
    if (!r.vec(f.indexAdvanceX, 65536) || !r.vec(f.indexLookup, 65536) ||
        !r.vec(f.glyphs, 262144)) return false;
    uint32_t mapSize = 0;
    if (!r.pod(mapSize) || mapSize != sizeof(ImFont::Used4kPagesMap)) return false;
    f.used4kPagesMap.resize(mapSize);
    if (!r.raw(f.used4kPagesMap.data(), mapSize)) return false;
    if (f.fallbackGlyphIndex < -1 ||
        f.fallbackGlyphIndex >= static_cast<int32_t>(f.glyphs.size())) return false;
    if (f.dirtyLookupTables > 1) return false;
    return r.ok;
}

inline bool Save(const ImFontAtlas& atlas, uint64_t key, const std::filesystem::path& path) {
    if (!atlas.TexPixelsAlpha8 || atlas.TexWidth <= 0 || atlas.TexHeight <= 0) return false;
    const int width = atlas.TexWidth;
    const int height = atlas.TexHeight;
    const uint64_t pixelCount = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (pixelCount > 32ull * 1024 * 1024) return false;

    Writer w;
    w.pod(kMagic);
    w.pod(kFormatVersion);
    w.pod(key);
    w.pod(static_cast<int32_t>(width));
    w.pod(static_cast<int32_t>(height));
    const uint8_t useColors = atlas.TexPixelsUseColors ? 1 : 0;
    w.pod(useColors);
    w.pod(atlas.TexUvScale.x); w.pod(atlas.TexUvScale.y);
    w.pod(atlas.TexUvWhitePixel.x); w.pod(atlas.TexUvWhitePixel.y);
    const uint32_t uvLineCount = static_cast<uint32_t>(sizeof(atlas.TexUvLines) / sizeof(ImVec4));
    w.pod(uvLineCount);
    w.raw(atlas.TexUvLines, sizeof(atlas.TexUvLines));
    w.pod(static_cast<int32_t>(atlas.PackIdMouseCursors));
    w.pod(static_cast<int32_t>(atlas.PackIdLines));
    w.pod(static_cast<uint32_t>(atlas.Fonts.Size));
    for (int i = 0; i < atlas.Fonts.Size; ++i) {
        if (!atlas.Fonts[i]) return false;
        writeFont(w, *atlas.Fonts[i]);
    }
    w.pod(static_cast<uint32_t>(atlas.CustomRects.Size));
    for (int i = 0; i < atlas.CustomRects.Size; ++i) {
        const ImFontAtlasCustomRect& rect = atlas.CustomRects[i];
        int32_t fontIndex = -1;
        if (rect.Font) {
            for (int j = 0; j < atlas.Fonts.Size; ++j) {
                if (atlas.Fonts[j] == rect.Font) { fontIndex = j; break; }
            }
            if (fontIndex < 0) return false;
        }
        w.pod(rect.Width); w.pod(rect.Height); w.pod(rect.X); w.pod(rect.Y);
        w.pod(rect.GlyphID);
        w.pod(rect.GlyphAdvanceX);
        w.pod(rect.GlyphOffset.x); w.pod(rect.GlyphOffset.y);
        w.pod(fontIndex);
    }
    w.pod(pixelCount);
    w.raw(atlas.TexPixelsAlpha8, static_cast<size_t>(pixelCount));
    if (w.data.size() + sizeof(uint64_t) > kMaxCacheFileBytes) return false;
    const uint64_t checksum = hashBytes(1469598103934665603ULL, w.data.data(), w.data.size());
    w.pod(checksum);

    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    auto temp = path;
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(w.data.data()),
                  static_cast<std::streamsize>(w.data.size()));
        out.close();
        if (!out) {
            std::filesystem::remove(temp, ec);
            return false;
        }
    }
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(temp, ec);
        return false;
    }
    return true;
}

struct PreloadedCache {
    std::vector<unsigned char> bytes;
    uint64_t checksum = 0;
    bool readable = false;
};

inline PreloadedCache PreloadFile(const std::filesystem::path& path) {
    PreloadedCache preloaded;
    std::error_code ec;
    const auto fileSize = std::filesystem::file_size(path, ec);
    if (ec || fileSize < 32 || fileSize > kMaxCacheFileBytes) return preloaded;
    preloaded.bytes.resize(static_cast<size_t>(fileSize));
    {
        std::ifstream in(path, std::ios::binary);
        if (!in) return preloaded;
        in.read(reinterpret_cast<char*>(preloaded.bytes.data()), static_cast<std::streamsize>(preloaded.bytes.size()));
        if (!in || static_cast<size_t>(in.gcount()) != preloaded.bytes.size()) return preloaded;
    }
    preloaded.checksum = hashBytes(1469598103934665603ULL, preloaded.bytes.data(),
                                   preloaded.bytes.size() - sizeof(uint64_t));
    preloaded.readable = true;
    return preloaded;
}

inline bool TryLoadPreloaded(ImFontAtlas& atlas, uint64_t key, const PreloadedCache& preloaded) {
    const auto& bytes = preloaded.bytes;
    if (!preloaded.readable || bytes.size() < 32 || bytes.size() > kMaxCacheFileBytes) return false;
    uint64_t storedChecksum = 0;
    std::memcpy(&storedChecksum, bytes.data() + bytes.size() - sizeof(uint64_t), sizeof(uint64_t));
    if (storedChecksum != preloaded.checksum) return false;

    Reader r(bytes.data(), bytes.size() - sizeof(uint64_t));
    uint32_t magic = 0, version = 0;
    uint64_t storedKey = 0;
    if (!r.pod(magic) || magic != kMagic || !r.pod(version) || version != kFormatVersion ||
        !r.pod(storedKey)) return false;
    if (storedKey != key) return false;

    Snapshot s;
    uint8_t useColors = 0;
    uint32_t uvLineCount = 0;
    if (!r.pod(s.texWidth) || !r.pod(s.texHeight) || !r.pod(useColors) ||
        !r.pod(s.uvScaleX) || !r.pod(s.uvScaleY) ||
        !r.pod(s.whiteX) || !r.pod(s.whiteY) ||
        !r.pod(uvLineCount)) return false;
    s.pixelsUseColors = useColors;
    if (s.texWidth <= 0 || s.texHeight <= 0 || s.texWidth > 8192 || s.texHeight > 8192) return false;
    if (uvLineCount != sizeof(atlas.TexUvLines) / sizeof(ImVec4)) return false;
    s.uvLines.resize(uvLineCount);
    if (!r.raw(s.uvLines.data(), uvLineCount * sizeof(ImVec4))) return false;
    if (!r.pod(s.packIdMouseCursors) || !r.pod(s.packIdLines)) return false;

    uint32_t fontCount = 0;
    if (!r.pod(fontCount) || fontCount == 0 || fontCount > 512 ||
        static_cast<int>(fontCount) != atlas.Fonts.Size) return false;
    s.fonts.resize(fontCount);
    for (uint32_t i = 0; i < fontCount; ++i) {
        if (!readFont(r, s.fonts[i])) return false;
    }
    uint32_t rectCount = 0;
    if (!r.pod(rectCount) || rectCount > 2048) return false;
    s.rects.resize(rectCount);
    for (uint32_t i = 0; i < rectCount; ++i) {
        RectSnapshot& rect = s.rects[i];
        if (!r.pod(rect.width) || !r.pod(rect.height) || !r.pod(rect.x) || !r.pod(rect.y) ||
            !r.pod(rect.glyphId) || !r.pod(rect.glyphAdvanceX) ||
            !r.pod(rect.offsetX) || !r.pod(rect.offsetY) || !r.pod(rect.fontIndex)) return false;
        if (rect.fontIndex < -1 || rect.fontIndex >= static_cast<int32_t>(fontCount)) return false;
    }
    uint64_t pixelCount = 0;
    if (!r.pod(pixelCount) ||
        pixelCount != static_cast<uint64_t>(s.texWidth) * static_cast<uint64_t>(s.texHeight) ||
        r.remaining() != pixelCount) return false;
    s.alpha8.resize(static_cast<size_t>(pixelCount));
    if (!r.raw(s.alpha8.data(), static_cast<size_t>(pixelCount)) || !r.ok) return false;

    if (atlas.TexPixelsAlpha8) IM_FREE(atlas.TexPixelsAlpha8);
    if (atlas.TexPixelsRGBA32) IM_FREE(atlas.TexPixelsRGBA32);
    atlas.TexPixelsAlpha8 = nullptr;
    atlas.TexPixelsRGBA32 = nullptr;

    for (uint32_t i = 0; i < fontCount; ++i) {
        ImFont& f = *atlas.Fonts[static_cast<int>(i)];
        const FontSnapshot& fs = s.fonts[i];
        f.ContainerAtlas = &atlas;
        f.IndexAdvanceX.resize(static_cast<int>(fs.indexAdvanceX.size()));
        if (!fs.indexAdvanceX.empty()) {
            std::memcpy(f.IndexAdvanceX.Data, fs.indexAdvanceX.data(), fs.indexAdvanceX.size() * sizeof(float));
        }
        f.FallbackAdvanceX = fs.fallbackAdvanceX;
        f.FontSize = fs.fontSize;
        f.IndexLookup.resize(static_cast<int>(fs.indexLookup.size()));
        if (!fs.indexLookup.empty()) {
            std::memcpy(f.IndexLookup.Data, fs.indexLookup.data(), fs.indexLookup.size() * sizeof(ImWchar));
        }
        f.Glyphs.resize(static_cast<int>(fs.glyphs.size()));
        if (!fs.glyphs.empty()) {
            std::memcpy(f.Glyphs.Data, fs.glyphs.data(), fs.glyphs.size() * sizeof(ImFontGlyph));
        }
        f.FallbackGlyph = fs.fallbackGlyphIndex >= 0 ? &f.Glyphs[fs.fallbackGlyphIndex] : nullptr;
        f.FallbackChar = fs.fallbackChar;
        f.EllipsisChar = fs.ellipsisChar;
        f.EllipsisCharCount = fs.ellipsisCharCount;
        f.EllipsisWidth = fs.ellipsisWidth;
        f.EllipsisCharStep = fs.ellipsisCharStep;
        f.DirtyLookupTables = fs.dirtyLookupTables != 0;
        f.Scale = fs.scale;
        f.Ascent = fs.ascent;
        f.Descent = fs.descent;
        f.MetricsTotalSurface = fs.metricsTotalSurface;
        std::memcpy(f.Used4kPagesMap, fs.used4kPagesMap.data(), sizeof(f.Used4kPagesMap));
    }
    atlas.TexWidth = s.texWidth;
    atlas.TexHeight = s.texHeight;
    atlas.TexPixelsUseColors = s.pixelsUseColors != 0;
    atlas.TexUvScale = ImVec2(s.uvScaleX, s.uvScaleY);
    atlas.TexUvWhitePixel = ImVec2(s.whiteX, s.whiteY);
    std::memcpy(atlas.TexUvLines, s.uvLines.data(), s.uvLines.size() * sizeof(ImVec4));
    atlas.PackIdMouseCursors = s.packIdMouseCursors;
    atlas.PackIdLines = s.packIdLines;
    atlas.CustomRects.resize(static_cast<int>(s.rects.size()));
    for (uint32_t i = 0; i < s.rects.size(); ++i) {
        const RectSnapshot& rs = s.rects[i];
        ImFontAtlasCustomRect& rect = atlas.CustomRects[static_cast<int>(i)];
        rect.Width = rs.width; rect.Height = rs.height;
        rect.X = rs.x; rect.Y = rs.y;
        rect.GlyphID = rs.glyphId;
        rect.GlyphAdvanceX = rs.glyphAdvanceX;
        rect.GlyphOffset = ImVec2(rs.offsetX, rs.offsetY);
        rect.Font = rs.fontIndex >= 0 ? atlas.Fonts[rs.fontIndex] : nullptr;
    }
    atlas.TexPixelsAlpha8 = static_cast<unsigned char*>(IM_ALLOC(s.alpha8.size()));
    if (!atlas.TexPixelsAlpha8) return false;
    std::memcpy(atlas.TexPixelsAlpha8, s.alpha8.data(), s.alpha8.size());
    atlas.TexReady = true;
    return true;
}

inline bool TryLoad(ImFontAtlas& atlas, uint64_t key, const std::filesystem::path& path) {
    return TryLoadPreloaded(atlas, key, PreloadFile(path));
}

} // namespace FontAtlasCache