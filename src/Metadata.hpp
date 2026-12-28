#pragma once
#include <glad/glad.h>
#include <glm/glm.hpp>
#include <optional>
#include <string>
#include <vector>

struct TrackData {
    std::wstring widePath;
    std::string filePath;
    std::string title;
    std::string artist;
    std::string album;
    std::string formatBadge;
    std::string embeddedLyrics;
    bool hasEmbeddedLyrics = false;
    std::wstring searchKeyLower;
    std::wstring coverImagePath;
    glm::vec3 accentColor{0.52f, 0.53f, 0.55f};
    GLuint badgeTex = 0;
    bool hasRealCover = false;
};

struct PreparedCover {
    std::vector<unsigned char> pixels;
    int width = 0;
    int height = 0;
    std::optional<glm::vec3> accent;
    int sourceWidth = 0;
    int sourceHeight = 0;
};

class MetadataParser {
public:
    static TrackData parse(const std::wstring& path, int index, bool resolveCover = true);
    static void resolveCoverPath(TrackData& track);
    static std::string readEmbeddedLyrics(const std::wstring& path);
    static glm::vec3 fallbackAccent(int index);
    static void cleanup(TrackData& track);
    static std::wstring toLowerWide(const std::wstring& str);
    static std::wstring utf8ToWide(const std::string& utf8);
    static std::string wideToUtf8(const std::wstring& wide);

    static bool getImageDimensions(const std::wstring& path, int* outWidth, int* outHeight);
    static PreparedCover prepareCoverFromFile(const std::wstring& path, bool measureAccent, int maxDimension = 1024);
    static GLuint uploadPreparedCover(const PreparedCover& cover);
    static GLuint uploadTextureFromMemory(const unsigned char* data, int size, glm::vec3* outAccent);
    static GLuint uploadTextureFromFile(const std::wstring& path, glm::vec3* outAccent);
    static PreparedCover prepareFallbackCover(const glm::vec3& accent);
    static GLuint createFallbackCoverTexture(const glm::vec3& accent);
    static PreparedCover rasterizeCoverBadge(const std::wstring& artist, const std::wstring& title);
    static GLuint uploadCoverBadge(const PreparedCover& badge);
};
