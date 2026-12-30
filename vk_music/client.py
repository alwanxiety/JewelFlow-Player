"""HTTP-клиент VK Music: сессия, поиск, библиотека, плейлисты и получение аудиопотока."""
from __future__ import annotations

import base64
import html
import json
import re
import threading
import time
from datetime import datetime, timezone
from email.utils import parsedate_to_datetime
from dataclasses import dataclass
from typing import Any, Optional
from urllib.parse import parse_qs, unquote, urlsplit


from .auth import AuthManager, cookie_header_for, filter_cookies
from .diagnostics import DATA_DIR, AuthRequired, Diagnostics, TrackUnavailable, VKError, redact_url, sanitize
from .models import Playlist, SearchResult, Track

DESKTOP_BOOTSTRAP = "https://vk.ru/audio"
DESKTOP_AUDIO = "https://vk.ru/al_audio.php"
MOBILE_AUDIO = "https://m.vk.ru/audio"
VK_WEB = "https://vk.com/"
TRACK_CACHE_FILE = DATA_DIR / "cache" / "tracks.json"
MEDIA_HOST_ROOTS = ("vkuseraudio.ru", "vkuseraudio.net", "vkuseraudio.com")
VK_BASE64_ALPHABET = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMN0PQRSTUVWXYZO123456789+/"
_STD_BASE64_ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
_VK_TRANS = str.maketrans(VK_BASE64_ALPHABET, _STD_BASE64_ALPHABET)
UA_DESKTOP = (
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/140.0.0.0 Safari/537.36"
)
UA_MOBILE = (
    "Mozilla/5.0 (Linux; Android 13; Pixel 7) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/140.0.0.0 Mobile Safari/537.36"
)


@dataclass
class ResolvedAudio:
    url: str
    format: str

    def __repr__(self) -> str:  # подписанный URL не должен попасть в логи/трейсбеки
        return f"ResolvedAudio(format={self.format!r}, url=[REDACTED])"


def decode_audio_url(raw: str, account_id: int) -> tuple[str, str]:
    """Декодирует account-scoped VK locator (порт youta audio_url.rs / yt-dlp)."""
    if not raw or not account_id:
        raise TrackUnavailable("VK вернул некорректный аудиолокатор")
    allow = {"https://vk.ru/mp3/audio_api_unavailable.mp3", "https://m.vk.ru/mp3/audio_api_unavailable.mp3", "https://vk.com/mp3/audio_api_unavailable.mp3"}
    parts = urlsplit(raw)
    no_query = raw.split("?", 1)[0]
    if no_query not in allow:
        return _validate_media_url(raw)
    extra = parse_qs(parts.query).get("extra", [""])[0]
    if not extra or not parts.fragment:
        raise TrackUnavailable("VK вернул неподдерживаемый аудиолокатор")

    def vk_b64(text: str) -> bytes:
        std = text.translate(_VK_TRANS)
        std += "=" * (-len(std) % 4)
        try:
            return base64.b64decode(std, validate=False)
        except Exception as exc:
            raise TrackUnavailable("Ошибка декодирования аудиолокатора VK") from exc

    op = vk_b64(parts.fragment).decode("utf-8", "replace").split("\x0b")
    if len(op) != 2 or op[0] != "i" or not op[1].isdigit():
        raise TrackUnavailable(f"Неподдерживаемая операция кодирования аудио VK: {op[0] if op else '?'}")
    param = int(op[1])
    data = bytearray(vk_b64(extra))
    if not data:
        raise TrackUnavailable("Пустой аудиолокатор VK")
    seed = param ^ account_id
    length = len(data)
    indexes = [0] * length
    for i in range(length - 1, -1, -1):
        seed = (length * (i + 1) ^ (seed + i)) % length
        indexes[i] = seed
    for i in range(1, length):
        j = indexes[length - 1 - i]
        data[i], data[j] = data[j], data[i]
    try:
        decoded = data.decode("ascii")
    except UnicodeDecodeError as exc:
        raise TrackUnavailable("Декодированный аудиолокатор VK не является URL") from exc
    return _validate_media_url(decoded)


def _validate_media_url(url: str) -> tuple[str, str]:
    p = urlsplit(url)
    host = (p.hostname or "").lower()
    trusted = any(host == root or host.endswith("." + root) for root in MEDIA_HOST_ROOTS)
    if p.scheme != "https" or not trusted or p.username or p.password or p.port not in (None, 443):
        raise TrackUnavailable("VK вернул аудиоURL вне доверенных CDN-доменов")
    path = p.path.lower()
    if path.endswith(".m3u8"):
        fmt = "hls"
    elif path.endswith(".mp3"):
        fmt = "mp3"
    elif path.endswith(".aac") or path.endswith(".m4a"):
        fmt = "aac"
    else:
        fmt = "hls" if "index.m3u8" in path else "unknown"
    return url, fmt


def _text(value: Any) -> str:
    if value is None:
        return ""
    return html.unescape(re.sub(r"<[^>]+>", "", str(value))).replace("\x00", "").strip()


def _int(value: Any) -> Optional[int]:
    try:
        if value is None or isinstance(value, bool):
            return None
        return int(value)
    except (TypeError, ValueError):
        return None


def _cover_url(raw: Any) -> Optional[str]:
    if not isinstance(raw, str):
        return None
    best: tuple[int, str] | None = None
    for item in raw.split(","):
        item = item.strip()
        if not item.startswith("https://"):
            continue
        host = (urlsplit(item).hostname or "").lower()
        if not any(host == root or host.endswith("." + root) for root in ("userapi.com", "vkuserphoto.ru", "vkuserphoto.net", "vkuserphoto.com", "vk.com", "vk.ru")):
            continue
        m = re.search(r"(?:size|width|height)=?(\d{2,4})x(\d{2,4})", item)
        wh = (int(m.group(1)) * int(m.group(2))) if m else 0
        if best is None or wh > best[0]:
            best = (wh, item)
    return best[1] if best else None


def _playlist_cover(photo: Any) -> Optional[str]:
    if not isinstance(photo, dict):
        return None
    best: tuple[int, str] | None = None
    for key, value in photo.items():
        m = re.fullmatch(r"photo_(\d+)", str(key))
        if not m or not isinstance(value, str):
            continue
        host = (urlsplit(value).hostname or "").lower()
        if not any(host == root or host.endswith("." + root) for root in ("vkuserphoto.ru", "vkuserphoto.net", "vkuserphoto.com", "userapi.com")):
            continue
        if best is None or int(m.group(1)) > best[0]:
            best = (int(m.group(1)), value)
    return best[1] if best else None


def parse_tracks(rows: Any) -> list[Track]:
    if not isinstance(rows, list):
        return []
    out: list[Track] = []
    seen: set[str] = set()
    for row in rows:
        if not isinstance(row, list) or len(row) < 14:
            continue
        audio_id, owner_id = _int(row[0]), _int(row[1])
        title = _text(row[3] if len(row) > 3 else "")
        if audio_id is None or owner_id is None or not title:
            continue
        tid = f"{owner_id}_{audio_id}"
        if tid in seen:
            continue
        hashes = row[13] if isinstance(row[13], str) else ""
        reload_key = ""
        valid_hash = False
        parts = hashes.split("/")
        action = parts[2] if len(parts) > 2 else ""
        locator = parts[5] if len(parts) > 5 else (parts[4] if len(parts) > 4 else "")
        if all(re.fullmatch(r"[A-Za-z0-9_-]{1,256}", p or "") for p in (action, locator)) and action and locator:
            reload_key = f"{tid}_{action}_{locator}"
            valid_hash = True
        duration = _int(row[5]) if len(row) > 5 else None
        if duration is not None and duration <= 0:
            duration = None
        album_ref = None
        if len(row) > 19 and isinstance(row[19], list) and len(row[19]) == 3:
            ao, ai, ah = _int(row[19][0]), _int(row[19][1]), row[19][2]
            if ao is not None and ai is not None and isinstance(ah, str) and re.fullmatch(r"[A-Za-z0-9_-]{1,256}", ah):
                album_ref = (ao, ai, ah)
        seen.add(tid)
        out.append(
            Track(
                id=tid,
                owner_id=owner_id,
                audio_id=audio_id,
                artist=_text(row[4] if len(row) > 4 else "") or "Неизвестный исполнитель",
                title=title,
                duration=duration,
                cover_url=_cover_url(row[14] if len(row) > 14 else None),
                available=valid_hash,
                _hashes=reload_key,
                _album_ref=album_ref,
            )
        )
    return out


def _search_block_id(html_text: str) -> Optional[str]:
    for m in re.finditer(r"<[^>]+>", html_text):
        tag = m.group(0)
        class_match = re.search(r"class=[\"']([^\"']*)[\"']", tag)
        if not class_match or "CatalogBlock__search_global_audios" not in class_match.group(1).split():
            continue
        data_id = re.search(r"data-id=[\"']([^\"']+)[\"']", tag)
        if data_id:
            return data_id.group(1)
    return None


_MIN_REQUEST_INTERVAL = 0.35
_RATE_LOCK = threading.Lock()
_RATE_NEXT = 0.0
_CAPTCHA_MARKERS = (b'id="captcha"', b"id='captcha'", b'class="captcha', b'"captcha":true',
                    b'"captcha": true', b'captcha.php')
_BLOCK_MARKERS = (b'account is blocked', b'access denied', b'suspicious activity',
                  b'account_blocked', b'user_blocked', b'profile is blocked',
                  "заблокирован".encode("utf-8"),
                  "подозрительн".encode("utf-8"))


def _reset_rate_limit_for_tests() -> None:
    global _RATE_NEXT
    with _RATE_LOCK:
        _RATE_NEXT = 0.0


def _defer_rate_limit(seconds: float) -> None:
    global _RATE_NEXT
    with _RATE_LOCK:
        _RATE_NEXT = max(_RATE_NEXT, time.monotonic() + max(0.0, seconds))


def _wait_cancellable(seconds: float, stage: str, cancel_event: Optional[threading.Event] = None) -> None:
    if seconds <= 0:
        return
    if cancel_event is not None:
        if cancel_event.wait(seconds):
            raise VKError("CANCELLED", "Запрос отменён", stage=stage, retryable=False)
    else:
        time.sleep(seconds)


def _wait_for_rate_slot(stage: str, cancel_event: Optional[threading.Event] = None) -> None:
    global _RATE_NEXT
    while True:
        with _RATE_LOCK:
            now = time.monotonic()
            wait = _RATE_NEXT - now
            if wait <= 0:
                _RATE_NEXT = now + _MIN_REQUEST_INTERVAL
                return
        _wait_cancellable(min(wait, 0.25), stage, cancel_event)


def _parse_retry_after(value: Optional[str]) -> Optional[float]:
    if not value:
        return None
    raw = str(value).strip()
    if not raw:
        return None
    try:
        return max(0.0, float(raw))
    except ValueError:
        pass
    try:
        dt = parsedate_to_datetime(raw)
        if dt.tzinfo is None:
            dt = dt.replace(tzinfo=timezone.utc)
        return max(0.0, (dt - datetime.now(timezone.utc)).total_seconds())
    except Exception:
        return None


def _structured_refusal_from_json(value: object) -> tuple[Optional[str], Optional[str]]:
    if not isinstance(value, dict):
        return None, None
    error = value.get("error")
    texts: list[str] = []
    code = 0
    if isinstance(error, dict):
        try:
            code = int(error.get("error_code") or 0)
        except (TypeError, ValueError):
            code = 0
        texts.extend(str(error.get(k) or "") for k in ("error_msg", "error_description", "message"))
    elif isinstance(error, str):
        texts.append(error)
    for key in ("error_msg", "error_description", "message", "captcha_sid", "captcha_img"):
        if value.get(key):
            texts.append(str(value.get(key)))
    if value.get("captcha_sid") or value.get("captcha_img") or code == 14:
        return "CAPTCHA", "VK требует пройти CAPTCHA"
    text = " ".join(texts).lower()
    if "captcha" in text:
        return "CAPTCHA", "VK требует пройти CAPTCHA"
    if "blocked" in text or "suspicious" in text:
        return "ACCOUNT_BLOCKED", "VK заблокировал доступ или ограничил действия"
    if "access denied" in text:
        return "ACCESS_DENIED", "VK запретил доступ к запрошенному ресурсу"
    return None, None


def _detect_vk_refusal(status_code: int, content: bytes) -> tuple[Optional[str], Optional[str]]:
    """Only structured/JSON errors for HTTP 403. Never scan normal HTML words."""
    if status_code != 403:
        return None, None
    raw = (content or b"")[:300000].strip()
    if raw.startswith(b"{"):
        try:
            value = json.loads(raw.decode("utf-8", errors="replace"))
        except Exception:
            value = None
        code, message = _structured_refusal_from_json(value)
        if code:
            return code, message
    return "ACCESS_DENIED", "VK запретил доступ к запрошенному ресурсу"

class VKClient:
    def __init__(self, auth: AuthManager, diag: Optional[Diagnostics] = None, timeout: float = 15.0, retries: int = 2) -> None:
        self.auth = auth
        self.diag = diag or Diagnostics()
        self.timeout = timeout
        self.retries = retries
        self.account_id: Optional[int] = None
        self.route: Optional[str] = None
        self._session = None
        self._override_cookies: Optional[list[dict[str, Any]]] = None
        self._album_cache: dict[tuple[int, int, str], Optional[str]] = {}
        self._track_cache: Optional[dict[str, dict[str, Any]]] = None
        self.request_count = 0

    def _get_session(self):
        if self._session is None:
            import requests
            session = requests.Session()
            session.trust_env = True
            self._session = session
        return self._session

    def close(self) -> None:
        if self._session is not None:
            self._session.close()
            self._session = None

    # ---------- Локальный кэш метаданных ----------
    def _cache_load(self) -> dict[str, dict[str, Any]]:
        if self._track_cache is None:
            data: dict[str, dict[str, Any]] = {}
            try:
                raw = json.loads(TRACK_CACHE_FILE.read_text(encoding="utf-8"))
                if isinstance(raw, dict):
                    data = {str(k): v for k, v in raw.items() if isinstance(v, dict)}
            except Exception:
                data = {}
            self._track_cache = data
        return self._track_cache

    def _cache_save(self) -> None:
        if self._track_cache is None:
            return
        try:
            TRACK_CACHE_FILE.parent.mkdir(parents=True, exist_ok=True)
            items = list(self._track_cache.items())
            if len(items) > 5000:
                items = items[-5000:]
                self._track_cache = dict(items)
            tmp = TRACK_CACHE_FILE.with_suffix(".tmp")
            tmp.write_text(json.dumps(dict(items), ensure_ascii=False), encoding="utf-8")
            tmp.replace(TRACK_CACHE_FILE)
        except Exception:
            pass

    def _remember(self, tracks: list[Track]) -> None:
        if not tracks:
            return
        cache = self._cache_load()
        changed = False
        for t in tracks:
            entry: dict[str, Any] = t.public()
            entry["_hashes"] = t._hashes
            entry["_album_ref"] = list(t._album_ref) if t._album_ref else None
            if cache.get(t.id) != entry:
                cache[t.id] = entry
                changed = True
        if changed:
            self._cache_save()

    @staticmethod
    def _track_from_entry(entry: dict[str, Any]) -> Optional[Track]:
        try:
            ref = entry.get("_album_ref")
            if isinstance(ref, list) and len(ref) == 3:
                album_ref: Optional[tuple[int, int, str]] = (int(ref[0]), int(ref[1]), str(ref[2]))
            else:
                album_ref = None
            return Track(
                id=str(entry.get("id") or ""),
                owner_id=int(entry.get("owner_id")),
                audio_id=int(entry.get("audio_id")),
                artist=str(entry.get("artist") or "Неизвестный исполнитель"),
                title=str(entry.get("title") or ""),
                duration=int(entry["duration"]) if entry.get("duration") is not None else None,
                album=entry.get("album"),
                cover_url=entry.get("cover_url"),
                format=entry.get("format"),
                bitrate=int(entry["bitrate"]) if entry.get("bitrate") is not None else None,
                available=bool(entry.get("available", False)),
                _hashes=str(entry.get("_hashes") or ""),
                _album_ref=album_ref,
            )
        except Exception:
            return None

    def cached_track(self, track_id: str) -> Optional[Track]:
        """Read-only lookup in the local metadata cache without auth or network."""
        raw = str(track_id).strip()
        if raw.startswith("vk_"):
            raw = raw[3:]
        if not re.fullmatch(r"-?\d+_\d+", raw):
            return None
        entry = self._cache_load().get(raw)
        return self._track_from_entry(entry) if entry else None

    def lookup_track(self, track_id: str) -> Track:
        """Ищет трек по ID в локальном кэше, затем в своих аудиозаписях VK."""
        raw = str(track_id).strip()
        if not re.fullmatch(r"-?\d+_\d+", raw):
            raise VKError("INVALID_TRACK_ID", "ID трека должен быть вида owner_audio", stage="info")
        self.require_auth()
        entry = self._cache_load().get(raw)
        track = self._track_from_entry(entry) if entry else None
        if track is None:
            offset = 0
            while offset < 5000:
                page = self.my_tracks(limit=100, offset=offset)
                if not page.tracks:
                    break
                for item in page.tracks:
                    if item.id == raw:
                        track = item
                        break
                if track is not None or page.next_offset is None or page.next_offset <= offset:
                    break
                offset = int(page.next_offset)
        if track is None:
            raise VKError("TRACK_NOT_FOUND", "Трек не найден в кэше метаданных и вашей библиотеке VK", stage="info")
        if not track.album and track._album_ref:
            try:
                self.album_title(track)
            except Exception:
                pass
        self._remember([track])
        return track

    # ---------- HTTP ----------
    def _cookie_header(self, url: str) -> str:
        cookies = self._override_cookies if self._override_cookies is not None else self.auth.cookies()
        p = urlsplit(url)
        hdr = cookie_header_for(cookies, p.hostname or "", p.path or "/")
        return hdr or ""

    def _raw_request(
        self,
        method: str,
        url: str,
        *,
        data: Optional[dict[str, str]] = None,
        stage: str,
        allow_redirects: bool = False,
        headers: Optional[dict[str, str]] = None,
        retries: Optional[int] = None,
        cancel_event: Optional[threading.Event] = None,
        update_cookies: bool = True,
    ) -> requests.Response:
        import requests
        host = (urlsplit(url).hostname or "").lower()
        allowed = ("vk.ru", "vk.com", "login.vk.ru", "login.vk.com", "m.vk.ru", "m.vk.com")
        if not any(host == a or host.endswith("." + a) for a in allowed):
            raise VKError("UNSAFE_HOST", "Запрос к неразрешённому домену", stage=stage)
        hdrs = {
            "User-Agent": UA_MOBILE if host.startswith("m.") else UA_DESKTOP,
            "Accept": "application/json, text/javascript, */*; q=0.01" if data is not None else "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8",
            "Accept-Language": "ru-RU,ru;q=0.9,en;q=0.8",
            "Referer": MOBILE_AUDIO if host.startswith("m.") else "https://vk.ru/audio",
        }
        if data is not None:
            hdrs["X-Requested-With"] = "XMLHttpRequest"
        hdrs.update(headers or {})
        cookie = self._cookie_header(url)
        if cookie:
            hdrs["Cookie"] = cookie
        attempts = self.retries if retries is None else retries
        last_exc: Optional[Exception] = None
        for attempt in range(attempts + 1):
            _wait_for_rate_slot(stage, cancel_event)
            if cancel_event is not None and cancel_event.is_set():
                raise VKError("CANCELLED", "Запрос отменён", stage=stage, retryable=False)
            t0 = time.perf_counter()
            self.request_count += 1
            try:
                resp = self._get_session().request(
                    method,
                    url,
                    data=data,
                    headers=hdrs,
                    timeout=(8, self.timeout),
                    allow_redirects=allow_redirects,
                )
                ms = round((time.perf_counter() - t0) * 1000, 1)
                self.diag.emit(f"{stage}:http", True, ms, method=method, host=host, path=urlsplit(url).path, status=resp.status_code, bytes=len(resp.content), attempt=attempt + 1)
                loc = (resp.headers.get("Location") or "").lower()
                if cancel_event is not None and cancel_event.is_set():
                    raise VKError("CANCELLED", "Запрос отменён", stage=stage, retryable=False)
                if resp.status_code in (301, 302, 303, 307, 308):
                    if "captcha" in loc:
                        raise VKError("CAPTCHA", "VK требует пройти CAPTCHA", stage=stage,
                                      http_status=resp.status_code, retryable=False)
                    if any(marker in loc for marker in ("blocked", "suspended", "banned")):
                        raise VKError("ACCOUNT_BLOCKED", "VK заблокировал доступ или ограничил действия",
                                      stage=stage, http_status=resp.status_code, retryable=False)
                    if "login.vk" in loc or "login" in loc or not loc:
                        raise AuthRequired()
                if resp.status_code == 401:
                    raise AuthRequired()
                refusal_code, refusal_message = _detect_vk_refusal(resp.status_code, resp.content)
                if refusal_code:
                    self.diag.emit(f"{stage}:refusal", False, code=refusal_code,
                                   status=resp.status_code, bytes=len(resp.content))
                    raise VKError(refusal_code, refusal_message or "Отказ VK", stage=stage,
                                  http_status=resp.status_code, retryable=False)
                if resp.status_code == 429:
                    retry_after = _parse_retry_after(resp.headers.get("Retry-After"))
                    delay = max(0.4 * (attempt + 1), retry_after if retry_after is not None else 0.0)
                    _defer_rate_limit(delay)
                    if attempt < attempts and delay <= 30.0:
                        _wait_cancellable(delay, stage, cancel_event)
                        continue
                    raise VKError("RATE_LIMITED", "VK ограничил частоту запросов. Повторите позже.",
                                  stage=stage, http_status=429, retryable=True,
                                  details={"retry_after": delay})
                if resp.status_code >= 500:
                    if attempt < attempts:
                        _wait_cancellable(0.4 * (attempt + 1), stage, cancel_event)
                        continue
                    raise VKError("HTTP_ERROR", f"Ответ VK содержит HTTP {resp.status_code}", stage=stage, http_status=resp.status_code, retryable=True)
                if resp.status_code != 200:
                    raise VKError("HTTP_ERROR", f"Ответ VK содержит HTTP {resp.status_code}", stage=stage, http_status=resp.status_code)
                if update_cookies and self._override_cookies is None:
                    try:
                        self.auth.update_from_response(resp.cookies)
                    except Exception:
                        pass
                return resp
            except (AuthRequired, VKError):
                raise
            except requests.exceptions.SSLError as exc:
                last_exc = exc
                self.diag.emit(f"{stage}:http", False, round((time.perf_counter() - t0) * 1000, 1), error="SSL_ERROR", host=host, attempt=attempt + 1)
                if attempt >= attempts:
                    raise VKError("SSL_ERROR", "Ошибка SSL при подключении к VK", stage=stage, retryable=True) from exc
            except requests.exceptions.Timeout as exc:
                last_exc = exc
                self.diag.emit(f"{stage}:http", False, round((time.perf_counter() - t0) * 1000, 1), error="TIMEOUT", host=host, timeout=self.timeout, attempt=attempt + 1)
                if attempt >= attempts:
                    raise VKError("TIMEOUT", f"Таймаут запроса к VK ({self.timeout:.0f} с)", stage=stage, retryable=True) from exc
            except requests.exceptions.ConnectionError as exc:
                last_exc = exc
                text = str(exc)
                code = "DNS_ERROR" if any(x in text for x in ("NameResolution", "getaddrinfo", "Name or service not known", "11001")) else "CONNECTION_ERROR"
                self.diag.emit(f"{stage}:http", False, round((time.perf_counter() - t0) * 1000, 1), error=code, host=host, attempt=attempt + 1)
                if attempt >= attempts:
                    raise VKError(code, "Ошибка подключения к VK" if code == "CONNECTION_ERROR" else "Не удалось разрешить домен VK (DNS)", stage=stage, retryable=True) from exc
            except requests.exceptions.RequestException as exc:
                last_exc = exc
                self.diag.emit(f"{stage}:http", False, round((time.perf_counter() - t0) * 1000, 1), error=type(exc).__name__, host=host, attempt=attempt + 1)
                if attempt >= attempts:
                    raise VKError("NETWORK_ERROR", "Сетевая ошибка при запросе к VK", stage=stage, retryable=True) from exc
            _wait_cancellable(0.4 * (attempt + 1), stage, cancel_event)
        raise VKError("NETWORK_ERROR", "Не удалось выполнить запрос к VK", stage=stage) from last_exc

    @staticmethod
    def _decode_text(resp: requests.Response) -> str:
        ctype = (resp.headers.get("content-type") or "").lower()
        if "windows-1251" in ctype:
            return resp.content.decode("cp1251", errors="replace")
        try:
            return resp.content.decode("utf-8-sig")
        except UnicodeDecodeError:
            return resp.content.decode("cp1251", errors="replace")

    def _post(self, url: str, data: dict[str, str], stage: str,
              cancel_event: Optional[threading.Event] = None) -> Any:
        resp = self._raw_request("POST", url, data=data, stage=stage, cancel_event=cancel_event)
        text = self._decode_text(resp).lstrip()
        if text.startswith("<!--"):
            text = text[4:]
        try:
            value = json.loads(text)
        except Exception as exc:
            raise VKError("INVALID_RESPONSE", "VK вернул не-JSON ответ", stage=stage) from exc
        code, message = _structured_refusal_from_json(value)
        if code:
            raise VKError(code, message or "Отказ VK", stage=stage, retryable=False)
        return value

    @staticmethod
    def _account_from_html(text: str) -> Optional[int]:
        m = re.search(r"window\.vk\s*=\s*\{", text)
        if not m:
            m = re.search(r"window\.vk\s*=\s*\{\s*", text)
        if not m:
            return None
        fragment = text[m.end():m.end() + 200000]
        # id должен быть на верхнем уровне; на практике он идёт одним из первых.
        head = fragment[:2000]
        mm = re.search(r"[\"']?id[\"']?\s*:\s*(\d+)", head)
        if mm:
            val = int(mm.group(1))
            return val if val > 0 else None
        return None

    def authenticate(self, cookies: Optional[list[dict[str, Any]]] = None) -> Optional[int]:
        """Проверяет сессию через m.vk.ru/audio, при необходимости vk.ru/audio."""
        previous_override = self._override_cookies
        if cookies is not None:
            self._override_cookies = filter_cookies(cookies)
        try:
            for url, route in ((MOBILE_AUDIO, "mobile"), (DESKTOP_AUDIO, "desktop")):
                try:
                    resp = self._raw_request("GET", url, stage="auth", retries=0, update_cookies=False)
                except AuthRequired:
                    continue
                html_text = self._decode_text(resp)
                account = self._account_from_html(html_text)
                if account:
                    self.account_id = account
                    self.route = route
                    if cookies is None:
                        try:
                            self.auth.update_from_response(resp.cookies)
                        except Exception:
                            pass
                    self.diag.emit("auth", True, account_id=account, route=route)
                    return account
            self.diag.emit("auth", False, error="not_authenticated")
            return None
        finally:
            if cookies is not None:
                self._override_cookies = previous_override

    def require_auth(self) -> int:
        if self.account_id is None and self.authenticate() is None:
            raise AuthRequired()
        assert self.account_id is not None
        return self.account_id

    # ---------- Поиск ----------
    def _search_first_page(self, query: str, count: int,
                           cancel_event: Optional[threading.Event] = None) -> tuple[list[Track], Optional[str], Optional[str], int]:
        account = self.require_auth()
        q = query.strip()
        if not q or len(q.encode("utf-8")) > 2048 or any(ord(c) < 32 for c in q):
            raise VKError("INVALID_QUERY", "Поисковый запрос пуст или слишком длинный", stage="search")
        count = max(1, min(count, 100))
        t0 = time.perf_counter()
        data = {
            "al": "1", "act": "section", "claim": "0", "is_layer": "0",
            "owner_id": str(account), "section": "search", "q": q, "count": str(count),
        }
        value = self._post(DESKTOP_AUDIO, data, "search", cancel_event=cancel_event)
        try:
            html_text = value["payload"][1][0]
            metadata = value["payload"][1][1]
        except (KeyError, IndexError, TypeError) as exc:
            raise VKError("INVALID_RESPONSE", "Неожиданная структура ответа поиска VK", stage="search") from exc
        playlist = None
        playlists = metadata.get("playlists") if isinstance(metadata, dict) else None
        if isinstance(playlists, list) and playlists:
            block_id = _search_block_id(html_text) if isinstance(html_text, str) else None
            if block_id:
                matches = [p for p in playlists if isinstance(p, dict) and p.get("type") == "search" and
                           (str(p.get("blockId")) == block_id or str(p.get("id")) == block_id)]
                playlist = next((p for p in matches if p.get("list")), matches[0] if matches else None)
            if playlist is None:
                candidates = [p for p in playlists if isinstance(p, dict) and p.get("type") == "search" and
                              isinstance(p.get("list"), list)]
                if candidates:
                    playlist = max(candidates, key=lambda p: (len(p.get("list") or []),
                                                              1 if p.get("hasMore") in (True, 1, "1") else 0))
        if playlist is None:
            playlist = metadata.get("playlist") if isinstance(metadata, dict) else None
        if not isinstance(playlist, dict):
            # Пустой результат поиска VK может не содержать блок треков.
            self.diag.emit("search", True, round((time.perf_counter() - t0) * 1000, 1), query_len=len(q), tracks=0)
            return [], None, None, account
        tracks = parse_tracks(playlist.get("list"))
        next_offset: Optional[str] = None
        if playlist.get("hasMore") in (True, 1, "1") and playlist.get("nextOffset") not in (None, ""):
            next_offset = str(playlist.get("nextOffset"))
        owner = _int(playlist.get("ownerId")) or account
        playlist_id = str(playlist.get("id")) if playlist.get("id") is not None else None
        ms = round((time.perf_counter() - t0) * 1000, 1)
        self.diag.emit("search", True, ms, query_len=len(q), tracks=len(tracks), next_offset=bool(next_offset))
        return tracks, next_offset, playlist_id, owner

    def _search_next_page(self, owner: int, playlist_id: str, offset: str, count: int,
                          cancel_event: Optional[threading.Event] = None) -> tuple[list[Track], Optional[str]]:
        data = {
            "al": "1", "act": "load_section", "owner_id": str(owner),
            "playlist_id": playlist_id, "offset": str(offset), "type": "search", "count": str(max(1, min(count, 100))),
        }
        value = self._post(DESKTOP_AUDIO, data, "search", cancel_event=cancel_event)
        if not isinstance(value, dict) or (isinstance(value.get("payload"), list) and value["payload"] and value["payload"][0] not in (0, None)):
            raise VKError("INVALID_RESPONSE", "VK отклонил загрузку следующей страницы поиска", stage="search")
        payload = value.get("payload")
        data_obj = None
        try:
            first = payload[1][0]
            if isinstance(first, dict):
                data_obj = first
            elif isinstance(first, list) and first and isinstance(first[0], dict):
                data_obj = first[0]
        except (TypeError, IndexError):
            data_obj = None
        if data_obj is None:
            raise VKError("INVALID_RESPONSE", "Пустая страница поиска VK", stage="search")
        tracks = parse_tracks(data_obj.get("list"))
        nxt = str(data_obj.get("nextOffset")) if data_obj.get("hasMore") in (True, 1, "1") and data_obj.get("nextOffset") not in (None, "") else None
        if nxt == str(offset):
            nxt = None
        self.diag.emit("search", True, tracks=len(tracks), next_offset=bool(nxt), page=2)
        return tracks, nxt

    def search(self, query: str, limit: int = 20, offset: int = 0,
               cancel_event: Optional[threading.Event] = None) -> SearchResult:
        """Search with on-demand pagination; next pages are fetched only when requested."""
        limit = max(1, min(int(limit), 500))
        offset = max(0, int(offset))
        tracks, next_offset, playlist_id, owner = self._search_first_page(
            query, min(100, max(limit, 20)), cancel_event=cancel_event)
        all_tracks = list(tracks)
        cursor = next_offset
        while cursor is not None and playlist_id is not None and len(all_tracks) < offset + limit:
            if cancel_event is not None and cancel_event.is_set():
                raise VKError("CANCELLED", "Поиск отменён", stage="search", retryable=False)
            more, cursor = self._search_next_page(
                owner, playlist_id, cursor, min(100, max(limit - len(all_tracks), 1)),
                cancel_event=cancel_event)
            if not more:
                if cursor is None:
                    break
                continue
            all_tracks.extend(more)
        selected = all_tracks[offset:offset + limit]
        next_out = cursor
        if len(all_tracks) > offset + limit:
            next_out = cursor
        self._remember(selected)
        return SearchResult(tracks=selected, total_returned=len(selected), next_offset=next_out, query=query.strip())

    # ---------- Свои аудиозаписи ----------
    def my_tracks(self, limit: int = 50, offset: int = 0,
                  cancel_event: Optional[threading.Event] = None) -> SearchResult:
        if cancel_event is not None and cancel_event.is_set():
            raise VKError("CANCELLED", "Запрос отменён", stage="library", retryable=False)
        account = self.require_auth()
        limit = max(1, min(int(limit), 500))
        offset = max(0, int(offset))
        collected: list[Track] = []
        cursor = offset
        route = self.route or "desktop"
        while len(collected) < limit:
            if cancel_event is not None and cancel_event.is_set():
                raise VKError("CANCELLED", "Запрос отменён", stage="library", retryable=False)
            need = limit - len(collected)
            data: dict[str, str] = {
                "act": "load_section", "owner_id": str(account), "playlist_id": "-1",
                "offset": str(cursor), "type": "playlist", "is_loading_all": "0",
                "count": str(min(100, need)),
            }
            if route == "mobile":
                value = self._post(MOBILE_AUDIO, data, "library", cancel_event=cancel_event)
                try:
                    obj = value["data"][0]
                except Exception:
                    obj = None
                if not isinstance(obj, dict):
                    route = "desktop"
                    continue
            else:
                data["al"] = "1"
                value = self._post(DESKTOP_AUDIO, data, "library", cancel_event=cancel_event)
                try:
                    obj = value["payload"][1][0]
                except Exception:
                    obj = None
                if not isinstance(obj, dict):
                    raise VKError("INVALID_RESPONSE", "Неожиданная структура списка аудиозаписей VK", stage="library")
            page = parse_tracks(obj.get("list"))
            if not page:
                break
            take = page[:need]
            collected.extend(take)
            if len(page) > len(take):
                # VK вернул больше запрошенного: следующая страница начинается с offset + взятое.
                cursor = offset + len(collected)
                break
            if len(take) == need:
                cursor = offset + len(collected)
                break
            nxt = _int(obj.get("nextOffset")) if obj.get("hasMore") in (True, 1, "1") else None
            if nxt is None or nxt <= cursor:
                cursor = offset + len(collected)
                break
            cursor = nxt
        next_out = offset + len(collected) if len(collected) == limit else None
        self._remember(collected)
        self.diag.emit("library", True, tracks=len(collected), offset=offset, limit=limit, route=route)
        return SearchResult(tracks=collected, total_returned=len(collected), next_offset=next_out)

    # ---------- Плейлисты ----------
    def playlists(self) -> list[Playlist]:
        """Список собственных плейлистов через официальную веб-страницу VK в headless-браузере.

        Страница сама получает временный web-токен из cookie-сессии; токен не логируется
        и не сохраняется. Используется уже установленный Playwright.
        """
        account = self.require_auth()
        try:
            from playwright.sync_api import Error as PWError
            from playwright.sync_api import sync_playwright
        except Exception as exc:
            raise VKError("AUTH_NO_PLAYWRIGHT", "Playwright не установлен для загрузки плейлистов", stage="playlists") from exc
        pw_cookies = []
        for c in self.auth.cookies():
            item = {
                "name": c["name"], "value": c["value"], "domain": c["domain"],
                "path": c.get("path", "/"), "secure": bool(c.get("secure", False)),
                "httpOnly": bool(c.get("httpOnly", False)),
            }
            expires = c.get("expires")
            if isinstance(expires, (int, float)) and expires > 0:
                item["expires"] = float(expires)
            pw_cookies.append(item)
        found: dict[str, Any] = {}
        t0 = time.perf_counter()
        with sync_playwright() as p:
            browser = None
            for channel in ("msedge", "chrome"):
                try:
                    browser = p.chromium.launch(channel=channel, headless=True)
                    break
                except PWError:
                    continue
            if browser is None:
                raise VKError("AUTH_NO_BROWSER", "Не удалось запустить Edge/Chrome для загрузки плейлистов", stage="playlists")
            try:
                context = browser.new_context(viewport={"width": 1400, "height": 900}, user_agent=UA_DESKTOP)
                context.add_cookies(pw_cookies)
                page = context.new_page()

                def on_response(resp: Any) -> None:
                    if "catalog.getAudio" not in resp.url or "data" in found:
                        return
                    post = resp.request.post_data or ""
                    request_url = resp.request.url or ""
                    if "my_playlists" not in post and "my_playlists" not in request_url and "my_playlists" not in unquote(request_url):
                        return
                    try:
                        found["data"] = resp.json()
                    except Exception:
                        return

                page.on("response", on_response)
                page.goto(f"https://vk.ru/audios{account}?section=all", wait_until="domcontentloaded", timeout=45000)
                link = page.locator('a[href*="block=my_playlists"]')
                try:
                    link.first.wait_for(state="attached", timeout=15000)
                except PWError:
                    pass
                if link.count():
                    try:
                        link.first.click(timeout=8000)
                    except PWError:
                        pass
                deadline = time.time() + 20
                while "data" not in found and time.time() < deadline:
                    page.wait_for_timeout(300)
            except PWError as exc:
                raise VKError("PLAYLISTS_UNAVAILABLE", "Не удалось открыть страницу плейлистов VK", stage="playlists", details={"reason": sanitize(str(exc))[:300]}) from exc
            finally:
                try:
                    browser.close()
                except Exception:
                    pass
        body = found.get("data") or {}
        response = body.get("response") if isinstance(body, dict) else None
        items = response.get("playlists") if isinstance(response, dict) else None
        if not isinstance(items, list):
            raise VKError("INVALID_RESPONSE", "VK не вернул список плейлистов", stage="playlists")
        result: list[Playlist] = []
        seen: set[str] = set()
        for item in items:
            if not isinstance(item, dict):
                continue
            owner = _int(item.get("owner_id"))
            pid = _int(item.get("id"))
            if owner is None or pid is None:
                continue
            pl_id = f"{owner}_{pid}"
            if pl_id in seen:
                continue
            seen.add(pl_id)
            description = _text(item.get("description")) or None
            result.append(
                Playlist(
                    id=pl_id,
                    owner_id=owner,
                    title=_text(item.get("title")) or f"Плейлист {pid}",
                    description=description,
                    cover_url=_playlist_cover(item.get("photo")),
                    track_count=_int(item.get("count")),
                    _raw={"type": item.get("type")},
                )
            )
        self.diag.emit("playlists", True, round((time.perf_counter() - t0) * 1000, 1), count=len(result))
        return result

    def playlist_tracks(self, playlist_id: str, limit: int = 50, offset: int = 0) -> tuple[Optional[Playlist], SearchResult]:
        account = self.require_auth()
        raw_id = str(playlist_id).strip()
        owner, pid = account, None
        access_hash = ""
        if "_" in raw_id:
            left, right = raw_id.split("_", 1)
            owner, pid = (_int(left), _int(right))
        elif raw_id.lstrip("-").isdigit():
            pid = _int(raw_id)
        if owner is None or pid is None:
            raise VKError("INVALID_REQUEST", "Ожидается PLAYLIST_ID вида owner_playlist или номер плейлиста", stage="playlist")
        limit = max(1, min(int(limit), 500))
        offset = max(0, int(offset))
        tracks: list[Track] = []
        title = None
        cursor = 0
        page_owner = owner
        while len(tracks) < offset + limit:
            data = {
                "al": "1", "act": "load_section", "claim": "0", "owner_id": str(owner),
                "playlist_id": str(pid), "offset": str(cursor), "type": "playlist",
                "is_loading_all": "0", "is_preload": "0",
            }
            if access_hash:
                data["access_hash"] = access_hash
            value = self._post(DESKTOP_AUDIO, data, "playlist")
            if not isinstance(value, dict) or (isinstance(value.get("payload"), list) and value["payload"] and value["payload"][0] not in (0, None)):
                raise VKError("PLAYLIST_UNAVAILABLE", "Плейлист недоступен или не найден", stage="playlist")
            try:
                obj = value["payload"][1][0]
            except Exception as exc:
                raise VKError("INVALID_RESPONSE", "Неожиданная структура содержимого плейлиста", stage="playlist") from exc
            if not isinstance(obj, dict):
                raise VKError("PLAYLIST_UNAVAILABLE", "Плейлист недоступен или пуст", stage="playlist")
            page = parse_tracks(obj.get("list"))
            tracks.extend(page)
            if title is None:
                title = _text(obj.get("title")) or None
            nxt = _int(obj.get("nextOffset")) if obj.get("hasMore") else None
            if nxt is None or nxt <= cursor or not page:
                break
            cursor = nxt
        selected = tracks[offset:offset + limit]
        pl = Playlist(id=f"{page_owner}_{pid}", owner_id=page_owner, title=title or f"Плейлист {pid}", track_count=len(tracks) if len(tracks) < limit else None)
        self._remember(selected)
        self.diag.emit("playlist", True, tracks=len(selected), playlist=pl.id)
        return pl, SearchResult(tracks=selected, total_returned=len(selected), next_offset=(offset + limit) if len(tracks) > offset + limit else None)

    # ---------- Метаданные и аудиопоток ----------
    def album_title(self, track: Track) -> Optional[str]:
        if track.album:
            return track.album
        ref = track._album_ref
        if not ref:
            return None
        if ref in self._album_cache:
            return self._album_cache[ref]
        self.require_auth()
        ao, ai, ah = ref
        data = {
            "al": "1", "act": "load_section", "claim": "0", "owner_id": str(ao),
            "playlist_id": str(ai), "access_hash": ah, "offset": "0",
            "type": "playlist", "is_loading_all": "0", "is_preload": "0",
        }
        try:
            value = self._post(DESKTOP_AUDIO, data, "metadata")
            obj = value["payload"][1][0]
            if _int(obj.get("ownerId")) != ao or _int(obj.get("id")) != ai:
                title = None
            else:
                title = _text(obj.get("title")) or None
        except Exception:
            title = None
        self._album_cache[ref] = title
        track.album = title
        return title

    def enrich_albums(self, tracks: list[Track], max_lookups: int = 4) -> None:
        seen = 0
        for t in tracks:
            if t._album_ref and not t.album:
                if t._album_ref not in self._album_cache:
                    if seen >= max_lookups:
                        continue
                    seen += 1
                self.album_title(t)

    def resolve_audio(self, track: Track) -> ResolvedAudio:
        account = self.require_auth()
        if not track._hashes:
            raise TrackUnavailable("Для трека нет ключа воспроизведения (трек недоступен)")
        t0 = time.perf_counter()
        if self.route == "desktop":
            url = DESKTOP_AUDIO
            fields = {"act": "reload_audio", "ids": track._hashes, "al": "1"}
        else:
            url = MOBILE_AUDIO
            fields = {"act": "reload_audio", "ids": track._hashes}
        value = self._post(url, fields, "resolve")
        raw = None
        if self.route == "desktop":
            try:
                outer = value["payload"][1][0]
                row = outer[0] if isinstance(outer, list) and outer and isinstance(outer[0], list) else outer
                if isinstance(row, list) and _int(row[0]) == track.audio_id and _int(row[1]) == track.owner_id:
                    raw = row[2]
            except Exception:
                raw = None
        else:
            try:
                row = value["data"][0][0]
                if isinstance(row, list) and _int(row[0]) == track.audio_id and _int(row[1]) == track.owner_id:
                    raw = row[2]
            except Exception:
                raw = None
        if not isinstance(raw, str) or not raw:
            raise TrackUnavailable("VK не вернул ссылку на аудиопоток (трек недоступен или удалён)")
        decoded, fmt = decode_audio_url(raw, account)
        ms = round((time.perf_counter() - t0) * 1000, 1)
        self.diag.emit("resolve", True, ms, format=fmt, media_host=urlsplit(decoded).hostname)
        return ResolvedAudio(url=decoded, format=fmt)
