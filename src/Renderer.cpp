#include "Renderer.hpp"
#include "Animation.hpp"
#include "RenderProfiler.hpp"
#include "CoverTextureCache.hpp"
#include "PlaybackLogic.hpp"
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <cmath>
#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

extern int findVisibleSlot(int trackIndex);

struct Vertex {
    glm::vec3 pos;
    glm::vec3 norm;
    glm::vec2 uv;
};

static constexpr float kBoxW = 1.48f;
static constexpr float kBoxH = 1.34f;
static constexpr float kBoxD = 0.078f;
static constexpr float kSpacing = 0.21f;
static constexpr float kStartX = -1.20f;
static constexpr float kCos45 = 0.70710678f;

static constexpr glm::vec3 kInspectCenter{0.0f, 0.07f, 1.05f};
static constexpr float kInspectTargetScale = 0.95f;

// Experimental MSAA optimizations, independent A/B switches.
static constexpr bool kUseMsaaInvalidateFramebuffer = true;
static constexpr bool kUseMsaaDepth24NoStencil = true;

static InvalidateFramebufferProc loadInvalidateFramebufferProc() {
    if (!kUseMsaaInvalidateFramebuffer) return nullptr;
    bool supported = false;
    if (GLVersion.major > 4 || (GLVersion.major == 4 && GLVersion.minor >= 3)) {
        supported = true;
    } else if (GLVersion.major >= 3) {
        GLint extensionCount = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &extensionCount);
        for (GLint i = 0; i < extensionCount; ++i) {
            const char* extension = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)));
            if (extension && std::strcmp(extension, "GL_ARB_invalidate_subdata") == 0) {
                supported = true;
                break;
            }
        }
    }
    if (!supported) return nullptr;
    return reinterpret_cast<InvalidateFramebufferProc>(glfwGetProcAddress("glInvalidateFramebuffer"));
}

static const char* kBgVS = R"(
#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
out vec2 vUV;
void main() {
    vUV = aUV;
    gl_Position = vec4(aPos, 0.999, 1.0);
}
)";

static const char* kBgFS = R"(
#version 330 core
out vec4 FragColor;
in vec2 vUV;

uniform vec3 uAccent;
uniform vec3 uPrevAccent;
uniform float uTransitionProg;
uniform vec2 uOrigin;
uniform float uAspect;
uniform vec2 uGlowCenter;
uniform float uThemeProgress;

void main() {
    // Базовый студийный градиент фона
    vec3 topCol = vec3(0.068, 0.075, 0.098);
    vec3 botCol = vec3(0.032, 0.036, 0.048);
    vec3 baseCol = mix(botCol, topCol, smoothstep(0.0, 1.0, vUV.y));

    // Результирующий акцентный цвет в данной точке сцены (быстрый путь в покое)
    vec3 localAccent = uAccent;
    if (uTransitionProg < 0.999) {
        vec2 dOrigin = (vUV - uOrigin) * vec2(uAspect, 1.0);
        float dist = length(dOrigin);
        float p = clamp(uTransitionProg, 0.0, 1.0);
        float ease = p * p * (3.0 - 2.0 * p);
        float waveRadius = mix(-0.20, 2.30, ease);
        float fillAlpha = (1.0 - smoothstep(waveRadius - 0.55, waveRadius + 0.12, dist)) * smoothstep(0.0, 0.12, p);
        float crestDist = abs(dist - (waveRadius - 0.12));
        float crest = exp(-crestDist * crestDist * 16.0) * (1.0 - ease) * smoothstep(0.0, 0.15, p) * 0.32;
        localAccent = mix(uPrevAccent, uAccent, fillAlpha) + uAccent * crest;
    }

    // 1. Центральное объёмное свечение (мягко дышащее со временем, вычислено на CPU)
    vec2 dVec = (vUV - uGlowCenter) * vec2(1.5, 1.0);
    float d2 = dot(dVec, dVec);
    float glow = clamp(1.0 - d2 * 1.6, 0.0, 1.0);
    float horizon = 0.235;
    vec3 shelfBase = vec3(0.22, 0.25, 0.32);
    vec3 floorBase = vec3(0.022, 0.025, 0.035);
    float themeFill = 0.0;
    if (uThemeProgress > 0.0) {
        // Normalize against the corner so the wave reaches every edge at any aspect ratio.
        vec2 aspectScale = vec2(uAspect, 1.0);
        float distance = length((vUV - 0.5) * aspectScale) / length(0.5 * aspectScale);
        float radius = mix(-0.14, 1.14, uThemeProgress);
        float fill = 1.0 - smoothstep(radius - 0.14, radius + 0.14, distance);
        themeFill = fill;
        float edge = smoothstep(0.12, 1.0, distance);
        vec3 pearl = mix(vec3(0.87, 0.855, 0.83), vec3(0.65, 0.665, 0.69), edge);
        baseCol = mix(baseCol, pearl, fill);
        shelfBase = mix(shelfBase, vec3(-0.24, -0.23, -0.21), fill);
        floorBase = mix(floorBase, pearl - vec3(0.035), fill);
    }
    // Both themes use the same cover glow, accent wave, shelf line and floor tint.
    vec3 col = baseCol + localAccent * (glow * glow * 0.18);
    // Tint the light surface with the same moving accent without clipping its bright channels.
    col = mix(col, mix(baseCol, clamp(localAccent, 0.0, 1.0), 0.22 + glow * glow * 0.20), themeFill);
    float shelfLine = smoothstep(0.004, 0.0, abs(vUV.y - horizon));
    col += (shelfBase + localAccent * 0.25) * shelfLine * 0.42;
    if (vUV.y < horizon) {
        float t = (horizon - vUV.y) / horizon;
        float tFade = clamp(1.0 - t * 1.5, 0.0, 1.0);
        vec3 reflCol = floorBase + localAccent * (tFade * tFade * 0.05);
        reflCol = mix(reflCol, mix(floorBase, clamp(localAccent, 0.0, 1.0), 0.20 * tFade * tFade), themeFill);
        col = mix(col, reflCol, smoothstep(0.0, 1.0, t) * 0.78);
    }
    FragColor = vec4(col, 1.0);
}
)";

static const char* kCaseVS = R"(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;

out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vUV;
flat out int vFaceType;
flat out int vCaseInstance;

uniform mat4 uModel;
uniform mat4 uShelfModels[32];
uniform bool uShelfBatch;
uniform mat4 uView;
uniform mat4 uProj;

void main() {
    vCaseInstance = uShelfBatch ? gl_InstanceID : -1;
    mat4 model = uShelfBatch ? uShelfModels[gl_InstanceID] : uModel;
    vec4 wp = model * vec4(aPos, 1.0);
    vWorldPos = wp.xyz;
    vNormal = normalize(mat3(model) * aNormal);
    vUV = aUV;
    vFaceType = aNormal.x < -0.5 ? 1 : (aNormal.z > 0.5 ? 2 : (aNormal.z < -0.5 ? 5 : 0));
    gl_Position = uProj * uView * wp;
}
)";

// uType:
// -1: Use each face's material for the assembled case
// 0: Tray edges
// 1: Procedural Spine
// 2: Front Cover
// 3: Acrylic Glass Lid
// 4: Front Bottom Badge
// 5: Back Cover Inlay (Задняя сторона бокса для отображения текста песни и караоке!)
// 6: Floor Reflection
static const char* kCaseFS = R"JFS(
#version 330 core
out vec4 FragColor;

in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUV;
flat in int vFaceType;
flat in int vCaseInstance;

uniform mat4 uModel;
uniform mat4 uShelfModels[32];
uniform vec4 uShelfStyles[32];
uniform int uShelfSlots[32];
uniform sampler2D uShelfTextures[15];
uniform vec3 uCamPos;
uniform vec3 uBaseColor;
uniform vec3 uAccent;
uniform int uType;
uniform sampler2D uTex;
uniform float uOpacity;
uniform float uHighlight;

// GLSL 3.30 requires constant sampler indices, even when the slot is flat.
vec3 shelfCover(int slot, vec2 uv, vec2 dx, vec2 dy) {
    switch (slot) {
        case 0: return textureGrad(uShelfTextures[0], uv, dx, dy).rgb;
        case 1: return textureGrad(uShelfTextures[1], uv, dx, dy).rgb;
        case 2: return textureGrad(uShelfTextures[2], uv, dx, dy).rgb;
        case 3: return textureGrad(uShelfTextures[3], uv, dx, dy).rgb;
        case 4: return textureGrad(uShelfTextures[4], uv, dx, dy).rgb;
        case 5: return textureGrad(uShelfTextures[5], uv, dx, dy).rgb;
        case 6: return textureGrad(uShelfTextures[6], uv, dx, dy).rgb;
        case 7: return textureGrad(uShelfTextures[7], uv, dx, dy).rgb;
        case 8: return textureGrad(uShelfTextures[8], uv, dx, dy).rgb;
        case 9: return textureGrad(uShelfTextures[9], uv, dx, dy).rgb;
        case 10: return textureGrad(uShelfTextures[10], uv, dx, dy).rgb;
        case 11: return textureGrad(uShelfTextures[11], uv, dx, dy).rgb;
        case 12: return textureGrad(uShelfTextures[12], uv, dx, dy).rgb;
        case 13: return textureGrad(uShelfTextures[13], uv, dx, dy).rgb;
        default: return textureGrad(uShelfTextures[14], uv, dx, dy).rgb;
    }
}

float shelfBadge(int slot, vec2 uv) {
    switch (slot) {
        case 0: return texture(uShelfTextures[0], uv).r;
        case 1: return texture(uShelfTextures[1], uv).r;
        case 2: return texture(uShelfTextures[2], uv).r;
        case 3: return texture(uShelfTextures[3], uv).r;
        case 4: return texture(uShelfTextures[4], uv).r;
        case 5: return texture(uShelfTextures[5], uv).r;
        case 6: return texture(uShelfTextures[6], uv).r;
        case 7: return texture(uShelfTextures[7], uv).r;
        case 8: return texture(uShelfTextures[8], uv).r;
        case 9: return texture(uShelfTextures[9], uv).r;
        case 10: return texture(uShelfTextures[10], uv).r;
        case 11: return texture(uShelfTextures[11], uv).r;
        case 12: return texture(uShelfTextures[12], uv).r;
        case 13: return texture(uShelfTextures[13], uv).r;
        default: return texture(uShelfTextures[14], uv).r;
    }
}

vec3 shelfReflection(int slot, vec2 uv, float lod) {
    switch (slot) {
        case 0: return textureLod(uShelfTextures[0], uv, lod).rgb;
        case 1: return textureLod(uShelfTextures[1], uv, lod).rgb;
        case 2: return textureLod(uShelfTextures[2], uv, lod).rgb;
        case 3: return textureLod(uShelfTextures[3], uv, lod).rgb;
        case 4: return textureLod(uShelfTextures[4], uv, lod).rgb;
        case 5: return textureLod(uShelfTextures[5], uv, lod).rgb;
        case 6: return textureLod(uShelfTextures[6], uv, lod).rgb;
        case 7: return textureLod(uShelfTextures[7], uv, lod).rgb;
        case 8: return textureLod(uShelfTextures[8], uv, lod).rgb;
        case 9: return textureLod(uShelfTextures[9], uv, lod).rgb;
        case 10: return textureLod(uShelfTextures[10], uv, lod).rgb;
        case 11: return textureLod(uShelfTextures[11], uv, lod).rgb;
        case 12: return textureLod(uShelfTextures[12], uv, lod).rgb;
        case 13: return textureLod(uShelfTextures[13], uv, lod).rgb;
        default: return textureLod(uShelfTextures[14], uv, lod).rgb;
    }
}

vec3 frontSpineEdge(vec3 accent, vec2 uvDx, vec2 uvDy) {
    // Приглушённый акцентный пластик вместо выборки обложки: без полос и «просвечивания».
    vec3 plastic = vec3(0.11, 0.125, 0.16);
    return mix(plastic, accent, 0.26) * 0.94;
}

float caseBand(float distance, float start, float end, float pixelWidth) {
    float halfPixel = max(pixelWidth * 0.5, 0.0001);
    return smoothstep(start - halfPixel, start + halfPixel, distance)
         - smoothstep(end - halfPixel, end + halfPixel, distance);
}

// Matte molded frame and its recessed inner wall.
vec3 acrylicFrame(vec3 insertColor, vec2 uv, float facing, float hingeSide) {
    vec2 inset = min(uv, 1.0 - uv);
    vec2 corner = max(vec2(0.018) - inset, vec2(0.0));
    float edge = min(inset.x, inset.y) - max(length(corner) - max(corner.x, corner.y), 0.0);
    float pixelWidth = fwidth(edge);
    float rail = caseBand(edge, -0.006, 0.022, pixelWidth);
    float innerWall = caseBand(edge, 0.016, 0.026, pixelWidth);
    float glancing = 1.0 - facing;
    vec3 clearPlastic = mix(insertColor, vec3(0.24, 0.27, 0.32), 0.24 + glancing * 0.12);
    vec3 result = mix(insertColor, clearPlastic, rail * hingeSide);
    result *= 1.0 - innerWall * 0.16 * hingeSide;
    return result;
}

)JFS"
R"JFS(
vec3 lyricBackdrop(vec2 uv, vec3 accent) {
    // Smooth high-detail blur tied to the 3D box back face so it rotates with the case.
    vec3 blur = textureLod(uTex, uv, 2.2).rgb * 0.18;
    blur += textureLod(uTex, uv + vec2(0.020, 0.0), 2.4).rgb * 0.08;
    blur += textureLod(uTex, uv - vec2(0.020, 0.0), 2.4).rgb * 0.08;
    blur += textureLod(uTex, uv + vec2(0.0, 0.020), 2.4).rgb * 0.08;
    blur += textureLod(uTex, uv - vec2(0.0, 0.020), 2.4).rgb * 0.08;
    blur += textureLod(uTex, uv + vec2(0.018, 0.018), 2.6).rgb * 0.05;
    blur += textureLod(uTex, uv + vec2(-0.018, 0.018), 2.6).rgb * 0.05;
    blur += textureLod(uTex, uv + vec2(0.018, -0.018), 2.6).rgb * 0.05;
    blur += textureLod(uTex, uv + vec2(-0.018, -0.018), 2.6).rgb * 0.05;
    blur += textureLod(uTex, uv + vec2(0.042, 0.0), 2.8).rgb * 0.045;
    blur += textureLod(uTex, uv - vec2(0.042, 0.0), 2.8).rgb * 0.045;
    blur += textureLod(uTex, uv + vec2(0.0, 0.042), 2.8).rgb * 0.045;
    blur += textureLod(uTex, uv - vec2(0.0, 0.042), 2.8).rgb * 0.045;
    blur += textureLod(uTex, uv + vec2(0.030, 0.030), 3.0).rgb * 0.03;
    blur += textureLod(uTex, uv + vec2(-0.030, 0.030), 3.0).rgb * 0.03;
    blur += textureLod(uTex, uv + vec2(0.030, -0.030), 3.0).rgb * 0.03;
    blur += textureLod(uTex, uv + vec2(-0.030, -0.030), 3.0).rgb * 0.03;
    float avgLuma = dot(textureLod(uTex, vec2(0.5), 6.0).rgb, vec3(0.299, 0.587, 0.114));
    float darken = 0.38 + 0.11 * (1.0 - clamp(avgLuma, 0.0, 1.0));
    float luma = dot(blur, vec3(0.299, 0.587, 0.114));
    blur = mix(vec3(luma), blur, 1.22) + accent * 0.012;
    blur *= darken;
    float edge = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
    blur *= 0.80 + 0.20 * smoothstep(0.0, 0.12, edge);
    return blur;
}

void main() {
    vec3 caseAccent = uAccent;
    float caseHighlight = uHighlight;
    if (vCaseInstance >= 0) {
        caseAccent = uShelfStyles[vCaseInstance].rgb;
        caseHighlight = uShelfStyles[vCaseInstance].a;
    }
    int type = uType < 0 ? vFaceType : uType;
    // 1. Быстрый выход для плоских 2D-бейджей (без лишних вычислений нормалей и освещения)
    if (type == 4) {
        float coverage = vCaseInstance < 0 ? texture(uTex, vUV).r
            : shelfBadge(uShelfSlots[vCaseInstance], vUV);
        vec2 pixel = vec2(vUV.x, 1.0 - vUV.y) * vec2(1024.0, 336.0);
        vec3 tint = pixel.y >= 172.0 ? vec3(215.0, 222.0, 235.0) : vec3(255.0);
        float backgroundAlpha = (1.0 - vUV.y) * (242.0 / 255.0) * (1.0 - coverage);
        float alpha = coverage + backgroundAlpha;
        // Preserve the text coverage when compositing over the translucent badge.
        vec3 color = (tint * coverage + vec3(10.0, 12.0, 18.0) * backgroundAlpha)
                     / (255.0 * max(alpha, 0.0001));
        // Match the source rectangle and filter its edges at the projected pixel size.
        vec2 width = max(fwidth(pixel), vec2(1.0));
        vec2 a = clamp((pixel + width * 0.5 - vec2(56.0, 272.0)) / width, 0.0, 1.0);
        vec2 b = clamp((pixel + width * 0.5 - vec2(265.0, 283.0)) / width, 0.0, 1.0);
        float bar = (a.x - b.x) * (a.y - b.y);
        FragColor = vec4(mix(color, caseAccent, bar), mix(alpha, 1.0, bar) * uOpacity);
        return;
    }

    // 2. Быстрый выход для матового 3D-отражения в полу
    if (type == 6) {
        if (vUV.y >= 0.95) discard;
        float fade = 1.0 - smoothstep(0.0, 0.95, vUV.y);
        fade *= mix(0.32, 1.0, fade);
        float liftFade = clamp(1.0 - caseHighlight * 1.6, 0.0, 1.0);

        // Feather the outside silhouette while keeping the shared spine/cover edge joined.
        // The falloff widens away from the contact with the shelf.
        bool isSpine = vFaceType == 0;
        float edgeDistance = isSpine ? vUV.x : 1.0 - vUV.x;
        float edgeWidth = isSpine ? mix(0.26, 0.90, vUV.y) : mix(0.065, 0.35, vUV.y);
        float edgeFade = smoothstep(0.0, edgeWidth, edgeDistance);

        vec3 matteDark = vec3(0.022, 0.026, 0.036);
        vec3 reflCol;
        if (isSpine) {
            float capZone = 1.0 - smoothstep(0.03, 0.14, vUV.y);
            vec3 baseSpine = vec3(0.09, 0.105, 0.14);
            reflCol = mix(baseSpine, caseAccent * 0.74, capZone * 0.64) + caseAccent * 0.06;
        } else {
            float lod = mix(1.2, 2.8, vUV.y);
            vec2 reflUV = vec2(vUV.x, vUV.y * 0.52);
            vec3 col = vCaseInstance < 0 ? textureLod(uTex, reflUV, lod).rgb
                : shelfReflection(uShelfSlots[vCaseInstance], reflUV, lod);
            reflCol = mix(col * 0.68, matteDark, 0.22) + caseAccent * 0.07;
        }

        // The distant tail retains the cover's tint while its image contrast falls away.
        float diffusion = 0.70 * smoothstep(0.08, 0.72, vUV.y);
        reflCol = mix(reflCol, matteDark + caseAccent * 0.09, diffusion);
        float alpha = fade * edgeFade * (0.22 * uOpacity * liftFade);
        FragColor = vec4(reflCol, alpha);
        return;
    }

    vec2 uvDx = dFdx(vUV);
    vec2 uvDy = dFdy(vUV);
    mat4 caseModel = vCaseInstance < 0 ? uModel : uShelfModels[vCaseInstance];

    // Общие 3D-векторы для граней бокса
    vec3 N = normalize(vNormal);
    vec3 V = normalize(uCamPos - vWorldPos);

    const vec3 L1 = vec3(0.336355, 0.624660, 0.704745);
    const vec3 L2 = vec3(-0.720003, 0.332309, 0.609234);
    float diff1 = max(dot(N, L1), 0.0);
    float diff2 = max(dot(N, L2), 0.0);
    float lighting = 0.80 + 0.22 * diff1 + 0.08 * diff2;

    if (type == 1) {
        vec3 baseSpine = mix(vec3(0.11, 0.125, 0.16), caseAccent * 0.70, 0.10);

        float capWidth = max(0.007, abs(uvDx.y) + abs(uvDy.y));
        float endDistance = min(vUV.y, 1.0 - vUV.y);
        float capMask = 1.0 - smoothstep(0.0615 - capWidth * 0.5, 0.0615 + capWidth * 0.5, endDistance);

        vec3 col = mix(baseSpine, caseAccent * 0.92, clamp(capMask * 0.75, 0.0, 1.0));

        // Мягкое скругление только заднего ребра корешка (стык с задней крышкой).
        float edgeBevel = (1.0 - smoothstep(0.025, 0.033, vUV.x)) * 0.14;

        // Плавный переход на переднем стыке с обложкой (vUV.x -> 1.0)
        vec3 effN = N;
        float effLighting = lighting;
        if (vUV.x > 0.86) {
            vec3 frontNorm = normalize(caseModel[2].xyz);
            float seamDist = 1.0 - vUV.x;
            float t = clamp(seamDist / 0.14, 0.0, 1.0);
            float smoothT = t * t * (3.0 - 2.0 * t);
            effN = normalize(mix(frontNorm, N, 0.50 + 0.50 * smoothT));
            float effDiff1 = max(dot(effN, L1), 0.0);
            float effDiff2 = max(dot(effN, L2), 0.0);
            effLighting = 0.80 + 0.22 * effDiff1 + 0.08 * effDiff2;
        }


        vec3 finalCol = col * effLighting * (1.0 - edgeBevel) + caseAccent * (caseHighlight * 0.32);
        // The molded hinge catches light at the two ends of the spine.
        float hingeY = min(vUV.y, 1.0 - vUV.y);
        float hinge = caseBand(hingeY, 0.026, 0.052, fwidth(vUV.y));
        float hingeBody = smoothstep(0.10, 0.20, vUV.x) * (1.0 - smoothstep(0.68, 0.84, vUV.x));
        finalCol *= 1.0 - 0.18 * hinge * hingeBody;
        finalCol += vec3(0.075, 0.084, 0.098) * hingeBody * caseBand(hingeY, 0.028, 0.033, fwidth(vUV.y));
        if (vUV.x > 0.91) {
            finalCol = mix(finalCol, frontSpineEdge(caseAccent, uvDx, uvDy), smoothstep(0.91, 1.0, vUV.x));
        }
        // Согласуем затемнение нижней трети с полупрозрачной плашкой на лицевой стороне.
        if (vUV.y < 0.33) {
            float t = clamp(vUV.y / 0.33, 0.0, 1.0);
            float shade = (1.0 - t) * (242.0 / 255.0);
            vec3 badgeDark = vec3(10.0, 12.0, 18.0) / 255.0;
            finalCol = mix(finalCol, badgeDark, clamp(shade * 0.80, 0.0, 1.0));
        }
        FragColor = vec4(finalCol, uOpacity);
    }
    else if (type == 2) {
        vec3 col = vCaseInstance < 0
            ? texture(uTex, vUV).rgb
            : shelfCover(uShelfSlots[vCaseInstance], vUV, uvDx, uvDy);

        // Плавный, естественный переход на левом стыке с боковым корешком (vUV.x -> 0.0):
        vec3 effN = N;
        if (vUV.x < 0.012) {
            vec3 spineNorm = normalize(-caseModel[0].xyz);
            float t = vUV.x / 0.012;
            float smoothT = t * t * (3.0 - 2.0 * t);
            effN = normalize(mix(spineNorm, N, 0.50 + 0.50 * smoothT));
        }

        float effDiff1 = max(dot(effN, L1), 0.0);

        vec3 finalCol = col * (0.92 + 0.16 * effDiff1) + caseAccent * (caseHighlight * 0.22);
        float hingeFade = smoothstep(0.0054, 0.027, vUV.x);
        finalCol = acrylicFrame(finalCol, vUV, clamp(dot(effN, V), 0.0, 1.0), hingeFade);
        if (vUV.x < 0.0054) {
            finalCol = mix(frontSpineEdge(caseAccent, uvDx, uvDy), finalCol, smoothstep(0.0, 0.0054, vUV.x));
        }
        FragColor = vec4(finalCol, uOpacity);
    }
    else if (type == 5) {
        // Задняя сторона CD-бокса (Back Inlay Card — аутентичный кристально чёткий полиграфический арт):
        vec2 coverUV = vec2(vUV.x, vUV.y);
        vec3 coverArt = texture(uTex, coverUV).rgb;

        // Сочный полиграфический задник с глубоким студийным основанием
        vec3 darkStudio = vec3(0.018, 0.022, 0.030);
        vec3 inlayCol = mix(darkStudio, coverArt, 0.82);

        // Мягкий контраст кривой (S-curve) для кинематографичной насыщенности
        inlayCol = mix(inlayCol, inlayCol * inlayCol * (3.0 - 2.0 * inlayCol), 0.22);

        // Тактильное микрозерно художественной бумаги
        float grain = fract(sin(dot(vUV * 420.0, vec2(12.9898, 78.233))) * 43758.5453);
        inlayCol += (grain - 0.5) * 0.007;

        // Деликатная радиальная виньетка
        float centerDist = length((vUV - vec2(0.5, 0.50)) * vec2(1.15, 1.0));
        float centerDarken = 1.0 - smoothstep(0.15, 0.90, 1.0 - centerDist) * 0.12;
        float cornerVignette = 1.0 - smoothstep(0.48, 0.98, centerDist) * 0.22;
        inlayCol *= centerDarken * cornerVignette;

        // Мягкое атмосферное свечение акцента из глубины
        inlayCol += caseAccent * exp(-centerDist * centerDist * 2.8) * 0.14;

        // Тончайшая акцентная внутренняя рамка по периметру полиграфического вкладыша
        float dEdge = min(min(vUV.x, 1.0 - vUV.x), min(vUV.y, 1.0 - vUV.y));
        float innerFrame = caseBand(dEdge, 0.0135, 0.0175, fwidth(dEdge));
        inlayCol = mix(inlayCol, caseAccent * 0.70, innerFrame * 0.40);

        // Матовая кромка полиграфического вкладыша.
        float rim = (1.0 - smoothstep(0.002, 0.008, dEdge)) * 0.16;

        vec3 finalCol = inlayCol * (0.92 + 0.12 * diff1) * (1.0 - rim);
        finalCol = acrylicFrame(finalCol, vUV, clamp(dot(N, V), 0.0, 1.0), smoothstep(0.0, 0.027, 1.0 - vUV.x));
        // При осмотре задняя грань уже несёт тёмную размытую подложку, пока бокс разворачивается.
        const float inlayInset = 0.015;
        vec2 backdropUV = clamp((vUV - vec2(inlayInset)) / (1.0 - 2.0 * inlayInset), 0.0, 1.0);
        vec3 backdrop = lyricBackdrop(backdropUV, caseAccent);
        float inlayDist = min(min(vUV.x - inlayInset, 1.0 - inlayInset - vUV.x),
                              min(vUV.y - inlayInset, 1.0 - inlayInset - vUV.y));
        float aa = max(fwidth(vUV.x), fwidth(vUV.y));
        finalCol = mix(finalCol, backdrop, smoothstep(-aa, aa, inlayDist));
        FragColor = vec4(finalCol, uOpacity);
    }
    else if (type == 3) {
        float dEdge = min(1.0 - vUV.x, min(vUV.y, 1.0 - vUV.y));
        float rim = 1.0 - smoothstep(0.008, 0.014, dEdge);
        float hingeDist = abs(vUV.x - 0.065);
        float hinge = 1.0 - smoothstep(0.002, 0.006, hingeDist);
        vec3 plastic = mix(vec3(0.10, 0.12, 0.16), caseAccent, 0.12);
        FragColor = vec4(plastic, max(rim * 0.22, hinge * 0.08) * uOpacity);
    }
    else {
        vec3 trayCol = uBaseColor * lighting + caseAccent * (caseHighlight * 0.20);
        FragColor = vec4(trayCol, uOpacity);
    }
}
)JFS";

// Opaque shelf pass: no discard and no alpha/reflection/back-face branches.
static const char* kCaseOpaqueFS = R"JFS(
#version 330 core
out vec4 FragColor;

in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUV;
flat in int vFaceType;
flat in int vCaseInstance;

uniform mat4 uShelfModels[32];
uniform vec4 uShelfStyles[32];
uniform int uShelfSlots[32];
uniform sampler2D uShelfTextures[15];
uniform vec3 uCamPos;
uniform vec3 uBaseColor;
uniform float uOpacity;

vec3 shelfCover(int slot, vec2 uv, vec2 dx, vec2 dy) {
    switch (slot) {
        case 0: return textureGrad(uShelfTextures[0], uv, dx, dy).rgb;
        case 1: return textureGrad(uShelfTextures[1], uv, dx, dy).rgb;
        case 2: return textureGrad(uShelfTextures[2], uv, dx, dy).rgb;
        case 3: return textureGrad(uShelfTextures[3], uv, dx, dy).rgb;
        case 4: return textureGrad(uShelfTextures[4], uv, dx, dy).rgb;
        case 5: return textureGrad(uShelfTextures[5], uv, dx, dy).rgb;
        case 6: return textureGrad(uShelfTextures[6], uv, dx, dy).rgb;
        case 7: return textureGrad(uShelfTextures[7], uv, dx, dy).rgb;
        case 8: return textureGrad(uShelfTextures[8], uv, dx, dy).rgb;
        case 9: return textureGrad(uShelfTextures[9], uv, dx, dy).rgb;
        case 10: return textureGrad(uShelfTextures[10], uv, dx, dy).rgb;
        case 11: return textureGrad(uShelfTextures[11], uv, dx, dy).rgb;
        case 12: return textureGrad(uShelfTextures[12], uv, dx, dy).rgb;
        case 13: return textureGrad(uShelfTextures[13], uv, dx, dy).rgb;
        default: return textureGrad(uShelfTextures[14], uv, dx, dy).rgb;
    }
}

vec3 frontSpineEdge(vec3 accent, vec2 uvDx, vec2 uvDy) {
    vec3 plastic = vec3(0.11, 0.125, 0.16);
    return mix(plastic, accent, 0.26) * 0.94;
}

float caseBand(float distance, float start, float end, float pixelWidth) {
    float halfPixel = max(pixelWidth * 0.5, 0.0001);
    return smoothstep(start - halfPixel, start + halfPixel, distance)
         - smoothstep(end - halfPixel, end + halfPixel, distance);
}

vec3 acrylicFrame(vec3 insertColor, vec2 uv, float facing, float hingeSide) {
    vec2 inset = min(uv, 1.0 - uv);
    vec2 corner = max(vec2(0.018) - inset, vec2(0.0));
    float edge = min(inset.x, inset.y) - max(length(corner) - max(corner.x, corner.y), 0.0);
    float pixelWidth = fwidth(edge);
    float rail = caseBand(edge, -0.006, 0.022, pixelWidth);
    float innerWall = caseBand(edge, 0.016, 0.026, pixelWidth);
    float glancing = 1.0 - facing;
    vec3 clearPlastic = mix(insertColor, vec3(0.24, 0.27, 0.32), 0.24 + glancing * 0.12);
    vec3 result = mix(insertColor, clearPlastic, rail * hingeSide);
    result *= 1.0 - innerWall * 0.16 * hingeSide;
    return result;
}

void main() {
    vec3 caseAccent = uShelfStyles[vCaseInstance].rgb;
    float caseHighlight = uShelfStyles[vCaseInstance].a;
    int type = vFaceType;

    vec2 uvDx = dFdx(vUV);
    vec2 uvDy = dFdy(vUV);
    mat4 caseModel = uShelfModels[vCaseInstance];

    vec3 N = normalize(vNormal);
    vec3 V = normalize(uCamPos - vWorldPos);

    const vec3 L1 = vec3(0.336355, 0.624660, 0.704745);
    const vec3 L2 = vec3(-0.720003, 0.332309, 0.609234);
    float diff1 = max(dot(N, L1), 0.0);
    float diff2 = max(dot(N, L2), 0.0);
    float lighting = 0.80 + 0.22 * diff1 + 0.08 * diff2;

    if (type == 1) {
        vec3 baseSpine = mix(vec3(0.11, 0.125, 0.16), caseAccent * 0.70, 0.10);

        float capWidth = max(0.007, abs(uvDx.y) + abs(uvDy.y));
        float endDistance = min(vUV.y, 1.0 - vUV.y);
        float capMask = 1.0 - smoothstep(0.0615 - capWidth * 0.5, 0.0615 + capWidth * 0.5, endDistance);

        vec3 col = mix(baseSpine, caseAccent * 0.92, clamp(capMask * 0.75, 0.0, 1.0));

        float edgeBevel = (1.0 - smoothstep(0.025, 0.033, vUV.x)) * 0.14;

        vec3 effN = N;
        float effLighting = lighting;
        if (vUV.x > 0.86) {
            vec3 frontNorm = normalize(caseModel[2].xyz);
            float seamDist = 1.0 - vUV.x;
            float t = clamp(seamDist / 0.14, 0.0, 1.0);
            float smoothT = t * t * (3.0 - 2.0 * t);
            effN = normalize(mix(frontNorm, N, 0.50 + 0.50 * smoothT));
            float effDiff1 = max(dot(effN, L1), 0.0);
            float effDiff2 = max(dot(effN, L2), 0.0);
            effLighting = 0.80 + 0.22 * effDiff1 + 0.08 * effDiff2;
        }

        vec3 finalCol = col * effLighting * (1.0 - edgeBevel) + caseAccent * (caseHighlight * 0.32);
        float hingeY = min(vUV.y, 1.0 - vUV.y);
        float hinge = caseBand(hingeY, 0.026, 0.052, fwidth(vUV.y));
        float hingeBody = smoothstep(0.10, 0.20, vUV.x) * (1.0 - smoothstep(0.68, 0.84, vUV.x));
        finalCol *= 1.0 - 0.18 * hinge * hingeBody;
        finalCol += vec3(0.075, 0.084, 0.098) * hingeBody * caseBand(hingeY, 0.028, 0.033, fwidth(vUV.y));
        if (vUV.x > 0.91) {
            finalCol = mix(finalCol, frontSpineEdge(caseAccent, uvDx, uvDy), smoothstep(0.91, 1.0, vUV.x));
        }
        if (vUV.y < 0.33) {
            float t = clamp(vUV.y / 0.33, 0.0, 1.0);
            float shade = (1.0 - t) * (242.0 / 255.0);
            vec3 badgeDark = vec3(10.0, 12.0, 18.0) / 255.0;
            finalCol = mix(finalCol, badgeDark, clamp(shade * 0.80, 0.0, 1.0));
        }
        FragColor = vec4(finalCol, uOpacity);
    }
    else if (type == 2) {
        vec3 col = shelfCover(uShelfSlots[vCaseInstance], vUV, uvDx, uvDy);

        vec3 effN = N;
        if (vUV.x < 0.012) {
            vec3 spineNorm = normalize(-caseModel[0].xyz);
            float t = vUV.x / 0.012;
            float smoothT = t * t * (3.0 - 2.0 * t);
            effN = normalize(mix(spineNorm, N, 0.50 + 0.50 * smoothT));
        }

        float effDiff1 = max(dot(effN, L1), 0.0);

        vec3 finalCol = col * (0.92 + 0.16 * effDiff1) + caseAccent * (caseHighlight * 0.22);
        float hingeFade = smoothstep(0.0054, 0.027, vUV.x);
        finalCol = acrylicFrame(finalCol, vUV, clamp(dot(effN, V), 0.0, 1.0), hingeFade);
        if (vUV.x < 0.0054) {
            finalCol = mix(frontSpineEdge(caseAccent, uvDx, uvDy), finalCol, smoothstep(0.0, 0.0054, vUV.x));
        }
        FragColor = vec4(finalCol, uOpacity);
    }
    else {
        vec3 trayCol = uBaseColor * lighting + caseAccent * (caseHighlight * 0.20);
        FragColor = vec4(trayCol, uOpacity);
    }
}
)JFS";

static constexpr int kShadowBatchSize = 32;
// OpenGL 3.3 guarantees 16 fragment samplers; one is reserved for standalone objects.
static constexpr int kShelfTextureSlots = 15;
static const char* kShadowVS = R"(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 2) in vec2 aUV;
uniform mat4 uModel[32];
uniform vec4 uStyle[32];
uniform mat4 uView;
uniform mat4 uProj;
out vec2 vUV;
flat out vec4 vStyle;
void main() {
    vUV = aUV;
    vStyle = uStyle[gl_InstanceID];
    gl_Position = uProj * uView * uModel[gl_InstanceID] * vec4(aPos, 1.0);
}
)";

static const char* kShadowFS = R"(
#version 330 core
out vec4 FragColor;
in vec2 vUV;

flat in vec4 vStyle;
uniform float uShadowOpacity;

void main() {
    vec2 p = vUV * 2.0 - 1.0;
    float uLift = clamp(vStyle.w, 0.0, 1.5);

    // Квад сдвинут вперёд: база бокса лежит на p.y = -0.18, а положительный
    // p.y уходит по полу к камере. Держим пятно узким у кромки, без «лужи».
    float spread = 1.0 + uLift * 0.08;
    float x = p.x / spread;
    // Передняя грань бокса лежит на локальной z ≈ +0.039; при центре квада
    // z=0.42 и полуразмере 0.78 это соответствует p.y = -0.49.
    float base = p.y + 0.49;

    // Плавный ноль до границ квада: невидимые края не рисуем.
    float windowX = 1.0 - smoothstep(0.62, 0.94, abs(p.x));
    float windowY = 1.0 - smoothstep(0.78, 1.0, abs(p.y));
    float window = windowX * windowY;

    // Контактная полоса у нижней кромки.
    float across = max(1.0 - x * x, 0.0);
    across = across * across;
    float frontFall = 1.0 - smoothstep(0.02, 0.30 + uLift * 0.10, base);
    float backFall = 1.0 - smoothstep(0.02, 0.22, -base);
    float band = mix(backFall, frontFall, smoothstep(-0.02, 0.02, base));
    float contact = across * band * (0.58 - uLift * 0.20);

    // Короткая рассеянная полутень впереди; при подъёме чуть шире и мягче.
    vec2 ellipse = vec2(x * 0.86, (base - 0.12) / (0.56 + uLift * 0.10));
    float soft = max(1.0 - dot(ellipse, ellipse), 0.0);
    soft = soft * soft * (0.26 - uLift * 0.06);

    float alpha = min((contact + soft) * window, 0.62);
    if (alpha <= 0.0) discard;
    FragColor = vec4(vStyle.rgb, alpha * uShadowOpacity);
}
)";

static const char* kFxaaVS = R"(
#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
out vec2 vUV;
void main() {
    vUV = aUV;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)";

static const char* kFxaaFS = R"(
#version 330 core
out vec4 FragColor;
in vec2 vUV;

uniform sampler2D uTex;
uniform vec2 uRcpFrame;

// Высокопроизводительный шейдер FXAA 3.11 Quality Preset
#define FXAA_REDUCE_MIN   (1.0 / 128.0)
#define FXAA_REDUCE_MUL   (1.0 / 8.0)
#define FXAA_SPAN_MAX     3.0

float rgb2luma(vec3 rgb) {
    return dot(rgb, vec3(0.299, 0.587, 0.114));
}

void main() {
    vec3 rgbM = texture(uTex, vUV).rgb;
    float lumaM = rgb2luma(rgbM);

    float lumaNW = rgb2luma(textureOffset(uTex, vUV, ivec2(-1, -1)).rgb);
    float lumaNE = rgb2luma(textureOffset(uTex, vUV, ivec2( 1, -1)).rgb);
    float lumaSW = rgb2luma(textureOffset(uTex, vUV, ivec2(-1,  1)).rgb);
    float lumaSE = rgb2luma(textureOffset(uTex, vUV, ivec2( 1,  1)).rgb);

    float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));
    float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));

    float lumaRange = lumaMax - lumaMin;
    // Порог контраста по стандарту NVIDIA FXAA: фильтруются только внешние силуэты 3D-боксов.
    // Внутренний арт обложек и текст остаются 100% чёткими и не замыливаются в оконном режиме!
    if (lumaRange < max(0.0833, lumaMax * 0.166)) {
        FragColor = vec4(rgbM, 1.0);
        return;
    }

    vec2 dir;
    dir.x = -((lumaNW + lumaNE) - (lumaSW + lumaSE));
    dir.y =  ((lumaNW + lumaSW) - (lumaNE + lumaSE));

    float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * (0.25 * FXAA_REDUCE_MUL), FXAA_REDUCE_MIN);
    float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);

    dir = min(vec2(FXAA_SPAN_MAX), max(vec2(-FXAA_SPAN_MAX), dir * rcpDirMin)) * uRcpFrame;

    vec3 rgbA = 0.5 * (
        texture(uTex, vUV + dir * (1.0 / 3.0 - 0.5)).rgb +
        texture(uTex, vUV + dir * (2.0 / 3.0 - 0.5)).rgb
    );
    vec3 rgbB = rgbA * 0.5 + 0.25 * (
        texture(uTex, vUV + dir * (0.0 / 3.0 - 0.5)).rgb +
        texture(uTex, vUV + dir * (3.0 / 3.0 - 0.5)).rgb
    );

    float lumaB = rgb2luma(rgbB);
    if ((lumaB < lumaMin) || (lumaB > lumaMax)) {
        FragColor = vec4(rgbA, 1.0);
    } else {
        FragColor = vec4(rgbB, 1.0);
    }
}
)";

static GLuint compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    if (!s) return 0;
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        std::cerr << "Shader compile error: " << log << std::endl;
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static GLuint linkProgram(GLuint vs, GLuint fs, const char* name) {
    if (!vs || !fs) return 0;
    GLuint prog = glCreateProgram();
    if (!prog) return 0;
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);

    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(prog, sizeof(log), nullptr, log);
        std::cerr << "Shader link error (" << name << "): " << log << std::endl;
        glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

Renderer::Renderer() = default;

Renderer::~Renderer() {
    shutdown();
}

void Renderer::shutdown() {
    if (m_bgShader) { glDeleteProgram(m_bgShader); m_bgShader = 0; }
    if (m_caseShader) { glDeleteProgram(m_caseShader); m_caseShader = 0; }
    if (m_caseOpaqueShader) { glDeleteProgram(m_caseOpaqueShader); m_caseOpaqueShader = 0; }
    if (m_shadowShader) { glDeleteProgram(m_shadowShader); m_shadowShader = 0; }
    if (m_fxaaShader) { glDeleteProgram(m_fxaaShader); m_fxaaShader = 0; }

    if (m_bgVAO) { glDeleteVertexArrays(1, &m_bgVAO); m_bgVAO = 0; }
    if (m_bgVBO) { glDeleteBuffers(1, &m_bgVBO); m_bgVBO = 0; }

    if (m_boxVAO) { glDeleteVertexArrays(1, &m_boxVAO); m_boxVAO = 0; }
    if (m_boxVBO) { glDeleteBuffers(1, &m_boxVBO); m_boxVBO = 0; }
    if (m_boxEBO) { glDeleteBuffers(1, &m_boxEBO); m_boxEBO = 0; }

    if (m_shadowVAO) { glDeleteVertexArrays(1, &m_shadowVAO); m_shadowVAO = 0; }
    if (m_shadowVBO) { glDeleteBuffers(1, &m_shadowVBO); m_shadowVBO = 0; }

    if (m_badgeVAO) { glDeleteVertexArrays(1, &m_badgeVAO); m_badgeVAO = 0; }
    if (m_badgeVBO) { glDeleteBuffers(1, &m_badgeVBO); m_badgeVBO = 0; }

    if (m_reflVAO) { glDeleteVertexArrays(1, &m_reflVAO); m_reflVAO = 0; }
    if (m_reflVBO) { glDeleteBuffers(1, &m_reflVBO); m_reflVBO = 0; }
    if (m_reflEBO) { glDeleteBuffers(1, &m_reflEBO); m_reflEBO = 0; }

    if (m_sceneFBO) {
        glDeleteFramebuffers(1, &m_sceneFBO);
        glDeleteTextures(1, &m_sceneColorTex);
        glDeleteRenderbuffers(1, &m_sceneDepthRB);
        m_sceneFBO = 0;
        m_sceneColorTex = 0;
        m_sceneDepthRB = 0;
    }

    if (m_msaaFBO) {
        glDeleteFramebuffers(1, &m_msaaFBO);
        glDeleteRenderbuffers(1, &m_msaaColorRB);
        glDeleteRenderbuffers(1, &m_msaaDepthRB);
        m_msaaFBO = 0;
        m_msaaColorRB = 0;
        m_msaaDepthRB = 0;
    }

    m_fboInitDone = false;
}

void Renderer::resize(int width, int height) {
    int w = (width > 0) ? width : 1280;
    int h = (height > 0) ? height : 720;
    // Раньше здесь требовался m_msaaFBO != 0: на GPU без MSAA FBO
    // пересоздавались каждый кадр. Теперь достаточно флага инициализации.
    if (w == m_width && h == m_height && m_fboInitDone) return;

    m_width = w;
    m_height = h;
    glViewport(0, 0, m_width, m_height);

    m_proj = glm::perspective(glm::radians(28.0f), static_cast<float>(m_width) / static_cast<float>(m_height), 0.1f, 50.0f);
    m_camPos = glm::vec3(0.0f, 0.12f, 5.6f);
    m_view = glm::lookAt(m_camPos, glm::vec3(0.0f, -0.08f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));

    // 1. Односэмпловый Scene FBO (для FXAA и режима без сглаживания — ультра-низкая нагрузка GPU)
    if (m_sceneFBO) {
        glDeleteFramebuffers(1, &m_sceneFBO);
        glDeleteTextures(1, &m_sceneColorTex);
        glDeleteRenderbuffers(1, &m_sceneDepthRB);
        m_sceneFBO = 0;
        m_sceneColorTex = 0;
        m_sceneDepthRB = 0;
    }

    // 2. Аппаратный 2x MSAA Framebuffer (для режима классического MSAA)
    if (m_msaaFBO) {
        glDeleteFramebuffers(1, &m_msaaFBO);
        glDeleteRenderbuffers(1, &m_msaaColorRB);
        glDeleteRenderbuffers(1, &m_msaaDepthRB);
        m_msaaFBO = 0;
        m_msaaColorRB = 0;
        m_msaaDepthRB = 0;
    }

    GLint maxSamples = 2;
    glGetIntegerv(GL_MAX_SAMPLES, &maxSamples);
    m_samples = (maxSamples >= 2) ? 2 : 1;

    if (m_aaMode == AAMode::MSAA && m_samples > 1) {
        const int requestedSamples = m_samples;
        m_msaaDepthAttachment = GL_DEPTH_STENCIL_ATTACHMENT;
        glGenFramebuffers(1, &m_msaaFBO);
        glBindFramebuffer(GL_FRAMEBUFFER, m_msaaFBO);

        glGenRenderbuffers(1, &m_msaaColorRB);
        glBindRenderbuffer(GL_RENDERBUFFER, m_msaaColorRB);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, requestedSamples, GL_RGBA8, m_width, m_height);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, m_msaaColorRB);

        glGenRenderbuffers(1, &m_msaaDepthRB);
        glBindRenderbuffer(GL_RENDERBUFFER, m_msaaDepthRB);
        if (kUseMsaaDepth24NoStencil) {
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, requestedSamples, GL_DEPTH_COMPONENT24, m_width, m_height);
            glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &m_samples);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, m_msaaDepthRB);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
                m_msaaDepthAttachment = GL_DEPTH_ATTACHMENT;
            } else {
                glDeleteRenderbuffers(1, &m_msaaDepthRB);
                m_msaaDepthRB = 0;
                glGenRenderbuffers(1, &m_msaaDepthRB);
                glBindRenderbuffer(GL_RENDERBUFFER, m_msaaDepthRB);
                glRenderbufferStorageMultisample(GL_RENDERBUFFER, requestedSamples, GL_DEPTH24_STENCIL8, m_width, m_height);
                glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &m_samples);
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, m_msaaDepthRB);
                m_msaaDepthAttachment = GL_DEPTH_STENCIL_ATTACHMENT;
            }
        } else {
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, requestedSamples, GL_DEPTH24_STENCIL8, m_width, m_height);
            glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &m_samples);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, m_msaaDepthRB);
        }

        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            glDeleteFramebuffers(1, &m_msaaFBO);
            glDeleteRenderbuffers(1, &m_msaaColorRB);
            glDeleteRenderbuffers(1, &m_msaaDepthRB);
            m_msaaFBO = 0;
            m_msaaColorRB = 0;
            m_msaaDepthRB = 0;
            m_msaaDepthAttachment = GL_DEPTH_STENCIL_ATTACHMENT;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    if (!m_msaaFBO && m_aaMode != AAMode::Off) {
        glGenFramebuffers(1, &m_sceneFBO);
        glBindFramebuffer(GL_FRAMEBUFFER, m_sceneFBO);

        glGenTextures(1, &m_sceneColorTex);
        glBindTexture(GL_TEXTURE_2D, m_sceneColorTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, m_width, m_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_sceneColorTex, 0);

        glGenRenderbuffers(1, &m_sceneDepthRB);
        glBindRenderbuffer(GL_RENDERBUFFER, m_sceneDepthRB);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, m_width, m_height);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, m_sceneDepthRB);

        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            std::cerr << "Scene framebuffer is incomplete; falling back to the default framebuffer." << std::endl;
            glDeleteFramebuffers(1, &m_sceneFBO);
            glDeleteTextures(1, &m_sceneColorTex);
            glDeleteRenderbuffers(1, &m_sceneDepthRB);
            m_sceneFBO = 0;
            m_sceneColorTex = 0;
            m_sceneDepthRB = 0;
        }

        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    m_fboInitDone = true;
}

void Renderer::updateParallax(float normMouseX, float normMouseY, float dt, bool active) {
    glm::vec2 target(0.0f, 0.0f);
    if (m_parallaxEnabled && active) {
        target = glm::vec2(std::clamp(normMouseX, -1.0f, 1.0f), std::clamp(normMouseY, -1.0f, 1.0f));
    }

    // Экспоненциальное сглаживание движения камеры (без резких рывков)
    float alpha = 1.0f - std::exp(-7.5f * dt);
    m_curParallax += (target - m_curParallax) * alpha;

    // Кинематографичный сдвиг позиции камеры и точки фокусировки:
    // Создаёт живой 3D-параллакс, динамически смещая блики на акриле и отражения в полу
    float shiftX = m_curParallax.x * 0.32f;
    float shiftY = -m_curParallax.y * 0.16f;

    m_camPos = glm::vec3(shiftX, 0.12f + shiftY, 5.6f);
    glm::vec3 lookTarget = glm::vec3(shiftX * 0.35f, -0.08f + shiftY * 0.35f, 0.0f);
    m_view = glm::lookAt(m_camPos, lookTarget, glm::vec3(0.0f, 1.0f, 0.0f));
}

void Renderer::compileShaders() {
    GLuint bgVs = compile(GL_VERTEX_SHADER, kBgVS);
    GLuint bgFs = compile(GL_FRAGMENT_SHADER, kBgFS);
    m_bgShader = linkProgram(bgVs, bgFs, "background");
    glDeleteShader(bgVs);
    glDeleteShader(bgFs);

    m_bgLocAccent      = glGetUniformLocation(m_bgShader, "uAccent");
    m_bgLocPrevAccent  = glGetUniformLocation(m_bgShader, "uPrevAccent");
    m_bgLocTransition  = glGetUniformLocation(m_bgShader, "uTransitionProg");
    m_bgLocOrigin      = glGetUniformLocation(m_bgShader, "uOrigin");
    m_bgLocAspect      = glGetUniformLocation(m_bgShader, "uAspect");
    m_bgLocGlowCenter  = glGetUniformLocation(m_bgShader, "uGlowCenter");
    m_bgLocThemeProgress = glGetUniformLocation(m_bgShader, "uThemeProgress");

    GLuint vs = compile(GL_VERTEX_SHADER, kCaseVS);
    GLuint fsCase = compile(GL_FRAGMENT_SHADER, kCaseFS);
    m_caseShader = linkProgram(vs, fsCase, "case");

    m_caseLocModel     = glGetUniformLocation(m_caseShader, "uModel");
    m_caseLocView      = glGetUniformLocation(m_caseShader, "uView");
    m_caseLocProj      = glGetUniformLocation(m_caseShader, "uProj");
    m_caseLocCamPos    = glGetUniformLocation(m_caseShader, "uCamPos");
    m_caseLocBaseColor = glGetUniformLocation(m_caseShader, "uBaseColor");
    m_caseLocAccent    = glGetUniformLocation(m_caseShader, "uAccent");
    m_caseLocType      = glGetUniformLocation(m_caseShader, "uType");
    m_caseLocTex       = glGetUniformLocation(m_caseShader, "uTex");
    m_caseLocOpacity   = glGetUniformLocation(m_caseShader, "uOpacity");
    m_caseLocHighlight = glGetUniformLocation(m_caseShader, "uHighlight");
    m_caseLocShelfBatch = glGetUniformLocation(m_caseShader, "uShelfBatch");
    m_caseLocShelfModels = glGetUniformLocation(m_caseShader, "uShelfModels");
    m_caseLocShelfStyles = glGetUniformLocation(m_caseShader, "uShelfStyles");
    m_caseLocShelfSlots = glGetUniformLocation(m_caseShader, "uShelfSlots");
    std::array<GLint, kShelfTextureSlots> textureUnits{};
    for (int unit = 0; unit < kShelfTextureSlots; ++unit) textureUnits[unit] = unit;
    glUseProgram(m_caseShader);
    glUniform1iv(glGetUniformLocation(m_caseShader, "uShelfTextures"), kShelfTextureSlots, textureUnits.data());
    glUseProgram(0);

    GLuint fsCaseOpaque = compile(GL_FRAGMENT_SHADER, kCaseOpaqueFS);
    m_caseOpaqueShader = linkProgram(vs, fsCaseOpaque, "case_opaque");
    m_caseOpaqueLocProj        = glGetUniformLocation(m_caseOpaqueShader, "uProj");
    m_caseOpaqueLocView        = glGetUniformLocation(m_caseOpaqueShader, "uView");
    m_caseOpaqueLocCamPos      = glGetUniformLocation(m_caseOpaqueShader, "uCamPos");
    m_caseOpaqueLocBaseColor   = glGetUniformLocation(m_caseOpaqueShader, "uBaseColor");
    m_caseOpaqueLocOpacity     = glGetUniformLocation(m_caseOpaqueShader, "uOpacity");
    m_caseOpaqueLocShelfBatch  = glGetUniformLocation(m_caseOpaqueShader, "uShelfBatch");
    m_caseOpaqueLocShelfModels = glGetUniformLocation(m_caseOpaqueShader, "uShelfModels");
    m_caseOpaqueLocShelfStyles = glGetUniformLocation(m_caseOpaqueShader, "uShelfStyles");
    m_caseOpaqueLocShelfSlots  = glGetUniformLocation(m_caseOpaqueShader, "uShelfSlots");
    glUseProgram(m_caseOpaqueShader);
    glUniform1iv(glGetUniformLocation(m_caseOpaqueShader, "uShelfTextures"), kShelfTextureSlots, textureUnits.data());
    glUseProgram(0);
    glDeleteShader(fsCaseOpaque);

    GLuint vsShadow = compile(GL_VERTEX_SHADER, kShadowVS);
    GLuint fsShadow = compile(GL_FRAGMENT_SHADER, kShadowFS);
    m_shadowShader = linkProgram(vsShadow, fsShadow, "shadow");
    glDeleteShader(vsShadow);

    m_shLocModel = glGetUniformLocation(m_shadowShader, "uModel");
    m_shLocView  = glGetUniformLocation(m_shadowShader, "uView");
    m_shLocProj  = glGetUniformLocation(m_shadowShader, "uProj");
    m_shLocStyle = glGetUniformLocation(m_shadowShader, "uStyle");
    m_shLocOpacity = glGetUniformLocation(m_shadowShader, "uShadowOpacity");

    glDeleteShader(vs);
    glDeleteShader(fsCase);
    glDeleteShader(fsShadow);

    // FXAA post-process.
    GLuint fxaaVs = compile(GL_VERTEX_SHADER, kFxaaVS);
    GLuint fxaaFs = compile(GL_FRAGMENT_SHADER, kFxaaFS);
    m_fxaaShader = linkProgram(fxaaVs, fxaaFs, "fxaa");
    glDeleteShader(fxaaFs);

    m_fxaaLocTex      = glGetUniformLocation(m_fxaaShader, "uTex");
    m_fxaaLocRcpFrame = glGetUniformLocation(m_fxaaShader, "uRcpFrame");

    glDeleteShader(fxaaVs);
}

void Renderer::buildGeometry() {
    float bgQuad[] = {
        -1.0f, -1.0f, 0.0f, 0.0f,
         1.0f, -1.0f, 1.0f, 0.0f,
         1.0f,  1.0f, 1.0f, 1.0f,
        -1.0f,  1.0f, 0.0f, 1.0f
    };
    glGenVertexArrays(1, &m_bgVAO);
    glGenBuffers(1, &m_bgVBO);
    glBindVertexArray(m_bgVAO);
    glBindBuffer(GL_ARRAY_BUFFER, m_bgVBO);
    glBufferData(GL_ARRAY_BUFFER, sizeof(bgQuad), bgQuad, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)(2 * sizeof(float)));
    glEnableVertexAttribArray(1);

    const float w = kBoxW, h = kBoxH, d = kBoxD;

    std::vector<Vertex> bVerts = {
        // Face 0: Front Cover (+Z) — абсолютно бесшовное смыкание с левым корешком
        { { 0.0f, -h*0.5f,  d*0.5f}, {0,0, 1}, {0,0} },
        { {    w, -h*0.5f,  d*0.5f}, {0,0, 1}, {1,0} },
        { {    w,  h*0.5f,  d*0.5f}, {0,0, 1}, {1,1} },
        { { 0.0f,  h*0.5f,  d*0.5f}, {0,0, 1}, {0,1} },
        // Face 1: Left Spine (-X) — единая общая 3D-вершина с обложкой по ребру X=0, Z=+d/2
        { { 0.0f, -h*0.5f, -d*0.5f}, {-1,0,0}, {0,0} },
        { { 0.0f, -h*0.5f,  d*0.5f}, {-1,0,0}, {1,0} },
        { { 0.0f,  h*0.5f,  d*0.5f}, {-1,0,0}, {1,1} },
        { { 0.0f,  h*0.5f, -d*0.5f}, {-1,0,0}, {0,1} },
        // Face 2: Back Inlay (-Z) — задняя крышка для отображения текста песни!
        { {    w, -h*0.5f, -d*0.5f}, {0,0,-1}, {0,0} },
        { { 0.0f, -h*0.5f, -d*0.5f}, {0,0,-1}, {1,0} },
        { { 0.0f,  h*0.5f, -d*0.5f}, {0,0,-1}, {1,1} },
        { {    w,  h*0.5f, -d*0.5f}, {0,0,-1}, {0,1} },
        // Face 3: Right (+X)
        { {    w, -h*0.5f,  d*0.5f}, { 1,0,0}, {0,0} },
        { {    w, -h*0.5f, -d*0.5f}, { 1,0,0}, {1,0} },
        { {    w,  h*0.5f, -d*0.5f}, { 1,0,0}, {1,1} },
        { {    w,  h*0.5f,  d*0.5f}, { 1,0,0}, {0,1} },
        // Face 4: Top (+Y)
        { { 0.0f,  h*0.5f,  d*0.5f}, {0, 1,0}, {0,0} },
        { {    w,  h*0.5f,  d*0.5f}, {0, 1,0}, {1,0} },
        { {    w,  h*0.5f, -d*0.5f}, {0, 1,0}, {1,1} },
        { { 0.0f,  h*0.5f, -d*0.5f}, {0, 1,0}, {0,1} },
        // Face 5: Bottom (-Y)
        { { 0.0f, -h*0.5f, -d*0.5f}, {0,-1,0}, {0,0} },
        { {    w, -h*0.5f, -d*0.5f}, {0,-1,0}, {1,0} },
        { {    w, -h*0.5f,  d*0.5f}, {0,-1,0}, {1,1} },
        { { 0.0f, -h*0.5f,  d*0.5f}, {0,-1,0}, {0,1} }
    };

    std::vector<uint32_t> bInds;
    // Keep the back face last so the shelf can draw only the other faces in one call.
    for (uint32_t i : {1u, 0u, 3u, 4u, 5u, 2u}) {
        uint32_t off = i * 4;
        bInds.insert(bInds.end(), {off, off + 1, off + 2, off, off + 2, off + 3});
    }

    glGenVertexArrays(1, &m_boxVAO);
    glGenBuffers(1, &m_boxVBO);
    glGenBuffers(1, &m_boxEBO);
    glBindVertexArray(m_boxVAO);
    glBindBuffer(GL_ARRAY_BUFFER, m_boxVBO);
    glBufferData(GL_ARRAY_BUFFER, bVerts.size() * sizeof(Vertex), bVerts.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_boxEBO);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, bInds.size() * sizeof(uint32_t), bInds.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)12);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)24);
    glEnableVertexAttribArray(2);

    float badgeH = h * 0.33f;
    std::vector<Vertex> badgeVerts = {
        { { 0.0f, -h*0.5f,          d*0.5f + 0.0002f}, {0,0,1}, {0,0} },
        { {    w, -h*0.5f,          d*0.5f + 0.0002f}, {0,0,1}, {1,0} },
        { {    w, -h*0.5f + badgeH, d*0.5f + 0.0002f}, {0,0,1}, {1,1} },
        { { 0.0f, -h*0.5f + badgeH, d*0.5f + 0.0002f}, {0,0,1}, {0,1} }
    };
    glGenVertexArrays(1, &m_badgeVAO);
    glGenBuffers(1, &m_badgeVBO);
    glBindVertexArray(m_badgeVAO);
    glBindBuffer(GL_ARRAY_BUFFER, m_badgeVBO);
    glBufferData(GL_ARRAY_BUFFER, badgeVerts.size() * sizeof(Vertex), badgeVerts.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)12);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)24);
    glEnableVertexAttribArray(2);

    std::vector<Vertex> sVerts = {
        { {-1.0f, 0.0f, -1.0f}, {0,1,0}, {0,0} },
        { {-1.0f, 0.0f,  1.0f}, {0,1,0}, {0,1} },
        { { 1.0f, 0.0f,  1.0f}, {0,1,0}, {1,1} },
        { { 1.0f, 0.0f, -1.0f}, {0,1,0}, {1,0} }
    };
    glGenVertexArrays(1, &m_shadowVAO);
    glGenBuffers(1, &m_shadowVBO);
    glBindVertexArray(m_shadowVAO);
    glBindBuffer(GL_ARRAY_BUFFER, m_shadowVBO);
    glBufferData(GL_ARRAY_BUFFER, sVerts.size() * sizeof(Vertex), sVerts.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)12);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)24);
    glEnableVertexAttribArray(2);

    // Геометрия нежного 3D-отражения (лицевая обложка + боковой корешок) в лакированном полу под CD-боксом
    float reflH = h * 0.42f;
    std::vector<Vertex> reflVerts = {
        // Quad 0: Отражение лицевой обложки (+Z, aNormal = {0, 0, 1} -> vNormal.y == 0.0)
        { { 0.0f, -h*0.5f - reflH, d*0.5f}, {0,0,1}, {0.0f, 1.0f} },
        { {    w, -h*0.5f - reflH, d*0.5f}, {0,0,1}, {1.0f, 1.0f} },
        { {    w, -h*0.5f,         d*0.5f}, {0,0,1}, {1.0f, 0.0f} },
        { { 0.0f, -h*0.5f,         d*0.5f}, {0,0,1}, {0.0f, 0.0f} },

        // Quad 1: Отражение боковой грани/корешка (-X, aNormal = {0, 1, 0} -> vNormal.y == 1.0)
        { { 0.0f, -h*0.5f - reflH, -d*0.5f}, {0,1,0}, {0.0f, 1.0f} },
        { { 0.0f, -h*0.5f - reflH,  d*0.5f}, {0,1,0}, {1.0f, 1.0f} },
        { { 0.0f, -h*0.5f,          d*0.5f}, {0,1,0}, {1.0f, 0.0f} },
        { { 0.0f, -h*0.5f,         -d*0.5f}, {0,1,0}, {0.0f, 0.0f} }
    };
    std::vector<uint32_t> reflInds = {
        0, 1, 2, 0, 2, 3,  // Quad 0: Обложка
        4, 5, 6, 4, 6, 7   // Quad 1: Боковой корешок
    };

    glGenVertexArrays(1, &m_reflVAO);
    glGenBuffers(1, &m_reflVBO);
    glGenBuffers(1, &m_reflEBO);
    glBindVertexArray(m_reflVAO);
    glBindBuffer(GL_ARRAY_BUFFER, m_reflVBO);
    glBufferData(GL_ARRAY_BUFFER, reflVerts.size() * sizeof(Vertex), reflVerts.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_reflEBO);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, reflInds.size() * sizeof(uint32_t), reflInds.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)12);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)24);
    glEnableVertexAttribArray(2);
}

bool Renderer::init() {
    glEnable(GL_MULTISAMPLE);
    m_invalidateFramebuffer = loadInvalidateFramebufferProc();
    compileShaders();
    if (!m_bgShader || !m_caseShader || !m_caseOpaqueShader || !m_shadowShader || !m_fxaaShader) {
        return false;
    }
    buildGeometry();
    resize(1380, 800);
    return true;
}

glm::vec2 Renderer::getBoxBottomScreenPos(int slotIndex, float hoverWeight, float shelfScroll) const {
    glm::vec4 viewport(0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height));
    float xPos = kStartX + (static_cast<float>(slotIndex) * kSpacing) - shelfScroll;
    float curY = hoverWeight * 0.22f;

    glm::vec3 worldPt(
        xPos + (0.32f * kCos45 + 0.04f * kCos45),
        curY - 0.72f,
        -0.32f * kCos45 + 0.04f * kCos45
    );
    glm::vec3 screenPt = glm::project(worldPt, m_view, m_proj, viewport);
    return glm::vec2(screenPt.x, static_cast<float>(m_height) - screenPt.y);
}

glm::vec2 Renderer::getBoxTopScreenPos(int slotIndex, float hoverWeight, float shelfScroll) const {
    glm::vec4 viewport(0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height));
    float xPos = kStartX + (static_cast<float>(slotIndex) * kSpacing) - shelfScroll;
    float curY = hoverWeight * 0.22f;

    glm::vec3 worldPt(
        xPos + 0.16f * kCos45,
        curY + 0.72f,
        -0.16f * kCos45
    );
    glm::vec3 screenPt = glm::project(worldPt, m_view, m_proj, viewport);
    return glm::vec2(screenPt.x, static_cast<float>(m_height) - screenPt.y);
}

glm::vec4 Renderer::getBoxScreenRect(int slotIndex, float hoverWeight, float shelfScroll) const {
    const float xPos = kStartX + static_cast<float>(slotIndex) * kSpacing - shelfScroll;
    const float curY = hoverWeight * 0.22f;
    glm::mat4 model = glm::translate(glm::mat4(1.0f), glm::vec3(xPos, curY, 0.0f));
    model = glm::rotate(model, glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::mat4 mvp = m_proj * m_view * model;
    float minX = 1.0e30f, minY = 1.0e30f, maxX = -1.0e30f, maxY = -1.0e30f;
    const float xs[2] = {0.0f, kBoxW};
    const float ys[2] = {-kBoxH * 0.5f, kBoxH * 0.5f};
    const float zs[2] = {-kBoxD * 0.5f, kBoxD * 0.5f};
    for (float x : xs) {
        for (float y : ys) {
            for (float z : zs) {
                const glm::vec4 clip = mvp * glm::vec4(x, y, z, 1.0f);
                if (std::abs(clip.w) <= 1.0e-5f) continue;
                const glm::vec3 ndc = glm::vec3(clip) / clip.w;
                const float sx = (ndc.x * 0.5f + 0.5f) * static_cast<float>(m_width);
                const float sy = (1.0f - (ndc.y * 0.5f + 0.5f)) * static_cast<float>(m_height);
                minX = std::min(minX, sx);
                maxX = std::max(maxX, sx);
                minY = std::min(minY, sy);
                maxY = std::max(maxY, sy);
            }
        }
    }
    if (minX > maxX || minY > maxY) return glm::vec4(0.0f);
    return glm::vec4(minX, minY, maxX, maxY);
}

static glm::vec4 projectInspectBoxRect(const glm::mat4& clipFromBox, int width, int height) {
    const auto project = [&](float x, float y) {
        const glm::vec4 clip = clipFromBox * glm::vec4(x, y, -kBoxD * 0.5f, 1.0f);
        return glm::vec2((1.0f + clip.x / clip.w) * (width * 0.5f),
                         (1.0f - clip.y / clip.w) * (height * 0.5f));
    };
    const float padX = kBoxW * 0.025f;
    const float halfH = kBoxH * 0.475f;
    const glm::vec2 topLeft = project(kBoxW - padX, halfH);
    const glm::vec2 topRight = project(padX, halfH);
    const glm::vec2 bottomLeft = project(kBoxW - padX, -halfH);
    const glm::vec2 bottomRight = project(padX, -halfH);

    // Вписываем плоский интерфейс в перспективную проекцию крышки.
    const auto [topMinX, topMaxX] = std::minmax(topLeft.x, topRight.x);
    const auto [bottomMinX, bottomMaxX] = std::minmax(bottomLeft.x, bottomRight.x);
    return glm::vec4(std::max(topMinX, bottomMinX), std::max(topLeft.y, topRight.y),
                     std::min(topMaxX, bottomMaxX), std::min(bottomLeft.y, bottomRight.y));
}

glm::vec4 Renderer::getInspectBoxScreenRect() const {
    return projectInspectBoxRect(m_proj * m_view * m_inspectModel, m_width, m_height);
}

glm::vec4 Renderer::getFinalInspectBoxScreenRect() const {
    glm::mat4 finalModel(1.0f);
    finalModel = glm::translate(finalModel, kInspectCenter);
    finalModel = glm::rotate(finalModel, glm::radians(180.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    finalModel = glm::scale(finalModel, glm::vec3(kInspectTargetScale));
    finalModel = glm::translate(finalModel, glm::vec3(-kBoxW * 0.5f, 0.0f, 0.0f));
    return projectInspectBoxRect(m_proj * m_view * finalModel, m_width, m_height);
}

bool Renderer::isInspectTrackOffscreen(int trackIdx, const std::vector<int>& visibleIndices, float shelfScroll) const {
    if (m_width <= 0 || m_height <= 0 || visibleIndices.empty()) return false;
    const int inspectSlot = findVisibleSlot(trackIdx);
    const float aspect = static_cast<float>(m_width) / static_cast<float>(m_height);
    const float halfW = 1.40f * aspect;
    const float minCullX = -halfW - 1.45f;
    const float maxCullX = halfW + 0.40f;
    const int slotCount = static_cast<int>(visibleIndices.size());
    int firstSlot = static_cast<int>(std::floor((minCullX + shelfScroll - kStartX) / kSpacing)) - 1;
    int lastSlot = static_cast<int>(std::ceil((maxCullX + shelfScroll - kStartX) / kSpacing)) + 1;
    firstSlot = std::max(0, firstSlot);
    lastSlot = std::min(slotCount - 1, lastSlot);
    return inspectSlot < firstSlot || inspectSlot > lastSlot;
}

std::array<glm::vec2, 4> Renderer::getInspectBackdropQuad() const {
    const glm::mat4 mvp = m_proj * m_view * m_inspectModel;
    const auto project = [&](float x, float y) {
        const glm::vec4 clip = mvp * glm::vec4(x, y, -kBoxD * 0.5f, 1.0f);
        const float w = std::abs(clip.w) > 1.0e-5f ? clip.w : 1.0e-5f;
        return glm::vec2((1.0f + clip.x / w) * (m_width * 0.5f),
                         (1.0f - clip.y / w) * (m_height * 0.5f));
    };
    const float inset = 0.015f;
    const float leftX = kBoxW * (1.0f - inset);
    const float rightX = kBoxW * inset;
    const float topY = kBoxH * (0.5f - inset);
    const float bottomY = -kBoxH * (0.5f - inset);
    return { project(leftX, topY), project(rightX, topY), project(rightX, bottomY), project(leftX, bottomY) };
}

glm::vec3 Renderer::getCurrentAccent() const {
    if (m_accentTransitionProg >= 1.0f) {
        return m_targetAccent;
    }
    float p = std::clamp(m_accentTransitionProg, 0.0f, 1.0f);
    float ease = p * p * (3.0f - 2.0f * p);
    return glm::mix(m_prevAccent, m_targetAccent, ease);
}

glm::vec3 Renderer::getAccentAtScreenPos(const glm::vec2& screenPos) const {
    if (m_accentTransitionProg >= 1.0f) {
        return m_targetAccent;
    }
    float u = (m_width > 0) ? (screenPos.x / static_cast<float>(m_width)) : 0.5f;
    float v = (m_height > 0) ? ((static_cast<float>(m_height) - screenPos.y) / static_cast<float>(m_height)) : 0.5f;
    float aspect = (m_height > 0) ? (static_cast<float>(m_width) / static_cast<float>(m_height)) : 1.777f;

    glm::vec2 dOrigin(u - m_accentOrigin.x, v - m_accentOrigin.y);
    dOrigin.x *= aspect;
    float dist = glm::length(dOrigin);

    float p = glm::clamp(m_accentTransitionProg, 0.0f, 1.0f);
    float ease = p * p * (3.0f - 2.0f * p);
    float waveRadius = glm::mix(-0.20f, 2.30f, ease);

    float fillAlpha = (1.0f - glm::smoothstep(waveRadius - 0.55f, waveRadius + 0.12f, dist)) * glm::smoothstep(0.0f, 0.12f, p);
    float crestDist = std::abs(dist - (waveRadius - 0.12f));
    float crest = std::exp(-crestDist * crestDist * 16.0f) * (1.0f - ease) * glm::smoothstep(0.0f, 0.15f, p) * 0.32f;

    glm::vec3 col = glm::mix(m_prevAccent, m_targetAccent, fillAlpha) + m_targetAccent * crest;
    return glm::clamp(col, 0.0f, 1.0f);
}

int Renderer::pickTrack(double mouseX,
                        double mouseY,
                        const std::vector<int>& visibleIndices,
                        const std::vector<float>& hoverWeights,
                        float shelfScroll) const {
    if (visibleIndices.empty() || m_width <= 0 || m_height <= 0) return -1;

    glm::vec4 viewport(0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height));
    float winX = static_cast<float>(mouseX);
    float winY = static_cast<float>(m_height) - static_cast<float>(mouseY);

    glm::vec3 rayNear = glm::unProject(glm::vec3(winX, winY, 0.0f), m_view, m_proj, viewport);
    glm::vec3 rayFar  = glm::unProject(glm::vec3(winX, winY, 1.0f), m_view, m_proj, viewport);
    glm::vec3 rayDir  = glm::normalize(rayFar - rayNear);

    const float localDirX = (rayDir.x - rayDir.z) * kCos45;
    const float localDirY = rayDir.y;
    const float localDirZ = (rayDir.x + rayDir.z) * kCos45;
    const float localDir[3] = {localDirX, localDirY, localDirZ};

    const float bMin[3] = {-0.04f, -kBoxH * 0.52f, -kBoxD * 0.75f};
    const float bMax[3] = {kBoxW * 0.95f, kBoxH * 0.52f + 0.24f, kBoxD * 0.75f};

    int bestTrack = -1;
    float bestT = 1e9f;

    float aspect = (m_height > 0) ? (static_cast<float>(m_width) / static_cast<float>(m_height)) : 1.777f;
    float halfW = 1.40f * aspect;
    float minCullX = -halfW - 1.45f;
    float maxCullX =  halfW + 0.40f;

    const int slotCount = static_cast<int>(visibleIndices.size());
    int firstSlot = static_cast<int>(std::floor((minCullX + shelfScroll - kStartX) / kSpacing)) - 1;
    int lastSlot  = static_cast<int>(std::ceil((maxCullX + shelfScroll - kStartX) / kSpacing)) + 1;
    firstSlot = std::max(0, firstSlot);
    lastSlot = std::min(slotCount - 1, lastSlot);

    for (int slot = firstSlot; slot <= lastSlot; ++slot) {
        float xPos = kStartX + (static_cast<float>(slot) * kSpacing) - shelfScroll;
        if (xPos < minCullX || xPos > maxCullX) continue;

        int realIdx = visibleIndices[slot];
        // Хит-тест для стабильного курсора: луч проверяется относительно базовой линии полки (curY = 0.0f).
        // Это исключает паразитный сдвиг хитбокса при подъёме карточки и взаимное дребезжание соседних кейсов!
        float curY = 0.0f;

        float dx = rayNear.x - xPos;
        float dy = rayNear.y - curY;
        float dz = rayNear.z;
        const float localOrig[3] = {
            (dx - dz) * kCos45,
            dy,
            (dx + dz) * kCos45
        };

        float tMin = -1e9f, tMax = 1e9f;
        bool hit = true;
        for (int axis = 0; axis < 3; ++axis) {
            if (std::abs(localDir[axis]) < 1e-6f) {
                if (localOrig[axis] < bMin[axis] || localOrig[axis] > bMax[axis]) {
                    hit = false;
                    break;
                }
            } else {
                float invD = 1.0f / localDir[axis];
                float t1 = (bMin[axis] - localOrig[axis]) * invD;
                float t2 = (bMax[axis] - localOrig[axis]) * invD;
                if (t1 > t2) std::swap(t1, t2);
                if (t1 > tMin) tMin = t1;
                if (t2 < tMax) tMax = t2;
                if (tMin > tMax) {
                    hit = false;
                    break;
                }
            }
        }

        if (hit && tMax > 0.0f && tMin < bestT) {
            bestT = tMin;
            bestTrack = realIdx;
        }
    }

    return bestTrack;
}

Renderer::ShelfRemoval Renderer::removalPose(int track, int slot, float scroll, float hover, float playingLift) const {
    return {track, slot, kStartX + slot * kSpacing - scroll, hover * 0.22f + playingLift, hover * 0.45f};
}

// Negative local X runs along the cover toward the camera and screen left.
static const glm::vec3 kRemovalAxis(-kCos45, 0.0f, kCos45);

glm::vec2 Renderer::removalCenter(const ShelfRemoval& removal, float distance) const {
    const glm::vec3 center(removal.anchorX + 0.5f * kBoxW * kCos45, removal.lift,
                           -0.5f * kBoxW * kCos45);
    const glm::vec4 clip = m_proj * m_view * glm::vec4(center + distance * kRemovalAxis, 1.0f);
    return {(clip.x / clip.w + 1.0f) * 0.5f * m_width, (1.0f - clip.y / clip.w) * 0.5f * m_height};
}

float Renderer::removalDistance(const ShelfRemoval& removal, float screenX) const {
    if (m_width <= 0) return 0.0f;
    const glm::mat4 projection = m_proj * m_view;
    const glm::vec4 start = projection * glm::vec4(
        removal.anchorX + 0.5f * kBoxW * kCos45, removal.lift, -0.5f * kBoxW * kCos45, 1.0f);
    const glm::vec4 direction = projection * glm::vec4(kRemovalAxis, 0.0f);
    if (screenX >= (start.x / start.w + 1.0f) * 0.5f * m_width) return 0.0f;
    const float x = 2.0f * screenX / m_width - 1.0f;
    const float divisor = direction.x - x * direction.w;
    const float limit = direction.w < 0.0f ? std::max(0.0f, (start.w - 1.4f) / -direction.w) : 5.0f;
    if (std::abs(divisor) < 0.00001f) return limit;
    const float distance = (x * start.w - start.x) / divisor;
    return distance >= 0.0f ? std::min(distance, limit) : limit;
}

std::size_t Renderer::framebufferBytes() const {
    const auto pixels = static_cast<std::size_t>(m_width) * m_height;
    return pixels * 8 * (m_msaaFBO ? m_samples : (m_sceneFBO ? 1 : 0));
}

void Renderer::renderShelf(const std::vector<TrackData>& playlist,
                           const CoverTextureCache& covers,
                           const std::vector<int>& visibleIndices,
                           const std::vector<float>& hoverWeights,
                           float shelfScroll,
                           int selectedIndex,
                           int activePlayingIndex,
                           int rouletteHighlightIndex,
                           float discFlightProgress,
                           float inspectProgress,
                           float inspectFrontFlip,
                           float pulseTime,
                           const glm::vec3& themeAccent,
                           const ShelfRemoval& removal,
                           const glm::vec2& dockCoverCenter,
                           float dockCoverSize,
                           RenderProfiler* profiler) {
    m_visiblePlayingCase = false;
    // Если MSAA недоступен на этой видеокарте — прозрачно используем FXAA.
    const bool useMSAA = (m_aaMode == AAMode::MSAA && m_msaaFBO != 0);
    if (m_aaMode == AAMode::MSAA && !useMSAA) {
        static bool s_warnedNoMsaa = false;
        if (!s_warnedNoMsaa) {
            std::cerr << "MSAA is not available; falling back to FXAA." << std::endl;
            s_warnedNoMsaa = true;
        }
    }

    if (useMSAA) {
        glBindFramebuffer(GL_FRAMEBUFFER, m_msaaFBO);
    } else if (m_sceneFBO) {
        glBindFramebuffer(GL_FRAMEBUFFER, m_sceneFBO);
    } else {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    glViewport(0, 0, m_width, m_height);
    // Очищаем только буфер глубины (фон полностью перекрывает цвет без необходимости повторной заливки)
    glClear(GL_DEPTH_BUFFER_BIT);

    // 0. Отрисовка студийного фона с плавным пространственным заполнением акцентным цветом при смене трека
    if (m_firstAccentFrame) {
        m_firstAccentFrame = false;
        m_lastPulseTime = pulseTime;
        m_prevAccent = themeAccent;
        m_targetAccent = themeAccent;
        m_accentTransitionProg = 1.0f;
        m_lastAccentTrack = (rouletteHighlightIndex >= 0) ? rouletteHighlightIndex : ((activePlayingIndex >= 0) ? activePlayingIndex : selectedIndex);
    }

    float dt = std::clamp(pulseTime - m_lastPulseTime, 0.0f, 0.1f);
    m_lastPulseTime = pulseTime;

    int currentTrack = (rouletteHighlightIndex >= 0) ? rouletteHighlightIndex : ((activePlayingIndex >= 0) ? activePlayingIndex : selectedIndex);
    bool trackChanged = (currentTrack != m_lastAccentTrack && currentTrack >= 0);
    bool colorChanged = (glm::distance(m_targetAccent, themeAccent) > 0.02f);

    if (trackChanged || colorChanged) {
        // Если предыдущая волна ещё не завершилась, фиксируем текущий видимый цвет в точке переключения
        m_prevAccent = getCurrentAccent();
        m_targetAccent = themeAccent;
        m_accentTransitionProg = 0.0f;
        m_lastAccentTrack = currentTrack;

        // Вычисляем экранный эпицентр волны света (позиция активного CD-бокса)
        if (inspectProgress > 0.01f) {
            m_accentOrigin = glm::vec2(0.5f, 0.46f);
        } else if (currentTrack >= 0 && currentTrack < static_cast<int>(playlist.size())) {
            const int visibleSlot = findVisibleSlot(currentTrack);
            if (visibleSlot >= 0) {
                glm::vec2 boxPt = getBoxTopScreenPos(visibleSlot, 0.0f, shelfScroll);
                float u = boxPt.x / static_cast<float>(m_width);
                float v = (static_cast<float>(m_height) - boxPt.y) / static_cast<float>(m_height);
                m_accentOrigin = glm::vec2(std::clamp(u, 0.08f, 0.92f), std::clamp(v, 0.22f, 0.68f));
            } else {
                m_accentOrigin = glm::vec2(0.5f, 0.45f);
            }
        } else {
            m_accentOrigin = glm::vec2(0.5f, 0.45f);
        }
    }

    if (m_accentTransitionProg < 1.0f) {
        // Плавное заполнение сцены длится ~1.2 секунды
        m_accentTransitionProg = std::min(1.0f, m_accentTransitionProg + dt / 1.2f);
    }

    const float aspect = static_cast<float>(m_width) / m_height;
    {
    RenderProfiler::Scope timing(profiler, RenderStage::Background);
    glDisable(GL_MULTISAMPLE);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glUseProgram(m_bgShader);
    glUniform3fv(m_bgLocAccent, 1, glm::value_ptr(m_targetAccent));
    glUniform3fv(m_bgLocPrevAccent, 1, glm::value_ptr(m_prevAccent));
    glUniform1f(m_bgLocTransition, m_accentTransitionProg);
    glUniform2fv(m_bgLocOrigin, 1, glm::value_ptr(m_accentOrigin));
    glUniform1f(m_bgLocAspect, aspect);
    glUniform1f(m_bgLocThemeProgress, m_themeProgress);
    glUniform2f(m_bgLocGlowCenter, 0.50f + 0.05f * std::sin(pulseTime * 0.30f), 0.50f);
    glBindVertexArray(m_bgVAO);
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
    if (profiler) profiler->draw(2);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    }

    if (m_aaMode == AAMode::MSAA) {
        glEnable(GL_MULTISAMPLE);
    } else {
        glDisable(GL_MULTISAMPLE);
    }

    m_visibleCases.clear();

    if (!visibleIndices.empty()) {
        const int inspectTrackIdx = (activePlayingIndex >= 0 && activePlayingIndex < static_cast<int>(playlist.size()))
            ? activePlayingIndex
            : 0;
        const float shelfDimOpacity = 1.0f;
        const float shelfPushBackZ = 0.0f;

        // Frustum culling: вычисляем диапазон видимых слотов, а не перебираем весь плейлист.
        // Для медиатеки в 10k треков это убирает O(N) обход каждый кадр.
        const float halfW = 1.40f * aspect;
        const float minCullX = -halfW - 1.45f;
        const float maxCullX = halfW + 0.40f;
        const int slotCount = static_cast<int>(visibleIndices.size());

        int firstSlot = static_cast<int>(std::floor((minCullX + shelfScroll - kStartX) / kSpacing)) - 1;
        int lastSlot  = static_cast<int>(std::ceil((maxCullX + shelfScroll - kStartX) / kSpacing)) + 1;
        firstSlot = std::max(0, firstSlot);
        lastSlot = std::min(slotCount - 1, lastSlot + (removal.gap > 0.0f ? 1 : 0));

        auto findSlot = [&](int trackIdx) -> int {
            return findVisibleSlot(trackIdx);
        };

        const bool inspecting = inspectProgress > 0.0f;
        const int detachedTrack = inspecting ? inspectTrackIdx : -1;
        const bool drawShelfReflections = m_reflectionsEnabled && m_reflVAO != 0;
        const float detachedReflectionOpacity = 1.0f - glm::smoothstep(0.0f, 0.60f, inspectProgress);
        const bool flying = !inspecting && selectedIndex >= 0 && selectedIndex < static_cast<int>(playlist.size())
                            && discFlightProgress > 0.001f && discFlightProgress < 0.995f;
        const int flyingSlot = flying ? findSlot(selectedIndex) : -1;
        const int inspectSlot = inspecting ? findSlot(inspectTrackIdx) : -1;
        const float playingLift = activePlayingIndex >= 0
            ? (1.0f - std::cos(pulseTime * 6.4f)) * 0.011f : 0.0f;
        auto shelfLift = [&](int trackIdx) {
            const float hover = trackIdx < static_cast<int>(hoverWeights.size()) ? hoverWeights[trackIdx] : 0.0f;
            return hover * 0.22f + (trackIdx == activePlayingIndex ? playingLift : 0.0f);
        };

        const auto clip = glm::transpose(m_proj * m_view);
        const glm::vec4 left = clip[3] + clip[0];
        const glm::vec4 right = clip[3] - clip[0];
        const auto shelfSupport = [](const glm::vec4& plane) {
            // Bounds include the rotated case, its reflection and the forward shadow quad.
            constexpr glm::vec3 min(-0.45f, -1.25f, -1.40f);
            constexpr glm::vec3 max(1.45f, 0.93f, 1.30f);
            return plane.w + std::max(plane.x * min.x, plane.x * max.x) +
                   std::max(plane.y * min.y, plane.y * max.y) +
                   std::max(plane.z * min.z, plane.z * max.z);
        };
        const float leftSupport = shelfSupport(left);
        const float rightSupport = shelfSupport(right);

        for (int slot = firstSlot; slot <= lastSlot; ++slot) {
            const int realIdx = visibleIndices[slot];
            if (realIdx == removal.track) continue;
            // Пока бокс на переднем плане, на полке остаётся только затухающее отражение.
            if (realIdx == detachedTrack && (!drawShelfReflections || detachedReflectionOpacity <= 0.0f)) continue;
            const float closingGap = removal.slot >= 0 && slot > removal.slot ? kSpacing * removal.gap : 0.0f;
            const float xPos = kStartX + (static_cast<float>(slot) * kSpacing) - shelfScroll - closingGap;
            if (left.x * xPos + leftSupport < 0.0f || right.x * xPos + rightSupport < 0.0f) continue;
            if (realIdx == activePlayingIndex && realIdx != detachedTrack) m_visiblePlayingCase = true;
            const float hW = (realIdx < static_cast<int>(hoverWeights.size())) ? hoverWeights[realIdx] : 0.0f;
            const float curY = shelfLift(realIdx);

            const float highlight = (realIdx == rouletteHighlightIndex) ? 1.0f : (hW * 0.45f);

            glm::mat4 baseM(1.0f);
            baseM = glm::translate(baseM, glm::vec3(xPos, curY, shelfPushBackZ));
            baseM = glm::rotate(baseM, glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f));

            m_visibleCases.push_back({realIdx, xPos, curY, highlight, baseM, covers.textureFor(playlist[realIdx])});
        }

    glUseProgram(m_caseShader);
    glUniformMatrix4fv(m_caseLocProj, 1, GL_FALSE, glm::value_ptr(m_proj));
    glUniformMatrix4fv(m_caseLocView, 1, GL_FALSE, glm::value_ptr(m_view));
    glUniform3fv(m_caseLocCamPos, 1, glm::value_ptr(m_camPos));
    glUniform1i(m_caseLocTex, 0);
    glActiveTexture(GL_TEXTURE0);

    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);

    // 1. БАТЧ: Мягкие тени на видимом полу перед рядом и в промежутках.
    // Рисуем до боксов и отражений, чтобы отражения оставались поверх тени.
    if (!m_visibleCases.empty() || removal.track >= 0) {
        RenderProfiler::Scope timing(profiler, RenderStage::Shadows);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDepthMask(GL_FALSE);
        glUseProgram(m_shadowShader);
        glUniform1f(m_shLocOpacity, 1.0f);
        glUniformMatrix4fv(m_shLocProj, 1, GL_FALSE, glm::value_ptr(m_proj));
        glUniformMatrix4fv(m_shLocView, 1, GL_FALSE, glm::value_ptr(m_view));
        glBindVertexArray(m_shadowVAO);

        std::array<glm::mat4, kShadowBatchSize> models;
        std::array<glm::vec4, kShadowBatchSize> styles;
        int count = 0;
        const auto flushShadows = [&] {
            if (count == 0) return;
            glUniformMatrix4fv(m_shLocModel, count, GL_FALSE, glm::value_ptr(models.front()));
            glUniform4fv(m_shLocStyle, count, glm::value_ptr(styles.front()));
            glDrawArraysInstanced(GL_TRIANGLE_FAN, 0, 4, count);
            if (profiler) profiler->draw(2, count);
            count = 0;
        };
        // Правило: не отправляем в GPU то, что целиком вне кадра.
        const auto shadowVisible = [&](const glm::mat4& model) {
            static constexpr glm::vec4 corners[4] = {
                {-1.0f, 0.0f, -1.0f, 1.0f}, {1.0f, 0.0f, -1.0f, 1.0f},
                {1.0f, 0.0f, 1.0f, 1.0f}, {-1.0f, 0.0f, 1.0f, 1.0f}
            };
            float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
            const glm::mat4 mvp = m_proj * m_view * model;
            int behind = 0;
            for (const auto& corner : corners) {
                const glm::vec4 clip = mvp * corner;
                if (clip.w <= 0.0f) {
                    ++behind;
                    continue;
                }
                const glm::vec2 ndc(clip.x / clip.w, clip.y / clip.w);
                minX = (std::min)(minX, ndc.x); maxX = (std::max)(maxX, ndc.x);
                minY = (std::min)(minY, ndc.y); maxY = (std::max)(maxY, ndc.y);
            }
            if (behind == 4) return false;      // квад целиком за камерой
            if (behind > 0) return true;        // пересекает near-плоскость — консервативно рисуем
            return !(maxX < -1.0f || minX > 1.0f || maxY < -1.0f || minY > 1.0f);
        };

        for (const auto& item : m_visibleCases) {
            int realIdx = item.trackIdx;
            if (realIdx == detachedTrack) continue;
            float hW = (realIdx < static_cast<int>(hoverWeights.size())) ? hoverWeights[realIdx] : 0.0f;

            // Тень всегда нейтральная: цветной акцент под играющим/подсвеченным
            // боксом выбивался из тёмного пола и читался как цветное пятно.
            const glm::vec3 shadowCol(0.008f, 0.010f, 0.016f);

            glm::mat4 sm = glm::translate(glm::mat4(1.0f), glm::vec3(item.xPos, -0.688f, shelfPushBackZ));
            sm = glm::rotate(sm, glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            sm = glm::translate(sm, glm::vec3(0.74f, 0.0f, 0.42f));
            sm = glm::scale(sm, glm::vec3(0.95f, 1.0f, 0.78f));
            if (!shadowVisible(sm)) continue;
            models[count] = sm;
            styles[count] = glm::vec4(shadowCol, hW + inspectProgress * 0.5f);
            if (++count == kShadowBatchSize) flushShadows();
        }
        flushShadows();
        if (removal.track >= 0 && removal.opacity > 0.0f) {
            glm::mat4 shadow = glm::translate(glm::mat4(1.0f),
                glm::vec3(removal.anchorX, -0.688f, 0.0f) + removal.distance * kRemovalAxis);
            shadow = glm::rotate(shadow, glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            shadow = glm::translate(shadow, glm::vec3(0.74f, 0.0f, 0.42f));
            shadow = glm::scale(shadow, glm::vec3(0.95f, 1.0f, 0.78f));
            if (shadowVisible(shadow)) {
                const glm::vec4 style(glm::vec3(0.008f, 0.010f, 0.016f), removal.highlight / 0.45f);
                glUniform1f(m_shLocOpacity, removal.opacity);
                glUniformMatrix4fv(m_shLocModel, 1, GL_FALSE, glm::value_ptr(shadow));
                glUniform4fv(m_shLocStyle, 1, glm::value_ptr(style));
                glDrawArraysInstanced(GL_TRIANGLE_FAN, 0, 4, 1);
                if (profiler) profiler->draw(2);
                glUniform1f(m_shLocOpacity, 1.0f);
            }
        }
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);

        glUseProgram(m_caseShader);
        glUniformMatrix4fv(m_caseLocProj, 1, GL_FALSE, glm::value_ptr(m_proj));
        glUniformMatrix4fv(m_caseLocView, 1, GL_FALSE, glm::value_ptr(m_view));
        glUniform3fv(m_caseLocCamPos, 1, glm::value_ptr(m_camPos));
        glUniform1i(m_caseLocTex, 0);
        glActiveTexture(GL_TEXTURE0);
    }

    // Keep shelf order across batch boundaries, including the two alpha passes.
    if (!m_visibleCases.empty()) {
        std::array<glm::mat4, kShadowBatchSize> models;
        std::array<glm::vec4, kShadowBatchSize> styles;
        std::array<GLint, kShadowBatchSize> slots;
        std::array<GLuint, kShelfTextureSlots> textures;
        std::array<GLuint, kShelfTextureSlots> boundTextures;
        boundTextures.fill(~GLuint{0});
        int count = 0;
        int textureCount = 0;

        const auto flush = [&](int pass) {
            if (count == 0) return;
            for (int slot = 0; slot < textureCount; ++slot) {
                if (boundTextures[slot] == textures[slot]) continue;
                glActiveTexture(GL_TEXTURE0 + slot);
                glBindTexture(GL_TEXTURE_2D, textures[slot]);
                if (profiler) profiler->bind();
                boundTextures[slot] = textures[slot];
            }
            if (pass < 0) {
                glUniform1i(m_caseOpaqueLocShelfBatch, GL_TRUE);
                glUniformMatrix4fv(m_caseOpaqueLocShelfModels, count, GL_FALSE, glm::value_ptr(models.front()));
                glUniform4fv(m_caseOpaqueLocShelfStyles, count, glm::value_ptr(styles.front()));
                glUniform1iv(m_caseOpaqueLocShelfSlots, count, slots.data());
            } else {
                glUniform1i(m_caseLocShelfBatch, GL_TRUE);
                glUniformMatrix4fv(m_caseLocShelfModels, count, GL_FALSE, glm::value_ptr(models.front()));
                glUniform4fv(m_caseLocShelfStyles, count, glm::value_ptr(styles.front()));
                glUniform1iv(m_caseLocShelfSlots, count, slots.data());
            }
            if (pass == 4) {
                glDrawArraysInstanced(GL_TRIANGLE_FAN, 0, 4, count);
            } else {
                glDrawElementsInstanced(GL_TRIANGLES, pass == 6 ? 12 : 30, GL_UNSIGNED_INT, nullptr, count);
            }
            if (profiler) profiler->draw(pass == 4 ? 2 : (pass == 6 ? 4 : 10), count);
            count = 0;
            textureCount = 0;
        };

        const auto drawShelfPass = [&](int pass, GLuint vao, RenderStage stage) {
            RenderProfiler::Scope timing(profiler, stage);
            if (pass < 0) {
                glUseProgram(m_caseOpaqueShader);
                glUniformMatrix4fv(m_caseOpaqueLocProj, 1, GL_FALSE, glm::value_ptr(m_proj));
                glUniformMatrix4fv(m_caseOpaqueLocView, 1, GL_FALSE, glm::value_ptr(m_view));
                glUniform3fv(m_caseOpaqueLocCamPos, 1, glm::value_ptr(m_camPos));
                glUniform1f(m_caseOpaqueLocOpacity, shelfDimOpacity);
                glUniform3f(m_caseOpaqueLocBaseColor, 0.15f, 0.17f, 0.22f);
            } else {
                glUseProgram(m_caseShader);
                glUniformMatrix4fv(m_caseLocProj, 1, GL_FALSE, glm::value_ptr(m_proj));
                glUniformMatrix4fv(m_caseLocView, 1, GL_FALSE, glm::value_ptr(m_view));
                glUniform3fv(m_caseLocCamPos, 1, glm::value_ptr(m_camPos));
                glUniform1i(m_caseLocTex, 0);
                glUniform1f(m_caseLocOpacity, shelfDimOpacity);
                glUniform3f(m_caseLocBaseColor, 0.15f, 0.17f, 0.22f);
                glUniform1i(m_caseLocType, pass);
            }
            glBindVertexArray(vao);
            for (size_t i = 0; i < m_visibleCases.size(); ++i) {
                // Neighboring cases overlap right over left. Submit the nearer faces
                // first for early depth rejection; alpha passes keep shelf order.
                const auto& item = m_visibleCases[pass < 0 ? m_visibleCases.size() - 1 - i : i];
                const int track = item.trackIdx;
                const auto& data = playlist[track];
                if (pass != 6 && track == detachedTrack) continue;
                const GLuint texture = pass == 4 ? data.badgeTex : item.coverTexture;
                if (pass == 4 && !texture) continue;
                if (pass == 6 && track == detachedTrack) {
                    // Its opacity is animated independently but must retain its blend order.
                    flush(pass);
                    glUniform1f(m_caseLocOpacity, detachedReflectionOpacity);
                }
                if (count == kShadowBatchSize) flush(pass);
                int slot = static_cast<int>(std::find(textures.begin(), textures.begin() + textureCount, texture) - textures.begin());
                if (slot == kShelfTextureSlots) {
                    flush(pass);
                    slot = 0;
                }
                if (slot == textureCount) textures[textureCount++] = texture;
                models[count] = item.modelMat;
                styles[count] = glm::vec4(data.accentColor, item.highlight);
                slots[count++] = slot;
                if (pass == 6 && track == detachedTrack) {
                    flush(pass);
                    glUniform1f(m_caseLocOpacity, shelfDimOpacity);
                }
            }
            flush(pass);
        };

        glDisable(GL_BLEND);
        drawShelfPass(-1, m_boxVAO, RenderStage::Cases);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDepthMask(GL_FALSE);
        if (drawShelfReflections) drawShelfPass(6, m_reflVAO, RenderStage::Reflections);
        drawShelfPass(4, m_badgeVAO, RenderStage::Badges);
        glUseProgram(m_caseShader);
        glUniform1i(m_caseLocShelfBatch, GL_FALSE);
        glActiveTexture(GL_TEXTURE0);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
    }

    auto drawSingleCase = [&](int trackIdx, const glm::mat4& modelMat, float opacity, float highlight, bool includeBackFace = false, bool drawReflection = true) {
        glUniform1f(m_caseLocOpacity, opacity);
        glUniform1f(m_caseLocHighlight, highlight);
        glUniform3fv(m_caseLocAccent, 1, glm::value_ptr(playlist[trackIdx].accentColor));
        glUniformMatrix4fv(m_caseLocModel, 1, GL_FALSE, glm::value_ptr(modelMat));

        if (opacity < 0.999f) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }

        glBindVertexArray(m_boxVAO);
        glBindTexture(GL_TEXTURE_2D, covers.textureFor(playlist[trackIdx]));
        if (profiler) profiler->bind();

        glUniform1i(m_caseLocType, -1);
        glUniform3f(m_caseLocBaseColor, 0.15f, 0.17f, 0.22f);
        glDrawElements(GL_TRIANGLES, includeBackFace ? 36 : 30, GL_UNSIGNED_INT, nullptr);
        if (profiler) profiler->draw(includeBackFace ? 12 : 10);

        // 4.1) Отражение в лакированном полу
        if (m_reflectionsEnabled && drawReflection && m_reflVAO != 0) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDepthMask(GL_FALSE);
            glUniform1i(m_caseLocType, 6);
            glBindVertexArray(m_reflVAO);
            glDrawElements(GL_TRIANGLES, 12, GL_UNSIGNED_INT, (void*)0);
            if (profiler) profiler->draw(4);
            glDepthMask(GL_TRUE);
            if (opacity >= 0.999f) glDisable(GL_BLEND);
        }

        // 5) Плашка с названием и исполнителем
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        if (playlist[trackIdx].badgeTex) {
            glUniform1i(m_caseLocType, 4);
            glBindTexture(GL_TEXTURE_2D, playlist[trackIdx].badgeTex);
            glBindVertexArray(m_badgeVAO);
            glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
            if (profiler) { profiler->bind(); profiler->draw(2); }
        }

        // 6) Акриловый глянец (в режиме детального осмотра 3D-бокса)
        if (includeBackFace) {
            glDepthMask(GL_FALSE);
            glUniform1i(m_caseLocType, 3);
            glm::mat4 glassM = glm::translate(modelMat, glm::vec3(0.0f, 0.0f, -0.0004f));
            glUniformMatrix4fv(m_caseLocModel, 1, GL_FALSE, glm::value_ptr(glassM));
            glBindVertexArray(m_boxVAO);
            // The inspected side is the back face, stored last in the index buffer.
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, (void*)(30 * sizeof(uint32_t)));
            if (profiler) profiler->draw(2);
            glDepthMask(GL_TRUE);
        }

        glDisable(GL_BLEND);
    };

    // 3. Анимация плавного перетекания выбранного бокса в нижний бар плеера (если не открыт режим просмотра оборота)
    {
    RenderProfiler::Scope timing(profiler, RenderStage::Animated);
    if (removal.track >= 0 && removal.opacity > 0.0f) {
        glm::mat4 model = glm::translate(glm::mat4(1.0f),
            glm::vec3(removal.anchorX, removal.lift, 0.0f) + removal.distance * kRemovalAxis);
        model = glm::rotate(model, glm::radians(45.0f), glm::vec3(0, 1, 0));
        drawSingleCase(removal.track, model, removal.opacity, removal.highlight);
    }
    if (flying && selectedIndex != removal.track) {
        const float ease = Animation::smootherStep(discFlightProgress);

        float startXPos = (flyingSlot >= 0)
            ? (kStartX + static_cast<float>(flyingSlot) * kSpacing - shelfScroll)
            : 0.0f;
        const glm::vec4 viewport(0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height));
        const glm::vec3 baseCenter(startXPos + kBoxW * 0.5f * kCos45, shelfLift(selectedIndex),
                                   -kBoxW * 0.5f * kCos45);
        const glm::vec3 start = glm::project(baseCenter, m_view, m_proj, viewport);
        const float targetDepth = glm::project(glm::vec3(0, 0, 0.85f), m_view, m_proj, viewport).z;
        // Обложка летит к центру дока и растворяется там, а не приземляется в слот миниатюры.
        const glm::vec3 landing(m_width * 0.5f, m_height - dockCoverCenter.y, targetDepth);
        // Мягкая дуга вверх в начале, затем плавное погружение к центру дока.
        const float t = glm::clamp(discFlightProgress, 0.0f, 1.0f);
        const float arc = 4.0f * t * (1.0f - t);
        glm::vec3 screen = glm::mix(start, landing, ease);
        screen.y -= 20.0f * arc;
        const glm::vec3 center = glm::unProject(screen, m_view, m_proj, viewport);
        const glm::vec3 coverTop = glm::unProject(landing + glm::vec3(0, dockCoverSize, 0), m_view, m_proj, viewport);
        const glm::vec3 coverBottom = glm::unProject(landing, m_view, m_proj, viewport);
        const float dockScale = glm::length(coverTop - coverBottom) / kBoxH;

        // Лёгкий «вдох» при отрыве от полки, затем уменьшение почти до точки, где бокс и растворяется.
        const float shrinkT = glm::smoothstep(0.10f, 0.88f, ease);
        const float breathe = 1.0f + 0.035f * std::sin(3.14159265f * t);
        const float curScale = glm::mix(1.0f, dockScale * 0.55f, shrinkT) * breathe;
        const float curYaw = glm::mix(45.0f, 0.0f, ease);
        const float bank = -5.0f * std::sin(3.14159265f * t) * (1.0f - 0.35f * ease);
        const float alpha = 1.0f - glm::smoothstep(0.44f, 0.90f, ease);

        glm::mat4 flyM = glm::translate(glm::mat4(1.0f), center);
        flyM = glm::rotate(flyM, glm::radians(bank), glm::vec3(0.0f, 0.0f, 1.0f));
        flyM = glm::rotate(flyM, glm::radians(curYaw), glm::vec3(0.0f, 1.0f, 0.0f));
        flyM = glm::scale(flyM, glm::vec3(curScale));
        flyM = glm::translate(flyM, glm::vec3(-kBoxW * 0.5f, 0.0f, 0.0f));

        drawSingleCase(selectedIndex, flyM, alpha, 0.6f, false, false);
    }

    // 4. КИНЕМАТОГРАФИЧНЫЙ 3D-ВЫЛЕТ И РАЗВОРОТ БОКСА НА 180° ЗАДНЕЙ СТОРОНОЙ К ЗРИТЕЛЮ (Режим Lyrics / Караоке)
    if (inspecting && inspectTrackIdx >= 0 && inspectTrackIdx < static_cast<int>(playlist.size())) {
        const float rawShelfX = (inspectSlot >= 0)
            ? (kStartX + static_cast<float>(inspectSlot) * kSpacing - shelfScroll)
            : 0.0f;
        const bool offscreenInspect = inspectSlot < firstSlot || inspectSlot > lastSlot;
        const float offscreenSide = (inspectSlot >= 0 && inspectSlot < firstSlot) ? -1.0f : 1.0f;

        const float ease = Animation::smootherStep(inspectProgress);

        glm::vec3 shelfCenter(
            rawShelfX + (kBoxW * 0.5f) * kCos45,
            shelfLift(inspectTrackIdx),
            -(kBoxW * 0.5f) * kCos45
        );
        if (offscreenInspect) {
            // Невидимый бокс не летит через всю сцену с полки: он сразу появляется
            // у ближнего края экрана с соответствующей стороны.
            const float edgeX = (5.6f - kInspectCenter.z) * 0.24933f * aspect + 0.40f;
            shelfCenter = glm::vec3(offscreenSide * edgeX, kInspectCenter.y, kInspectCenter.z);
        }
        glm::vec3 curCenter;
        const float arc = 4.0f * ease * (1.0f - ease);
        const float targetYaw = glm::mix(180.0f, 0.0f, Animation::smoothStep(inspectFrontFlip));
        float curYaw;
        float curScale = glm::mix(1.0f, kInspectTargetScale, ease);

        if (offscreenInspect) {
            curCenter = glm::mix(shelfCenter, kInspectCenter, ease);
            curCenter.y += arc * 0.07f;
            curScale += arc * 0.025f;
            curYaw = glm::mix(45.0f, targetYaw, ease);
        } else {
            // Плавная дуга: карточка выскальзывает из ряда влево-вперёд,
            // рано начинает разворот и без остановки выходит в центр.
            const float frontBlend = glm::clamp((180.0f - targetYaw) / 180.0f, 0.0f, 1.0f);
            const float blendArc = 4.0f * frontBlend * (1.0f - frontBlend);
            const glm::vec3 p1 = shelfCenter + glm::mix(
                glm::vec3(-1.491f, 0.0f, 1.236f),
                glm::vec3(-2.382f, 0.0f, 2.051f),
                frontBlend) + blendArc * glm::vec3(-kCos45, 0.0f, kCos45) * 0.20f;
            const glm::vec3 p2 = glm::mix(
                glm::vec3(0.270f + 1.160f * shelfCenter.x, 0.0f, 1.398f - 0.074f * shelfCenter.x),
                glm::vec3(0.209f + 1.094f * shelfCenter.x, 0.0f, 0.073f - 0.004f * shelfCenter.x),
                frontBlend);
            const float q = 1.0f - ease;
            const float b0 = q * q * q;
            const float b1 = 3.0f * q * q * ease;
            const float b2 = 3.0f * q * ease * ease;
            const float b3 = ease * ease * ease;
            curCenter = glm::vec3(
                b0 * shelfCenter.x + b1 * p1.x + b2 * p2.x + b3 * kInspectCenter.x,
                glm::mix(shelfCenter.y, kInspectCenter.y, ease),
                b0 * shelfCenter.z + b1 * p1.z + b2 * p2.z + b3 * kInspectCenter.z);
            const float yawEase = Animation::smoothStep(
                std::clamp((inspectProgress - 0.20f) / 0.72f, 0.0f, 1.0f));
            curYaw = glm::mix(45.0f, targetYaw, yawEase);
        }

        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDepthMask(GL_FALSE);
        glUseProgram(m_shadowShader);
        glUniform1f(m_shLocOpacity, ease);
        glUniformMatrix4fv(m_shLocProj, 1, GL_FALSE, glm::value_ptr(m_proj));
        glUniformMatrix4fv(m_shLocView, 1, GL_FALSE, glm::value_ptr(m_view));
        glBindVertexArray(m_shadowVAO);
        const glm::vec4 shadowStyle(glm::vec3(0.008f, 0.010f, 0.016f), 0.10f * (1.0f - ease));
        glUniform4fv(m_shLocStyle, 1, glm::value_ptr(shadowStyle));
        // Компактная контактная тень: без большого овала-«лужи» под вынесенным боксом.
        glm::mat4 inspShadowM = glm::translate(glm::mat4(1.0f), glm::vec3(curCenter.x, -0.688f, curCenter.z + 0.37f * curScale));
        inspShadowM = glm::scale(inspShadowM, glm::vec3(0.78f * curScale, 1.0f, 0.68f * curScale));
        glUniformMatrix4fv(m_shLocModel, 1, GL_FALSE, glm::value_ptr(inspShadowM));
        glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
        if (profiler) profiler->draw(2);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);

        // Восстанавливаем шейдер кейса
        glUseProgram(m_caseShader);
        glUniformMatrix4fv(m_caseLocProj, 1, GL_FALSE, glm::value_ptr(m_proj));
        glUniformMatrix4fv(m_caseLocView, 1, GL_FALSE, glm::value_ptr(m_view));
        glUniform3fv(m_caseLocCamPos, 1, glm::value_ptr(m_camPos));
        glUniform1i(m_caseLocTex, 0);
        glActiveTexture(GL_TEXTURE0);

        glm::mat4 inspM(1.0f);
        inspM = glm::translate(inspM, curCenter);
        inspM = glm::rotate(inspM, glm::radians(curYaw), glm::vec3(0.0f, 1.0f, 0.0f));
        inspM = glm::scale(inspM, glm::vec3(curScale));
        inspM = glm::translate(inspM, glm::vec3(-kBoxW * 0.5f, 0.0f, 0.0f));
        m_inspectModel = inspM;

        drawSingleCase(inspectTrackIdx, inspM, 1.0f, 0.35f * ease, true, false);
    }
    }
    }

    glDisable(GL_CULL_FACE);

    // Off draws straight to the back buffer; MSAA and FXAA still resolve as before.
    RenderProfiler::Scope resolve(profiler, RenderStage::Resolve);
    if (useMSAA) {
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, m_msaaFBO);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glBlitFramebuffer(0, 0, m_width, m_height, 0, 0, m_width, m_height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (profiler) profiler->blit();
        if (kUseMsaaInvalidateFramebuffer && m_invalidateFramebuffer != nullptr) {
            const GLenum attachments[2] = { GL_COLOR_ATTACHMENT0, m_msaaDepthAttachment };
            m_invalidateFramebuffer(GL_READ_FRAMEBUFFER, 2, attachments);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    } else if (m_sceneFBO) {
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glDisable(GL_BLEND);

        glUseProgram(m_fxaaShader);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, m_sceneColorTex);
        glUniform1i(m_fxaaLocTex, 0);
        glUniform2f(m_fxaaLocRcpFrame, 1.0f / static_cast<float>(m_width), 1.0f / static_cast<float>(m_height));

        glBindVertexArray(m_bgVAO);
        glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
        if (profiler) { profiler->bind(); profiler->draw(2); }

        glDepthMask(GL_TRUE);
        glEnable(GL_DEPTH_TEST);
    }
}
