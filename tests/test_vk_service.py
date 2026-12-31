import builtins
import os
import shutil
import subprocess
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

from vk_music.client import ResolvedAudio, VKClient
from vk_music.diagnostics import AuthCancelled, AuthRequired, VKError
from vk_music.models import Track
from vk_music.service import VKService, _extension_for


class FakeDiag:
    def emit(self, *args, **kwargs):
        return None


class FakeClient:
    account_id = 1

    def __init__(self, track, audio):
        self.track = track
        self.audio = audio

    def require_auth(self):
        return 1

    def lookup_track(self, raw_id):
        return self.track

    def resolve_audio(self, track):
        return self.audio

    def album_title(self, track):
        return "Album"

    def close(self):
        pass


class FakeResponse:
    def __init__(self, chunks, on_chunk=None, status_code=200):
        self.chunks = list(chunks)
        self.on_chunk = on_chunk
        self.status_code = status_code
        self.headers = {"Content-Length": str(sum(len(c) for c in self.chunks))}
        self.closed = False

    def iter_content(self, size):
        for chunk in self.chunks:
            yield chunk
            if self.on_chunk:
                self.on_chunk()

    def close(self):
        self.closed = True


class FakeProc:
    def __init__(self, cmd, **kwargs):
        self.cmd = cmd
        self.returncode = None
        self.killed = False
        Path(cmd[-1]).write_bytes(b"a" * 2048)

    def wait(self, timeout=None):
        self.returncode = 0
        return 0

    def kill(self):
        self.killed = True

    def poll(self):
        return self.returncode


class VKServiceDownloadTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.data_dir = Path(self._tmp.name)
        self.track = Track(id="1", owner_id=1, audio_id=1, artist="Artist", title="Title", duration=12)
        self.audio = ResolvedAudio(url="https://vkuseraudio.net/audio/1.mp3", format="mp3")
        self.service = VKService(data_dir=self.data_dir, diag=FakeDiag())
        self.service.client = FakeClient(self.track, self.audio)
        self.service._auth_checked = True

    def tearDown(self):
        self._tmp.cleanup()

    def _seed_job(self, raw="1"):
        cancel = threading.Event()
        with self.service._job_lock:
            self.service._jobs[raw] = {
                "status": "pending", "progress": 0, "path": "", "cover_path": "",
                "title": "", "artist": "", "album": "", "duration": 0, "message": "",
                "updated": time.monotonic(),
            }
            self.service._cancel[raw] = cancel
        return cancel

    def _snapshot(self, raw="1"):
        with self.service._job_lock:
            return self.service._snapshot_locked(self.service._jobs[raw])

    def _wait_terminal(self, raw="1", timeout=5.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            snap = self._snapshot(raw)
            if snap["status"] != "pending":
                return snap
            time.sleep(0.01)
        self.fail("download did not finish in time")

    def _cache_files(self):
        cache = self.service.cache_dir
        return sorted(p.name for p in cache.iterdir()) if cache.exists() else []

    def test_cancel_before_start_leaves_no_files(self):
        cancel = self._seed_job()
        cancel.set()
        with patch.object(self.service.client, "lookup_track") as lookup:
            self.service._download_worker("1", cancel)
            lookup.assert_not_called()
        snap = self._snapshot()
        self.assertEqual(snap["status"], "error")
        self.assertIn("отмен", snap["message"].lower())
        self.assertEqual(self._cache_files(), [])

    def test_cancel_mid_direct_download_cleans_temp(self):
        cancel = self._seed_job()
        response = FakeResponse([b"x" * 700, b"y" * 700], on_chunk=cancel.set)
        with patch.object(self.service, "_request_media", return_value=response):
            self.service._download_worker("1", cancel)
        self.assertTrue(response.closed)
        snap = self._snapshot()
        self.assertEqual(snap["status"], "error")
        self.assertIn("отмен", snap["message"].lower())
        self.assertEqual(self._cache_files(), [])
        self.assertFalse((self.service.cache_dir / "vk_1.mp3").exists())

    def test_cancel_after_last_block_does_not_publish(self):
        cancel = self._seed_job()
        response = FakeResponse([b"x" * 1024], on_chunk=cancel.set)
        with patch.object(self.service, "_request_media", return_value=response):
            self.service._download_worker("1", cancel)
        snap = self._snapshot()
        self.assertEqual(snap["status"], "error")
        self.assertIn("отмен", snap["message"].lower())
        self.assertEqual(self._cache_files(), [])

    def test_cancel_during_cover_cleans_temp(self):
        cancel = self._seed_job()
        response = FakeResponse([b"x" * 1024])

        def cover(_track_id, _cancel=None):
            cancel.set()
            return ""

        with patch.object(self.service, "_request_media", return_value=response), \
             patch.object(self.service, "fetch_cover_path", side_effect=cover):
            self.service._download_worker("1", cancel)
        snap = self._snapshot()
        self.assertEqual(snap["status"], "error")
        self.assertIn("отмен", snap["message"].lower())
        self.assertEqual(self._cache_files(), [])

    def test_cancel_during_metadata_keeps_existing_final(self):
        self.service.cache_dir.mkdir(parents=True, exist_ok=True)
        final = self.service.cache_dir / "vk_1.mp3"
        final.write_bytes(b"OLD" * 400)
        cancel = self._seed_job()
        response = FakeResponse([b"x" * 1024])

        def embed(_path, *_args):
            cancel.set()

        with patch.object(self.service, "_request_media", return_value=response), \
             patch.object(self.service, "fetch_cover_path", return_value=""), \
             patch("vk_music.service._embed_media_tags", side_effect=embed):
            self.service._download_worker("1", cancel)
        snap = self._snapshot()
        self.assertEqual(snap["status"], "error")
        self.assertIn("отмен", snap["message"].lower())
        self.assertEqual(final.read_bytes(), b"OLD" * 400)
        self.assertEqual(self._cache_files(), ["vk_1.mp3"])

    def test_cancel_during_hls_cleans_segments_and_output(self):
        self.audio = ResolvedAudio(url="https://vkuseraudio.net/hls/index.m3u8", format="hls")
        self.service.client.audio = self.audio
        cancel = self._seed_job()
        playlist = "#EXTM3U\n#EXTINF:1,\nseg1.ts\n#EXTINF:1,\nseg2.ts\n#EXT-X-ENDLIST\n"

        def segment(_url, _cancel):
            cancel.set()
            return b"s" * 1024

        with patch.object(self.service, "_fetch_text", return_value=playlist), \
             patch.object(self.service, "_find_ffmpeg", return_value="ffmpeg"), \
             patch.object(self.service, "_download_media_bytes", side_effect=segment):
            self.service._download_worker("1", cancel)
        snap = self._snapshot()
        self.assertEqual(snap["status"], "error")
        self.assertIn("отмен", snap["message"].lower())
        self.assertEqual(self._cache_files(), [])

    def test_network_error_reports_error_without_files(self):
        cancel = self._seed_job()
        error = VKError("MEDIA_NETWORK_ERROR", "Ошибка сети при загрузке аудио VK", stage="download")
        with patch.object(self.service, "_request_media", side_effect=error):
            self.service._download_worker("1", cancel)
        snap = self._snapshot()
        self.assertEqual(snap["status"], "error")
        self.assertIn("сети", snap["message"])
        self.assertEqual(self._cache_files(), [])

    def test_disk_error_reports_error_without_files(self):
        cancel = self._seed_job()
        response = FakeResponse([b"x" * 1024])
        with patch.object(self.service, "_request_media", return_value=response), \
             patch.object(builtins, "open", side_effect=OSError("disk full")):
            self.service._download_worker("1", cancel)
        snap = self._snapshot()
        self.assertEqual(snap["status"], "error")
        self.assertIn("disk full", snap["message"])
        self.assertEqual(self._cache_files(), [])

    def test_raw_aac_is_rejected_consistently(self):
        with self.assertRaises(VKError) as ctx:
            _extension_for("https://vkuseraudio.net/audio/1.aac", "aac")
        self.assertEqual(ctx.exception.code, "AAC_UNSUPPORTED")
        with self.assertRaises(VKError) as ctx_unknown:
            _extension_for("https://vkuseraudio.net/audio/1", "aac")
        self.assertEqual(ctx_unknown.exception.code, "AAC_UNSUPPORTED")
        self.audio = ResolvedAudio(url="https://vkuseraudio.net/audio/1.aac", format="aac")
        self.service.client.audio = self.audio
        cancel = self._seed_job()
        self.service._download_worker("1", cancel)
        snap = self._snapshot()
        self.assertEqual(snap["status"], "error")
        self.assertIn("AAC", snap["message"])
        self.assertEqual(self._cache_files(), [])

    def test_restart_download_after_cancel_and_republish(self):
        self.service.cache_dir.mkdir(parents=True, exist_ok=True)
        final = self.service.cache_dir / "vk_1.mp3"
        final.write_bytes(b"OLD" * 400)
        first = self.service.download_status("vk_1")
        self.assertEqual(first["status"], "pending")
        self.service.cancel_download("vk_1")
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            snap = self._snapshot()
            if snap["status"] != "pending":
                break
            time.sleep(0.01)
        self.assertEqual(self._snapshot()["status"], "error")
        self.assertEqual(final.read_bytes(), b"OLD" * 400)

        response = FakeResponse([b"N" * 1024])
        with patch.object(self.service, "_request_media", return_value=response), \
             patch.object(self.service, "fetch_cover_path", return_value=""), \
             patch("vk_music.service._embed_media_tags", return_value=None):
            second = self.service.download_status("vk_1", restart=True)
            self.assertEqual(second["status"], "pending")
            snap = self._wait_terminal()
        self.assertEqual(snap["status"], "ok")
        self.assertEqual(snap["progress"], 100)
        self.assertEqual(Path(snap["path"]), final.resolve())
        self.assertEqual(final.read_bytes(), b"N" * 1024)
        self.assertEqual(self._cache_files(), ["vk_1.mp3"])

    def test_close_cancels_active_download_and_cleans_temp(self):
        started = threading.Event()
        release = threading.Event()

        def on_chunk():
            started.set()
            release.wait(0.2)

        response = FakeResponse([b"A" * 1024, b"B" * 1024], on_chunk=on_chunk)
        with patch.object(self.service, "_request_media", return_value=response), \
             patch.object(self.service, "fetch_cover_path", return_value=""):
            self.service.download_status("1")
            self.assertTrue(started.wait(2))
            self.service.close()
        snap = self._snapshot()
        self.assertEqual(snap["status"], "error")
        self.assertIn("отмен", snap["message"].lower())
        self.assertEqual(self._cache_files(), [])

    def test_hls_ffmpeg_command_uses_m4a_temp_extension(self):
        self.audio = ResolvedAudio(url="https://vkuseraudio.net/hls/index.m3u8", format="hls")
        cancel = threading.Event()
        playlist = "#EXTM3U\n#EXTINF:1,\nseg1.ts\n#EXT-X-ENDLIST\n"
        service = self.service
        service.cache_dir.mkdir(parents=True, exist_ok=True)
        with patch.object(service, "_fetch_text", return_value=playlist), \
             patch.object(service, "_download_media_bytes", return_value=b"s" * 1024), \
             patch.object(service, "_find_ffmpeg", return_value="ffmpeg"), \
             patch("subprocess.Popen", side_effect=FakeProc) as popen:
            final, tmp = service._download_hls(
                self.track, self.audio.url, "1", cancel,
                ts_tmp=service.cache_dir / "x.ts",
                tmp=service.cache_dir / "x.tmp.m4a",
                final=service.cache_dir / "x.m4a",
            )
        cmd = popen.call_args.args[0]
        self.assertTrue(cmd[-1].endswith(".tmp.m4a"))
        self.assertIn("-c", cmd)
        self.assertIn("copy", cmd)
        self.assertEqual(final, service.cache_dir / "x.m4a")
        self.assertTrue(tmp.exists())

    @unittest.skipUnless(os.environ.get("FFMPEG_PATH") or shutil.which("ffmpeg"), "ffmpeg not available")
    def test_hls_remux_with_real_ffmpeg_keeps_aac(self):
        ffmpeg = os.environ.get("FFMPEG_PATH") or shutil.which("ffmpeg")
        self.assertTrue(ffmpeg and Path(ffmpeg).is_file())
        ts = self.data_dir / "fixture.ts"
        result = subprocess.run(
            [ffmpeg, "-y", "-hide_banner", "-loglevel", "error", "-f", "lavfi",
             "-i", "sine=frequency=440:duration=1", "-c:a", "aac", "-f", "mpegts", str(ts)],
            capture_output=True,
        )
        self.assertEqual(result.returncode, 0, result.stderr.decode("utf-8", errors="replace"))
        ts_bytes = ts.read_bytes()
        self.assertGreater(len(ts_bytes), 512)

        service = self.service
        cache = self.data_dir / "cache"
        cache.mkdir(parents=True, exist_ok=True)
        final = cache / "vk_1.m4a"
        playlist = "#EXTM3U\n#EXTINF:1,\nhttps://vkuseraudio.net/segment.ts\n#EXT-X-ENDLIST\n"
        self.audio = ResolvedAudio(url="https://vkuseraudio.net/hls/index.m3u8", format="hls")
        service.client.audio = self.audio
        cancel = self._seed_job()
        with patch.object(service, "_fetch_text", return_value=playlist), \
             patch.object(service, "_download_media_bytes", return_value=ts_bytes), \
             patch.object(service, "_find_ffmpeg", return_value=ffmpeg):
            service._download_worker("1", cancel)
        snap = self._snapshot()
        self.assertEqual(snap["status"], "ok", snap["message"])
        self.assertEqual(Path(snap["path"]), final.resolve())
        self.assertTrue(final.exists())
        self.assertGreater(final.stat().st_size, 512)
        probe = subprocess.run([ffmpeg, "-hide_banner", "-i", str(final), "-f", "null", "-"],
                               capture_output=True)
        probe_text = probe.stderr.decode("utf-8", errors="replace")
        self.assertEqual(probe.returncode, 0, probe_text)
        self.assertIn("Audio: aac", probe_text)
        from mutagen.mp4 import MP4
        self.assertTrue(MP4(str(final)).info.length > 0)


class VKAuthCookiePersistenceTests(unittest.TestCase):
    def test_response_cookies_update_encrypted_session(self):
        from requests.cookies import RequestsCookieJar, create_cookie
        from vk_music.auth import AuthManager

        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as td:
            data_dir = Path(td)
            auth = AuthManager(data_dir)
            far = time.time() + 86400
            auth.save_session([
                {"name": "remixsid", "value": "old", "domain": ".vk.ru", "path": "/",
                 "expires": far, "secure": True, "httpOnly": True}
            ], 12345)
            jar = RequestsCookieJar()
            jar.set_cookie(create_cookie("remixsid", "new", domain=".vk.ru", path="/",
                                         expires=int(far + 3600), secure=True))
            jar.set_cookie(create_cookie("remixua", "fresh", domain=".vk.ru", path="/",
                                         expires=int(far + 7200), secure=True))
            self.assertTrue(auth.update_from_response(jar))
            reloaded = AuthManager(data_dir)
            cookies = {c["name"]: c["value"] for c in reloaded.cookies()}
            self.assertEqual(cookies["remixsid"], "new")
            self.assertEqual(cookies["remixua"], "fresh")
            self.assertEqual(reloaded.load_session()["account_id"], 12345)

            delete_jar = RequestsCookieJar()
            delete_jar.set_cookie(create_cookie("remixsid", "", domain=".vk.ru", path="/", expires=0))
            self.assertTrue(reloaded.update_from_response(delete_jar))
            names = {c["name"] for c in AuthManager(data_dir).cookies()}
            self.assertNotIn("remixsid", names)
            self.assertIn("remixua", names)


class VKServiceNetworkSafetyTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.data_dir = Path(self._tmp.name)
        self.service = VKService(data_dir=self.data_dir, diag=FakeDiag())
        self.calls = 0
        self.result = None
        self.error = None
        service = self.service
        service.auth.has_session = lambda: True
        service.auth.session_file = self.data_dir / "session.json"
        service.auth.session_file.write_text("{}", encoding="utf-8")

        outer = self

        class AuthClient:
            account_id = None

            def authenticate(self):
                outer.calls += 1
                if outer.error is not None:
                    raise outer.error
                return outer.result

            def require_auth(self):
                if self.account_id is None:
                    raise AuthRequired()
                return self.account_id

            def close(self):
                pass

        service.client = AuthClient()

    def tearDown(self):
        self._tmp.cleanup()

    def test_status_never_calls_network(self):
        self.result = 42
        self.service.status()
        self.service.status()
        self.assertEqual(self.calls, 0)
        self.assertFalse(self.service.status()["authenticated"])
        self.assertFalse(self.service.status()["session_expired"])

    def test_expired_session_marks_once_and_stops_retries(self):
        self.result = None
        with self.assertRaises(AuthRequired):
            self.service._ensure_authenticated()
        self.assertEqual(self.calls, 1)
        state = self.service.status()
        self.assertTrue(state["session_expired"])
        self.assertFalse(state["authenticated"])
        with self.assertRaises(AuthRequired):
            self.service._ensure_authenticated()
        self.assertEqual(self.calls, 1)

    def test_transient_error_does_not_mark_expired_or_retry_immediately(self):
        self.error = VKError("TIMEOUT", "timeout", stage="auth", retryable=True)
        with self.assertRaises(VKError):
            self.service._ensure_authenticated()
        self.assertEqual(self.calls, 1)
        state = self.service.status()
        self.assertFalse(state["session_expired"])
        self.assertFalse(state["authenticated"])
        with self.assertRaises(VKError):
            self.service._ensure_authenticated()
        self.assertEqual(self.calls, 1)

    def test_captcha_and_blocked_stop_automatic_attempts(self):
        for code in ("CAPTCHA", "ACCOUNT_BLOCKED"):
            with self.subTest(code=code):
                self.service._record_vk_error(VKError(code, code, stage="auth"))
                state = self.service.status()
                self.assertFalse(state["session_expired"])
                with self.assertRaises(VKError) as ctx:
                    self.service._ensure_authenticated()
                self.assertEqual(ctx.exception.code, "VK_STOPPED")
                self.assertEqual(self.calls, 0)

    def test_saved_session_hydrates_status_without_network(self):
        from vk_music.auth import AuthManager
        data_dir = Path(self._tmp.name) / "hydrate"
        auth = AuthManager(data_dir)
        auth.save_session([
            {"name": "remixsid", "value": "fresh", "domain": ".vk.ru", "path": "/",
             "expires": time.time() + 3600, "secure": True, "httpOnly": True}
        ], 42)
        with patch.object(VKClient, "authenticate", side_effect=AssertionError("network called")):
            service = VKService(data_dir=data_dir, diag=FakeDiag())
            state = service.status()
        self.assertTrue(state["authenticated"])
        self.assertEqual(state["account_id"], 42)
        self.assertEqual(state["user"], "VK ID 42")
        self.assertFalse(state["session_expired"])
        self.assertIsNone(service.client.account_id)
        self.assertEqual(service.client.request_count, 0)

    def test_logout_clears_expired_indicator(self):
        self.service._mark_expired()
        self.assertTrue(self.service.status()["session_expired"])
        state = self.service.logout()
        self.assertFalse(state["session_expired"])
        self.assertFalse(state["authenticated"])

    def test_manual_login_does_not_clear_expired_before_success(self):
        self.service._mark_expired()
        with patch.object(self.service.auth, "login", side_effect=AuthCancelled("cancelled")):
            state = self.service.start_browser_login()
            self.assertTrue(state["session_expired"])
            deadline = time.monotonic() + 2.0
            while self.service._login_running and time.monotonic() < deadline:
                time.sleep(0.01)
        self.assertTrue(self.service.status()["session_expired"])

    def test_successful_reauth_clears_stale_flags_and_switches_account(self):
        from vk_music import service as service_mod
        self.service._account_id = 42
        self.service._last_account_id = 42
        self.service._authenticated = True
        self.service._mark_expired()
        self.service._record_vk_error(VKError("CAPTCHA", "captcha", stage="auth"))
        with self.service._library_sync_lock:
            self.service._library_sync_generation += 1
            gen = self.service._library_sync_generation
        self.service._finish_sync(
            gen, "error", code="AUTH_REQUIRED", message="expired",
            auth_required=True, session_expired=True)
        self.assertEqual(self.service.library_sync_status()["code"], "AUTH_REQUIRED")
        self.assertTrue(self.service.library_sync_status()["session_expired"])

        class NewClient:
            account_id = None

            def authenticate(self):
                return 43

            def close(self):
                pass

        new_client = NewClient()
        with patch.object(service_mod, "VKClient", lambda auth, diag: new_client), \
             patch.object(self.service.auth, "import_session", lambda path: None), \
             patch.object(self.service.auth, "cookies", lambda: []), \
             patch.object(self.service.auth, "save_session", lambda cookies, account=None: None):
            state = self.service.import_session(self.data_dir / "fake_session.dat")

        self.assertTrue(state["authenticated"])
        self.assertEqual(state["account_id"], 43)
        self.assertFalse(state["session_expired"])
        self.assertFalse(state["stopped"])
        self.assertEqual(state["last_code"], "")
        self.assertEqual(state["stopped_message"], "")
        self.assertIs(self.service.client, new_client)
        status = self.service.library_status()
        self.assertEqual(status["account_id"], 43)
        sync = status["sync"]
        self.assertEqual(sync["status"], "idle")
        self.assertFalse(sync.get("running"))
        self.assertFalse(sync.get("auth_required", False))
        self.assertFalse(sync.get("session_expired", False))
        active = self.service._library_active_account_path().read_text(encoding="utf-8").strip()
        self.assertEqual(active, "43")

    def test_ensure_authenticated_success_persists_account_and_clears_stale_auth_flags(self):
        self.result = 42
        self.service._authenticated = False
        self.service._account_id = None
        self.service._session_expired = False
        self.service._auth_stopped = False
        self.service._auth_stop_message = "old stop"
        self.service._auth_last_code = "OLD"
        saved = {}
        self.service.auth.cookies = lambda: [{
            "name": "remixsid", "value": "v", "domain": ".vk.ru", "path": "/",
            "expires": time.time() + 3600,
        }]
        self.service.auth.save_session = lambda cookies, account=None: saved.update(account=account)
        self.service._ensure_authenticated()
        state = self.service.status()
        self.assertTrue(state["authenticated"])
        self.assertEqual(state["account_id"], 42)
        self.assertFalse(state["session_expired"])
        self.assertFalse(state["stopped"])
        self.assertEqual(state["last_code"], "")
        self.assertEqual(state["stopped_message"], "")
        self.assertEqual(saved.get("account"), 42)
        self.assertIsNotNone(self.service.client.account_id)


class VKSearchAndRateLimitTests(unittest.TestCase):
    def setUp(self):
        from vk_music.client import VKClient, _reset_rate_limit_for_tests
        self._tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.auth = VKService(data_dir=Path(self._tmp.name), diag=FakeDiag()).auth
        self.client = VKClient(self.auth, FakeDiag())
        self.client.account_id = 1
        _reset_rate_limit_for_tests()

    def tearDown(self):
        from vk_music.client import _reset_rate_limit_for_tests
        _reset_rate_limit_for_tests()
        self.client.close()
        self._tmp.cleanup()

    def _track(self, i=0):
        return Track(id=str(i), owner_id=1, audio_id=i, artist="a", title="t", duration=1)

    def test_search_loads_next_page_only_when_needed(self):
        first_calls = []
        next_calls = []

        def first(query, count, cancel_event=None):
            first_calls.append((query, count))
            return [self._track(i) for i in range(20)], "cursor", "pl", 1

        def nxt(owner, playlist_id, offset, count, cancel_event=None):
            next_calls.append((offset, count))
            return [self._track(i) for i in range(20, 30)], None

        with patch.object(self.client, "_search_first_page", side_effect=first), \
             patch.object(self.client, "_search_next_page", side_effect=nxt):
            res = self.client.search("q", limit=20)
            self.assertEqual(len(res.tracks), 20)
            self.assertEqual(len(first_calls), 1)
            self.assertEqual(len(next_calls), 0)
            res2 = self.client.search("q", limit=30)
            self.assertEqual(len(res2.tracks), 30)
            self.assertEqual(len(next_calls), 1)

    def test_stale_search_is_cancelled_before_next_page(self):
        cancel = threading.Event()

        def first(query, count, cancel_event=None):
            cancel.set()
            return [self._track(i) for i in range(20)], "cursor", "pl", 1

        with patch.object(self.client, "_search_first_page", side_effect=first), \
             patch.object(self.client, "_search_next_page") as nxt:
            with self.assertRaises(VKError) as ctx:
                self.client.search("q", limit=30, cancel_event=cancel)
            self.assertEqual(ctx.exception.code, "CANCELLED")
            nxt.assert_not_called()

    def test_retry_after_parsing(self):
        from vk_music.client import _parse_retry_after
        self.assertEqual(_parse_retry_after("7"), 7.0)
        self.assertIsNotNone(_parse_retry_after("Wed, 21 Oct 2015 07:28:00 GMT"))
        self.assertIsNone(_parse_retry_after("not-a-date"))

    def test_429_with_large_retry_after_stops_without_retry(self):
        from vk_music.client import _reset_rate_limit_for_tests

        class Resp:
            status_code = 429
            headers = {"Retry-After": "60"}
            content = b""
            cookies = []

        class Session:
            def request(self, *args, **kwargs):
                return Resp()

        self.client._get_session = lambda: Session()
        _reset_rate_limit_for_tests()
        with patch("vk_music.client._MIN_REQUEST_INTERVAL", 0.0):
            with self.assertRaises(VKError) as ctx:
                self.client._raw_request("GET", "https://m.vk.ru/audio", stage="auth", retries=2)
        self.assertEqual(ctx.exception.code, "RATE_LIMITED")
        self.assertEqual(ctx.exception.details.get("retry_after"), 60.0)
        self.assertEqual(self.client.request_count, 1)

    def test_403_structured_json_captcha_and_blocked_are_not_retried(self):
        from vk_music.client import _reset_rate_limit_for_tests
        cases = (
            (b'{"error":{"error_code":14,"error_msg":"Captcha needed"}}', "CAPTCHA"),
            (b'{"error":{"error_code":15,"error_msg":"Account is blocked for suspicious activity"}}', "ACCOUNT_BLOCKED"),
        )
        for body, code in cases:
            with self.subTest(code=code):
                class Resp:
                    status_code = 403
                    headers = {"Content-Type": "application/json"}
                    content = body
                    cookies = []

                class Session:
                    def request(self, *args, **kwargs):
                        return Resp()

                self.client.request_count = 0
                self.client._get_session = lambda: Session()
                _reset_rate_limit_for_tests()
                with patch("vk_music.client._MIN_REQUEST_INTERVAL", 0.0):
                    with self.assertRaises(VKError) as ctx:
                        self.client._raw_request("GET", "https://m.vk.ru/audio", stage="auth", retries=2)
                self.assertEqual(ctx.exception.code, code)
                self.assertEqual(self.client.request_count, 1)

    def test_200_html_with_restriction_words_is_not_refused(self):
        from vk_music.client import _reset_rate_limit_for_tests

        class Resp:
            status_code = 200
            headers = {"Content-Type": "text/html"}
            content = b'<html><script>captcha.php access denied account is blocked suspicious activity</script></html>'
            cookies = []

        class Session:
            def request(self, *args, **kwargs):
                return Resp()

        self.client._get_session = lambda: Session()
        _reset_rate_limit_for_tests()
        with patch("vk_music.client._MIN_REQUEST_INTERVAL", 0.0):
            resp = self.client._raw_request("GET", "https://m.vk.ru/audio", stage="auth",
                                            retries=0, update_cookies=False)
        self.assertEqual(resp.status_code, 200)
        self.assertEqual(self.client.request_count, 1)

    def test_failed_authenticate_does_not_rewrite_saved_cookies(self):
        from vk_music.client import _reset_rate_limit_for_tests

        class Resp200:
            status_code = 200
            headers = {"Content-Type": "text/html"}
            content = b"<html>not logged in</html>"
            cookies = []

        class Resp302:
            status_code = 302
            headers = {"Location": "https://login.vk.ru/"}
            content = b""
            cookies = []

        class Session:
            def __init__(self):
                self.responses = [Resp200(), Resp302()]

            def request(self, *args, **kwargs):
                return self.responses.pop(0)

        self.client._get_session = lambda: Session()
        _reset_rate_limit_for_tests()
        with patch.object(self.auth, "update_from_response") as update:
            with patch("vk_music.client._MIN_REQUEST_INTERVAL", 0.0):
                self.assertIsNone(self.client.authenticate())
        update.assert_not_called()

    def test_successful_authenticate_uses_account_data_and_updates_cookies(self):
        from vk_music.client import _reset_rate_limit_for_tests

        class Resp:
            status_code = 200
            headers = {"Content-Type": "text/html"}
            content = b'<html><script>window.vk = {"id": 123456};</script>captcha.php access denied</html>'
            cookies = ["fresh-cookie"]

        class Session:
            def request(self, *args, **kwargs):
                return Resp()

        self.client._get_session = lambda: Session()
        _reset_rate_limit_for_tests()
        with patch.object(self.auth, "update_from_response") as update:
            with patch("vk_music.client._MIN_REQUEST_INTERVAL", 0.0):
                self.assertEqual(self.client.authenticate(), 123456)
        self.assertEqual(self.client.account_id, 123456)
        self.assertEqual(update.call_count, 1)

    def test_manual_login_checks_same_cookies_once(self):
        import types
        from vk_music.auth import AuthManager

        calls = []
        cookie_state = [{"name": "remixsid", "value": "stale", "domain": ".vk.ru", "path": "/"}]

        class Page:
            def goto(self, *args, **kwargs):
                pass

            def wait_for_timeout(self, ms):
                time.sleep(0.01)

        class Context:
            pages = [Page()]

            def new_page(self):
                return self.pages[0]

            def cookies(self):
                return list(cookie_state)

            def close(self):
                pass

        class Chromium:
            def launch_persistent_context(self, *args, **kwargs):
                return Context()

        class Playwright:
            chromium = Chromium()

            def __enter__(self):
                return self

            def __exit__(self, *args):
                return False

        def fake_sync_playwright():
            return Playwright()

        fake_api = types.ModuleType("playwright.sync_api")
        fake_api.Error = Exception
        fake_api.sync_playwright = fake_sync_playwright
        fake_pkg = types.ModuleType("playwright")
        fake_pkg.sync_api = fake_api
        with patch.dict(sys.modules, {"playwright": fake_pkg, "playwright.sync_api": fake_api}):
            auth = AuthManager(Path(self._tmp.name) / "login_auth")
            with self.assertRaises(VKError) as ctx:
                auth.login(lambda cookies: calls.append(cookies) or None, timeout=0.25,
                           progress=lambda message: None)
        self.assertEqual(ctx.exception.code, "AUTH_TIMEOUT")
        self.assertEqual(len(calls), 1)


    def test_successful_manual_login_saves_new_cookies(self):
        import types
        from vk_music.auth import AuthManager

        calls = []
        cookies = [{"name": "remixsid", "value": "fresh", "domain": ".vk.ru", "path": "/",
                    "expires": time.time() + 3600, "secure": True, "httpOnly": True}]

        class Page:
            def goto(self, *args, **kwargs):
                pass

            def wait_for_timeout(self, ms):
                pass

        class Context:
            pages = [Page()]

            def cookies(self):
                return list(cookies)

            def close(self):
                pass

        class Chromium:
            def launch_persistent_context(self, *args, **kwargs):
                return Context()

        class Playwright:
            chromium = Chromium()

            def __enter__(self):
                return self

            def __exit__(self, *args):
                return False

        fake_api = types.ModuleType("playwright.sync_api")
        fake_api.Error = Exception
        fake_api.sync_playwright = lambda: Playwright()
        fake_pkg = types.ModuleType("playwright")
        fake_pkg.sync_api = fake_api
        with patch.dict(sys.modules, {"playwright": fake_pkg, "playwright.sync_api": fake_api}):
            auth = AuthManager(Path(self._tmp.name) / "manual_login_auth")
            result = auth.login(lambda c: calls.append(c) or 42, timeout=0.3, progress=lambda m: None)
        self.assertEqual(result["account_id"], 42)
        self.assertEqual(len(calls), 1)
        loaded = AuthManager(Path(self._tmp.name) / "manual_login_auth").load_session()
        self.assertEqual(loaded["account_id"], 42)
        self.assertEqual({c["name"]: c["value"] for c in loaded["cookies"]}["remixsid"], "fresh")

    def test_save_session_prunes_expired_and_empty_cookies(self):
        from vk_music.auth import AuthManager
        auth = AuthManager(Path(self._tmp.name) / "prune_auth")
        auth.save_session([
            {"name": "remixsid", "value": "ok", "domain": ".vk.ru", "path": "/", "expires": time.time() + 3600},
            {"name": "old", "value": "gone", "domain": ".vk.ru", "path": "/", "expires": time.time() - 10},
            {"name": "empty", "value": "", "domain": ".vk.ru", "path": "/", "expires": time.time() + 3600},
        ], 7)
        names = {c["name"] for c in AuthManager(Path(self._tmp.name) / "prune_auth").cookies()}
        self.assertIn("remixsid", names)
        self.assertNotIn("old", names)
        self.assertNotIn("empty", names)

    def test_successful_manual_login_clears_stale_block_and_expired_state(self):
        service = VKService(data_dir=Path(self._tmp.name) / "stale_block", diag=FakeDiag())
        service._mark_expired()
        service._record_vk_error(VKError("ACCOUNT_BLOCKED", "blocked", stage="auth"))
        with patch.object(service.auth, "login", return_value={"account_id": 42}):
            service.start_browser_login()
            deadline = time.monotonic() + 2.0
            while service._login_running and time.monotonic() < deadline:
                time.sleep(0.01)
        state = service.status()
        self.assertTrue(state["authenticated"])
        self.assertFalse(state["session_expired"])
        self.assertFalse(service._auth_stopped)



class VKAuthStateRegressionTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.data_dir = Path(self._tmp.name)
        self.service = VKService(data_dir=self.data_dir, diag=FakeDiag())
        self.service.auth.has_session = lambda: True
        self.service.auth.session_file = self.data_dir / "session.json"
        self.service.auth.session_file.write_text("{}", encoding="utf-8")

    def tearDown(self):
        self._tmp.cleanup()

    def _set_active(self, account=42):
        self.service._authenticated = True
        self.service._account_id = account
        self.service._user_name = f"VK ID {account}"
        self.service._auth_checked = True
        self.service._auth_message = "Аккаунт VK подключён"
        self.service._session_expired = False

    def test_stale_browser_login_after_logout_does_not_restore_state(self):
        started = threading.Event()
        release = threading.Event()

        def fake_login(callback, timeout=900, progress=None, cancel_event=None):
            started.set()
            release.wait(5)
            return {"account_id": 77}

        with patch.object(self.service.auth, "login", side_effect=fake_login):
            self.service.start_browser_login()
            worker = self.service._login_thread
            self.assertTrue(started.wait(2))
            state = self.service.logout()
            self.assertEqual(state["message"], "Вы вышли из аккаунта VK")
            release.set()
            worker.join(2)
        self.assertFalse(worker.is_alive())
        state = self.service.status()
        self.assertFalse(state["authenticated"])
        self.assertIsNone(state["account_id"])
        self.assertEqual(state["user"], "")
        self.assertFalse(state["session_expired"])
        self.assertEqual(state["message"], "Вы вышли из аккаунта VK")
        self.assertIsNone(self.service.client.account_id)

    def test_stale_auth_probe_after_logout_does_not_restore_state(self):
        started = threading.Event()
        release = threading.Event()
        errors = []

        class GatedClient:
            account_id = None

            def authenticate(self):
                started.set()
                release.wait(5)
                return 42

            def close(self):
                pass

        self._set_active(11)
        self.service.client = GatedClient()

        def probe():
            try:
                self.service._ensure_authenticated()
            except Exception as exc:
                errors.append(exc)

        worker = threading.Thread(target=probe, daemon=True)
        worker.start()
        self.assertTrue(started.wait(2))
        self.service.logout()
        release.set()
        worker.join(2)
        self.assertFalse(worker.is_alive())
        self.assertTrue(errors)
        self.assertEqual(getattr(errors[0], "code", ""), "AUTH_CANCELLED")
        state = self.service.status()
        self.assertFalse(state["authenticated"])
        self.assertIsNone(state["account_id"])
        self.assertEqual(state["user"], "")
        self.assertFalse(state["session_expired"])
        self.assertEqual(state["message"], "Вы вышли из аккаунта VK")
        self.assertIsNone(self.service.client.account_id)

    def test_stale_import_after_logout_does_not_restore_or_save_session(self):
        started = threading.Event()
        release = threading.Event()
        errors = []

        class GatedClient:
            def __init__(self, auth, diag):
                self.account_id = None

            def authenticate(self):
                started.set()
                release.wait(5)
                return 55

            def close(self):
                pass

        def run_import():
            try:
                self.service.import_session("mock-session.dat")
            except Exception as exc:
                errors.append(exc)

        with patch.object(self.service.auth, "import_session", return_value={}), \
             patch.object(self.service.auth, "save_session") as save_session, \
             patch("vk_music.service.VKClient", GatedClient):
            worker = threading.Thread(target=run_import, daemon=True)
            worker.start()
            self.assertTrue(started.wait(2))
            self.service.logout()
            release.set()
            worker.join(2)
            save_session.assert_not_called()
        self.assertFalse(worker.is_alive())
        self.assertTrue(errors)
        self.assertEqual(getattr(errors[0], "code", ""), "AUTH_CANCELLED")
        state = self.service.status()
        self.assertFalse(state["authenticated"])
        self.assertIsNone(state["account_id"])
        self.assertEqual(state["user"], "")
        self.assertFalse(state["session_expired"])
        self.assertEqual(state["message"], "Вы вышли из аккаунта VK")

    def test_rate_limit_preserves_active_auth_and_enforces_cooldown(self):
        self._set_active(42)

        class ActiveClient:
            account_id = 42

            def authenticate(self):
                raise AssertionError("network must not be called during cooldown")

            def close(self):
                pass

        self.service.client = ActiveClient()
        self.service._record_vk_error(VKError(
            "RATE_LIMITED", "VK ограничил частоту запросов", stage="search",
            http_status=429, retryable=True, details={"retry_after": 45}))
        state = self.service.status()
        self.assertTrue(state["authenticated"])
        self.assertEqual(state["account_id"], 42)
        self.assertEqual(state["user"], "VK ID 42")
        self.assertFalse(state["session_expired"])
        self.assertFalse(state["busy"])
        self.assertGreater(state["retry_after"], 1.0)
        self.assertLessEqual(state["retry_after"], 45.0)
        with self.assertRaises(VKError) as ctx:
            self.service._ensure_authenticated()
        self.assertEqual(ctx.exception.code, "RATE_LIMITED")
        state = self.service.status()
        self.assertTrue(state["authenticated"])
        self.assertEqual(state["account_id"], 42)
        self.assertFalse(state["session_expired"])

    def test_network_timeout_preserves_active_hydrated_auth_and_cooldown(self):
        self._set_active(42)
        calls = 0

        class TimeoutClient:
            account_id = None

            def authenticate(self):
                nonlocal calls
                calls += 1
                raise VKError("TIMEOUT", "Таймаут запроса к VK", stage="auth", retryable=True)

            def close(self):
                pass

        self.service.client = TimeoutClient()
        with self.assertRaises(VKError) as ctx:
            self.service._ensure_authenticated()
        self.assertEqual(ctx.exception.code, "TIMEOUT")
        self.assertEqual(calls, 1)
        state = self.service.status()
        self.assertTrue(state["authenticated"])
        self.assertEqual(state["account_id"], 42)
        self.assertEqual(state["user"], "VK ID 42")
        self.assertFalse(state["session_expired"])
        self.assertFalse(state["busy"])
        self.assertGreater(state["retry_after"], 1.0)
        with self.assertRaises(VKError) as second:
            self.service._ensure_authenticated()
        self.assertEqual(second.exception.code, "TIMEOUT")
        self.assertEqual(calls, 1)
        self.assertTrue(self.service.status()["authenticated"])

    def test_search_429_preserves_active_auth_and_sets_cooldown(self):
        self._set_active(42)

        class RateLimitedClient:
            account_id = 42

            def search(self, *args, **kwargs):
                raise VKError("RATE_LIMITED", "VK ограничил частоту запросов", stage="search",
                              http_status=429, retryable=True, details={"retry_after": 30})

            def authenticate(self):
                raise AssertionError("network must not be called")

            def close(self):
                pass

        self.service.client = RateLimitedClient()
        with self.assertRaises(VKError) as ctx:
            self.service.search("query")
        self.assertEqual(ctx.exception.code, "RATE_LIMITED")
        state = self.service.status()
        self.assertTrue(state["authenticated"])
        self.assertEqual(state["account_id"], 42)
        self.assertFalse(state["session_expired"])
        self.assertFalse(state["busy"])
        self.assertGreater(state["retry_after"], 1.0)

    def test_non_auth_error_with_vk_in_message_keeps_active_auth(self):
        self._set_active(42)

        class FailingClient:
            account_id = 42

            def search(self, *args, **kwargs):
                raise VKError("SEARCH_FAILED", "VK вернул некорректный ответ поиска", stage="search")

            def authenticate(self):
                raise AssertionError("network must not be called")

            def close(self):
                pass

        self.service.client = FailingClient()
        with self.assertRaises(VKError):
            self.service.search("query")
        state = self.service.status()
        self.assertTrue(state["authenticated"])
        self.assertEqual(state["account_id"], 42)
        self.assertEqual(state["user"], "VK ID 42")
        self.assertFalse(state["session_expired"])
        self.assertFalse(self.service._auth_stopped)
        self.assertEqual(state["message"], "VK вернул некорректный ответ поиска")

    def test_explicit_auth_failure_resets_and_marks_expired(self):
        self._set_active(42)
        self.service._record_vk_error(AuthRequired("Сессия истекла"))
        state = self.service.status()
        self.assertFalse(state["authenticated"])
        self.assertIsNone(state["account_id"])
        self.assertEqual(state["user"], "")
        self.assertTrue(state["session_expired"])
        self.assertFalse(state["busy"])
        self.assertEqual(state["message"], "Сессия VK истекла. Выберите файл сессии заново.")

    def test_probe_with_invalid_session_marks_expired_and_clears_active(self):
        self._set_active(42)

        class ExpiredClient:
            account_id = None

            def authenticate(self):
                return None

            def close(self):
                pass

        self.service.client = ExpiredClient()
        with self.assertRaises(AuthRequired):
            self.service._ensure_authenticated()
        state = self.service.status()
        self.assertFalse(state["authenticated"])
        self.assertIsNone(state["account_id"])
        self.assertEqual(state["user"], "")
        self.assertTrue(state["session_expired"])
        self.assertFalse(state["busy"])

    def test_concurrent_probe_uses_single_authenticate_and_releases_busy(self):
        started = threading.Event()
        release = threading.Event()
        calls = 0

        class GatedClient:
            account_id = None

            def authenticate(self):
                nonlocal calls
                calls += 1
                started.set()
                release.wait(5)
                return 42

            def close(self):
                pass

        self.service.client = GatedClient()
        errors = []

        def probe():
            try:
                self.service._ensure_authenticated()
            except Exception as exc:
                errors.append(exc)

        first = threading.Thread(target=probe, daemon=True)
        first.start()
        self.assertTrue(started.wait(2))
        self.assertTrue(self.service.status()["busy"])
        second = threading.Thread(target=probe, daemon=True)
        second.start()
        time.sleep(0.05)
        release.set()
        first.join(2)
        second.join(2)
        self.assertFalse(first.is_alive())
        self.assertFalse(second.is_alive())
        self.assertEqual(errors, [])
        self.assertEqual(calls, 1)
        state = self.service.status()
        self.assertTrue(state["authenticated"])
        self.assertEqual(state["account_id"], 42)
        self.assertFalse(state["busy"])


class VKDefaultBrowserDetectionTests(unittest.TestCase):
    class FakeKey:
        def __enter__(self):
            return self

        def __exit__(self, *args):
            return False

    class FakeWinreg:
        HKEY_CURRENT_USER = object()

        def __init__(self, values):
            self.values = values
            self.paths = []

        def OpenKey(self, root, path):
            self.paths.append(path)
            if self.values.get(path) is None:
                raise FileNotFoundError(path)
            return VKDefaultBrowserDetectionTests.FakeKey()

        def QueryValueEx(self, key, name):
            assert name == "ProgId"
            # Find matching path from last OpenKey.
            return self.values[self.paths[-1]], 1

    def _run(self, prog_id, scheme="https"):
        from vk_music.auth import _default_browser_channels
        path = rf"Software\Microsoft\Windows\Shell\Associations\UrlAssociations\{scheme}\UserChoice"
        reg = self.FakeWinreg({path: prog_id})
        return _default_browser_channels(reg), reg.paths

    def test_chrome_default_maps_to_chrome_channel_first(self):
        result, paths = self._run("ChromeHTML")
        self.assertEqual(result, ("chrome", "msedge"))
        self.assertEqual(paths[0], r"Software\Microsoft\Windows\Shell\Associations\UrlAssociations\https\UserChoice")

    def test_edge_default_maps_to_edge_channel_first(self):
        result, _ = self._run("MSEdgeHTM")
        self.assertEqual(result, ("msedge", "chrome"))

    def test_firefox_or_unknown_falls_back_to_existing_order(self):
        from vk_music.auth import _default_browser_channels
        for prog_id in ("FirefoxURL", "OperaStable", "SomeOtherBrowser"):
            with self.subTest(prog_id=prog_id):
                result, _ = self._run(prog_id)
                self.assertEqual(result, ("msedge", "chrome"))

    def test_missing_registry_value_falls_back_without_error(self):
        from vk_music.auth import _default_browser_channels
        reg = self.FakeWinreg({})
        self.assertEqual(_default_browser_channels(reg), ("msedge", "chrome"))
        self.assertTrue(reg.paths[0].endswith(r"https\UserChoice"))
        self.assertTrue(reg.paths[1].endswith(r"http\UserChoice"))


if __name__ == "__main__":
    unittest.main()
