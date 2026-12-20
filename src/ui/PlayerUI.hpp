#pragma once

#include <glm/glm.hpp>
#include "ApplicationState.hpp"

struct HWND__;
class Renderer;
class AudioEngine;

struct DockUIContext {
    int w;
    int h;
    int displayTrackIdx;
    float dockX;
    float dockY;
    float dockW;
    float dockH;
    float dockCoverSize;
    float dockCoverInset;
    float hudAlpha;
    float discFlightProgress;
    float themeEase;
    double now;
    double& lastActiveTime;
    Renderer& renderer;
    AudioEngine& audio;
    ImGuiIO& io;
};

struct UnderBoxHoverContext {
    int w;
    int h;
    float themeEase;
    double now;
    float shelfScroll;
    int hoverIndex;
    Renderer& renderer;
};

struct TopPillsContext {
    int w;
    int h;
    float themeEase;
    float topBarY;
    float topBarH;
    float leftCtrlW;
    float setPillX;
    float setPillY;
    double now;
    double& lastActiveTime;
    Renderer& renderer;
    AudioEngine& audio;
};

struct WindowControlsContext {
    HWND__* hwnd;
    int w;
    int h;
    float topBarY;
    float topBarH;
    float themeEase;
    bool aboveSettings;
    Renderer& renderer;
};

void drawPlayerDock(const DockUIContext& ctx);
void drawUnderBoxHoverPopup(const UnderBoxHoverContext& ctx);
void drawTopLeftPills(const TopPillsContext& ctx);
void drawWindowControls(const WindowControlsContext& ctx);
void drawEmptyHint(int w, int h);
void drawHotkeysDialog(float themeEase, const glm::vec3& currentThemeAccent);
