"""Импортируемый сервис VK Music для JewelFlow и будущего MusicBridge.

Не содержит CLI, HTTP-сервера, mpv и глобального состояния: экземпляр VKService
владеет авторизацией, поиском, обложками и загрузками.
"""
from __future__ import annotations

import os
import shutil
import threading
import time
import uuid
from collections import OrderedDict
from pathlib import Path
from typing import Any, Optional
from urllib.parse import urljoin, urlsplit

import requests

from .auth import AuthManager
from .client import UA_DESKTOP, VKClient
from .diagnostics import (
    DATA_DIR,
    AuthCancelled,
    AuthRequired,
    Diagnostics,
    TrackUnavailable,
    VKError,
    redact_url,
    sanitize,
)
from .models import SearchResult, Track

MAX_JOBS = 16
JOB_TTL_SECONDS = 600
COVER_MAX_BYTES = 8 * 1024 * 1024
AUDIO_EXTENSIONS = (".mp3", ".m4a", ".aac", ".ogg", ".flac", ".wav")
MEDIA_HOST_ROOTS = ("vkuseraudio.ru", "vkuseraudio.net", "vkuseraudio.com")
COVER_HOST_ROOTS = ("userapi.com", "vkuserphoto.ru", "vkuserphoto.net", "vkuserphoto.com", "vk.com", "vk.ru")


def _span_key(track_id: str) -> str:
    return track_id[3:] if track_id.startswith("vk_") else track_id


def _is_trusted_host(url: str, roots: tuple[str, ...]) -> bool:
    try:
        p = urlsplit(url)
        host = (p.hostname or "").lower()
        return p.scheme == "https" and not p.username and not p.password and any(
            host == root or host.endswith("." + root) for root in roots
        )
    except Exception:
        return False


def _extension_for(url: str, fmt: str) -> str:
    path = urlsplit(url).path.lower()
    for ext in AUDIO_EXTENSIONS:
        if path.endswith(ext):
            return ext
    if fmt == "mp3":
        return ".mp3"
    if fmt == "aac":
        return ".m4a"
    if fmt == "hls":
        return ".m4a"
    return ".mp3"


def _mime_for(data: bytes) -> str:
    if data.startswith(b"\x89PNG\r\n\x1a\n"):
        return "image/png"
    if data.startswith(b"\xff\xd8"):
        return "image/jpeg"
    if data[:4] == b"RIFF" and data[8:12] == b"WEBP":
        return "image/webp"
    return "image/jpeg"


def _embed_media_tags(path: Path, title: str, artist: str, album: str, cover: Optional[bytes]) -> None:
    """Пишет базовые теги/обложку в контейнер, если mutagen поддерживает формат."""
    try:
        ext = path.suffix.lower()
        if ext == ".mp3":
            from mutagen.id3 import APIC, ID3, ID3NoHeaderError, TALB, TIT2, TPE1

            try:
                tags = ID3(str(path))
            except ID3NoHeaderError:
                tags = ID3()
            if title:
                tags.add(TIT2(encoding=3, text=title))
            if artist:
                tags.add(TPE1(encoding=3, text=artist))
            if album:
                tags.add(TALB(encoding=3, text=album))
            if cover:
                tags.add(APIC(encoding=3, mime=_mime_for(cover), type=3, desc="Cover", data=cover))
            tags.save(str(path))
        elif ext in (".m4a", ".aac") and ext == ".m4a":
            from mutagen.mp4 import MP4, MP4Cover

            media = MP4(str(path))
            if media.tags is None:
                media.add_tags()
            if title:
                media.tags["\xa9nam"] = [title]
            if artist:
                media.tags["\xa9ART"] = [artist]
            if album:
                media.tags["\xa9alb"] = [album]
            if cover:
                fmt = MP4Cover.FORMAT_PNG if cover.startswith(b"\x89PNG") else MP4Cover.FORMAT_JPEG
                media.tags["covr"] = [MP4Cover(cover, imageformat=fmt)]
            media.save()
        elif ext == ".flac":
            from mutagen.flac import FLAC, Picture

            media = FLAC(str(path))
            if title:
                media["title"] = [title]
            if artist:
                media["artist"] = [artist]
            if album:
                media["album"] = [album]
            if cover:
                pic = Picture()
                pic.type = 3
                pic.mime = _mime_for(cover)
                pic.data = cover
                media.clear_pictures()
                media.add_picture(pic)
            media.save()
        elif ext == ".ogg":
            from mutagen.oggvorbis import OggVorbis

            media = OggVorbis(str(path))
            if title:
                media["title"] = [title]
            if artist:
                media["artist"] = [artist]
            if album:
                media["album"] = [album]
            media.save()
    except Exception:
        pass


class VKService:
    def __init__(self, data_dir: Optional[Path] = None, diag: Optional[Diagnostics] = None) -> None:
        self.data_dir = Path(data_dir) if data_dir else DATA_DIR
        self.cache_dir = self.data_dir / "cache"
        self.covers_dir = self.data_dir / "covers"
        self.diag = diag or Diagnostics()
        self.auth = AuthManager(self.data_dir)
        self.client = VKClient(self.auth, self.diag)
        self._lock = threading.RLock()
        self._job_lock = threading.RLock()
        self._auth_checked = False
        self._auth_checking = False
        self._login_running = False
        self._login_cancel_event: Optional[threading.Event] = None
        self._login_thread: Optional[threading.Thread] = None
        self._authenticated = False
        self._account_id: Optional[int] = None
        self._user_name = ""
        self._auth_message = ""
        self._covers: "OrderedDict[str, str]" = OrderedDict()
        self._cover_urls: "OrderedDict[str, str]" = OrderedDict()
        self._jobs: dict[str, dict[str, Any]] = {}
        self._cancel: dict[str, threading.Event] = {}

    # --- авторизация ---
    def _auth_state(self) -> dict[str, Any]:
        with self._lock:
            return {
                "authenticated": self._authenticated,
                "account_id": self._account_id,
                "user": self._user_name,
                "message": self._auth_message,
                "busy": self._auth_checking or self._login_running,
            }

    def _verify_session(self) -> None:
        with self._lock:
            if self._auth_checked:
                self._auth_checking = False
                return
        ok = False
        account = None
        message = ""
        try:
            if self.auth.has_session():
                old = self.client.account_id
                self.client.account_id = None
                account = self.client.authenticate()
                if not account:
                    self.client.account_id = old
                    message = "Сессия VK истекла. Выберите файл сессии заново."
                else:
                    ok = True
            else:
                message = ""
        except Exception as exc:
            account = None
            ok = False
            message = sanitize(str(exc)) or "Не удалось проверить сессию VK"
        with self._lock:
            self._auth_checked = True
            self._auth_checking = False
            self._authenticated = ok
            self._account_id = account if ok else None
            self._user_name = f"VK ID {account}" if ok and account else ""
            self._auth_message = message

    def status(self, verify: bool = False) -> dict[str, Any]:
        if verify:
            with self._lock:
                self._auth_checked = False
            with self._lock:
                self._auth_checking = True
            self._verify_session()
        else:
            start = False
            with self._lock:
                if not self._auth_checked and not self._auth_checking and not self._login_running:
                    try:
                        has = self.auth.session_file.exists()
                    except Exception:
                        has = False
                    if has:
                        self._auth_checking = True
                        start = True
                    else:
                        self._auth_checked = True
            if start:
                threading.Thread(target=self._verify_session, daemon=True).start()
        return self._auth_state()

    def start_browser_login(self) -> dict[str, Any]:
        with self._lock:
            if self._login_running:
                return self._auth_state()
            self._login_running = True
            self._auth_message = "Открываю окно входа VK..."
            event = threading.Event()
            self._login_cancel_event = event
            thread = threading.Thread(target=self._browser_login_worker, args=(event,), daemon=True)
            self._login_thread = thread
            state = self._auth_state()
        thread.start()
        return state

    def cancel_browser_login(self) -> dict[str, Any]:
        with self._lock:
            if self._login_cancel_event is not None and self._login_running:
                self._login_cancel_event.set()
                self._auth_message = "Отмена входа..."
            return self._auth_state()

    def _browser_login_worker(self, cancel_event: threading.Event) -> None:
        def progress(message: str) -> None:
            with self._lock:
                text = sanitize(str(message or "")).strip()
                if text:
                    self._auth_message = text

        def authenticate_callback(cookies: list[dict[str, Any]]) -> Optional[int]:
            probe = VKClient(self.auth, self.diag)
            try:
                return probe.authenticate(cookies)
            except Exception:
                return None
            finally:
                try:
                    probe.close()
                except Exception:
                    pass

        try:
            result = self.auth.login(authenticate_callback, timeout=900, progress=progress,
                                     cancel_event=cancel_event)
            account = int(result.get("account_id") or 0)
            if not account:
                raise VKError("AUTH_FAILED", "Не удалось подтвердить вход VK", stage="auth")
            probe = VKClient(self.auth, self.diag)
            probe.account_id = account
            with self._lock:
                self.client = probe
                self._auth_checked = True
                self._authenticated = True
                self._account_id = account
                self._user_name = f"VK ID {account}"
                self._auth_message = "Аккаунт VK подключён"
        except AuthCancelled as exc:
            with self._lock:
                self._auth_checked = True
                self._auth_message = sanitize(exc.message) or "Вход отменён"
        except VKError as exc:
            with self._lock:
                self._auth_checked = True
                self._auth_message = sanitize(exc.message) or "Не удалось войти в VK"
        except Exception as exc:
            with self._lock:
                self._auth_checked = True
                self._auth_message = sanitize(str(exc)) or "Не удалось войти в VK"
        finally:
            with self._lock:
                self._login_running = False
                self._login_cancel_event = None
                self._login_thread = None

    def import_session(self, source_path: str | Path) -> dict[str, Any]:
        with self._lock:
            self._auth_checking = True
            self._auth_checked = False
        try:
            self.auth.import_session(source_path)
            with self._lock:
                self.client = VKClient(self.auth, self.diag)
            account = self.client.authenticate()
            if not account:
                raise VKError(
                    "AUTH_FAILED",
                    "Не удалось войти в VK с этим файлом сессии. Проверьте файл и подключение к интернету.",
                    stage="auth",
                )
            self.auth.save_session(self.auth.cookies(), account)
            with self._lock:
                self._auth_checked = True
                self._auth_checking = False
                self._authenticated = True
                self._account_id = account
                self._user_name = f"VK ID {account}"
                self._auth_message = "Аккаунт VK подключён"
            return self._auth_state()
        except VKError as exc:
            message = sanitize(exc.message) or "Не удалось подключить VK"
            with self._lock:
                self._auth_checked = True
                self._auth_checking = False
                self._authenticated = False
                self._account_id = None
                self._user_name = ""
                self._auth_message = message
            raise
        except Exception as exc:
            message = sanitize(str(exc)) or "Не удалось подключить VK"
            with self._lock:
                self._auth_checked = True
                self._auth_checking = False
                self._authenticated = False
                self._auth_message = message
            raise VKError("AUTH_FAILED", message, stage="auth") from exc

    def logout(self) -> dict[str, Any]:
        with self._lock:
            try:
                self.auth.logout()
            finally:
                self.client = VKClient(self.auth, self.diag)
                self._auth_checked = True
                self._auth_checking = False
                self._authenticated = False
                self._account_id = None
                self._user_name = ""
                self._auth_message = "Вы вышли из аккаунта VK"
                self._cover_urls.clear()
            self.cancel_all()
            return self._auth_state()

    def _mark_expired(self) -> None:
        with self._lock:
            self._auth_checked = True
            self._auth_checking = False
            self._authenticated = False
            self._account_id = None
            self._user_name = ""
            self._auth_message = "Сессия VK истекла. Выберите файл сессии заново."

    def _ensure_authenticated(self) -> None:
        with self._lock:
            if not self._auth_checked:
                self._auth_checking = True
        if not self.client.account_id:
            if not self.auth.has_session():
                with self._lock:
                    self._auth_checked = True
                    self._auth_checking = False
                    self._auth_message = "Файл сессии VK не выбран"
                raise AuthRequired("Требуется авторизация VK: выберите файл сессии")
            account = self.client.authenticate()
            if not account:
                self._mark_expired()
                raise AuthRequired("Сессия VK истекла. Выберите файл сессии заново.")
            with self._lock:
                self._auth_checked = True
                self._auth_checking = False
                self._authenticated = True
                self._account_id = account
                self._user_name = f"VK ID {account}"
                self._auth_message = "Аккаунт VK подключён"
        try:
            self.client.require_auth()
        except AuthRequired:
            self._mark_expired()
            raise

    # --- поиск / обложки ---
    def search(self, query: str, limit: int = 20, offset: int = 0) -> SearchResult:
        query = (query or "").strip()
        if not query:
            return SearchResult([], 0, None, query="")
        self._ensure_authenticated()
        try:
            result = self.client.search(query, limit=max(1, min(limit, 100)), offset=max(0, offset))
        except AuthRequired:
            self._mark_expired()
            raise
        except VKError as exc:
            if exc.code == "AUTH_REQUIRED":
                self._mark_expired()
            raise
        for track in result.tracks:
            self._remember_cover(track)
        return result

    def _remember_cover(self, track: Track) -> None:
        if not track.cover_url:
            return
        if not _is_trusted_host(track.cover_url, COVER_HOST_ROOTS):
            return
        with self._lock:
            self._cover_urls[track.id] = track.cover_url
            self._cover_urls.move_to_end(track.id)
            while len(self._cover_urls) > 512:
                self._cover_urls.popitem(last=False)

    def _cover_url_for(self, raw_id: str) -> str:
        with self._lock:
            url = self._cover_urls.get(raw_id, "")
            if url:
                return url
        try:
            track = self.client.lookup_track(raw_id)
        except Exception:
            track = None
        if track:
            self._remember_cover(track)
            return self._cover_urls.get(raw_id, "")
        return ""

    def _download_cover_bytes(self, url: str) -> bytes:
        if not _is_trusted_host(url, COVER_HOST_ROOTS):
            return b""
        for attempt in range(2):
            try:
                with requests.get(
                    url,
                    headers={"User-Agent": UA_DESKTOP, "Accept": "image/*"},
                    timeout=(6, 15),
                    stream=True,
                    allow_redirects=True,
                ) as response:
                    if response.status_code != 200:
                        if attempt == 0 and response.status_code >= 500:
                            time.sleep(0.4)
                            continue
                        return b""
                    data = bytearray()
                    for chunk in response.iter_content(65536):
                        if not chunk:
                            continue
                        data.extend(chunk)
                        if len(data) > COVER_MAX_BYTES:
                            return b""
                    return bytes(data) if len(data) > 100 else b""
            except requests.RequestException:
                if attempt == 0:
                    time.sleep(0.4)
                    continue
        return b""

    def fetch_cover_path(self, track_id: str) -> str:
        raw = _span_key(track_id)
        if not raw:
            return ""
        self.covers_dir.mkdir(parents=True, exist_ok=True)
        target = self.covers_dir / f"vk_cover_{raw}.jpg"
        try:
            if target.is_file() and target.stat().st_size > 100:
                return str(target.resolve())
        except OSError:
            pass
        url = self._cover_url_for(raw)
        if not url:
            return ""
        data = self._download_cover_bytes(url)
        if not data:
            return ""
        tmp = target.with_name(f"{target.name}.{os.getpid()}.{threading.get_ident()}.tmp")
        try:
            tmp.write_bytes(data)
            os.replace(tmp, target)
            return str(target.resolve())
        except OSError:
            try:
                tmp.unlink(missing_ok=True)
            except OSError:
                pass
            return ""

    def cover_bytes(self, track_id: str) -> Optional[bytes]:
        path = self.fetch_cover_path(track_id)
        if not path:
            return None
        try:
            return Path(path).read_bytes()
        except OSError:
            return None

    # --- загрузка ---
    def _snapshot_locked(self, job: dict[str, Any]) -> dict[str, Any]:
        return {k: job.get(k, "") for k in (
            "status", "progress", "path", "cover_path", "title", "artist", "album", "duration", "message"
        )}

    def _set_job(self, raw_id: str, **fields: Any) -> None:
        with self._job_lock:
            job = self._jobs.get(raw_id)
            if job is not None:
                job.update(fields)
                job["updated"] = time.monotonic()

    def _cleanup_jobs_locked(self) -> None:
        now = time.monotonic()
        stale = [key for key, job in self._jobs.items()
                 if job.get("status") != "pending" and now - float(job.get("updated", now)) > JOB_TTL_SECONDS]
        for key in stale:
            self._jobs.pop(key, None)
            self._cancel.pop(key, None)
        if len(self._jobs) > MAX_JOBS:
            finished = [key for key, job in self._jobs.items() if job.get("status") != "pending"]
            for key in finished[:len(self._jobs) - MAX_JOBS]:
                self._jobs.pop(key, None)
                self._cancel.pop(key, None)

    def download_status(self, track_id: str, restart: bool = False) -> dict[str, Any]:
        raw = _span_key(track_id)
        if not raw:
            raise TrackUnavailable("Некорректный идентификатор трека VK")
        with self._job_lock:
            self._cleanup_jobs_locked()
            existing = self._jobs.get(raw)
            if existing is not None:
                status = existing.get("status")
                if status == "pending" or not restart:
                    if not (restart and status != "pending"):
                        return self._snapshot_locked(existing)
            cancel = threading.Event()
            job = {
                "status": "pending",
                "progress": 0,
                "path": "",
                "cover_path": "",
                "title": "",
                "artist": "",
                "album": "",
                "duration": 0,
                "message": "",
                "updated": time.monotonic(),
            }
            self._jobs[raw] = job
            self._cancel[raw] = cancel
            snapshot = self._snapshot_locked(job)
        threading.Thread(target=self._download_worker, args=(raw, cancel), daemon=True).start()
        return snapshot

    def cancel_download(self, track_id: str) -> dict[str, Any]:
        raw = _span_key(track_id)
        with self._job_lock:
            event = self._cancel.get(raw)
            if event is not None:
                event.set()
            job = self._jobs.get(raw)
            result = self._snapshot_locked(job) if job else {"status": "error", "message": "Загрузка не найдена"}
        return result

    def cancel_all(self) -> None:
        with self._job_lock:
            for event in self._cancel.values():
                event.set()

    def _download_worker(self, raw_id: str, cancel: threading.Event) -> None:
        track_id = "vk_" + raw_id
        temp_path: Optional[Path] = None
        try:
            self._ensure_authenticated()
            track = self.client.lookup_track(raw_id)
            if track is None:
                raise TrackUnavailable("Трек VK не найден в кэше. Повторите поиск.")
            audio = self.client.resolve_audio(track)
            if cancel.is_set():
                raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
            self.cache_dir.mkdir(parents=True, exist_ok=True)
            ext = _extension_for(audio.url, audio.format)
            if audio.format == "hls":
                final, temp_path = self._download_hls(track, audio.url, raw_id, cancel)
            else:
                final, temp_path = self._download_direct(track, audio.url, raw_id, ext, cancel)
            if cancel.is_set():
                raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
            cover_path = self.fetch_cover_path(track_id)
            cover: Optional[bytes] = None
            if cover_path:
                try:
                    cover = Path(cover_path).read_bytes()
                except OSError:
                    cover = None
            album = track.album or ""
            if not album:
                try:
                    album = self.client.album_title(track) or ""
                except Exception:
                    album = ""
            _embed_media_tags(final, track.title or "", track.artist or "", album, cover)
            self._set_job(
                raw_id,
                status="ok",
                progress=100,
                path=str(final.resolve()),
                cover_path=cover_path,
                title=track.title or "",
                artist=track.artist or "",
                album=album,
                duration=int(track.duration or 0),
                message="",
            )
        except VKError as exc:
            if isinstance(exc, AuthRequired):
                self._mark_expired()
            message = sanitize(exc.message) or "Не удалось скачать трек VK"
            self._set_job(raw_id, status="error", message=message)
        except Exception as exc:
            self._set_job(raw_id, status="error", message=sanitize(str(exc)) or "Не удалось скачать трек VK")
        finally:
            if temp_path is not None:
                try:
                    temp_path.unlink(missing_ok=True)
                except OSError:
                    pass

    def _request_media(self, url: str, headers: dict[str, str], cancel: threading.Event,
                       timeout: tuple[float, float] = (8, 20)) -> requests.Response:
        last_error: Optional[Exception] = None
        for attempt in range(3):
            if cancel.is_set():
                raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
            try:
                response = requests.get(url, headers=headers, timeout=timeout, stream=True, allow_redirects=True)
                if response.status_code in (200, 206):
                    return response
                response.close()
                if response.status_code in (429, 500, 502, 503, 504) and attempt < 2:
                    time.sleep(0.5 * (attempt + 1))
                    continue
                raise VKError("MEDIA_HTTP_ERROR", f"Сервер аудио VK вернул HTTP {response.status_code}",
                              stage="download", http_status=response.status_code)
            except requests.RequestException as exc:
                last_error = exc
                if attempt < 2:
                    time.sleep(0.5 * (attempt + 1))
                    continue
        raise VKError("MEDIA_NETWORK_ERROR", "Ошибка сети при загрузке аудио VK: " + sanitize(str(last_error or "")),
                      stage="download")

    def _download_direct(self, track: Track, url: str, raw_id: str, ext: str, cancel: threading.Event):
        tmp = self.cache_dir / f"vk_{raw_id}.{uuid.uuid4().hex}.tmp"
        final = self.cache_dir / f"vk_{raw_id}{ext}"
        headers = {"User-Agent": UA_DESKTOP, "Accept": "*/*"}
        response = self._request_media(url, headers, cancel)
        try:
            total = int(response.headers.get("Content-Length") or 0)
            written = 0
            with open(tmp, "wb") as output:
                for chunk in response.iter_content(65536):
                    if cancel.is_set():
                        raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
                    if not chunk:
                        continue
                    output.write(chunk)
                    written += len(chunk)
                    if total > 0:
                        self._set_job(raw_id, progress=max(0, min(95, int(written * 95 / total))))
            if written <= 512:
                raise VKError("MEDIA_EMPTY", "Получен пустой аудиофайл VK", stage="download")
            os.replace(tmp, final)
            return final, tmp
        except Exception:
            try:
                response.close()
            except Exception:
                pass
            raise

    def _fetch_text(self, url: str, cancel: threading.Event) -> str:
        response = self._request_media(url, {"User-Agent": UA_DESKTOP, "Accept": "*/*"}, cancel)
        try:
            data = bytearray()
            for chunk in response.iter_content(65536):
                if cancel.is_set():
                    raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
                data.extend(chunk)
                if len(data) > 8 * 1024 * 1024:
                    raise VKError("HLS_ERROR", "Слишком большой HLS-плейлист VK", stage="download")
            return bytes(data).decode("utf-8", errors="replace")
        finally:
            response.close()

    def _find_ffmpeg(self) -> str:
        candidates = [
            os.environ.get("FFMPEG_PATH", ""),
            shutil.which("ffmpeg") or "",
        ]
        for candidate in candidates:
            if candidate and Path(candidate).is_file():
                return candidate
        return ""

    def _download_hls(self, track: Track, url: str, raw_id: str, cancel: threading.Event):
        if not _is_trusted_host(url, MEDIA_HOST_ROOTS):
            raise VKError("HLS_ERROR", "VK вернул HLS-поток вне доверенных доменов", stage="download")
        playlist_url = url
        text = self._fetch_text(playlist_url, cancel)
        if "#EXT-X-STREAM-INF" in text:
            best_url = ""
            best_bandwidth = -1
            lines = [line.strip() for line in text.splitlines()]
            for index, line in enumerate(lines):
                if line.startswith("#EXT-X-STREAM-INF") and index + 1 < len(lines):
                    next_line = lines[index + 1]
                    if not next_line or next_line.startswith("#"):
                        continue
                    bandwidth = 0
                    for part in line.split(":", 1)[-1].split(","):
                        if part.startswith("BANDWIDTH="):
                            try:
                                bandwidth = int(part.split("=", 1)[1])
                            except ValueError:
                                bandwidth = 0
                    candidate = urljoin(playlist_url, next_line)
                    if _is_trusted_host(candidate, MEDIA_HOST_ROOTS) and bandwidth > best_bandwidth:
                        best_bandwidth = bandwidth
                        best_url = candidate
            if not best_url:
                raise VKError("HLS_ERROR", "Не найден подходящий HLS-вариант VK", stage="download")
            playlist_url = best_url
            text = self._fetch_text(playlist_url, cancel)

        lines = [line.strip() for line in text.splitlines()]
        if any(line.startswith("#EXT-X-MAP") for line in lines):
            raise VKError("HLS_UNSUPPORTED", "HLS-поток VK использует fMP4-сегменты и пока не поддерживается", stage="download")
        ffmpeg = self._find_ffmpeg()
        if not ffmpeg:
            raise VKError("FFMPEG_NOT_FOUND", "Для HLS-потока VK требуется FFmpeg", stage="download")

        ts_tmp = self.cache_dir / f"vk_{raw_id}.{uuid.uuid4().hex}.ts"
        tmp = self.cache_dir / f"vk_{raw_id}.{uuid.uuid4().hex}.tmp"
        key_url = ""
        key_data: Optional[bytes] = None
        key_iv = b""
        media_sequence = 0
        segment_urls: list[str] = []
        for line in lines:
            if not line:
                continue
            if line.startswith("#EXT-X-MEDIA-SEQUENCE:"):
                try:
                    media_sequence = int(line.split(":", 1)[1])
                except ValueError:
                    media_sequence = 0
            elif line.startswith("#EXT-X-KEY:"):
                attrs = {}
                for part in line.split(":", 1)[1].split(","):
                    if "=" in part:
                        k, v = part.split("=", 1)
                        attrs[k.strip()] = v.strip().strip('"')
                method = attrs.get("METHOD", "NONE")
                if method == "AES-128":
                    key_uri = attrs.get("URI", "")
                    key_url = urljoin(playlist_url, key_uri)
                    if not _is_trusted_host(key_url, MEDIA_HOST_ROOTS):
                        raise VKError("HLS_ERROR", "Ключ HLS получен с недоверенного домена", stage="download")
                    key_data = self._download_media_bytes(key_url, cancel)
                    if not key_data:
                        raise VKError("HLS_ERROR", "Не удалось получить ключ HLS VK", stage="download")
                    iv_hex = attrs.get("IV", "")
                    key_iv = bytes.fromhex(iv_hex[2:]) if iv_hex.lower().startswith("0x") else b""
                elif method == "NONE":
                    key_url = ""
                    key_data = None
                    key_iv = b""
                else:
                    raise VKError("HLS_UNSUPPORTED", "HLS-поток VK использует неподдерживаемое шифрование", stage="download")
            elif not line.startswith("#"):
                segment = urljoin(playlist_url, line)
                if _is_trusted_host(segment, MEDIA_HOST_ROOTS):
                    segment_urls.append(segment)
        if not segment_urls:
            raise VKError("HLS_ERROR", "В HLS-плейлисте VK нет сегментов", stage="download")
        total_segments = len(segment_urls)
        with open(ts_tmp, "wb") as output:
            for index, segment in enumerate(segment_urls):
                if cancel.is_set():
                    raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
                data = self._download_media_bytes(segment, cancel)
                if not data:
                    raise VKError("HLS_ERROR", "Не удалось скачать сегмент HLS VK", stage="download")
                if key_data:
                    try:
                        from Cryptodome.Cipher import AES
                    except Exception as exc:
                        raise VKError("HLS_UNSUPPORTED", "Нет библиотеки для расшифровки HLS VK", stage="download") from exc
                    iv = key_iv if key_iv else (media_sequence + index).to_bytes(16, "big")
                    cipher = AES.new(key_data, AES.MODE_CBC, iv)
                    data = cipher.decrypt(data)
                output.write(data)
                self._set_job(raw_id, progress=max(0, min(90, int((index + 1) * 90 / total_segments))))
        import subprocess
        final = self.cache_dir / f"vk_{raw_id}.m4a"
        try:
            result = subprocess.run(
                [ffmpeg, "-y", "-hide_banner", "-loglevel", "error", "-protocol_whitelist", "file,crypto,data",
                 "-i", str(ts_tmp), "-c", "copy", "-movflags", "+faststart", str(tmp)],
                capture_output=True, timeout=60,
            )
            if result.returncode != 0 or not tmp.exists() or tmp.stat().st_size <= 512:
                raise VKError("HLS_ERROR", "Не удалось сохранить HLS-поток VK без перекодирования", stage="download")
            os.replace(tmp, final)
            return final, ts_tmp
        finally:
            try:
                tmp.unlink(missing_ok=True)
            except OSError:
                pass

    def _download_media_bytes(self, url: str, cancel: threading.Event) -> bytes:
        response = self._request_media(url, {"User-Agent": UA_DESKTOP, "Accept": "*/*"}, cancel)
        try:
            data = bytearray()
            for chunk in response.iter_content(65536):
                if cancel.is_set():
                    raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
                if chunk:
                    data.extend(chunk)
            return bytes(data)
        finally:
            response.close()

    def close(self) -> None:
        with self._lock:
            if self._login_cancel_event is not None:
                self._login_cancel_event.set()
        self.cancel_all()
        try:
            self.client.close()
        except Exception:
            pass
