#pragma once

#include <cmath>
#include <cstdio>
#include <string>

namespace LrcUtils {

inline std::string stripUtf8Bom(std::string text) {
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        return text.substr(3);
    }
    return text;
}

// Округляет общее время до целых сотых долей секунды, затем раскладывает
// на минуты/секунды/сотые. Исключает [00:010.00] и [00:60.00] на границах.
inline std::string formatTimestamp(double seconds) {
    if (!(seconds > 0.0)) seconds = 0.0;
    const long long totalCentis = static_cast<long long>(std::llround(seconds * 100.0));
    const long long totalSeconds = totalCentis / 100;
    const long long centis = totalCentis % 100;
    const long long minutes = totalSeconds / 60;
    const long long secs = totalSeconds % 60;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "[%02lld:%02lld.%02lld]",
                  minutes, secs, centis);
    return std::string(buf);
}

} // namespace LrcUtils
