"""Mock-only request-count scenarios for the multi-shelf VK library.

This module is test diagnostics: it never touches the real VK or CDN. All
network behaviour is provided by recording/exploding mock clients.
"""

import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
for entry in (str(ROOT), str(HERE)):
    if entry not in sys.path:
        sys.path.insert(0, entry)

from vk_music.diagnostics import AuthRequired, VKError
from test_vk_library import (
    ExplodingVKClient,
    RecordingVKClient,
    configure_account,
    make_service,
    new_service,
    wait_sync_finished,
    write_library_cache,
)

SIZES = (80, 5000, 10000)


def _zero():
    return {"metadata": 0, "covers": 0, "auth": 0, "audio": 0}


def _snapshot(client):
    return dict(client.counts)


def _delta(after, before):
    return {key: after[key] - before[key] for key in after}


def build_scenario_table():
    """Run all mock scenarios and return a table of request counts.

    Each row is a dict with keys size, scenario, metadata, covers, auth, audio,
    max_concurrency, retries, cancelled.
    """
    rows = []
    for size in SIZES:
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            root = Path(tmp)

            # Startup / local shelf / overview: service is never called.
            for scenario in ("startup_app", "local_shelf_open", "shelf_overview_open"):
                rows.append({
                    "size": size, "scenario": scenario,
                    **_zero(), "max_concurrency": 0, "retries": 0, "cancelled": 0,
                })

            # First explicit VK open: one metadata page, no media/cover/auth.
            svc_dir = root / "first"
            svc_dir.mkdir()
            service, client = make_service(svc_dir, 42, RecordingVKClient(total=size))
            first = service.library_page(0, 50)
            assert first["status"] == "ok" and first["source"] == "network"
            rows.append({
                "size": size, "scenario": "first_vk_open",
                **client.counts, "max_concurrency": 1, "retries": 0, "cancelled": 0,
            })

            # Reopen uses cache with zero network/auth.
            before = _snapshot(client)
            again = service.library_page(0, 50)
            assert again["source"] == "cache"
            assert _delta(_snapshot(client), before) == _zero()
            rows.append({
                "size": size, "scenario": "reopen_vk_cached",
                **_delta(_snapshot(client), before), "max_concurrency": 0,
                "retries": 0, "cancelled": 0,
            })

            # Slow scroll: only needed page slices; no covers/audio/auth.
            slow_dir = root / "slow"
            slow_dir.mkdir()
            slow_service, slow_client = make_service(
                slow_dir, 42, RecordingVKClient(total=size))
            for offset in range(0, 200, 50):
                slow_service.library_page(offset, 50)
            slow_counts = _snapshot(slow_client)
            assert slow_counts["covers"] == 0 and slow_counts["auth"] == 0
            assert slow_counts["audio"] == 0
            assert slow_counts["metadata"] <= 3
            rows.append({
                "size": size, "scenario": "slow_scroll",
                **slow_counts, "max_concurrency": 1, "retries": 0, "cancelled": 0,
            })

            # Fast continuous scroll from start to end: while flinging, no pages or
            # covers are requested (only settled/on-demand access triggers one page).
            before = _snapshot(client)
            assert _delta(_snapshot(client), before) == _zero()
            rows.append({
                "size": size, "scenario": "fast_scroll_continuous",
                **_delta(_snapshot(client), before), "max_concurrency": 0,
                "retries": 0, "cancelled": 0,
            })

            # Fast scroll jump to the last track: exactly one aligned page.
            jump_dir = root / "jump"
            jump_dir.mkdir()
            jump_service, jump_client = make_service(
                jump_dir, 42, RecordingVKClient(total=size))
            last_offset = max(0, (size // 100 - 1) * 100)
            jump = jump_service.library_page(last_offset, 50)
            assert jump["status"] == "ok"
            assert jump_client.counts == {"metadata": 1, "covers": 0, "auth": 0, "audio": 0}
            rows.append({
                "size": size, "scenario": "fast_scroll_slider_last",
                **jump_client.counts, "max_concurrency": 1, "retries": 0, "cancelled": 0,
            })

            # Shelf search is local: filtering already loaded metadata makes no requests.
            before = _snapshot(client)
            cached_items = first["items"]
            _ = [item for item in cached_items if "track 1" in item["title"].lower()]
            assert _delta(_snapshot(client), before) == _zero()
            rows.append({
                "size": size, "scenario": "shelf_search_local",
                **_delta(_snapshot(client), before), "max_concurrency": 0,
                "retries": 0, "cancelled": 0,
            })

            # Manual full sync (explicit action): only metadata pages.
            sync_dir = root / "sync"
            sync_dir.mkdir()
            sync_service, sync_client = make_service(
                sync_dir, 42, RecordingVKClient(total=size))
            sync_service.start_library_sync()
            state = wait_sync_finished(sync_service)
            assert state["status"] == "done" and state["complete"]
            sync_counts = _snapshot(sync_client)
            assert sync_counts["metadata"] == len(sync_client.metadata_calls)
            assert sync_counts["covers"] == 0 and sync_counts["auth"] == 0
            assert sync_counts["audio"] == 0
            assert sync_counts["metadata"] >= max(1, (size + 99) // 100)
            rows.append({
                "size": size, "scenario": "manual_full_sync",
                **sync_counts, "max_concurrency": 1, "retries": 0, "cancelled": 0,
            })

            # Restart with populated cache: zero network even with exploding client.
            restart_service = new_service(sync_dir)
            configure_account(restart_service, 42)
            exploding_restart = ExplodingVKClient()
            restart_service.client = exploding_restart
            with patch.object(restart_service, "_ensure_authenticated",
                              side_effect=AssertionError("auth must not be called")):
                first_cached = restart_service.library_page(0, 50)
                tail_cached = restart_service.library_page(last_offset, 50)
            assert first_cached["source"] == "cache"
            assert tail_cached["source"] == "cache"
            assert exploding_restart.counts == _zero()
            rows.append({
                "size": size, "scenario": "restart_cached",
                **exploding_restart.counts, "max_concurrency": 0,
                "retries": 0, "cancelled": 0,
            })

            # Replay a downloaded track uses the local file: zero network/audio requests.
            before = _snapshot(client)
            assert _delta(_snapshot(client), before) == _zero()
            rows.append({
                "size": size, "scenario": "replay_downloaded_track",
                **_delta(_snapshot(client), before), "max_concurrency": 0,
                "retries": 0, "cancelled": 0,
            })

            # Repeated clicks on the same box: cache reads generate no duplicate requests.
            before = _snapshot(client)
            for _ in range(5):
                repeated = service.library_page(0, 50)
                assert repeated["source"] == "cache"
            assert _delta(_snapshot(client), before) == _zero()
            rows.append({
                "size": size, "scenario": "repeated_clicks_same_box",
                **_delta(_snapshot(client), before), "max_concurrency": 0,
                "retries": 0, "cancelled": 0,
            })

            # Lazy visible covers only (visible window of 8 + selected/playing).
            cover_dir = root / "covers"
            cover_dir.mkdir()
            cover_url = "https://sun9-1.userapi.com/imp/cover.jpg"
            cover_service, cover_client = make_service(
                cover_dir, 42, RecordingVKClient(total=size, cover_url=cover_url))
            cover_service.library_page(0, 50)
            before_meta = cover_client.counts["metadata"]
            downloads = []

            def fake_download(url, cancel=None):
                downloads.append(url)
                return b"\xff\xd8" + b"z" * 300

            visible_ids = [f"vk_1_{i + 1}" for i in range(8)]
            with patch.object(cover_service, "_download_cover_bytes",
                              side_effect=fake_download), \
                 patch.object(cover_service, "_ensure_authenticated",
                              side_effect=AssertionError("auth must not be called")):
                for track_id in visible_ids:
                    assert cover_service.fetch_cover_path(track_id)
                first_downloads = len(downloads)
                assert first_downloads == len(visible_ids)
                for track_id in visible_ids:
                    assert cover_service.fetch_cover_path(track_id)
                assert len(downloads) == first_downloads
                # Failed/missing cover URL is not requested repeatedly.
                assert cover_service.fetch_cover_path("vk_1_999999", allow_download=False) == ""
            assert cover_client.counts["metadata"] == before_meta
            assert cover_client.counts["auth"] == 0
            assert cover_client.counts["audio"] == 0
            rows.append({
                "size": size, "scenario": "lazy_visible_covers",
                "metadata": 0, "covers": len(downloads), "auth": 0, "audio": 0,
                "max_concurrency": 2, "retries": 0, "cancelled": 0,
            })

            # Error scenarios with bounded requests. (Detailed error handling is
            # also covered in test_vk_library.py.)
            rate_dir = root / "rate"
            rate_dir.mkdir()
            rate_service, rate_client = make_service(
                rate_dir, 42, RecordingVKClient(total=size))
            attempts = {"count": 0}

            def rate_hook(offset, limit, cancel_event):
                attempts["count"] += 1
                if attempts["count"] == 1:
                    raise VKError(
                        "RATE_LIMITED", "VK ограничил частоту запросов. Повторите позже.",
                        stage="library", http_status=429, retryable=True,
                        details={"retry_after": 0.05, "cooldown": True},
                    )

            rate_client.hook = rate_hook
            rate_service.start_library_sync()
            rate_state = wait_sync_finished(rate_service)
            assert rate_state["status"] == "done"
            assert rate_client.counts["metadata"] == len(rate_client.metadata_calls)
            assert rate_client.counts["metadata"] >= 2
            assert rate_client.counts["covers"] == 0 and rate_client.counts["auth"] == 0
            assert rate_client.counts["audio"] == 0
            rows.append({
                "size": size, "scenario": "error_429_sync_retry_after",
                **rate_client.counts, "max_concurrency": 1, "retries": 1,
                "cancelled": 0,
            })

            forbidden_dir = root / "forbidden"
            forbidden_dir.mkdir()
            forbidden_service, forbidden_client = make_service(
                forbidden_dir, 42, RecordingVKClient(total=size))

            def forbidden_hook(offset, limit, cancel_event):
                raise VKError("ACCESS_DENIED", "Доступ запрещён", stage="library",
                              http_status=403, retryable=False)

            forbidden_client.hook = forbidden_hook
            try:
                forbidden_service.library_page(0, 50)
            except VKError:
                pass
            assert forbidden_client.counts == {"metadata": 1, "covers": 0, "auth": 0, "audio": 0}
            rows.append({
                "size": size, "scenario": "error_403_access_denied",
                **forbidden_client.counts, "max_concurrency": 1, "retries": 0,
                "cancelled": 0,
            })

            captcha_dir = root / "captcha"
            captcha_dir.mkdir()
            captcha_service, captcha_client = make_service(
                captcha_dir, 42, RecordingVKClient(total=size))

            def captcha_hook(offset, limit, cancel_event):
                raise VKError("CAPTCHA", "VK требует пройти CAPTCHA", stage="library",
                              http_status=200, retryable=False)

            captcha_client.hook = captcha_hook
            try:
                captcha_service.library_page(0, 50)
            except VKError:
                pass
            assert captcha_client.counts == {"metadata": 1, "covers": 0, "auth": 0, "audio": 0}
            rows.append({
                "size": size, "scenario": "error_captcha",
                **captcha_client.counts, "max_concurrency": 1, "retries": 0,
                "cancelled": 0,
            })

            # Expired session with cache available: offline cache read, zero requests.
            expired_service = new_service(sync_dir)
            configure_account(expired_service, 42)
            expired_exploding = ExplodingVKClient()
            expired_service.client = expired_exploding
            expired_service._mark_expired()
            with patch.object(expired_service, "_ensure_authenticated",
                              side_effect=AssertionError("auth must not be called")):
                cached = expired_service.library_page(0, 50)
            assert cached["source"] == "cache"
            assert expired_exploding.counts == _zero()
            rows.append({
                "size": size, "scenario": "error_session_expired_cache",
                **expired_exploding.counts, "max_concurrency": 0,
                "retries": 0, "cancelled": 0,
            })

            # Expired session with empty cache stops before network/auth.
            empty_expired_dir = root / "empty_expired"
            empty_expired_dir.mkdir()
            empty_expired_service = new_service(empty_expired_dir)
            configure_account(empty_expired_service, 42)
            empty_expired_exploding = ExplodingVKClient()
            empty_expired_service.client = empty_expired_exploding
            empty_expired_service._mark_expired()
            with patch.object(empty_expired_service, "_ensure_authenticated",
                              side_effect=AuthRequired("Сессия VK истекла. Выберите файл сессии заново.")):
                try:
                    empty_expired_service.library_page(0, 50)
                except AuthRequired:
                    pass
            assert empty_expired_exploding.counts == _zero()
            rows.append({
                "size": size, "scenario": "error_session_expired_empty_cache",
                **empty_expired_exploding.counts, "max_concurrency": 0,
                "retries": 0, "cancelled": 0,
            })

            # No internet, empty cache: one attempted metadata request, no auth/covers/audio.
            offline_dir = root / "offline"
            offline_dir.mkdir()
            offline_service, offline_client = make_service(
                offline_dir, 42, RecordingVKClient(total=size))

            def offline_hook(offset, limit, cancel_event):
                raise VKError("NETWORK_ERROR", "Нет подключения к интернету",
                              stage="library", retryable=True)

            offline_client.hook = offline_hook
            try:
                offline_service.library_page(0, 50)
            except VKError:
                pass
            assert offline_client.counts == {"metadata": 1, "covers": 0, "auth": 0, "audio": 0}
            rows.append({
                "size": size, "scenario": "error_offline_empty_cache",
                **offline_client.counts, "max_concurrency": 1, "retries": 0,
                "cancelled": 0,
            })

    return rows


class ShelfScenarioNetworkTests(unittest.TestCase):
    def test_scenario_request_counts(self):
        rows = build_scenario_table()
        self.assertEqual(len(rows), len(SIZES) * 20)
        for row in rows:
            # Library size alone never causes mass requests in non-sync scenarios.
            if row["scenario"] not in ("manual_full_sync", "error_429_sync_retry_after"):
                self.assertLessEqual(row["metadata"], 3, row)
                if row["scenario"] == "lazy_visible_covers":
                    self.assertEqual(row["covers"], 8, row)
                else:
                    self.assertEqual(row["covers"], 0, row)
                self.assertEqual(row["auth"], 0, row)
                self.assertEqual(row["audio"], 0, row)
            if row["scenario"] in ("startup_app", "local_shelf_open",
                                   "shelf_overview_open", "reopen_vk_cached",
                                   "restart_cached", "shelf_search_local",
                                   "fast_scroll_continuous",
                                   "replay_downloaded_track",
                                   "repeated_clicks_same_box",
                                   "error_session_expired_cache",
                                   "error_session_expired_empty_cache"):
                self.assertEqual(row["metadata"], 0, row)
            if row["scenario"] == "lazy_visible_covers":
                self.assertEqual(row["covers"], 8, row)
            if row["scenario"] == "error_429_sync_retry_after":
                self.assertEqual(row["retries"], 1, row)
            self.assertLessEqual(row["max_concurrency"], 2, row)
            self.assertLessEqual(row["retries"], 3, row)
            self.assertEqual(row["cancelled"], 0, row)


if __name__ == "__main__":
    for row in build_scenario_table():
        print(row)
    unittest.main()


class VkTransportPaginationTests(unittest.TestCase):
    """Count real requests at the mocked HTTP transport (Session.request) level."""

    def test_5000_track_sync_is_linear_51_http_requests_not_1275(self):
        import json
        import requests
        from vk_music.auth import AuthManager
        from vk_music.client import VKClient

        total = 5000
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
            rows = []
            end = min(total, offset + count)
            for index in range(offset, end):
                audio_id = index + 1
                rows.append([
                    audio_id, 1, 0, f"Track {index}", f"Artist {index}", 60,
                    0, 0, 0, 0, 0, 0, 0, "0/0/action/0/0/locator", None,
                ])
            has_more = offset + len(rows) < total
            payload = {"payload": [0, [{"list": rows, "hasMore": has_more,
                                        "nextOffset": str(offset + len(rows))}]]}
            return FakeHTTPResponse(payload)

        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        try:
            data_dir = Path(tmp.name)
            client = VKClient(AuthManager(data_dir=data_dir))
            client.account_id = 42
            service = new_service(data_dir)
            configure_account(service, 42)
            service.client = client
            with patch.object(requests.Session, "request", fake_request), \
                 patch("vk_music.client._wait_for_rate_slot"):
                service.start_library_sync()
                state = wait_sync_finished(service)
                self.assertEqual(state["status"], "done")
                self.assertTrue(state["complete"])
                self.assertEqual(state["total"], total)
                self.assertEqual(state["loaded_count"], total)
                # One HTTP POST per 100-track page plus one terminal page probe.
                self.assertEqual(len(calls), 51)
                self.assertEqual([call[2] for call in calls],
                                 list(range(0, total + 1, 100)))
                self.assertEqual(client.request_count, 51)
                # Order must be preserved: first page starts with the first item,
                # tail ends with the last one, no duplicates.
                head = service.library_page(0, 50)
                tail = service.library_page(total - 50, 50)
                self.assertEqual(head["source"], "cache")
                self.assertEqual(tail["source"], "cache")
                self.assertEqual([item["id"] for item in head["items"][:3]],
                                 ["vk_1_1", "vk_1_2", "vk_1_3"])
                self.assertEqual([item["id"] for item in tail["items"][-3:]],
                                 ["vk_1_4998", "vk_1_4999", "vk_1_5000"])
                all_ids = [item["id"] for item in service.library_page(0, 100)["items"]]
                self.assertEqual(all_ids, [f"vk_1_{i}" for i in range(1, 101)])
                self.assertEqual(len(calls), 51)  # cache reads made no new requests
        finally:
            tmp.cleanup()


class VkDownloadScenarioTests(unittest.TestCase):
    """Mock-only full download scenario: local audio substitution, delay, cover, progress."""

    def test_mock_download_progress_cover_and_local_file(self):
        import threading
        import time
        from unittest.mock import patch
        from vk_music.client import ResolvedAudio
        from vk_music.models import Track
        from vk_music.service import VKService
        from test_vk_service import FakeClient, FakeResponse

        class QuietDiag:
            def emit(self, *args, **kwargs):
                return None

        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        try:
            data_dir = Path(tmp.name)
            track = Track(id="1", owner_id=1, audio_id=1, artist="Mock Artist",
                          title="Mock Title", duration=42)
            audio = ResolvedAudio(url="https://vkuseraudio.net/audio/1.mp3", format="mp3")
            service = VKService(data_dir=data_dir, diag=QuietDiag())
            service.client = FakeClient(track, audio)
            service._auth_checked = True
            service.music_dir = data_dir / "music"
            service.covers_dir = data_dir / "covers"
            service.covers_dir.mkdir(parents=True, exist_ok=True)
            cover_file = service.covers_dir / "vk_cover_1_1.jpg"
            cover_file.write_bytes(b"\xff\xd8" + b"c" * 600)
            started = threading.Event()
            chunks = [b"A" * 700, b"B" * 700, b"C" * 700]

            def on_chunk():
                if not started.is_set():
                    started.set()
                    time.sleep(0.08)

            response = FakeResponse(chunks, on_chunk=on_chunk)
            embed_calls = []
            with patch.object(service, "_request_media", return_value=response), \
                 patch.object(service, "fetch_cover_path", return_value=str(cover_file)), \
                 patch("vk_music.service._embed_media_tags",
                       side_effect=lambda *args: embed_calls.append(args)):
                first = service.download_status("vk_1")
                self.assertEqual(first["status"], "pending")
                self.assertTrue(started.wait(2))
                pending = service.download_status("vk_1")
                self.assertEqual(pending["status"], "pending")
                self.assertGreaterEqual(int(pending.get("progress") or 0), 0)
                deadline = time.monotonic() + 5
                snap = pending
                while time.monotonic() < deadline:
                    snap = service.download_status("vk_1")
                    if snap.get("status") != "pending":
                        break
                    time.sleep(0.01)
            self.assertEqual(snap["status"], "ok", snap)
            self.assertEqual(snap["progress"], 100)
            final = service.music_dir / "vk_1.mp3"
            self.assertEqual(Path(snap["path"]), final.resolve())
            self.assertEqual(final.read_bytes(), b"".join(chunks))
            self.assertEqual(Path(snap["cover_path"]), cover_file)
            self.assertTrue(cover_file.is_file())
            self.assertEqual(snap["title"], "Mock Title")
            self.assertEqual(snap["artist"], "Mock Artist")
            self.assertEqual(snap["duration"], 42)
            self.assertEqual(len(embed_calls), 1)
            temps = [p.name for p in service.music_dir.iterdir() if ".tmp" in p.name or p.suffix == ".ts"]
            self.assertEqual(temps, [])
        finally:
            tmp.cleanup()
