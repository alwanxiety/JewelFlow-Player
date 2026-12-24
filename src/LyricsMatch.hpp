#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

#include "Metadata.hpp"

namespace LyricsMatch {

struct TrackMeta {
    std::string title;
    std::string artist;
    int durationSec = 0;
};

struct Candidate {
    std::string trackName;
    std::string artistName;
    std::string albumName;
    float durationSec = 0.0f;
    bool hasSynced = false;
    bool hasPlain = false;
};

struct Score {
    float total = 0.0f;
    float titleScore = 0.0f;
    float artistScore = 0.0f;
    float durationScore = 0.0f;
    float versionScore = 0.0f;
    unsigned requestedVersion = 0;
    unsigned candidateVersion = 0;
    bool syncedSuitable = false;
    bool plausible = false;
};

namespace detail {

inline std::string lowerAscii(std::string s) {
    bool asciiOnly = true;
    for (unsigned char c : s) {
        if (c >= 128) {
            asciiOnly = false;
            break;
        }
    }
    if (asciiOnly) {
        for (char& ch : s) {
            const unsigned char c = static_cast<unsigned char>(ch);
            if (c < 128) ch = static_cast<char>(std::tolower(c));
        }
        return s;
    }
    const std::wstring wide = MetadataParser::utf8ToWide(s);
    if (!wide.empty()) {
        const std::string lowered = MetadataParser::wideToUtf8(MetadataParser::toLowerWide(wide));
        if (!lowered.empty()) return lowered;
    }
    return s;
}

inline bool isWordChar(unsigned char c) {
    return std::isalnum(c) != 0 || c >= 128;
}

inline std::string normalizeText(const std::string& text) {
    const std::string lower = lowerAscii(text);
    std::string out;
    out.reserve(lower.size());
    bool space = false;
    for (unsigned char c : lower) {
        if (isWordChar(c)) {
            out.push_back(static_cast<char>(c));
            space = false;
        } else if (!space && !out.empty()) {
            out.push_back(' ');
            space = true;
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

inline std::vector<std::string> tokens(const std::string& normalized) {
    std::vector<std::string> result;
    size_t start = 0;
    while (start < normalized.size()) {
        const size_t end = normalized.find(' ', start);
        if (end == std::string::npos) {
            if (start < normalized.size()) result.push_back(normalized.substr(start));
            break;
        }
        if (end > start) result.push_back(normalized.substr(start, end - start));
        start = end + 1;
    }
    return result;
}

inline bool containsPhrase(const std::string& text, const std::string& phrase) {
    if (phrase.empty() || text.size() < phrase.size()) return false;
    size_t pos = 0;
    while ((pos = text.find(phrase, pos)) != std::string::npos) {
        const bool leftOk = pos == 0 || !isWordChar(static_cast<unsigned char>(text[pos - 1]));
        const size_t after = pos + phrase.size();
        const bool rightOk = after >= text.size() || !isWordChar(static_cast<unsigned char>(text[after]));
        if (leftOk && rightOk) return true;
        pos = after;
    }
    return false;
}

inline bool endsWithPhrase(const std::string& text, const std::string& phrase) {
    if (phrase.empty() || text.size() < phrase.size()) return false;
    const size_t start = text.size() - phrase.size();
    if (text.compare(start, phrase.size(), phrase) != 0) return false;
    return start == 0 || !isWordChar(static_cast<unsigned char>(text[start - 1]));
}

inline unsigned scanVersionTags(const std::string& text) {
    const std::string lower = lowerAscii(text);
    unsigned mask = 0;
    if (containsPhrase(lower, "radio edit") || containsPhrase(lower, "radio version") ||
        containsPhrase(lower, "single edit")) mask |= 1u << 0; // RadioEdit
    if (containsPhrase(lower, "sped up") || containsPhrase(lower, "speed up") ||
        containsPhrase(lower, "spedup")) mask |= 1u << 1; // SpedUp
    if (containsPhrase(lower, "nightcore")) mask |= 1u << 2;
    if (containsPhrase(lower, "slowed") || containsPhrase(lower, "reverb")) mask |= 1u << 3;
    if (containsPhrase(lower, "remix") || containsPhrase(lower, "bootleg") ||
        containsPhrase(lower, "mashup")) mask |= 1u << 4;
    if (containsPhrase(lower, "live") || containsPhrase(lower, "concert")) mask |= 1u << 5;
    if (containsPhrase(lower, "acoustic") || containsPhrase(lower, "unplugged")) mask |= 1u << 6;
    if (containsPhrase(lower, "instrumental") || containsPhrase(lower, "karaoke") ||
        containsPhrase(lower, "off vocal") || containsPhrase(lower, "backing track") ||
        containsPhrase(lower, "minus")) mask |= 1u << 7;
    if (containsPhrase(lower, "cover") || containsPhrase(lower, "tribute")) mask |= 1u << 8;
    return mask;
}

inline std::string collectTagSegments(const std::string& title) {
    std::string segments;
    const size_t n = title.size();
    for (size_t i = 0; i < n; ++i) {
        if (title[i] == '(' || title[i] == '[') {
            const char close = title[i] == '(' ? ')' : ']';
            size_t j = i + 1;
            while (j < n && title[j] != close) ++j;
            segments.append(" ");
            segments.append(title, i + 1, j - (i + 1));
            segments.append(" ");
            i = j;
        }
    }
    const size_t dash = title.rfind(" - ");
    if (dash != std::string::npos) {
        segments.append(" ");
        segments.append(title.substr(dash + 3));
        segments.append(" ");
    }
    return segments;
}

inline unsigned detectVersionMask(const std::string& title, const std::string& album = {}) {
    unsigned mask = scanVersionTags(collectTagSegments(title));
    const std::string normalized = normalizeText(title);
    const auto titleTokens = tokens(normalized);
    if (titleTokens.size() >= 2) {
        if (endsWithPhrase(normalized, "radio edit") || endsWithPhrase(normalized, "radio version") ||
            endsWithPhrase(normalized, "single edit")) mask |= 1u << 0;
        if (endsWithPhrase(normalized, "sped up") || endsWithPhrase(normalized, "speed up") ||
            endsWithPhrase(normalized, "spedup")) mask |= 1u << 1;
        if (endsWithPhrase(normalized, "nightcore")) mask |= 1u << 2;
        if (endsWithPhrase(normalized, "slowed") || endsWithPhrase(normalized, "slowed reverb") ||
            endsWithPhrase(normalized, "reverb")) mask |= 1u << 3;
        if (endsWithPhrase(normalized, "remix") || endsWithPhrase(normalized, "bootleg") ||
            endsWithPhrase(normalized, "mashup")) mask |= 1u << 4;
        if (endsWithPhrase(normalized, "live") || endsWithPhrase(normalized, "concert")) mask |= 1u << 5;
        if (endsWithPhrase(normalized, "acoustic") || endsWithPhrase(normalized, "unplugged")) mask |= 1u << 6;
        if (endsWithPhrase(normalized, "instrumental") || endsWithPhrase(normalized, "karaoke") ||
            endsWithPhrase(normalized, "off vocal") || endsWithPhrase(normalized, "backing track") ||
            endsWithPhrase(normalized, "minus")) mask |= 1u << 7;
        if (endsWithPhrase(normalized, "cover") || endsWithPhrase(normalized, "tribute")) mask |= 1u << 8;
    }
    if (!album.empty()) {
        mask |= scanVersionTags(collectTagSegments(album));
        const std::string albumLower = lowerAscii(album);
        if (containsPhrase(albumLower, "live at") || containsPhrase(albumLower, "live in") ||
            containsPhrase(albumLower, "live from") || containsPhrase(albumLower, "live on")) {
            mask |= 1u << 5;
        }
    }
    return mask;
}

inline std::string simplifyTitle(const std::string& title) {
    std::string out;
    out.reserve(title.size());
    const size_t n = title.size();
    for (size_t i = 0; i < n; ++i) {
        if (title[i] == '(' || title[i] == '[') {
            const char close = title[i] == '(' ? ')' : ']';
            size_t j = i + 1;
            while (j < n && title[j] != close) ++j;
            const std::string inside = title.substr(i + 1, j - (i + 1));
            const std::string insideLower = lowerAscii(inside);
            const bool feat = containsPhrase(insideLower, "feat") || containsPhrase(insideLower, "ft") ||
                              containsPhrase(insideLower, "with") || containsPhrase(insideLower, "from");
            if (feat || scanVersionTags(inside) != 0 || insideLower.find("remaster") != std::string::npos ||
                insideLower.find("deluxe") != std::string::npos || insideLower.find("bonus") != std::string::npos) {
                out.push_back(' ');
            } else {
                out.push_back(' ');
                out.append(inside);
                out.push_back(' ');
            }
            i = j;
        } else {
            out.push_back(title[i]);
        }
    }
    const size_t dash = out.rfind(" - ");
    if (dash != std::string::npos) {
        const std::string suffix = out.substr(dash + 3);
        if (scanVersionTags(suffix) != 0 || lowerAscii(suffix).find("remaster") != std::string::npos) {
            out.resize(dash);
        }
    }
    return normalizeText(out);
}

inline std::vector<std::string> artistTokens(const std::string& artist) {
    std::string lower = lowerAscii(artist);
    size_t cut = std::string::npos;
    for (const char* sep : {",", " feat", " ft", " & ", " x "}) {
        const size_t pos = lower.find(sep);
        if (pos != std::string::npos && pos < cut) cut = pos;
    }
    if (cut != std::string::npos) lower.resize(cut);
    return tokens(normalizeText(lower));
}

inline float jaccard(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    if (a.empty() || b.empty()) return 0.0f;
    std::vector<std::string> ua = a;
    std::vector<std::string> ub = b;
    std::sort(ua.begin(), ua.end());
    ua.erase(std::unique(ua.begin(), ua.end()), ua.end());
    std::sort(ub.begin(), ub.end());
    ub.erase(std::unique(ub.begin(), ub.end()), ub.end());
    size_t inter = 0;
    size_t i = 0, j = 0;
    while (i < ua.size() && j < ub.size()) {
        if (ua[i] == ub[j]) { ++inter; ++i; ++j; }
        else if (ua[i] < ub[j]) ++i;
        else ++j;
    }
    const size_t uni = ua.size() + ub.size() - inter;
    return uni > 0 ? static_cast<float>(inter) / static_cast<float>(uni) : 0.0f;
}

} // namespace detail

inline Score scoreCandidate(const TrackMeta& meta, const Candidate& candidate) {
    Score result;
    result.requestedVersion = detail::detectVersionMask(meta.title);
    result.candidateVersion = detail::detectVersionMask(candidate.trackName, candidate.albumName);

    const std::string reqTitle = detail::normalizeText(meta.title);
    const std::string candTitle = detail::normalizeText(candidate.trackName);
    const std::string reqBase = detail::simplifyTitle(meta.title);
    const std::string candBase = detail::simplifyTitle(candidate.trackName);
    if (!candTitle.empty()) {
        if (reqTitle == candTitle) {
            result.titleScore = 50.0f;
        } else if (!reqBase.empty() && reqBase == candBase) {
            result.titleScore = 42.0f;
        } else {
            const auto rt = detail::tokens(reqBase.empty() ? reqTitle : reqBase);
            const auto ct = detail::tokens(candBase.empty() ? candTitle : candBase);
            const float overlap = detail::jaccard(rt, ct);
            result.titleScore = overlap * 35.0f;
            if (overlap == 0.0f && !reqBase.empty() && !candBase.empty() &&
                (reqBase.find(candBase) != std::string::npos ||
                 candBase.find(reqBase) != std::string::npos)) {
                result.titleScore = 28.0f;
            }
        }
    }

    if (meta.artist.empty()) {
        result.artistScore = 10.0f;
    } else if (!candidate.artistName.empty()) {
        const auto ra = detail::artistTokens(meta.artist);
        const auto ca = detail::artistTokens(candidate.artistName);
        const float overlap = detail::jaccard(ra, ca);
        if (detail::normalizeText(meta.artist) == detail::normalizeText(candidate.artistName) ||
            overlap >= 0.999f) {
            result.artistScore = 25.0f;
        } else if (overlap >= 0.5f) {
            result.artistScore = 12.0f + 10.0f * overlap;
        } else if (overlap > 0.0f) {
            result.artistScore = 8.0f * overlap;
        }
    }

    if (meta.durationSec > 0 && candidate.durationSec > 0.0f) {
        const float diff = std::fabs(candidate.durationSec - static_cast<float>(meta.durationSec));
        if (diff <= 1.5f) result.durationScore = 25.0f;
        else if (diff <= 3.0f) result.durationScore = 20.0f;
        else if (diff <= 6.0f) result.durationScore = 12.0f;
        else if (diff <= 10.0f) result.durationScore = 4.0f;
        else if (diff <= 15.0f) result.durationScore = -8.0f;
        else if (diff <= 25.0f) result.durationScore = -20.0f;
        else result.durationScore = -35.0f;
    }

    if (result.requestedVersion == result.candidateVersion) {
        result.versionScore = 15.0f;
    } else if (result.requestedVersion == 0) {
        result.versionScore = -18.0f;
    } else if (result.candidateVersion == 0) {
        result.versionScore = -15.0f;
    } else if ((result.requestedVersion & result.candidateVersion) != 0) {
        result.versionScore = -8.0f;
    } else {
        result.versionScore = -25.0f;
    }

    result.plausible = result.titleScore >= 22.0f &&
                       (meta.artist.empty() || result.artistScore >= 8.0f);
    const bool durationCompatible = meta.durationSec <= 0 || candidate.durationSec <= 0.0f ||
                                    result.durationScore >= 12.0f;
    result.syncedSuitable = result.titleScore >= 24.0f &&
                            (meta.artist.empty() || result.artistScore >= 8.0f) &&
                            durationCompatible &&
                            result.versionScore == 15.0f;

    result.total = result.titleScore + result.artistScore + result.durationScore + result.versionScore;
    if (candidate.hasSynced) {
        result.total += result.syncedSuitable ? 35.0f : -12.0f;
    }
    return result;
}

} // namespace LyricsMatch
