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
#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "AudioEngine.hpp"
#include "Animation.hpp"
#include "Metadata.hpp"
#include "CoverTextureCache.hpp"
#include "Renderer.hpp"
#include "WinterEffects.hpp"
#include "YandexMusicManager.hpp"
#include "ApplicationState.hpp"
#include "ui/AccountIcons.hpp"
#include "ui/UIComponents.hpp"
#include "SearchUI.hpp"
#include "ShelfSystem.hpp"

extern std::vector<TrackData> g_playlist;
extern std::unordered_map<std::wstring, int> g_trackPaths;
extern std::deque<std::wstring> g_pendingLoadQueue;
extern std::unordered_map<std::string, ImVec2> g_downloadOrigins;
extern std::vector<DownloadArrival> g_downloadArrivals;
extern std::vector<int> g_visibleIndices;
extern bool g_searchDirty;
extern char g_searchQuery[256];
extern SearchSource g_searchSource;
extern float g_shelfScroll;
extern bool g_showTrackEditor;
extern bool g_lyricsInspectMode;
extern float g_settingsAnimProgress;
extern CoverTextureCache g_coverTextures;
extern ImFont* g_fontSettingsBold;
extern ImFont* g_fontMainBold;
extern ImFont* g_fontMainMed;
extern ImFont* g_fontTitleBold;

std::string AppGetClipboardUtf8Clean();
std::string formatTime(float seconds);
bool requestTrackPlayback(int trackIdx, AudioEngine& audio, bool startPaused = false, bool useCrossfade = true, float seekSeconds = 0.0f, bool stopOnFailure = false);
void focusTrackOnShelf(int trackIdx, const std::vector<int>& visibleIndices);

CoverTextureCache g_yandexThumbnails([](const std::wstring& key) {
    const auto path = key.starts_with(L"ym:") ? YandexMusicManager::instance().fetchThumbnailPath(key.substr(3)) : key;
    return path.empty() ? PreparedCover{} : MetadataParser::prepareCoverFromFile(path, false, 128);
}, 8 * 1024 * 1024, 4);

static bool searchAuthErrorLooksUnauthorized(const std::string& error) {
    if (error.empty()) return false;
    return error.find("401") != std::string::npos ||
           error.find("Unauthorized") != std::string::npos ||
           error.find("unauthorized") != std::string::npos ||
           error.find("отклонила запрос") != std::string::npos ||
           error.find("Проверьте подключение аккаунта") != std::string::npos ||
           error.find("Войдите в аккаунт") != std::string::npos ||
           error.find("войдите в аккаунт") != std::string::npos ||
           error.find("токен") != std::string::npos ||
           error.find("авториз") != std::string::npos;
}

static bool searchAuthErrorLooksVkAuth(const YmSearchResult& result) {
    if (result.httpStatus == 401 || result.httpStatus == 403) return true;
    const std::string& code = result.errorCode;
    return code == "AUTH_REQUIRED" ||
           code == "AUTH_SESSION_EXPIRED" ||
           code == "SESSION_EXPIRED" ||
           code == "AUTH_INVALID_SESSION" ||
           code == "INVALID_SESSION";
}

void resetYandexSearch() {
    g_ymLastSearchQuery.clear();
    g_ymSubmittedQuery.clear();
    g_searchAuthFlow.hintVisible = false;
    g_searchAuthFlow.hintService = AuthHintService::None;
    g_searchAuthFlow.hintQuery[0] = '\0';
    g_searchAuthFlow.hintSource = SearchSource::Local;
    YandexMusicManager::instance().clearSearchResults();
}

void submitYandexSearch() {
    g_ymLastSearchQuery = g_searchQuery;
    g_onlineSearchDismissed = false;
    g_ymSubmittedQuery = g_searchQuery;
    auto& ym = YandexMusicManager::instance();
    const bool previewMatches = g_searchAuthFlow.previewService != AuthHintService::None &&
        ((g_searchSource == SearchSource::VK && g_searchAuthFlow.previewService == AuthHintService::VK) ||
         (g_searchSource == SearchSource::Yandex && g_searchAuthFlow.previewService == AuthHintService::Yandex));
    if (previewMatches) {
        ym.clearSearchResults();
        g_searchAuthFlow.hintVisible = true;
        g_searchAuthFlow.hintService = g_searchAuthFlow.previewService;
        strncpy_s(g_searchAuthFlow.hintQuery, sizeof(g_searchAuthFlow.hintQuery), g_searchQuery, _TRUNCATE);
        g_searchAuthFlow.hintSource = g_searchSource;
        return;
    }
    if (g_searchSource == SearchSource::VK && (!ym.isVkAuthenticated() || ym.isVkSessionExpired())) {
        ym.clearSearchResults();
        g_searchAuthFlow.hintVisible = true;
        g_searchAuthFlow.hintService = AuthHintService::VK;
        strncpy_s(g_searchAuthFlow.hintQuery, sizeof(g_searchAuthFlow.hintQuery), g_searchQuery, _TRUNCATE);
        g_searchAuthFlow.hintSource = SearchSource::VK;
        return;
    }
    if (g_searchSource == SearchSource::Yandex && !ym.isAuthenticated()) {
        ym.clearSearchResults();
        g_searchAuthFlow.hintVisible = true;
        g_searchAuthFlow.hintService = AuthHintService::Yandex;
        strncpy_s(g_searchAuthFlow.hintQuery, sizeof(g_searchAuthFlow.hintQuery), g_searchQuery, _TRUNCATE);
        g_searchAuthFlow.hintSource = SearchSource::Yandex;
        return;
    }
    g_searchAuthFlow.hintVisible = false;
    g_searchAuthFlow.hintService = AuthHintService::None;
    g_searchAuthFlow.hintQuery[0] = '\0';
    g_searchAuthFlow.hintSource = SearchSource::Local;
    ym.searchAsync(g_ymSubmittedQuery,
        g_searchSource == SearchSource::SoundCloud, g_searchSource == SearchSource::VK);
}

void drawSearchUI(const SearchUIContext& ctx) {
    const int w = ctx.w;
    const int h = ctx.h;
    ImGuiIO& io = ctx.io;
    const double now = ctx.now;
    double& lastActiveTime = ctx.lastActiveTime;
    const float themeEase = ctx.themeEase;
    const float topBarY = ctx.topBarY;
    const float topBarH = ctx.topBarH;
    const float itemH = ctx.itemH;
    const float itemY = ctx.itemY;
    const float uiScale = std::clamp(topBarH / 46.0f, 1.0f, 1.2f);
    Renderer& renderer = ctx.renderer;
    AudioEngine& audio = ctx.audio;
    FileDialog& fileDialog = ctx.fileDialog;
    bool& yandexSearchPending = ctx.yandexSearchPending;
    const float uiVisibility = std::clamp(ctx.visibility, 0.0f, 1.0f);
    if (uiVisibility <= 0.01f) return;
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, uiVisibility);
    const auto surfaceLight = [&](float x, float y) {
        if (themeEase == 0.0f || themeEase == 1.0f) return themeEase;
        const float distance = std::hypot(x - w * 0.5f, y - h * 0.5f) / std::hypot(w * 0.5f, h * 0.5f);
        const float radius = -0.14f + 1.28f * themeEase;
        return 1.0f - Animation::smoothStep(std::clamp((distance - radius + 0.14f) / 0.28f, 0.0f, 1.0f));
    };

        static float yandexDropdownHeight = 0.0f;
        static float dropdownFrom = 0.0f;
        static float dropdownTarget = 0.0f;
        static double dropdownStarted = 0.0;
        static std::shared_ptr<const YmSearchResult> dropdownResult;
        static std::string dropdownQuery;
        static bool resetDropdownScroll = false;
        const float topBarW = 890.0f * uiScale;
        ImGui::SetNextWindowPos(ImVec2((w - topBarW) * 0.5f, topBarY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(topBarW, topBarH), ImGuiCond_Always);

        glm::vec3 topBarAcc = renderer.getAccentAtScreenPos(glm::vec2(w * 0.5f, topBarY + topBarH * 0.5f));

        const float topLight = surfaceLight(w * 0.5f, topBarY + topBarH * 0.5f);
        const ImVec4 topInk(0.14f, 0.17f, 0.22f, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, CalmGlassSurface(topLight));
        ImGui::PushStyleColor(ImGuiCol_Border, CalmGlassBorder(topLight));
        ImGui::PushStyleColor(ImGuiCol_Text, ImLerp(ImVec4(0.95f, 0.96f, 0.99f, 1.0f), topInk, topLight));
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImLerp(ImVec4(0.64f, 0.68f, 0.76f, 1.0f), ImVec4(0.34f, 0.38f, 0.44f, 1.0f), topLight));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(topBarAcc.r, topBarAcc.g, topBarAcc.b, 0.85f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(topBarAcc.r, topBarAcc.g, topBarAcc.b, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(topBarAcc.r * 0.8f, topBarAcc.g * 0.8f, topBarAcc.b * 0.8f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, CalmGlassField(topLight));

        float fontH = ImGui::GetFontSize();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f * uiScale, (itemH - fontH) * 0.5f));

        ImGui::Begin("TopBarClean", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
        DrawWindowMaterial(topLight);

        float curX = 10.0f * uiScale;
        ImVec4 accCol(topBarAcc.r, topBarAcc.g, topBarAcc.b, 1.0f);
        const float topBtnW = 40.0f * uiScale;
        const auto drawTopBarIconButton = [&](const char* id, bool folder, float x, float y,
                                              float width, float height) {
            ImGui::SetCursorPos(ImVec2(x, y));
            const bool pressed = ImGui::InvisibleButton(id, ImVec2(width, height));
            const bool hovered = ImGui::IsItemHovered();
            const bool held = ImGui::IsItemActive();
            if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 bmin = ImGui::GetItemRectMin();
            const ImVec2 bmax = ImGui::GetItemRectMax();
            const float rounding = 10.0f * uiScale;
            const ImVec4 fill = CalmGlassField(topLight, (hovered || held) ? 1.8f : 1.0f);
            dl->AddRectFilled(bmin, bmax, ImGui::GetColorU32(fill), rounding);
            dl->AddRect(bmin, bmax, ImGui::GetColorU32(CalmGlassBorder(topLight)), rounding, 0, 1.0f);

            const float iconSize = 18.0f * uiScale;
            const float iconLeft = (bmin.x + bmax.x) * 0.5f - iconSize * 0.5f;
            const float iconTop = (bmin.y + bmax.y) * 0.5f - iconSize * 0.5f;
            const ImU32 iconCol = ImGui::GetColorU32(ImGuiCol_Text);
            const float thickness = 1.25f * uiScale;
            const auto p = [&](float px, float py) {
                return ImVec2(iconLeft + px * iconSize / 16.0f, iconTop + py * iconSize / 16.0f);
            };
            if (folder) {
                const ImVec2 folderPts[] = {
                    p(2.4f, 13.2f), p(2.4f, 3.8f), p(6.4f, 3.8f),
                    p(8.0f, 5.4f), p(13.6f, 5.4f), p(13.6f, 13.2f)
                };
                dl->AddPolyline(folderPts, IM_ARRAYSIZE(folderPts), iconCol, ImDrawFlags_Closed, thickness);
                dl->AddLine(p(6.2f, 9.4f), p(9.8f, 9.4f), iconCol, thickness);
                dl->AddLine(p(8.0f, 7.6f), p(8.0f, 11.2f), iconCol, thickness);
            } else {
                const ImVec2 filePts[] = {
                    p(3.6f, 2.2f), p(8.8f, 2.2f), p(12.4f, 5.8f),
                    p(12.4f, 13.8f), p(3.6f, 13.8f)
                };
                dl->AddPolyline(filePts, IM_ARRAYSIZE(filePts), iconCol, ImDrawFlags_Closed, thickness);
                const ImVec2 foldPts[] = { p(8.8f, 2.2f), p(8.8f, 5.8f), p(12.4f, 5.8f) };
                dl->AddPolyline(foldPts, IM_ARRAYSIZE(foldPts), iconCol, 0, thickness);
                dl->AddLine(p(5.8f, 9.8f), p(10.2f, 9.8f), iconCol, thickness);
                dl->AddLine(p(8.0f, 7.6f), p(8.0f, 12.0f), iconCol, thickness);
            }            if (hovered) {
                showItemTooltip(folder ? "Добавить папку" : "Добавить файлы");
            }
            return pressed;
        };

        if (drawTopBarIconButton("##TopFilesBtn", false, curX, itemY, topBtnW, itemH)) {
            fileDialog = FileDialog::Tracks;
        }
        curX += topBtnW + 6.0f * uiScale;

        if (drawTopBarIconButton("##TopFolderBtn", true, curX, itemY, topBtnW, itemH)) {
            fileDialog = FileDialog::Folder;
        }
        curX += topBtnW + 8.0f * uiScale;
        const float toggleW = kSearchToggleWidth * uiScale;

        char countBuf[64];
        if (ShelfSystem::vkActive()) {
            const int loaded = ShelfSystem::vkLoadedCount();
            const int total = ShelfSystem::vkTotal();
            const size_t visibleCount = ShelfSystem::activeVisibleIndices().size();
            if (total >= 0) {
                std::snprintf(countBuf, sizeof(countBuf), "%zu / %d", visibleCount, total);
            } else if (!ShelfSystem::vkLibraryComplete() || ShelfSystem::vkHasMore()) {
                std::snprintf(countBuf, sizeof(countBuf), "%zu / %d+", visibleCount, loaded);
            } else {
                std::snprintf(countBuf, sizeof(countBuf), "%zu / %d", visibleCount, loaded);
            }
        } else {
            std::snprintf(countBuf, sizeof(countBuf), "%zu / %zu",
                          g_visibleIndices.size(), g_playlist.size() + g_pendingLoadQueue.size());
        }
        std::string countStr = countBuf;
        ImVec2 countSz = ImGui::CalcTextSize(countStr.c_str());
        struct CountTransitionState {
            std::string prevText;
            std::string targetText;
            float prevW = 0.0f;
            float fromW = 0.0f;
            float toW = 0.0f;
            float currentW = 0.0f;
            float anim = 1.0f;
            bool initialized = false;
        };
        static CountTransitionState countTrans;
        if (!countTrans.initialized) {
            countTrans.targetText = countStr;
            countTrans.fromW = countSz.x;
            countTrans.toW = countSz.x;
            countTrans.currentW = countSz.x;
            countTrans.anim = 1.0f;
            countTrans.initialized = true;
        } else {
            if (countStr != countTrans.targetText) {
                countTrans.prevText = countTrans.targetText;
                countTrans.prevW = ImGui::CalcTextSize(countTrans.prevText.c_str()).x;
                countTrans.fromW = countTrans.currentW;
                countTrans.targetText = countStr;
                countTrans.toW = countSz.x;
                countTrans.anim = 0.0f;
            }
            if (countTrans.anim < 1.0f) {
                const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.05f);
                countTrans.anim = std::min(1.0f, countTrans.anim + dt / 0.20f);
                lastActiveTime = now;
            }
            const float countEase = Animation::smoothStep(countTrans.anim);
            countTrans.currentW = countTrans.fromW + (countTrans.toW - countTrans.fromW) * countEase;
        }

        bool hasClearBtn = (g_searchQuery[0] != '\0');
        float rightReserved = (hasClearBtn ? 32.0f * uiScale : 0.0f) + toggleW + 8.0f * uiScale + countTrans.currentW + 18.0f * uiScale;
        float searchW = topBarW - curX - rightReserved;
        if (searchW < 120.0f * uiScale) searchW = 120.0f * uiScale;

        ImGui::SetCursorPos(ImVec2(curX, itemY));
        const bool attachedSearch = yandexDropdownHeight >= 2.0f;
        const ImVec4 searchBorder = CalmGlassBorder(topLight);
        const float searchRadius = 12.0f * uiScale;
        if (attachedSearch) {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 min = ImGui::GetCursorScreenPos();
            const float panelTop = min.y + itemH - 1.0f;
            const float barBottom = ImGui::GetWindowPos().y + ImGui::GetWindowHeight();
            const float joinBottom = std::min(barBottom, panelTop + std::floor(yandexDropdownHeight));
            const ImVec2 joinMax(min.x + searchW, joinBottom);
            // Paint through the top bar's lower border, even when it is above the results in draw order.
            dl->PushClipRect(min, joinMax, false);
            DrawFrostedBackdrop(*dl, min, joinMax, searchRadius, ImDrawFlags_RoundCornersTop,
                                topLight, topBarAcc, w, h);
            const ImVec2 borderMax(joinMax.x, joinMax.y + 2.0f);
            dl->AddRect(min, borderMax, ImColor(searchBorder), searchRadius, ImDrawFlags_RoundCornersTop);
            dl->PopClipRect();
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
        }

        ImGui::SetNextItemWidth(searchW);
        if (g_focusSearchInput) {
            ImGui::SetKeyboardFocusHere();
            g_focusSearchInput = false;
        }
        const char* standardHint = ShelfSystem::vkActive() ? "Поиск на полке VK…" : "Поиск по медиатеке…";
        const char* searchHint = g_searchSource == SearchSource::SoundCloud ? "Поиск в SoundCloud…" :
            g_searchSource == SearchSource::Yandex ? "Поиск в Яндекс Музыке…" :
            g_searchSource == SearchSource::VK ? "Поиск в VK Music…" : standardHint;
        if (ImGui::InputTextWithHint("##SearchInput", searchHint, g_searchQuery, sizeof(g_searchQuery), ImGuiInputTextFlags_EnterReturnsTrue)) {
            g_searchDirty = true;
            ShelfSystem::markActiveSearchChanged();
            if (g_searchSource != SearchSource::Local && g_searchQuery[0] != '\0') {
                submitYandexSearch();
            }
        } else if (ImGui::IsItemEdited()) {
            g_searchDirty = true;
            ShelfSystem::markActiveSearchChanged();
        }

        const ImVec2 searchMin = ImGui::GetItemRectMin();
        const ImVec2 searchMax = ImGui::GetItemRectMax();
        if (!attachedSearch)
            ImGui::GetWindowDrawList()->AddRect(searchMin, searchMax, ImColor(searchBorder), searchRadius, 0, 1.0f);
        const bool searchActive = ImGui::IsItemActive();
        if (attachedSearch) ImGui::PopStyleColor();
        if (ImGui::IsItemClicked()) g_onlineSearchDismissed = false;
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0, 0, 0, 0));
        if (ImGui::BeginPopupContextItem("##SearchInputCtx")) {
            const ImVec2 ctxMin = ImGui::GetWindowPos();
            const ImVec2 ctxSize = ImGui::GetWindowSize();
            const ImVec2 ctxMax(ctxMin.x + ctxSize.x, ctxMin.y + ctxSize.y);
            const float ctxRounding = ImGui::GetStyle().PopupRounding;
            ImDrawList* ctxDraw = ImGui::GetWindowDrawList();
            DrawFrostedBackdrop(*ctxDraw, ctxMin, ctxMax, ctxRounding, 0, topLight, topBarAcc, w, h);
            ctxDraw->AddRect(ctxMin, ctxMax, ImGui::GetColorU32(CalmGlassBorder(topLight)), ctxRounding, 0, 1.0f);
            if (ImGui::MenuItem("Вставить (Ctrl+V)")) {
                std::string clip = AppGetClipboardUtf8Clean();
                if (!clip.empty()) {
                    strncpy_s(g_searchQuery, sizeof(g_searchQuery), clip.c_str(), _TRUNCATE);
                    g_searchDirty = true;
                    ShelfSystem::markActiveSearchChanged();
                    if (g_searchSource != SearchSource::Local && g_searchQuery[0] != '\0') {
                        submitYandexSearch();
                    }
                }
            }
            if (g_searchQuery[0] != '\0') {
                if (ImGui::MenuItem("Очистить")) {
                    g_searchQuery[0] = '\0';
                    g_searchDirty = true;
                    ShelfSystem::markActiveSearchChanged();
                    resetYandexSearch();
                }
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();

        if (searchActive && (ImGui::GetIO().KeyCtrl || (GetAsyncKeyState(VK_CONTROL) & 0x8000)) &&
            (ImGui::IsKeyPressed(ImGuiKey_V) || (GetAsyncKeyState(0x56) & 0x0001))) {
            std::string clip = AppGetClipboardUtf8Clean();
            if (!clip.empty()) {
                strncpy_s(g_searchQuery, sizeof(g_searchQuery), clip.c_str(), _TRUNCATE);
                g_searchDirty = true;
                ShelfSystem::markActiveSearchChanged();
                if (g_searchSource != SearchSource::Local && g_searchQuery[0] != '\0') {
                    submitYandexSearch();
                }
            }
        }

        curX += searchW + 6.0f * uiScale;

        if (hasClearBtn) {
            ImGui::SetCursorPos(ImVec2(curX, itemY));
            if (IconButton("##ClearSearch", IconType::CloseWin, ImVec2(24.0f * uiScale, itemH), false, ImVec4(1.0f, 1.0f, 1.0f, 0.75f), 1.0f, false, 0.0f, topLight)) {
                g_searchQuery[0] = '\0';
                g_searchDirty = true;
                ShelfSystem::markActiveSearchChanged();
                resetYandexSearch();
            }
            curX += (24.0f + 6.0f) * uiScale;
        }

        // Переключатель источника поиска (Локально / Яндекс) — СПРАВА от строки поиска
        ImGui::SetCursorPos(ImVec2(curX, itemY));
        if (DrawSearchSourceToggle(g_searchSource, accCol, itemH, topLight)) {
            g_searchDirty = true;
            ShelfSystem::markActiveSearchChanged();
            lastActiveTime = now;
            resetYandexSearch();
            if (g_searchSource != SearchSource::Local && g_searchQuery[0] != '\0') {
                submitYandexSearch();
            }
        }
        curX += toggleW + 8.0f * uiScale;

        {
            const ImVec4 countColBase = ImLerp(ImVec4(0.65f, 0.70f, 0.80f, 1.0f), topInk, topLight);
            ImDrawList* countDrawList = ImGui::GetWindowDrawList();
            const ImVec2 countWinPos = ImGui::GetWindowPos();
            const float countRight = topBarW - 14.0f * uiScale;
            const float countY = (topBarH - countSz.y) * 0.5f;
            const float countEase = Animation::smoothStep(countTrans.anim);
            if (countTrans.anim < 0.999f && !countTrans.prevText.empty()) {
                ImVec4 oldCol = countColBase;
                oldCol.w *= (1.0f - countEase) * uiVisibility;
                countDrawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                    ImVec2(countWinPos.x + countRight - countTrans.prevW,
                           countWinPos.y + countY - countEase * 2.5f * uiScale),
                    ImGui::ColorConvertFloat4ToU32(oldCol), countTrans.prevText.c_str());
            }
            ImVec4 newCol = countColBase;
            newCol.w *= (countTrans.anim < 0.999f ? countEase : 1.0f) * uiVisibility;
            countDrawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                ImVec2(countWinPos.x + countRight - countTrans.toW,
                       countWinPos.y + countY + (1.0f - countEase) * 2.5f * uiScale),
                ImGui::ColorConvertFloat4ToU32(newCol), countTrans.targetText.c_str());
        }

        ImGui::End();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(8);

        // Results use the search field's exact bounds and share its surface.
        const float rowH = 46.0f * uiScale;
        const float rowGap = 4.0f * uiScale;
        const bool hasOnlineQuery = g_searchSource != SearchSource::Local && !g_ymSubmittedQuery.empty() &&
                                    g_ymSubmittedQuery == g_searchQuery;
        if (hasOnlineQuery && attachedSearch && !g_onlineSearchDismissed &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            const ImVec2 toolbarMin((w - topBarW) * 0.5f, topBarY);
            const ImVec2 toolbarMax(toolbarMin.x + topBarW, toolbarMin.y + topBarH);
            const ImVec2 resultsMin(searchMin.x, searchMax.y - 1.0f);
            const ImVec2 resultsMax(searchMax.x, resultsMin.y + std::floor(yandexDropdownHeight));
            const bool overToolbar = ImGui::IsMouseHoveringRect(toolbarMin, toolbarMax, false);
            const bool overResults = ImGui::IsMouseHoveringRect(resultsMin, resultsMax, false);
            g_onlineSearchDismissed = !overToolbar && !overResults;
        }
        const bool showYandexResults = hasOnlineQuery && !g_onlineSearchDismissed;
        yandexSearchPending = false;
        auto& searchManager = YandexMusicManager::instance();
        const bool previewMatches = g_searchAuthFlow.previewService != AuthHintService::None &&
            ((g_searchSource == SearchSource::VK && g_searchAuthFlow.previewService == AuthHintService::VK) ||
             (g_searchSource == SearchSource::Yandex && g_searchAuthFlow.previewService == AuthHintService::Yandex));
        const bool vkNeedsAuth = g_searchSource == SearchSource::VK &&
            (!searchManager.isVkAuthenticated() || searchManager.isVkSessionExpired());
        if (previewMatches && !g_ymSubmittedQuery.empty()) {
            g_searchAuthFlow.hintVisible = true;
            g_searchAuthFlow.hintService = g_searchAuthFlow.previewService;
            strncpy_s(g_searchAuthFlow.hintQuery, sizeof(g_searchAuthFlow.hintQuery),
                      g_ymSubmittedQuery.c_str(), _TRUNCATE);
            g_searchAuthFlow.hintSource = g_searchSource;
        }
        if (vkNeedsAuth && !g_ymSubmittedQuery.empty()) {
            g_searchAuthFlow.hintVisible = true;
            g_searchAuthFlow.hintService = AuthHintService::VK;
            strncpy_s(g_searchAuthFlow.hintQuery, sizeof(g_searchAuthFlow.hintQuery),
                      g_ymSubmittedQuery.c_str(), _TRUNCATE);
            g_searchAuthFlow.hintSource = SearchSource::VK;
        }
        if (!previewMatches) {
            if (g_searchSource == SearchSource::VK && searchManager.isVkAuthenticated() && !searchManager.isVkSessionExpired()) {
                if (g_searchAuthFlow.hintService == AuthHintService::VK) {
                    g_searchAuthFlow.hintVisible = false;
                    g_searchAuthFlow.hintService = AuthHintService::None;
                    g_searchAuthFlow.hintQuery[0] = '\0';
                }
            } else if (g_searchSource == SearchSource::Yandex && searchManager.isAuthenticated()) {
                if (g_searchAuthFlow.hintService == AuthHintService::Yandex) {
                    g_searchAuthFlow.hintVisible = false;
                    g_searchAuthFlow.hintService = AuthHintService::None;
                    g_searchAuthFlow.hintQuery[0] = '\0';
                }
            }
        }
        const bool hintMatches = g_searchAuthFlow.hintVisible && g_searchAuthFlow.hintSource == g_searchSource &&
            std::string_view(g_searchAuthFlow.hintQuery) == g_ymSubmittedQuery;
        const AuthHintService activeHintService = hintMatches ? g_searchAuthFlow.hintService : AuthHintService::None;
        const bool showAuthHint = showYandexResults && hintMatches &&
            ((g_searchSource == SearchSource::VK && (vkNeedsAuth || previewMatches) && activeHintService == AuthHintService::VK) ||
             (g_searchSource == SearchSource::Yandex && (!searchManager.isAuthenticated() || previewMatches) &&
              activeHintService == AuthHintService::Yandex));
        float targetDropdownHeight = 0.0f;
        if (showYandexResults) {
            if (dropdownQuery != g_ymSubmittedQuery) {
                dropdownQuery = g_ymSubmittedQuery;
                resetDropdownScroll = true;
            }
            dropdownResult = searchManager.getSearchResult();
            yandexSearchPending = dropdownResult && dropdownResult->pending;
            if (!previewMatches && dropdownResult && !dropdownResult->pending && !dropdownResult->error.empty() &&
                dropdownQuery == g_ymSubmittedQuery) {
                const std::string& resultError = dropdownResult->error;
                if (g_searchSource == SearchSource::Yandex && !searchManager.isAuthenticated() &&
                    searchAuthErrorLooksUnauthorized(resultError)) {
                    g_searchAuthFlow.hintVisible = true;
                    g_searchAuthFlow.hintService = AuthHintService::Yandex;
                    strncpy_s(g_searchAuthFlow.hintQuery, sizeof(g_searchAuthFlow.hintQuery),
                              g_ymSubmittedQuery.c_str(), _TRUNCATE);
                    g_searchAuthFlow.hintSource = SearchSource::Yandex;
                } else if (g_searchSource == SearchSource::VK && searchAuthErrorLooksVkAuth(*dropdownResult)) {
                    g_searchAuthFlow.hintVisible = true;
                    g_searchAuthFlow.hintService = AuthHintService::VK;
                    strncpy_s(g_searchAuthFlow.hintQuery, sizeof(g_searchAuthFlow.hintQuery),
                              g_ymSubmittedQuery.c_str(), _TRUNCATE);
                    g_searchAuthFlow.hintSource = SearchSource::VK;
                }
            }
            const float room = std::clamp(io.DisplaySize.y - searchMax.y - 24.0f * uiScale, 0.0f, 364.0f * uiScale);
            if (showAuthHint) {
                const float panelWidth = searchMax.x - searchMin.x;
                const float cardPad = 10.0f * uiScale;
                const float cardIcon = 30.0f * uiScale;
                const float cardGap = 7.0f * uiScale;
                const float cardButtonH = 28.0f * uiScale;
                const float wrapW = std::max(60.0f * uiScale, panelWidth - cardPad * 2.0f);
                const char* titleText = activeHintService == AuthHintService::VK
                    ? "Подключите VK Music"
                    : "Подключите Яндекс Музыку";
                const char* subtitleText = activeHintService == AuthHintService::VK
                    ? "Войдите в аккаунт VK, чтобы искать и скачивать музыку"
                    : "Войдите в аккаунт Яндекса для доступа ко всем возможностям сервиса";
                ImFont* hintFont = ImGui::GetFont();
                const float hintFontSize = hintFont->FontSize;
                const float titleH = hintFont->CalcTextSizeA(hintFontSize, FLT_MAX, 0.0f, titleText).y;
                const float headerH = std::max(cardIcon, titleH);
                const float subtitleH = hintFont->CalcTextSizeA(hintFontSize, FLT_MAX, wrapW, subtitleText).y;
                const float contentH = cardPad + headerH + cardGap + subtitleH + cardGap + cardButtonH + cardPad;
                targetDropdownHeight = std::min(room, std::max(84.0f * uiScale, contentH));
            } else if (dropdownResult) {
                const float headerHeight = ImGui::GetTextLineHeight() + 17.0f * uiScale;
                float contentHeight = headerHeight;
                if (!dropdownResult->tracks.empty()) {
                    contentHeight += static_cast<float>(dropdownResult->tracks.size()) * (rowH + rowGap) + 10.0f * uiScale;
                } else if (!dropdownResult->error.empty()) {
                    contentHeight += ImGui::CalcTextSize(dropdownResult->error.c_str(), nullptr, false,
                                                          searchMax.x - searchMin.x - 24.0f * uiScale).y + 8.0f * uiScale;
                }
                targetDropdownHeight = std::min(room, contentHeight);
            } else {
                targetDropdownHeight = std::min(room, 38.0f * uiScale);
            }
        }
        if (targetDropdownHeight != dropdownTarget) {
            dropdownFrom = yandexDropdownHeight;
            dropdownTarget = targetDropdownHeight;
            dropdownStarted = now;
        }
        const float duration = dropdownTarget > dropdownFrom ? 0.23f : 0.17f;
        const float progress = std::clamp(static_cast<float>(now - dropdownStarted) / duration, 0.0f, 1.0f);
        const float remaining = 1.0f - progress;
        const float nextDropdownHeight = ImLerp(dropdownFrom, dropdownTarget, 1.0f - remaining * remaining);
        if (nextDropdownHeight != yandexDropdownHeight) lastActiveTime = now;
        yandexDropdownHeight = nextDropdownHeight;
        if (!showYandexResults && yandexDropdownHeight < 2.0f) {
            dropdownResult.reset();
            dropdownQuery.clear();
        }

        static std::vector<std::wstring_view> visibleThumbnails;
        visibleThumbnails.clear();
        if (attachedSearch && yandexDropdownHeight >= 2.0f && (dropdownResult || showAuthHint)) {
            auto& yandex = YandexMusicManager::instance();
            static const std::vector<YmTrack> emptyTracks;
            static const std::string emptyError;
            const auto& ymResults = dropdownResult ? dropdownResult->tracks : emptyTracks;
            const auto& searchError = dropdownResult ? dropdownResult->error : emptyError;
            const ImVec2 panelMin(searchMin.x, searchMax.y - 1.0f);
            const ImVec2 panelSize(searchMax.x - searchMin.x, std::floor(yandexDropdownHeight));
            ImGui::SetNextWindowPos(panelMin, ImGuiCond_Always);
            ImGui::SetNextWindowSize(panelSize, ImGuiCond_Always);

            const auto resultsInk = [&](const ImVec4& dark) {
                return ImLerp(dark, ImVec4(0.17f, 0.19f, 0.23f, dark.w), topLight);
            };
            const ImVec4 muted = ImLerp(ImVec4(0.68f, 0.73f, 0.83f, 1),
                                        ImVec4(0.35f, 0.39f, 0.46f, 1), topLight);
            ImGui::PushStyleColor(ImGuiCol_Text, resultsInk(ImVec4(0.94f, 0.96f, 1, 1)));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * uiScale, 8.0f * uiScale));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * uiScale, rowGap));
            ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 7.0f * uiScale);
            ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNavFocus |
                ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings |
                ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
            if (!showYandexResults) flags |= ImGuiWindowFlags_NoInputs;

            ImGui::Begin("##YmOnlineSearchResultsDropdown", nullptr, flags);
            ImGuiWindow* resultsWindow = ImGui::GetCurrentWindow();
            if (ImGuiWindow* lyricsWindow = ImGui::FindWindowByName("##BackOfBoxLyricsSurface")) {
                ImGui::BringWindowToDisplayBehind(lyricsWindow, resultsWindow);
            }
            ImDrawList* panel = ImGui::GetWindowDrawList();
            const ImVec2 panelMax(panelMin.x + panelSize.x, panelMin.y + panelSize.y);
            const float panelBgTop = std::max(panelMin.y, topBarY + topBarH);
            panel->PushClipRect(panelMin, panelMax, false);
            DrawFrostedBackdrop(*panel, ImVec2(panelMin.x, panelBgTop), panelMax, searchRadius,
                                ImDrawFlags_RoundCornersBottom, topLight, topBarAcc, w, h);
            panel->PushClipRect(ImVec2(panelMin.x, panelMin.y + 1.0f), panelMax, true);
            panel->AddRect(panelMin, panelMax, ImColor(searchBorder), searchRadius, ImDrawFlags_RoundCornersBottom);
            panel->PopClipRect();
            panel->PopClipRect();
            DrawPanelDepth(panelMin, panelMax, searchRadius, topLight,
                           std::min(yandexDropdownHeight / 30.0f, 1.0f), true);

            if (showAuthHint) {
                const ImVec4 hintInk = resultsInk(ImVec4(0.95f, 0.97f, 1.0f, 1.0f));
                const ImVec4 accent4(topBarAcc.x, topBarAcc.y, topBarAcc.z, 1.0f);
                const float cardPad = 10.0f * uiScale;
                const float cardIcon = 30.0f * uiScale;
                const float cardGap = 7.0f * uiScale;
                const float cardButtonH = 28.0f * uiScale;
                const char* titleText = activeHintService == AuthHintService::VK
                    ? "Подключите VK Music"
                    : "Подключите Яндекс Музыку";
                const char* subtitleText = activeHintService == AuthHintService::VK
                    ? "Войдите в аккаунт VK, чтобы искать и скачивать музыку"
                    : "Войдите в аккаунт Яндекса для доступа ко всем возможностям сервиса";
                ImFont* hintFont = ImGui::GetFont();
                const float hintFontSize = hintFont->FontSize;
                const float titleH = hintFont->CalcTextSizeA(hintFontSize, FLT_MAX, 0.0f, titleText).y;
                const float headerH = std::max(cardIcon, titleH);
                const float headerY = panelMin.y + cardPad;
                const ImVec2 iconMin(panelMin.x + cardPad, headerY + (headerH - cardIcon) * 0.5f);
                const ImVec2 iconMax(iconMin.x + cardIcon, iconMin.y + cardIcon);
                panel->AddRectFilled(iconMin, iconMax,
                    ImGui::ColorConvertFloat4ToU32(ImVec4(accent4.x, accent4.y, accent4.z, 0.14f)),
                    9.0f * uiScale);
                panel->AddRect(iconMin, iconMax, ImColor(accent4.x, accent4.y, accent4.z, 0.30f),
                               9.0f * uiScale, 0, 1.0f);

                static GLuint vkHintLogo = 0;
                static GLuint ymHintLogo = 0;
                GLuint logo = 0;
                if (activeHintService == AuthHintService::VK) {
                    if (vkHintLogo == 0) {
                        vkHintLogo = MetadataParser::uploadTextureFromMemory(
                            AccountIcons::kVkPng, static_cast<int>(AccountIcons::kVkPngSize), nullptr);
                    }
                    logo = vkHintLogo;
                } else {
                    if (ymHintLogo == 0) {
                        ymHintLogo = MetadataParser::uploadTextureFromMemory(
                            AccountIcons::kYandexMusicPng, static_cast<int>(AccountIcons::kYandexMusicPngSize), nullptr);
                    }
                    logo = ymHintLogo;
                }
                const float logoInset = 4.5f * uiScale;
                if (logo != 0) {
                    panel->AddImage((ImTextureID)(intptr_t)logo,
                                    ImVec2(iconMin.x + logoInset, iconMin.y + logoInset),
                                    ImVec2(iconMax.x - logoInset, iconMax.y - logoInset),
                                    ImVec2(0, 1), ImVec2(1, 0), IM_COL32_WHITE);
                } else {
                    panel->AddCircleFilled(ImVec2((iconMin.x + iconMax.x) * 0.5f,
                                                  (iconMin.y + iconMax.y) * 0.5f),
                                           8.0f * uiScale, ImColor(accent4), 24);
                }

                const float textX = std::round(iconMax.x + cardGap);
                const float titleY = std::round(headerY + (headerH - titleH) * 0.5f);
                panel->AddText(hintFont, hintFontSize, ImVec2(textX, titleY), ImColor(hintInk), titleText);
                const float wrapW = std::max(60.0f * uiScale, panelSize.x - cardPad * 2.0f);
                const float subtitleY = headerY + headerH + cardGap;
                const float subtitleH = hintFont->CalcTextSizeA(hintFontSize, FLT_MAX, wrapW, subtitleText).y;
                panel->AddText(hintFont, hintFontSize,
                               ImVec2(std::round(panelMin.x + cardPad), std::round(subtitleY)),
                               ImGui::ColorConvertFloat4ToU32(muted), subtitleText, nullptr, wrapW);

                const ImVec2 buttonMin(std::round(panelMin.x + cardPad), std::round(subtitleY + subtitleH + cardGap));
                const ImVec2 buttonMax(std::round(panelMax.x - cardPad), buttonMin.y + cardButtonH);
                ImGui::SetCursorScreenPos(buttonMin);
                const bool loginPressed = ImGui::InvisibleButton(
                    "##SearchAuthHintLogin", ImVec2(buttonMax.x - buttonMin.x, cardButtonH));
                const bool loginHovered = ImGui::IsItemHovered();
                const bool loginHeld = ImGui::IsItemActive();
                const ImVec4 buttonBase = ImLerp(ImVec4(0.17f, 0.19f, 0.24f, 1.0f),
                                                 ImVec4(0.82f, 0.84f, 0.88f, 1.0f), topLight);
                const ImVec4 buttonFill = loginHeld ? ImLerp(buttonBase, accent4, 0.52f)
                    : (loginHovered ? ImLerp(buttonBase, accent4, 0.42f) : ImLerp(buttonBase, accent4, 0.28f));
                panel->AddRectFilled(buttonMin, buttonMax, ImColor(buttonFill), 8.0f * uiScale);
                panel->AddRect(buttonMin, buttonMax, ImColor(accent4.x, accent4.y, accent4.z, 0.55f),
                               8.0f * uiScale, 0, 1.0f);
                const char* buttonLabel = "Войти в аккаунт";
                const ImVec2 labelSize = hintFont->CalcTextSizeA(hintFontSize, FLT_MAX, 0.0f, buttonLabel);
                panel->AddText(hintFont, hintFontSize,
                               ImVec2(std::round(buttonMin.x + (buttonMax.x - buttonMin.x - labelSize.x) * 0.5f),
                                      std::round(buttonMin.y + (cardButtonH - labelSize.y) * 0.5f)),
                               ImColor(hintInk), buttonLabel);
                if (loginHeld) lastActiveTime = now;
                if (loginPressed && !g_searchAuthFlow.settingsFlow) {
                    auto& flow = g_searchAuthFlow;
                    flow.hintVisible = true;
                    flow.hintService = activeHintService;
                    strncpy_s(flow.hintQuery, sizeof(flow.hintQuery), g_ymSubmittedQuery.c_str(), _TRUNCATE);
                    flow.hintSource = g_searchSource;
                    flow.settingsFlow = true;
                    flow.settingsService = activeHintService;
                    strncpy_s(flow.settingsQuery, sizeof(flow.settingsQuery), g_ymSubmittedQuery.c_str(), _TRUNCATE);
                    flow.settingsSource = g_searchSource;
                    flow.closePending = false;
                    flow.resumePending = false;
                    flow.autoClose = activeHintService == AuthHintService::VK
                        ? (!searchManager.isVkAuthenticated() || searchManager.isVkSessionExpired())
                        : !searchManager.isAuthenticated();
                    flow.scrollRequested = true;
                    flow.highlightTime = 0.0f;
                    g_showSettingsWindow = true;
                    lastActiveTime = now;
                }
            } else if (dropdownResult) {
            ImGui::Indent(4.0f * uiScale);
            if (dropdownResult->pending) {
                const char* pendingText = g_searchSource == SearchSource::SoundCloud ? "Поиск в SoundCloud…" :
                    g_searchSource == SearchSource::VK ? "Поиск в VK Music…" : "Поиск в Яндекс Музыке…";
                ImGui::TextColored(muted, "%s", pendingText);
            } else if (!searchError.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, muted);
                ImGui::TextWrapped("%s", searchError.c_str());
                ImGui::PopStyleColor();
            } else if (ymResults.empty()) {
                ImGui::TextColored(muted, "Ничего не найдено");
            } else {
                ImGui::TextColored(muted, "Найдено: %d", static_cast<int>(ymResults.size()));
            }
            ImGui::Unindent(4.0f * uiScale);

            if (!ymResults.empty() && ImGui::GetContentRegionAvail().y >= 4.0f) {
                if (resetDropdownScroll) {
                    ImGui::SetNextWindowScroll(ImVec2(0, 0));
                    resetDropdownScroll = false;
                }
                if (ImGui::BeginChild("##YmTrackListScroll", ImVec2(0, 0))) {
                    ImGuiListClipper clipper;
                    clipper.Begin(static_cast<int>(ymResults.size()), rowH + rowGap);
                    while (clipper.Step()) {
                        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                            const auto& track = ymResults[row];
                            const int shelfIndex = findTrackByYmId(track.id);
                            const bool onShelf = shelfIndex >= 0;
                            const int progress = yandex.downloadProgress(track.id);
                            const bool downloading = progress >= -1;
                            ImGui::PushID(track.id.c_str());
                            const float width = ImGui::GetContentRegionAvail().x;
                            const ImVec2 pos = ImGui::GetCursorScreenPos();
                            const bool clicked = ImGui::InvisibleButton("##RowClick", ImVec2(width, rowH));
                            const bool hovered = ImGui::IsItemHovered();
                            ImDrawList* dl = ImGui::GetWindowDrawList();
                            const ImVec4 rowBg = ImLerp(ImVec4(1, 1, 1, hovered ? 0.10f : 0.035f),
                                ImVec4(0.13f, 0.16f, 0.22f, hovered ? 0.12f : 0.045f), topLight);
                            dl->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + rowH), ImColor(rowBg), 10.0f * uiScale);

                            const float artworkSize = 32.0f * uiScale;
                            const ImVec2 artMin(pos.x + 7.0f * uiScale, pos.y + (rowH - artworkSize) * 0.5f);
                            const ImVec2 artMax(artMin.x + artworkSize, artMin.y + artworkSize);
                            if (!track.thumbnailKey.empty()) visibleThumbnails.emplace_back(track.thumbnailKey);
                            const GLuint thumb = g_yandexThumbnails.textureFor(std::wstring_view(track.thumbnailKey));
                            if (thumb != 0) {
                                dl->AddImageRounded((ImTextureID)(intptr_t)thumb, artMin, artMax,
                                    ImVec2(0, 1), ImVec2(1, 0), IM_COL32_WHITE, 5.0f * uiScale);
                            } else {
                                dl->AddRectFilled(artMin, artMax, ImColor(rowBg), 5.0f * uiScale);
                                const ImVec2 center((artMin.x + artMax.x) * 0.5f, (artMin.y + artMax.y) * 0.5f);
                                dl->AddCircle(center, 7.0f * uiScale, ImColor(muted), 16, 1.2f * uiScale);
                                dl->AddCircleFilled(center, 1.5f * uiScale, ImColor(muted));
                            }

                            const std::string action = downloading ? (progress < 0 ? "…" : std::to_string(progress) + "%") :
                                (onShelf ? "На полке" : "Скачать");
                            const ImVec2 actionText = ImGui::CalcTextSize(action.c_str());
                            const float chipWidth = 82.0f * uiScale;
                            const float chipX = pos.x + width - chipWidth - 7.0f * uiScale;
                            const std::string duration = formatTime(static_cast<float>(track.duration));
                            const ImVec2 durSize = ImGui::CalcTextSize(duration.c_str());
                            const float durX = chipX - durSize.x - 9.0f * uiScale;
                            const float textLeft = artMax.x + 8.0f * uiScale;
                            const bool showDuration = durX - textLeft > 68.0f * uiScale;
                            const float textRight = (showDuration ? durX : chipX) - 8.0f * uiScale;
                            const auto drawLabel = [&](const std::string& label, float y, const ImVec4& color) {
                                if (textRight <= textLeft) return;
                                ImGui::PushStyleColor(ImGuiCol_Text, color);
                                ImGui::RenderTextEllipsis(dl, ImVec2(textLeft, y),
                                    ImVec2(textRight, y + ImGui::GetFontSize()), textRight, textRight,
                                    label.data(), label.data() + label.size(), nullptr);
                                ImGui::PopStyleColor();
                            };
                            drawLabel(track.title, pos.y + 5.0f * uiScale, resultsInk(ImVec4(0.95f, 0.97f, 1, 1)));
                            const std::string subtitle = track.album.empty() ? track.artist : track.artist + " · " + track.album;
                            drawLabel(subtitle, pos.y + 24.0f * uiScale, muted);
                            if (showDuration) {
                                dl->AddText(ImVec2(durX, pos.y + (rowH - durSize.y) * 0.5f),
                                            ImColor(muted), duration.c_str());
                            }

                            const ImVec4 chipBg = hovered && !onShelf && !downloading
                                ? ImVec4(topBarAcc.r, topBarAcc.g, topBarAcc.b, 0.27f)
                                : ImLerp(ImVec4(1, 1, 1, 0.08f), ImVec4(0.13f, 0.16f, 0.22f, 0.09f), topLight);
                            const float chipH = 26.0f * uiScale;
                            const ImVec2 chipMin(chipX, pos.y + (rowH - chipH) * 0.5f);
                            dl->AddRectFilled(chipMin, ImVec2(chipMin.x + chipWidth, chipMin.y + chipH),
                                              ImColor(chipBg), 8.0f * uiScale);
                            if (downloading) {
                                const float innerWidth = chipWidth - 14.0f * uiScale;
                                const float x = chipMin.x + 7.0f * uiScale;
                                const float y = chipMin.y + 22.0f * uiScale;
                                dl->AddRectFilled(ImVec2(x, y), ImVec2(x + innerWidth, y + 2.0f * uiScale), ImColor(muted.x, muted.y, muted.z, 0.20f), 1.0f * uiScale);
                                const float left = progress < 0 ? static_cast<float>(std::fmod(now, 0.9) / 0.9) * (innerWidth - 14.0f * uiScale) : 0.0f;
                                const float right = progress < 0 ? left + 14.0f * uiScale : innerWidth * (progress / 100.0f);
                                dl->AddRectFilled(ImVec2(x + left, y), ImVec2(x + right, y + 2.0f * uiScale),
                                                 ImColor(topBarAcc.r, topBarAcc.g, topBarAcc.b, 0.95f), 1.0f * uiScale);
                                lastActiveTime = now;
                            }
                            dl->AddText(ImVec2(chipMin.x + (chipWidth - actionText.x) * 0.5f,
                                               chipMin.y + (chipH - actionText.y) * 0.5f - (downloading ? 2.0f * uiScale : 0.0f)),
                                        ImColor(onShelf ? muted : resultsInk(ImVec4(0.93f, 0.95f, 1, 1))), action.c_str());

                            if (clicked && showYandexResults) {
                                if (onShelf) {
                                    ShelfSystem::setQueueSource(PlaybackQueueSource::Local);
                                    if (requestTrackPlayback(shelfIndex, audio)) {
                                        focusTrackOnShelf(shelfIndex, g_visibleIndices);
                                    }
                                } else if (downloading) {
                                    if (track.id.starts_with("vk_")) {
                                        ShelfSystem::cancelVkDownloadIntent(track.id);
                                        yandex.cancelDownloadAsync(track.id);
                                    }
                                } else {
                                    g_downloadOrigins[track.id] = ImVec2((artMin.x + artMax.x) * 0.5f,
                                                                           (artMin.y + artMax.y) * 0.5f);
                                    yandex.downloadTrackAsync(track, ShelfSystem::nextInteractionSeq());
                                }
                            }
                            ImGui::PopID();
                        }
                    }
                }
                ImGui::EndChild();
            }
            }
            ImGui::End();
            ImGui::PopStyleVar(4);
            ImGui::PopStyleColor(3);
        }
        g_yandexThumbnails.update(visibleThumbnails);

        std::erase_if(g_downloadArrivals, [&](const DownloadArrival& arrival) { return now - arrival.started >= 0.58; });
        if (!g_showTrackEditor) {
            for (const auto& arrival : g_downloadArrivals) {
                const auto track = g_trackPaths.find(arrival.path);
                if (track == g_trackPaths.end() || track->second < 0) continue;
                const int slot = findVisibleSlot(track->second);
                if (slot < 0) continue;
                const glm::vec2 top = renderer.getBoxTopScreenPos(slot, 0.0f, g_shelfScroll);
                const glm::vec2 bottom = renderer.getBoxBottomScreenPos(slot, 0.0f, g_shelfScroll);
                const float progress = static_cast<float>((now - arrival.started) / 0.58);
                const float ease = Animation::smoothStep(progress);
                const ImVec2 center(ImLerp(arrival.origin.x, (top.x + bottom.x) * 0.5f, ease),
                                    ImLerp(arrival.origin.y, (top.y + bottom.y) * 0.5f, ease) -
                                        std::sin(progress * 3.14159265f) * 24.0f);
                const float radius = ImLerp(16.0f, 28.0f, ease);
                const ImVec2 min(center.x - radius, center.y - radius);
                const ImVec2 max(center.x + radius, center.y + radius);
                const float opacity = 1.0f - Animation::smoothStep(std::clamp((progress - 0.55f) / 0.45f, 0.0f, 1.0f));
                const TrackData& item = g_playlist[track->second];
                ImDrawList* dl = ImGui::GetForegroundDrawList();
                const GLuint cover = g_coverTextures.textureFor(item);
                if (cover) {
                    dl->AddImageRounded((ImTextureID)(intptr_t)cover, min, max, ImVec2(0, 1), ImVec2(1, 0),
                                        ImColor(1.0f, 1.0f, 1.0f, opacity), 6.0f);
                }
                dl->AddRect(min, max, ImColor(item.accentColor.r, item.accentColor.g, item.accentColor.b, opacity), 6.0f);
                lastActiveTime = now;
            }
        }
        ImGui::PopStyleVar();
}
