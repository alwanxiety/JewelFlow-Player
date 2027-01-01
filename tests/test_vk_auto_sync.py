"""Mock-only scenarios for startup automatic VK library synchronization.

No real VK/CDN/account/network access is used here: all requests are served by
recording/exploding local mock clients and synthetic caches.
"""

import json
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
for entry in (str(ROOT), str(HERE)):
    if entry not in sys.path:
        sys.path.insert(0, entry)

from vk_music.diagnostics import VKError
from vk_music.models import SearchResult, Track
from test_vk_library import (
    ExplodingVKClient,
    MutableLibraryVKClient,
    RecordingVKClient,
    cached_library_tracks,
    configure_account,
    make_service,
    wait_sync_finished,
    write_library_cache,
)

ADDED_COUNTS = (0, 1, 10, 99, 100, 101, 150, 350, 500, 1000)


def added_track(index, *, title_prefix="Added"):
    audio_id = 200000 + index + 1
    return Track(
        id=f"2_{audio_id}",
        owner_id=2,
        audio_id=audio_id,
        artist=f"Added Artist {index}",
        title=f"{title_prefix} {index}",
        duration=30 + index,
        album=None,
        cover_url=None,
        format=None,
        bitrate=None,
        available=True,
    )


def added_tracks(count):
    return [added_track(i) for i in range(count)]


def service_for(data_dir, tracks, *, account_id=42, total_old=0):
    client = MutableLibraryVKClient(tracks, account_id=account_id)
    service, _ = make_service(data_dir, account_id, client)
    return service, client


def read_all_ids(service, expected_count):
    store = service._library_store(service._library_account_id())
    entries, covered = store.slice(0, expected_count + 10)
    assert covered, "cache slice was not fully covered"
    return [service._library_item(entry)["id"] for entry in entries]


class VKAutoSyncScenarioTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.data_dir = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def _run_added_scenario(self, added, total=10000):
        case_dir = self.data_dir / f"added_{added}"
        write_library_cache(case_dir, 42, total=total, prefix="Big")
        cache_path = case_dir / "library" / "vk_library_42.json"
        before_bytes = cache_path.read_bytes()
        before_mtime = cache_path.stat().st_mtime_ns
        old = cached_library_tracks(total, "Big")
        new = added_tracks(added)
        service, client = service_for(case_dir, new + old)
        initial = service.start_library_sync(auto=True)
        self.assertEqual(initial["status"], "running")
        self.assertTrue(initial.get("auto"))
        state = wait_sync_finished(service)
        expected = [f"vk_{track.id}" for track in new + old]
        ids = read_all_ids(service, len(expected))
        self.assertEqual(state["status"], "done")
        self.assertTrue(state["complete"])
        self.assertEqual(state["loaded_count"], len(expected))
        self.assertEqual(state["total"], len(expected))
        self.assertEqual(ids, expected)
        self.assertEqual(len(ids), len(set(ids)))
        self.assertEqual(client.counts["covers"], 0)
        self.assertEqual(client.counts["audio"], 0)
        self.assertEqual(client.counts["auth"], 0)
        self.assertEqual(client.counts["metadata"], state["pages_fetched"])
        payload = json.loads(cache_path.read_text(encoding="utf-8"))
        self.assertEqual(payload["loaded_count"], len(expected))
        if added == 0:
            self.assertEqual(client.metadata_calls, [(0, 100)])
            self.assertFalse(state.get("changed"))
            self.assertEqual(cache_path.read_bytes(), before_bytes)
            self.assertEqual(cache_path.stat().st_mtime_ns, before_mtime)
        else:
            self.assertTrue(state.get("changed"))
        return state, client, ids, before_bytes

    def test_added_track_counts_on_10000_synthetic_library(self):
        expected_requests = {
            0: 1, 1: 1, 10: 1, 99: 2, 100: 2,
            101: 2, 150: 2, 350: 4, 500: 6, 1000: 11,
        }
        for added in ADDED_COUNTS:
            with self.subTest(added=added):
                state, client, _, _ = self._run_added_scenario(added)
                self.assertEqual(state["status"], "done")
                self.assertEqual(state["pages_fetched"], expected_requests[added])
                self.assertEqual(len(client.metadata_calls), expected_requests[added])
                self.assertEqual(client.counts["metadata"], expected_requests[added])

    def test_repeat_launch_immediately_after_sync_respects_cooldown(self):
        write_library_cache(self.data_dir, 42, total=10000, prefix="Big")
        old = cached_library_tracks(10000, "Big")
        new = added_tracks(3)
        service, client = service_for(self.data_dir, new + old)
        service.start_library_sync(auto=True)
        first = wait_sync_finished(service)
        self.assertEqual(first["status"], "done")
        self.assertEqual(len(client.metadata_calls), 1)
        ids_after_first = read_all_ids(service, 10003)

        # Second launch = new VKService instance over the same isolated data dir.
        service2, client2 = service_for(self.data_dir, new + old)
        started = service2.start_library_sync(auto=True)
        self.assertEqual(started["status"], "skipped")
        self.assertTrue(started["skipped"])
        self.assertEqual(started["code"], "COOLDOWN")
        self.assertGreater(started["retry_after"], 0.0)
        second = wait_sync_finished(service2)
        self.assertEqual(second["code"], "COOLDOWN")
        self.assertEqual(client2.counts["metadata"], 0)
        self.assertEqual(read_all_ids(service2, 10003), ids_after_first)

        # After cooldown expiry an unchanged auto check makes exactly one request
        # and does not rewrite the cache.
        cache_path = self.data_dir / "library" / "vk_library_42.json"
        mtime_before = cache_path.stat().st_mtime_ns
        meta_path = self.data_dir / "library" / "auto_sync_42.json"
        meta_path.write_text(json.dumps({
            "account_id": 42, "last_auto_sync_at": time.time() - 1000.0,
        }), encoding="utf-8")
        service2._auto_sync_memory.clear()
        service2.start_library_sync(auto=True)
        again = wait_sync_finished(service2)
        self.assertEqual(again["status"], "done")
        self.assertFalse(again.get("changed"))
        self.assertEqual(client2.metadata_calls, [(0, 100)])
        self.assertEqual(cache_path.stat().st_mtime_ns, mtime_before)

    def test_single_random_old_id_is_not_enough_for_overlap(self):
        write_library_cache(self.data_dir, 42, total=10000, prefix="Big")
        old = cached_library_tracks(10000, "Big")
        moved = old[5000]
        old_without = [track for track in old if track.id != moved.id]
        new = added_tracks(150)
        current = [moved] + new + old_without
        service, client = service_for(self.data_dir, current)
        service.start_library_sync(auto=True)
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "done")
        self.assertTrue(state["complete"])
        self.assertEqual(len(client.metadata_calls), 2)
        self.assertEqual(client.metadata_calls, [(0, 100), (100, 100)])
        expected = [f"vk_{track.id}" for track in current]
        ids = read_all_ids(service, len(expected))
        self.assertEqual(ids, expected)
        self.assertEqual(len(ids), len(set(ids)))

    def test_reorder_and_delete_in_checked_prefix(self):
        # One moved track to the front is unambiguous and merges in one page.
        case_dir = self.data_dir / "move_front"
        write_library_cache(case_dir, 42, total=250, prefix="Track")
        old = cached_library_tracks(250, "Track")
        current = [old[5]] + old[:5] + old[6:]
        service, client = service_for(case_dir, current)
        service.start_library_sync(auto=True)
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "done")
        self.assertEqual(len(client.metadata_calls), 1)
        expected = [f"vk_{track.id}" for track in current]
        self.assertEqual(read_all_ids(service, len(current)), expected)

        # Moving the first track to the end is ambiguous (cannot distinguish
        # deletion/move from one head page) -> FULL_SYNC_REQUIRED, old cache kept.
        for name, mutate in (
            ("move_first_end", lambda old: old[1:] + old[:1]),
            ("delete_third", lambda old: old[:2] + old[3:]),
            ("swap_50_51", lambda old: old[:49] + [old[50], old[49]] + old[51:]),
        ):
            with self.subTest(scenario=name):
                sub = self.data_dir / name
                write_library_cache(sub, 42, total=250, prefix="Track")
                old = cached_library_tracks(250, "Track")
                current = mutate(old)
                service, client = service_for(sub, current)
                service.start_library_sync(auto=True)
                state = wait_sync_finished(service)
                self.assertEqual(state["status"], "error")
                self.assertEqual(state["code"], "FULL_SYNC_REQUIRED")
                self.assertTrue(state["needs_full_sync"])
                self.assertEqual(len(client.metadata_calls), 1)
                # Existing cache snapshot is preserved.
                self.assertEqual(read_all_ids(service, 250),
                                 [f"vk_{track.id}" for track in old])
                snap = service._library_store(42).snapshot()
                self.assertTrue(snap["needs_full_sync"])
                self.assertEqual(snap["loaded_count"], 250)

    def test_empty_and_missing_cache_require_manual_full_sync_without_network(self):
        # Missing cache file.
        service, client = service_for(self.data_dir, added_tracks(5))
        state = service.start_library_sync(auto=True)
        self.assertEqual(state["status"], "error")
        self.assertEqual(state["code"], "FULL_SYNC_REQUIRED")
        self.assertTrue(state["needs_full_sync"])
        self.assertEqual(client.counts["metadata"], 0)
        self.assertFalse((self.data_dir / "library" / "vk_library_42.json").exists())

        # Existing empty cache file is kept byte-for-byte.
        empty_dir = self.data_dir / "empty"
        write_library_cache(empty_dir, 42, total=0, prefix="Track")
        cache_path = empty_dir / "library" / "vk_library_42.json"
        before = cache_path.read_bytes()
        service, client = service_for(empty_dir, added_tracks(5))
        state = service.start_library_sync(auto=True)
        self.assertEqual(state["code"], "FULL_SYNC_REQUIRED")
        self.assertEqual(client.counts["metadata"], 0)
        self.assertEqual(cache_path.read_bytes(), before)

    def test_incomplete_sparse_cache_merges_head_without_tail_pagination(self):
        write_library_cache(self.data_dir, 42, total=500, prefix="Big")
        cache_path = self.data_dir / "library" / "vk_library_42.json"
        payload = json.loads(cache_path.read_text(encoding="utf-8"))
        payload["pages"].pop("200", None)
        payload["complete"] = False
        payload["loaded_count"] = 400
        cache_path.write_text(json.dumps(payload, ensure_ascii=False), encoding="utf-8")
        old = cached_library_tracks(500, "Big")
        new = added_tracks(3)
        service, client = service_for(self.data_dir, new + old)
        service.start_library_sync(auto=True)
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "done")
        self.assertFalse(state["complete"])
        self.assertEqual(len(client.metadata_calls), 1)
        self.assertEqual(client.metadata_calls, [(0, 100)])
        snap = service._library_store(42).snapshot()
        self.assertFalse(snap["complete"])
        self.assertEqual(snap["loaded_count"], 403)
        # Every previously cached track and every new track is retained once;
        # missing pages remain missing (no automatic tail download).
        store = service._library_store(42)
        ids = []
        for _, items in sorted(store._pages.items()):
            ids.extend(entry["id"] for entry in items)
        self.assertEqual(len(ids), len(set(ids)))
        for track in new[:97]:
            self.assertIn(track.id, ids)
        self.assertIn(old[0].id, ids)
        self.assertIn(old[199].id, ids)
        self.assertIn(old[300].id, ids)
        self.assertIn(old[499].id, ids)
        self.assertNotIn(old[250].id, ids)
        self.assertEqual(len(ids), 403)

    def test_no_reliable_overlap_preserves_cache_and_requires_full_sync(self):
        write_library_cache(self.data_dir, 42, total=10000, prefix="Big")
        old = cached_library_tracks(10000, "Big")
        before_bytes = (self.data_dir / "library" / "vk_library_42.json").read_bytes()
        foreign = [added_track(i, title_prefix="Foreign") for i in range(150)]
        service, client = service_for(self.data_dir, foreign)
        service.start_library_sync(auto=True)
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "error")
        self.assertEqual(state["code"], "FULL_SYNC_REQUIRED")
        self.assertTrue(state["needs_full_sync"])
        self.assertEqual(len(client.metadata_calls), 2)  # page 0 + terminal page 1
        self.assertEqual(read_all_ids(service, 10000),
                         [f"vk_{track.id}" for track in old])

    def test_safe_auto_page_limit_and_manual_full_reconcile_continuation(self):
        # 2100 new tracks need > 20 pages; auto stops at the safe limit and
        # preserves the old cache; manual full sync continues and completes.
        write_library_cache(self.data_dir, 42, total=300, prefix="Big")
        old = cached_library_tracks(300, "Big")
        new = added_tracks(2100)
        service, client = service_for(self.data_dir, new + old)
        service.start_library_sync(auto=True)
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "error")
        self.assertEqual(state["code"], "FULL_SYNC_REQUIRED")
        self.assertTrue(state["needs_full_sync"])
        self.assertTrue(state["limit_reached"])
        self.assertEqual(len(client.metadata_calls), 20)
        self.assertEqual(read_all_ids(service, 300),
                         [f"vk_{track.id}" for track in old])

        client.metadata_calls.clear()
        service.start_library_sync(full=True)
        done = wait_sync_finished(service)
        self.assertEqual(done["status"], "done")
        self.assertTrue(done["complete"])
        expected = [f"vk_{track.id}" for track in new + old]
        self.assertEqual(read_all_ids(service, len(expected)), expected)
        self.assertEqual(len(client.metadata_calls), 25)  # 2400 tracks / 100 + terminal

    def test_connection_loss_mid_update_preserves_old_cache(self):
        write_library_cache(self.data_dir, 42, total=10000, prefix="Big")
        old = cached_library_tracks(10000, "Big")
        cache_path = self.data_dir / "library" / "vk_library_42.json"
        before_bytes = cache_path.read_bytes()
        new = added_tracks(350)
        service, client = service_for(self.data_dir, new + old)

        def hook(offset, limit, cancel_event):
            if offset == 100:
                raise VKError("TIMEOUT", "Таймаут запроса к VK", stage="library", retryable=True)

        client.hook = hook
        service.start_library_sync(auto=True)
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "error")
        self.assertEqual(state["code"], "TIMEOUT")
        self.assertEqual(len(client.metadata_calls), 2)
        self.assertEqual(cache_path.read_bytes(), before_bytes)
        self.assertEqual(read_all_ids(service, 10000),
                         [f"vk_{track.id}" for track in old])

    def test_disk_write_failure_preserves_cache(self):
        write_library_cache(self.data_dir, 42, total=10000, prefix="Big")
        old = cached_library_tracks(10000, "Big")
        cache_path = self.data_dir / "library" / "vk_library_42.json"
        before_bytes = cache_path.read_bytes()
        new = added_tracks(3)
        service, client = service_for(self.data_dir, new + old)
        with patch("vk_music.library.os.replace", side_effect=OSError("disk full")):
            service.start_library_sync(auto=True)
            state = wait_sync_finished(service)
        self.assertEqual(state["status"], "error")
        self.assertEqual(state["code"], "CACHE_WRITE_FAILED")
        self.assertEqual(len(client.metadata_calls), 1)
        self.assertEqual(cache_path.read_bytes(), before_bytes)
        self.assertEqual(read_all_ids(service, 10000),
                         [f"vk_{track.id}" for track in old])

    def test_account_switch_uses_separate_cache_and_cooldown(self):
        write_library_cache(self.data_dir, 42, total=500, prefix="Big")
        cache42 = self.data_dir / "library" / "vk_library_42.json"
        before42 = cache42.read_bytes()
        old42 = cached_library_tracks(500, "Big")
        # New account 43 has no cache yet -> requires manual full sync, 0 requests.
        service, client = service_for(self.data_dir, old42, account_id=43)
        service.start_library_sync(auto=True)
        state = wait_sync_finished(service)
        self.assertEqual(state["code"], "FULL_SYNC_REQUIRED")
        self.assertEqual(client.counts["metadata"], 0)
        self.assertEqual(cache42.read_bytes(), before42)
        self.assertFalse((self.data_dir / "library" / "vk_library_43.json").exists())

        # Separate account 43 cache + cooldown file do not collide with 42.
        write_library_cache(self.data_dir, 43, total=500, prefix="Other")
        old43 = cached_library_tracks(500, "Other")
        new43 = added_tracks(2)
        service43, client43 = service_for(self.data_dir, new43 + old43, account_id=43)
        service43.start_library_sync(auto=True)
        finished43 = wait_sync_finished(service43)
        self.assertEqual(finished43["status"], "done")
        self.assertEqual(len(client43.metadata_calls), 1)
        self.assertEqual(finished43["account_id"], 43)
        self.assertTrue((self.data_dir / "library" / "auto_sync_43.json").exists())
        self.assertFalse((self.data_dir / "library" / "auto_sync_42.json").exists())
        self.assertEqual(cache42.read_bytes(), before42)

    def test_expired_auth_429_and_captcha_stop_without_extra_requests(self):
        # Expired/auth missing: auto is skipped with zero network requests.
        write_library_cache(self.data_dir, 42, total=500, prefix="Big")
        old = cached_library_tracks(500, "Big")
        service, client = service_for(self.data_dir, old)
        configure_account(service, 42, authenticated=False)
        state = service.start_library_sync(auto=True)
        self.assertEqual(state["status"], "skipped")
        self.assertEqual(state["code"], "AUTH_REQUIRED")
        self.assertEqual(client.counts["metadata"], 0)
        self.assertEqual(read_all_ids(service, 500), [f"vk_{track.id}" for track in old])

        # 429 with large Retry-After stops and keeps cache/cooldown.
        case_429 = self.data_dir / "rl"
        write_library_cache(case_429, 42, total=500, prefix="Big")
        service, client = service_for(case_429, old)
        cache_path = case_429 / "library" / "vk_library_42.json"
        before = cache_path.read_bytes()

        def hook429(offset, limit, cancel_event):
            raise VKError(
                "RATE_LIMITED", "VK ограничил частоту запросов. Повторите позже.",
                stage="library", http_status=429, retryable=True,
                details={"retry_after": 45.0},
            )

        client.hook = hook429
        service.start_library_sync(auto=True)
        state429 = wait_sync_finished(service)
        self.assertEqual(state429["status"], "error")
        self.assertEqual(state429["code"], "RATE_LIMITED")
        self.assertGreater(state429["retry_after"], 1.0)
        self.assertEqual(client.counts["metadata"], 1)
        self.assertEqual(cache_path.read_bytes(), before)

        # CAPTCHA stops anti-abuse state, preserves cache, no retries.
        case_cap = self.data_dir / "captcha"
        write_library_cache(case_cap, 42, total=500, prefix="Big")
        service, client = service_for(case_cap, old)
        cache_path = case_cap / "library" / "vk_library_42.json"
        before = cache_path.read_bytes()

        def hook_cap(offset, limit, cancel_event):
            raise VKError("CAPTCHA", "VK требует пройти CAPTCHA", stage="library",
                          http_status=403, retryable=False)

        client.hook = hook_cap
        service.start_library_sync(auto=True)
        state_cap = wait_sync_finished(service)
        self.assertEqual(state_cap["status"], "error")
        self.assertEqual(state_cap["code"], "CAPTCHA")
        self.assertTrue(state_cap["stopped"])
        self.assertEqual(client.counts["metadata"], 1)
        self.assertEqual(cache_path.read_bytes(), before)
        status = service.status()
        self.assertTrue(status["stopped"])
        self.assertEqual(status["last_code"], "CAPTCHA")

    def test_auto_cancel_preserves_cache_and_updates_no_partial_pages(self):
        write_library_cache(self.data_dir, 42, total=500, prefix="Big")
        old = cached_library_tracks(500, "Big")
        cache_path = self.data_dir / "library" / "vk_library_42.json"
        before_bytes = cache_path.read_bytes()
        new = added_tracks(350)
        service, client = service_for(self.data_dir, new + old)
        entered = threading.Event()
        release = threading.Event()

        def hook(offset, limit, cancel_event):
            if offset == 100:
                entered.set()
                release.wait(5)

        client.hook = hook
        service.start_library_sync(auto=True)
        self.assertTrue(entered.wait(2))
        state = service.cancel_library_sync()
        self.assertTrue(state.get("cancelling"))
        release.set()
        cancelled = wait_sync_finished(service)
        self.assertEqual(cancelled["status"], "cancelled")
        self.assertEqual(cancelled["code"], "CANCELLED")
        self.assertEqual(client.counts["metadata"], 2)
        self.assertEqual(cache_path.read_bytes(), before_bytes)
        self.assertEqual(read_all_ids(service, 500),
                         [f"vk_{track.id}" for track in old])

    def test_success_cooldown_is_60_seconds_and_manual_sync_allowed(self):
        write_library_cache(self.data_dir, 42, total=500, prefix="Big")
        old = cached_library_tracks(500, "Big")
        service, client = service_for(self.data_dir, old)
        service.start_library_sync(auto=True)
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "done")
        meta_path = self.data_dir / "library" / "auto_sync_42.json"
        meta = json.loads(meta_path.read_text(encoding="utf-8"))
        self.assertEqual(meta["last_outcome"], "done")
        self.assertAlmostEqual(meta["cooldown_until"] - meta["last_auto_sync_at"], 60.0, delta=1.5)
        self.assertEqual(len(client.metadata_calls), 1)

        service.start_library_sync(auto=True)
        skipped = wait_sync_finished(service)
        self.assertEqual(skipped["status"], "skipped")
        self.assertEqual(skipped["code"], "COOLDOWN")
        self.assertLessEqual(skipped["retry_after"], 60.0)
        self.assertEqual(len(client.metadata_calls), 1)

        # Manual sync is not blocked by the automatic check cooldown.
        manual = service.start_library_sync()
        self.assertEqual(manual["status"], "running")
        manual_done = wait_sync_finished(service)
        self.assertEqual(manual_done["status"], "done")
        self.assertGreaterEqual(len(client.metadata_calls), 2)

    def test_transient_error_backoff_persists_and_manual_sync_still_runs(self):
        write_library_cache(self.data_dir, 42, total=500, prefix="Big")
        old = cached_library_tracks(500, "Big")
        service, client = service_for(self.data_dir, old)

        def timeout_hook(offset, limit, cancel_event):
            raise VKError("TIMEOUT", "Таймаут запроса к VK", stage="library", retryable=True)

        client.hook = timeout_hook
        service.start_library_sync(auto=True)
        first_state = wait_sync_finished(service)
        self.assertEqual(first_state["code"], "TIMEOUT")
        self.assertEqual(len(client.metadata_calls), 1)
        meta_path = self.data_dir / "library" / "auto_sync_42.json"
        meta = json.loads(meta_path.read_text(encoding="utf-8"))
        remaining = meta["cooldown_until"] - time.time()
        self.assertGreaterEqual(remaining, 28.0)
        self.assertLessEqual(remaining, 60.0)
        self.assertEqual(meta["failure_count"], 1)
        self.assertEqual(meta["last_outcome"], "transient_error")

        service2, client2 = service_for(self.data_dir, old)
        skipped = service2.start_library_sync(auto=True)
        self.assertEqual(skipped["status"], "skipped")
        self.assertEqual(skipped["code"], "COOLDOWN")
        self.assertGreater(skipped["retry_after"], 0.0)
        self.assertEqual(wait_sync_finished(service2)["code"], "COOLDOWN")
        self.assertEqual(client2.counts["metadata"], 0)

        # Repeated failure escalates the cooldown within 30-60 seconds.
        client2.hook = timeout_hook
        meta["cooldown_until"] = time.time() - 0.1
        meta_path.write_text(json.dumps(meta), encoding="utf-8")
        service2._auto_sync_memory.clear()
        service2.start_library_sync(auto=True)
        second_state = wait_sync_finished(service2)
        self.assertEqual(second_state["code"], "TIMEOUT")
        meta2 = json.loads(meta_path.read_text(encoding="utf-8"))
        self.assertEqual(meta2["failure_count"], 2)
        remaining2 = meta2["cooldown_until"] - time.time()
        self.assertGreaterEqual(remaining2, 40.0)
        self.assertLessEqual(remaining2, 60.0)

        meta2["cooldown_until"] = time.time() - 0.1
        meta_path.write_text(json.dumps(meta2), encoding="utf-8")
        service2._auto_sync_memory.clear()
        service2._auth_retry_until = 0.0
        service2.start_library_sync(auto=True)
        wait_sync_finished(service2)
        meta3 = json.loads(meta_path.read_text(encoding="utf-8"))
        self.assertEqual(meta3["failure_count"], 3)
        self.assertAlmostEqual(meta3["cooldown_until"] - time.time(), 60.0, delta=2.0)

        # Manual sync remains available even while persisted auto cooldown is active.
        meta3["cooldown_until"] = time.time() + 120.0
        meta_path.write_text(json.dumps(meta3), encoding="utf-8")
        service2._auto_sync_memory.clear()
        service2._auth_retry_until = 0.0
        client2.hook = None
        before = len(client2.metadata_calls)
        manual = service2.start_library_sync()
        self.assertEqual(manual["status"], "running")
        self.assertFalse(manual.get("skipped"))
        self.assertEqual(wait_sync_finished(service2)["status"], "done")
        self.assertGreater(len(client2.metadata_calls), before)

    def test_rate_limit_cooldown_persists_and_blocks_next_auto_instance(self):
        write_library_cache(self.data_dir, 42, total=500, prefix="Big")
        old = cached_library_tracks(500, "Big")
        service, client = service_for(self.data_dir, old)

        def hook429(offset, limit, cancel_event):
            raise VKError(
                "RATE_LIMITED", "VK ограничил частоту запросов. Повторите позже.",
                stage="library", http_status=429, retryable=True,
                details={"retry_after": 45.0},
            )

        client.hook = hook429
        service.start_library_sync(auto=True)
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "error")
        self.assertEqual(state["code"], "RATE_LIMITED")
        self.assertEqual(len(client.metadata_calls), 1)
        meta_path = self.data_dir / "library" / "auto_sync_42.json"
        meta = json.loads(meta_path.read_text(encoding="utf-8"))
        self.assertEqual(meta["last_outcome"], "rate_limited")
        remaining = meta["cooldown_until"] - time.time()
        self.assertGreaterEqual(remaining, 40.0)
        self.assertLessEqual(remaining, 46.0)

        service2, client2 = service_for(self.data_dir, old)
        skipped = service2.start_library_sync(auto=True)
        self.assertEqual(skipped["status"], "skipped")
        self.assertEqual(skipped["code"], "COOLDOWN")
        self.assertEqual(wait_sync_finished(service2)["code"], "COOLDOWN")
        self.assertEqual(client2.counts["metadata"], 0)

    def test_captcha_blocks_followup_auto_without_extra_requests(self):
        write_library_cache(self.data_dir, 42, total=500, prefix="Big")
        old = cached_library_tracks(500, "Big")
        service, client = service_for(self.data_dir, old)

        def hook_captcha(offset, limit, cancel_event):
            raise VKError("CAPTCHA", "VK требует пройти CAPTCHA", stage="library",
                          http_status=403, retryable=False)

        client.hook = hook_captcha
        service.start_library_sync(auto=True)
        first = wait_sync_finished(service)
        self.assertEqual(first["code"], "CAPTCHA")
        self.assertEqual(len(client.metadata_calls), 1)
        followup = service.start_library_sync(auto=True)
        self.assertEqual(followup["status"], "skipped")
        self.assertEqual(followup["code"], "CAPTCHA")
        self.assertEqual(wait_sync_finished(service)["code"], "CAPTCHA")
        self.assertEqual(len(client.metadata_calls), 1)

        # The anti-abuse stop is per account and survives a bridge restart.
        service2, client2 = service_for(self.data_dir, old)
        persisted = service2.start_library_sync(auto=True)
        self.assertEqual(persisted["status"], "skipped")
        self.assertEqual(persisted["code"], "CAPTCHA")
        self.assertTrue(persisted.get("stopped"))
        self.assertEqual(wait_sync_finished(service2)["code"], "CAPTCHA")
        self.assertEqual(client2.counts["metadata"], 0)
        manual = service2.start_library_sync()
        self.assertEqual(wait_sync_finished(service2)["code"], "CAPTCHA")
        self.assertEqual(client2.counts["metadata"], 0)

    def test_library_cache_snapshot_batch_and_sparse_cache(self):
        write_library_cache(self.data_dir, 42, total=1003, prefix="Big")
        service, client = service_for(self.data_dir, cached_library_tracks(1003, "Big"))
        snapshot = service.library_cache_snapshot()
        self.assertEqual(snapshot["status"], "ok")
        self.assertEqual(snapshot["loaded_count"], 1003)
        self.assertEqual(len(snapshot["items"]), 1003)
        self.assertTrue(snapshot["complete"])
        self.assertFalse(snapshot["cache_miss"])
        ids = [item["id"] for item in snapshot["items"]]
        self.assertEqual(ids, [f"vk_1_{index + 1}" for index in range(1003)])
        self.assertEqual(client.counts["metadata"], 0)

        # Remove a middle page: all remaining entries are returned once and in
        # stable order even though the cache has a sparse gap.
        cache_path = self.data_dir / "library" / "vk_library_42.json"
        payload = json.loads(cache_path.read_text(encoding="utf-8"))
        payload["pages"].pop("100", None)
        cache_path.write_text(json.dumps(payload, ensure_ascii=False), encoding="utf-8")
        service2, client2 = service_for(self.data_dir, cached_library_tracks(1003, "Big"))
        sparse = service2.library_cache_snapshot()
        sparse_ids = [item["id"] for item in sparse["items"]]
        self.assertEqual(len(sparse_ids), 903)
        self.assertEqual(len(sparse_ids), len(set(sparse_ids)))
        self.assertEqual(sparse_ids, ids[:100] + ids[200:])
        self.assertEqual(sparse["loaded_count"], 903)
        self.assertFalse(sparse["complete"])
        self.assertEqual(client2.counts["metadata"], 0)

    def test_simultaneous_manual_and_auto_sync_single_flight(self):
        write_library_cache(self.data_dir, 42, total=10000, prefix="Big")
        old = cached_library_tracks(10000, "Big")
        new = added_tracks(3)
        service, client = service_for(self.data_dir, new + old)
        entered = threading.Event()
        release = threading.Event()

        def hook(offset, limit, cancel_event):
            if offset == 0:
                entered.set()
                release.wait(5)

        client.hook = hook
        service.start_library_sync(auto=True)
        self.assertTrue(entered.wait(2))
        duplicate = service.start_library_sync(full=True)
        self.assertTrue(duplicate.get("already_running"))
        self.assertEqual(client.counts["metadata"], 1)
        release.set()
        state = wait_sync_finished(service)
        self.assertEqual(state["status"], "done")
        self.assertEqual(client.counts["metadata"], 1)
        expected = [f"vk_{track.id}" for track in new + old]
        self.assertEqual(read_all_ids(service, len(expected)), expected)

        # Manual first, auto request while manual is running: still one sync.
        case_dir = self.data_dir / "manual_first"
        write_library_cache(case_dir, 42, total=10000, prefix="Big")
        service2, client2 = service_for(case_dir, new + old)
        entered2 = threading.Event()
        release2 = threading.Event()

        def hook2(offset, limit, cancel_event):
            if offset == 0:
                entered2.set()
                release2.wait(5)

        client2.hook = hook2
        service2.start_library_sync()
        self.assertTrue(entered2.wait(2))
        duplicate2 = service2.start_library_sync(auto=True)
        self.assertTrue(duplicate2.get("already_running"))
        self.assertEqual(client2.counts["metadata"], 1)
        release2.set()
        state2 = wait_sync_finished(service2)
        self.assertEqual(state2["status"], "done")
        self.assertEqual(client2.counts["metadata"], 1)


def build_auto_sync_table(total=10000):
    """Run the mock added-count scenarios and return report rows."""
    rows = []
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        root = Path(tmp)
        for added in ADDED_COUNTS:
            case_dir = root / f"case_{added}"
            write_library_cache(case_dir, 42, total=total, prefix="Big")
            old = cached_library_tracks(total, "Big")
            new = added_tracks(added)
            service, client = service_for(case_dir, new + old)
            service.start_library_sync(auto=True)
            state = wait_sync_finished(service)
            expected = [f"vk_{track.id}" for track in new + old]
            ids = read_all_ids(service, len(expected))
            rows.append({
                "added": added,
                "requests": client.counts["metadata"],
                "pages_fetched": state.get("pages_fetched", 0),
                "final_tracks": state.get("loaded_count", 0),
                "order_ok": ids == expected,
                "no_dupes": len(ids) == len(set(ids)),
                "cache_preserved": state.get("status") == "done",
            })
    return rows


if __name__ == "__main__":
    unittest.main()
