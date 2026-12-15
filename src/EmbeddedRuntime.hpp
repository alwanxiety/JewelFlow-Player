#pragma once
#include <filesystem>
#include <string>

std::filesystem::path prepareEmbeddedRuntime();

// SHA-256 (hex, lower-case) файла из встроенного runtime-ресурса, либо пустая строка.
std::string embeddedRuntimeFileHash(const std::string& name);
