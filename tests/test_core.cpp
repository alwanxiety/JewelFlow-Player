#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "Animation.hpp"
#include "FramePacing.hpp"
#include "FrameDiagnostics.hpp"
#include "WinterEffects.hpp"
#include "LyricsFetcher.hpp"
#include "CoverFetcher.hpp"
#include "Metadata.hpp"
#include "LibraryLoader.hpp"
#include "MiniLyricsTransition.hpp"
#include "Normalization.hpp"
#include "PlaybackLogic.hpp"
#include "ShelfLogic.hpp"
#include "LyricsMatch.hpp"
#include <map>
#include <set>
#include <algorithm>
#include "StoragePaths.hpp"
#include "StorageMigration.hpp"
#include "LrcUtils.hpp"
#include "TextUtils.hpp"
#include <winsqlite/winsqlite3.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <iostream>
#include <mutex>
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
    // Данные теста размещаем во временном каталоге с уникальным именем,
    // чтобы не пересекаться с другими запусками и не трогать файлы пользователя.
    wchar_t testTempPath[MAX_PATH]{};
    wchar_t testTempRoot[MAX_PATH]{};
    std::wstring testDataDir;
    if (GetTempPathW(MAX_PATH, testTempPath) > 0) {
        std::wstring unique = std::wstring(testTempPath) + L"jf_core_test_" +
            std::to_wstring(GetCurrentProcessId()) + L"_" +
            std::to_wstring(static_cast<long long>(GetTickCount64()));
        testDataDir = unique;
        std::filesystem::create_directories(testDataDir);
        SetEnvironmentVariableW(L"JEWELFLOW_DATA_DIR", testDataDir.c_str());
        SetEnvironmentVariableW(L"JEWELFLOW_ISOLATED", L"1");
        SetEnvironmentVariableW(L"JEWELFLOW_LYRICS_OFFLINE", L"1");
    }
    struct TestDataCleanup {
        std::wstring dir;
        ~TestDataCleanup() {
            if (!dir.empty()) {
                std::error_code ec;
                std::filesystem::remove_all(dir, ec);
            }
        }
    } testDataCleanup{testDataDir};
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

    // Refresh outcome classification preserves existing quality and detects real improvements.
    {
        using Outcome = LyricsRefreshOutcome;
        auto result = [](LyricsStatus status, std::string text, int annotationCount = 0) {
            LyricsResult r;
            r.status = status;
            r.plainText = std::move(text);
            for (int i = 0; i < annotationCount; ++i) {
                LyricAnnotation a;
                a.text = "note";
                r.annotations.push_back(std::move(a));
            }
            return r;
        };

        CHECK(LyricsFetcher::classifyRefreshResult(result(LyricsStatus::NotFound, ""),
                                                    result(LyricsStatus::FoundPlain, "one\ntwo\n"), false) == Outcome::Updated);
        CHECK(LyricsFetcher::classifyRefreshResult(result(LyricsStatus::NotFound, ""),
                                                    result(LyricsStatus::NotFound, ""), true) == Outcome::Error);
        CHECK(LyricsFetcher::classifyRefreshResult(result(LyricsStatus::NotFound, ""),
                                                    result(LyricsStatus::NotFound, ""), false) == Outcome::NoChange);

        const auto oldPlain = result(LyricsStatus::FoundPlain, "line one\r\nline two\r\n");
        CHECK(LyricsFetcher::classifyRefreshResult(oldPlain,
              result(LyricsStatus::FoundPlain, "  line one  \nline two\n"), false) == Outcome::NoChange);
        CHECK(LyricsFetcher::classifyRefreshResult(oldPlain,
              result(LyricsStatus::FoundSynced, "line one\nline two\n"), false) == Outcome::Updated);
        CHECK(LyricsFetcher::classifyRefreshResult(oldPlain,
              result(LyricsStatus::FoundPlain, "line one\nline two\nline three\n"), false) == Outcome::Updated);
        CHECK(LyricsFetcher::classifyRefreshResult(oldPlain,
              result(LyricsStatus::FoundPlain, "line one\n"), false) == Outcome::NoChange);
        CHECK(LyricsFetcher::classifyRefreshResult(oldPlain,
              result(LyricsStatus::NotFound, ""), true) == Outcome::Error);

        const auto oldSynced = result(LyricsStatus::FoundSynced, "line one\nline two\n", 1);
        CHECK(LyricsFetcher::classifyRefreshResult(oldSynced,
              result(LyricsStatus::FoundPlain, "line one\nline two\nline three\n"), false) == Outcome::NoChange);
        CHECK(LyricsFetcher::classifyRefreshResult(oldSynced,
              result(LyricsStatus::FoundSynced, "line one\nline two\n", 1), false) == Outcome::NoChange);
        CHECK(LyricsFetcher::classifyRefreshResult(oldSynced,
              result(LyricsStatus::FoundSynced, "line one\nline two\n", 2), false) == Outcome::Updated);
        CHECK(LyricsFetcher::classifyRefreshResult(oldSynced,
              result(LyricsStatus::FoundSynced, "line one\nline two\nline three\n"), false) == Outcome::Updated);
        CHECK(LyricsFetcher::classifyRefreshResult(oldSynced,
              result(LyricsStatus::FoundSynced, "line one\n"), false) == Outcome::NoChange);

        auto manual = oldPlain;
        manual.manual = true;
        CHECK(LyricsFetcher::classifyRefreshResult(manual,
              result(LyricsStatus::FoundSynced, "line one\nline two\nline three\n"), false) == Outcome::NoChange);
        CHECK(LyricsFetcher::classifyRefreshResult(oldSynced,
              result(LyricsStatus::FoundSynced, "line one\nline two\nline three\n"), true) == Outcome::Updated);
    }

    // Audit 3: расширенная матрица выбора и классификации кандидатов текста.
    {
        using Outcome = LyricsRefreshOutcome;
        const std::string fullText =
            "first line here\nsecond line here\nthird line here\nfourth line here\n";
        const std::string fullLrc =
            "[00:01.00]first line here\n"
            "[00:05.00]second line here\n"
            "[00:09.00]third line here\n"
            "[00:13.00]fourth line here\n";

        const auto plain = [](const std::string& text, int annotations = 0) {
            LyricsResult r = LyricsFetcher::parseRawLyrics(text, "PLAIN");
            for (int i = 0; i < annotations; ++i) {
                r.annotations.push_back({"fragment", "note", false, -1, -1});
            }
            return r;
        };
        const auto synced = [](const std::string& lrc, int annotations = 0) {
            LyricsResult r = LyricsFetcher::parseRawLyrics(lrc, "SYNC");
            for (int i = 0; i < annotations; ++i) {
                r.annotations.push_back({"fragment", "note", false, -1, -1});
            }
            return r;
        };
        const auto candidateOf = [](LyricsResult r, std::string title = {},
                                    std::string artist = {}, std::string album = {},
                                    float durationSec = 0.0f, bool trusted = false) {
            LyricsFetchCandidate c;
            c.result = std::move(r);
            c.title = std::move(title);
            c.artist = std::move(artist);
            c.album = std::move(album);
            c.durationSec = durationSec;
            c.metadataTrusted = trusted;
            return c;
        };

        const auto fullPlain = plain(fullText);
        const auto fullSynced = synced(fullLrc);

        // Полный валидный синхронизированный текст предпочтительнее полного обычного.
        CHECK(LyricsFetcher::classifyRefreshResult(fullPlain, fullSynced, false) == Outcome::Updated);
        CHECK(LyricsFetcher::classifyRefreshResult(fullSynced, fullPlain, false) == Outcome::NoChange);

        // Неполный синхронизированный текст не вытесняет полный обычный.
        const auto partialSynced = synced(
            "[00:01.00]first line here\n[00:05.00]second line here\n");
        CHECK(LyricsFetcher::classifyRefreshResult(fullPlain, partialSynced, false) == Outcome::NoChange);

        // Битый синхронизированный текст (невалидные/несортированные таймкоды) отклоняется.
        LyricsResult brokenSynced = fullSynced;
        brokenSynced.lines[2].timeSec = -5.0f;
        CHECK(LyricsFetcher::classifyRefreshResult(fullPlain, brokenSynced, false) == Outcome::NoChange);

        // Тот же текст с другими корректными таймкодами — не улучшение, текущий сохраняется.
        const auto shiftedSynced = synced(
            "[00:02.00]first line here\n"
            "[00:06.00]second line here\n"
            "[00:10.00]third line here\n"
            "[00:14.00]fourth line here\n");
        CHECK(LyricsFetcher::classifyRefreshResult(fullSynced, shiftedSynced, false) == Outcome::NoChange);

        // Паддинг пустыми строками/пробелами/повторами не считается полнотой.
        const auto padded = plain(
            "first line here\nsecond line here\nfirst line here\nsecond line here\n"
            "   \n\nxxxxxxxxxxxx\nfirst line here\n");
        const auto shortPlain = plain("first line here\nsecond line here\n");
        CHECK(LyricsFetcher::classifyRefreshResult(shortPlain, padded, false) == Outcome::NoChange);

        // Секции и пояснения Genius учитываются как улучшение при том же тексте.
        const auto plainWithSections = plain(
            "[Verse 1]\nfirst line here\nsecond line here\n[Chorus]\nthird line here\nfourth line here\n");
        const auto plainNoSections = plain(fullText);
        CHECK(LyricsFetcher::classifyRefreshResult(plainNoSections, plainWithSections, false) == Outcome::Updated);
        CHECK(LyricsFetcher::classifyRefreshResult(plainWithSections, plainNoSections, false) == Outcome::NoChange);
        CHECK(LyricsFetcher::classifyRefreshResult(fullPlain, plain(fullText, 1), false) == Outcome::Updated);
        CHECK(LyricsFetcher::classifyRefreshResult(fullSynced, synced(fullLrc, 2), false) == Outcome::Updated);

        // Мусор/обрезка отклоняются; ошибка сети важна только при отсутствии валидного результата.
        const auto junk = plain("Lyrics not available");
        const auto truncated = plain("first line here\nsecond line here\n...\n");
        CHECK(LyricsFetcher::classifyRefreshResult(fullPlain, junk, false) == Outcome::NoChange);
        CHECK(LyricsFetcher::classifyRefreshResult(fullPlain, truncated, false) == Outcome::NoChange);
        const auto notFound = LyricsResult{};
        CHECK(LyricsFetcher::classifyRefreshResult(notFound, junk, false) == Outcome::NoChange);
        CHECK(LyricsFetcher::classifyRefreshResult(notFound, junk, true) == Outcome::Error);
        CHECK(LyricsFetcher::classifyRefreshResult(notFound, fullPlain, true) == Outcome::Updated);
        CHECK(LyricsFetcher::classifyRefreshResult(fullPlain, fullPlain, true) == Outcome::NoChange);
        CHECK(LyricsFetcher::classifyRefreshResult(fullPlain, notFound, true) == Outcome::Error);

        // Ручной текст никогда не перезаписывается классификацией.
        auto manualPlain = fullPlain;
        manualPlain.manual = true;
        CHECK(LyricsFetcher::classifyRefreshResult(manualPlain, fullSynced, false) == Outcome::NoChange);

        // Выбор лучшего кандидата: полный synced > полный plain, неполный synced < полный plain.
        LyricsResult chosen;
        {
            std::vector<LyricsFetchCandidate> list = {
                candidateOf(fullPlain, "My Song", "Artist", "Album", 180.0f),
                candidateOf(fullSynced, "My Song", "Artist", "Album", 180.0f)
            };
            CHECK(LyricsFetcher::selectBestLyricsCandidate(list, "My Song", "Artist", 180, chosen));
            CHECK(chosen.status == LyricsStatus::FoundSynced);
        }
        {
            std::vector<LyricsFetchCandidate> list = {
                candidateOf(partialSynced, "My Song", "Artist", "Album", 180.0f),
                candidateOf(fullPlain, "My Song", "Artist", "Album", 180.0f)
            };
            CHECK(LyricsFetcher::selectBestLyricsCandidate(list, "My Song", "Artist", 180, chosen));
            CHECK(chosen.status == LyricsStatus::FoundPlain);
        }
        {
            // Паддинг строками/повторами не должен побеждать реально более полный текст.
            const auto paddedFull = plain(
                "first line here\nsecond line here\n"
                "first line here\nsecond line here\nfirst line here\nxxxxxxxxxxxx\n");
            const auto realFull = plain(fullText);
            std::vector<LyricsFetchCandidate> list = {
                candidateOf(paddedFull, "My Song", "Artist", "Album", 180.0f),
                candidateOf(realFull, "My Song", "Artist", "Album", 180.0f)
            };
            CHECK(LyricsFetcher::selectBestLyricsCandidate(list, "My Song", "Artist", 180, chosen));
            CHECK(chosen.plainText.find("fourth line here") != std::string::npos);
        }
        {
            // Секции и пояснения повышают качество одинакового текста.
            std::vector<LyricsFetchCandidate> list = {
                candidateOf(plainNoSections, "My Song", "Artist", "Album", 180.0f),
                candidateOf(plainWithSections, "My Song", "Artist", "Album", 180.0f)
            };
            CHECK(LyricsFetcher::selectBestLyricsCandidate(list, "My Song", "Artist", 180, chosen));
            CHECK(chosen.plainText.find("[Verse 1]") != std::string::npos);
            std::vector<LyricsFetchCandidate> annList = {
                candidateOf(fullPlain, "My Song", "Artist", "Album", 180.0f),
                candidateOf(plain(fullText, 2), "My Song", "Artist", "Album", 180.0f)
            };
            CHECK(LyricsFetcher::selectBestLyricsCandidate(annList, "My Song", "Artist", 180, chosen));
            CHECK(chosen.annotations.size() == 2);
        }
        {
            // Неверный исполнитель/название/длительность отклоняются.
            std::vector<LyricsFetchCandidate> wrongArtist = {
                candidateOf(fullPlain, "My Song", "Other Artist", "Album", 180.0f)
            };
            CHECK(!LyricsFetcher::selectBestLyricsCandidate(wrongArtist, "My Song", "Artist", 180, chosen));
            std::vector<LyricsFetchCandidate> wrongTitle = {
                candidateOf(fullPlain, "Different Song", "Artist", "Album", 180.0f)
            };
            CHECK(!LyricsFetcher::selectBestLyricsCandidate(wrongTitle, "My Song", "Artist", 180, chosen));
            std::vector<LyricsFetchCandidate> wrongDuration = {
                candidateOf(fullPlain, "My Song", "Artist", "Album", 60.0f)
            };
            CHECK(!LyricsFetcher::selectBestLyricsCandidate(wrongDuration, "My Song", "Artist", 180, chosen));

            // Неверная версия (remix вместо обычной) штрафуется даже при наличии synced.
            std::vector<LyricsFetchCandidate> wrongVersion = {
                candidateOf(fullPlain, "My Song", "Artist", "Album", 180.0f),
                candidateOf(fullSynced, "My Song (Remix)", "Artist", "Album", 180.0f)
            };
            CHECK(LyricsFetcher::selectBestLyricsCandidate(wrongVersion, "My Song", "Artist", 180, chosen));
            CHECK(chosen.sourceBadge == "PLAIN");
            LyricsResult slowedCorrect = plain(fullText);
            slowedCorrect.sourceBadge = "SLOWED";
            LyricsResult slowedWrong = plain(fullText);
            slowedWrong.sourceBadge = "BASE";
            std::vector<LyricsFetchCandidate> slowedTrack = {
                candidateOf(slowedCorrect, "My Song (Slowed)", "Artist", "Album", 180.0f),
                candidateOf(slowedWrong, "My Song", "Artist", "Album", 180.0f)
            };
            CHECK(LyricsFetcher::selectBestLyricsCandidate(slowedTrack, "My Song (Slowed)", "Artist", 180, chosen));
            CHECK(chosen.sourceBadge == "SLOWED");

            // Битый synced с таймкодом за пределами длительности отклоняется.
            LyricsResult outOfRange = fullSynced;
            outOfRange.lines.back().timeSec = 900.0f;
            std::vector<LyricsFetchCandidate> badSynced = {
                candidateOf(outOfRange, "My Song", "Artist", "Album", 180.0f)
            };
            CHECK(!LyricsFetcher::selectBestLyricsCandidate(badSynced, "My Song", "Artist", 180, chosen));
            std::vector<LyricsFetchCandidate> mixed = {
                candidateOf(outOfRange, "My Song", "Artist", "Album", 180.0f),
                candidateOf(fullPlain, "My Song", "Artist", "Album", 180.0f)
            };
            CHECK(LyricsFetcher::selectBestLyricsCandidate(mixed, "My Song", "Artist", 180, chosen));
            CHECK(chosen.status == LyricsStatus::FoundPlain);
        }
        {
            // Мусор и обрезка не выбираются; доверенный локальный/теговый кандидат не требует метаданных.
            std::vector<LyricsFetchCandidate> junkList = {candidateOf(junk, "My Song", "Artist", "", 180.0f)};
            CHECK(!LyricsFetcher::selectBestLyricsCandidate(junkList, "My Song", "Artist", 180, chosen));
            std::vector<LyricsFetchCandidate> truncList = {
                candidateOf(truncated, "My Song", "Artist", "", 180.0f)
            };
            CHECK(!LyricsFetcher::selectBestLyricsCandidate(truncList, "My Song", "Artist", 180, chosen));
            std::vector<LyricsFetchCandidate> trusted = {
                candidateOf(fullSynced, "", "", "", 0.0f, true)
            };
            CHECK(LyricsFetcher::selectBestLyricsCandidate(trusted, "Any", "Any", 120, chosen));
            CHECK(chosen.status == LyricsStatus::FoundSynced);
        }
    }

    // Refresh requests reject duplicates, preserve old text on no-change, and report real improvements.
    {
        using namespace std::chrono_literals;
        const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::wstring path = L"C:\\__jewelflow_refresh_test__\\track_" + std::to_wstring(id) + L".mp3";

        LyricsFetcher fetcher;
        std::string nextText = "line one\nline two\n";
        fetcher.setDownloadedLyricsProvider([&](const std::wstring&) { return nextText; });
        fetcher.requestLyrics(path, "Refresh Test", "Mock Artist", 120, false, false);

        const auto waitFor = [](const std::function<bool()>& pred, int timeoutMs = 3000) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
            while (std::chrono::steady_clock::now() < deadline) {
                if (pred()) return true;
                std::this_thread::sleep_for(5ms);
            }
            return pred();
        };

        CHECK(waitFor([&] { return fetcher.getLyrics(path)->status == LyricsStatus::FoundPlain; }));
        const auto baseline = fetcher.getLyrics(path);

        // Identical plain text leaves both the cached result and the visible text untouched.
        nextText = "line one\nline two\n";
        const uint64_t sameToken = fetcher.forceRefresh(path, "Refresh Test", "Mock Artist", 120, false);
        CHECK(sameToken != 0);
        CHECK(waitFor([&] {
            const auto status = fetcher.getRefreshStatus(path);
            return status.requestId == sameToken && status.outcome == LyricsRefreshOutcome::NoChange;
        }));
        CHECK(fetcher.getLyrics(path).get() == baseline.get());
        CHECK(fetcher.getLyrics(path)->status == LyricsStatus::FoundPlain);
        CHECK(fetcher.getLyrics(path)->plainText == baseline->plainText);

        // Synced karaoke replacing plain text counts as an improvement, even with identical lyrics.
        nextText = "[00:01.00]line one\n[00:02.00]line two\n";
        const uint64_t betterToken = fetcher.forceRefresh(path, "Refresh Test", "Mock Artist", 120, false);
        CHECK(betterToken != 0);
        CHECK(waitFor([&] {
            const auto status = fetcher.getRefreshStatus(path);
            return status.requestId == betterToken && status.outcome == LyricsRefreshOutcome::Updated;
        }));
        CHECK(fetcher.getLyrics(path)->status == LyricsStatus::FoundSynced);
        CHECK(!fetcher.getLyrics(path)->lines.empty());

        // Duplicate requests are rejected while a refresh is pending, and clearing hides the stale result.
        std::mutex gateMutex;
        std::condition_variable gateCv;
        bool gateOpen = false;
        std::atomic<bool> entered{false};
        fetcher.setDownloadedLyricsProvider([&](const std::wstring&) {
            entered.store(true);
            std::unique_lock<std::mutex> lock(gateMutex);
            gateCv.wait(lock, [&] { return gateOpen; });
            return std::string("line one\nline two\nline three\n");
        });
        const uint64_t pendingToken = fetcher.forceRefresh(path, "Refresh Test", "Mock Artist", 120, false);
        CHECK(pendingToken != 0);
        CHECK(fetcher.forceRefresh(path, "Refresh Test", "Mock Artist", 120, false) == 0);
        CHECK(fetcher.getRefreshStatus(path).outcome == LyricsRefreshOutcome::Pending);
        CHECK(waitFor([&] { return entered.load(); }));
        fetcher.clearRefreshState(path);
        {
            const auto cleared = fetcher.getRefreshStatus(path);
            CHECK(cleared.requestId == 0 && cleared.outcome == LyricsRefreshOutcome::None);
        }
        {
            std::lock_guard<std::mutex> lock(gateMutex);
            gateOpen = true;
        }
        gateCv.notify_all();
        CHECK(waitFor([&] { return fetcher.getLyrics(path)->status == LyricsStatus::FoundSynced; }));
        const auto afterClear = fetcher.getRefreshStatus(path);
        CHECK(afterClear.requestId == 0 && afterClear.outcome == LyricsRefreshOutcome::None);
    }

    // Audit 3: ручное обновление собирает все источники и выбирает лучший кандидат без сети.
    {
        namespace fs = std::filesystem;
        using namespace std::chrono_literals;
        const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
        const fs::path folder = fs::temp_directory_path() /
            (L"jf_lyrics_refresh_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(id));
        fs::create_directories(folder);
        const auto readFile = [](const fs::path& p) {
            std::ifstream in(p, std::ios::binary);
            std::ostringstream ss;
            ss << in.rdbuf();
            return ss.str();
        };
        const auto waitFor = [](const std::function<bool()>& pred, int timeoutMs = 4000) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
            while (std::chrono::steady_clock::now() < deadline) {
                if (pred()) return true;
                std::this_thread::sleep_for(5ms);
            }
            return pred();
        };

        LyricsFetcher fetcher;
        std::string providerText;

        // Local full synced + provider full plain -> local synced wins, files untouched.
        {
            const fs::path audio = folder / "local_synced.mp3";
            const fs::path lrc = folder / "local_synced.lrc";
            const std::string audioBytes = "fake-audio-bytes-1";
            const std::string lrcText =
                "[00:01.00]line one here\n[00:04.00]line two here\n[00:08.00]line three here\n";
            { std::ofstream(audio, std::ios::binary) << audioBytes; }
            { std::ofstream(lrc, std::ios::binary) << lrcText; }
            providerText = "line one here\nline two here\nline three here\n";
            fetcher.setDownloadedLyricsProvider([&](const std::wstring&) { return providerText; });
            const uint64_t token = fetcher.forceRefresh(audio.wstring(), "Local Test", "Mock Artist", 120, false);
            CHECK(token != 0);
            CHECK(waitFor([&] {
                const auto st = fetcher.getRefreshStatus(audio.wstring());
                return st.requestId == token && st.outcome == LyricsRefreshOutcome::Updated;
            }));
            const auto result = fetcher.getLyrics(audio.wstring());
            CHECK(result->status == LyricsStatus::FoundSynced);
            CHECK(result->sourceBadge == "LOCAL LRC");
            CHECK(readFile(audio) == audioBytes);
            CHECK(readFile(lrc) == lrcText);
            LyricsResult disk;
            CHECK(LyricsFetcher::loadFromDiskCache(audio.wstring(), disk));
            CHECK(disk.status == LyricsStatus::FoundSynced && disk.sourceBadge == "LOCAL LRC");
        }

        // Local incomplete synced + provider complete plain -> complete plain wins.
        {
            const fs::path audio = folder / "local_partial.mp3";
            const fs::path lrc = folder / "local_partial.lrc";
            const std::string audioBytes = "fake-audio-bytes-2";
            const std::string lrcText = "[00:01.00]line one here\n";
            { std::ofstream(audio, std::ios::binary) << audioBytes; }
            { std::ofstream(lrc, std::ios::binary) << lrcText; }
            providerText = "line one here\nline two here\nline three here\nline four here\n";
            fetcher.setDownloadedLyricsProvider([&](const std::wstring&) { return providerText; });
            const uint64_t token = fetcher.forceRefresh(audio.wstring(), "Partial Test", "Mock Artist", 120, false);
            CHECK(token != 0);
            CHECK(waitFor([&] {
                const auto st = fetcher.getRefreshStatus(audio.wstring());
                return st.requestId == token && st.outcome == LyricsRefreshOutcome::Updated;
            }));
            const auto result = fetcher.getLyrics(audio.wstring());
            CHECK(result->status == LyricsStatus::FoundPlain);
            CHECK(result->sourceBadge == "YANDEX MUSIC");
            CHECK(result->plainText.find("line four here") != std::string::npos);
            CHECK(readFile(audio) == audioBytes);
            CHECK(readFile(lrc) == lrcText);
        }

        // Embedded plain Audio Tag vs truncated provider -> embedded full text wins.
        {
            const fs::path audio = folder / "embedded_plain.m4a";
            const std::string embeddedBytes = taggedMp4("x", "Album",
                "embedded line one\nembedded line two\nembedded line three\n");
            { std::ofstream(audio, std::ios::binary) << embeddedBytes; }
            providerText = "different line one\ndifferent line two\n...\n";
            fetcher.setDownloadedLyricsProvider([&](const std::wstring&) { return providerText; });
            const uint64_t token = fetcher.forceRefresh(audio.wstring(), "Embedded Test", "Mock Artist", 120, true);
            CHECK(token != 0);
            CHECK(waitFor([&] {
                const auto st = fetcher.getRefreshStatus(audio.wstring());
                return st.requestId == token && st.outcome == LyricsRefreshOutcome::Updated;
            }));
            const auto result = fetcher.getLyrics(audio.wstring());
            CHECK(result->status == LyricsStatus::FoundPlain);
            CHECK(result->sourceBadge == "AUDIO TAG");
            CHECK(result->plainText.find("embedded line three") != std::string::npos);
            CHECK(readFile(audio) == embeddedBytes);
        }

        // Embedded synced Audio Tag vs provider plain -> synced embedded wins.
        {
            const fs::path audio = folder / "embedded_synced.m4a";
            const std::string embeddedBytes = taggedMp4("x", "Album",
                "[00:01.00]same line one\n[00:04.00]same line two\n");
            { std::ofstream(audio, std::ios::binary) << embeddedBytes; }
            providerText = "same line one\nsame line two\n";
            fetcher.setDownloadedLyricsProvider([&](const std::wstring&) { return providerText; });
            const uint64_t token = fetcher.forceRefresh(audio.wstring(), "Embedded Synced", "Mock Artist", 120, true);
            CHECK(token != 0);
            CHECK(waitFor([&] {
                const auto st = fetcher.getRefreshStatus(audio.wstring());
                return st.requestId == token && st.outcome == LyricsRefreshOutcome::Updated;
            }));
            const auto result = fetcher.getLyrics(audio.wstring());
            CHECK(result->status == LyricsStatus::FoundSynced);
            CHECK(result->sourceBadge == "AUDIO TAG");
            CHECK(readFile(audio) == embeddedBytes);
        }

        // Manual baseline is never overwritten and stays NoChange.
        {
            const fs::path audio = folder / "manual.mp3";
            const std::string audioBytes = "fake-audio-bytes-3";
            { std::ofstream(audio, std::ios::binary) << audioBytes; }
            LyricsResult manual = LyricsFetcher::parseRawLyrics("my manual line one\nmy manual line two\n", "MANUAL");
            fetcher.setManualLyrics(audio.wstring(), manual);
            const auto baseline = fetcher.getLyrics(audio.wstring());
            providerText = "[00:01.00]better synced line one\n[00:04.00]better synced line two\n";
            fetcher.setDownloadedLyricsProvider([&](const std::wstring&) { return providerText; });
            const uint64_t token = fetcher.forceRefresh(audio.wstring(), "Manual Test", "Mock Artist", 120, false);
            CHECK(token != 0);
            CHECK(waitFor([&] {
                const auto st = fetcher.getRefreshStatus(audio.wstring());
                return st.requestId == token && st.outcome != LyricsRefreshOutcome::Pending;
            }));
            const auto st = fetcher.getRefreshStatus(audio.wstring());
            CHECK(st.requestId == token && st.outcome == LyricsRefreshOutcome::NoChange);
            CHECK(fetcher.getLyrics(audio.wstring()).get() == baseline.get());
            CHECK(fetcher.getLyrics(audio.wstring())->manual);
            CHECK(fetcher.getLyrics(audio.wstring())->plainText == baseline->plainText);
            CHECK(readFile(audio) == audioBytes);
        }

        // Offline/no-result error distinction: no candidate + network failure -> Error.
        {
            const fs::path audio = folder / "offline_error.mp3";
            fetcher.setDownloadedLyricsProvider(nullptr);
            const uint64_t token = fetcher.forceRefresh(audio.wstring(), "Offline Test", "Mock Artist", 120, false);
            CHECK(token != 0);
            CHECK(waitFor([&] {
                const auto st = fetcher.getRefreshStatus(audio.wstring());
                return st.requestId == token && st.outcome != LyricsRefreshOutcome::Pending;
            }));
            const auto st = fetcher.getRefreshStatus(audio.wstring());
            CHECK(st.requestId == token && st.outcome == LyricsRefreshOutcome::Error);
        }

        // Stale request cancellation: old track result cannot apply after switching to another track.
        {
            const fs::path audioA = folder / "stale_a.mp3";
            const fs::path audioB = folder / "stale_b.mp3";
            std::mutex gateMutex;
            std::condition_variable gateCv;
            bool gateOpen = false;
            std::atomic<bool> entered{false};
            fetcher.setDownloadedLyricsProvider([&](const std::wstring& p) {
                if (p == audioA.wstring()) {
                    entered.store(true);
                    std::unique_lock<std::mutex> lock(gateMutex);
                    gateCv.wait(lock, [&] { return gateOpen; });
                    return std::string("stale track a lyrics\n");
                }
                if (p == audioB.wstring()) return std::string("fresh track b lyrics\n");
                return std::string{};
            });
            const uint64_t tokenA = fetcher.forceRefresh(audioA.wstring(), "Track A", "Mock Artist", 120, false);
            CHECK(tokenA != 0);
            CHECK(waitFor([&] { return entered.load(); }));
            const uint64_t tokenB = fetcher.forceRefresh(audioB.wstring(), "Track B", "Mock Artist", 120, false);
            CHECK(tokenB != 0 && tokenB != tokenA);
            {
                std::lock_guard<std::mutex> lock(gateMutex);
                gateOpen = true;
            }
            gateCv.notify_all();
            CHECK(waitFor([&] {
                const auto st = fetcher.getRefreshStatus(audioB.wstring());
                return st.requestId == tokenB && st.outcome == LyricsRefreshOutcome::Updated;
            }));
            CHECK(fetcher.getLyrics(audioB.wstring())->plainText == "fresh track b lyrics");
            CHECK(fetcher.getLyrics(audioA.wstring())->status == LyricsStatus::None);
            const auto stA = fetcher.getRefreshStatus(audioA.wstring());
            CHECK(stA.requestId == 0 && stA.outcome == LyricsRefreshOutcome::None);
        }

        // Ошибка записи обновлённого текста не должна показывать успех и терять прежний текст.
        {
            const fs::path audio = folder / "save_fail.mp3";
            const fs::path lrc = folder / "save_fail.lrc";
            { std::ofstream(audio, std::ios::binary) << "fake-audio-save-fail"; }
            { std::ofstream(lrc, std::ios::binary) << "[00:01.00]line one here\n"; }
            providerText = "line one here\nline two here\nline three here\nline four here\n";
            fetcher.setDownloadedLyricsProvider([&](const std::wstring&) { return providerText; });
            const uint64_t token1 = fetcher.forceRefresh(audio.wstring(), "Save Fail", "Mock Artist", 120, false);
            CHECK(token1 != 0);
            CHECK(waitFor([&] {
                const auto st = fetcher.getRefreshStatus(audio.wstring());
                return st.requestId == token1 && st.outcome == LyricsRefreshOutcome::Updated;
            }));
            const auto baseline = fetcher.getLyrics(audio.wstring());
            CHECK(baseline && baseline->status == LyricsStatus::FoundPlain);
            const std::string baselineText = baseline ? baseline->plainText : std::string();

            const std::string hash = StoragePaths::pathCacheHash(audio.wstring());
            const std::wstring wideHash(hash.begin(), hash.end());
            const fs::path cacheFile = fs::path(StoragePaths::layout().cacheLyrics) / (wideHash + L".lrc");
            const HANDLE cacheLock = CreateFileW(cacheFile.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            CHECK(cacheLock != INVALID_HANDLE_VALUE);

            { std::ofstream(lrc, std::ios::binary)
                << "[00:01.00]line one here\n[00:04.00]line two here\n"
                   "[00:08.00]line three here\n[00:12.00]line four here\n"; }
            const uint64_t token2 = fetcher.forceRefresh(audio.wstring(), "Save Fail", "Mock Artist", 120, false);
            CHECK(token2 != 0 && token2 != token1);
            bool sawUpdated = false;
            CHECK(waitFor([&] {
                const auto st = fetcher.getRefreshStatus(audio.wstring());
                if (st.requestId == token2 && st.outcome == LyricsRefreshOutcome::Updated) sawUpdated = true;
                return st.requestId == token2 && st.outcome != LyricsRefreshOutcome::Pending;
            }));
            CHECK(!sawUpdated);
            CHECK(fetcher.getRefreshStatus(audio.wstring()).outcome == LyricsRefreshOutcome::Error);
            const auto afterFailure = fetcher.getLyrics(audio.wstring());
            CHECK(afterFailure == baseline);
            CHECK(afterFailure && afterFailure->plainText == baselineText);
            LyricsResult disk;
            CHECK(LyricsFetcher::loadFromDiskCache(audio.wstring(), disk));
            CHECK(disk.status == LyricsStatus::FoundPlain && disk.plainText == baselineText);
            if (cacheLock != INVALID_HANDLE_VALUE) CloseHandle(cacheLock);

            const uint64_t token3 = fetcher.forceRefresh(audio.wstring(), "Save Fail", "Mock Artist", 120, false);
            CHECK(token3 != 0 && token3 != token2);
            CHECK(waitFor([&] {
                const auto st = fetcher.getRefreshStatus(audio.wstring());
                return st.requestId == token3 && st.outcome == LyricsRefreshOutcome::Updated;
            }));
            const auto recovered = fetcher.getLyrics(audio.wstring());
            CHECK(recovered && recovered != baseline && recovered->status == LyricsStatus::FoundSynced);
            CHECK(recovered && recovered->lines.size() == 4);
            LyricsResult recoveredDisk;
            CHECK(LyricsFetcher::loadFromDiskCache(audio.wstring(), recoveredDisk));
            CHECK(recoveredDisk.status == LyricsStatus::FoundSynced);
            CHECK(recovered && recoveredDisk.plainText == recovered->plainText);
        }

        std::error_code cleanup;
        fs::remove_all(folder, cleanup);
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

    {
        // Roulette: uniform selection among all candidates except the current track.
        std::mt19937 rng(12345);
        CHECK(PlaybackLogic::selectRouletteTargetSlot(0, 0, rng) == -1);
        CHECK(PlaybackLogic::selectRouletteTargetSlot(1, 0, rng) == 0);
        CHECK(PlaybackLogic::selectRouletteTargetSlot(1, -1, rng) == 0);
        for (int i = 0; i < 50; ++i) {
            CHECK(PlaybackLogic::selectRouletteTargetSlot(2, 0, rng) == 1);
            CHECK(PlaybackLogic::selectRouletteTargetSlot(2, 1, rng) == 0);
        }
        std::map<int, int> counts;
        std::mt19937 distRng(777);
        constexpr int kSamples = 20000;
        for (int i = 0; i < kSamples; ++i) {
            const int slot = PlaybackLogic::selectRouletteTargetSlot(5, 2, distRng);
            CHECK(slot >= 0 && slot < 5 && slot != 2);
            ++counts[slot];
        }
        CHECK(counts[2] == 0);
        for (int slot = 0; slot < 5; ++slot) {
            if (slot == 2) continue;
            CHECK(counts[slot] > 4300 && counts[slot] < 5700);
        }
        std::mt19937 sameA(42), sameB(42);
        for (int i = 0; i < 20; ++i) {
            CHECK(PlaybackLogic::selectRouletteTargetSlot(6, 1, sameA) ==
                  PlaybackLogic::selectRouletteTargetSlot(6, 1, sameB));
        }

        // Visible shelf slot lookup must use slot position, not library index.
        const std::vector<int> visible{5, 2, 9};
        CHECK(PlaybackLogic::findVisibleSlot(visible, 5) == 0);
        CHECK(PlaybackLogic::findVisibleSlot(visible, 2) == 1);
        CHECK(PlaybackLogic::findVisibleSlot(visible, 9) == 2);
        CHECK(PlaybackLogic::findVisibleSlot(visible, 7) == -1);
        CHECK(PlaybackLogic::findVisibleSlot({}, 0) == -1);

        // Crossfade timing: 700 ms overlap, preload lead, safe fallbacks.
        CHECK(PlaybackLogic::CrossfadeTiming::kFadeMs == 700.0f);
        CHECK(PlaybackLogic::CrossfadeTiming::fadeSeconds() == 0.7f);
        CHECK(PlaybackLogic::CrossfadeTiming::shouldStartPreload(10.0f));
        CHECK(!PlaybackLogic::CrossfadeTiming::shouldStartPreload(10.01f));
        CHECK(!PlaybackLogic::CrossfadeTiming::shouldStartPreload(0.05f));
        CHECK(PlaybackLogic::CrossfadeTiming::shouldStartPreload(0.06f));
        CHECK(PlaybackLogic::CrossfadeTiming::shouldStartCrossfade(0.7f, true, true, true, true, false));
        CHECK(!PlaybackLogic::CrossfadeTiming::shouldStartCrossfade(0.71f, true, true, true, true, false));
        CHECK(!PlaybackLogic::CrossfadeTiming::shouldStartCrossfade(0.05f, true, true, true, true, false));
        CHECK(!PlaybackLogic::CrossfadeTiming::shouldStartCrossfade(0.7f, false, true, true, true, false));
        CHECK(!PlaybackLogic::CrossfadeTiming::shouldStartCrossfade(0.7f, true, false, true, true, false));
        CHECK(!PlaybackLogic::CrossfadeTiming::shouldStartCrossfade(0.7f, true, true, true, true, true));
        CHECK(PlaybackLogic::CrossfadeTiming::reachedEnd(0.04f, false, 10.0f));
        CHECK(!PlaybackLogic::CrossfadeTiming::reachedEnd(0.04f, false, 0.5f));
        CHECK(PlaybackLogic::CrossfadeTiming::reachedEnd(0.04f, true, 0.5f));

        // Preload invalidation/cancellation conditions and safe commit gates.
        using PlaybackLogic::PreloadRules;
        CHECK(!PreloadRules::shouldCancel(true, false, true, true));
        CHECK(PreloadRules::shouldCancel(false, false, true, true));
        CHECK(PreloadRules::shouldCancel(true, true, true, true));
        CHECK(PreloadRules::shouldCancel(true, false, false, true));
        CHECK(PreloadRules::shouldCancel(true, false, true, false));
        CHECK(PreloadRules::canStart(true, true, true, false, false, 5.0f));
        CHECK(!PreloadRules::canStart(false, true, true, false, false, 5.0f));
        CHECK(!PreloadRules::canStart(true, false, true, false, false, 5.0f));
        CHECK(!PreloadRules::canStart(true, true, false, false, false, 5.0f));
        CHECK(!PreloadRules::canStart(true, true, true, true, false, 5.0f));
        CHECK(!PreloadRules::canStart(true, true, true, false, true, 5.0f));
        CHECK(!PreloadRules::canStart(true, true, true, false, false, 20.0f));
        CHECK(PreloadRules::canCommit(true, true, true, false, true, 0.5f));
        CHECK(!PreloadRules::canCommit(true, true, true, false, false, 0.5f));
        CHECK(!PreloadRules::canCommit(false, true, true, false, true, 0.5f));
        CHECK(!PreloadRules::canCommit(true, true, true, true, true, 0.5f));
        CHECK(!PreloadRules::canCommit(true, true, true, false, true, 0.8f));
    }

    {
        // Shuffle bag: full cycle without repeats, refill without immediate repeat.
        using PlaybackLogic::ShuffleNavigator;
        const std::vector<std::wstring> pool{L"A", L"B", L"C", L"D"};
        ShuffleNavigator nav;
        std::mt19937 rng(2024);
        nav.onTrackStarted(L"A");
        nav.setShuffleEnabled(true, pool, L"A", rng);
        CHECK(nav.isShuffleEnabled());
        std::vector<std::wstring> cycle;
        std::wstring current = L"A";
        for (int i = 0; i < 3; ++i) {
            std::wstring next = nav.takeNext(pool, current, false, rng);
            CHECK(!next.empty() && next != current && next != L"A");
            nav.confirmRequest(next);
            nav.onTrackStarted(next);
            cycle.push_back(next);
            current = next;
        }
        CHECK(std::set<std::wstring>(cycle.begin(), cycle.end()).size() == 3);
        CHECK(nav.takeNext(pool, current, false, rng).empty()); // Loop None ends after cycle.
        std::wstring refill = nav.takeNext(pool, current, true, rng);
        CHECK(!refill.empty() && refill != current);
        nav.confirmRequest(refill);
        nav.onTrackStarted(refill);
        CHECK(nav.history().size() == 5);

        // Previous / Next navigate actually played history without consuming a new random track.
        const size_t historyBefore = nav.history().size();
        const std::wstring prev = nav.takePrev(pool, refill, rng);
        CHECK(!prev.empty() && prev == nav.history()[nav.historyPosition() - 1]);
        nav.confirmRequest(prev);
        nav.onTrackStarted(prev);
        const int posAfterPrev = nav.historyPosition();
        const std::wstring forward = nav.takeNext(pool, prev, true, rng);
        CHECK(forward == refill);
        nav.confirmRequest(forward);
        nav.onTrackStarted(forward);
        CHECK(nav.history().size() == historyBefore);
        CHECK(nav.historyPosition() == posAfterPrev + 1);

        // Failed/cancelled selection is not written into history.
        const std::wstring failed = nav.takeNext(pool, forward, true, rng);
        CHECK(!failed.empty());
        nav.confirmRequest(failed);
        nav.onTrackFailed(failed);
        CHECK(nav.history().size() == historyBefore);
        CHECK(nav.history().back() == forward);

        // Manual selection truncates forward history and syncs with the bag.
        nav.confirmRequest(L"B");
        nav.onTrackStarted(L"B");
        CHECK(nav.history().back() == L"B");
        CHECK(nav.historyPosition() == static_cast<int>(nav.history().size()) - 1);

        // Removal/add/sort-filter sync: removed IDs never returned; new IDs enter the bag.
        nav.onLibraryChanged({L"A", L"C", L"D", L"E"});
        CHECK(std::find(nav.history().begin(), nav.history().end(), L"B") == nav.history().end());
        const std::vector<std::wstring> filtered{L"E", L"D", L"C"};
        std::set<std::wstring> drawn;
        current = L"C";
        nav.setShuffleEnabled(true, filtered, current, rng);
        for (int i = 0; i < 2; ++i) {
            const std::wstring next = nav.takeNext(filtered, current, false, rng);
            if (next.empty()) break;
            drawn.insert(next);
            nav.confirmRequest(next);
            nav.onTrackStarted(next);
            current = next;
        }
        CHECK(drawn.count(L"C") == 0);
        CHECK(drawn.count(L"E") == 1);
        CHECK(drawn.count(L"D") == 1);

        // Disabling shuffle clears bag/pending; single and empty pools are safe.
        nav.setShuffleEnabled(false, filtered, current, rng);
        CHECK(!nav.isShuffleEnabled());
        CHECK(nav.bag().empty());
        ShuffleNavigator emptyNav;
        std::mt19937 emptyRng(5);
        emptyNav.setShuffleEnabled(true, {}, {}, emptyRng);
        CHECK(emptyNav.takeNext({}, {}, true, emptyRng).empty());
        CHECK(emptyNav.takePrev({}, {}, emptyRng).empty());
        ShuffleNavigator singleNav;
        singleNav.onTrackStarted(L"Only");
        singleNav.setShuffleEnabled(true, {L"Only"}, L"Only", emptyRng);
        CHECK(singleNav.takeNext({L"Only"}, L"Only", false, emptyRng).empty());
        CHECK(singleNav.takeNext({L"Only"}, {}, false, emptyRng) == L"Only");
    }

    {
        // Lyrics candidate scoring: original, versions, duration and synced preference.
        using namespace LyricsMatch;
        const TrackMeta meta{"Song Title", "Artist", 200};
        Candidate exactSynced{"Song Title", "Artist", "", 200.2f, true, false};
        Candidate exactPlain{"Song Title", "Artist", "", 200.1f, false, true};
        Candidate remixSynced{"Song Title (Remix)", "Artist", "", 200.0f, true, false};
        Candidate slowedSynced{"Song Title (Slowed)", "Artist", "", 200.0f, true, false};
        Candidate liveSynced{"Song Title (Live)", "Artist", "", 200.0f, true, false};
        Candidate acousticSynced{"Song Title (Acoustic)", "Artist", "", 200.0f, true, false};
        Candidate instrumentalSynced{"Song Title (Instrumental)", "Artist", "", 200.0f, true, false};
        Candidate radioSynced{"Song Title (Radio Edit)", "Artist", "", 200.0f, true, false};
        Candidate coverSynced{"Song Title (Cover)", "Artist", "", 200.0f, true, false};
        Candidate nightcoreSynced{"Song Title (Nightcore)", "Artist", "", 200.0f, true, false};
        Candidate spedSynced{"Song Title (Sped Up)", "Artist", "", 200.0f, true, false};
        Candidate wrongDurationSynced{"Song Title", "Artist", "", 260.0f, true, false};
        Candidate wrongArtistSynced{"Song Title", "Different Performer", "", 200.0f, true, false};
        Candidate simplifiedPlain{"Song Title", "Artist", "", 200.0f, false, true};

        const Score sExactSynced = scoreCandidate(meta, exactSynced);
        const Score sExactPlain = scoreCandidate(meta, exactPlain);
        CHECK(sExactSynced.plausible && sExactSynced.syncedSuitable);
        CHECK(sExactSynced.total > sExactPlain.total);
        CHECK(sExactSynced.versionScore == 15.0f);

        const Score sRemix = scoreCandidate(meta, remixSynced);
        const Score sSlowed = scoreCandidate(meta, slowedSynced);
        const Score sLive = scoreCandidate(meta, liveSynced);
        const Score sAcoustic = scoreCandidate(meta, acousticSynced);
        const Score sInstrumental = scoreCandidate(meta, instrumentalSynced);
        const Score sRadio = scoreCandidate(meta, radioSynced);
        const Score sCover = scoreCandidate(meta, coverSynced);
        const Score sNightcore = scoreCandidate(meta, nightcoreSynced);
        const Score sSped = scoreCandidate(meta, spedSynced);
        for (const Score* s : {&sRemix, &sSlowed, &sLive, &sAcoustic, &sInstrumental,
                               &sRadio, &sCover, &sNightcore, &sSped}) {
            CHECK(!s->syncedSuitable);
            CHECK(s->versionScore < 0.0f);
            CHECK(s->total < sExactPlain.total);
        }
        CHECK(sRemix.requestedVersion == 0 && sRemix.candidateVersion != 0);
        CHECK(sLive.candidateVersion != sAcoustic.candidateVersion);
        CHECK(sSlowed.candidateVersion != sNightcore.candidateVersion);
        CHECK(sRadio.candidateVersion != sRemix.candidateVersion);

        // Version-specific metadata: exact version match preferred over simplified/base title.
        const TrackMeta liveMeta{"Song Title (Live)", "Artist", 200};
        const Score liveExact = scoreCandidate(liveMeta, liveSynced);
        const Score liveBase = scoreCandidate(liveMeta, {"Song Title", "Artist", "", 200.0f, true, false});
        const Score liveRemix = scoreCandidate(liveMeta, remixSynced);
        CHECK(liveExact.syncedSuitable && liveExact.total > liveBase.total);
        CHECK(liveExact.total > liveRemix.total);

        // Significant duration mismatch: reliable plain beats wrong karaoke.
        const Score sWrongDur = scoreCandidate(meta, wrongDurationSynced);
        CHECK(!sWrongDur.syncedSuitable);
        CHECK(sWrongDur.total < sExactPlain.total);

        // Artist mismatch is not a plausible match.
        const Score sWrongArtist = scoreCandidate(meta, wrongArtistSynced);
        CHECK(!sWrongArtist.plausible || sWrongArtist.total < sExactPlain.total);

        // Simplified title fallback still finds a candidate when exact title has a suffix.
        const TrackMeta radioMeta{"Song Title (Radio Edit)", "Artist", 200};
        const Score sSimplified = scoreCandidate(radioMeta, simplifiedPlain);
        CHECK(sSimplified.plausible);
        CHECK(sSimplified.titleScore > 30.0f);
        CHECK(!sSimplified.syncedSuitable);
        CHECK(sSimplified.versionScore < 0.0f);

        // A word like "Live" inside the actual song title is not a Live version tag.
        const TrackMeta liveForeverMeta{"Live Forever", "Oasis", 276};
        const Score sLiveForever = scoreCandidate(liveForeverMeta, {"Live Forever", "Oasis", "", 276.0f, false, true});
        CHECK(sLiveForever.requestedVersion == 0);
        CHECK(sLiveForever.versionScore == 15.0f);
        const Score sLiveForeverLive = scoreCandidate(liveForeverMeta, {"Live Forever (Live)", "Oasis", "", 276.0f, true, false});
        CHECK(sLiveForeverLive.candidateVersion != 0);
        CHECK(sLiveForeverLive.total < sLiveForever.total);
    }

    {
        // LRC parser preserves bracketed text and rejects malformed timestamps/offsets.
        const auto bracketed = LyricsFetcher::parseRawLyrics("[00:01.20][Chorus] hello\n[00:02.00] world\n", "TEST");
        CHECK(bracketed.status == LyricsStatus::FoundSynced);
        CHECK(bracketed.lines.size() == 2);
        CHECK(bracketed.lines[0].text == "[Chorus] hello");
        CHECK(std::abs(bracketed.lines[0].timeSec - 1.2f) < 0.01f);

        const auto malformed = LyricsFetcher::parseRawLyrics("[01:02.03.04] bad\n[offset:500abc]\n[00:03,50] good\n", "TEST");
        CHECK(malformed.status == LyricsStatus::FoundSynced);
        CHECK(malformed.lines.size() == 1);
        CHECK(malformed.lines[0].text == "good");
        CHECK(std::abs(malformed.lines[0].timeSec - 3.5f) < 0.01f);

        CHECK(TextUtils::trimCopy(std::string(" xyz\0", 5)) == "xyz");
        CHECK(TextUtils::trimCopy(std::string("\0 xyz \0", 7)) == "xyz");
    }

    {
        // Cyrillic case-insensitive matching and media search casing.
        using namespace LyricsMatch;
        const std::string amnesiaUpper = "\xD0\x90\xD0\xBC\xD0\xBD\xD0\xB5\xD0\xB7\xD0\xB8\xD1\x8F";
        const std::string amnesiaLower = "\xD0\xB0\xD0\xBC\xD0\xBD\xD0\xB5\xD0\xB7\xD0\xB8\xD1\x8F";
        const std::string lspUpper = "\xD0\x9B\xD0\xA1\xD0\x9F";
        const std::string lspLower = "\xD0\xBB\xD1\x81\xD0\xBF";
        const std::string yolkaUpper = "\xD0\x81\xD0\xBB\xD0\xBA\xD0\xB0";
        const std::string yolkaLower = "\xD1\x91\xD0\xBB\xD0\xBA\xD0\xB0";

        CHECK(LyricsMatch::detail::lowerAscii(amnesiaUpper) == amnesiaLower);
        CHECK(LyricsMatch::detail::lowerAscii(lspUpper) == lspLower);
        CHECK(LyricsMatch::detail::lowerAscii(yolkaUpper) == yolkaLower);
        CHECK(LyricsMatch::detail::lowerAscii("Song Title (Remix)") == "song title (remix)");

        const TrackMeta cyrMeta{amnesiaUpper, lspUpper, 200};
        const Candidate cyrCandidate{amnesiaLower, lspLower, "", 200.0f, true, false};
        const Score cyrScore = LyricsMatch::scoreCandidate(cyrMeta, cyrCandidate);
        CHECK(cyrScore.titleScore == 50.0f);
        CHECK(cyrScore.artistScore == 25.0f);
        CHECK(cyrScore.durationScore == 25.0f);
        CHECK(cyrScore.versionScore == 15.0f);
        CHECK(cyrScore.plausible && cyrScore.syncedSuitable);
        CHECK(cyrScore.total == 150.0f);
        CHECK(cyrMeta.title == amnesiaUpper && cyrCandidate.trackName == amnesiaLower);

        const Score cyrReverse = LyricsMatch::scoreCandidate(
            TrackMeta{amnesiaLower, lspLower, 200}, Candidate{amnesiaUpper, lspUpper, "", 200.0f, true, false});
        CHECK(cyrReverse.titleScore == 50.0f && cyrReverse.artistScore == 25.0f);
        CHECK(cyrReverse.total == cyrScore.total);

        const Score yoScore = LyricsMatch::scoreCandidate(
            TrackMeta{yolkaUpper, lspUpper, 200},
            Candidate{yolkaLower, lspLower, "", 200.0f, true, false});
        CHECK(yoScore.titleScore == 50.0f && yoScore.artistScore == 25.0f);
        CHECK(yoScore.plausible && yoScore.syncedSuitable);

        const Score cyrRemix = LyricsMatch::scoreCandidate(
            TrackMeta{amnesiaUpper + " (Remix)", lspUpper, 200},
            Candidate{amnesiaLower + " (remix)", lspLower, "", 200.0f, true, false});
        CHECK(cyrRemix.requestedVersion != 0 && cyrRemix.requestedVersion == cyrRemix.candidateVersion);
        CHECK(cyrRemix.titleScore == 50.0f && cyrRemix.versionScore == 15.0f);

        const std::wstring mediaKey = MetadataParser::toLowerWide(
            MetadataParser::utf8ToWide(amnesiaUpper + " " + lspUpper));
        const std::wstring mediaQuery = MetadataParser::toLowerWide(MetadataParser::utf8ToWide(lspLower));
        CHECK(mediaKey.find(mediaQuery) != std::wstring::npos);
        CHECK(MetadataParser::wideToUtf8(MetadataParser::toLowerWide(MetadataParser::utf8ToWide(yolkaUpper))) == yolkaLower);
        CHECK(MetadataParser::wideToUtf8(MetadataParser::utf8ToWide(amnesiaUpper)) == amnesiaUpper);
    }

    {
        // LRC: BOM, offset semantics, mixed plain/translation lines, timestamp rounding.
        const std::string bomText = "\xEF\xBB\xBF[00:01.00] First line\n[00:02.50] Second line\n";
        const auto bomParsed = LyricsFetcher::parseRawLyrics(bomText, "TEST");
        CHECK(bomParsed.status == LyricsStatus::FoundSynced);
        CHECK(bomParsed.lines.size() == 2);
        CHECK(bomParsed.lines[0].text == "First line");
        CHECK(bomParsed.lines[1].text == "Second line");

        const std::string offsetText =
            "[offset:500]\n[00:01.00] A\n[00:02.00][00:03.00] B\n";
        const auto offsetParsed = LyricsFetcher::parseRawLyrics(offsetText, "TEST");
        CHECK(offsetParsed.lines.size() == 3);
        CHECK(std::abs(offsetParsed.lines[0].timeSec - 1.5f) < 0.001f);
        CHECK(std::abs(offsetParsed.lines[1].timeSec - 2.5f) < 0.001f);
        CHECK(std::abs(offsetParsed.lines[2].timeSec - 3.5f) < 0.001f);

        const std::string negativeOffsetText =
            "[offset:-500]\n[00:02.00] A\n[00:00.10] B\n";
        const auto negParsed = LyricsFetcher::parseRawLyrics(negativeOffsetText, "TEST");
        CHECK(std::abs(negParsed.lines[0].timeSec - 0.0f) < 0.001f);
        CHECK(std::abs(negParsed.lines[1].timeSec - 1.5f) < 0.001f);

        const std::string mixedText =
            "[00:01.00] Original\nПеревод строки\n[00:02.00] Вторая\n";
        const auto mixed = LyricsFetcher::parseRawLyrics(mixedText, "TEST");
        CHECK(mixed.status == LyricsStatus::FoundSynced);
        CHECK(mixed.lines.size() == 2);
        CHECK(mixed.untimedLines.size() == 1);
        CHECK(mixed.untimedLines[0] == "Перевод строки");

        const auto instrumental = LyricsFetcher::parseRawLyrics("[00:01.00]\n", "TEST");
        CHECK(instrumental.lines.size() == 1 && !instrumental.lines[0].text.empty());
        CHECK(instrumental.lines[0].text.find("♪") != std::string::npos);

        CHECK(LrcUtils::formatTimestamp(0.0) == "[00:00.00]");
        CHECK(LrcUtils::formatTimestamp(9.999) == "[00:10.00]");
        CHECK(LrcUtils::formatTimestamp(10.0) == "[00:10.00]");
        CHECK(LrcUtils::formatTimestamp(59.999) == "[01:00.00]");
        CHECK(LrcUtils::formatTimestamp(60.0) == "[01:00.00]");
        CHECK(LrcUtils::formatTimestamp(119.999) == "[02:00.00]");
        CHECK(LrcUtils::formatTimestamp(3599.999) == "[60:00.00]");
        // Round trip: timestamp formatting must not change parsed timing.
        const std::string roundTrip = LrcUtils::formatTimestamp(59.999) + "Line\n";
        const auto rtParsed = LyricsFetcher::parseRawLyrics(roundTrip, "TEST");
        CHECK(rtParsed.lines.size() == 1 && std::abs(rtParsed.lines[0].timeSec - 60.0f) < 0.001f);
    }

    {
        // Cover query cleaning must preserve meaningful titles and strip only service suffixes.
        CHECK(CoverFetcher::cleanTrackQueryForTest("Love (Without You)") == "Love (Without You)");
        CHECK(CoverFetcher::cleanTrackQueryForTest("House (Without Walls)") == "House (Without Walls)");
        CHECK(CoverFetcher::cleanTrackQueryForTest("New Edition") == "New Edition");
        CHECK(CoverFetcher::cleanTrackQueryForTest("Deluxe") == "Deluxe");
        CHECK(CoverFetcher::cleanTrackQueryForTest("Version 2") == "Version 2");
        CHECK(CoverFetcher::cleanTrackQueryForTest("[Intro]") == "[Intro]");
        CHECK(CoverFetcher::cleanTrackQueryForTest("Song (feat. Guest)") == "Song");
        CHECK(CoverFetcher::cleanTrackQueryForTest("Song [Official Video]") == "Song");
        CHECK(CoverFetcher::cleanTrackQueryForTest("Song - Official Audio") == "Song");
        CHECK(CoverFetcher::cleanTrackQueryForTest("Песня (feat. Гость)") == "Песня");
        CHECK(CoverFetcher::cleanTrackQueryForTest("   ").empty());
    }

    {
        // Storage/migration subsystem: isolated temp root + temp exeDir only.
        namespace fs2 = std::filesystem;
        static int s_migrationTestCounter = 0;
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const fs2::path base = fs2::temp_directory_path() /
            (L"jf_stage2_test_" + std::to_wstring(++s_migrationTestCounter) + L"_" +
             std::to_wstring(static_cast<long long>(stamp)));
        const fs2::path root = base / L"root";
        const fs2::path exe = base / L"exe";
        fs2::create_directories(exe);
        fs2::create_directories(root / L"runtime" / L"oldrt1" / L"yandex_cache");
        fs2::create_directories(root / L"runtime" / L"oldrt2" / L"yandex_cache");
        fs2::create_directories(root / L"VK" / L"cache");
        fs2::create_directories(exe / L"lyrics_cache");
        fs2::create_directories(exe / L"covers_cache");

        const fs2::path ymOld = root / L"runtime" / L"oldrt1" / L"yandex_cache" / L"ym_101.mp3";
        const fs2::path scOld = root / L"runtime" / L"oldrt2" / L"yandex_cache" / L"sc_202.mp3";
        const fs2::path vkOld = root / L"VK" / L"cache" / L"vk_303.mp3";
        const fs2::path dupOld = root / L"runtime" / L"oldrt2" / L"yandex_cache" / L"ym_101.mp3";
        const fs2::path unicodeOld = root / L"runtime" / L"oldrt1" / L"yandex_cache" / L"ym_Песня 5.mp3";
        const fs2::path localPath = base / L"local user track.mp3";
        auto writeBytes = [](const fs2::path& p, const std::string& data) {
            fs2::create_directories(p.parent_path());
            std::ofstream out(p, std::ios::binary | std::ios::trunc);
            out.write(data.data(), static_cast<std::streamsize>(data.size()));
        };
        auto readBytes = [](const fs2::path& p) {
            std::ifstream in(p, std::ios::binary);
            std::ostringstream ss;
            ss << in.rdbuf();
            return ss.str();
        };
        writeBytes(ymOld, "YANDEX-AUDIO-101");
        writeBytes(scOld, "SOUNDCLOUD-AUDIO-202");
        writeBytes(vkOld, "VK-AUDIO-303");
        writeBytes(dupOld, "YANDEX-AUDIO-101-DIFFERENT-FILE");
        writeBytes(unicodeOld, "UNICODE-AUDIO");
        writeBytes(localPath, "LOCAL-USER-FILE");
        writeBytes(exe / L"covers_cache" / L"embedded_abc.jpg", "COVER-BYTES");

        auto toUtf8 = [](const std::wstring& w) { return StoragePaths::wideToUtf8(w); };
        const std::string playlistText =
            toUtf8(ymOld.wstring()) + "\n" +
            toUtf8(scOld.wstring()) + "\n" +
            toUtf8(vkOld.wstring()) + "\n" +
            toUtf8(unicodeOld.wstring()) + "\n" +
            toUtf8(localPath.wstring()) + "\n" +
            toUtf8(ymOld.wstring()) + "\n";
        writeBytes(exe / L"playlist.txt", playlistText);
        writeBytes(exe / L"settings.cfg",
            "volume=0.75\nmusicNormalization=1\nlastTrackPath=" + toUtf8(ymOld.wstring()) +
            "\nmute=1\n");
        const std::string oldHash = LyricsFetcher::computePathHash(ymOld.wstring());
        writeBytes(exe / L"lyrics_cache" / (std::wstring(oldHash.begin(), oldHash.end()) + L".lrc"),
            "[by:JewelFlow]\n[manual:1]\n[00:01.00] Manual lyric\n");
        writeBytes(exe / L"normalization-cache-v2.txt",
            "15\t100\t0.7\t" + toUtf8(ymOld.wstring()) + "\n" +
            "15\t123\t0.8\t" + toUtf8(ymOld.wstring()) + "\n");

        // Legacy SQLite index with full WAL support and old path key.
        {
            const std::string dbUtf8 = toUtf8((exe / L"library-index.sqlite").wstring());
            sqlite3* db = nullptr;
            sqlite3_open_v2(dbUtf8.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
            sqlite3_exec(db, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);
            sqlite3_exec(db,
                "CREATE TABLE tracks_v1(path TEXT PRIMARY KEY, modified INTEGER, size INTEGER, title TEXT, artist TEXT, album TEXT, format TEXT, lyrics TEXT, cover TEXT) WITHOUT ROWID;",
                nullptr, nullptr, nullptr);
            const std::string sql = "INSERT INTO tracks_v1 VALUES('" + toUtf8(ymOld.wstring()) +
                "',1,15,'Title','Artist','','MP3','','');";
            sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr);
            sqlite3_close(db);
        }

        StorageMigration::Options dry;
        dry.dataRootOverride = root.wstring();
        dry.exeDirOverride = exe.wstring();
        dry.dryRun = true;
        const auto dryReport = StorageMigration::run(dry);
        CHECK(dryReport.dryRun);
        CHECK(dryReport.success);
        CHECK(dryReport.filesPlanned >= 5);
        CHECK(dryReport.conflicts >= 1);
        CHECK(!fs2::exists(root / L"Music"));

        StorageMigration::Options noSpace;
        noSpace.dataRootOverride = root.wstring();
        noSpace.exeDirOverride = exe.wstring();
        noSpace.freeSpaceProvider = [](const std::wstring&) -> uint64_t { return 10; };
        const auto noSpaceReport = StorageMigration::run(noSpace);
        CHECK(noSpaceReport.insufficientSpace);
        CHECK(!noSpaceReport.success);
        CHECK(!fs2::exists(root / L"Music" / L"Yandex" / L"ym_101.mp3"));

        StorageMigration::Options interrupted;
        interrupted.dataRootOverride = root.wstring();
        interrupted.exeDirOverride = exe.wstring();
        interrupted.abortAfterCopies = 1;
        const auto intReport = StorageMigration::run(interrupted);
        CHECK(intReport.interrupted);
        CHECK(!intReport.success);
        CHECK(!fs2::exists(root / L"Config" / L"playlist.txt"));

        StorageMigration::Options real;
        real.dataRootOverride = root.wstring();
        real.exeDirOverride = exe.wstring();
        const auto report = StorageMigration::run(real);
        CHECK(report.success);
        CHECK(report.filesCopied >= 5);
        CHECK(report.errors == 0);

        const fs2::path newYm = root / L"Music" / L"Yandex" / L"ym_101.mp3";
        const fs2::path newSc = root / L"Music" / L"SoundCloud" / L"sc_202.mp3";
        const fs2::path newVk = root / L"Music" / L"VK" / L"vk_303.mp3";
        CHECK(fs2::exists(newYm) && readBytes(newYm) == "YANDEX-AUDIO-101");
        CHECK(fs2::exists(newSc) && readBytes(newSc) == "SOUNDCLOUD-AUDIO-202");
        CHECK(fs2::exists(newVk) && readBytes(newVk) == "VK-AUDIO-303");
        CHECK(fs2::exists(ymOld) && readBytes(ymOld) == "YANDEX-AUDIO-101");
        CHECK(fs2::exists(scOld) && readBytes(scOld) == "SOUNDCLOUD-AUDIO-202");
        CHECK(fs2::exists(vkOld) && readBytes(vkOld) == "VK-AUDIO-303");
        CHECK(fs2::exists(localPath) && readBytes(localPath) == "LOCAL-USER-FILE");
        CHECK(fs2::exists(root / L"Music" / L"Yandex" / L"ym_101__2.mp3"));
        CHECK(readBytes(root / L"Music" / L"Yandex" / L"ym_101__2.mp3") == "YANDEX-AUDIO-101-DIFFERENT-FILE");
        CHECK(fs2::exists(root / L"Music" / L"Yandex" / L"ym_Песня 5.mp3"));
        CHECK(fs2::exists(root / L"Cache" / L"Covers" / L"embedded_abc.jpg"));

        const std::string newPlaylist = readBytes(root / L"Config" / L"playlist.txt");
        CHECK(newPlaylist.find(toUtf8(newYm.wstring())) != std::string::npos);
        CHECK(newPlaylist.find(toUtf8(newSc.wstring())) != std::string::npos);
        CHECK(newPlaylist.find(toUtf8(newVk.wstring())) != std::string::npos);
        CHECK(newPlaylist.find(toUtf8(localPath.wstring())) != std::string::npos);
        CHECK(newPlaylist.find(toUtf8(ymOld.wstring())) == std::string::npos);
        // Порядок и количество строк библиотеки сохранены (включая дубликат записи).
        size_t lineCount = 0;
        for (char c : newPlaylist) if (c == '\n') ++lineCount;
        CHECK(lineCount == 6);

        const std::string newSettings = readBytes(root / L"Config" / L"settings.cfg");
        CHECK(newSettings.find("lastTrackPath=" + toUtf8(newYm.wstring())) != std::string::npos);
        CHECK(newSettings.find("volume=0.75") != std::string::npos);
        CHECK(newSettings.find("mute=1") != std::string::npos);

        const std::string newLyricsHash = LyricsFetcher::computePathHash(newYm.wstring());
        const fs2::path newLrc = root / L"Cache" / L"Lyrics" / (std::wstring(newLyricsHash.begin(), newLyricsHash.end()) + L".lrc");
        CHECK(fs2::exists(newLrc));
        CHECK(readBytes(newLrc).find("Manual lyric") != std::string::npos);
        CHECK(exe / L"lyrics_cache" / (std::wstring(oldHash.begin(), oldHash.end()) + L".lrc") != newLrc);
        CHECK(fs2::exists(exe / L"lyrics_cache" / (std::wstring(oldHash.begin(), oldHash.end()) + L".lrc")));

        const std::string norm = readBytes(root / L"Cache" / L"Normalization" / L"normalization-cache-v2.txt");
        CHECK(norm.find(toUtf8(newYm.wstring())) != std::string::npos);
        CHECK(norm.find("15\t123\t0.8\t") != std::string::npos);
        CHECK(norm.find("15\t100\t0.7\t") == std::string::npos);

        {
            const std::string dbUtf8 = toUtf8((root / L"Database" / L"library-index.sqlite").wstring());
            sqlite3* db = nullptr;
            CHECK(sqlite3_open_v2(dbUtf8.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
            sqlite3_stmt* st = nullptr;
            CHECK(sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM tracks_v1 WHERE path=?1", -1, &st, nullptr) == SQLITE_OK);
            const std::string newYmU8 = toUtf8(newYm.wstring());
            sqlite3_bind_text(st, 1, newYmU8.c_str(), -1, SQLITE_TRANSIENT);
            CHECK(sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) == 1);
            sqlite3_finalize(st);
            sqlite3_close(db);
        }

        // Повторный запуск: без новых копий и дубликатов, старые файлы целы.
        size_t filesInMusic = 0;
        for (const auto& entry : fs2::recursive_directory_iterator(root / L"Music")) {
            if (entry.is_regular_file()) ++filesInMusic;
        }
        const auto second = StorageMigration::run(real);
        CHECK(second.success);
        CHECK(second.filesCopied == 0);
        size_t filesInMusicAfter = 0;
        for (const auto& entry : fs2::recursive_directory_iterator(root / L"Music")) {
            if (entry.is_regular_file()) ++filesInMusicAfter;
        }
        CHECK(filesInMusic == filesInMusicAfter);
        CHECK(readBytes(newYm) == "YANDEX-AUDIO-101");

        // Новый старый runtime после успешной миграции: переносится только новый файл.
        fs2::create_directories(root / L"runtime" / L"newrt3" / L"yandex_cache");
        const fs2::path ymNewRuntime = root / L"runtime" / L"newrt3" / L"yandex_cache" / L"ym_404.mp3";
        writeBytes(ymNewRuntime, "YANDEX-AUDIO-404");
        const auto third = StorageMigration::run(real);
        CHECK(third.success);
        CHECK(third.filesCopied == 1);
        CHECK(readBytes(root / L"Music" / L"Yandex" / L"ym_404.mp3") == "YANDEX-AUDIO-404");
        CHECK(fs2::exists(ymNewRuntime));

        // Явная ошибка исходника не маскируется и не удаляет исходные данные.
        fs2::create_directories(root / L"runtime" / L"badrt" / L"yandex_cache");
        const fs2::path ymBad = root / L"runtime" / L"badrt" / L"yandex_cache" / L"ym_505.mp3";
        writeBytes(ymBad, "BAD-SOURCE");
        StorageMigration::Options failOpt = real;
        failOpt.failSourcePath = ymBad.wstring();
        const auto failReport = StorageMigration::run(failOpt);
        CHECK(!failReport.success);
        CHECK(failReport.errors > 0);
        CHECK(fs2::exists(ymBad));
        CHECK(!fs2::exists(root / L"Music" / L"Yandex" / L"ym_505.mp3"));

        // Cleanup isolated temp only.
        std::error_code cleanupEc;
        fs2::remove_all(base, cleanupEc);
    }

    // 22. Мультиполочная логика: фильтрация, линейная навигация, downloaded-only пул VK.
    {
        using namespace ShelfLogic;
        const std::vector<std::string> keys = {
            "track one artist a", "second song artist b", "vk favorite artist a",
            "final track artist c"
        };
        const auto all = filterIndices(keys, "");
        CHECK(all.size() == 4);
        const auto filtered = filterIndices(keys, "ARTIST A");
        CHECK((filtered == std::vector<int>{0, 2}));
        const auto noMatch = filterIndices(keys, "missing");
        CHECK(noMatch.empty());

        CHECK(linearNext(0, 4, false, 1) == 1);
        CHECK(linearNext(3, 4, false, 1) == -1);
        CHECK(linearNext(3, 4, true, 1) == 0);
        CHECK(linearNext(0, 4, false, -1) == -1);
        CHECK(linearNext(0, 4, true, -1) == 3);
        CHECK(linearNext(-1, 4, false, 1) == 0);
        CHECK(linearNext(9, 4, false, -1) == 3);
        CHECK(linearNext(0, 0, true, 1) == -1);

        // Downloaded VK tracks in shelf order: local indices 4, 9, 15.
        const std::vector<int> downloadedPool = {4, 9, 15};
        CHECK(nextInOrderedPool(4, downloadedPool, true, 1) == 9);
        CHECK(nextInOrderedPool(9, downloadedPool, true, 1) == 15);
        CHECK(nextInOrderedPool(15, downloadedPool, false, 1) == -1);
        CHECK(nextInOrderedPool(15, downloadedPool, true, 1) == 4);
        CHECK(nextInOrderedPool(4, downloadedPool, true, -1) == 15);
        CHECK(nextInOrderedPool(15, downloadedPool, false, -1) == 9);
        CHECK(nextInOrderedPool(99, downloadedPool, true, 1) == 4);
        CHECK(nextInOrderedPool(99, downloadedPool, true, -1) == 15);
        CHECK(nextInOrderedPool(4, {}, true, 1) == -1);

        // Auto-next OFF: from local 4 the next downloaded skips unsaved VK tracks (already
        // absent from pool); repeat off stops at end, repeat all wraps.
        const std::vector<int> many = {1, 2, 3, 4, 5};
        CHECK(nextInOrderedPool(5, many, false, 1) == -1);
        CHECK(nextInOrderedPool(5, many, true, 1) == 1);
        CHECK(nextInOrderedPool(3, many, false, 1) == 4);

        std::mt19937 rng(12345);
        const std::vector<int> candidates = {10, 11, 12, 13};
        for (int i = 0; i < 100; ++i) {
            const int pick = pickShuffleIndex(candidates, 12, rng);
            CHECK(pick != 12);
            CHECK(std::find(candidates.begin(), candidates.end(), pick) != candidates.end());
        }
        const int onlyPick = pickShuffleIndex({7}, 7, rng);
        CHECK(onlyPick == 7);
        CHECK(pickShuffleIndex({}, 1, rng) == -1);

        // VK: API/кэш newest-first, полка old-left/new-right (reversed display).
        CHECK((displayOrderFromApi(4) == std::vector<int>{3, 2, 1, 0}));
        CHECK(displayOrderFromApi(0).empty());
        CHECK(displaySlotForApiIndex(0, 4) == 3);
        CHECK(displaySlotForApiIndex(3, 4) == 0);
        CHECK(apiIndexForDisplaySlot(0, 4) == 3);
        CHECK(apiIndexForDisplaySlot(3, 4) == 0);
        CHECK(displaySlotForApiIndex(4, 4) == -1);
        // Next moves right (to newer = smaller API index), Prev moves left (older).
        CHECK(shelfManualNextIndex(3, 4, true, true) == 2);
        CHECK(shelfManualNextIndex(2, 4, true, true) == 1);
        CHECK(shelfManualNextIndex(0, 4, true, true) == 3);
        CHECK(shelfManualNextIndex(0, 4, false, true) == 1);
        CHECK(shelfManualNextIndex(3, 4, false, true) == 0);
        CHECK(shelfManualNextIndex(3, 4, true, false) == 2);
        CHECK(shelfManualNextIndex(0, 4, true, false) == -1);
        CHECK(shelfManualNextIndex(-1, 4, true, true) == 3);
        CHECK(shelfManualNextIndex(-1, 4, false, true) == 0);
        // Interaction freshness: stale download A must not match newer user action B.
        CHECK(isCurrentInteraction(2, 2));
        CHECK(!isCurrentInteraction(1, 2));
        CHECK(!isCurrentInteraction(0, 0));

        // Scroll anchored by track id: prepending N older tracks shifts scroll by N slots,
        // and the restored coordinate stays within [0, maxScroll].
        CHECK(std::abs(anchorScrollWithResidual(5, 0.05f, 0.21f, 10.0f) - 1.10f) < 1e-4f);
        CHECK(std::abs(anchorScrollWithResidual(5, 0.05f, 0.21f, 0.9f) - 0.9f) < 1e-4f);
        CHECK(std::abs(anchorScrollWithResidual(0, -0.5f, 0.21f, 10.0f)) < 1e-4f);

        // Preload candidate depends on library order, not only its size.
        CHECK(preloadOrderStale(3, 4, false));
        CHECK(!preloadOrderStale(3, 3, false));
        CHECK(!preloadOrderStale(3, 4, true));

        // Missing-cover FS lookups are negatively cached, finite backoff (no tight loop).
        CHECK(vkCoverResolveDue(-1.0, 100.0));
        CHECK(!vkCoverResolveDue(100.0, 105.0));
        CHECK(vkCoverResolveDue(100.0, 105.0, 5.0));
        CHECK(!vkCoverResolveDue(100.0, 105.0, 20.0));
        CHECK(vkCoverResolveDue(100.0, 121.0, 20.0));
        CHECK(vkCoverResolveDue(200.0, 150.0, 20.0));
        CHECK(std::abs(vkCoverBackoffSeconds(1, 10.0, 300.0) - 10.0) < 1e-6);
        CHECK(std::abs(vkCoverBackoffSeconds(2, 10.0, 300.0) - 20.0) < 1e-6);
        CHECK(std::abs(vkCoverBackoffSeconds(5, 10.0, 300.0) - 160.0) < 1e-6);
        CHECK(std::abs(vkCoverBackoffSeconds(8, 10.0, 300.0) - 300.0) < 1e-6);

        // Overview cache_only preview is attempted once; no loop after a miss.
        CHECK(canAttemptVkCachePreview(false, false, false, false, false));
        CHECK(!canAttemptVkCachePreview(false, false, false, false, true));
        CHECK(!canAttemptVkCachePreview(true, false, false, false, false));
        CHECK(!canAttemptVkCachePreview(false, true, false, false, false));

        // VK auto-pagination only at the left (oldest) edge and never with local filter.
        CHECK(shouldAutoPaginateVk(true, false, true, false, false, false, true, false,
                                   false, true, true, 5, false, true));
        CHECK(!shouldAutoPaginateVk(true, false, true, false, false, false, true, false,
                                    true, true, true, 0, false, true));
        CHECK(!shouldAutoPaginateVk(true, false, true, false, false, false, true, false,
                                    false, true, true, 6, false, true));
        CHECK(!shouldAutoPaginateVk(true, true, true, false, false, false, true, false,
                                    false, true, true, 0, false, true));
        CHECK(!shouldAutoPaginateVk(false, false, true, false, false, false, true, false,
                                    false, true, true, 0, false, true));
    }

    {
        namespace fs2 = std::filesystem;
        const fs2::path atomicTestDir = fs2::temp_directory_path() /
            (L"jf_atomic_fail_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64()));
        fs2::create_directories(atomicTestDir);
        const fs2::path atomicTarget = atomicTestDir / L"data.cfg";
        { std::ofstream(atomicTarget, std::ios::binary) << "old-data"; }
        const HANDLE lock = CreateFileW(atomicTarget.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(lock != INVALID_HANDLE_VALUE);
        CHECK(!writeTextFileAtomic(atomicTarget, "new-data"));
        { std::ifstream in(atomicTarget, std::ios::binary); std::ostringstream ss; ss << in.rdbuf(); CHECK(ss.str() == "old-data"); }
        CloseHandle(lock);
        CHECK(writeTextFileAtomic(atomicTarget, "new-data"));
        { std::ifstream in(atomicTarget, std::ios::binary); std::ostringstream ss; ss << in.rdbuf(); CHECK(ss.str() == "new-data"); }
        PlaylistWriter writer;
        { std::ofstream(atomicTarget, std::ios::binary) << "old-playlist"; }
        const HANDLE playlistLock = CreateFileW(atomicTarget.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                                FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(playlistLock != INVALID_HANDLE_VALUE);
        writer.save(atomicTarget, {L"C:\\music\\one.mp3"});
        writer.finish();
        CHECK(writer.takeFailure());
        { std::ifstream in(atomicTarget, std::ios::binary); std::ostringstream ss; ss << in.rdbuf(); CHECK(ss.str() == "old-playlist"); }
        if (playlistLock != INVALID_HANDLE_VALUE) CloseHandle(playlistLock);
        std::error_code cleanup2;
        fs2::remove_all(atomicTestDir, cleanup2);
    }

    {
        // Frame pacing: refresh rates, divisors, caps and software-wait policy.
        CHECK(FramePacing::normalizeRefreshHz(0.0) == 60.0);
        CHECK(FramePacing::normalizeRefreshHz(59.940, 60.0) == 59.94);
        CHECK(FramePacing::normalizeRefreshHz(239.760) == 239.76);
        CHECK(FramePacing::normalizeRefreshHz(240.001) == 240.0);
        CHECK(FramePacing::normalizeRefreshHz(10000.0) == 60.0);
        CHECK(FramePacing::targetFps(FramePacing::Mode::Standard, 240.001) == 40.0);
        CHECK(FramePacing::targetFps(FramePacing::Mode::Active, 240.001, 120.0) == 120.0);
        CHECK(FramePacing::targetFps(FramePacing::Mode::Panel, 240.001) == 60.0);
        CHECK(FramePacing::targetFps(FramePacing::Mode::Active, 240.0) == 240.0);
        CHECK(FramePacing::targetFps(FramePacing::Mode::Active, 165.0) == 165.0);
        CHECK(FramePacing::targetFps(FramePacing::Mode::Active, 359.0) == 359.0);
        CHECK(FramePacing::targetFps(FramePacing::Mode::Active, 240.0, 120.0) == 120.0);
        CHECK(FramePacing::targetFps(FramePacing::Mode::Active, 165.0, 120.0) == 82.5);
        CHECK(FramePacing::targetFps(FramePacing::Mode::Panel, 240.0) == 60.0);
        CHECK(FramePacing::targetFps(FramePacing::Mode::Paused, 240.0) == 4.0);
        CHECK(FramePacing::targetFps(FramePacing::Mode::Paused, 144.0) == 4.0);
        CHECK(FramePacing::targetFps(FramePacing::Mode::Standard, 240.0) == 40.0);
        CHECK(FramePacing::targetFps(FramePacing::Mode::Panel, 165.0, 0.0, true) == 60.0);
        CHECK(FramePacing::targetFps(FramePacing::Mode::Panel, 75.0, 0.0, true) == 60.0);
        CHECK(!FramePacing::needsSoftwarePacing(FramePacing::Mode::Active, 240.0));
        CHECK(FramePacing::needsSoftwarePacing(FramePacing::Mode::Active, 240.0, 120.0));
        CHECK(FramePacing::needsSoftwarePacing(FramePacing::Mode::Panel, 240.0));
        CHECK(FramePacing::needsSoftwarePacing(FramePacing::Mode::Paused, 60.0));
        CHECK(FramePacing::waitLeadSeconds(1.0 / 240.0) >= 0.00035);
        CHECK(FramePacing::waitLeadSeconds(0.25) <= 0.0015);

        FramePacing::MonitorRefreshTracker tracker(60.0);
        CHECK(!tracker.sample(240.0, 1.0));
        CHECK(tracker.current() == 60.0);
        CHECK(tracker.sample(240.0, 1.1));
        CHECK(tracker.current() == 240.0);
        CHECK(!tracker.sample(239.76, 1.2));
        CHECK(tracker.sample(239.76, 1.3));
        CHECK(tracker.current() == 239.76);
        tracker.force(144.0);
        CHECK(tracker.current() == 144.0);
        CHECK(!tracker.sample(59.94, 2.0));
        CHECK(tracker.sample(59.94, 2.1));
        CHECK(tracker.current() == 59.94);

        FramePacing::AdaptiveActiveCap cap;
        for (int i = 0; i < 60; ++i) cap.update(0.008, 240.0, true);
        CHECK(cap.divisor() == 2.0);
        CHECK(std::abs(cap.update(0.00833, 240.0, true) - 120.0) < 0.01);
        for (int i = 0; i < 1500; ++i) cap.update(1.0 / 240.0, 240.0, true);
        CHECK(cap.divisor() == 1.0);
        for (int i = 0; i < 60; ++i) cap.update(0.008, 240.0, true);
        CHECK(cap.divisor() == 2.0);
        cap.update(0.25, 240.0, false);
        CHECK(cap.divisor() == 1.0);
        CHECK(!cap.degraded());
    }

    {
        // Float precision at large scroll coordinates must terminate rather
        // than looping forever with a non-moving value (bug #4).
        float value = 1000000.0f;
        const float target = 1500000.0f;
        int iter = 0;
        while (value != target && iter < 5000) {
            const float next = Animation::follow(value, target, 0.1f, 0.0001f);
            CHECK(next != value); // always makes representable progress
            CHECK(std::isfinite(next));
            value = next;
            ++iter;
        }
        CHECK(value == target);
        CHECK(iter < 5000);

        float huge = 1.0e7f;
        const float hugeTarget = huge + 4096.0f;
        iter = 0;
        while (huge != hugeTarget && iter < 20000) {
            const float next = Animation::follow(huge, hugeTarget, Animation::followWeight(13.5f, 1.0f / 120.0f), 0.0001f);
            CHECK(next != huge);
            huge = next;
            ++iter;
        }
        CHECK(huge == hugeTarget);

        CHECK(Animation::follow(0.0f, 0.0005f, 0.5f, 0.001f) == 0.0005f);
        CHECK(Animation::advance(1.0f, 2.0f, 1e-9f) == 2.0f);
        CHECK(Animation::advance(2.0f, 1.0f, 0.25f) == 1.75f);

        // Same exponential follow trajectory regardless of frame rate.
        float a = 10000.0f, b = 10000.0f;
        for (int i = 0; i < 30; ++i)
            a = Animation::follow(a, 0.0f, Animation::followWeight(13.5f, 1.0f / 30.0f), 0.00001f);
        for (int i = 0; i < 240; ++i)
            b = Animation::follow(b, 0.0f, Animation::followWeight(13.5f, 1.0f / 240.0f), 0.00001f);
        CHECK(std::abs(a - b) < 2.0f);
        CHECK(std::abs(a - 10000.0f * std::exp(-13.5f)) < 5.0f);
    }

    {
        FrameDiagnostics diagnostics;
        diagnostics.reset();
        FrameDiagnosticSample base;
        base.intervalMs = 4.17;
        base.cpuMs = 1.0;
        base.gpuMs = 2.0;
        base.swapMs = 0.5;
        base.targetFps = 240.0;
        base.activeMode = true;
        base.modeId = 3;
        for (int i = 0; i < 100; ++i) diagnostics.record(base);
        FrameDiagnosticSample drop = base;
        drop.intervalMs = 26.0;
        diagnostics.record(drop);
        FrameDiagnosticSample idle;
        idle.intervalMs = 250.0;
        idle.cpuMs = 1.0;
        idle.gpuMs = 2.0;
        idle.targetFps = 4.0;
        idle.activeMode = false;
        idle.modeId = 0;
        diagnostics.record(idle);
        FrameDiagnosticSample idleHitch = idle;
        idleHitch.intervalMs = 500.0;
        diagnostics.record(idleHitch);
        const auto& s = diagnostics.summarize();
        CHECK(s.frames == 103);
        CHECK(s.activeFrames == 101);
        CHECK(s.economyFrames == 2);
        CHECK(s.realDropFrames == 1);
        CHECK(s.missedTargetFrames >= 5);
        CHECK(s.over8_33 == 1);
        CHECK(s.over12 == 1);
        CHECK(s.over25 == 1);
        CHECK(s.over50 == 0);
        CHECK(s.transitions == 1);
        CHECK(s.modeFrames[3] == 101);
        CHECK(s.modeFrames[0] == 2);
        CHECK(s.p50 > 4.0 && s.p50 < 4.5);
        CHECK(s.p999 >= 26.0);
        CHECK(s.low1Fps > 0.0 && s.low01Fps > 0.0);
        CHECK(std::abs(s.avgCpuMs - 1.0) < 0.001);
        CHECK(std::abs(s.avgGpuMs - 2.0) < 0.001);
    }

    {
        using namespace WinterTheme;
        CHECK(isWinterDate(12));
        CHECK(isWinterDate(1));
        CHECK(isWinterDate(2));
        CHECK(!isWinterDate(3));
        CHECK(!isWinterDate(11));
        CHECK(!evaluate(2026, 11, 30, -1, 0).enabled);
        CHECK(evaluate(2026, 12, 1, -1, 0).enabled);
        CHECK(evaluate(2027, 1, 15, -1, 0).enabled);
        CHECK(evaluate(2028, 2, 29, -1, 0).enabled);
        CHECK(!evaluate(2028, 3, 1, -1, 0).enabled);
        CHECK(nextBoundaryKey(2026, 12, 1) == 20270301);
        CHECK(nextBoundaryKey(2027, 1, 15) == 20270301);
        CHECK(nextBoundaryKey(2027, 2, 28) == 20270301);
        CHECK(nextBoundaryKey(2027, 3, 1) == 20271201);
        CHECK(nextBoundaryKey(2027, 11, 30) == 20271201);

        int ov = -1, bd = 0;
        makeManualChoice(false, 2026, 12, 15, ov, bd);
        CHECK(ov == 0 && bd == 20270301);
        auto e = evaluate(2027, 2, 28, ov, bd);
        CHECK(e.overrideActive && !e.enabled);
        e = evaluate(2027, 3, 1, ov, bd);
        CHECK(!e.overrideActive && !e.enabled);
        makeManualChoice(true, 2027, 7, 15, ov, bd);
        CHECK(ov == 1 && bd == 20271201);
        e = evaluate(2027, 11, 30, ov, bd);
        CHECK(e.overrideActive && e.enabled);
        e = evaluate(2027, 12, 1, ov, bd);
        CHECK(!e.overrideActive && e.enabled);
        // Missed seasonal boundary while the app was closed.
        makeManualChoice(false, 2026, 12, 15, ov, bd);
        e = evaluate(2027, 12, 10, ov, bd);
        CHECK(!e.overrideActive && e.enabled);
        makeManualChoice(true, 2026, 7, 15, ov, bd);
        e = evaluate(2027, 3, 1, ov, bd);
        CHECK(!e.overrideActive && !e.enabled);
        // Leap day override expiration.
        e = evaluate(2028, 2, 29, 0, 20280301);
        CHECK(e.overrideActive && !e.enabled);
        e = evaluate(2028, 3, 1, 0, 20280301);
        CHECK(!e.overrideActive && !e.enabled);
    }

    {
        using ShelfLogic::StartupAutoSyncDecision;
        using ShelfLogic::decideStartupAutoSync;
        auto decision = [](bool armed = true, bool attempted = false, double now = 10.0,
                           double notBefore = 5.0, bool bridge = true, bool known = true,
                           bool busy = false, bool auth = true, bool expired = false,
                           bool authBlocked = false, bool stopped = false,
                           bool autoBlocked = false, bool cooldown = false,
                           bool syncBusy = false, bool ownerBusy = false) {
            return decideStartupAutoSync(armed, attempted, now, notBefore, bridge, known,
                busy, auth, expired, authBlocked, stopped, autoBlocked, cooldown, syncBusy,
                ownerBusy);
        };
        CHECK(decision(false) == StartupAutoSyncDecision::AlreadyHandled);
        CHECK(decision(true, true) == StartupAutoSyncDecision::AlreadyHandled);
        CHECK(decision(true, false, 10.0, 5.0, false) == StartupAutoSyncDecision::WaitBridge);
        CHECK(decision(true, false, 10.0, 5.0, true, false) == StartupAutoSyncDecision::WaitAuthState);
        CHECK(decision(true, false, 10.0, 5.0, true, true, true) == StartupAutoSyncDecision::WaitAuthBusy);
        CHECK(decision(true, false, 1.0, 5.0) == StartupAutoSyncDecision::WaitDelay);
        CHECK(decision(true, false, 10.0, 5.0, true, true, false, false) ==
              StartupAutoSyncDecision::SkipNoAuth);
        CHECK(decision(true, false, 10.0, 5.0, true, true, false, true, true) ==
              StartupAutoSyncDecision::SkipBlocked);
        CHECK(decision(true, false, 10.0, 5.0, true, true, false, true, false, false, true) ==
              StartupAutoSyncDecision::SkipBlocked);
        CHECK(decision(true, false, 10.0, 5.0, true, true, false, true, false, false, false, false,
                       true) == StartupAutoSyncDecision::SkipCooldown);
        CHECK(decision(true, false, 10.0, 5.0, true, true, false, true, false, false, false, false,
                       false, true) == StartupAutoSyncDecision::SkipAlreadyBusy);
        CHECK(decision(true, false, 10.0, 5.0, true, true, false, true, false, false, false, false,
                       false, false, true) == StartupAutoSyncDecision::WaitOwnerBusy);
        CHECK(decision() == StartupAutoSyncDecision::Start);
    }

    if (g_failures == 0) {
        std::cout << "All core tests passed\n";
    }
    return g_failures == 0 ? 0 : 1;
}
