"""Модели данных VK Music Test. Не содержат секретов и не сериализуют служебные ключи."""
from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Optional


@dataclass
class Track:
    id: str
    owner_id: int
    audio_id: int
    artist: str
    title: str
    duration: Optional[int] = None
    album: Optional[str] = None
    cover_url: Optional[str] = None
    format: Optional[str] = None
    bitrate: Optional[int] = None
    available: bool = True
    # Служебные данные сессии: никогда не попадают в JSON/логи.
    _hashes: str = field(default="", repr=False, compare=False)
    _album_ref: Optional[tuple[int, int, str]] = field(default=None, repr=False, compare=False)

    def public(self) -> dict[str, Any]:
        return {
            "id": self.id,
            "owner_id": self.owner_id,
            "audio_id": self.audio_id,
            "artist": self.artist,
            "title": self.title,
            "duration": self.duration,
            "album": self.album,
            "cover_url": self.cover_url,
            "format": self.format,
            "bitrate": self.bitrate,
            "available": self.available,
        }


@dataclass
class Playlist:
    id: str
    owner_id: int
    title: str
    description: Optional[str] = None
    cover_url: Optional[str] = None
    track_count: Optional[int] = None
    _raw: dict[str, Any] = field(default_factory=dict, repr=False, compare=False)

    def public(self) -> dict[str, Any]:
        return {
            "id": self.id,
            "owner_id": self.owner_id,
            "title": self.title,
            "description": self.description,
            "cover_url": self.cover_url,
            "track_count": self.track_count,
        }


@dataclass
class SearchResult:
    tracks: list[Track]
    total_returned: int
    next_offset: Optional[Any]
    query: Optional[str] = None
