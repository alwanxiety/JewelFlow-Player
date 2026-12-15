import os
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from unittest.mock import patch

from yt_dlp.downloader.external import FFmpegFD
from yt_dlp.utils import DownloadError

from soundcloud_connection import diagnostic_text, failure_details
from soundcloud_downloader import SoundCloudDownloadClient


class HlsFixture(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        if self.path == "/manifest.m3u8":
            content = (b"#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXTINF:1,\n"
                       b"first\n#EXTINF:1,\nsecond\n#EXT-X-ENDLIST\n")
        elif self.path == "/first":
            content = b"first"
        elif self.server.fail_second:
            self.send_error(503)
            return
        else:
            content = b"second"
        self.send_response(200)
        self.send_header("Content-Length", str(len(content)))
        self.end_headers()
        self.wfile.write(content)


class SoundCloudDownloaderTest(unittest.TestCase):
    def test_fragment_error_releases_output_and_preserves_cause(self):
        with ThreadingHTTPServer(("127.0.0.1", 0), HlsFixture) as server:
            server.fail_second = True
            thread = threading.Thread(target=server.serve_forever)
            thread.start()
            try:
                self.check_failed_then_successful_download(server)
            finally:
                server.shutdown()
                thread.join()

    def check_failed_then_successful_download(self, server):
        events = []
        params = {"quiet": True, "noprogress": True, "retries": 0, "fragment_retries": 0,
                  "skip_unavailable_fragments": False}
        transfer = {"url": f"http://127.0.0.1:{server.server_port}/manifest.m3u8",
                    "protocol": "m3u8_native", "ext": "m4a"}
        with (tempfile.TemporaryDirectory() as directory,
              patch.object(FFmpegFD, "real_download", side_effect=AssertionError("FFmpeg started")),
              SoundCloudDownloadClient(params, lambda **event: events.append(event)) as client):
            output = Path(directory) / "audio.m4a"
            with self.assertRaises(DownloadError) as failed:
                client.dl(str(output), transfer)
            self.assertIn("503", failure_details(failed.exception)[0]["message"])
            self.assertTrue(any("503" in event.get("message", "") for event in events))
            self.assertTrue(any(event.get("event") == "part_closed" and event["pid"] == os.getpid()
                                for event in events))
            # Windows rejects unlink while the descriptor remains open.
            output.with_suffix(".m4a.part").unlink()
            server.fail_second = False
            self.assertTrue(client.dl(str(output), transfer)[0])
            self.assertEqual(output.read_bytes(), b"firstsecond")

    def test_log_keeps_error_after_carriage_return_and_redacts_secrets(self):
        text = diagnostic_text("ERROR: \r403 https://user:pass@example.org/file?token=secret"
                               "\nAuthorization: private-value")
        self.assertEqual(text, "ERROR: 403 [URL] Authorization: [redacted]")
