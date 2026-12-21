#pragma once
#include <string>
#include <cstdint>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

struct ma_engine;
struct ma_sound;

enum class PlaybackState {
    Stopped,
    Playing,
    Paused
};

enum class LoopMode {
    None,
    Track,
    All
};

enum class TrackLoad { Pending, Ready, Failed };

class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool init();
    bool requestFile(const std::wstring& widePath);
    bool preloadFile(const std::wstring& widePath);
    bool isFilePreloaded(const std::wstring& widePath);
    void cancelPreloadedFile();
    TrackLoad finishFile(bool startPaused, bool useCrossfade);
    void cancelPendingFile();
    bool fileLoaderIdle();
    void pause();
    void resume();
    void togglePlayPause();
    void stop(bool keepDuration = false);

    void update(); // Очистка завершённых затухающих звуков (вызывается каждый кадр)

    void seekTo(float normalizedTime);
    void seekBySeconds(float deltaSeconds);
    void setVolume(float volume);
    void toggleMute();
    void setMuted(bool muted);

    PlaybackState getState() const { return m_state; }
    bool isPlaying() const { return m_state == PlaybackState::Playing; }
    bool isLoaded() const { return m_isLoaded; }
    bool isEnded() const;
    bool isMuted() const { return m_isMuted; }

    float getPlaybackPosition() const;
    float getDuration() const { return m_duration; }
    float getVolume() const { return m_volume; }

    void setLoopMode(LoopMode mode) { m_loopMode = mode; }
    LoopMode getLoopMode() const { return m_loopMode; }

    void setCrossfadeEnabled(bool enabled) { m_crossfadeEnabled = enabled; }
    bool isCrossfadeEnabled() const { return m_crossfadeEnabled; }

    bool isFadeEndTriggered() const { return m_fadeEndTriggered; }
    void triggerFadeEnd();
    void resetFadeEnd() { m_fadeEndTriggered = false; }

    // Комплексное улучшение звука (Студийный Crystalizer + 32-bit Soft Limiter)
    void setAudioEnhanceEnabled(bool enabled) { m_audioEnhanceEnabled.store(enabled, std::memory_order_relaxed); }
    bool isAudioEnhanceEnabled() const { return m_audioEnhanceEnabled.load(std::memory_order_relaxed); }

    // Выравнивание громкости между треками (фиксированный gain на весь трек)
    void setVolumeNormalizationEnabled(bool enabled);
    bool isVolumeNormalizationEnabled() const { return m_volumeNormalizationEnabled.load(std::memory_order_relaxed); }
    std::future<float> precomputeNormalizationGainAsync(const std::wstring& widePath) const;

private:
    struct NormalizationTask {
        std::wstring path;
        std::promise<float> promise;
        bool cancelWithPlayback = false;
        uint64_t playbackGeneration = 0;
        std::atomic<bool> cancelRequested{false};
        std::atomic<bool> completed{false};
        std::atomic<float> result{1.0f};
    };

    ma_engine* m_engine = nullptr;
    bool m_mediaFoundationStarted = false;
    ma_sound* m_sound = nullptr;
    ma_sound* m_fadingSound = nullptr; // Уходящий трек при плавном кроссфейде
    float m_soundNormGain = 1.0f;
    float m_fadingSoundNormGain = 1.0f;
    float m_fadingFadeRemainingMs = 0.0f;
    std::chrono::steady_clock::time_point m_fadingFadeLast{};
    float m_fadingPausedVolume = 1.0f;
    PlaybackState m_state = PlaybackState::Stopped;
    LoopMode m_loopMode = LoopMode::All;
    float m_volume = 0.85f;
    float m_duration = 0.0f;
    uint64_t m_lengthFrames = 0;
    bool m_isMuted = false;
    bool m_isLoaded = false;

    bool m_crossfadeEnabled = false;
    bool m_fadeEndTriggered = false;

    std::wstring m_currentTrackPath;
    bool m_soundNormalizationResolved = true;
    bool m_normRampActive = false;
    float m_normRampFrom = 1.0f;
    float m_normRampTo = 1.0f;
    float m_normRampValue = 1.0f;
    float m_normRampElapsed = 0.0f;
    float m_normRampDuration = 0.35f;
    std::chrono::steady_clock::time_point m_normRampLast{};
    std::shared_ptr<NormalizationTask> m_pendingNormalizationTask;
    bool m_hasPendingNormalization = false;

    struct PreparedTrack;
    std::mutex m_loaderMutex;
    std::condition_variable_any m_loaderReady;
    std::wstring m_queuedPath;
    uint64_t m_loadGeneration = 0;
    std::atomic<uint64_t> m_loadGenerationSignal{0};
    bool m_loaderBusy = false;
    std::unique_ptr<PreparedTrack> m_preparedTrack;
    std::vector<ma_sound*> m_retiredSounds;
    std::jthread m_loader;

    mutable std::mutex m_normMutex;
    mutable std::condition_variable_any m_normReady;
    mutable std::deque<std::shared_ptr<NormalizationTask>> m_normQueue;
    std::jthread m_normWorker;

    void loadWorker(std::stop_token stop);
    void prepareFile(PreparedTrack& track, const std::wstring& path, uint64_t generation, std::stop_token stop);
    void normalizationWorker(std::stop_token stop);
    void enqueueNormalizationTask(std::shared_ptr<NormalizationTask> task) const;
    void requestCurrentTrackNormalizationAnalysis();
    void startNormalizationRamp(float targetGain, float fromGain = -1.0f);
    void clearPendingNormalizationAnalysis();
    float currentSoundGain() const;
    void retireSound(ma_sound*& sound);
    void clearPlayback(bool keepDuration);

    // DSP: Студийный Crystalizer + 32-bit Soft Limiter
    std::atomic<bool> m_audioEnhanceEnabled{true};
    std::atomic<bool> m_volumeNormalizationEnabled{true};
    float effectiveVolume(float normalizationGain) const;
    void applyVolumeToSounds();
    // Коэффициенты и история фильтров принадлежат аудиопотоку:
    // главный поток только выставляет флаг сброса, а сам сброс делает processAudio().
    std::atomic<bool> m_dspReady{false};
    std::atomic<bool> m_dspResetRequested{false};

    void requestDSPReset() { m_dspResetRequested.store(true, std::memory_order_relaxed); }

    struct ChannelDSP {
        float hp_x1 = 0.0f, hp_x2 = 0.0f;
        float hp_y1 = 0.0f, hp_y2 = 0.0f;
        float hs_x1 = 0.0f, hs_x2 = 0.0f;
        float hs_y1 = 0.0f, hs_y2 = 0.0f;
        void reset() {
            hp_x1 = hp_x2 = hp_y1 = hp_y2 = 0.0f;
            hs_x1 = hs_x2 = hs_y1 = hs_y2 = 0.0f;
        }
    };
    ChannelDSP m_dspChannels[2];

    float m_hp_b0 = 0.0f, m_hp_b1 = 0.0f, m_hp_b2 = 0.0f;
    float m_hp_a1 = 0.0f, m_hp_a2 = 0.0f;

    float m_hs_b0 = 0.0f, m_hs_b1 = 0.0f, m_hs_b2 = 0.0f;
    float m_hs_a1 = 0.0f, m_hs_a2 = 0.0f;

    void initDSP(float sampleRate);
    void resetDSP();
    void processAudio(float* pFramesOut, uint64_t frameCount);
    static void onAudioProcessCallback(void* pUserData, float* pFramesOut, uint64_t frameCount);

    void cleanupFadingSound();
};
