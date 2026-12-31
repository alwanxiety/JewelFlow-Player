#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#include <glad/glad.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "RenderProfiler.hpp"

// Env-gated internal telemetry (no UI/F3 required). Disabled unless
// JEWELFLOW_TELEMETRY_FILE is set to an output CSV path.
class AppTelemetry {
public:
    static AppTelemetry& instance() {
        static AppTelemetry s;
        return s;
    }

    void init() {
        if (m_initialized) return;
        m_initialized = true;
        wchar_t buf[32768]{};
        const DWORD n = GetEnvironmentVariableW(L"JEWELFLOW_TELEMETRY_FILE", buf, 32768);
        if (n == 0 || n >= 32768) return;
        m_path = std::filesystem::path(std::wstring(buf, n));
        std::error_code ec;
        if (!m_path.parent_path().empty()) std::filesystem::create_directories(m_path.parent_path(), ec);
        m_file.open(m_path, std::ios::binary | std::ios::trunc);
        if (!m_file.is_open()) return;
        LARGE_INTEGER freq{}, now{};
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&now);
        m_freq = freq.QuadPart > 0 ? static_cast<long long>(freq.QuadPart) : 1;
        m_startQpc = now.QuadPart;
        FILETIME creation{}, exitT{}, kernel{}, user{};
        if (GetProcessTimes(GetCurrentProcess(), &creation, &exitT, &kernel, &user)) {
            m_processCreation = creation;
            ULARGE_INTEGER c;
            c.LowPart = creation.dwLowDateTime;
            c.HighPart = creation.dwHighDateTime;
            m_creationQpcApproxValid = true;
        }
        m_file << "kind,frame,t_ms,process_age_ms,dt_ms,rate,shelf,overview,scroll_vel,playing,pos_ms,draws,tris,binds,skips,"
                  "gpu_total_ms,gpu_bg,gpu_shadows,gpu_cases,gpu_refl,gpu_badges,gpu_anim,gpu_resolve,gpu_iface,gpu_blur,"
                  "cpu_ms,rss_mb,private_mb,vram_mb,tex_mb,extra\n";
        m_enabled = true;
        m_t0 = glfwGetTimeMs();
    }

    bool enabled() const { return m_enabled; }

    void event(const char* name) {
        if (!m_enabled) return;
        const double t = elapsedMs();
        const double age = processAgeMs();
        m_file << "event,0," << fmt(t) << "," << fmt(age);
        for (int i = 0; i < 27; ++i) m_file << ",";
        m_file << name << "\n";
        m_file.flush();
    }

    void glInfo() {
        if (!m_enabled) return;
        const char* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
        const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        const char* ext = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
        const std::string exts = ext ? ext : "";
        m_hasNvx = exts.find("GL_NVX_gpu_memory_info") != std::string::npos;
        m_hasAti = exts.find("GL_ATI_meminfo") != std::string::npos;
        std::string extra = "gl_vendor=" + sanitize(vendor ? vendor : "") +
            ";gl_renderer=" + sanitize(renderer ? renderer : "") +
            ";gl_version=" + sanitize(version ? version : "") +
            ";nvx=" + (m_hasNvx ? "1" : "0") + ";ati=" + (m_hasAti ? "1" : "0");
        const double t = elapsedMs();
        m_file << "event,0," << fmt(t) << "," << fmt(processAgeMs());
        for (int i = 0; i < 27; ++i) m_file << ",";
        m_file << extra << "\n";
        m_file.flush();
    }

    void diag(const std::string& extra) {
        if (!m_enabled) return;
        const double t = elapsedMs();
        const double age = processAgeMs();
        m_file << "diag,0," << fmt(t) << "," << fmt(age);
        for (int i = 0; i < 27; ++i) m_file << ",";
        m_file << sanitize(extra.c_str()) << "\n";
    }

    void frame(int rate, bool vkShelf, bool overview, float scrollVel,
               bool playing, double audioPosSec,
               const RenderProfiler* profiler, bool profilerActive, size_t textureBytes,
               const std::string& extra = std::string()) {
        if (!m_enabled) return;
        const double nowMs = glfwGetTimeMs();
        const double t = elapsedMs();
        const double dt = m_lastFrameMs > 0.0 ? (nowMs - m_lastFrameMs) : 0.0;
        m_lastFrameMs = nowMs;
        ++m_frame;

        uint64_t cpuTicks = 0;
        FILETIME creation{}, exitT{}, kernel{}, user{};
        if (GetProcessTimes(GetCurrentProcess(), &creation, &exitT, &kernel, &user)) {
            ULARGE_INTEGER k{}, u{};
            k.LowPart = kernel.dwLowDateTime; k.HighPart = kernel.dwHighDateTime;
            u.LowPart = user.dwLowDateTime; u.HighPart = user.dwHighDateTime;
            cpuTicks = k.QuadPart + u.QuadPart;
        }
        double cpuMs = 0.0;
        if (m_lastCpuTicks > 0 && cpuTicks >= m_lastCpuTicks) {
            cpuMs = static_cast<double>(cpuTicks - m_lastCpuTicks) / 10000.0;
        }
        m_lastCpuTicks = cpuTicks;

        double rssMb = 0.0, privMb = 0.0;
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
            rssMb = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
            privMb = static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0);
        }
        double vramMb = -1.0;
        if (m_hasNvx) {
            GLint total = 0, avail = 0;
            glGetIntegerv(0x9048, &total);
            glGetIntegerv(0x9049, &avail);
            if (total > 0 && avail <= total) vramMb = static_cast<double>(total - avail) / 1024.0;
        }

        const auto& counters = profiler ? profiler->lastCounters() : RenderProfiler::Counters{};
        std::array<float, kRenderStageCount> gpu{};
        if (profiler && profiler->hasGpuSample()) gpu = profiler->gpuMs();
        float gpuTotal = 0.0f;
        for (float v : gpu) gpuTotal += v;

        m_file << "frame," << m_frame << "," << fmt(t) << "," << fmt(processAgeMs())
               << "," << fmt(dt) << "," << rate << "," << (vkShelf ? "vk" : "local")
               << "," << (overview ? "1" : "0") << "," << fmt(scrollVel)
               << "," << (playing ? "1" : "0") << "," << fmt(audioPosSec * 1000.0)
               << "," << counters.draws << "," << counters.triangles << ","
               << counters.textureBinds << "," << counters.textureBindSkips << ","
               << fmt(profilerActive ? gpuTotal : 0.0f);
        for (size_t i = 0; i < kRenderStageCount; ++i) m_file << "," << fmt(profilerActive ? gpu[i] : 0.0f);
        m_file << "," << fmt(cpuMs) << "," << fmt(rssMb) << "," << fmt(privMb)
               << "," << fmt(vramMb) << "," << fmt(static_cast<double>(textureBytes) / (1024.0 * 1024.0));
        std::string extraCol = (m_frame == 1) ? "first_frame" : std::string();
        if (!extra.empty()) {
            if (!extraCol.empty()) extraCol += ";";
            extraCol += extra;
        }
        m_file << "," << extraCol << "\n";
        if ((m_frame % 60) == 0) m_file.flush();
    }

    void flush() {
        if (m_enabled && m_file.is_open()) m_file.flush();
    }

private:
    AppTelemetry() = default;
    static double glfwGetTimeMs() {
        LARGE_INTEGER f{}, n{};
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&n);
        return f.QuadPart > 0 ? static_cast<double>(n.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart) : 0.0;
    }
    double elapsedMs() const {
        LARGE_INTEGER n{};
        QueryPerformanceCounter(&n);
        return static_cast<double>(n.QuadPart - m_startQpc) * 1000.0 / static_cast<double>(m_freq);
    }
    double processAgeMs() const {
        if (!m_creationQpcApproxValid) return elapsedMs();
        FILETIME nowFt{};
        GetSystemTimeAsFileTime(&nowFt);
        ULARGE_INTEGER c{}, n{};
        c.LowPart = m_processCreation.dwLowDateTime; c.HighPart = m_processCreation.dwHighDateTime;
        n.LowPart = nowFt.dwLowDateTime; n.HighPart = nowFt.dwHighDateTime;
        if (n.QuadPart <= c.QuadPart) return elapsedMs();
        return static_cast<double>(n.QuadPart - c.QuadPart) / 10000.0;
    }
    static std::string fmt(double v) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.3f", v);
        return buf;
    }
    static std::string fmt(float v) { return fmt(static_cast<double>(v)); }
    static std::string sanitize(const char* text) {
        std::string s = text ? text : "";
        for (char& c : s) {
            if (c == ',' || c == '\n' || c == '\r') c = ' ';
        }
        return s;
    }

    bool m_initialized = false;
    bool m_enabled = false;
    bool m_hasNvx = false;
    bool m_hasAti = false;
    bool m_creationQpcApproxValid = false;
    std::filesystem::path m_path;
    std::ofstream m_file;
    long long m_freq = 1;
    long long m_startQpc = 0;
    FILETIME m_processCreation{};
    uint64_t m_frame = 0;
    uint64_t m_lastCpuTicks = 0;
    double m_lastFrameMs = 0.0;
    double m_t0 = 0.0;
};
