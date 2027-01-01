#pragma once

#include <windows.h>

#include <glad/glad.h>
#include <imgui.h>

#include <cstdint>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "AudioEngine.hpp"
#include "LyricsFetcher.hpp"

extern bool g_showTrackEditor;
extern int g_trackEditorIndex;
extern int g_trackEditorVkIndex;
extern std::string g_trackEditorVkId;
extern int g_trackEditorVkAccount;
extern char g_editorUrl[2048];
extern std::string g_editorLyrics;
extern std::wstring g_editorCoverPath;
extern GLuint g_editorCoverTex;
extern int g_editorCoverW;
extern int g_editorCoverH;
extern std::mutex g_editorMutex;
extern bool g_editorBusy;
extern bool g_editorStatusOk;
extern std::string g_editorStatus;
extern bool g_editorFetchDone;
extern std::vector<ImDrawList*> g_editorForegroundDrawLists;
extern std::string g_editorFetchedLyrics;
extern LyricsResult g_editorFetchedResult;
extern LyricsResult g_editorFetchedResultPending;
extern std::thread g_editorFetchThread;
extern bool g_editorCoverApplyPending;
extern std::wstring g_editorCoverApplyPath;
extern int g_editorCoverApplyIndex;
extern std::wstring g_editorCoverApplyTrackPath;
extern int g_editorFetchDoneTrack;
extern std::string g_editorFetchedDisplay;
extern bool g_editorLyricsApplyPending;
extern int g_editorLyricsApplyIndex;
extern std::wstring g_editorLyricsApplyTrackPath;
extern bool g_editorLyricsApplyHasText;
extern float g_editorAnim;
extern bool g_editorClosing;
extern ImVec2 g_editorOriginMin;
extern ImVec2 g_editorOriginMax;
extern bool g_editorResumePending;
extern int g_editorResumeTrack;
extern float g_editorResumePos;
extern bool g_editorResumePaused;
extern std::wstring g_editorWritePath;
extern std::function<void()> g_editorWriteJob;
extern std::wstring g_editorLyricsToRead;
extern std::future<std::string> g_editorEmbeddedRead;
extern uint64_t g_editorReadGeneration;
extern uint64_t g_editorReadingGeneration;
extern char g_editorTitle[1024];
extern char g_editorArtist[1024];
extern std::optional<std::tuple<std::wstring, std::string, std::string>> g_editorMetadataApplied;

void setEditorStatusLocked(const std::string& text, bool ok);
void clearEditorCoverPreview();
void loadEditorCoverPreview(const std::wstring& path);
std::wstring chooseEditorImageFile(HWND hwnd);
std::wstring chooseVkSessionFile(HWND hwnd);
void openTrackEditor(int idx);
void openVkTrackEditor(int vkIndex);
int resolveVkEditorTrackIndex();
bool isVkEditorVirtual();
bool saveEditorVkTrackNames();
std::string serializeLyricsLrc(const LyricsResult& result);
void startEditorUrlFetch(const std::string& url, int trackIdx);
void stopPlaybackForEditorTagging(int trackIdx, AudioEngine& audio);
void saveEditorTrackNames(int index, AudioEngine& audio);
void startEditorCoverEmbed(int trackIdx, AudioEngine& audio);
void startEditorLyricsEmbed(int trackIdx, AudioEngine& audio);
void processEditorJobs(AudioEngine& audio);
void cleanupEditorThreads();
bool InputEditorLyricsMultiline(const char* label, std::string& text, const ImVec2& size,
                                ImGuiInputTextFlags flags);
