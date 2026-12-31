#pragma once

#include <algorithm>
#include <cmath>
#include <limits>

namespace Animation {

inline float smoothStep(float a) {
    a = std::clamp(a, 0.0f, 1.0f);
    return a * a * (3.0f - 2.0f * a);
}

inline float smootherStep(float a) {
    a = std::clamp(a, 0.0f, 1.0f);
    return a * a * a * (a * (a * 6.0f - 15.0f) + 10.0f);
}

inline float advance(float progress, float target, float step) {
    if (progress == target) return target;
    const double next = static_cast<double>(progress) +
        (target > progress ? std::abs(static_cast<double>(step))
                           : -std::abs(static_cast<double>(step)));
    const float rounded = static_cast<float>(next);
    // When the step is smaller than float precision, never leave the value
    // parked below the target: finish directly instead of animating forever.
    if (rounded == progress || (target > progress ? next >= target : next <= target))
        return target;
    return rounded;
}

inline float followWeight(float rate, float dt) {
    if (!(rate > 0.0f) || !(dt > 0.0f)) return 0.0f;
    return static_cast<float>(std::clamp(1.0 - std::exp(-static_cast<double>(rate) * static_cast<double>(dt)), 0.0, 1.0));
}

inline float follow(float value, float target, float weight, float tolerance = 0.001f) {
    if (value == target) return target;
    if (!std::isfinite(value) || !std::isfinite(target)) return target;
    weight = std::clamp(weight, 0.0f, 1.0f);
    if (weight <= 0.0f) return value;
    if (weight >= 1.0f) return target;

    const double next = static_cast<double>(value) +
        (static_cast<double>(target) - value) * weight;
    const float rounded = static_cast<float>(next);
    const double remaining = std::abs(static_cast<double>(target) -
                                      static_cast<double>(rounded));
    if (rounded == target || remaining <= static_cast<double>(tolerance))
        return target;
    if (rounded == value) {
        // At large coordinates the increment may be below one float ULP even
        // though the remaining distance is visible. Step one ULP toward the
        // target so looping state always makes progress; snap only when the
        // remaining distance is on the order of the local ULP.
        const float ulp = std::max(std::abs(std::nextafter(value, target) - value),
                                   std::numeric_limits<float>::epsilon());
        if (remaining <= static_cast<double>(ulp) * 64.0) return target;
        return std::nextafter(value, target);
    }
    return rounded;
}

} // namespace Animation
