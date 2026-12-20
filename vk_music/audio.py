"""Проверка и декодирование аудиопотока VK через FFmpeg (без cookies на CDN)."""
from __future__ import annotations

import os
import re
import shutil
import subprocess
import time
from array import array
from pathlib import Path
from typing import Any, Optional
from urllib.parse import urlsplit

import requests

from .client import ResolvedAudio, UA_DESKTOP
from .diagnostics import Diagnostics, VKError, redact_url

ROOT = Path(__file__).resolve().parent.parent
MEDIA_HOST_ROOTS = ("vkuseraudio.ru", "vkuseraudio.net", "vkuseraudio.com")


def find_ffmpeg() -> str:
    env = os.environ.get("FFMPEG_PATH")
    if env and Path(env).is_file():
        return env
    local = ROOT / "tools" / "ffmpeg" / "bin" / "ffmpeg.exe"
    if local.is_file():
        return str(local)
    which = shutil.which("ffmpeg")
    if which:
        return which
    try:
        import imageio_ffmpeg  # type: ignore

        exe = imageio_ffmpeg.get_ffmpeg_exe()
        if exe and Path(exe).is_file():
            return exe
    except Exception:
        pass
    raise VKError("FFMPEG_NOT_FOUND", "FFmpeg не найден. Установите FFmpeg или пакет imageio-ffmpeg", stage="audio")


def _check_media_url(url: str) -> None:
    p = urlsplit(url)
    host = (p.hostname or "").lower()
    if p.scheme != "https" or not any(host == r or host.endswith("." + r) for r in MEDIA_HOST_ROOTS):
        raise VKError("UNSAFE_MEDIA_URL", "АудиоURL вне доверенных CDN-доменов VK", stage="audio")


class AudioInspector:
    """Сетевые и декодерные проверки. Cookies VK сюда не передаются никогда."""

    def __init__(self, diag: Diagnostics, timeout: float = 15.0) -> None:
        self.diag = diag
        self.timeout = timeout
        self._http = requests.Session()
        self._http.trust_env = True

    def _get(self, url: str, stage: str, *, headers: Optional[dict[str, str]] = None, max_bytes: Optional[int] = None, method: str = "GET") -> tuple[requests.Response, bytes, float]:
        _check_media_url(url)
        host = (urlsplit(url).hostname or "").lower()
        hdrs = {"User-Agent": UA_DESKTOP, "Accept": "*/*"}
        hdrs.update(headers or {})
        t0 = time.perf_counter()
        try:
            with self._http.request(method, url, headers=hdrs, timeout=(8, self.timeout), stream=True, allow_redirects=True) as resp:
                data = b""
                if method != "HEAD":
                    for chunk in resp.iter_content(65536):
                        data += chunk
                        if max_bytes is not None and len(data) >= max_bytes:
                            data = data[:max_bytes]
                            break
                ms = round((time.perf_counter() - t0) * 1000, 1)
                self.diag.emit(f"{stage}:http", resp.status_code == 200 or resp.status_code == 206, ms, host=host, status=resp.status_code, content_type=(resp.headers.get("content-type") or "")[:80], bytes=len(data) if method != "HEAD" else 0, content_range=resp.headers.get("content-range"), content_length=resp.headers.get("content-length"))
                if resp.status_code not in (200, 206):
                    raise VKError("MEDIA_HTTP_ERROR", f"CDN VK вернул HTTP {resp.status_code}", stage=stage, http_status=resp.status_code)
                return resp, data, ms
        except requests.exceptions.Timeout as exc:
            self.diag.emit(f"{stage}:http", False, error="TIMEOUT", host=host)
            raise VKError("MEDIA_TIMEOUT", "Таймаут подключения к аудиосерверу VK", stage=stage, retryable=True) from exc
        except requests.exceptions.SSLError as exc:
            self.diag.emit(f"{stage}:http", False, error="SSL_ERROR", host=host)
            raise VKError("MEDIA_SSL_ERROR", "SSL-ошибка при подключении к аудиосерверу VK", stage=stage) from exc
        except requests.exceptions.RequestException as exc:
            self.diag.emit(f"{stage}:http", False, error=type(exc).__name__, host=host)
            raise VKError("MEDIA_CONNECTION_ERROR", "Не удалось подключиться к аудиосерверу VK", stage=stage, retryable=True) from exc

    def check_stream(self, audio: ResolvedAudio) -> dict[str, Any]:
        """Проверяет доступность потока: для MP3 — первые байты, для HLS — манифест и сегмент."""
        _check_media_url(audio.url)
        info: dict[str, Any] = {"format": audio.format, "host": (urlsplit(audio.url).hostname or "")}
        if audio.format == "hls":
            _, manifest, ms = self._get(audio.url, "hls_manifest", max_bytes=512 * 1024)
            text = manifest.decode("utf-8", "replace")
            lines = [ln.strip() for ln in text.splitlines() if ln.strip()]
            if not lines or not lines[0].startswith("#EXTM3U"):
                raise VKError("HLS_INVALID_MANIFEST", "HLS-манифест не начинается с #EXTM3U", stage="hls_manifest")
            variants = []
            media_sequence = None
            for i, ln in enumerate(lines):
                if ln.startswith("#EXT-X-MEDIA-SEQUENCE:"):
                    media_sequence = ln.split(":", 1)[1].strip()
                if ln.startswith("#EXT-X-STREAM-INF") and i + 1 < len(lines):
                    variants.append(lines[i + 1])
            duration = 0.0
            for ln in lines:
                if ln.startswith("#EXT-X-TARGETDURATION:"):
                    try:
                        duration = max(duration, float(ln.split(":", 1)[1].strip()))
                    except ValueError:
                        pass
            info.update({"manifest_bytes": len(manifest), "variants": len(variants), "media_sequence": media_sequence, "target_duration": duration, "manifest_ms": ms})
            playlist_url = audio.url
            playlist_text = text
            if variants:
                variant_url = requests.compat.urljoin(audio.url, variants[-1])
                _check_media_url(variant_url)
                _, vdata, vms = self._get(variant_url, "hls_variant", max_bytes=512 * 1024)
                playlist_text = vdata.decode("utf-8", "replace")
                playlist_url = variant_url
                info["variant_bytes"] = len(vdata)
                info["variant_ms"] = vms
                if not playlist_text.lstrip().startswith("#EXTM3U"):
                    raise VKError("HLS_INVALID_MANIFEST", "Вариант HLS не является манифестом", stage="hls_variant")
            seg_url = None
            seg_keys = False
            for ln in playlist_text.splitlines():
                s = ln.strip()
                if s.startswith("#EXT-X-KEY"):
                    seg_keys = "#EXT-X-KEY:METHOD=NONE" not in s.replace(" ", "")
                    info["encrypted"] = "#EXT-X-KEY" in s and not s.endswith("METHOD=NONE")
                elif s and not s.startswith("#"):
                    seg_url = requests.compat.urljoin(playlist_url, s)
                    break
            if not seg_url:
                raise VKError("HLS_NO_SEGMENTS", "В HLS-манифесте не найдено ни одного сегмента", stage="hls_manifest")
            _check_media_url(seg_url)
            _, seg, seg_ms = self._get(seg_url, "hls_segment", headers={"Range": "bytes=0-131071"}, max_bytes=131072)
            info.update({"segment_host": (urlsplit(seg_url).hostname or ""), "segment_bytes": len(seg), "segment_ms": seg_ms, "encrypted": bool(info.get("encrypted", seg_keys))})
            if not seg:
                raise VKError("HLS_EMPTY_SEGMENT", "Первый HLS-сегмент пуст", stage="hls_segment")
            return info
        # Прямой поток
        resp, data, ms = self._get(audio.url, "audio_server", headers={"Range": "bytes=0-65535"}, max_bytes=65536)
        info.update({"status": resp.status_code, "content_type": (resp.headers.get("content-type") or "")[:80], "bytes": len(data), "ms": ms, "content_length": resp.headers.get("content-length")})
        if not data:
            raise VKError("AUDIO_EMPTY", "Аудиосервер VK вернул пустой ответ", stage="audio_server")
        sig = "ID3" if data[:3] == b"ID3" else ("MPEG" if len(data) > 2 and data[0] == 0xFF and (data[1] & 0xE0) == 0xE0 else ("ADTS" if len(data) > 2 and data[0] == 0xFF and (data[1] & 0xF0) == 0xF0 else "data"))
        info["signature"] = sig
        return info

    def probe_stream(self, audio: ResolvedAudio, timeout: float = 25.0) -> dict[str, Any]:
        """Запускает FFmpeg для чтения метаданных потока (кодек/битрейт)."""
        ffmpeg = find_ffmpeg()
        cmd = [ffmpeg, "-hide_banner", "-user_agent", UA_DESKTOP, "-i", audio.url]
        try:
            proc = subprocess.run(cmd, capture_output=True, timeout=timeout, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        except subprocess.TimeoutExpired as exc:
            raise VKError("PROBE_TIMEOUT", "FFmpeg не получил метаданные потока вовремя", stage="metadata") from exc
        stderr = proc.stderr.decode("utf-8", "replace")
        codec = None
        bitrate = None
        sample_rate = None
        m = re.search(r"Audio:\s*([a-zA-Z0-9_]+)(?: \([^)]*\))?(.*)", stderr)
        if m:
            codec = m.group(1)
            tail = m.group(2).split("\n", 1)[0]
            br = re.search(r"(\d+)\s*kb/s", tail)
            if br:
                bitrate = int(br.group(1))
            sr = re.search(r"(\d+)\s*Hz", tail)
            if sr:
                sample_rate = int(sr.group(1))
        if not codec:
            # FFmpeg не распознал вход: это важнее кода возврата
            raise VKError("PROBE_FAILED", "FFmpeg не смог определить аудиопоток", stage="metadata")
        fmt = {"mp3": "mp3", "aac": "aac", "hls": "hls"}.get(codec, codec)
        if audio.format == "hls" and codec == "aac":
            fmt = "hls"
        return {"codec": codec, "format": fmt, "bitrate": bitrate, "sample_rate": sample_rate}

    def decode_test(self, audio: ResolvedAudio, seconds: float = 2.0, timeout: float = 45.0) -> dict[str, Any]:
        """Реально декодирует первые секунды в PCM и проверяет ненулевой сигнал."""
        ffmpeg = find_ffmpeg()
        cmd = [
            ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-user_agent", UA_DESKTOP,
            "-i", audio.url, "-t", str(seconds), "-vn", "-f", "s16le", "-ac", "2", "-ar", "48000", "pipe:1",
        ]
        t0 = time.perf_counter()
        try:
            proc = subprocess.run(cmd, capture_output=True, timeout=timeout, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        except subprocess.TimeoutExpired as exc:
            self.diag.emit("decode", False, error="DECODE_TIMEOUT")
            raise VKError("DECODE_TIMEOUT", "FFmpeg не завершил декодирование вовремя", stage="decode") from exc
        ms = round((time.perf_counter() - t0) * 1000, 1)
        pcm = proc.stdout
        if proc.returncode != 0 or len(pcm) < 19200:
            err = proc.stderr.decode("utf-8", "replace")
            summary = " | ".join(line for line in err.splitlines() if line.strip())[:220]
            summary = re.sub(r"https?://\S+", "[url]", summary)
            self.diag.emit("decode", False, ms, returncode=proc.returncode, pcm_bytes=len(pcm), error=summary)
            raise VKError("DECODE_FAILED", "FFmpeg не смог декодировать аудиопоток VK", stage="decode", details={"returncode": proc.returncode, "pcm_bytes": len(pcm), "ffmpeg_error": summary})
        samples = array("h")
        samples.frombytes(pcm[: len(pcm) - (len(pcm) % 2)])
        if not samples:
            raise VKError("DECODE_EMPTY", "Декодер вернул пустой PCM", stage="decode")
        peak = max(abs(min(samples)), abs(max(samples)))
        if peak == 0:
            raise VKError("DECODE_SILENCE", "Декодированный PCM состоит из тишины", stage="decode")
        self.diag.emit("decode", True, ms, pcm_bytes=len(pcm), pcm_seconds=round(len(pcm) / (48000 * 4), 2), peak=peak)
        return {"pcm_bytes": len(pcm), "pcm_seconds": round(len(pcm) / (48000 * 4), 2), "peak": peak, "elapsed_ms": ms}
