#include "Animation.hpp"
#include "LyricsFetcher.hpp"
#include "CoverFetcher.hpp"
#include "Metadata.hpp"
#include "LibraryLoader.hpp"
#include "MiniLyricsTransition.hpp"
#include "Normalization.hpp"

#include <chrono>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <filesystem>

static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::cerr << "FAIL: " #cond " at line " << __LINE__ << "\n";     \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

static std::string mp4Atom(std::string_view type, const std::string& payload) {
    const auto size = static_cast<uint32_t>(8 + payload.size());
    std::string atom(4, '\0');
    for (int byte = 0; byte < 4; ++byte) {
        atom[byte] = static_cast<char>(size >> (24 - byte * 8));
    }
    atom.append(type);
    atom.append(payload);
    return atom;
}

static std::string taggedMp4(const std::string& picture, const std::string& album,
                            const std::string& lyrics = "Example lyrics") {
    auto item = [](std::string_view name, char type, const std::string& data) {
        std::string flags(8, '\0');
        flags[3] = type;
        return mp4Atom(name, mp4Atom("data", flags + data));
    };
    const auto items = item("\xA9" "nam", 1, "Same title") + item("\xA9" "ART", 1, "Same artist")
                     + item("\xA9" "alb", 1, album) + item("\xA9" "lyr", 1, lyrics)
                     + item("covr", 14, picture);
    return mp4Atom("moov", mp4Atom("udta", mp4Atom("meta", std::string(4, '\0') + mp4Atom("ilst", items))));
}

int main(int argc, char** argv) {
    // Режим диагностики: разобрать реальный аудиофайл и напечатать метаданные.
    // Позволяет проверить ID3/FLAC/OGG/WAV-парсеры без запуска GUI.
    if (argc > 1) {
        const TrackData t = MetadataParser::parse(MetadataParser::utf8ToWide(argv[1]), 0);
        std::cout << "title=" << t.title << "\n"
                  << "artist=" << t.artist << "\n"
                  << "album=" << t.album << "\n"
                  << "format=" << t.formatBadge << "\n"
                  << "hasRealCover=" << (t.hasRealCover ? "true" : "false") << "\n"
                  << "coverPath=" << MetadataParser::wideToUtf8(t.coverImagePath) << "\n"
                  << "lyricsLen=" << t.embeddedLyrics.size() << "\n";
        return 0;
    }

    // 1. Синхронизированный LRC: строки должны сортироваться по времени.
    {
        const std::string lrc =
            "[00:01.00]one\n"
            "[00:03.50]two\n"
            "[00:02.00]middle\n"
            "[ar:Artist]\n";
        const LyricsResult r = LyricsFetcher::parseRawLyrics(lrc, "TEST");
        CHECK(r.status == LyricsStatus::FoundSynced);
        CHECK(r.lines.size() == 3);
        if (r.lines.size() == 3) {
            CHECK(r.lines[0].timeSec < r.lines[1].timeSec);
            CHECK(r.lines[1].timeSec < r.lines[2].timeSec);
        }
    }

    // 2. Обычный текст без таймкодов.
    {
        const LyricsResult r = LyricsFetcher::parseRawLyrics("line1\nline2\n", "TEST");
        CHECK(r.status == LyricsStatus::FoundPlain);
        CHECK(r.lines.size() == 2);
    }
    {
        const auto shortLrc = LyricsFetcher::parseRawLyrics("[00:00.00] First\n[00:04.00] Second\n", "TEST");
        CHECK(shortLrc.status == LyricsStatus::FoundSynced);
        CHECK(shortLrc.lines.size() == 2);
    }

    {
        const std::string lyrics = "[source:GENIUS]\n[type:plain]\n"
                                   "[Бридж: Исполнитель]\nПервая строка\n\n"
                                   "[Припев: Исполнитель]\nВторая строка\n";
        const auto result = LyricsFetcher::parseRawLyrics(lyrics, "GENIUS");
        CHECK(result.status == LyricsStatus::FoundPlain);
        CHECK(result.plainText == "[Бридж: Исполнитель]\nПервая строка\n\n"
                                  "[Припев: Исполнитель]\nВторая строка");
        CHECK(result.lines.size() == 5);
        if (result.lines.size() == 5) {
            CHECK(result.lines[0].text == "[Бридж: Исполнитель]");
            CHECK(result.lines[3].text == "[Припев: Исполнитель]");
        }
    }

    // 2b. Genius: song_id, HTML пояснений, referents JSON и привязка к строкам.
    {
        CHECK(LyricsFetcher::extractGeniusSongId(
                  "<script>window.__PRELOADED_STATE__ = {\"song_id\":1063,\"title\":\"x\"};</script>") == "1063");
        CHECK(LyricsFetcher::extractGeniusSongId(R"(raw: \"song_id\":1063,\"song_title\":\"x\")") == "1063");
        CHECK(LyricsFetcher::extractGeniusSongId("<html>no id</html>").empty());
        CHECK(LyricsFetcher::buildGeniusReferentsPath("1063", 1) ==
              "/api/referents?song_id=1063&per_page=50&text_format=html&page=1");
        CHECK(LyricsFetcher::buildGeniusReferentsPath("a b", 3).find("song_id=a%20b") != std::string::npos);

        CHECK(LyricsFetcher::annotationHtmlToText(
                  "<p>Hello <a href=\"x\">world</a> &amp; <b>friends</b><br>Second&nbsp;line</p>") ==
              "Hello world & friends\nSecond line");
        CHECK(LyricsFetcher::annotationHtmlToText("<script>bad()</script><p>  A   B  </p>") == "A   B");
        CHECK(LyricsFetcher::annotationHtmlToText("<p>&#65;&#x42; &mdash;</p>").rfind("AB", 0) == 0);

        const std::string refJson = R"({"response":{"referents":[
  {"fragment":"Line one","annotations":[
    {"verified":false,"votes_total":99,"body":{"html":"<p>plain note</p>"}},
    {"verified":true,"votes_total":1,"body":{"html":"<p>verified <i>note</i></p>"}}
  ]},
  {"fragment":"Line two","annotations":[
    {"verified":false,"votes_total":0,"body":{"html":""}}
  ]},
  {"fragment":"Line three","annotations":[
    {"verified":false,"votes_total":5,"body":{"html":"<p>five</p>"}},
    {"verified":false,"votes_total":7,"body":{"html":"<p>seven</p>"}}
  ]}
]}})";
        int refCount = -1;
        auto parsed = LyricsFetcher::parseGeniusReferentsJson(refJson, &refCount);
        CHECK(refCount == 3);
        CHECK(parsed.size() == 2);
        if (parsed.size() == 2) {
            CHECK(parsed[0].fragment == "Line one");
            CHECK(parsed[0].text == "verified note");
            CHECK(parsed[0].verified);
            CHECK(parsed[1].fragment == "Line three");
            CHECK(parsed[1].text == "seven");
            CHECK(!parsed[1].verified);
        }
        CHECK(LyricsFetcher::parseGeniusReferentsJson("{not json").empty());
        CHECK(LyricsFetcher::parseGeniusReferentsJson(R"({"response":{"referents":[]}})").empty());
        CHECK(LyricsFetcher::parseGeniusReferentsJson(
                  R"({"response":{"referents":[{"fragment":"","annotations":[{"body":{"html":null}}]}]}})").empty());

        LyricsResult bindRes = LyricsFetcher::parseRawLyrics(
            "[Verse 1]\nFirst line\nSecond line\nThird line with chorus\nFourth line", "GENIUS");
        bindRes.annotations = {
            {"[Verse 1]", "heading", false, -1, -1},
            {"chorus", "substring", false, -1, -1},
            {"  First   line \n Second line ", "multi", false, -1, -1},
            {"chorus", "second on same line", true, -1, -1},
            {"Missing fragment", "unbound", false, -1, -1},
        };
        LyricsFetcher::bindGeniusAnnotations(bindRes);
        CHECK(bindRes.annotations.size() == 5);
        if (bindRes.annotations.size() == 5) {
            CHECK(bindRes.annotations[0].lineStart == 0 && bindRes.annotations[0].lineEnd == 0);
            CHECK(bindRes.annotations[1].lineStart == 3 && bindRes.annotations[1].lineEnd == 3);
            CHECK(bindRes.annotations[2].lineStart == 1 && bindRes.annotations[2].lineEnd == 2);
            CHECK(bindRes.annotations[3].lineStart == 3 && bindRes.annotations[3].lineEnd == 3);
            CHECK(bindRes.annotations[4].lineStart == -1);
        }
        LyricsFetcher::bindGeniusAnnotations(bindRes);
        CHECK(bindRes.annotations[1].lineStart == 3);
    }

    // 3. Ключевая регрессия: кириллические названия не должны схлопываться
    //    в один и тот же хэш обложки.
    {
        const std::string a = CoverFetcher::computeTrackCoverHash("Баста", "Сансара");
        const std::string b = CoverFetcher::computeTrackCoverHash("Баста", "Мой город");
        CHECK(!a.empty());
        CHECK(a != b);
        CHECK(a == CoverFetcher::computeTrackCoverHash("Баста", "Сансара"));
    }

    // 4. UTF-8 <-> UTF-16.
    {
        const std::wstring w = MetadataParser::utf8ToWide("Привет, мир");
        CHECK(MetadataParser::wideToUtf8(w) == "Привет, мир");
    }

    // 5. Ручной текст должен оставаться manual после перезапуска (дисковый кэш),
    //    иначе автопоиск сможет его перезаписать.
    {
        const std::wstring fakePath = L"C:\\__jewelflow_test_manual__\\track.mp3";
        LyricsResult manual = LyricsFetcher::parseRawLyrics("manual line one\nmanual line two\n", "MANUAL");
        manual.manual = true;
        CHECK(LyricsFetcher::saveToDiskCache(fakePath, manual));

        LyricsResult loaded;
        CHECK(LyricsFetcher::loadFromDiskCache(fakePath, loaded));
        CHECK(loaded.manual);
        CHECK(loaded.status == LyricsStatus::FoundPlain);

        LyricsFetcher fetcher;
        fetcher.requestLyrics(fakePath, "test", "test", 120);
        auto snapshot = fetcher.getLyrics(fakePath);
        for (int attempt = 0; !snapshot->manual && attempt < 200; ++attempt) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            snapshot = fetcher.getLyrics(fakePath);
        }
        CHECK(snapshot->manual);
        const auto replacement = LyricsFetcher::parseRawLyrics("replacement text\n", "MANUAL");
        fetcher.setManualLyrics(fakePath, replacement);
        CHECK(fetcher.getLyrics(fakePath)->plainText == replacement.plainText);
        CHECK(snapshot->plainText == loaded.plainText);

        std::error_code ec;
        std::filesystem::remove(
            LyricsFetcher::getLyricsCacheDir() /
                (LyricsFetcher::computePathHash(fakePath) + ".lrc"),
            ec);
    }

    // 5b. Sidecar-кэш Genius-аннотаций: round-trip, удаление и битый файл.
    {
        namespace fs = std::filesystem;
        const std::wstring annPath = L"Z:\\__jewelflow_annotations_cache_test__.mp3";
        const auto lrcFile = LyricsFetcher::getLyricsCacheDir() /
            (LyricsFetcher::computePathHash(annPath) + ".lrc");
        const auto sidecarFile = LyricsFetcher::getLyricsCacheDir() /
            (LyricsFetcher::computePathHash(annPath) + ".annotations.json");
        std::error_code ec;
        fs::remove(lrcFile, ec);
        fs::remove(sidecarFile, ec);

        LyricsResult annRes = LyricsFetcher::parseRawLyrics("First line\nSecond line", "GENIUS");
        annRes.geniusSongId = "1063";
        annRes.annotations = {
            {"First line", "note with \"quotes\"\nand newline", true, -1, -1},
            {"Missing", "stale note", false, -1, -1},
        };
        CHECK(LyricsFetcher::saveToDiskCache(annPath, annRes));
        CHECK(fs::exists(sidecarFile));
        LyricsResult loaded;
        CHECK(LyricsFetcher::loadFromDiskCache(annPath, loaded));
        CHECK(loaded.geniusSongId == "1063");
        CHECK(loaded.annotations.size() == 2);
        if (loaded.annotations.size() == 2) {
            CHECK(loaded.annotations[0].fragment == "First line");
            CHECK(loaded.annotations[0].text == "note with \"quotes\"\nand newline");
            CHECK(loaded.annotations[0].verified);
            CHECK(loaded.annotations[0].lineStart == 0 && loaded.annotations[0].lineEnd == 0);
            CHECK(loaded.annotations[1].lineStart == -1);
        }

        LyricsResult plainManual = LyricsFetcher::parseRawLyrics("Only lyrics", "MANUAL");
        plainManual.manual = true;
        CHECK(LyricsFetcher::saveToDiskCache(annPath, plainManual));
        CHECK(!fs::exists(sidecarFile));
        CHECK(LyricsFetcher::loadFromDiskCache(annPath, loaded));
        CHECK(loaded.annotations.empty() && loaded.geniusSongId.empty());

        {
            std::ofstream bad(sidecarFile, std::ios::binary | std::ios::trunc);
            bad << "{broken";
        }
        CHECK(LyricsFetcher::loadFromDiskCache(annPath, loaded));
        CHECK(loaded.lines.size() >= 1 && loaded.annotations.empty());

        {
            std::ofstream partial(sidecarFile, std::ios::binary | std::ios::trunc);
            partial << "{\"geniusSongId\":\"999\",\"annotations\":[";
        }
        CHECK(LyricsFetcher::loadFromDiskCache(annPath, loaded));
        CHECK(loaded.geniusSongId.empty() && loaded.annotations.empty());

        fs::remove(lrcFile, ec);
        fs::remove(sidecarFile, ec);
    }

    // The same elapsed time gives the same response across refresh rates.
    {
        const auto sample = [](int fps) {
            const float dt = 1.0f / static_cast<float>(fps);
            const float weight = Animation::followWeight(18.0f, dt);
            float value = 0.0f;
            for (int frame = 0; frame < fps / 6; ++frame) {
                value = Animation::follow(value, 1.0f, weight);
            }
            return value;
        };
        CHECK(std::abs(sample(30) - sample(120)) < 0.00001f);
        CHECK(Animation::follow(0.9995f, 1.0f, 0.1f) == 1.0f);
        CHECK(Animation::advance(0.98f, 1.0f, 0.05f) == 1.0f);
        CHECK(Animation::advance(0.02f, 0.0f, 0.05f) == 0.0f);
        CHECK(Animation::smootherStep(0.0f) == 0.0f);
        CHECK(Animation::smootherStep(1.0f) == 1.0f);
    }

    // Imported editions with the same artist and title keep their own cover.
    {
        namespace fs = std::filesystem;
        using namespace std::chrono_literals;
        const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto folder = fs::current_path() / ("test-library-" + std::to_string(id));
        const auto first = folder / "first.m4a";
        const auto second = folder / "second.M4A";
        const auto ignored = folder / "not-a-track.txt";
        const auto missing = folder / "missing.wav";
        const std::string red = "P6\n1 1\n255\n" + std::string("\xFF\x00\x00", 3) + std::to_string(id);
        const std::string blue = "P6\n1 1\n255\n" + std::string("\x00\x00\xFF", 3) + std::to_string(id);
        fs::create_directory(folder);
        std::ofstream(first, std::ios::binary) << taggedMp4(red, "First edition");
        const std::string embeddedLrc = "[00:01.00] Example lyrics\n[00:04.00] Second line\n";
        std::ofstream(second, std::ios::binary) << taggedMp4(blue, "Second edition", embeddedLrc);
        std::ofstream(ignored) << "Not audio";

        LibraryLoader loader;
        loader.scan(folder);
        loader.addFile(missing.wstring());
        loader.addFile(first.wstring());
        loader.addFile(second.wstring());
        std::vector<LibraryLoader::ParsedTrack> tracks;
        std::vector<std::wstring> scanned;
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while ((tracks.size() < 3 || scanned.empty()) && std::chrono::steady_clock::now() < deadline) {
            for (auto& result : loader.takeParsedTracks(3)) tracks.push_back(std::move(result));
            if (scanned.empty()) scanned = loader.takeScannedPaths(16);
            if (tracks.size() < 3 || scanned.empty()) std::this_thread::sleep_for(10ms);
        }
        CHECK(scanned.size() == 2);
        CHECK(tracks.size() == 3);
        std::error_code cleanup;
        if (tracks.size() == 3) {
            CHECK(tracks[0].path == missing.wstring() && !tracks[0].track);
            CHECK(tracks[1].path == first.wstring() && tracks[1].track.has_value());
            CHECK(tracks[2].path == second.wstring() && tracks[2].track.has_value());
            if (tracks[1].track && tracks[2].track) {
                const auto& a = *tracks[1].track;
                const auto& b = *tracks[2].track;
                CHECK(a.album == "First edition" && b.album == "Second edition");
                CHECK(a.title == "Same title" && a.artist == "Same artist");
                CHECK(b.hasEmbeddedLyrics && b.embeddedLyrics.empty());
                CHECK(MetadataParser::readEmbeddedLyrics(b.widePath) == embeddedLrc);
                LyricsFetcher lyrics;
                lyrics.requestLyrics(b.widePath, b.title, b.artist, 120, b.hasEmbeddedLyrics);
                const auto lyricsDeadline = std::chrono::steady_clock::now() + 2s;
                auto result = lyrics.getLyrics(b.widePath);
                while (result->status == LyricsStatus::Loading && std::chrono::steady_clock::now() < lyricsDeadline) {
                    std::this_thread::sleep_for(5ms);
                    result = lyrics.getLyrics(b.widePath);
                }
                CHECK(result->status == LyricsStatus::FoundSynced && result->sourceBadge.ends_with("AUDIO TAG"));
                lyrics.shutdown();
                fs::remove(LyricsFetcher::getLyricsCacheDir() /
                           (LyricsFetcher::computePathHash(b.widePath) + ".lrc"), cleanup);
                CHECK(a.hasRealCover && b.hasRealCover && a.coverImagePath != b.coverImagePath);
                const auto sameCover = CoverFetcher::cacheEmbeddedCover(std::span(
                    reinterpret_cast<const uint8_t*>(red.data()), red.size()));
                CHECK(sameCover == fs::path(a.coverImagePath));
                const auto prepared = MetadataParser::prepareCoverFromFile(a.coverImagePath, true);
                CHECK(prepared.width == 1 && prepared.height == 1 && prepared.pixels.size() == 4);
                CHECK(prepared.accent.has_value());
                if (prepared.accent) {
                    const auto color = *prepared.accent;
                    CHECK(color.r > color.g && color.g == color.b);
                    CHECK(color.r < 0.85f && color.g > 0.25f);
                }
                fs::remove(a.coverImagePath, cleanup);
                fs::remove(b.coverImagePath, cleanup);
            }
        }

        const auto grayscale = folder / "monochrome.ppm";
        std::ofstream(grayscale, std::ios::binary) << "P6\n2 1\n255\n" << std::string("\x00\x00\x00\xFF\xFF\xFF", 6);
        const auto grayCover = MetadataParser::prepareCoverFromFile(grayscale.wstring(), true);
        CHECK(grayCover.accent.has_value());
        if (grayCover.accent) {
            const auto accent = *grayCover.accent;
            CHECK(accent.r == accent.g && accent.g == accent.b);
        }
        fs::remove(grayscale, cleanup);

        const auto muted = folder / "muted-rgb.ppm";
        std::ofstream(muted, std::ios::binary) << "P6\n1 1\n255\n" << std::string("\xD1\x72\x89", 3);
        const auto mutedCover = MetadataParser::prepareCoverFromFile(muted.wstring(), true);
        CHECK(mutedCover.accent.has_value());
        if (mutedCover.accent) {
            CHECK(glm::distance(*mutedCover.accent, glm::vec3(209, 114, 137) / 255.0f) < 0.001f);
        }
        fs::remove(muted, cleanup);

        std::vector<fs::path> moreTracks;
        for (int i = 0; i < 135; ++i) {
            moreTracks.push_back(folder / ("batch-" + std::to_string(i) + ".wav"));
            std::ofstream(moreTracks.back()).put('x');
        }
        loader.scan(folder);
        size_t discovered = 0;
        const auto scanDeadline = std::chrono::steady_clock::now() + 3s;
        while (discovered < moreTracks.size() + 2 && std::chrono::steady_clock::now() < scanDeadline) {
            const auto batch = loader.takeScannedPaths(16);
            CHECK(batch.size() <= 16);
            discovered += batch.size();
            if (batch.empty()) std::this_thread::sleep_for(5ms);
        }
        CHECK(discovered == moreTracks.size() + 2);

        const auto playlist = folder / "playlist.txt";
        PlaylistWriter writer;
        writer.save(playlist, {first.wstring()});
        writer.save(playlist, {second.wstring(), first.wstring()});
        writer.finish();
        std::ifstream saved(playlist, std::ios::binary);
        std::string line;
        CHECK(std::getline(saved, line) && line == MetadataParser::wideToUtf8(second.wstring()));
        CHECK(std::getline(saved, line) && line == MetadataParser::wideToUtf8(first.wstring()));
        CHECK(!std::getline(saved, line));
        saved.close();

        // Немедленный finish() после save() не должен терять последнюю запись.
        bool drained = true;
        for (int i = 0; i < 200; ++i) {
            PlaylistWriter immediate;
            immediate.save(playlist, {second.wstring(), first.wstring()});
            immediate.finish();
            std::ifstream quick(playlist, std::ios::binary);
            std::string firstLine;
            if (!std::getline(quick, firstLine) ||
                firstLine != MetadataParser::wideToUtf8(second.wstring())) {
                drained = false;
                break;
            }
        }
        CHECK(drained);
        for (const auto& path : moreTracks) fs::remove(path, cleanup);
        fs::remove(playlist, cleanup);
        fs::remove(first, cleanup);
        fs::remove(second, cleanup);
        fs::remove(ignored, cleanup);
        fs::remove(folder, cleanup);
    }

    {
        // Raw AAC is rejected by the library and Media Foundation decoder; M4A stays supported.
        CHECK(!isSupportedAudioExt(L"track.aac"));
        CHECK(!isSupportedAudioExt(L"track.AAC"));
        CHECK(isSupportedAudioExt(L"track.m4a"));
        CHECK(isSupportedAudioExt(L"track.mp3"));
        CHECK(isSupportedAudioExt(L"track.flac"));
        CHECK(isSupportedAudioExt(L"track.ogg"));
        CHECK(isSupportedAudioExt(L"track.wav"));

        // Normalization cache stamp invalidation and compaction policy.
        Normalization::CacheEntry entry{1024, 42, 1.25f};
        CHECK(Normalization::stampMatches(entry, 1024, 42));
        CHECK(!Normalization::stampMatches(entry, 1025, 42));
        CHECK(!Normalization::stampMatches(entry, 1024, 43));
        CHECK(!Normalization::shouldCompact(20, 10, 5));
        CHECK(Normalization::shouldCompact(100, 20, 32));
        CHECK(!Normalization::shouldCompact(40, 20, 32));

        // Stale analysis cancellation: stop, generation change, task flag, or disabled normalization.
        CHECK(Normalization::analysisCancelled(true, 1, 1, false, true));
        CHECK(Normalization::analysisCancelled(false, 1, 2, false, true));
        CHECK(Normalization::analysisCancelled(false, 1, 1, true, true));
        CHECK(Normalization::analysisCancelled(false, 1, 1, false, false));
        CHECK(!Normalization::analysisCancelled(false, 1, 1, false, true));

        // Side mini-lyrics transition: hysteresis, immediate hide, adaptive fast scroll, reversal.
        const float appearMargin = MiniLyricsTransition::kAppearMarginPx;
        CHECK(!MiniLyricsTransition::spaceEnough(404.0f, 400.0f, appearMargin, false));
        CHECK(MiniLyricsTransition::spaceEnough(408.0f, 400.0f, appearMargin, false));
        CHECK(MiniLyricsTransition::spaceEnough(400.0f, 400.0f, appearMargin, true));
        CHECK(MiniLyricsTransition::hideDuration(0.126f, -1.0f, -100.0f, true) == 0.0f);
        CHECK(MiniLyricsTransition::hideDuration(0.126f, 1.0f, -100.0f, true) == 0.0f);
        const float adaptiveHide = MiniLyricsTransition::hideDuration(0.126f, 20.0f, -500.0f, true);
        CHECK(adaptiveHide > 0.0f && adaptiveHide < 0.126f);
        CHECK(MiniLyricsTransition::hideDuration(0.126f, 20.0f, 0.0f, true) == 0.126f);
        const float firstHideStep = MiniLyricsTransition::advanceVisibility(1.0f, false, 0.016f, 0.126f, 0.126f);
        CHECK(firstHideStep < 1.0f && firstHideStep > 0.0f);
        const float reversed = MiniLyricsTransition::advanceVisibility(firstHideStep, true, 0.008f, 0.126f, 0.126f);
        CHECK(reversed > firstHideStep && reversed < 1.0f);
        CHECK(MiniLyricsTransition::advanceVisibility(1.0f, false, 0.016f, 0.126f, 0.0f) == 0.0f);
        CHECK(MiniLyricsTransition::sideAlpha(0.0f) == 0.0f);
        CHECK(MiniLyricsTransition::sideAlpha(1.0f) == 1.0f);
        CHECK(MiniLyricsTransition::sideAlpha(0.5f) > 0.49f &&
              MiniLyricsTransition::sideAlpha(0.5f) < 0.51f);
    }

    if (g_failures == 0) {
        std::cout << "All core tests passed\n";
    }
    return g_failures == 0 ? 0 : 1;
}
