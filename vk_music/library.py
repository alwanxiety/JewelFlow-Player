"""Библиотека пользователя VK: свои аудиозаписи, плейлисты и их содержимое.

Здесь же находится локальный постраничный кэш метаданных библиотеки VK.
Кэш хранится отдельно для каждого аккаунта, читается без сети/авторизации и
обновляется атомарно после каждой успешно полученной страницы.
"""
from __future__ import annotations

import bisect
import json
import os
import threading
import time
from pathlib import Path
from typing import Any, Optional

from .client import VKClient
from .models import Playlist, SearchResult, Track

LIBRARY_PAGE_SIZE = 100
LIBRARY_CACHE_VERSION = 1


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


def _normalize_entry(entry: Any) -> Optional[dict[str, Any]]:
    if not isinstance(entry, dict):
        return None
    raw_id = str(entry.get("id") or "").strip()
    title = str(entry.get("title") or "").strip()
    if not raw_id or not title:
        return None
    try:
        owner_id = int(entry.get("owner_id"))
        audio_id = int(entry.get("audio_id"))
    except (TypeError, ValueError):
        return None
    duration: Optional[int]
    try:
        duration = int(entry["duration"]) if entry.get("duration") is not None else None
    except (TypeError, ValueError):
        duration = None
    if duration is not None and duration <= 0:
        duration = None
    album = entry.get("album")
    if not isinstance(album, str) or not album:
        album = None
    cover_url = entry.get("cover_url")
    if not isinstance(cover_url, str) or not cover_url.startswith("https://"):
        cover_url = None
    fmt = entry.get("format")
    if not isinstance(fmt, str) or not fmt:
        fmt = None
    bitrate: Optional[int]
    try:
        bitrate = int(entry["bitrate"]) if entry.get("bitrate") is not None else None
    except (TypeError, ValueError):
        bitrate = None
    artist = entry.get("artist")
    if not isinstance(artist, str) or not artist.strip():
        artist = "Неизвестный исполнитель"
    return {
        "id": raw_id,
        "owner_id": owner_id,
        "audio_id": audio_id,
        "artist": artist,
        "title": title,
        "duration": duration,
        "album": album,
        "cover_url": cover_url,
        "format": fmt,
        "bitrate": bitrate,
        "available": bool(entry.get("available", False)),
    }


def _entry_from_track(track: Track) -> Optional[dict[str, Any]]:
    if isinstance(track, dict):
        return _normalize_entry(track)
    try:
        return _normalize_entry(track.public())
    except Exception:
        return None


class LibraryCache:
    """Постраничный JSON-кэш библиотеки одного VK-аккаунта.

    Страницы хранятся под ключом фактического offset первой страницы. Это
    позволяет пропускать промежуточные страницы (прыжок в конец списка) и всё
    равно собирать срезы в стабильном порядке. Файл читается/пишется только
    локально; сетевых вызовов здесь нет.
    """

    def __init__(self, data_dir: Path, account_id: int, page_size: int = LIBRARY_PAGE_SIZE) -> None:
        self.data_dir = Path(data_dir)
        self.account_id = int(account_id)
        self.page_size = max(1, int(page_size))
        self.path = self.data_dir / "library" / f"vk_library_{self.account_id}.json"
        self._lock = threading.RLock()
        self._signature: Optional[tuple[int, int]] = None
        self._pages: dict[int, list[dict[str, Any]]] = {}
        self._end_bound: Optional[int] = None
        self._complete = False
        self._total: Optional[int] = None
        self._next_offset = 0
        self._loaded_count = 0
        self._updated_at = 0.0
        self._cover_index: dict[str, str] = {}
        self._needs_full_sync = False
        self._dirty = False
        self._pending_page_saves = 0
        self._checkpoint_interval = 1
        self._checkpoint_saves = 0
        self._load_if_needed()

    # --- чтение/загрузка ---
    def _stat_signature(self) -> Optional[tuple[int, int]]:
        try:
            st = self.path.stat()
            return (int(st.st_mtime_ns), int(st.st_size))
        except OSError:
            return None

    def _reset_empty(self) -> None:
        self._pages = {}
        self._end_bound = None
        self._complete = False
        self._total = None
        self._next_offset = 0
        self._loaded_count = 0
        self._updated_at = 0.0
        self._cover_index = {}
        self._needs_full_sync = False
        self._dirty = False
        self._pending_page_saves = 0
        self._checkpoint_interval = 1
        self._checkpoint_saves = 0

    def _load_if_needed(self) -> None:
        with self._lock:
            signature = self._stat_signature()
            if signature == self._signature:
                return
            self._signature = signature
            self._reset_empty()
            if signature is None:
                return
            try:
                raw = self.path.read_text(encoding="utf-8")
                data = json.loads(raw)
            except Exception:
                # Повреждённый кэш безопасно игнорируем: аудиофайлы и обложки
                # лежат отдельно и остаются доступными.
                return
            if not isinstance(data, dict):
                return
            try:
                version = int(data.get("version") or 0)
                file_account = int(data.get("account_id"))
            except (TypeError, ValueError):
                return
            if version != LIBRARY_CACHE_VERSION or file_account != self.account_id:
                return
            pages_raw = data.get("pages")
            if not isinstance(pages_raw, dict):
                return
            pages: dict[int, list[dict[str, Any]]] = {}
            for key, value in pages_raw.items():
                try:
                    start = int(key)
                except (TypeError, ValueError):
                    continue
                if start < 0 or not isinstance(value, list):
                    continue
                items: list[dict[str, Any]] = []
                seen: set[str] = set()
                for raw_entry in value:
                    entry = _normalize_entry(raw_entry)
                    if entry is None or entry["id"] in seen:
                        continue
                    seen.add(entry["id"])
                    items.append(entry)
                if items:
                    pages[start] = items
            end_bound_raw = data.get("end_bound")
            end_bound: Optional[int]
            try:
                end_bound = int(end_bound_raw) if end_bound_raw is not None else None
            except (TypeError, ValueError):
                end_bound = None
            if end_bound is not None and end_bound < 0:
                end_bound = None
            try:
                updated_at = float(data.get("updated_at") or 0.0)
            except (TypeError, ValueError):
                updated_at = 0.0
            self._pages = pages
            self._end_bound = end_bound
            self._updated_at = updated_at
            self._needs_full_sync = bool(data.get("needs_full_sync"))
            self._recompute_locked()

    def _recompute_locked(self) -> None:
        seen: set[str] = set()
        cover_index: dict[str, str] = {}
        intervals: list[tuple[int, int]] = []
        for start, items in self._pages.items():
            if not items:
                continue
            intervals.append((int(start), int(start) + len(items)))
            for entry in items:
                track_id = str(entry.get("id") or "")
                if not track_id:
                    continue
                seen.add(track_id)
                url = entry.get("cover_url")
                if url and track_id not in cover_index:
                    cover_index[track_id] = url
        self._loaded_count = len(seen)
        self._cover_index = cover_index
        intervals.sort()
        cursor = 0
        for start, end in intervals:
            if start > cursor:
                break
            if end > cursor:
                cursor = end
            if self._end_bound is not None and cursor >= self._end_bound:
                cursor = self._end_bound
                break
        if self._end_bound is not None:
            if cursor >= self._end_bound:
                self._complete = True
                self._total = self._end_bound
                self._next_offset = self._end_bound
            else:
                self._complete = False
                self._total = None
                self._next_offset = cursor
        else:
            self._complete = False
            self._total = None
            self._next_offset = cursor

    # --- запись ---
    def flush(self) -> bool:
        with self._lock:
            if not self._dirty:
                return True
            return self._save_locked()

    def mark_needs_full_sync(self) -> bool:
        with self._lock:
            self._load_if_needed()
            if self._needs_full_sync:
                return True
            old_flag = self._needs_full_sync
            old_dirty = self._dirty
            old_signature = self._signature
            self._needs_full_sync = True
            if not self._save_locked():
                self._needs_full_sync = old_flag
                self._dirty = old_dirty
                self._signature = old_signature
                return False
            return True

    def _save_locked(self) -> bool:
        payload = {
            "version": LIBRARY_CACHE_VERSION,
            "account_id": self.account_id,
            "page_size": self.page_size,
            "complete": bool(self._complete and not self._needs_full_sync),
            "needs_full_sync": bool(self._needs_full_sync),
            "total": self._total,
            "end_bound": self._end_bound,
            "next_offset": self._next_offset,
            "loaded_count": self._loaded_count,
            "updated_at": self._updated_at,
            "pages": {str(offset): self._pages[offset] for offset in sorted(self._pages) if self._pages[offset]},
        }
        tmp: Optional[Path] = None
        try:
            self.path.parent.mkdir(parents=True, exist_ok=True)
            tmp = self.path.with_name(f"{self.path.name}.{os.getpid()}.{threading.get_ident()}.tmp")
            tmp.write_text(json.dumps(payload, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
            os.replace(tmp, self.path)
            tmp = None
            self._signature = self._stat_signature()
            self._dirty = False
            self._pending_page_saves = 0
            return True
        except Exception:
            if tmp is not None:
                try:
                    tmp.unlink(missing_ok=True)
                except OSError:
                    pass
            return False

    def insert_page(self, offset: int, tracks: Any, *, terminal: bool = False) -> bool:
        offset = max(0, int(offset))
        items: list[dict[str, Any]] = []
        seen: set[str] = set()
        for raw in tracks or []:
            entry = _entry_from_track(raw)
            if entry is None or entry["id"] in seen:
                continue
            seen.add(entry["id"])
            items.append(entry)
        with self._lock:
            self._load_if_needed()
            old_had_page = offset in self._pages
            old_page = self._pages.get(offset)
            old_end_bound = self._end_bound
            old_updated_at = self._updated_at
            old_dirty = self._dirty
            old_pending = self._pending_page_saves
            if items:
                self._pages[offset] = items
            else:
                self._pages.pop(offset, None)
            if terminal:
                candidate = offset + len(items)
                if self._end_bound is None or candidate < self._end_bound:
                    self._end_bound = candidate
            self._updated_at = time.time()
            self._recompute_locked()
            self._dirty = True
            self._pending_page_saves += 1
            if terminal or self._pending_page_saves >= self._checkpoint_interval:
                if not self._save_locked():
                    if old_had_page:
                        self._pages[offset] = old_page
                    else:
                        self._pages.pop(offset, None)
                    self._end_bound = old_end_bound
                    self._updated_at = old_updated_at
                    self._recompute_locked()
                    self._dirty = old_dirty
                    self._pending_page_saves = old_pending
                    return False
                self._checkpoint_saves += 1
                if self._checkpoint_saves >= 3:
                    self._checkpoint_interval = min(32, self._checkpoint_interval * 2)
            return True

    def apply_incremental(self, fetched: Any, *, terminal: bool = False) -> dict[str, Any]:
        """Применить дискретно полученную выборку треков к кэшу.

        При terminal=True выборка считается полным снимком библиотеки и заменяет
        кэш целиком. При terminal=False безопасно применяются только однозначные
        изменения: новые треки в начале, перенос треков в начало и обновление
        метаданных. При пропусках, перестановках или удалениях в проверенном
        префиксе старый кэш сохраняется, а sync запрашивает полную сверку.
        """
        fetched_items: list[dict[str, Any]] = []
        seen_fetched: set[str] = set()
        for raw in fetched or []:
            entry = _entry_from_track(raw)
            if entry is None or entry["id"] in seen_fetched:
                continue
            seen_fetched.add(entry["id"])
            fetched_items.append(entry)
        n = len(fetched_items)
        fetched_ids = {entry["id"] for entry in fetched_items}
        with self._lock:
            self._load_if_needed()
            old_pages = {
                int(start): [dict(entry) for entry in items]
                for start, items in self._pages.items()
                if items
            }
            old_end_bound = self._end_bound
            old_needs_full_sync = bool(self._needs_full_sync)
            old_pos_by_id: dict[str, int] = {}
            old_entries: list[tuple[int, dict[str, Any]]] = []
            for start in sorted(old_pages):
                for index, entry in enumerate(old_pages[start]):
                    track_id = str(entry.get("id") or "")
                    if not track_id or track_id in old_pos_by_id:
                        continue
                    pos = start + index
                    old_pos_by_id[track_id] = pos
                    old_entries.append((pos, entry))
            old_entries.sort(key=lambda item: item[0])
            old_by_pos = {pos: entry for pos, entry in old_entries}
            old_ids = set(old_pos_by_id)
            old_complete = (
                bool(self._complete)
                and old_end_bound is not None
                and len(old_entries) == old_end_bound
                and all(pos == idx for idx, (pos, _) in enumerate(old_entries))
            )

            def _make_pages(positions: dict[int, dict[str, Any]]) -> dict[int, list[dict[str, Any]]]:
                pages: dict[int, list[dict[str, Any]]] = {}
                sorted_positions = sorted(positions)
                run: list[int] = []
                runs: list[list[int]] = []
                for pos in sorted_positions:
                    if run and pos == run[-1] + 1:
                        run.append(pos)
                    else:
                        if run:
                            runs.append(run)
                        run = [pos]
                if run:
                    runs.append(run)
                for run_positions in runs:
                    run_start = run_positions[0]
                    for offset in range(0, len(run_positions), self.page_size):
                        chunk = run_positions[offset:offset + self.page_size]
                        page_start = run_start + offset
                        pages[page_start] = [positions[pos] for pos in chunk]
                return pages

            def _finish(
                new_positions: dict[int, dict[str, Any]],
                new_end_bound: Optional[int],
                *,
                added: int,
                removed: int,
                reordered: int,
                clear_needs_flag: bool,
            ) -> dict[str, Any]:
                new_pages = _make_pages(new_positions)
                old_updated_at = self._updated_at
                flag_changed = clear_needs_flag and self._needs_full_sync
                changed = new_pages != old_pages or new_end_bound != old_end_bound or flag_changed
                if clear_needs_flag:
                    self._needs_full_sync = False
                if changed:
                    self._pages = new_pages
                    self._end_bound = new_end_bound
                    self._updated_at = time.time()
                    self._recompute_locked()
                    if not self._save_locked():
                        self._pages = old_pages
                        self._end_bound = old_end_bound
                        self._needs_full_sync = old_needs_full_sync
                        self._updated_at = old_updated_at
                        self._recompute_locked()
                        return {
                            "changed": False,
                            "added": 0,
                            "removed": 0,
                            "reordered": 0,
                            "added_count": 0,
                            "removed_count": 0,
                            "reordered_count": 0,
                            "loaded_count": int(self._loaded_count),
                            "complete": bool(self._complete and not self._needs_full_sync),
                            "total": self._total,
                            "next_offset": int(self._next_offset),
                            "needs_full_sync": bool(self._needs_full_sync),
                            "save_failed": True,
                        }
                return {
                    "changed": bool(changed),
                    "added": added,
                    "removed": removed,
                    "reordered": reordered,
                    "added_count": added,
                    "removed_count": removed,
                    "reordered_count": reordered,
                    "loaded_count": int(self._loaded_count),
                    "complete": bool(self._complete and not self._needs_full_sync),
                    "total": self._total,
                    "next_offset": int(self._next_offset),
                    "needs_full_sync": bool(self._needs_full_sync),
                    "save_failed": False,
                }

            def _ambiguous() -> dict[str, Any]:
                # Неоднозначное изменение: состав кэша мог измениться, но по частичной
                # выборке нельзя отличить удаление от перемещения. Сохраняем старый кэш
                # и запрашиваем полную сверку.
                if not self._needs_full_sync:
                    self._needs_full_sync = True
                    self._save_locked()
                return {
                    "changed": False,
                    "added": 0,
                    "removed": 0,
                    "reordered": 0,
                    "added_count": 0,
                    "removed_count": 0,
                    "reordered_count": 0,
                    "loaded_count": int(self._loaded_count),
                    "complete": False,
                    "total": self._total,
                    "next_offset": int(self._next_offset),
                    "needs_full_sync": True,
                }

            if terminal:
                new_positions = {index: entry for index, entry in enumerate(fetched_items)}
                added = sum(1 for entry in fetched_items if entry["id"] not in old_ids)
                removed = sum(1 for tid in old_ids if tid not in fetched_ids)
                return _finish(
                    new_positions, n, added=added, removed=removed,
                    reordered=0, clear_needs_flag=True)

            if old_needs_full_sync:
                return _ambiguous()

            if not old_entries:
                new_positions = {index: entry for index, entry in enumerate(fetched_items)}
                return _finish(
                    new_positions, old_end_bound, added=n, removed=0,
                    reordered=0, clear_needs_flag=True)

            old0_entry = old_by_pos.get(0)
            if old0_entry is None:
                if any(entry["id"] in old_ids for entry in fetched_items):
                    return _ambiguous()
                new_positions = {index: entry for index, entry in enumerate(fetched_items)}
                shift = n
                for pos, entry in old_entries:
                    new_positions[pos + shift] = entry
                new_end_bound = old_end_bound + shift if old_end_bound is not None else None
                return _finish(
                    new_positions, new_end_bound, added=n, removed=0,
                    reordered=0, clear_needs_flag=True)

            old0_id = old0_entry["id"]
            try:
                old0_fetch_idx = next(
                    index for index, entry in enumerate(fetched_items)
                    if entry["id"] == old0_id)
            except StopIteration:
                if any(entry["id"] in old_ids for entry in fetched_items):
                    return _ambiguous()
                new_positions = {index: entry for index, entry in enumerate(fetched_items)}
                shift = n
                for pos, entry in old_entries:
                    new_positions[pos + shift] = entry
                new_end_bound = old_end_bound + shift if old_end_bound is not None else None
                return _finish(
                    new_positions, new_end_bound, added=n, removed=0,
                    reordered=0, clear_needs_flag=True)

            head_items = fetched_items[:old0_fetch_idx]
            head_old_ids = {
                entry["id"] for entry in head_items if entry["id"] in old_ids
            }

            if not old_complete:
                # Неполный кэш: новая выборка должна последовательно продолжить уже
                # загруженное начало без пропусков и перестановок.
                if head_old_ids:
                    return _ambiguous()
                expected = 0
                for entry in fetched_items[old0_fetch_idx:]:
                    if entry["id"] not in old_pos_by_id:
                        return _ambiguous()
                    pos = old_pos_by_id[entry["id"]]
                    if pos != expected:
                        return _ambiguous()
                    expected += 1
                delta = n - expected
                new_positions = {
                    index: entry for index, entry in enumerate(fetched_items)
                }
                for pos, entry in old_entries:
                    if pos >= expected:
                        new_positions[pos + delta] = entry
                new_end_bound = (
                    old_end_bound + delta if old_end_bound is not None else None
                )
                added = sum(1 for entry in fetched_items if entry["id"] not in old_ids)
                return _finish(
                    new_positions, new_end_bound, added=added, removed=0,
                    reordered=0, clear_needs_flag=True)

            old_count = len(old_entries)
            expected = 0

            for entry in fetched_items[old0_fetch_idx:]:
                track_id = entry["id"]
                while expected < old_count and old_by_pos[expected]["id"] in head_old_ids:
                    expected += 1
                if track_id not in old_pos_by_id:
                    # Новый трек в середине выборки меняет порядок: без полной
                    # сверки применить его нельзя.
                    return _ambiguous()
                pos = old_pos_by_id[track_id]
                if pos != expected:
                    # Пропуск/перестановка внутри полного кэша: по одной странице
                    # нельзя отличить удаление от перемещения в конец.
                    return _ambiguous()
                expected += 1

            result: list[dict[str, Any]] = list(fetched_items)
            for pos in range(old_count):
                entry = old_by_pos[pos]
                track_id = entry["id"]
                if track_id in fetched_ids:
                    continue
                result.append(entry)
            new_positions = {index: entry for index, entry in enumerate(result)}
            added = sum(1 for entry in fetched_items if entry["id"] not in old_ids)
            reordered = len(head_old_ids)
            return _finish(
                new_positions, len(result), added=added, removed=0,
                reordered=reordered, clear_needs_flag=True)

    def all_entries(self) -> list[dict[str, Any]]:
        """Все сохранённые записи в порядке позиций, включая разреженные страницы."""
        with self._lock:
            self._load_if_needed()
            positions: dict[int, dict[str, Any]] = {}
            seen_ids: set[str] = set()
            for start, items in sorted(self._pages.items()):
                for offset, entry in enumerate(items):
                    track_id = str(entry.get("id") or "")
                    if not track_id or track_id in seen_ids:
                        continue
                    positions[int(start) + offset] = entry
                    seen_ids.add(track_id)
            return [positions[pos] for pos in sorted(positions)]

    def cached_ids(self) -> set[str]:
        with self._lock:
            self._load_if_needed()
            ids: set[str] = set()
            for items in self._pages.values():
                for entry in items:
                    track_id = str(entry.get("id") or "")
                    if track_id:
                        ids.add(track_id)
            return ids

    def contains_id(self, track_id: str) -> bool:
        raw = str(track_id or "").strip()
        if not raw:
            return False
        candidates = {raw}
        if raw.startswith("vk_"):
            candidates.add(raw[3:])
        else:
            candidates.add("vk_" + raw)
        with self._lock:
            self._load_if_needed()
            for items in self._pages.values():
                for entry in items:
                    if str(entry.get("id") or "") in candidates:
                        return True
            return False

    # --- чтение среза ---
    def slice(self, offset: int, limit: int) -> tuple[list[dict[str, Any]], bool]:
        offset = max(0, int(offset))
        limit = max(1, int(limit))
        with self._lock:
            self._load_if_needed()
            if self._end_bound is not None and offset >= self._end_bound:
                return [], True
            effective_end = offset + limit
            if self._end_bound is not None:
                effective_end = min(effective_end, self._end_bound)
            if effective_end <= offset:
                return [], True
            intervals = sorted(
                (start, start + len(items), items)
                for start, items in self._pages.items()
                if items
            )
            result: list[dict[str, Any]] = []
            pos = offset
            while pos < effective_end:
                best: Optional[tuple[int, int, list[dict[str, Any]]]] = None
                for start, end, items in intervals:
                    if start <= pos < end and (best is None or start >= best[0]):
                        best = (start, end, items)
                if best is None:
                    return result, False
                start, end, items = best
                take_end = min(end, effective_end)
                result.extend(items[pos - start:take_end - start])
                pos = take_end
            return result, pos >= effective_end

    def has_more(self, offset: int, returned: int) -> bool:
        with self._lock:
            self._load_if_needed()
            end = int(offset) + max(0, int(returned))
            if self._end_bound is not None and end >= self._end_bound:
                return False
            if self._complete:
                return end < int(self._total or 0)
            return True

    def snapshot(self) -> dict[str, Any]:
        with self._lock:
            self._load_if_needed()
            return {
                "account_id": self.account_id,
                "page_size": self.page_size,
                "loaded_count": self._loaded_count,
                "total": self._total,
                "complete": bool(self._complete and not self._needs_full_sync),
                "needs_full_sync": bool(self._needs_full_sync),
                "next_offset": self._next_offset,
                "updated_at": self._updated_at,
                "end_bound": self._end_bound,
            }

    def cover_url(self, track_id: str) -> str:
        raw = str(track_id or "")
        if raw.startswith("vk_"):
            raw = raw[3:]
        if not raw:
            return ""
        with self._lock:
            self._load_if_needed()
            return self._cover_index.get(raw, "")

    def exists(self) -> bool:
        try:
            return self.path.is_file()
        except OSError:
            return False
