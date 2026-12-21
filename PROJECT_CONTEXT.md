# PROJECT_CONTEXT.md — JewelFlow Player

Служебный технический контекст для агентов, продолжающих разработку JewelFlow Player.
Документ составлен по истории разработки и актуальному состоянию рабочей копии на 2026-12-19.
Последний опубликованный релиз: `v1.4.3` (тег `v1.4.3`), remote git называется `main`.
Документ не является частью кода приложения и не должен влиять на сборку или поведение плеера.

Важно: в корне проекта лежат локальные секреты/пользовательские данные (`credentials.json`,
`ym_token.txt`, `ym_token.dat`, `playlist.txt`, `settings.cfg`, кэши, `library-index.sqlite`, `*.log`). Они
перечислены в `.gitignore`; не копировать их в исходники, отчёты, патчи и дистрибутив.

## Оглавление

1. [Общее описание проекта](#1-общее-описание-проекта)
2. [Карта исходного кода](#2-карта-исходного-кода)
3. [Графический движок и рендеринг](#3-графический-движок-и-рендеринг)
4. [Интерфейс и взаимодействие](#4-интерфейс-и-взаимодействие)
5. [Аудиодвижок](#5-аудиодвижок)
6. [Музыкальная библиотека](#6-музыкальная-библиотека)
7. [Онлайн-сервисы](#7-онлайн-сервисы)
8. [Взаимодействие C++ и Python](#8-взаимодействие-c-и-python)
9. [Производительность и оптимизация](#9-производительность-и-оптимизация)
10. [Сборка и распространение](#10-сборка-и-распространение)
11. [История важных технических решений](#11-история-важных-технических-решений)
12. [Предпочтения владельца проекта](#12-предпочтения-владельца-проекта)
13. [Текущее состояние разработки](#13-текущее-состояние-разработки)
14. [Планы дальнейшего развития](#14-планы-дальнейшего-развития)

---

## 1. Общее описание проекта

### Назначение и концепция

JewelFlow Player — нативный Windows-плеер локальной и онлайн-музыки с визуальной
метафорой музыкальной полки из 3D-коробок (как коробки с дисками/кассетами). Пользователь
видит полку и док-бар, перелистывает и перетаскивает обложки, воспроизводит треки,
ищет музыку в онлайн-сервисах, скачивает её в библиотеку, смотрит тексты песен/караоке
и пояснения Genius, редактирует метаданные и обложки.

Основные принципы продукта:

- красивый, спокойный «Calm Glass» интерфейс: матовые полупрозрачные панели, мягкие
  скругления, сдержанный акцент, без тяжёлых теней и визуального шума;
- быстрый запуск и минимальное потребление ресурсов в простое; сцена и UI не
  перерисовываются каждый кадр без причины;
- единый плеер для локальных файлов и трёх онлайн-источников: Яндекс Музыка, SoundCloud,
  VK Music;
- сохранение библиотеки, плейлистов, настроек и позиции между запусками;
- Windows-интеграция: SMTC (системная медиа-карточка), медиа-клавиши, иконка и имя
  приложения в системе.

### Текущая версия

- `CMakeLists.txt`: `project(JewelPlayer VERSION 1.4.3 LANGUAGES CXX C)`.
- Последний релиз на GitHub: **v1.4.3**, тег `v1.4.3`, URL:
  `https://github.com/alwanxiety/JewelFlow-Player/releases/tag/v1.4.3`.
- В `v1.4.3` вошла стабилизация v1.4.2: равномерная рулетка без перекоса текущего
  трека, полноценная shuffle-очередь с историей навигации, настоящий автоматический
  crossfade 700 мс с фоновой предзагрузкой, улучшенный подбор караоке LRCLIB по
  метаданным/версии/длительности, корректный эпицентр цветовой волны на видимой
  полке, единая навигация Next/Prev для дока, горячих клавиш и SMTC, очистка legacy
  и расширенные регрессионные тесты.
- В `v1.4.2` вошли: кнопки-стрелки перехода к началу/концу библиотеки у краёв окна
  и тумблер «Стрелки у краёв» в настройках (`edgeArrows` в `settings.cfg`),
  минималистичный ползунок библиотеки на линии полки с матовым размытым фоном,
  акцентными цветами, плавным появлением/скрытием и расширенной зоной появления,
  прокрутка полки к концу списка при запуске и блокировка кликов мини-караоке под
  ползунком.
- Предыдущий релиз `v1.4.1` включал стабилизацию после `v1.4.0`: защищённое DPAPI-хранение
  токена Яндекса и исправленный logout, POST `/auth` с generation, отмена/очистка загрузок
  VK Music и FFmpeg HLS remux, согласованная ошибка для сырого AAC, оптимизация и
  кооперативная отмена анализа нормализации с уплотнением кэша, исправление
  crossfade при паузе и своевременное скрытие бокового мини-караоке, регрессионные
  тесты CTest/Python.
- Предыдущий релиз `v1.4.0` (коммит `16ddf3b`) включал VK Music, мини-караоке,
  модульный рефакторинг и обновлённый UI; `v1.3.3` (`5550bcf`) — Calm Glass UI,
  настройки, анимации, Genius-пояснения и идентификация приложения.

### Технологический стек

- **C++20**, MSVC (Visual Studio 2022 BuildTools, инструменты MSVC 14.44), CMake ≥3.20,
  Ninja.
- **OpenGL 3.3 Core** — сцена, шейдеры, FBO, MSAA/FXAA.
- **GLFW 3.4** — окно, ввод, Win32 native access (`GLFW_EXPOSE_NATIVE_WIN32`).
- **GLM 1.0.1** — векторы/матрицы, проекции, UI-расчёты.
- **GLAD** (master) — загрузка OpenGL-функций.
- **Dear ImGui 1.90.4** — весь UI, включая кастомные виджеты и окна.
- **FreeType 2.13.3** — растровые шрифты через `imgui_freetype` (сборка с
  `IMGUI_ENABLE_FREETYPE`).
- **stb** (`stb_image`, `stb_vorbis`) — декодирование изображений/обложек и Ogg Vorbis.
- **miniaudio** (амальгамированный заголовок `src/miniaudio.h`) — аудио-движок,
  микширование, потоковое воспроизведение, fade/crossfade, onProcess-callback.
- **Windows Media Foundation** (`MediaFoundationDecoder.cpp`, `mfplat/mfreadwrite/mfuuid`,
  `windowscodecs`) — декодирование аудио/обложек; используется как кастомный backend
  miniaudio для файлов и для fallback-декодера.
- **Windows Runtime (C++/WinRT)** — `SmtcManager.cpp` для
  `Windows.Media.SystemMediaTransportControls` и обновления медиа-метаданных.
- **Windows Shell/COM** — `ISystemMediaTransportControlsInterop`, `IShellLinkW`,
  `IPropertyStore`, AppUserModelID, иконка окна, ярлык меню «Пуск».
- **WinHTTP/WinINet?** Локальный HTTP-мост вызывается из C++ через WinHTTP-хелпер
  (`httpGetLocalUtf8` в `YandexMusicManager.cpp`; заголовки/статус обрабатываются вручную).
- **Python 3.14** (`C:\Users\tezak\AppData\Local\Programs\Python\Python314\python.exe`) —
  локальный музыкальный мост и интеграции; Python-зависимости перечислены в
  `requirements.txt`.
- **Python-зависимости** (`requirements.txt`):
  `yandex-music==3.2.2`, `mutagen==1.48.1`, `requests==2.34.2`,
  `playwright==1.66.1`, `yt-dlp==2026.12.06`, `pycryptodomex==3.24.1`,
  `pyinstaller==6.22.3`. В `VKMusicTest` также фигурировали `sounddevice`,
  `imageio-ffmpeg`, `psutil` (нужны тестовому плееру VKMusicTest, в JewelFlow не
  подключены; см. примечание про `audio.py`/HLS).
- **SQLite** (`winsqlite3`) — `library-index.sqlite` в `LibraryLoader`.
- **Win32 API** — `OPENFILENAMEW`, `ShellExecuteW`, `CreateProcessW`/Job Object,
  `RegCreateKeyExW`, `GetAsyncKeyState`, DPI awareness, borderless window subclassing.

### Архитектура приложения

Монолитное native-приложение с одним главным циклом в `src/main.cpp`:

1. `main()` инициализирует COM, DPI, AppUserModelID/идентичность, GLFW-окно,
   OpenGL, ImGui, шрифты, `Renderer`, `AudioEngine`, `SmtcManager`,
   `YandexMusicManager` (запускает локальный Python-мост), загрузку плейлиста/настроек.
2. Главный цикл (`while (!glfwWindowShouldClose(window))`) обрабатывает ввод,
   фоновые задачи (загрузка треков, обложки, редактор, загрузки, онлайн-поиск),
   рендерит 3D-сцену через `Renderer` и рисует UI на Dear ImGui.
3. Аудиодвижок работает в реальном времени через callback miniaudio; C++ управляет
   звуком из главного потока.
4. Онлайн-функции вынесены в Python-мост `ym_bridge.py`/`ym_bridge.exe`
   (локальный HTTP на `127.0.0.1`, случайный порт, ключ в `ym_bridge.key`), который
   взаимодействует с Яндекс Музыкой, SoundCloud, VK Music и возвращает JSON.
5. Библиотека/метаданные/обложки кэшируются на диске; `LibraryLoader` читает
   локальные аудиофайлы в фоне и пишет SQLite-индекс.

Слои ответственности:

- `main.cpp` — orchestration, UI/UX, настройки, очередь воспроизведения, состояние
  приложения (монолитный, исторически выросший файл ~365 КБ);
- `Renderer.*` — только OpenGL-сцена/шейдеры/3D-боксы/тени/отражения/фон;
- `AudioEngine.*` — воспроизведение, DSP-enhance, нормализация, fade/crossfade,
  фоновый загрузчик файлов;
- `Metadata.*` — теги, обложки, акценты, fallback-обложка, загрузка текстур;
- `CoverFetcher.*`, `CoverTextureCache.*`, `LibraryLoader.*` — кэш обложек,
  фоновое декодирование/загрузка в VRAM, сканирование библиотеки;
- `LyricsFetcher.*`, `LyricsLayout.hpp` — получение/поиск/верстка текстов и караоке;
- `SmtcManager.*` — системная медиа-карточка и медиа-кнопки;
- `YandexMusicManager.*` — C++-клиент локального Python-моста и все онлайн-сервисы
  (историческое имя осталось, хотя теперь обслуживает SoundCloud/VK/Яндекс);
- `ym_bridge.py`, `soundcloud_*.py`, `vk_music/*` — Python-бизнес-логика;
- `EmbeddedRuntime.*` — распаковка встроенного runtime из exe в `%LOCALAPPDATA%`.

### Структура директорий (актуальная рабочая копия)

```text
C:\Users\tezak\CLionProjects\player\
├─ CMakeLists.txt              сборка JewelPlayer, helper-утилит, тестов, runtime-пакета
├─ requirements.txt             Python-зависимости для ym_bridge/PyInstaller
├─ ym_bridge.py                локальный HTTP-мост и логика Яндекс/SoundCloud + VK routes
├─ soundcloud_connection.py    маршруты загрузки SoundCloud (ByeDPI/Zapret/ручной proxy)
├─ soundcloud_downloader.py    yt-dlp обёртка для SoundCloud (native/HLS)
├─ soundcloud_zapret.py        взаимодействие с SoundCloudNetworkHelper.exe (UAC)
├─ ym_bridge.spec / build_bridge.bat  сборка PyInstaller-версии моста
├─ vk_music/                   Python-пакет VK (models/search/auth/client/library/audio/
│                              diagnostics/service)
├─ scripts/                    install-byedpi.ps1, install-zapret.ps1, pack-runtime.py
├─ third_party/                byedpi/ и zapret/ (бинарники, конфиги; часть игнорируется git)
├─ resources/                  jewelflow.ico, jewelflow.png, jewelflow.rc.in
├─ src/                        C++ исходники, miniaudio.h, шрифты/иконки/ресурсы
├─ tests/                      test_core.cpp, test_soundcloud_downloader.py,
│                              test_vk_core.py, vk_integration_check.py (исторические)
├─ docs/superpowers/           дизайн-документы и планы прошлых итераций
├─ cmake-build-release/        Release-сборка (игнорируется git)
├─ release/                    локальная папка распространения/данных (игнорируется)
├─ dist/                       результат PyInstaller (игнорируется git)
└─ README.md                   пользовательская документация/скриншоты
```

---

## 2. Карта исходного кода

> Номера строк ориентировочные: `main.cpp` активно меняется. Для навигации используйте
> имена функций и комментарии-разделители в файле.

### Таблица навигации

| Механика | Файл / функция |
|---|---|
| Точка входа, цикл, глобальный UI | `src/main.cpp` (`main` — только запуск), `src/Application.*` (`runApplication`, init, главный цикл, shutdown, глобальное состояние) |
| Аудио-воспроизведение | `src/AudioEngine.*` (`AudioEngine::init`, `finishFile`, `setVolume`, `processAudio`) |
| Нормализация громкости | `AudioEngine.cpp::analyzeTrackNormalizationGain`, `VKService` (анализ скачанных VK), `AudioEngine::precomputeNormalizationGainAsync` |
| DSP-улучшение звука | `AudioEngine.cpp::initDSP/resetDSP/processAudio` (HP/HS biquad + soft limiter) |
| Загрузка локальных файлов в библиотеку | `src/LibraryController.*` (`enqueueTrackForLoad`, `queuePlaylistFromDisk`, `pollLibraryLoader`); `src/LibraryLoader.*` |
| Метаданные/обложки/акценты | `src/Metadata.*` (`MetadataParser::parse`, `prepareCoverFromFile`, `uploadPreparedCover`, `createFallbackCover`, `fallbackAccent`) |
| Кэш обложек/фоновое декодирование | `src/CoverFetcher.*`, `src/CoverTextureCache.*` |
| Поиск текста/лирики | `src/LyricsFetcher.*`, `src/LyricsLayout.hpp`; `src/PlaybackController.cpp` (`triggerAutoLyricsForTrack`), `src/ui/LyricsUI.*` (отрисовка) |
| 3D-сцена/сцена полки | `src/Renderer.*` (`Renderer::init/renderShelf/resize/shutdown/pickTrack`) |
| Шейдеры/тени/отражения/FXAA | `src/Renderer.cpp` (`kBgVS/FS`, `kCaseVS/FS`, `kShadowVS/FS`, `kFxaaVS/FS`) |
| SMTC/медиа-клавиши | `src/SmtcManager.*`, `src/PlaybackController.*` (`syncSmtcPlaybackState`, `processMediaActions`) |
| Настройки/плейлист | `src/Application.cpp` (`saveSettingsToDisk`, `loadSettingsFromDisk`, `getSavedSettingsPath`), `src/LibraryController.cpp` (`savePlaylistToDisk`, `getSavedPlaylistPath`) |
| Онлайн-поиск/скачивание | `src/ui/SearchUI.*` (`resetYandexSearch`, `submitYandexSearch`, топбар, результаты), `src/LibraryController.cpp` (`processDownloads`, `pollLibraryLoader`) + `YandexMusicManager.*` + `ym_bridge.py` |
| VK Music | `src/ui/SettingsUI.cpp` (inline-аккаунты), `src/Application.cpp` (модальные окна), `src/YandexMusicManager.*`, `ym_bridge.py` (`/vk/*`), `vk_music/*` |
| Экран настроек | `src/ui/SettingsUI.*` (`drawSettingsScreen`) |
| Inline-аккаунты в настройках | `src/ui/SettingsUI.cpp` (`category("Аккаунты")`, `accountRow` / inline controls) |
| Редактор трека/теги | `src/ui/MetadataEditorUI.*` (состояние/фоновые операции), `src/Application.cpp` (модальное окно редактора); `YandexMusicManager::tagLocalFileAsync`; `ym_bridge.py::/tag` |
| Genius-пояснения | `src/ui/LyricsUI.cpp` (`g_annotation*`, карточка `Пояснение`), `LyricsFetcher.cpp` |
| Frosted Glass/UI-стили | `src/ui/UIComponents.*` (`CalmGlass*`, `GlassOverlaySurface`, `SettingsGlassSurface`, `DrawFrostedBackdrop*`, `ScreenBlur`) |
| Иконка/идентичность Windows | `resources/jewelflow.rc.in`, `resources/jewelflow.ico`, `src/Application.cpp` (`registerJewelFlowAppIdentity`/`ensureJewelFlowStartMenuShortcut`/`applyJewelFlowWindowIdentity`) |
| Встроенный runtime | `src/EmbeddedRuntime.*`, `scripts/pack-runtime.py`, `CMakeLists.txt` |
| Профилировщик F3 | `src/RenderProfiler.hpp`, `src/Application.cpp` (`renderDebugOverlay`) |

### `src/main.cpp` и модули приложения

После структурного разбиения `src/main.cpp` содержит только точку входа
`main()` → `runApplication()`. Остальной код разнесён по модулям без изменения
поведения, порядка отрисовки и форматов данных.

- **`src/Application.hpp/.cpp`** — `runApplication()`: инициализация GLFW/OpenGL/
  ImGui/аудио/рендерера, загрузка шрифтов, Windows identity/DPI/иконка, callbacks
  drop/scroll/framebuffer, главный цикл, тайминги и FPS-режимы (`Paused=4`,
  `Standard=30`, `Panel=60`, `Active=120`), debug overlay F3, обработка fileDialog,
  hotkeys, контекстное меню трека, модальное окно редактора метаданных, toast-уведомления,
  shutdown. Здесь же пока остаются определения общего состояния (глобалы из
  `ApplicationState.hpp`), настройки `saveSettingsToDisk`/`loadSettingsFromDisk`/
  `getSavedSettingsPath`, буфер обмена, `renderDebugOverlay`, `dropCallback`/
  `scrollCallback`, `focusTrackOnShelf`, `formatTime`, `truncateUtf8` и локальная
  логика сцены/полки (hover, scroll, removal state machine, рулетка), поскольку она
  тесно связана с локальными переменными главного цикла.
- **`src/ApplicationState.hpp`** — общие перечисления и структуры (`SearchSource`,
  `PendingPlayback`, `FileDialog`, `DownloadArrival`, `RouletteState`) и extern-
  объявления общих глобалов/шрифтов/`showNotice`.
- **`src/ui/UIComponents.hpp/.cpp`** — Calm Glass и общие UI-примитивы:
  `CalmGlassSurface/Border`, `GlassOverlaySurface`, `SettingsGlassSurface`,
  `MatteSurface`, `CalmGlassField`, `DrawFrostedBackdrop*`, `DrawPanelDepth`,
  `DrawWindowMaterial`, `ScreenBlur`, `IconButton`,
  `AnimatedToggle`, `CustomScrubber`, `showItemTooltip`, `drawTriangle`,
  `DrawSearchSourceToggle`, `DrawAccountStatusLine`, `AccountStatusColor`,
  `RoundedMenuItem`.
- **`src/ui/PlayerUI.hpp/.cpp`** — `drawPlayerDock`, `drawUnderBoxHoverPopup`,
  `drawTopLeftPills`, `drawWindowControls`, `drawEmptyHint`, `drawHotkeysDialog`.
- **`src/ui/SearchUI.hpp/.cpp`** — `drawSearchUI` (топбар `TopBarClean`, `+ Файлы`,
  `+ Папка`, поиск, переключатель источника, счётчик), выпадающая панель результатов,
  строки скачивания/прогресс/отмена, полоса появления скачанных треков,
  `resetYandexSearch`, `submitYandexSearch`, `g_yandexThumbnails`.
- **`src/ui/SettingsUI.hpp/.cpp`** — `drawSettingsScreen`: секции «Интерфейс»,
  «Графика», «Звук», «Аккаунты», inline-управление VK/Яндекс, выбор AA.
- **`src/ui/LyricsUI.hpp/.cpp`** — `drawLyricsInspectUI`: обратная сторона бокса,
  synced/plain лирика, karaoke-подсветка/скролл, Genius-пояснения и карточка
  `Пояснение`, глобалы `g_annotation*`/`g_inspect*`.
- **`src/ui/MetadataEditorUI.hpp/.cpp`** — состояние редактора метаданных и фоновые
  операции: `openTrackEditor`, `saveEditorTrackNames`, `serializeLyricsLrc`,
  `loadEditorCoverPreview`, `startEditorCoverEmbed`, `startEditorLyricsEmbed`,
  `startEditorUrlFetch`, `chooseEditorImageFile`, `chooseVkSessionFile`,
  `processEditorJobs`, `stopPlaybackForEditorTagging`. Само модальное окно редактора
  осталось в `Application.cpp` (завязано на локальные переменные главного цикла).
- **`src/LibraryController.hpp/.cpp`** — библиотека и загрузка: `getExeDir`,
  `getSavedPlaylistPath`, `savePlaylistToDisk`, `queuePlaylistFromDisk`,
  `addPathOrDirectory`, `normalizedTrackPath`, `indexTrack`, `reindexPlaylist`,
  `appendTrack`, `invalidateTrackBadge`, `updateTrackAccent`, `BadgeRasterWorker`,
  `trimBadgeCache`, `ensureVisibleTextures`, `applyFetchedCover`, `enqueueTrackForLoad`,
  `pollLibraryLoader`, `rebuildVisibleIndicesIfNeeded`, `applyDownloadedMetadata`,
  `processDownloads`, `openFileDialog`, `openFolderDialog`.
- **`src/PlaybackController.hpp/.cpp`** — `triggerAutoLyricsForTrack`,
  `requestTrackPlayback`, `stopPlayback`, `togglePlayback`, `applyPendingPlayback`,
  `startRandomRoulette`, `playbackNavigationIndex`, `getNavigationList`,
  `getNextTrackIndex`, `getPrevTrackIndex`, `navigateNextTrack`, `navigatePrevTrack`,
  `notifyPlaybackLibraryChanged`, `notifyPlaybackNavigationChanged`,
  `syncPlaybackNavigationState`, `updateCrossfadePreload`, `processMediaActions`,
  `checkTrackEndAndAdvance`, `syncSmtcPlaybackState`, `getRng`.
  Чистая логика выбора/очередей — в `src/PlaybackLogic.hpp`.
- **`src/main.cpp`** — только `main()` с вызовом `runApplication()`.

Общие глобальные переменные (плейлист, индексы, кэш текстур, состояние поиска,
шрифты и т.п.) по-прежнему определены в `Application.cpp` и доступны другим
модулям через `extern`-объявления в заголовках. Это сознательный компромисс ради
безопасного механического переноса без изменения времени жизни и порядка
инициализации.

### `src/AudioEngine.hpp/.cpp`

- Класс `AudioEngine`: публичные `init()`, `requestFile`, `preloadFile`,
  `isFilePreloaded`, `cancelPreloadedFile`, `finishFile(startPaused,useCrossfade)`,
  `cancelPendingFile`, `fileLoaderIdle`, `pause/resume/togglePlayPause/stop`,
  `update`, `seekTo/seekBySeconds`, `setVolume/toggleMute`, getters,
  `setLoopMode/getLoopMode`, `setCrossfadeEnabled/isCrossfadeEnabled`,
  `isFadeEndTriggered/triggerFadeEnd/resetFadeEnd`,
  `setAudioEnhanceEnabled/isAudioEnhanceEnabled`,
  `setVolumeNormalizationEnabled/isVolumeNormalizationEnabled`,
  `precomputeNormalizationGainAsync` (объявление в `.hpp`).
- Внутри: `ma_engine*`, `ma_sound *m_sound, *m_fadingSound`, состояние, loader-thread
  (`m_loader`/`loadWorker`/`prepareFile`/`PreparedTrack`), `retireSound`, `clearPlayback`.
- DSP: `ChannelDSP m_dspChannels[2]`, HP Butterworth fc=5200 Гц, high-shelf fc=10000 Гц
  +2.4 дБ, harmonic exciter, soft limiter threshold 0.94; `onAudioProcessCallback`.
- Нормализация: `m_soundNormGain`, `m_fadingSoundNormGain`, `effectiveVolume`,
  `applyVolumeToSounds`, `analyzeTrackNormalizationGain` (static в `.cpp`), кэш,
  `NormalizationCache` (см. раздел 5).
- `finishFile` применяет gain к `ma_sound_set_volume(sound, effectiveVolume(gain))`;
  при кроссфейде сохраняет gain уходящего звука; `seekTo`/`setVolume`/`toggleMute`
  используют `effectiveVolume`; `clearPlayback`/`cleanupFadingSound`/`update`
  сбрасывают gain.
- `setVolume`: clamp 0..1, снимает mute при >0, `applyVolumeToSounds()`.
- `processAudio` теперь только enhance/DSP-ветка (если improve выключен — быстрый выход).

### `src/Metadata.hpp/.cpp` и `src/Cover*.cpp`

- `TrackData` (поля: `widePath`, `filePath`, `title`, `artist`, `album`,
  `formatBadge`, `embeddedLyrics`, `hasEmbeddedLyrics`, `searchKeyLower`,
  `coverImagePath`, `accentColor`, `badgeTex`, `hasRealCover`).
- `PreparedCover {vector<unsigned char> pixels; int width,height; optional<vec3> accent;
  int sourceWidth, sourceHeight;}`.
- `MetadataParser::parse(path,index,resolveCover)`: читает теги/embedded cover,
  обложку через WIC/MediaFoundation/stb; `prepareCoverFromFile`, `uploadPreparedCover`,
  `uploadTextureFromMemory`, `createFallbackCoverTexture(accent)`, `fallbackAccent(index)`
  (5 цветов: pink/blue/green/orange/purple); `createFallbackCover` — текущая fallback
  обложка «диск в коробке» (см. раздел 13/историю).
- `MetadataParser::{wideToUtf8,utf8ToWide,cleanup,toLowerWide,...}` — утилиты.
- `CoverFetcher`: фоновая загрузка обложек из сети/кэша `covers_cache`, запросы по
  artist/title, кэширование файлов, возврат `CoverResult`; `applyFetchedCover` в main
  обновляет акцент/текстуру.
- `CoverTextureCache`: асинхронный decode worker, лимит `kMaxDecodedCovers=4`,
  очередь `kDecodedQueueBudget=4 МБ`, `kMaxUploadsPerFrame=1`, лимит кэша 128,
  placeholders по 5 fallback-цветам; методы `init/update/textureFor/accentFor/sourceSize/
  invalidate/run/shutdown`.

### `src/Renderer.*`

- `class Renderer`: `init/resize/shutdown/renderShelf/pickTrack/getBoxTopScreenPos/
  getBoxBottomScreenPos`, настройки `setAAMode`, `setReflectionsEnabled`,
  `setParallaxEnabled`, `setThemeProgress`, `updateParallax`, `ShelfRemoval` pose.
- Шейдеры: `kBgVS/kBgFS` (градиентный фон от акцента, переходы темы/акцента),
  `kCaseVS/kCaseFS` (3D-коробка, instancing/shelf batch, cover textures, floor reflection,
  shadow/depth, highlight/accent), `kShadowVS/kShadowFS` (instanced тени),
  `kFxaaVS/kFxaaFS`; FBO `m_sceneFBO` для FXAA; VAO/VBO/EBO для фона, коробки, теней,
  отражений, бейджей.
- Инстансинг: единый батч коробок (`glDrawElementsInstanced`), до 32 теней в батче
  (`kShadowBatchSize=32`), `glDrawArraysInstanced` для служебных квадов.
- Реализация 3D-сцены и ограничения: см. раздел 3.

### Остальные файлы

- `src/EmbeddedRuntime.*` — `prepareEmbeddedRuntime()`, `embeddedRuntimeFileHash(name)`;
  RCDATA 501/10, формат `hex(id)[24] + записи (nameSize uint16, dataSize uint32, name,
  data)`, id = sha256(payload)[:24] hex, распаковка в
  `%LOCALAPPDATA%\JewelFlow\runtime\<id>`, `extract`/`MoveFileExW` (при занятом файле
  сверка `matches`), `validRelativeName`.
- `src/SmtcManager.*` — `init(hwnd)` через `ISystemMediaTransportControlsInterop::GetForWindow`,
  `updateTrack(title,artist,album,coverPath)`, `updatePlaybackState(bool)`,
  `pollAction/postAction` (`MediaAction`), `handleWindowMessage`; WinRT-обновление
  Thumbnail (потоковая загрузка обложки), кнопки Prev/Play/Pause/Next/Stop, также
  taskbar thumb buttons. Не задаёт AppUserModelID сам — это делает `main.cpp`.
- `src/MediaFoundationDecoder.*` — vtable `g_mediaFoundationDecoder` для miniaudio
  (`ma_decoding_backend_vtable`), декодирование через Media Foundation.
- `src/LibraryLoader.*` — `LibraryLoader` (jthread worker), `addFile`, `scan`,
  `takeScannedPaths`, `takeParsedTracks`; `ParsedTrack{path, optional<TrackData>}`;
  `PlaylistWriter` (jthread, сохранение `playlist.txt`); SQLite `library-index.sqlite`
  в exeDir, таблица `tracks_v1(path,modified,size,title,artist,album,format,lyrics,cover)`
  `WITHOUT ROWID`.
- `src/LyricsFetcher.*` — модель `LyricLine`, `LyricAnnotation`, `LyricsResult`,
  статусы (`Loading/FoundSynced/FoundPlain/NotFound...`), сетевые источники
  LRCLIB (synced/plain), Genius annotations, кэши (`lyrics_cache`), асинхронные
  запросы; `LyricsMatch.hpp` — оценка кандидатов LRCLIB по исполнителю, названию,
  длительности и версии (Original/Remix/Slowed/Sped Up/Nightcore/Live/Acoustic/
  Instrumental/Radio Edit/Cover); `LyricsLayout.hpp` — перенос/отрисовка (см. раздел 4).
- `src/Logger.hpp` — `AppLog`, лог в `jewelflow.log`; не логировать cookies/токены.
- `src/RenderProfiler.hpp` — профайлер/F3-оверлей (`RenderProfiler`, `RenderStage`).
- `src/Animation.hpp` — `smoothStep`, `smootherStep`, `follow`, `followWeight`,
  `advance` и др. для анимаций.
- `src/TextUtils.hpp` — общие `trimCopy`, `urlEncodeUtf8`, `appendUtf8Codepoint`,
  `isEscapedAt` (вынесены из дублирующих копий).
- `vk_music/` — перенесённая бизнес-логика VKMusicTest (см. раздел 7).
- `soundcloud_*.py`, `ym_bridge.py` — Python-мост (см. раздел 8).

---

## 3. Графический движок и рендеринг

### Общая архитектура OpenGL-рендеринга

- Контекст OpenGL 3.3 Core создаётся GLFW; окно изначально `GLFW_DECORATED=false`
  (кастомная безрамочная рамка), `GLFW_VISIBLE=false`, размер 1380×800; применение
  DPI awareness Per-Monitor V2 и `DwmSetWindowAttribute` для Windows 11-скруглений
  делается через `applyWindows11FrameStyle(hwnd)` и subclass `CustomBorderlessWndProc`.
- `Renderer` владеет шейдерами, VAO/VBO/EBO, FBO `m_sceneFBO`, состояниями и
  профилями. Сцена рисуется в `renderShelf(...)`; фон — полноэкранный шейдер
  `kBgVS/kBgFS` (градиент от акцента, glow, переходы `uPrevAccent`/`uTransitionProg`,
  `uOrigin`, `uAspect`, `uGlowCenter`, `uThemeProgress`).
- После сцены/UI экран может проходить через FXAA: если включён FXAA, сцена/интерфейс
  рендерятся в `m_sceneFBO` и затем полноэкранный `kFxaaFS`; при 2x MSAA используется
  multisampled контекст/шейдерный путь; при `Off` — прямой рендер. Режим меняется в
  настройках (`AAMode`).
- Рендер-цикл в `main.cpp`: при `renderer.renderShelf` передаются плейлист, размеры,
  видимые индексы, hover-веса, scroll, selected/active индексы, roulette-highlight,
  `discFlightProgress`, `inspectProgress`, `inspectFrontFlip`, `pulseTime`,
  dock-размеры, drag/remove state и т.д.

### Музыкальные коробки (3D-кейсы)

- Каждый трек — 3D-коробка с обложкой на передней стороне, боковинами/задником;
  геометрия собрана в vertex/index буферах `m_boxVBO/m_boxEBO`, 30 индексов для
  лицевой/боковой части и дополнительная задняя грань (36 индексов при `includeBackFace`)
  для разворота «текст песни» (inspect mode).
- Геометрия и трансформации (`baseCenter`, `xPos`, `curY`, `baseM`, вращение yaw 45°→0,
  `shelfLift`, hover/selected подъём, scroll и т.д.) вычисляются в `Renderer.cpp`;
  коробки стоят под углом 45° на полке, при выборе/воспроизведении поднимаются/летят.
- **Инстансинг**: массовая отрисовка полки идёт одним instanced draw call
  (`glDrawElementsInstanced`) с массивами `uShelfModels`, `uShelfStyles`, `uShelfSlots`,
  `uShelfBatch`; для одиночных/специальных кейсов используется обычный путь
  (`glDrawElements`, `drawSingleCase`). В шейдере `vCaseInstance = uShelfBatch ?
  gl_InstanceID : -1`, от этого зависит выбор `uModel`/`uShelfModels`,
  `uTex`/`shelfCover`, `shelfBadge`, `shelfReflection`.
- Текстура обложки (и fallback-заглушка) берётся из `CoverTextureCache`; передаётся
  как GL-текстура с mipmap/анизотропией (`applyCoverTextureParams`); для батча
  используются texture/atlas-механизмы шейдера (`shelfCover`/`shelfBadge`).
- Анимация запуска трека: 3D-бокс летит от полки к центру дока, плавно
  разворачивается к зрителю (45°→0°), уменьшается и растворяется. В текущей
  реализации: `landing` = центр экрана по X и вертикальный центр дока; мягкая дуга
  вверх `arc=4*t*(1-t)`, `screen.y -= 20*arc`; `shrinkT=smoothstep(0.10,0.88,ease)`;
  `curScale=mix(1, dockScale*0.55, shrinkT) * (1+0.035*sin(pi*t))`;
  `bank=-5*sin(pi*t)*(1-0.35*ease)`; alpha `1-smoothstep(0.44,0.90,ease)`.
  Никаких вспышек/bloom/волн в доке. Обложка в доке рисуется сразу, с быстрым
  fade-in начала (`smoothstep(0.0, 0.24, discFlightProgress)`), без пустого слота.
- Разворот задней стороной (режим караоке/текста): `inspectProgress/inspectFrontFlip`
  двигают бокс, показывают заднюю поверхность с текстом (`##BackOfBoxLyricsSurface`);
  в шейдере `includeBackFace`/задняя грань.

### Освещение, материалы, тени, отражения

- Материал коробки/обложки: сочетание цвета обложки, accent-цвета трека
  (`caseAccent`), highlight, мякгое освещение/блики в шейдере; цвета UI/фона
  вычисляются из динамического акцента (текущий/предыдущий акцент с переходом).
- **Тени**: instanced-батч до 32 (`kShadowBatchSize`), шейдер `kShadowVS/kShadowFS`,
  матрицы `uModel[gl_InstanceID]`/`uStyle[gl_InstanceID]`, `uShadowOpacity`; тени
  нейтральные, без тяжёлых размытий; за пределами экрана/дальних слотов
  отсекаются (`minCullX`/`maxCullX`/`halfW` etc.). Оптимизация: тени рисуются
  одним instanced draw; нельзя ломать батч/лимиты без замеров.
- **Отражения**: пол под полкой с `reflVAO/reflVBO/reflEBO`, шейдер `kCaseFS` с
  `reflUV/lod/shelfReflection`; отражение строится отражённой текстурой/матрицей,
  `uReflectionsEnabled`; отражение обложек и коробок; отключается настройкой
  «Отражения под боксами».
- Floor reflection использует LOD/выборку текстур; нельзя добавлять лишние
  полноэкранные проходы/копии без необходимости.

### Сглаживание и постобработка

- Доступны `2x MSAA`, `FXAA`, `Выкл.` (`AAMode::MSAA/FXAA/Off`); выбор хранится в
  `settings.cfg` (`aa`), применяется через `renderer.setAAMode`, сбрасывает кэш
  `g_screenBlur.reusable`. FXAA — шейдер `kFxaaVS/kFxaaFS` на `m_sceneFBO`;
  MSAA — через мультисэмплированный FBO/контекст (не ломать переключение/размеры
  framebuffer). При изменении AA кэш blur и backbuffer-состояния сбрасываются.

### Камера, параллакс, кадр

- Перспективная камера (`glm::perspective`, `lookAt`) формируется в `Renderer`;
  позиция/углы зависят от размера окна (`resize`), hover/scroll, `inspect`-разворота,
  `discFlightProgress`.
- Параллакс: `Renderer::updateParallax(normMouseX, normMouseY, dt, active)`;
  `setParallaxEnabled`; плавное следование камеры/объектов за курсором; настройка
  «Параллакс камеры», описание «Слегка сдвигает сцену вслед за курсором.».
  Параллакс можно отключить; при отключении/неактивном окне не тратить CPU.
- `RenderProfiler` (F3): замеряет стадии рендера/сцены/интерфейса, количество
  draw call/вершин, память framebuffer/кэшей; `renderDebugOverlay` рисует F3-панель.

### Ограничения и оптимизации, которые нельзя нарушать

- Один инстансный draw call для всех коробок полки; не заменять на per-track draw
  calls без крайней необходимости.
- Тени — батч до 32, отсечение за пределами экрана/вьюпорта; не включать тени для
  скрытых/далёких слотов.
- `CoverTextureCache`: максимум 4 декодированных обложки в очереди, бюджет 4 МБ,
  загрузка в VRAM не более 1 текстуры за кадр, кэш до 128 записей; тяжёлое
  декодирование — в фоновом worker-потоке, не в главном.
- Не перерисовывать сцену без необходимости: кэшировать стабильный кадр
  (`g_screenBlur.reusable`, fast-path), не делать постоянный `glReadPixels`/blur
  каждый кадр; `ScreenBlur.capture`/`present` только по требованию (настройки, blur
  сцены/модалок/меню), иначе теряется производительность.
- Не вызывать синхронные сетевые/дисковые операции в главном потоке; не плодить
  потоки на каждый кадр (использовать существующие loader/search/async worker).
- FBO/текстуры освобождать в `shutdown`/`destroy`; буферы не пересоздавать при
  каждом resize без нужды; учитывать `io.DisplayFramebufferScale` в blur-UV.
- Сцена должна корректно работать при DPI 125/150%, resize, сворачивании и
  неактивном окне (см. раздел 9).

---

## 4. Интерфейс и взаимодействие

### Dear ImGui и кастомные элементы

Весь UI построен на Dear ImGui 1.90.4 (OpenGL3+GLFW backends, FreeType-растеризация).
Окна в основном без системных декораций; взаимодействие с ОС (перетаскивание/рамка)
реализовано через `CustomBorderlessWndProc`/`applyWindows11FrameStyle`. Глобальный стиль:
`WindowRounding=20`, `FrameRounding=12`, `GrabRounding=9`, `PopupRounding=18`,
`PopupBorderSize=1`, `WindowBorderSize=1`, `ItemSpacing=(8,6)`, `WindowPadding=(0,0)`.

Ключевые кастомные элементы и вспомогательные функции в `main.cpp`:

- `IconButton` — векторные/кастомные иконки (шестерёнка, поиск, play/pause, next/prev,
  shuffle, mute, close, lyrics и т.д.), состояния hover/press/active, zoom/отзывчивость;
- `AnimatedToggle` — переключатель с плавным анимированным бегунком, цветами
  `ToggleTrackColor`/`kToggleThumbColor`, отдельным учётом темы/прозрачности;
- `CustomScrubber` — прогресс-бар воспроизведения с drag/seekOnRelease, hover-анимацией;
- `RoundedMenuItem`, контекстные меню с frosted-фоном;
- `DrawSearchSourceToggle` — сегментный переключатель источников
  `Local | Яндекс | SoundCloud | VK` (4 сегмента по `kSearchSegmentWidth=82`,
  `kSearchToggleWidth = 328`), с анимированным бегунком и подписями;
- `showItemTooltip` — фиксированное позиционирование около кнопки (центр по кнопке,
  сверху/снизу с учётом viewport, gap 12, edge 8), задержка 0.12 с, fade 0.18 с,
  кастомный frosted-фон (`DrawFrostedBackdropSurface`, `CalmGlassSurface` light/modal,
  alpha 0.88, нейтральная рамка), перенос/центрирование многострочного текста;
- `AccountStatusColor` / `DrawAccountStatusLine` — цветная точка + текст статуса
  (зелёный = подключён, янтарный = подключение/ожидание, красный = не подключён);
- `DrawFrostedBackdropSurface`/`DrawFrostedBackdrop` — матовое стекло: размытый
  захваченный кадр (`ScreenBlur`) + полупрозрачная тонировка + рамка. Используется
  в поисковой панели/результатах, контекстных меню, тултипах, настройках, доке/панелях;
- `DrawWindowMaterial`/`DrawPanelDepth` — тонкие рамки/глубина панелей;
  тяжёлых теней и градиентов у панелей нет.

### Цвета, палитра и темы

- **Calm Glass** — базовый визуальный язык: матовые поверхности, мягкие скругления,
  тонкие границы, низкий контраст фонов, аккуратные акценты.
- `CalmGlassSurface(light, opacity=1, modal=false)`:
  тёмная база `(0.055,0.063,0.094)` c alpha 0.38 (modal 0.74), светлая
  `(0.961,0.965,0.973)` c alpha 0.40 (modal 0.70), `ImLerp` по `light`.
- `CalmGlassBorder(light, opacity)` — белая/тёмная тонкая рамка (alpha 0.08).
- `GlassOverlaySurface(light, accent)` — тонировка меню/результатов/тултипов:
  `accent*0.05 + (0.06,0.07,0.09)` (dark) / `accent*0.05 + (0.82,0.83,0.85)` (light),
  alpha 0.80. Ранее коэффициент акцента был 0.10; по просьбе владельца снижен до 0.05.
- `SettingsGlassSurface(light, accent)` — фон настроек: нейтральный серый
  `(0.082 + accent*0.015)` (dark) / `(0.865 + accent*0.015)` (light), alpha 0.90;
  по истории: сначала был слишком прозрачным/синеватым, затем нейтральным серым с
  «едва заметным» акцентом, позже тёмная тема поднята до alpha 0.95 (светлая 0.90).
- `MatteSurface`, `CalmGlassField` — плотные/полупрозрачные поля ввода и второстепенные
  подложки.
- Светлая/тёмная темы переключаются в настройках (`g_lightTheme`), прогресс перехода
  `themeEase` сглаживает цвета/материалы; динамический акцент трека/сцены
  `currentThemeAccent`/`topBarAcc`/`dockAccent` подмешивается в кнопки/панели/док.
- Цветовые акценты сервисов: VK Music — синий (`~0.23,0.50,0.95`), Яндекс Музыка —
  красно-оранжевый (`~0.98,0.27,0.12`), в шапке inline/модальных элементов.
- Fallback-палитра обложек: 5 оттенков серого `fallbackAccent(index)`:
  `{0.36,0.37,0.39}`, `{0.44,0.45,0.47}`, `{0.52,0.53,0.55}`,
  `{0.60,0.61,0.63}`, `{0.68,0.69,0.71}`.

### Шрифты, масштабирование, DPI

- Шрифты загружаются в `main.cpp` через `addFont(path,size,glyphRanges.Data)`:
  Segoe UI Semibold (`seguisb.ttf`) — основной/средний, Segoe UI Bold (`segoeuib.ttf`) —
  жирный; к основному шрифту подмешивается Segoe UI Symbol для музыкальных нот
  (U+2660–266F). `uiFontConfig.RasterizerDensity=1.0`, `FontBuilderFlags=0` —
  нативная растеризация 1:1 (не менять без пересмотра чёткости текста).
- Базовые/средние/крупные наборы (`scaleTier`):
  `g_fontMain=16`, `g_fontMainBold=16`, `g_fontUiSmallBold=14`, `g_fontUiBadge=13`,
  `g_fontTitleBold=23`, `g_fontArtistMedium=17`,
  `g_fontMainMed=19`, `g_fontTitleMed=28`, `g_fontArtistMed=20`,
  `g_fontMainLarge=22`, `g_fontTitleLarge=34`, `g_fontArtistLarge=24`;
  лирика: `g_fontLyricsRegular=24`, `Med=29`, `Large=35` (+Bold-варианты);
  активные караоке-шрифты: `g_fontLyricsActiveRegular=30`/Bold, `Med=37`/Bold,
  `Large=45`/Bold (отдельные заранее запечённые шрифты, не масштабирование базового).
- `scaleTier` выбирается от размера окна/DPI (0/1/2); шрифты UI переключаются по
  `scaleTier` и `g_boldInterfaceFont`; в настройках/модалках используются
  `g_fontSettingsBold`/`g_fontMainMed`/`g_fontTitleLarge`/`g_fontTitleBold`.
- Включён Per-Monitor V2 DPI awareness; GLFW создает окно 1380×800; масштабы UI
  подстраиваются по `glfwGetFramebufferSize`/`DisplaySize`.

### Анимации

- `src/Animation.hpp`: `smoothStep`, `smootherStep`, `follow`, `followWeight`,
  `advance`; большинство UI-переходов (hover, toggle, dropdown, seek) следуют
  экспоненциально/через вес, а не мгновенно.
- Настройки: полноэкранная анимация раскрытия от шестерёнки/островка (`reveal` через
  `Animation::smoothStep(g_settingsAnimProgress)`, `surfaceAlpha` и `contentAlpha`
  отдельно); `drawSettingsScreen` находится на переднем плане, фон — frosted blur.
- Переключатель источника имеет анимированный thumb; dropdown результатов —
  `dropdownFrom/Target` + высота; `geometry` губки/трека; `discFlightProgress`
  (см. раздел 3); hover-подсветки строк/кнопок; появление/скрытие карточки Genius.
- Карточка Genius (`g_annotationCardAnim`) плавно появляется/исчезает; рисуется в
  foreground drawlist, не перехватывает лишний ввод; крестик удалён, закрытие через
  смену активной строки/клик/Esc.

### Управление мышью/клавиатурой

- Локальное/онлайн-поиск: поле ввода в верхнем островке (`Enter` запускает),
  контекстное меню (вставить/очистить), Ctrl+V в активном поле; переключение источника
  кликом по сегментам.
- Полка: колесо мыши (`scrollCallback`), hover/выбор 3D-боксов (`Renderer::pickTrack`),
  click/drag/двойной клик, удаление перетаскиванием за пределы/в зону удаления
  (`ShelfRemoval`), стрелки/пробел и др. медиа-клавиши.
- Клавиши (см. диалог «Горячие клавиши»): Пробел — play/pause; Ctrl+→/N/. — след.;
  Ctrl+←/P/, — пред.; ←/→ — перемотка ±5 с (Shift ±15); ↑/↓ — громкость ±5%;
  M — mute; S — shuffle; Ctrl+R/T — repeat; L — текст/оборот 3D-бокса;
  R — рулетка; Ctrl+F или `/` — быстрый поиск; Ctrl+O — файлы; Ctrl+Shift+O — папка;
  F1 — помощь; F3 — debug-монитор; Esc — закрыть текст/сбросить поиск/закрыть окно.
- Контекстные меню трека и поиска, диалог горячих клавиш, редактор — модальные/всплывающие
  окна ImGui с `CalmGlass`/frosted стилями; в топбаре кнопка авторизации удалена,
  аккаунты — в настройках.

### Тексты песен, караоке, Genius-пояснения

- `LyricsFetcher`: состояния `None/Loading/FoundSynced/FoundPlain/NotFound`, список
  `LyricLine{timeSec,text}`, `LyricAnnotation{lineStart,lineEnd,fragment,text,verified}`;
  источники LRCLIB (synced/plain), Genius; кэш `lyrics_cache`; фоновые загрузки с
  отменой/проверкой актуальности; авто-поиск при воспроизведении и ручной «Найти
  текст заново»; для скачанных треков `fetchDownloadedLyrics` через мост (Яндекс/
  локальные `ym_<id>`).
- `LyricsLayout.hpp`: layout synced/plain; `Row{text, firstSpan, endSpan, offset,
  height, heading, activeFont}`; `update(lyrics,width,tier,normal,heading,
  activeIndex=-1, activeFont=nullptr)`. Для synced все строки заранее переносятся по
  метрикам активного (крупного) шрифта, чтобы активная строка не меняла переносы и
  помещалась в окно; `activeFont` применяется только к отрисовке активной строки,
  inactive используют normal на тех же переносах; `drawCentered` считает ширину span
  фактическим шрифтом и центрирует строки. `row.height` учитывает число строк и
  дополнительный отступ активной.
- Караоке: активная строка увеличивается (отдельные baked-шрифты 30/37/45 по tier),
  белая/яркая; клик по строке — seek к её `timeSec`; hover-подсветка; автопрокрутка
  (`karaokeScroll`) с плавным следованием; текст центрируется.
- Мини-караоке (`drawMiniLyricsUI`): нижний режим — 3 строки между полкой и доком,
  боковой — 5 логических строк у правого края последнего бокса с постоянным отступом
  `32 px * DPI scale`, фиксированной шириной колонки и переносами. Позиция следует за
  фактическим сглаженным `g_shelfScroll`, без отдельного сглаживания X и с игнором
  hover-анимации бокса. `MiniLyricsTransition.hpp` содержит проверяемую логику:
  hysteresis 8 px на появление, немедленное скрытие без 294-мс задержки, адаптивная
  длительность fade по `g_targetScroll`, скорости полки и запасу места справа
  (мгновенное скрытие при нехватке места/экстремальном движении), плавное продолжение
  при смене направления; `bottomFade = 1 - sideAlpha(sideVisibility)` сохраняет
  переход между нижним и боковым режимами.
- Genius-пояснения: карточка `##GeniusAnnotationCard` — теперь НЕ отдельное
  ImGui-окно, а ручной рендер в `ImGui::GetForegroundDrawList()`: матовый rounded
  прямоугольник 18 px + рамка accent 0.34*alpha, заголовок «ПОЯСНЕНИЕ», бейдж
  Verified, `ann.text`; `ann.fragment` (поясняемый текст) намеренно не показывается.
  Размеры/высота рассчитываются по реальным метрикам; клик/hover-логика
  `g_annotationCardRectMin/Max/Valid` сохранена, крестик убран.

### Настройки, inline-аккаунты (текущая версия)

`drawSettingsScreen` — полноэкранная матовая панель (см. раздел 2) с разделами:

- **Интерфейс**: «Светлая тема», «Жирный шрифт интерфейса»;
- **Графика**: «Сглаживание сцены» — кастомный combo с popup-списком
  `2x MSAA / FXAA / Выкл.` (кнопка с троеточием/галочкой, popup открывается вниз или
  вверх, `settingsAAExpanded`); «Отражения под боксами», «Параллакс камеры»
  (описание «Слегка сдвигает сцену вслед за курсором.»);
- **Звук**: «Плавный переход между треками» (описание про наложение начала следующего),
  «Нормализация громкости» (описание «Выравнивает громкость между треками.»),
  «Улучшение звука» (Crystalizer + Soft Limiter; тултип);
- **Аккаунты**: две независимые inline-строки «VK Music» и «Яндекс Музыка»; модалка
  управления аккаунтами полностью удалена. В строке сервиса — цветной статус и
  username/ID либо «Не подключён»/«Подключение…»; при подключении кнопка «Выйти из
  аккаунта», при отсутствии — для VK «Войти через браузер» и «Выбрать файл сессии…»,
  для Яндекса «Открыть вход в Яндекс», поле ссылки/токена, «Вставить» и «Подключить»;
  при ожидании — сообщение/«Отменить вход». Для выбора `.dat` используется
  `FileDialog::VkSession` + `chooseVkSessionFile`, затем
  `YandexMusicManager::importVkSessionAsync`.
- Все настройки сохраняются сразу при изменении (`saveSettingsToDisk(audio)`),
  `lastActiveTime=now`, состояние анимации/позиции прокрутки сохраняется.

### Прочие механики интерфейса

- **Редактор трека**: выбор/загрузка обложки (`chooseEditorImageFile`), изменение
  названия/исполнителя, прикрепление/вставка текста (LRC), извлечение по URL,
  встраивание тегов/обложки/текста через `YandexMusicManager::tagLocalFileAsync` или
  локальные jobs; `processEditorJobs` в главном цикле.
- **Рулетка**: `startRandomRoulette`, случайный выбор из видимых, анимация/подсветка
  выбранного; кнопка в топбаре/доке.
- **Уведомления** (`showNotice`, `g_noticeUntil`): нижняя плашка по центру,
  error/status сообщения; скачивание/ошибки выводятся через неё.
- **Поиск**: результаты в `##YmOnlineSearchResultsDropdown` (отдельное окно под
  поисковой капсулой; использует `DrawFrostedBackdrop` и `DrawPanelDepth`), строки с
  обложкой, названием, исполнителем/альбомом, длительностью, чипом действия
  (`Скачать`, `%`, `На полке`); клик по «На полке» запускает воспроизведение, клик во
  время скачивания VK отменяет загрузку. Пока результаты открыты — нижняя граница
  капсулы поиска скрыта, фон общий.
- **Иконка окна/панель задач**: встроен ресурс `GLFW_ICON`/`IDI_APP_ICON` из
  `resources/jewelflow.ico`; `jewelflow.ico` копируется рядом с exe/в publish/release;
  `registerJewelFlowAppIdentity` регистрирует `AppUserModelId\JewelFlow.Player`
  (`DisplayName`, `IconUri`), `ensureJewelFlowStartMenuShortcut` создаёт ярлык в
  «Пуск» с PKEY AppUserModel, `applyJewelFlowWindowIdentity` задаёт PKEY окну;
  версия/описание ресурсов — `VERSIONINFO` в `resources/jewelflow.rc.in`.

### Принципы дизайна для будущего развития

- Сохранять спокойный «матовый» стиль JewelFlow: нейтральные поверхности, аккуратные
  скругления 10–18 px, тонкие рамки, лёгкий акцент, без тяжёлых теней и пёстрых
  градиентов; frosted-размытие использовать как фон, а не как декор поверх текста.
- Не перегружать окна: если функцию можно разместить inline в существующем разделе —
  размещать там, без лишних модалок/попапов; размер и компоновка должны выдерживать
  DPI 125–150% и небольшую высоту окна (прокрутка настроек допустима).
- Не менять топбар/док без явной необходимости; сохранять красные/синие/зелёные
  смысловые статусы и читаемость в тёмной и светлой темах.
- Анимации должны быть быстрыми и ненавязчивыми (fade/лёгкий scale/движение), без
  вспышек, «волн» и резких скачков; новые элементы должны иметь hover/focus/disabled.

---

## 5. Аудиодвижок

### Архитектура `AudioEngine`

- Фоновый загрузчик (`loadWorker`, `std::jthread`) готовит `PreparedTrack`:
  `ma_sound*`, duration, frames, `normalizationGain`; главный поток забирает готовый
  трек в `finishFile(startPaused, useCrossfade)`.
- Воспроизведение: `ma_engine` с `channels=2`, `periodSizeInMilliseconds=15`,
  `sampleRate=0` (нативный rate устройства), `onProcess=onAudioProcessCallback`,
  `pProcessUserData=this`. Файлы открываются как поток (`MA_SOUND_FLAG_STREAM |
  NO_SPATIALIZATION | NO_PITCH`); для определения длительности/кадров используется
  `ma_sound_get_length_*` и fallback `ma_decoder`.
- Декодирование: `MediaFoundationDecoder.cpp` реализует `ma_decoding_backend_vtable`
  (`g_mediaFoundationDecoder`), массив `s_platformDecoders`; при MediaFoundation
  `ma_sound`/`ma_decoder` получают кастомные vtable. Для Vorbis включён stb_vorbis
  (`STB_VORBIS_HEADER_ONLY` в `AudioEngine.cpp`).
- Потоки: аудио-поток miniaudio вызывает `onAudioProcessCallback`/`processAudio`;
  загрузчик файлов, `m_loader` — отдельный поток; UI/главный поток управляет
  командами; `m_dspResetRequested` — атомарный флаг сброса DSP-состояния, фактический
  сброс делает только аудиопоток.

### Воспроизведение, перемотка, переключение

- `requestFile(path)` ставит файл в очередь загрузчику; `preloadFile(path)` заранее
  готовит следующий трек для кроссфейда без изменения активного звука/нормализации;
  `isFilePreloaded` проверяет готовность, `cancelPreloadedFile` инвалидирует
  предзагрузку. `finishFile` разбирает `m_preparedTrack` по generation, отклоняет
  устаревшие (`TrackLoad::Pending/Failed/Ready`). При `shouldCrossfade`
  (useCrossfade && crossfadeEnabled && playing && loaded && !startPaused): старый звук
  уходит в `m_fadingSound`, получает `ma_sound_stop_with_fade_in_milliseconds(..., 700)`,
  новый — fade in 0→1 за 700 мс; иначе — `clearPlayback(false)`, сброс DSP, новый звук
  стартует или встаёт на паузу.
- `seekTo(normalized)`: очищает fadingSound, сбрасывает fadeEnd, `requestDSPReset()`,
  `ma_sound_seek_to_pcm_frame`, `ma_sound_set_fade_in_pcm_frames(1,1,0)`,
  `setVolume(effectiveVolume(currentSoundGain()))`. `seekBySeconds` вызывает `seekTo`.
- `stop(keepDuration)`: `clearPlayback` очищает звуки/историю, состояние `Stopped`;
  `pause/resume/togglePlayPause`; `update()` ретайрит отыгравшие fading-звуки, но не в
  `Paused`. На паузе сохраняются остаток fade и текущая громкость fading-звука; при
  resume сбрасываются устаревшие stop-time/fade miniaudio и заново планируется
  оставшийся fade до остановки (исправляет исчезновение уходящего трека после паузы
  посередине crossfade). `update()` также двигает normalization ramp (0.35 с) и
  применяет готовый результат фонового анализа.
- Автоматический кроссфейд: `updateCrossfadePreload` заранее (за 10 с до конца)
  запускает `preloadFile` следующего трека (с учётом Shuffle/поиска/LoopMode),
  `checkTrackEndAndAdvance` при остатке 700 мс забирает готовый `PreparedTrack` через
  `commitPreloadedPlayback` и запускает перекрытие без повторного декодирования;
  при неготовности — безопасный переход после конца. Предзагрузка не меняет активный
  трек/UI/историю Shuffle и отменяется при смене очереди, настроек, удалении трека.
  `triggerFadeEnd` оставлен как API, но автоматическое предзатухание перед концом
  больше не вызывается (исключено двойное снижение громкости). `m_loopMode`
  (`None/Track/All`) и `shuffle` логика — в `PlaybackController` (shuffle bag с
  устойчивыми путями и историей, `getNextTrackIndex/Prev`, `navigateNext/Prev`);
  `requestTrackPlayback` создаёт pending playback и плавно запускает.
- Громкость: `m_volume` clamp 0..1, `m_isMuted`; `setVolume` при >0 снимает mute,
  обновляет `applyVolumeToSounds`; `toggleMute` переключает mute и применяет 0.
  `effectiveVolume(normGain)`: при mute 0, иначе `m_volume * (normalizationEnabled ?
  normGain : 1.0)`. `m_volume` применяется к `ma_sound` (и fading-sound), master
  громкость никогда не обнуляется, кроме mute.

### Студийное улучшение звука (DSP)

- Настройка `setAudioEnhanceEnabled/isAudioEnhanceEnabled` (по умолчанию включена).
  `initDSP(sampleRate)` считает биквады: HP Butterworth 2nd-order `fc=min(5200,
  rate*0.45)`, Q=0.7071 и high-shelf `fc=min(10000, rate*0.45)`, gain +2.4 dB,
  Q=0.7071; `resetDSP` обнуляет истории каналов. `processAudio` при выключенном
  enhance делает быстрый early return; при включённом (по кадрам, 2 канала):
  1) HP biquad выделяет ВЧ; 2) синтез гармоник
  `harm = hp*hp*sgn*0.26 - hp*hp*hp*0.08`; 3) HS biquad шейпит; 4) wet 10%
  (`x += shapedHarm*0.10f`); 5) soft-knee limiter threshold 0.94:
  `comp = thresh+(1-thresh)*tanh(over/(1-thresh))`, знак сохраняется. До 0.94
  сигнал не меняется. DSP-история сбрасывается при seek/смене трека/старте.

### Нормализация громкости (текущая реализация — fixed-gain)

**Итоговый алгоритм** (после отказа от динамического real-time варианта):

- Настройка `m_volumeNormalizationEnabled` (по умолчанию `true`), API
  `setVolumeNormalizationEnabled(bool)` / `isVolumeNormalizationEnabled()`.
- `analyzeTrackNormalizationGain(widePath, useMediaFoundation, isCancelled)` (static в
  `AudioEngine.cpp`) анализирует трек целиком через `ma_decoder`:
  `ma_decoder_config_init(ma_format_f32, 2, 0)`, при необходимости MediaFoundation
  vtable (`s_platformDecoders`), читает блоками по 4096 кадров. Блоки по 0.5 с
  (`max(1, sampleRate/2)`): считаются peak и средняя мощность
  `0.5*(l^2+r^2)`. После чтения — gating: учитываются блоки с `blockRms>0.003` и
  `power > 0.1*maxBlockPower`; если тишина/peak<=1e-5/нет блоков — gain 1.0.
  `rms = sqrt(avg gated power)`, `gain = 0.24 / rms` (целевой RMS **0.24**, ранее
  было 0.13 — треки были слишком тихими), затем peak-limit `if totalPeak*gain > 0.98:
  gain = 0.98/totalPeak`, clamp `0.25..4.0`. Результат — фиксированный множитель на
  весь трек, никаких изменений усиления во время воспроизведения (нет скачков/AGC).
  Кооперативная отмена проверяется до/между блоками чтения через `stop_token`,
  поколение загрузки и флаг задачи (`Normalization::analysisCancelled`); при отмене
  декодер освобождается, частичный/пропущенный результат в кэш не пишется.
- `PreparedTrack::normalizationGain` сохраняется при `prepareFile`. При `finishFile`
  текущий gain кладётся в `m_soundNormGain`, уходящий — в
  `m_fadingSoundNormGain`; громкость выставляется через `effectiveVolume(gain)`.
  `setVolume`, `toggleMute`, `seekTo`, `finishFile` используют `effectiveVolume`;
  `clearPlayback`/`cleanupFadingSound`/`update` сбрасывают gain; `setVolumeNormalizationEnabled`
  меняет флаг и вызывает `applyVolumeToSounds()`, чтобы применить/снять gain сразу.
- **Кэш** `normalization-cache-v2.txt` в каталоге exe (`GetModuleFileNameW`):
  строки `size\tmtime\tgain\tutf8Path`; ключ — нормализованный путь + размер + mtime;
  entry `{size, mtime, gain}`. При совпадении stamp (`Normalization::stampMatches`)
  gain возвращается без декодирования; при изменении файла — пересчёт; запись —
  дозапись `storeNormalizationGain`, загрузка при первом обращении под mutex. При
  накоплении устаревших/дублирующих строк (`Normalization::shouldCompact`) выполняется
  периодическое уплотнение: временный файл + атомарная замена `MoveFileExW`
  (`MOVEFILE_REPLACE_EXISTING|WRITE_THROUGH`), только из фонового worker, не в UI-потоке.
  Версия v2 появилась после смены target 0.13→0.24, чтобы старые заниженные значения
  не использовались.
- **Асинхронный анализ**: единый фоновый worker `AudioEngine::normalizationWorker`
  (`std::jthread`, очередь `NormalizationTask` с promise/future) вместо отдельных
  `std::async` на трек; при выключенной нормализации `prepareFile` не декодирует трек,
  а только ищет готовый stamp в кэше, и `processDownloads` не запускает precompute.
  `precomputeNormalizationGainAsync` ставит задачу в тот же worker и возвращает future
  (совместимость с `PendingDownloadAnalysis`); `processDownloads` ждёт `wait_for(0)`.
  При включении нормализации во время воспроизведения текущего трека с нерассчитанным
  gain запускается один task с кооперативной отменой; результат применяется только к
  актуальному треку плавным ramp 0.35 с (`startNormalizationRamp`/`update`), без
  резкого скачка громкости. Отменённый/пропущенный анализ не пишет 1.0 в кэш.
  В `main.cpp` `processDownloads` для новых download при включённой нормализации
  запускает future и кладёт `PendingDownloadAnalysis{path,future}` в вектор;
  `g_waitingDownloads` заполняется, `enqueueTrackForLoad` вызывается только после
  готовности future (трек добавляется в коллекцию после анализа; при ошибке/
  исключении — всё равно добавляется). Опрос неблокирующий (`wait_for(0)==ready`).
  Чтобы отмена загрузки не перезапускала её при следующем опросе, введён
  `restart`/`start=1`: `VKService.download_status(track_id, restart=False)` возвращает
  существующий job (включая error/ok), а новый worker запускает только при отсутствии
  job или `restart=True` при status != pending; C++ делает первый запрос
  `/vk/download?id=...&start=1`, последующие — без `start`.
- **Замеры** (композиция 10.7 МБ, `SLICK KILLA - Ur Final Message (Slowed).mp3`,
  два запуска с гарантированным промахом кэша): первый анализ `237.60 мс` и
  `255.01 мс`, кэш-попадание `0.12 мс`; gain 0.327066 (до повышения target).
  Для реального VK-трека Lo8e Destroy после скачивания в кэше `0.888873`.
  Кэш-попадание не декодирует файл.
- **Почему не real-time**: первая реализация делала динамическую RMS-огибающую и
  плавный gain в `processAudio` (атака/восстановление, clamp 0.5..2.0) — владелец
  сказал, что это «просто понижает громкость» и слышны изменения; пример Spotify
  требует постоянного уровня трека. Поэтому real-time поля/коэффициенты/логика
  удалены, остался только enhance DSP; gain фиксированный на трек и кэшируется.
  Ранее target 0.13 делал музыку слишком тихой, затем поднят до 0.24.
- Что нельзя ломать: не включать динамическое изменение gain в `processAudio`;
  не применять gain дважды (enhance не нормализует громкость); сохранять peak-limit
  до soft limiter; не кэшировать ошибочные/чужие файлы без stamp; не блокировать
  главный поток анализом; не забывать сброс/обновление gain при кроссфейде/seek/mute.

### SMTC и медиа-клавиши

- `SmtcManager` инициализируется HWND после создания окна; `updateTrack` заполняет
  заголовок/исполнителя/альбом/обложку через `SystemMediaTransportControlsDisplayUpdater`
  + `Thumbnail` (потоковая загрузка обложки), `updatePlaybackState` — статус;
  кнопки prev/play-pause/next/stop и taskbar-кнопки.
- Входящие MediaAction складываются в очередь, `main.cpp` в цикле забирает
  `pollAction` и выполняет действия (play/pause/next/prev/stop) без гонок с UI.
- AppUserModelID/идентичность окна: `SetCurrentProcessExplicitAppUserModelID(L"JewelFlow.Player")`
  вызывается в начале `main()` до COM/окна; `registerJewelFlowAppIdentity` пишет
  `HKCU\Software\Classes\AppUserModelId\JewelFlow.Player` (`DisplayName`,
  `IconUri`), `ensureJewelFlowStartMenuShortcut` создаёт ярлык
  `%APPDATA%\Microsoft\Windows\Start Menu\Programs\JewelFlow Player.lnk` с
  PKEY AppUserModelID/DisplayName/IconResource, `applyJewelFlowWindowIdentity`
  выставляет PKEY на окно. Без этого Windows 11 показывал «Неизвестное приложение».

---

## 6. Музыкальная библиотека

### Хранение и модель

- `std::vector<TrackData> g_playlist`; `TrackData` (см. `Metadata.hpp`) содержит пути,
  название/исполнитель/альбом, форматный бейдж, встроенный текст, `hasEmbeddedLyrics`,
  `searchKeyLower` (lowercase title+artist+album), `coverImagePath` (кэш/embedded),
  `accentColor` (glm::vec3), `badgeTex` (GL-текстура бейджа), `hasRealCover`.
- `std::vector<int> g_visibleIndices` — отфильтрованные/отсортированные индексы для
  полки; `g_trackPaths` (`unordered_map<wstring,int>`) — путь → индекс (или -1 при
  загрузке); `g_pendingLoadQueue` — очередь; `g_yandexTrackIndices` — id источника →
  индекс (для `ym_<digits>`, `sc_...`, `vk_...`); `g_sortShelfByArtist` — сортировка.
- `appendTrack(track)` добавляет на полку, `indexTrack` регистрирует id, при отсутствии
  реальной обложки ставит `fallbackAccent(index)` и запрашивает `CoverFetcher`;
  `reindexPlaylist`, `invalidateTrackBadge`, `updateTrackAccent`.
- Плейлист сохраняется в `playlist.txt` в `getExeDir()`: строки UTF-8 путей; writer
  `PlaylistWriter` фоновый. `settings.cfg` там же (`key=value`), см. раздел 2.
- SQLite-индекс `library-index.sqlite` (в exeDir): таблица
  `tracks_v1(path TEXT PRIMARY KEY, modified INTEGER, size INTEGER, title, artist,
  album, format, lyrics, cover) WITHOUT ROWID`; `LibraryLoader` использует его для
  быстрого metadata-кэша и фонового сканирования; `PlaylistWriter` сохраняет список
  путей. Изменение файла (mtime/size) инвалидирует запись.

### Импорт, сортировка, обложки

- Импорт: кнопки «+ Файлы»/«+ Папка», drag&drop (`dropCallback`), Ctrl+O/Ctrl+Shift+O,
  `addPathOrDirectory` → `enqueueTrackForLoad` (проверка расширения аудио, нормализация
  пути `normalizedTrackPath`, `g_trackPaths.try_emplace`). `LibraryLoader` читает
  файлы в фоне (MediaFoundation/metadata), `pollLibraryLoader` забирает результаты,
  добавляет в `g_playlist`, при необходимости применяет метаданные скачанного трека
  (`applyDownloadedMetadata`), запускает воспроизведение и анимацию прибытия.
- Загрузка из онлайн-сервисов: `YandexMusicManager::downloadTrackAsync` → bridge
  скачивает/тегирует → `YmCompletedDownload` → `processDownloads` → `g_waitingDownloads`
  → после готовности анализа нормализации `enqueueTrackForLoad` → `pollLibraryLoader`
  → `appendTrack`, `g_downloadArrivals`, авто-воспроизведение/фокус.
- Сортировка: `rebuildVisibleIndicesIfNeeded` (поиск/сортировка по исполнителю);
  поиск локальный и онлайн; при `g_searchSource == Local` фильтрация по
  `searchKeyLower`, при онлайн — список результатов; `findTrackByYmId`.
- Обложки: `MetadataParser::parse` извлекает embedded cover; `CoverFetcher` ищет
  внешние обложки (для локальных треков) и кэширует; `CoverTextureCache` декодирует
  в фоне и загружает GPU-текстуры; `covers_cache` и `yandex_cache`/`covers_cache`
  в DATA_DIR моста. Fallback-обложка (текущий дизайн «диск в коробке»):
  `createFallbackCover(accent)` 256×256 RGBA 3×3 supersampling: матовый графитовый
  фон с мягким серым отсветом, гранёный/серый CD с дорожками, бликами,
  центральной этикеткой и отверстием; без тяжёлых теней/обводки (по последнему
  запросу убраны тень и рамки). Fallback-текстуры создаются 5 штук по `fallbackAccent`
  (оттенки серого).
- Удаление: drag-механика полки (`ShelfRemoval`, `Renderer::removalPose/removalCenter/
  removalDistance`), удаление из `g_playlist`/индексов/кэшей, сохранение плейлиста.
- Редактор трека: `openTrackEditor` создаёт окно, позволяет менять title/artist,
  выбирать/загружать обложку, вставлять/искать текст, встраивать теги/обложку/лирику;
  для онлайн-скачанных и локальных файлов используется `/tag` моста (mutagen) или
  локальные `processEditorJobs`; после сохранения обновляются `TrackData`/бейдж/
  акцент/плейлист.

### Восстановление и совместимость

- При старте `loadSettingsFromDisk(audio)` читает volume/флаги/настройки и
  `lastTrackPath`; `queuePlaylistFromDisk()` читает `playlist.txt` и ставит пути в
  очередь загрузки. Отсутствующие/битые файлы пропускаются с логом/уведомлением.
- `lastTrackPath` хранится как UTF-8; `g_pendingRestoreTrack`/`g_pendingRestorePath` —
  fallback; `applyPendingPlayback` восстанавливает/запускает последний трек.
- Обратная совместимость: старые `settings.cfg` без новых ключей получают defaults
  (`volumeNormalization` и др.); старые `playlist.txt` — обычные пути; `library-index`
  создаётся/обновляется автоматически; `crystalizer`/`limiter` legacy-ключи всё ещё
  читаются как `audioEnhance`; `normalization-cache-v2.txt` отделён от старого кэша.
  Не ломать формат `lastTrackPath`, `loop` (int enum), `sortShelfByArtist`, `aa`.

---

## 7. Онлайн-сервисы

Общая схема: C++ `YandexMusicManager` — единый менеджер/HTTP-клиент для всех
онлайн-сервисов (историческое имя), Python-мост `ym_bridge.py`/`ym_bridge.exe` —
локальный HTTP на `127.0.0.1:<random port>` с обязательным заголовком
`X-JewelFlow-Key` (ключ `ym_bridge.key` в dataDir/`%LOCALAPPDATA%\JewelFlow\runtime`),
без CORS/Origin; все ответы JSON. Каждый сервис имеет свой источник поиска в UI
(Яндекс, SoundCloud, VK Music), поиск/скачивание асинхронны; прогресс опрашивается
C++ периодически, UI не блокируется. Ключевые исключения маппятся в HTTP-коды/JSON
ошибки (AuthRequired→401, timeout→504/502 и т.д.).

### SoundCloud

- Архитектура: Python-модули `soundcloud_connection.py` (`SoundCloudConnection`),
  `soundcloud_downloader.py` (`SoundCloudDownloadClient`/`SoundCloudHlsFD`),
  `soundcloud_zapret.py` (`ZapretSession`, `ZapretUnavailable`), `ym_bridge.py`
  (функции `search_soundcloud`, `download_soundcloud`, `download_status`,
  `fetch_thumbnail`; маршруты `/soundcloud/search`, `/soundcloud/download`,
  `/thumbnail`, `/status`).
- Поиск: yt-dlp/SoundCloud через `SoundCloudConnection.run("search", ...)` с
  `SoundCloudDownloadClient`/YoutubeDL options, фильтр `soundcloud` URL; результаты
  `sc_<id>` сохраняются в `SOUNDCLOUD_TRACKS` (URL/обложка/строка), `remember_thumbnail`
  для обложек; `search_soundcloud` ограничивает размер.
- Обложки: `fetch_thumbnail` (`full_size=False/True`) через `SoundCloudConnection`
  route `"artwork"` (yt-dlp/urllib Request), кэш `COVERS_DIR` (`sc_cover_...jpg`/
  `ym_thumb_...jpg`), лимит `THUMBNAIL_MAX_BYTES=512*1024`, 512 записей URL-кэша,
  временный файл + `os.replace`; без предзагрузки потоков.
- Скачивание: `download_soundcloud` выбирает лучший non-preview audio, yt-dlp
  `SoundCloudDownloadClient` с `external_downloader="native"` и
  `concurrent_fragment_downloads=1`; `SoundCloudHlsFD(HlsFD)` для HLS использует
  нативный HLS (без внешнего ffmpeg; в `soundcloud_downloader.py` запрещает
  несовместимый downloader), прогресс 0..95, временная папка в `CACHE_DIR`,
  финальный файл `CacheDir/<track_id>.<ext>`; загружает полную обложку, встраивает
  теги/обложку/лирику mutagen (`_write_tags`), возвращает `{status:"ok", path,
  cover_path, title, artist, album, duration}`. Ошибки yt-dlp/MediaUnavailable/
  RuntimeError транслируются в JSON; очистка stale jobs (`>600 c`), максимум 16 jobs;
  отмена/повторные попытки — через job/status и таймауты (см. `download_status`).
- **Маршруты и Zapret/UAC**: `soundcloud_zapret.py::ZapretSession` — маршруты
  `direct`, профили ByeDPI (`ciadpi.exe` из `ByeDPI/` или `third_party/byedpi`),
  профили Zapret (`zapret-<profile>` из `Zapret/strategies.json`), `manual`
  (`proxy.txt`), автоматический failover в `SoundCloudConnection.run`: direct →
  кэшированный/профили ByeDPI → Zapret-профили → manual; каждый маршрут имеет
  `retry_after` (5 с) и `use_discovery_budget` (replay preferred/cached). Для Zapret
  `ZapretSession._locked_helper()` проверяет SHA-256 `SoundCloudNetworkHelper.exe`
  (ожидаемый hash из env `JEWELFLOW_HELPER_SHA256`, переданного `ym_bridge.py` из
  C++/embedded runtime), блокирует файл на время запуска, затем открывает TCP-listener
  на localhost и вызывает `ShellExecuteW(None, "runas", helper.exe, f"{port} {token}")`
  (UAC-запрос). Helper проверяет токен, запускает `winws.exe`/WinDivert из Zapret,
  управляет фильтром; команды через pipe/socket, таймауты; при отсутствии helper/
  hash/отказе — `ZapretUnavailable` и переход к другому маршруту.
- **История проблем/UAC**: в `ym_bridge.py` `configure_helper_hash()` имел `return`
  внутри цикла args (на уровне 8 пробелов) — после `--port` функция выходила, не
  обрабатывала `--helper-sha256`, env не ставился, `_locked_helper()` падал с
  «WinDivert helper hash is missing» до `ShellExecuteW("runas")`, поэтому UAC не
  появлялся и все Zapret-маршруты падали (сообщение «SoundCloud не ответил на запрос
  после проверки доступных маршрутов»). Исправлено: цикл обрабатывает
  `--helper-sha256 <hash>` и `--helper-sha256=<hash>`, валидирует `[0-9a-f]{64}`,
  ставит `JEWELFLOW_HELPER_SHA256` и возвращает. Зависимый `dist/ym_bridge.exe`
  пересобран; UAC/PyInstaller-путь проверен на уровне запуска/отмены (реальный UAC-клик
  пользователя — отдельная ручная проверка).
- **Сетевые ограничения/история**: SoundCloud в российских сетях часто блокируется;
  рабочие подходы — комбинация ByeDPI/Zapret через helper с правами администратора,
  явный SOCKS5 proxy (`manual`) или обходные маршруты; неудачные/хрупкие варианты —
  полагаться только на direct, глобальные системные proxy-настройки, «тихий» запуск
  без UAC (helper не сможет создать WinDivert-фильтр), внешний ffmpeg для HLS
  (заменено native HLS downloader), повторные попытки без смены маршрута. Таймауты
  поиска/скачивания: C++ `searchAsync` для SoundCloud даёт 90 с (Йендекс 26 с),
  `fetchThumbnailPath` SoundCloud 25 с, `download` общий цикл до 5 минут; внутри
  bridge `yt-dlp` socket_timeout 4 с, retries 0, `retry_after` 5 с на маршрут; при
  временных сетевых ошибках — повторы/переключение маршрута. Проблемы временных
  файлов/WinError 32: использовать уникальные временные файлы в `COVERS_DIR/
  CACHE_DIR`, закрывать файловые дескрипторы перед `os.replace`, не удалять занятый
  файл; проверка кэша по размеру/возрасту (`100 < size <= limits`), `NamedTemporaryFile`
  в целевой директории (см. `fetch_thumbnail`, `_save`). Не менять эти паттерны без
  тестов `tests/test_soundcloud_downloader.py`.

### Яндекс Музыка

- Архитектура: Python `ym_bridge.py` (yandex_music `Client`, `search(type_="track")`,
  `tracks`, `albums`, `download_info`, `lyrics`), `YandexMusicManager` C++; токен
  хранится защищённо через Windows DPAPI в `%LOCALAPPDATA%/JewelFlow/ym_token.dat`
  (формат `YMT1`: magic + версия, entropy `JewelFlow/YandexToken/v1`, атомарная запись
  с проверкой обратного чтения), не логируется; старые `ym_token.txt` в
  `LEGACY_TOKEN_FILES` мигрируют в защищённый файл с проверкой и удаляются только после
  успешной записи (при ошибке сессия сохраняется). `CLIENT_LOCK`/глобальные
  `g_client,g_is_authenticated,g_user_name,g_auth_epoch,g_logout_blocked,
  g_last_logout_generation`; `ym_bridge.py` запускается как локальный процесс
  `ym_bridge.exe` (PyInstaller) или `ym_bridge.py` в dev-режиме.
- Авторизация: `POST /auth` с JSON `{token, generation}` (ключ моста обязателен, GET
  `/auth` → 405) принимает OAuth-токен или ссылку, извлекает token regex,
  `Client(token).init(timeout=(3,8))`, имя из `c.me.account.full_name/login`,
  сохраняет защищённый токен, удаляет legacy-файлы; `/logout?generation=` под
  `CLIENT_LOCK` увеличивает `g_auth_epoch`, сбрасывает клиент/имя/флаг, блокирует
  восстановление, удаляет `TOKEN_FILE` и все `LEGACY_TOKEN_FILES`; при ошибке удаления
  возвращает 500 и не сообщает успешный выход. Устаревший фоновый `restore_saved_account`
  и `/auth` с generation ниже последнего logout отклоняются (409/игнор), повторный вход
  работает. `/status` возвращает `authenticated`, `user`, `token_exists` (учитывает
  secure+legacy). C++ `submitTokenAsync` отправляет POST с generation и проверяет
  `authEpoch`, `logoutAsync` передаёт generation и применяет ответ, `queryStatusDirect`
  (GET `/status` 1500 мс, каждые 10 с) не перезаписывает состояние устаревшим ответом.
- Поиск: `/search?q=` → `client.search(q, type_="track", timeout=(2.5,4))`, первые
  30 треков, `id=str(t.id)`, title, artist (join), album, duration (мс→сек),
  `has_thumbnail` + `remember_thumbnail(tid, track)`. Ошибки TimedOut→504,
  Unauthorized→401, Network→502, generic→500.
- Обложки: `fetch_thumbnail`: для числового Yandex id берёт `THUMBNAIL_URLS`/
  `remember_thumbnail`, скачивает до 512 КБ, кэш `COVERS_DIR/ym_thumb_<id>.jpg`;
  для SoundCloud — `sc_cover_`; C++ `fetchThumbnailPath` таймаут 4.5 с (SoundCloud
  25 с, VK 20 с); кэш `CoverTextureCache` в C++ + `yandex_cache`.
- Скачивание/теги: `/download/status`/`/download` → `download_and_tag_track`:
  `client.tracks([id])`, `get_download_info(timeout=(3,6))`, выбор лучшего по
  `(codec=='mp3', bitrate)`, `best.get_direct_link(timeout=(3,6))`, чтение потока
  чанками 64 КБ, прогресс до 95%, временный `.tmp`, проверка размера, обложка
  `get_track_cover_bytes`/FNV-кэш `covers_cache/ym_cover_<id>.jpg`, встраивание
  тегов/обложки/текста через mutagen (`_write_tags`: MP3 ID3 TIT2/TPE1/TALB/APIC/USLT,
  FLAC, OGG, M4A), `os.replace`; кэш `CACHE_DIR/ym_<id>.<ext>` (mp3/flac/ogg/m4a),
  повторно использует файл, если уже есть; возвращает JSON с метаданными.
- Качество: yandex-music выбирает доступный `download_info` (обычно mp3/flac/aac/
  m4a), без перекодирования; при отсутствии/неизвестном формате — ошибка, не
  подменять качество. `ym_bridge.py` `/lyrics` для `ym_<digits>` берёт текст из
  `client.tracks_lyrics` (LRC/TEXT retrieve) для скачанных треков.
- Особенности: `YandexMusicManager.cpp` пишет/читает `ym_bridge.key` (64 hex,
  создаётся при отсутствии), выбирает свободный порт, запускает bridge с
  `--port <port> --portable-data --helper-sha256 <hash>`, делает Job Object с
  `KILL_ON_JOB_CLOSE`; bridge при shutdown закрывает SoundCloud/VK ресурсы.
  `--portable-data` меняет DATA_DIR на cwd (обычно dataDir=runtime path), иначе
  BASE_DIR; фактически `YandexMusicManager::init` задаёт `dataDir=prepareEmbeddedRuntime()`
  (runtime в `%LOCALAPPDATA%/JewelFlow/runtime/<hash>`) или exeDir в dev.

### VK Music

**История VKMusicTest**: отдельный экспериментальный проект (Python CLI/UI,
`C:\Users\tezak\.local\share\opencode\worktree\12595d\shiny-canyon` — резервная копия,
исходник не изменять) с Playwright-авторизацией, `client.py` (VK desktop/mobile
endpoints, VK base64 URL decode), `models/search/auth/library/diagnostics/audio/
player/ui/cli/checks`. Его `player.py`/mpv/CLI/UI в JewelFlow не переносились;
`audio.py` оставлен как справочный/вспомогательный модуль; `player/checks/ui/cli`
исключены. Персональные `data/session.dat`, `browser_profile`, `data/cache`,
`integration_results.json` не копировались в репозиторий.

**Архитектура в JewelFlow**:

- `vk_music/` — адаптированный импортируемый пакет: `models.py` (`Track`, `Playlist`,
  `SearchResult`), `search.py` (`SearchService`), `auth.py` (`AuthManager`, DPAPI
  сессия, Playwright login), `client.py` (`VKClient`, `parse_tracks`,
  `decode_audio_url`, `resolve_audio`, кэш `tracks.json`), `library.py`,
  `diagnostics.py` (`VKError/AuthRequired/TrackUnavailable/Diagnostics`),
  `audio.py` (AudioInspector/ffmpeg helper), `service.py` (`VKService` —
  импортируемый бизнес-сервис без CLI/HTTP/глобального состояния). `__init__.py`
  экспортирует публичные модули; `player/checks` удалены из экспорта.
- DATA_DIR VK: `diagnostics.py` читает env `JEWELFLOW_VK_DATA` или
  `%LOCALAPPDATA%\JewelFlow\VK`; `AuthManager`/`VKClient` строят пути от него
  (`session.dat`, `browser_profile`, `cache/tracks.json`, `covers`). В `ym_bridge.py`
  перед импортом VK-модулей выставляется `os.environ.setdefault("JEWELFLOW_VK_DATA",
  os.path.join(_appdata_dir(), "VK"))`.
- `ym_bridge.py` создаёт один глобальный `VK_SERVICE = VKService()`, маршруты VK
  (см. раздел 8). Отдельного процесса/кона для VK нет — всё внутри того же Python
  bridge; будущее выделение в MusicBridge обсуждается (раздел 14).
- **Авторизация**: текущий основной механизм — импорт `session.dat` из стандартного
  диалога выбора файла (Win32 `GetOpenFileNameW` в `chooseVkSessionFile`, фильтр
  `*.dat`); файл читается `AuthManager.import_session`: проверяется `_MAGIC=b"VKM1"`,
  расшифровка Windows DPAPI (`CryptUnprotectData`/`CryptProtectData`, entropy
  `b"VKMusicTest/session/v1"`), фильтрация cookies только VK-домены, сохранение в
  `%LOCALAPPDATA%/JewelFlow/VK/session.dat` (DPAPI), возврат account_id/cookies.
  `VKClient.authenticate` проверяет cookies и получает account_id; `/vk/auth?path=`
  возвращает `{status, authenticated, user, message}`. Выход `/vk/logout` удаляет
  сессию/профиль, сбрасывает `VKClient`.
  - **Браузерный вход через Playwright** (скопирован из VKMusicTest и подключён):
    `AuthManager.login(authenticate_callback, timeout=900, progress, cancel_event)`:
    ленивый импорт `playwright.sync_api`, запуск Chromium/Edge → Chrome persistent
    context (headless=False, `--start-maximized`, профиль `browser_profile`),
    открытие `https://vk.com/`, опрос `context.cookies()` с фильтром VK cookies,
    ожидание cookie-подсказок (`remixsid/session/auth/vk_session`), вызов
    `authenticate_callback(cookies)` (через временный `VKClient.authenticate`) и
    `save_session`; отмена через `cancel_event` (4×250 мс проверки) →
    `AuthCancelled`, закрытие контекста в finally. `VKService.start_browser_login()`
    запускает daemon-поток `_browser_login_worker`, `status()` возвращает
    `busy`; `/vk/login` и `/vk/login/cancel` управляют процессом; C++
    `startVkBrowserLoginAsync` опрашивает `/status` каждые 500 мс до 15 мин,
    обновляет `isVkAuthenticated/vkUserName/vkAuthMessage`, `cancelVkBrowserLoginAsync`
    шлёт `/vk/login/cancel`. Playwright установлен в Python314
    (`playwright==1.66.1`) и упакован в PyInstaller (`--collect-all playwright`;
    `dist/ym_bridge.exe` вырос до ~71.86 МБ).
  - Проверено: `/vk/login` из packaged bridge запускает браузер (busy=true),
    `/vk/login/cancel` отменяет (message «Вход отменён»); реальный ввод аккаунта
    пользователем в VK не автоматизировался/не тестировался.
- **Поиск**: `VKClient.search(query, limit, offset)` через desktop endpoint
  `https://vk.ru/al_audio.php` POST `al=1,act=section,claim=0,is_layer=0,
  owner_id=account,section=search,q=query,count=...`; разбирает
  `payload[1][0]` HTML и `payload[1][1]` metadata. Ключевой баг исправлен:
  `_search_block_id` ищет точный CSS-класс `CatalogBlock__search_global_audios`
  (не подстроку в header), `_search_first_page` выбирает нужный search-блок из
  `metadata.playlists` (по blockId/type search и максимальному непустому списку),
  а не единственный `metadata.playlist` («Found in text»); пагинация через
  `_search_next_page` (`act=load_section, type=search, offset,count`, nextOffset/
  hasMore). `parse_tracks` извлекает id `owner_audio`, owner_id/audio_id, title,
  artist, duration, cover_url (максимальный размер trusted userapi/vkuserphoto),
  format/bitrate/available, скрытые `_hashes` (reload key) и `_album_ref`;
  `_remember` сохраняет в `cache/tracks.json`. Поиск в C++ возвращает `YmTrack.id =
  "vk_" + track.id`, title, artist, album, duration, has_thumbnail.
  Проверено: запрос «любимка рок версия» до фикса давал 1 результат, после — 20/50
  результатов (пагинация); `Code80` в UI — 30 результатов; `Whitehammer` — 5;
  русский «Кино» через VKService — 5 результатов (~1.9 с).
- **Аудиопотоки**: `VKClient.resolve_audio(track)` POST `reload_audio` с `_hashes`
  на desktop (`https://vk.ru/al_audio.php`, `al=1`) или mobile (`https://m.vk.ru/audio`)
  в зависимости от `route`; извлекает raw URL, `decode_audio_url` декодирует VK
  base64 (`VK_BASE64_ALPHABET`, unshuffle с seed `param ^ account_id`),
  `_validate_media_url` разрешает только HTTPS и доверенные CDN
  `vkuseraudio.ru/.net/.com`; формат из расширения: `.mp3`→mp3, `.aac/.m4a`→aac,
  `.m3u8`/`index.m3u8`→hls, иначе unknown. Временные CDN URL требуют повторного
  resolve при истечении; `resolve_audio` вызывается перед скачиванием, не для всех
  результатов поиска заранее.
- **Скачивание**: `VKService._download_worker` (daemon thread на job): lookup_track
  (кэш), resolve_audio, отмена через `threading.Event`; `cache_dir` =
  `%LOCALAPPDATA%/JewelFlow/VK/cache`; имена `vk_<owner>_<audio>.<ext>`.
  - mp3/m4a/ogg/flac/wav — `_download_direct`: requests stream (65536 байт), UA
    Desktop/CDN, прогресс по Content-Length (0..95), до 3 попыток на 429/5xx/сетевые
    ошибки; временный `vk_...tmp<ext>` (валидное расширение для mutagen), финальный
    `vk_<raw><ext>` публикуется атомарно `os.replace` только после обложки, метаданных,
    проверки размера и отмены под `_job_lock`; без перекодирования. Отмена проверяется
    до/после сети, обложки, тегов и перед публикацией; отменённый/ошибочный job не
    получает `ok`, временные файлы задачи удаляются в `finally`, существующий финальный
    файл при отмене не трогается; `close()` отменяет загрузки, ждёт worker и чистит
    оставшиеся task-temp файлы.
  - Сырой AAC (`.aac`/fmt aac без `.m4a`) не поддерживается: `_extension_for` бросает
    `AAC_UNSUPPORTED` до скачивания, т.к. `LibraryLoader::isSupportedAudioExt` и
    `MediaFoundationDecoder::openFile` поддерживают только `.m4a` (и mp3/flac/wav/ogg).
  - HLS — `_download_hls`: парсит m3u8, выбирает variant по BANDWIDTH, AES-128
    ключи через Cryptodome (если есть), конкатенирует сегменты в `.ts`; ffmpeg
    (`FFMPEG_PATH` или системный `ffmpeg`) делает remux `-c copy` во временный
    `vk_...tmp.m4a` (FFmpeg сам определяет muxer по расширению), затем публикация в
    `.m4a`; `Popen` с опросом/`kill` при отмене или таймауте 60 с, `.ts` и временный
    выход чистятся worker-ом при ошибке/отмене; без ffmpeg — `FFMPEG_NOT_FOUND`;
    fMP4 (`EXT-X-MAP`) не поддержан — известное ограничение.
  - Обложка: `_cover_url_for`/`_download_cover_bytes`, trusted-хосты userapi.com/
    vkuserphoto.ru/vk.com/vk.ru, лимит 8 МБ, кэш `covers/vk_cover_<raw>.jpg`.
  - Теги: `_embed_media_tags` через mutagen встраивает title/artist/album/cover
    (MP3 ID3, M4A MP4, FLAC, OGG); название/артист/альбом/длительность возвращаются
    в job JSON. Прогресс 0..95→100, статусы pending/ok/error, сообщение ошибки;
    `download_status(track_id, restart=False)` и отмена описаны в разделе 5.
  - Проверено на реальном треке Lo8e Destroy/goth girl, Code80: скачан
    `vk_474499307_456887899.mp3` 5 529 903 байт, cover 11 410 байт; кэш трека 16 564
    байт; добавлен на полку 3D-box, воспроизводится через AudioEngine, нормализация
    в `normalization-cache-v2.txt` gain 0.888873; плейлист/настройки сохраняются,
    после перезапуска трек восстановлен, перемотка 0:00→1:08 работает. Отмена
    через `VKService` возвращает error «Загрузка отменена» без файла в cache (после
    фикса restart). В UI отмена Not проверялась отдельно; русский UI-поиск
    тестировался через сервис, не через UI-скриншот.

### Взаимные отличия и ограничения онлайн-сервисов

- SoundCloud зависит от yt-dlp и сетевых маршрутов/UAC-helper; при отказе всех
  маршрутов ошибка «SoundCloud не ответил на запрос после проверки доступных
  маршрутов». Не пытаться решать блокировку только кодом без прав/UAC.
- Яндекс зависит от `yandex_music` и токена; токен хранится защищённо Windows DPAPI в
  `%LOCALAPPDATA%/JewelFlow/ym_token.dat` (формат `YMT1`); старые `ym_token.txt`
  автоматически мигрируют с проверкой и удаляются после успешной записи. OAuth-ссылка
  открывается системным браузером, пользователь копирует ссылку/токен обратно; без
  токена — 401/ошибка. Токен передаётся мосту только в POST-теле с generation, не в URL
  и не логируется.
- VK зависит от валидной VK-сессии (DPAPI `session.dat` или Playwright login) и
  доверенных CDN URL; C++/bridge не хранят/не логируют cookies. VKMedia/аудио
  доступно только для авторизованного аккаунта; при истечении сессии — понятное
  сообщение и повторный импорт/вход.
- Общий кэш обложек: `CoverTextureCache` в C++ (`textureFor` / `update`) + файловые
  `covers_cache`/`yandex_cache`; не скачивать обложки/потоки для всех результатов
  заранее — только по видимым/запрошенным.

---

## 8. Взаимодействие C++ и Python

### Фактическая архитектура процессов

- **Один основной Python-процесс на запуск JewelFlow**: `ym_bridge.exe` (PyInstaller
  onefile, собран из `ym_bridge.py`) или в dev-режиме `ym_bridge.py` через
  найденный Python (`pythonw.exe`/`python.exe`/`pyw.exe`). Запускается
  `YandexMusicManager::launchBridgeProcess()` после выбора свободного порта; cwd =
  dataDir (распакованный runtime/`exeDir`), аргументы:
  `--port <port> --portable-data --helper-sha256 <64hex>` (hash встроенного/локального
  `SoundCloudNetworkHelper.exe`, вычисляется в `EmbeddedRuntime`/`fileSha256Hex`).
  Процесс держится в Job Object с `KILL_ON_JOB_CLOSE`, чтобы умереть с плеером;
  при shutdown C++ шлёт GET `/shutdown`, затем закрывает handles.
- Внутри моста живут все сервисы: Яндекс (`yandex_music.Client`), SoundCloud
  (`SoundCloudConnection` + `Byot/ByeDPI` дочерние процессы при запросах),
  VK (`VKService`). Отдельного VK-процесса нет. Playwright при VK-логине запускает
  внешний браузерный процесс (Edge/Chrome) с persistent profile; `SoundCloudNetworkHelper.exe`
  запускается только по требованию Zapret с UAC (`ShellExecuteW runas`), поднимает
  `winws.exe`/WinDivert. `ciadpi.exe` (ByeDPI) запускается subprocess для выбранного
  маршрута; при закрытии `SoundCloudConnection` останавливает процессы.
- При старте `YandexMusicManager::init(exeDir)`:
  `m_impl->dataDir = prepareEmbeddedRuntime(); if empty exeDir;` создаёт/читает
  `ym_bridge.key`, выбирает порт, запускает bridge; `statusThread` ждёт
  `isBridgeRunning` (до 30×300 мс), затем опрашивает `/status` каждые 10 с.
  `shutdown()` останавливает поток/задачи, шлёт `/shutdown`, закрывает Job.
- **Ключ и защита**: `ym_bridge.key` длиной ≥32 (hex), `httpGetLocalUtf8` шлёт
  заголовок `X-JewelFlow-Key`; `YmBridgeHandler._authorized()` отклоняет запросы с
  `Origin`, требует совпадения ключа (fail-closed), иначе 403/ошибка. Локальный
  HTTP слушает `127.0.0.1` на случайном порту; никаких консольных окон
  (`SW_HIDE`/`CREATE_NO_WINDOW`), stdout/stderr скрыты/логируются в файлы.

### `ym_bridge.py` — HTTP API

Обработчик `YmBridgeHandler(BaseHTTPRequestHandler)` (`ThreadingHTTPServer`,
daemon threads). `log_message` подавлен. `send_json(data,status)`. `do_GET`
(основные маршруты; состояние см. актуальный `ym_bridge.py`):

| Маршрут | Назначение / параметры / ответ |
|---|---|
| `/status` | `{status:"ok", authenticated, user, token_exists, bridge_version, pid, features:["tag","shutdown","soundcloud","vk"], vk_authenticated, vk_user, vk_message, vk_busy}` (Yandex-поля из глобалов, VK из `VK_SERVICE.status()`) |
| `/shutdown` | Останов моста (ответ ok, затем `server.shutdown()` в потоке) |
| `/auth` (POST) | Яндекс: JSON `{token, generation}` (ключ моста обязателен), `Client.init`, сохраняет DPAPI-токен, `{status,authenticated,user}`; GET → 405, устаревший generation → 409 |
| `/logout?generation=` | Яндекс: сбросить клиент/имя/флаг, удалить secure+legacy токены; при ошибке удаления → 500 `{status:"error",authenticated:false,message}` |
| `/search?q=` | Яндекс-поиск, JSON-массив `{id,title,artist,album,duration,has_thumbnail}` (до 30) |
| `/thumbnail?id=` | Обложка: `{thumb_path: ...}`; для `sc_`/`vk_` идёт в соответствующий сервис; числовой — Яндекс |
| `/lyrics?id=` | Текст для `ym_<digits>` (LRC/TEXT) |
| `/tag?path=&cover=&lyrics_file=&title=&artist=` | Встраивание тегов/обложки/лирики mutagen |
| `/download/status?id=` / `/download?id=` | Яндекс: прогресс/запуск `download_and_tag_track`; ответ `{status:"pending"/"ok"/"error", progress, path, cover_path, title, artist, album, duration, message}` |
| `/soundcloud/search?q=` | Поиск SoundCloud; JSON-массив результатов (`id":"sc_..."`, thumbnail key etc.) |
| `/soundcloud/download?id=` | Прогресс/запуск SoundCloud download (`download_status(id, soundcloud=True)`) |
| `/vk/auth?path=` | Импорт `session.dat` (DPAPI) в VK; `{status,authenticated,user,message}`, ошибки 400 |
| `/vk/logout` | Выход VK (`VK_SERVICE.logout()`) |
| `/vk/login` | Запуск Playwright входа (`VK_SERVICE.start_browser_login()`), возвращает status/authenticated/user/message/busy |
| `/vk/login/cancel` | Отмена входа (`VK_SERVICE.cancel_browser_login()`) |
| `/vk/search?q=&limit=&offset=` | Поиск VK; JSON-массив `{id:"vk_"+track.id,title,artist,album,duration,has_thumbnail}`; ошибки 401/404/502/500 |
| `/vk/download?id=&start=1` | Старт/статус VK download: `VK_SERVICE.download_status(track_id, restart=(start=="1"))`; JSON job `{status,progress,path,cover_path,title,artist,album,duration,message}` |
| `/vk/download/cancel?id=` | Отмена VK download (`cancel_download`) |
| неизвестный | 404/JSON error |

`do_POST` (для обратной совместимости/возможных POST-запросов) обрабатывает
`/download/status`, `/download` (Яндекс) и др.; C++ сейчас использует GET-варианты
`httpGetLocalUtf8`. Ошибки: JSON `{status:"error",message}` с кодами 400/401/404/500/502/504;
не логировать секреты/URL с токенами (используется `redact_url`/`sanitize`).

### Прогресс, отмена, асинхронность

- Поиск Яндекс/SC/VK запускается в C++ через `m_impl->runAsync` в отдельном потоке,
  результат публикуется под `searchMutex` с `searchSeq` (устаревшие ответы
  игнорируются); C++ ждёт `isBridgeRunning` до 30×300 мс, таймауты поиска:
  Яндекс 26 с, SoundCloud 90 с, VK 45 с. UI не блокируется.
- Загрузки: `YandexMusicManager::downloadTrackAsync` держит `downloadProgress`
  (`-2` нет, `-1` ожидание, 0..95 прогресс), опрашивает endpoint каждые 500 мс до
  5 минут; bridge запускает worker-поток, обновляет `DOWNLOAD_JOBS`; результат
  забирается `pollCompletedDownloads`, ошибки показываются notice. VK-отмена:
  `cancelDownloadAsync` → `/vk/download/cancel`; в UI клик по прогрессу VK-строки
  вызывает отмену; исправленный `restart` не позволяет повторно стартовать job при
  опросе после error.
- Обложки: `fetchThumbnailPath` — синхронный локальный HTTP GET (таймауты 4.5 с
  Яндекс / 25 с SoundCloud / 20 с VK), кэш; `CoverTextureCache` не даёт делать
  сетевые запросы в главном потоке (callback передаётся в фоновый decode worker,
  для `ym:`/`sc_`/`vk_` путь запрашивается через `YandexMusicManager::fetchThumbnailPath`
  из worker-потока; результат кэшируется).
- Все Python-ошибки сериализуются сообщениями; `AuthRequired`→401; C++ отображает
  `getAuthMessage/getVkAuthMessage`, не падает при обрыве моста (ошибки
  «Нет ответа от локального моста...»).
- Cancellation/search sequence: при смене источника/запроса `resetYandexSearch()`
  очищает результаты; `searchSeq` игнорирует устаревшие; `FileDialog`/VK login
  cancel events; `wait_for(0)` для анализа.

### Сборка и зависимости Python

- `requirements.txt`: `yandex-music==3.2.2`, `mutagen==1.48.1`, `requests==2.34.2`,
  `playwright==1.66.1`, `yt-dlp==2026.12.06`, `pycryptodomex==3.24.1`,
  `pyinstaller==6.22.3`. `requests` добавлен явно для VK-модулей (раньше был
  транзитивным); Playwright — для браузерного входа VK. `sounddevice`, `imageio-ffmpeg`,
  `psutil` из VKMusicTest не нужны основному плееру (в `vk_music/audio.py` остаётся
  ленивый `imageio_ffmpeg` для опционального ffmpeg; HLS без ffmpeg ограничен).
- Сборка моста: `python -m PyInstaller --onefile --noconsole --clean --noconfirm
  --collect-all playwright ym_bridge.py` (или `build_bridge.bat`, который копирует
  `dist\ym_bridge.exe` в `cmake-build-release`). `ym_bridge.spec`/spec-файл
  игнорируется git; `dist/` игнорируется. В Release CMake `configure_file`
  копирует `dist/ym_bridge.exe` в build dir; `configure_file` копирует
  `soundcloud_*.py`, `ym_bridge.py`, `vk_music/*.py` в build dir для dev-запуска;
  `scripts/pack-runtime.py` упаковывает `dist/ym_bridge.exe`, `SoundCloudNetworkHelper.exe`,
  Zapret-ассеты и ByeDPI в `jewelflow-runtime.bin` (RCDATA 501), который
  `EmbeddedRuntime` распаковывает в `%LOCALAPPDATA%/JewelFlow/runtime/<hash>`.
  Изменение любого Python-файла требует пересборки `dist/ym_bridge.exe` и
  последующей пересборки JewelPlayer, иначе runtime останется старым.
- При запуске на другом ПК нужны только `JewelPlayer.exe` + `jewelflow.ico`/
  ресурсы (runtime встроен); для работы моста — распакованный runtime, права
  пользователя для `%LOCALAPPDATA%`; SoundCloud Zapret/UAC требует прав
  администратора (helper), Playwright-вход VK требует установленный Edge/Chrome.

---

## 9. Производительность и оптимизация

### Частота кадров и режимы

В главном цикле `main.cpp` используется `FrameRate` (enum):

- `Paused = 4` FPS — окно свёрнуто/неактивно или нет активных задач;
- `Standard = 30` FPS — обычное воспроизведение/фоновая работа;
- `Panel = 60` FPS — активные панели/анимации/ввод (в т.ч. `discFlightProgress`,
  панели, редактор, `g_showSettingsWindow`, `caseBobbing`, `g_lyricsInspectMode`,
  `g_showTrackEditor`, `g_showYmAuthModal` (удалён), `io.WantTextInput`, notice);
- `Active = 120` FPS — активная инерция/анимации/перетаскивания/изменение размера
  (`isActivelyAnimating`, недавняя активность `<0.75 s`, открытый файловый диалог).
  В оконном/полноэкранном активном режиме `glfwSwapInterval(1)` + VSync; фактический
  FPS ограничивается VSync/таймером режима. Не убирать ограничения FPS в простое:
  это важная часть энергопотребления.

### CPU/GPU и кэширование

- **Сцена не перерисовывается каждый кадр без причины**: `g_windowNeedsRedraw`,
  `g_screenBlur.reusable`/background caching, стабильный фон при воспроизведении;
  перерисовка по событиям/анимациям/изменениям состояния. Не вызывать тяжёлый
  `renderShelf`/blur/FBO-проходы в idle-цикле.
- `CoverTextureCache` декодирует обложки в фоновом потоке, загружает в VRAM не более
  1 текстуры за кадр; очередь ограничена 4 обложками/4 МБ; кэш до 128 записей;
  placeholder-текстуры fallback создаются один раз.
- `CoverFetcher` и `LibraryLoader` работают в фоновых потоках (`std::jthread`),
  главный поток только забирает готовые результаты порциями (`takeParsedTracks(16)`,
  `takeScannedPaths(64)`); `PlaylistWriter` отдельный поток; не блокировать главный
  поток на диске/сети.
- `AudioEngine` loader — отдельный `std::jthread` (`loadWorker`), подготовка
  `PreparedTrack`/анализ нормализации не в UI-потоке. Анализ нормализации идёт через
  единый `normalizationWorker` (`std::jthread`, очередь задач, кооперативная отмена);
  `processDownloads` опрашивает `wait_for(0)` и не запускает анализ при выключенной
  нормализации. При выключенной нормализации `prepareFile` только ищет stamp в кэше,
  не декодируя файл.
- `ScreenBlur` (frozen glass) — 4 уровня downsample/upsample в `smallFBO/smallTex`
  (делители 4, 8, 16, 32; уровни 0..3, `kLevels=4`), `capture()` блитит
  backbuffer→1/4→1/8→1/16→1/32 и обратно; используется только для frosted-панелей/
  настроек/тултипов/меню и не должен вызываться на каждый кадр без нужды. `reusable`
  сбрасывается при смене темы/AA/треков/reflections; при изменении размера
  `ensure(w,h)` пересоздаёт FBO/текстуры. Blur-UV учитывают `DisplaySize`/
  `DisplayFramebufferScale`, а `capture()` отключает scissor/blend/color mask
  (`disableBlitClipping`).
- `RenderProfiler`/F3 (`src/RenderProfiler.hpp`, `renderDebugOverlay`) собирает
  статистику стадий (`RenderStage::Interface` и др.), draw calls/verts/время; не
  ломать при рефакторинге цикла.
- Память: ресурсы/текстуры/FBO освобождаются в `shutdown` (`CoverTextureCache`,
  `Renderer`, `ScreenBlur`, `g_yandexThumbnails`, `SmtcManager`, звуки); `RetiredSounds`
  освобождаются в `update()`; избегать утечек и роста кэшей (лимиты 128/512/5000).
- Многопоточность: `AudioEngine::m_loader`, `CoverTextureCache::m_worker`,
  `LibraryLoader::m_worker`, `PlaylistWriter`, `YandexMusicManager` async-задачи
  (`runAsync`, `shutdown` join), Python daemon threads. Общие данные защищены
  mutex/atomic; не убивать/не блокировать чужие процессы; не делать неограниченные
  потоки на каждую задачу.

### Известные проблемы производительности и меры

- В прошлом — лишние синхронные запросы/декодирование обложек в главном потоке,
  частые перерисовки/создание текстур, полный скан библиотеки; исправлялось
  вынесением в фоновые worker-потоки, ограничением загрузок за кадр и кэшами.
- Тяжёлый анализ VK-нормализации на каждый `prepareFile` создавал задержку запуска
  трека; исправлено кэшем `normalization-cache-v2.txt`, анализом только при включённой
  нормализации и единым фоновым `normalizationWorker` с кооперативной отменой;
  `normalization-cache-v2.txt` периодически уплотняется атомарной заменой.
- Не добавлять полноэкранные `glReadPixels`, постоянные blur-вызовы, лишние
  per-frame аллокации/потоки и тяжёлые сетевые вызовы в UI-поток.
- Реальные измерения из истории: время анализа нормализации композиции 10.7 МБ —
  первый анализ `237.60 мс` / `255.01 мс`, кэш-попадание `0.12 мс`; поиск VK через
  `VKService` — `Code80` ~1995 мс, `Whitehammer` ~1592 мс, русский «Кино» ~1906 мс;
  поиск/загрузка VK в UI — 30 результатов/скачивание 5 529 903 байт. Других
  достоверных FPS/CPU-замеров в истории нет; не выдумывать числа.

---

## 10. Сборка и распространение

### Требования и инструменты

- Windows 10/11 x64.
- Visual Studio 2022 BuildTools / MSVC 14.44 (папка в этой среде:
  `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat`).
- CMake (CLion-сборка: `C:\Program Files\JetBrains\CLion 2026.2.1\bin\cmake\win\x64\bin\cmake.exe`),
  Ninja (`C:\Program Files\JetBrains\CLion 2026.2.1\bin\ninja\win\x64\ninja.exe`),
  ctest из той же CMake.
- Python 3.14: `C:\Users\tezak\AppData\Local\Programs\Python\Python314\python.exe`.
  `python` в PATH может быть заглушкой Microsoft Store — всегда использовать полный
  путь или `%LOCALAPPDATA%\Programs\Python\Python314\python.exe`.
- Python-пакеты из `requirements.txt` (PyInstaller 6.22.3, Playwright и др.).
- Для VK/звука: при желании ffmpeg для HLS-remux (не обязателен для MP3/AAC);
  Edge/Chrome для Playwright-входа VK; права администратора для Zapret/UAC
  SoundCloud.
- CMake-проект (`project(JewelPlayer VERSION 1.4.3 LANGUAGES CXX C)`, C++20,
  `WIN32` target `JewelPlayer`): FetchContent GLFW 3.4, GLM 1.0.1, GLAD master,
  ImGui v1.90.4, FreeType VER-2-13-3, stb master. Подключаются `WIN32`/libs:
  `freetype`, `glfw`, `glm::glm`, `opengl32`, `comdlg32`, `gdi32`, `shell32`,
  `ole32`, `windowscodecs`, `winsqlite3`, `dwmapi`, `winmm`, `winhttp`, `crypt32`,
  `bcrypt`, `ws2_32`, `psapi`, `windowsapp`, `mfplat`, `mfreadwrite`, `mfuuid`.
- Ресурсы: `enable_language(RC)`; `configure_file` `resources/jewelflow.rc.in` →
  `jewelflow.rc`, `resources/jewelflow.ico` → build; `target_sources(JewelPlayer
  PRIVATE jewelflow.rc)`. `resources/jewelflow.rc.in` содержит `GLFW_ICON ICON`,
  `IDI_APP_ICON ICON`, `VS_VERSION_INFO`: ProductName/FileDescription `JewelFlow
  Player`, CompanyName `JewelFlow`, FileVersion/ProductVersion `1.4.3.0`,
  OriginalFilename `JewelPlayer.exe`. Иконка приложения — последняя версия
  `JewelFlow-Soft.ico` (светло-серый rounded square с J/play), пользователь просил
  заменить ею `JewelFlow-Matte`/первую розовую; файлы `resources/jewelflow.ico` и
  `.png` синхронизированы.
- CMake также копирует `ym_bridge.py`, `soundcloud_*.py`, `vk_music/*.py` в build
  dir для dev-запуска и `dist/ym_bridge.exe` → build для runtime; собирает
  `SoundCloudNetworkHelper` (C++ helper, линкует `ws2_32 advapi32 bcrypt`,
  включает сгенерированный `ZapretHashes.generated.hpp`); копирует Zapret/ByeDPI
  файлы, если они есть в `third_party/`; custom target `JewelFlowEmbeddedRuntime`
  вызывает `scripts/pack-runtime.py` для `jewelflow-runtime.bin`.
- `scripts/install-byedpi.ps1`, `scripts/install-zapret.ps1` скачивают сторонние
  бинарники (ByeDPI `ciadpi.exe`, Zapret `winws.exe`, WinDivert и пр.); сами
  бинарники/часть DLL/SYS/BIN в `.gitignore`; в Release runtime копируются в
  `publish/JewelFlow` и zip.

### Команды сборки и тестов

Release (из корня репозитория, PowerShell/cmd с vcvars64):

```powershell
$vc='C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
$nj='C:\Program Files\JetBrains\CLion 2026.2.1\bin\ninja\win\x64\ninja.exe'
cmd /c "`"$vc`" >nul && `"$nj`" -C cmake-build-release 2>&1"
& 'C:\Program Files\JetBrains\CLion 2026.2.1\bin\cmake\win\x64\bin\ctest.exe' --test-dir cmake-build-release --output-on-failure
git diff --check
```

- CMake-сборка обычно сама переконфигурируется при изменении CMakeLists/ресурсов;
  при ошибках ресурсов/конфигурации можно запустить `cmake --build`/повторный Ninja.
- Python-мост после изменений Python:
  `& "$env:LOCALAPPDATA\Programs\Python\Python314\python.exe" -m PyInstaller --onefile
  --noconsole --clean --noconfirm --collect-all playwright ym_bridge.py` (или
  `build_bridge.bat`), затем скопировать `dist\ym_bridge.exe` в
  `cmake-build-release\ym_bridge.exe` и пересобрать JewelPlayer (или дать CMake
  configure_file/runtime custom target подхватить новый dist exe). В этой среде
  `dist/ym_bridge.exe` после добавления Playwright ~71 861 611 байт; без Playwright
  ~27 935 818 байт.
- Проверка Python: `python -m py_compile ym_bridge.py vk_music\*.py`; модульный тест
  SoundCloud: `python -m unittest tests.test_soundcloud_downloader` (2 tests OK);
  `tests/test_vk_core.py` и `tests/vk_integration_check.py` — тесты исходного
  VKMusicTest (в JewelFlow не обязательно входят в CMake ctest).
- Debug-сборка: стандартный Debug-конфиг CMake/CLion (не Release); в Release
  включается `enable_language(RC)`/упаковка; тесты `jewelflow_tests` опция
  `JEWELFLOW_BUILD_TESTS` (в Release-сборке она включена/ctest 1/1).
- **Упаковка**: POST_BUILD `_pkg_commands` удаляет `publish/JewelFlow`, копирует
  `JewelPlayer.exe` + `jewelflow.ico` (в текущих правках), архивирует
  `JewelFlow-Release.zip` (zip содержит `JewelFlow/JewelPlayer.exe` и иконку),
  копирует exe/zip в `release/` (`release/JewelFlow/JewelPlayer.exe`,
  `release/JewelFlow-Release.zip`); локальная `release/JewelFlow/` может также
  содержать пользовательские данные/старый runtime — не путать с чистой архивной
  сборкой. Runtime (`ym_bridge.exe`, helper, Zapret, ByeDPI) встроен в exe как
  RCDATA, поэтому распространяемый `JewelPlayer.exe` самодостаточен (при первом
  запуске распакует runtime в `%LOCALAPPDATA%/JewelFlow/runtime/<id>`).
- Проверка версии/иконки: `Get-Item cmake-build-release\JewelPlayer.exe |
  Select-Object -ExpandProperty VersionInfo` (ProductName/FileDescription JewelFlow
  Player, CompanyName JewelFlow, версия 1.4.3.0), `ExtractAssociatedIcon`/PowerShell
  для проверки иконки. SMTC-идентификация проверялась через WinRT
  `GlobalSystemMediaTransportControlsSessionManager` (`SourceAppUserModelId =
  JewelFlow.Player`), `Get-StartApps` и ярлык меню «Пуск».

### Частые ошибки сборки

- **LNK1104 не удаётся открыть JewelPlayer.exe** — запущен экземпляр плеера держит
  exe. Не убивать чужой/пользовательский процесс без разрешения; попросить закрыть
  или использовать временный линк в `%TEMP%` для проверки. После закрытия повторить
  Ninja.
- **Python `ModuleNotFoundError`** — запускать с правильным `PYTHONPATH`/
  `cwd`, либо использовать полный путь Python314/PyInstaller; `python` из PATH может
  быть заглушкой Store.
- **CMake/PyInstaller**: `dist/ym_bridge.exe` может быть занят запущенным мостом —
  закрыть процесс плеера; `--noconfirm` перезаписывает dist. Перед релизом
  обязательно пересобрать dist после изменений Python и затем JewelPlayer.
- **`Resource`/иконка**: если `rc.exe` не перезапустился после замены ico, в
  CMakeLists добавлен `set_source_files_properties(... OBJECT_DEPENDS
  resources/jewelflow.ico)`; без этого Explorer/exe остаётся со старой иконкой.
- **UAC/SoundCloud**: helper hash должен присутствовать в env (исправленный
  `configure_helper_hash`), helper/UAC запускает `SoundCloudNetworkHelper.exe`;
  отсутствие прав/отказ UAC → Zapret-маршруты недоступны.
- **Playwright VK**: после изменения Python обязательно пересобрать packaged exe с
  `--collect-all playwright`; браузер Edge/Chrome должен быть установлен; без
  Playwright доступен только импорт `session.dat`.

---

## 11. История важных технических решений

Ниже — ключевые проблемы, которые уже решались. Это не «идеи», а зафиксированная
история; при изменении соответствующих мест проверять, не возвращается ли проблема.

### Релизы и интерфейс

- **v1.3.0 / v1.3.1 Calm Glass**: переход от тяжёлых теней/градиентов к матовым
  панелям, мягким скруглениям, единым `CalmGlassSurface/Field/Border`; настройки
  стали полноэкранным матовым экраном с frosted blur, затем — компактным списком
  в стиле Spotify с группами «Интерфейс/Графика/Звук». Позже раздел «Аккаунты» и
  inline-управление VK/Яндекс добавлены в тот же экран. Причина возвратов: сначала
  фон настроек был слишком прозрачным/синеватым, затем слишком плотным; после
  нескольких итераций выбрали нейтральный серый с едва заметным акцентом и alpha
  0.90 (тёмная позже 0.95), frosted blur через `ScreenBlur`/`DrawFrostedBackdrop`.
- **Фоны поиска/меню**: прозрачные `CalmGlassSurface` просвечивали сцену и
  выглядели «стеклянными», затем пробовали плотный `MatteSurface`, но отказались
  (слишком непрозрачно/не совпадало с островками). Итог: `GlassOverlaySurface`
  (accent 0.05, alpha 0.80) + frosted blur/единая капсула поиска; при открытых
  результатах нижняя граница капсулы поиска скрыта, поле/результаты выглядят
  соединёнными. Коэффициент акцента снижали 0.10→0.08→0.05 из-за «слишком много
  акцентного цвета».
- **Экран настроек и шестерёнка**: несколько раз меняли анимацию открытия
  (сначала раскрытие из шестерёнки/островка, затем без резервной верхней полосы;
  в итоге полноэкранный матовый фон + плавный вход). Модальные окна раньше имели
  двойные/съехавшие рамки — исправлено отключением native borders и одной рамкой
  `CalmGlassBorder` по frosted rect; в итоге меню аккаунтов вообще убрали из
  модалок в inline-настройки.
- **Кнопка авторизации в топбаре**: сначала показывала статус Яндекс/сервиса;
  владелец попросил убрать общий индикатор из топбара и перенести управление
  аккаунтами в настройки отдельными пунктами. Неиспользуемая legacy-функция
  `DrawYandexAuthButton` удалена; глобалы `g_showYmAuthModal`/`g_authModalVk` и
  сам auth modal удалены. Не возвращать кнопку в топбар без запроса.
- **Тултипы**: сначала стандартный `ImGui::SetTooltip` у курсора; затем
  фиксированное место около элемента (центр кнопки, gap 12, edge 8), свой фон,
  позднее frosted blur; пробовали акцентную рамку/вертикальную полоску — владелец
  сказал «перемудрил», оставили нейтральный glass-фон, padding 10/6, шрифт
  `g_fontUiSmallBold`, центрирование многострочного текста, alpha .88 + blur.
  Не возвращать акцентные полоски/сложный декор.
- **Genius-карточка**: сначала было отдельное ImGui-окно с `Tooltip`-флагом,
  было обрезание/цветные углы из-за несовпадения размеров/clipping; затем
  `ann.fragment` (поясняемый текст) убран по просьбе, крестик удалён; карточка
  переведена на ручной foreground drawlist с точным расчётом высоты по метрикам
  `ann.text`, фоном `CalmGlassSurface(0, cardAlpha, true)` + blur. Не возвращать
  fragment/крестик/ImGui-window без причины.
- **Караоке**: в v1.3.0 активная строка перестала увеличиваться при переходе на
  `LyricsLayout`; вернули 25%-увеличение через отдельные baked-шрифты 30/37/45
  (масштабирование базового шрифта давало мыло). Затем активная строка меняла
  переносы при увеличении — сделали предрасчёт переносов по активному шрифту и
  использовали одни и те же span'ы для active/inactive; высота/центрирование и
  ширина span пересчитываются фактическим шрифтом. Не менять baked-шрифты на
  runtime-масштабирование; не пересчитывать переносы только для активной строки.
- **Fallback-обложка**: исходная простая (градиент+кольцо) выглядела «хуёво»,
  затем сделали гранёный gemstone+play, владелец попросил проще «диск лежит в
  коробке, красиво»; итог — матовый графитовый фон с CD/виниловым акцентным диском
  (дорожки, блики, центр-этикетка/отверстие), без Play-треугольника. Последний
  запрос — убрать тени и обводку вокруг (удалены shadow/виньетка/рамки). Реальные
  обложки не затрагиваются. При тесте обложка подтягивалась CoverFetcher из сети,
  поэтому для проверки fallback нужен чистый кэш/офлайн-трек.

### Аудио, нормализация, производительность

- **Real-time нормализация → fixed-gain**: динамическая RMS/огибающая в `processAudio`
  звучала как постоянное понижение/скачки громкости; заменена на предварительный
  анализ трека и один фиксированный gain. Не возвращать динамический gain в
  `processAudio`.
- **Тихие треки**: target 0.13 RMS делал музыку слишком тихой; подняли до 0.24,
  затем пересчитали кэш через `normalization-cache-v2.txt` (старые значения 0.13
  нельзя использовать). Peak limit 0.98 и clamp 0.25..4.0 сохраняют отсутствие
  клиппинга; limiter в enhance — отдельная ступень.
- **Кэш анализа**: без кэша каждый запуск трека заново декодировал файл (задержка
  запуска); кэш по path+size+mtime рядом с exe убрал повторное сканирование.
  Для скачанных треков анализ делается асинхронно до `enqueueTrackForLoad`;
  ошибки не мешают добавить трек. Отмена VK-загрузки сначала перезапускалась на
  следующем опросе due `download_status` логики — исправлено флагом `restart`/
  `start=1`; не убирать его.
- **Кроссфейд/фейды**: 700 мс crossfade, fade-in/out через `ma_sound_set_fade*`;
  `m_fadingSound` ретайрится в `update` только не в `Paused`; на паузе сохраняется
  остаток fade/громкость, на resume stop-time/fade перенастраиваются miniaudio
  (иначе scheduled stopTime истекает во время паузы и уходящий трек пропадает).
  Нормализация применяется к обоим звукам через отдельные `NormGain`, чтобы не было
  скачка громкости на кроссфейде.
- **Old test audio/player**: `VKMusicTest` использовал mpv/ffmpeg/Playwright;
  в JewelFlow mpv/ffmpeg-плеер не переносились: воспроизведение только через
  `AudioEngine` (miniaudio + MediaFoundation). Не добавлять mpv/второй плеер.

### Сеть, сервисы, авторизация

- **SoundCloud UAC/Zapret**: без поднятого WinDivert-фильтра маршруты не работали
  (ошибка проверки доступных маршрутов). Причина конкретного случая — `return`
  внутри `for` в `configure_helper_hash()` не передавал hash helper'у, падало до
  `ShellExecuteW runas`; исправлено, helper пересобран/упакован. Ранее также
  отказывались от внешнего ffmpeg для HLS, использовали native HLS downloader;
  от глобальных proxy-изменений/route-less повторов отказались в пользу явных
  маршрутов и `retry_after`. Таймауты/временные файлы: уникальные temp-файлы в
  целевой папке, закрытие дескрипторов перед `os.replace`, очистка stale jobs.
- **Появление «Неизвестное приложение» в Windows 11**: одного `AppUserModelID`/
  `VERSIONINFO` оказалось недостаточно; добавлены AppUserModelId в HKCU, Start Menu
  ярлык с AUMID/иконкой, PKEY на окне, SetCurrentProcessExplicitAppUserModelID до
  COM. Иконка exe не обновлялась после замены `.ico` из-за отсутствия зависимости
  RC-объекта от `.ico` — добавлен `OBJECT_DEPENDS`. Не удалять эти механизмы.
- **VK поиск**: до фикса брался `metadata.playlist` («Found in text» с 1 треком);
  VK отдаёт несколько блоков в `metadata.playlists`. Исправлен точный поиск класса
  `CatalogBlock__search_global_audios` и выбор search-блока с максимальным списком,
  пагинация через nextOffset. Не возвращать приоритет `metadata.playlist` и не
  использовать regex по подстроке класса (header содержит похожее имя).
- **VK авторизация**: ручной импорт DPAPI `session.dat` — основной стабильный
  путь; Playwright-вход (`AuthManager.login`) перенесён и подключён через `/vk/login`
  + cancel, но требует Edge/Chrome, увеличивает exe до ~71.8 МБ и не тестировался
  с реальным вводом аккаунта. Playwright установлен `playwright==1.66.1`; при
  отказе от браузерного входа нужно удалить зависимость/сборку с `--collect-all`
  и endpoint'ы, но сохранить импорт файла сессии.
- **VK/Яндекс аккаунты в UI**: попытки модального окна (сначала непрозрачная
  плашка, затем frosted blur, исправление рамки, цветные статусы) не устроили
  владельца; итог — убрать модалку полностью, inline-контролы в настройках.
  Причина бага «Управлять около Яндекса ничего не делает» — коллизия ImGui ID
  одинаковых кнопок `Управлять` у VK и Яндекса (PushID(label) решил); в inline
  это уже не актуально, но при добавлении повторяющихся кнопок всегда PushID.
- **Историческая ошибка восстановления**: при массовой замене auth modal скрипт
  случайно заменил диапазон от первого `if (g_showYmAuthModal)` внутри
  `drawSettingsScreen` до `if (now < g_noticeUntil)`, повредив ~1428 строк
  `main.cpp`. Восстановлено из snapshot blob
  `2242bdbf447d04219ce2199566ce65b867c54697` (368824 байта, 7090 строк) из
  OpenCode snapshot репозитория; повреждённая копия —
  `%TEMP%\opencode\main_damaged.cpp`. После этого модалка заменялась строго по
  маркеру `// ------------------ МОДАЛЬНОЕ ОКНО АВТОРИЗАЦИИ`; запрещено делать
  глобальные текстовые замены по короткому `if (g_showYmAuthModal)` без проверки
  уникальности/контекста.

### Сборка/окружение

- MSVC+CMake: включён RC для `jewelflow.rc`; `YandexMusicManager.cpp` и
  `AudioEngine.cpp` используют WinAPI/MediaFoundation; при изменениях
  `CMakeLists.txt` CMake переконфигурируется. Python-мост упаковывается
  PyInstaller onefile; `dist/ym_bridge.exe` должен пересобираться до CMake
  runtime bundle. При запущенном JewelPlayer линковка exe невозможна (LNK1104) —
  закрывать приложение, не убивать процесс без разрешения.

---

## 12. Предпочтения владельца проекта

Устойчивые требования, следующие из истории взаимодействия:

- **Производительность и ресурсы**: минимум CPU/GPU в простое и при свёрнутом
  окне, ограничение FPS, отсутствие лишних перерисовок, фоновых потоков, сетевых
  вызовов/диска в UI-потоке; быстрый запуск треков и отсутствие задержек из-за
  повторного анализа (кэш). Не жертвовать оптимизациями ради «красивых» тяжёлых
  эффектов.
- **Внешний вид**: спокойный, минималистичный, цельный стиль JewelFlow/Calm Glass;
  матовые нейтральные поверхности, мягкие скругления, тонкие рамки, сдержанный
  акцент; без тяжёлых теней, неоновых вспышек, вычурных градиентов и «iOS-капсул»
  без необходимости. Светлая и тёмная темы должны выглядеть одинаково аккуратно;
  прозрачные панели — с настоящим frosted-размытием, не «просто прозрачные».
- **Анимации**: плавные, быстрые, ненавязчивые; без резких скачков/вспышек;
  растворение/фейд вместо «корзины» и подпрыгиваний; не задерживать появление
  важных элементов (обложка в доке видна быстро, во время полёта).
- **Простота и удобство**: управление аккаунтами — прямо в настройках, без лишних
  модальных окон; подсказки — около кнопки, читаемые и без перегруза; настройки
  сохраняются мгновенно; интерфейс понятен без инструкции.
- **Зависимости**: не добавлять лишние библиотеки/процессы/окна; использовать уже
  выбранные (C++20/OpenGL/ImGui/miniaudio/Python bridge). Новые зависимости
  (например Playwright) — только по явной необходимости и с пониманием размера
  дистрибутива/сложности; не менять язык/библиотеки переносимого сервиса без
  причины.
- **Сохранение функциональности**: не ломать существующие механики (локальные
  треки, SoundCloud/Яндекс/VK, плейлисты, нормализация, караоке, Genius, SMTC,
  настройки, иконка/идентичность) ради рефакторинга; существующие форматы
  данных/users settings должны оставаться совместимыми; не удалять чужие
  пользовательские данные.
- **Код**: минимальные хирургические изменения, не переписывать работающее без
  необходимости; не оставлять «игрушечных»/избыточных обёрток; сохранять стиль
  проекта (русские UI-строки/комментарии, единый `CalmGlass`, enum/структуры);
  проверять сборкой/тестами/скриншотами, честно сообщать о непроверенном; не
  коммитить/не пушить без запроса.

---

## 13. Текущее состояние разработки

### Статус git и сборки (на 2026-12-21)

- Ветка/remote: `main`, релиз `v1.4.3`; рабочее дерево после релизного коммита чистое.
- Релиз `v1.4.3` включил стабилизацию v1.4.2: равномерную рулетку, shuffle bag с
  историей, истинный crossfade 700 мс с предзагрузкой, оценку караоке LRCLIB,
  эпицентр цветовой волны по видимой полке, единую навигацию и очистку legacy.
- `v1.4.2` остался на `7ab3557`; `v1.4.1` — на `0b9b23e`, `v1.4.0` — на `16ddf3b`.
- Чистая Release-сборка `JewelPlayer.exe` + `jewelflow_tests` прошла; `ctest` 1/1,
  Python unittest 24 OK (1 skipped), упакованное приложение запускается и корректно
  закрывается, `git diff --check` без ошибок. Аудиальное наложение crossfade вживую
  не прослушивалось (проверены тайминги/логика и запуск).
- `release/` и `cmake-build-release/` содержат артефакты сборки; `jewelflow-runtime.bin`
  встроен в exe.

### Что реализовано и проверено

- **Ядро**: локальная библиотека/плейлисты/настройки, 3D-полка, док, аудио
  (miniaudio/MediaFoundation), DSP enhance, fixed-gain нормализация с кэшем,
  очередь/shuffle/repeat/seek/кроссфейд, SMTC, кастомная безрамочная оболочка,
  Calm Glass UI, поиск/контекстные меню с frosted-фоном, редактор трека, караоке,
  Genius-карточка, тултипы, настройки, иконка/AppUserModelId/Start Menu ярлык.
- **VK Music**: копия/адаптация пакета, мост `/vk/*`, inline-управление в настройках,
  поиск (с исправленной пагинацией/блоками), обложки, скачивание MP3, HLS/remux
  (при наличии ffmpeg), встраивание тегов/обложек mutagen, нормализация,
  библиотека/плейлист, браузерный вход Playwright (запуск/отмена проверены; реальный
  ввод пользователем — нет), импорт `session.dat`.
- **Проверки из истории**: Release/ctest core 1/1 (включая проверки форматов,
  `Normalization.hpp`, `MiniLyricsTransition.hpp`); Python unittest:
  `test_yandex_bridge.py` 9 OK (DPAPI/миграция/logout/устаревший generation),
  `test_vk_service.py` 13 OK (отмена на всех этапах, очистка temp, сохранность
  существующего файла, HLS/ffmpeg remux на реальном AAC/MPEG-TS, AAC rejection,
  close во время загрузки), `test_soundcloud_downloader.py` 2 OK; VK auth/поиск
  Code80/Whitehammer/русский через сервис, UI-поиск Code80 (30), скачивание
  5 529 903 байт, воспроизведение/перезапуск/перемотка 0:00→1:08, нормализация
  0.888873, отмена через сервис; UAC-исправление (helper hash) и packaged bridge
  tests; скриншоты настроек/аккаунтов/модалок/тултипов/караоке/меню.

### Что требует дополнительной проверки / известные ограничения

- UI-отмена загрузки VK кликом по прогрессу не проверялась отдельным скриншотом;
  удаление VK-трека из библиотеки и полный цикл «удалить/повторно добавить» тоже
  не перепроверялись после последних изменений.
- Реальный интерактивный вход VK через Playwright (ввод логина/пароля/2FA в
  открытом браузере) не выполнялся; проверены launch/cancel.
- Полные сетевые регрессии SoundCloud и Яндекс Музыки после последних изменений
  VK/настроек не перепроверялись (SoundCloud unit tests проходили ранее; Яндекс
  отображался подключённым в скриншотах). UAC-реальный клик SoundCloud не
  тестировался после фикса helper.
- HLS VK: fMP4/нестандартные варианты не поддержаны; без ffmpeg HLS-remux
  недоступен; реальные тестовые VK-треки были MP3.
- Inline-секция «Аккаунты» при 800p требует прокрутки (добавлены инпуты/кнопки);
  в светлой теме визуально не проверялась. `DrawYandexAuthButton` и пустая
  `DrawMatteFinish` удалены при стабилизации.
- Новая fallback-обложка «диск в коробке» и её финальный вариант без теней/рамок
  визуально проверялись ограниченно (тестовый трек подтягивал сетевую обложку);
  нужен чистый offline-тест/кэш.
- Временные/тестовые файлы и скрипты (`%TEMP%\opencode\jf_*`, `vk_e2e*`,
  `main_damaged.cpp`, `new_auth_modal.txt`, `new_accounts_settings.txt` и т.д.)
  не входят в проект и не должны коммититься; `src/main.cpp` восстановлен после
  ошибочной массовой замены, проверяйте diff перед коммитом.
- Не путать `release/JewelFlow/` (может содержать старый exe/runtime и
  пользовательские файлы) с чистой упаковкой `cmake-build-release/publish/JewelFlow`
  и zip.

### С какого действия продолжать

1. Проверить актуальный `git status`/diff (не перезаписывать незакоммиченные
   изменения пользователя).
2. Для новых изменений Python: пересобрать `dist/ym_bridge.exe` PyInstaller с
   `--collect-all playwright`, затем JewelPlayer Release, ctest и
   `git diff --check`.
3. Проверить inline-настройки аккаунтов в обоих состояниях (подключён/не подключён)
   и после перезапуска; при необходимости подправить компоновку/скролл.
4. Провести оставшиеся реальные проверки VK/SC/Яндекс и fallback-обложки, затем
   (по отдельному запросу) подготовить новый релиз.

---

## 14. Планы дальнейшего развития

Это обсуждавшиеся направления, а не реализованные функции; не смешивать с текущим
кодом.

- **Разделение монолитного `main.cpp` на компоненты**: вынести логику поиска/онлайн-
  источников, настроек, библиотеки, редактора, караоке/лирики и UI-хелперов в
  отдельные `.cpp/.hpp`; уменьшить связность глобального состояния; сохранить
  производительность и текущий визуальный стиль.
- **Единый MusicBridge для трёх сервисов**: в будущем один постоянный Python-процесс
  с общей служебной частью (HTTP/локальный протокол, авторизация, загрузки,
  кэши, прогресс/отмена) вместо разрастающегося `ym_bridge.py`; выделить сервисы
  в отдельные импортируемые модули (VK уже оформлен как `vk_music/service.py` без
  CLI/HTTP/глобального состояния; SoundCloud/Яндекс пока живут в `ym_bridge.py`).
  Нужно аккуратно разделить бизнес-логику, сетевой слой и транспорт, но не
  переписывать работающие сетевые алгоритмы без причины.
- **Оптимизация Python-зависимостей/размера runtime**: Playwright сильно увеличивает
  `ym_bridge.exe`; обсудить отдельную поставку браузерного входа/необязательный
  helper, ленивую распаковку/отдельный компонент, при этом сохранив импорт
  `session.dat`. SoundCloud/Byedpi/Zapret ассеты и helper также увеличивают runtime;
  следить, чтобы в дистрибутив не попадали `data/session.dat`, browser profile,
  cookies и тестовые файлы.
- **Улучшение архитектуры приложения**: более чёткое разделение модели/UI/аудио,
  тестируемость чистых функций, дальнейшая оптимизация кэшей/потоков; возможно
  вынос части настроек/плеера в отдельные классы без изменения поведения.
- **Прочие планы из истории**: дальнейшая шлифовка fallback-обложек/UI, удаление
  legacy-кода (`DrawYandexAuthButton`), проверка и улучшение HLS/форматов VK,
  сохранение высокой производительности и визуальной целостности; новые крупные
  фичи — только по явному запросу владельца.

---

## Проверка документа

Документ создан без изменения исходного кода приложения. При расхождении истории и
текущих исходников ориентироваться на актуальные файлы `src/`, `vk_music/`,
`ym_bridge.py`, `CMakeLists.txt` и `requirements.txt`. Секреты/токены/cookies в
документ намеренно не включены.


