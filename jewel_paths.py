"""Единые стабильные пути данных JewelFlow (Python-сторона).

Должны совпадать с C++ StoragePaths.cpp. Все скачанные треки, кэши и
конфигурация находятся в %LOCALAPPDATA%/JewelFlow (или в изолированном
каталоге JEWELFLOW_DATA_DIR / JewelFlowIsolated для тестов).
"""
from __future__ import annotations

import os
from pathlib import Path


def data_root() -> Path:
    override = os.environ.get("JEWELFLOW_DATA_DIR", "").strip()
    if override:
        return Path(override)
    local = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
    isolated = os.environ.get("JEWELFLOW_ISOLATED", "") not in ("", "0")
    return Path(local) / ("JewelFlowIsolated" if isolated else "JewelFlow")


def layout() -> dict[str, Path]:
    root = data_root()
    music = root / "Music"
    cache = root / "Cache"
    config = root / "Config"
    database = root / "Database"
    return {
        "data_root": root,
        "music_root": music,
        "music_yandex": Path(os.environ.get("JEWELFLOW_MUSIC_YANDEX") or (music / "Yandex")),
        "music_soundcloud": Path(os.environ.get("JEWELFLOW_MUSIC_SOUNDCLOUD") or (music / "SoundCloud")),
        "music_vk": Path(os.environ.get("JEWELFLOW_MUSIC_VK") or (music / "VK")),
        "cache_root": cache,
        "cache_covers": Path(os.environ.get("JEWELFLOW_COVERS_DIR") or (cache / "Covers")),
        "cache_lyrics": Path(os.environ.get("JEWELFLOW_LYRICS_CACHE_DIR") or (cache / "Lyrics")),
        "cache_normalization": Path(os.environ.get("JEWELFLOW_NORMALIZATION_DIR") or (cache / "Normalization")),
        "database_root": database,
        "config_root": config,
        "runtime_root": root / "runtime",
    }


def ensure_layout() -> dict[str, Path]:
    paths = layout()
    for key in ("music_yandex", "music_soundcloud", "music_vk", "cache_covers",
                "cache_lyrics", "cache_normalization", "database_root", "config_root"):
        paths[key].mkdir(parents=True, exist_ok=True)
    return paths
