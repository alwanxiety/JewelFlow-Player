#pragma once

#include "ApplicationState.hpp"

class AudioEngine;
class Renderer;

extern bool g_lyricsInspectMode;
extern int g_annotationActiveLine;
extern ImVec2 g_annotationCardRectMin;
extern ImVec2 g_annotationCardRectMax;
extern bool g_annotationCardRectValid;
extern ImVec2 g_annotationAnchor;
extern bool g_annotationAnchorValid;
extern double g_annotationHoverTime;
extern float g_annotationCardAnim;
extern bool g_annotationCardHasSnapshot;
extern std::vector<LyricAnnotation> g_annotationCardSnapshot;
extern bool g_annotationCardAnyVerified;
extern bool g_inspectShowFront;
extern float g_inspectProgress;
extern float g_inspectFrontFlip;
extern bool g_inspectOffscreenBranch;
extern float g_lyricsWindowProgress;
extern double g_lastScrollTime;

extern ImFont* g_fontLyricsRegular;
extern ImFont* g_fontLyricsRegularBold;
extern ImFont* g_fontLyricsMed;
extern ImFont* g_fontLyricsMedBold;
extern ImFont* g_fontLyricsLarge;
extern ImFont* g_fontLyricsLargeBold;
extern ImFont* g_fontLyricsActiveRegular;
extern ImFont* g_fontLyricsActiveRegularBold;
extern ImFont* g_fontLyricsActiveMed;
extern ImFont* g_fontLyricsActiveMedBold;
extern ImFont* g_fontLyricsActiveLarge;
extern ImFont* g_fontLyricsActiveLargeBold;

struct LyricsUIContext {
    int displayTrackIdx;
    const glm::vec3& currentThemeAccent;
    Renderer& renderer;
    AudioEngine& audio;
    double now;
    double& lastActiveTime;
    float dt;
    int w;
    int h;
    float targetInspect;
    float targetFrontFlip;
    ImGuiIO& io;
};

void drawLyricsInspectUI(const LyricsUIContext& ctx);

struct MiniLyricsUIContext {
    int activeTrackIdx;
    const glm::vec3& currentThemeAccent;
    AudioEngine& audio;
    Renderer& renderer;
    float shelfScroll;
    float targetShelfScroll;
    float shelfScrollVelocity;
    int visibleShelfCount;
    float lastShelfHover;
    double now;
    double& lastActiveTime;
    bool* animationActive = nullptr;
    float dt;
    int w;
    int h;
    float dockTopY;
    float themeEase;
    bool suppressed;
    bool pointerBlocked;
    ImGuiIO& io;
};

void drawMiniLyricsUI(const MiniLyricsUIContext& ctx);
size_t lyricsBackdropTextureBytes();
