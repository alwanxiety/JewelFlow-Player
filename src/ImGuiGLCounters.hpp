#pragma once
#include <cstddef>

struct ImGuiGLCountersStats {
    unsigned drawCalls = 0;
    unsigned triangles = 0;
    unsigned textureBinds = 0;
    unsigned textureBindSkips = 0;
    unsigned bufferUploads = 0;
};

namespace ImGuiGLCounters {
inline ImGuiGLCountersStats last{};
} // namespace ImGuiGLCounters
