#pragma once

#include "ApplicationState.hpp"

#include <glad/glad.h>
#include "../RenderProfiler.hpp"
#include <imgui.h>
#include <glm/glm.hpp>

#include <cfloat>
#include <cstdint>
#include <string>
#include <unordered_map>

enum class IconType { Play, Pause, Prev, Next, Shuffle, Repeat, Volume, Mute, Dice, Lyrics, Settings, Expand, Minimize, Maximize, Restore, Refresh, Reconcile, Stop, CloseWin };

void drawTriangle(ImDrawList* drawList, ImVec2 a, ImVec2 b, ImVec2 c, ImU32 color);

struct ButtonAnimState {
    float hover = 0.0f;
    float press = 0.0f;
    float clickBounce = 0.0f;
    float repeatAnim = 0.0f;
    float diceToss = 0.0f;
    float shuffleAnim = 0.0f;
    float muteAnim = 0.0f;
    bool prevActive = false;
};

struct ControlAnimationFrame {
    float dt = 0.0f;
    float hoverWeight = 0.0f;
    float pressWeight = 0.0f;
    float toggleWeight = 0.0f;
};

extern ControlAnimationFrame g_controlAnimation;

struct ScreenBlur {
    static constexpr int kLevels = 4;
    GLuint smallFBO[kLevels] = {};
    GLuint smallTex[kLevels] = {};
    GLuint bgFBO = 0;
    GLuint bgTex = 0;
    int w = 0;
    int h = 0;
    int sw[kLevels] = {};
    int sh[kLevels] = {};
    bool reusable = false;
    int activeTrack = -1;
    bool playing = false;
    AAMode antialiasing = AAMode::MSAA;
    bool reflections = true;
    uint64_t coverRevision = 0;
    uint64_t badgeRevision = 0;

    size_t bytes() const {
        size_t total = static_cast<size_t>(w) * h;
        for (int i = 0; i < kLevels; ++i)
            total += static_cast<size_t>(sw[i]) * sh[i];
        return 4 * total;
    }

    void destroy() {
        for (int i = 0; i < kLevels; ++i) {
            if (smallFBO[i]) glDeleteFramebuffers(1, &smallFBO[i]);
            if (smallTex[i]) glDeleteTextures(1, &smallTex[i]);
        }
        if (bgFBO) glDeleteFramebuffers(1, &bgFBO);
        if (bgTex) glDeleteTextures(1, &bgTex);
        for (int i = 0; i < kLevels; ++i) {
            smallFBO[i] = 0;
            smallTex[i] = 0;
            sw[i] = 0;
            sh[i] = 0;
        }
        bgFBO = 0;
        bgTex = 0;
        w = 0;
        h = 0;
        reusable = false;
    }

    bool makeTarget(GLuint* tex, GLuint* fbo, int tw, int th) {
        glGenTextures(1, tex);
        glBindTexture(GL_TEXTURE_2D, *tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glGenFramebuffers(1, fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
        const bool ok = (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return ok;
    }

    bool ensure(int width, int height) {
        if (width <= 0 || height <= 0) return false;
        if (w == width && h == height && smallFBO[0] != 0) return true;
        destroy();
        w = width;
        h = height;
        if (!makeTarget(&bgTex, &bgFBO, w, h)) {
            destroy();
            return false;
        }
        const int divisors[kLevels] = {4, 8, 16, 32};
        for (int i = 0; i < kLevels; ++i) {
            sw[i] = (std::max)(1, w / divisors[i]);
            sh[i] = (std::max)(1, h / divisors[i]);
            if (!makeTarget(&smallTex[i], &smallFBO[i], sw[i], sh[i])) {
                destroy();
                return false;
            }
        }
        glBindTexture(GL_TEXTURE_2D, 0);
        return true;
    }

    void blit(GLuint readFbo, int rw, int rh, GLuint drawFbo, int dw, int dh) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, drawFbo);
        glBlitFramebuffer(0, 0, rw, rh, 0, 0, dw, dh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        if (g_activeRenderProfiler) g_activeRenderProfiler->blit();
    }

    void disableBlitClipping() {
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDisable(GL_BLEND);
    }

    void capture(bool cacheSharp = false) {
        disableBlitClipping();
        if (cacheSharp && bgFBO) {
            blit(0, w, h, bgFBO, w, h);
        }
        // The default back buffer has zero samples. Downsample it directly.
        blit(0, w, h, smallFBO[0], sw[0], sh[0]);
        for (int i = 1; i < kLevels; ++i)
            blit(smallFBO[i - 1], sw[i - 1], sh[i - 1], smallFBO[i], sw[i], sh[i]);

        // Вверх по пирамиде: результат остаётся в smallTex[0].
        for (int i = kLevels - 2; i >= 0; --i)
            blit(smallFBO[i + 1], sw[i + 1], sh[i + 1], smallFBO[i], sw[i], sh[i]);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    void presentSharp() {
        disableBlitClipping();
        if (bgFBO) blit(bgFBO, w, h, 0, w, h);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
};

extern ScreenBlur g_screenBlur;

inline constexpr float kSearchSegmentWidth = 82.0f;
inline constexpr float kSearchToggleWidth = kSearchSegmentWidth * 4.0f;
inline constexpr float kContextRowPadX = 8.0f;
inline constexpr float kContextRowPadY = 4.0f;
inline constexpr float kContextMenuPadding = 7.0f;
inline constexpr float kContextRowGap = 2.0f;

bool CustomScrubber(const char* label, float* value, float max_val, float width, float height, const ImVec4& accentColor, bool seekOnRelease = false, bool* outIsDragging = nullptr, float lightSurface = 0.0f);
void showItemTooltip(const char* text);
void showPinnedItemTooltip(const char* text, float opacity);
bool AnimatedToggle(const char* strId, bool* v, const ImVec4& accent, float alpha, float lightSurface, float scale = 1.0f);
bool IconButton(const char* idStr, IconType icon, ImVec2 size, bool activeState, const ImVec4& accent, float alpha, bool primary = false, float extraVal = 0.0f, float lightSurface = 0.0f, bool dockStyle = false, bool accentHover = false);
struct RefreshButtonVisual {
    float morph = 0.0f;
    int resultKind = 0;
    float rotation = 0.0f;
    float iconScale = 1.0f;
    ImVec4 resultColor = ImVec4(1, 1, 1, 1);
    float colorMix = 0.0f;
};
bool RefreshLyricsButton(const char* idStr, ImVec2 size, const ImVec4& accent, float alpha, float lightSurface, bool allowPress, const RefreshButtonVisual& visual);
int findTrackByYmId(const std::string& ymId);
ImVec4 CalmGlassSurface(float light, float opacity = 1.0f, bool modal = false);
ImVec4 CalmGlassBorder(float light, float opacity = 1.0f);
ImVec4 GlassOverlaySurface(float light, const glm::vec3& accent);
ImVec4 SettingsGlassSurface(float light, const glm::vec3& accent);
ImVec4 MatteSurface(float light, float opacity = 1.0f);
ImVec4 CalmGlassField(float light, float opacity = 1.0f);
ImVec4 AccountStatusColor(int state, float light);
void DrawAccountStatusLine(const char* text, int state, float light, ImFont* fontOverride = nullptr, float scale = 1.0f);
void DrawPanelDepth(ImVec2 min, ImVec2 max, float rounding, float light, float opacity, bool joinedAtTop = false);
void DrawWindowMaterial(float light, float opacity = 1.0f);
bool DrawSearchSourceToggle(SearchSource& source, const ImVec4& accent, float itemH, float lightSurface);
void DrawFrostedBackdropSurface(ImDrawList& draw, const ImVec2& pMin, const ImVec2& pMax, float rounding, ImDrawFlags flags, const ImVec4& surface, float imageAlpha, int fbWidth, int fbHeight, bool captureBackdrop = true);
void DrawFrostedBackdrop(ImDrawList& draw, const ImVec2& pMin, const ImVec2& pMax, float rounding, ImDrawFlags flags, float light, const glm::vec3& accent, int fbWidth, int fbHeight);
bool RoundedMenuItem(const char* label, const glm::vec3& accent, const bool* check = nullptr);
