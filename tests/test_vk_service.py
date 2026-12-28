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

from vk_music.client import ResolvedAudio
from vk_music.diagnostics import VKError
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


if __name__ == "__main__":
    unittest.main()


class VKAuthPlaywrightLazyTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.data_dir = Path(self._tmp.name)
        self.service = VKService(data_dir=self.data_dir, diag=FakeDiag())
        self.account = 0
        self.authenticate_result = None
        self.refresh_error = None
        self.refresh_result = None
        service = self.service
        service.auth.has_session = lambda: True
        service.auth.session_file = self.data_dir / "session.json"
        service.auth.session_file.write_text("{}", encoding="utf-8")
        service.auth.refresh_from_browser = self._refresh
        service.client.authenticate = self._authenticate
        service.client.account_id = None

    def tearDown(self):
        self._tmp.cleanup()

    def _authenticate(self):
        return self.authenticate_result

    def _refresh(self, callback):
        if self.refresh_error is not None:
            raise self.refresh_error
        return self.refresh_result

    def test_missing_playwright_marks_needed_without_expiring(self):
        self.refresh_error = VKError("AUTH_NO_PLAYWRIGHT", "playwright missing", stage="auth")
        self.service._auth_checked = False
        self.service._verify_session()
        state = self.service.status()
        self.assertTrue(state["playwright_needed"])
        self.assertFalse(state["authenticated"])
        self.assertFalse(self.service._auth_checked)
        self.assertTrue(state["message"])

    def test_playwright_ready_retries_and_clears_flag(self):
        self.refresh_error = VKError("AUTH_NO_PLAYWRIGHT", "playwright missing", stage="auth")
        self.service._auth_checked = False
        self.service._verify_session()
        self.assertTrue(self.service.status()["playwright_needed"])
        self.refresh_error = None
        self.refresh_result = 42
        self.service.status(playwright_ready=True)
        deadline = time.monotonic() + 5.0
        while time.monotonic() < deadline and (not self.service._auth_checked or self.service._auth_checking):
            time.sleep(0.01)
        state = self.service.status(playwright_ready=True)
        self.assertFalse(state["playwright_needed"])
        self.assertTrue(state["authenticated"])
        self.assertEqual(self.service.client.account_id, 42)
