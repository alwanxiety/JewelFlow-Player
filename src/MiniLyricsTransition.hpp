#pragma once

#include <algorithm>
#include <cmath>

namespace MiniLyricsTransition {

inline constexpr float kAppearMarginPx = 8.0f;
inline constexpr float kNormalFadeSeconds = 0.126f;

inline bool spaceEnough(float availableWidth, float columnWidth, float appearMargin, bool active) {
    return availableWidth >= columnWidth + (active ? 0.0f : appearMargin);
}

inline float hideDuration(float normalDuration, float margin, float availableWidthRate,
                          bool actualHasSpace) {
    if (!actualHasSpace || margin <= 0.0f) return 0.0f;
    if (availableWidthRate < -0.001f) {
        const float timeToClip = margin / -availableWidthRate;
        if (timeToClip <= 0.02f) return 0.0f;
        return std::clamp(std::min(normalDuration, timeToClip * 0.85f), 0.02f, normalDuration);
    }
    return normalDuration;
}

inline float advanceVisibility(float current, bool show, float dt, float appearDuration,
                               float hideDurationSeconds) {
    current = std::clamp(current, 0.0f, 1.0f);
    if (show) {
        if (current >= 1.0f) return 1.0f;
        return std::clamp(current + dt / std::max(appearDuration, 0.001f), 0.0f, 1.0f);
    }
    if (hideDurationSeconds <= 0.001f) return 0.0f;
    return std::clamp(current - dt / hideDurationSeconds, 0.0f, 1.0f);
}

inline float sideAlpha(float progress) {
    const float p = std::clamp(progress, 0.0f, 1.0f);
    return p * p * (3.0f - 2.0f * p);
}

} // namespace MiniLyricsTransition
