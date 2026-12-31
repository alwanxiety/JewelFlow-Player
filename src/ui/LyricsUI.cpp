#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <glad/glad.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "AudioEngine.hpp"
#include "Animation.hpp"
#include "Metadata.hpp"
#include "LyricsFetcher.hpp"
#include "LyricsLayout.hpp"
#include "Renderer.hpp"
#include "CoverTextureCache.hpp"
#include "ApplicationState.hpp"
#include "ui/UIComponents.hpp"
#include "LyricsUI.hpp"
#include "MiniLyricsTransition.hpp"

extern std::vector<TrackData> g_playlist;
extern LyricsFetcher& g_lyricsFetcher;
extern CoverTextureCache g_coverTextures;
extern ImFont* g_fontMain;
extern ImFont* g_fontMainMed;
extern ImFont* g_fontMainLarge;
extern ImFont* g_fontTitleBold;
extern ImFont* g_fontTitleMed;
extern ImFont* g_fontTitleLarge;
extern ImFont* g_fontArtistMedium;
extern ImFont* g_fontArtistMed;
extern ImFont* g_fontArtistLarge;
extern ImFont* g_fontUiSmallBold;
extern bool g_boldInterfaceFont;

void triggerAutoLyricsForTrack(int trackIdx, const AudioEngine& audio);
std::string truncateUtf8(const std::string& str, size_t maxCodepoints);

// Состояние 3D-разворота бокса задней стороной (режим Lyrics / Караоке)
bool g_lyricsInspectMode = false;
int g_annotationActiveLine = -1;
ImVec2 g_annotationCardRectMin(0.0f, 0.0f);
ImVec2 g_annotationCardRectMax(0.0f, 0.0f);
bool g_annotationCardRectValid = false;
ImVec2 g_annotationAnchor(0.0f, 0.0f);
bool g_annotationAnchorValid = false;
double g_annotationHoverTime = 0.0;
float g_annotationCardAnim = 0.0f;
bool g_annotationCardHasSnapshot = false;
std::vector<LyricAnnotation> g_annotationCardSnapshot;
bool g_annotationCardAnyVerified = false;
bool g_inspectShowFront = false;
float g_inspectProgress = 0.0f;
float g_inspectFrontFlip = 0.0f;
float g_lyricsWindowProgress = 0.0f;
bool g_inspectOffscreenBranch = false;
double g_lastScrollTime = 0.0;

static void drawSoftGlassPanel(ImDrawList* dl, const ImVec2& baseMin, const ImVec2& baseMax,
                               float rounding, float feather, float maxAlpha,
                               const ImVec4& rgb, float globalAlpha) {
    if (!dl || feather <= 0.0f || maxAlpha <= 0.0f) return;
    const float x0 = baseMin.x - feather;
    const float y0 = baseMin.y - feather;
    const float x1 = baseMax.x + feather;
    const float y1 = baseMax.y + feather;
    const float width = (std::max)(1.0f, x1 - x0);
    const float height = (std::max)(1.0f, y1 - y0);
    // Сетка достаточно плотная, чтобы альфа-градиент был гладким без ступенек.
    constexpr int cols = 64;
    constexpr int rows = 48;
    const float cx = (baseMin.x + baseMax.x) * 0.5f;
    const float cy = (baseMin.y + baseMax.y) * 0.5f;
    const float halfW = (baseMax.x - baseMin.x) * 0.5f;
    const float halfH = (baseMax.y - baseMin.y) * 0.5f;
    const float r = (std::min)(rounding, (std::min)(halfW, halfH));
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    const int vtxCount = (cols + 1) * (rows + 1);
    const int idxCount = cols * rows * 6;
    const int vtxBase = dl->VtxBuffer.Size;
    dl->PrimReserve(idxCount, vtxCount);
    for (int iy = 0; iy <= rows; ++iy) {
        const float ty = static_cast<float>(iy) / static_cast<float>(rows);
        const float y = y0 + height * ty;
        for (int ix = 0; ix <= cols; ++ix) {
            const float tx = static_cast<float>(ix) / static_cast<float>(cols);
            const float x = x0 + width * tx;
            const float px = std::fabs(x - cx) - (halfW - r);
            const float py = std::fabs(y - cy) - (halfH - r);
            const float qx = (std::max)(px, 0.0f);
            const float qy = (std::max)(py, 0.0f);
            const float dist = std::sqrt(qx * qx + qy * qy) +
                               (std::min)((std::max)(px, py), 0.0f) - r;
            const float t = std::clamp(1.0f - dist / feather, 0.0f, 1.0f);
            const float eased = t * t * (3.0f - 2.0f * t);
            const float alpha = maxAlpha * globalAlpha * eased;
            const ImU32 col = ImGui::GetColorU32(ImVec4(rgb.x, rgb.y, rgb.z, alpha));
            dl->PrimWriteVtx(ImVec2(x, y), uv, col);
        }
    }
    for (int iy = 0; iy < rows; ++iy) {
        for (int ix = 0; ix < cols; ++ix) {
            const int i0 = vtxBase + iy * (cols + 1) + ix;
            const int i1 = i0 + 1;
            const int i2 = i0 + (cols + 1);
            const int i3 = i2 + 1;
            dl->PrimWriteIdx(static_cast<ImDrawIdx>(i0));
            dl->PrimWriteIdx(static_cast<ImDrawIdx>(i2));
            dl->PrimWriteIdx(static_cast<ImDrawIdx>(i1));
            dl->PrimWriteIdx(static_cast<ImDrawIdx>(i1));
            dl->PrimWriteIdx(static_cast<ImDrawIdx>(i2));
            dl->PrimWriteIdx(static_cast<ImDrawIdx>(i3));
        }
    }
}


namespace {

GLuint g_lyricsBackdropTex = 0;
std::wstring g_lyricsBackdropKey;
float g_lyricsBackdropDarken = 0.43f;

void boxBlurRgb(std::vector<unsigned char>& px, int size, int radius) {
    if (radius <= 0 || size <= 0) return;
    std::vector<unsigned char> temp(px.size());
    const auto blurPass = [&](const std::vector<unsigned char>& src, std::vector<unsigned char>& dst, bool horizontal) {
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                int r = 0, g = 0, b = 0, count = 0;
                for (int k = -radius; k <= radius; ++k) {
                    const int sx = horizontal ? std::clamp(x + k, 0, size - 1) : x;
                    const int sy = horizontal ? y : std::clamp(y + k, 0, size - 1);
                    const unsigned char* p = &src[(sy * size + sx) * 4];
                    r += p[0]; g += p[1]; b += p[2]; ++count;
                }
                unsigned char* d = &dst[(y * size + x) * 4];
                d[0] = static_cast<unsigned char>(r / count);
                d[1] = static_cast<unsigned char>(g / count);
                d[2] = static_cast<unsigned char>(b / count);
                d[3] = 255;
            }
        }
    };
    blurPass(px, temp, true);
    blurPass(temp, px, false);
    blurPass(px, temp, true);
    blurPass(temp, px, false);
}

GLuint getLyricsBackdropTexture(const TrackData& track) {
    const std::wstring key = track.widePath + L"|" + track.coverImagePath + L"|" +
        (track.hasRealCover ? L"1" : L"0") + L"|" +
        std::to_wstring(static_cast<int>(track.accentColor.r * 255.0f)) + L"," +
        std::to_wstring(static_cast<int>(track.accentColor.g * 255.0f)) + L"," +
        std::to_wstring(static_cast<int>(track.accentColor.b * 255.0f));
    if (g_lyricsBackdropTex && key == g_lyricsBackdropKey) return g_lyricsBackdropTex;
    if (g_lyricsBackdropTex) {
        glDeleteTextures(1, &g_lyricsBackdropTex);
        g_lyricsBackdropTex = 0;
    }
    g_lyricsBackdropKey = key;

    constexpr int S = 64;
    std::vector<unsigned char> px(S * S * 4, 255);
    bool loaded = false;
    if (track.hasRealCover && !track.coverImagePath.empty()) {
        PreparedCover cover = MetadataParser::prepareCoverFromFile(track.coverImagePath, false, S);
        if (cover.width > 0 && cover.height > 0 &&
            cover.pixels.size() >= static_cast<size_t>(cover.width * cover.height * 4)) {
            for (int y = 0; y < S; ++y) {
                // PreparedCover хранит строки снизу вверх (OpenGL-ориентация для 3D);
                // для ImGui-текстуры разворачиваем по вертикали.
                const int sy = cover.height - 1 -
                    std::clamp(y * cover.height / S, 0, cover.height - 1);
                for (int x = 0; x < S; ++x) {
                    const int sx = std::clamp(x * cover.width / S, 0, cover.width - 1);
                    const unsigned char* sp = &cover.pixels[(sy * cover.width + sx) * 4];
                    unsigned char* dp = &px[(y * S + x) * 4];
                    dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2]; dp[3] = 255;
                }
            }
            loaded = true;
        }
    }
    if (!loaded) {
        const float ar = std::clamp(track.accentColor.r, 0.0f, 1.0f);
        const float ag = std::clamp(track.accentColor.g, 0.0f, 1.0f);
        const float ab = std::clamp(track.accentColor.b, 0.0f, 1.0f);
        for (int y = 0; y < S; ++y) {
            for (int x = 0; x < S; ++x) {
                const float fx = static_cast<float>(x) / (S - 1);
                const float fy = static_cast<float>(y) / (S - 1);
                const float blob = 0.65f + 0.35f * std::sin(fx * 3.1f + fy * 2.3f);
                const float vign = 0.55f + 0.45f * (1.0f - std::abs(fx - 0.5f) - std::abs(fy - 0.5f) * 0.5f);
                unsigned char* dp = &px[(y * S + x) * 4];
                dp[0] = static_cast<unsigned char>(std::clamp(ar * blob * vign, 0.0f, 1.0f) * 255.0f);
                dp[1] = static_cast<unsigned char>(std::clamp(ag * blob * vign, 0.0f, 1.0f) * 255.0f);
                dp[2] = static_cast<unsigned char>(std::clamp(ab * blob * vign, 0.0f, 1.0f) * 255.0f);
                dp[3] = 255;
            }
        }
    }

    boxBlurRgb(px, S, 3);

    float avgLuma = 0.0f;
    for (size_t i = 0; i < px.size(); i += 4) {
        avgLuma += (0.299f * px[i] + 0.587f * px[i + 1] + 0.114f * px[i + 2]) / 255.0f;
    }
    avgLuma /= static_cast<float>(S * S);
    // Адаптивное затемнение: яркие обложки темнее, тёмные сохраняют цветовые пятна.
    g_lyricsBackdropDarken = 0.38f + 0.11f * (1.0f - std::clamp(avgLuma, 0.0f, 1.0f));
    const float ar = track.accentColor.r, ag = track.accentColor.g, ab = track.accentColor.b;
    for (size_t i = 0; i < px.size(); i += 4) {
        float r = px[i] / 255.0f, g = px[i + 1] / 255.0f, b = px[i + 2] / 255.0f;
        const float luma = 0.299f * r + 0.587f * g + 0.114f * b;
        r = luma + (r - luma) * 1.22f + ar * 0.012f;
        g = luma + (g - luma) * 1.22f + ag * 0.012f;
        b = luma + (b - luma) * 1.22f + ab * 0.012f;
        // Мягкое затемнение к кромке вкладыша, чтобы край не выглядел обрезанным.
        const int idx = static_cast<int>(i / 4);
        const float u = static_cast<float>(idx % S) / static_cast<float>(S - 1);
        const float v = static_cast<float>(idx / S) / static_cast<float>(S - 1);
        const float edge = std::min(std::min(u, 1.0f - u), std::min(v, 1.0f - v));
        const float edgeShade = 0.80f + 0.20f * Animation::smoothStep(std::clamp(edge / 0.12f, 0.0f, 1.0f));
        r *= edgeShade;
        g *= edgeShade;
        b *= edgeShade;
        px[i] = static_cast<unsigned char>(std::clamp(r, 0.0f, 1.0f) * 255.0f);
        px[i + 1] = static_cast<unsigned char>(std::clamp(g, 0.0f, 1.0f) * 255.0f);
        px[i + 2] = static_cast<unsigned char>(std::clamp(b, 0.0f, 1.0f) * 255.0f);
        px[i + 3] = 255;
    }

    glGenTextures(1, &g_lyricsBackdropTex);
    glBindTexture(GL_TEXTURE_2D, g_lyricsBackdropTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, S, S, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    return g_lyricsBackdropTex;
}

std::string fitHeaderText(const std::string& text, ImFont* font, float maxWidth) {
    if (!font || text.empty()) return text;
    const float size = font->FontSize;
    if (font->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str()).x <= maxWidth) return text;
    std::vector<size_t> boundaries{0};
    for (size_t i = 0; i < text.size();) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        size_t step = 1;
        if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        i = std::min(text.size(), i + step);
        boundaries.push_back(i);
    }
    const std::string ellipsis = "…";
    for (size_t k = boundaries.size(); k-- > 0;) {
        std::string candidate = text.substr(0, boundaries[k]) + ellipsis;
        if (font->CalcTextSizeA(size, FLT_MAX, 0.0f, candidate.c_str()).x <= maxWidth) return candidate;
    }
    return ellipsis;
}

bool isInstrumentalLine(const std::string& text) {
    bool hasNote = false;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == ' ' || c == '\t') { ++i; continue; }
        if (i + 2 < text.size() && c == 0xE2 &&
            static_cast<unsigned char>(text[i + 1]) == 0x99 &&
            (static_cast<unsigned char>(text[i + 2]) == 0xAA ||
             static_cast<unsigned char>(text[i + 2]) == 0xAB ||
             static_cast<unsigned char>(text[i + 2]) == 0x99)) {
            hasNote = true;
            i += 3;
            continue;
        }
        return false;
    }
    return hasNote;
}

} // namespace

void drawLyricsInspectUI(const LyricsUIContext& ctx) {
    const int displayTrackIdx = ctx.displayTrackIdx;
    const glm::vec3& currentThemeAccent = ctx.currentThemeAccent;
    Renderer& renderer = ctx.renderer;
    AudioEngine& audio = ctx.audio;
    const double now = ctx.now;
    double& lastActiveTime = ctx.lastActiveTime;
    const float dt = ctx.dt;
    const int w = ctx.w;
    const int h = ctx.h;
    ImGuiIO& io = ctx.io;

    // Окно текста живёт отдельно от 3D-полёта бокса: появляется после того,
    // как бокс почти остановился, и плавно уходит до начала обратного разворота.
    const bool wantWindow = g_lyricsInspectMode && !g_playlist.empty() && !g_inspectShowFront;
    if (wantWindow) {
        if (g_inspectProgress >= 0.68f) {
            g_lyricsWindowProgress = Animation::advance(g_lyricsWindowProgress, 1.0f, dt / (g_inspectOffscreenBranch ? 0.22f : 0.174f));
        }
    } else {
        g_lyricsWindowProgress = Animation::advance(g_lyricsWindowProgress, 0.0f, dt / (g_inspectOffscreenBranch ? 0.10f : 0.088f));
    }
    const float windowEase = Animation::smoothStep(std::clamp(g_lyricsWindowProgress, 0.0f, 1.0f));
    const float backAlpha = windowEase * (1.0f - glm::smoothstep(0.0f, 0.16f, g_inspectFrontFlip));
    const float windowSlideY = (1.0f - windowEase) * 6.0f;

    // Мягкое затемнение только фона вокруг бокса: начинается сразу после нажатия L
    // и заканчивается, когда окно текста полностью раскрыто. Сам бокс и окно не затемняются.
    const float sceneFocus = Animation::smoothStep(std::clamp(
        0.72f * g_inspectProgress + 0.28f * g_lyricsWindowProgress, 0.0f, 1.0f));
    if (sceneFocus > 0.001f) {
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        if (display.x > 0.0f && display.y > 0.0f) {
            const glm::vec4 liveRect = renderer.getInspectBoxScreenRect();
            const float liveW = (std::max)(liveRect.z - liveRect.x, 1.0f);
            const float liveH = (std::max)(liveRect.w - liveRect.y, 1.0f);
            const float centerX = (liveRect.x + liveRect.z) * 0.5f;
            const float centerY = (liveRect.y + liveRect.w) * 0.5f;
            const float settle = Animation::smootherStep(std::clamp(g_inspectProgress, 0.0f, 1.0f));
            const float extraPad = 4.0f + 36.0f * (1.0f - settle);
            const float halfW = liveW * 0.5f / 0.95f + extraPad;
            const float halfH = liveH * 0.5f / 0.95f + extraPad;
            const float holeMinX = std::clamp(centerX - halfW, 0.0f, display.x);
            const float holeMaxX = std::clamp(centerX + halfW, 0.0f, display.x);
            const float holeMinY = std::clamp(centerY - halfH, 0.0f, display.y);
            const float holeMaxY = std::clamp(centerY + halfH, 0.0f, display.y);
            const float minMargin = (std::min)(
                (std::min)(holeMinX, holeMinY),
                (std::min)(display.x - holeMaxX, display.y - holeMaxY));
            const float feather = std::clamp(minMargin * 0.85f, 18.0f, 110.0f);
            const float dimAlpha = 0.14f * sceneFocus;

            const float xs[6] = {
                0.0f,
                std::clamp(holeMinX - feather, 0.0f, display.x),
                holeMinX, holeMaxX,
                std::clamp(holeMaxX + feather, 0.0f, display.x),
                display.x
            };
            const float ys[6] = {
                0.0f,
                std::clamp(holeMinY - feather, 0.0f, display.y),
                holeMinY, holeMaxY,
                std::clamp(holeMaxY + feather, 0.0f, display.y),
                display.y
            };
            auto axisMask = [feather](float v, float lo, float hi) {
                if (v > lo && v < hi) return 1.0f;
                if (v <= lo - feather || v >= hi + feather) return 0.0f;
                return v < lo ? 1.0f - (lo - v) / feather : 1.0f - (v - hi) / feather;
            };
            float mx[6], my[6];
            for (int i = 0; i < 6; ++i) {
                mx[i] = axisMask(xs[i], holeMinX, holeMaxX);
                my[i] = axisMask(ys[i], holeMinY, holeMaxY);
            }
            auto dimColor = [&](int xi, int yi) -> ImU32 {
                const float m = 1.0f - mx[xi] * my[yi];
                const int a = static_cast<int>(std::clamp(dimAlpha * m, 0.0f, 1.0f) * 255.0f + 0.5f);
                return IM_COL32(0, 0, 0, a);
            };
            ImDrawList* bgdl = ImGui::GetBackgroundDrawList();
            for (int yi = 0; yi < 5; ++yi) {
                if (ys[yi + 1] - ys[yi] <= 0.25f) continue;
                for (int xi = 0; xi < 5; ++xi) {
                    if (xs[xi + 1] - xs[xi] <= 0.25f) continue;
                    bgdl->AddRectFilledMultiColor(
                        ImVec2(xs[xi], ys[yi]), ImVec2(xs[xi + 1], ys[yi + 1]),
                        dimColor(xi, yi), dimColor(xi + 1, yi),
                        dimColor(xi + 1, yi + 1), dimColor(xi, yi + 1));
                }
            }
        }
    }

    if (displayTrackIdx >= 0 && displayTrackIdx < static_cast<int>(g_playlist.size()) && g_inspectProgress > 0.35f) {
        const float reveal = glm::smoothstep(0.36f, 0.42f, g_inspectProgress);
        const float frontFade = 1.0f - glm::smoothstep(0.0f, 0.25f, g_inspectFrontFlip);
        const float backdropAlpha = reveal * frontFade;
        if (backdropAlpha > 0.001f) {
            const auto& backdropTrack = g_playlist[displayTrackIdx];
            const GLuint backdropTex = getLyricsBackdropTexture(backdropTrack);
            if (backdropTex) {
                const auto quad = renderer.getInspectBackdropQuad();
                const float darken = std::clamp(g_lyricsBackdropDarken, 0.0f, 1.0f);
                const int darkByte = static_cast<int>(darken * 255.0f + 0.5f);
                const int alphaByte = static_cast<int>(std::clamp(backdropAlpha, 0.0f, 1.0f) * 255.0f + 0.5f);
                ImDrawList* backdropDrawList = ImGui::GetBackgroundDrawList();
                backdropDrawList->AddImageQuad(
                    (ImTextureID)(intptr_t)backdropTex,
                    ImVec2(quad[0].x, quad[0].y), ImVec2(quad[1].x, quad[1].y),
                    ImVec2(quad[2].x, quad[2].y), ImVec2(quad[3].x, quad[3].y),
                    ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1),
                    IM_COL32(darkByte, darkByte, darkByte, alphaByte));
            }
        }
    }

    static bool cachedBoxRectValid = false;
    static glm::vec4 cachedBoxRect(0.0f);
    static ImVec2 cachedDisplaySize(0.0f, 0.0f);
    if (g_lyricsWindowProgress <= 0.0f) cachedBoxRectValid = false;
    if (g_lyricsWindowProgress > 0.0f && !g_playlist.empty()) {
        const auto& curTrack = g_playlist[displayTrackIdx];
        const ImVec2 displaySize = ImGui::GetIO().DisplaySize;
        if (!cachedBoxRectValid || displaySize.x != cachedDisplaySize.x ||
            displaySize.y != cachedDisplaySize.y) {
            cachedBoxRect = renderer.getFinalInspectBoxScreenRect();
            cachedDisplaySize = displaySize;
            cachedBoxRectValid = true;
        }
        const glm::vec4 boxRect = cachedBoxRect;
        float boxW = boxRect.z - boxRect.x;
        float boxH = boxRect.w - boxRect.y;

        if (boxW > 120.0f && boxH > 120.0f) {
            auto lyricsSnapshot = g_lyricsFetcher.getLyrics(curTrack.widePath);
            if (lyricsSnapshot->status == LyricsStatus::None) {
                triggerAutoLyricsForTrack(displayTrackIdx, audio);
                lyricsSnapshot = g_lyricsFetcher.getLyrics(curTrack.widePath);
            }
            const auto& lyr = *lyricsSnapshot;

            int scaleTier = 0;
            if (boxH >= 800.0f) scaleTier = 2;
            else if (boxH >= 540.0f) scaleTier = 1;

            ImFont* fontBase = (scaleTier == 2 && g_fontMainLarge) ? g_fontMainLarge :
                               (scaleTier == 1 && g_fontMainMed) ? g_fontMainMed : g_fontMain;
            ImFont* fontTitle = (scaleTier == 2 && g_fontTitleLarge) ? g_fontTitleLarge :
                                (scaleTier == 1 && g_fontTitleMed) ? g_fontTitleMed : g_fontTitleBold;
            ImFont* fontArtist = (scaleTier == 2 && g_fontArtistLarge) ? g_fontArtistLarge :
                                 (scaleTier == 1 && g_fontArtistMed) ? g_fontArtistMed : g_fontArtistMedium;
            ImFont* fontLyrics = g_boldInterfaceFont
                ? (scaleTier == 2 ? g_fontLyricsLargeBold : scaleTier == 1 ? g_fontLyricsMedBold : g_fontLyricsRegularBold)
                : (scaleTier == 2 ? g_fontLyricsLarge : scaleTier == 1 ? g_fontLyricsMed : g_fontLyricsRegular);
            ImFont* fontLyricsActive = g_boldInterfaceFont
                ? (scaleTier == 2 ? g_fontLyricsActiveLargeBold : scaleTier == 1 ? g_fontLyricsActiveMedBold : g_fontLyricsActiveRegularBold)
                : (scaleTier == 2 ? g_fontLyricsActiveLarge : scaleTier == 1 ? g_fontLyricsActiveMed : g_fontLyricsActiveRegular);

            ImGui::SetNextWindowPos(ImVec2(boxRect.x, boxRect.y + windowSlideY), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(boxW, boxH), ImGuiCond_Always);

            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.45f * backAlpha));
            ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.75f * backAlpha));
            ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.95f * backAlpha));

            ImGui::Begin("##BackOfBoxLyricsSurface", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);
            if (fontBase) ImGui::PushFont(fontBase);

            ImDrawList* bdl = ImGui::GetWindowDrawList();
            ImVec2 wp = ImGui::GetWindowPos();

            const float panelInset = std::clamp((std::min)(boxW, boxH) * 0.010f, 3.0f, 5.5f);
            const ImVec2 panelMin(wp.x + panelInset, wp.y + panelInset);
            const ImVec2 panelMax(wp.x + boxW - panelInset, wp.y + boxH - panelInset);
            const float panelW = panelMax.x - panelMin.x;
            const float panelH = panelMax.y - panelMin.y;
            const float panelRounding = (scaleTier == 2) ? 16.0f : 14.0f;

            // Цельный тёмный вкладыш на всю обратную грань, под прозрачным бортиком бокса.

            const float padX = std::clamp(panelW * 0.075f, 24.0f, 64.0f);
            const float padRight = padX * 0.85f;
            const float padTop = (scaleTier == 2) ? 20.0f : ((scaleTier == 1) ? 16.0f : 14.0f);
            const float padBottom = (scaleTier == 2) ? 24.0f : ((scaleTier == 1) ? 18.0f : 16.0f);

            const float btnSz = (scaleTier == 2) ? 28.0f : ((scaleTier == 1) ? 24.0f : 22.0f);
            const float closeBtnX = panelMax.x - padRight - btnSz;
            const float retryBtnX = closeBtnX - btnSz - 4.0f;
            const float btnY = panelMin.y + padTop - 2.0f;
            const ImVec2 buttonSize(btnSz, btnSz);
            const ImVec4 buttonAccent(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1.0f);

            ImGui::SetCursorPos(ImVec2(closeBtnX - wp.x, btnY - wp.y));
            if (IconButton("##CloseInspectBox", IconType::CloseWin, buttonSize, false, buttonAccent, backAlpha)) {
                g_lyricsInspectMode = false;
                g_annotationActiveLine = -1;
                lastActiveTime = now;
            }
            if (ImGui::IsItemHovered()) showItemTooltip("Закрыть текст песни");

            struct RefreshButtonAnimState {
                enum class Phase { Idle, Searching, MorphResult, Holding, MorphBack };
                std::wstring path;
                Phase phase = Phase::Idle;
                uint64_t token = 0;
                LyricsRefreshOutcome outcome = LyricsRefreshOutcome::None;
                bool hasOutcome = false;
                double phaseTime = 0.0;
                float spinAngle = 0.0f;
                float spinSpeed = 0.0f;
                float morphStartAngle = 0.0f;
                float morphStartSpeed = 0.0f;
                float morphTargetAngle = 0.0f;
                float morphDuration = 0.70f;
            };
            static RefreshButtonAnimState refreshAnim;
            static float refreshTipAlpha = 0.0f;
            static std::string refreshTipText;

            if (refreshAnim.path != curTrack.widePath) {
                if (!refreshAnim.path.empty()) {
                    g_lyricsFetcher.clearRefreshState(refreshAnim.path);
                }
                refreshAnim = RefreshButtonAnimState{};
                refreshAnim.path = curTrack.widePath;
                refreshTipAlpha = 0.0f;
                refreshTipText.clear();
            }

            const double rdt = std::clamp(static_cast<double>(ctx.dt), 0.0, 0.05);
            constexpr double kMinSearchTime = 0.62;
            constexpr double kMorphDuration = 0.70;
            constexpr double kHoldDuration = 1.70;
            constexpr double kReturnDuration = 0.50;
            constexpr float kMaxSpinSpeed = 8.6f;
            constexpr float kSpinAccel = 5.2f;
            constexpr float kTwoPi = 6.28318530718f;

            auto refreshStatus = g_lyricsFetcher.getRefreshStatus(curTrack.widePath);
            if (refreshAnim.phase == RefreshButtonAnimState::Phase::Idle) {
                if (refreshStatus.outcome == LyricsRefreshOutcome::Pending && refreshStatus.requestId != 0) {
                    refreshAnim.token = refreshStatus.requestId;
                    refreshAnim.phase = RefreshButtonAnimState::Phase::Searching;
                    refreshAnim.phaseTime = 0.0;
                    refreshAnim.spinAngle = 0.0f;
                    refreshAnim.spinSpeed = 0.0f;
                }
            } else if (refreshAnim.phase == RefreshButtonAnimState::Phase::Searching) {
                refreshAnim.phaseTime += rdt;
                if (refreshStatus.requestId == refreshAnim.token) {
                    if (refreshStatus.outcome != LyricsRefreshOutcome::Pending &&
                        refreshStatus.outcome != LyricsRefreshOutcome::None) {
                        refreshAnim.outcome = refreshStatus.outcome;
                        refreshAnim.hasOutcome = true;
                    }
                } else if (refreshStatus.requestId != 0 &&
                           refreshStatus.outcome == LyricsRefreshOutcome::Pending) {
                    // Новый запрос того же трека заменил текущий — продолжаем вращение до финала.
                    refreshAnim.token = refreshStatus.requestId;
                    refreshAnim.outcome = LyricsRefreshOutcome::None;
                    refreshAnim.hasOutcome = false;
                } else if (refreshAnim.token != 0) {
                    refreshAnim.outcome = LyricsRefreshOutcome::NoChange;
                    refreshAnim.hasOutcome = true;
                }

                const float accel = 1.0f - std::exp(-kSpinAccel * static_cast<float>(rdt));
                refreshAnim.spinSpeed += (kMaxSpinSpeed - refreshAnim.spinSpeed) * accel;
                refreshAnim.spinAngle += refreshAnim.spinSpeed * static_cast<float>(rdt);
                if (refreshAnim.spinAngle > kTwoPi * 64.0f) {
                    refreshAnim.spinAngle -= kTwoPi * 64.0f;
                }
                lastActiveTime = now;

                if (refreshAnim.hasOutcome && refreshAnim.phaseTime >= kMinSearchTime) {
                    refreshAnim.phase = RefreshButtonAnimState::Phase::MorphResult;
                    refreshAnim.phaseTime = 0.0;
                    refreshAnim.morphStartAngle = refreshAnim.spinAngle;
                    refreshAnim.morphStartSpeed = refreshAnim.spinSpeed;
                    refreshAnim.morphDuration = static_cast<float>(kMorphDuration);
                    const float minAdvance = refreshAnim.spinSpeed * refreshAnim.morphDuration / 3.0f + 0.06f;
                    const float target = std::ceil((refreshAnim.spinAngle + minAdvance) / kTwoPi) * kTwoPi;
                    refreshAnim.morphTargetAngle = target;
                }
            } else if (refreshAnim.phase == RefreshButtonAnimState::Phase::MorphResult) {
                refreshAnim.phaseTime += rdt;
                lastActiveTime = now;
                if (refreshAnim.phaseTime >= kMorphDuration) {
                    refreshAnim.phase = RefreshButtonAnimState::Phase::Holding;
                    refreshAnim.phaseTime = 0.0;
                }
            } else if (refreshAnim.phase == RefreshButtonAnimState::Phase::Holding) {
                refreshAnim.phaseTime += rdt;
                if (refreshAnim.phaseTime >= kHoldDuration) {
                    refreshAnim.phase = RefreshButtonAnimState::Phase::MorphBack;
                    refreshAnim.phaseTime = 0.0;
                }
            } else if (refreshAnim.phase == RefreshButtonAnimState::Phase::MorphBack) {
                refreshAnim.phaseTime += rdt;
                lastActiveTime = now;
                if (refreshAnim.phaseTime >= kReturnDuration) {
                    const std::wstring keepPath = refreshAnim.path;
                    refreshAnim = RefreshButtonAnimState{};
                    refreshAnim.path = keepPath;
                }
            }

            RefreshButtonVisual refreshVisual;
            int resultKind = 0;
            ImVec4 resultColor(1.0f, 1.0f, 1.0f, 1.0f);
            if (refreshAnim.outcome == LyricsRefreshOutcome::Updated) {
                resultKind = 1;
                resultColor = ImVec4(0.56f, 0.94f, 0.70f, 1.0f);
            } else if (refreshAnim.outcome == LyricsRefreshOutcome::NoChange) {
                resultKind = 2;
                resultColor = ImVec4(0.62f, 0.67f, 0.76f, 0.82f);
            } else if (refreshAnim.outcome == LyricsRefreshOutcome::Error) {
                resultKind = 3;
                resultColor = ImVec4(0.98f, 0.74f, 0.32f, 1.0f);
            }
            refreshVisual.resultKind = resultKind;
            refreshVisual.resultColor = resultColor;

            if (refreshAnim.phase == RefreshButtonAnimState::Phase::Searching) {
                refreshVisual.rotation = refreshAnim.spinAngle;
            } else if (refreshAnim.phase == RefreshButtonAnimState::Phase::MorphResult) {
                const float T = (std::max)(refreshAnim.morphDuration, 0.01f);
                const float u = std::clamp(static_cast<float>(refreshAnim.phaseTime) / T, 0.0f, 1.0f);
                const float u2 = u * u;
                const float u3 = u2 * u;
                const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
                const float h10 = u3 - 2.0f * u2 + u;
                const float h01 = -2.0f * u3 + 3.0f * u2;
                refreshVisual.rotation = h00 * refreshAnim.morphStartAngle +
                                          h10 * T * refreshAnim.morphStartSpeed +
                                          h01 * refreshAnim.morphTargetAngle;
                const float eased = Animation::smoothStep(u);
                refreshVisual.morph = eased;
                refreshVisual.colorMix = eased;
                refreshVisual.iconScale = 1.0f + 0.10f * std::sin(3.14159265f * u);
            } else if (refreshAnim.phase == RefreshButtonAnimState::Phase::Holding) {
                refreshVisual.morph = 1.0f;
                refreshVisual.colorMix = 1.0f;
                const float t = static_cast<float>(refreshAnim.phaseTime);
                refreshVisual.iconScale = 1.0f + 0.14f * std::exp(-6.0f * t) * std::sin(16.0f * t);
            } else if (refreshAnim.phase == RefreshButtonAnimState::Phase::MorphBack) {
                const float u = std::clamp(static_cast<float>(refreshAnim.phaseTime / kReturnDuration), 0.0f, 1.0f);
                const float eased = Animation::smoothStep(u);
                refreshVisual.morph = 1.0f - eased;
                refreshVisual.colorMix = 1.0f - eased;
                refreshVisual.iconScale = 1.0f - 0.04f * std::sin(3.14159265f * u);
            }

            const bool allowRefreshPress = refreshAnim.phase == RefreshButtonAnimState::Phase::Idle;
            ImGui::SetCursorPos(ImVec2(retryBtnX - wp.x, btnY - wp.y));
            if (RefreshLyricsButton("##RetryLyrics", buttonSize, buttonAccent, backAlpha, 0.0f,
                                    allowRefreshPress, refreshVisual) && allowRefreshPress) {
                int durSec = static_cast<int>(std::round(audio.getDuration()));
                const uint64_t token = g_lyricsFetcher.forceRefresh(
                    curTrack.widePath, curTrack.title, curTrack.artist, durSec, curTrack.hasEmbeddedLyrics);
                if (token != 0) {
                    refreshAnim.token = token;
                    refreshAnim.phase = RefreshButtonAnimState::Phase::Searching;
                    refreshAnim.phaseTime = 0.0;
                    refreshAnim.spinAngle = 0.0f;
                    refreshAnim.spinSpeed = 0.0f;
                    refreshAnim.outcome = LyricsRefreshOutcome::None;
                    refreshAnim.hasOutcome = false;
                }
                lastActiveTime = now;
            }
            const auto refreshStatusText = [&]() -> const char* {
                if (refreshAnim.phase == RefreshButtonAnimState::Phase::Searching) return "Поиск текста…";
                if (refreshAnim.outcome == LyricsRefreshOutcome::Updated) return "Текст обновлён";
                if (refreshAnim.outcome == LyricsRefreshOutcome::NoChange) return "Более подходящего текста не найдено";
                if (refreshAnim.outcome == LyricsRefreshOutcome::Error) return "Не удалось обновить текст";
                return "Найти текст заново";
            };
            const bool autoTipVisible =
                refreshAnim.phase == RefreshButtonAnimState::Phase::Searching ||
                refreshAnim.phase == RefreshButtonAnimState::Phase::MorphResult ||
                refreshAnim.phase == RefreshButtonAnimState::Phase::Holding;
            if (autoTipVisible) {
                refreshTipText = refreshStatusText();
            }
            const float autoTipTarget = autoTipVisible ? 1.0f : 0.0f;
            if (refreshTipAlpha != autoTipTarget) {
                refreshTipAlpha = Animation::advance(refreshTipAlpha, autoTipTarget,
                    static_cast<float>(rdt) / (autoTipTarget > refreshTipAlpha ? 0.16f : 0.26f));
                if (std::abs(refreshTipAlpha - autoTipTarget) <= 0.001f) {
                    refreshTipAlpha = autoTipTarget;
                }
                lastActiveTime = now;
            }
            const bool refreshHovered = ImGui::IsItemHovered();
            if (refreshTipAlpha > 0.001f && !refreshTipText.empty()) {
                showPinnedItemTooltip(refreshTipText.c_str(), refreshTipAlpha);
            } else if (refreshHovered) {
                showItemTooltip(refreshStatusText());
            }

            // Плашка источника под кнопками «Закрыть» и «Найти текст заново».
            const bool showSource =
                (lyr.status == LyricsStatus::FoundPlain || lyr.status == LyricsStatus::FoundSynced) &&
                !lyr.sourceBadge.empty();
            ImFont* sourceFont = g_fontUiSmallBold ? g_fontUiSmallBold : fontArtist;
            ImVec2 sourceTextMin(0.0f, 0.0f);
            if (showSource && sourceFont) {
                const std::string sourceText = "Источник: " + lyr.sourceBadge;
                const float sourceFontSize = sourceFont->FontSize;
                const ImVec2 sourceTextSize = sourceFont->CalcTextSizeA(
                    sourceFontSize, FLT_MAX, 0.0f, sourceText.c_str());
                sourceTextMin.x = closeBtnX + btnSz - sourceTextSize.x;
                sourceTextMin.y = btnY + btnSz + 5.0f;
                bdl->AddText(sourceFont, sourceFontSize,
                    ImVec2(std::round(sourceTextMin.x), std::round(sourceTextMin.y)),
                    ImColor(0.78f, 0.83f, 0.92f, 0.80f * backAlpha), sourceText.c_str());
            }

            // Шапка: обложка + название/исполнитель.
            const float coverSize = (scaleTier == 2) ? 54.0f : ((scaleTier == 1) ? 46.0f : 40.0f);
            const ImVec2 coverMin(panelMin.x + padX, panelMin.y + padTop);
            const ImVec2 coverMax(coverMin.x + coverSize, coverMin.y + coverSize);
            const float coverRounding = coverSize * 0.16f;
            if (const GLuint coverTex = g_coverTextures.textureFor(curTrack)) {
                bdl->AddImageRounded((ImTextureID)(intptr_t)coverTex, coverMin, coverMax,
                                     ImVec2(0, 1), ImVec2(1, 0), IM_COL32_WHITE, coverRounding);
            } else {
                bdl->AddRectFilled(coverMin, coverMax,
                    ImColor(curTrack.accentColor.r * 0.48f, curTrack.accentColor.g * 0.48f,
                            curTrack.accentColor.b * 0.48f, 0.95f * backAlpha), coverRounding);
            }
            bdl->AddRect(coverMin, coverMax, ImColor(1.0f, 1.0f, 1.0f, 0.16f * backAlpha), coverRounding, 0, 1.0f);

            const float headerTextX = coverMax.x + ((scaleTier == 2) ? 14.0f : 10.0f);
            const float headerRightLimit = (showSource && sourceFont)
                ? (std::min)(retryBtnX, sourceTextMin.x) : retryBtnX;
            const float headerTextMaxW = (std::max)(60.0f, headerRightLimit - headerTextX - 12.0f);
            const std::string titleShown = fitHeaderText(curTrack.title, fontTitle, headerTextMaxW);
            const std::string artistShown = fitHeaderText(curTrack.artist, fontArtist, headerTextMaxW);
            const float titleFontSize = fontTitle ? fontTitle->FontSize : 20.0f;
            const float artistFontSize = fontArtist ? fontArtist->FontSize : 15.0f;
            const float titleY = coverMin.y + 1.0f;
            const float artistY = titleY + titleFontSize + 2.0f;

            if (fontTitle) ImGui::PushFont(fontTitle);
            ImGui::SetCursorPos(ImVec2(headerTextX - wp.x, titleY - wp.y));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.97f, 0.98f, 1.0f, 0.98f * backAlpha));
            ImGui::TextUnformatted(titleShown.c_str());
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered() && !curTrack.title.empty()) showItemTooltip(curTrack.title.c_str());
            if (fontTitle) ImGui::PopFont();

            if (fontArtist) ImGui::PushFont(fontArtist);
            ImGui::SetCursorPos(ImVec2(headerTextX - wp.x, artistY - wp.y));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.74f, 0.79f, 0.88f, 0.74f * backAlpha));
            ImGui::TextUnformatted(artistShown.c_str());
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered() && !curTrack.artist.empty()) showItemTooltip(curTrack.artist.c_str());
            if (fontArtist) ImGui::PopFont();

            const float headerBottom = (std::max)(coverMax.y, artistY + artistFontSize + 2.0f);
            const float contentTop = headerBottom + ((scaleTier == 2) ? 20.0f : ((scaleTier == 1) ? 15.0f : 13.0f));
            const float contentBottom = panelMax.y - padBottom;
            const float contentH = (std::max)(40.0f, contentBottom - contentTop);
            const float contentX = panelMin.x + padX;
            const float contentW = (std::max)(1.0f, panelW - padX - padRight);

            static std::wstring lyricsScrollPath;
            static LyricsStatus lyricsScrollStatus = LyricsStatus::None;
            static float manualScrollTarget = 0.0f;
            static float manualScrollFrom = 0.0f;
            static double manualScrollStarted = 0.0;
            static double lyricsManualUntil = 0.0;
            static bool followingKaraoke = false;
            static float autoScrollFrom = 0.0f;
            static float autoScrollTarget = 0.0f;
            static double autoScrollStarted = 0.0;
            static float autoScrollDuration = 0.25f;
            const bool lyricsReady = lyr.status == LyricsStatus::FoundPlain || lyr.status == LyricsStatus::FoundSynced;
            if (lyricsScrollPath != curTrack.widePath || (lyricsReady && lyricsScrollStatus != lyr.status)) {
                lyricsScrollPath = curTrack.widePath;
                lyricsScrollStatus = lyr.status;
                g_annotationActiveLine = -1;
                g_annotationCardHasSnapshot = false;
                g_annotationCardSnapshot.clear();
                g_annotationCardRectValid = false;
                g_annotationCardAnim = 0.0f;
                manualScrollTarget = manualScrollFrom = 0.0f;
                manualScrollStarted = now;
                followingKaraoke = false;
                lyricsManualUntil = 0.0;
                ImGui::SetNextWindowScroll(ImVec2(0, 0));
            }

            if (lyr.status == LyricsStatus::FoundPlain && g_annotationActiveLine >= 0) {
                bool activeValid = false;
                for (const auto& ann : lyr.annotations) {
                    if (ann.lineStart >= 0 && ann.lineStart <= g_annotationActiveLine &&
                        ann.lineEnd >= g_annotationActiveLine) {
                        activeValid = true;
                        break;
                    }
                }
                if (!activeValid) g_annotationActiveLine = -1;
            }
            if (lyr.status != LyricsStatus::FoundPlain) {
                g_annotationCardHasSnapshot = false;
                g_annotationCardSnapshot.clear();
                g_annotationCardRectValid = false;
                g_annotationCardAnim = 0.0f;
            }

            constexpr float lyricsClipPadX = 10.0f;
            ImGui::SetCursorPos(ImVec2(contentX - lyricsClipPadX - wp.x, contentTop - wp.y));
            ImGui::BeginChild("##LyricsScrollRegion", ImVec2(contentW + lyricsClipPadX * 2.0f, contentH), false,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            const float regionW = ImGui::GetContentRegionAvail().x;
            static LyricsLayout lyricsLayout;
            const bool syncedLyrics = lyr.status == LyricsStatus::FoundSynced;
    const auto isPlainSectionLine = [](const std::string& text) {
        const char* begin = text.c_str();
        const char* end = begin + text.size();
        while (begin < end && (*begin == ' ' || *begin == '\t' || *begin == '\r')) ++begin;
        while (end > begin && (*(end - 1) == ' ' || *(end - 1) == '\t' || *(end - 1) == '\r')) --end;
        return begin < end && *begin == '[' && *(end - 1) == ']';
    };
    bool plainHasSections = false;
    if (!syncedLyrics) {
        for (const auto& line : lyr.lines) {
            if (isPlainSectionLine(line.text)) {
                plainHasSections = true;
                break;
            }
        }
    }
    const bool enhancedPlain = !syncedLyrics && !plainHasSections;
            float karaokeScroll = -1.0f;
            const float wrapWidth = contentW - 4.0f;
            ImFont* regular = fontLyrics ? fontLyrics : ImGui::GetFont();
            ImFont* headingFont = fontTitle ? fontTitle : ImGui::GetFont();
            ImFont* activeFont = fontLyricsActive ? fontLyricsActive : regular;
    ImFont* plainFont = fontLyrics;
    if (scaleTier == 2) {
        plainFont = g_boldInterfaceFont
            ? (g_fontLyricsMedBold ? g_fontLyricsMedBold : fontLyrics)
            : (g_fontLyricsMed ? g_fontLyricsMed : fontLyrics);
    } else {
        plainFont = g_boldInterfaceFont
            ? (g_fontLyricsRegularBold ? g_fontLyricsRegularBold : fontLyrics)
            : (g_fontLyricsRegular ? g_fontLyricsRegular : fontLyrics);
    }
    if (!syncedLyrics) {
        ImFont* plainHeading = (scaleTier == 2) ? g_fontTitleMed : g_fontTitleBold;
        if (plainHeading) headingFont = plainHeading;
    }
    ImFont* layoutFont = syncedLyrics ? regular : plainFont;
            int activeKaraokeIdx = -1;
            if (syncedLyrics && !lyr.lines.empty()) {
                const float curSec = audio.getPlaybackPosition();
                const auto nextLine = std::upper_bound(lyr.lines.begin(), lyr.lines.end(), curSec + 0.12f,
                    [](float time, const LyricLine& line) { return time < line.timeSec; });
                activeKaraokeIdx = std::clamp(static_cast<int>(nextLine - lyr.lines.begin()) - 1,
                    0, static_cast<int>(lyr.lines.size()) - 1);
            }
            if (!lyr.lines.empty()) {
                lyricsLayout.update(lyricsSnapshot, (std::max)(1.0f, std::floor(wrapWidth)), scaleTier,
                    layoutFont, headingFont, activeKaraokeIdx, activeFont, enhancedPlain);
            }

            if (lyr.status == LyricsStatus::Loading && lyr.lines.empty()) {
                const char* loadMsg = "Поиск текста (LRCLIB / Genius)...";
                const float midY = contentH * 0.36f;
                ImGui::SetCursorPos(ImVec2(0.0f, midY));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.82f, 0.86f, 0.94f, 0.85f * backAlpha));
                ImGui::TextUnformatted(loadMsg);
                ImGui::PopStyleColor();
                ImDrawList* cdl = ImGui::GetWindowDrawList();
                ImVec2 cwp = ImGui::GetWindowPos();
                float waveBaseX = cwp.x;
                float waveBaseY = cwp.y + midY + (scaleTier == 2 ? 56.0f : 44.0f);
                float bSpacing = (scaleTier == 2) ? 15.0f : 11.0f;
                float bWidth = (scaleTier == 2) ? 7.0f : 5.0f;
                for (int b = 0; b < 5; ++b) {
                    float hWave = (scaleTier == 2 ? 8.0f : 6.0f) + (scaleTier == 2 ? 16.0f : 12.0f) *
                        std::abs(std::sin(static_cast<float>(now) * 6.0f + b * 0.9f));
                    cdl->AddRectFilled(
                        ImVec2(waveBaseX + b * bSpacing, waveBaseY - hWave),
                        ImVec2(waveBaseX + b * bSpacing + bWidth, waveBaseY + hWave),
                        ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, backAlpha),
                        2.5f);
                }
            } else if (lyr.status == LyricsStatus::NotFound || lyr.status == LyricsStatus::None || lyr.lines.empty()) {
                const char* nfMsg = (lyr.status == LyricsStatus::None)
                    ? "Загрузка информации о тексте..." : "Текст для этого трека не найден";
                ImGui::SetCursorPos(ImVec2(0.0f, contentH * 0.40f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.76f, 0.80f, 0.88f, 0.72f * backAlpha));
                ImGui::TextUnformatted(nfMsg);
                ImGui::PopStyleColor();
            } else if (lyr.status == LyricsStatus::FoundSynced) {
                const int activeIdx = activeKaraokeIdx;
                const float karaokeTopPad = scaleTier == 2 ? 24.0f : (scaleTier == 1 ? 18.0f : 14.0f);
    ImGui::Dummy(ImVec2(1.0f, karaokeTopPad));
                const float originY = ImGui::GetCursorPosY();
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                ImDrawList* cdl = ImGui::GetWindowDrawList();
                const auto [first, end] = lyricsLayout.visibleRows(
                    cdl->GetClipRectMin().y - origin.y - 4.0f,
                    cdl->GetClipRectMax().y - origin.y + 4.0f);
                for (int i = first; i < end; ++i) {
                    const bool isCurrent = (i == activeIdx);
                    const int dist = (activeIdx >= 0) ? std::abs(i - activeIdx) : i + 2;
                    const auto& row = lyricsLayout.row(i);
                    const float rowH = row.height;
                    ImGui::SetCursorPosY(originY + lyricsLayout.offset(i));
                    ImGui::PushID(i);
                    const bool lineClicked = ImGui::InvisibleButton("##KaraokeLineBtn", ImVec2(regionW, rowH));
                    const bool lineHovered = ImGui::IsItemHovered();
                    ImGui::PopID();

                    if (lineClicked) {
                        float dur = audio.getDuration();
                        if (dur > 0.0f) {
                            audio.seekTo(std::clamp(lyr.lines[i].timeSec / dur, 0.0f, 1.0f));
                        }
                    }

                    const float rowCenter = origin.y + lyricsLayout.offset(i) + rowH * 0.5f;
                    const float edgeFade = glm::smoothstep(0.0f, 64.0f, rowCenter - contentTop) *
                                           glm::smoothstep(0.0f, 64.0f, contentBottom - rowCenter);
                    float baseAlpha = 0.50f;
                    if (dist <= 0) baseAlpha = 1.0f;
                    else if (dist == 1) baseAlpha = 0.50f;
                    else if (dist == 2) baseAlpha = 0.35f;
                    else baseAlpha = std::clamp(0.28f - static_cast<float>(dist - 3) * 0.05f, 0.10f, 0.25f);
                    if (!isCurrent && lineHovered) baseAlpha = (std::max)(baseAlpha, 0.72f);
                    const float alpha = baseAlpha * (isCurrent ? 1.0f : edgeFade) * backAlpha;
                    const bool instrumental = isInstrumentalLine(lyr.lines[i].text);
                    const ImVec4 textCol = isCurrent
                        ? ImVec4(1.0f, 1.0f, 1.0f, alpha)
                        : (instrumental
                            ? ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, alpha)
                            : ImVec4(0.94f, 0.96f, 1.0f, alpha));
                    const float textY = origin.y + lyricsLayout.offset(i) + (rowH - row.text.y) * 0.5f - 1.0f;
                    lyricsLayout.drawLeft(cdl, i, regular, contentX, textY, ImColor(textCol));
                }
                ImGui::SetCursorPosY(originY + lyricsLayout.offset(static_cast<int>(lyr.lines.size())));
                ImGui::Dummy(ImVec2(1.0f, contentH * 0.45f));
                if (activeIdx >= 0) {
                    karaokeScroll = originY + lyricsLayout.offset(activeIdx) +
                                    lyricsLayout.row(activeIdx).height * 0.5f - contentH * 0.46f;
                    karaokeScroll = (std::max)(0.0f, karaokeScroll);
                }
            } else {
                // Обычный (несинхронизированный) текст — слева, с плавным краевым затуханием.
                ImGui::Dummy(ImVec2(1.0f, 8.0f));
                ImDrawList* cdl = ImGui::GetWindowDrawList();
                const float originY = ImGui::GetCursorPosY();
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                const auto [first, end] = lyricsLayout.visibleRows(
                    cdl->GetClipRectMin().y - origin.y,
                    cdl->GetClipRectMax().y - origin.y);
                const bool mouseOverCard = g_annotationCardRectValid &&
                    ImGui::IsMouseHoveringRect(g_annotationCardRectMin, g_annotationCardRectMax);
                int hoveredLine = -1;
                for (int i = first; i < end; ++i) {
                    const std::string& txt = lyr.lines[i].text;
                    if (txt.empty()) continue;
                    const auto& row = lyricsLayout.row(i);
                    const bool annotated = std::any_of(lyr.annotations.begin(), lyr.annotations.end(),
                        [i](const LyricAnnotation& a) {
                            return a.lineStart >= 0 && a.lineStart <= i && a.lineEnd >= i;
                        });
                    const float rowTop = origin.y + row.offset;
                    constexpr float annotationPadX = 8.0f;
                    const float rowW = row.text.x + annotationPadX * 2.0f;
                    const ImVec2 rowMin(contentX - annotationPadX, rowTop);
                    const ImVec2 rowMax(contentX + row.text.x + annotationPadX, rowTop + row.height);
                    bool hovered = false;
                    if (annotated) {
                        ImGui::PushID(i);
                        ImGui::SetCursorScreenPos(rowMin);
                        ImGui::InvisibleButton("##annLine", ImVec2((std::max)(1.0f, rowW), (std::max)(1.0f, row.height)));
                        hovered = ImGui::IsItemHovered() && !mouseOverCard;
                        ImGui::PopID();
                    }
                    if (hovered) {
                        hoveredLine = i;
                        g_annotationActiveLine = i;
                        g_annotationHoverTime = now;
                        g_annotationAnchor = ImVec2(contentX + row.text.x + 6.0f, rowTop + row.height * 0.5f);
                        g_annotationAnchorValid = true;
                        lastActiveTime = now;
                    } else if (annotated && g_annotationActiveLine == i) {
                        g_annotationAnchor = ImVec2(contentX + row.text.x + 6.0f, rowTop + row.height * 0.5f);
                        g_annotationAnchorValid = true;
                    }
                    const bool active = annotated && g_annotationActiveLine == i;
                    if (annotated) {
                        const float bgAlpha = active ? 0.17f : (hovered ? 0.12f : 0.075f);
                        cdl->AddRectFilled(rowMin, rowMax,
                            ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b,
                                    bgAlpha * backAlpha), 8.0f);
                        const float outlineAlpha = active ? 0.48f : (hovered ? 0.34f : 0.22f);
                        cdl->AddRect(rowMin, rowMax,
                            ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b,
                                    outlineAlpha * backAlpha), 8.0f, 0, 1.0f);
                    }
                    ImFont* font = row.heading ? headingFont : layoutFont;
                    const float textY = rowTop + (row.heading ? 2.0f : 0.0f);
                    const ImColor color = row.heading
                        ? ImColor(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 0.92f * backAlpha)
                        : (annotated
                            ? ImColor(0.98f, 0.99f, 1.0f, 0.96f * backAlpha)
                            : ImColor(0.94f, 0.96f, 1.0f, 0.92f * backAlpha));
                    lyricsLayout.drawLeft(cdl, i, font, contentX, textY, color);
                }
                if (hoveredLine < 0 && g_annotationActiveLine >= 0) {
                    if (mouseOverCard) {
                        g_annotationHoverTime = now;
                    } else if (now - g_annotationHoverTime > 0.12) {
                        g_annotationActiveLine = -1;
                    }
                }
                ImGui::SetCursorPosY(originY + lyricsLayout.offset(static_cast<int>(lyr.lines.size())));
                ImGui::Dummy(ImVec2(1.0f, 20.0f));
            }

            const float scrollMax = ImGui::GetScrollMaxY();
            const float currentScroll = ImGui::GetScrollY();
            if (ImGui::IsWindowHovered() && io.MouseWheel != 0.0f && scrollMax > 0.0f) {
                if (followingKaraoke || now >= lyricsManualUntil) {
                    manualScrollTarget = currentScroll;
                }
                const float step = std::clamp(contentH * 0.132f, 39.6f, 83.6f);
                manualScrollFrom = currentScroll;
                manualScrollTarget -= io.MouseWheel * step;
                manualScrollStarted = now;
                lyricsManualUntil = now + 2.2;
                followingKaraoke = false;
            }

            float nextScroll = currentScroll;
            if (karaokeScroll >= 0.0f && now >= lyricsManualUntil) {
                const float target = std::round(std::clamp(karaokeScroll, 0.0f, scrollMax));
                if (!followingKaraoke || target != autoScrollTarget) {
                    autoScrollFrom = currentScroll;
                    autoScrollTarget = target;
                    autoScrollStarted = now;
                    autoScrollDuration = std::clamp(
                        0.20f + std::abs(target - currentScroll) * 0.00055f, 0.20f, 0.42f);
                    followingKaraoke = true;
                }
                const float progress = std::clamp(
                    static_cast<float>(now - autoScrollStarted) / autoScrollDuration, 0.0f, 1.0f);
                nextScroll = ImLerp(autoScrollFrom, autoScrollTarget, Animation::smoothStep(progress));
            } else {
                if (followingKaraoke) {
                    manualScrollTarget = manualScrollFrom = currentScroll;
                    followingKaraoke = false;
                }
                manualScrollTarget = std::clamp(manualScrollTarget, 0.0f, scrollMax);
                constexpr float manualScrollDuration = 0.18f;
                const float progress = std::clamp(
                    static_cast<float>(now - manualScrollStarted) / manualScrollDuration, 0.0f, 1.0f);
                const float remaining = 1.0f - progress;
                nextScroll = ImLerp(manualScrollFrom, manualScrollTarget, 1.0f - remaining * remaining);
            }
            nextScroll = std::round(std::clamp(nextScroll, 0.0f, scrollMax));
            if (nextScroll != currentScroll) {
                ImGui::SetScrollY(nextScroll);
                lastActiveTime = now;
            }
            ImGui::EndChild();

            if (fontBase) ImGui::PopFont();
            ImGui::End();
            ImGui::PopStyleColor(7);

                bool annotationCardLive = false;
                if (lyr.status == LyricsStatus::FoundPlain && g_annotationActiveLine >= 0 &&
                    g_annotationAnchorValid) {
                    g_annotationCardSnapshot.clear();
                    g_annotationCardAnyVerified = false;
                    for (const auto& ann : lyr.annotations) {
                        if (ann.lineStart >= 0 && ann.lineStart <= g_annotationActiveLine &&
                            ann.lineEnd >= g_annotationActiveLine) {
                            g_annotationCardSnapshot.push_back(ann);
                            if (ann.verified) g_annotationCardAnyVerified = true;
                        }
                    }
                    if (!g_annotationCardSnapshot.empty()) {
                        annotationCardLive = true;
                        g_annotationCardHasSnapshot = true;
                    } else {
                        g_annotationActiveLine = -1;
                        g_annotationCardSnapshot.clear();
                    }
                }

                if (annotationCardLive) {
                    ImFont* bodyFont = g_fontMainMed ? g_fontMainMed : (g_fontMain ? g_fontMain : ImGui::GetFont());
                    ImFont* smallFont = g_fontUiSmallBold ? g_fontUiSmallBold : bodyFont;
                    const ImVec2 disp = ImGui::GetIO().DisplaySize;
                    const float padX = 16.0f, padY = 12.0f;
                    float cardW = 360.0f;
                    cardW = std::min(cardW, std::max(1.0f, disp.x - 24.0f));
                    const float wrapW = std::max(80.0f, cardW - padX * 2.0f);
                    auto measure = [&](ImFont* f, const std::string& s) -> float {
                        if (!f || s.empty()) return 0.0f;
                        return f->CalcTextSizeA(f->FontSize, 1e9f, wrapW, s.c_str()).y;
                    };
                    float headerH = smallFont->FontSize;
                    if (g_annotationCardAnyVerified) {
                        const float badgeH = smallFont->CalcTextSizeA(
                            smallFont->FontSize, FLT_MAX, 0.0f, "Verified").y + 5.0f;
                        headerH = std::max(headerH, badgeH);
                    }
                    float estimatedH = padY * 2.0f + headerH + 4.0f;
                    for (size_t ai = 0; ai < g_annotationCardSnapshot.size(); ++ai) {
                        if (ai > 0) estimatedH += 10.0f;
                        const auto& ann = g_annotationCardSnapshot[ai];
                        estimatedH += measure(bodyFont, ann.text);
                    }
                    const float maxH = std::max(1.0f, disp.y - 24.0f);
                    const float cardH = std::min(std::max(estimatedH, 76.0f), maxH);
                    float cardX = g_annotationAnchor.x + 18.0f;
                    float cardY = g_annotationAnchor.y - cardH * 0.45f;
                    cardX = std::clamp(cardX, 10.0f, std::max(10.0f, disp.x - cardW - 10.0f));
                    cardY = std::clamp(cardY, 10.0f, std::max(10.0f, disp.y - cardH - 10.0f));
                    g_annotationCardRectMin = ImVec2(cardX, cardY);
                    g_annotationCardRectMax = ImVec2(cardX + cardW, cardY + cardH);
                    g_annotationCardRectValid = true;
                } else {
                    g_annotationCardRectValid = false;
                }

                if (g_annotationCardHasSnapshot) {
                    const float target = annotationCardLive ? 1.0f : 0.0f;
                    g_annotationCardAnim = Animation::follow(g_annotationCardAnim, target,
                                                             Animation::followWeight(18.0f, dt));
                    const float appear = Animation::smoothStep(std::clamp(g_annotationCardAnim, 0.0f, 1.0f));
                    const ImVec4 cardAcc(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1.0f);
                    const float cardAlpha = backAlpha * appear;
                    const float cardW = g_annotationCardRectMax.x - g_annotationCardRectMin.x;
                    const float cardH = g_annotationCardRectMax.y - g_annotationCardRectMin.y;
                    const float padX = 16.0f, padY = 12.0f;
                    const ImVec2 cardPos(g_annotationCardRectMin.x + (1.0f - appear) * 8.0f,
                                         g_annotationCardRectMin.y + (1.0f - appear) * 2.0f);
                    const ImVec2 cardEnd(cardPos.x + cardW, cardPos.y + cardH);
                    ImFont* bodyFont = g_fontMainMed ? g_fontMainMed : (g_fontMain ? g_fontMain : ImGui::GetFont());
                    ImFont* smallFont = g_fontUiSmallBold ? g_fontUiSmallBold : bodyFont;
                    ImDrawList* adl = ImGui::GetForegroundDrawList();
                    const ImVec4 cardGlass = CalmGlassSurface(0.0f, cardAlpha, true);
                    DrawFrostedBackdropSurface(*adl, cardPos, cardEnd, 18.0f, 0, cardGlass,
                                               cardAlpha, w, h);
                    adl->AddRect(cardPos, cardEnd,
                                 ImColor(cardAcc.x, cardAcc.y, cardAcc.z, 0.34f * cardAlpha),
                                 18.0f, 0, 1.0f);
                    if (appear > 0.002f && cardAlpha > 0.001f) {
                        const float wrapW = std::max(80.0f, cardW - padX * 2.0f);
                        const float headerX = cardPos.x + padX;
                        const float headerY = cardPos.y + padY;
                        const char* headerText = "ПОЯСНЕНИЕ";
                        const float headerTextH = smallFont->FontSize;
                        adl->AddText(smallFont, headerTextH, ImVec2(std::round(headerX), std::round(headerY)),
                                     ImColor(cardAcc.x, cardAcc.y, cardAcc.z, 0.95f * cardAlpha), headerText);
                        float headerH = headerTextH;
                        if (g_annotationCardAnyVerified) {
                            const char* badgeText = "Verified";
                            const ImVec2 ts = smallFont->CalcTextSizeA(smallFont->FontSize, FLT_MAX, 0.0f, badgeText);
                            const float textW = smallFont->CalcTextSizeA(smallFont->FontSize, FLT_MAX, 0.0f, headerText).x;
                            const float bw = ts.x + 14.0f;
                            const float bh = ts.y + 5.0f;
                            const ImVec2 bp(headerX + textW + 8.0f, headerY + (headerTextH - bh) * 0.5f);
                            adl->AddRectFilled(bp, ImVec2(bp.x + bw, bp.y + bh),
                                               ImColor(cardAcc.x, cardAcc.y, cardAcc.z, 0.14f * cardAlpha), bh * 0.5f);
                            adl->AddRect(bp, ImVec2(bp.x + bw, bp.y + bh),
                                         ImColor(cardAcc.x, cardAcc.y, cardAcc.z, 0.38f * cardAlpha), bh * 0.5f,
                                         0, 1.0f);
                            adl->AddText(smallFont, smallFont->FontSize, ImVec2(bp.x + 7.0f, bp.y + 2.5f),
                                         ImColor(std::min(1.0f, cardAcc.x + 0.12f),
                                                 std::min(1.0f, cardAcc.y + 0.12f),
                                                 std::min(1.0f, cardAcc.z + 0.12f), 0.95f * cardAlpha),
                                         badgeText);
                            headerH = std::max(headerH, bh);
                        }
                        float y = std::round(headerY + headerH + 4.0f);
                        for (size_t ai = 0; ai < g_annotationCardSnapshot.size(); ++ai) {
                            const LyricAnnotation& ann = g_annotationCardSnapshot[ai];
                            if (ai > 0) y += 10.0f;
                            adl->AddText(bodyFont, bodyFont->FontSize, ImVec2(std::round(headerX), y),
                                         ImColor(0.945f, 0.962f, 1.0f, 0.97f * cardAlpha),
                                         ann.text.c_str(), nullptr, wrapW);
                            y += bodyFont->CalcTextSizeA(bodyFont->FontSize, FLT_MAX, wrapW,
                                                         ann.text.c_str()).y;
                        }
                    }

                    if (!annotationCardLive && g_annotationCardAnim < 0.01f) {
                        g_annotationCardHasSnapshot = false;
                        g_annotationCardSnapshot.clear();
                        g_annotationCardRectValid = false;
                        g_annotationCardAnim = 0.0f;
                    }
                }
            }
        }
}

namespace {

struct MiniTextFit {
    ImFont* font = nullptr;
    const char* text = nullptr;
    std::string truncated;
    float width = 0.0f;
};

float miniMeasure(ImFont* font, const char* text) {
    if (!font || !text) return 0.0f;
    return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, text).x;
}

std::string miniTruncate(const std::string& src, ImFont* font, float maxWidth) {
    if (!font || src.empty()) return {};
    std::vector<size_t> bounds;
    bounds.push_back(0);
    for (size_t i = 0; i < src.size();) {
        const unsigned char c = static_cast<unsigned char>(src[i]);
        size_t step = 1;
        if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        i = std::min(src.size(), i + step);
        bounds.push_back(i);
    }
    for (size_t k = bounds.size(); k-- > 0;) {
        std::string candidate = src.substr(0, bounds[k]);
        candidate += "…";
        if (miniMeasure(font, candidate.c_str()) <= maxWidth) return candidate;
    }
    return "…";
}

void miniFitText(const std::string& text, ImFont* const* candidates, int candidateCount,
                 float maxWidth, MiniTextFit& out) {
    ImFont* chosen = nullptr;
    for (int i = 0; i < candidateCount; ++i) {
        ImFont* font = candidates[i];
        if (!font) continue;
        chosen = font;
        const float width = miniMeasure(font, text.c_str());
        if (width <= maxWidth) {
            out.font = font;
            out.truncated.clear();
            out.text = text.c_str();
            out.width = width;
            return;
        }
    }
    if (!chosen) chosen = ImGui::GetFont();
    out.font = chosen;
    out.truncated = miniTruncate(text, chosen, maxWidth);
    out.text = out.truncated.c_str();
    out.width = miniMeasure(chosen, out.text);
}

} // namespace

size_t lyricsBackdropTextureBytes() {
    return g_lyricsBackdropTex ? (64u * 64u * 4u) : 0u;
}

void drawMiniLyricsUI(const MiniLyricsUIContext& ctx) {
    const int w = ctx.w;
    const int h = ctx.h;
    const double now = ctx.now;
    const float dt = ctx.dt;
    ImGuiIO& io = ctx.io;

    const TrackData* track = (ctx.activeTrackIdx >= 0 && ctx.activeTrackIdx < static_cast<int>(g_playlist.size()))
        ? &g_playlist[ctx.activeTrackIdx] : nullptr;
    if (!track) return;

    struct MiniLyricsState {
        std::wstring trackPath;
        int activeLine = -1;
        int prevLine = -1;
        double lineAnimStart = 0.0;
        double sideLineChangeStart = -1.0;
        float lastPlaybackSec = 0.0f;
        float visibility = 0.0f;
        float sideBlend = 0.0f;
        float sideVisibility = 0.0f;
    };
    static MiniLyricsState state;
    constexpr double lineDuration = 0.27;
    constexpr float fadeInDuration = 0.20f;
    constexpr float fadeOutDuration = 0.15f;
    constexpr float sideBlendDuration = 0.42f;
    constexpr float sideFadeInDuration = sideBlendDuration * 0.30f;
    constexpr float sideFadeOutDuration = sideBlendDuration * 0.30f;

    auto markAnimationActive = [&]() {
        if (ctx.animationActive) *ctx.animationActive = true;
    };
    if (!g_miniLyricsEnabled) {
        state.visibility = 0.0f;
        state.activeLine = -1;
        state.prevLine = -1;
        state.sideBlend = 0.0f;
        state.sideVisibility = 0.0f;
        return;
    }
    if (state.trackPath != track->widePath) {
        state.trackPath = track->widePath;
        state.activeLine = -1;
        state.prevLine = -1;
        state.lineAnimStart = now - lineDuration;
        state.sideLineChangeStart = now - 1.0;
        state.lastPlaybackSec = ctx.audio.getPlaybackPosition();
        state.visibility = 0.0f;
        state.sideBlend = 0.0f;
        state.sideVisibility = 0.0f;
    }

    std::shared_ptr<const LyricsResult> lyrics;
    if (ctx.audio.isLoaded()) {
        lyrics = g_lyricsFetcher.getLyrics(track->widePath);
    }
    const bool synced = lyrics && lyrics->status == LyricsStatus::FoundSynced && !lyrics->lines.empty();
    if (!synced) {
        state.activeLine = -1;
        state.prevLine = -1;
        state.visibility = 0.0f;
        state.sideBlend = 0.0f;
        state.sideVisibility = 0.0f;
        return;
    }

    const auto& lines = lyrics->lines;
    const float curSec = ctx.audio.getPlaybackPosition();
    const auto next = std::upper_bound(lines.begin(), lines.end(), curSec + 0.12f,
        [](float time, const LyricLine& line) { return time < line.timeSec; });
    int lineIdx = static_cast<int>(next - lines.begin()) - 1;
    lineIdx = std::clamp(lineIdx, 0, static_cast<int>(lines.size()) - 1);
    const bool jumped = std::abs(curSec - state.lastPlaybackSec) > 0.85f || curSec < state.lastPlaybackSec - 0.12f;
    state.lastPlaybackSec = curSec;
    if (lineIdx != state.activeLine) {
        state.sideLineChangeStart = now;
        if (state.activeLine < 0 || jumped || lineIdx < state.activeLine || std::abs(lineIdx - state.activeLine) != 1) {
            state.activeLine = lineIdx;
            state.prevLine = -1;
            state.lineAnimStart = now - lineDuration;
        } else {
            state.prevLine = state.activeLine;
            state.activeLine = lineIdx;
            state.lineAnimStart = now;
        }
    }

    const bool noticeActive = now < g_noticeUntil;
    const bool targetVisible = synced && !ctx.suppressed && !noticeActive;
    const float targetVisibility = targetVisible ? 1.0f : 0.0f;
    if (state.visibility != targetVisibility) {
        const float duration = targetVisible ? fadeInDuration : fadeOutDuration;
        state.visibility = Animation::advance(state.visibility, targetVisibility, dt / duration);
        markAnimationActive();
    }
    if (state.visibility <= 0.001f) {
        state.sideBlend = 0.0f;
        state.sideVisibility = 0.0f;
        return;
    }

    const float rawP = static_cast<float>((now - state.lineAnimStart) / lineDuration);
    const float animP = std::clamp(rawP, 0.0f, 1.0f);
    if (rawP < 1.0f && state.prevLine >= 0) markAnimationActive();
    if (animP >= 1.0f) state.prevLine = -1;
    const float e = Animation::smoothStep(animP);
    const float vis = Animation::smoothStep(state.visibility);

    const float uiScale = std::min(static_cast<float>(w) / 1380.0f, static_cast<float>(h) / 800.0f);
    const float sideScale = std::max(1.0f, uiScale);
    int fontTier = 0;
    if (uiScale >= 1.60f) fontTier = 3;
    else if (uiScale >= 1.30f) fontTier = 2;
    else if (uiScale >= 1.12f) fontTier = 1;

    ImFont* activeCands[8] = {};
    ImFont* neighborCands[8] = {};
    int activeCount = 0;
    int neighborCount = 0;
    const auto addActive = [&](ImFont* font) { if (font && activeCount < 8) activeCands[activeCount++] = font; };
    const auto addNeighbor = [&](ImFont* font) { if (font && neighborCount < 8) neighborCands[neighborCount++] = font; };

    if (fontTier == 0) {
        addActive(g_fontLyricsRegular);
        addActive(g_fontMainLarge);
        addActive(g_fontSettingsBold);
        addActive(g_fontMainBold ? g_fontMainBold : g_fontMain);
        addNeighbor(g_fontMain);
        addNeighbor(g_fontLibraryToggle);
        addNeighbor(g_fontUiSmallBold);
    } else if (fontTier == 1) {
        addActive(g_fontLyricsActiveRegular);
        addActive(g_fontLyricsRegular);
        addActive(g_fontMainLarge);
        addActive(g_fontSettingsBold);
        addActive(g_fontMainBold);
        addNeighbor(g_fontArtistMed);
        addNeighbor(g_fontMainMed);
        addNeighbor(g_fontMain);
        addNeighbor(g_fontLibraryToggle);
        addNeighbor(g_fontUiSmallBold);
    } else if (fontTier == 2) {
        addActive(g_fontLyricsActiveMed);
        addActive(g_fontLyricsActiveRegular);
        addActive(g_fontLyricsRegular);
        addActive(g_fontMainLarge);
        addActive(g_fontSettingsBold);
        addActive(g_fontMainBold);
        addNeighbor(g_fontLyricsRegular);
        addNeighbor(g_fontArtistLarge);
        addNeighbor(g_fontArtistMed);
        addNeighbor(g_fontMainMed);
        addNeighbor(g_fontMain);
        addNeighbor(g_fontLibraryToggle);
        addNeighbor(g_fontUiSmallBold);
    } else {
        addActive(g_fontLyricsActiveLarge);
        addActive(g_fontLyricsActiveMed);
        addActive(g_fontLyricsActiveRegular);
        addActive(g_fontLyricsRegular);
        addActive(g_fontMainLarge);
        addActive(g_fontMainBold);
        addNeighbor(g_fontLyricsMed);
        addNeighbor(g_fontLyricsRegular);
        addNeighbor(g_fontArtistLarge);
        addNeighbor(g_fontArtistMed);
        addNeighbor(g_fontMain);
        addNeighbor(g_fontLibraryToggle);
        addNeighbor(g_fontUiSmallBold);
    }
    if (activeCount == 0 && g_fontMain) addActive(g_fontMain);
    if (neighborCount == 0 && g_fontMain) addNeighbor(g_fontMain);

    ImFont* activeFont = activeCands[0];
    ImFont* neighborFont = neighborCands[0];
    const float activeH = activeFont ? activeFont->FontSize : 24.0f;
    const float neighborH = neighborFont ? neighborFont->FontSize : 16.0f;
    ImFont* sideFont = nullptr;
    if (fontTier == 0) {
        sideFont = g_fontLyricsRegular ? g_fontLyricsRegular : (g_fontMainLarge ? g_fontMainLarge : (g_fontMainMed ? g_fontMainMed : activeFont));
    } else if (fontTier == 1) {
        sideFont = g_fontLyricsMed ? g_fontLyricsMed : (g_fontLyricsRegular ? g_fontLyricsRegular : activeFont);
    } else if (fontTier == 2) {
        sideFont = g_fontLyricsLarge ? g_fontLyricsLarge : (g_fontLyricsMed ? g_fontLyricsMed : activeFont);
    } else {
        sideFont = g_fontLyricsActiveLarge ? g_fontLyricsActiveLarge : (g_fontLyricsLarge ? g_fontLyricsLarge : activeFont);
    }
    ImFont* sideActiveFont = sideFont ? sideFont : activeFont;
    ImFont* sideNeighborFont = sideActiveFont;
    const float sideActiveH = sideActiveFont ? sideActiveFont->FontSize : activeH;

    float regionTop = std::round(static_cast<float>(h) * 0.765f) + std::max(3.0f, static_cast<float>(h) * 0.005f);
    float regionBottom = ctx.dockTopY - std::max(10.0f, static_cast<float>(h) * 0.0175f);
    if (regionBottom - regionTop < activeH) {
        const float centerY = (regionTop + regionBottom) * 0.5f;
        regionTop = centerY - activeH * 0.5f;
        regionBottom = centerY + activeH * 0.5f;
    }
    const float availableH = regionBottom - regionTop;
    if (availableH < activeH) return;

    bool showNeighbors = true;
    float gap = std::max(4.0f, std::round(activeH * 0.16f));
    if (availableH < activeH + neighborH * 2.0f + gap * 2.0f) {
        const float gapBudget = availableH - activeH - neighborH * 2.0f;
        if (gapBudget >= 2.0f) gap = gapBudget * 0.5f;
        else { showNeighbors = false; gap = 0.0f; }
    }
    const float blockH = showNeighbors ? neighborH * 2.0f + activeH + gap * 2.0f : activeH;
    const float blockTop = regionTop + (availableH - blockH) * 0.5f;
    float prevCenterY = blockTop + activeH * 0.5f;
    float activeCenterY = prevCenterY;
    float nextCenterY = prevCenterY;
    if (showNeighbors) {
        prevCenterY = blockTop + neighborH * 0.5f;
        activeCenterY = blockTop + neighborH + gap + activeH * 0.5f;
        nextCenterY = blockTop + neighborH + gap + activeH + gap + neighborH * 0.5f;
    }

    const float sideMargin = std::clamp(static_cast<float>(w) * 0.07f, 28.0f, 140.0f);
    const float bottomMaxTextWidth = std::max(120.0f, std::min(static_cast<float>(w) - sideMargin * 2.0f, 980.0f));

    struct SideRow {
        const char* ptr = nullptr;
        int len = 0;
        ImFont* font = nullptr;
        float height = 0.0f;
        float width = 0.0f;
        float top = 0.0f;
        int lineIndex = 0;
    };
    struct SideCache {
        const void* lyricsKey = nullptr;
        std::wstring trackPath;
        float width = -1.0f;
        ImFont* font = nullptr;
        int layoutActiveLine = -2;
        std::vector<SideRow> allRows;
        std::vector<int> lineRowStart;
        float sideX = 0.0f;
        float blockTop = 0.0f;
        float blockH = 0.0f;
        float maxRowW = 0.0f;
        bool fits = false;
    };
    static SideCache sideCache;
    static bool sideWindowValid = false;
    static float sideWindowX = 0.0f;
    static float sideWindowMaxRowW = 0.0f;
    static float sideWindowBlockH = 0.0f;
    static int sideWindowFirstLine = 0;
    static int sideWindowLastLine = 0;
    static int sideShownActiveLine = -1;
    static int sideEmphasisPrevLine = -1;
    static double sideEmphasisStart = 0.0;
    static float sideScrollFromTop = 0.0f;
    static float sideScrollToTop = 0.0f;
    static float sideScrollFromBlockTop = 0.0f;
    static float sideScrollToBlockTop = 0.0f;
    static double sideScrollStart = 0.0;
    static bool sideScrollInit = false;
    static float sideAnimatedTop = 0.0f;
    static float sideAnimatedBlockTop = 0.0f;
    static float sideScrollFromH = 0.0f;
    static float sideScrollToH = 0.0f;
    static float sideAnimatedBlockH = 0.0f;

    glm::vec4 lastBox(0.0f);
    bool haveLastBox = false;
    if (ctx.visibleShelfCount > 0) {
        const glm::vec4 rect = ctx.renderer.getBoxScreenRect(ctx.visibleShelfCount - 1, 0.0f, ctx.shelfScroll);
        if (rect.z > rect.x && rect.w > rect.y) {
            lastBox = rect;
            haveLastBox = true;
        }
    }
    const float boxW = haveLastBox ? (lastBox.z - lastBox.x) : 0.0f;
    const float boxHeight = haveLastBox ? (lastBox.w - lastBox.y) : 0.0f;
    const bool lastBoxOnScreen = haveLastBox && lastBox.z > 0.0f && lastBox.x < static_cast<float>(w) &&
                                 lastBox.w > 0.0f && lastBox.y < static_cast<float>(h);

    bool sideTarget = false;
    float sideTargetX = 0.0f;
    float sideTargetBlockTop = 0.0f;
    float sideClipLeft = 0.0f;

    const float sidePad = std::max(16.0f * sideScale, static_cast<float>(w) * 0.015f);
    const float sideRight = static_cast<float>(w) - sidePad;
    const float fixedColumnW = std::clamp(static_cast<float>(w) * 0.26f,
        220.0f * sideScale, 420.0f * sideScale);
    const float topLimit = std::max(76.0f * sideScale, static_cast<float>(h) * 0.12f);
    const float bottomLimit = std::min(ctx.dockTopY - 10.0f, static_cast<float>(h) * 0.765f);
    const float safeH = std::max(0.0f, bottomLimit - topLimit);
    const float sideCenterY = (topLimit + bottomLimit) * 0.5f;
    const float gapX = 32.0f * sideScale;
    const float sideX = lastBoxOnScreen ? (lastBox.z + gapX) : sideWindowX;
    if (lastBoxOnScreen) sideWindowX = sideX;
    const float columnW = fixedColumnW;
    sideClipLeft = lastBoxOnScreen ? std::max(0.0f, lastBox.z + 1.0f) : 0.0f;
    const float availW = lastBoxOnScreen ? (sideRight - sideX) : 0.0f;
    const bool sideActive = sideWindowValid && state.sideVisibility > 0.001f;
    const float appearMargin = MiniLyricsTransition::kAppearMarginPx * sideScale;
    const bool actualSpaceEnough = lastBoxOnScreen &&
        MiniLyricsTransition::spaceEnough(availW, fixedColumnW, appearMargin, sideActive);

    glm::vec4 targetBox(0.0f);
    bool haveTargetBox = false;
    if (ctx.visibleShelfCount > 0) {
        const glm::vec4 rect = ctx.renderer.getBoxScreenRect(ctx.visibleShelfCount - 1, 0.0f,
            ctx.targetShelfScroll);
        if (rect.z > rect.x && rect.w > rect.y) {
            targetBox = rect;
            haveTargetBox = true;
        }
    }
    const bool targetBoxOnScreen = haveTargetBox && targetBox.z > 0.0f &&
        targetBox.x < static_cast<float>(w) && targetBox.w > 0.0f && targetBox.y < static_cast<float>(h);
    const float targetSideX = targetBoxOnScreen ? (targetBox.z + gapX) : sideWindowX;
    const float targetAvailW = targetBoxOnScreen ? (sideRight - targetSideX) : 0.0f;
    const bool targetSpaceEnough = targetBoxOnScreen &&
        MiniLyricsTransition::spaceEnough(targetAvailW, fixedColumnW, appearMargin, sideActive);
    const bool spaceEnough = actualSpaceEnough && targetSpaceEnough;

    if (safeH >= activeH) {
        if (fixedColumnW > 1.0f) {
            const bool baseSame = sideCache.lyricsKey == lyrics.get() &&
                sideCache.trackPath == track->widePath && !sideCache.allRows.empty();
            const bool keyChanged = !baseSame || sideCache.font != sideActiveFont ||
                std::abs(sideCache.width - columnW) > 1.0f;
            if (keyChanged) {
                sideCache.lyricsKey = lyrics.get();
                sideCache.trackPath = track->widePath;
                sideCache.width = columnW;
                sideCache.font = sideActiveFont;
                sideCache.allRows.clear();
            sideCache.layoutActiveLine = -2;
                sideCache.lineRowStart.assign(lines.size() + 1, 0);
                sideCache.fits = false;
                sideWindowValid = false;
                sideScrollInit = false;
                sideEmphasisPrevLine = -1;
                sideShownActiveLine = state.activeLine;

                const float rowGap = std::max(4.0f * sideScale, sideActiveH * 0.16f);
                float rowTop = 0.0f;
                for (int li = 0; li < static_cast<int>(lines.size()); ++li) {
                    sideCache.lineRowStart[li] = static_cast<int>(sideCache.allRows.size());
                    if (!sideActiveFont) continue;
                    const std::string& text = lines[li].text;
                    const char* base = text.data();
                    const char* end = base + text.size();
                    const char* p = base;
                    while (p < end) {
                        while (p < end && (*p == ' ' || *p == '\t')) ++p;
                        if (p >= end) break;
                        const char* start = p;
                        const char* cursor = p;
                        const char* lastSpace = nullptr;
                        const char* rowEnd = p;
                        const char* nextStart = end;
                        bool broke = false;
                        while (cursor < end) {
                            unsigned int cp = 0;
                            int adv = ImTextCharFromUtf8(&cp, cursor, end);
                            if (adv <= 0) adv = 1;
                            const char* nextCp = cursor + adv;
                            if (nextCp > end) nextCp = end;
                            const float px = sideActiveFont->CalcTextSizeA(sideActiveFont->FontSize, FLT_MAX, 0.0f, start, nextCp).x;
                            if (px > columnW && nextCp > start) {
                                if (lastSpace && lastSpace > start) {
                                    rowEnd = lastSpace;
                                    nextStart = lastSpace + 1;
                                } else if (cursor > start) {
                                    rowEnd = cursor;
                                    nextStart = cursor;
                                } else {
                                    rowEnd = nextCp;
                                    nextStart = nextCp;
                                }
                                broke = true;
                                break;
                            }
                            rowEnd = nextCp;
                            nextStart = nextCp;
                            if (cp == ' ' || cp == '\t') lastSpace = cursor;
                            cursor = nextCp;
                        }
                        if (!broke) {
                            rowEnd = end;
                            nextStart = end;
                        }
                        const char* trimmed = rowEnd;
                        while (trimmed > start && (trimmed[-1] == ' ' || trimmed[-1] == '\t')) --trimmed;
                        if (trimmed > start) {
                            const float width = sideActiveFont->CalcTextSizeA(sideActiveFont->FontSize, FLT_MAX, 0.0f, start, trimmed).x;
                            if (!sideCache.allRows.empty()) rowTop += sideCache.allRows.back().height + rowGap;
                            SideRow row;
                            row.ptr = start;
                            row.len = static_cast<int>(trimmed - start);
                            row.font = sideActiveFont;
                            row.height = sideActiveFont->FontSize;
                            row.width = width;
                            row.top = rowTop;
                            row.lineIndex = li;
                            sideCache.allRows.push_back(row);
                        }
                        if (nextStart <= p) break;
                        p = nextStart;
                    }
                }
                sideCache.lineRowStart[lines.size()] = static_cast<int>(sideCache.allRows.size());
            }
            if (!sideCache.allRows.empty() && sideCache.layoutActiveLine != state.activeLine) {
                const float rowGap = std::max(4.0f * sideScale, sideActiveH * 0.16f);
                float rowTop = 0.0f;
                for (size_t i = 0; i < sideCache.allRows.size(); ++i) {
                    SideRow& row = sideCache.allRows[i];
                    const bool isActive = row.lineIndex == state.activeLine;
                    row.font = isActive ? sideActiveFont : (sideNeighborFont ? sideNeighborFont : sideActiveFont);
                    row.height = row.font ? row.font->FontSize : sideActiveH;
                    if (i > 0) rowTop += sideCache.allRows[i - 1].height + rowGap;
                    row.top = rowTop;
                }
                sideCache.layoutActiveLine = state.activeLine;
            }
            if (!sideCache.allRows.empty() && sideCache.lyricsKey == lyrics.get()) {
                const float layoutW = sideCache.width;
                auto windowFits = [&](int radius, float& outTop, float& outH, float& outMaxW, int& outFirst, int& outLast) -> bool {
                    const int lineCount = static_cast<int>(lines.size());
                    const int first = std::max(0, state.activeLine - radius);
                    const int last = std::min(lineCount - 1, state.activeLine + radius);
                    if (first > last || sideCache.lineRowStart.empty()) return false;
                    const int r0 = sideCache.lineRowStart[first];
                    const int r1 = sideCache.lineRowStart[last + 1];
                    if (r0 >= r1) return false;
                    outTop = sideCache.allRows[r0].top;
                    outH = sideCache.allRows[r1 - 1].top + sideCache.allRows[r1 - 1].height - outTop;
                    outMaxW = 0.0f;
                    for (int r = r0; r < r1; ++r) outMaxW = std::max(outMaxW, sideCache.allRows[r].width);
                    outFirst = first;
                    outLast = last;
                    return outMaxW <= layoutW + 0.5f;
                };
                float candTop = 0.0f, candH = 0.0f, candMaxW = 0.0f;
                int candFirst = 0, candLast = 0;
                bool found = windowFits(2, candTop, candH, candMaxW, candFirst, candLast);
                if (!found) found = windowFits(1, candTop, candH, candMaxW, candFirst, candLast);
                if (found && candH <= safeH && spaceEnough) {
                    sideTarget = true;
                    sideTargetX = sideX;
                    sideTargetBlockTop = std::clamp(sideCenterY - candH * 0.5f, topLimit, bottomLimit - candH);
                    sideCache.sideX = sideTargetX;
                    sideCache.blockTop = sideTargetBlockTop;
                    sideCache.blockH = candH;
                    sideCache.maxRowW = candMaxW;
                    sideCache.fits = true;
                    if (!sideWindowValid || !sideScrollInit) {
                        sideWindowValid = true;
                        sideWindowFirstLine = candFirst;
                        sideWindowLastLine = candLast;
                        sideWindowMaxRowW = candMaxW;
                        sideWindowBlockH = candH;
                        sideWindowX = sideTargetX;
                        sideScrollFromTop = candTop;
                        sideScrollToTop = candTop;
                        sideScrollFromBlockTop = sideTargetBlockTop;
                        sideScrollToBlockTop = sideTargetBlockTop;
                        sideScrollFromH = candH;
                        sideScrollToH = candH;
                        sideAnimatedTop = candTop;
                        sideAnimatedBlockTop = sideTargetBlockTop;
                        sideAnimatedBlockH = candH;
                        sideScrollStart = now;
                        sideScrollInit = true;
                        sideShownActiveLine = state.activeLine;
                        sideEmphasisPrevLine = -1;
                    } else {
                        const bool changed = std::abs(candTop - sideScrollToTop) > 0.25f ||
                            std::abs(sideTargetBlockTop - sideScrollToBlockTop) > 0.25f ||
                            std::abs(candH - sideScrollToH) > 0.25f;
                        sideWindowFirstLine = candFirst;
                        sideWindowLastLine = candLast;
                        sideWindowMaxRowW = candMaxW;
                        sideWindowBlockH = candH;
                        sideWindowX = sideTargetX;
                        if (changed) {
                            const float scrollP = std::clamp(static_cast<float>((now - sideScrollStart) / 0.32), 0.0f, 1.0f);
                            const float oldEase = Animation::smootherStep(scrollP);
                            sideScrollFromTop = ImLerp(sideScrollFromTop, sideScrollToTop, oldEase);
                            sideScrollFromBlockTop = ImLerp(sideScrollFromBlockTop, sideScrollToBlockTop, oldEase);
                            sideScrollFromH = ImLerp(sideScrollFromH, sideScrollToH, oldEase);
                            sideScrollToTop = candTop;
                            sideScrollToBlockTop = sideTargetBlockTop;
                            sideScrollToH = candH;
                            sideScrollStart = now;
                        }
                    }
                } else {
                    sideCache.fits = false;
                    sideTarget = false;
                }
            }
        }
    }    if (sideTarget && sideScrollInit) {
        const float scrollP = std::clamp(static_cast<float>((now - sideScrollStart) / 0.32), 0.0f, 1.0f);
        if (scrollP < 1.0f) markAnimationActive();
        const float scrollEase = Animation::smootherStep(scrollP);
        sideAnimatedTop = ImLerp(sideScrollFromTop, sideScrollToTop, scrollEase);
        sideAnimatedBlockTop = ImLerp(sideScrollFromBlockTop, sideScrollToBlockTop, scrollEase);
        sideAnimatedBlockH = ImLerp(sideScrollFromH, sideScrollToH, scrollEase);
    }
    const float targetSideBlend = sideTarget ? 1.0f : 0.0f;
    if (state.sideBlend != targetSideBlend) {
        state.sideBlend = Animation::advance(state.sideBlend, targetSideBlend, dt / sideBlendDuration);
        markAnimationActive();
    }

    float hideDuration = sideFadeOutDuration;
    if (!sideTarget) {
        float availWRate = 0.0f;
        if (lastBoxOnScreen && std::abs(ctx.shelfScrollVelocity) > 0.001f && ctx.visibleShelfCount > 0) {
            const float lookahead = 0.02f;
            const glm::vec4 futureRect = ctx.renderer.getBoxScreenRect(ctx.visibleShelfCount - 1, 0.0f,
                ctx.shelfScroll + ctx.shelfScrollVelocity * lookahead);
            const bool futureOnScreen = futureRect.z > 0.0f && futureRect.x < static_cast<float>(w) &&
                                        futureRect.w > futureRect.y;
            float futureAvailW = 0.0f;
            if (futureOnScreen) {
                futureAvailW = sideRight - (futureRect.z + gapX);
            } else if (futureRect.z <= 0.0f) {
                // Коробка ушла влево за экран — справа от неё места становится больше, а не меньше.
                futureAvailW = sideRight;
            }
            availWRate = (futureAvailW - availW) / lookahead;
        }
        const bool actualHasSpace = lastBoxOnScreen && availW >= fixedColumnW;
        hideDuration = MiniLyricsTransition::hideDuration(
            sideFadeOutDuration, availW - fixedColumnW, availWRate, actualHasSpace);
    }

    if (sideTarget) {
        state.sideVisibility = MiniLyricsTransition::advanceVisibility(
            state.sideVisibility, true, dt, sideFadeInDuration, sideFadeOutDuration);
        if (state.sideVisibility > 0.0f && state.sideVisibility < 1.0f) markAnimationActive();
    } else {
        state.sideVisibility = MiniLyricsTransition::advanceVisibility(
            state.sideVisibility, false, dt, sideFadeInDuration, hideDuration);
        if (state.sideVisibility > 0.0f) markAnimationActive();
    }
    if (!sideTarget && state.sideBlend <= 0.001f) {
        sideWindowValid = false;
        sideScrollInit = false;
        state.sideVisibility = 0.0f;
    }
    const float sideEase = Animation::smootherStep(state.sideBlend);
    const float sideAppear = MiniLyricsTransition::sideAlpha(state.sideVisibility);
    const float bottomFade = 1.0f - sideAppear;
    const bool sideModeVisual = state.sideVisibility > 0.001f && sideWindowValid &&
                                sideCache.lyricsKey == lyrics.get() && !sideCache.allRows.empty();
    const ImVec4 ink = ImLerp(ImVec4(0.93f, 0.95f, 0.98f, 1.0f), ImVec4(0.14f, 0.16f, 0.20f, 1.0f), ctx.themeEase);
    glm::vec3 accent = ctx.currentThemeAccent;
    const float lum = 0.2126f * accent.r + 0.7152f * accent.g + 0.0722f * accent.b;
    glm::vec3 darkAcc = accent;
    if (lum < 0.50f) darkAcc = glm::mix(accent, glm::vec3(0.95f, 0.96f, 0.99f), std::clamp((0.50f - lum) / 0.50f, 0.0f, 1.0f));
    glm::vec3 lightAcc = accent;
    if (lum > 0.45f) lightAcc = glm::mix(accent, glm::vec3(0.12f, 0.14f, 0.18f), std::clamp((lum - 0.45f) / 0.55f, 0.0f, 1.0f));
    const glm::vec3 adjusted = glm::mix(darkAcc, lightAcc, ctx.themeEase);
    const ImVec4 activeColor(adjusted.r, adjusted.g, adjusted.b, 1.0f);

    const int activeIdx = state.activeLine;
    const int prevIdx = activeIdx - 1;
    const int nextIdx = activeIdx + 1;
    float contentW = std::min(bottomMaxTextWidth, miniMeasure(activeFont, lines[activeIdx].text.c_str()));
    if (showNeighbors) {
        if (prevIdx >= 0) contentW = std::max(contentW, std::min(bottomMaxTextWidth, miniMeasure(neighborFont, lines[prevIdx].text.c_str())));
        if (nextIdx < static_cast<int>(lines.size())) contentW = std::max(contentW, std::min(bottomMaxTextWidth, miniMeasure(neighborFont, lines[nextIdx].text.c_str())));
    }

    bool hovered = false;
    if (sideEase >= 0.5f && sideModeVisual) {
        const float padX = 16.0f;
        const float padY = 8.0f;
        const float hitLeft = sideWindowX - padX;
        const float hitRight = sideWindowX + sideWindowMaxRowW + padX;
        const float hitTop = sideAnimatedBlockTop - padY;
        const float hitBottom = sideAnimatedBlockTop + sideAnimatedBlockH + padY;
        const bool mouseIn = io.MousePos.x >= hitLeft && io.MousePos.x <= hitRight &&
                             io.MousePos.y >= hitTop && io.MousePos.y <= hitBottom;
        hovered = targetVisible && vis > 0.35f && mouseIn && !io.WantCaptureMouse &&
                  !ctx.pointerBlocked;
    } else {
        const float hitHalfW = contentW * 0.5f + 18.0f;
        const float hitTop = blockTop - 8.0f;
        const float hitBottom = blockTop + blockH + 8.0f;
        const bool mouseIn = io.MousePos.x >= static_cast<float>(w) * 0.5f - hitHalfW &&
                             io.MousePos.x <= static_cast<float>(w) * 0.5f + hitHalfW &&
                             io.MousePos.y >= hitTop && io.MousePos.y <= hitBottom;
        hovered = targetVisible && vis > 0.35f && mouseIn && !io.WantCaptureMouse &&
                  !ctx.pointerBlocked;
    }
    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            g_lyricsInspectMode = true;
            g_annotationActiveLine = -1;
            g_inspectShowFront = false;
            triggerAutoLyricsForTrack(ctx.activeTrackIdx, ctx.audio);
            ctx.lastActiveTime = now;
        }
    }

    const float hoverBoost = hovered ? 1.0f : 0.0f;
    const ImVec4 hoverTarget = ctx.themeEase > 0.5f ? ImVec4(0.05f, 0.06f, 0.08f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
    const ImVec4 activeDraw = ImLerp(activeColor, hoverTarget, 0.12f * hoverBoost);

    ImDrawList* dl = ImGui::GetBackgroundDrawList();

    if (bottomFade > 0.002f) {
        const float bottomVis = vis * bottomFade;
        const float bottomHoverBoost = (sideEase < 0.5f) ? hoverBoost : 0.0f;
        const ImVec4 bottomActiveDraw = ImLerp(activeColor, hoverTarget, 0.12f * bottomHoverBoost);
        const float prevAlpha = (0.38f + 0.06f * bottomHoverBoost) * bottomVis;
        const float nextAlpha = (0.44f + 0.06f * bottomHoverBoost) * bottomVis;
        const float activeAlpha = bottomVis;
        const float bottomAppear = Animation::smoothStep(std::clamp(state.visibility, 0.0f, 1.0f));
        const float bottomOffsetY = (1.0f - bottomAppear) * 12.0f * sideScale +
            (1.0f - bottomFade) * 8.0f * sideScale;
        dl->PushClipRect(ImVec2(0.0f, regionTop), ImVec2(static_cast<float>(w), regionBottom), true);
        const auto drawBottomRole = [&](const std::string& text, bool activeRole, float centerY, const ImVec4& color, float alpha) {
            if (alpha <= 0.002f) return;
            MiniTextFit fit;
            miniFitText(text, activeRole ? activeCands : neighborCands,
                        activeRole ? activeCount : neighborCount, bottomMaxTextWidth, fit);
            if (!fit.font || !fit.text) return;
            const float x = std::round(static_cast<float>(w) * 0.5f - fit.width * 0.5f);
            const float y = std::round(centerY + bottomOffsetY - fit.font->FontSize * 0.5f);
            dl->AddText(fit.font, fit.font->FontSize, ImVec2(x, y),
                ImGui::GetColorU32(ImVec4(color.x, color.y, color.z, color.w * alpha)), fit.text);
        };
        const float lineStep = neighborH + gap;
        if (state.prevLine >= 0 && showNeighbors && e < 1.0f) {
            const int oldActive = state.prevLine;
            const int newActive = state.activeLine;
            if (oldActive - 1 >= 0) {
                const float y = prevCenterY - lineStep * 0.9f * e;
                drawBottomRole(lines[oldActive - 1].text, false, y, ink, prevAlpha * (1.0f - e));
            }
            {
                const float y = prevCenterY + (activeCenterY - prevCenterY) * (1.0f - e);
                drawBottomRole(lines[oldActive].text, true, y, ImLerp(bottomActiveDraw, ink, e), activeAlpha * (1.0f - e));
                drawBottomRole(lines[oldActive].text, false, y, ink, prevAlpha * e);
            }
            {
                const float y = nextCenterY + (activeCenterY - nextCenterY) * e;
                drawBottomRole(lines[newActive].text, false, y, ink, nextAlpha * (1.0f - e));
                drawBottomRole(lines[newActive].text, true, y, ImLerp(ink, bottomActiveDraw, e), activeAlpha * e);
            }
            if (newActive + 1 < static_cast<int>(lines.size())) {
                const float y = nextCenterY + lineStep * 0.9f * (1.0f - e);
                drawBottomRole(lines[newActive + 1].text, false, y, ink, nextAlpha * e);
            }
        } else {
            if (showNeighbors && prevIdx >= 0) drawBottomRole(lines[prevIdx].text, false, prevCenterY, ink, prevAlpha);
            drawBottomRole(lines[activeIdx].text, true, activeCenterY, bottomActiveDraw, activeAlpha);
            if (showNeighbors && nextIdx < static_cast<int>(lines.size())) drawBottomRole(lines[nextIdx].text, false, nextCenterY, ink, nextAlpha);
        }
        dl->PopClipRect();
    }

    if (sideModeVisual) {
        const int activeLine = state.activeLine;
        if (sideShownActiveLine != activeLine) {
            if (sideShownActiveLine >= 0 && std::abs(activeLine - sideShownActiveLine) == 1) {
                sideEmphasisPrevLine = sideShownActiveLine;
                sideEmphasisStart = now;
            } else {
                sideEmphasisPrevLine = -1;
            }
            sideShownActiveLine = activeLine;
        }
        float emphasisEase = 1.0f;
        if (sideEmphasisPrevLine >= 0) {
            const float emphasisP = std::clamp(static_cast<float>((now - sideEmphasisStart) / 0.30), 0.0f, 1.0f);
            if (emphasisP < 1.0f) markAnimationActive();
            emphasisEase = Animation::smootherStep(emphasisP);
            if (emphasisP >= 1.0f) sideEmphasisPrevLine = -1;
        }
        const int lineCount = static_cast<int>(lines.size());
        const int firstDrawLine = std::max(0, sideWindowFirstLine - 1);
        const int lastDrawLine = std::min(lineCount - 1, sideWindowLastLine + 1);
        if (firstDrawLine <= lastDrawLine && !sideCache.lineRowStart.empty() &&
            sideWindowFirstLine >= 0 && sideWindowLastLine < lineCount) {
            const int r0 = sideCache.lineRowStart[firstDrawLine];
            const int r1 = sideCache.lineRowStart[lastDrawLine + 1];
            if (r1 > r0) {
                const float blockLeftX = sideWindowX;
                const float blockTopY = sideAnimatedBlockTop;
                const float blockHNow = sideAnimatedBlockH;
                const float clipTop = blockTopY;
                const float clipBottom = std::min(blockTopY + blockHNow, ctx.dockTopY - 2.0f);
                if (clipBottom > clipTop && sideClipLeft < static_cast<float>(w)) {
                    dl->PushClipRect(ImVec2(sideClipLeft, clipTop), ImVec2(static_cast<float>(w), clipBottom), true);
                    for (int r = r0; r < r1; ++r) {
                        const SideRow& row = sideCache.allRows[r];
                        if (!row.ptr || row.len <= 0 || !row.font) continue;
                        const float localY = row.top - sideAnimatedTop;
                        if (localY + row.height < -4.0f * sideScale || localY > blockHNow + 4.0f * sideScale) continue;
                        const int dist = std::abs(row.lineIndex - activeLine);
                        const float baseAlpha = dist == 0 ? 1.0f : (dist == 1 ? 0.50f : (dist == 2 ? 0.27f : 0.14f));
                        float wActive = 0.0f;
                        if (row.lineIndex == activeLine) {
                            wActive = (sideEmphasisPrevLine >= 0) ? emphasisEase : 1.0f;
                        } else if (row.lineIndex == sideEmphasisPrevLine) {
                            wActive = 1.0f - emphasisEase;
                        }
                        const float neighborBase = dist == 0 ? 0.50f : baseAlpha;
                        const float alphaMix = ImLerp(neighborBase, 1.0f, wActive);
                        const float rowHoverBoost = (sideEase >= 0.5f) ? hoverBoost : 0.0f;
                        const float alpha = (dist == 0 ? alphaMix : baseAlpha) *
                            (1.0f + (wActive > 0.5f ? 0.0f : 0.08f * rowHoverBoost)) *
                            vis * sideAppear;
                        if (alpha <= 0.002f) continue;
                        const ImVec4 color = ImLerp(ink, activeColor, wActive);
                        const ImVec4 colorHover = ImLerp(color, hoverTarget, 0.12f * rowHoverBoost * wActive);
                        const float x = std::round(blockLeftX);
                        const float y = std::round(blockTopY + localY);
                        dl->AddText(row.font, row.font->FontSize, ImVec2(x, y),
                            ImGui::GetColorU32(ImVec4(colorHover.x, colorHover.y, colorHover.z, colorHover.w * alpha)),
                            row.ptr, row.ptr + row.len);
                    }
                    dl->PopClipRect();
                }
            }
        }
    }
}