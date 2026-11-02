# 🎧 JewelFlow Player

**Текущая версия: 1.2.0**

Локальный аудиоплеер, главной идеей которого является полка с CD-боксами, вместо привычного скучного списка треков.

<p align="center">
  <img width="1380" height="800" alt="Снимок экрана 2026-10-18 015509" src="https://github.com/user-attachments/assets/7918fb67-6a41-42a8-bebb-3bcbc7a0b154" />
</p>

<div align="center">

<img src="https://img.shields.io/badge/PLATFORM-333333?style=for-the-badge" alt="Platform"><img src="https://img.shields.io/badge/WINDOWS-0078D6?style=for-the-badge" alt="Windows">&nbsp;&nbsp;&nbsp;&nbsp;<img src="https://img.shields.io/badge/C%2B%2B-333333?style=for-the-badge" alt="C++"><img src="https://img.shields.io/badge/20-00599C?style=for-the-badge" alt="20">&nbsp;&nbsp;&nbsp;&nbsp;<img src="https://img.shields.io/badge/OPENGL-333333?style=for-the-badge" alt="OpenGL"><img src="https://img.shields.io/badge/3.3%2B-5586A4?style=for-the-badge" alt="3.3+">&nbsp;&nbsp;&nbsp;&nbsp;<img src="https://img.shields.io/badge/DEAR%20IMGUI-333333?style=for-the-badge" alt="Dear ImGui"><img src="https://img.shields.io/badge/UI-1D1D1D?style=for-the-badge" alt="UI">&nbsp;&nbsp;&nbsp;&nbsp;<img src="https://img.shields.io/badge/AUDIO-MINIAUDIO-orange?style=for-the-badge" alt="miniaudio">

</div>

## Основные фичи

- **Уникальный интерфейс:** интерактивная карусель визуального отображения треков в виде пластиковых боксов.
- **Высокий уровень оптимизации:** несмотря на привлекательный внешний вид, потребление ресурсов остаётся минимальным. Обложки загружаются в VRAM лениво и вытесняются по LRU.
- **Удобство:** быстрый автопоиск текста для треков с режимом караоке и другие улучшения, создающие *user experience* привычных стриминговых платформ.
- **Редактор трека:** правый клик по боксу → «Редактор трека» — можно выбрать обложку и вставить текст или ссылку Genius / LRCLIB. Обложка и текст вшиваются прямо в метаданные MP3, FLAC, OGG и M4A.
- **Интеграции:** возможность использования каталога Яндекс Музыки для прослушивания.

---

## Используемые компоненты

- [miniaudio](https://github.com/mackron/miniaudio) — легковесная библиотека для работы со звуком в реальном времени.
- [GLFW](https://www.glfw.org/), [Dear ImGui](https://github.com/ocornut/imgui), [GLM](https://github.com/g-truc/glm), [stb](https://github.com/nothings/stb).
- [yandex-music](https://github.com/MarshalX/yandex-music-api) и [mutagen](https://mutagen.readthedocs.io/) — для моста Яндекс Музыки.

---

## Скачивание

- Скачайте последнюю версию из раздела **Releases** этого репозитория.
- Распакуйте архив в удобное место.
- Откройте `JewelPlayer.exe` (трогать `ym_bridge.exe` не нужно — приложение запускает его само).

---

## Сборка из исходников

Требования: Windows 10/11, Visual Studio 2022 (C++ workload), CMake ≥ 3.20.

```bat
cmake -S . -B cmake-build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build cmake-build-release
```

Для интеграции с Яндекс Музыкой сначала соберите мост:

```bat
build_bridge.bat
```

Скрипт создаст `dist/ym_bridge.exe`; Release-сборка автоматически положит его в пакет.

---

## Где хранятся данные

| Что | Где |
|---|---|
| Плейлист | `playlist.txt` рядом с `JewelPlayer.exe` |
| Настройки | `settings.cfg` рядом с `JewelPlayer.exe` |
| Кэш обложек / текстов | `covers_cache/`, `lyrics_cache/` рядом с exe |
| Кэш Яндекс Музыки | `yandex_cache/` рядом с exe |
| Токен Яндекс Музыки | `%LOCALAPPDATA%\JewelFlow\ym_token.txt` |
| Секрет локального моста | `ym_bridge.key` рядом с exe |

Токен и ключ **не коммитятся в git** и не должны попадать в релизный архив.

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
