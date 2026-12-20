# 🎧 JewelFlow Player

Локальный и онлайн-аудиоплеер с 3D-полкой в виде коробок от CD — вместо скучного списка треков.

<p align="center">
  <img width="1380" height="749" alt="JewelFlow Player" src="docs/screenshot-1.4.0.jpg" />
</p>

<div align="center">
  <img src="https://img.shields.io/badge/PLATFORM-333333?style=for-the-badge" alt="Platform"><img src="https://img.shields.io/badge/WINDOWS-0078D6?style=for-the-badge" alt="Windows">&nbsp;&nbsp;&nbsp;&nbsp;<img src="https://img.shields.io/badge/C%2B%2B-333333?style=for-the-badge" alt="C++"><img src="https://img.shields.io/badge/20-00599C?style=for-the-badge" alt="20">&nbsp;&nbsp;&nbsp;&nbsp;<img src="https://img.shields.io/badge/OPENGL-333333?style=for-the-badge" alt="OpenGL"><img src="https://img.shields.io/badge/3.3%2B-5586A4?style=for-the-badge" alt="3.3+">&nbsp;&nbsp;&nbsp;&nbsp;<img src="https://img.shields.io/badge/DEAR%20IMGUI-333333?style=for-the-badge" alt="Dear ImGui"><img src="https://img.shields.io/badge/UI-1D1D1D?style=for-the-badge" alt="UI">&nbsp;&nbsp;&nbsp;&nbsp;<img src="https://img.shields.io/badge/AUDIO-MINIAUDIO-orange?style=for-the-badge" alt="miniaudio">
</div>

## Основные возможности

- **Уникальный интерфейс** — объёмная полка с коробками-обложками, плавной прокруткой и Calm Glass-оформлением.
- **Оптимизация** — ленивая загрузка обложек в VRAM с LRU-кэшем, адаптивная частота кадров и энергосбережение в простое.
- **Локальная медиатека** — добавление файлов и папок, поиск по библиотеке, сортировка, очереди, перемешивание и повтор.
- **Яндекс Музыка, SoundCloud и VK Music** — поиск, прослушивание и скачивание треков прямо из плеера.
- **Мини-караоке** — синхронизированный текст на главном экране: три строки между полкой и доком или боковой режим с переносом строк у последнего бокса.
- **Полноэкранное караоке** — текст на обороте 3D-бокса, подсветка активной строки, автопоиск текстов (LRCLIB/Genius) и аннотации Genius.
- **Редактор трека** — правый клик по боксу: изменение метаданных, выбор и встраивание обложки и текста в MP3, FLAC, OGG и M4A.
- **Настройки** — светлая и тёмная темы, жирный шрифт, сглаживание (2x MSAA / FXAA / выкл.), отражения, параллакс, плавный переход между треками, нормализация громкости и улучшение звука.
- **Аккаунты** — вход в VK Music через браузер или файл сессии, подключение Яндекс Музыки по токену, управление сессиями.
- **Адаптивный интерфейс** — масштабирование настроек и основных панелей под большой экран, плавная прокрутка и минималистичные иконки.
- **Интеграция с Windows** — медиа-клавиши и SMTC, системные уведомления о треках, горячие клавиши.

## Используемые компоненты

- [miniaudio](https://github.com/mackron/miniaudio) — аудиовыход и микширование.
- [GLFW](https://www.glfw.org/), [Dear ImGui](https://github.com/ocornut/imgui), [GLM](https://github.com/g-truc/glm), [stb](https://github.com/nothings/stb) — окно, интерфейс, математика и работа с изображениями.
- Python-мост `ym_bridge.py` и пакет `vk_music` на базе `yandex-music`, `requests`, `playwright`, `yt-dlp`, `mutagen`, `pycryptodomex`; упаковка через PyInstaller.
- Windows Media Foundation — декодирование аудио.

## Скачивание

1. Скачайте последний архив из раздела [Releases](../../releases).
2. Распакуйте архив.
3. Запустите `JewelPlayer.exe` — встроенный runtime для Яндекс Музыки, SoundCloud и VK Music извлекается автоматически.

### SoundCloud

Выберите SoundCloud рядом со строкой поиска. При первом запросе плеер проверяет прямое подключение; если поиск или CDN недоступны, используется встроенный помощник ByeDPI или WinDivert. В крайнем случае можно указать прокси в `%LOCALAPPDATA%\JewelFlow\SoundCloud\proxy.txt`. Потоки MP3/M4A сохраняются без перекодирования.

### VK Music

Выберите VK Music рядом со строкой поиска и войдите в аккаунт в настройках — через браузер или файл сессии. Поиск, прослушивание и скачивание работают через встроенный мост `vk_music`; сессия, кэш и обложки хранятся в `%LOCALAPPDATA%\JewelFlow\VK`.

## Сборка из исходников

Требования: Windows 10/11, Visual Studio 2022 с C++ workload, CMake 3.20+ и Python 3.12+.

```powershell
./scripts/install-byedpi.ps1
./scripts/install-zapret.ps1
python -m pip install -r requirements.txt
python -m PyInstaller --noconfirm --onefile --noconsole ym_bridge.py
cmake -S . -B cmake-build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build cmake-build-release
```

После сборки `release/JewelFlow-Release.zip` содержит один `JewelPlayer.exe`. При первом запуске встроенные компоненты моста и сетевых помощников распаковываются в `%LOCALAPPDATA%\JewelFlow\runtime`.

## Где хранятся данные

| Что | Где |
|---|---|
| Плейлист | `playlist.txt` рядом с `JewelPlayer.exe` |
| Настройки | `settings.cfg` рядом с `JewelPlayer.exe` |
| Встроенные компоненты и кэши | `%LOCALAPPDATA%\JewelFlow\runtime` |
| Токен Яндекс Музыки | `%LOCALAPPDATA%\JewelFlow\ym_token.txt` |
| Данные VK Music | `%LOCALAPPDATA%\JewelFlow\VK` |
| Прокси SoundCloud (опционально) | `%LOCALAPPDATA%\JewelFlow\SoundCloud\proxy.txt` |

## Горячие клавиши

- `Space` — воспроизведение / пауза.
- `Ctrl+Right`, `N`, `.` — следующий трек.
- `Ctrl+Left`, `P`, `,` — предыдущий трек.
- `Left` / `Right` — перемотка на ±5 секунд (`Shift` — ±15 секунд).
- `Up` / `Down` — громкость, `M` — выключить звук.
- `S` — случайный порядок, `Ctrl+R` или `T` — режим повтора.
- `L` — оборот бокса с текстом песни, `R` — рулетка случайного трека.
- `Ctrl+F` или `/` — быстрый поиск, `Ctrl+O` — добавить файлы, `Ctrl+Shift+O` — добавить папку.
- `F1` — список горячих клавиш, `F3` — монитор производительности, `Esc` — закрыть или сбросить.
