#pragma once

#include "ApplicationState.hpp"
#include "CoverTextureCache.hpp"

class AudioEngine;
class Renderer;

extern CoverTextureCache g_yandexThumbnails;

void resetYandexSearch();
void submitYandexSearch();

struct SearchUIContext {
    int w;
    int h;
    ImGuiIO& io;
    double now;
    double& lastActiveTime;
    float themeEase;
    float topBarY;
    float topBarH;
    float itemH;
    float itemY;
    Renderer& renderer;
    AudioEngine& audio;
    FileDialog& fileDialog;
    bool& yandexSearchPending;
    float visibility = 1.0f;
};

void drawSearchUI(const SearchUIContext& ctx);
