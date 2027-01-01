#pragma once

#include <cmath>
#include <cstdint>
#include <ctime>

struct ImDrawList;

// Pure local-date schedule helpers for the winter theme. Kept header-only so
// they can be covered by core tests without touching the system clock.
namespace WinterTheme {

struct Date {
    int year = 1970;
    int month = 1;
    int day = 1;
};

struct Evaluation {
    bool enabled = false;
    bool seasonal = false;
    bool overrideActive = false;
};

inline int dateKey(int year, int month, int day) {
    return year * 10000 + month * 100 + day;
}

inline bool isWinterDate(int month) {
    // December 1 through the end of February (including February 29).
    return month == 12 || month == 1 || month == 2;
}

inline int nextBoundaryKey(int year, int month, int day) {
    (void)day;
    if (month == 12) return (year + 1) * 10000 + 301; // next March 1
    if (month == 1 || month == 2) return year * 10000 + 301; // March 1
    return year * 10000 + 1201; // December 1
}

inline Evaluation evaluate(int year, int month, int day, int overrideChoice, int overrideBoundary) {
    Evaluation result;
    result.seasonal = isWinterDate(month);
    const int today = dateKey(year, month, day);
    result.overrideActive = (overrideChoice == 0 || overrideChoice == 1) &&
                            overrideBoundary > 0 && today < overrideBoundary;
    result.enabled = result.overrideActive ? (overrideChoice == 1) : result.seasonal;
    return result;
}

inline void makeManualChoice(bool enabled, int year, int month, int day,
                             int& overrideChoice, int& overrideBoundary) {
    overrideChoice = enabled ? 1 : 0;
    overrideBoundary = nextBoundaryKey(year, month, day);
}

inline bool localToday(Date& out) {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &now) != 0) return false;
#else
    if (!localtime_r(&now, &local)) return false;
#endif
    out.year = local.tm_year + 1900;
    out.month = local.tm_mon + 1;
    out.day = local.tm_mday;
    return true;
}

} // namespace WinterTheme

// Owns all winter-theme GPU/2D resources. Nothing is allocated or drawn while
// the theme is disabled. Snowfall is one instanced draw call; dock caps and the
// search garland use prebuilt textures/geometry and cached layout data.
class WinterEffects {
public:
    static WinterEffects& instance();

    void initialize(bool enabled, float lightTheme, float accentR, float accentG, float accentB);
    void update(double now, float dt, bool freezeAnimations, bool targetEnabled,
                float lightTheme, float accentR, float accentG, float accentB);
    void shutdown();

    bool isVisible() const { return m_initialized && (m_alphaLinear > 0.001f || m_targetEnabled); }
    bool isFading() const {
        return m_initialized && ((m_targetEnabled && m_alphaLinear < 0.999f) ||
                                 (!m_targetEnabled && m_alphaLinear > 0.001f));
    }

    // Snow normally renders in the scene background (behind 3D boxes). While
    // overlays/popups/settings/editor are open it switches to a single
    // foreground pass so it keeps falling visibly above frozen backdrop caches
    // and does not disappear when menus open.
    void setOverlayMode(bool enabled) { m_overlayMode = enabled; }
    // Called by the renderer inside the scene background pass (before boxes).
    bool renderBackdropSnow(int width, int height);
    // Called after ImGui submitted its draw data when overlay mode is active.
    bool renderForegroundSnow(int width, int height);
    // Called by UI code with the foreground/window draw list.
    void drawSnowCaps(ImDrawList* drawList, float x, float y, float width, float height,
                      float radius, float scale, float alpha, float heightFactor, float uvSeed,
                      float brightness = 1.0f);
    void drawDockSnowCaps(ImDrawList* drawList, float dockX, float dockY, float dockW, float dockH,
                          float scale, float alpha, float brightness = 1.0f);
    void drawSearchGarland(ImDrawList* drawList, float panelX, float panelY, float panelW,
                           float panelH, float scale, float alpha, float themeEase);

private:
    WinterEffects() = default;
    WinterEffects(const WinterEffects&) = delete;
    WinterEffects& operator=(const WinterEffects&) = delete;

    bool ensureGpuResources();
    void releaseGpuResources();
    void warmupSnowPipeline();
    bool drawSnowPass(int width, int height, float alphaMultiplier, bool foregroundPass);
    void buildGarlandLayout(float width, float scale);
    float visualAlpha() const;

    bool m_initialized = false;
    bool m_initFailed = false;
    bool m_targetEnabled = false;
    bool m_overlayMode = false;
    float m_alphaLinear = 0.0f;
    double m_animTime = 0.0;
    float m_lightTheme = 0.0f;
    float m_accentR = 0.52f, m_accentG = 0.53f, m_accentB = 0.55f;

    // Snowfall GPU resources (created lazily only when the theme is enabled).
    unsigned int m_snowProgram = 0;
    unsigned int m_snowVAO = 0;
    unsigned int m_snowQuadVBO = 0;
    unsigned int m_snowInstanceVBO = 0;
    int m_snowLocResolution = -1;
    int m_snowLocTime = -1;
    int m_snowLocAlpha = -1;
    int m_snowLocTint = -1;

    // Prebuilt textures.
    unsigned int m_capTexture = 0;
    unsigned int m_glowTexture = 0;

    // Cached garland curve/bulb layout.
    float m_garlandWidth = 0.0f;
    float m_garlandScale = 0.0f;
    static constexpr int kWirePoints = 33;
    static constexpr int kBulbCount = 14;
    float m_wireX[kWirePoints]{};
    float m_wireY[kWirePoints]{};
    float m_bulbX[kBulbCount]{};
    float m_bulbY[kBulbCount]{};
    float m_bulbPhase[kBulbCount]{};
    float m_bulbR[kBulbCount]{};
    float m_bulbG[kBulbCount]{};
    float m_bulbB[kBulbCount]{};
};
