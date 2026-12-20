import importlib.util
import json
import os
import sys
import tempfile
import threading
import unittest
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parent.parent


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

    def _request(self, path, method="GET", body=None, key=None):
        data = None
        headers = {}
        if key is not False:
            headers["X-JewelFlow-Key"] = key if key is not None else self.mod.BRIDGE_KEY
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


if __name__ == "__main__":
    unittest.main()
