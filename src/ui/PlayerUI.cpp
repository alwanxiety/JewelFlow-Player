#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <propkey.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <psapi.h>

#include <glad/glad.h>
#include <GLFW/glfw3.h>

#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include <imgui.h>
#include <misc/freetype/imgui_freetype.h>
#include <imgui_internal.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#include <filesystem>
#include <fstream>
#include <vector>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <tuple>
#include <unordered_set>
#include <algorithm>
#include <array>
#include <random>
#include <iomanip>
#include <sstream>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cfloat>
#include <functional>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <future>
#include <stdexcept>
#include <utility>

#include "AudioEngine.hpp"
#include "Animation.hpp"
#include "Metadata.hpp"
#include "LibraryLoader.hpp"
#include "LyricsFetcher.hpp"
#include "LyricsLayout.hpp"
#include "CoverFetcher.hpp"
#include "CoverTextureCache.hpp"
#include "Renderer.hpp"
#include "WinterEffects.hpp"
#include "RenderProfiler.hpp"
#include "SmtcManager.hpp"
#include "YandexMusicManager.hpp"
#include "Logger.hpp"
#include "ApplicationState.hpp"
#include "ui/UIComponents.hpp"
#include "ui/MetadataEditorUI.hpp"
#include "ui/LyricsUI.hpp"
#include "ui/SettingsUI.hpp"
#include "ui/SearchUI.hpp"
#include "ui/PlayerUI.hpp"
#include "ShelfSystem.hpp"

extern std::vector<TrackData> g_playlist;
extern std::vector<int> g_visibleIndices;
extern std::vector<float> g_hoverWeights;
extern std::vector<int> g_activeHover;
extern bool g_isShuffle;
extern float g_shelfScroll;
extern RouletteState g_roulette;
extern CoverTextureCache g_coverTextures;
extern std::deque<std::wstring> g_pendingLoadQueue;
extern int g_selectedTrack;

bool requestTrackPlayback(int trackIdx, AudioEngine& audio, bool startPaused = false, bool useCrossfade = true, float seekSeconds = 0.0f, bool stopOnFailure = false);
void stopPlayback(AudioEngine& audio, bool keepDuration = false);
void togglePlayback(AudioEngine& audio, int fallbackTrack);
bool navigateNextTrack(AudioEngine& audio);
bool navigatePrevTrack(AudioEngine& audio);
void syncPlaybackNavigationState();
void startRandomRoulette(const std::vector<int>& visibleIndices, AudioEngine& audio);
void triggerAutoLyricsForTrack(int trackIdx, const AudioEngine& audio);
void focusTrackOnShelf(int trackIdx, const std::vector<int>& visibleIndices);
std::string formatTime(float seconds);
std::string truncateUtf8(const std::string& str, size_t maxCodepoints);

static float surfaceLightAt(float themeEase, int w, int h, float x, float y) {
    if (themeEase == 0.0f || themeEase == 1.0f) return themeEase;
    const float distance = std::hypot(x - w * 0.5f, y - h * 0.5f) / std::hypot(w * 0.5f, h * 0.5f);
    const float radius = -0.14f + 1.28f * themeEase;
    return 1.0f - Animation::smoothStep(std::clamp((distance - radius + 0.14f) / 0.28f, 0.0f, 1.0f));
}

void drawUnderBoxHoverPopup(const UnderBoxHoverContext& ctx) {
    const int w = ctx.w;
    const int h = ctx.h;
    const float themeEase = ctx.themeEase;
    const double now = ctx.now;
    const int hoverIndex = ctx.hoverIndex;
    Renderer& renderer = ctx.renderer;
    const auto surfaceLight = [&](float x, float y) { return surfaceLightAt(themeEase, w, h, x, y); };
        // ------------------ 2. ВСПЛЫВАЮЩЕЕ ОКНО ПРЯМО ПОД БОКСОМ + КУРСОР РУЛЕТКИ ------------------
        int bestHoverSlot = -1;
        float bestHoverWeight = 0.04f;
        if (g_inspectProgress < 0.1f) {
            auto considerHover = [&](int index) {
                if (index < 0 || index >= static_cast<int>(g_hoverWeights.size()) ||
                    g_hoverWeights[index] <= bestHoverWeight) return;
                const int slot = findVisibleSlot(index);
                if (slot >= 0) {
                    bestHoverWeight = g_hoverWeights[index];
                    bestHoverSlot = slot;
                }
            };
            considerHover(hoverIndex);
            for (int index : g_activeHover) considerHover(index);
        }

        if (bestHoverSlot != -1) {
            int rIdx = g_visibleIndices[bestHoverSlot];
            const auto& ht = g_playlist[rIdx];
            float alpha = std::clamp(bestHoverWeight, 0.0f, 1.0f);

            if (g_roulette.active) {
                glm::vec2 topAnchor = renderer.getBoxTopScreenPos(bestHoverSlot, bestHoverWeight, g_shelfScroll);
                ImDrawList* bgDl = ImGui::GetBackgroundDrawList();
                float bounce = std::sin(static_cast<float>(now) * 18.0f) * 4.0f;
                ImVec2 tip(topAnchor.x, topAnchor.y - 10.0f + bounce);
                ImU32 ptrCol = ImColor(ht.accentColor.r, ht.accentColor.g, ht.accentColor.b, 1.0f);
                drawTriangle(bgDl,
                    ImVec2(tip.x - 11.0f, tip.y - 16.0f),
                    ImVec2(tip.x + 11.0f, tip.y - 16.0f),
                    tip,
                    ptrCol
                );
                bgDl->AddCircleFilled(ImVec2(tip.x, tip.y - 20.0f), 4.5f, ImColor(1.0f, 1.0f, 1.0f, 0.95f));
            }

            glm::vec2 anchor = renderer.getBoxBottomScreenPos(bestHoverSlot, bestHoverWeight, g_shelfScroll);
            static std::string s_hoverSourceTitle;
            static std::string s_hoverSourceArtist;
            static std::string s_hoverTitle;
            static std::string s_hoverArtist;
            if (ht.title != s_hoverSourceTitle || ht.artist != s_hoverSourceArtist) {
                s_hoverSourceTitle = ht.title;
                s_hoverSourceArtist = ht.artist;
                s_hoverTitle = truncateUtf8(ht.title, 30);
                s_hoverArtist = truncateUtf8(ht.artist, 32);
            }
            const std::string& titleText = s_hoverTitle;
            const std::string& artistText = s_hoverArtist;

            ImVec2 tSz = ImGui::CalcTextSize(titleText.c_str());
            ImVec2 aSz = ImGui::CalcTextSize(artistText.c_str());
            float popupW = std::clamp((std::max)(tSz.x, aSz.x) + 32.0f, 160.0f, 360.0f);
            float popupH = 52.0f;

            float popX = std::clamp(anchor.x - popupW * 0.5f, 16.0f, static_cast<float>(w) - popupW - 16.0f);
            float popY = anchor.y + 18.0f + (1.0f - alpha) * 10.0f;

            ImGui::SetNextWindowPos(ImVec2(popX, popY), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(popupW, popupH), ImGuiCond_Always);

            const float boxHintLight = surfaceLight(popX + popupW * 0.5f, popY + popupH * 0.5f);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(boxHintLight, alpha, true));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(ht.accentColor.r, ht.accentColor.g, ht.accentColor.b, 0.45f * alpha));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16.0f);

            ImGui::Begin("##UnderBoxHoverPopup", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);

            float lineH = ImGui::GetTextLineHeight();
            float totalTextH = lineH * 2.0f + 2.0f;
            float startY = (popupH - totalTextH) * 0.5f;

            ImGui::SetCursorPos(ImVec2((popupW - tSz.x) * 0.5f, startY));
            ImGui::TextColored(ImLerp(ImVec4(0.98f, 0.99f, 1.0f, alpha), ImVec4(0.16f, 0.18f, 0.22f, alpha), boxHintLight), "%s", titleText.c_str());

            ImGui::SetCursorPos(ImVec2((popupW - aSz.x) * 0.5f, startY + lineH + 2.0f));
            ImGui::TextColored(ImLerp(ImVec4(0.68f, 0.74f, 0.84f, alpha), ImVec4(0.16f, 0.18f, 0.22f, alpha), boxHintLight), "%s", artistText.c_str());

            ImGui::End();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(2);
        }
}

void drawTopLeftPills(const TopPillsContext& ctx) {
    const int w = ctx.w;
    const int h = ctx.h;
    const float themeEase = ctx.themeEase;
    double now = ctx.now;
    double& lastActiveTime = ctx.lastActiveTime;
    Renderer& renderer = ctx.renderer;
    AudioEngine& audio = ctx.audio;
    const auto surfaceLight = [&](float x, float y) { return surfaceLightAt(themeEase, w, h, x, y); };
        // ------------------ 3. ВЕРХНЯЯ ОБЛАСТЬ: ЛЕВАЯ КНОПКА РУЛЕТКИ + ЦЕНТРАЛЬНЫЙ ПОИСК + КНОПКИ ОКНА СПРАВА ------------------
        const float topScale = ctx.topBarH / 46.0f;
        const float topBarY = ctx.topBarY;
        const float topBarH = ctx.topBarH;
        const float itemH = 30.0f * topScale;
        const float itemY = (topBarH - itemH) * 0.5f;

        const float leftCtrlW = ctx.leftCtrlW;
        const float pill1X = 18.0f * topScale;
        ImGui::SetNextWindowPos(ImVec2(pill1X, topBarY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(leftCtrlW, topBarH), ImGuiCond_Always);
        const float rouletteLight = surfaceLight(pill1X + leftCtrlW * 0.5f, topBarY + topBarH * 0.5f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(rouletteLight));
        ImGui::PushStyleColor(ImGuiCol_Border, CalmGlassBorder(rouletteLight));
        ImGui::Begin("##RouletteControlsPill", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoScrollbar);
        {
            DrawWindowMaterial(rouletteLight);
            const float btnW = 32.0f * topScale;
            const float btnH = 30.0f * topScale;
            const float bx = (leftCtrlW - btnW) * 0.5f;
            const float by = (topBarH - btnH) * 0.5f;
            glm::vec3 rAcc = renderer.getAccentAtScreenPos(glm::vec2(pill1X + leftCtrlW * 0.5f, topBarY + topBarH * 0.5f));
            ImVec4 accCol(rAcc.r, rAcc.g, rAcc.b, 1.0f);

            ImGui::SetCursorPos(ImVec2(bx, by));
            if (IconButton("##TopRouletteBtn", IconType::Dice, ImVec2(btnW, btnH), g_roulette.active, accCol, 1.0f, false, 0.0f, rouletteLight)) {
                if (!ShelfSystem::vkActive()) {
                    ShelfSystem::setQueueSource(PlaybackQueueSource::Local);
                    startRandomRoulette(g_visibleIndices, audio);
                }
            }
            if (ImGui::IsItemHovered()) {
                showItemTooltip(ShelfSystem::vkActive() ? "Случайный трек (локальная полка)" : "Случайный трек");
            }
        }
        ImGui::End();
        ImGui::PopStyleColor(2);

        const float setPillX = ctx.setPillX;
        const float setPillY = ctx.setPillY;
        ImGui::SetNextWindowPos(ImVec2(setPillX, setPillY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(leftCtrlW, topBarH), ImGuiCond_Always);
        const float gearLight = surfaceLight(setPillX + leftCtrlW * 0.5f, setPillY + topBarH * 0.5f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(gearLight));
        ImGui::PushStyleColor(ImGuiCol_Border, CalmGlassBorder(gearLight));
        ImGui::Begin("##SettingsControlsPill", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoScrollbar);
        {
            DrawWindowMaterial(gearLight);
            const float btnW = 32.0f * topScale;
            const float btnH = 30.0f * topScale;
            const float bx = (leftCtrlW - btnW) * 0.5f;
            const float by = (topBarH - btnH) * 0.5f;
            glm::vec3 sAcc = renderer.getAccentAtScreenPos(glm::vec2(setPillX + bx + btnW * 0.5f, setPillY + by + btnH * 0.5f));
            ImVec4 accCol(sAcc.r, sAcc.g, sAcc.b, 1.0f);
            if (g_settingsButtonGlow > 0.001f) {
                const float glow = std::clamp(g_settingsButtonGlow, 0.0f, 1.0f);
                ImDrawList* glowDrawList = ImGui::GetWindowDrawList();
                const ImVec2 btnMin(setPillX + bx, setPillY + by);
                const ImVec2 btnMax(btnMin.x + btnW, btnMin.y + btnH);
                const float grow = (3.0f + (1.0f - glow) * 1.5f) * topScale;
                const float rounding = 10.0f * topScale + grow;
                glowDrawList->AddRectFilled(
                    ImVec2(btnMin.x - grow, btnMin.y - grow),
                    ImVec2(btnMax.x + grow, btnMax.y + grow),
                    ImColor(accCol.x, accCol.y, accCol.z, 0.18f * glow), rounding);
                glowDrawList->AddRect(
                    ImVec2(btnMin.x - grow * 0.65f, btnMin.y - grow * 0.65f),
                    ImVec2(btnMax.x + grow * 0.65f, btnMax.y + grow * 0.65f),
                    ImColor(accCol.x, accCol.y, accCol.z, 0.52f * glow), rounding, 0, 1.3f * topScale);
                const ImVec2 glowCenter((btnMin.x + btnMax.x) * 0.5f, (btnMin.y + btnMax.y) * 0.5f);
                glowDrawList->AddCircleFilled(
                    glowCenter, (18.0f + (1.0f - glow) * 4.0f) * topScale,
                    ImColor(accCol.x, accCol.y, accCol.z, 0.12f * glow), 32);
            }

            ImGui::SetCursorPos(ImVec2(bx, by));
            if (IconButton("##TopSettingsBtn", IconType::Settings, ImVec2(btnW, btnH), g_showSettingsWindow, accCol, 1.0f, false, 0.0f, gearLight)) {
                g_showSettingsWindow = !g_showSettingsWindow;
                lastActiveTime = now;
            }
            const bool settingsHovered = ImGui::IsItemHovered();
            const bool vkSessionExpired = YandexMusicManager::instance().isVkSessionExpired();
            if (vkSessionExpired) {
                const ImVec2 rmin = ImGui::GetItemRectMin();
                const ImVec2 rmax = ImGui::GetItemRectMax();
                const float badgeRadius = 3.6f * topScale;
                const ImVec2 badgeCenter(rmax.x - 4.0f * topScale, rmin.y + 4.0f * topScale);
                ImDrawList* drawList = ImGui::GetWindowDrawList();
                drawList->AddCircleFilled(badgeCenter, badgeRadius + 0.9f * topScale, IM_COL32(18, 20, 26, 230), 20);
                drawList->AddCircleFilled(badgeCenter, badgeRadius, IM_COL32(232, 156, 72, 255), 20);
                const float exclaimHalf = 1.55f * topScale;
                drawList->AddLine(ImVec2(badgeCenter.x, badgeCenter.y - exclaimHalf),
                                  ImVec2(badgeCenter.x, badgeCenter.y + 0.35f * topScale),
                                  IM_COL32(255, 255, 255, 255), 1.5f * topScale);
                drawList->AddCircleFilled(ImVec2(badgeCenter.x, badgeCenter.y + 1.75f * topScale),
                                          0.85f * topScale, IM_COL32(255, 255, 255, 255), 12);
            }
            if (settingsHovered) {
                showItemTooltip(vkSessionExpired
                    ? "Сессия VK истекла. Необходимо войти повторно"
                    : "Настройки");
            }
        }
        ImGui::End();
        ImGui::PopStyleColor(2);

        const float shelfPillX = setPillX + leftCtrlW + 6.0f * topScale;
        const float shelfPillY = setPillY;
        ImGui::SetNextWindowPos(ImVec2(shelfPillX, shelfPillY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(leftCtrlW, topBarH), ImGuiCond_Always);
        const float shelfLight = surfaceLight(shelfPillX + leftCtrlW * 0.5f, shelfPillY + topBarH * 0.5f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(shelfLight));
        ImGui::PushStyleColor(ImGuiCol_Border, CalmGlassBorder(shelfLight));
        ImGui::Begin("##ShelvesControlsPill", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoScrollbar);
        {
            DrawWindowMaterial(shelfLight);
            const float btnW = 32.0f * topScale;
            const float btnH = 30.0f * topScale;
            const float bx = (leftCtrlW - btnW) * 0.5f;
            const float by = (topBarH - btnH) * 0.5f;
            glm::vec3 pAcc = renderer.getAccentAtScreenPos(
                glm::vec2(shelfPillX + bx + btnW * 0.5f, shelfPillY + by + btnH * 0.5f));
            ImVec4 accCol(pAcc.r, pAcc.g, pAcc.b, 1.0f);
            const bool overviewOn = ShelfSystem::overviewOpen();
            ImGui::SetCursorPos(ImVec2(bx, by));
            if (IconButton("##TopShelvesBtn", IconType::Expand, ImVec2(btnW, btnH),
                           false, accCol, 1.0f, false, 0.0f, shelfLight)) {
                ShelfSystem::setOverviewOpen(!overviewOn);
                lastActiveTime = now;
            }
            if (ImGui::IsItemHovered()) {
                showItemTooltip("Все полки");
            }
        }
        ImGui::End();
        ImGui::PopStyleColor(2);
}

void drawWindowControls(const WindowControlsContext& ctx) {
    HWND hwnd = reinterpret_cast<HWND>(ctx.hwnd);
    const int w = ctx.w;
    const int h = ctx.h;
    const float topBarY = ctx.topBarY;
    const float topBarH = ctx.topBarH;
    const float themeEase = ctx.themeEase;
    const bool aboveSettings = ctx.aboveSettings;
    Renderer& renderer = ctx.renderer;
    const auto surfaceLight = [&](float x, float y) { return surfaceLightAt(themeEase, w, h, x, y); };
            const float topScale = topBarH / 46.0f;
            const float winCtrlW = 126.0f * topScale;
            const float winRightMargin = 18.0f * topScale;
            ImGui::SetNextWindowPos(ImVec2(static_cast<float>(w) - winCtrlW - winRightMargin, topBarY), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(winCtrlW, topBarH), ImGuiCond_Always);
            float windowLight = surfaceLight(w - winRightMargin - winCtrlW * 0.5f, topBarY + topBarH * 0.5f);
            if (aboveSettings)
                windowLight = ImLerp(windowLight, themeEase, Animation::smoothStep(g_settingsAnimProgress));
            ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(windowLight));
            ImGui::PushStyleColor(ImGuiCol_Border, CalmGlassBorder(windowLight));
            ImGui::Begin("##WindowControlsPill", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoScrollbar);
            if (aboveSettings)
                ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
            DrawWindowMaterial(windowLight);
            const float btnW = 32.0f * topScale;
            const float btnH = 30.0f * topScale;
            const float by = (topBarH - btnH) * 0.5f;
            const float btnGap = 6.0f * topScale;
            const float leftInset = 9.0f * topScale;
            glm::vec3 winBtnAcc = renderer.getAccentAtScreenPos(glm::vec2(static_cast<float>(w) - 60.0f * topScale, topBarY + topBarH * 0.5f));
            ImVec4 accCol(winBtnAcc.r, winBtnAcc.g, winBtnAcc.b, 1.0f);

            ImGui::SetCursorPos(ImVec2(leftInset, by));
            if (IconButton("##WinMin", IconType::Minimize, ImVec2(btnW, btnH), false, accCol, 1.0f, false, 0.0f, windowLight)) {
                PostMessageW(hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
            }

            bool isMax = (IsZoomed(hwnd) != FALSE);
            ImGui::SetCursorPos(ImVec2(leftInset + btnW + btnGap, by));
            if (IconButton("##WinMax", isMax ? IconType::Restore : IconType::Maximize, ImVec2(btnW, btnH), false, accCol, 1.0f, false, 0.0f, windowLight)) {
                PostMessageW(hwnd, WM_SYSCOMMAND, isMax ? SC_RESTORE : SC_MAXIMIZE, 0);
            }

            ImGui::SetCursorPos(ImVec2(leftInset + (btnW + btnGap) * 2.0f, by));
            if (IconButton("##WinClose", IconType::CloseWin, ImVec2(btnW, btnH), false, accCol, 1.0f, false, 0.0f, windowLight)) {
                PostMessageW(hwnd, WM_SYSCOMMAND, SC_CLOSE, 0);
            }
            ImGui::End();
            ImGui::PopStyleColor(2);
}

void drawEmptyHint(int w, int h) {
        // Подсказка на пустом экране
        if (g_playlist.empty() && g_pendingLoadQueue.empty()) {
            float hintW = 440.0f, hintH = 88.0f;
            ImGui::SetNextWindowPos(ImVec2((w - hintW) * 0.5f, (h - hintH) * 0.45f), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(hintW, hintH), ImGuiCond_Always);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(0.0f));
            ImGui::PushStyleColor(ImGuiCol_Border, CalmGlassBorder(0.0f));
            ImGui::Begin("EmptyHint", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove);
            DrawWindowMaterial(0.0f);

            const char* line1 = "Перетащите аудиофайлы или папку с музыкой в окно";
            const char* line2 = "или нажмите «+ Файлы» / «+ Папка» на верхней панели";
            ImVec2 s1 = ImGui::CalcTextSize(line1);
            ImVec2 s2 = ImGui::CalcTextSize(line2);
            float blockH = s1.y + s2.y + 6.0f;
            float sy = (hintH - blockH) * 0.5f;

            ImGui::SetCursorPos(ImVec2((hintW - s1.x) * 0.5f, sy));
            ImGui::TextColored(ImVec4(0.95f, 0.96f, 0.99f, 1.0f), "%s", line1);
            ImGui::SetCursorPos(ImVec2((hintW - s2.x) * 0.5f, sy + s1.y + 6.0f));
            ImGui::TextColored(ImVec4(0.58f, 0.64f, 0.74f, 1.0f), "%s", line2);

            ImGui::End();
            ImGui::PopStyleColor(2);
        }
}

void drawPlayerDock(const DockUIContext& ctx) {
    const int w = ctx.w;
    const int h = ctx.h;
    const int displayTrackIdx = ctx.displayTrackIdx;
    const float dockX = ctx.dockX;
    const float dockY = ctx.dockY;
    const float dockW = ctx.dockW;
    const float dockH = ctx.dockH;
    const float dockScale = dockH / 92.0f;
    const float dockCoverSize = ctx.dockCoverSize;
    const float dockCoverInset = ctx.dockCoverInset;
    const float hudAlpha = ctx.hudAlpha;
    const float discFlightProgress = ctx.discFlightProgress;
    const float themeEase = ctx.themeEase;
    const double now = ctx.now;
    double& lastActiveTime = ctx.lastActiveTime;
    Renderer& renderer = ctx.renderer;
    AudioEngine& audio = ctx.audio;
    ImGuiIO& io = ctx.io;
    const auto surfaceLight = [&](float x, float y) { return surfaceLightAt(themeEase, w, h, x, y); };
        // ================== 4. НИЖНИЙ БАР ПЛЕЕРА ==================
        const bool dockVisible = hudAlpha > 0.01f && !g_playlist.empty();
        if (dockVisible) {

            glm::vec3 dockAccent = renderer.getAccentAtScreenPos(glm::vec2(dockX + dockW * 0.5f, dockY + dockH * 0.5f));
            ImVec4 barBgColor(
                dockAccent.r * 0.10f + 0.06f,
                dockAccent.g * 0.10f + 0.07f,
                dockAccent.b * 0.10f + 0.09f,
                0.58f * hudAlpha
            );
            ImVec4 barBorderColor(
                dockAccent.r * 0.32f + 0.36f,
                dockAccent.g * 0.32f + 0.36f,
                dockAccent.b * 0.32f + 0.36f,
                0.14f * hudAlpha
            );
            ImVec4 accentRGBA(dockAccent.r, dockAccent.g, dockAccent.b, hudAlpha);

            auto getUICol = [&](float localX, float localY) -> ImVec4 {
                glm::vec3 c = renderer.getAccentAtScreenPos(glm::vec2(dockX + localX, dockY + localY));
                return ImVec4(c.r, c.g, c.b, hudAlpha);
            };

            ImGui::SetNextWindowPos(ImVec2(dockX, dockY), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(dockW, dockH), ImGuiCond_Always);

            const ImVec4 lightBarBg(dockAccent.r * 0.10f + 0.82f, dockAccent.g * 0.10f + 0.83f,
                                    dockAccent.b * 0.10f + 0.85f, 0.38f * hudAlpha);
            const float dockLight = surfaceLight(w * 0.5f, dockY + dockH * 0.5f);
            const ImVec4 dockInk(0.16f, 0.19f, 0.25f, hudAlpha);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImLerp(barBgColor, lightBarBg, dockLight));
            ImGui::PushStyleColor(ImGuiCol_Border, barBorderColor);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, hudAlpha));

            ImGui::Begin("LiquidGlassDockBar", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);
            DrawWindowMaterial(dockLight, hudAlpha);

            const auto& curTrack = g_playlist[displayTrackIdx];
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImVec2 winPos = ImGui::GetWindowPos();

            // Старт трека: миниатюра в доке быстро проявляется по альфе, без паузы и пустого слота.
            const bool dockStartFade = discFlightProgress > 0.0f && discFlightProgress < 0.995f &&
                                       !g_lyricsInspectMode && displayTrackIdx == g_selectedTrack;
            const float coverReveal = dockStartFade ? glm::smoothstep(0.0f, 0.24f, discFlightProgress) : 1.0f;
            const float coverSz = dockCoverSize;
            const float coverX = dockCoverInset;
            const float coverY = (dockH - coverSz) * 0.5f;

            ImGui::SetCursorPos(ImVec2(coverX, coverY));
            ImGui::InvisibleButton("##RoundedCoverBtn", ImVec2(coverSz, coverSz));
            if (ImGui::IsItemClicked()) {
                // Клик по обложке в док-баре возвращает к играющему боксу на соответствующей полке
                // и по-прежнему открывает/закрывает осмотр задней крышки с текстом песни.
                ShelfSystem::focusPlayingTrackOnCorrespondingShelf();
                if (!ShelfSystem::vkActive()) {
                    g_lyricsInspectMode = !g_lyricsInspectMode;
                    g_inspectShowFront = false;
                    triggerAutoLyricsForTrack(displayTrackIdx, audio);
                }
            }
            if (const GLuint coverTexture = g_coverTextures.textureFor(curTrack)) {
                ImVec2 pMin(winPos.x + coverX, winPos.y + coverY);
                ImVec2 pMax(pMin.x + coverSz, pMin.y + coverSz);
                dl->AddImageRounded(
                    (ImTextureID)(intptr_t)coverTexture,
                    pMin,
                    pMax,
                    ImVec2(0, 1),
                    ImVec2(1, 0),
                    ImColor(1.0f, 1.0f, 1.0f, hudAlpha * coverReveal),
                    12.0f * dockScale
                );
                dl->AddRect(pMin, pMax, ImColor(1.0f, 1.0f, 1.0f, 0.22f * hudAlpha * coverReveal), 12.0f * dockScale, 0, 1.0f);
            }

            const float centerAxisX = dockW * 0.5f;
            const float row1CenterY = 29.0f * dockScale;
            const float row2CenterY = 67.0f * dockScale;
            const float secBtnSz = 32.0f * dockScale;
            const float mainBtnSz = 36.0f * dockScale;
            const float btnGap = 6.0f * dockScale;
            const float totalBtnsW = secBtnSz * 5.0f + mainBtnSz + btnGap * 5.0f;
            const float textX = coverX + coverSz + 16.0f * dockScale;
            const float textRight = centerAxisX - 180.0f * dockScale;
            auto drawTrackLine = [&](const std::string& text, float x, float centerY, const ImVec4& color) {
                if (x >= textRight || text.empty()) return;
                const float right = std::floor(winPos.x + textRight);
                const ImVec2 pos(std::round(winPos.x + x), std::round(winPos.y + centerY - ImGui::GetFontSize() * 0.5f));
                ImGui::PushStyleColor(ImGuiCol_Text, color);
                ImGui::RenderTextEllipsis(dl, pos, ImVec2(right, pos.y + ImGui::GetFontSize()),
                                          right, right, text.c_str(), text.c_str() + text.size(), nullptr);
                ImGui::PopStyleColor();
            };

            const float coverCenterY = coverY + coverSz * 0.5f;
            const float trackLineOffset = (ImGui::GetTextLineHeight() + 4.0f * dockScale) * 0.5f;
            ImFont* dockTitleFont = (!g_boldInterfaceFont && g_fontArtistMedium)
                ? ((dockScale >= 1.04f && g_fontArtistMed) ? g_fontArtistMed : g_fontArtistMedium)
                : nullptr;
            const bool useSemiboldTitle = dockTitleFont != nullptr;
            if (useSemiboldTitle) ImGui::PushFont(dockTitleFont);
            drawTrackLine(curTrack.title, textX, coverCenterY - trackLineOffset,
                          ImLerp(ImVec4(0.98f, 0.99f, 1.0f, hudAlpha), dockInk, dockLight));
            if (useSemiboldTitle) ImGui::PopFont();
            drawTrackLine(curTrack.artist, textX, coverCenterY + trackLineOffset,
                          ImLerp(ImVec4(0.70f, 0.76f, 0.86f, hudAlpha),
                                 ImVec4(0.30f, 0.34f, 0.41f, hudAlpha), dockLight));
            float bx = centerAxisX - totalBtnsW * 0.5f;

            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - secBtnSz * 0.5f));
            if (IconButton("##ShuffleBtn", IconType::Shuffle, ImVec2(secBtnSz, secBtnSz), g_isShuffle, getUICol(bx + secBtnSz * 0.5f, row1CenterY), hudAlpha, false, 0.0f, dockLight, true)) {
                g_isShuffle = !g_isShuffle;
                syncPlaybackNavigationState();
            }
            bx += secBtnSz + btnGap;

            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - secBtnSz * 0.5f));
            if (IconButton("##PrevBtn", IconType::Prev, ImVec2(secBtnSz, secBtnSz), false, getUICol(bx + secBtnSz * 0.5f, row1CenterY), hudAlpha, false, 0.0f, dockLight, true)) {
                navigatePrevTrack(audio);
            }
            bx += secBtnSz + btnGap;

            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - mainBtnSz * 0.5f));
            IconType playIcon = audio.isPlaying() ? IconType::Pause : IconType::Play;
            if (IconButton("##PlayPauseBtn", playIcon, ImVec2(mainBtnSz, mainBtnSz), false, getUICol(bx + mainBtnSz * 0.5f, row1CenterY), hudAlpha, true, 0.0f, dockLight)) {
                togglePlayback(audio, displayTrackIdx);
            }
            bx += mainBtnSz + btnGap;

            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - secBtnSz * 0.5f));
            if (IconButton("##NextBtn", IconType::Next, ImVec2(secBtnSz, secBtnSz), false, getUICol(bx + secBtnSz * 0.5f, row1CenterY), hudAlpha, false, 0.0f, dockLight, true)) {
                navigateNextTrack(audio);
            }
            bx += secBtnSz + btnGap;

            LoopMode lm = audio.getLoopMode();
            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - secBtnSz * 0.5f));
            ImVec4 loopCol = getUICol(bx + secBtnSz * 0.5f, row1CenterY);
            if (IconButton("##LoopBtn", IconType::Repeat, ImVec2(secBtnSz, secBtnSz), lm != LoopMode::None, loopCol, hudAlpha, false, 0.0f, dockLight, true)) {
                if (lm == LoopMode::All) audio.setLoopMode(LoopMode::Track);
                else if (lm == LoopMode::Track) audio.setLoopMode(LoopMode::None);
                else audio.setLoopMode(LoopMode::All);
                syncPlaybackNavigationState();
                lastActiveTime = now;
            }
            if (lm == LoopMode::Track) {
                ImVec2 rMin = ImGui::GetItemRectMin();
                ImFont* font = g_fontUiSmallBold ? g_fontUiSmallBold : ImGui::GetFont();
                const float fontSize = font->FontSize;
                const ImVec2 textSize = font->CalcTextSizeA(fontSize, FLT_MAX, -1.0f, "1");
                const ImVec2 pos(std::round(rMin.x + (secBtnSz - textSize.x) * 0.5f),
                                 std::round(rMin.y + (secBtnSz - textSize.y) * 0.5f));
                const ImVec4 ink = ImLerp(loopCol, ImVec4(loopCol.x * 0.68f, loopCol.y * 0.68f,
                                                         loopCol.z * 0.68f, loopCol.w), dockLight);
                dl->AddText(font, fontSize, pos, ImColor(ink), "1");
            }
            bx += secBtnSz + btnGap;

            // Кнопка «Оборот бокса / Текст песни (Караоке)» в нижнем баре
            ImGui::SetCursorPos(ImVec2(bx, row1CenterY - secBtnSz * 0.5f));
            if (IconButton("##LyricsFlipBtn", IconType::Lyrics, ImVec2(secBtnSz, secBtnSz), g_lyricsInspectMode, getUICol(bx + secBtnSz * 0.5f, row1CenterY), hudAlpha, false, 0.0f, dockLight, true)) {
                g_lyricsInspectMode = !g_lyricsInspectMode;
                g_inspectShowFront = false;
                if (g_lyricsInspectMode) {
                    triggerAutoLyricsForTrack(displayTrackIdx, audio);
                }
            }

            const float barW = 260.0f * dockScale;
            const float barH = 16.0f * dockScale;
            const float barX = centerAxisX - barW * 0.5f;

            static bool s_isScrubbing = false;
            static float s_scrubTime = 0.0f;

            float curSec = audio.getPlaybackPosition();
            float totSec = audio.getDuration();
            if (!s_isScrubbing) {
                s_scrubTime = curSec;
            }

            static int s_cachedCurSeconds = INT_MIN;
            static int s_cachedTotSeconds = INT_MIN;
            static std::string s_cachedCurTimeStr;
            static std::string s_cachedTotTimeStr;
            const int curSeconds = static_cast<int>(std::floor(s_isScrubbing ? s_scrubTime : curSec));
            const int totSeconds = static_cast<int>(std::floor(totSec));
            if (curSeconds != s_cachedCurSeconds) {
                s_cachedCurSeconds = curSeconds;
                s_cachedCurTimeStr = formatTime(s_isScrubbing ? s_scrubTime : curSec);
            }
            if (totSeconds != s_cachedTotSeconds) {
                s_cachedTotSeconds = totSeconds;
                s_cachedTotTimeStr = formatTime(totSec);
            }
            const std::string& curTimeStr = s_cachedCurTimeStr;
            const std::string& totTimeStr = s_cachedTotTimeStr;

            ImVec2 curTimeSz = ImGui::CalcTextSize(curTimeStr.c_str());
            ImVec2 totTimeSz = ImGui::CalcTextSize(totTimeStr.c_str());

            ImGui::SetCursorPos(ImVec2(barX - curTimeSz.x - 10.0f * dockScale, row2CenterY - curTimeSz.y * 0.5f));
            ImGui::TextColored(ImLerp(getUICol(barX - curTimeSz.x * 0.5f, row2CenterY), dockInk, dockLight * 0.65f), "%s", curTimeStr.c_str());

            ImGui::SetCursorPos(ImVec2(barX, row2CenterY - barH * 0.5f));
            if (CustomScrubber("##CenteredScrubber", &s_scrubTime, totSec, barW, barH, getUICol(barX + barW * 0.5f, row2CenterY), true, &s_isScrubbing, dockLight)) {
                audio.seekTo((totSec > 0.0f) ? (s_scrubTime / totSec) : 0.0f);
            }

            ImGui::SetCursorPos(ImVec2(barX + barW + 10.0f * dockScale, row2CenterY - totTimeSz.y * 0.5f));
            ImGui::TextColored(ImLerp(ImVec4(0.75f, 0.80f, 0.88f, hudAlpha), dockInk, dockLight), "%s", totTimeStr.c_str());

            const float rightCenterY = dockH * 0.5f;
            const float volBarW = 86.0f * dockScale;
            const float volBarH = 16.0f * dockScale;
            const float muteBtnSz = 30.0f * dockScale;
            const float rightPad = 22.0f * dockScale;

            float volBarX = dockW - rightPad - volBarW;
            float muteBtnX = volBarX - 8.0f * dockScale - muteBtnSz;

            float curVol = audio.isMuted() ? 0.0f : audio.getVolume();
            IconType volIcon = (audio.isMuted() || curVol <= 0.001f) ? IconType::Mute : IconType::Volume;

            ImGui::SetCursorPos(ImVec2(muteBtnX, rightCenterY - muteBtnSz * 0.5f));
            if (IconButton("##MuteBtn", volIcon, ImVec2(muteBtnSz, muteBtnSz), audio.isMuted(), getUICol(muteBtnX + muteBtnSz * 0.5f, rightCenterY), hudAlpha, false, curVol, dockLight, true)) {
                audio.toggleMute();
            }

            ImGui::SetCursorPos(ImVec2(volBarX, rightCenterY - volBarH * 0.5f));
            float vol = curVol;
            if (CustomScrubber("##VolScrubber", &vol, 1.0f, volBarW, volBarH, getUICol(volBarX + volBarW * 0.5f, rightCenterY), false, nullptr, dockLight)) {
                audio.setVolume(vol);
            }

            ImGui::End();
            ImGui::PopStyleColor(3);
        }
        if (dockVisible && WinterEffects::instance().isVisible()) {
            const float capTop = 17.0f * dockScale;
            const float capHeight = 25.0f * dockScale;
            ImGui::SetNextWindowPos(ImVec2(dockX, dockY - capTop), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(dockW, capHeight), ImGuiCond_Always);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::Begin("##DockSnowCap", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoInputs |
                         ImGuiWindowFlags_NoBringToFrontOnFocus);
            float capBrightness = 1.0f;
            if (g_lyricsInspectMode || g_inspectProgress > 0.001f) {
                const float sceneFocus = Animation::smoothStep(std::clamp(
                    0.72f * g_inspectProgress + 0.28f * g_lyricsWindowProgress, 0.0f, 1.0f));
                capBrightness = 1.0f - 0.14f * sceneFocus;
            }
            WinterEffects::instance().drawDockSnowCaps(
                ImGui::GetWindowDrawList(), dockX, dockY, dockW, dockH, dockScale, hudAlpha, capBrightness);
            ImGui::End();
            ImGui::PopStyleVar();
        }
}

void drawHotkeysDialog(float themeEase, const glm::vec3& currentThemeAccent) {
        // ------------------ ДИАЛОГ С ГОРАЧИМИ КЛАВИШАМИ ------------------
        static bool s_hotkeysWasOpen = false;
        if (g_showHotkeysDialog && !s_hotkeysWasOpen) {
            ImGui::OpenPopup("Горячие клавиши##Modal");
        }
        s_hotkeysWasOpen = g_showHotkeysDialog;
        ImGui::SetNextWindowSize(ImVec2(500.0f, 480.0f), ImGuiCond_Appearing);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f, 16.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 18.0f);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, CalmGlassSurface(themeEase, 1.0f, true));
        ImGui::PushStyleColor(ImGuiCol_Border, CalmGlassBorder(themeEase));
        if (ImGui::BeginPopupModal("Горячие клавиши##Modal", &g_showHotkeysDialog, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
            DrawWindowMaterial(themeEase);
            ImGui::TextColored(ImVec4(currentThemeAccent.r, currentThemeAccent.g, currentThemeAccent.b, 1.0f), "Горячие клавиши Jewel Box Player");
            ImGui::Separator();
            ImGui::Spacing();

            auto drawShortcutRow = [&](const char* keys, const char* desc) {
                const ImVec4 keyInk = ImLerp(ImVec4(0.42f, 0.82f, 1.0f, 1.0f), ImVec4(0.12f, 0.38f, 0.68f, 1.0f), themeEase);
                const ImVec4 descInk = ImLerp(ImVec4(0.92f, 0.94f, 0.98f, 1.0f), ImVec4(0.14f, 0.17f, 0.22f, 1.0f), themeEase);
                ImGui::TextColored(keyInk, "%-22s", keys);
                ImGui::SameLine(190.0f);
                ImGui::TextColored(descInk, "%s", desc);
            };

            drawShortcutRow("Пробел", "Воспроизведение / Пауза");
            drawShortcutRow("Ctrl + ->  /  N  /  .", "Следующий трек");
            drawShortcutRow("Ctrl + <-  /  P  /  ,", "Предыдущий трек");
            drawShortcutRow("<-  /  ->", "Перемотка на ±5 сек (с Shift: ±15 сек)");
            drawShortcutRow("Вверх  /  Вниз", "Громкость ±5%");
            drawShortcutRow("M", "Включить / выключить звук");
            drawShortcutRow("S", "Случайный порядок (Shuffle)");
            drawShortcutRow("Ctrl + R  /  T", "Циклический повтор (Трек / Всё / Выкл)");
            drawShortcutRow("L", "Текст песни (Оборот 3D-бокса)");
            drawShortcutRow("R", "Рулетка случайного выбора");
            drawShortcutRow("Ctrl + F  /  /", "Быстрый поиск");
            drawShortcutRow("Ctrl + O", "Добавить файлы в коллекцию");
            drawShortcutRow("Ctrl + Shift + O", "Добавить папку в коллекцию");
            drawShortcutRow("F1", "Эта справка по горячим клавишам");
            drawShortcutRow("F3", "Дебаг-монитор производительности");
            drawShortcutRow("Esc", "Закрыть текст / сбросить поиск");

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            ImGui::TextColored(ImLerp(ImVec4(0.68f, 0.74f, 0.85f, 0.95f), ImVec4(0.34f, 0.38f, 0.45f, 0.95f), themeEase),
                               "Медиаклавиши клавиатуры/гарнитуры и шторка SMTC работают глобально.");

            ImGui::Spacing();
            float btnW = 110.0f;
            ImGui::SetCursorPosX((500.0f - btnW) * 0.5f);
            if (ImGui::Button("Закрыть", ImVec2(btnW, 30.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                g_showHotkeysDialog = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);
}
