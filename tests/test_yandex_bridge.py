import importlib.util
import json
import os
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from vk_music.diagnostics import VKError
from vk_music.models import SearchResult, Track


def _load_bridge(tmp_root: Path):
    old_local = os.environ.get("LOCALAPPDATA")
    old_vk = os.environ.get("JEWELFLOW_VK_DATA")
    old_argv = sys.argv[:]
    os.environ["LOCALAPPDATA"] = str(tmp_root)
    os.environ["JEWELFLOW_VK_DATA"] = str(tmp_root / "VK")
    if "--soundcloud-diagnostic" not in sys.argv:
        sys.argv.append("--soundcloud-diagnostic")
    try:
        spec = importlib.util.spec_from_file_location("ym_bridge_test_module", ROOT / "ym_bridge.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return module
    finally:
        sys.argv[:] = old_argv
        if old_local is None:
            os.environ.pop("LOCALAPPDATA", None)
        else:
            os.environ["LOCALAPPDATA"] = old_local
        if old_vk is None:
            os.environ.pop("JEWELFLOW_VK_DATA", None)
        else:
            os.environ["JEWELFLOW_VK_DATA"] = old_vk


class FakeAccount:
    full_name = "Test User"
    login = "tester"


class FakeMe:
    account = FakeAccount()


class FakeClient:
    init_gate = None
    init_started = None

    def __init__(self, token=None):
        self.token = token
        self.me = None

    def init(self, timeout=None):
        if self.init_started is not None:
            self.init_started.set()
        if self.init_gate is not None:
            self.init_gate.wait(5)
        self.me = FakeMe()
        return self


class BridgeTestBase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._import_tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.mod = _load_bridge(Path(cls._import_tmp.name))

    @classmethod
    def tearDownClass(cls):
        cls._import_tmp.cleanup()

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        self.mod.TOKEN_FILE = str(root / "ym_token.dat")
        self.mod.LEGACY_TOKEN_FILES = [str(root / "legacy_a.txt"), str(root / "legacy_b.txt")]
        self.mod.BRIDGE_KEY = "k" * 64
        self.mod.g_auth_epoch += 1
        self.mod.g_client = None
        self.mod.g_is_authenticated = False
        self.mod.g_user_name = ""
        self.mod.g_logout_blocked = False
        self.mod.g_last_logout_generation = 0
        FakeClient.init_gate = None
        FakeClient.init_started = None
        self.client_patch = patch.object(self.mod, "Client", FakeClient)
        self.client_patch.start()

    def tearDown(self):
        self.client_patch.stop()
        self.tmp.cleanup()

    def _request(self, path, method="GET", body=None, key=None, origin=None):
        data = None
        headers = {}
        if key is not False:
            headers["X-JewelFlow-Key"] = key if key is not None else self.mod.BRIDGE_KEY
        if origin is not None:
            headers["Origin"] = origin
        if body is not None:
            data = json.dumps(body).encode("utf-8")
            headers["Content-Type"] = "application/json"
        req = urllib.request.Request(self.base + path, data=data, headers=headers, method=method)
        try:
            with urllib.request.urlopen(req, timeout=5) as resp:
                return resp.status, json.loads(resp.read().decode("utf-8"))
        except urllib.error.HTTPError as err:
            try:
                return err.code, json.loads(err.read().decode("utf-8"))
            finally:
                err.close()

    def _start_server(self):
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), self.mod.YmBridgeHandler)
        self.server.daemon_threads = True
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.base = f"http://127.0.0.1:{self.server.server_address[1]}"

    def _stop_server(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=5)


class YandexLogoutTests(BridgeTestBase):
    def test_secure_token_roundtrip_and_no_plaintext(self):
        token = "secret-yandex-token-123"
        self.mod._write_secure_token(token)
        raw = Path(self.mod.TOKEN_FILE).read_bytes()
        self.assertTrue(raw.startswith(self.mod.YANDEX_TOKEN_MAGIC))
        self.assertNotIn(token.encode("utf-8"), raw)
        self.assertEqual(self.mod._read_secure_token(), token)

    def test_logout_success_removes_token_and_allows_relogin(self):
        self.mod._write_secure_token("old-token")
        self.mod.g_is_authenticated = True
        self.mod.g_user_name = "Test User"
        self.mod.g_client = FakeClient("old-token")
        self._start_server()
        try:
            status, data = self._request("/logout")
            self.assertEqual(status, 200)
            self.assertEqual(data["status"], "ok")
            self.assertFalse(data["authenticated"])
            self.assertFalse(os.path.exists(self.mod.TOKEN_FILE))
            self.assertFalse(self.mod.g_is_authenticated)
            self.assertEqual(self.mod.g_user_name, "")
            self.assertEqual(self.mod.find_saved_token(), "")

            status, data = self._request("/auth", method="POST", body={"token": "new-token"})
            self.assertEqual(status, 200)
            self.assertEqual(data["status"], "ok")
            self.assertTrue(data["authenticated"])
            self.assertEqual(self.mod.find_saved_token(), "new-token")
        finally:
            self._stop_server()

    def test_logout_missing_token(self):
        self._start_server()
        try:
            status, data = self._request("/logout")
            self.assertEqual(status, 200)
            self.assertEqual(data["status"], "ok")
            self.assertFalse(data["authenticated"])
            self.assertFalse(self.mod.g_is_authenticated)
        finally:
            self._stop_server()

    def test_logout_deletion_failure_reports_error_and_blocks_restore(self):
        self.mod._write_secure_token("locked-token")
        self.mod.g_is_authenticated = True
        self.mod.g_user_name = "Test User"
        self.mod.g_client = FakeClient("locked-token")
        self._start_server()
        try:
            with patch.object(self.mod.os, "remove", side_effect=PermissionError("denied")):
                status, data = self._request("/logout")
            self.assertEqual(status, 500)
            self.assertEqual(data["status"], "error")
            self.assertFalse(data["authenticated"])
            self.assertTrue(data.get("message"))
            self.assertFalse(self.mod.g_is_authenticated)
            self.assertEqual(self.mod.g_user_name, "")
            self.assertEqual(self.mod.find_saved_token(), "")
        finally:
            self._stop_server()

    def test_stale_background_restore_cannot_revive_logged_out_session(self):
        FakeClient.init_gate = threading.Event()
        FakeClient.init_started = threading.Event()
        original = FakeClient("old-token")
        self.mod.g_is_authenticated = True
        self.mod.g_client = original
        epoch = self.mod.g_auth_epoch
        worker = threading.Thread(target=self.mod.restore_saved_account,
                                  args=("old-token", original, epoch), daemon=True)
        worker.start()
        self.assertTrue(FakeClient.init_started.wait(5))
        self._start_server()
        try:
            status, data = self._request("/logout")
            self.assertEqual(status, 200)
        finally:
            self._stop_server()
            FakeClient.init_gate.set()
            worker.join(timeout=5)
        self.assertFalse(self.mod.g_is_authenticated)
        self.assertIsNot(self.mod.g_client, original)
        self.assertEqual(self.mod.g_user_name, "")

    def test_stale_auth_generation_after_logout_is_rejected(self):
        self._start_server()
        try:
            status, data = self._request("/logout?generation=5")
            self.assertEqual(status, 200)
            self.assertEqual(data["status"], "ok")
            status, data = self._request("/auth", method="POST",
                                         body={"token": "stale-token", "generation": 4})
            self.assertEqual(status, 409)
            self.assertEqual(data["status"], "error")
            self.assertFalse(self.mod.g_is_authenticated)
            self.assertFalse(os.path.exists(self.mod.TOKEN_FILE))
            status, data = self._request("/auth", method="POST",
                                         body={"token": "fresh-token", "generation": 6})
            self.assertEqual(status, 200)
            self.assertEqual(data["status"], "ok")
            self.assertTrue(self.mod.g_is_authenticated)
            self.assertEqual(self.mod.find_saved_token(), "fresh-token")
        finally:
            self._stop_server()

    def test_logout_cancels_inflight_auth_request(self):
        FakeClient.init_gate = threading.Event()
        FakeClient.init_started = threading.Event()
        self._start_server()
        try:
            results = {}

            def do_auth():
                results["value"] = self.mod.authenticate_yandex_token("late-token")

            worker = threading.Thread(target=do_auth, daemon=True)
            worker.start()
            self.assertTrue(FakeClient.init_started.wait(5))
            status, data = self._request("/logout")
            self.assertEqual(status, 200)
            FakeClient.init_gate.set()
            worker.join(timeout=5)
            self.assertEqual(results["value"][0]["status"], "error")
            self.assertEqual(results["value"][1], 409)
            self.assertFalse(self.mod.g_is_authenticated)
            self.assertFalse(os.path.exists(self.mod.TOKEN_FILE))
        finally:
            FakeClient.init_gate.set()
            self._stop_server()

    def test_legacy_token_migration_success_and_failure_keeps_session(self):
        legacy = Path(self.mod.LEGACY_TOKEN_FILES[0])
        legacy.write_text("legacy-token", encoding="utf-8")
        token = self.mod.find_saved_token()
        self.assertEqual(token, "legacy-token")
        self.assertFalse(legacy.exists())
        raw = Path(self.mod.TOKEN_FILE).read_bytes()
        self.assertTrue(raw.startswith(self.mod.YANDEX_TOKEN_MAGIC))
        self.assertNotIn(b"legacy-token", raw)
        self.assertEqual(self.mod._read_secure_token(), "legacy-token")

        os.remove(self.mod.TOKEN_FILE)
        legacy.write_text("legacy-token-2", encoding="utf-8")
        with patch.object(self.mod, "_write_secure_token", side_effect=OSError("disk")):
            token = self.mod.find_saved_token()
        self.assertEqual(token, "legacy-token-2")
        self.assertTrue(legacy.exists())
        self.assertEqual(legacy.read_text(encoding="utf-8"), "legacy-token-2")

    def test_auth_requires_post_body_and_bridge_key(self):
        self._start_server()
        try:
            status, data = self._request("/auth?token=leaked", method="GET")
            self.assertEqual(status, 405)
            self.assertFalse(self.mod.g_is_authenticated)

            status, data = self._request("/auth", method="POST", body={"token": "x"}, key=False)
            self.assertEqual(status, 403)
            self.assertFalse(self.mod.g_is_authenticated)

            status, data = self._request("/auth", method="POST", body={"token": "good-token"})
            self.assertEqual(status, 200)
            self.assertEqual(data["status"], "ok")
            self.assertTrue(data["authenticated"])
            self.assertEqual(self.mod.find_saved_token(), "good-token")
        finally:
            self._stop_server()


class FakeVKDiag:
    def emit(self, *args, **kwargs):
        return None


class FakeVKBridgeClient:
    def __init__(self, total=80, account_id=42, title_prefix="Track"):
        self.account_id = account_id
        self.total = total
        self.title_prefix = title_prefix
        self.counts = {"metadata": 0, "covers": 0, "auth": 0, "audio": 0}
        self.metadata_calls = []
        self.hook = None
        self._lock = threading.Lock()

    def authenticate(self):
        with self._lock:
            self.counts["auth"] += 1
        return self.account_id

    def my_tracks(self, limit=50, offset=0, cancel_event=None):
        with self._lock:
            self.counts["metadata"] += 1
            self.metadata_calls.append((int(offset), int(limit)))
        if cancel_event is not None and cancel_event.is_set():
            raise VKError("CANCELLED", "Запрос отменён", stage="library", retryable=False)
        hook = self.hook
        if hook is not None:
            hook(int(offset), int(limit), cancel_event)
        if cancel_event is not None and cancel_event.is_set():
            raise VKError("CANCELLED", "Запрос отменён", stage="library", retryable=False)
        page = [
            Track(
                id=f"1_{index + 1}", owner_id=1, audio_id=index + 1,
                artist=f"Artist {index}", title=f"{self.title_prefix} {index}",
                duration=60 + index, album=f"Album {index // 10}",
            )
            for index in range(int(offset), min(self.total, int(offset) + int(limit)))
        ]
        next_offset = int(offset) + len(page) if len(page) == int(limit) else None
        return SearchResult(tracks=page, total_returned=len(page), next_offset=next_offset)

    def lookup_track(self, track_id):
        with self._lock:
            self.counts["metadata"] += 1
        raise AssertionError("lookup_track must not be called")

    def cached_track(self, track_id):
        return None

    def search(self, *args, **kwargs):
        raise AssertionError("search must not be called")

    def resolve_audio(self, track):
        with self._lock:
            self.counts["audio"] += 1
        raise AssertionError("resolve_audio must not be called")

    def close(self):
        pass


class VKBridgeLibraryRouteTests(BridgeTestBase):
    def setUp(self):
        super().setUp()
        self._orig_vk_service = self.mod.VK_SERVICE
        self.vk_data_dir = Path(self.tmp.name) / "VK"
        self.vk_service = self.mod.VKService(data_dir=self.vk_data_dir, diag=FakeVKDiag())
        self.vk_service.music_dir = self.vk_data_dir / "music"
        self.vk_service.covers_dir = self.vk_data_dir / "covers"
        self._activate_vk(self.vk_service, 42)
        self.vk_client = FakeVKBridgeClient(total=80, account_id=42)
        self.vk_service.client = self.vk_client
        self.mod.VK_SERVICE = self.vk_service
        self._start_server()

    def _activate_vk(self, service, account_id):
        service._authenticated = True
        service._account_id = account_id
        service._last_account_id = account_id
        service._auth_checked = True
        service._user_name = f"VK ID {account_id}"
        service._auth_message = "Аккаунт VK подключён"
        service._session_expired = False
        service._auth_stopped = False
        service._auth_stop_message = ""
        service._auth_retry_until = 0.0

    def tearDown(self):
        try:
            self.vk_service.cancel_library_sync()
            deadline = time.monotonic() + 2.0
            while time.monotonic() < deadline and self.vk_service.library_sync_status().get("running"):
                time.sleep(0.01)
            self.vk_service.close()
        finally:
            self.mod.VK_SERVICE = self._orig_vk_service
            self._stop_server()
            super().tearDown()

    def _set_vk_client(self, total=5000, account_id=42):
        self.vk_client = FakeVKBridgeClient(total=total, account_id=account_id)
        self.vk_client.account_id = account_id
        self.vk_service.client = self.vk_client
        return self.vk_client

    def _wait_http(self, predicate, timeout=6.0, message="condition was not met"):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            value = predicate()
            if value:
                return value
            time.sleep(0.01)
        self.fail(message)

    def test_vk_library_routes_require_bridge_key_and_reject_origin(self):
        paths = [
            "/vk/library/status",
            "/vk/library/page?offset=0&limit=10",
            "/vk/library/sync",
            "/vk/library/sync/cancel",
        ]
        for path in paths:
            with self.subTest(path=path):
                status, data = self._request(path, key=False)
                self.assertEqual(status, 403)
                self.assertEqual(data["status"], "error")
                status, data = self._request(path, key="wrong-key")
                self.assertEqual(status, 403)
                status, data = self._request(path, origin="https://evil.example")
                self.assertEqual(status, 403)
        status, data = self._request("/vk/library/status")
        self.assertEqual(status, 200)
        self.assertEqual(data["status"], "ok")
        status, data = self._request("/vk/library/page", method="POST", body={})
        self.assertEqual(status, 404)
        status, data = self._request("/vk/library/page?offset=0&limit=10")
        self.assertEqual(status, 200)
        self.assertEqual(data["status"], "ok")
        status, data = self._request("/vk/library/sync")
        self.assertEqual(status, 200)
        self.assertIn("status", data)
        status, data = self._request("/vk/library/sync/cancel")
        self.assertEqual(status, 200)
        self.assertIn("status", data)
        self.assertEqual(self.vk_client.counts["auth"], 0)
        self.assertEqual(self.vk_client.counts["audio"], 0)
        self.assertEqual(self.vk_client.counts["covers"], 0)

    def test_vk_library_page_json_shape_and_cache_hits(self):
        status, data = self._request("/vk/library/page?offset=0&limit=20")
        self.assertEqual(status, 200)
        self.assertEqual(data["status"], "ok")
        self.assertEqual(data["source"], "network")
        self.assertEqual(data["offset"], 0)
        self.assertEqual(data["limit"], 20)
        self.assertEqual(data["total"], 80)
        self.assertEqual(data["loaded_count"], 80)
        self.assertTrue(data["complete"])
        self.assertTrue(data["has_more"])
        self.assertEqual(data["next_offset"], 20)
        self.assertEqual(data["account_id"], 42)
        self.assertEqual(len(data["items"]), 20)
        self.assertEqual(data["items"], data["tracks"])
        expected_keys = {"id", "title", "artist", "album", "duration", "has_thumbnail"}
        self.assertEqual(set(data["items"][0].keys()), expected_keys)
        self.assertEqual(data["items"][0]["id"], "vk_1_1")
        self.assertEqual(data["items"][0]["title"], "Track 0")
        self.assertEqual(data["items"][-1]["id"], "vk_1_20")
        self.assertEqual(self.vk_client.metadata_calls, [(0, 100)])
        self.assertEqual(self.vk_client.counts, {"metadata": 1, "covers": 0, "auth": 0, "audio": 0})

        status, data2 = self._request("/vk/library/page?offset=20&limit=20")
        self.assertEqual(status, 200)
        self.assertEqual(data2["source"], "cache")
        self.assertEqual(data2["items"][0]["id"], "vk_1_21")
        self.assertEqual(data2["items"][-1]["id"], "vk_1_40")
        self.assertEqual(self.vk_client.counts["metadata"], 1)

        status, data3 = self._request("/vk/library/page?offset=60&limit=20")
        self.assertEqual(status, 200)
        self.assertEqual(data3["source"], "cache")
        self.assertFalse(data3["has_more"])
        self.assertIsNone(data3["next_offset"])
        self.assertEqual(data3["items"][0]["id"], "vk_1_61")
        self.assertEqual(self.vk_client.counts["metadata"], 1)
        self.assertNotIn("secret", json.dumps(data).lower())

    def test_vk_library_page_uncached_single_page_and_offline_error(self):
        self._set_vk_client(total=5000)
        status, data = self._request("/vk/library/page?offset=4000&limit=20")
        self.assertEqual(status, 200)
        self.assertEqual(data["source"], "network")
        self.assertEqual(data["items"][0]["id"], "vk_1_4001")
        self.assertEqual(data["loaded_count"], 100)
        self.assertFalse(data["complete"])
        self.assertIsNone(data["total"])
        self.assertTrue(data["has_more"])
        self.assertEqual(self.vk_client.metadata_calls, [(4000, 100)])
        status, data = self._request("/vk/library/page?offset=4900&limit=10")
        self.assertEqual(status, 200)
        self.assertEqual(data["items"][0]["id"], "vk_1_4901")
        self.assertEqual(self.vk_client.metadata_calls, [(4000, 100), (4900, 100)])
        # Cache-only miss never touches the network.
        status, data = self._request("/vk/library/page?offset=3000&limit=20&cache_only=1")
        self.assertEqual(status, 200)
        self.assertEqual(data["source"], "cache")
        self.assertTrue(data.get("cache_miss"))
        self.assertEqual(self.vk_client.counts["metadata"], 2)

        self.vk_service._mark_expired()
        status, cached = self._request("/vk/library/page?offset=4000&limit=20")
        self.assertEqual(status, 200)
        self.assertEqual(cached["source"], "cache")
        self.assertEqual(cached["items"][0]["id"], "vk_1_4001")
        self.assertEqual(self.vk_client.counts["metadata"], 2)
        status, error = self._request("/vk/library/page?offset=1000&limit=20")
        self.assertEqual(status, 401)
        self.assertEqual(error["status"], "error")
        self.assertEqual(error["code"], "AUTH_REQUIRED")
        self.assertTrue(error["session_expired"])
        self.assertTrue(error["auth_required"])
        self.assertEqual(self.vk_client.counts["metadata"], 2)
        self.assertEqual(self.vk_client.counts["auth"], 0)

    def test_vk_library_page_rate_limited_error_payload(self):
        def hook(offset, limit, cancel_event):
            raise VKError(
                "RATE_LIMITED", "VK ограничил частоту запросов. Повторите позже.",
                stage="library", http_status=429, retryable=True,
                details={"retry_after": 12.0, "cooldown": True},
            )

        self.vk_client.hook = hook
        status, data = self._request("/vk/library/page?offset=0&limit=20")
        self.assertEqual(status, 429)
        self.assertEqual(data["status"], "error")
        self.assertEqual(data["code"], "RATE_LIMITED")
        self.assertEqual(data["retry_after"], 12.0)
        self.assertEqual(self.vk_client.counts["metadata"], 1)
        self.assertTrue(self.vk_service.status()["authenticated"])

    def test_vk_library_sync_full_route_reconciles_entire_library(self):
        client = self._set_vk_client(total=250)
        status, state = self._request("/vk/library/sync?start=1&full=1")
        self.assertEqual(status, 200)
        self.assertEqual(state["status"], "running")
        self.assertTrue(state["full"])
        status, done = self._wait_http(
            lambda: (lambda r: r if r[1].get("status") not in ("running", "idle") else None)(
                self._request("/vk/library/sync")),
            message="full sync did not finish",
        )
        self.assertEqual(done["status"], "done")
        self.assertTrue(done["complete"])
        self.assertFalse(done["needs_full_sync"])
        self.assertEqual(done["loaded_count"], 250)
        self.assertEqual(done["total"], 250)
        self.assertEqual(client.metadata_calls, [(0, 100), (100, 100), (200, 100)])

    def test_vk_library_sync_routes_start_poll_cancel_resume(self):
        client = self._set_vk_client(total=5000)
        reached = threading.Event()
        release = threading.Event()

        def hook(offset, limit, cancel_event):
            if offset == 200:
                reached.set()
                release.wait(5)

        client.hook = hook
        status, state = self._request("/vk/library/sync?start=1")
        self.assertEqual(status, 200)
        self.assertEqual(state["status"], "running")
        self.assertTrue(state["running"])
        for key in ("account_id", "next_offset", "loaded_count", "total",
                    "complete", "pages_fetched", "message", "code", "retry_after"):
            self.assertIn(key, state)
        self.assertTrue(reached.wait(3))
        self._wait_http(lambda: len(client.metadata_calls) >= 3, message="sync did not reach page 200")
        status, polled = self._request("/vk/library/sync")
        self.assertEqual(status, 200)
        self.assertEqual(polled["status"], "running")
        self.assertEqual(polled["next_offset"], 200)
        status, cancel_state = self._request("/vk/library/sync/cancel")
        self.assertEqual(status, 200)
        self.assertTrue(cancel_state["cancelling"])
        release.set()
        status, cancelled = self._wait_http(
            lambda: (lambda r: r if r[1].get("status") != "running" else None)(
                self._request("/vk/library/sync")),
            message="sync did not cancel",
        )
        self.assertEqual(status, 200)
        self.assertEqual(cancelled["status"], "cancelled")
        self.assertFalse(cancelled["running"])
        self.assertEqual(cancelled["next_offset"], 200)
        self.assertEqual(cancelled["loaded_count"], 200)
        self.assertFalse(cancelled["complete"])
        self.assertEqual(len(client.metadata_calls), 3)
        cache_path = self.vk_data_dir / "library" / "vk_library_42.json"
        payload = json.loads(cache_path.read_text(encoding="utf-8"))
        self.assertEqual(sorted(payload["pages"].keys(), key=int), ["0", "100"])

        client.hook = None
        status, resumed = self._request("/vk/library/sync?start=1")
        self.assertEqual(status, 200)
        self.assertEqual(resumed["status"], "running")
        status, done = self._wait_http(
            lambda: (lambda r: r if r[1].get("status") not in ("running", "idle") else None)(
                self._request("/vk/library/sync")),
            message="sync did not finish",
        )
        self.assertEqual(done["status"], "done")
        self.assertTrue(done["complete"])
        self.assertEqual(done["total"], 5000)
        self.assertEqual(done["loaded_count"], 5000)
        self.assertEqual(client.metadata_calls[3], (200, 100))
        self.assertNotIn(0, [offset for offset, _ in client.metadata_calls[3:]])
        self.assertNotIn(100, [offset for offset, _ in client.metadata_calls[3:]])
        self.assertEqual(client.counts["auth"], 0)
        self.assertEqual(client.counts["audio"], 0)
        self.assertEqual(client.counts["covers"], 0)

    def test_vk_library_sync_start_is_single_flight(self):
        client = self._set_vk_client(total=5000)
        entered = threading.Event()
        release = threading.Event()

        def hook(offset, limit, cancel_event):
            if offset == 0:
                entered.set()
                release.wait(5)

        client.hook = hook
        status, first = self._request("/vk/library/sync?start=1")
        self.assertEqual(status, 200)
        self.assertEqual(first["status"], "running")
        self.assertTrue(entered.wait(3))
        status, second = self._request("/vk/library/sync?start=1")
        self.assertEqual(status, 200)
        self.assertEqual(second["status"], "running")
        self.assertTrue(second["already_running"])
        self.assertEqual(len(client.metadata_calls), 1)
        release.set()
        status, done = self._wait_http(
            lambda: (lambda r: r if r[1].get("status") == "done" else None)(
                self._request("/vk/library/sync")),
            message="sync did not finish",
        )
        self.assertEqual(done["status"], "done")
        self.assertEqual(len(client.metadata_calls), 51)

    def test_status_reports_vk_stopped_last_code_and_message(self):
        def hook(offset, limit, cancel_event):
            raise VKError("CAPTCHA", "VK требует пройти CAPTCHA",
                          stage="library", http_status=403, retryable=False)

        self.vk_client.hook = hook
        status, state = self._request("/vk/library/sync?start=1")
        self.assertEqual(status, 200)
        status, failed = self._wait_http(
            lambda: (lambda r: r if r[1].get("status") not in ("running", "idle") else None)(
                self._request("/vk/library/sync")),
            message="sync did not fail",
        )
        self.assertEqual(failed["status"], "error")
        self.assertEqual(failed["code"], "CAPTCHA")
        self.assertTrue(failed["stopped"])
        self.assertTrue(failed["message"])
        self.assertEqual(self.vk_client.counts["metadata"], 1)

        status, overall = self._request("/status")
        self.assertEqual(status, 200)
        self.assertTrue(overall["vk_stopped"])
        self.assertEqual(overall["vk_last_code"], "CAPTCHA")
        self.assertTrue(overall["vk_stopped_message"])
        self.assertTrue(overall["vk_authenticated"])
        self.assertFalse(overall["vk_session_expired"])
        self.assertIn("vk_library", overall["features"])

        status, library = self._request("/vk/library/status")
        self.assertEqual(status, 200)
        self.assertEqual(library["status"], "ok")
        self.assertTrue(library["stopped"])
        self.assertEqual(library["last_code"], "CAPTCHA")
        self.assertTrue(library["stopped_message"])
        self.assertEqual(library["loaded_count"], 0)
        self.assertFalse(library["complete"])
        self.assertEqual(library["sync"]["status"], "error")
        self.assertEqual(library["sync"]["code"], "CAPTCHA")

        status, error = self._request("/vk/library/page?offset=0&limit=20")
        self.assertEqual(status, 502)
        self.assertEqual(error["status"], "error")
        self.assertEqual(error["code"], "VK_STOPPED")
        self.assertTrue(error["vk_stopped"])
        self.assertEqual(error["vk_last_code"], "CAPTCHA")
        self.assertEqual(self.vk_client.counts["metadata"], 1)

    def test_vk_library_status_is_offline_and_thumbnail_uses_cached_cover(self):
        status, lib = self._request("/vk/library/status")
        self.assertEqual(status, 200)
        self.assertEqual(lib["status"], "ok")
        self.assertEqual(lib["loaded_count"], 0)
        self.assertEqual(lib["account_id"], 42)
        for key in ("total", "complete", "next_offset", "has_cache", "sync", "syncing"):
            self.assertIn(key, lib)
        self.assertEqual(self.vk_client.counts, {"metadata": 0, "covers": 0, "auth": 0, "audio": 0})

        self.vk_service.covers_dir.mkdir(parents=True, exist_ok=True)
        cover = self.vk_service.covers_dir / "vk_cover_1_2.jpg"
        cover.write_bytes(b"\xff\xd8" + b"q" * 300)
        self.vk_service._mark_expired()
        status, data = self._request("/thumbnail?id=vk_1_2")
        self.assertEqual(status, 200)
        self.assertTrue(data["thumb_path"])
        self.assertTrue(Path(data["thumb_path"]).is_file())
        self.assertEqual(self.vk_client.counts, {"metadata": 0, "covers": 0, "auth": 0, "audio": 0})


if __name__ == "__main__":
    unittest.main()
