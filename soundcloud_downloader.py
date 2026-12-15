import os
import threading

from yt_dlp import YoutubeDL
from yt_dlp.dependencies import Cryptodome
from yt_dlp.downloader import get_suitable_downloader
from yt_dlp.downloader.hls import HlsFD
from yt_dlp.downloader.http import HttpFD
from yt_dlp.utils import DownloadError

from soundcloud_connection import diagnostic_text


class SoundCloudHlsFD(HlsFD):
    def _prepare_frag_download(self, ctx):
        self.fragment_context = ctx
        return super()._prepare_frag_download(ctx)

    def real_download(self, filename, info_dict):
        self.fragment_context = {}
        # Supply the effective playlist URL and reject manifests that would spawn FFmpeg.
        info_dict = info_dict.copy()
        playlist = info_dict.get("hls_media_playlist_data")
        if playlist is None:
            with self.ydl.urlopen(self._prepare_url(info_dict, info_dict["url"])) as response:
                info_dict["url"] = response.url
                playlist = response.read().decode("utf-8", "ignore")
        if (not self.can_download(playlist, info_dict, self.params.get("allow_unplayable_formats"))
                or ("#EXT-X-KEY:METHOD=AES-128" in playlist and not Cryptodome.AES)):
            raise DownloadError("SoundCloud playlist requires features unsupported by native HLS")
        info_dict["hls_media_playlist_data"] = playlist
        try:
            return super().real_download(filename, info_dict)
        finally:
            ctx = self.fragment_context
            stream = ctx.get("dest_stream")
            if stream is not None and not stream.closed and ctx.get("tmpfilename") != "-":
                descriptor = stream.fileno()
                stream.close()
                self.ydl.report_transfer(event="part_closed", descriptor=descriptor)


class SoundCloudDownloadClient(YoutubeDL):
    def __init__(self, params, report):
        self.report = report
        super().__init__({**params, "external_downloader": "native", "concurrent_fragment_downloads": 1,
                          "logger": self})

    def debug(self, message):
        pass

    def warning(self, message):
        pass

    def error(self, message):
        self.report_transfer(event="downloader_error", message=diagnostic_text(message))

    def report_transfer(self, **fields):
        self.report(stage="audio-transfer", pid=os.getpid(), thread=threading.get_native_id(), **fields)

    def dl(self, name, info, subtitle=False, test=False):
        downloader_type = get_suitable_downloader(info, self.params, to_stdout=(name == "-"))
        protocol = info.get("protocol")
        if downloader_type not in (HlsFD, HttpFD):
            raise DownloadError(f"Unsupported network downloader for SoundCloud: {downloader_type.__name__}")
        self.report_transfer(event="downloader_selected", downloader=downloader_type.FD_NAME, protocol=protocol)
        if test or downloader_type is HttpFD:
            return super().dl(name, info, subtitle=subtitle, test=test)
        downloader = SoundCloudHlsFD(self, self.params)
        for hook in self._progress_hooks:
            downloader.add_progress_hook(hook)
        download_info = self._copy_infodict(info)
        if download_info.get("http_headers") is None:
            download_info["http_headers"] = self._calc_headers(download_info)
        return downloader.download(name, download_info, subtitle)
