"""Сервис поиска музыки VK (тонкая обёртка над VKClient)."""
from __future__ import annotations

from .client import VKClient
from .models import SearchResult


class SearchService:
    def __init__(self, client: VKClient) -> None:
        self.client = client

    def search(self, query: str, limit: int = 20, offset: int = 0) -> SearchResult:
        return self.client.search(query, limit=limit, offset=offset)
