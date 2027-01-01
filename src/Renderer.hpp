#pragma once
#include <glad/glad.h>
#include <glm/glm.hpp>
#include <vector>
#include <array>
#include <string>
#include "Metadata.hpp"

class CoverTextureCache;
class RenderProfiler;

enum class AAMode {
    FXAA = 0, // Быстрое экранное сглаживание (~0.8-1% GPU, высокая чёткость, максимальный FPS)
    MSAA = 1, // Аппаратное мультисэмпловое сглаживание 2x MSAA
    Off = 2   // Без сглаживания
};

using InvalidateFramebufferProc = void (APIENTRY *)(GLenum, GLsizei, const GLenum*);

class Renderer {
public:
    static constexpr float kShelfRowGap = 2.60f;

    Renderer();
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool init();
    void resize(int width, int height);
    // Освобождает GL-ресурсы. Должен вызываться до glfwTerminate(),
    // пока контекст OpenGL ещё жив. Идемпотентен.
    void shutdown();

    void setAAMode(AAMode mode) {
        if (m_aaMode == mode) return;
        m_aaMode = mode;
        m_fboInitDone = false;
        resize(m_width, m_height);
    }
    std::size_t framebufferBytes() const;
    AAMode getAAMode() const { return m_aaMode; }

    void setReflectionsEnabled(bool enabled) { m_reflectionsEnabled = enabled; }
    bool isReflectionsEnabled() const { return m_reflectionsEnabled; }

    void setParallaxEnabled(bool enabled) { m_parallaxEnabled = enabled; }
    void setThemeProgress(float progress) { m_themeProgress = progress; }
    void setOverviewZoom(float progress);
    void setOverviewCamera(float departureV, float betweenB);
    float getViewScale() const;
    void setShelfPullback(float amount);
    void setPrimaryRowPresentation(float rowY, float pushZ, float opacity,
                                   float rowHighlight, const glm::vec3& highlightColor);
    bool hasVisiblePlayingCase() const { return m_visiblePlayingCase; }
    bool isParallaxEnabled() const { return m_parallaxEnabled; }
    void updateParallax(float normMouseX, float normMouseY, float dt, bool active = true);

    struct ShelfRemoval {
        int track = -1;
        int slot = -1;
        float anchorX = 0.0f;
        float lift = 0.0f;
        float highlight = 0.0f;
        float distance = 0.0f;
        float opacity = 1.0f;
        float gap = 0.0f;
    };

    ShelfRemoval removalPose(int track, int slot, float scroll, float hover, float playingLift) const;
    glm::vec2 removalCenter(const ShelfRemoval& removal, float distance) const;
    float removalDistance(const ShelfRemoval& removal, float screenX) const;

    struct ShelfRowView {
        const std::vector<TrackData>* playlist = nullptr;
        const CoverTextureCache* covers = nullptr;
        const std::vector<int>* visibleIndices = nullptr;
        const std::vector<float>* hoverWeights = nullptr;
        float shelfScroll = 0.0f;
        int selectedIndex = -1;
        int activePlayingIndex = -1;
        int rouletteHighlightIndex = -1;
        float rowY = 0.0f;
        float pushZ = 0.0f;
        float opacity = 1.0f;
        float rowHighlight = 0.0f;
        glm::vec3 highlightColor{0.52f, 0.53f, 0.55f};
        const std::vector<int>* statusKinds = nullptr;
        const std::vector<float>* statusProgress = nullptr;
        const std::vector<int>* statusPrevKinds = nullptr;
        const std::vector<float>* statusBlend = nullptr;
    };

    void renderShelf(const std::vector<TrackData>& playlist,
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
                     RenderProfiler* profiler = nullptr,
                     const std::vector<int>* shelfStatusKinds = nullptr,
                     const std::vector<float>* shelfStatusProgress = nullptr,
                     const std::vector<int>* shelfStatusPrevKinds = nullptr,
                     const std::vector<float>* shelfStatusBlend = nullptr,
                     const ShelfRowView* secondaryRow = nullptr,
                     const std::wstring* accentTrackKey = nullptr);

    // Экранный прямоугольник видимого ряда в текущей камере (для обзора полок).
    glm::vec4 getRowScreenRect(const ShelfRowView& row) const;
    // Визуальный сдвиг прокрутки только для общего обзора: у правого края
    // сокращает пустое поле после крайнего бокса, не меняя сохранённый scroll.
    float overviewVisualScroll(float shelfScroll, int slotCount, float rowY, float pushZ,
                               float overviewV, float rightMargin, float leftMargin) const;
    // Верхняя экранная координата ряда по мировой точке (стабильна при прокрутке).
    float getRowTopScreenY(float rowY, float pushZ) const;
    // Экранная Y-координата линии полки текущего основного ряда.
    float getShelfLineScreenY() const;

    int pickTrack(double mouseX,
                  double mouseY,
                  const std::vector<int>& visibleIndices,
                  const std::vector<float>& hoverWeights,
                  float shelfScroll) const;

    glm::vec2 getBoxBottomScreenPos(int slotIndex,
                                    float hoverWeight,
                                    float shelfScroll) const;

    glm::vec2 getBoxTopScreenPos(int slotIndex,
                                 float hoverWeight,
                                 float shelfScroll) const;
    glm::vec4 getBoxScreenRect(int slotIndex,
                               float hoverWeight,
                               float shelfScroll) const;

    // Возвращает экранную область внутри задней крышки в текущей позе.
    glm::vec4 getInspectBoxScreenRect() const;
    glm::vec4 getFinalInspectBoxScreenRect() const;
    std::array<glm::vec2, 4> getInspectBackdropQuad() const;
    bool isInspectTrackOffscreen(int trackIdx, const std::vector<int>& visibleIndices, float shelfScroll) const;

    // Статус и текущий цвет плавного заполнения фона акцентом
    bool isAccentTransitioning() const { return m_accentTransitionProg < 1.0f; }
    glm::vec3 getCurrentAccent() const;
    glm::vec3 getAccentAtScreenPos(const glm::vec2& screenPos) const;

private:
    AAMode m_aaMode = AAMode::MSAA;
    bool m_reflectionsEnabled = true;
    bool m_parallaxEnabled = false;
    glm::vec2 m_curParallax{0.0f, 0.0f};

    GLuint m_bgShader = 0;
    GLuint m_caseShader = 0;
    GLuint m_caseOpaqueShader = 0;
    GLuint m_shadowShader = 0;
    GLuint m_fxaaShader = 0;

    GLint m_bgLocAccent = -1;
    GLint m_bgLocPrevAccent = -1;
    GLint m_bgLocTransition = -1;
    GLint m_bgLocOrigin = -1;
    GLint m_bgLocAspect = -1;
    GLint m_bgLocGlowCenter = -1;
    GLint m_bgLocThemeProgress = -1;
    GLint m_bgLocTwoShelves = -1;
    GLint m_bgLocHorizonTop = -1;
    GLint m_bgLocHorizonBottom = -1;
    GLint m_bgLocRowHighlights = -1;
    GLint m_bgLocRowVisibility = -1;
    float m_themeProgress = 0.0f;
    float m_overviewZoom = 0.0f;
    float m_overviewV = 0.0f;
    float m_overviewB = 0.0f;
    float m_shelfPullback = 0.0f;
    float m_primaryRowY = 0.0f;
    float m_primaryPushZ = 0.0f;
    float m_primaryOpacity = 1.0f;
    float m_primaryRowHighlight = 0.0f;
    glm::vec3 m_primaryHighlightColor{0.52f, 0.53f, 0.55f};
    bool m_visiblePlayingCase = false;

    // Плавное заполнение сцены акцентным цветом при переключении треков
    glm::vec3 m_prevAccent{0.52f, 0.53f, 0.55f};
    glm::vec3 m_targetAccent{0.52f, 0.53f, 0.55f};
    float m_accentTransitionProg = 1.0f;
    glm::vec2 m_accentOrigin{0.5f, 0.45f};
    int m_lastAccentTrack = -999;
    std::wstring m_lastAccentKey;
    bool m_hasAccentKey = false;
    float m_lastPulseTime = 0.0f;
    bool m_firstAccentFrame = true;

    GLint m_caseLocModel = -1;
    GLint m_caseLocView = -1;
    GLint m_caseLocProj = -1;
    GLint m_caseLocCamPos = -1;
    GLint m_caseLocBaseColor = -1;
    GLint m_caseLocAccent = -1;
    GLint m_caseLocType = -1;
    GLint m_caseLocTex = -1;
    GLint m_caseLocOpacity = -1;
    GLint m_caseLocHighlight = -1;

    GLint m_shLocModel = -1;
    GLint m_shLocView = -1;
    GLint m_shLocProj = -1;
    GLint m_shLocStyle = -1;
    GLint m_shLocOpacity = -1;
    GLint m_caseLocShelfBatch = -1;
    GLint m_caseLocShelfModels = -1;
    GLint m_caseLocShelfStyles = -1;
    GLint m_caseLocShelfSlots = -1;
    GLint m_caseLocShelfStatus = -1;
    GLint m_caseLocShelfProgress = -1;
    GLint m_caseLocShelfStatusPrev = -1;
    GLint m_caseLocShelfStatusBlend = -1;

    GLint m_caseOpaqueLocProj = -1;
    GLint m_caseOpaqueLocView = -1;
    GLint m_caseOpaqueLocCamPos = -1;
    GLint m_caseOpaqueLocBaseColor = -1;
    GLint m_caseOpaqueLocOpacity = -1;
    GLint m_caseOpaqueLocShelfBatch = -1;
    GLint m_caseOpaqueLocShelfModels = -1;
    GLint m_caseOpaqueLocShelfStyles = -1;
    GLint m_caseOpaqueLocShelfSlots = -1;

    GLint m_fxaaLocTex = -1;
    GLint m_fxaaLocRcpFrame = -1;

    GLuint m_bgVAO = 0, m_bgVBO = 0;
    GLuint m_boxVAO = 0, m_boxVBO = 0, m_boxEBO = 0;
    GLuint m_shadowVAO = 0, m_shadowVBO = 0;
    GLuint m_badgeVAO = 0, m_badgeVBO = 0;
    GLuint m_statusVAO = 0, m_statusVBO = 0;
    GLuint m_reflVAO = 0, m_reflVBO = 0, m_reflEBO = 0;

    int m_width = 0;
    int m_height = 0;
    bool m_fboInitDone = false;
    glm::mat4 m_proj{1.0f};
    glm::mat4 m_view{1.0f};
    glm::mat4 m_inspectModel{1.0f};
    glm::vec3 m_camPos{0.0f, 0.12f, 5.6f};

    // Односэмпловый FBO для FXAA
    GLuint m_sceneFBO = 0;
    GLuint m_sceneColorTex = 0;
    GLuint m_sceneDepthRB = 0;

    // 2x MSAA FBO (для аппаратного режима)
    GLuint m_msaaFBO = 0;
    GLuint m_msaaColorRB = 0;
    GLuint m_msaaDepthRB = 0;
    GLenum m_msaaDepthAttachment = GL_DEPTH_STENCIL_ATTACHMENT;
    InvalidateFramebufferProc m_invalidateFramebuffer = nullptr;
    int m_samples = 2;

    struct CameraUniformCache {
        bool projValid = false;
        bool viewValid = false;
        bool camPosValid = false;
    };
    CameraUniformCache m_caseCameraCache;
    CameraUniformCache m_caseOpaqueCameraCache;
    CameraUniformCache m_shadowCameraCache;
    bool m_caseBaseColorValid = false;
    bool m_caseOpaqueBaseColorValid = false;
    bool m_caseTexUnitValid = false;
    int m_caseShelfBatchCache = -1;
    int m_caseOpaqueShelfBatchCache = -1;

    void buildGeometry();
    void compileShaders();
    void warmupPipelineResources();
    void applyCameraView();
    void uploadCameraUniforms(GLint locProj, GLint locView, GLint locCamPos, CameraUniformCache& cache);
    void uploadCaseCamera();
    void uploadCaseOpaqueCamera();
    void uploadShadowCamera();
    void uploadCaseBaseColor();
    void uploadCaseOpaqueBaseColor();
    void uploadCaseTexUnit();
    void setCaseShelfBatch(int value);
    void setCaseOpaqueShelfBatch(int value);
    void invalidateCameraUniformCache();
    void invalidateUniformCache();
    bool m_pipelineWarmupDone = false;

    struct VisibleCase {
        int trackIdx;
        float xPos;
        float curY;
        float highlight;
        glm::mat4 modelMat;
        GLuint coverTexture;
        const ShelfRowView* row;
    };
    // Переиспользуется каждый кадр, чтобы не аллоцировать vector в горячем пути.
    std::vector<VisibleCase> m_visibleCases;
};
