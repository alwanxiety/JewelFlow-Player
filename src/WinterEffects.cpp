#include "WinterEffects.hpp"

#include <glad/glad.h>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>

namespace {

constexpr int kSnowInstanceCount = 80;
constexpr int kSnowFar = 45;
constexpr int kSnowMid = 25;
constexpr int kSnowNear = 10;
constexpr int kCapTexW = 3072;
constexpr int kCapTexH = 160;
constexpr float kCapTopExtent = 11.0f;
constexpr float kCapBottomExtent = 6.0f;
constexpr float kCapLogicalHeight = kCapTopExtent + kCapBottomExtent;
constexpr int kGlowTexSize = 64;

struct SnowInstance {
    float layer[4];  // baseX, baseY, speed, sizePx
    float params[4]; // opacity, swayAmp, swayFreq, phase
};

float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
float smooth01(float e0, float e1, float x) {
    const float t = clamp01((x - e0) / std::max(1.0e-5f, e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}

uint32_t hashU32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}
float hash01(int n, int seed) {
    return static_cast<float>(hashU32(static_cast<uint32_t>(n) * 374761393U +
                                      static_cast<uint32_t>(seed) * 668265263U) & 0xffffffU) /
           static_cast<float>(0xffffff);
}
float valueNoise(float x, int seed) {
    const int i = static_cast<int>(std::floor(x));
    const float f = x - static_cast<float>(i);
    const float u = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
    const float a = hash01(i, seed);
    const float b = hash01(i + 1, seed);
    return a + (b - a) * u;
}

GLuint compileShader(GLenum type, const char* src) {
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &src, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512]{};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        std::fprintf(stderr, "WinterEffects shader error: %s\n", log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

GLuint createProgram(const char* vs, const char* fs) {
    const GLuint v = compileShader(GL_VERTEX_SHADER, vs);
    if (!v) return 0;
    const GLuint f = compileShader(GL_FRAGMENT_SHADER, fs);
    if (!f) { glDeleteShader(v); return 0; }
    const GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512]{};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        std::fprintf(stderr, "WinterEffects link error: %s\n", log);
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

GLuint createTexture(int w, int h, const std::vector<uint8_t>& pixels) {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

const char* kSnowVS = R"GLSL(
#version 330 core
layout(location = 0) in vec2 aCorner;
layout(location = 1) in vec4 aLayer;
layout(location = 2) in vec4 aParams;
uniform vec2 uResolution;
uniform float uTime;
uniform float uAlpha;
out vec2 vUV;
out float vAlpha;
void main() {
    float pxScale = max(1.0, uResolution.y / 800.0);
    float y = fract(aLayer.y + uTime * aLayer.z);
    float sway = sin(uTime * aParams.z + aParams.w) * aParams.y
               + sin(uTime * aParams.z * 0.53 + aParams.w * 1.7) * aParams.y * 0.35;
    float x = clamp(aLayer.x + sway, 0.01, 0.99);
    float fadeIn = smoothstep(0.0, 0.055, y);
    float fadeOut = 1.0 - smoothstep(0.78, 0.985, y);
    vAlpha = aParams.x * fadeIn * fadeOut * uAlpha;
    float sizePx = aLayer.w * pxScale;
    vec2 ndc = vec2(x * 2.0 - 1.0, 1.0 - y * 2.0);
    ndc += (aCorner * 2.0 - 1.0) * vec2(sizePx / uResolution.x, sizePx / uResolution.y);
    gl_Position = vec4(ndc, 0.0, 1.0);
    vUV = aCorner;
}
)GLSL";

const char* kSnowFS = R"GLSL(
#version 330 core
in vec2 vUV;
in float vAlpha;
uniform vec3 uTint;
out vec4 oColor;
void main() {
    vec2 p = vUV * 2.0 - 1.0;
    float r2 = dot(p, p);
    if (r2 >= 1.0) discard;
    float falloff = clamp(1.0 - r2, 0.0, 1.0);
    float core = falloff * falloff;
    float a = (0.35 + 0.65 * core) * pow(falloff, 0.55) * vAlpha;
    if (a <= 0.001) discard;
    vec3 col = mix(uTint, vec3(1.0), 0.62 * core);
    oColor = vec4(col, a);
}
)GLSL";

void buildSnowInstances(std::array<SnowInstance, kSnowInstanceCount>& out) {
    uint32_t s = 0x9e3779b9U;
    auto next = [&]() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return static_cast<float>(s & 0xffffffU) / static_cast<float>(0xffffff);
    };
    for (int i = 0; i < kSnowInstanceCount; ++i) {
        float size = 1.0f, opacity = 0.4f, speed = 0.03f, sway = 0.003f, freq = 0.7f;
        if (i < kSnowFar) {
            size = 1.3f + next() * 1.1f;
            opacity = 0.34f + next() * 0.25f;
            speed = 0.024f + next() * 0.020f;
            sway = 0.002f + next() * 0.004f;
            freq = 0.55f + next() * 0.45f;
        } else if (i < kSnowFar + kSnowMid) {
            size = 2.3f + next() * 1.5f;
            opacity = 0.46f + next() * 0.25f;
            speed = 0.040f + next() * 0.022f;
            sway = 0.004f + next() * 0.005f;
            freq = 0.45f + next() * 0.35f;
        } else {
            size = 4.0f + next() * 2.6f;
            opacity = 0.58f + next() * 0.27f;
            speed = 0.055f + next() * 0.028f;
            sway = 0.006f + next() * 0.006f;
            freq = 0.35f + next() * 0.30f;
        }
        out[i].layer[0] = 0.035f + next() * 0.93f;
        out[i].layer[1] = next();
        out[i].layer[2] = speed;
        out[i].layer[3] = size;
        out[i].params[0] = opacity;
        out[i].params[1] = sway;
        out[i].params[2] = freq;
        out[i].params[3] = next() * 6.2831853f;
    }
}

std::vector<uint8_t> generateGlowTexture() {
    std::vector<uint8_t> px(static_cast<size_t>(kGlowTexSize) * kGlowTexSize * 4, 0);
    for (int y = 0; y < kGlowTexSize; ++y) {
        for (int x = 0; x < kGlowTexSize; ++x) {
            const float dx = ((x + 0.5f) / kGlowTexSize) * 2.0f - 1.0f;
            const float dy = ((y + 0.5f) / kGlowTexSize) * 2.0f - 1.0f;
            const float r = std::sqrt(dx * dx + dy * dy);
            const float core = std::exp(-r * r * 5.5f);
            const float halo = 1.0f - smooth01(0.10f, 1.0f, r);
            const float a = clamp01(0.95f * core + 0.40f * halo);
            const size_t idx = (static_cast<size_t>(y) * kGlowTexSize + x) * 4;
            px[idx + 0] = 255;
            px[idx + 1] = 248;
            px[idx + 2] = 236;
            px[idx + 3] = static_cast<uint8_t>(std::lround(a * 255.0f));
        }
    }
    return px;
}

std::vector<uint8_t> generateSnowCapTexture() {
    std::vector<uint8_t> px(static_cast<size_t>(kCapTexW) * kCapTexH * 4, 0);
    // Texture maps 16 logical pixels vertically: 10 px above the bar edge,
    // 6 px below it (cap + small hanging clumps + soft shadow).
    const float xScale = 2048.0f / static_cast<float>(kCapTexW);
    for (int x = 0; x < kCapTexW; ++x) {
        const float fx = (static_cast<float>(x) + 0.5f) * xScale;
        const float n1 = valueNoise(fx / 145.0f + 2.3f, 11);
        const float n2 = valueNoise(fx / 54.0f + 0.7f, 23);
        const float n3 = valueNoise(fx / 22.0f + 4.1f, 37);
        const float n4 = valueNoise(fx / 9.0f + 1.1f, 43);
        const float mound = clamp01(0.47f * n1 + 0.29f * n2 + 0.17f * n3 + 0.07f * n4);
        const float height = 4.5f + 5.0f * mound;
        const float surfaceY = -height;
        const float clumpBase = valueNoise(fx / 72.0f + 1.9f, 51);
        const float clumpShape = valueNoise(fx / 24.0f + 3.3f, 67);
        const float clump = smooth01(0.50f, 0.84f, clumpBase) * (0.35f + 0.65f * clumpShape);
        const float bottomY = 0.15f + 2.15f * clump;
        for (int y = 0; y < kCapTexH; ++y) {
            const float dy = ((static_cast<float>(y) + 0.5f) / kCapTexH) * kCapLogicalHeight - kCapTopExtent;
            // Keep the snow body self-contained: no detached dark shadow that
            // would read as a grey cut-off edge where the cap tapers.
            const float shadowA = 0.0f;
            float bodyA = 0.0f;
            float br = 0.95f, bg = 0.975f, bb = 1.0f;
            if (dy >= surfaceY && dy <= bottomY) {
                const float topDist = dy - surfaceY;
                const float bottomDist = bottomY - dy;
                const float edgeTop = smooth01(0.0f, 0.55f, topDist);
                const float edgeBottom = smooth01(0.0f, 1.00f, bottomDist);
                const float vertical = clamp01(topDist / std::max(1.0f, height));
                const float grain = valueNoise(fx / 5.5f + 0.3f + vertical * 2.4f, 83) - 0.5f;
                const float grain2 = valueNoise(fx / 13.0f + vertical * 1.1f, 97) - 0.5f;
                bodyA = edgeTop * edgeBottom * (0.95f + 0.035f * vertical - 0.025f * std::abs(grain));
                const float shade = std::pow(vertical, 1.55f);
                br = 1.0f + (0.84f + 0.035f * grain + 0.02f * grain2 - 1.0f) * shade;
                bg = 1.0f + (0.915f + 0.028f * grain + 0.015f * grain2 - 1.0f) * shade;
                bb = 1.0f + (0.985f + 0.015f * grain + 0.008f * grain2 - 1.0f) * shade;
                const float hi = smooth01(0.0f, 1.45f, 1.45f - topDist);
                br = std::min(1.0f, br + 0.035f * hi);
                bg = std::min(1.0f, bg + 0.028f * hi);
                bb = std::min(1.0f, bb + 0.018f * hi);
                const float underside = smooth01(0.5f, 1.0f, vertical);
                br -= 0.06f * underside;
                bg -= 0.025f * underside;
                bb -= 0.005f * underside;
            }
            const float outA = bodyA + shadowA * (1.0f - bodyA);
            if (outA <= 0.0015f) continue;
            const float sr = 0.10f, sg = 0.19f, sb = 0.31f;
            const float outR = (br * bodyA + sr * shadowA * (1.0f - bodyA)) / outA;
            const float outG = (bg * bodyA + sg * shadowA * (1.0f - bodyA)) / outA;
            const float outB = (bb * bodyA + sb * shadowA * (1.0f - bodyA)) / outA;
            const size_t idx = (static_cast<size_t>(y) * kCapTexW + x) * 4;
            px[idx + 0] = static_cast<uint8_t>(std::lround(std::clamp(outR, 0.0f, 1.0f) * 255.0f));
            px[idx + 1] = static_cast<uint8_t>(std::lround(std::clamp(outG, 0.0f, 1.0f) * 255.0f));
            px[idx + 2] = static_cast<uint8_t>(std::lround(std::clamp(outB, 0.0f, 1.0f) * 255.0f));
            px[idx + 3] = static_cast<uint8_t>(std::lround(clamp01(outA) * 255.0f));
        }
    }
    return px;
}

} // namespace

WinterEffects& WinterEffects::instance() {
    static WinterEffects effects;
    return effects;
}

static void winterTestLogEvent(const char* event) {
    const char* path = std::getenv("JEWELFLOW_TEST_WINTER_LOG");
    if (!path || !*path) return;
    std::ofstream out(path, std::ios::app);
    if (out) out << event << "\n";
}

void WinterEffects::initialize(bool enabled, float lightTheme, float accentR, float accentG, float accentB) {
    m_lightTheme = clamp01(lightTheme);
    m_accentR = accentR;
    m_accentG = accentG;
    m_accentB = accentB;
    m_targetEnabled = enabled;
    m_initFailed = false;
    if (enabled) {
        const bool ok = ensureGpuResources();
        m_alphaLinear = ok ? 1.0f : 0.0f;
    } else {
        m_alphaLinear = 0.0f;
    }
}

void WinterEffects::releaseGpuResources() {
    if (m_snowProgram) { glDeleteProgram(m_snowProgram); m_snowProgram = 0; }
    if (m_snowQuadVBO) { glDeleteBuffers(1, &m_snowQuadVBO); m_snowQuadVBO = 0; }
    if (m_snowInstanceVBO) { glDeleteBuffers(1, &m_snowInstanceVBO); m_snowInstanceVBO = 0; }
    if (m_snowVAO) { glDeleteVertexArrays(1, &m_snowVAO); m_snowVAO = 0; }
    if (m_capTexture) { glDeleteTextures(1, &m_capTexture); m_capTexture = 0; }
    if (m_glowTexture) { glDeleteTextures(1, &m_glowTexture); m_glowTexture = 0; }
    m_snowLocResolution = -1;
    m_snowLocTime = -1;
    m_snowLocAlpha = -1;
    m_snowLocTint = -1;
    m_initialized = false;
    m_garlandWidth = 0.0f;
    m_garlandScale = 0.0f;
}

bool WinterEffects::ensureGpuResources() {
    if (m_initialized) return true;
    if (m_initFailed) return false;
    winterTestLogEvent("attempt");
    if (const char* force = std::getenv("JEWELFLOW_TEST_WINTER_SHADER_FAIL")) {
        if (force[0] != '\0' && std::strcmp(force, "0") != 0) {
            std::fprintf(stderr, "WinterEffects: injected shader failure\n");
            winterTestLogEvent("fail_injected");
            m_initFailed = true;
            releaseGpuResources();
            return false;
        }
    }
    m_snowProgram = createProgram(kSnowVS, kSnowFS);
    if (!m_snowProgram) {
        winterTestLogEvent("fail_shader");
        m_initFailed = true;
        releaseGpuResources();
        return false;
    }
    m_snowLocResolution = glGetUniformLocation(m_snowProgram, "uResolution");
    m_snowLocTime = glGetUniformLocation(m_snowProgram, "uTime");
    m_snowLocAlpha = glGetUniformLocation(m_snowProgram, "uAlpha");
    m_snowLocTint = glGetUniformLocation(m_snowProgram, "uTint");

    std::array<SnowInstance, kSnowInstanceCount> snow{};
    buildSnowInstances(snow);

    glGenVertexArrays(1, &m_snowVAO);
    glBindVertexArray(m_snowVAO);
    const float quad[8] = {0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f};
    glGenBuffers(1, &m_snowQuadVBO);
    glBindBuffer(GL_ARRAY_BUFFER, m_snowQuadVBO);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);

    glGenBuffers(1, &m_snowInstanceVBO);
    glBindBuffer(GL_ARRAY_BUFFER, m_snowInstanceVBO);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(snow)), snow.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(SnowInstance), reinterpret_cast<void*>(0));
    glVertexAttribDivisor(1, 1);
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(SnowInstance), reinterpret_cast<void*>(16));
    glVertexAttribDivisor(2, 1);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    const auto glow = generateGlowTexture();
    m_glowTexture = createTexture(kGlowTexSize, kGlowTexSize, glow);
    const auto caps = generateSnowCapTexture();
    m_capTexture = createTexture(kCapTexW, kCapTexH, caps);
    if (!m_snowVAO || !m_snowQuadVBO || !m_snowInstanceVBO || !m_glowTexture || !m_capTexture) {
        winterTestLogEvent("fail_resources");
        m_initFailed = true;
        releaseGpuResources();
        return false;
    }

    m_initialized = true;
    m_initFailed = false;
    winterTestLogEvent("success");
    warmupSnowPipeline();
    return true;
}

void WinterEffects::warmupSnowPipeline() {
    if (!m_initialized || !m_snowProgram) return;
    GLint prevFbo = 0, prevViewport[4] = {}, prevProgram = 0, prevVao = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VIEWPORT, prevViewport);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    const bool prevBlend = glIsEnabled(GL_BLEND) != GL_FALSE;
    const bool prevDepth = glIsEnabled(GL_DEPTH_TEST) != GL_FALSE;
    const bool prevCull = glIsEnabled(GL_CULL_FACE) != GL_FALSE;
    GLboolean prevDepthMask = GL_TRUE;
    glGetBooleanv(GL_DEPTH_WRITEMASK, &prevDepthMask);

    GLuint fbo = 0, rb = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 8, 8);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
        glViewport(0, 0, 8, 8);
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glDisable(GL_CULL_FACE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glUseProgram(m_snowProgram);
        glUniform2f(m_snowLocResolution, 8.0f, 8.0f);
        glUniform1f(m_snowLocTime, 0.0f);
        glUniform1f(m_snowLocAlpha, 1.0f);
        glUniform3f(m_snowLocTint, 0.9f, 0.95f, 1.0f);
        glBindVertexArray(m_snowVAO);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, kSnowInstanceCount);
        while (glGetError() != GL_NO_ERROR) {}
    }
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
    glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
    glUseProgram(static_cast<GLuint>(prevProgram));
    glBindVertexArray(static_cast<GLuint>(prevVao));
    if (prevBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if (prevDepth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (prevCull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
    glDepthMask(prevDepthMask);
    glDeleteRenderbuffers(1, &rb);
    glDeleteFramebuffers(1, &fbo);
}

void WinterEffects::update(double now, float dt, bool freezeAnimations, bool targetEnabled,
                           float lightTheme, float accentR, float accentG, float accentB) {
    (void)now;
    m_lightTheme = clamp01(lightTheme);
    m_accentR = accentR;
    m_accentG = accentG;
    m_accentB = accentB;
    const bool wasTargetEnabled = m_targetEnabled;
    m_targetEnabled = targetEnabled;
    if (targetEnabled && !m_initialized) {
        if (!m_initFailed || !wasTargetEnabled) {
            if (!wasTargetEnabled) m_initFailed = false;
            ensureGpuResources();
        }
    }
    if (!m_initialized) {
        if (!targetEnabled) m_alphaLinear = 0.0f;
        return;
    }
    const float step = std::max(0.0f, dt);
    if (!freezeAnimations) m_animTime += static_cast<double>(step);
    if (targetEnabled) {
        m_alphaLinear = std::min(1.0f, m_alphaLinear + step / 0.65f);
    } else {
        m_alphaLinear = std::max(0.0f, m_alphaLinear - step / 0.45f);
    }
}

float WinterEffects::visualAlpha() const {
    const float a = clamp01(m_alphaLinear);
    return a * a * (3.0f - 2.0f * a);
}

bool WinterEffects::drawSnowPass(int width, int height, float alphaMultiplier, bool foregroundPass) {
    if (!m_initialized || !m_snowProgram || width <= 0 || height <= 0 || m_alphaLinear <= 0.001f)
        return false;
    const float alpha = visualAlpha() * alphaMultiplier;
    if (alpha <= 0.001f) return false;
    const float t = m_lightTheme;
    const float baseR = 0.90f + (0.50f - 0.90f) * t;
    const float baseG = 0.95f + (0.63f - 0.95f) * t;
    const float baseB = 1.00f + (0.78f - 1.00f) * t;
    const float tintR = std::clamp(baseR + 0.045f * (m_accentR - 0.5f), 0.0f, 1.0f);
    const float tintG = std::clamp(baseG + 0.045f * (m_accentG - 0.5f), 0.0f, 1.0f);
    const float tintB = std::clamp(baseB + 0.045f * (m_accentB - 0.5f), 0.0f, 1.0f);

    glUseProgram(m_snowProgram);
    glUniform2f(m_snowLocResolution, static_cast<float>(width), static_cast<float>(height));
    glUniform1f(m_snowLocTime, static_cast<float>(m_animTime));
    glUniform1f(m_snowLocAlpha, alpha * (1.0f - 0.18f * t));
    glUniform3f(m_snowLocTint, tintR, tintG, tintB);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBindVertexArray(m_snowVAO);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, kSnowInstanceCount);
    glBindVertexArray(0);
    glDisable(GL_BLEND);
    glUseProgram(0);
    if (foregroundPass) {
        glDepthMask(GL_TRUE);
        glEnable(GL_DEPTH_TEST);
    }
    return true;
}

bool WinterEffects::renderBackdropSnow(int width, int height) {
    if (m_overlayMode) return false;
    return drawSnowPass(width, height, 1.0f, false);
}

bool WinterEffects::renderForegroundSnow(int width, int height) {
    if (!m_overlayMode) return false;
    return drawSnowPass(width, height, 0.82f, true);
}

void WinterEffects::drawSnowCaps(ImDrawList* drawList, float x, float y, float width, float height,
                                 float radius, float scale, float alpha, float heightFactor, float uvSeed,
                                 float brightness) {
    if (!m_initialized || !m_capTexture || !drawList || width <= 3.0f || height <= 3.0f ||
        alpha <= 0.001f || heightFactor <= 0.0f) return;
    const float fade = visualAlpha() * clamp01(alpha);
    if (fade <= 0.002f) return;
    const float s = std::max(0.5f, scale);
    const float hf = std::clamp(heightFactor, 0.25f, 1.5f);
    const float r = std::clamp(radius, 0.0f, std::min(width, height) * 0.5f);
    const float topExtent = kCapTopExtent * s * hf;
    const float bottomExtent = kCapBottomExtent * s * hf;
    const float edgeInset = std::min(width * 0.25f, std::max(0.8f * s, r * 0.14f));
    const float x0 = x + edgeInset;
    const float x1 = x + width - edgeInset;
    if (x1 - x0 <= 2.0f) return;
    const float uvSpan = std::clamp(width / (360.0f * s), 0.08f, 1.0f);
    const float u0 = clamp01(uvSeed) * (1.0f - uvSpan);
    auto topContourY = [&](float px) {
        if (r <= 0.01f) return y;
        if (px < x + r) {
            const float dx = (x + r) - px;
            const float inside = std::sqrt(std::max(0.0f, r * r - dx * dx));
            return y + r - inside;
        }
        if (px > x + width - r) {
            const float dx = px - (x + width - r);
            const float inside = std::sqrt(std::max(0.0f, r * r - dx * dx));
            return y + r - inside;
        }
        return y;
    };
    ImTextureID tex = (ImTextureID)(intptr_t)m_capTexture;
    const float taperPx = std::clamp(r * 0.95f, 5.0f * s, (x1 - x0) * 0.22f);
    // Dense sampling over the rounded corner arcs, sparse over the straight
    // top edge: the silhouette follows the island instead of being clipped.
    float xs[64];
    int sampleCount = 0;
    auto addRange = [&](float a, float b, int count) {
        if (b <= a || count <= 0 || sampleCount >= 62) return;
        for (int i = 0; i < count && sampleCount < 63; ++i)
            xs[sampleCount++] = a + (b - a) * (static_cast<float>(i) / static_cast<float>(count));
    };
    const float leftArcEnd = std::min(x1, x + r);
    const float rightArcStart = std::max(x0, x + width - r);
    if (leftArcEnd > x0) addRange(x0, leftArcEnd, 12); else xs[sampleCount++] = x0;
    if (rightArcStart > leftArcEnd) addRange(leftArcEnd, rightArcStart, 4);
    if (x1 > rightArcStart) addRange(rightArcStart, x1, 12);
    xs[sampleCount++] = x1;
    const int segments = sampleCount - 1;
    const int vertexCount = sampleCount * 2;
    const int indexCount = segments * 6;
    drawList->PushTextureID(tex);
    const unsigned int base = drawList->_VtxCurrentIdx;
    drawList->PrimReserve(indexCount, vertexCount);
    for (int i = 0; i < sampleCount; ++i) {
        const float px = xs[i];
        const float cy = topContourY(px);
        const float edgeDist = std::min(px - x0, x1 - px);
        const float taper = smooth01(0.0f, taperPx, edgeDist);
        const float a = fade * taper;
        const int shadeByte = static_cast<int>(std::lround(clamp01(brightness) * 255.0f));
        const ImU32 col = IM_COL32(shadeByte, shadeByte, shadeByte,
                                   static_cast<int>(std::lround(clamp01(a) * 255.0f)));
        const float u = u0 + uvSpan * ((px - x0) / (x1 - x0));
        // Thin the snow blanket to zero along the rounded shoulder and sit it
        // directly on the bar contour: no vertically smeared or cut-off ends.
        const float thickness = taper;
        drawList->PrimWriteVtx(ImVec2(px, cy - topExtent * thickness), ImVec2(u, 0.0f), col);
        drawList->PrimWriteVtx(ImVec2(px, cy + bottomExtent * thickness), ImVec2(u, 1.0f), col);
    }
    for (int i = 0; i < segments; ++i) {
        const unsigned int a = base + static_cast<unsigned int>(i) * 2u;
        const unsigned int b = a + 1u;
        const unsigned int c = a + 2u;
        const unsigned int d = a + 3u;
        drawList->PrimWriteIdx(static_cast<ImDrawIdx>(a));
        drawList->PrimWriteIdx(static_cast<ImDrawIdx>(b));
        drawList->PrimWriteIdx(static_cast<ImDrawIdx>(c));
        drawList->PrimWriteIdx(static_cast<ImDrawIdx>(c));
        drawList->PrimWriteIdx(static_cast<ImDrawIdx>(b));
        drawList->PrimWriteIdx(static_cast<ImDrawIdx>(d));
    }
    drawList->PopTextureID();
}

void WinterEffects::drawDockSnowCaps(ImDrawList* drawList, float dockX, float dockY, float dockW,
                                     float dockH, float scale, float alpha, float brightness) {
    (void)dockH;
    drawSnowCaps(drawList, dockX, dockY, dockW, 92.0f * std::max(0.5f, scale), 20.0f * std::max(0.75f, scale),
                 scale, alpha, 1.0f, 0.17f, brightness);
}

void WinterEffects::buildGarlandLayout(float width, float scale) {
    if (std::abs(width - m_garlandWidth) < 0.25f && std::abs(scale - m_garlandScale) < 0.005f) return;
    m_garlandWidth = width;
    m_garlandScale = scale;
    const float sag = std::clamp(5.2f * scale, 3.0f, 7.0f);
    const float wireBase = 1.3f * scale;
    for (int i = 0; i < kWirePoints; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kWirePoints - 1);
        m_wireX[i] = width * (0.012f + 0.976f * u);
        m_wireY[i] = wireBase + sag * 4.0f * u * (1.0f - u);
    }
    static constexpr float palette[4][3] = {
        {0.98f, 0.27f, 0.22f}, // red
        {1.00f, 0.73f, 0.28f}, // warm gold
        {0.24f, 0.81f, 0.47f}, // green
        {0.22f, 0.66f, 0.97f}  // cool blue
    };
    static constexpr int order[kBulbCount] = {0, 1, 2, 3, 1, 0, 3, 2, 0, 1, 2, 3, 1, 0};
    for (int i = 0; i < kBulbCount; ++i) {
        const float u = (static_cast<float>(i) + 0.65f) / (static_cast<float>(kBulbCount) + 0.30f);
        const float wireY = wireBase + sag * 4.0f * u * (1.0f - u);
        const float hang = (3.3f + 0.65f * ((i & 1) ? 1.0f : 0.0f) +
                            0.28f * std::sin(static_cast<float>(i) * 1.7f)) * scale;
        m_bulbX[i] = width * (0.012f + 0.976f * u);
        m_bulbY[i] = wireY + hang;
        m_bulbPhase[i] = static_cast<float>(i) * 1.31f + 0.4f;
        const auto& c = palette[order[i]];
        m_bulbR[i] = c[0];
        m_bulbG[i] = c[1];
        m_bulbB[i] = c[2];
    }
}

void WinterEffects::drawSearchGarland(ImDrawList* drawList, float panelX, float panelY, float panelW,
                                      float panelH, float scale, float alpha, float themeEase) {
    if (!m_initialized || !m_glowTexture || !drawList || panelW <= 4.0f || panelH <= 4.0f)
        return;
    const float fade = visualAlpha() * clamp01(alpha);
    if (fade <= 0.002f) return;
    const float s = std::max(0.5f, scale);
    buildGarlandLayout(panelW, s);
    const float light = clamp01(themeEase);
    const ImU32 wireCol = ImGui::ColorConvertFloat4ToU32(ImVec4(
        0.66f + (0.26f - 0.66f) * light,
        0.60f + (0.23f - 0.60f) * light,
        0.52f + (0.20f - 0.52f) * light,
        fade * (0.82f - 0.10f * light)));
    ImVec2 wirePts[kWirePoints];
    for (int i = 0; i < kWirePoints; ++i)
        wirePts[i] = ImVec2(panelX + m_wireX[i], panelY + m_wireY[i]);
    drawList->AddPolyline(wirePts, kWirePoints, wireCol, 0, 1.85f * s);

    float brightness[kBulbCount];
    const double t = m_animTime;
    for (int i = 0; i < kBulbCount; ++i) {
        const float ph = m_bulbPhase[i];
        float b = 0.66f + 0.20f * static_cast<float>(std::sin(t * 0.78 + ph))
                       + 0.12f * static_cast<float>(std::sin(t * 1.37 + ph * 1.83))
                       + 0.04f * static_cast<float>(std::sin(t * 0.31 + ph * 0.67));
        brightness[i] = std::clamp(b, 0.36f, 1.0f);
        const ImU32 stemCol = ImGui::ColorConvertFloat4ToU32(ImVec4(
            (0.42f + (0.22f - 0.42f) * light), (0.38f + (0.20f - 0.38f) * light),
            (0.33f + (0.18f - 0.33f) * light), fade * 0.85f));
        const float bx = panelX + m_bulbX[i];
        const float by = panelY + m_bulbY[i];
        const int wireIdx = std::clamp(static_cast<int>(std::lround(
            (m_bulbX[i] / std::max(1.0f, panelW) - 0.012f) / 0.976f * (kWirePoints - 1))),
            0, kWirePoints - 1);
        drawList->AddLine(ImVec2(panelX + m_wireX[wireIdx], panelY + m_wireY[wireIdx]),
                          ImVec2(bx, by - 1.9f * s), stemCol, 1.15f * s);
    }
    // All glow sprites share one baked texture, then solid cores are batched
    // separately; no blur passes and no per-frame allocations.
    const float glowHalf = 14.5f * s;
    for (int i = 0; i < kBulbCount; ++i) {
        const float b = brightness[i];
        const float glowA = fade * (0.58f + 0.40f * b) * (1.0f - 0.10f * light);
        const ImU32 c = IM_COL32(
            static_cast<int>(std::lround(m_bulbR[i] * 255.0f)),
            static_cast<int>(std::lround(m_bulbG[i] * 255.0f)),
            static_cast<int>(std::lround(m_bulbB[i] * 255.0f)),
            static_cast<int>(std::lround(clamp01(glowA) * 255.0f)));
        const float bx = panelX + m_bulbX[i];
        const float by = panelY + m_bulbY[i];
        drawList->AddImage((ImTextureID)(intptr_t)m_glowTexture,
                           ImVec2(bx - glowHalf, by - glowHalf),
                           ImVec2(bx + glowHalf, by + glowHalf),
                           ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), c);
    }
    for (int i = 0; i < kBulbCount; ++i) {
        const float b = brightness[i];
        const float bx = panelX + m_bulbX[i];
        const float by = panelY + m_bulbY[i];
        const float coreA = fade * (0.72f + 0.28f * b);
        const ImU32 core = IM_COL32(
            static_cast<int>(std::lround((0.16f + 0.84f * m_bulbR[i]) * 255.0f)),
            static_cast<int>(std::lround((0.16f + 0.84f * m_bulbG[i]) * 255.0f)),
            static_cast<int>(std::lround((0.16f + 0.84f * m_bulbB[i]) * 255.0f)),
            static_cast<int>(std::lround(clamp01(coreA) * 255.0f)));
        drawList->AddCircleFilled(ImVec2(bx, by), 2.75f * s, core, 14);
        const ImU32 hot = IM_COL32(255, 252, 246,
            static_cast<int>(std::lround(clamp01(fade * (0.56f + 0.38f * b)) * 255.0f)));
        drawList->AddCircleFilled(ImVec2(bx - 0.25f * s, by - 0.25f * s), 1.25f * s, hot, 10);
        const ImU32 hi = IM_COL32(255, 255, 250,
            static_cast<int>(std::lround(clamp01(fade * (0.45f + 0.30f * b)) * 255.0f)));
        drawList->AddCircleFilled(ImVec2(bx - 0.78f * s, by - 0.80f * s), 0.55f * s, hi, 8);
    }
}

void WinterEffects::shutdown() {
    releaseGpuResources();
    m_initFailed = false;
    m_targetEnabled = false;
    m_alphaLinear = 0.0f;
    m_animTime = 0.0;
}
