#include "LyricsFetcher.hpp"
#include "CoverFetcher.hpp"
#include "Metadata.hpp"

#include <iostream>
#include <string>
#include <filesystem>

static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::cerr << "FAIL: " #cond " at line " << __LINE__ << "\n";     \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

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

        std::error_code ec;
        std::filesystem::remove(
            LyricsFetcher::getLyricsCacheDir() /
                (LyricsFetcher::computePathHash(fakePath) + ".lrc"),
            ec);
    }

    if (g_failures == 0) {
        std::cout << "All core tests passed\n";
    }
    return g_failures == 0 ? 0 : 1;
}
