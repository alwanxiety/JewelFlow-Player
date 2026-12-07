#pragma once

#include <algorithm>
#include <cmath>

namespace Animation {

inline float smoothStep(float progress) {
    return progress * progress * (3.0f - 2.0f * progress);
}

// Zero velocity and acceleration at both ends of a 3D transition.
inline float smootherStep(float progress) {
    return progress * progress * progress * (progress * (progress * 6.0f - 15.0f) + 10.0f);
}

inline float advance(float progress, float target, float step) {
    return progress < target
        ? std::min(progress + step, target)
        : std::max(progress - step, target);
}

inline float followWeight(float rate, float dt) {
    return 1.0f - std::exp(-rate * dt);
}

inline float follow(float value, float target, float weight, float tolerance = 0.001f) {
    if (value == target) return target;
    const float next = value + (target - value) * weight;
    return std::abs(target - next) <= tolerance ? target : next;
}

}
