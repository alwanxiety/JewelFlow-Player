import json
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from vk_music.diagnostics import AuthRequired, VKError
from vk_music.models import SearchResult, Track
from vk_music.service import (
    LIBRARY_SYNC_MAX_RETRIES,
    LIBRARY_SYNC_MAX_RETRY_WAIT,
    VKService,
)


class FakeDiag:
    def emit(self, *args, **kwargs):
        return None


class RecordingVKClient:
    """Mock VK client with separate counters for metadata/auth/cover/audio calls."""

    def __init__(self, *, total=0, account_id=42, title_prefix="Track",
                 cover_url=None):
        self.account_id = account_id
        self.total = total
        self.title_prefix = title_prefix
        self.cover_url = cover_url
        self.counts = {"metadata": 0, "covers": 0, "auth": 0, "audio": 0}
        self.metadata_calls = []
        self.cancel_events = []
        self.hook = None
        self._lock = threading.Lock()

    def _make_track(self, index):
        cover = self.cover_url
        if callable(cover):
            cover = cover(index)
        return Track(
            id=f"1_{index + 1}",
            owner_id=1,
            audio_id=index + 1,
            artist=f"Artist {index}",
            title=f"{self.title_prefix} {index}",
            duration=60 + index,
            album=f"Album {index // 10}",
            cover_url=cover,
        )

    def authenticate(self):
        with self._lock:
            self.counts["auth"] += 1
        return 42

    def my_tracks(self, limit=50, offset=0, cancel_event=None):
        with self._lock:
            self.counts["metadata"] += 1
            self.metadata_calls.append((int(offset), int(limit)))
            self.cancel_events.append(cancel_event)
        if cancel_event is not None and cancel_event.is_set():
            raise VKError("CANCELLED", "Запрос отменён", stage="library", retryable=False)
        hook = self.hook
        if hook is not None:
            hook(int(offset), int(limit), cancel_event)
        if cancel_event is not None and cancel_event.is_set():
            raise VKError("CANCELLED", "Запрос отменён", stage="library", retryable=False)
        if offset >= self.total:
            page = []
        else:
            end = min(self.total, offset + int(limit))
            page = [self._make_track(i) for i in range(offset, end)]
        next_offset = offset + len(page) if len(page) == int(limit) else None
        return SearchResult(tracks=page, total_returned=len(page), next_offset=next_offset)

    def lookup_track(self, track_id):
        with self._lock:
            self.counts["metadata"] += 1
        raise AssertionError("lookup_track must not be called for library/cache flows")

    def cached_track(self, track_id):
        return None

    def search(self, *args, **kwargs):
        raise AssertionError("search must not be called")

    def resolve_audio(self, track):
        with self._lock:
            self.counts["audio"] += 1
        raise AssertionError("audio must not be requested by library sync/page")

    def close(self):
        pass


class MutableLibraryVKClient(RecordingVKClient):
    """Recording mock whose library order/content can be edited between syncs."""

    def __init__(self, tracks=(), *, account_id=42):
        super().__init__(total=len(tracks), account_id=account_id)
        self.tracks = list(tracks)

    def my_tracks(self, limit=50, offset=0, cancel_event=None):
        with self._lock:
            self.counts["metadata"] += 1
            self.metadata_calls.append((int(offset), int(limit)))
            self.cancel_events.append(cancel_event)
        if cancel_event is not None and cancel_event.is_set():
            raise VKError("CANCELLED", "Запрос отменён", stage="library", retryable=False)
        hook = self.hook
        if hook is not None:
            hook(int(offset), int(limit), cancel_event)
        if cancel_event is not None and cancel_event.is_set():
            raise VKError("CANCELLED", "Запрос отменён", stage="library", retryable=False)
        start = max(0, int(offset))
        limit = max(1, int(limit))
        with self._lock:
            page = list(self.tracks[start:start + limit])
        next_offset = start + len(page) if len(page) == limit else None
        return SearchResult(tracks=page, total_returned=len(page), next_offset=next_offset)


class ExplodingVKClient:
    """Any network/VK call is an immediate failure, and is counted."""

    def __init__(self):
        self.account_id = None
        self.counts = {"metadata": 0, "covers": 0, "auth": 0, "audio": 0}

    def authenticate(self):
        self.counts["auth"] += 1
        raise AssertionError("authenticate must not be called")

    def my_tracks(self, *args, **kwargs):
        self.counts["metadata"] += 1
        raise AssertionError("my_tracks must not be called")

    def lookup_track(self, *args, **kwargs):
        self.counts["metadata"] += 1
        raise AssertionError("lookup_track must not be called")

    def cached_track(self, *args, **kwargs):
        return None

    def search(self, *args, **kwargs):
        self.counts["metadata"] += 1
        raise AssertionError("search must not be called")

    def resolve_audio(self, *args, **kwargs):
        self.counts["audio"] += 1
        raise AssertionError("resolve_audio must not be called")

    def close(self):
        pass


def configure_account(service, account_id=42, *, authenticated=True):
    service._authenticated = authenticated
    service._account_id = account_id if authenticated else None
    service._last_account_id = account_id
    service._auth_checked = True
    if authenticated:
        service._user_name = f"VK ID {account_id}"
        service._auth_message = "Аккаунт VK подключён"
    service._session_expired = False
    service._auth_stopped = False
    service._auth_stop_message = ""
    service._auth_retry_until = 0.0


def new_service(data_dir):
    service = VKService(data_dir=Path(data_dir), diag=FakeDiag())
    service.music_dir = Path(data_dir) / "music"
    service.covers_dir = Path(data_dir) / "covers"
    return service


def make_service(data_dir, account_id=42, client=None):
    service = new_service(data_dir)
    configure_account(service, account_id)
    if client is None:
        client = RecordingVKClient(account_id=account_id)
    client.account_id = account_id
    service.client = client
    return service, client


def wait_until(predicate, timeout=8.0, message="condition was not met"):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(0.01)
    raise AssertionError(message)


def wait_sync_finished(service, timeout=10.0):
    def done():
        state = service.library_sync_status()
        if state.get("status") != "idle" and not state.get("running"):
            return state
        return None
    return wait_until(done, timeout=timeout, message="library sync did not finish")


def write_library_cache(data_dir, account_id=42, total=0, *, prefix="Cached",
                        cover_url=None):
    pages = {}
    for index in range(total):
        page_start = (index // 100) * 100
        cover = cover_url(index) if callable(cover_url) else cover_url
        pages.setdefault(str(page_start), []).append({
            "id": f"1_{index + 1}",
            "owner_id": 1,
            "audio_id": index + 1,
            "artist": f"Artist {index}",
            "title": f"{prefix} {index}",
            "duration": 60 + index,
            "album": f"Album {index // 10}",
            "cover_url": cover,
            "format": None,
            "bitrate": None,
            "available": True,
        })
    payload = {
        "version": 1,
        "account_id": account_id,
        "page_size": 100,
        "complete": True,
        "total": total,
        "end_bound": total,
        "next_offset": total,
        "loaded_count": total,
        "updated_at": time.time(),
        "pages": pages,
    }
    path = Path(data_dir) / "library" / f"vk_library_{account_id}.json"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(payload, ensure_ascii=False), encoding="utf-8")
    return path


def cached_library_tracks(count, prefix="Track"):
    return [
        Track(
            id=f"1_{index + 1}",
            owner_id=1,
            audio_id=index + 1,
            artist=f"Artist {index}",
            title=f"{prefix} {index}",
            duration=60 + index,
            album=f"Album {index // 10}",
            cover_url=None,
            format=None,
            bitrate=None,
            available=True,
        )
        for index in range(count)
    ]


def make_head_track(index, *, title_prefix="New"):
    audio_id = 9000 + index + 1
    return Track(
        id=f"1_{audio_id}",
        owner_id=1,
        audio_id=audio_id,
        artist=f"New Artist {index}",
        title=f"{title_prefix} {index}",
        duration=30 + index,
        album=None,
        cover_url=None,
        format=None,
        bitrate=None,
        available=True,
    )


class VKLibraryCacheAndPaginationTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.data_dir = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def test_first_page_fetch_loads_only_one_metadata_page_no_media(self):
        service, client = make_service(self.data_dir, 42, RecordingVKClient(total=5000))
        result = service.library_page(0, 50)
        self.assertEqual(result["status"], "ok")
        self.assertEqual(result["source"], "network")
        self.assertEqual(client.counts, {"metadata": 1, "covers": 0, "auth": 0, "audio": 0})
        self.assertEqual(client.metadata_calls, [(0, 100)])
        self.assertEqual(len(result["items"]), 50)
        self.assertEqual(result["items"], result["tracks"])
        self.assertEqual(result["items"][0], {
            "id": "vk_1_1",
            "title": "Track 0",
            "artist": "Artist 0",
            "album": "Album 0",
            "duration": 60,
            "has_thumbnail": False,
        })
        self.assertEqual(result["items"][-1]["id"], "vk_1_50")
        self.assertEqual(result["offset"], 0)
        self.assertEqual(result["limit"], 50)
        self.assertEqual(result["loaded_count"], 100)
        self.assertIsNone(result["total"])
        self.assertFalse(result["complete"])
        self.assertTrue(result["has_more"])
        self.assertEqual(result["next_offset"], 50)
        self.assertTrue(service.library_sync_status()["complete"] is False)

    def test_cached_slice_hit_is_zero_network_and_no_auth(self):
        service, client = make_service(self.data_dir, 42, RecordingVKClient(total=5000))
        service.library_page(0, 50)
        self.assertEqual(client.counts["metadata"], 1)
        with patch.object(service, "_ensure_authenticated",
                          side_effect=AssertionError("auth must not be called on cache hit")), \
             patch.object(client, "my_tracks",
                          side_effect=AssertionError("network must not be called on cache hit")):
            result = service.library_page(25, 25)
            result2 = service.library_page(50, 50)
        self.assertEqual(result["source"], "cache")
        self.assertEqual(result2["source"], "cache")
        self.assertEqual([item["title"] for item in result["items"][:2]], ["Track 25", "Track 26"])
        self.assertEqual(len(result["items"]), 25)
        self.assertEqual(result2["items"][0]["id"], "vk_1_51")
        self.assertEqual(result2["items"][-1]["id"], "vk_1_100")
        self.assertEqual(client.counts["metadata"], 1)
        self.assertEqual(client.counts["auth"], 0)
        self.assertEqual(client.counts["covers"], 0)
        self.assertEqual(client.counts["audio"], 0)

    def test_jump_to_last_offset_10000_issues_single_request(self):
        service, client = make_service(self.data_dir, 42, RecordingVKClient(total=10000))
        result = service.library_page(9900, 50)
        self.assertEqual(client.metadata_calls, [(9900, 100)])
        self.assertEqual(client.counts["metadata"], 1)
        self.assertEqual(client.counts["audio"], 0)
        self.assertEqual(client.counts["covers"], 0)
        self.assertEqual(len(result["items"]), 50)
        self.assertEqual(result["items"][0]["id"], "vk_1_9901")
        self.assertEqual(result["items"][-1]["id"], "vk_1_9950")
        self.assertEqual(result["loaded_count"], 100)
        self.assertFalse(result["complete"])

    def test_scroll_page_request_counts_stay_low(self):
        service, client = make_service(self.data_dir, 42, RecordingVKClient(total=5000))
        for offset in (0, 50, 100, 150, 200):
            result = service.library_page(offset, 50)
            self.assertEqual(result["status"], "ok")
        self.assertEqual(client.metadata_calls, [(0, 100), (100, 100), (200, 100)])
        self.assertEqual(client.counts["metadata"], 3)
        result = service.library_page(4900, 50)
        self.assertEqual(result["items"][0]["id"], "vk_1_4901")
        self.assertEqual(client.metadata_calls, [(0, 100), (100, 100), (200, 100), (4900, 100)])

    def test_concurrent_identical_page_requests_single_flight(self):
        service, client = make_service(self.data_dir, 42, RecordingVKClient(total=5000))
        entered = threading.Event()
        release = threading.Event()
        hook_calls = []

        def hook(offset, limit, cancel_event):
            hook_calls.append((offset, limit))
            entered.set()
            release.wait(5)

        client.hook = hook
        results = []
        errors = []

        def fetch():
            try:
                results.append(service.library_page(0, 50))
            except Exception as exc:  # pragma: no cover - failure path
                errors.append(exc)

        threads = [threading.Thread(target=fetch, daemon=True) for _ in range(2)]
        for thread in threads:
            thread.start()
        self.assertTrue(entered.wait(2))
        time.sleep(0.05)
        self.assertEqual(client.counts["metadata"], 1)
        release.set()
        for thread in threads:
            thread.join(3)
            self.assertFalse(thread.is_alive())
        self.assertEqual(errors, [])
        self.assertEqual(len(results), 2)
        self.assertEqual([item["id"] for item in results[0]["items"]],
                         [item["id"] for item in results[1]["items"]])
        self.assertEqual(len(results[0]["items"]), 50)
        self.assertEqual(client.counts["metadata"], 1)
        self.assertEqual(client.counts["auth"], 0)

    def test_per_account_cache_isolation(self):
        service_a, client_a = make_service(
            self.data_dir, 42, RecordingVKClient(total=80, title_prefix="AccountA"))
        res_a = service_a.library_page(0, 20)
        self.assertEqual(res_a["items"][0]["title"], "AccountA 0")
        self.assertTrue((self.data_dir / "library" / "vk_library_42.json").is_file())

        service_b, client_b = make_service(
            self.data_dir, 77, RecordingVKClient(total=80, title_prefix="AccountB"))
        res_b = service_b.library_page(0, 20)
        self.assertEqual(res_b["items"][0]["title"], "AccountB 0")
        self.assertEqual(res_b["account_id"], 77)
        self.assertTrue((self.data_dir / "library" / "vk_library_77.json").is_file())

        # Account A cache is untouched and readable with zero network.
        service_a2 = new_service(self.data_dir)
        configure_account(service_a2, 42)
        exploding = ExplodingVKClient()
        service_a2.client = exploding
        with patch.object(service_a2, "_ensure_authenticated",
                          side_effect=AssertionError("auth must not be called")):
            res_a2 = service_a2.library_page(0, 20)
        self.assertEqual(res_a2["items"][0]["title"], "AccountA 0")
        self.assertEqual(res_a2["source"], "cache")
        self.assertEqual(exploding.counts, {"metadata": 0, "covers": 0, "auth": 0, "audio": 0})
        self.assertEqual(client_a.counts["metadata"], 1)
        self.assertEqual(client_b.counts["metadata"], 1)

    def test_corrupted_cache_ignored_and_rebuilt_audio_preserved(self):
        service, client = make_service(self.data_dir, 42, RecordingVKClient(total=80))
        service.library_page(0, 20)
        self.assertEqual(client.counts["metadata"], 1)
        service.music_dir.mkdir(parents=True, exist_ok=True)
        audio_file = service.music_dir / "vk_1_1.mp3"
        audio_file.write_bytes(b"AUDIO-DATA" * 100)
        service.covers_dir.mkdir(parents=True, exist_ok=True)
        cover_file = service.covers_dir / "vk_cover_1_2.jpg"
        cover_file.write_bytes(b"\xff\xd8" + b"C" * 300)
        cache_path = self.data_dir / "library" / "vk_library_42.json"
        cache_path.write_text("{not valid json", encoding="utf-8")

        service2 = new_service(self.data_dir)
        configure_account(service2, 42)
        client2 = RecordingVKClient(total=80)
        service2.client = client2
        result = service2.library_page(0, 20)
        self.assertEqual(result["status"], "ok")
        self.assertEqual(result["source"], "network")
        self.assertEqual(result["items"][0]["title"], "Track 0")
        self.assertEqual(client2.counts["metadata"], 1)
        rebuilt = json.loads(cache_path.read_text(encoding="utf-8"))
        self.assertEqual(rebuilt["version"], 1)
        self.assertEqual(rebuilt["account_id"], 42)
        self.assertEqual(rebuilt["loaded_count"], 80)
        self.assertTrue(rebuilt["complete"])
        self.assertEqual(audio_file.read_bytes(), b"AUDIO-DATA" * 100)
        self.assertEqual(cover_file.read_bytes(), b"\xff\xd8" + b"C" * 300)

    def test_cache_with_wrong_account_is_ignored(self):
        path = write_library_cache(self.data_dir, 999, total=80, prefix="Wrong")
        service, client = make_service(self.data_dir, 42, RecordingVKClient(total=80))
        result = service.library_page(0, 20)
        self.assertEqual(result["source"], "network")
        self.assertEqual(result["items"][0]["title"], "Track 0")
        self.assertEqual(client.counts["metadata"], 1)
        self.assertEqual(json.loads(path.read_text(encoding="utf-8"))["account_id"], 999)

    def test_expired_hydrated_and_stopped_sessions_read_cache_offline(self):
        service, client = make_service(self.data_dir, 42, RecordingVKClient(total=80))
        service.library_page(0, 20)
        self.assertEqual(client.counts["metadata"], 1)
        # Save a live session so a fresh service hydrates auth state without network.
        service.auth.save_session([
            {"name": "remixsid", "value": "secret-cookie-value", "domain": ".vk.ru",
             "path": "/", "expires": time.time() + 3600, "secure": True, "httpOnly": True}
        ], 42)
        hydrated = new_service(self.data_dir)
        state = hydrated.status()
        self.assertTrue(state["authenticated"])
        self.assertEqual(state["account_id"], 42)
        exploding = ExplodingVKClient()
        hydrated.client = exploding
        with patch.object(hydrated, "_ensure_authenticated",
                          side_effect=AssertionError("auth must not be called")):
            cached = hydrated.library_page(0, 30)
            self.assertEqual(cached["source"], "cache")
            self.assertEqual(cached["items"][0]["id"], "vk_1_1")
            hydrated._mark_expired()
            self.assertTrue(hydrated.status()["session_expired"])
            self.assertIsNone(hydrated.status()["account_id"])
            expired_cached = hydrated.library_page(30, 30)
            self.assertEqual(expired_cached["source"], "cache")
            self.assertEqual(expired_cached["items"][0]["id"], "vk_1_31")
            hydrated._record_vk_error(VKError("CAPTCHA", "VK требует пройти CAPTCHA", stage="library"))
            self.assertTrue(hydrated.status()["stopped"])
            stopped_cached = hydrated.library_page(0, 30)
            self.assertEqual(stopped_cached["source"], "cache")
        self.assertEqual(exploding.counts, {"metadata": 0, "covers": 0, "auth": 0, "audio": 0})

    def test_offline_cache_miss_with_expired_session_does_not_call_network(self):
        service, client = make_service(self.data_dir, 42, RecordingVKClient(total=5000))
        service.library_page(0, 20)
        self.assertEqual(client.counts["metadata"], 1)
        service._mark_expired()
        exploding = ExplodingVKClient()
        service.client = exploding
        with patch.object(service, "_ensure_authenticated",
                          side_effect=AuthRequired("Сессия VK истекла. Выберите файл сессии заново.")):
            with self.assertRaises(AuthRequired):
                service.library_page(500, 20)
        self.assertEqual(exploding.counts, {"metadata": 0, "covers": 0, "auth": 0, "audio": 0})
        self.assertEqual(client.counts["metadata"], 1)

    def test_10000_cached_library_pages_read_without_network_or_covers(self):
        write_library_cache(
            self.data_dir, 42, total=10000, prefix="Big",
            cover_url=lambda i: f"https://sun9-1.userapi.com/imp/cover_{i}.jpg",
        )
        service = new_service(self.data_dir)
        configure_account(service, 42)
        exploding = ExplodingVKClient()
        service.client = exploding
        with patch.object(service, "_ensure_authenticated",
                          side_effect=AssertionError("auth must not be called")):
            first = service.library_page(0, 50)
            middle = service.library_page(5000, 25)
            tail = service.library_page(9950, 50)
        self.assertEqual(first["source"], "cache")
        self.assertEqual(first["items"][0]["id"], "vk_1_1")
        self.assertEqual(first["items"][0]["title"], "Big 0")
        self.assertTrue(first["items"][0]["has_thumbnail"])
        self.assertEqual(middle["items"][0]["id"], "vk_1_5001")
        self.assertEqual(middle["items"][0]["title"], "Big 5000")
        self.assertEqual(len(tail["items"]), 50)
        self.assertFalse(tail["has_more"])
        self.assertTrue(tail["complete"])
        self.assertEqual(tail["loaded_count"], 10000)
        self.assertEqual(tail["total"], 10000)
        self.assertEqual(exploding.counts, {"metadata": 0, "covers": 0, "auth": 0, "audio": 0})
        self.assertFalse(service.covers_dir.exists())


class VKLibraryCoverTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.data_dir = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def test_cached_cover_file_returns_offline_zero_network(self):
        service = new_service(self.data_dir)
        configure_account(service, 42)
        exploding = ExplodingVKClient()
        service.client = exploding
        service.covers_dir.mkdir(parents=True, exist_ok=True)
        cover = service.covers_dir / "vk_cover_1_2.jpg"
        cover.write_bytes(b"\xff\xd8" + b"x" * 300)
        service._mark_expired()
        service._record_vk_error(VKError("CAPTCHA", "VK требует пройти CAPTCHA", stage="library"))
        with patch.object(service, "_ensure_authenticated",
                          side_effect=AssertionError("auth must not be called")), \
             patch.object(service, "_download_cover_bytes",
                          side_effect=AssertionError("cover download must not be called")):
            path = service.fetch_cover_path("vk_1_2")
        self.assertTrue(path)
        self.assertTrue(Path(path).is_file())
        self.assertEqual(exploding.counts, {"metadata": 0, "covers": 0, "auth": 0, "audio": 0})

    def test_cached_metadata_cover_url_used_without_lookup_auth_or_network(self):
        cover_url = "https://sun9-1.userapi.com/imp/cover_1_2.jpg"
        write_library_cache(self.data_dir, 42, total=10, cover_url=cover_url)
        service = new_service(self.data_dir)
        configure_account(service, 42)
        exploding = ExplodingVKClient()
        service.client = exploding
        service._mark_expired()
        downloads = []

        def fake_download(url, cancel=None):
            downloads.append(url)
            return b"\xff\xd8" + b"z" * 300

        with patch.object(service, "_download_cover_bytes", side_effect=fake_download), \
             patch.object(service, "_ensure_authenticated",
                          side_effect=AssertionError("auth must not be called")):
            self.assertEqual(service.library_cached_cover_url("vk_1_2"), cover_url)
            path = service.fetch_cover_path("vk_1_2")
            self.assertTrue(path)
            self.assertEqual(downloads, [cover_url])
            path_again = service.fetch_cover_path("vk_1_2")
            self.assertEqual(path_again, path)
            self.assertEqual(downloads, [cover_url])
            self.assertEqual(service.fetch_cover_path("vk_1_9", allow_download=False), "")
        self.assertTrue(Path(path).is_file())
        self.assertEqual(exploding.counts, {"metadata": 0, "covers": 0, "auth": 0, "audio": 0})
        self.assertIsNone(service.client.account_id)

    def test_cached_metadata_without_cover_url_no_auth_or_network(self):
        write_library_cache(self.data_dir, 42, total=10, cover_url=None)
        service = new_service(self.data_dir)
        configure_account(service, 42)
        exploding = ExplodingVKClient()
        service.client = exploding
        with patch.object(service, "_download_cover_bytes",
                          side_effect=AssertionError("download must not be called")), \
             patch.object(service, "_ensure_authenticated",
                          side_effect=AssertionError("auth must not be called")):
            self.assertEqual(service.fetch_cover_path("vk_1_2"), "")
        self.assertEqual(exploding.counts, {"metadata": 0, "covers": 0, "auth": 0, "audio": 0})

    def test_cover_download_failure_bounded_without_retries_loop(self):
        import requests

        cover_url = "https://sun9-1.userapi.com/imp/cover_1_2.jpg"
        write_library_cache(self.data_dir, 42, total=10, cover_url=cover_url)
        service = new_service(self.data_dir)
        configure_account(service, 42)
        exploding = ExplodingVKClient()
        service.client = exploding
        with patch("requests.get", side_effect=requests.RequestException("offline")) as get, \
             patch("vk_music.service.time.sleep"):
            result1 = service.fetch_cover_path("vk_1_2")
            result2 = service.fetch_cover_path("vk_1_2")
        self.assertEqual(result1, "")
        self.assertEqual(result2, "")
        # One explicit fetch performs at most two attempts, never an infinite loop.
        self.assertEqual(get.call_count, 4)
        self.assertEqual(exploding.counts, {"metadata": 0, "covers": 0, "auth": 0, "audio": 0})


class VKLibrarySyncTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.data_dir = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def _service_with(self, total=5000, *, title_prefix="Track"):
        service, client = make_service(
            self.data_dir, 42, RecordingVKClient(total=total, title_prefix=title_prefix))
        return service, client

    def test_full_sync_5000_tracks_persists_and_cache_hit_is_offline(self):
        service, client = self._service_with(5000)
        initial = service.start_library_sync()
        self.assertEqual(initial["status"], "running")
        self.assertTrue(initial["running"])
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "done")
        self.assertFalse(state["running"])
        self.assertTrue(state["complete"])
        self.assertEqual(state["total"], 5000)
        self.assertEqual(state["loaded_count"], 5000)
        self.assertEqual(state["next_offset"], 5000)
        expected_offsets = [(offset, 100) for offset in range(0, 5001, 100)]
        self.assertEqual(client.metadata_calls, expected_offsets)
        self.assertTrue(all(event is not None for event in client.cancel_events))
        self.assertEqual(client.counts, {"metadata": 51, "covers": 0, "auth": 0, "audio": 0})
        cache_path = self.data_dir / "library" / "vk_library_42.json"
        payload = json.loads(cache_path.read_text(encoding="utf-8"))
        self.assertTrue(payload["complete"])
        self.assertEqual(payload["loaded_count"], 5000)
        self.assertEqual(len(payload["pages"]), 50)
        # Cache page slice is returned without any network call.
        result = service.library_page(4975, 25)
        self.assertEqual(result["source"], "cache")
        self.assertEqual(len(result["items"]), 25)
        self.assertEqual(result["items"][0]["id"], "vk_1_4976")
        self.assertEqual(result["items"][-1]["id"], "vk_1_5000")
        self.assertFalse(result["has_more"])
        self.assertEqual(client.counts["metadata"], 51)
        # Manual sync on a complete cache checks the head once and stays done.
        again = service.start_library_sync()
        self.assertEqual(again["status"], "running")
        again_state = wait_sync_finished(service)
        self.assertEqual(again_state["status"], "done")
        self.assertTrue(again_state["complete"])
        self.assertEqual(again_state["total"], 5000)
        self.assertEqual(again_state["loaded_count"], 5000)
        self.assertEqual(client.counts["metadata"], 52)
        self.assertEqual(client.metadata_calls[-1], (0, 100))

    def test_sync_persists_each_page_and_cancel_resumes_from_next_offset(self):
        service, client = self._service_with(5000)
        reached = threading.Event()
        release = threading.Event()

        def hook(offset, limit, cancel_event):
            if offset == 300:
                reached.set()
                release.wait(5)

        client.hook = hook
        service.start_library_sync()
        self.assertTrue(reached.wait(2))
        cache_path = self.data_dir / "library" / "vk_library_42.json"
        mid = json.loads(cache_path.read_text(encoding="utf-8"))
        self.assertEqual(sorted(mid["pages"].keys(), key=int), ["0", "100", "200"])
        self.assertEqual(mid["loaded_count"], 300)
        cancel_state = service.cancel_library_sync()
        self.assertTrue(cancel_state["running"])
        release.set()
        cancelled = wait_sync_finished(service)
        self.assertEqual(cancelled["status"], "cancelled")
        self.assertEqual(cancelled["next_offset"], 300)
        self.assertEqual(cancelled["loaded_count"], 300)
        self.assertFalse(cancelled["complete"])
        self.assertEqual(client.counts["metadata"], 4)
        # Resume continues at next_offset and never refetches earlier pages.
        client.hook = None
        service.start_library_sync()
        done = wait_sync_finished(service)
        self.assertEqual(done["status"], "done")
        self.assertTrue(done["complete"])
        self.assertEqual(done["loaded_count"], 5000)
        offsets = [offset for offset, _ in client.metadata_calls]
        self.assertEqual(offsets[4], 300)
        self.assertNotIn(0, offsets[4:])
        self.assertNotIn(100, offsets[4:])
        self.assertNotIn(200, offsets[4:])
        self.assertEqual(len(offsets), 52)

    def test_sync_429_retry_after_pauses_then_retries(self):
        service, client = self._service_with(5000)
        timeline = []
        attempts = {"count": 0}

        def hook(offset, limit, cancel_event):
            if offset == 100:
                attempts["count"] += 1
                if attempts["count"] == 1:
                    timeline.append(("fail", time.monotonic()))
                    raise VKError(
                        "RATE_LIMITED", "VK ограничил частоту запросов. Повторите позже.",
                        stage="library", http_status=429, retryable=True,
                        details={"retry_after": 0.05, "cooldown": True},
                    )
                timeline.append(("ok", time.monotonic()))

        client.hook = hook
        service.start_library_sync()
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "done")
        self.assertTrue(state["complete"])
        self.assertEqual(state["total"], 5000)
        self.assertEqual([kind for kind, _ in timeline], ["fail", "ok"])
        self.assertGreaterEqual(timeline[1][1] - timeline[0][1], 0.04)
        self.assertEqual(client.counts["metadata"], 52)
        status = service.status()
        self.assertTrue(status["authenticated"])
        self.assertEqual(status["account_id"], 42)

    def test_sync_429_large_retry_after_stops_and_keeps_cooldown(self):
        service, client = self._service_with(5000)

        def hook(offset, limit, cancel_event):
            raise VKError(
                "RATE_LIMITED", "VK ограничил частоту запросов. Повторите позже.",
                stage="library", http_status=429, retryable=True,
                details={"retry_after": 45.0},
            )

        client.hook = hook
        service.start_library_sync()
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "error")
        self.assertEqual(state["code"], "RATE_LIMITED")
        self.assertGreater(state["retry_after"], 1.0)
        self.assertEqual(client.counts["metadata"], 1)
        status = service.status()
        self.assertTrue(status["authenticated"])
        self.assertGreater(status["retry_after"], 1.0)
        with self.assertRaises(VKError) as ctx:
            service.library_page(0, 20)
        self.assertEqual(ctx.exception.code, "RATE_LIMITED")
        self.assertEqual(client.counts["metadata"], 1)
        # After cooldown expires, explicit sync resumes from the saved cursor.
        service._auth_retry_until = 0.0
        client.hook = None
        service.start_library_sync()
        done = wait_sync_finished(service)
        self.assertEqual(done["status"], "done")
        self.assertTrue(done["complete"])
        self.assertEqual(client.metadata_calls[1][0], 0)

    def test_sync_rate_limit_retries_are_bounded(self):
        service, client = self._service_with(300)

        def hook(offset, limit, cancel_event):
            raise VKError(
                "RATE_LIMITED", "VK ограничил частоту запросов. Повторите позже.",
                stage="library", http_status=429, retryable=True,
                details={"retry_after": 0.01, "cooldown": True},
            )

        client.hook = hook
        service.start_library_sync()
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "error")
        self.assertEqual(state["code"], "RATE_LIMITED")
        self.assertEqual(client.counts["metadata"], 1 + LIBRARY_SYNC_MAX_RETRIES)
        self.assertLessEqual(state["retry_after"], LIBRARY_SYNC_MAX_RETRY_WAIT)

    def test_sync_stops_on_captcha_blocked_and_access_denied(self):
        cases = (
            ("CAPTCHA", "VK требует пройти CAPTCHA"),
            ("ACCOUNT_BLOCKED", "VK заблокировал доступ или ограничил действия"),
            ("ACCESS_DENIED", "VK запретил доступ к запрошенному ресурсу"),
        )
        for code, message in cases:
            with self.subTest(code=code):
                tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
                try:
                    data_dir = Path(tmp.name)
                    service, client = make_service(
                        data_dir, 42, RecordingVKClient(total=5000))

                    def hook(offset, limit, cancel_event, code=code, message=message):
                        if offset == 100:
                            raise VKError(code, message, stage="library",
                                          http_status=403, retryable=False)

                    client.hook = hook
                    service.start_library_sync()
                    state = wait_sync_finished(service)
                    self.assertEqual(state["status"], "error")
                    self.assertEqual(state["code"], code)
                    self.assertTrue(state["stopped"])
                    self.assertFalse(state["complete"])
                    self.assertEqual(state["next_offset"], 100)
                    self.assertEqual(state["loaded_count"], 100)
                    self.assertEqual(client.counts["metadata"], 2)
                    status = service.status()
                    self.assertTrue(status["stopped"])
                    self.assertEqual(status["last_code"], code)
                    self.assertTrue(status["stopped_message"])
                    self.assertTrue(status["authenticated"])
                    time.sleep(0.02)
                    self.assertEqual(client.counts["metadata"], 2)
                    # Cached page still readable offline, uncached page not requested.
                    cached = service.library_page(0, 20)
                    self.assertEqual(cached["source"], "cache")
                    with self.assertRaises(VKError) as ctx:
                        service.library_page(200, 20)
                    self.assertEqual(ctx.exception.code, "VK_STOPPED")
                    self.assertEqual(client.counts["metadata"], 2)
                finally:
                    tmp.cleanup()

    def test_sync_stops_on_session_expiry_preserves_cache_offline(self):
        service, client = self._service_with(5000)

        def hook(offset, limit, cancel_event):
            if offset == 100:
                raise AuthRequired("Сессия VK истекла. Выберите файл сессии заново.")

        client.hook = hook
        service.start_library_sync()
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "error")
        self.assertEqual(state["code"], "AUTH_REQUIRED")
        self.assertTrue(state["auth_required"])
        self.assertTrue(state["session_expired"])
        self.assertEqual(state["next_offset"], 100)
        self.assertEqual(state["loaded_count"], 100)
        self.assertFalse(state["complete"])
        self.assertEqual(client.counts["metadata"], 2)
        status = service.status()
        self.assertFalse(status["authenticated"])
        self.assertTrue(status["session_expired"])
        time.sleep(0.02)
        self.assertEqual(client.counts["metadata"], 2)
        # Cached page remains available offline.
        exploding = ExplodingVKClient()
        service.client = exploding
        with patch.object(service, "_ensure_authenticated",
                          side_effect=AuthRequired("Сессия VK истекла")):
            cached = service.library_page(0, 20)
            self.assertEqual(cached["source"], "cache")
            self.assertEqual(cached["items"][0]["id"], "vk_1_1")
            with self.assertRaises(AuthRequired):
                service.library_page(200, 20)
        self.assertEqual(exploding.counts, {"metadata": 0, "covers": 0, "auth": 0, "audio": 0})
        self.assertEqual(client.counts["metadata"], 2)

    def test_sync_transient_error_preserves_auth_cache_and_resumes(self):
        service, client = self._service_with(5000)

        def hook(offset, limit, cancel_event):
            if offset == 100:
                raise VKError("TIMEOUT", "Таймаут запроса к VK (15 с)",
                              stage="library", retryable=True)

        client.hook = hook
        service.start_library_sync()
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "error")
        self.assertEqual(state["code"], "TIMEOUT")
        self.assertFalse(state["auth_required"])
        self.assertFalse(state["session_expired"])
        self.assertEqual(state["next_offset"], 100)
        self.assertEqual(state["loaded_count"], 100)
        self.assertGreater(state["retry_after"], 1.0)
        self.assertEqual(client.counts["metadata"], 2)
        status = service.status()
        self.assertTrue(status["authenticated"])
        self.assertEqual(status["account_id"], 42)
        self.assertFalse(status["session_expired"])
        self.assertGreater(status["retry_after"], 1.0)
        # Cooldown prevents hammering; cached page remains readable.
        self.assertEqual(service.library_page(0, 20)["source"], "cache")
        with self.assertRaises(VKError) as ctx:
            service.library_page(200, 20)
        self.assertEqual(ctx.exception.code, "TIMEOUT")
        self.assertEqual(client.counts["metadata"], 2)
        # Resume incrementally after cooldown.
        service._auth_retry_until = 0.0
        client.hook = None
        service.start_library_sync()
        done = wait_sync_finished(service)
        self.assertEqual(done["status"], "done")
        self.assertTrue(done["complete"])
        self.assertEqual(done["loaded_count"], 5000)
        self.assertEqual(done["total"], 5000)
        offsets_after_resume = [offset for offset, _ in client.metadata_calls[2:]]
        self.assertEqual(offsets_after_resume[0], 100)
        self.assertNotIn(0, offsets_after_resume)
        self.assertEqual(client.counts["metadata"], 52)

    def test_sync_single_flight_start_does_not_duplicate_work(self):
        service, client = self._service_with(5000)
        entered = threading.Event()
        release = threading.Event()

        def hook(offset, limit, cancel_event):
            if offset == 0:
                entered.set()
                release.wait(5)

        client.hook = hook
        first = service.start_library_sync()
        self.assertEqual(first["status"], "running")
        self.assertTrue(entered.wait(2))
        second = service.start_library_sync()
        self.assertEqual(second["status"], "running")
        self.assertTrue(second["already_running"])
        self.assertEqual(client.counts["metadata"], 1)
        release.set()
        done = wait_sync_finished(service)
        self.assertEqual(done["status"], "done")
        self.assertTrue(done["complete"])
        self.assertEqual(client.counts["metadata"], 51)


class VKLibraryIncrementalSyncTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.data_dir = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def _read_all_ids(self, service, total, page_size=100):
        ids = []
        for offset in range(0, total, page_size):
            result = service.library_page(offset, page_size)
            self.assertEqual(result["source"], "cache")
            ids.extend(item["id"] for item in result["items"])
        return ids

    def test_complete_cache_three_new_head_tracks_one_request_and_unchanged_resync(self):
        write_library_cache(self.data_dir, 42, total=250, prefix="Track")
        old = cached_library_tracks(250, "Track")
        new = [make_head_track(index) for index in range(3)]
        client = MutableLibraryVKClient(new + old, account_id=42)
        service, _ = make_service(self.data_dir, 42, client)
        cache_path = self.data_dir / "library" / "vk_library_42.json"

        service.start_library_sync()
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "done")
        self.assertTrue(state["complete"])
        self.assertEqual(state["total"], 253)
        self.assertEqual(state["loaded_count"], 253)
        self.assertEqual(state["next_offset"], 253)
        self.assertEqual(state["pages_fetched"], 1)
        self.assertEqual(client.metadata_calls, [(0, 100)])
        self.assertEqual(client.counts, {"metadata": 1, "covers": 0, "auth": 0, "audio": 0})

        payload = json.loads(cache_path.read_text(encoding="utf-8"))
        self.assertTrue(payload["complete"])
        self.assertEqual(payload["total"], 253)
        self.assertEqual(payload["loaded_count"], 253)
        self.assertEqual(sorted(payload["pages"].keys(), key=int), ["0", "100", "200"])
        self.assertEqual([len(payload["pages"][key]) for key in ("0", "100", "200")],
                         [100, 100, 53])

        expected = [f"vk_{track.id}" for track in new + old]
        self.assertEqual(self._read_all_ids(service, 253), expected)
        self.assertEqual(len(set(expected)), 253)
        self.assertEqual(service.library_page(0, 50)["source"], "cache")

        # Cache reads stay fully offline.
        offline = ExplodingVKClient()
        service.client = offline
        self.assertEqual(self._read_all_ids(service, 253), expected)
        self.assertEqual(offline.counts, {"metadata": 0, "covers": 0, "auth": 0, "audio": 0})

        # Second sync with no changes still checks one head page and does not rewrite.
        service.client = client
        mtime_before = cache_path.stat().st_mtime_ns
        service.start_library_sync()
        again = wait_sync_finished(service)
        self.assertEqual(again["status"], "done")
        self.assertTrue(again["complete"])
        self.assertEqual(again["total"], 253)
        self.assertEqual(again["loaded_count"], 253)
        self.assertEqual(client.metadata_calls, [(0, 100), (0, 100)])
        self.assertEqual(client.counts["metadata"], 2)
        self.assertEqual(cache_path.stat().st_mtime_ns, mtime_before)
        self.assertEqual(self._read_all_ids(service, 253), expected)

    def test_more_than_100_new_head_tracks_fetches_two_head_pages_only(self):
        write_library_cache(self.data_dir, 42, total=150, prefix="Track")
        old = cached_library_tracks(150, "Track")
        new = [make_head_track(index) for index in range(150)]
        client = MutableLibraryVKClient(new + old, account_id=42)
        service, _ = make_service(self.data_dir, 42, client)

        service.start_library_sync()
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "done")
        self.assertTrue(state["complete"])
        self.assertEqual(state["total"], 300)
        self.assertEqual(state["loaded_count"], 300)
        self.assertEqual(state["next_offset"], 300)
        self.assertEqual(state["pages_fetched"], 2)
        self.assertEqual(client.metadata_calls, [(0, 100), (100, 100)])
        self.assertEqual(client.counts["metadata"], 2)
        expected = [f"vk_{track.id}" for track in new + old]
        self.assertEqual(self._read_all_ids(service, 300), expected)
        self.assertEqual(len(set(expected)), 300)

    def test_deleted_track_in_scanned_prefix_requires_full_sync(self):
        write_library_cache(self.data_dir, 42, total=250, prefix="Track")
        old = cached_library_tracks(250, "Track")
        new = make_head_track(0)
        client = MutableLibraryVKClient([new] + old[:3] + old[4:], account_id=42)
        service, _ = make_service(self.data_dir, 42, client)

        service.start_library_sync()
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "error")
        self.assertEqual(state["code"], "FULL_SYNC_REQUIRED")
        self.assertTrue(state["needs_full_sync"])
        self.assertFalse(state["complete"])
        self.assertEqual(client.metadata_calls, [(0, 100)])
        self.assertTrue(service.library_sync_status()["needs_full_sync"])
        self.assertEqual(self._read_all_ids(service, 250),
                         [f"vk_{track.id}" for track in old])

        client.metadata_calls.clear()
        service.start_library_sync(full=True)
        done = wait_sync_finished(service)
        self.assertEqual(done["status"], "done")
        self.assertTrue(done["complete"])
        self.assertEqual(done["total"], 250)
        self.assertEqual(done["loaded_count"], 250)
        self.assertEqual(client.metadata_calls,
                         [(0, 100), (100, 100), (200, 100)])
        expected = [f"vk_{new.id}"] + [
            f"vk_{track.id}" for index, track in enumerate(old) if index != 3
        ]
        ids = self._read_all_ids(service, 250)
        self.assertEqual(ids, expected)
        self.assertNotIn(f"vk_{old[3].id}", ids)
        self.assertEqual(len(set(ids)), 250)

    def test_moved_track_to_front_appears_once_at_front(self):
        for moved_index in (5, 50, 150):
            with self.subTest(moved_index=moved_index):
                with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
                    data_dir = Path(tmp)
                    write_library_cache(data_dir, 42, total=250, prefix="Track")
                    old = cached_library_tracks(250, "Track")
                    moved = old[moved_index]
                    current = [moved] + old[:moved_index] + old[moved_index + 1:]
                    client = MutableLibraryVKClient(current, account_id=42)
                    service, _ = make_service(data_dir, 42, client)

                    service.start_library_sync()
                    state = wait_sync_finished(service)
                    self.assertEqual(state["status"], "done")
                    self.assertTrue(state["complete"])
                    self.assertEqual(state["total"], 250)
                    self.assertEqual(state["loaded_count"], 250)
                    self.assertEqual(client.metadata_calls, [(0, 100)])
                    expected = [f"vk_{track.id}" for track in current]
                    ids = self._read_all_ids(service, 250)
                    self.assertEqual(ids, expected)
                    self.assertEqual(ids[0], f"vk_{moved.id}")
                    self.assertEqual(ids.count(f"vk_{moved.id}"), 1)
                    self.assertEqual(len(set(ids)), 250)

    def test_terminal_apply_and_sync_remove_deleted_tracks_everywhere(self):
        from vk_music.library import LibraryCache

        write_library_cache(self.data_dir, 42, total=250, prefix="Track")
        cache = LibraryCache(self.data_dir, 42)
        old = cached_library_tracks(250, "Track")
        fetched = [track for index, track in enumerate(old) if index != 150]
        summary = cache.apply_incremental(fetched, terminal=True)
        self.assertTrue(summary["changed"])
        self.assertEqual(summary["removed"], 1)
        self.assertEqual(summary["added"], 0)
        self.assertEqual(summary["reordered"], 0)
        self.assertEqual(summary["loaded_count"], 249)
        self.assertTrue(summary["complete"])
        self.assertEqual(summary["total"], 249)
        self.assertEqual(summary["next_offset"], 249)
        entries, covered = cache.slice(0, 300)
        self.assertTrue(covered)
        self.assertEqual([entry["id"] for entry in entries],
                         [track.id for track in fetched])

        summary_empty = cache.apply_incremental([], terminal=True)
        self.assertTrue(summary_empty["changed"])
        self.assertEqual(summary_empty["loaded_count"], 0)
        self.assertTrue(summary_empty["complete"])
        self.assertEqual(summary_empty["total"], 0)
        self.assertEqual(summary_empty["next_offset"], 0)
        self.assertEqual(cache.slice(0, 10), ([], True))
        summary_empty_again = cache.apply_incremental([], terminal=True)
        self.assertFalse(summary_empty_again["changed"])
        self.assertTrue(summary_empty_again["complete"])
        self.assertEqual(summary_empty_again["total"], 0)

        # A terminal short page during sync replaces the whole cache.
        sync_dir = self.data_dir / "terminal_sync"
        sync_dir.mkdir()
        write_library_cache(sync_dir, 42, total=250, prefix="Track")
        current = cached_library_tracks(250, "Track")[:80]
        client = MutableLibraryVKClient(current, account_id=42)
        service, _ = make_service(sync_dir, 42, client)
        service.start_library_sync()
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "done")
        self.assertTrue(state["complete"])
        self.assertEqual(state["total"], 80)
        self.assertEqual(state["loaded_count"], 80)
        self.assertEqual(client.metadata_calls, [(0, 100)])
        self.assertEqual(self._read_all_ids(service, 80),
                         [f"vk_{track.id}" for track in current])

    def test_partial_cache_head_merge_then_tail_sync_completes(self):
        old = cached_library_tracks(250, "Track")
        client = MutableLibraryVKClient(old, account_id=42)
        service, _ = make_service(self.data_dir, 42, client)
        first = service.library_page(0, 50)
        self.assertEqual(first["source"], "network")
        self.assertEqual(client.metadata_calls, [(0, 100)])
        store = service._library_store(42)
        partial = store.snapshot()
        self.assertEqual(partial["loaded_count"], 100)
        self.assertEqual(partial["next_offset"], 100)
        self.assertFalse(partial["complete"])

        new = [make_head_track(index) for index in range(3)]
        client.tracks = new + old
        client.metadata_calls.clear()
        before_count = client.counts["metadata"]
        service.start_library_sync()
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "done")
        self.assertTrue(state["complete"])
        self.assertEqual(state["total"], 253)
        self.assertEqual(state["loaded_count"], 253)
        self.assertEqual(state["next_offset"], 253)
        self.assertEqual(state["pages_fetched"], 3)
        self.assertEqual(client.metadata_calls, [(0, 100), (103, 100), (203, 100)])
        self.assertEqual(client.counts["metadata"], before_count + 3)

        expected = [f"vk_{track.id}" for track in new + old]
        self.assertEqual(self._read_all_ids(service, 253), expected)
        self.assertEqual(len(set(expected)), 253)
        payload = json.loads(
            (self.data_dir / "library" / "vk_library_42.json").read_text(encoding="utf-8"))
        self.assertTrue(payload["complete"])
        self.assertEqual(payload["total"], 253)
        self.assertEqual(sorted(payload["pages"].keys(), key=int),
                         ["0", "100", "103", "203"])
        self.assertEqual([len(payload["pages"][key]) for key in ("0", "100", "103", "203")],
                         [100, 3, 100, 50])

    def test_head_scan_429_and_cancel_preserve_old_cache(self):
        for mode in ("rate_limit", "cancel"):
            with self.subTest(mode=mode):
                with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
                    data_dir = Path(tmp)
                    old = cached_library_tracks(250, "Track")
                    client = MutableLibraryVKClient(old, account_id=42)
                    service, _ = make_service(data_dir, 42, client)
                    service.library_page(0, 50)
                    new = make_head_track(0)
                    client.tracks = [new] + old
                    cache_path = data_dir / "library" / "vk_library_42.json"
                    mtime_before = cache_path.stat().st_mtime_ns
                    entered = threading.Event()
                    release = threading.Event()

                    def hook(offset, limit, cancel_event, mode=mode):
                        if mode == "rate_limit":
                            raise VKError(
                                "RATE_LIMITED",
                                "VK ограничил частоту запросов. Повторите позже.",
                                stage="library", http_status=429, retryable=True,
                                details={"retry_after": 45.0},
                            )
                        entered.set()
                        release.wait(5)

                    client.hook = hook
                    service.start_library_sync()
                    if mode == "cancel":
                        self.assertTrue(entered.wait(2))
                        service.cancel_library_sync()
                        release.set()
                    state = wait_sync_finished(service)
                    if mode == "rate_limit":
                        self.assertEqual(state["status"], "error")
                        self.assertEqual(state["code"], "RATE_LIMITED")
                        self.assertGreater(state["retry_after"], 1.0)
                    else:
                        self.assertEqual(state["status"], "cancelled")
                        self.assertEqual(state["code"], "CANCELLED")
                    self.assertEqual(state["next_offset"], 100)
                    self.assertEqual(state["loaded_count"], 100)
                    self.assertFalse(state["complete"])
                    snapshot = service._library_store(42).snapshot()
                    self.assertEqual(snapshot["loaded_count"], 100)
                    self.assertEqual(snapshot["next_offset"], 100)
                    self.assertFalse(snapshot["complete"])
                    self.assertEqual(cache_path.stat().st_mtime_ns, mtime_before)
                    payload = json.loads(cache_path.read_text(encoding="utf-8"))
                    self.assertEqual(list(payload["pages"].keys()), ["0"])
                    cached = service.library_page(0, 20)
                    self.assertEqual(cached["source"], "cache")
                    self.assertEqual(cached["items"][0]["id"], f"vk_{old[0].id}")
                    self.assertEqual(client.counts["metadata"], 2)

    def test_head_scan_429_retries_after_pause_then_merges(self):
        write_library_cache(self.data_dir, 42, total=250, prefix="Track")
        old = cached_library_tracks(250, "Track")
        new = make_head_track(0)
        client = MutableLibraryVKClient([new] + old, account_id=42)
        service, _ = make_service(self.data_dir, 42, client)
        timeline = []
        attempts = {"count": 0}

        def hook(offset, limit, cancel_event):
            if offset == 0:
                attempts["count"] += 1
                if attempts["count"] == 1:
                    timeline.append(("fail", time.monotonic()))
                    raise VKError(
                        "RATE_LIMITED", "VK ограничил частоту запросов. Повторите позже.",
                        stage="library", http_status=429, retryable=True,
                        details={"retry_after": 0.05, "cooldown": True},
                    )
                timeline.append(("ok", time.monotonic()))

        client.hook = hook
        service.start_library_sync()
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "done")
        self.assertTrue(state["complete"])
        self.assertEqual(state["total"], 251)
        self.assertEqual([kind for kind, _ in timeline], ["fail", "ok"])
        self.assertGreaterEqual(timeline[1][1] - timeline[0][1], 0.04)
        self.assertEqual(client.metadata_calls, [(0, 100), (0, 100)])
        expected = [f"vk_{track.id}" for track in [new] + old]
        self.assertEqual(self._read_all_ids(service, 251), expected)

    def test_apply_incremental_content_update_duplicates_and_corrupt_cache(self):
        from vk_music.library import LibraryCache

        write_library_cache(self.data_dir, 42, total=5, prefix="Track")
        cache = LibraryCache(self.data_dir, 42)
        old = cached_library_tracks(5, "Track")
        self.assertEqual(cache.cached_ids(), {track.id for track in old})
        self.assertTrue(cache.contains_id(old[0].id))
        self.assertTrue(cache.contains_id("vk_" + old[0].id))

        updated0 = Track(
            id=old[0].id,
            owner_id=old[0].owner_id,
            audio_id=old[0].audio_id,
            artist="Updated Artist",
            title="Updated Title",
            duration=old[0].duration,
            album=old[0].album,
            cover_url="https://sun9-1.userapi.com/cover.jpg",
            format=old[0].format,
            bitrate=old[0].bitrate,
            available=old[0].available,
        )
        new = make_head_track(0)
        fetched = [new, new, updated0] + old[1:]
        summary = cache.apply_incremental(fetched, terminal=False)
        self.assertTrue(summary["changed"])
        self.assertEqual(summary["added"], 1)
        self.assertEqual(summary["removed"], 0)
        self.assertEqual(summary["reordered"], 0)
        self.assertEqual(summary["loaded_count"], 6)
        self.assertTrue(summary["complete"])
        self.assertEqual(summary["total"], 6)
        entries, covered = cache.slice(0, 10)
        self.assertTrue(covered)
        self.assertEqual([entry["id"] for entry in entries],
                         [new.id] + [track.id for track in old])
        self.assertEqual(entries[1]["title"], "Updated Title")
        self.assertEqual(entries[1]["artist"], "Updated Artist")
        self.assertEqual(entries[1]["cover_url"], "https://sun9-1.userapi.com/cover.jpg")
        self.assertEqual(cache.cover_url(old[0].id), "https://sun9-1.userapi.com/cover.jpg")

        mtime_before = cache.path.stat().st_mtime_ns
        unchanged = cache.apply_incremental(fetched, terminal=False)
        self.assertFalse(unchanged["changed"])
        self.assertEqual(unchanged["loaded_count"], 6)
        self.assertTrue(unchanged["complete"])
        self.assertEqual(cache.path.stat().st_mtime_ns, mtime_before)

        corrupt_dir = self.data_dir / "corrupt"
        corrupt_dir.mkdir()
        corrupt_path = corrupt_dir / "library" / "vk_library_42.json"
        corrupt_path.parent.mkdir(parents=True, exist_ok=True)
        corrupt_path.write_text("{broken", encoding="utf-8")
        corrupt = LibraryCache(corrupt_dir, 42)
        repair = corrupt.apply_incremental(old[:2], terminal=True)
        self.assertTrue(repair["changed"])
        self.assertEqual(repair["loaded_count"], 2)
        self.assertTrue(repair["complete"])
        self.assertEqual(repair["total"], 2)
        self.assertEqual([entry["id"] for entry in corrupt.slice(0, 10)[0]],
                         [old[0].id, old[1].id])

    def test_apply_incremental_preserves_sparse_gaps_and_aligns_pages(self):
        from vk_music.library import LibraryCache

        old = cached_library_tracks(250, "Track")
        cache = LibraryCache(self.data_dir, 42)
        cache.insert_page(0, old[:100])
        cache.insert_page(200, old[200:], terminal=True)
        before = cache.snapshot()
        self.assertEqual(before["loaded_count"], 150)
        self.assertEqual(before["next_offset"], 100)
        self.assertFalse(before["complete"])
        self.assertEqual(before["end_bound"], 250)

        new = [make_head_track(index) for index in range(3)]
        summary = cache.apply_incremental(new + old[:97], terminal=False)
        self.assertTrue(summary["changed"])
        self.assertEqual(summary["loaded_count"], 153)
        self.assertFalse(summary["complete"])
        self.assertEqual(summary["next_offset"], 103)
        payload = json.loads(cache.path.read_text(encoding="utf-8"))
        self.assertEqual(sorted(payload["pages"].keys(), key=int), ["0", "100", "203"])
        self.assertEqual([len(payload["pages"][key]) for key in ("0", "100", "203")],
                         [100, 3, 50])
        self.assertEqual(payload["end_bound"], 253)
        tail_part, tail_covered = cache.slice(100, 3)
        self.assertTrue(tail_covered)
        self.assertEqual([entry["id"] for entry in tail_part],
                         [old[97].id, old[98].id, old[99].id])
        gap, gap_covered = cache.slice(103, 10)
        self.assertFalse(gap_covered)
        self.assertEqual(gap, [])
        far, far_covered = cache.slice(203, 50)
        self.assertTrue(far_covered)
        self.assertEqual([entry["id"] for entry in far],
                         [track.id for track in old[200:]])

    def test_transport_level_complete_cache_head_sync_is_one_http_request(self):
        import requests
        from vk_music.auth import AuthManager
        from vk_music.client import VKClient

        write_library_cache(self.data_dir, 42, total=5000, prefix="Track")
        old = cached_library_tracks(5000, "Track")
        new = [make_head_track(index) for index in range(3)]
        rows = []
        for track in new + old:
            rows.append([
                track.audio_id, 1, 0, track.title, track.artist, track.duration,
                0, 0, 0, 0, 0, 0, 0, "0/0/action/0/0/locator", None,
            ])
        calls = []

        class FakeHTTPResponse:
            def __init__(self, payload):
                self.status_code = 200
                self.headers = {"content-type": "application/json"}
                self.cookies = []
                self.content = json.dumps(payload, ensure_ascii=False).encode("utf-8")
                self.text = self.content.decode("utf-8")

        def fake_request(session_self, method, url, **kwargs):
            data = kwargs.get("data") or {}
            offset = int(data.get("offset", 0))
            count = int(data.get("count", 100))
            calls.append((method, url, offset, count))
            page_rows = rows[offset:offset + count]
            has_more = offset + len(page_rows) < len(rows)
            payload = {"payload": [0, [{
                "list": page_rows,
                "hasMore": has_more,
                "nextOffset": str(offset + len(page_rows)),
            }]]}
            return FakeHTTPResponse(payload)

        client = VKClient(AuthManager(data_dir=self.data_dir))
        client.account_id = 42
        service = new_service(self.data_dir)
        configure_account(service, 42)
        service.client = client
        with patch.object(requests.Session, "request", fake_request), \
             patch("vk_music.client._wait_for_rate_slot"):
            service.start_library_sync()
            state = wait_sync_finished(service)
            self.assertEqual(state["status"], "done")
            self.assertTrue(state["complete"])
            self.assertEqual(state["total"], 5003)
            self.assertEqual(state["loaded_count"], 5003)
            self.assertEqual(len(calls), 1)
            self.assertEqual(calls[0][2], 0)
            self.assertEqual(calls[0][3], 100)
            self.assertEqual(client.request_count, 1)
            expected = [f"vk_{track.id}" for track in new + old]
            self.assertEqual(self._read_all_ids(service, 5003), expected)
            self.assertEqual(len(calls), 1)


class VKLibrarySafeIncrementalTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.data_dir = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    @staticmethod
    def _scenarios():
        old = cached_library_tracks(250, "Track")
        return old, {
            "move_first_to_end": old[1:] + old[:1],
            "move_second_to_end": old[:1] + old[2:] + old[1:2],
            "move_third_to_end": old[:2] + old[3:] + old[2:3],
            "move_50th_to_end": old[:49] + old[50:] + old[49:50],
            "move_98th_to_end": old[:97] + old[98:] + old[97:98],
            "move_99th_to_end": old[:98] + old[99:] + old[98:99],
            "delete_200th": old[:199] + old[200:],
            "swap_100_101": old[:99] + [old[100], old[99]] + old[101:],
            "move_last_100_to_front": old[150:] + old[:150],
        }

    def _cache_ids(self, cache, total):
        entries, covered = cache.slice(0, total + 10)
        self.assertTrue(covered)
        return [entry["id"] for entry in entries]

    def _read_all_ids(self, service, total, page_size=100):
        ids = []
        for offset in range(0, total, page_size):
            result = service.library_page(offset, page_size)
            self.assertEqual(result["source"], "cache")
            ids.extend(item["id"] for item in result["items"])
        return ids

    def test_ambiguous_head_prefix_keeps_cache_and_requires_full_sync(self):
        from vk_music.library import LibraryCache

        old, scenarios = self._scenarios()
        for name in ("move_first_to_end", "move_second_to_end", "move_third_to_end",
                     "move_50th_to_end", "move_98th_to_end", "move_99th_to_end",
                     "swap_100_101", "move_last_100_to_front"):
            with self.subTest(scenario=name):
                dir_for_case = self.data_dir / name
                write_library_cache(dir_for_case, 42, total=250, prefix="Track")
                cache = LibraryCache(dir_for_case, 42)
                current = scenarios[name]
                summary = cache.apply_incremental(current[:100], terminal=False)
                self.assertTrue(summary["needs_full_sync"])
                self.assertFalse(summary["complete"])
                self.assertFalse(summary["changed"])
                self.assertEqual(summary["loaded_count"], 250)
                self.assertEqual(summary["total"], 250)
                self.assertEqual(self._cache_ids(cache, 250), [track.id for track in old])
                self.assertEqual(len(set(self._cache_ids(cache, 250))), 250)
                snap = cache.snapshot()
                self.assertTrue(snap["needs_full_sync"])
                self.assertFalse(snap["complete"])
                reloaded = LibraryCache(dir_for_case, 42)
                self.assertTrue(reloaded.snapshot()["needs_full_sync"])
                self.assertEqual(self._cache_ids(reloaded, 250), [track.id for track in old])

    def test_mixed_changes_on_5000_and_10000_tracks_keep_cache_and_require_full_sync(self):
        from vk_music.library import LibraryCache

        cases = (
            (5000, "move_2_to_end", lambda old: old[:1] + old[2:] + old[1:2]),
            (5000, "delete_50th", lambda old: old[:49] + old[50:]),
            (10000, "move_99th_to_end", lambda old: old[:98] + old[99:] + old[98:99]),
            (10000, "swap_50_51", lambda old: old[:49] + [old[50], old[49]] + old[51:]),
            (10000, "insert_and_move",
             lambda old: [make_head_track(0), old[1]] + old[2:] + [old[0]]),
        )
        for total, name, mutate in cases:
            with self.subTest(total=total, name=name):
                dir_for_case = self.data_dir / f"mixed_{total}_{name}"
                write_library_cache(dir_for_case, 42, total=total, prefix="Big")
                old = cached_library_tracks(total, "Big")
                current = mutate(old)
                cache = LibraryCache(dir_for_case, 42)
                summary = cache.apply_incremental(current[:100], terminal=False)
                self.assertTrue(summary["needs_full_sync"])
                self.assertFalse(summary["complete"])
                self.assertFalse(summary["changed"])
                self.assertEqual(summary["loaded_count"], total)
                self.assertEqual(summary["total"], total)
                self.assertEqual(self._cache_ids(cache, total), [track.id for track in old])
                reloaded = LibraryCache(dir_for_case, 42)
                self.assertTrue(reloaded.snapshot()["needs_full_sync"])
                self.assertEqual(self._cache_ids(reloaded, total),
                                 [track.id for track in old])

        with self.subTest(total=5000, name="insert_3_head"):
            dir_for_case = self.data_dir / "mixed_5000_insert_3_head"
            write_library_cache(dir_for_case, 42, total=5000, prefix="Big")
            old = cached_library_tracks(5000, "Big")
            new = [make_head_track(i) for i in range(3)]
            cache = LibraryCache(dir_for_case, 42)
            summary = cache.apply_incremental((new + old)[:100], terminal=False)
            self.assertFalse(summary["needs_full_sync"])
            self.assertTrue(summary["complete"])
            self.assertTrue(summary["changed"])
            self.assertEqual(summary["added"], 3)
            self.assertEqual(summary["removed"], 0)
            self.assertEqual(summary["loaded_count"], 5003)
            self.assertEqual(summary["total"], 5003)
            expected = [track.id for track in new + old]
            self.assertEqual(self._cache_ids(cache, 5003), expected)
            reloaded = LibraryCache(dir_for_case, 42)
            self.assertFalse(reloaded.snapshot()["needs_full_sync"])
            self.assertEqual(self._cache_ids(reloaded, 5003), expected)

    def test_incremental_sync_reports_full_sync_required_and_manual_full_sync_reconciles(self):
        old, scenarios = self._scenarios()
        for name in ("move_first_to_end", "move_second_to_end", "move_third_to_end",
                     "move_50th_to_end", "move_98th_to_end", "move_99th_to_end",
                     "swap_100_101", "move_last_100_to_front", "delete_200th"):
            with self.subTest(scenario=name):
                dir_for_case = self.data_dir / name
                current = scenarios[name]
                write_library_cache(dir_for_case, 42, total=250, prefix="Track")
                client = MutableLibraryVKClient(current, account_id=42)
                service, _ = make_service(dir_for_case, 42, client)
                if name == "delete_200th":
                    # Голова кэша совпадает: инкрементальный скан не может увидеть удаление в хвосте.
                    service.start_library_sync()
                    state = wait_sync_finished(service)
                    self.assertEqual(state["status"], "done")
                    self.assertEqual(client.metadata_calls, [(0, 100)])
                    self.assertEqual(self._read_all_ids(service, 250),
                                     [f"vk_{track.id}" for track in old])
                else:
                    service.start_library_sync()
                    state = wait_sync_finished(service)
                    self.assertEqual(state["status"], "error")
                    self.assertEqual(state["code"], "FULL_SYNC_REQUIRED")
                    self.assertFalse(state["complete"])
                    self.assertTrue(state["needs_full_sync"])
                    self.assertEqual(client.metadata_calls, [(0, 100)])
                    self.assertEqual(self._read_all_ids(service, 250),
                                     [f"vk_{track.id}" for track in old])

                client.metadata_calls.clear()
                service.start_library_sync(full=True)
                done = wait_sync_finished(service)
                self.assertEqual(done["status"], "done")
                self.assertTrue(done["complete"])
                self.assertFalse(done["needs_full_sync"])
                self.assertEqual(done["total"], len(current))
                self.assertEqual(done["loaded_count"], len(current))
                self.assertEqual(client.metadata_calls,
                                 [(0, 100), (100, 100), (200, 100)])
                expected = [f"vk_{track.id}" for track in current]
                ids = self._read_all_ids(service, len(current))
                self.assertEqual(ids, expected)
                self.assertEqual(len(set(ids)), len(current))
                snap = service._library_store(42).snapshot()
                self.assertTrue(snap["complete"])
                self.assertFalse(snap["needs_full_sync"])

    def test_full_sync_cancel_preserves_existing_cache_and_can_restart(self):
        old = cached_library_tracks(250, "Track")
        current = old[150:] + old[:150]
        write_library_cache(self.data_dir, 42, total=250, prefix="Track")
        client = MutableLibraryVKClient(current, account_id=42)
        service, _ = make_service(self.data_dir, 42, client)
        entered = threading.Event()
        release = threading.Event()

        def hook(offset, limit, cancel_event):
            if offset == 100:
                entered.set()
                release.wait(5)

        client.hook = hook
        service.start_library_sync(full=True)
        self.assertTrue(entered.wait(2))
        service.cancel_library_sync()
        release.set()
        cancelled = wait_sync_finished(service)
        self.assertEqual(cancelled["status"], "cancelled")
        self.assertFalse(cancelled["complete"])
        cache = service._library_store(42)
        snap = cache.snapshot()
        self.assertTrue(snap["complete"])
        self.assertEqual(snap["loaded_count"], 250)
        self.assertEqual(self._read_all_ids(service, 250),
                         [f"vk_{track.id}" for track in old])

        client.hook = None
        client.metadata_calls.clear()
        service.start_library_sync(full=True)
        done = wait_sync_finished(service)
        self.assertEqual(done["status"], "done")
        self.assertTrue(done["complete"])
        self.assertEqual(done["loaded_count"], 250)
        self.assertEqual(client.metadata_calls, [(0, 100), (100, 100), (200, 100)])
        self.assertEqual(self._read_all_ids(service, 250),
                         [f"vk_{track.id}" for track in current])

    def test_full_sync_and_reload_for_5000_and_10000_tracks(self):
        from vk_music.library import LibraryCache

        for total in (5000, 10000):
            with self.subTest(total=total):
                dir_for_case = self.data_dir / f"big_{total}"
                client = RecordingVKClient(total=total, title_prefix="Big")
                service, _ = make_service(dir_for_case, 42, client)
                service.start_library_sync(full=True)
                state = wait_sync_finished(service)
                self.assertEqual(state["status"], "done")
                self.assertTrue(state["complete"])
                self.assertEqual(state["total"], total)
                self.assertEqual(state["loaded_count"], total)
                self.assertEqual(len(client.metadata_calls), (total // 100) + 1)
                self.assertEqual(client.metadata_calls[0], (0, 100))
                self.assertEqual(client.metadata_calls[-1], (total, 100))

                cache = LibraryCache(dir_for_case, 42)
                snap = cache.snapshot()
                self.assertTrue(snap["complete"])
                self.assertEqual(snap["loaded_count"], total)
                first, covered_first = cache.slice(0, 1)
                last, covered_last = cache.slice(total - 1, 1)
                self.assertTrue(covered_first and covered_last)
                self.assertEqual(first[0]["title"], "Big 0")
                self.assertEqual(last[0]["title"], f"Big {total - 1}")
                self.assertEqual(cache.cover_url("1_1"), "")


class VKClientLibrarySafetyTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.data_dir = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def test_my_tracks_passes_cancel_event_and_stops_between_pages(self):
        from vk_music.auth import AuthManager
        from vk_music.client import VKClient

        client = VKClient(AuthManager(self.data_dir), FakeDiag())
        client.account_id = 1
        client.route = "desktop"
        cancel = threading.Event()
        calls = []
        row = [1, 1, 0, "Title", "Artist", 60, 0, 0, 0, 0, 0, 0, 0, "hash"]

        def fake_post(url, data, stage, cancel_event=None):
            calls.append((data, stage, cancel_event))
            cancel.set()
            return {"payload": [0, [{"list": [row], "hasMore": 1, "nextOffset": 1}]]}

        with patch.object(VKClient, "_post", side_effect=fake_post), \
             patch.object(VKClient, "_get_session",
                          side_effect=AssertionError("network must not be used")):
            with self.assertRaises(VKError) as ctx:
                client.my_tracks(limit=100, offset=0, cancel_event=cancel)
        self.assertEqual(ctx.exception.code, "CANCELLED")
        self.assertEqual(len(calls), 1)
        self.assertIs(calls[0][2], cancel)
        self.assertEqual(calls[0][0]["offset"], "0")
        self.assertEqual(calls[0][0]["count"], "100")

    def test_cached_track_lookup_is_local_without_auth(self):
        from vk_music.client import VKClient

        cache_file = self.data_dir / "tracks.json"
        cache_file.write_text(json.dumps({
            "1_2": {
                "id": "1_2", "owner_id": 1, "audio_id": 2,
                "artist": "A", "title": "T", "duration": 10,
                "album": None, "cover_url": "https://sun9-1.userapi.com/cover.jpg",
                "format": None, "bitrate": None, "available": True,
                "_hashes": "", "_album_ref": None,
            }
        }), encoding="utf-8")
        client = VKClient.__new__(VKClient)
        client.account_id = None
        client._track_cache = None
        client.auth = None
        with patch("vk_music.client.TRACK_CACHE_FILE", cache_file), \
             patch.object(client, "authenticate",
                          side_effect=AssertionError("auth must not be called")):
            track = client.cached_track("vk_1_2")
        self.assertIsNotNone(track)
        self.assertEqual(track.id, "1_2")
        self.assertEqual(track.cover_url, "https://sun9-1.userapi.com/cover.jpg")
        self.assertIsNone(client.account_id)


class VKLibraryCacheFailureTests(unittest.TestCase):
    def test_insert_page_failure_rolls_back_memory_and_preserves_disk(self):
        from vk_music.library import LibraryCache

        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            data_dir = Path(tmp)
            write_library_cache(data_dir, 42, total=100, prefix="Track")
            cache = LibraryCache(data_dir, 42)
            before_bytes = cache.path.read_bytes()
            before_ids = [entry["id"] for entry in cache.slice(0, 100)[0]]
            replacement = [make_head_track(i) for i in range(100)]
            with patch("vk_music.library.os.replace", side_effect=OSError("disk full")):
                self.assertFalse(cache.insert_page(0, replacement, terminal=True))
            self.assertEqual(cache.path.read_bytes(), before_bytes)
            self.assertEqual([entry["id"] for entry in cache.slice(0, 100)[0]], before_ids)
            self.assertEqual(cache.snapshot()["loaded_count"], 100)
            self.assertFalse(cache._dirty)

    def test_apply_incremental_failure_rolls_back_memory_and_preserves_disk(self):
        from vk_music.library import LibraryCache

        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            data_dir = Path(tmp)
            write_library_cache(data_dir, 42, total=250, prefix="Track")
            cache = LibraryCache(data_dir, 42)
            before_bytes = cache.path.read_bytes()
            old = cached_library_tracks(250, "Track")
            new = [make_head_track(i) for i in range(3)] + old
            with patch("vk_music.library.os.replace", side_effect=OSError("disk full")):
                summary = cache.apply_incremental(new[:100], terminal=False)
            self.assertTrue(summary.get("save_failed"))
            self.assertFalse(summary["changed"])
            self.assertFalse(summary["needs_full_sync"])
            self.assertEqual(cache.path.read_bytes(), before_bytes)
            self.assertEqual([entry["id"] for entry in cache.slice(0, 250)[0]],
                             [track.id for track in old])


if __name__ == "__main__":
    unittest.main()
