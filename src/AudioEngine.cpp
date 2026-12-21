#define NOMINMAX
#define STB_VORBIS_HEADER_ONLY
#include <stb_vorbis.c>
#undef STB_VORBIS_HEADER_ONLY
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"
#include "AudioEngine.hpp"
#include "MediaFoundationDecoder.hpp"
#include "Metadata.hpp"
#include "Logger.hpp"
#include "Normalization.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <windows.h>

static ma_decoding_backend_vtable* s_platformDecoders[] = {&g_mediaFoundationDecoder};

static void destroySound(ma_sound* sound) {
    ma_sound_uninit(sound);
    delete sound;
}

struct AudioEngine::PreparedTrack {
    ma_sound* sound = nullptr;
    float duration = 0.0f;
    uint64_t frames = 0;
    uint64_t generation = 0;
    float normalizationGain = 1.0f;
    bool normalizationResolved = false;
    std::wstring path;

    ~PreparedTrack() { if (sound) destroySound(sound); }
};

AudioEngine::AudioEngine() = default;

AudioEngine::~AudioEngine() {
    stop();
    if (m_loader.joinable()) {
        m_loader.request_stop();
        m_loader.join();
    }
    if (m_normWorker.joinable()) {
        m_normWorker.request_stop();
        m_normReady.notify_all();
        m_normWorker.join();
    }
    m_preparedTrack.reset();
    for (auto* sound : m_retiredSounds) destroySound(sound);
    if (m_engine) {
        ma_engine_uninit(m_engine);
        delete m_engine;
        m_engine = nullptr;
    }
    if (m_mediaFoundationStarted) stopMediaFoundation();
}

void AudioEngine::onAudioProcessCallback(void* pUserData, float* pFramesOut, ma_uint64 frameCount) {
    if (!pUserData || !pFramesOut || frameCount == 0) return;
    static_cast<AudioEngine*>(pUserData)->processAudio(pFramesOut, frameCount);
}

void AudioEngine::initDSP(float sampleRate) {
    // Коэффициенты фильтров читает аудиопоток, поэтому на время их записи
    // помечаем DSP как неготовый (processAudio вернётся без обработки).
    m_dspReady.store(false, std::memory_order_release);
    if (sampleRate < 8000.0f) sampleRate = 44100.0f;

    // 1. Butterworth 2nd-order High-Pass filter (fc = 5200 Hz, Q = 0.7071)
    // Извлекает верхнюю середину и верха (вокальный воздух, тарелки, атаки струн)
    float fc_hp = std::min(5200.0f, sampleRate * 0.45f);
    float w0 = 2.0f * 3.1415926535f * fc_hp / sampleRate;
    float cos_w0 = std::cos(w0);
    float sin_w0 = std::sin(w0);
    float alpha = sin_w0 / (2.0f * 0.70710678f);

    float b0 = (1.0f + cos_w0) * 0.5f;
    float b1 = -(1.0f + cos_w0);
    float b2 = (1.0f + cos_w0) * 0.5f;
    float a0 = 1.0f + alpha;
    float a1 = -2.0f * cos_w0;
    float a2 = 1.0f - alpha;

    m_hp_b0 = b0 / a0;
    m_hp_b1 = b1 / a0;
    m_hp_b2 = b2 / a0;
    m_hp_a1 = a1 / a0;
    m_hp_a2 = a2 / a0;

    // 2. High-Shelf shaping filter (fc = 10000 Hz, Gain = +2.4 dB, Q = 0.7071)
    // Мягко полирует синтезированные гармоники в диапазоне 14-22 кГц,
    // формируя шелковистый аналоговый блеск без резкости на шипящих ("с", "ц")
    float fc_hs = std::min(10000.0f, sampleRate * 0.45f);
    float w0_hs = 2.0f * 3.1415926535f * fc_hs / sampleRate;
    float cos_hs = std::cos(w0_hs);
    float sin_hs = std::sin(w0_hs);
    float A = std::pow(10.0f, 2.4f / 40.0f);
    float alpha_hs = sin_hs / (2.0f * 0.70710678f);
    float two_sqrt_A_alpha = 2.0f * std::sqrt(A) * alpha_hs;

    float b0_hs = A * ((A + 1.0f) + (A - 1.0f) * cos_hs + two_sqrt_A_alpha);
    float b1_hs = -2.0f * A * ((A - 1.0f) + (A + 1.0f) * cos_hs);
    float b2_hs = A * ((A + 1.0f) + (A - 1.0f) * cos_hs - two_sqrt_A_alpha);
    float a0_hs = (A + 1.0f) - (A - 1.0f) * cos_hs + two_sqrt_A_alpha;
    float a1_hs = 2.0f * ((A - 1.0f) - (A + 1.0f) * cos_hs);
    float a2_hs = (A + 1.0f) - (A - 1.0f) * cos_hs - two_sqrt_A_alpha;

    m_hs_b0 = b0_hs / a0_hs;
    m_hs_b1 = b1_hs / a0_hs;
    m_hs_b2 = b2_hs / a0_hs;
    m_hs_a1 = a1_hs / a0_hs;
    m_hs_a2 = a2_hs / a0_hs;

    resetDSP();
    m_dspReady.store(true, std::memory_order_release);
}

void AudioEngine::resetDSP() {
    m_dspChannels[0].reset();
    m_dspChannels[1].reset();
}

void AudioEngine::processAudio(float* pFramesOut, uint64_t frameCount) {
    if (!m_dspReady.load(std::memory_order_acquire)) {
        return; // Коэффициенты ещё не опубликованы — не читаем их из аудиопотока
    }
    if (m_dspResetRequested.exchange(false, std::memory_order_acq_rel)) {
        resetDSP(); // Сброс состояния фильтров выполняем только в аудиопотоке
    }
    if (!m_audioEnhanceEnabled.load(std::memory_order_relaxed)) {
        return; // Fast path: zero overhead when disabled
    }

    for (uint64_t i = 0; i < frameCount; ++i) {
        for (int chIdx = 0; chIdx < 2; ++chIdx) {
            float x = pFramesOut[i * 2 + chIdx];
            auto& ch = m_dspChannels[chIdx];

            // 1) Выделение высокочастотного спектра (HP biquad)
            float hp = m_hp_b0 * x + m_hp_b1 * ch.hp_x1 + m_hp_b2 * ch.hp_x2
                     - m_hp_a1 * ch.hp_y1 - m_hp_a2 * ch.hp_y2;
            ch.hp_x2 = ch.hp_x1; ch.hp_x1 = x;
            ch.hp_y2 = ch.hp_y1; ch.hp_y1 = hp;

            // 2) Психоакустический синтез 2-й и 3-й гармоник (деликатный аналоговый экссайтер)
            float sgn = (hp > 0.0f) ? 1.0f : -1.0f;
            float harm = (hp * hp * sgn * 0.26f) - (hp * hp * hp * 0.08f);

            // 3) Шейпинг шельфовым фильтром (добавление студийного воздуха)
            float shapedHarm = m_hs_b0 * harm + m_hs_b1 * ch.hs_x1 + m_hs_b2 * ch.hs_x2
                             - m_hs_a1 * ch.hs_y1 - m_hs_a2 * ch.hs_y2;
            ch.hs_x2 = ch.hs_x1; ch.hs_x1 = harm;
            ch.hs_y2 = ch.hs_y1; ch.hs_y1 = shapedHarm;

            // 4) Аккуратный подмес (10% wet)
            x += shapedHarm * 0.10f;

            // 5) Мягкий аналоговый soft-knee лимитер (порог 0.94 FS)
            // До 0.94 сигнал проходит 100% Bit-Perfect без изменений.
            // При пиках > 0.94 плавная гиперболическая кривая исключает клиппинг.
            const float thresh = 0.94f;
            float absX = std::abs(x);
            if (absX > thresh) {
                float over = absX - thresh;
                float comp = thresh + (1.0f - thresh) * std::tanh(over / (1.0f - thresh));
                x = (x > 0.0f) ? comp : -comp;
            }

            pFramesOut[i * 2 + chIdx] = x;
        }
    }
}

bool AudioEngine::init() {
    if (m_engine) return true;
    m_engine = new ma_engine();
    ma_engine_config config = ma_engine_config_init();
    config.periodSizeInMilliseconds = 15;
    config.channels = 2; // Direct stereo pipeline
    config.sampleRate = 0; // Native hardware rate
    config.onProcess = onAudioProcessCallback;
    config.pProcessUserData = this;
    if (ma_engine_init(&config, m_engine) != MA_SUCCESS) {
        delete m_engine;
        m_engine = nullptr;
        return false;
    }

    m_mediaFoundationStarted = startMediaFoundation();
    if (m_mediaFoundationStarted) {
        // Install the file backend before the first resource-manager job is queued.
        // The resource manager takes ownership of this array and frees it in
        // ma_resource_manager_uninit(), so it must be allocated with ma_malloc().
        // Pointing it at the static s_platformDecoders caused a heap-corruption
        // crash on exit (free of a non-heap pointer).
        auto* manager = ma_engine_get_resource_manager(m_engine);
        if (manager) {
            auto* backends = static_cast<ma_decoding_backend_vtable**>(
                ma_malloc(sizeof(s_platformDecoders), &manager->config.allocationCallbacks));
            if (backends) {
                backends[0] = &g_mediaFoundationDecoder;
                manager->config.ppCustomDecodingBackendVTables = backends;
                manager->config.customDecodingBackendCount = 1;
            }
        }
    }

    ma_uint32 actualRate = ma_engine_get_sample_rate(m_engine);
    initDSP(static_cast<float>(actualRate > 0 ? actualRate : 44100));
    m_loader = std::jthread([this](std::stop_token stop) { loadWorker(stop); });
    m_normWorker = std::jthread([this](std::stop_token stop) { normalizationWorker(stop); });
    return true;
}

void AudioEngine::retireSound(ma_sound*& sound) {
    if (!sound) return;
    ma_sound_stop(sound);
    {
        std::lock_guard lock(m_loaderMutex);
        m_retiredSounds.push_back(sound);
        sound = nullptr;
    }
    m_loaderReady.notify_one();
}

void AudioEngine::cleanupFadingSound() {
    retireSound(m_fadingSound);
    m_fadingSoundNormGain = 1.0f;
    m_fadingFadeRemainingMs = 0.0f;
    m_fadingPausedVolume = 1.0f;
}

void AudioEngine::update() {
    const auto now = std::chrono::steady_clock::now();

    if (m_hasPendingNormalization && m_pendingNormalizationTask &&
        m_pendingNormalizationTask->completed.load(std::memory_order_acquire)) {
        auto task = std::move(m_pendingNormalizationTask);
        m_pendingNormalizationTask.reset();
        m_hasPendingNormalization = false;
        if (!task->cancelRequested.load(std::memory_order_relaxed) &&
            task->path == m_currentTrackPath && m_isLoaded &&
            m_volumeNormalizationEnabled.load(std::memory_order_relaxed)) {
            const float gain = task->result.load(std::memory_order_relaxed);
            m_soundNormalizationResolved = true;
            startNormalizationRamp(gain);
        }
    }

    if (m_normRampActive) {
        float dt = std::chrono::duration<float>(now - m_normRampLast).count();
        m_normRampLast = now;
        if (dt < 0.0f) dt = 0.0f;
        m_normRampElapsed += dt;
        const float progress = m_normRampDuration > 0.0f
            ? std::clamp(m_normRampElapsed / m_normRampDuration, 0.0f, 1.0f)
            : 1.0f;
        const float eased = progress * progress * (3.0f - 2.0f * progress);
        m_normRampValue = m_normRampFrom + (m_normRampTo - m_normRampFrom) * eased;
        if (progress >= 1.0f) {
            m_normRampActive = false;
            m_normRampValue = m_normRampTo;
        }
        if (m_sound && m_isLoaded) {
            ma_sound_set_volume(m_sound, effectiveVolume(currentSoundGain()));
        }
    }

    if (m_fadingSound && m_state == PlaybackState::Playing) {
        const float elapsedMs = std::chrono::duration<float, std::milli>(
            now - m_fadingFadeLast).count();
        m_fadingFadeLast = now;
        if (elapsedMs > 0.0f) {
            m_fadingFadeRemainingMs = std::max(0.0f, m_fadingFadeRemainingMs - elapsedMs);
        }
        if (ma_sound_is_playing(m_fadingSound) == MA_FALSE) {
            retireSound(m_fadingSound);
            m_fadingSoundNormGain = 1.0f;
            m_fadingFadeRemainingMs = 0.0f;
            m_fadingPausedVolume = 1.0f;
        }
    }
}

bool AudioEngine::requestFile(const std::wstring& widePath) {
    if (!m_engine || widePath.empty()) return false;
    clearPendingNormalizationAnalysis();
    {
        std::lock_guard lock(m_loaderMutex);
        ++m_loadGeneration;
        m_loadGenerationSignal.store(m_loadGeneration, std::memory_order_release);
        m_queuedPath = widePath;
    }
    m_loaderReady.notify_one();
    return true;
}

bool AudioEngine::preloadFile(const std::wstring& widePath) {
    if (!m_engine || widePath.empty()) return false;
    {
        std::lock_guard lock(m_loaderMutex);
        ++m_loadGeneration;
        m_loadGenerationSignal.store(m_loadGeneration, std::memory_order_release);
        m_queuedPath = widePath;
    }
    m_loaderReady.notify_one();
    return true;
}

bool AudioEngine::isFilePreloaded(const std::wstring& widePath) {
    if (widePath.empty()) return false;
    std::lock_guard lock(m_loaderMutex);
    return m_preparedTrack && m_preparedTrack->generation == m_loadGeneration &&
           m_preparedTrack->path == widePath && m_preparedTrack->sound != nullptr;
}

void AudioEngine::cancelPreloadedFile() {
    {
        std::lock_guard lock(m_loaderMutex);
        ++m_loadGeneration;
        m_loadGenerationSignal.store(m_loadGeneration, std::memory_order_release);
        m_queuedPath.clear();
    }
    m_loaderReady.notify_one();
}

void AudioEngine::cancelPendingFile() {
    clearPendingNormalizationAnalysis();
    {
        std::lock_guard lock(m_loaderMutex);
        ++m_loadGeneration;
        m_loadGenerationSignal.store(m_loadGeneration, std::memory_order_release);
        m_queuedPath.clear();
    }
    m_loaderReady.notify_one();
}

bool AudioEngine::fileLoaderIdle() {
    std::lock_guard lock(m_loaderMutex);
    return !m_loaderBusy && m_queuedPath.empty() && !m_preparedTrack && m_retiredSounds.empty();
}

void AudioEngine::loadWorker(std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::wstring path;
        std::vector<ma_sound*> retired;
        std::unique_ptr<PreparedTrack> stale;
        uint64_t generation = 0;
        {
            std::unique_lock lock(m_loaderMutex);
            if (!m_loaderReady.wait(lock, stop, [this] {
                return !m_queuedPath.empty() || !m_retiredSounds.empty() ||
                       (m_preparedTrack && m_preparedTrack->generation != m_loadGeneration);
            })) return;
            if (stop.stop_requested()) return;
            path.swap(m_queuedPath);
            retired.swap(m_retiredSounds);
            if (m_preparedTrack && m_preparedTrack->generation != m_loadGeneration) {
                stale = std::move(m_preparedTrack);
            }
            generation = m_loadGeneration;
            m_loaderBusy = true;
        }
        stale.reset();
        for (auto* sound : retired) destroySound(sound);
        if (!path.empty()) {
            auto track = std::make_unique<PreparedTrack>();
            track->generation = generation;
            prepareFile(*track, path, generation, stop);
            std::lock_guard lock(m_loaderMutex);
            if (generation == m_loadGeneration) m_preparedTrack = std::move(track);
        }
        std::lock_guard lock(m_loaderMutex);
        m_loaderBusy = false;
    }
}

using NormalizationCacheEntry = Normalization::CacheEntry;

struct NormalizationCache {
    std::mutex mutex;
    bool loaded = false;
    size_t diskLines = 0;
    size_t appendedLines = 0;
    std::unordered_map<std::wstring, NormalizationCacheEntry> entries;
};

static NormalizationCache g_normalizationCache;

static std::wstring normalizationCacheKey(const std::wstring& widePath) {
    return std::filesystem::path(widePath).lexically_normal().wstring();
}

static std::filesystem::path normalizationCachePath() {
    wchar_t exePath[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
        return std::filesystem::path(exePath).parent_path() / L"normalization-cache-v2.txt";
    }
    return std::filesystem::current_path() / L"normalization-cache-v2.txt";
}

static void loadNormalizationCacheLocked() {
    if (g_normalizationCache.loaded) return;
    g_normalizationCache.loaded = true;
    std::ifstream in(normalizationCachePath(), std::ios::binary);
    if (!in.is_open()) return;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        const size_t t2 = line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        const size_t t3 = line.find('\t', t2 + 1);
        if (t3 == std::string::npos) continue;
        try {
            NormalizationCacheEntry entry;
            entry.size = std::stoull(line.substr(0, t1));
            entry.mtime = std::stoll(line.substr(t1 + 1, t2 - t1 - 1));
            entry.gain = std::stof(line.substr(t2 + 1, t3 - t2 - 1));
            const std::string utf8Path = line.substr(t3 + 1);
            const std::wstring key = normalizationCacheKey(MetadataParser::utf8ToWide(utf8Path));
            g_normalizationCache.entries[key] = entry;
            ++g_normalizationCache.diskLines;
        } catch (...) {
        }
    }
    if (g_normalizationCache.diskLines > g_normalizationCache.entries.size()) {
        g_normalizationCache.appendedLines =
            g_normalizationCache.diskLines - g_normalizationCache.entries.size();
    }
}

static bool lookupNormalizationGain(const std::wstring& key, uint64_t size, int64_t mtime, float& gain) {
    std::lock_guard lock(g_normalizationCache.mutex);
    loadNormalizationCacheLocked();
    const auto it = g_normalizationCache.entries.find(key);
    if (it == g_normalizationCache.entries.end()) return false;
    if (!Normalization::stampMatches(it->second, size, mtime)) return false;
    gain = it->second.gain;
    return true;
}

static void compactNormalizationCacheLocked() {
    const auto target = normalizationCachePath();
    auto temp = target;
    temp += L".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return;
        for (const auto& [key, entry] : g_normalizationCache.entries) {
            out << entry.size << '\t' << entry.mtime << '\t' << entry.gain << '\t'
                << MetadataParser::wideToUtf8(key) << "\n";
        }
        out.flush();
        if (!out.good()) {
            out.close();
            DeleteFileW(temp.c_str());
            return;
        }
    }
    if (!MoveFileExW(temp.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        return;
    }
    g_normalizationCache.diskLines = g_normalizationCache.entries.size();
    g_normalizationCache.appendedLines = 0;
}

static void storeNormalizationGain(const std::wstring& key, uint64_t size, int64_t mtime, float gain) {
    std::lock_guard lock(g_normalizationCache.mutex);
    loadNormalizationCacheLocked();
    g_normalizationCache.entries[key] = {size, mtime, gain};
    std::ofstream out(normalizationCachePath(), std::ios::binary | std::ios::app);
    if (out.is_open()) {
        out << size << '\t' << mtime << '\t' << gain << '\t'
            << MetadataParser::wideToUtf8(key) << "\n";
        out.flush();
        if (out.good()) {
            ++g_normalizationCache.diskLines;
            ++g_normalizationCache.appendedLines;
        }
    }
    if (Normalization::shouldCompact(g_normalizationCache.diskLines,
                                      g_normalizationCache.entries.size(),
                                      g_normalizationCache.appendedLines)) {
        compactNormalizationCacheLocked();
    }
}

struct NormalizationAnalysisResult {
    float gain = 1.0f;
    bool cancelled = false;
};

static NormalizationAnalysisResult analyzeTrackNormalizationGain(
        const std::wstring& widePath, bool useMediaFoundation,
        const std::function<bool()>& isCancelled = {}) {
    const auto cancelled = [&]() { return isCancelled && isCancelled(); };
    if (cancelled()) return {1.0f, true};
    const std::wstring cacheKey = normalizationCacheKey(widePath);
    uint64_t fileSize = 0;
    int64_t fileMtime = 0;
    bool hasStamp = false;
    {
        std::error_code ec;
        const uint64_t size = std::filesystem::file_size(cacheKey, ec);
        if (!ec) {
            const auto writeTime = std::filesystem::last_write_time(cacheKey, ec);
            if (!ec) {
                fileSize = size;
                fileMtime = static_cast<int64_t>(writeTime.time_since_epoch().count());
                hasStamp = true;
            }
        }
    }
    if (hasStamp) {
        float cachedGain = 1.0f;
        if (lookupNormalizationGain(cacheKey, fileSize, fileMtime, cachedGain)) {
            return {cachedGain, false};
        }
    }
    const auto analysisStart = std::chrono::steady_clock::now();
    const std::string utf8Path = MetadataParser::wideToUtf8(widePath);
    const auto cacheResult = [&](float gain) {
        if (cancelled()) return NormalizationAnalysisResult{1.0f, true};
        if (hasStamp) storeNormalizationGain(cacheKey, fileSize, fileMtime, gain);
        const double elapsedMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - analysisStart).count();
        AppLog("[AudioEngine] Normalization analysis: " + utf8Path + " -> gain=" +
               std::to_string(gain) + " in " + std::to_string(elapsedMs) + " ms");
        return NormalizationAnalysisResult{gain, false};
    };

    ma_decoder decoder;
    auto decoderConfig = ma_decoder_config_init(ma_format_f32, 2, 0);
    if (useMediaFoundation) {
        decoderConfig.ppCustomBackendVTables = s_platformDecoders;
        decoderConfig.customBackendCount = 1;
    }
    if (ma_decoder_init_file_w(widePath.c_str(), &decoderConfig, &decoder) != MA_SUCCESS) {
        return cacheResult(1.0f);
    }

    const ma_uint32 sampleRate = decoder.outputSampleRate > 0 ? decoder.outputSampleRate : 44100;
    const uint64_t blockFrames = std::max<uint64_t>(1, static_cast<uint64_t>(sampleRate) / 2);
    std::vector<double> blockPowers;
    double totalPeak = 0.0;
    double blockSum = 0.0;
    uint64_t blockCount = 0;
    float buffer[4096 * 2];
    ma_uint64 framesRead = 0;
    while (ma_decoder_read_pcm_frames(&decoder, buffer, 4096, &framesRead) == MA_SUCCESS && framesRead > 0) {
        if (cancelled()) {
            ma_decoder_uninit(&decoder);
            return {1.0f, true};
        }
        for (ma_uint64 i = 0; i < framesRead; ++i) {
            const float left = buffer[i * 2];
            const float right = buffer[i * 2 + 1];
            const float peak = std::max(std::abs(left), std::abs(right));
            if (peak > totalPeak) totalPeak = peak;
            blockSum += 0.5 * (static_cast<double>(left) * left + static_cast<double>(right) * right);
            if (++blockCount >= blockFrames) {
                blockPowers.push_back(blockSum / static_cast<double>(blockCount));
                blockSum = 0.0;
                blockCount = 0;
            }
        }
    }
    if (blockCount > 0) {
        blockPowers.push_back(blockSum / static_cast<double>(blockCount));
    }
    ma_decoder_uninit(&decoder);
    if (cancelled()) return {1.0f, true};

    if (totalPeak <= 1e-5 || blockPowers.empty()) return cacheResult(1.0f);
    double maxBlockPower = 0.0;
    for (double power : blockPowers) maxBlockPower = std::max(maxBlockPower, power);
    double gatedPower = 0.0;
    size_t gatedCount = 0;
    for (double power : blockPowers) {
        const float blockRms = static_cast<float>(std::sqrt(std::max(power, 0.0)));
        if (blockRms > 0.003f && power > 0.1 * maxBlockPower) {
            gatedPower += power;
            ++gatedCount;
        }
    }
    if (gatedCount == 0) return cacheResult(1.0f);

    const float rms = static_cast<float>(std::sqrt(gatedPower / static_cast<double>(gatedCount)));
    // Целевой уровень громкости: около -12.4 dBFS RMS до мастер-громкости.
    constexpr double kTargetRms = 0.24;
    double gain = kTargetRms / rms;
    if (totalPeak * gain > 0.98) gain = 0.98 / totalPeak;
    gain = std::clamp(gain, 0.25, 4.0);
    return cacheResult(static_cast<float>(gain));
}

void AudioEngine::enqueueNormalizationTask(std::shared_ptr<NormalizationTask> task) const {
    {
        std::lock_guard lock(m_normMutex);
        m_normQueue.push_back(std::move(task));
    }
    m_normReady.notify_one();
}

std::future<float> AudioEngine::precomputeNormalizationGainAsync(const std::wstring& widePath) const {
    auto task = std::make_shared<NormalizationTask>();
    task->path = widePath;
    auto future = task->promise.get_future();
    if (!m_normWorker.joinable()) {
        const bool useMediaFoundation = m_mediaFoundationStarted;
        return std::async(std::launch::async, [widePath, useMediaFoundation]() {
            try {
                auto result = analyzeTrackNormalizationGain(widePath, useMediaFoundation);
                return result.cancelled ? 1.0f : result.gain;
            } catch (...) {
                return 1.0f;
            }
        });
    }
    enqueueNormalizationTask(std::move(task));
    return future;
}

void AudioEngine::normalizationWorker(std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::shared_ptr<NormalizationTask> task;
        {
            std::unique_lock lock(m_normMutex);
            if (!m_normReady.wait(lock, stop, [this] { return !m_normQueue.empty(); })) break;
            if (stop.stop_requested()) break;
            task = std::move(m_normQueue.front());
            m_normQueue.pop_front();
        }
        if (!task) continue;
        const auto isCancelled = [&]() {
            return Normalization::analysisCancelled(
                stop.stop_requested(), 0, 0,
                task->cancelRequested.load(std::memory_order_relaxed),
                m_volumeNormalizationEnabled.load(std::memory_order_relaxed));
        };
        float gain = 1.0f;
        if (!isCancelled()) {
            try {
                auto result = analyzeTrackNormalizationGain(task->path, m_mediaFoundationStarted, isCancelled);
                if (!result.cancelled) gain = result.gain;
            } catch (...) {
                gain = 1.0f;
            }
        }
        task->result.store(gain, std::memory_order_release);
        try {
            task->promise.set_value(gain);
        } catch (...) {
        }
        task->completed.store(true, std::memory_order_release);
    }
    std::deque<std::shared_ptr<NormalizationTask>> leftover;
    {
        std::lock_guard lock(m_normMutex);
        leftover.swap(m_normQueue);
    }
    for (auto& task : leftover) {
        if (!task || task->completed.load(std::memory_order_acquire)) continue;
        task->result.store(1.0f, std::memory_order_release);
        try {
            task->promise.set_value(1.0f);
        } catch (...) {
        }
        task->completed.store(true, std::memory_order_release);
    }
}

void AudioEngine::clearPendingNormalizationAnalysis() {
    if (m_pendingNormalizationTask) {
        m_pendingNormalizationTask->cancelRequested.store(true, std::memory_order_relaxed);
    }
    m_pendingNormalizationTask.reset();
    m_hasPendingNormalization = false;
}

void AudioEngine::requestCurrentTrackNormalizationAnalysis() {
    if (!m_isLoaded || m_currentTrackPath.empty() || m_soundNormalizationResolved ||
        !m_volumeNormalizationEnabled.load(std::memory_order_relaxed)) {
        return;
    }
    if (m_hasPendingNormalization && m_pendingNormalizationTask &&
        !m_pendingNormalizationTask->completed.load(std::memory_order_acquire)) {
        return;
    }
    clearPendingNormalizationAnalysis();
    auto task = std::make_shared<NormalizationTask>();
    task->path = m_currentTrackPath;
    task->cancelWithPlayback = true;
    {
        std::lock_guard lock(m_loaderMutex);
        task->playbackGeneration = m_loadGeneration;
    }
    m_pendingNormalizationTask = task;
    m_hasPendingNormalization = true;
    enqueueNormalizationTask(std::move(task));
}

float AudioEngine::currentSoundGain() const {
    return m_normRampActive ? m_normRampValue : m_soundNormGain;
}

void AudioEngine::startNormalizationRamp(float targetGain, float fromGain) {
    const float start = fromGain >= 0.0f ? fromGain : currentSoundGain();
    m_soundNormGain = targetGain;
    m_normRampFrom = start;
    m_normRampTo = targetGain;
    m_normRampValue = start;
    m_normRampElapsed = 0.0f;
    m_normRampDuration = 0.35f;
    m_normRampLast = std::chrono::steady_clock::now();
    m_normRampActive = true;
    if (m_sound && m_isLoaded) {
        ma_sound_set_volume(m_sound, effectiveVolume(currentSoundGain()));
    }
}

void AudioEngine::prepareFile(PreparedTrack& track, const std::wstring& widePath, uint64_t generation, std::stop_token stop) {
    std::string utf8Path = MetadataParser::wideToUtf8(widePath);
    ma_sound* newSound = new ma_sound();
    // Потоковое чтение + отключение 3D-спатиализации и питча для минимальной нагрузки на CPU
    ma_uint32 flags = MA_SOUND_FLAG_STREAM | MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH;
    ma_result result = ma_sound_init_from_file_w(m_engine, widePath.c_str(), flags, nullptr, nullptr, newSound);
    if (result != MA_SUCCESS) {
        AppLog("[AudioEngine] ERROR: ma_sound_init_from_file_w failed with code: " + std::to_string(result) + " on: " + utf8Path);
        delete newSound;
        return;
    }
    track.sound = newSound;

    float newDuration = 0.0f;
    ma_sound_get_length_in_seconds(newSound, &newDuration);
    uint64_t newFrames = 0;
    ma_uint64 frames = 0;
    if (ma_sound_get_length_in_pcm_frames(newSound, &frames) == MA_SUCCESS) {
        newFrames = static_cast<uint64_t>(frames);
    }

    if (newDuration <= 0.0f) {
        // Резервное определение длительности через декодер miniaudio
        // (поддерживает все форматы, которые умеет проигрывать сам движок).
        ma_decoder decoder;
        auto decoderConfig = ma_decoder_config_init_default();
        if (m_mediaFoundationStarted) {
            decoderConfig.ppCustomBackendVTables = s_platformDecoders;
            decoderConfig.customBackendCount = 1;
        }
        if (ma_decoder_init_file_w(widePath.c_str(), &decoderConfig, &decoder) == MA_SUCCESS) {
            ma_uint64 lengthFrames = 0;
            if (ma_decoder_get_length_in_pcm_frames(&decoder, &lengthFrames) == MA_SUCCESS) {
                ma_uint32 sr = decoder.outputSampleRate;
                if (sr > 0 && lengthFrames > 0) {
                    newDuration = static_cast<float>(lengthFrames) / static_cast<float>(sr);
                    newFrames = lengthFrames;
                }
            }
            ma_decoder_uninit(&decoder);
        }
    }

    track.path = widePath;
    const bool normalizationEnabled = m_volumeNormalizationEnabled.load(std::memory_order_relaxed);
    if (normalizationEnabled) {
        const auto isCancelled = [this, generation, &stop]() {
            return Normalization::analysisCancelled(
                stop.stop_requested(), generation,
                m_loadGenerationSignal.load(std::memory_order_relaxed), false,
                m_volumeNormalizationEnabled.load(std::memory_order_relaxed));
        };
        auto result = analyzeTrackNormalizationGain(widePath, m_mediaFoundationStarted, isCancelled);
        if (!result.cancelled) {
            track.normalizationGain = result.gain;
            track.normalizationResolved = true;
        } else {
            track.normalizationGain = 1.0f;
            track.normalizationResolved = false;
        }
    } else {
        const std::wstring cacheKey = normalizationCacheKey(widePath);
        float cachedGain = 1.0f;
        bool hit = false;
        std::error_code ec;
        const uint64_t size = std::filesystem::file_size(cacheKey, ec);
        if (!ec) {
            const auto writeTime = std::filesystem::last_write_time(cacheKey, ec);
            if (!ec) {
                const int64_t mtime = static_cast<int64_t>(writeTime.time_since_epoch().count());
                hit = lookupNormalizationGain(cacheKey, size, mtime, cachedGain);
            }
        }
        track.normalizationGain = hit ? cachedGain : 1.0f;
        track.normalizationResolved = hit;
    }
    AppLog("[AudioEngine] Sound initialized. Duration=" + std::to_string(newDuration) + "s, frames=" +
           std::to_string(newFrames) + ", gain=" + std::to_string(track.normalizationGain));
    track.duration = newDuration;
    track.frames = newFrames;
}

TrackLoad AudioEngine::finishFile(bool startPaused, bool useCrossfade) {
    std::unique_ptr<PreparedTrack> track;
    {
        std::lock_guard lock(m_loaderMutex);
        if (!m_preparedTrack || m_preparedTrack->generation != m_loadGeneration) return TrackLoad::Pending;
        track = std::move(m_preparedTrack);
    }
    if (!track->sound) return TrackLoad::Failed;
    clearPendingNormalizationAnalysis();
    ma_sound* newSound = std::exchange(track->sound, nullptr);
    bool shouldCrossfade = useCrossfade && m_crossfadeEnabled &&
                           m_sound && m_isLoaded && (m_state == PlaybackState::Playing) && !startPaused;

    if (shouldCrossfade) {
        // Уходящий трек плавно затихает с 1 до 0 за 700 мс
        cleanupFadingSound();
        m_fadingSound = m_sound;
        m_fadingSoundNormGain = m_soundNormGain;
        m_sound = nullptr;

        ma_sound_stop_with_fade_in_milliseconds(m_fadingSound, 700);
        m_fadingFadeRemainingMs = 700.0f;
        m_fadingFadeLast = std::chrono::steady_clock::now();
        m_fadingPausedVolume = 1.0f;

        m_sound = newSound;
        m_soundNormGain = track->normalizationGain;
        m_soundNormalizationResolved = track->normalizationResolved;
        m_currentTrackPath = track->path;
        m_normRampActive = false;
        m_normRampValue = m_soundNormGain;
        m_duration = track->duration;
        m_lengthFrames = track->frames;
        m_isLoaded = true;
        m_state = PlaybackState::Playing;
        m_fadeEndTriggered = false;

        // Мастер-громкость всегда устанавливается в m_volume (никогда не 0!)
        ma_sound_set_volume(m_sound, effectiveVolume(m_soundNormGain));
        // Линейный кроссфейд 700 мс: старый трек 1.0 -> 0.0, новый 0.0 -> 1.0.
        // Сумма громкостей не превышает 1.0, поэтому нет перегрузки и клиппинга.
        ma_sound_set_fade_in_milliseconds(m_sound, 0.0f, 1.0f, 700);
        ma_sound_start(m_sound);
    } else {
        clearPlayback(false);

        m_sound = newSound;
        m_soundNormGain = track->normalizationGain;
        m_soundNormalizationResolved = track->normalizationResolved;
        m_currentTrackPath = track->path;
        m_normRampActive = false;
        m_normRampValue = m_soundNormGain;
        m_duration = track->duration;
        m_lengthFrames = track->frames;
        m_isLoaded = true;
        m_fadeEndTriggered = false;
        requestDSPReset();

        ma_sound_set_volume(m_sound, effectiveVolume(m_soundNormGain));

        if (startPaused) {
            m_state = PlaybackState::Paused;
        } else {
            ma_sound_start(m_sound);
            m_state = PlaybackState::Playing;
        }
    }
    if (m_volumeNormalizationEnabled.load(std::memory_order_relaxed) && !m_soundNormalizationResolved) {
        requestCurrentTrackNormalizationAnalysis();
    }
    return TrackLoad::Ready;
}

void AudioEngine::triggerFadeEnd() {
    if (!m_sound || !m_isLoaded || m_state != PlaybackState::Playing || m_fadeEndTriggered) return;
    m_fadeEndTriggered = true;
    float pos = getPlaybackPosition();
    float rem = m_duration - pos;
    ma_uint64 remMs = static_cast<ma_uint64>(std::clamp(rem, 0.2f, 1.8f) * 1000.0f);
    // В самом конце трека плавно и едва заметно смягчаем звук (с 1.0 до 0.75) — переход абсолютно мягкий и естественный
    ma_sound_set_fade_in_milliseconds(m_sound, -1.0f, 0.75f, remMs);
}

void AudioEngine::pause() {
    if (m_sound && m_state == PlaybackState::Playing) {
        ma_sound_stop(m_sound);
        if (m_fadingSound) {
            const auto now = std::chrono::steady_clock::now();
            const float elapsedMs = std::chrono::duration<float, std::milli>(
                now - m_fadingFadeLast).count();
            if (elapsedMs > 0.0f) {
                m_fadingFadeRemainingMs = std::max(0.0f, m_fadingFadeRemainingMs - elapsedMs);
            }
            m_fadingFadeLast = now;
            m_fadingPausedVolume = std::clamp(
                ma_sound_get_current_fade_volume(m_fadingSound), 0.0f, 1.0f);
            ma_sound_stop(m_fadingSound);
        }
        m_state = PlaybackState::Paused;
    }
}

void AudioEngine::resume() {
    if (!m_sound || !m_isLoaded) return;

    if (m_state == PlaybackState::Paused) {
        if (isEnded()) {
            ma_sound_seek_to_pcm_frame(m_sound, 0);
        }
        ma_sound_start(m_sound);
        if (m_fadingSound) {
            if (m_fadingFadeRemainingMs <= 1.0f) {
                retireSound(m_fadingSound);
                m_fadingSoundNormGain = 1.0f;
                m_fadingFadeRemainingMs = 0.0f;
                m_fadingPausedVolume = 1.0f;
            } else {
                const float remainingMs = m_fadingFadeRemainingMs;
                ma_sound_reset_stop_time_and_fade(m_fadingSound);
                ma_sound_set_fade_in_milliseconds(m_fadingSound, m_fadingPausedVolume, 0.0f,
                    static_cast<ma_uint64>(std::max(1.0f, remainingMs)));
                ma_engine* engine = ma_sound_get_engine(m_fadingSound);
                if (engine) {
                    const ma_uint64 sampleRate = ma_engine_get_sample_rate(engine);
                    const ma_uint64 nowFrames = ma_engine_get_time_in_pcm_frames(engine);
                    const ma_uint64 remainingFrames = static_cast<ma_uint64>(
                        remainingMs * static_cast<float>(sampleRate) / 1000.0f);
                    ma_sound_set_stop_time_in_pcm_frames(m_fadingSound,
                        nowFrames + std::max<ma_uint64>(1, remainingFrames));
                }
                ma_sound_set_volume(m_fadingSound, effectiveVolume(m_fadingSoundNormGain));
                m_fadingFadeLast = std::chrono::steady_clock::now();
                ma_sound_start(m_fadingSound);
            }
        }
        m_state = PlaybackState::Playing;
    }
}

void AudioEngine::togglePlayPause() {
    if (m_state == PlaybackState::Playing) {
        pause();
    } else if (m_state == PlaybackState::Paused || m_state == PlaybackState::Stopped) {
        resume();
    }
}

void AudioEngine::stop(bool keepDuration) {
    cancelPendingFile();
    clearPlayback(keepDuration);
}

void AudioEngine::clearPlayback(bool keepDuration) {
    clearPendingNormalizationAnalysis();
    cleanupFadingSound();
    retireSound(m_sound);
    m_soundNormGain = 1.0f;
    m_soundNormalizationResolved = true;
    m_currentTrackPath.clear();
    m_normRampActive = false;
    m_normRampValue = 1.0f;
    m_state = PlaybackState::Stopped;
    if (!keepDuration) m_duration = 0.0f;
    m_lengthFrames = 0;
    m_isLoaded = false;
    m_fadeEndTriggered = false;
    requestDSPReset();
}

void AudioEngine::seekTo(float normalizedTime) {
    if (!m_sound || !m_isLoaded || m_lengthFrames == 0) return;

    // Пользователь явно перематывает — мгновенно гасим уходящий трек и сбрасываем фейд
    cleanupFadingSound();
    m_fadeEndTriggered = false;
    requestDSPReset();

    normalizedTime = std::clamp(normalizedTime, 0.0f, 1.0f);
    ma_uint64 targetFrame = static_cast<ma_uint64>(normalizedTime * static_cast<double>(m_lengthFrames));
    if (targetFrame >= m_lengthFrames && m_lengthFrames > 0) {
        targetFrame = static_cast<ma_uint64>(m_lengthFrames - 1);
    }
    ma_sound_seek_to_pcm_frame(m_sound, targetFrame);

    ma_sound_set_fade_in_pcm_frames(m_sound, 1.0f, 1.0f, 0);
    ma_sound_set_volume(m_sound, effectiveVolume(currentSoundGain()));
}

void AudioEngine::seekBySeconds(float deltaSeconds) {
    if (!m_sound || !m_isLoaded || m_duration <= 0.0f) return;
    float cur = getPlaybackPosition();
    float target = std::clamp(cur + deltaSeconds, 0.0f, m_duration);
    seekTo(target / m_duration);
}

void AudioEngine::setVolumeNormalizationEnabled(bool enabled) {
    if (m_volumeNormalizationEnabled.exchange(enabled, std::memory_order_relaxed) == enabled) return;
    if (!enabled) {
        clearPendingNormalizationAnalysis();
        m_normRampActive = false;
        m_normRampValue = 1.0f;
        applyVolumeToSounds();
        return;
    }
    if (m_isLoaded && m_soundNormalizationResolved) {
        startNormalizationRamp(m_soundNormGain, 1.0f);
    } else if (m_isLoaded && !m_soundNormalizationResolved) {
        requestCurrentTrackNormalizationAnalysis();
    }
    applyVolumeToSounds();
}

float AudioEngine::effectiveVolume(float normalizationGain) const {
    if (m_isMuted) return 0.0f;
    const float gain = m_volumeNormalizationEnabled.load(std::memory_order_relaxed) ? normalizationGain : 1.0f;
    return m_volume * gain;
}

void AudioEngine::applyVolumeToSounds() {
    if (m_sound && m_isLoaded) {
        ma_sound_set_volume(m_sound, effectiveVolume(currentSoundGain()));
    }
    if (m_fadingSound) {
        ma_sound_set_volume(m_fadingSound, effectiveVolume(m_fadingSoundNormGain));
    }
}

void AudioEngine::setVolume(float volume) {
    m_volume = std::clamp(volume, 0.0f, 1.0f);
    if (m_volume > 0.0f && m_isMuted) {
        m_isMuted = false;
    }
    applyVolumeToSounds();
}

void AudioEngine::toggleMute() {
    m_isMuted = !m_isMuted;
    applyVolumeToSounds();
}

bool AudioEngine::isEnded() const {
    if (!m_sound || !m_isLoaded) return false;
    return ma_sound_at_end(m_sound) == MA_TRUE;
}

float AudioEngine::getPlaybackPosition() const {
    if (!m_sound || !m_isLoaded) return 0.0f;
    float cursor = 0.0f;
    ma_sound_get_cursor_in_seconds(m_sound, &cursor);
    return cursor;
}
