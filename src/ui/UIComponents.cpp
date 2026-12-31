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
#include "RenderProfiler.hpp"
#include "SmtcManager.hpp"
#include "YandexMusicManager.hpp"
#include "Logger.hpp"

namespace fs = std::filesystem;


#include "ApplicationState.hpp"
#include "ui/UIComponents.hpp"

bool CustomScrubber(const char* label, float* value, float max_val, float width, float height, const ImVec4& accentColor, bool seekOnRelease, bool* outIsDragging, float lightSurface) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;

    ImGuiContext& g = *GImGui;
    const ImGuiID id = window->GetID(label);

    ImVec2 pos = window->DC.CursorPos;
    ImVec2 size(width, height);
    const ImRect bb(pos, ImVec2(pos.x + size.x, pos.y + size.y));
    ImGui::ItemSize(bb, 0.0f);
    if (!ImGui::ItemAdd(bb, id)) return false;

    bool hovered = false, held = false;
    ImGui::ButtonBehavior(bb, id, &hovered, &held);

    if (outIsDragging) {
        *outIsDragging = held;
    }

    float norm = (max_val > 0.0f) ? std::clamp(*value / max_val, 0.0f, 1.0f) : 0.0f;
    if (held && max_val > 0.0f) {
        float mouseX = g.IO.MousePos.x;
        norm = std::clamp((mouseX - bb.Min.x) / bb.GetWidth(), 0.0f, 1.0f);
        *value = norm * max_val;
    }

    float trackH = (hovered || held) ? 5.0f : 4.0f;
    float trackY = bb.Min.y + (bb.GetHeight() - trackH) * 0.5f;
    ImDrawList* drawList = window->DrawList;

    drawList->AddRectFilled(
        ImVec2(bb.Min.x, trackY),
        ImVec2(bb.Max.x, trackY + trackH),
        ImColor(ImLerp(ImVec4(1, 1, 1, 45.0f / 255.0f), ImVec4(0.14f, 0.17f, 0.23f, 0.35f), lightSurface)),
        trackH * 0.5f
    );

    float fillW = bb.GetWidth() * norm;
    if (fillW > 1.0f) {
        drawList->AddRectFilled(
            ImVec2(bb.Min.x, trackY),
            ImVec2(bb.Min.x + fillW, trackY + trackH),
            ImColor(accentColor),
            trackH * 0.5f
        );
    }

    float thumbR = (hovered || held) ? 6.0f : 4.5f;
    drawList->AddCircleFilled(
        ImVec2(bb.Min.x + fillW, trackY + trackH * 0.5f),
        thumbR,
        ImColor(1.0f, 1.0f, 1.0f, accentColor.w)
    );
    if (lightSurface > 0.0f) {
        drawList->AddCircle(ImVec2(bb.Min.x + fillW, trackY + trackH * 0.5f), thumbR,
                            ImColor(0.16f, 0.16f, 0.16f, 0.38f * lightSurface * accentColor.w));
    }

    if (seekOnRelease) {
        return ImGui::IsItemDeactivated();
    }
    return held;
}


void drawTriangle(ImDrawList* drawList, ImVec2 a, ImVec2 b, ImVec2 c, ImU32 color) {
    // ImGui's convex-fill AA fringe expects clockwise vertices in screen coordinates.
    if ((b.x - a.x) * (c.y - a.y) < (b.y - a.y) * (c.x - a.x)) std::swap(b, c);
    drawList->AddTriangleFilled(a, b, c, color);
}

static void drawItemTooltipBox(const char* text, float opacity, float yOffset) {
    if (opacity <= 0.0f) return;
    ImFont* tipFont = g_fontUiSmallBold ? g_fontUiSmallBold : (g_fontMain ? g_fontMain : ImGui::GetFont());
    const ImVec2 padding(10.0f, 6.0f);
    const ImVec2 viewport = ImGui::GetIO().DisplaySize;
    const ImVec2 itemMin = ImGui::GetItemRectMin();
    const ImVec2 itemMax = ImGui::GetItemRectMax();

    const float maxTextWidth = 320.0f;
    std::vector<std::string> lines;
    const std::string source(text);
    size_t lineStart = 0;
    while (lineStart <= source.size()) {
        const size_t lineEnd = source.find('\n', lineStart);
        const std::string paragraph = source.substr(lineStart, lineEnd == std::string::npos
            ? std::string::npos : lineEnd - lineStart);
        if (paragraph.empty()) {
            lines.emplace_back();
        } else {
            const char* p = paragraph.c_str();
            const char* end = p + paragraph.size();
            while (p < end) {
                const char* next = tipFont->CalcWordWrapPositionA(1.0f, p, end, maxTextWidth);
                if (next <= p) next = p + 1;
                while (next < end && (static_cast<unsigned char>(*next) & 0xC0) == 0x80) ++next;
                lines.emplace_back(p, static_cast<size_t>(next - p));
                p = next;
                while (p < end && (*p == ' ' || *p == '\t')) ++p;
            }
        }
        if (lineEnd == std::string::npos) break;
        lineStart = lineEnd + 1;
    }
    if (lines.empty()) lines.emplace_back();

    const float lineHeight = tipFont->FontSize;
    const float lineStep = std::round(tipFont->FontSize * 1.28f);
    std::vector<float> lineWidths;
    lineWidths.reserve(lines.size());
    float maxLineWidth = 0.0f;
    for (const auto& line : lines) {
        const float w = tipFont->CalcTextSizeA(tipFont->FontSize, FLT_MAX, 0.0f, line.c_str()).x;
        lineWidths.push_back(w);
        maxLineWidth = std::max(maxLineWidth, w);
    }
    const float leftPad = padding.x;
    const float rightPad = padding.x;
    const float textBlockH = lineHeight + static_cast<float>(lines.size() - 1) * lineStep;
    const ImVec2 tooltipSize(maxLineWidth + leftPad + rightPad, textBlockH + padding.y * 2.0f);
    constexpr float edge = 8.0f;
    constexpr float gap = 12.0f;
    float posX = itemMin.x + (itemMax.x - itemMin.x - tooltipSize.x) * 0.5f;
    float posY = itemMax.y + gap;
    if (posY + tooltipSize.y > viewport.y - edge)
        posY = itemMin.y - tooltipSize.y - gap;
    posY += yOffset;
    posX = std::clamp(posX, edge, std::max(edge, viewport.x - tooltipSize.x - edge));
    posY = std::clamp(posY, edge, std::max(edge, viewport.y - tooltipSize.y - edge));
    const float alpha = opacity * ImGui::GetStyle().Alpha;
    ImGui::SetNextWindowPos(ImVec2(std::round(posX), std::round(posY)), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    if (ImGui::BeginTooltip()) {
        ImGui::Dummy(tooltipSize);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 winPos = ImGui::GetWindowPos();
        const ImVec2 tooltipMax(winPos.x + tooltipSize.x, winPos.y + tooltipSize.y);
        const float light = g_lightTheme ? 1.0f : 0.0f;
        ImVec4 surface = ImLerp(ImVec4(0.075f, 0.085f, 0.115f, 0.42f),
                                ImVec4(0.94f, 0.945f, 0.955f, 0.46f), light);
        surface.w *= alpha;
        const ImVec4 border = CalmGlassBorder(light, 1.0f);
        constexpr float rounding = 10.0f;
        const ImGuiIO& io = ImGui::GetIO();
        const float fbScaleX = io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f;
        const float fbScaleY = io.DisplayFramebufferScale.y > 0.0f ? io.DisplayFramebufferScale.y : 1.0f;
        const int fbW = std::max(1, static_cast<int>(std::lround(io.DisplaySize.x * fbScaleX)));
        const int fbH = std::max(1, static_cast<int>(std::lround(io.DisplaySize.y * fbScaleY)));
        DrawFrostedBackdropSurface(*dl, winPos, tooltipMax, rounding, 0, surface, alpha, fbW, fbH);
        dl->AddRect(winPos, tooltipMax,
                    ImGui::ColorConvertFloat4ToU32(ImVec4(border.x, border.y, border.z, border.w * alpha)),
                    rounding, 0, 1.0f);
        const ImVec4 textCol = g_lightTheme ? ImVec4(0.14f, 0.16f, 0.20f, 1) : ImVec4(0.95f, 0.96f, 0.98f, 1);
        const ImU32 textColor = ImGui::ColorConvertFloat4ToU32(
            ImVec4(textCol.x, textCol.y, textCol.z, textCol.w * alpha));
        const float textTop = winPos.y + (tooltipSize.y - textBlockH) * 0.5f;
        const float textLeft = winPos.x + leftPad;
        for (size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].empty()) continue;
            dl->AddText(tipFont, tipFont->FontSize,
                        ImVec2(std::round(textLeft + (maxLineWidth - lineWidths[i]) * 0.5f),
                               std::round(textTop + static_cast<float>(i) * lineStep)),
                        textColor, lines[i].c_str());
        }
        ImGui::EndTooltip();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

void showItemTooltip(const char* text) {
    static ImGuiID hoveredItem = 0;
    static int lastHoverFrame = -2;
    static double hoverStart = 0.0;
    static bool dismissed = false;

    const int frame = ImGui::GetFrameCount();
    const double now = ImGui::GetTime();
    const ImGuiID item = ImGui::GetItemID();
    if (hoveredItem != item || lastHoverFrame < frame - 1) {
        hoveredItem = item;
        hoverStart = now;
        dismissed = false;
    }
    lastHoverFrame = frame;
    dismissed = dismissed || ImGui::IsMouseDown(ImGuiMouseButton_Left) || ImGui::IsItemActive();
    if (dismissed) return;

    constexpr float delay = 0.12f;
    constexpr float fadeDuration = 0.18f;
    const float opacity = Animation::smoothStep(std::clamp(
        (static_cast<float>(now - hoverStart) - delay) / fadeDuration, 0.0f, 1.0f));
    drawItemTooltipBox(text, opacity, 0.0f);
}

void showPinnedItemTooltip(const char* text, float opacity) {
    const float clamped = std::clamp(opacity, 0.0f, 1.0f);
    drawItemTooltipBox(text, clamped, (1.0f - clamped) * 4.0f);
}

ControlAnimationFrame g_controlAnimation;
static std::unordered_map<ImGuiID, ButtonAnimState> s_btnAnimMap;

struct ToggleAnimState {
    float progress = 0.0f;
    float hover = 0.0f;
    float press = 0.0f;
    bool initialized = false;
};
static std::unordered_map<ImGuiID, ToggleAnimState> s_toggleAnimMap;

static const ImVec4 kToggleThumbColor(0.95f, 0.96f, 0.98f, 1.0f);

static ImVec4 ToggleTrackColor(float lightSurface, float alpha = 1.0f) {
    return ImLerp(ImVec4(0.17f, 0.19f, 0.23f, alpha),
                  ImVec4(0.73f, 0.74f, 0.77f, alpha), lightSurface);
}

bool AnimatedToggle(const char* strId, bool* v, const ImVec4& accent, float alpha, float lightSurface, float scale) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;

    const ImGuiID id = window->GetID(strId);
    ImVec2 pos = window->DC.CursorPos;
    const float w = 46.0f * scale;
    const float h = 24.0f * scale;
    const ImRect bb(pos, ImVec2(pos.x + w, pos.y + h));
    ImGui::ItemSize(bb, 0.0f);
    if (!ImGui::ItemAdd(bb, id)) return false;

    bool hovered = false, held = false;
    bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

    if (pressed) {
        *v = !(*v);
    }

    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }


    ToggleAnimState& st = s_toggleAnimMap[id];
    if (!st.initialized) {
        st.progress = *v ? 1.0f : 0.0f;
        st.initialized = true;
    }

    float targetProg = *v ? 1.0f : 0.0f;
    float targetHover = hovered ? 1.0f : 0.0f;
    float targetPress = held ? 1.0f : 0.0f;

    st.progress = Animation::follow(st.progress, targetProg, g_controlAnimation.toggleWeight);
    st.hover = Animation::follow(st.hover, targetHover, g_controlAnimation.hoverWeight);
    st.press = Animation::follow(st.press, targetPress, g_controlAnimation.pressWeight);

    ImDrawList* dl = window->DrawList;
    float r = h * 0.5f;

    // Opaque matte colors keep the thumb and track distinct in both themes.
    const ImVec4 off = ToggleTrackColor(lightSurface, alpha);
    const ImVec4 on = ImLerp(off, ImVec4(accent.x, accent.y, accent.z, alpha), 0.83f);
    const ImVec4 track = ImLerp(ImLerp(off, on, st.progress),
                                ImVec4(1.0f, 1.0f, 1.0f, alpha), st.hover * 0.055f);
    const ImVec4 border = ImLerp(ImVec4(1, 1, 1, 0.14f * alpha),
                                 ImVec4(0, 0, 0, 0.16f * alpha), lightSurface);
    dl->AddRectFilled(bb.Min, bb.Max, ImColor(track), r);
    dl->AddRect(bb.Min, bb.Max, ImColor(border), r);
    const ImVec2 thumb(bb.Min.x + r + (w - h) * st.progress, bb.Min.y + r);
    dl->AddCircleFilled(thumb, r - (3.5f + 0.65f * st.press) * scale,
                        ImColor(kToggleThumbColor.x, kToggleThumbColor.y, kToggleThumbColor.z, alpha));

    return pressed;
}

bool IconButton(const char* idStr, IconType icon, ImVec2 size, bool activeState, const ImVec4& accent, float alpha, bool primary, float extraVal, float lightSurface, bool dockStyle, bool accentHover) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;

    const ImGuiID id = window->GetID(idStr);
    ImVec2 pos = window->DC.CursorPos;
    const ImRect bb(pos, ImVec2(pos.x + size.x, pos.y + size.y));
    ImGui::ItemSize(bb, 0.0f);
    if (!ImGui::ItemAdd(bb, id)) return false;

    bool hovered = false, held = false;
    bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);

    const float dt = g_controlAnimation.dt;
    double now = ImGui::GetTime();

    ButtonAnimState& st = s_btnAnimMap[id];
    float targetHover = hovered ? 1.0f : 0.0f;
    float targetPress = held ? 1.0f : 0.0f;

    // Лаконичные, быстрые и аккуратные переходы
    st.hover = Animation::follow(st.hover, targetHover, g_controlAnimation.hoverWeight);
    st.press = Animation::follow(st.press, targetPress, g_controlAnimation.pressWeight);
    st.clickBounce = std::max(0.0f, st.clickBounce - 13.0f * dt);
    st.repeatAnim = std::max(0.0f, st.repeatAnim - 4.5f * dt);
    st.diceToss = std::max(0.0f, st.diceToss - 3.8f * dt);
    st.shuffleAnim = std::max(0.0f, st.shuffleAnim - 5.0f * dt);
    st.muteAnim = std::max(0.0f, st.muteAnim - 5.0f * dt);

    if (activeState && !st.prevActive && icon == IconType::Repeat) {
        st.repeatAnim = 1.0f;
    }
    if (activeState && icon == IconType::Dice && st.diceToss <= 0.001f) {
        st.diceToss = 1.0f;
    }
    st.prevActive = activeState;

    if (pressed) {
        st.clickBounce = 1.0f;
        if (icon == IconType::Repeat) {
            st.repeatAnim = 1.0f;
        } else if (icon == IconType::Dice) {
            st.diceToss = 1.0f;
        } else if (icon == IconType::Shuffle) {
            st.shuffleAnim = 1.0f;
        } else if (icon == IconType::Volume || icon == IconType::Mute) {
            st.muteAnim = 1.0f;
        }
    }

    ImDrawList* dl = window->DrawList;
    ImVec2 c(std::floor((bb.Min.x + bb.Max.x) * 0.5f), std::floor((bb.Min.y + bb.Max.y) * 0.5f));

    const bool isCloseBtn = icon == IconType::CloseWin;
    const bool isWindowControl = isCloseBtn || icon == IconType::Minimize ||
                                 icon == IconType::Maximize || icon == IconType::Restore;

    // Микро-смещения для приятного тактильного отклика (аккуратные и сдержанные)
    if (icon == IconType::Prev) {
        c.x -= 1.2f * st.hover;
    } else if (icon == IconType::Next) {
        c.x += 1.2f * st.hover;
    }

    // Физика подбрасывания кубика (Dice Toss) для кнопки рулетки
    if (icon == IconType::Dice && st.diceToss > 0.001f) {
        float p = 1.0f - st.diceToss;
        // Параболическая траектория подбрасывания вверх и приземления
        float tossY = -7.5f * std::sin(p * 3.14159265f);
        // Микро-отскок при приземлении
        if (p > 0.82f) {
            tossY += std::sin((p - 0.82f) / 0.18f * 3.14159265f) * 1.5f;
        }
        c.y += tossY;
    }

    // Расчёт коэффициента масштабирования (scale) с лаконичной физикой
    float bounce = std::sin(st.clickBounce * 3.14159265f) * 0.035f;
    float scale = 1.0f + st.hover * 0.045f - st.press * 0.06f + bounce;
    if (primary) scale *= 1.0f + st.hover * 0.02f;
    if (isCloseBtn) scale = 1.0f - 0.08f * st.press;
    if (dockStyle && size.y >= 32.0f) scale *= 1.10f;

    // Угол поворота иконки (только аккуратные наклоны, без бесконечной прокрутки)
    float iconAngle = 0.0f;
    if (icon == IconType::Dice) {
        if (st.diceToss > 0.001f) {
            float p = 1.0f - st.diceToss;
            // Естественный наклон кости в полёте (без вращения пропеллером)
            iconAngle = std::sin(p * 6.2831853f) * 0.20f;
        } else if (hovered) {
            iconAngle = std::sin(static_cast<float>(now) * 6.0f) * 0.06f;
        }
    } else if (icon == IconType::Settings) {
        iconAngle = Animation::smoothStep(g_settingsAnimProgress) * 3.14159265f + st.hover * 0.15f;
    }

    // Мягкий аккуратный ореол за кнопкой
    if (!dockStyle && !isCloseBtn && !accentHover && (st.hover > 0.01f || activeState)) {
        float glowR = (size.y * 0.5f) * (1.0f + st.hover * 0.20f);
        ImVec4 gCol = activeState
            ? ImVec4(accent.x, accent.y, accent.z, 0.22f * alpha)
            : ImVec4(accent.x, accent.y, accent.z, 0.14f * st.hover * alpha);
        dl->AddCircleFilled(c, glowR, ImColor(gCol), 24);
    }

    // Фоновая подложка кнопки с анимированным масштабированием
    ImVec2 curMin(c.x - size.x * 0.5f * scale, c.y - size.y * 0.5f * scale);
    ImVec2 curMax(c.x + size.x * 0.5f * scale, c.y + size.y * 0.5f * scale);

    if (primary) {
        const ImVec4 idle(0.95f, 0.96f, 0.98f, 0.95f * alpha);
        const ImVec4 hover(1, 1, 1, alpha);
        const ImVec4 press(0.88f, 0.90f, 0.95f, alpha);
        const ImVec4 bg = ImLerp(ImLerp(idle, hover, st.hover), press, st.press);
        dl->AddCircleFilled(c, size.y * 0.5f * scale, ImColor(bg), 32);
    } else if (isWindowControl) {
        const float opacity = (0.25f * st.hover + 0.12f * st.press) * alpha;
        if (opacity > 0.005f) {
            const ImVec4 pastel = ImLerp(ImVec4(0.78f, 0.81f, 0.88f, opacity),
                                         ImVec4(accent.x, accent.y, accent.z, opacity), 0.40f);
            dl->AddRectFilled(curMin, curMax, ImColor(pastel), size.y * 0.42f * scale);
        }
    } else if (dockStyle) {
        const float hoverAlpha = st.hover * 0.045f + st.press * 0.035f;
        const ImVec4 bg = activeState
            ? ImVec4(accent.x, accent.y, accent.z, (0.13f + hoverAlpha) * alpha)
            : ImLerp(ImVec4(1, 1, 1, hoverAlpha * alpha),
                     ImVec4(0.10f, 0.13f, 0.18f, hoverAlpha * alpha), lightSurface);
        const ImVec2 min(c.x - size.x * 0.5f + 2.0f, c.y - size.y * 0.5f + 2.0f);
        const ImVec2 max(c.x + size.x * 0.5f - 2.0f, c.y + size.y * 0.5f - 2.0f);
        dl->AddRectFilled(min, max, ImColor(bg), (size.y - 4.0f) * 0.5f);
    } else if (accentHover) {
        const float bgAlpha = (0.14f * st.hover + 0.08f * st.press) * alpha;
        if (bgAlpha > 0.005f) {
            dl->AddRectFilled(curMin, curMax, ImColor(ImVec4(accent.x, accent.y, accent.z, bgAlpha)),
                              size.y * 0.42f * scale);
        }
    } else {
        const float bgAlpha = held ? 0.32f : (hovered ? 0.22f : (activeState ? 0.16f : 0.08f * st.hover));
        const ImVec4 bg = activeState ? ImVec4(accent.x, accent.y, accent.z, bgAlpha * alpha * 1.55f)
            : ImLerp(ImVec4(1, 1, 1, bgAlpha * alpha),
                     ImVec4(0.10f, 0.13f, 0.18f, bgAlpha * alpha), lightSurface);
        if (bgAlpha > 0.005f) {
            dl->AddRectFilled(curMin, curMax, ImColor(bg), size.y * 0.42f * scale);
        }
    }

    ImU32 fg = primary
        ? ImColor(ImVec4(0.07f, 0.08f, 0.11f, alpha))
        : (activeState ? ImColor(ImLerp(ImVec4(accent.x, accent.y, accent.z, alpha),
                                        ImVec4(accent.x * 0.68f, accent.y * 0.68f, accent.z * 0.68f, alpha), lightSurface))
                       : ImColor(ImLerp(ImVec4(0.92f, 0.94f, 0.98f, (0.80f + 0.20f * st.hover) * alpha),
                                        ImVec4(0.12f, 0.15f, 0.21f, alpha), lightSurface)));

    auto xform = [&](const ImVec2& pt) -> ImVec2 {
        if (std::abs(iconAngle) < 0.001f && std::abs(scale - 1.0f) < 0.001f) {
            return pt;
        }
        float cosA = std::cos(iconAngle);
        float sinA = std::sin(iconAngle);
        float dx = (pt.x - c.x) * scale;
        float dy = (pt.y - c.y) * scale;
        return ImVec2(c.x + dx * cosA - dy * sinA, c.y + dx * sinA + dy * cosA);
    };

    auto drawTransformedRect = [&](ImVec2 minP, ImVec2 maxP, ImU32 col, float rounding = 0.0f) {
        if (std::abs(iconAngle) < 0.001f) {
            dl->AddRectFilled(xform(minP), xform(maxP), col, rounding * scale);
        } else {
            ImVec2 p0 = xform(minP);
            ImVec2 p1 = xform(ImVec2(maxP.x, minP.y));
            ImVec2 p2 = xform(maxP);
            ImVec2 p3 = xform(ImVec2(minP.x, maxP.y));
            dl->AddQuadFilled(p0, p1, p2, p3, col);
        }
    };

    auto drawTransformedRectStroke = [&](ImVec2 minP, ImVec2 maxP, ImU32 col, float rounding = 0.0f, float thick = 1.0f) {
        if (std::abs(iconAngle) < 0.001f) {
            dl->AddRect(xform(minP), xform(maxP), col, rounding * scale, 0, thick * scale);
        } else {
            ImVec2 p0 = xform(minP);
            ImVec2 p1 = xform(ImVec2(maxP.x, minP.y));
            ImVec2 p2 = xform(maxP);
            ImVec2 p3 = xform(ImVec2(minP.x, maxP.y));
            dl->AddQuad(p0, p1, p2, p3, col, thick * scale);
        }
    };

    switch (icon) {
        case IconType::Play: {
            drawTriangle(dl,
                xform(ImVec2(c.x - 3.5f, c.y - 6.5f)),
                xform(ImVec2(c.x - 3.5f, c.y + 6.5f)),
                xform(ImVec2(c.x + 6.5f, c.y)),
                fg
            );
            break;
        }
        case IconType::Pause: {
            drawTransformedRect(ImVec2(c.x - 5.5f, c.y - 6.0f), ImVec2(c.x - 2.0f, c.y + 6.0f), fg, 1.2f);
            drawTransformedRect(ImVec2(c.x + 2.0f, c.y - 6.0f), ImVec2(c.x + 5.5f, c.y + 6.0f), fg, 1.2f);
            break;
        }
        case IconType::Prev: {
            drawTransformedRect(ImVec2(c.x - 6.5f, c.y - 5.5f), ImVec2(c.x - 4.5f, c.y + 5.5f), fg, 1.0f);
            drawTriangle(dl,
                xform(ImVec2(c.x + 5.5f, c.y - 5.5f)),
                xform(ImVec2(c.x + 5.5f, c.y + 5.5f)),
                xform(ImVec2(c.x - 2.0f, c.y)),
                fg
            );
            break;
        }
        case IconType::Next: {
            drawTriangle(dl,
                xform(ImVec2(c.x - 5.5f, c.y - 5.5f)),
                xform(ImVec2(c.x - 5.5f, c.y + 5.5f)),
                xform(ImVec2(c.x + 2.0f, c.y)),
                fg
            );
            drawTransformedRect(ImVec2(c.x + 4.5f, c.y - 5.5f), ImVec2(c.x + 6.5f, c.y + 5.5f), fg, 1.0f);
            break;
        }
        case IconType::Shuffle: {
            float shAnim = st.shuffleAnim;
            float shP = (shAnim > 0.001f) ? std::sin((1.0f - shAnim) * 3.14159265f) : 0.0f;
            float flex = shP * 1.5f;
            float dart = shP * 1.8f;

            // Две элегантно перекрещивающиеся линии с плавным тактильным изгибом при нажатии
            dl->AddLine(xform(ImVec2(c.x - 6.5f, c.y - 4.0f)), xform(ImVec2(c.x + 4.5f + dart, c.y + 4.0f + flex)), fg, 1.8f * scale);
            dl->AddLine(xform(ImVec2(c.x - 6.5f, c.y + 4.0f)), xform(ImVec2(c.x + 4.5f + dart, c.y - 4.0f - flex)), fg, 1.8f * scale);

            // Стрелки на концах перекрестий
            float topArrX = c.x + 4.5f + dart;
            float topArrY = c.y - 4.0f - flex;
            drawTriangle(dl,
                xform(ImVec2(topArrX - 3.2f, topArrY - 2.8f)),
                xform(ImVec2(topArrX + 2.4f, topArrY)),
                xform(ImVec2(topArrX - 3.2f, topArrY + 2.8f)),
                fg
            );

            float botArrX = c.x + 4.5f + dart;
            float botArrY = c.y + 4.0f + flex;
            drawTriangle(dl,
                xform(ImVec2(botArrX - 3.2f, botArrY - 2.8f)),
                xform(ImVec2(botArrX + 2.4f, botArrY)),
                xform(ImVec2(botArrX - 3.2f, botArrY + 2.8f)),
                fg
            );
            break;
        }
        case IconType::Repeat: {
            // Элегантная закруглённая контурная петля
            constexpr float halfW = 6.5f;
            constexpr float halfH = 4.5f;
            drawTransformedRectStroke(ImVec2(c.x - halfW, c.y - halfH),
                                      ImVec2(c.x + halfW, c.y + halfH), fg, 3.8f, 1.8f);

            // Анимация стрелочек внутри кнопки при нажатии (лаконичный импульсный сдвиг по циклу)
            float shift = 0.0f;
            float arrowScale = 1.0f;
            if (st.repeatAnim > 0.001f) {
                float p = 1.0f - st.repeatAnim;
                float impulse = std::sin(p * 3.14159265f);
                shift = impulse * 3.2f;
                arrowScale = 1.0f + impulse * 0.20f;
            }

            // Стрелка сверху, указывающая направо (по часовой стрелке)
            float topX = c.x + 4.0f + shift;
            float topY = c.y - halfH;
            drawTriangle(dl,
                xform(ImVec2(topX - 3.5f * arrowScale, topY - 3.0f * arrowScale)),
                xform(ImVec2(topX + 1.2f * arrowScale, topY)),
                xform(ImVec2(topX - 3.5f * arrowScale, topY + 3.0f * arrowScale)),
                fg
            );

            // Стрелка снизу, указывающая налево
            float botX = c.x - 4.0f - shift;
            float botY = c.y + halfH;
            drawTriangle(dl,
                xform(ImVec2(botX + 3.5f * arrowScale, botY - 3.0f * arrowScale)),
                xform(ImVec2(botX - 1.2f * arrowScale, botY)),
                xform(ImVec2(botX + 3.5f * arrowScale, botY + 3.0f * arrowScale)),
                fg
            );
            break;
        }
        case IconType::Volume:
        case IconType::Mute: {
            const float pulse = std::sin(st.muteAnim * 3.14159265f);
            auto point = [&](float x, float y) { return xform(ImVec2(c.x + x, c.y + y)); };
            const float left = -7.3f - pulse * 0.6f;
            dl->PathLineTo(point(left, -2.5f));
            dl->PathLineTo(point(left + 3.0f, -2.5f));
            dl->PathLineTo(point(left + 6.0f, -5.7f));
            dl->PathLineTo(point(left + 6.0f, 5.7f));
            dl->PathLineTo(point(left + 3.0f, 2.5f));
            dl->PathLineTo(point(left, 2.5f));
            dl->PathStroke(fg, ImDrawFlags_Closed, 1.6f * scale);

            if (icon == IconType::Mute) {
                dl->AddLine(point(2.4f, -2.3f), point(7.0f, 2.3f), fg, 1.6f * scale);
                dl->AddLine(point(7.0f, -2.3f), point(2.4f, 2.3f), fg, 1.6f * scale);
            } else {
                if (extraVal > 0.01f)
                    dl->AddBezierQuadratic(point(1.7f, -2.8f), point(4.0f, 0), point(1.7f, 2.8f), fg, 1.6f * scale);
                if (extraVal > 0.40f)
                    dl->AddBezierQuadratic(point(4.5f, -5.4f), point(9.0f, 0), point(4.5f, 5.4f), fg, 1.6f * scale);
            }
            break;
        }
        case IconType::Dice: {
            drawTransformedRectStroke(ImVec2(c.x - 7.0f, c.y - 7.0f), ImVec2(c.x + 7.0f, c.y + 7.0f), fg, 3.0f, 1.8f);

            // Определение грани кости (при подбрасывании грани динамично сменяются в воздухе)
            int pipFace = 5;
            if (st.diceToss > 0.001f) {
                float p = 1.0f - st.diceToss;
                if (p < 0.82f) {
                    int phase = static_cast<int>(p * 18.0f) % 4;
                    if (phase == 0) pipFace = 2;
                    else if (phase == 1) pipFace = 4;
                    else if (phase == 2) pipFace = 3;
                    else pipFace = 6;
                }
            }

            auto drawDot = [&](float dx, float dy) {
                dl->AddCircleFilled(xform(ImVec2(c.x + dx, c.y + dy)), 1.35f * scale, fg);
            };

            if (pipFace == 1 || pipFace == 3 || pipFace == 5) {
                drawDot(0.0f, 0.0f);
            }
            if (pipFace >= 2) {
                drawDot( 3.2f, -3.2f);
                drawDot(-3.2f,  3.2f);
            }
            if (pipFace >= 4) {
                drawDot(-3.2f, -3.2f);
                drawDot( 3.2f,  3.2f);
            }
            if (pipFace == 6) {
                drawDot(-3.2f,  0.0f);
                drawDot( 3.2f,  0.0f);
            }
            break;
        }
        case IconType::Lyrics: {
            drawTransformedRectStroke(ImVec2(c.x - 6.5f, c.y - 7.0f), ImVec2(c.x + 6.5f, c.y + 7.0f), fg, 2.2f, 1.6f);
            dl->AddLine(xform(ImVec2(c.x - 3.5f, c.y - 3.2f)), xform(ImVec2(c.x + 3.5f, c.y - 3.2f)), fg, 1.6f * scale);
            dl->AddLine(xform(ImVec2(c.x - 3.5f, c.y + 0.0f)), xform(ImVec2(c.x + 2.0f, c.y + 0.0f)), fg, 1.6f * scale);
            dl->AddLine(xform(ImVec2(c.x - 3.5f, c.y + 3.2f)), xform(ImVec2(c.x + 3.5f, c.y + 3.2f)), fg, 1.6f * scale);
            break;
        }
        case IconType::Settings: {
            float rOuter = 5.2f;
            float rInner = 2.4f;
            dl->AddCircle(c, rOuter * scale, fg, 20, 1.6f * scale);
            dl->AddCircleFilled(c, rInner * scale, ImColor(ImVec4(accent.x, accent.y, accent.z, (activeState ? 0.95f : 0.35f) * alpha)), 16);

            for (int k = 0; k < 6; ++k) {
                float toothAngle = k * (3.14159265f / 3.0f);
                float ct = std::cos(toothAngle);
                float stA = std::sin(toothAngle);
                ImVec2 tBase(c.x + ct * (rOuter - 0.5f), c.y + stA * (rOuter - 0.5f));
                ImVec2 tTip (c.x + ct * (rOuter + 2.6f), c.y + stA * (rOuter + 2.6f));
                dl->AddLine(xform(tBase), xform(tTip), fg, 2.4f * scale);
            }
            break;
        }
        case IconType::Expand: {
            // Two diagonal arrows spreading outward: step-back / shelf overview.
            const float spread = 0.9f * st.hover - 0.45f * st.press +
                1.1f * std::sin(st.clickBounce * 3.14159265f);
            const float reach = 5.9f + spread;
            const float inner = 1.1f;
            const float wing = 4.1f;
            auto p = [&](float x, float y) { return xform(ImVec2(c.x + x, c.y + y)); };
            // Up-right arrow.
            dl->AddLine(p(inner, -inner), p(reach, -reach), fg, 1.7f * scale);
            dl->AddLine(p(reach, -reach), p(reach - wing, -reach), fg, 1.7f * scale);
            dl->AddLine(p(reach, -reach), p(reach, -reach + wing), fg, 1.7f * scale);
            // Down-left arrow.
            dl->AddLine(p(-inner, inner), p(-reach, reach), fg, 1.7f * scale);
            dl->AddLine(p(-reach, reach), p(-reach + wing, reach), fg, 1.7f * scale);
            dl->AddLine(p(-reach, reach), p(-reach, reach - wing), fg, 1.7f * scale);
            break;
        }
        case IconType::Minimize: {
            dl->AddLine(xform(ImVec2(c.x - 5.5f, c.y + 1.0f)), xform(ImVec2(c.x + 5.5f, c.y + 1.0f)), fg, 1.8f * scale);
            break;
        }
        case IconType::Maximize: {
            drawTransformedRectStroke(ImVec2(c.x - 5.0f, c.y - 5.0f), ImVec2(c.x + 5.0f, c.y + 5.0f), fg, 1.5f, 1.6f);
            break;
        }
        case IconType::Restore: {
            drawTransformedRectStroke(ImVec2(c.x - 3.0f, c.y - 5.5f), ImVec2(c.x + 5.5f, c.y + 3.0f), fg, 1.2f, 1.5f);
            drawTransformedRectStroke(ImVec2(c.x - 5.5f, c.y - 3.0f), ImVec2(c.x + 3.0f, c.y + 5.5f), fg, 1.2f, 1.5f);
            break;
        }
        case IconType::Refresh: {
            constexpr float radius = 5.2f;
            for (int step = 0; step <= 16; ++step) {
                const float angle = 1.04f + static_cast<float>(step) * (5.24f / 16.0f);
                dl->PathLineTo(xform(ImVec2(c.x + radius * std::cos(angle),
                                           c.y + radius * std::sin(angle))));
            }
            dl->PathStroke(fg, 0, 1.6f * scale);
            dl->PathLineTo(xform(ImVec2(c.x + 5.2f, c.y - 4.2f)));
            dl->PathLineTo(xform(ImVec2(c.x + 5.2f, c.y)));
            dl->PathLineTo(xform(ImVec2(c.x + 0.8f, c.y)));
            dl->PathStroke(fg, 0, 1.6f * scale);
            break;
        }
        case IconType::Reconcile: {
            // Полная сверка: галочка в окружности.
            dl->AddCircle(c, 5.8f * scale, fg, 20, 1.5f * scale);
            dl->AddLine(xform(ImVec2(c.x - 2.7f, c.y + 0.1f)),
                        xform(ImVec2(c.x - 0.6f, c.y + 2.2f)), fg, 1.7f * scale);
            dl->AddLine(xform(ImVec2(c.x - 0.6f, c.y + 2.2f)),
                        xform(ImVec2(c.x + 3.3f, c.y - 2.0f)), fg, 1.7f * scale);
            break;
        }
        case IconType::Stop: {
            drawTransformedRect(ImVec2(c.x - 3.8f, c.y - 3.8f),
                                ImVec2(c.x + 3.8f, c.y + 3.8f), fg, 1.6f * scale);
            break;
        }
        case IconType::CloseWin: {
            dl->AddLine(xform(ImVec2(c.x - 5.0f, c.y - 5.0f)), xform(ImVec2(c.x + 5.0f, c.y + 5.0f)), fg, 1.8f * scale);
            dl->AddLine(xform(ImVec2(c.x + 5.0f, c.y - 5.0f)), xform(ImVec2(c.x - 5.0f, c.y + 5.0f)), fg, 1.8f * scale);
            break;
        }
    }

    return pressed;
}

bool RefreshLyricsButton(const char* idStr, ImVec2 size, const ImVec4& accent, float alpha, float lightSurface, bool allowPress, const RefreshButtonVisual& visual) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems) return false;

    const ImGuiID id = window->GetID(idStr);
    const ImVec2 pos = window->DC.CursorPos;
    const ImRect bb(pos, ImVec2(pos.x + size.x, pos.y + size.y));
    ImGui::ItemSize(size, 0.0f);
    if (!ImGui::ItemAdd(bb, id)) return false;

    bool hovered = false;
    bool held = false;
    bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
    if (!allowPress) {
        pressed = false;
        held = false;
    }

    const float dt = g_controlAnimation.dt;
    ButtonAnimState& st = s_btnAnimMap[id];
    st.hover = Animation::follow(st.hover, hovered ? 1.0f : 0.0f, g_controlAnimation.hoverWeight, 0.001f);
    st.press = Animation::follow(st.press, held ? 1.0f : 0.0f, g_controlAnimation.pressWeight, 0.001f);
    st.clickBounce = std::max(0.0f, st.clickBounce - 13.0f * dt);
    if (pressed) st.clickBounce = 1.0f;

    ImDrawList* dl = window->DrawList;
    ImVec2 c(std::floor((bb.Min.x + bb.Max.x) * 0.5f), std::floor((bb.Min.y + bb.Max.y) * 0.5f));

    const float bounce = std::sin(st.clickBounce * 3.14159265f) * 0.035f;
    const float scale = 1.0f + st.hover * 0.045f - st.press * 0.06f + bounce;
    const float morph = std::clamp(visual.morph, 0.0f, 1.0f);
    const float colorMix = std::clamp(visual.colorMix, 0.0f, 1.0f);

    if (st.hover > 0.01f || colorMix > 0.01f) {
        const float glowR = (size.y * 0.5f) * (1.0f + st.hover * 0.20f + colorMix * 0.08f);
        const float glowAlpha = 0.14f * st.hover + 0.10f * colorMix;
        const ImVec4 glowColor = ImLerp(ImVec4(accent.x, accent.y, accent.z, glowAlpha * alpha),
                                        ImVec4(visual.resultColor.x * 1.08f, visual.resultColor.y * 1.08f,
                                               visual.resultColor.z * 1.08f, glowAlpha * alpha),
                                        colorMix);
        dl->AddCircleFilled(c, glowR, ImColor(glowColor), 24);
    }

    const ImVec2 curMin(c.x - size.x * 0.5f * scale, c.y - size.y * 0.5f * scale);
    const ImVec2 curMax(c.x + size.x * 0.5f * scale, c.y + size.y * 0.5f * scale);
    const float bgAlpha = held ? 0.32f : (hovered ? 0.22f : 0.08f * st.hover);
    const ImVec4 bg = ImLerp(ImVec4(1, 1, 1, bgAlpha * alpha),
                             ImVec4(0.10f, 0.13f, 0.18f, bgAlpha * alpha), lightSurface);
    if (bgAlpha > 0.005f) {
        dl->AddRectFilled(curMin, curMax, ImColor(bg), size.y * 0.42f * scale);
    }

    const ImU32 baseFg = ImColor(ImLerp(ImVec4(0.92f, 0.94f, 0.98f, (0.80f + 0.20f * st.hover) * alpha),
                                        ImVec4(0.12f, 0.15f, 0.21f, alpha), lightSurface));
    const ImVec4 baseFgVec = ImGui::ColorConvertU32ToFloat4(baseFg);
    const ImVec4 resultFg(visual.resultColor.x, visual.resultColor.y, visual.resultColor.z,
                          visual.resultColor.w * alpha);
    const ImU32 fg = ImColor(ImLerp(baseFgVec, resultFg, colorMix));

    const float totalScale = scale * visual.iconScale;
    const float angle = visual.rotation;
    const float cosA = std::cos(angle);
    const float sinA = std::sin(angle);
    const auto xform = [&](const ImVec2& p) -> ImVec2 {
        const float dx = (p.x - c.x) * totalScale;
        const float dy = (p.y - c.y) * totalScale;
        return ImVec2(c.x + dx * cosA - dy * sinA, c.y + dx * sinA + dy * cosA);
    };

    constexpr int kSamples = 17;
    ImVec2 refreshA[kSamples];
    ImVec2 refreshB[kSamples];
    ImVec2 targetA[kSamples];
    ImVec2 targetB[kSamples];

    for (int i = 0; i < kSamples; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSamples - 1);
        const float a = 1.04f + t * 5.24f;
        refreshA[i] = ImVec2(c.x + 5.2f * std::cos(a), c.y + 5.2f * std::sin(a));

        if (i <= 8) {
            const float u = static_cast<float>(i) / 8.0f;
            refreshB[i] = ImVec2(c.x + 5.2f, c.y + (-4.2f) + u * 4.2f);
        } else {
            const float u = static_cast<float>(i - 8) / 8.0f;
            refreshB[i] = ImVec2(c.x + 5.2f + u * (-4.4f), c.y);
        }
    }

    ImVec2 a0(-5.0f, 0.0f), a1(-1.6f, 3.4f);
    ImVec2 b0(-1.6f, 3.4f), b1(5.0f, -3.8f);
    if (visual.resultKind == 2) {
        a0 = ImVec2(-3.6f, -3.6f); a1 = ImVec2(3.6f, 3.6f);
        b0 = ImVec2(3.6f, -3.6f); b1 = ImVec2(-3.6f, 3.6f);
    } else if (visual.resultKind == 3) {
        a0 = ImVec2(0.0f, -4.4f); a1 = ImVec2(0.0f, 1.3f);
        b0 = ImVec2(0.0f, 4.15f); b1 = ImVec2(0.0f, 3.55f);
    }

    for (int i = 0; i < kSamples; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSamples - 1);
        targetA[i] = ImVec2(c.x + a0.x + (a1.x - a0.x) * t, c.y + a0.y + (a1.y - a0.y) * t);
        targetB[i] = ImVec2(c.x + b0.x + (b1.x - b0.x) * t, c.y + b0.y + (b1.y - b0.y) * t);
    }

    const float morphEase = Animation::smoothStep(morph);
    const float baseThickness = 1.6f + 0.18f * morphEase;
    const float dotThickness = visual.resultKind == 3
        ? baseThickness + 1.15f * Animation::smoothStep(std::clamp((morph - 0.45f) / 0.45f, 0.0f, 1.0f))
        : baseThickness;

    for (int i = 0; i < kSamples; ++i) {
        dl->PathLineTo(xform(ImVec2(refreshA[i].x + (targetA[i].x - refreshA[i].x) * morphEase,
                                    refreshA[i].y + (targetA[i].y - refreshA[i].y) * morphEase)));
    }
    dl->PathStroke(fg, 0, baseThickness * totalScale);

    for (int i = 0; i < kSamples; ++i) {
        dl->PathLineTo(xform(ImVec2(refreshB[i].x + (targetB[i].x - refreshB[i].x) * morphEase,
                                    refreshB[i].y + (targetB[i].y - refreshB[i].y) * morphEase)));
    }
    dl->PathStroke(fg, 0, dotThickness * totalScale);

    return pressed;
}

int findTrackByYmId(const std::string& ymId) {
    const auto found = g_yandexTrackIndices.find(ymId);
    return found == g_yandexTrackIndices.end() ? -1 : found->second;
}


// Единый спокойный материал для всех панелей: лёгкое полупрозрачное стекло,
// без тяжёлых теней и многослойных обводок.
ImVec4 CalmGlassSurface(float light, float opacity, bool modal) {
    ImVec4 c = ImLerp(ImVec4(0.055f, 0.063f, 0.094f, modal ? 0.74f : 0.38f),
                      ImVec4(0.961f, 0.965f, 0.973f, modal ? 0.70f : 0.40f), light);
    c.w *= opacity;
    return c;
}

ImVec4 CalmGlassBorder(float light, float opacity) {
    ImVec4 c = ImLerp(ImVec4(1.0f, 1.0f, 1.0f, 0.08f),
                      ImVec4(0.10f, 0.12f, 0.16f, 0.08f), light);
    c.w *= opacity;
    return c;
}

ImVec4 GlassOverlaySurface(float light, const glm::vec3& accent) {
    const ImVec4 dark(accent.r * 0.05f + 0.06f, accent.g * 0.05f + 0.07f, accent.b * 0.05f + 0.09f, 0.80f);
    const ImVec4 bright(accent.r * 0.05f + 0.82f, accent.g * 0.05f + 0.83f, accent.b * 0.05f + 0.85f, 0.80f);
    return ImLerp(dark, bright, light);
}

ImVec4 SettingsGlassSurface(float light, const glm::vec3& accent) {
    constexpr float kAccentTint = 0.015f;
    const ImVec4 dark(0.082f + accent.r * kAccentTint, 0.082f + accent.g * kAccentTint,
                      0.082f + accent.b * kAccentTint, 0.95f);
    const ImVec4 bright(0.865f + accent.r * kAccentTint, 0.865f + accent.g * kAccentTint,
                        0.865f + accent.b * kAccentTint, 0.90f);
    return ImLerp(dark, bright, light);
}

ImVec4 MatteSurface(float light, float opacity) {
    ImVec4 c = ImLerp(ImVec4(0.064f, 0.073f, 0.094f, 1.0f),
                      ImVec4(0.935f, 0.942f, 0.952f, 1.0f), light);
    c.w *= opacity;
    return c;
}

ImVec4 CalmGlassField(float light, float opacity) {
    ImVec4 c = ImLerp(ImVec4(1.0f, 1.0f, 1.0f, 0.055f),
                      ImVec4(0.12f, 0.15f, 0.20f, 0.045f), light);
    c.w *= opacity;
    return c;
}

ImVec4 AccountStatusColor(int state, float light) {
    if (state == 2) {
        return ImLerp(ImVec4(0.46f, 0.92f, 0.62f, 1.0f), ImVec4(0.08f, 0.48f, 0.26f, 1.0f), light);
    }
    if (state == 1) {
        return ImLerp(ImVec4(1.0f, 0.78f, 0.36f, 1.0f), ImVec4(0.66f, 0.38f, 0.05f, 1.0f), light);
    }
    return ImLerp(ImVec4(1.0f, 0.48f, 0.54f, 1.0f), ImVec4(0.72f, 0.16f, 0.22f, 1.0f), light);
}

void DrawAccountStatusLine(const char* text, int state, float light, ImFont* fontOverride, float scale) {
    ImFont* font = fontOverride ? fontOverride : (g_fontMain ? g_fontMain : ImGui::GetFont());
    ImGui::PushFont(font);
    const ImVec2 textSize = ImGui::CalcTextSize(text);
    const float lineHeight = ImGui::GetTextLineHeight();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2((11.0f + 1.0f * scale) + textSize.x, lineHeight));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec4 color = AccountStatusColor(state, light);
    const ImVec4 textColor = ImLerp(ImVec4(0.69f, 0.73f, 0.79f, 1.0f), ImVec4(0.36f, 0.40f, 0.47f, 1.0f), light);
    dl->AddCircleFilled(ImVec2(pos.x + 4.0f * scale, pos.y + lineHeight * 0.5f), 3.2f * scale, ImColor(color), 16);
    dl->AddText(font, font->FontSize, ImVec2(pos.x + 11.0f * scale, pos.y), ImColor(textColor), text);
    ImGui::PopFont();
}

void DrawPanelDepth(ImVec2 min, ImVec2 max, float rounding, float light, float opacity,
                           bool joinedAtTop) {
    if (opacity <= 0.01f || max.x - min.x < 12.0f || max.y - min.y < 12.0f) return;

    const ImDrawFlags corners = joinedAtTop ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersAll;
    ImDrawList* panel = ImGui::GetWindowDrawList();
    // Одна едва заметная рамка; никаких теней, градиентов и внутренних полос.
    panel->PushClipRect(ImVec2(min.x, min.y + (joinedAtTop ? 1.0f : 0.0f)), max, false);
    panel->AddRect(ImVec2(min.x + 0.5f, min.y + 0.5f),
                   ImVec2(max.x - 0.5f, max.y - 0.5f),
                   ImColor(CalmGlassBorder(light, opacity)),
                   rounding, corners, 1.0f);
    panel->PopClipRect();
}

void DrawWindowMaterial(float light, float opacity) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImRect bounds = window->Rect();
    DrawPanelDepth(bounds.Min, bounds.Max, window->WindowRounding, light, opacity);
}


bool DrawSearchSourceToggle(SearchSource& source, const ImVec4& accent, float itemH, float lightSurface) {
    bool changed = false;
    const float toggleScale = std::clamp(itemH / 30.0f, 1.0f, 1.25f);
    const float segmentWidth = kSearchSegmentWidth * toggleScale;
    const float totalW = kSearchToggleWidth * toggleScale;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImGui::PushID("##SearchSourceToggleWidget");
    bool clicked = ImGui::InvisibleButton("##ToggleBtn", ImVec2(totalW, itemH));
    bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();

    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }

    if (clicked) {
        const float localX = ImGui::GetIO().MousePos.x - p.x;
        const int index = std::clamp(static_cast<int>(localX / segmentWidth), 0, 3);
        const auto next = static_cast<SearchSource>(index);
        changed = source != next;
        source = next;
    }

    static float s_toggleAnim = 0.0f;
    const float targetAnim = static_cast<float>(source);
    s_toggleAnim = Animation::follow(s_toggleAnim, targetAnim, g_controlAnimation.toggleWeight);

    const float rounding = 12.0f * toggleScale;
    const ImVec2 pMax(p.x + totalW, p.y + itemH);
    const ImVec4 border = CalmGlassBorder(lightSurface);
    dl->AddRectFilled(p, pMax, ImColor(CalmGlassField(lightSurface)), rounding);
    const float thumbX = p.x + s_toggleAnim * segmentWidth;
    const ImVec4 thumbColor = ImLerp(ImLerp(ToggleTrackColor(0.0f), accent, 0.32f),
                                     ImVec4(accent.x, accent.y, accent.z, 0.24f), lightSurface);
    dl->AddRectFilled(ImVec2(thumbX, p.y), ImVec2(thumbX + segmentWidth, pMax.y), ImColor(thumbColor), rounding);
    dl->AddRect(p, pMax, ImColor(border), rounding);

    ImFont* font = g_boldInterfaceFont ? g_fontLibraryToggleBold : g_fontLibraryToggle;
    if (!font) font = ImGui::GetFont();
    const float fontSize = font->FontSize;
    // Share one baseline so descenders do not shift an entire label.
    const ImFontGlyph* cap = font->FindGlyphNoFallback(0x041B); // Л
    const float capCenter = cap ? (cap->Y0 + cap->Y1) * 0.5f : fontSize * 0.5f;
    const float textY = std::round(p.y + itemH * 0.5f - capCenter);
    const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
    const auto drawLabel = [&](const char* label, float centerX) {
        float inkLeft = FLT_MAX;
        float inkRight = -FLT_MAX;
        float advance = 0.0f;
        for (const char* ch = label; *ch;) {
            unsigned int codepoint = 0;
            ch += ImTextCharFromUtf8(&codepoint, ch, nullptr);
            const ImFontGlyph* glyph = font->FindGlyph(static_cast<ImWchar>(codepoint));
            if (!glyph) continue;
            if (glyph->Visible) {
                inkLeft = std::min(inkLeft, advance + glyph->X0);
                inkRight = std::max(inkRight, advance + glyph->X1);
            }
            advance += glyph->AdvanceX;
        }
        const float inkCenterX = (inkLeft <= inkRight ? inkLeft + inkRight : advance) * 0.5f;
        const ImVec2 pos(std::round(centerX - inkCenterX), textY);
        dl->AddText(font, fontSize, pos, ink, label);
    };
    drawLabel("На полке", p.x + segmentWidth * 0.5f);
    drawLabel("Яндекс", p.x + segmentWidth * 1.5f);
    drawLabel("SoundCloud", p.x + segmentWidth * 2.5f);
    drawLabel("VK", p.x + segmentWidth * 3.5f);

    return changed;
}


// ------------------ РАЗМЫТИЕ ФОНА ПОД СТЕКЛЯННЫМИ ПОВЕРХНОСТЯМИ ------------------
// Дешёвый frosted-glass blur: захватываем уже нарисованный фон (3D + UI)
// в текстуру, несколько раз уменьшаем и возвращаем обратно с GL_LINEAR.
// Такой подход не требует отдельного шейдера и хорошо смотрится на тёмной теме.

ScreenBlur g_screenBlur;

void DrawFrostedBackdropSurface(ImDrawList& draw, const ImVec2& pMin, const ImVec2& pMax,
                                       float rounding, ImDrawFlags flags, const ImVec4& surface,
                                       float imageAlpha, int fbWidth, int fbHeight, bool captureBackdrop) {
    const ImVec2 viewport = ImGui::GetIO().DisplaySize;
    if (viewport.x > 0.0f && viewport.y > 0.0f && imageAlpha > 0.001f &&
        g_screenBlur.ensure(fbWidth, fbHeight)) {
        const ImVec2 uvMin(pMin.x / viewport.x, 1.0f - pMin.y / viewport.y);
        const ImVec2 uvMax(pMax.x / viewport.x, 1.0f - pMax.y / viewport.y);
        if (captureBackdrop) {
            draw.AddCallback([](const ImDrawList*, const ImDrawCmd*) {
                g_screenBlur.capture();
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
            }, nullptr);
            draw.AddCallback(ImDrawCallback_ResetRenderState, nullptr);
        }
        draw.AddImageRounded((ImTextureID)(intptr_t)g_screenBlur.smallTex[0], pMin, pMax, uvMin, uvMax,
                             ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, imageAlpha)), rounding, flags);
    }
    draw.AddRectFilled(pMin, pMax, ImGui::GetColorU32(surface), rounding, flags);
}

// Матовое стекло для выпадающих панелей: размываем уже нарисованный фон и кладём сверху тонировку.
void DrawFrostedBackdrop(ImDrawList& draw, const ImVec2& pMin, const ImVec2& pMax,
                                float rounding, ImDrawFlags flags, float light, const glm::vec3& accent,
                                int fbWidth, int fbHeight) {
    DrawFrostedBackdropSurface(draw, pMin, pMax, rounding, flags, GlassOverlaySurface(light, accent),
                               1.0f, fbWidth, fbHeight);
}


bool RoundedMenuItem(const char* label, const glm::vec3& accent, const bool* check) {
    const ImVec2 textSize = ImGui::CalcTextSize(label);
    const ImVec2 rowSize(std::max(ImGui::GetContentRegionAvail().x, textSize.x + kContextRowPadX * 2.0f + (check ? 20.0f : 0.0f)),
                         textSize.y + kContextRowPadY * 2.0f);
    const ImVec4 clear(0, 0, 0, 0);
    ImGui::PushStyleColor(ImGuiCol_Header, clear);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, clear);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, clear);
    ImGui::PushStyleColor(ImGuiCol_Text, clear);
    const bool pressed = ImGui::Selectable(label, false, ImGuiSelectableFlags_NoPadWithHalfSpacing, rowSize);
    ImGui::PopStyleColor(4);

    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool active = ImGui::IsItemActive();
    if (active || ImGui::IsItemHovered()) {
        dl->AddRectFilled(min, max, ImColor(accent.r, accent.g, accent.b, active ? 0.28f : 0.17f), 7.0f);
    }
    const ImVec2 textPos(std::round(min.x + kContextRowPadX), std::round((min.y + max.y - textSize.y) * 0.5f));
    const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
    dl->AddText(textPos, ink, label);
    if (check && *check) {
        const float x = max.x - kContextRowPadX - 10.0f;
        const float y = (min.y + max.y) * 0.5f;
        dl->PathLineTo(ImVec2(x, y));
        dl->PathLineTo(ImVec2(x + 3.0f, y + 3.0f));
        dl->PathLineTo(ImVec2(x + 9.0f, y - 3.0f));
        dl->PathStroke(ink, 0, 1.6f);
    }
    return pressed;
}
