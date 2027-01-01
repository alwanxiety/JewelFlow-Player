#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>

#include <glad/glad.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

#include "AudioEngine.hpp"
#include "Animation.hpp"
#include "Metadata.hpp"
#include "Renderer.hpp"
#include "YandexMusicManager.hpp"
#include "ApplicationState.hpp"
#include "ShelfSystem.hpp"
#include "ui/AccountIcons.hpp"
#include "ui/UIComponents.hpp"
#include "SettingsUI.hpp"

extern ImFont* g_fontTitleLarge;
extern ImFont* g_fontTitleBold;
extern ImFont* g_fontSettingsBold;
extern ImFont* g_fontMainMed;
extern ImFont* g_fontMain;
extern bool g_boldInterfaceFont;
extern bool g_lightTheme;
extern bool g_showSettingsWindow;
extern float g_settingsAnimProgress;
extern char g_ymTokenInput[4096];

std::string AppGetClipboardUtf8Clean();
void saveSettingsToDisk(const AudioEngine& audio);

extern std::vector<ImDrawList*> g_settingsForegroundDrawLists;

void drawSettingsScreen(const SettingsUIContext& ctx) {
    const int w = ctx.w;
    const int h = ctx.h;
    ImGuiIO& io = ctx.io;
    const double now = ctx.now;
    double& lastActiveTime = ctx.lastActiveTime;
    const float themeEase = ctx.themeEase;
    const float topBarY = ctx.topBarY;
    const float topBarH = ctx.topBarH;
    const float leftCtrlW = ctx.leftCtrlW;
    const float setPillX = ctx.setPillX;
    const float setPillY = ctx.setPillY;
    Renderer& renderer = ctx.renderer;
    AudioEngine& audio = ctx.audio;
    bool& settingsAAExpanded = ctx.settingsAAExpanded;
    FileDialog& fileDialog = ctx.fileDialog;

                        static float s_settingsScroll = 0.0f;
            static float s_settingsScrollTarget = 0.0f;
            static bool s_settingsScrollInit = false;
            static float s_settingsThumbOpacity = 0.70f;
            static float s_dragGrabOffset = 0.0f;
            static float s_accountsScrollY = 0.0f;
            static bool s_accountsScrollReady = false;
            static ImRect s_vkAccountRect;
            static ImRect s_ymAccountRect;
            if (!g_showSettingsWindow) {
                settingsAAExpanded = false;
                if (g_settingsAnimProgress <= 0.0f) {
                    s_settingsScroll = 0.0f;
                    s_settingsScrollTarget = 0.0f;
                    s_settingsScrollInit = false;
                    s_settingsThumbOpacity = 0.70f;
                    s_dragGrabOffset = 0.0f;
                    s_accountsScrollReady = false;
                }
            }
            if (!g_showSettingsWindow && g_settingsAnimProgress <= 0.0f) return;
            const ImVec2 viewport = io.DisplaySize;
            if (viewport.y <= 0.0f || viewport.x <= 0.0f) return;
            const float progress = g_settingsAnimProgress;
            const float reveal = Animation::smoothStep(progress);
            const float surfaceAlpha = glm::smoothstep(0.0f, 0.65f, progress);
            const ImVec2 origin(setPillX + leftCtrlW * 0.5f, topBarY + topBarH * 0.5f);
            const ImVec2 start = ImLerp(origin, ImVec2(0, 0), reveal);
            const ImVec2 end = ImLerp(origin, viewport, reveal);
            const float rounding = 18.0f * (1.0f - reveal);
            const float settingsLight = themeEase;
            const glm::vec3 setAcc = renderer.getAccentAtScreenPos(glm::vec2(viewport.x * 0.5f, viewport.y * 0.5f));
            const ImVec4 accent(setAcc.r, setAcc.g, setAcc.b, 1.0f);
            const ImVec4 ink = ImLerp(ImVec4(0.94f, 0.95f, 0.97f, 1), ImVec4(0.12f, 0.14f, 0.18f, 1), settingsLight);
            const ImVec4 muted = ImLerp(ImVec4(0.65f, 0.69f, 0.75f, 1), ImVec4(0.36f, 0.40f, 0.47f, 1), settingsLight);

            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(viewport);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
            ImGui::Begin("##PlayerSettingsScreen", nullptr,
                ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
            ImDrawList* backdrop = ImGui::GetWindowDrawList();
            g_settingsForegroundDrawLists.push_back(backdrop);
            // Матовое стекло как у островков: нейтрально-серое, с едва заметным акцентом и плотнее панелей.
            ImVec4 settingsGlass = SettingsGlassSurface(settingsLight, setAcc);
            settingsGlass.w *= surfaceAlpha;
            DrawFrostedBackdropSurface(*backdrop, start, end, rounding, 0, settingsGlass, surfaceAlpha, w, h, !ctx.cachedBackdrop);

            const float contentT = std::clamp((progress - 0.40f) / 0.56f, 0.0f, 1.0f);
            const float contentEase = Animation::smootherStep(contentT);
            const float contentAlpha = contentEase;
            const float uiScale = std::clamp(std::min(viewport.x / 1380.0f, viewport.y / 800.0f), 1.0f, 1.45f);
            const float scrollbarReveal = glm::smoothstep(0.55f, 1.0f, reveal);
            const float scrollbarAlpha = contentAlpha * scrollbarReveal;
            const ImVec2 panelMin(std::min(start.x, end.x), std::min(start.y, end.y));
            const ImVec2 panelMax(std::max(start.x, end.x), std::max(start.y, end.y));
            ImGuiWindow* settingsListWindow = nullptr;
            if (contentAlpha > 0.0f) {
                const float pageWidth = std::min(840.0f * uiScale, std::max(1.0f, viewport.x - 48.0f * uiScale));
                const float pageLeft = (viewport.x - pageWidth) * 0.5f;
                const float contentOffset = 12.0f * uiScale * (1.0f - contentEase);
                ImFont* settingsFont = g_boldInterfaceFont ? g_fontSettingsBold : g_fontMainMed;
                ImFont* descriptionFont = g_fontMain ? g_fontMain : ImGui::GetFont();
                ImFont* categoryFont = g_fontTitleBold ? g_fontTitleBold : ImGui::GetFont();
                if (uiScale >= 1.12f) {
                    settingsFont = g_boldInterfaceFont
                        ? (g_fontTitleBold ? g_fontTitleBold : g_fontSettingsBold)
                        : (g_fontMainLarge ? g_fontMainLarge : g_fontMainMed);
                    if (g_fontMainMed) descriptionFont = g_fontMainMed;
                    if (g_fontTitleMed) categoryFont = g_fontTitleMed;
                }
                if (uiScale >= 1.28f) {
                    settingsFont = g_boldInterfaceFont
                        ? (g_fontTitleBold ? g_fontTitleBold : g_fontArtistLarge)
                        : (g_fontArtistLarge ? g_fontArtistLarge : g_fontMainLarge);
                }
                if (!settingsFont) settingsFont = ImGui::GetFont();
                ImGui::PushFont(settingsFont ? settingsFont : ImGui::GetFont());
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, contentAlpha);
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);
                ImGui::PushStyleColor(ImGuiCol_Text, ink);
                ImGui::PushClipRect(start, end, true);
                ImGui::SetCursorPos(ImVec2(pageLeft, 20.0f * uiScale + contentOffset));
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(accent.x, accent.y, accent.z, 0.14f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(accent.x, accent.y, accent.z, 0.22f));
                if (ImGui::Button("‹  Назад", ImVec2(92.0f * uiScale, 34.0f * uiScale))) {
                    g_showSettingsWindow = false;
                    lastActiveTime = now;
                }
                ImGui::PopStyleColor(3);
                ImGui::SetCursorPos(ImVec2(pageLeft, 66.0f * uiScale + contentOffset));
                ImVec2 listViewportMin(0.0f, 0.0f);
                ImVec2 listViewportMax(0.0f, 0.0f);
                ImGui::BeginChild("##SettingsList", ImVec2(pageWidth, 0), false, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                settingsListWindow = ImGui::GetCurrentWindow();
                listViewportMin = settingsListWindow->Pos;
                listViewportMax = ImVec2(listViewportMin.x + settingsListWindow->Size.x,
                                         listViewportMin.y + settingsListWindow->Size.y);

                const float scrollMaxY = settingsListWindow->ScrollMax.y;
                const float viewH = std::max(1.0f, settingsListWindow->Size.y);
                const float kTrackW = 9.0f * uiScale;
                const float kHitW = 22.0f * uiScale;
                const float kRightMargin = 12.0f * uiScale;
                const float kTrackTop = 78.0f * uiScale;
                const float kBottomMargin = 26.0f * uiScale;
                const float trackH = viewport.y - kTrackTop - kBottomMargin;
                const float trackX = viewport.x - kRightMargin - kTrackW;
                const float hitX = trackX + (kTrackW - kHitW) * 0.5f;
                const ImVec2 trackMin(trackX, kTrackTop);
                const ImVec2 trackMax(trackX + kTrackW, kTrackTop + trackH);
                const ImVec2 hitMin(hitX, kTrackTop);
                const ImVec2 hitMax(hitX + kHitW, kTrackTop + trackH);
                const bool scrollable = scrollMaxY > 0.5f && trackH > 24.0f;
                const bool panelOverlapsTrack = hitMax.x > panelMin.x && hitMin.x < panelMax.x &&
                                                hitMax.y > panelMin.y && hitMin.y < panelMax.y;
                const bool scrollbarVisible = scrollable && scrollbarAlpha > 0.01f && panelOverlapsTrack;
                const bool trackWithinPanel = hitMin.x >= panelMin.x && hitMax.x <= panelMax.x &&
                                              hitMin.y >= panelMin.y && hitMax.y <= panelMax.y;
                const bool panelInteractive = g_showSettingsWindow && scrollable && trackWithinPanel &&
                                              scrollbarAlpha > 0.5f;
                const float thumbH = scrollable
                    ? std::max(46.0f * uiScale, std::min(trackH, trackH * (viewH / (viewH + scrollMaxY))))
                    : 0.0f;
                const float thumbTravel = std::max(1.0f, trackH - thumbH);
                const float dt = std::clamp(io.DeltaTime, 0.001f, 0.05f);
                float scrollNorm = (scrollMaxY > 0.0f) ? std::clamp(s_settingsScroll / scrollMaxY, 0.0f, 1.0f) : 0.0f;

                bool sbHovered = false;
                bool sbActive = false;
                bool sbOpen = false;
                if (scrollbarVisible) {
                    ImGui::SetNextWindowPos(hitMin, ImGuiCond_Always);
                    ImGui::SetNextWindowSize(ImVec2(kHitW, trackH), ImGuiCond_Always);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
                    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 1.0f);
                    const ImGuiWindowFlags scrollFlags =
                        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                        ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoFocusOnAppearing;
                    ImGui::Begin("##SettingsScrollbar", nullptr, scrollFlags);
                    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
                    ImGui::PushClipRect(panelMin, panelMax, true);
                    ImGui::BeginDisabled(!panelInteractive);
                    ImGui::InvisibleButton("##SettingsScrollbarTrack", ImVec2(kHitW, trackH), ImGuiButtonFlags_NoNavFocus);
                    ImGui::EndDisabled();
                    const bool itemActivated = panelInteractive && ImGui::IsItemActivated();
                    sbActive = panelInteractive && ImGui::IsItemActive();
                    sbHovered = panelInteractive && ImGui::IsItemHovered();
                    if (itemActivated) {
                        const float currentThumbTop = trackMin.y + scrollNorm * thumbTravel;
                        const float mouseY = io.MousePos.y;
                        s_dragGrabOffset = (mouseY >= currentThumbTop && mouseY <= currentThumbTop + thumbH)
                            ? mouseY - currentThumbTop : thumbH * 0.5f;
                    }
                    sbOpen = true;
                }

                if (scrollable) {
                    if (!s_settingsScrollInit) {
                        s_settingsScroll = std::clamp(settingsListWindow->Scroll.y, 0.0f, scrollMaxY);
                        s_settingsScrollTarget = s_settingsScroll;
                        s_settingsScrollInit = true;
                    }
                    s_settingsScrollTarget = std::clamp(s_settingsScrollTarget, 0.0f, scrollMaxY);
                    s_settingsScroll = std::clamp(s_settingsScroll, 0.0f, scrollMaxY);
                    if (g_searchAuthFlow.settingsFlow && g_searchAuthFlow.scrollRequested && s_accountsScrollReady) {
                        s_settingsScrollTarget = std::clamp(s_accountsScrollY - 4.0f * uiScale, 0.0f, scrollMaxY);
                        g_searchAuthFlow.scrollRequested = false;
                        g_searchAuthFlow.highlightTime = 1.6f;
                        lastActiveTime = now;
                    }
                    const ImVec2 listMin = settingsListWindow->Pos;
                    const ImVec2 listMax(listMin.x + settingsListWindow->Size.x, listMin.y + settingsListWindow->Size.y);
                    const bool listHovered = panelInteractive && ImGui::IsMouseHoveringRect(listMin, listMax, false);
                    if (sbActive) {
                        const float targetThumbTop = std::clamp(io.MousePos.y - s_dragGrabOffset,
                            trackMin.y, trackMin.y + thumbTravel);
                        s_settingsScrollTarget = ((targetThumbTop - trackMin.y) / thumbTravel) * scrollMaxY;
                        s_settingsScroll = s_settingsScrollTarget;
                        lastActiveTime = now;
                    } else if ((sbHovered || listHovered) && io.MouseWheel != 0.0f) {
                        s_settingsScrollTarget = std::clamp(
                            s_settingsScrollTarget - io.MouseWheel * 72.0f * uiScale,
                            0.0f, scrollMaxY);
                        lastActiveTime = now;
                    }
                    if (s_settingsScrollTarget != s_settingsScroll) {
                        s_settingsScroll = Animation::follow(s_settingsScroll, s_settingsScrollTarget,
                            Animation::followWeight(16.0f, dt), 0.05f);
                        lastActiveTime = now;
                    }
                    s_settingsScroll = std::clamp(s_settingsScroll, 0.0f, scrollMaxY);
                    s_settingsScrollTarget = std::clamp(s_settingsScrollTarget, 0.0f, scrollMaxY);
                } else {
                    s_settingsScroll = 0.0f;
                    s_settingsScrollTarget = 0.0f;
                }

                if (sbOpen) {
                    scrollNorm = (scrollMaxY > 0.0f) ? std::clamp(s_settingsScroll / scrollMaxY, 0.0f, 1.0f) : 0.0f;
                    const ImVec2 thumbMin(trackMin.x, trackMin.y + scrollNorm * thumbTravel);
                    const ImVec2 thumbMax(trackMax.x, thumbMin.y + thumbH);
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    const float rounding = kTrackW * 0.5f;
                    const float targetOpacity = sbActive ? 0.96f : (sbHovered ? 0.90f : 0.80f);
                    if (s_settingsThumbOpacity != targetOpacity) {
                        s_settingsThumbOpacity = Animation::follow(s_settingsThumbOpacity, targetOpacity,
                            Animation::followWeight(14.0f, dt), 0.002f);
                        lastActiveTime = now;
                    }
                    const ImVec2 thumbCenter((thumbMin.x + thumbMax.x) * 0.5f,
                                             (thumbMin.y + thumbMax.y) * 0.5f);
                    const glm::vec3 thumbAccent = renderer.getAccentAtScreenPos(glm::vec2(thumbCenter.x, thumbCenter.y));
                    const ImVec4 islandDark(thumbAccent.r * 0.04f + 0.06f,
                                            thumbAccent.g * 0.04f + 0.07f,
                                            thumbAccent.b * 0.04f + 0.09f, 0.66f);
                    const ImVec4 islandLight(thumbAccent.r * 0.04f + 0.82f,
                                             thumbAccent.g * 0.04f + 0.83f,
                                             thumbAccent.b * 0.04f + 0.85f, 0.46f);
                    ImVec4 thumbTint = ImLerp(islandDark, islandLight, settingsLight);
                    const float thumbAlpha = s_settingsThumbOpacity * scrollbarAlpha;
                    thumbTint.w *= thumbAlpha;
                    const ImVec4 thumbBorder(thumbAccent.r * 0.12f + 0.36f,
                                             thumbAccent.g * 0.12f + 0.36f,
                                             thumbAccent.b * 0.12f + 0.36f,
                                             0.18f * thumbAlpha);
                    const ImVec4 glassBase = GlassOverlaySurface(settingsLight, setAcc);
                    dl->AddRectFilled(thumbMin, thumbMax,
                        ImGui::GetColorU32(ImVec4(glassBase.x, glassBase.y, glassBase.z, thumbAlpha)), rounding);
                    dl->AddRectFilled(thumbMin, thumbMax, ImGui::GetColorU32(thumbTint), rounding);
                    dl->AddRect(thumbMin, thumbMax, ImGui::GetColorU32(thumbBorder), rounding, 0, 1.0f);
                    ImGui::PopClipRect();
                    ImGui::End();
                    ImGui::PopStyleVar(3);
                }

                if (settingsListWindow->Scroll.y != s_settingsScroll) {
                    const float deltaY = settingsListWindow->Scroll.y - s_settingsScroll;
                    settingsListWindow->Scroll.y = s_settingsScroll;
                    settingsListWindow->DC.CursorStartPos.y += deltaY;
                    settingsListWindow->DC.CursorPos.y += deltaY;
                    settingsListWindow->DC.CursorPosPrevLine.y += deltaY;
                    settingsListWindow->DC.CursorMaxPos.y += deltaY;
                    settingsListWindow->DC.IdealMaxPos.y += deltaY;
                    settingsListWindow->WorkRect.Min.y += deltaY;
                    settingsListWindow->WorkRect.Max.y += deltaY;
                    settingsListWindow->ParentWorkRect.Min.y += deltaY;
                    settingsListWindow->ParentWorkRect.Max.y += deltaY;
                    settingsListWindow->ContentRegionRect.Min.y += deltaY;
                    settingsListWindow->ContentRegionRect.Max.y += deltaY;
                }
                ImGui::PushFont(g_fontTitleLarge ? g_fontTitleLarge : ImGui::GetFont());
                ImGui::TextUnformatted("Настройки");
                ImGui::PopFont();
                const float contentWidth = ImGui::GetContentRegionAvail().x;
                const float contentRight = ImGui::GetCursorPosX() + contentWidth;
                const auto category = [&](const char* title) {
                    ImGui::Dummy(ImVec2(0, 10.0f * uiScale));
                    ImGui::PushFont(categoryFont ? categoryFont : ImGui::GetFont());
                    ImGui::TextUnformatted(title);
                    ImGui::PopFont();
                };
                auto settingsRow = [&](const char* label, const char* description, float controlWidth) {
                    ImGui::BeginGroup();
                    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * uiScale, 3.0f * uiScale));
                    ImGui::AlignTextToFramePadding();
                    ImGui::PushTextWrapPos(std::max(1.0f, contentRight - controlWidth - 16.0f * uiScale));
                    ImGui::TextUnformatted(label);
                    if (description) {
                        ImGui::PushFont(descriptionFont ? descriptionFont : ImGui::GetFont());
                        ImGui::TextColored(muted, "%s", description);
                        ImGui::PopFont();
                    }
                    ImGui::PopTextWrapPos();
                    ImGui::PopStyleVar();
                    ImGui::EndGroup();
                    if (controlWidth > 0.0f)
                        ImGui::SameLine(contentRight - controlWidth);
                };
                auto settingsToggle = [&](const char* label, const char* description, const char* id, bool& value) {
                    settingsRow(label, description, 46.0f * uiScale);
                    return AnimatedToggle(id, &value, accent, contentAlpha, settingsLight, uiScale);
                };

                category("Интерфейс");
                if (settingsToggle("Светлая тема", "Переключает оформление плеера между тёмной и светлой темой.", "##LightThemeToggle", g_lightTheme)) {
                    g_screenBlur.reusable = false;
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }
                if (settingsToggle("Жирный шрифт интерфейса", "Использует более плотное начертание для надписей в интерфейсе.", "##BoldToggle", g_boldInterfaceFont)) {
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }
                bool winterOn = g_winterThemeEnabled;
                if (settingsToggle("Зимняя тема",
                                   "Снежные шапки на панели воспроизведения, гирлянда на поиске и снегопад. Автоматически включается с 1 декабря по 1 марта.",
                                   "##WinterThemeToggle", winterOn)) {
                    setWinterThemeManualChoice(winterOn);
                    g_screenBlur.reusable = false;
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }
                if (settingsToggle("Мини-караоке", "Показывает синхронизированный текст песни над панелью управления воспроизведением.", "##MiniLyricsToggle", g_miniLyricsEnabled)) {
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }
                if (settingsToggle("Стрелки у краёв", "Показывать кнопки перехода к началу и концу библиотеки у краёв окна.", "##EdgeArrowsToggle", g_edgeArrowsEnabled)) {
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }
                {
                    constexpr const char* shelfLabels[] = {"Локальная медиатека", "Музыка VK"};
                    const int curShelf = g_openVkOnStartup ? 1 : 0;
                    const char* shelfPreview = shelfLabels[curShelf];
                    const float comboWidth = std::min(196.0f * uiScale, contentWidth);
                    const bool inlineShelf = contentWidth >= 360.0f * uiScale;
                    const ImVec4 border = CalmGlassBorder(settingsLight);
                    const ImVec4 island = CalmGlassSurface(settingsLight);
                    const ImVec4 matte = [&] {
                        ImVec4 c = SettingsGlassSurface(settingsLight, setAcc);
                        c.w = 1.0f;
                        return c;
                    }();
                    ImVec4 field = ImLerp(matte, island, island.w);
                    field.w = 1.0f;
                    const ImVec4 hover = ImLerp(field, ink, 0.09f);
                    settingsRow("Полка при запуске по умолчанию",
                                "Какую полку открывать сразу после запуска плеера.",
                                inlineShelf ? comboWidth : 0.0f);
                    if (!inlineShelf)
                        ImGui::SetCursorPosX(contentRight - comboWidth);
                    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f * uiScale, 8.0f * uiScale));
                    ImGui::PushStyleColor(ImGuiCol_Button, field);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hover);
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, hover);
                    ImGui::PushStyleColor(ImGuiCol_Border, border);
                    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12.0f * uiScale);
                    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
                    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
                    auto drawShelfButton = [&](float width) {
                        const bool pressed = ImGui::Button("##StartupShelfSelector", ImVec2(width, ImGui::GetFrameHeight()));
                        const ImRect row(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                        const ImVec2 textPos(row.Min.x + ImGui::GetStyle().FramePadding.x,
                            row.GetCenter().y - ImGui::GetTextLineHeight() * 0.5f - 1.0f);
                        ImGui::RenderTextClipped(textPos, row.Max, shelfPreview, nullptr, nullptr, ImVec2(0, 0), &row);
                        if (width >= 100.0f * uiScale) {
                            for (int i = 0; i < 3; ++i)
                                ImGui::GetWindowDrawList()->AddCircleFilled(
                                    ImVec2(row.Max.x - 24.0f * uiScale + 5.0f * uiScale * i, row.GetCenter().y),
                                    1.35f * uiScale, ImGui::GetColorU32(muted));
                        }
                        return pressed;
                    };
                    if (drawShelfButton(comboWidth))
                        ImGui::OpenPopup("##StartupShelfOptions");
                    const ImRect trigger(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                    const float rowHeight = trigger.GetHeight();
                    const float optionsHeight = IM_ARRAYSIZE(shelfLabels) * rowHeight;
                    const bool above = trigger.Max.y + optionsHeight > io.DisplaySize.y &&
                                       trigger.Min.y >= optionsHeight;
                    ImGui::SetNextWindowPos(ImVec2(trigger.Min.x, above ? trigger.Min.y - optionsHeight : trigger.Min.y));
                    ImGui::SetNextWindowSize(ImVec2(comboWidth, rowHeight + optionsHeight));
                    ImGui::PushStyleColor(ImGuiCol_PopupBg, field);
                    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 12.0f * uiScale);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
                    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
                    if (ImGui::BeginPopup("##StartupShelfOptions")) {
                        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
                        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
                        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                        const auto drawHeader = [&] {
                            if (drawShelfButton(-FLT_MIN))
                                ImGui::CloseCurrentPopup();
                        };
                        if (!above)
                            drawHeader();
                        for (int i = 0; i < IM_ARRAYSIZE(shelfLabels); ++i) {
                            const bool selected = i == curShelf;
                            if (ImGui::Button(shelfLabels[i], ImVec2(-FLT_MIN, rowHeight))) {
                                if (!selected) {
                                    g_openVkOnStartup = (i == 1);
                                    saveSettingsToDisk(audio);
                                    lastActiveTime = now;
                                }
                                ImGui::CloseCurrentPopup();
                            }
                            if (selected && comboWidth >= 100.0f * uiScale) {
                                const ImRect row(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                                ImGui::RenderCheckMark(ImGui::GetWindowDrawList(),
                                    ImVec2(row.Max.x - 22.0f * uiScale, row.GetCenter().y - 5.5f * uiScale),
                                    ImGui::GetColorU32(ink), 11.0f * uiScale);
                            }
                        }
                        if (above)
                            drawHeader();
                        ImGui::PopStyleColor();
                        ImGui::PopStyleVar();
                        ImGui::EndPopup();
                    }
                    ImGui::PopStyleVar(7);
                    ImGui::PopStyleColor();
                    ImGui::PopStyleColor(4);
                }

                category("Графика");
                float aaControlHeight = 35.0f;
                constexpr const char* aaLabels[] = {"2x MSAA", "FXAA", "Выкл."};
                constexpr AAMode aaModes[] = {AAMode::MSAA, AAMode::FXAA, AAMode::Off};
                const AAMode curAA = renderer.getAAMode();
                const char* aaPreview = curAA == AAMode::MSAA ? aaLabels[0] :
                    curAA == AAMode::FXAA ? aaLabels[1] : aaLabels[2];
                const float comboWidth = std::min(160.0f * uiScale, contentWidth);
                const bool inlineAA = contentWidth >= 310.0f * uiScale;
                const ImVec4 border = CalmGlassBorder(settingsLight);
                const ImVec4 island = CalmGlassSurface(settingsLight);
                const ImVec4 matte = [&] {
                    ImVec4 c = SettingsGlassSurface(settingsLight, setAcc);
                    c.w = 1.0f;
                    return c;
                }();
                ImVec4 field = ImLerp(matte, island, island.w);
                field.w = 1.0f; // Match the island over the settings surface without showing controls through the menu.
                const ImVec4 hover = ImLerp(field, ink, 0.09f);
                settingsRow("Сглаживание сцены",
                            "Смягчает края объектов. 2x MSAA даёт лучшее качество, FXAA работает быстрее.",
                            inlineAA ? comboWidth : 0.0f);
                if (!inlineAA)
                    ImGui::SetCursorPosX(contentRight - comboWidth);
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f * uiScale, 8.0f * uiScale));
                ImGui::PushStyleColor(ImGuiCol_Button, field);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hover);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, hover);
                ImGui::PushStyleColor(ImGuiCol_Border, border);
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12.0f * uiScale);
                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
                ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
                auto drawAAButton = [&](float width) {
                    const bool pressed = ImGui::Button("##Antialiasing", ImVec2(width, ImGui::GetFrameHeight()));
                    const ImRect row(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                    const ImVec2 textPos(row.Min.x + ImGui::GetStyle().FramePadding.x,
                        row.GetCenter().y - ImGui::GetTextLineHeight() * 0.5f - 1.0f);
                    ImGui::RenderTextClipped(textPos, row.Max, aaPreview, nullptr, nullptr, ImVec2(0, 0), &row);
                    if (comboWidth >= 100.0f * uiScale) {
                        for (int i = 0; i < 3; ++i)
                            ImGui::GetWindowDrawList()->AddCircleFilled(
                                ImVec2(row.Max.x - 24.0f * uiScale + 5.0f * uiScale * i, row.GetCenter().y),
                                1.35f * uiScale, ImGui::GetColorU32(muted));
                    }
                    return pressed;
                };
                if (drawAAButton(comboWidth))
                    ImGui::OpenPopup("##AntialiasingOptions");
                const ImRect trigger(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                aaControlHeight = trigger.GetHeight();

                const float rowHeight = trigger.GetHeight();
                const float optionsHeight = IM_ARRAYSIZE(aaLabels) * rowHeight;
                const bool above = trigger.Max.y + optionsHeight > io.DisplaySize.y &&
                                   trigger.Min.y >= optionsHeight;
                ImGui::SetNextWindowPos(ImVec2(trigger.Min.x, above ? trigger.Min.y - optionsHeight : trigger.Min.y));
                ImGui::SetNextWindowSize(ImVec2(comboWidth, rowHeight + optionsHeight));
                ImGui::PushStyleColor(ImGuiCol_PopupBg, field);
                ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 12.0f * uiScale);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
                if (ImGui::BeginPopup("##AntialiasingOptions")) {
                    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
                    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                    const auto drawHeader = [&] {
                        if (drawAAButton(-FLT_MIN))
                            ImGui::CloseCurrentPopup();
                    };
                    if (!above)
                        drawHeader();
                    for (int i = 0; i < IM_ARRAYSIZE(aaLabels); ++i) {
                        const bool selected = aaModes[i] == curAA;
                        if (ImGui::Button(aaLabels[i], ImVec2(-FLT_MIN, rowHeight))) {
                            if (!selected) {
                                renderer.setAAMode(aaModes[i]);
                                g_savedAAMode = aaModes[i];
                                saveSettingsToDisk(audio);
                                lastActiveTime = now;
                            }
                            ImGui::CloseCurrentPopup();
                        }
                        if (selected && comboWidth >= 100.0f * uiScale) {
                            const ImRect row(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                            ImGui::RenderCheckMark(ImGui::GetWindowDrawList(),
                                ImVec2(row.Max.x - 22.0f * uiScale, row.GetCenter().y - 5.5f * uiScale),
                                ImGui::GetColorU32(ink), 11.0f * uiScale);
                        }
                    }
                    if (above)
                        drawHeader();
                    ImGui::PopStyleColor();
                    ImGui::PopStyleVar();
                    ImGui::EndPopup();
                }
                settingsAAExpanded = ImGui::IsPopupOpen("##AntialiasingOptions");
                ImGui::PopStyleVar(7);
                ImGui::PopStyleColor();
                ImGui::PopStyleColor(4);
                {
                    constexpr const char* fpsLabels[] = {"Авто", "144", "120", "75", "60"};
                    constexpr int fpsValues[] = {0, 144, 120, 75, 60};
                    int curFpsIdx = 0;
                    for (int i = 0; i < IM_ARRAYSIZE(fpsValues); ++i) {
                        if (fpsValues[i] == g_savedMaxFps) { curFpsIdx = i; break; }
                    }
                    const char* fpsPreview = fpsLabels[curFpsIdx];
                    const float fpsComboWidth = std::min(160.0f * uiScale, contentWidth);
                    const bool inlineFps = contentWidth >= 310.0f * uiScale;
                    const ImVec4 fpsBorder = CalmGlassBorder(settingsLight);
                    const ImVec4 fpsIsland = CalmGlassSurface(settingsLight);
                    const ImVec4 fpsMatte = [&] {
                        ImVec4 c = SettingsGlassSurface(settingsLight, setAcc);
                        c.w = 1.0f;
                        return c;
                    }();
                    ImVec4 fpsField = ImLerp(fpsMatte, fpsIsland, fpsIsland.w);
                    fpsField.w = 1.0f;
                    const ImVec4 fpsHover = ImLerp(fpsField, ink, 0.09f);
                    settingsRow("Максимальный FPS",
                                "Ограничивает частоту кадров для снижения нагрузки. «Авто» подбирает режим автоматически.",
                                inlineFps ? fpsComboWidth : 0.0f);
                    if (!inlineFps)
                        ImGui::SetCursorPosX(contentRight - fpsComboWidth);
                    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f * uiScale, 8.0f * uiScale));
                    ImGui::PushStyleColor(ImGuiCol_Button, fpsField);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, fpsHover);
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, fpsHover);
                    ImGui::PushStyleColor(ImGuiCol_Border, fpsBorder);
                    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12.0f * uiScale);
                    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
                    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
                    auto drawFpsButton = [&](float width) {
                        const bool pressed = ImGui::Button("##MaxFps", ImVec2(width, ImGui::GetFrameHeight()));
                        const ImRect row(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                        const ImVec2 textPos(row.Min.x + ImGui::GetStyle().FramePadding.x,
                            row.GetCenter().y - ImGui::GetTextLineHeight() * 0.5f - 1.0f);
                        ImGui::RenderTextClipped(textPos, row.Max, fpsPreview, nullptr, nullptr, ImVec2(0, 0), &row);
                        if (fpsComboWidth >= 100.0f * uiScale) {
                            for (int i = 0; i < 3; ++i)
                                ImGui::GetWindowDrawList()->AddCircleFilled(
                                    ImVec2(row.Max.x - 24.0f * uiScale + 5.0f * uiScale * i, row.GetCenter().y),
                                    1.35f * uiScale, ImGui::GetColorU32(muted));
                        }
                        return pressed;
                    };
                    if (drawFpsButton(fpsComboWidth))
                        ImGui::OpenPopup("##MaxFpsOptions");
                    const ImRect trigger(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                    const float rowHeight = trigger.GetHeight();
                    const float optionsHeight = IM_ARRAYSIZE(fpsLabels) * rowHeight;
                    const bool above = trigger.Max.y + optionsHeight > io.DisplaySize.y &&
                                       trigger.Min.y >= optionsHeight;
                    ImGui::SetNextWindowPos(ImVec2(trigger.Min.x, above ? trigger.Min.y - optionsHeight : trigger.Min.y));
                    ImGui::SetNextWindowSize(ImVec2(fpsComboWidth, rowHeight + optionsHeight));
                    ImGui::PushStyleColor(ImGuiCol_PopupBg, fpsField);
                    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 12.0f * uiScale);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
                    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
                    if (ImGui::BeginPopup("##MaxFpsOptions")) {
                        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
                        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
                        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                        const auto drawHeader = [&] {
                            if (drawFpsButton(-FLT_MIN))
                                ImGui::CloseCurrentPopup();
                        };
                        if (!above)
                            drawHeader();
                        for (int i = 0; i < IM_ARRAYSIZE(fpsLabels); ++i) {
                            const bool selected = i == curFpsIdx;
                            if (ImGui::Button(fpsLabels[i], ImVec2(-FLT_MIN, rowHeight))) {
                                if (!selected) {
                                    g_savedMaxFps = fpsValues[i];
                                    saveSettingsToDisk(audio);
                                    lastActiveTime = now;
                                }
                                ImGui::CloseCurrentPopup();
                            }
                            if (selected) {
                                const ImRect row(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                                ImGui::RenderCheckMark(ImGui::GetWindowDrawList(),
                                    ImVec2(row.Max.x - 22.0f * uiScale, row.GetCenter().y - 5.5f * uiScale),
                                    ImGui::GetColorU32(ink), 11.0f * uiScale);
                            }
                        }
                        if (above)
                            drawHeader();
                        ImGui::PopStyleColor();
                        ImGui::PopStyleVar();
                        ImGui::EndPopup();
                    }
                    ImGui::PopStyleVar(7);
                    ImGui::PopStyleColor();
                    ImGui::PopStyleColor(4);
                }
                bool reflOn = renderer.isReflectionsEnabled();
                if (settingsToggle("Отражения под боксами", "Показывает отражения боксов на поверхности полки.", "##ReflToggle", reflOn)) {
                    renderer.setReflectionsEnabled(reflOn);
                    g_savedReflections = reflOn;
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }


                bool parallaxOn = renderer.isParallaxEnabled();
                if (settingsToggle("Параллакс камеры", "Слегка сдвигает сцену вслед за курсором.", "##ParallaxToggle", parallaxOn)) {
                    renderer.setParallaxEnabled(parallaxOn);
                    g_savedParallax = parallaxOn;
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }


                category("Звук");
                bool crossfadeOn = audio.isCrossfadeEnabled();
                if (settingsToggle("Плавный переход между треками", "Накладывает начало следующего трека на конец текущего.", "##CrossfadeToggle", crossfadeOn)) {
                    audio.setCrossfadeEnabled(crossfadeOn);
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }


                bool normalizationOn = audio.isVolumeNormalizationEnabled();
                if (settingsToggle("Нормализация громкости", "Выравнивает громкость между треками.", "##VolumeNormalizationToggle", normalizationOn)) {
                    audio.setVolumeNormalizationEnabled(normalizationOn);
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }


                bool enhanceOn = audio.isAudioEnhanceEnabled();
                if (settingsToggle("Улучшение звука", "Добавляет ясности звучанию и ограничивает пики громкости.", "##AudioEnhanceToggle", enhanceOn)) {
                    audio.setAudioEnhanceEnabled(enhanceOn);
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }
                if (ImGui::IsItemHovered()) {
                    showItemTooltip("Студийный Crystalizer (воздух и прозрачность) + 32-bit Soft Limiter (защита от клиппинга)");
                }

                bool autoDownloadNextOn = g_autoDownloadNext;
                if (settingsToggle("Автоматически скачивать следующие треки", "Загружает следующие композиции заранее для непрерывного воспроизведения. Если отключено, автоматически воспроизводятся только скачанные треки.", "##AutoDownloadNextToggle", autoDownloadNextOn)) {
                    g_autoDownloadNext = autoDownloadNextOn;
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }

                const float accountsSectionY = ImGui::GetCursorPosY();
                category("Аккаунты");
                s_accountsScrollY = accountsSectionY;
                s_accountsScrollReady = true;
                static GLuint vkAccountIconTex = 0;
                static GLuint ymAccountIconTex = 0;
                if (vkAccountIconTex == 0) {
                    vkAccountIconTex = MetadataParser::uploadTextureFromMemory(
                        AccountIcons::kVkPng, static_cast<int>(AccountIcons::kVkPngSize), nullptr);
                }
                if (ymAccountIconTex == 0) {
                    ymAccountIconTex = MetadataParser::uploadTextureFromMemory(
                        AccountIcons::kYandexMusicPng, static_cast<int>(AccountIcons::kYandexMusicPngSize), nullptr);
                }
                auto& accounts = YandexMusicManager::instance();
                enum class AccountButtonIcon { Logout, Login, Cancel, File, External, Paste, Check };
                ImFont* accountButtonFont = g_fontUiSmallBold ? g_fontUiSmallBold : ImGui::GetFont();
                if (uiScale >= 1.12f && g_fontMainBold) accountButtonFont = g_fontMainBold;
                auto drawAccountButtonIcon = [](ImDrawList* dl, AccountButtonIcon icon, ImVec2 center, ImU32 col, float scale) {
                    const float k = (16.0f * scale) / 24.0f;
                    const auto p = [&](float x, float y) {
                        return ImVec2(center.x + (x - 12.0f) * k, center.y + (y - 12.0f) * k);
                    };
                    const float thickness = 1.6f * scale;
                    const auto polyline = [&](std::initializer_list<ImVec2> pts, bool closed = false) {
                        std::vector<ImVec2> v(pts);
                        if (closed) v.push_back(v.front());
                        dl->AddPolyline(v.data(), static_cast<int>(v.size()), col, 0, thickness);
                    };
                    const auto roundSeg = [&](ImVec2 a, ImVec2 b, float width) {
                        dl->AddLine(a, b, col, width);
                        const float radius = width * 0.5f;
                        dl->AddCircleFilled(a, radius, col, 12);
                        dl->AddCircleFilled(b, radius, col, 12);
                    };
                    switch (icon) {
                    case AccountButtonIcon::Logout: {
                        const float w = 1.7f;
                        roundSeg(p(5.2f, 5.0f), p(9.2f, 5.0f), w);
                        roundSeg(p(5.2f, 5.0f), p(5.2f, 19.0f), w);
                        roundSeg(p(5.2f, 19.0f), p(9.2f, 19.0f), w);
                        roundSeg(p(10.6f, 12.0f), p(19.6f, 12.0f), w);
                        roundSeg(p(16.2f, 8.4f), p(19.6f, 12.0f), w);
                        roundSeg(p(19.6f, 12.0f), p(16.2f, 15.6f), w);
                        break;
                    }
                    case AccountButtonIcon::Login:
                        polyline({p(15, 3.5f), p(19, 3.5f), p(20.5f, 5), p(20.5f, 19), p(19, 20.5f), p(15, 20.5f)});
                        polyline({p(14.5f, 12), p(3.5f, 12)});
                        polyline({p(7.5f, 8), p(3.5f, 12), p(7.5f, 16)});
                        break;
                    case AccountButtonIcon::Cancel:
                        polyline({p(5.5f, 5.5f), p(18.5f, 18.5f)});
                        polyline({p(18.5f, 5.5f), p(5.5f, 18.5f)});
                        break;
                    case AccountButtonIcon::File:
                        polyline({p(6, 3.5f), p(14, 3.5f), p(19, 8.5f), p(19, 20.5f), p(6, 20.5f)}, true);
                        polyline({p(14, 3.5f), p(14, 8.5f), p(19, 8.5f)});
                        break;
                    case AccountButtonIcon::External:
                        polyline({p(11, 4), p(5, 4), p(3.8f, 5.2f), p(3.8f, 18.8f), p(5, 20), p(18.8f, 20), p(20, 18.8f), p(20, 13)});
                        polyline({p(12, 12), p(20, 4)});
                        polyline({p(14, 4), p(20, 4), p(20, 10)});
                        break;
                    case AccountButtonIcon::Paste:
                        polyline({p(8.5f, 5), p(6, 5), p(4.5f, 6.5f), p(4.5f, 19.5f), p(6, 21), p(18, 21), p(19.5f, 19.5f), p(19.5f, 6.5f), p(18, 5), p(15.5f, 5)});
                        polyline({p(9, 3.5f), p(15, 3.5f), p(15, 6.5f), p(9, 6.5f)}, true);
                        break;
                    case AccountButtonIcon::Check:
                        polyline({p(4, 12.5f), p(9.5f, 18), p(20, 6.5f)});
                        break;
                    }
                };
                auto settingsAccountButton = [&](const char* id, const char* label, ImVec2 buttonSize, AccountButtonIcon icon) {
                    const bool pressed = ImGui::InvisibleButton(id, buttonSize);
                    const bool hovered = ImGui::IsItemHovered();
                    const bool held = ImGui::IsItemActive();
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    const ImVec2 bmin = ImGui::GetItemRectMin();
                    const ImVec2 bmax = ImGui::GetItemRectMax();
                    const float rounding = 12.0f * uiScale;
                    const ImVec4 fill = (hovered || held) ? hover : field;
                    dl->AddRectFilled(bmin, bmax, ImGui::GetColorU32(fill), rounding);
                    dl->AddRect(bmin, bmax, ImGui::GetColorU32(border), rounding, 0, 1.0f);
                    ImFont* font = accountButtonFont;
                    const ImVec2 textSize = font->CalcTextSizeA(font->FontSize, 1e9f, 0.0f, label);
                    const float iconSize = 16.0f * uiScale;
                    const float iconGap = 8.0f * uiScale;
                    const float contentW = iconSize + iconGap + textSize.x;
                    const float startX = bmin.x + (buttonSize.x - contentW) * 0.5f;
                    const ImVec2 textPos(startX + iconSize + iconGap,
                        std::floor(bmin.y + (buttonSize.y - textSize.y) * 0.5f));
                    const ImVec2 iconCenter(startX + iconSize * 0.5f, std::floor(bmin.y + buttonSize.y * 0.5f));
                    const ImVec4 iconColor = ImLerp(ink, muted, 0.22f);
                    drawAccountButtonIcon(dl, icon, iconCenter, ImGui::GetColorU32(iconColor), uiScale);
                    dl->AddText(font, font->FontSize, textPos, ImGui::GetColorU32(ink), label);
                    return pressed;
                };
                const auto accountHeading = [&](GLuint iconTex, const char* label, const std::string& status, int state) {
                    const float iconSize = 32.0f * uiScale;
                    const float iconGap = 10.0f * uiScale;
                    ImGui::BeginGroup();
                    if (iconTex != 0) {
                        ImGui::Dummy(ImVec2(iconSize, 1.0f));
                        ImGui::SameLine(0.0f, iconGap);
                    }
                    ImGui::BeginGroup();
                    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * uiScale, 3.0f * uiScale));
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(label);
                    DrawAccountStatusLine(status.c_str(), state, settingsLight, descriptionFont, uiScale);
                    ImGui::PopStyleVar();
                    ImGui::EndGroup();
                    ImGui::EndGroup();
                    const ImRect rect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                    if (iconTex != 0) {
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        const ImVec2 iconMin(rect.Min.x, rect.Min.y + (rect.GetHeight() - iconSize) * 0.5f);
                        const ImVec2 iconMax(iconMin.x + iconSize, iconMin.y + iconSize);
                        dl->AddImage((ImTextureID)(intptr_t)iconTex, iconMin, iconMax,
                            ImVec2(0.0f, 1.0f), ImVec2(1.0f, 0.0f));
                    }
                    return rect;
                };
                const float accountButtonH = aaControlHeight;
                const float accountButtonW = comboWidth;
                const auto placeAccountButtons = [&](const ImRect& heading, float totalWidth) {
                    const float headingTopLocal = heading.Min.y - ImGui::GetWindowPos().y + ImGui::GetScrollY();
                    const float buttonY = headingTopLocal +
                        std::max(0.0f, (heading.GetHeight() - accountButtonH) * 0.5f);
                    ImGui::SameLine();
                    ImGui::SetCursorPosX(contentRight - totalWidth);
                    ImGui::SetCursorPosY(buttonY);
                    return buttonY;
                };
                const auto nextAccountButton = [&](float buttonY, float gap) {
                    ImGui::SameLine(0.0f, gap);
                    ImGui::SetCursorPosY(buttonY);
                };

                ImGui::PushID("VkMusicAccount");
                ImGui::BeginGroup();
                {
                    const bool vkConnected = accounts.isVkAuthenticated();
                    const bool vkBusy = accounts.isVkAuthBusy();
                    const int vkState = vkConnected ? 2 : (vkBusy ? 1 : 0);
                    const std::string vkUser = accounts.getVkUserName();
                    const std::string vkStatus = vkConnected
                        ? (vkUser.empty() ? "Подключён" : vkUser)
                        : (vkBusy ? "Подключение…" : "Не подключён");
                    const ImRect heading = accountHeading(vkAccountIconTex, "VK Music", vkStatus, vkState);
                    if (vkConnected) {
                        placeAccountButtons(heading, accountButtonW);
                        if (settingsAccountButton("##VkLogout", "Выйти", ImVec2(accountButtonW, accountButtonH), AccountButtonIcon::Logout)) {
                            accounts.logoutVkAsync();
                ShelfSystem::resetVkLibrary();
                        }
                    } else if (vkBusy) {
                        placeAccountButtons(heading, accountButtonW);
                        if (settingsAccountButton("##VkCancel", "Отменить вход", ImVec2(accountButtonW, accountButtonH), AccountButtonIcon::Cancel)) {
                            accounts.cancelVkBrowserLoginAsync();
                        }
                    } else {
                        const float gap = 8.0f * uiScale;
                        const float buttonY = placeAccountButtons(heading, accountButtonW * 2.0f + gap);
                        if (settingsAccountButton("##VkLogin", "Войти через браузер", ImVec2(accountButtonW, accountButtonH), AccountButtonIcon::Login)) {
                            accounts.startVkBrowserLoginAsync();
                        }
                        nextAccountButton(buttonY, gap);
                        if (settingsAccountButton("##VkSession", "Выбрать файл сессии…", ImVec2(accountButtonW, accountButtonH), AccountButtonIcon::File)) {
                            fileDialog = FileDialog::VkSession;
                        }
                    }
                    const std::string vkMessage = accounts.getVkAuthMessage();
                    if (!vkMessage.empty() && !vkConnected) {
                        ImGui::PushStyleColor(ImGuiCol_Text, muted);
                        ImGui::TextWrapped("%s", vkMessage.c_str());
                        ImGui::PopStyleColor();
                    }
                }
                ImGui::EndGroup();
                s_vkAccountRect = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                ImGui::PopID();

                ImGui::PushID("YandexMusicAccount");
                ImGui::BeginGroup();
                {
                    const bool ymConnected = accounts.isAuthenticated();
                    const bool ymBusy = accounts.isAuthBusy();
                    const int ymState = ymConnected ? 2 : (ymBusy ? 1 : 0);
                    const std::string ymUser = accounts.getUserName();
                    const std::string ymStatus = ymConnected
                        ? (ymUser.empty() ? "Подключён" : ymUser)
                        : (ymBusy ? "Подключение…" : "Не подключён");
                    const ImRect heading = accountHeading(ymAccountIconTex, "Яндекс Музыка", ymStatus, ymState);
                    const std::string ymMessage = accounts.getAuthMessage();
                    if (ymConnected) {
                        g_ymTokenInput[0] = '\0';
                        placeAccountButtons(heading, accountButtonW);
                        if (settingsAccountButton("##YmLogout", "Выйти", ImVec2(accountButtonW, accountButtonH), AccountButtonIcon::Logout)) {
                            accounts.logoutAsync();
                        }
                    } else {
                        placeAccountButtons(heading, accountButtonW);
                        if (settingsAccountButton("##YmOpen", "Открыть вход в Яндекс", ImVec2(accountButtonW, accountButtonH), AccountButtonIcon::External)) {
                            ShellExecuteW(nullptr, L"open",
                                L"https://oauth.yandex.ru/authorize?response_type=token&client_id=23cabbbdc6cd418abb4b39c32c41195d",
                                nullptr, nullptr, SW_SHOWNORMAL);
                        }
                        ImGui::PushStyleColor(ImGuiCol_Text, muted);
                        ImGui::TextWrapped("Откройте вход в Яндекс и вставьте ссылку из адресной строки или токен.");
                        ImGui::PopStyleColor();
                        const float pasteWidth = accountButtonW;
                        const float submitWidth = accountButtonW;
                        const float gap = 8.0f * uiScale;
                        const bool tokenFocused = ImGui::GetActiveID() == ImGui::GetID("##YmTokenIn");
                        const ImVec4 inputBg = field;
                        const ImVec4 inputHover = hover;
                        const ImVec4 inputBorder = tokenFocused
                            ? ImVec4(accent.x, accent.y, accent.z, 0.68f) : border;
                        ImFont* inputFont = descriptionFont ? descriptionFont : ImGui::GetFont();
                        const float inputFontH = inputFont ? inputFont->FontSize : ImGui::GetFontSize();
                        const float inputPadY = std::max(0.0f, (accountButtonH - inputFontH) * 0.5f);
                        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f * uiScale, inputPadY));
                        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12.0f * uiScale);
                        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
                        ImGui::PushStyleColor(ImGuiCol_FrameBg, inputBg);
                        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, inputHover);
                        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, inputBg);
                        ImGui::PushStyleColor(ImGuiCol_Border, inputBorder);
                        ImGui::PushStyleColor(ImGuiCol_Text, ink);
                        ImGui::PushStyleColor(ImGuiCol_TextDisabled, muted);
                        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, ImVec4(accent.x, accent.y, accent.z, 0.35f));
                        ImGui::PushFont(inputFont);
                        ImGui::SetNextItemWidth(std::max(80.0f, contentWidth - pasteWidth - submitWidth - gap * 2.0f));
                        const bool entered = ImGui::InputTextWithHint("##YmTokenIn", "Ссылка или токен", g_ymTokenInput,
                            sizeof(g_ymTokenInput), ImGuiInputTextFlags_EnterReturnsTrue);
                        const bool tokenActive = ImGui::IsItemActive();
                        ImGui::PopFont();
                        ImGui::PopStyleColor(7);
                        ImGui::PopStyleVar(3);

                        const auto pasteToken = [] {
                            const std::string clip = AppGetClipboardUtf8Clean();
                            if (!clip.empty()) strncpy_s(g_ymTokenInput, sizeof(g_ymTokenInput), clip.c_str(), _TRUNCATE);
                        };
                        ImGui::PushStyleColor(ImGuiCol_PopupBg, CalmGlassSurface(settingsLight, 1.0f, true));
                        ImGui::PushStyleColor(ImGuiCol_Border, border);
                        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 10.0f);
                        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
                        if (ImGui::BeginPopupContextItem("##YmTokenCtx")) {
                            if (ImGui::MenuItem("Вставить (Ctrl+V)")) pasteToken();
                            if (g_ymTokenInput[0] && ImGui::MenuItem("Очистить")) g_ymTokenInput[0] = '\0';
                            ImGui::EndPopup();
                        }
                        ImGui::PopStyleVar(2);
                        ImGui::PopStyleColor(2);

                        ImGui::SameLine(0.0f, gap);
                        if (settingsAccountButton("##YmPaste", "Вставить", ImVec2(pasteWidth, accountButtonH), AccountButtonIcon::Paste)) pasteToken();
                        if (tokenActive && (io.KeyCtrl || (GetAsyncKeyState(VK_CONTROL) & 0x8000)) &&
                            (ImGui::IsKeyPressed(ImGuiKey_V) || (GetAsyncKeyState(0x56) & 0x0001))) {
                            pasteToken();
                        }
                        const bool canSubmit = g_ymTokenInput[0] != '\0' && !ymBusy;
                        ImGui::SameLine(0.0f, gap);
                        ImGui::BeginDisabled(!canSubmit);
                        const bool submitClicked = settingsAccountButton("##YmSubmit",
                            ymBusy ? "Подключение…" : "Подключить", ImVec2(submitWidth, accountButtonH), AccountButtonIcon::Check);
                        ImGui::EndDisabled();
                        if ((submitClicked || entered) && canSubmit) {
                            accounts.submitTokenAsync(g_ymTokenInput);
                        }
                        if (!ymMessage.empty()) {
                            ImGui::PushStyleColor(ImGuiCol_Text, muted);
                            ImGui::TextWrapped("%s", ymMessage.c_str());
                            ImGui::PopStyleColor();
                        }
                    }
                }
                ImGui::EndGroup();
                s_ymAccountRect = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                ImGui::PopID();

                category("Система");
                auto systemButton = [&](const char* id, const char* label, ImVec2 buttonSize) {
                    const bool pressed = ImGui::InvisibleButton(id, buttonSize);
                    const bool hovered = ImGui::IsItemHovered();
                    const bool held = ImGui::IsItemActive();
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    const ImVec2 bmin = ImGui::GetItemRectMin();
                    const ImVec2 bmax = ImGui::GetItemRectMax();
                    const float rounding = 12.0f * uiScale;
                    const ImVec4 fill = (hovered || held) ? hover : field;
                    dl->AddRectFilled(bmin, bmax, ImGui::GetColorU32(fill), rounding);
                    dl->AddRect(bmin, bmax, ImGui::GetColorU32(border), rounding, 0, 1.0f);
                    ImFont* font = accountButtonFont ? accountButtonFont : ImGui::GetFont();
                    const ImVec2 textSize = font->CalcTextSizeA(font->FontSize, 1e9f, 0.0f, label);
                    const ImVec2 textPos(std::floor(bmin.x + (buttonSize.x - textSize.x) * 0.5f),
                                         std::floor(bmin.y + (buttonSize.y - textSize.y) * 0.5f));
                    dl->AddText(font, font->FontSize, textPos, ImGui::GetColorU32(ink), label);
                    return pressed;
                };
                const float systemControlW = accountButtonW;
                const bool desktopShortcutExists = isJewelFlowDesktopShortcutPresent();
                settingsRow("Ярлык на рабочем столе", "Быстрый запуск JewelFlow с рабочего стола.", systemControlW);
                if (systemButton("##CreateDesktopShortcut",
                                 desktopShortcutExists ? "Ярлык создан" : "Создать ярлык",
                                 ImVec2(systemControlW, accountButtonH))) {
                    if (createJewelFlowDesktopShortcut()) {
                        showNotice(desktopShortcutExists ? "Ярлык на рабочем столе обновлён"
                                                         : "Ярлык на рабочем столе создан");
                    } else {
                        showNotice("Не удалось создать ярлык на рабочем столе");
                    }
                    lastActiveTime = now;
                }
                const bool startMenuShortcutExists = isJewelFlowStartMenuShortcutPresent();
                settingsRow("Ярлык в меню «Пуск»", "Быстрый поиск и запуск JewelFlow из меню «Пуск».", systemControlW);
                if (systemButton("##CreateStartMenuShortcut",
                                 startMenuShortcutExists ? "Ярлык создан" : "Создать ярлык",
                                 ImVec2(systemControlW, accountButtonH))) {
                    if (ensureJewelFlowStartMenuShortcut()) {
                        showNotice(startMenuShortcutExists ? "Ярлык в меню «Пуск» обновлён"
                                                           : "Ярлык в меню «Пуск» создан");
                    } else {
                        showNotice("Не удалось создать ярлык в меню «Пуск»");
                    }
                    lastActiveTime = now;
                }
                bool autostartOn = g_autostartEnabled;
                if (settingsToggle("Запускать вместе с Windows",
                                   "Автоматически запускать JewelFlow при входе в систему.",
                                   "##AutostartToggle", autostartOn)) {
                    if (setJewelFlowAutostartEnabled(autostartOn)) {
                        g_autostartEnabled = autostartOn;
                        showNotice(autostartOn ? "Автозапуск включён" : "Автозапуск выключен");
                    } else {
                        showNotice("Не удалось изменить автозапуск");
                    }
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }
                if (settingsToggle("Сворачивать в системный трей при закрытии",
                                   "При закрытии окна плеер продолжит работу в трее без отрисовки.",
                                   "##TrayOnCloseToggle", g_minimizeToTray)) {
                    saveSettingsToDisk(audio);
                    lastActiveTime = now;
                }

                ImGui::Dummy(ImVec2(0, 20.0f));
                ImGui::EndChild();
                if (contentAlpha > 0.01f && g_searchAuthFlow.settingsFlow &&
                    g_searchAuthFlow.highlightTime > 0.0f &&
                    g_searchAuthFlow.settingsService != AuthHintService::None) {
                    const ImRect& accountRect = g_searchAuthFlow.settingsService == AuthHintService::VK
                        ? s_vkAccountRect : s_ymAccountRect;
                    if (accountRect.GetWidth() > 1.0f && accountRect.GetHeight() > 1.0f) {
                        const float elapsed = 1.6f - g_searchAuthFlow.highlightTime;
                        const float fadeIn = std::clamp(elapsed / 0.22f, 0.0f, 1.0f);
                        const float fadeOut = std::clamp(g_searchAuthFlow.highlightTime / 0.45f, 0.0f, 1.0f);
                        const float pulse = 0.82f + 0.18f * std::sin(elapsed * 9.0f);
                        const float strength = fadeIn * fadeOut * pulse;
                        ImRect glowRect = accountRect;
                        glowRect.Expand(6.0f * uiScale);
                        const ImVec4 glowAccent(setAcc.r, setAcc.g, setAcc.b, 1.0f);
                        backdrop->PushClipRect(ImVec2(0.0f, listViewportMin.y),
                                               ImVec2(static_cast<float>(w), listViewportMax.y), true);
                        backdrop->AddRectFilled(glowRect.Min, glowRect.Max,
                            ImGui::ColorConvertFloat4ToU32(ImVec4(glowAccent.x, glowAccent.y, glowAccent.z, 0.075f * strength)),
                            14.0f * uiScale);
                        backdrop->AddRect(glowRect.Min, glowRect.Max,
                            ImGui::ColorConvertFloat4ToU32(ImVec4(glowAccent.x, glowAccent.y, glowAccent.z, 0.07f * strength)),
                            14.0f * uiScale, 0, 5.0f * uiScale);
                        backdrop->AddRect(glowRect.Min, glowRect.Max,
                            ImGui::ColorConvertFloat4ToU32(ImVec4(glowAccent.x, glowAccent.y, glowAccent.z, 0.22f * strength)),
                            14.0f * uiScale, 0, 2.5f * uiScale);
                        backdrop->AddRect(glowRect.Min, glowRect.Max,
                            ImGui::ColorConvertFloat4ToU32(ImVec4(glowAccent.x, glowAccent.y, glowAccent.z, 0.65f * strength)),
                            14.0f * uiScale, 0, 1.2f * uiScale);
                        backdrop->PopClipRect();
                        lastActiveTime = now;
                    }
                }

                ImGui::PopClipRect();
                ImGui::PopStyleColor();
                ImGui::PopStyleVar(2);
                ImGui::PopFont();
            } else {
                s_accountsScrollReady = false;
            }
            ImGui::End();
            ImGui::PopStyleVar(2);

            if (contentAlpha > 0.01f && g_searchAuthFlow.settingsFlow && g_searchAuthFlow.scrollRequested &&
                s_accountsScrollReady && settingsListWindow) {
                const float listContentH = settingsListWindow->DC.CursorMaxPos.y - settingsListWindow->DC.CursorStartPos.y;
                const float listInnerH = settingsListWindow->InnerRect.GetHeight();
                const float listPadY = settingsListWindow->WindowPadding.y;
                if (listContentH + listPadY * 2.0f <= listInnerH + 0.5f) {
                    g_searchAuthFlow.scrollRequested = false;
                    g_searchAuthFlow.highlightTime = 1.6f;
                    lastActiveTime = now;
                }
            }
}