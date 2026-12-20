"""Библиотека пользователя VK: свои аудиозаписи, плейлисты и их содержимое."""
from __future__ import annotations

from typing import Optional

from .client import VKClient
from .models import Playlist, SearchResult, Track


class LibraryService:
    def __init__(self, client: VKClient) -> None:
        self.client = client

    def my_tracks(self, limit: int = 50, offset: int = 0) -> SearchResult:
        return self.client.my_tracks(limit=limit, offset=offset)

    def playlists(self) -> list[Playlist]:
        return self.client.playlists()

    def playlist_tracks(self, playlist_id: str, limit: int = 50, offset: int = 0) -> tuple[Optional[Playlist], SearchResult]:
        return self.client.playlist_tracks(playlist_id, limit=limit, offset=offset)

    def lookup_track(self, track_id: str) -> Track:
        return self.client.lookup_track(track_id)
