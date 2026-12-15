# Genius Annotations Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Для текстов, пришедших с Genius, загружать пояснения к строкам и показывать их по клику в стеклянной карточке, не задерживая показ текста и не ломая его при ошибках сети.

**Architecture:** В `LyricsResult` добавляются `geniusSongId` и `std::vector<LyricAnnotation>`. Чистые функции в `Lyricsfetcher.cpp` разбирают referents JSON, превращают HTML пояснения в текст и привязывают фрагменты к строкам. Сетевой воркер и импорт по URL догружают аннотации после показа текста; sidecar-кэш хранит сырые аннотации рядом с `.lrc`. UI рисует только plain-текст: маркеры у аннотированных строк и отдельное окно-карточка поверх плашки.

**Tech Stack:** C++20, WinHTTP-клиент `httpGetUtf8`, Dear ImGui, существующий самописный тест-раннер `tests/test_core.cpp`.

**Spec:** `docs/superpowers/specs/2026-12-15-genius-annotations-design.md`

## Global Constraints

- Аннотации только для текста с Genius: авто-фолбэк Genius и ручная Genius-ссылка. LRCLIB, локальный `.lrc`, теги и ручной текст без Genius-ссылки — без аннотаций.
- Аннотации только показываются; в аудио-теги не вшиваются, перевода и голосования нет.
- Текст показывается сразу: сначала `commitResult` с текстом, затем в фоне догружаются аннотации и делается повторный `commitResult`. Ошибка загрузки аннотаций не ломает текст.
- Источник: `https://genius.com/api/referents?song_id=<id>&per_page=50&text_format=html&page=<n>` без токена, до 3 страниц, браузерный User-Agent, существующие `httpGetUtf8`/`fetchGeniusWithSystemCurl` и проверка `g_lyricsAbort`. Новых зависимостей нет.
- Привязка по нормализованному тексту `fragment`: точное совпадение строки → вхождение в строку → последовательность строк для многострочного фрагмента. Заголовки секций (`[Verse 2]`) участвуют как обычные строки. Не найденный фрагмент не приклеивается к чужой строке. Несколько аннотаций на одну строку показываются подряд.
- Sidecar-кэш: `lyrics_cache/<hash>.annotations.json` с `geniusSongId` и сырыми `fragment/text/verified`. Привязка пересчитывается при загрузке. Старый `.lrc` без sidecar работает; при сохранении результата без аннотаций старый sidecar удаляется.
- Ручной Genius-URL: `fetchLyricsFromUrl` заполняет `geniusSongId` и аннотации. При вшивании неизменённого plain-текста редактор переиспользует `g_editorFetchedResult`; изменённый текст становится `MANUAL` без аннотаций.
- UI: маркеры и карточка только в plain-тексте, не в synced. Карточка внутри области плашки, не сдвигает текст, тёмное полупрозрачное стекло, скругление, акцент текущего трека (без яркого Genius-жёлтого). Закрытие: крестик, клик вне карточки/строки, Esc. Длинный текст прокручивается.
- Ветка `codex/jewelflow-before-redesign` с чужими незакоммиченными изменениями. Ничего не откатывать и не коммитить без явной просьбы; вместо commit-шагов — проверка сборкой и тестами.
- Windows/PowerShell. Сборка Release:

```powershell
Get-Process JewelPlayer,ym_bridge,SoundCloudNetworkHelper -ErrorAction SilentlyContinue | Stop-Process -Force
$vc='C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
$nj='C:\Program Files\JetBrains\CLion 2026.2.1\bin\ninja\win\x64\ninja.exe'
cmd /c "`"$vc`" >nul && `"$nj`" -C cmake-build-release"
& 'C:\Program Files\JetBrains\CLion 2026.2.1\bin\cmake\win\x64\bin\ctest.exe' --test-dir cmake-build-release --output-on-failure
```

## Review Focus

1. HTML пояснения с вложенными тегами, ссылками, `&amp;`/`&nbsp;`/числовыми сущностями, `<br>` и абзацами должен давать чистый читаемый текст без тегов и склеенных слов — тест `annotationHtmlToText` в Task 1.
2. Многострочный фрагмент с лишними пробелами/переносами, аннотация заголовка секции и несколько аннотаций на одну строку должны привязываться к правильным строкам, а не к первой похожей — тесты `bindGeniusAnnotations` в Task 1.
3. Битый, пустой или частичный referents JSON (нет `annotations`, пустой `body.html`, `null`) не должен падать и терять текст — тест `parseGeniusReferentsJson` в Task 1; сетевые ошибки в Task 3 глотаются.
4. Отсутствующий, повреждённый или устаревший sidecar, а также сохранение ручного текста без аннотаций не должны ломать загрузку `.lrc` или оставлять чужие подсказки — тесты sidecar в Task 2.
5. Длинное пояснение в узкой плашке, клик по другой строке, закрытие по крестику/клику вне/Esc (сначала карточка, потом режим текста) и сброс при смене трека/статуса — ручная проверка в Task 4.

---

### Task 1: Модель данных, разбор Genius и привязка к строкам

**Files:**
- Modify: `src/LyricsFetcher.hpp:22-34, 64-78`
- Modify: `src/Lyricsfetcher.cpp` (хелперы JSON около `extractJsonStringField`/`extractJsonObjectsFromArray`; функции рядом с `extractGeniusLyricsFromHtml`/`htmlToPlainLyrics`)
- Test: `tests/test_core.cpp`

**Interfaces:**
- Consumes: существующие `extractJsonStringField`, `extractJsonNumberField`, `extractJsonObjectsFromArray`, `htmlToPlainLyrics`, `trimCopy`, `parseRawLyrics`.
- Produces:
  - `struct LyricAnnotation { std::string fragment; std::string text; bool verified = false; int lineStart = -1; int lineEnd = -1; };`
  - поля `LyricsResult::geniusSongId` и `LyricsResult::annotations`;
  - `static std::string LyricsFetcher::extractGeniusSongId(const std::string& html);`
  - `static std::string LyricsFetcher::annotationHtmlToText(const std::string& html);`
  - `static std::vector<LyricAnnotation> LyricsFetcher::parseGeniusReferentsJson(const std::string& json, int* outReferentCount = nullptr);`
  - `static void LyricsFetcher::bindGeniusAnnotations(LyricsResult& result);`

- [ ] **Step 1: Написать падающие тесты**

В `tests/test_core.cpp` (в `main()`, рядом с тестами парсинга текста) добавить проверки:

```cpp
// extractGeniusSongId
CHECK(LyricsFetcher::extractGeniusSongId(
          "<script>window.__PRELOADED_STATE__ = {\"song_id\":1063,\"title\":\"x\"};</script>") == "1063");
CHECK(LyricsFetcher::extractGeniusSongId("<html>no id</html>").empty());

// annotationHtmlToText: теги, ссылки, сущности, переносы
CHECK(LyricsFetcher::annotationHtmlToText(
          "<p>Hello <a href=\"x\">world</a> &amp; <b>friends</b><br>Second&nbsp;line</p>") ==
      "Hello world & friends\nSecond line");
CHECK(LyricsFetcher::annotationHtmlToText("<script>bad()</script><p>  A   B  </p>") == "A   B");
CHECK(LyricsFetcher::annotationHtmlToText("<p>&#65;&#x42; &mdash;</p>").rfind("AB", 0) == 0);

// parseGeniusReferentsJson: verified важнее голосов, пустые пропускаются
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
CHECK(parsed[0].fragment == "Line one");
CHECK(parsed[0].text == "verified note");
CHECK(parsed[0].verified);
CHECK(parsed[1].fragment == "Line three");
CHECK(parsed[1].text == "seven");
CHECK(!parsed[1].verified);
CHECK(LyricsFetcher::parseGeniusReferentsJson("{not json").empty());
CHECK(LyricsFetcher::parseGeniusReferentsJson(R"({"response":{"referents":[]}})").empty());

// bindGeniusAnnotations: заголовок, точное совпадение, вхождение, многострочный фрагмент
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
CHECK(bindRes.annotations[0].lineStart == 0 && bindRes.annotations[0].lineEnd == 0);
CHECK(bindRes.annotations[1].lineStart == 3 && bindRes.annotations[1].lineEnd == 3);
CHECK(bindRes.annotations[2].lineStart == 1 && bindRes.annotations[2].lineEnd == 2);
CHECK(bindRes.annotations[3].lineStart == 3 && bindRes.annotations[3].lineEnd == 3);
CHECK(bindRes.annotations[4].lineStart == -1);
// Повторная привязка не накапливает старые индексы
LyricsFetcher::bindGeniusAnnotations(bindRes);
CHECK(bindRes.annotations[1].lineStart == 3);

// пустой fragment / null в аннотациях не падают
CHECK(LyricsFetcher::parseGeniusReferentsJson(
          R"({"response":{"referents":[{"fragment":"","annotations":[{"body":{"html":null}}]}]}})").empty());
```

- [ ] **Step 2: Собрать тесты и убедиться, что они падают**

```powershell
cmd /c "`"$vc`" >nul && `"$nj`" -C cmake-build-release JewelPlayer_tests"
& 'C:\Program Files\JetBrains\CLion 2026.2.1\bin\cmake\win\x64\bin\ctest.exe' --test-dir cmake-build-release --output-on-failure
```

Ожидаемо: ошибка компиляции `LyricsFetcher::extractGeniusSongId`/новых полей ещё нет.

- [ ] **Step 3: Реализовать модель и чистые функции**

В `src/LyricsFetcher.hpp` добавить `LyricAnnotation` перед `LyricsResult` и поля `geniusSongId`, `annotations` в `LyricsResult`; объявить четыре статических метода из Interfaces. В `src/Lyricsfetcher.cpp`:

- `extractGeniusSongId`: искать `"song_id"`, после двоеточия и пробелов — цифры; вернуть строку цифр или пустую.
- `extractJsonArrayField(json, fieldName)` (file-local): найти `"field"`, следующую `[` и вернуть подстроку до парной `]` с учётом строк и вложенности; пустую строку, если не найдено.
- `extractJsonBoolField(json, fieldName, startPos = 0)` (file-local): как `extractJsonNumberField`, вернуть `true` только при значении `true`.
- Расширить `extractJsonObjectsFromArray(json, size_t maxObjects = 25)`: текущий лимит 25 заменить параметром; существующие вызовы не меняются.
- `annotationHtmlToText`: переиспользовать подход `htmlToPlainLyrics`, но сохранять абзацы/`<br>`/`<li>` как переносы, декодировать `&amp; &quot; &#x27; &#39; &apos; &lt; &gt; &nbsp;`, числовые сущности `&#NNN;`/`&#xHHH;` через `appendUtf8Codepoint`, а также `&mdash;`→`—`, `&ndash;`→`–`, `&hellip;`→`…`, `&rsquo;`→`’`, `&lsquo;`→`‘`, `&ldquo;`→`“`, `&rdquo;`→`”`; обрезать пробелы по краям строк и убрать пустые строки; внутренние пробелы строки не схлопывать.
- `parseGeniusReferentsJson`: через `extractJsonArrayField(json, "referents")` + `extractJsonObjectsFromArray(arr, 100)`; в `outReferentCount` записать число referent-объектов (если указатель не null). Для каждого referent взять непустой `fragment`; из подстроки после `"annotations"` собрать объекты аннотаций (`maxObjects = 25`), для каждой взять `body.html` (искать `"html"` после `"body"`), превратить в текст; пустые пропустить. Выбрать одну: verified с непустым текстом важнее неверифицированной; внутри одной группы — с большим `votes_total` (при равенстве — первую). Если текста нет — referent пропустить.
- `bindGeniusAnnotations`: нормализовать строку (trim, схлопнуть любые пробелы в один, ASCII lower-case), сбросить у всех `lineStart/lineEnd = -1`; разбить `fragment` на непустые нормализованные строки. Для одной строки: сначала точное совпадение по строкам, затем вхождение подстроки; для нескольких — первая последовательность подряд идущих строк, где все нормализованные строки совпали. Строки берут из `result.lines[i].text` (заголовки секций уже там). Не найденное оставить с `-1`.

- [ ] **Step 4: Пересобрать и прогнать тесты**

```powershell
cmd /c "`"$vc`" >nul && `"$nj`" -C cmake-build-release JewelPlayer_tests"
& 'C:\Program Files\JetBrains\CLion 2026.2.1\bin\cmake\win\x64\bin\ctest.exe' --test-dir cmake-build-release --output-on-failure
```

Ожидаемо: `core` PASS, все новые `CHECK` прошли.

---

### Task 2: Sidecar-кэш аннотаций

**Files:**
- Modify: `src/Lyricsfetcher.cpp` (`saveToDiskCache`, `loadFromDiskCache`, рядом — file-local `saveAnnotationsSidecar`, `loadAnnotationsSidecar`, `jsonEscape`)
- Test: `tests/test_core.cpp`

**Interfaces:**
- Consumes: `computePathHash`, `getLyricsCacheDir`, `extractJsonStringField`, `extractJsonBoolField`/`extractJsonObjectsFromArray` из Task 1, `bindGeniusAnnotations`.
- Produces: file-local `saveAnnotationsSidecar(const fs::path& lrcPath, const LyricsResult& result)`, `loadAnnotationsSidecar(const fs::path& lrcPath, LyricsResult& result)`. Публичный API не меняется; файл sidecar — `<hash>.annotations.json`.

- [ ] **Step 1: Написать падающие тесты**

В `tests/test_core.cpp` добавить тест с уникальным фейковым путём:

```cpp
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
CHECK(loaded.annotations[0].fragment == "First line");
CHECK(loaded.annotations[0].text == "note with \"quotes\"\nand newline");
CHECK(loaded.annotations[0].verified);
CHECK(loaded.annotations[0].lineStart == 0 && loaded.annotations[0].lineEnd == 0);
CHECK(loaded.annotations[1].lineStart == -1); // привязка пересчитана

// Сохранение текста без аннотаций удаляет старый sidecar
LyricsResult plainManual = LyricsFetcher::parseRawLyrics("Only lyrics", "MANUAL");
plainManual.manual = true;
CHECK(LyricsFetcher::saveToDiskCache(annPath, plainManual));
CHECK(!fs::exists(sidecarFile));
CHECK(LyricsFetcher::loadFromDiskCache(annPath, loaded));
CHECK(loaded.annotations.empty() && loaded.geniusSongId.empty());

// Битый sidecar не ломает загрузку текста
{
    std::ofstream bad(sidecarFile, std::ios::binary | std::ios::trunc);
    bad << "{broken";
}
CHECK(LyricsFetcher::loadFromDiskCache(annPath, loaded));
CHECK(loaded.lines.size() >= 1 && loaded.annotations.empty());

fs::remove(lrcFile, ec);
fs::remove(sidecarFile, ec);
```

- [ ] **Step 2: Собрать и убедиться, что тест падает**

```powershell
cmd /c "`"$vc`" >nul && `"$nj`" -C cmake-build-release JewelPlayer_tests"
& 'C:\Program Files\JetBrains\CLion 2026.2.1\bin\cmake\win\x64\bin\ctest.exe' --test-dir cmake-build-release --output-on-failure
```

Ожидаемо: FAIL — `fs::exists(sidecarFile)` ложно / поля не восстановлены.

- [ ] **Step 3: Реализовать sidecar**

- `jsonEscape` (file-local): экранировать `\\`, `"`, `\n`, `\r`, `\t`, остальные управляющие символы `< 0x20` как `\u00XX`.
- `saveAnnotationsSidecar(lrcPath, result)`: путь заменить расширение `.lrc` на `.annotations.json`. Если `result.geniusSongId.empty() || result.annotations.empty()` — удалить файл (если есть, через `std::error_code`) и выйти. Иначе записать `{"geniusSongId":"...","annotations":[{"fragment":"...","text":"...","verified":true},...]}` (все аннотации, включая непривязанные, `lineStart/lineEnd` не писать).
- `loadAnnotationsSidecar(lrcPath, result)`: если файл не открылся — молча выйти. Прочитать целиком; `geniusSongId = extractJsonStringField(json, "geniusSongId")`, `annotationsJson = extractJsonArrayField(json, "annotations")`; для каждого объекта `extractJsonObjectsFromArray(..., 1000)` взять `fragment`, `text`, `verified`; пустые fragment/text пропустить. Если что-то восстановлено или `geniusSongId` непустой — присвоить в `result` и вызвать `bindGeniusAnnotations(result)`. При любой ошибке разбора оставить `result` без изменений.
- В `saveToDiskCache` после успешной записи `.lrc` вызвать `saveAnnotationsSidecar(cachePath, result)`; если запись `.lrc` не удалась — sidecar не трогать.
- В `loadFromDiskCache` после успешного разбора `.lrc` вызвать `loadAnnotationsSidecar(cachePath, outResult)`. Старый кэш без sidecar и битый sidecar должны возвращать `true` с обычным текстом.

- [ ] **Step 4: Пересобрать и прогнать тесты**

```powershell
cmd /c "`"$vc`" >nul && `"$nj`" -C cmake-build-release JewelPlayer_tests"
& 'C:\Program Files\JetBrains\CLion 2026.2.1\bin\cmake\win\x64\bin\ctest.exe' --test-dir cmake-build-release --output-on-failure
```

Ожидаемо: `core` PASS.

---

### Task 3: Загрузка аннотаций для Genius и сохранение в ручном редакторе

**Files:**
- Modify: `src/Lyricsfetcher.cpp` (`fetchLyricsFromUrl`, `workerFunc` Genius-ветка, file-local `fetchGeniusAnnotations`)
- Modify: `src/main.cpp:1095-1103` (`startEditorLyricsEmbed`)

**Interfaces:**
- Consumes: `extractGeniusSongId`, `parseGeniusReferentsJson`, `bindGeniusAnnotations` из Task 1; `httpGetUtf8`, `fetchGeniusWithSystemCurl`, `g_lyricsAbort`, `MetadataParser::utf8ToWide`, `commitResult`, `g_editorFetchedResult`, `g_editorFetchedDisplay`.
- Produces:
  - `static std::string LyricsFetcher::buildGeniusReferentsPath(const std::string& songId, int page);`
  - file-local `std::vector<LyricAnnotation> fetchGeniusAnnotations(const std::string& songId)`;
  - `LyricsResult::geniusSongId/annotations` заполняются в авто-ветке Genius и в `fetchLyricsFromUrl` для Genius-URL; ручной редактор сохраняет их при неизменённом тексте.

- [ ] **Step 1: Написать падающий тест на URL referents**

В `tests/test_core.cpp`:

```cpp
CHECK(LyricsFetcher::buildGeniusReferentsPath("1063", 1) ==
      "/api/referents?song_id=1063&per_page=50&text_format=html&page=1");
CHECK(LyricsFetcher::buildGeniusReferentsPath("a b", 3).find("song_id=a%20b") != std::string::npos);
```

- [ ] **Step 2: Собрать и убедиться, что тест падает**

```powershell
cmd /c "`"$vc`" >nul && `"$nj`" -C cmake-build-release JewelPlayer_tests"
& 'C:\Program Files\JetBrains\CLion 2026.2.1\bin\cmake\win\x64\bin\ctest.exe' --test-dir cmake-build-release --output-on-failure
```

Ожидаемо: FAIL — `buildGeniusReferentsPath` ещё не реализован/не объявлен (если реализован в Task 1, тест проходит сразу — тогда убедиться в корректности `urlEncodeUtf8`).

- [ ] **Step 3: Реализовать сетевую загрузку**

- Объявить `buildGeniusReferentsPath` в `src/LyricsFetcher.hpp` и реализовать в `src/Lyricsfetcher.cpp`: `"/api/referents?song_id=" + urlEncodeUtf8(songId) + "&per_page=50&text_format=html&page=" + std::to_string(page)`.
- `fetchGeniusAnnotations(songId)`: для `page = 1..3`: проверить `g_lyricsAbort`; `httpGetUtf8(L"genius.com", utf8ToWide(buildGeniusReferentsPath(songId, page)), browserUA)`; при пустом ответе/ошибке прекратить и вернуть уже собранное. Вызвать `parseGeniusReferentsJson(json, &referentCount)`, добавить аннотации; остановиться, если `g_lyricsAbort`, `referentCount < 50` или страница 3; между страницами пауза 80 мс. Исключения не выпускать наружу (ловить и возвращать собранное).
- `workerFunc`, ветка Genius: после `parseRawLyrics(geniusLyrics, "GENIUS")` выставить `geniusSongId = extractGeniusSongId(html)`, сделать первый `commitResult(res)` (текст виден сразу). Затем, если `!res.geniusSongId.empty() && m_requestId.load() == reqId && !g_lyricsAbort`, вызвать `fetchGeniusAnnotations(songId)`; если аннотации непустые и `m_requestId.load() == reqId && !g_lyricsAbort`, скопировать `res`, присвоить `annotations`, вызвать `bindGeniusAnnotations(copy)` и `commitResult(copy)`. Повторный commit проходит через существующую защиту `manual` и не перезаписывает ручной текст. Не возвращаться до второго commit, только если запрос устарел/отменён.
- `fetchLyricsFromUrl`, ветка Genius: после успешного `accept(genius, "GENIUS URL")` извлечь `songId = extractGeniusSongId(body)`; если непустой — записать в `outResult.geniusSongId`, загрузить `fetchGeniusAnnotations(songId)`, присвоить и вызвать `bindGeniusAnnotations(outResult)`. Ошибка/пустые аннотации не делают функцию неуспешной. Для не-Genius (LRCLIB/обычный HTML/JSON) аннотации не грузить.
- `src/main.cpp`, `startEditorLyricsEmbed`: заменить условие `useFetched` на

```cpp
const bool useFetched =
    (g_editorFetchedResult.status == LyricsStatus::FoundSynced ||
     g_editorFetchedResult.status == LyricsStatus::FoundPlain) &&
    !g_editorFetchedDisplay.empty() &&
    text == g_editorFetchedDisplay;
```

После выбора `result` и до `setManualLyrics` выставить `result.manual = true` (уже есть); при переиспользовании сохраняются `geniusSongId` и `annotations`, а `setManualLyrics` → `saveToDiskCache` запишет sidecar. Если текст изменён — `parseRawLyrics(text, "MANUAL")` без аннотаций, `saveToDiskCache` удалит старый sidecar. Убедиться, что `startEditorUrlFetch` для plain заполняет `g_editorFetchedDisplay` (см. `processEditorJobs`: `g_editorFetchedDisplay = fetchedText`) — при необходимости исправить только эту ветку.

- [ ] **Step 4: Собрать и проверить**

```powershell
cmd /c "`"$vc`" >nul && `"$nj`" -C cmake-build-release JewelPlayer_tests JewelPlayer"
& 'C:\Program Files\JetBrains\CLion 2026.2.1\bin\cmake\win\x64\bin\ctest.exe' --test-dir cmake-build-release --output-on-failure
```

Ожидаемо: сборка успешна, `core` PASS. Ручная проверка сети — в Task 4 после UI (или временно: Genius-трек в `jewelflow.log`/кэше даёт `<hash>.annotations.json`).

---

### Task 4: Маркеры строк и стеклянная карточка пояснения

**Files:**
- Modify: `src/main.cpp` (состояние рядом с `g_lyricsInspectMode`; обработчик Escape; сброс состояния около `lyricsScrollPath`; plain-ветка отрисовки около `4208-4235`; карточка после fade-полос внутри блока `if (backAlpha > 0 ...)`)

**Interfaces:**
- Consumes: `LyricAnnotation`, `LyricsResult::annotations`, `lyricsSnapshot`, `lyr`, `syncedLyrics`, `lyricsLayout`, `row`, `origin`, `regionW`, `plateMin/plateMax`, `wp`, `boxW`, `boxH`, `contentTop`, `contentH`, `backAlpha`, `currentThemeAccent`, `scaleTier`, `IconButton(IconType::CloseWin)`, шрифты `g_fontUiSmallBold`, `g_fontArtistMedium`, `g_fontMain`.
- Produces: глобальное `static int g_annotationActiveLine = -1;`; маркеры/hover у аннотированных строк; окно `##GeniusAnnotationCard` с пояснениями.

- [ ] **Step 1: Добавить состояние и сброс**

- Рядом с `g_lyricsInspectMode` объявить `static int g_annotationActiveLine = -1;`.
- В существующем сбросе при смене `lyricsScrollPath`/`lyricsScrollStatus` (около строки 4077) сбрасывать `g_annotationActiveLine = -1`.
- В глобальном обработчике Escape (около строки 3826): если `g_lyricsInspectMode` и `g_annotationActiveLine >= 0` — сбросить только `g_annotationActiveLine` и съесть Esc; иначе существующая логика. При закрытии по `##CloseInspectBox` и при любом выключении `g_lyricsInspectMode` также сбрасывать `g_annotationActiveLine = -1`.
- В начале блока текста (после получения `lyr`): если `lyr.status == FoundSynced` или для активной строки нет ни одной аннотации с `lineStart >= 0 && lineStart <= line && lineEnd >= line`, сбросить `g_annotationActiveLine = -1`.

- [ ] **Step 2: Маркеры, hover и клик в plain-ветке**

В plain-цикле (`for (int i = first; i < end; ++i)`):

- Определить `const bool annotated = any annotation covers i` и собрать `std::vector<const LyricAnnotation*> lineAnns` (в порядке `lyr.annotations`).
- До отрисовки текста вычислить прямоугольник строки по центру: ширина `min(regionW - 8, max(row.text.x + 28, 80))`, высота `row.height`, `x = origin.x + (regionW - w) * 0.5f`, `y = origin.y + row.offset`. Если прямоугольник пересекается с областью карточки (вычисляется ниже до цикла) — не давать клику по строке сработать под карточкой.
- Через `PushID(i)`, `SetCursorScreenPos`, `InvisibleButton("##annLine", size)` получить `hovered`/`clicked`; сохранить текущую позицию курсора до цикла и восстановить её после цикла, затем как раньше выставить `SetCursorPosY(originY + lyricsLayout.offset(lines.size()))`.
- Для аннотированной строки рисовать скруглённую подложку (`AddRectFilled`, радиус как у строки) цветом акцента: база alpha `0.07f * backAlpha`, hover `0.15f * backAlpha`, активная `0.18f * backAlpha`; для неаннотированной — только лёгкий hover `0.05f * backAlpha` без маркера. Слева от текста (внутри прямоугольника) рисовать тонкую вертикальную акцентную полоску/точку для аннотированных строк.
- Если `clicked`: для аннотированной строки `g_annotationActiveLine = i`; для неаннотированной — `g_annotationActiveLine = -1`. Запомнить `annotationLineClickedThisFrame` (локальный bool текущего кадра до карточки), чтобы карточка не закрылась тем же кликом.
- Текст и линию заголовка рисовать поверх подложки как сейчас.

- [ ] **Step 3: Карточка пояснения**

После `EndChild()` и fade-полос, в том же блоке `if (backAlpha > 0 ...)`, если `!syncedLyrics && g_annotationActiveLine >= 0 && lyr.status == FoundPlain` и для активной строки есть аннотации:

- Собрать `activeAnns` (все, где `lineStart >= 0 && lineStart <= activeLine && lineEnd >= activeLine`); если пусто — сбросить активную строку.
- Геометрия: прямоугольник карточки внутри `plateMin/plateMax` с отступом 12 px. Ширина `min(360.0f, max(220.0f, (plateMax.x - plateMin.x) * 0.46f))`, но не больше ширины плашки минус 16; высота `min(plateMax.y - plateMin.y - 24.0f, 300.0f)` и не меньше 120 в пределах плашки. Позиция: справа внутри плашки (`plateMax.x - w - 12`), по вертикали `plateMin.y + 12`, с clamp по левому/нижнему краю плашки. Карточка не должна выходить за `plateMin/plateMax`.
- Окно: `SetNextWindowPos/Size`, `Begin("##GeniusAnnotationCard", nullptr, ImGuiWindowFlags_NoTitleBar | NoResize | NoMove | NoSavedSettings | NoCollapse | NoFocusOnAppearing | NoNav)`. Стиль через `PushStyleColor`: `WindowBg` тёмное стекло `ImVec4(0.05f, 0.06f, 0.085f, 0.94f * backAlpha)`, `Border` — акцент текущего трека с alpha ~0.45, `Text` светлый с `backAlpha`; `WindowRounding` 16, `WindowBorderSize` 1, `WindowPadding` 16; `Pop*` после End.
- Шапка: слева `g_fontUiSmallBold` акцентом «ПОЯСНЕНИЕ»; если у активных аннотаций есть `verified` — компактный бейдж `Verified` (скруглённая плашка, акцент/светлый текст); справа `IconButton("##CloseAnnotationCard", IconType::CloseWin, ImVec2(26, 26), false, accent, backAlpha)` — по клику `g_annotationActiveLine = -1`.
- Контент в `BeginChild("##AnnotationScroll", ImVec2(0, 0), false, ImGuiWindowFlags_NoBackground)` с вертикальной прокруткой: для каждой аннотации из `activeAnns` вывести фрагмент (мелкий `g_fontArtistMedium` или `g_fontUiSmallBold`, приглушённый акцент/серый, с `TextWrapped`), при `verified` — бейдж рядом с её блоком (или общий бейдж в шапке, если verified хотя бы у одной), затем текст пояснения `g_fontMain` с `PushTextWrapPos(0.0f)` и `TextUnformatted`; между аннотациями — тонкий разделитель/отступ с акцентом. Длинный текст прокручивается внутри child, карточка не меняет размер.
- Закрытие: если `ImGui::IsMouseClicked(ImGuiMouseButton_Left)` и `!ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)` и `!annotationLineClickedThisFrame` — `g_annotationActiveLine = -1`. Клик по строке (в plain-цикле) уже выбирает строку/закрывает; клик по крестику закрывает. В synced и при `backAlpha == 0` карточка не рисуется.

- [ ] **Step 4: Собрать Release, тесты и ручная проверка**

```powershell
cmd /c "`"$vc`" >nul && `"$nj`" -C cmake-build-release"
& 'C:\Program Files\JetBrains\CLion 2026.2.1\bin\cmake\win\x64\bin\ctest.exe' --test-dir cmake-build-release --output-on-failure
```

Ожидаемо: сборка успешна, `core` PASS. Ручная проверка:
- Genius-трек (авто-фолбэк): текст появляется сразу, затем появляются маркеры у аннотированных строк; клик открывает карточку с заголовком, `Verified` (если есть), фрагментом и текстом; клик по другой аннотированной строке меняет содержимое; крестик/клик вне/Esc закрывают карточку (Esc при открытой карточке не закрывает режим текста); длинное пояснение прокручивается, карточка не выходит за плашку и текст не сдвигается.
- Synced-трек: клики по строкам по-прежнему перематывают, карточки нет.
- Ручной редактор: вставить Genius-ссылку, дождаться текста, вшить неизменённый текст, открыть трек в плеере — аннотации есть и после перезапуска (sidecar); изменить текст и вшить — аннотаций нет, старый sidecar удалён.
- Переключение треков/закрытие режима текста сбрасывает карточку; при ошибке сети/пустых referents текст показывается без аннотаций и без падений.
- Корректный выход приложения (код 0) и `ctest` PASS.
