# 🎧 JewelFlow Player

Локальный аудиоплеер, главной идеей которого является полка с CD-боксами, вместо привычного скучного списка треков.

<p align="center">
  <img width="1380" height="800" alt="JewelFlow Player" src="docs/screenshot-1.3.0.jpg" />
</p>

<div align="center">

<img src="https://img.shields.io/badge/PLATFORM-333333?style=for-the-badge" alt="Platform"><img src="https://img.shields.io/badge/WINDOWS-0078D6?style=for-the-badge" alt="Windows">&nbsp;&nbsp;&nbsp;&nbsp;<img src="https://img.shields.io/badge/C%2B%2B-333333?style=for-the-badge" alt="C++"><img src="https://img.shields.io/badge/20-00599C?style=for-the-badge" alt="20">&nbsp;&nbsp;&nbsp;&nbsp;<img src="https://img.shields.io/badge/OPENGL-333333?style=for-the-badge" alt="OpenGL"><img src="https://img.shields.io/badge/3.3%2B-5586A4?style=for-the-badge" alt="3.3+">&nbsp;&nbsp;&nbsp;&nbsp;<img src="https://img.shields.io/badge/DEAR%20IMGUI-333333?style=for-the-badge" alt="Dear ImGui"><img src="https://img.shields.io/badge/UI-1D1D1D?style=for-the-badge" alt="UI">&nbsp;&nbsp;&nbsp;&nbsp;<img src="https://img.shields.io/badge/AUDIO-MINIAUDIO-orange?style=for-the-badge" alt="miniaudio">

</div>

## Основные фичи

- **Уникальный интерфейс:** интерактивная карусель визуального отображения треков в виде пластиковых боксов.
- **Высокий уровень оптимизации:** несмотря на привлекательный внешний вид, потребление ресурсов остаётся минимальным. Обложки загружаются в VRAM лениво и вытесняются по LRU.
- **Тексты и караоке:** быстрый автопоиск текста, синхронизированные строки и пояснения к строкам Genius во всплывающей карточке.
- **Редактор трека:** правый клик по боксу → «Редактор трека» — можно выбрать обложку и вставить текст или ссылку Genius / LRCLIB. Обложка и текст вшиваются прямо в метаданные MP3, FLAC, OGG и M4A.
- **SoundCloud:** поиск и загрузка треков прямо из плеера; при необходимости подбирается рабочий маршрут подключения.
- **Интеграции:** возможность использования каталога Яндекс Музыки для прослушивания.

---

## Используемые компоненты

- [miniaudio](https://github.com/mackron/miniaudio) — легковесная библиотека для работы со звуком в реальном времени.
- [GLFW](https://www.glfw.org/), [Dear ImGui](https://github.com/ocornut/imgui), [GLM](https://github.com/g-truc/glm), [stb](https://github.com/nothings/stb).
- [yandex-music](https://github.com/MarshalX/yandex-music-api), [mutagen](https://mutagen.readthedocs.io/) и [yt-dlp](https://github.com/yt-dlp/yt-dlp) — для работы с Яндекс Музыкой и SoundCloud.

---

## Скачивание

- Скачайте последнюю версию из раздела **Releases** этого репозитория.
- Распакуйте архив в удобное место.
- Запустите `JewelPlayer.exe` — всё необходимое для работы Яндекс Музыки и SoundCloud уже встроено в приложение.

---

### SoundCloud

Выберите SoundCloud рядом со строкой поиска. При первом запросе JewelFlow проверяет прямое подключение. Если поиск или чтение аудио с CDN недоступны, приложение может использовать встроенный ByeDPI или локальный помощник WinDivert; при необходимости можно указать резервный прокси через `%LOCALAPPDATA%\JewelFlow\SoundCloud\proxy.txt`.

Доступные потоки MP3 и M4A сохраняются без перекодирования.

## Сборка из исходников

Требования: Windows 10/11, Visual Studio 2022 (C++ workload), CMake ≥ 3.20.

Для Яндекс Музыки и SoundCloud установите зависимости Python (`yandex-music`, `mutagen`, `yt-dlp`, `pycryptodomex`, `pyinstaller`) и соберите мост:

```powershell
./scripts/install-byedpi.ps1
./scripts/install-zapret.ps1
python -m PyInstaller --noconfirm --onefile --noconsole ym_bridge.py
cmake -S . -B cmake-build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build cmake-build-release
```

Пакет `release/JewelFlow-Release.zip` содержит один `JewelPlayer.exe`. При запуске он распаковывает мост, сетевые компоненты и их лицензионные уведомления в `%LOCALAPPDATA%\JewelFlow\runtime`.

---

## Где хранятся данные

| Что | Где |
|---|---|
| Плейлист | `playlist.txt` рядом с `JewelPlayer.exe` |
| Настройки | `settings.cfg` рядом с `JewelPlayer.exe` |
| Встроенные компоненты и кэши | `%LOCALAPPDATA%\JewelFlow\runtime` |
| Токен Яндекс Музыки | `%LOCALAPPDATA%\JewelFlow\ym_token.txt` |

---

## Горячие клавиши

Полный список доступен по **F1** прямо в приложении. Основное:

- `Пробел` — воспроизведение / пауза
- `Ctrl+→` / `N` / `.` — следующий трек; `Ctrl+←` / `P` / `,` — предыдущий
- `←` / `→` — перемотка ±5 сек (`Shift` — ±15 сек)
- `↑` / `↓` — громкость, `M` — mute
- `S` — shuffle, `Ctrl+R` / `T` — режим повтора
- `L` — текст песни (оборот 3D-бокса), `R` — рулетка
- `Ctrl+F` / `/` — поиск, `Ctrl+O` — добавить файлы, `Ctrl+Shift+O` — папку
- `F1` — справка, `F3` — монитор производительности, `Esc` — закрыть/сбросить
