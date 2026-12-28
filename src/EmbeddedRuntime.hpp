#pragma once
#include <atomic>
#include <filesystem>
#include <string>

std::filesystem::path prepareEmbeddedRuntime(const std::atomic<bool>* cancel = nullptr);
std::filesystem::path ensureEmbeddedPlaywrightRuntime(const std::atomic<bool>* cancel = nullptr);

// SHA-256 (hex, lower-case) файла из встроенного runtime-ресурса, либо пустая строка.
std::string embeddedRuntimeFileHash(const std::string& name);
