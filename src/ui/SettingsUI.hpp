#pragma once

#include "ApplicationState.hpp"

class AudioEngine;
class Renderer;

extern AAMode g_savedAAMode;
extern int g_savedMaxFps;
extern bool g_savedReflections;
extern bool g_savedParallax;
extern bool g_winterThemeEnabled;
void setWinterThemeManualChoice(bool enabled);

struct SettingsUIContext {
    int w;
    int h;
    ImGuiIO& io;
    double now;
    double& lastActiveTime;
    float themeEase;
    float topBarY;
    float topBarH;
    float leftCtrlW;
    float setPillX;
    float setPillY;
    Renderer& renderer;
    AudioEngine& audio;
    bool& settingsAAExpanded;
    FileDialog& fileDialog;
    bool cachedBackdrop = false;
};

void drawSettingsScreen(const SettingsUIContext& ctx);
