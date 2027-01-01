"""Импортируемый сервис VK Music для JewelFlow и будущего MusicBridge.

Не содержит CLI, HTTP-сервера, mpv и глобального состояния: экземпляр VKService
владеет авторизацией, поиском, обложками и загрузками.
"""
from __future__ import annotations

import inspect
import json
import os
import shutil
import threading
import time
import uuid
from collections import OrderedDict
from pathlib import Path
from typing import Any, Optional
from urllib.parse import urljoin, urlsplit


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
from .library import LIBRARY_PAGE_SIZE, LibraryCache
from .models import SearchResult, Track

MAX_JOBS = 16
JOB_TTL_SECONDS = 600
COVER_MAX_BYTES = 8 * 1024 * 1024
LIBRARY_SYNC_MAX_RETRIES = 3
LIBRARY_SYNC_MAX_RETRY_WAIT = 5.0
LIBRARY_SYNC_HEAD_MAX_PAGES = 1000
LIBRARY_AUTO_SYNC_MAX_PAGES = 20
LIBRARY_AUTO_SYNC_COOLDOWN_SECONDS = 60.0
LIBRARY_AUTO_SYNC_TRANSIENT_BASE_SECONDS = 30.0
LIBRARY_AUTO_SYNC_TRANSIENT_STEP_SECONDS = 15.0
LIBRARY_AUTO_SYNC_TRANSIENT_MAX_SECONDS = 60.0
LIBRARY_AUTO_SYNC_OVERLAP_RUN = 2
AUDIO_EXTENSIONS = (".mp3", ".m4a", ".ogg", ".flac", ".wav")
MEDIA_HOST_ROOTS = ("vkuseraudio.ru", "vkuseraudio.net", "vkuseraudio.com")
COVER_HOST_ROOTS = ("userapi.com", "vkuserphoto.ru", "vkuserphoto.net", "vkuserphoto.com", "vk.com", "vk.ru")
_AUTH_REQUIRED_CODES = frozenset({
    "AUTH_REQUIRED",
    "AUTH_SESSION_EXPIRED",
    "SESSION_EXPIRED",
    "AUTH_INVALID_SESSION",
    "INVALID_SESSION",
    "SESSION_INVALID",
})
_ANTI_ABUSE_CODES = frozenset({"CAPTCHA", "ACCOUNT_BLOCKED", "ACCESS_DENIED"})
_TRANSIENT_AUTH_CODES = frozenset({
    "TIMEOUT",
    "CONNECTION_ERROR",
    "DNS_ERROR",
    "NETWORK_ERROR",
    "HTTP_ERROR",
    "SSL_ERROR",
})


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
    if path.endswith(".aac"):
        raise VKError(
            "AAC_UNSUPPORTED",
            "VK отдал аудио в формате AAC без контейнера M4A — этот формат не поддерживается",
            stage="download",
        )
    for ext in AUDIO_EXTENSIONS:
        if path.endswith(ext):
            return ext
    if fmt == "mp3":
        return ".mp3"
    if fmt == "aac":
        raise VKError(
            "AAC_UNSUPPORTED",
            "VK отдал аудио в формате AAC без контейнера M4A — этот формат не поддерживается",
            stage="download",
        )
    if fmt == "hls":
        return ".m4a"
    return ".mp3"


def _raise_if_cancelled(cancel: Optional[threading.Event]) -> None:
    if cancel is not None and cancel.is_set():
        raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")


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
        elif ext == ".m4a":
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
        env_music = os.environ.get("JEWELFLOW_MUSIC_VK", "").strip()
        self.music_dir = Path(env_music) if env_music else self.cache_dir
        env_covers = os.environ.get("JEWELFLOW_COVERS_DIR", "").strip()
        self.covers_dir = Path(env_covers) if env_covers else (self.data_dir / "covers")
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
        self._last_account_id: Optional[int] = None
        self._user_name = ""
        self._auth_message = ""
        self._session_expired = False
        self._auth_stopped = False
        self._auth_stop_message = ""
        self._auth_retry_until = 0.0
        self._auth_last_code = ""
        self._auth_epoch = 0
        self._auth_probe_lock = threading.Lock()
        self._covers: "OrderedDict[str, str]" = OrderedDict()
        self._cover_urls: "OrderedDict[str, str]" = OrderedDict()
        self._jobs: dict[str, dict[str, Any]] = {}
        self._cancel: dict[str, threading.Event] = {}
        self._download_workers: list[threading.Thread] = []
        self._active_temps: set[Path] = set()
        self._library_stores: dict[int, LibraryCache] = {}
        self._library_inflight: dict[tuple[Optional[int], int], dict[str, Any]] = {}
        self._library_inflight_lock = threading.Lock()
        self._library_sync_lock = threading.RLock()
        self._library_sync_generation = 0
        self._library_sync_thread: Optional[threading.Thread] = None
        self._library_sync_cancel: Optional[threading.Event] = None
        self._library_sync_resume_tail: Optional[tuple[Optional[int], int]] = None
        self._library_sync_state: dict[str, Any] = self._idle_sync_state()
        self._auto_sync_memory: dict[int, dict[str, Any]] = {}
        self._hydrate_saved_session()

    def _hydrate_saved_session(self) -> None:
        """Restore UI auth state from local DPAPI session without any network requests."""
        try:
            data = self.auth.load_session()
        except Exception:
            data = None
        if not data or not data.get("account_id"):
            return
        now = time.time()
        live = []
        for cookie in data.get("cookies") or []:
            value = str(cookie.get("value", ""))
            expires = float(cookie.get("expires", -1) or -1)
            if value and (expires <= 0 or expires > now):
                live.append(cookie)
        if not live:
            return
        account = int(data["account_id"])
        persisted = self._read_auto_sync_state(account)
        stopped = bool(persisted.get("auth_stopped"))
        stop_code = str(persisted.get("auth_stop_code") or persisted.get("last_code") or "")
        stop_message = str(persisted.get("auth_stop_message") or "")
        with self._lock:
            self._authenticated = True
            self._account_id = account
            self._last_account_id = account
            self._user_name = f"VK ID {account}"
            self._auth_message = stop_message if stopped else "Аккаунт VK подключён"
            self._session_expired = False
            self._auth_stopped = stopped
            self._auth_retry_until = 0.0
            self._auth_last_code = stop_code if stopped else ""
            self._auth_stop_message = stop_message if stopped else ""


    # --- авторизация ---
    def _auth_state(self) -> dict[str, Any]:
        with self._lock:
            now = time.monotonic()
            retry_after = max(0.0, self._auth_retry_until - now)
            return {
                "authenticated": self._authenticated,
                "account_id": self._account_id,
                "user": self._user_name,
                "message": self._auth_message,
                "busy": self._auth_checking or self._login_running,
                "session_expired": self._session_expired,
                "retry_after": round(retry_after, 3) if retry_after > 0 else 0.0,
                "stopped": self._auth_stopped,
                "last_code": self._auth_last_code,
                "stopped_message": self._auth_stop_message,
            }

    def status(self) -> dict[str, Any]:
        """Read-only auth state. Never performs network requests."""
        return self._auth_state()

    def _complete_auth_success(self, epoch: int, account: int, *,
                               save_session: bool = False,
                               probe_client: Optional[VKClient] = None) -> bool:
        """Единая фиксация успешной авторизации и смена аккаунта."""
        account = int(account)
        previous: Optional[int] = None
        with self._lock:
            if epoch != self._auth_epoch:
                return False
            previous = (self._account_id or self._last_account_id)
            self._auth_checked = True
            self._auth_checking = False
            self._authenticated = True
            self._account_id = account
            self._last_account_id = account
            self._user_name = f"VK ID {account}"
            self._auth_message = "Аккаунт VK подключён"
            self._session_expired = False
            self._auth_stopped = False
            self._auth_stop_message = ""
            self._auth_retry_until = 0.0
            self._auth_last_code = ""
            if probe_client is not None:
                self.client = probe_client
        try:
            state = self._read_auto_sync_state(account)
            if state.get("auth_stopped"):
                state.pop("auth_stopped", None)
                state.pop("auth_stop_code", None)
                state.pop("auth_stop_message", None)
                self._write_auto_sync_state(account, state)
        except Exception:
            pass
        if save_session:
            try:
                self.auth.save_session(self.auth.cookies(), account)
            except Exception:
                pass
        try:
            self._remember_library_account(account)
        except Exception:
            pass
        if previous and int(previous) != account:
            with self._library_sync_lock:
                self._library_sync_generation += 1
                if self._library_sync_cancel is not None:
                    self._library_sync_cancel.set()
                self._library_sync_resume_tail = None
                self._library_sync_state = self._idle_sync_state()
        return True

    def start_browser_login(self) -> dict[str, Any]:
        with self._lock:
            if self._login_running:
                return self._auth_state()
            self._auth_epoch += 1
            epoch = self._auth_epoch
            if self._login_cancel_event is not None:
                self._login_cancel_event.set()
            self._login_running = True
            self._auth_checking = False
            self._auth_stopped = False
            self._auth_stop_message = ""
            self._auth_retry_until = 0.0
            self._auth_last_code = ""
            self._auth_message = "Открываю окно входа VK..."
            event = threading.Event()
            self._login_cancel_event = event
            thread = threading.Thread(target=self._browser_login_worker, args=(event, epoch), daemon=True)
            self._login_thread = thread
            state = self._auth_state()
        thread.start()
        return state

    def cancel_browser_login(self) -> dict[str, Any]:
        with self._lock:
            if self._login_cancel_event is not None and self._login_running:
                self._login_cancel_event.set()
                self._auth_epoch += 1
                self._login_running = False
                self._auth_checking = False
                self._login_cancel_event = None
                self._login_thread = None
                self._auth_message = "Вход отменён"
            return self._auth_state()

    def _browser_login_worker(self, cancel_event: threading.Event, epoch: int) -> None:
        def progress(message: str) -> None:
            with self._lock:
                if self._auth_epoch != epoch:
                    return
                text = sanitize(str(message or "")).strip()
                if text:
                    self._auth_message = text

        def authenticate_callback(cookies: list[dict[str, Any]]) -> Optional[int]:
            probe = VKClient(self.auth, self.diag)
            try:
                account = probe.authenticate(cookies)
            except VKError:
                raise
            except Exception:
                return None
            finally:
                try:
                    probe.close()
                except Exception:
                    pass
            with self._lock:
                if self._auth_epoch != epoch or cancel_event.is_set():
                    return None
            return account

        try:
            result = self.auth.login(authenticate_callback, timeout=900, progress=progress,
                                     cancel_event=cancel_event)
            account = int(result.get("account_id") or 0)
            if not account:
                raise VKError("AUTH_FAILED", "Не удалось подтвердить вход VK", stage="auth")
            probe = VKClient(self.auth, self.diag)
            probe.account_id = account
            stale = cancel_event.is_set() or not self._complete_auth_success(
                epoch, account, probe_client=probe)
            if stale:
                try:
                    probe.close()
                except Exception:
                    pass
        except AuthCancelled as exc:
            with self._lock:
                if self._auth_epoch == epoch:
                    self._auth_checking = False
                    self._auth_message = sanitize(exc.message) or "Вход отменён"
        except VKError as exc:
            self._record_vk_error(exc, epoch=epoch)
            with self._lock:
                if self._auth_epoch == epoch:
                    self._auth_message = sanitize(exc.message) or "Не удалось войти в VK"
        except Exception as exc:
            with self._lock:
                if self._auth_epoch == epoch:
                    self._auth_checking = False
                    self._auth_message = sanitize(str(exc)) or "Не удалось войти в VK"
        finally:
            with self._lock:
                if self._login_thread is threading.current_thread():
                    self._login_running = False
                    self._auth_checking = False
                    self._login_cancel_event = None
                    self._login_thread = None

    def import_session(self, source_path: str | Path) -> dict[str, Any]:
        with self._lock:
            self._auth_epoch += 1
            epoch = self._auth_epoch
            if self._login_cancel_event is not None:
                self._login_cancel_event.set()
            self._login_running = False
            self._login_cancel_event = None
            self._login_thread = None
            self._auth_checking = True
            self._auth_checked = False
            self._auth_stopped = False
            self._auth_stop_message = ""
            self._auth_retry_until = 0.0
            self._auth_last_code = ""
        try:
            with self._lock:
                if self._auth_epoch != epoch:
                    raise VKError("AUTH_CANCELLED", "Импорт сессии VK отменён", stage="auth")
                self.auth.import_session(source_path)
                client = VKClient(self.auth, self.diag)
            account = client.authenticate()
            if not account:
                raise VKError(
                    "AUTH_FAILED",
                    "Не удалось войти в VK с этим файлом сессии. Проверьте файл и подключение к интернету.",
                    stage="auth",
                )
            if not self._complete_auth_success(epoch, account, save_session=True, probe_client=client):
                raise VKError("AUTH_CANCELLED", "Импорт сессии VK отменён", stage="auth")
            return self._auth_state()
        except VKError as exc:
            self._record_vk_error(exc, epoch=epoch)
            with self._lock:
                if self._auth_epoch == epoch:
                    self._auth_checking = False
                    if getattr(exc, "code", "") == "AUTH_FAILED":
                        self._authenticated = False
                        self._account_id = None
                        self._user_name = ""
                        self._session_expired = True
                        self._clear_client_auth()
                    self._auth_message = sanitize(exc.message) or "Не удалось подключить VK"
            raise
        except Exception as exc:
            message = sanitize(str(exc)) or "Не удалось подключить VK"
            with self._lock:
                if self._auth_epoch == epoch:
                    self._auth_checking = False
                    self._authenticated = False
                    self._account_id = None
                    self._user_name = ""
                    self._auth_message = message
            raise VKError("AUTH_FAILED", message, stage="auth") from exc

    def logout(self) -> dict[str, Any]:
        with self._lock:
            self._auth_epoch += 1
            if self._login_cancel_event is not None:
                self._login_cancel_event.set()
            self._login_running = False
            self._login_cancel_event = None
            self._login_thread = None
            try:
                self.auth.logout()
            finally:
                self.client = VKClient(self.auth, self.diag)
                self._auth_checked = True
                self._auth_checking = False
                self._authenticated = False
                self._account_id = None
                self._last_account_id = None
                self._user_name = ""
                self._auth_message = "Вы вышли из аккаунта VK"
                self._session_expired = False
                self._auth_stopped = False
                self._auth_stop_message = ""
                self._auth_retry_until = 0.0
                self._auth_last_code = ""
                self._cover_urls.clear()
            state = self._auth_state()
        try:
            self._library_active_account_path().unlink(missing_ok=True)
        except Exception:
            pass
        self.cancel_library_sync()
        self.cancel_all()
        return state

    def _clear_client_auth(self) -> None:
        client = getattr(self, "client", None)
        if client is not None:
            try:
                client.account_id = None
            except Exception:
                pass

    def _mark_expired(self, epoch: Optional[int] = None) -> None:
        with self._lock:
            if epoch is not None and epoch != self._auth_epoch:
                return
            if self._account_id or self._last_account_id:
                self._last_account_id = self._account_id or self._last_account_id
            self._auth_checked = True
            self._auth_checking = False
            self._authenticated = False
            self._account_id = None
            self._user_name = ""
            self._session_expired = True
            self._auth_stopped = False
            self._auth_retry_until = 0.0
            self._auth_last_code = ""
            self._auth_message = "Сессия VK истекла. Выберите файл сессии заново."
            self._clear_client_auth()

    def _record_vk_error(self, exc: VKError, epoch: Optional[int] = None) -> None:
        code = str(getattr(exc, "code", "") or "")
        http_status = getattr(exc, "http_status", None)
        details = getattr(exc, "details", {}) or {}
        message = sanitize(getattr(exc, "message", str(exc)))
        with self._lock:
            if epoch is not None and epoch != self._auth_epoch:
                return
            self._auth_checking = False
            auth_failure = (
                isinstance(exc, AuthRequired)
                or code in _AUTH_REQUIRED_CODES
                or (
                    http_status in (401, 403)
                    and code not in _ANTI_ABUSE_CODES
                    and code != "RATE_LIMITED"
                )
            )
            if auth_failure:
                if self._account_id or self._last_account_id:
                    self._last_account_id = self._account_id or self._last_account_id
                self._session_expired = True
                self._authenticated = False
                self._account_id = None
                self._user_name = ""
                self._auth_checked = True
                self._auth_retry_until = 0.0
                self._auth_last_code = ""
                self._auth_message = "Сессия VK истекла. Выберите файл сессии заново."
                self._clear_client_auth()
                return
            if code in _ANTI_ABUSE_CODES:
                self._auth_checked = True
                self._auth_stopped = True
                self._auth_last_code = code
                self._auth_stop_message = message or "VK ограничил автоматические запросы"
                self._auth_message = self._auth_stop_message
                return
            if code == "RATE_LIMITED":
                retry_after = 30.0
                try:
                    retry_after = max(1.0, float(details.get("retry_after", retry_after)))
                except Exception:
                    pass
                self._auth_message = message or "VK временно ограничил частоту запросов"
                if not details.get("cooldown"):
                    self._auth_retry_until = time.monotonic() + min(retry_after, 300.0)
                self._auth_last_code = code
                self._auth_checked = True
                return
            if code in _TRANSIENT_AUTH_CODES:
                self._auth_message = message or "Не удалось связаться с VK"
                if not details.get("cooldown"):
                    self._auth_retry_until = time.monotonic() + 15.0
                self._auth_last_code = code or "NETWORK_ERROR"
                self._auth_checked = True
                return
            self._auth_message = message or "Ошибка VK"

    def _ensure_authenticated(self) -> None:
        with self._lock:
            request_epoch = self._auth_epoch
        with self._auth_probe_lock:
            now = time.monotonic()
            with self._lock:
                if self._auth_epoch != request_epoch:
                    raise VKError("AUTH_CANCELLED", "Авторизация VK была изменена", stage="auth")
                if self._session_expired:
                    raise AuthRequired("Сессия VK истекла. Выберите файл сессии заново.")
                if self._auth_stopped:
                    raise VKError("VK_STOPPED", self._auth_stop_message or "Автоматические запросы к VK остановлены",
                                  stage="auth", retryable=False)
                if self._login_running:
                    raise VKError("AUTH_BUSY", "Вход VK уже выполняется", stage="auth", retryable=True)
                if now < self._auth_retry_until:
                    code = self._auth_last_code or "NETWORK_ERROR"
                    remaining = max(0.0, self._auth_retry_until - now)
                    raise VKError(code, self._auth_message or "Не удалось связаться с VK", stage="auth",
                                  retryable=True,
                                  details={"retry_after": round(remaining, 3), "cooldown": True})
                if self.client.account_id:
                    return
                if not self.auth.has_session():
                    self._auth_checked = True
                    self._auth_checking = False
                    self._authenticated = False
                    self._account_id = None
                    self._user_name = ""
                    self._session_expired = False
                    self._auth_message = "Файл сессии VK не выбран"
                    raise AuthRequired("Требуется авторизация VK: выберите файл сессии")
                self._auth_checking = True
                epoch = self._auth_epoch
                client = self.client
            account = None
            try:
                account = client.authenticate()
            except AuthRequired:
                account = None
            except VKError as exc:
                with self._lock:
                    if epoch == self._auth_epoch:
                        self._auth_checking = False
                self._record_vk_error(exc, epoch=epoch)
                raise
            except Exception as exc:
                err = VKError("NETWORK_ERROR", sanitize(str(exc)) or "Не удалось связаться с VK",
                              stage="auth", retryable=True)
                with self._lock:
                    if epoch == self._auth_epoch:
                        self._auth_checking = False
                self._record_vk_error(err, epoch=epoch)
                raise err from exc
            stale = False
            if account:
                client.account_id = account
                if not self._complete_auth_success(
                        epoch, account, save_session=True, probe_client=client):
                    stale = True
            else:
                with self._lock:
                    if epoch != self._auth_epoch:
                        stale = True
                    else:
                        self._auth_checking = False
                        self._auth_checked = True
                        self._authenticated = False
                        self._account_id = None
                        self._user_name = ""
                        self._session_expired = True
                        self._auth_message = "Сессия VK истекла. Выберите файл сессии заново."
            if stale:
                raise VKError("AUTH_CANCELLED", "Авторизация VK была изменена", stage="auth")
            if not account:
                raise AuthRequired("Сессия VK истекла. Выберите файл сессии заново.")

    # --- библиотека VK: локальный кэш, страницы, ручная синхронизация ---
    @staticmethod
    def _idle_sync_state() -> dict[str, Any]:
        return {
            "status": "idle",
            "running": False,
            "account_id": None,
            "next_offset": 0,
            "loaded_count": 0,
            "total": None,
            "complete": False,
            "pages_fetched": 0,
            "pages_skipped": 0,
            "message": "",
            "code": "",
            "retry_after": 0.0,
            "started_at": 0.0,
            "updated_at": 0.0,
            "already_running": False,
            "cancelling": False,
            "auth_required": False,
            "session_expired": False,
            "stopped": False,
            "needs_full_sync": False,
            "full": False,
            "auto": False,
            "skipped": False,
            "limit_reached": False,
            "changed": False,
        }

    def _library_active_account_path(self) -> Path:
        return self.data_dir / "library" / "active_account.txt"

    def _remember_library_account(self, account_id: int) -> None:
        if self._read_library_active_account() == int(account_id):
            return
        tmp: Optional[Path] = None
        try:
            path = self._library_active_account_path()
            path.parent.mkdir(parents=True, exist_ok=True)
            tmp = path.with_name(f"{path.name}.{os.getpid()}.{threading.get_ident()}.tmp")
            tmp.write_text(str(int(account_id)), encoding="utf-8")
            os.replace(tmp, path)
            tmp = None
        except Exception:
            if tmp is not None:
                try:
                    tmp.unlink(missing_ok=True)
                except Exception:
                    pass

    def _read_library_active_account(self) -> Optional[int]:
        try:
            raw = self._library_active_account_path().read_text(encoding="utf-8").strip()
            return int(raw) if raw else None
        except Exception:
            return None

    def _library_account_id(self) -> Optional[int]:
        """Аккаунт для локального кэша библиотеки. Без сети и без авторизации."""
        with self._lock:
            if self._account_id:
                return int(self._account_id)
            if self._last_account_id:
                return int(self._last_account_id)
        auth_account = getattr(self.auth, "_account_id", None)
        if auth_account:
            try:
                return int(auth_account)
            except (TypeError, ValueError):
                pass
        with self._lock:
            client_account = getattr(getattr(self, "client", None), "account_id", None)
        if client_account:
            try:
                return int(client_account)
            except (TypeError, ValueError):
                pass
        try:
            data = self.auth.load_session()
        except Exception:
            data = None
        if isinstance(data, dict) and data.get("account_id"):
            try:
                return int(data["account_id"])
            except (TypeError, ValueError):
                return None
        return self._read_library_active_account()

    def _library_store(self, account_id: int) -> LibraryCache:
        account_id = int(account_id)
        with self._lock:
            store = self._library_stores.get(account_id)
            if store is None:
                store = LibraryCache(self.data_dir, account_id)
                self._library_stores[account_id] = store
            return store

    def _auto_sync_state_path(self, account_id: int) -> Path:
        return self.data_dir / "library" / f"auto_sync_{int(account_id)}.json"

    def _read_auto_sync_state(self, account_id: int) -> dict[str, Any]:
        account_id = int(account_id)
        state: dict[str, Any] = {}
        try:
            data = json.loads(self._auto_sync_state_path(account_id).read_text(encoding="utf-8"))
            if isinstance(data, dict):
                state = dict(data)
        except Exception:
            pass
        memory = self._auto_sync_memory.get(account_id)
        if isinstance(memory, dict):
            def rank(item: dict[str, Any]) -> tuple[float, float]:
                try:
                    until = float(item.get("cooldown_until") or 0.0)
                except (TypeError, ValueError):
                    until = 0.0
                try:
                    last = float(item.get("last_auto_sync_at") or 0.0)
                except (TypeError, ValueError):
                    last = 0.0
                return until, last
            if not state or rank(memory) >= rank(state):
                state = dict(memory)
        if "cooldown_until" not in state:
            try:
                last = float(state.get("last_auto_sync_at") or 0.0)
            except (TypeError, ValueError):
                last = 0.0
            state["cooldown_until"] = (
                last + LIBRARY_AUTO_SYNC_COOLDOWN_SECONDS if last > 0.0 else 0.0
            )
            if last > 0.0 and "last_outcome" not in state:
                state["last_outcome"] = "done"
        return state

    def _write_auto_sync_state(self, account_id: int, state: dict[str, Any]) -> bool:
        account_id = int(account_id)
        record = dict(state)
        record["account_id"] = account_id
        self._auto_sync_memory[account_id] = dict(record)
        path = self._auto_sync_state_path(account_id)
        tmp: Optional[Path] = None
        try:
            path.parent.mkdir(parents=True, exist_ok=True)
            tmp = path.with_name(f"{path.name}.{os.getpid()}.{threading.get_ident()}.tmp")
            tmp.write_text(json.dumps(record, ensure_ascii=False), encoding="utf-8")
            os.replace(tmp, path)
            tmp = None
            return True
        except Exception:
            if tmp is not None:
                try:
                    tmp.unlink(missing_ok=True)
                except OSError:
                    pass
            return False

    @staticmethod
    def _auto_sync_transient_cooldown(failure_count: int) -> float:
        count = max(1, int(failure_count))
        value = (LIBRARY_AUTO_SYNC_TRANSIENT_BASE_SECONDS +
                 LIBRARY_AUTO_SYNC_TRANSIENT_STEP_SECONDS * (count - 1))
        return min(LIBRARY_AUTO_SYNC_TRANSIENT_MAX_SECONDS, value)

    def _record_auto_sync_outcome(self, account_id: Optional[int], status: str,
                                  fields: dict[str, Any]) -> None:
        if account_id is None:
            return
        code = str(fields.get("code") or "").strip()
        now = time.time()
        previous = self._read_auto_sync_state(int(account_id))
        previous_until = float(previous.get("cooldown_until") or 0.0)
        if status == "done":
            cooldown = LIBRARY_AUTO_SYNC_COOLDOWN_SECONDS
            self._write_auto_sync_state(int(account_id), {
                "account_id": int(account_id),
                "last_auto_sync_at": now,
                "cooldown_until": now + cooldown,
                "last_outcome": "done",
                "last_code": "",
                "failure_count": 0,
                "retry_after": cooldown,
            })
            return
        if status == "cancelled":
            return
        if status != "error":
            return
        if code == "RATE_LIMITED":
            try:
                retry_after = max(0.0, float(fields.get("retry_after") or 0.0))
            except (TypeError, ValueError):
                retry_after = 0.0
            cooldown_until = max(previous_until, now + retry_after)
            self._write_auto_sync_state(int(account_id), {
                "account_id": int(account_id),
                "last_auto_sync_at": float(previous.get("last_auto_sync_at") or 0.0),
                "cooldown_until": cooldown_until,
                "last_outcome": "rate_limited",
                "last_code": code,
                "failure_count": 0,
                "retry_after": retry_after,
            })
            return
        if code in _TRANSIENT_AUTH_CODES:
            try:
                failures = int(previous.get("failure_count") or 0) + 1
            except (TypeError, ValueError):
                failures = 1
            backoff = self._auto_sync_transient_cooldown(failures)
            cooldown_until = max(previous_until, now + backoff)
            self._write_auto_sync_state(int(account_id), {
                "account_id": int(account_id),
                "last_auto_sync_at": float(previous.get("last_auto_sync_at") or 0.0),
                "cooldown_until": cooldown_until,
                "last_outcome": "transient_error",
                "last_code": code,
                "failure_count": failures,
                "retry_after": backoff,
            })
            return
        if code in _AUTH_REQUIRED_CODES or code in _ANTI_ABUSE_CODES or code == "VK_STOPPED":
            is_stopped = code in _ANTI_ABUSE_CODES or code == "VK_STOPPED"
            record = {
                "account_id": int(account_id),
                "last_auto_sync_at": float(previous.get("last_auto_sync_at") or 0.0),
                "cooldown_until": previous_until if previous_until > now else 0.0,
                "last_outcome": code or "auth_required",
                "last_code": code,
                "failure_count": 0,
                "retry_after": 0.0,
            }
            if is_stopped:
                record.update({
                    "auth_stopped": True,
                    "auth_stop_code": code,
                    "auth_stop_message": str(fields.get("message") or ""),
                })
            self._write_auto_sync_state(int(account_id), record)

    @staticmethod
    def _has_reliable_overlap(cached_keys: set[str], best_run: int) -> bool:
        if not cached_keys:
            return False
        needed = min(LIBRARY_AUTO_SYNC_OVERLAP_RUN, len(cached_keys))
        return best_run >= max(1, needed)

    def _library_cover_file_cached(self, raw_id: str) -> bool:
        raw = _span_key(str(raw_id or ""))
        if not raw:
            return False
        try:
            target = self.covers_dir / f"vk_cover_{raw}.jpg"
            return target.is_file() and target.stat().st_size > 100
        except OSError:
            return False

    def library_cached_cover_url(self, track_id: str) -> str:
        """URL обложки из локального кэша библиотеки (без сети/авторизации)."""
        raw = _span_key(str(track_id or ""))
        if not raw:
            return ""
        try:
            account_id = self._library_account_id()
            if account_id is None:
                return ""
            url = self._library_store(account_id).cover_url(raw)
            return url if url and _is_trusted_host(url, COVER_HOST_ROOTS) else ""
        except Exception:
            return ""

    def _library_item(self, entry: dict[str, Any]) -> dict[str, Any]:
        raw_id = str(entry.get("id") or "")
        if raw_id.startswith("vk_"):
            raw_id = raw_id[3:]
        try:
            duration = int(entry.get("duration") or 0)
        except (TypeError, ValueError):
            duration = 0
        cover_url = entry.get("cover_url")
        has_thumb = self._library_cover_file_cached(raw_id) or (
            isinstance(cover_url, str) and _is_trusted_host(cover_url, COVER_HOST_ROOTS)
        )
        return {
            "id": "vk_" + raw_id,
            "title": entry.get("title") or "Без названия",
            "artist": entry.get("artist") or "Неизвестный исполнитель",
            "album": entry.get("album") or "",
            "duration": duration,
            "has_thumbnail": bool(has_thumb),
        }

    def _library_page_payload(
        self,
        account_id: Optional[int],
        store: Optional[LibraryCache],
        offset: int,
        limit: int,
        entries: list[dict[str, Any]],
        *,
        source: str,
    ) -> dict[str, Any]:
        items = [self._library_item(entry) for entry in entries]
        if store is not None:
            snap = store.snapshot()
            has_more = store.has_more(offset, len(items))
        else:
            snap = {
                "page_size": LIBRARY_PAGE_SIZE,
                "loaded_count": 0,
                "total": None,
                "complete": False,
                "next_offset": 0,
                "updated_at": 0.0,
            }
            has_more = False
        return {
            "status": "ok",
            "items": items,
            "tracks": items,
            "offset": offset,
            "limit": limit,
            "total": snap.get("total"),
            "loaded_count": int(snap.get("loaded_count") or 0),
            "has_more": bool(has_more),
            "complete": bool(snap.get("complete")),
            "source": source,
            "account_id": account_id,
            "page_size": int(snap.get("page_size") or LIBRARY_PAGE_SIZE),
            "next_offset": offset + len(items) if has_more else None,
            "updated_at": float(snap.get("updated_at") or 0.0),
        }

    def _call_client_my_tracks(self, limit: int, offset: int,
                               cancel_event: Optional[threading.Event] = None):
        fn = self.client.my_tracks
        try:
            parameters = inspect.signature(fn).parameters
        except (TypeError, ValueError):
            parameters = {}
        if "cancel_event" in parameters:
            return fn(limit=limit, offset=offset, cancel_event=cancel_event)
        return fn(limit=limit, offset=offset)

    def _fetch_library_page_network_data(
        self,
        account_id: Optional[int],
        offset: int,
        fetch_limit: int,
        cancel_event: Optional[threading.Event],
        epoch: int,
    ) -> tuple[int, list[Any], bool]:
        if cancel_event is not None and cancel_event.is_set():
            raise VKError("CANCELLED", "Запрос отменён", stage="library", retryable=False)
        self._ensure_authenticated()
        try:
            result = self._call_client_my_tracks(fetch_limit, offset, cancel_event)
        except AuthRequired:
            self._mark_expired(epoch=epoch)
            raise
        except VKError as exc:
            if getattr(exc, "code", "") not in ("CANCELLED", "AUTH_CANCELLED"):
                self._record_vk_error(exc, epoch=epoch)
            raise
        except Exception as exc:
            err = VKError("NETWORK_ERROR", sanitize(str(exc)) or "Не удалось связаться с VK",
                          stage="library", retryable=True)
            self._record_vk_error(err, epoch=epoch)
            raise err from exc
        with self._lock:
            if epoch != self._auth_epoch:
                raise VKError("AUTH_CANCELLED", "Авторизация VK была изменена", stage="library")
        tracks = list(getattr(result, "tracks", []) or [])
        for track in tracks:
            if hasattr(track, "cover_url"):
                self._remember_cover(track)
        resolved = self._library_account_id()
        if account_id is None:
            account_id = resolved
        elif resolved is not None and int(resolved) != int(account_id):
            raise VKError("AUTH_CANCELLED", "Авторизация VK была изменена", stage="library")
        if account_id is None:
            raise AuthRequired("Требуется авторизация VK: выберите файл сессии")
        next_offset = getattr(result, "next_offset", None)
        terminal = next_offset is None or len(tracks) < fetch_limit
        return int(account_id), tracks, bool(terminal)

    def _fetch_library_page_network(
        self,
        account_id: Optional[int],
        offset: int,
        fetch_limit: int,
        cancel_event: Optional[threading.Event],
        epoch: int,
    ) -> Optional[int]:
        resolved, tracks, terminal = self._fetch_library_page_network_data(
            account_id, offset, fetch_limit, cancel_event, epoch)
        store = self._library_store(resolved)
        if store.insert_page(offset, tracks, terminal=terminal) is False:
            raise VKError("CACHE_WRITE_FAILED", "Не удалось сохранить кэш библиотеки VK",
                          stage="library", retryable=False)
        self._remember_library_account(resolved)
        return resolved

    def _ensure_page_cached(
        self,
        account_id: Optional[int],
        offset: int,
        cancel_event: Optional[threading.Event] = None,
    ) -> bool:
        key = (int(account_id) if account_id is not None else None, int(offset))
        while True:
            with self._library_inflight_lock:
                entry = self._library_inflight.get(key)
                if entry is None:
                    entry = {"event": threading.Event(), "error": None}
                    self._library_inflight[key] = entry
                    owner = True
                else:
                    owner = False
            if owner:
                break
            event = entry["event"]
            while not event.wait(0.05):
                if cancel_event is not None and cancel_event.is_set():
                    raise VKError("CANCELLED", "Запрос отменён", stage="library", retryable=False)
            if cancel_event is not None and cancel_event.is_set():
                raise VKError("CANCELLED", "Запрос отменён", stage="library", retryable=False)
            err = entry.get("error")
            if err is not None:
                if getattr(err, "code", "") == "CANCELLED" and not (
                    cancel_event is not None and cancel_event.is_set()
                ):
                    continue
                raise err
            return False
        try:
            with self._lock:
                epoch = self._auth_epoch
            self._fetch_library_page_network(
                account_id, int(offset), LIBRARY_PAGE_SIZE, cancel_event, epoch)
        except BaseException as exc:
            entry["error"] = exc
            raise
        finally:
            with self._library_inflight_lock:
                if self._library_inflight.get(key) is entry:
                    self._library_inflight.pop(key, None)
            entry["event"].set()
        return True

    def library_page(self, offset: int = 0, limit: int = 50, *, fetch: bool = True,
                     cancel_event: Optional[threading.Event] = None) -> dict[str, Any]:
        """Срез библиотеки VK: сначала локальный кэш, затем одна страница VK."""
        try:
            offset = int(offset)
        except (TypeError, ValueError):
            offset = 0
        try:
            limit = int(limit)
        except (TypeError, ValueError):
            limit = 50
        offset = max(0, offset)
        limit = max(1, min(limit, LIBRARY_PAGE_SIZE))
        account_id = self._library_account_id()
        entries: list[dict[str, Any]] = []
        covered = False
        if account_id is not None:
            store = self._library_store(account_id)
            entries, covered = store.slice(offset, limit)
            if covered:
                return self._library_page_payload(
                    account_id, store, offset, limit, entries, source="cache")
        if not fetch:
            store = self._library_store(account_id) if account_id is not None else None
            payload = self._library_page_payload(
                account_id, store, offset, limit, entries if store is not None else [], source="cache")
            payload["cache_miss"] = True
            return payload
        self._ensure_page_cached(account_id, offset, cancel_event)
        resolved = self._library_account_id() or account_id
        if resolved is None:
            raise AuthRequired("Требуется авторизация VK: выберите файл сессии")
        store = self._library_store(resolved)
        entries, covered = store.slice(offset, limit)
        return self._library_page_payload(
            resolved, store, offset, limit, entries, source="network")

    def library_cache_snapshot(self) -> dict[str, Any]:
        """Полный локальный снимок кэша библиотеки одним ответом, без сети."""
        account_id = self._library_account_id()
        if account_id is None:
            return {
                "status": "ok",
                "items": [],
                "tracks": [],
                "account_id": None,
                "loaded_count": 0,
                "total": None,
                "complete": False,
                "needs_full_sync": False,
                "cache_miss": True,
                "source": "cache",
            }
        store = self._library_store(account_id)
        if not store.exists():
            return {
                "status": "ok",
                "items": [],
                "tracks": [],
                "account_id": account_id,
                "loaded_count": 0,
                "total": None,
                "complete": False,
                "needs_full_sync": False,
                "cache_miss": True,
                "source": "cache",
            }
        entries = store.all_entries()
        snap = store.snapshot()
        items = [self._library_item(entry) for entry in entries]
        return {
            "status": "ok",
            "items": items,
            "tracks": items,
            "account_id": account_id,
            "loaded_count": int(snap.get("loaded_count") or len(items)),
            "total": snap.get("total"),
            "complete": bool(snap.get("complete")),
            "needs_full_sync": bool(snap.get("needs_full_sync")),
            "next_offset": int(snap.get("next_offset") or 0),
            "end_bound": snap.get("end_bound"),
            "updated_at": float(snap.get("updated_at") or 0.0),
            "cache_miss": False,
            "source": "cache",
        }

    def library_status(self) -> dict[str, Any]:
        """Локальное состояние кэша библиотеки и синхронизации. Без сети."""
        account_id = self._library_account_id()
        if account_id is not None:
            store = self._library_store(account_id)
            snap = store.snapshot()
            has_cache = store.exists()
        else:
            snap = {
                "account_id": None,
                "page_size": LIBRARY_PAGE_SIZE,
                "loaded_count": 0,
                "total": None,
                "complete": False,
                "next_offset": 0,
                "updated_at": 0.0,
            }
            has_cache = False
        with self._library_sync_lock:
            sync = dict(self._library_sync_state)
        return {
            **snap,
            "has_cache": has_cache,
            "sync": sync,
            "syncing": bool(sync.get("running")),
            "stopped": bool(self._auth_stopped),
            "last_code": self._auth_last_code,
            "stopped_message": self._auth_stop_message,
        }

    def _sync_update(self, gen: int, **fields: Any) -> bool:
        with self._library_sync_lock:
            if gen != self._library_sync_generation:
                return False
            self._library_sync_state.update(fields)
            if self._library_sync_state.get("status") != "running":
                self._library_sync_state["running"] = False
            self._library_sync_state["updated_at"] = time.time()
            return True

    def _finish_sync(self, gen: int, status: str, **fields: Any) -> bool:
        fields["status"] = status
        fields["running"] = False
        if status == "cancelled":
            fields.setdefault("code", "CANCELLED")
            fields.setdefault("message", "Синхронизация остановлена")
        elif status == "done":
            fields.setdefault("code", "")
            fields.setdefault("message", "")
            fields.setdefault("retry_after", 0.0)
        with self._library_sync_lock:
            if gen != self._library_sync_generation:
                return False
            if status == "done":
                self._library_sync_resume_tail = None
            self._library_sync_state.update(fields)
            self._library_sync_state["running"] = False
            self._library_sync_state["cancelling"] = False
            now = time.time()
            self._library_sync_state["updated_at"] = now
            outcome_account = fields.get("account_id")
            if not outcome_account:
                outcome_account = self._library_sync_state.get("account_id")
            if not outcome_account:
                outcome_account = self._library_account_id()
            self._record_auto_sync_outcome(outcome_account, status, dict(fields))
            return True

    def start_library_sync(self, full: bool = False, auto: bool = False) -> dict[str, Any]:
        """Запускает фоновую синхронизацию библиотеки VK (single-flight).

        full=True — безопасная ручная полная сверка: старый кэш не меняется до
        успешного чтения всех страниц. auto=True — автоматическая проверка новых
        треков без полной сверки, с cooldown и безопасным лимитом страниц.
        """
        auto = bool(auto)
        full = bool(full) and not auto
        account_id = self._library_account_id()
        with self._lock:
            epoch = self._auth_epoch
            auth_stopped = bool(self._auth_stopped)
            auth_stopped_code = str(self._auth_last_code or "")
            auth_retry_remaining = max(0.0, self._auth_retry_until - time.monotonic())
            auth_confirmed = bool(
                self._authenticated and self._account_id is not None
                and not self._session_expired and not self._auth_stopped)
        if auto:
            if not auth_confirmed or account_id is None:
                state = self._idle_sync_state()
                if auth_stopped:
                    code = auth_stopped_code or "VK_STOPPED"
                    message = self._auth_stop_message or "Автоматические запросы к VK остановлены"
                else:
                    code = "AUTH_REQUIRED"
                    message = "Требуется авторизация VK"
                state.update({
                    "status": "skipped",
                    "running": False,
                    "auto": True,
                    "skipped": True,
                    "code": code,
                    "message": message,
                    "account_id": account_id,
                    "updated_at": time.time(),
                })
                return state
        with self._library_sync_lock:
            thread = self._library_sync_thread
            if thread is not None and thread.is_alive():
                state = dict(self._library_sync_state)
                state["already_running"] = True
                return state
            if auto:
                store = self._library_store(account_id)
                snap = store.snapshot()
                snap_fields = {
                    "account_id": account_id,
                    "next_offset": int(snap.get("next_offset") or 0),
                    "loaded_count": int(snap.get("loaded_count") or 0),
                    "total": snap.get("total"),
                    "complete": bool(snap.get("complete")),
                    "needs_full_sync": bool(snap.get("needs_full_sync")),
                }
                if snap.get("needs_full_sync"):
                    state = self._idle_sync_state()
                    state.update(snap_fields)
                    state.update({
                        "status": "error",
                        "running": False,
                        "auto": True,
                        "code": "FULL_SYNC_REQUIRED",
                        "message": "Требуется ручная полная сверка библиотеки VK",
                        "needs_full_sync": True,
                        "updated_at": time.time(),
                    })
                    self._library_sync_state = state
                    return dict(state)
                if not store.exists() or int(snap.get("loaded_count") or 0) <= 0:
                    state = self._idle_sync_state()
                    state.update(snap_fields)
                    state.update({
                        "status": "error",
                        "running": False,
                        "auto": True,
                        "code": "FULL_SYNC_REQUIRED",
                        "message": "Нет сохранённой библиотеки VK для безопасной проверки — запустите полную сверку",
                        "needs_full_sync": True,
                        "updated_at": time.time(),
                    })
                    self._library_sync_state = state
                    return dict(state)
                now = time.time()
                auto_state = self._read_auto_sync_state(account_id)
                if auto_state.get("auth_stopped"):
                    stop_code = str(auto_state.get("auth_stop_code") or auto_state.get("last_code") or "VK_STOPPED")
                    stop_message = str(auto_state.get("auth_stop_message") or "Автоматические запросы к VK остановлены")
                    with self._lock:
                        self._auth_stopped = True
                        self._auth_last_code = stop_code
                        self._auth_stop_message = stop_message
                        self._auth_message = stop_message
                    state = self._idle_sync_state()
                    state.update(snap_fields)
                    state.update({
                        "status": "skipped",
                        "running": False,
                        "auto": True,
                        "skipped": True,
                        "stopped": True,
                        "code": stop_code,
                        "message": stop_message,
                        "updated_at": now,
                    })
                    self._library_sync_state = state
                    return dict(state)
                try:
                    cooldown_until = float(auto_state.get("cooldown_until") or 0.0)
                except (TypeError, ValueError):
                    cooldown_until = 0.0
                remaining = max(cooldown_until - now, auth_retry_remaining)
                if remaining > 0.0:
                    state = self._idle_sync_state()
                    state.update(snap_fields)
                    state.update({
                        "status": "skipped",
                        "running": False,
                        "auto": True,
                        "skipped": True,
                        "code": "COOLDOWN",
                        "retry_after": round(remaining, 3),
                        "updated_at": now,
                    })
                    self._library_sync_state = state
                    return dict(state)
            if self._library_sync_cancel is not None:
                self._library_sync_cancel.set()
            self._library_sync_generation += 1
            gen = self._library_sync_generation
            cancel = threading.Event()
            self._library_sync_cancel = cancel
            snap: Optional[dict[str, Any]] = None
            if account_id is not None:
                try:
                    snap = self._library_store(account_id).snapshot()
                except Exception:
                    snap = None
            state = self._idle_sync_state()
            state.update({
                "status": "running",
                "running": True,
                "account_id": account_id,
                "next_offset": int(snap["next_offset"]) if snap else 0,
                "loaded_count": int(snap["loaded_count"]) if snap else 0,
                "total": snap.get("total") if snap else None,
                "complete": (bool(snap.get("complete")) and not full) if snap else False,
                "needs_full_sync": bool(snap.get("needs_full_sync")) if snap else False,
                "full": bool(full),
                "auto": auto,
                "started_at": time.time(),
                "updated_at": time.time(),
            })
            self._library_sync_state = state
            thread = threading.Thread(
                target=self._library_sync_worker,
                args=(cancel, gen, epoch, bool(full), auto), daemon=True)
            self._library_sync_thread = thread
            snapshot = dict(state)
        thread.start()
        return snapshot

    def library_sync_status(self) -> dict[str, Any]:
        with self._library_sync_lock:
            state = dict(self._library_sync_state)
        if state.get("status") == "idle":
            account_id = self._library_account_id()
            if account_id is not None:
                try:
                    snap = self._library_store(account_id).snapshot()
                    state.update(
                        account_id=account_id,
                        next_offset=int(snap.get("next_offset") or 0),
                        loaded_count=int(snap.get("loaded_count") or 0),
                        total=snap.get("total"),
                        complete=bool(snap.get("complete")),
                        needs_full_sync=bool(snap.get("needs_full_sync")),
                    )
                except Exception:
                    pass
        return state

    def cancel_library_sync(self) -> dict[str, Any]:
        with self._library_sync_lock:
            event = self._library_sync_cancel
            if event is not None:
                event.set()
            state = dict(self._library_sync_state)
            if state.get("running"):
                state["cancelling"] = True
                state["message"] = state.get("message") or "Останавливаю синхронизацию..."
            return state

    def _handle_library_sync_fetch_error(
        self,
        gen: int,
        exc: Exception,
        *,
        cursor: int,
        pages_fetched: int,
        pages_skipped: int,
        retries: int,
        cancel_event: threading.Event,
    ) -> tuple[bool, int]:
        counts = {
            "pages_fetched": pages_fetched,
            "pages_skipped": pages_skipped,
        }
        if isinstance(exc, AuthRequired):
            info = self.status()
            self._finish_sync(
                gen, "error", code="AUTH_REQUIRED",
                message=sanitize(getattr(exc, "message", str(exc))) or "Требуется авторизация VK",
                auth_required=True, session_expired=bool(info.get("session_expired")),
                retry_after=0.0, next_offset=cursor, **counts)
            return False, retries
        if isinstance(exc, VKError):
            code = str(getattr(exc, "code", "") or "VK_ERROR")
            message = sanitize(getattr(exc, "message", str(exc)) or "Ошибка VK")
            if code == "CANCELLED":
                self._finish_sync(gen, "cancelled", code="CANCELLED",
                                  message="Синхронизация остановлена",
                                  next_offset=cursor, **counts)
                return False, retries
            if code == "AUTH_CANCELLED":
                self._finish_sync(gen, "cancelled", code="AUTH_CANCELLED",
                                  message=message or "Авторизация VK была изменена",
                                  next_offset=cursor, **counts)
                return False, retries
            if code in _AUTH_REQUIRED_CODES:
                info = self.status()
                self._finish_sync(
                    gen, "error", code=code, message=message,
                    auth_required=True,
                    session_expired=bool(info.get("session_expired")) or code in _AUTH_REQUIRED_CODES,
                    retry_after=0.0, next_offset=cursor, **counts)
                return False, retries
            if code == "VK_STOPPED":
                info = self.status()
                self._finish_sync(
                    gen, "error", code=str(info.get("last_code") or "VK_STOPPED"),
                    message=sanitize(str(info.get("stopped_message") or message)),
                    stopped=True, retry_after=0.0, next_offset=cursor, **counts)
                return False, retries
            if code == "RATE_LIMITED":
                details = getattr(exc, "details", {}) or {}
                try:
                    retry_after = float(details.get("retry_after", 0.0) or 0.0)
                except (TypeError, ValueError):
                    retry_after = 0.0
                info = self.status()
                try:
                    retry_after = max(
                        retry_after, float(info.get("retry_after", 0.0) or 0.0))
                except (TypeError, ValueError):
                    pass
                retry_after = max(0.0, retry_after)
                if (retry_after > LIBRARY_SYNC_MAX_RETRY_WAIT
                        or retries >= LIBRARY_SYNC_MAX_RETRIES):
                    self._finish_sync(
                        gen, "error", code="RATE_LIMITED", message=message,
                        retry_after=round(retry_after, 3), next_offset=cursor, **counts)
                    return False, retries
                retries += 1
                self._sync_update(
                    gen, status="running", running=True, code="RATE_LIMITED",
                    message=message, retry_after=round(retry_after, 3),
                    next_offset=cursor, **counts)
                if retry_after > 0 and cancel_event.wait(retry_after):
                    self._finish_sync(gen, "cancelled", code="CANCELLED",
                                      message="Синхронизация остановлена",
                                      next_offset=cursor, **counts)
                    return False, retries
                return True, retries
            if code in _ANTI_ABUSE_CODES:
                info = self.status()
                self._finish_sync(
                    gen, "error", code=code, message=message,
                    stopped=bool(info.get("stopped")),
                    retry_after=0.0, next_offset=cursor, **counts)
                return False, retries
            if code in _TRANSIENT_AUTH_CODES:
                info = self.status()
                try:
                    retry_after = float(info.get("retry_after", 0.0) or 0.0)
                except (TypeError, ValueError):
                    retry_after = 0.0
                self._finish_sync(
                    gen, "error", code=code, message=message,
                    retry_after=round(retry_after, 3), next_offset=cursor,
                    auth_required=False, session_expired=False, **counts)
                return False, retries
            self._finish_sync(gen, "error", code=code, message=message,
                              retry_after=0.0, next_offset=cursor, **counts)
            return False, retries
        self._finish_sync(
            gen, "error", code="VK_ERROR",
            message=sanitize(str(exc)) or "Не удалось синхронизировать библиотеку VK",
            retry_after=0.0, next_offset=cursor, **counts)
        return False, retries

    def _run_full_library_reconcile(
        self,
        cancel_event: threading.Event,
        gen: int,
        epoch: int,
        account_id: Optional[int],
        old_snap: Optional[dict[str, Any]],
    ) -> None:
        old = old_snap or {}
        old_next = int(old.get("next_offset") or 0)
        old_loaded = int(old.get("loaded_count") or 0)
        old_total = old.get("total")
        old_needs = bool(old.get("needs_full_sync"))
        pages_fetched = 0
        retries = 0
        entries: list[Any] = []
        cursor = 0

        def _cancelled(code: str = "CANCELLED", message: str = "Синхронизация остановлена") -> None:
            self._finish_sync(
                gen, "cancelled", code=code, message=message,
                account_id=account_id, next_offset=old_next,
                loaded_count=old_loaded, total=old_total, complete=False,
                needs_full_sync=old_needs, pages_fetched=pages_fetched,
                pages_skipped=0)

        while True:
            if cancel_event.is_set():
                _cancelled()
                return
            with self._lock:
                if epoch != self._auth_epoch:
                    _cancelled("AUTH_CANCELLED", "Авторизация VK была изменена")
                    return
                fetch_epoch = self._auth_epoch
            try:
                resolved, page_tracks, page_terminal = (
                    self._fetch_library_page_network_data(
                        account_id, cursor, LIBRARY_PAGE_SIZE,
                        cancel_event, fetch_epoch))
            except AuthRequired as exc:
                self._handle_library_sync_fetch_error(
                    gen, exc, cursor=old_next, pages_fetched=pages_fetched,
                    pages_skipped=0, retries=retries, cancel_event=cancel_event)
                return
            except VKError as exc:
                retry, retries = self._handle_library_sync_fetch_error(
                    gen, exc, cursor=old_next, pages_fetched=pages_fetched,
                    pages_skipped=0, retries=retries, cancel_event=cancel_event)
                if not retry:
                    return
                continue
            except Exception as exc:
                self._handle_library_sync_fetch_error(
                    gen, exc, cursor=old_next, pages_fetched=pages_fetched,
                    pages_skipped=0, retries=retries, cancel_event=cancel_event)
                return
            retries = 0
            account_id = resolved
            self._remember_library_account(account_id)
            pages_fetched += 1
            entries.extend(page_tracks)
            if cancel_event.is_set():
                _cancelled()
                return
            with self._lock:
                if epoch != self._auth_epoch:
                    _cancelled("AUTH_CANCELLED", "Авторизация VK была изменена")
                    return
            if page_terminal or len(page_tracks) < LIBRARY_PAGE_SIZE:
                break
            if pages_fetched >= LIBRARY_SYNC_HEAD_MAX_PAGES:
                self._finish_sync(
                    gen, "error", code="VK_ERROR",
                    message="Слишком большая библиотека VK для полной сверки",
                    account_id=account_id, next_offset=old_next,
                    loaded_count=old_loaded, total=old_total, complete=False,
                    needs_full_sync=old_needs, retry_after=0.0,
                    pages_fetched=pages_fetched, pages_skipped=0)
                return
            cursor += len(page_tracks)

        store = self._library_store(account_id)
        try:
            full_summary = store.apply_incremental(entries, terminal=True)
        except Exception as exc:
            self._finish_sync(
                gen, "error", code="VK_ERROR",
                message=sanitize(str(exc)) or "Не удалось обновить кэш библиотеки VK",
                account_id=account_id, next_offset=old_next,
                loaded_count=old_loaded, total=old_total, complete=False,
                needs_full_sync=old_needs, retry_after=0.0,
                pages_fetched=pages_fetched, pages_skipped=0)
            return
        if full_summary.get("save_failed"):
            self._finish_sync(
                gen, "error", code="CACHE_WRITE_FAILED",
                message="Не удалось сохранить кэш библиотеки VK",
                account_id=account_id, next_offset=old_next,
                loaded_count=old_loaded, total=old_total, complete=False,
                needs_full_sync=old_needs, retry_after=0.0,
                pages_fetched=pages_fetched, pages_skipped=0)
            return
        snap2 = store.snapshot()
        self._finish_sync(
            gen, "done", account_id=account_id,
            next_offset=int(snap2["next_offset"]),
            loaded_count=int(snap2["loaded_count"]),
            total=snap2.get("total"), complete=bool(snap2.get("complete")),
            needs_full_sync=False, full=True, changed=True,
            pages_fetched=pages_fetched, pages_skipped=0,
            message="", code="", retry_after=0.0,
            auth_required=False, session_expired=False, stopped=False)

    def _library_sync_worker(self, cancel_event: threading.Event, gen: int, epoch: int,
                             full: bool = False, auto: bool = False) -> None:
        account_id = self._library_account_id()
        pages_fetched = 0
        pages_skipped = 0
        retries = 0
        changed = False
        try:
            # Incremental scan of the head for an already populated cache.
            snap: Optional[dict[str, Any]] = None
            if account_id is not None:
                try:
                    snap = self._library_store(account_id).snapshot()
                except Exception:
                    snap = None
            if full:
                self._run_full_library_reconcile(
                    cancel_event, gen, epoch, account_id, snap)
                return
            if snap is not None and snap.get("needs_full_sync"):
                self._finish_sync(
                    gen, "error", code="FULL_SYNC_REQUIRED",
                    message="Изменения библиотеки VK нельзя подтвердить по первой странице — запустите полную сверку",
                    account_id=account_id,
                    next_offset=int(snap["next_offset"]),
                    loaded_count=int(snap["loaded_count"]),
                    total=snap.get("total"),
                    complete=False,
                    needs_full_sync=True,
                    auth_required=False, session_expired=False, stopped=False,
                    retry_after=0.0,
                    pages_fetched=0, pages_skipped=0)
                return
            with self._library_sync_lock:
                resume_marker = self._library_sync_resume_tail
            marker = (account_id, epoch)
            if resume_marker is not None and resume_marker != marker:
                with self._library_sync_lock:
                    self._library_sync_resume_tail = None
                resume_marker = None
            resume_tail = (
                resume_marker == marker
                and snap is not None
                and not bool(snap.get("complete"))
            )
            if resume_marker is not None and not resume_tail:
                with self._library_sync_lock:
                    self._library_sync_resume_tail = None
                resume_marker = None
            head_mode = snap is not None and (int(snap.get("loaded_count") or 0) > 0
                                              or bool(snap.get("complete")))
            if resume_tail and not auto:
                head_mode = False
            if auto:
                resume_tail = False
                if not head_mode:
                    self._finish_sync(
                        gen, "error", code="FULL_SYNC_REQUIRED",
                        message="Нет сохранённой библиотеки VK для безопасной проверки — запустите полную сверку",
                        account_id=account_id,
                        next_offset=int(snap["next_offset"]) if snap else 0,
                        loaded_count=int(snap["loaded_count"]) if snap else 0,
                        total=snap.get("total") if snap else None,
                        complete=False, needs_full_sync=True,
                        retry_after=0.0, pages_fetched=0, pages_skipped=0)
                    return
            full_sequential_mode = False
            if not head_mode and (snap is None or (
                    int(snap.get("loaded_count") or 0) == 0
                    and not bool(snap.get("complete")))):
                full_sequential_mode = True
                if account_id is not None:
                    with self._library_sync_lock:
                        self._library_sync_resume_tail = marker
            if head_mode:
                store = self._library_store(account_id)
                cached_keys = {
                    _span_key(str(track_id))
                    for track_id in store.cached_ids()
                    if track_id
                }

                def _head_cancelled(code: str, message: str) -> None:
                    self._finish_sync(
                        gen, "cancelled", code=code, message=message,
                        account_id=account_id,
                        next_offset=int(snap["next_offset"]),
                        loaded_count=int(snap["loaded_count"]),
                        total=snap.get("total"),
                        complete=bool(snap.get("complete")),
                        pages_fetched=pages_fetched,
                        pages_skipped=pages_skipped)

                head_entries: list[Any] = []
                head_offset = 0
                head_pages = 0
                overlap_run = 0
                best_overlap_run = 0
                head_page_limit = (LIBRARY_AUTO_SYNC_MAX_PAGES if auto
                                   else LIBRARY_SYNC_HEAD_MAX_PAGES)
                while True:
                    if cancel_event.is_set():
                        _head_cancelled("CANCELLED", "Синхронизация остановлена")
                        return
                    with self._lock:
                        auth_changed = epoch != self._auth_epoch
                    if auth_changed:
                        _head_cancelled("AUTH_CANCELLED", "Авторизация VK была изменена")
                        return
                    try:
                        with self._lock:
                            fetch_epoch = self._auth_epoch
                        resolved_head, page_tracks, page_terminal = (
                            self._fetch_library_page_network_data(
                                account_id, head_offset, LIBRARY_PAGE_SIZE,
                                cancel_event, fetch_epoch))
                    except Exception as exc:
                        retry, retries = self._handle_library_sync_fetch_error(
                            gen, exc, cursor=int(snap["next_offset"]),
                            pages_fetched=pages_fetched,
                            pages_skipped=pages_skipped,
                            retries=retries, cancel_event=cancel_event)
                        if not retry:
                            return
                        continue
                    retries = 0
                    account_id = resolved_head
                    self._remember_library_account(account_id)
                    pages_fetched += 1
                    head_pages += 1
                    head_entries.extend(page_tracks)
                    for raw in page_tracks:
                        if isinstance(raw, dict):
                            raw_id = str(raw.get("id") or "").strip()
                        else:
                            raw_id = str(getattr(raw, "id", "") or "").strip()
                        if not raw_id:
                            continue
                        if _span_key(raw_id) in cached_keys:
                            overlap_run += 1
                            if overlap_run > best_overlap_run:
                                best_overlap_run = overlap_run
                        else:
                            overlap_run = 0
                    overlap = self._has_reliable_overlap(cached_keys, best_overlap_run)
                    self._sync_update(
                        gen, account_id=account_id,
                        next_offset=int(snap["next_offset"]),
                        loaded_count=int(snap["loaded_count"]),
                        total=snap.get("total"),
                        complete=bool(snap.get("complete")),
                        pages_fetched=pages_fetched,
                        pages_skipped=pages_skipped,
                        status="running", running=True, message="", code="",
                        retry_after=0.0, auth_required=False,
                        session_expired=False, stopped=False)
                    if cancel_event.is_set():
                        _head_cancelled("CANCELLED", "Синхронизация остановлена")
                        return
                    with self._lock:
                        auth_changed = epoch != self._auth_epoch
                    if auth_changed:
                        _head_cancelled("AUTH_CANCELLED", "Авторизация VK была изменена")
                        return
                    if overlap or page_terminal:
                        if auto and page_terminal and not overlap:
                            store.mark_needs_full_sync()
                            self._finish_sync(
                                gen, "error", code="FULL_SYNC_REQUIRED",
                                message="Не найдено надёжное пересечение с сохранённой библиотекой VK — запустите полную сверку",
                                account_id=account_id,
                                next_offset=int(snap["next_offset"]),
                                loaded_count=int(snap["loaded_count"]),
                                total=snap.get("total"),
                                complete=False,
                                needs_full_sync=True,
                                auth_required=False, session_expired=False, stopped=False,
                                retry_after=0.0,
                                pages_fetched=pages_fetched,
                                pages_skipped=pages_skipped)
                            return
                        try:
                            summary = store.apply_incremental(
                                head_entries, terminal=bool(page_terminal))
                        except Exception as exc:
                            self._finish_sync(
                                gen, "error", code="VK_ERROR",
                                message=sanitize(str(exc)) or "Не удалось обновить кэш библиотеки VK",
                                retry_after=0.0, next_offset=int(snap["next_offset"]),
                                pages_fetched=pages_fetched,
                                pages_skipped=pages_skipped)
                            return
                        if summary.get("save_failed"):
                            self._finish_sync(
                                gen, "error", code="CACHE_WRITE_FAILED",
                                message="Не удалось сохранить кэш библиотеки VK",
                                retry_after=0.0, next_offset=int(snap["next_offset"]),
                                pages_fetched=pages_fetched,
                                pages_skipped=pages_skipped)
                            return
                        if summary.get("needs_full_sync"):
                            self._finish_sync(
                                gen, "error", code="FULL_SYNC_REQUIRED",
                                message="Изменения библиотеки VK нельзя подтвердить по первой странице — запустите полную сверку",
                                account_id=account_id,
                                next_offset=int(snap["next_offset"]),
                                loaded_count=int(snap["loaded_count"]),
                                total=snap.get("total"),
                                complete=False,
                                needs_full_sync=True,
                                auth_required=False, session_expired=False, stopped=False,
                                retry_after=0.0,
                                pages_fetched=pages_fetched,
                                pages_skipped=pages_skipped)
                            return
                        changed = bool(summary.get("changed"))
                        self._sync_update(gen, changed=changed)
                        break
                    if head_pages >= head_page_limit:
                        if auto:
                            store.mark_needs_full_sync()
                            self._finish_sync(
                                gen, "error", code="FULL_SYNC_REQUIRED",
                                message="Проверка новых треков VK превысила безопасный лимит — запустите полную сверку",
                                account_id=account_id,
                                next_offset=int(snap["next_offset"]),
                                loaded_count=int(snap["loaded_count"]),
                                total=snap.get("total"),
                                complete=False,
                                needs_full_sync=True,
                                auth_required=False, session_expired=False, stopped=False,
                                retry_after=0.0,
                                pages_fetched=pages_fetched,
                                pages_skipped=pages_skipped,
                                limit_reached=True)
                            return
                        self._finish_sync(
                            gen, "error", code="VK_ERROR",
                            message="Слишком много новых страниц библиотеки VK",
                            retry_after=0.0, next_offset=int(snap["next_offset"]),
                            account_id=account_id,
                            pages_fetched=pages_fetched,
                            pages_skipped=pages_skipped)
                        return
                    head_offset += LIBRARY_PAGE_SIZE
                snap = store.snapshot()
                self._sync_update(
                    gen, account_id=account_id,
                    next_offset=int(snap["next_offset"]),
                    loaded_count=int(snap["loaded_count"]),
                    total=snap.get("total"), complete=bool(snap["complete"]),
                    pages_fetched=pages_fetched, pages_skipped=pages_skipped,
                    changed=changed,
                    status="running", running=True, message="", code="",
                    retry_after=0.0, auth_required=False, session_expired=False,
                    stopped=False)
                if auto:
                    self._finish_sync(
                        gen, "done", account_id=account_id,
                        next_offset=int(snap["next_offset"]),
                        loaded_count=int(snap["loaded_count"]),
                        total=snap.get("total"), complete=bool(snap["complete"]),
                        pages_fetched=pages_fetched, pages_skipped=pages_skipped,
                        changed=changed,
                        message="", code="", retry_after=0.0,
                        auth_required=False, session_expired=False, stopped=False)
                    return
            while True:
                if cancel_event.is_set():
                    self._finish_sync(gen, "cancelled")
                    return
                with self._lock:
                    auth_changed = epoch != self._auth_epoch
                if auth_changed:
                    self._finish_sync(gen, "cancelled", code="AUTH_CANCELLED",
                                      message="Авторизация VK была изменена")
                    return
                resolved = self._library_account_id()
                if resolved is not None:
                    account_id = resolved
                if full_sequential_mode and account_id is not None:
                    with self._library_sync_lock:
                        self._library_sync_resume_tail = (account_id, epoch)
                snap = None
                if account_id is not None:
                    try:
                        snap = self._library_store(account_id).snapshot()
                    except Exception:
                        snap = None
                if snap is not None and snap.get("complete"):
                    self._finish_sync(
                        gen, "done", account_id=account_id,
                        next_offset=int(snap["next_offset"]),
                        loaded_count=int(snap["loaded_count"]),
                        total=snap.get("total"), complete=True,
                        pages_fetched=pages_fetched, pages_skipped=pages_skipped,
                        changed=changed,
                        message="", code="", retry_after=0.0,
                        auth_required=False, session_expired=False, stopped=False)
                    return
                cursor = int(snap["next_offset"]) if snap else 0
                self._sync_update(
                    gen, account_id=account_id, next_offset=cursor,
                    loaded_count=int(snap["loaded_count"]) if snap else 0,
                    total=snap.get("total") if snap else None,
                    complete=bool(snap.get("complete")) if snap else False,
                    pages_fetched=pages_fetched, pages_skipped=pages_skipped)
                try:
                    fetched = self._ensure_page_cached(account_id, cursor, cancel_event)
                except AuthRequired as exc:
                    retry, retries = self._handle_library_sync_fetch_error(
                        gen, exc, cursor=cursor,
                        pages_fetched=pages_fetched,
                        pages_skipped=pages_skipped,
                        retries=retries, cancel_event=cancel_event)
                    return
                except VKError as exc:
                    retry, retries = self._handle_library_sync_fetch_error(
                        gen, exc, cursor=cursor,
                        pages_fetched=pages_fetched,
                        pages_skipped=pages_skipped,
                        retries=retries, cancel_event=cancel_event)
                    if not retry:
                        return
                    continue
                except Exception as exc:
                    self._handle_library_sync_fetch_error(
                        gen, exc, cursor=cursor,
                        pages_fetched=pages_fetched,
                        pages_skipped=pages_skipped,
                        retries=retries, cancel_event=cancel_event)
                    return
                retries = 0
                if fetched:
                    pages_fetched += 1
                    changed = True
                else:
                    pages_skipped += 1
                resolved = self._library_account_id() or account_id
                if resolved is not None:
                    account_id = resolved
                snap2 = self._library_store(account_id).snapshot() if account_id is not None else None
                if cancel_event.is_set():
                    self._finish_sync(
                        gen, "cancelled", code="CANCELLED",
                        message="Синхронизация остановлена",
                        account_id=account_id,
                        next_offset=int(snap2["next_offset"]) if snap2 else cursor,
                        loaded_count=int(snap2["loaded_count"]) if snap2 else 0,
                        total=snap2.get("total") if snap2 else None,
                        complete=bool(snap2.get("complete")) if snap2 else False,
                        pages_fetched=pages_fetched, pages_skipped=pages_skipped)
                    return
                if snap2 is None:
                    if account_id is None:
                        self._finish_sync(
                            gen, "error", code="AUTH_REQUIRED",
                            message="Требуется авторизация VK: выберите файл сессии",
                            auth_required=True, retry_after=0.0, next_offset=cursor)
                        return
                    continue
                self._sync_update(
                    gen, account_id=account_id,
                    next_offset=int(snap2["next_offset"]),
                    loaded_count=int(snap2["loaded_count"]),
                    total=snap2.get("total"), complete=bool(snap2.get("complete")),
                    pages_fetched=pages_fetched, pages_skipped=pages_skipped,
                    changed=changed,
                    status="running", running=True, message="", code="",
                    retry_after=0.0, auth_required=False, session_expired=False,
                    stopped=False)
                if snap2.get("complete"):
                    self._finish_sync(
                        gen, "done", account_id=account_id,
                        next_offset=int(snap2["next_offset"]),
                        loaded_count=int(snap2["loaded_count"]),
                        total=snap2.get("total"), complete=True,
                        pages_fetched=pages_fetched, pages_skipped=pages_skipped,
                        changed=changed,
                        message="", code="", retry_after=0.0,
                        auth_required=False, session_expired=False, stopped=False)
                    return
        except Exception as exc:
            self._finish_sync(
                gen, "error", code="VK_ERROR",
                message=sanitize(str(exc)) or "Не удалось синхронизировать библиотеку VK",
                retry_after=0.0)
        finally:
            with self._library_sync_lock:
                if gen == self._library_sync_generation and self._library_sync_state.get("running"):
                    self._library_sync_state.update(
                        status="error",
                        running=False,
                        code=self._library_sync_state.get("code") or "VK_ERROR",
                        updated_at=time.time())
                if self._library_sync_thread is threading.current_thread():
                    self._library_sync_thread = None

    # --- поиск / обложки ---
    def search(self, query: str, limit: int = 20, offset: int = 0,
               cancel_event: Optional[threading.Event] = None) -> SearchResult:
        query = (query or "").strip()
        if not query:
            return SearchResult([], 0, None, query="")
        with self._lock:
            epoch = self._auth_epoch
        self._ensure_authenticated()
        try:
            result = self.client.search(query, limit=max(1, min(limit, 100)),
                                        offset=max(0, offset), cancel_event=cancel_event)
        except AuthRequired:
            self._mark_expired(epoch=epoch)
            raise
        except VKError as exc:
            self._record_vk_error(exc, epoch=epoch)
            raise
        with self._lock:
            if self._auth_epoch != epoch:
                raise VKError("AUTH_CANCELLED", "Авторизация VK была изменена", stage="auth")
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
        # Локальные метаданные библиотеки: без авторизации и без сети.
        cached_url = self.library_cached_cover_url(raw_id)
        if cached_url:
            return cached_url
        # Локальный кэш метаданных клиента (tracks.json): тоже без сети/авторизации.
        try:
            cached_track = getattr(self.client, "cached_track", None)
            if callable(cached_track):
                track = cached_track(raw_id)
                if track is not None and track.cover_url:
                    self._remember_cover(track)
                    with self._lock:
                        return self._cover_urls.get(raw_id, "")
        except Exception:
            pass
        return ""

    def _download_cover_bytes(self, url: str, cancel: Optional[threading.Event] = None) -> bytes:
        import requests
        if not _is_trusted_host(url, COVER_HOST_ROOTS):
            return b""
        _raise_if_cancelled(cancel)
        for attempt in range(2):
            _raise_if_cancelled(cancel)
            try:
                with requests.get(
                    url,
                    headers={"User-Agent": UA_DESKTOP, "Accept": "image/*"},
                    timeout=(6, 15),
                    stream=True,
                    allow_redirects=True,
                ) as response:
                    _raise_if_cancelled(cancel)
                    if response.status_code != 200:
                        if attempt == 0 and response.status_code >= 500:
                            if cancel is not None:
                                if cancel.wait(0.4):
                                    raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
                            else:
                                time.sleep(0.4)
                            continue
                        return b""
                    data = bytearray()
                    for chunk in response.iter_content(65536):
                        _raise_if_cancelled(cancel)
                        if not chunk:
                            continue
                        data.extend(chunk)
                        if len(data) > COVER_MAX_BYTES:
                            return b""
                    _raise_if_cancelled(cancel)
                    return bytes(data) if len(data) > 100 else b""
            except VKError:
                raise
            except requests.RequestException:
                _raise_if_cancelled(cancel)
                if attempt == 0:
                    if cancel is not None:
                        if cancel.wait(0.4):
                            raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
                    else:
                        time.sleep(0.4)
                    continue
        return b""

    def fetch_cover_path(self, track_id: str, cancel: Optional[threading.Event] = None, *,
                         allow_download: bool = True) -> str:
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
        if not allow_download:
            return ""
        _raise_if_cancelled(cancel)
        url = self._cover_url_for(raw)
        if not url:
            return ""
        data = self._download_cover_bytes(url, cancel)
        if not data:
            return ""
        _raise_if_cancelled(cancel)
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

    def _set_job(self, raw_id: str, cancel: Optional[threading.Event] = None, **fields: Any) -> None:
        with self._job_lock:
            if cancel is not None and self._cancel.get(raw_id) is not cancel:
                return
            job = self._jobs.get(raw_id)
            if job is None:
                return
            if cancel is not None and cancel.is_set() and fields.get("status") == "ok":
                return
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
            self._download_workers = [t for t in self._download_workers if t.is_alive()]
            thread = threading.Thread(target=self._download_worker, args=(raw, cancel), daemon=True)
            self._download_workers.append(thread)
        thread.start()
        return snapshot

    def cancel_download(self, track_id: str) -> dict[str, Any]:
        raw = _span_key(track_id)
        with self._job_lock:
            event = self._cancel.get(raw)
            if event is not None:
                event.set()
            job = self._jobs.get(raw)
            if job is not None and job.get("status") == "pending":
                job.update(status="error", message="Загрузка отменена", updated=time.monotonic())
            result = self._snapshot_locked(job) if job else {"status": "error", "message": "Загрузка не найдена"}
        return result

    def cancel_all(self) -> None:
        with self._job_lock:
            for raw_id, event in self._cancel.items():
                event.set()
                job = self._jobs.get(raw_id)
                if job is not None and job.get("status") == "pending":
                    job.update(status="error", message="Загрузка отменена", updated=time.monotonic())

    def _download_worker(self, raw_id: str, cancel: threading.Event) -> None:
        track_id = "vk_" + raw_id
        temp_paths: list[Path] = []
        with self._lock:
            epoch = self._auth_epoch
        try:
            _raise_if_cancelled(cancel)
            self._ensure_authenticated()
            _raise_if_cancelled(cancel)
            track = self.client.lookup_track(raw_id)
            if track is None:
                raise TrackUnavailable("Трек VK не найден в кэше. Повторите поиск.")
            self._remember_cover(track)
            _raise_if_cancelled(cancel)
            audio = self.client.resolve_audio(track)
            _raise_if_cancelled(cancel)
            self.music_dir.mkdir(parents=True, exist_ok=True)
            ext = _extension_for(audio.url, audio.format)
            token = uuid.uuid4().hex
            if audio.format == "hls":
                final = self.music_dir / f"vk_{raw_id}.m4a"
                ts_tmp = self.music_dir / f"vk_{raw_id}.{token}.ts"
                tmp = self.music_dir / f"vk_{raw_id}.{token}.tmp.m4a"
                temp_paths.extend([tmp, ts_tmp])
                with self._job_lock:
                    self._active_temps.update(temp_paths)
                self._download_hls(track, audio.url, raw_id, cancel, ts_tmp=ts_tmp, tmp=tmp, final=final)
            else:
                final = self.music_dir / f"vk_{raw_id}{ext}"
                tmp = self.music_dir / f"vk_{raw_id}.{token}.tmp{ext}"
                temp_paths.append(tmp)
                with self._job_lock:
                    self._active_temps.update(temp_paths)
                self._download_direct(track, audio.url, raw_id, ext, cancel, tmp=tmp, final=final)
            _raise_if_cancelled(cancel)
            cover_path = self.fetch_cover_path(track_id, cancel)
            _raise_if_cancelled(cancel)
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
            _raise_if_cancelled(cancel)
            _embed_media_tags(tmp, track.title or "", track.artist or "", album, cover)
            _raise_if_cancelled(cancel)
            try:
                size = tmp.stat().st_size
            except OSError:
                size = 0
            if size <= 512:
                raise VKError("MEDIA_EMPTY", "Получен пустой аудиофайл VK", stage="download")
            with self._job_lock:
                if cancel.is_set() or self._cancel.get(raw_id) is not cancel:
                    raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
                job = self._jobs.get(raw_id)
                if job is None or job.get("status") != "pending":
                    raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
                os.replace(tmp, final)
                job.update(
                    status="ok",
                    progress=100,
                    path=str(final.resolve()),
                    cover_path=cover_path,
                    title=track.title or "",
                    artist=track.artist or "",
                    album=album,
                    duration=int(track.duration or 0),
                    message="",
                    updated=time.monotonic(),
                )
        except VKError as exc:
            self._record_vk_error(exc, epoch=epoch)
            message = sanitize(exc.message) or "Не удалось скачать трек VK"
            self._set_job(raw_id, cancel=cancel, status="error", message=message)
        except Exception as exc:
            self._set_job(raw_id, cancel=cancel, status="error",
                          message=sanitize(str(exc)) or "Не удалось скачать трек VK")
        finally:
            with self._job_lock:
                self._active_temps.difference_update(temp_paths)
            for path in temp_paths:
                try:
                    path.unlink(missing_ok=True)
                except OSError:
                    pass

    def _request_media(self, url: str, headers: dict[str, str], cancel: threading.Event,
                       timeout: tuple[float, float] = (8, 20)) -> requests.Response:
        import requests
        last_error: Optional[Exception] = None
        for attempt in range(3):
            _raise_if_cancelled(cancel)
            try:
                response = requests.get(url, headers=headers, timeout=timeout, stream=True, allow_redirects=True)
                if cancel.is_set():
                    response.close()
                    raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
                if response.status_code in (200, 206):
                    return response
                status_code = response.status_code
                response.close()
                if status_code in (429, 500, 502, 503, 504) and attempt < 2:
                    if cancel.wait(0.5 * (attempt + 1)):
                        raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
                    continue
                raise VKError("MEDIA_HTTP_ERROR", f"Сервер аудио VK вернул HTTP {status_code}",
                              stage="download", http_status=status_code)
            except VKError:
                raise
            except requests.RequestException as exc:
                last_error = exc
                _raise_if_cancelled(cancel)
                if attempt < 2:
                    if cancel.wait(0.5 * (attempt + 1)):
                        raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
                    continue
        raise VKError("MEDIA_NETWORK_ERROR", "Ошибка сети при загрузке аудио VK: " + sanitize(str(last_error or "")),
                      stage="download")

    def _download_direct(self, track: Track, url: str, raw_id: str, ext: str, cancel: threading.Event,
                         tmp: Optional[Path] = None, final: Optional[Path] = None):
        if tmp is None:
            tmp = self.music_dir / f"vk_{raw_id}.{uuid.uuid4().hex}.tmp{ext}"
        if final is None:
            final = self.music_dir / f"vk_{raw_id}{ext}"
        headers = {"User-Agent": UA_DESKTOP, "Accept": "*/*"}
        response = self._request_media(url, headers, cancel)
        try:
            total = int(response.headers.get("Content-Length") or 0)
            written = 0
            with open(tmp, "wb") as output:
                for chunk in response.iter_content(65536):
                    _raise_if_cancelled(cancel)
                    if not chunk:
                        continue
                    output.write(chunk)
                    written += len(chunk)
                    if total > 0:
                        self._set_job(raw_id, cancel=cancel,
                                      progress=max(0, min(95, int(written * 95 / total))))
            _raise_if_cancelled(cancel)
            if written <= 512:
                raise VKError("MEDIA_EMPTY", "Получен пустой аудиофайл VK", stage="download")
            return final, tmp
        finally:
            try:
                response.close()
            except Exception:
                pass

    def _fetch_text(self, url: str, cancel: threading.Event) -> str:
        response = self._request_media(url, {"User-Agent": UA_DESKTOP, "Accept": "*/*"}, cancel)
        try:
            data = bytearray()
            for chunk in response.iter_content(65536):
                _raise_if_cancelled(cancel)
                data.extend(chunk)
                if len(data) > 8 * 1024 * 1024:
                    raise VKError("HLS_ERROR", "Слишком большой HLS-плейлист VK", stage="download")
            _raise_if_cancelled(cancel)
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

    def _download_hls(self, track: Track, url: str, raw_id: str, cancel: threading.Event,
                      ts_tmp: Optional[Path] = None, tmp: Optional[Path] = None,
                      final: Optional[Path] = None):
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

        token = uuid.uuid4().hex
        if ts_tmp is None:
            ts_tmp = self.music_dir / f"vk_{raw_id}.{token}.ts"
        if tmp is None:
            tmp = self.music_dir / f"vk_{raw_id}.{token}.tmp.m4a"
        if final is None:
            final = self.music_dir / f"vk_{raw_id}.m4a"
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
                _raise_if_cancelled(cancel)
                data = self._download_media_bytes(segment, cancel)
                _raise_if_cancelled(cancel)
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
                self._set_job(raw_id, cancel=cancel,
                              progress=max(0, min(90, int((index + 1) * 90 / total_segments))))
        _raise_if_cancelled(cancel)
        import subprocess
        cmd = [
            ffmpeg, "-y", "-hide_banner", "-loglevel", "error", "-protocol_whitelist", "file,crypto,data",
            "-i", str(ts_tmp), "-c", "copy", "-movflags", "+faststart", str(tmp),
        ]
        proc = None
        try:
            proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            deadline = time.monotonic() + 60
            while True:
                if cancel.is_set():
                    proc.kill()
                    try:
                        proc.wait(timeout=5)
                    except Exception:
                        pass
                    raise VKError("DOWNLOAD_CANCELLED", "Загрузка отменена", stage="download")
                if time.monotonic() > deadline:
                    proc.kill()
                    try:
                        proc.wait(timeout=5)
                    except Exception:
                        pass
                    raise VKError("HLS_ERROR", "FFmpeg не успел обработать HLS-поток VK", stage="download")
                try:
                    proc.wait(timeout=0.1)
                    break
                except subprocess.TimeoutExpired:
                    continue
            _raise_if_cancelled(cancel)
            if proc.returncode != 0 or not tmp.exists() or tmp.stat().st_size <= 512:
                raise VKError("HLS_ERROR", "Не удалось сохранить HLS-поток VK без перекодирования", stage="download")
            return final, tmp
        except VKError:
            raise
        except Exception as exc:
            raise VKError("HLS_ERROR", "Не удалось запустить FFmpeg для HLS-потока VK", stage="download") from exc
        finally:
            if proc is not None and proc.poll() is None:
                try:
                    proc.kill()
                    proc.wait(timeout=5)
                except Exception:
                    pass

    def _download_media_bytes(self, url: str, cancel: threading.Event) -> bytes:
        response = self._request_media(url, {"User-Agent": UA_DESKTOP, "Accept": "*/*"}, cancel)
        try:
            data = bytearray()
            for chunk in response.iter_content(65536):
                _raise_if_cancelled(cancel)
                if chunk:
                    data.extend(chunk)
            _raise_if_cancelled(cancel)
            return bytes(data)
        finally:
            response.close()

    def close(self) -> None:
        with self._lock:
            if self._login_cancel_event is not None:
                self._login_cancel_event.set()
        with self._library_sync_lock:
            if self._library_sync_cancel is not None:
                self._library_sync_cancel.set()
        self.cancel_all()
        with self._job_lock:
            workers = list(self._download_workers)
        deadline = time.monotonic() + 1.5
        for worker in workers:
            remaining = deadline - time.monotonic()
            if remaining <= 0.0:
                break
            if worker.is_alive():
                worker.join(timeout=remaining)
        with self._job_lock:
            leftover = list(self._active_temps)
        for path in leftover:
            try:
                path.unlink(missing_ok=True)
            except OSError:
                pass
        try:
            self.client.close()
        except Exception:
            pass
