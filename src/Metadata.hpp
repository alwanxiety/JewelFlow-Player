#pragma once
#include <glad/glad.h>
#include <glm/glm.hpp>
#include <string>

struct TrackData {
    std::wstring widePath;
    std::string filePath;
    std::string title;
    std::string artist;
    std::string album;
    std::string formatBadge;
    std::string embeddedLyrics;
    std::wstring searchKeyLower;
    std::wstring coverImagePath;
    glm::vec3 accentColor{0.96f, 0.22f, 0.38f};
    GLuint coverTex = 0;
    GLuint spineTex = 0;
    GLuint badgeTex = 0;
    bool hasRealCover = false;
};

class MetadataParser {
public:
    static TrackData parse(const std::wstring& path, int index);
    static void cleanup(TrackData& track);
    static std::wstring toLowerWide(const std::wstring& str);
    static std::wstring utf8ToWide(const std::string& utf8);
    static std::string wideToUtf8(const std::wstring& wide);

    static void computeAccentFromMemory(const unsigned char* data, int size, glm::vec3* outAccent);
    static void computeAccentFromFile(const std::wstring& path, glm::vec3* outAccent);
    static bool getImageDimensions(const std::wstring& path, int* outWidth, int* outHeight);
    static GLuint uploadTextureFromMemory(const unsigned char* data, int size, glm::vec3* outAccent);
    static GLuint uploadTextureFromFile(const std::wstring& path, glm::vec3* outAccent);
    static GLuint createFallbackCoverTexture(const glm::vec3& accent);
    static GLuint createCoverBottomBadgeGDI(const std::wstring& artist, const std::wstring& title, const glm::vec3& accent);
};