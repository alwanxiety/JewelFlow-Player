import os
import sys
import re
import json
import base64
import ctypes
import shutil
import tempfile
import threading
import time
import urllib.parse
import urllib.request
from collections import OrderedDict
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
import socket

from soundcloud_connection import (
    AUDIO_FORMAT, PROBE_QUERY, MediaUnavailable, SoundCloudConnection, failure_details,
)

BRIDGE_VERSION = "1.3.1"
DEFAULT_PORT = 19840

# ---------------------------------------------------------------------------
# Окружение и пути
# ---------------------------------------------------------------------------
if getattr(sys, 'frozen', False):
    BASE_DIR = os.path.dirname(os.path.abspath(sys.executable))
else:
    BASE_DIR = os.path.dirname(os.path.abspath(__file__))

import jewel_paths

_PATHS = jewel_paths.ensure_layout()
DATA_DIR = str(_PATHS["data_root"])
CACHE_DIR = str(_PATHS["music_yandex"])
SOUNDCLOUD_DIR = str(_PATHS["music_soundcloud"])
VK_MUSIC_DIR = str(_PATHS["music_vk"])
COVERS_DIR = str(_PATHS["cache_covers"])
KEY_FILE = str(_PATHS["config_root"] / "ym_bridge.key")


def _appdata_dir() -> str:
    path = str(_PATHS["data_root"])
    os.makedirs(path, exist_ok=True)
    return path


# Защищённое хранение токена в пользовательском профиле (DPAPI, формат YMT1).
YANDEX_TOKEN_MAGIC = b"YMT1"
YANDEX_TOKEN_ENTROPY = b"JewelFlow/YandexToken/v1"
YANDEX_TOKEN_DESCRIPTION = "JewelFlow Yandex Music Token"
TOKEN_FILE = os.path.join(_appdata_dir(), "ym_token.dat")

# Старые пути только для чтения/миграции (чтобы пользователь не потерял токен).
LEGACY_TOKEN_FILES = [
    os.path.join(_appdata_dir(), "ym_token.txt"),
    os.path.join(DATA_DIR, "ym_token.txt"),
    os.path.join(BASE_DIR, "ym_token.txt"),
    os.path.join(os.path.dirname(BASE_DIR), "ym_token.txt"),
    os.path.join(BASE_DIR, "..", "cmake-build-release", "ym_token.txt"),
    os.path.join(BASE_DIR, "..", "cmake-build-debug", "ym_token.txt"),
]

os.makedirs(CACHE_DIR, exist_ok=True)
os.makedirs(SOUNDCLOUD_DIR, exist_ok=True)
os.makedirs(VK_MUSIC_DIR, exist_ok=True)
os.makedirs(COVERS_DIR, exist_ok=True)

try:
    import mutagen
    from mutagen.mp3 import MP3
    from mutagen.id3 import ID3, TIT2, TPE1, TALB, APIC, USLT, ID3NoHeaderError
except ImportError as e:
    print(f"Error importing dependencies: {e}", file=sys.stderr)
    sys.exit(1)

# yandex_music is imported lazily on first use to keep bridge startup fast.
Client = None
NetworkError = None
TimedOutError = None
UnauthorizedError = None
_YANDEX_CLIENT_CLASS = None
_YANDEX_IMPORT_LOCK = threading.Lock()


def _yandex_client_class():
    global _YANDEX_CLIENT_CLASS
    if Client is not None:
        return Client
    if _YANDEX_CLIENT_CLASS is None:
        with _YANDEX_IMPORT_LOCK:
            if _YANDEX_CLIENT_CLASS is None:
                from yandex_music import Client as _YandexClient
                _YANDEX_CLIENT_CLASS = _YandexClient
    return _YANDEX_CLIENT_CLASS


def _ensure_yandex_exceptions():
    global NetworkError, TimedOutError, UnauthorizedError
    if NetworkError is not None and TimedOutError is not None and UnauthorizedError is not None:
        return
    with _YANDEX_IMPORT_LOCK:
        if NetworkError is None or TimedOutError is None or UnauthorizedError is None:
            from yandex_music.exceptions import NetworkError as _NetworkError
            from yandex_music.exceptions import TimedOutError as _TimedOutError
            from yandex_music.exceptions import UnauthorizedError as _UnauthorizedError
            NetworkError, TimedOutError, UnauthorizedError = _NetworkError, _TimedOutError, _UnauthorizedError

os.environ.setdefault("JEWELFLOW_VK_DATA", os.path.join(_appdata_dir(), "VK"))
os.environ.setdefault("JEWELFLOW_MUSIC_VK", VK_MUSIC_DIR)
os.environ.setdefault("JEWELFLOW_COVERS_DIR", COVERS_DIR)
try:
    from vk_music.service import VKService
    from vk_music.diagnostics import AuthRequired as VKAuthRequired
    from vk_music.diagnostics import TrackUnavailable as VKTrackUnavailable
    from vk_music.diagnostics import VKError as VKServiceError
except ImportError as e:
    print(f"Error importing VK Music dependencies: {e}", file=sys.stderr)
    sys.exit(1)

_VK_AUTH_ERROR_CODES = frozenset({
    "AUTH_REQUIRED",
    "AUTH_SESSION_EXPIRED",
    "SESSION_EXPIRED",
    "AUTH_INVALID_SESSION",
    "INVALID_SESSION",
    "SESSION_INVALID",
})


def _vk_error_payload(exc, fallback_message, *, default_status=502, fallback_code="VK_ERROR"):
    code = str(getattr(exc, "code", "") or fallback_code)
    message = str(getattr(exc, "message", "") or fallback_message)
    payload = {"status": "error", "code": code, "message": message}
    details = getattr(exc, "details", None) or {}
    if isinstance(details, dict) and details.get("retry_after") is not None:
        try:
            payload["retry_after"] = float(details["retry_after"])
        except (TypeError, ValueError):
            pass
    http_status = getattr(exc, "http_status", None)
    if http_status:
        try:
            payload["http_status"] = int(http_status)
        except (TypeError, ValueError):
            pass
    if isinstance(exc, VKAuthRequired) or code in _VK_AUTH_ERROR_CODES:
        payload["session_expired"] = True
        payload["auth_required"] = True
        return payload, 401
    if code == "RATE_LIMITED":
        return payload, 429
    if isinstance(exc, VKTrackUnavailable):
        return payload, 404
    return payload, default_status


# ---------------------------------------------------------------------------
# Общий секрет C++ <-> Python (защита локального HTTP-порта от CSRF)
# ---------------------------------------------------------------------------
def load_bridge_key() -> str:
    try:
        with open(KEY_FILE, "r", encoding="utf-8") as f:
            return f.read().strip()
    except Exception:
        return ""


BRIDGE_KEY = load_bridge_key()


def configure_helper_hash() -> None:
    """Хэш доверенного SoundCloudNetworkHelper.exe, переданный плеером при запуске."""
    args = sys.argv[1:]
    for index, arg in enumerate(args):
        value = ""
        if arg == "--helper-sha256" and index + 1 < len(args):
            value = args[index + 1]
        elif arg.startswith("--helper-sha256="):
            value = arg.split("=", 1)[1]
        else:
            continue
        value = value.strip().lower()
        if re.fullmatch(r"[0-9a-f]{64}", value):
            os.environ["JEWELFLOW_HELPER_SHA256"] = value
            return


configure_helper_hash()

# Клиент yandex_music не потокобезопасен при переавторизации:
# все замены g_client выполняются под этим замком.
CLIENT_LOCK = threading.RLock()
_VK_SEARCH_LOCK = threading.Lock()
_VK_SEARCH_CANCEL = None
THUMBNAIL_LOCK = threading.Lock()
THUMBNAIL_URLS = OrderedDict()
THUMBNAIL_LIMIT = 512
THUMBNAIL_MAX_BYTES = 512 * 1024


def remember_thumbnail(track_id, track):
    if not re.fullmatch(r"[0-9]{1,20}", track_id):
        return False
    items = [track] + (track.albums[:1] if track.albums else [])
    for item in items:
        if not getattr(item, "cover_uri", None):
            continue
        try:
            url = item.get_cover_url("100x100")
            if not url.startswith("https://"):
                url = "https://" + url
            host = urllib.parse.urlsplit(url).hostname
            if host not in ("avatars.yandex.net", "avatars.mds.yandex.net", "music-avatars.music.yandex.net"):
                continue
        except (AttributeError, ValueError, TypeError):
            continue
        with THUMBNAIL_LOCK:
            THUMBNAIL_URLS[track_id] = url
            THUMBNAIL_URLS.move_to_end(track_id)
            if len(THUMBNAIL_URLS) > THUMBNAIL_LIMIT:
                THUMBNAIL_URLS.popitem(last=False)
        break
    # A cached image can still be available when the catalog omits its cover.
    return True


SOUNDCLOUD_LOCK = threading.Lock()
SOUNDCLOUD_CONNECTION = SoundCloudConnection(BASE_DIR, os.path.join(_appdata_dir(), "SoundCloud"))
SOUNDCLOUD_TRACKS = OrderedDict()
DOWNLOAD_JOBS = {}
DOWNLOAD_LOCK = threading.Lock()
VK_SERVICE = VKService()


def search_soundcloud(query):
    def search(proxy):
        with SOUNDCLOUD_CONNECTION.client(proxy, extract_flat="in_playlist") as client:
            return client.extract_info("scsearch20:" + query, download=False)

    response = SOUNDCLOUD_CONNECTION.run("search", search)
    results = []
    for track in response.get("entries") or []:
        if not track:
            continue
        track_id = str(track.get("id") or "")
        url = track.get("webpage_url") or track.get("url") or ""
        if not re.fullmatch(r"[0-9]{1,20}", track_id) or not track.get("title"):
            continue
        if not url.startswith(("https://soundcloud.com/", "https://api.soundcloud.com/", "https://api-v2.soundcloud.com/")):
            continue
        track_id = "sc_" + track_id
        images = track.get("thumbnails") or []
        # Pick an image close to the rendered size. Original artwork can be unavailable or oversized.
        def artwork_candidates(size):
            candidates = sorted(images, key=lambda image: abs((image.get("width") or 0) - size))
            return tuple(dict.fromkeys(candidate for candidate in
                                       [*(image.get("url") for image in candidates), track.get("thumbnail")]
                                       if candidate and soundcloud_artwork_url(candidate)))[:3]
        cover = artwork_candidates(200)
        full_cover = artwork_candidates(500)
        row = {"id": track_id, "title": track["title"],
               "artist": track.get("uploader") or track.get("artist") or "",
               "duration": int(track.get("duration") or 0), "has_thumbnail": bool(cover)}
        with SOUNDCLOUD_LOCK:
            SOUNDCLOUD_TRACKS[track_id] = (url, cover, row, full_cover)
            SOUNDCLOUD_TRACKS.move_to_end(track_id)
            if len(SOUNDCLOUD_TRACKS) > 512:
                SOUNDCLOUD_TRACKS.popitem(last=False)
        results.append(row)
    return results


def download_soundcloud(track_id, progress=lambda value: None):
    with SOUNDCLOUD_LOCK:
        track = SOUNDCLOUD_TRACKS.get(track_id)
    if not track:
        raise RuntimeError("Повторите поиск трека в SoundCloud")
    url, _, row, _ = track
    def on_progress(event):
        total = event.get("total_bytes") or event.get("total_bytes_estimate")
        if total and event.get("status") == "downloading":
            progress(min(95, int(event.get("downloaded_bytes", 0) * 95 / total)))
        elif event.get("status") == "finished":
            progress(95)

    with tempfile.TemporaryDirectory(dir=SOUNDCLOUD_DIR) as temporary:
        def download(proxy, known):
            attempt = tempfile.mkdtemp(dir=temporary)
            with SOUNDCLOUD_CONNECTION.client(
                proxy, downloader=True, noplaylist=True, format=AUDIO_FORMAT, fixup="never",
                socket_timeout=8 if known else 5, retries=1 if known else 0,
                fragment_retries=1 if known else 0,
                continuedl=False, skip_unavailable_fragments=False,
                progress_hooks=[on_progress],
                outtmpl=os.path.join(attempt, "audio.%(ext)s"),
            ) as client:
                try:
                    info = client.extract_info(url, download=False, process=False)
                except Exception as error:
                    error.soundcloud_step = "resolve"
                    raise
                formats = info.get("formats") or []
                if formats and all(item.get("format_id", "").endswith("preview") for item in formats):
                    raise RuntimeError("SoundCloud предоставляет только превью этого трека")
                if not formats:
                    raise RuntimeError("SoundCloud не предоставляет аудио для этого трека")
                try:
                    result = client.process_ie_result(info, download=True)
                except Exception as error:
                    error.soundcloud_step = "transfer"
                    raise
            ext = result.get("ext")
            source = os.path.join(attempt, "audio." + ext) if ext in ("mp3", "m4a") else ""
            try:
                audio = mutagen.File(source) if source and os.path.isfile(source) else None
            except mutagen.MutagenError as error:
                raise MediaUnavailable("Неполный аудиофайл") from error
            # Fragmented M4A can have a zero duration in its initial metadata.
            if audio is None or (ext == "mp3" and audio.info.length <= 0):
                raise MediaUnavailable("SoundCloud не вернул аудиофайл")
            return result, ext, source

        info, ext, source = SOUNDCLOUD_CONNECTION.run("audio", download, use_discovery_budget=True)
        cover_path = fetch_thumbnail(track_id, full_size=True) or fetch_thumbnail(track_id)
        cover_bytes = None
        if cover_path:
            with open(cover_path, "rb") as cover:
                cover_bytes = cover.read()
        _write_tags(source, ext, row["title"], row["artist"], "", cover_bytes)
        final = os.path.join(SOUNDCLOUD_DIR, track_id + "." + ext)
        os.replace(source, final)
    return {**row, "duration": int(info.get("duration") or row["duration"]),
            "status": "ok", "path": final, "cover_path": cover_path}


def download_status(track_id, soundcloud=False):
    if not re.fullmatch(r"sc_[0-9]{1,20}" if soundcloud else r"[0-9]{1,20}", track_id):
        return {"status": "error", "message": "Некорректный трек"}

    def publish_progress(value):
        with DOWNLOAD_LOCK:
            job = DOWNLOAD_JOBS.get(track_id)
            if job is None:
                return
            job["progress"] = max(job["progress"], value)
            job["updated"] = time.monotonic()

    def download():
        try:
            if soundcloud:
                result = download_soundcloud(track_id, publish_progress)
            else:
                result = download_and_tag_track(track_id, publish_progress)
                result["status"] = "ok"
        except RuntimeError as error:
            result = {"status": "error", "message": str(error)}
        except Exception as error:
            catalog = "SoundCloud" if soundcloud else "Яндекс Музыки"
            result = {"status": "error", "message": f"Не удалось скачать аудио из {catalog}"}
            if soundcloud:
                result["message"] += f" ({type(error).__name__})"
        with DOWNLOAD_LOCK:
            result["updated"] = time.monotonic()
            DOWNLOAD_JOBS[track_id] = result

    with DOWNLOAD_LOCK:
        now = time.monotonic()
        # Клиент мог перестать опрашивать задачу (таймаут/выход) — не копим
        # брошенные результаты вечно, иначе через 16 задач новые скачивания блокируются.
        stale = [key for key, job in DOWNLOAD_JOBS.items()
                 if job.get("status") != "pending" and now - job.get("updated", now) > 600]
        for key in stale:
            DOWNLOAD_JOBS.pop(key, None)
        result = DOWNLOAD_JOBS.get(track_id)
        if result is not None:
            if result["status"] != "pending":
                DOWNLOAD_JOBS.pop(track_id)
            return dict(result)
        if len(DOWNLOAD_JOBS) >= 16:
            return {"status": "error", "message": "Слишком много скачиваний"}
        DOWNLOAD_JOBS[track_id] = {"status": "pending", "progress": -1, "updated": now}

    threading.Thread(target=download, daemon=True).start()
    return {"status": "pending", "progress": -1}


def soundcloud_artwork_url(url):
    address = urllib.parse.urlsplit(url)
    return (address.scheme == "https" and address.hostname is not None
            and address.hostname.endswith(".sndcdn.com"))


def fetch_thumbnail(track_id, *, full_size=False):
    if track_id.startswith("vk_"):
        try:
            return VK_SERVICE.fetch_cover_path(track_id)
        except Exception:
            return ""
    is_soundcloud = track_id.startswith("sc_")
    if not re.fullmatch(r"(?:sc_)?[0-9]{1,20}", track_id):
        return ""
    filename = os.path.join(COVERS_DIR, ("sc_cover_" if full_size else "ym_thumb_") + track_id + ".jpg")
    try:
        if 100 < os.path.getsize(filename) <= THUMBNAIL_MAX_BYTES:
            return filename
    except OSError:
        pass
    if is_soundcloud:
        with SOUNDCLOUD_LOCK:
            track = SOUNDCLOUD_TRACKS.get(track_id)
        urls = track[3 if full_size else 1] if track else ()
        if not urls:
            return ""
    else:
        with THUMBNAIL_LOCK:
            url = THUMBNAIL_URLS.get(track_id)
        if not url:
            return ""

    temporary = None
    try:
        if is_soundcloud:
            from yt_dlp.networking import Request
            from yt_dlp.networking.exceptions import RequestError
            def read_artwork(proxy):
                last_error = None
                with SOUNDCLOUD_CONNECTION.client(proxy, socket_timeout=2.5) as client:
                    for url in urls:
                        try:
                            with client.urlopen(Request(url, headers={"Referer": "https://soundcloud.com/"})) as response:
                                if (soundcloud_artwork_url(response.url) and
                                        response.headers.get("Content-Type", "").lower().startswith("image/")):
                                    data = response.read(THUMBNAIL_MAX_BYTES + 1)
                                    if 100 < len(data) <= THUMBNAIL_MAX_BYTES:
                                        return data
                        except RequestError as error:
                            last_error = error
                            if getattr(error, "status", None) not in (404, 410):
                                raise
                raise MediaUnavailable("Обложка недоступна") from last_error

            data = SOUNDCLOUD_CONNECTION.run("artwork", read_artwork)
        else:
            request = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"})
            with urllib.request.urlopen(request, timeout=3.5) as response:
                data = response.read(THUMBNAIL_MAX_BYTES + 1)
        if not 100 < len(data) <= THUMBNAIL_MAX_BYTES:
            return ""
        with tempfile.NamedTemporaryFile(dir=COVERS_DIR, delete=False) as output:
            temporary = output.name
            output.write(data)
        os.replace(temporary, filename)
        temporary = None
        return filename
    except Exception:
        return ""
    finally:
        if temporary is not None:
            try:
                os.unlink(temporary)
            except OSError:
                pass

g_client = None
g_is_authenticated = False
g_user_name = ""
g_auth_epoch = 0
g_logout_blocked = False
g_last_logout_generation = 0


# ---------------------------------------------------------------------------
# Токен
# ---------------------------------------------------------------------------
def _yandex_dpapi(data: bytes, decrypt: bool = False) -> bytes:
    from ctypes import wintypes

    class DATA_BLOB(ctypes.Structure):
        _fields_ = [("cbData", wintypes.DWORD), ("pbData", ctypes.POINTER(ctypes.c_byte))]

    def blob(raw: bytes):
        buf = ctypes.create_string_buffer(raw, len(raw))
        return DATA_BLOB(len(raw), ctypes.cast(buf, ctypes.POINTER(ctypes.c_byte))), buf

    src, _src_buf = blob(data)
    entropy, _entropy_buf = blob(YANDEX_TOKEN_ENTROPY)
    out = DATA_BLOB()
    crypt32 = ctypes.windll.crypt32
    kernel32 = ctypes.windll.kernel32
    if decrypt:
        ok = crypt32.CryptUnprotectData(ctypes.byref(src), None, ctypes.byref(entropy),
                                        None, None, 0, ctypes.byref(out))
    else:
        ok = crypt32.CryptProtectData(ctypes.byref(src), YANDEX_TOKEN_DESCRIPTION,
                                      ctypes.byref(entropy), None, None, 0, ctypes.byref(out))
    if not ok:
        raise OSError("Windows DPAPI operation failed")
    try:
        return ctypes.string_at(out.pbData, out.cbData)
    finally:
        kernel32.LocalFree(out.pbData)


def _decode_secure_token(raw: bytes) -> str:
    if not raw.startswith(YANDEX_TOKEN_MAGIC):
        return ""
    payload = json.loads(_yandex_dpapi(raw[len(YANDEX_TOKEN_MAGIC):], decrypt=True).decode("utf-8"))
    return str(payload.get("token", "")).strip()


def _read_secure_token() -> str:
    try:
        with open(TOKEN_FILE, "rb") as f:
            raw = f.read()
        return _decode_secure_token(raw)
    except FileNotFoundError:
        return ""
    except Exception as exc:
        print(f"[ym_bridge] Secure Yandex token read failed: {type(exc).__name__}")
        return ""


def _write_secure_token(token: str) -> None:
    payload = json.dumps({"token": token, "saved_at": int(time.time())}, ensure_ascii=False).encode("utf-8")
    encrypted = _yandex_dpapi(payload, decrypt=False)
    os.makedirs(os.path.dirname(TOKEN_FILE), exist_ok=True)
    tmp = TOKEN_FILE + ".tmp"
    try:
        with open(tmp, "wb") as f:
            f.write(YANDEX_TOKEN_MAGIC + encrypted)
            f.flush()
            os.fsync(f.fileno())
        with open(tmp, "rb") as f:
            if _decode_secure_token(f.read()) != token:
                raise OSError("Secure token verification failed")
        os.replace(tmp, TOKEN_FILE)
        if _read_secure_token() != token:
            raise OSError("Secure token verification failed")
    finally:
        try:
            if os.path.exists(tmp):
                os.remove(tmp)
        except OSError:
            pass


def _token_exists() -> bool:
    if os.path.exists(TOKEN_FILE):
        return True
    for path in LEGACY_TOKEN_FILES:
        if os.path.exists(path):
            try:
                if os.path.getsize(path) > 0:
                    return True
            except OSError:
                return True
    return False


def find_saved_token() -> str:
    if g_logout_blocked:
        return ""
    token = _read_secure_token()
    if token:
        return token
    for path in LEGACY_TOKEN_FILES:
        if not os.path.exists(path):
            continue
        try:
            with open(path, "r", encoding="utf-8") as f:
                legacy_token = f.read().strip()
            if not legacy_token:
                continue
            try:
                _write_secure_token(legacy_token)
                try:
                    os.remove(path)
                except Exception as exc:
                    print(f"[ym_bridge] Warning: cannot remove legacy Yandex token: {type(exc).__name__}")
            except Exception as exc:
                print(f"[ym_bridge] Warning: cannot migrate Yandex token: {type(exc).__name__}")
            return legacy_token
        except Exception as exc:
            print(f"[ym_bridge] Warning: cannot read legacy Yandex token: {type(exc).__name__}")
    return ""


def client_user_name(client):
    account = getattr(getattr(client, "me", None), "account", None)
    if account is None:
        return ""
    return account.full_name or account.login or ""


def init_yandex_client():
    global g_client, g_is_authenticated, g_user_name
    token = find_saved_token()
    with CLIENT_LOCK:
        epoch = g_auth_epoch
    client = _yandex_client_class()(token or None)
    with CLIENT_LOCK:
        if g_auth_epoch != epoch:
            return
        g_client = client
        g_is_authenticated = bool(token)
        g_user_name = ""
    if token:
        threading.Thread(target=restore_saved_account, args=(token, client, epoch), daemon=True).start()


def restore_saved_account(token, original_client, epoch):
    global g_client, g_is_authenticated, g_user_name
    _ensure_yandex_exceptions()
    try:
        verified = _yandex_client_class()(token).init(timeout=(3, 5))
    except UnauthorizedError:
        with CLIENT_LOCK:
            if g_auth_epoch == epoch and g_client is original_client:
                g_client = _yandex_client_class()()
                g_is_authenticated = False
        return
    except Exception as exc:
        print(f"[ym_bridge] Account lookup unavailable: {type(exc).__name__}")
        return

    with CLIENT_LOCK:
        if g_auth_epoch == epoch and g_client is original_client:
            g_client = verified
            g_is_authenticated = True
            g_user_name = client_user_name(verified)


def authenticate_yandex_token(token_val, generation=None):
    global g_client, g_is_authenticated, g_user_name, g_logout_blocked
    token_val = str(token_val or "").strip()
    match = re.search(r'access_token=([^&]+)', token_val)
    if match:
        token_val = match.group(1)
    token_val = token_val.strip()
    if not token_val:
        return {"status": "error", "message": "Токен не передан"}, 400
    try:
        request_generation = int(generation) if generation is not None else None
    except (TypeError, ValueError):
        request_generation = None
    with CLIENT_LOCK:
        if (request_generation is not None and
                request_generation < g_last_logout_generation):
            return {"status": "error", "message": "Авторизация отменена"}, 409
        epoch = g_auth_epoch
    try:
        c = _yandex_client_class()(token_val).init(timeout=(3, 8))
        name = client_user_name(c) or "Yandex User"
    except Exception as exc:
        print(f"[ym_bridge] Yandex authorization failed: {type(exc).__name__}")
        return {"status": "error", "message": "Ошибка авторизации"}, 400

    warning = ""
    with CLIENT_LOCK:
        if g_auth_epoch != epoch:
            return {"status": "error", "message": "Авторизация отменена"}, 409
        g_client = c
        g_is_authenticated = True
        g_user_name = name
        g_logout_blocked = False
        try:
            _write_secure_token(token_val)
            for path in LEGACY_TOKEN_FILES:
                try:
                    if os.path.exists(path):
                        os.remove(path)
                except Exception as exc:
                    print(f"[ym_bridge] Warning: cannot remove legacy Yandex token: {type(exc).__name__}")
        except Exception as exc:
            warning = "Не удалось сохранить токен на диск"
            print(f"[ym_bridge] Warning: cannot save Yandex token: {type(exc).__name__}")
    print(f"[ym_bridge] New login successful: {name}")
    result = {"status": "ok", "authenticated": True, "user": name}
    if warning:
        result["message"] = warning
    return result, 200




# ---------------------------------------------------------------------------
# Обложки
# ---------------------------------------------------------------------------
def get_track_cover_bytes(track, size='400x400'):
    # 1. Обложка самого трека через клиент
    try:
        if hasattr(track, 'download_cover_bytes'):
            b = track.download_cover_bytes(size)
            if b and len(b) > 300:
                return b
    except Exception:
        pass

    # 2. Обложка первого альбома трека
    if getattr(track, 'albums', None):
        for a in track.albums:
            try:
                if hasattr(a, 'download_cover_bytes'):
                    b = a.download_cover_bytes(size)
                    if b and len(b) > 300:
                        return b
            except Exception:
                pass

    # 3. Прямой URL через Yandex CDN
    uri = getattr(track, 'cover_uri', None)
    if not uri and getattr(track, 'albums', None) and len(track.albums) > 0:
        uri = getattr(track.albums[0], 'cover_uri', None)

    if uri:
        try:
            url = "https://" + uri.replace("%%", size)
            req = urllib.request.Request(url, headers={'User-Agent': 'Mozilla/5.0'})
            b = urllib.request.urlopen(req, timeout=5.0).read()
            if b and len(b) > 300:
                return b
        except Exception:
            pass

    return None


def fnv_cover_hash(artist: str, title: str) -> str:
    """Тот же алгоритм, что CoverFetcher::computeTrackCoverHash (C++):
    FNV-1a по всем байтам UTF-8, ASCII-буквы приводятся к нижнему регистру."""
    data = f"{artist}__{title}".encode("utf-8")
    h = 14695981039346656037
    for b in data:
        if 65 <= b <= 90:
            b += 32
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return f"{h:016x}"


# ---------------------------------------------------------------------------
# Скачивание и тегирование
# ---------------------------------------------------------------------------
_CODEC_EXT = {"mp3": "mp3", "flac": "flac", "ogg": "ogg", "aac": "m4a", "m4a": "m4a"}


def _find_cached_file(track_id: str):
    for ext in ("mp3", "flac", "ogg", "m4a"):
        p = os.path.join(CACHE_DIR, f"ym_{track_id}.{ext}")
        if os.path.exists(p) and os.path.getsize(p) > 20000:
            return p, ext
    return None, None


def _cover_mime(cover_bytes: bytes) -> str:
    if cover_bytes and cover_bytes[:8] == b"\x89PNG\r\n\x1a\n":
        return "image/png"
    if cover_bytes and cover_bytes[:3] == b"\xff\xd8\xff":
        return "image/jpeg"
    if cover_bytes and (cover_bytes[:2] == b"BM" or
                        (cover_bytes[:4] == b"RIFF" and cover_bytes[8:12] == b"WEBP")):
        raise RuntimeError("Unsupported cover format: JPEG or PNG required")
    return "image/jpeg"


def _id3_save_version(path: str) -> int:
    try:
        with open(path, "rb") as f:
            header = f.read(5)
        if len(header) >= 4 and header[:3] == b"ID3":
            major = header[3]
            if major == 3:
                return 3
            if major == 4:
                return 4
    except Exception:
        pass
    return 3


def _write_tags(path: str, ext: str, title: str, artist: str, album: str, cover_bytes, lyrics: str = ""):
    """Обновляет только переданные поля, сохраняя остальные теги и изображения."""
    if ext == "mp3":
        save_version = _id3_save_version(path)
        try:
            tags = ID3(path)
        except ID3NoHeaderError:
            tags = ID3()
        if title:
            tags.delall("TIT2")
            tags.add(TIT2(encoding=3, text=title))
        if artist:
            tags.delall("TPE1")
            tags.add(TPE1(encoding=3, text=artist))
        if album:
            tags.delall("TALB")
            tags.add(TALB(encoding=3, text=album))
        if cover_bytes:
            preserved_apic = [f for f in tags.getall("APIC") if getattr(f, "type", 3) != 3]
            used_descs = {getattr(f, "desc", "") for f in preserved_apic}
            new_desc = 'Cover'
            suffix = 2
            while new_desc in used_descs:
                new_desc = f'Cover {suffix}'
                suffix += 1
            new_apic = APIC(encoding=3, mime=_cover_mime(cover_bytes), type=3, desc=new_desc, data=cover_bytes)
            tags.setall("APIC", preserved_apic + [new_apic])
        if lyrics:
            preserved_uslt = [
                f for f in tags.getall("USLT")
                if not (getattr(f, "lang", "").lower() == "eng" and getattr(f, "desc", "") == "")
            ]
            new_uslt = USLT(encoding=3, lang='eng', desc='', text=lyrics)
            tags.setall("USLT", preserved_uslt + [new_uslt])
        tags.save(path, v2_version=save_version)
        return

    if ext == "flac":
        from mutagen.flac import FLAC, Picture
        audio = FLAC(path)
        if title:
            audio["title"] = title
        if artist:
            audio["artist"] = artist
        if album:
            audio["album"] = album
        if cover_bytes:
            preserved = [p for p in list(audio.pictures) if getattr(p, "type", 3) != 3]
            audio.clear_pictures()
            for pic in preserved:
                audio.add_picture(pic)
            pic = Picture()
            pic.type = 3
            pic.mime = _cover_mime(cover_bytes)
            pic.desc = "Cover"
            pic.data = cover_bytes
            audio.add_picture(pic)
        if lyrics:
            audio["lyrics"] = lyrics
        audio.save()
        return

    if ext == "ogg":
        from mutagen.oggvorbis import OggVorbis
        from mutagen.flac import Picture
        audio = OggVorbis(path)
        if title:
            audio["title"] = title
        if artist:
            audio["artist"] = artist
        if album:
            audio["album"] = album
        if cover_bytes:
            preserved = []
            for encoded in audio.get("metadata_block_picture", []):
                try:
                    pic = Picture(base64.b64decode(encoded))
                    if getattr(pic, "type", 3) != 3:
                        preserved.append(pic)
                except Exception:
                    pass
            new_pic = Picture()
            new_pic.type = 3
            new_pic.mime = _cover_mime(cover_bytes)
            new_pic.desc = "Cover"
            new_pic.data = cover_bytes
            preserved.append(new_pic)
            audio["metadata_block_picture"] = [
                base64.b64encode(pic.write()).decode("ascii") for pic in preserved
            ]
        if lyrics:
            audio["lyrics"] = lyrics
        audio.save()
        return

    if ext == "m4a":
        from mutagen.mp4 import MP4, MP4Cover
        audio = MP4(path)
        if title:
            audio["\xa9nam"] = [title]
        if artist:
            audio["\xa9ART"] = [artist]
        if album:
            audio["\xa9alb"] = [album]
        if cover_bytes:
            fmt = MP4Cover.FORMAT_PNG if _cover_mime(cover_bytes) == "image/png" else MP4Cover.FORMAT_JPEG
            new_cover = MP4Cover(cover_bytes, imageformat=fmt)
            existing = list(audio.get("covr", []))
            if len(existing) > 1:
                audio["covr"] = [new_cover] + existing[1:]
            else:
                audio["covr"] = [new_cover]
        if lyrics:
            existing_lyr = list(audio.get("\xa9lyr", []))
            if len(existing_lyr) > 1:
                audio["\xa9lyr"] = [lyrics] + existing_lyr[1:]
            else:
                audio["\xa9lyr"] = [lyrics]
        audio.save()
        return

    raise RuntimeError(f"Unsupported codec extension: {ext}")

def tag_local_file(audio_path: str, cover_path: str, lyrics: str, title="", artist="") -> dict:
    """Атомарно вшивает обложку/текст в локальный файл через временную копию."""
    if not os.path.isfile(audio_path):
        raise RuntimeError("Файл не найден")
    ext = os.path.splitext(audio_path)[1].lower().lstrip(".")
    if ext not in ("mp3", "flac", "ogg", "m4a"):
        raise RuntimeError(f"Формат .{ext} не поддерживается для записи тегов")

    cover_bytes = None
    if cover_path:
        if not os.path.isfile(cover_path):
            raise RuntimeError("Файл обложки не найден")
        if os.path.getsize(cover_path) > 20 * 1024 * 1024:
            raise RuntimeError("Обложка слишком большая")
        with open(cover_path, "rb") as f:
            cover_bytes = f.read()
        _cover_mime(cover_bytes)

    if not (cover_bytes or lyrics or title or artist):
        raise RuntimeError("Нечего вшивать: нет ни обложки, ни текста")

    tmp_path = audio_path + ".jewel_tmp." + str(os.getpid()) + "." + str(threading.get_ident()) + "." + ext
    try:
        shutil.copyfile(audio_path, tmp_path)
        _write_tags(tmp_path, ext, title, artist, "", cover_bytes, lyrics)
        if not os.path.isfile(tmp_path) or os.path.getsize(tmp_path) <= 0:
            raise RuntimeError("Запись тегов не создала корректный файл")
        # Проверяем именно контейнер/теги формата (аудиопоток не декодируем).
        if ext == "mp3":
            ID3(tmp_path)
        elif ext == "flac":
            from mutagen.flac import FLAC
            FLAC(tmp_path)
        elif ext == "ogg":
            from mutagen.oggvorbis import OggVorbis
            OggVorbis(tmp_path)
        elif ext == "m4a":
            from mutagen.mp4 import MP4
            MP4(tmp_path)
        os.replace(tmp_path, audio_path)
    finally:
        try:
            if os.path.exists(tmp_path):
                os.remove(tmp_path)
        except Exception:
            pass

    return {"status": "ok", "path": os.path.abspath(audio_path)}


def download_and_tag_track(track_id: str, progress=lambda value: None) -> dict:
    with CLIENT_LOCK:
        client = g_client
    if client is None:
        init_yandex_client()
        with CLIENT_LOCK:
            client = g_client
    if client is None:
        raise RuntimeError("Клиент Яндекс Музыки не инициализирован")

    cached_path, cached_ext = _find_cached_file(track_id)

    tracks = client.tracks([track_id], timeout=(3, 6))
    if not tracks:
        raise RuntimeError(f"Трек с ID {track_id} не найден в Яндекс Музыке")
    track = tracks[0]

    artists = [a.name for a in track.artists if a.name] if track.artists else []
    artist_str = ", ".join(artists) if artists else "Неизвестный исполнитель"
    album_str = track.albums[0].title if track.albums and track.albums[0].title else ""
    title_str = track.title or "Без названия"
    dur_sec = int(round((getattr(track, 'duration_ms', 0) or 0) / 1000.0))

    cover_path = os.path.join(COVERS_DIR, f"ym_cover_{track_id}.jpg")

    # Если трек уже скачан и содержит теги — возвращаем кэш.
    if cached_path:
        try:
            mf = mutagen.File(cached_path)
            if mf is not None and mf.tags:
                return {
                    "path": os.path.abspath(cached_path),
                    "cover_path": os.path.abspath(cover_path) if os.path.exists(cover_path) else "",
                    "title": title_str,
                    "artist": artist_str,
                    "album": album_str,
                    "duration": dur_sec,
                }
        except Exception:
            pass

    # Ищем наилучший доступный поток (приоритет MP3 с максимальным битрейтом)
    infos = track.get_download_info(timeout=(3, 6))
    if not infos:
        raise RuntimeError("Нет доступных ссылок для загрузки трека")

    best = max(infos, key=lambda x: (x.codec == 'mp3', x.bitrate_in_kbps or 0))
    codec = (best.codec or "mp3").lower()
    ext = _CODEC_EXT.get(codec, "mp3")

    final_path = os.path.join(CACHE_DIR, f"ym_{track_id}.{ext}")
    tmp_path = os.path.join(CACHE_DIR, f"ym_{track_id}.{ext}.tmp")

    if os.path.exists(tmp_path):
        try:
            os.remove(tmp_path)
        except Exception:
            pass

    try:
        direct_url = best.get_direct_link(timeout=(3, 6))
        with urllib.request.urlopen(direct_url, timeout=15) as response, open(tmp_path, "wb") as file:
            length = response.headers.get("Content-Length", "")
            total = int(length) if length.isdigit() else 0
            bytes_written = 0
            while chunk := response.read(64 * 1024):
                file.write(chunk)
                bytes_written += len(chunk)
                if total:
                    progress(min(95, bytes_written * 95 // total))
            if not bytes_written or (total and bytes_written != total):
                raise RuntimeError("Аудиофайл Яндекс Музыки загружен не полностью")
        progress(95)
    except Exception:
        if os.path.isfile(tmp_path):
            os.unlink(tmp_path)
        raise

    cover_bytes = get_track_cover_bytes(track, '400x400')

    try:
        _write_tags(tmp_path, ext, title_str, artist_str, album_str, cover_bytes)
    except Exception as e:
        print(f"[ym_bridge] Warning: tagging failed ({ext}): {e}")

    # Сохраняем обложку на диск для прямого доступа C++ OpenGL и SMTC
    saved_cover_path = ""
    try:
        if cover_bytes:
            with open(cover_path, "wb") as cf:
                cf.write(cover_bytes)
            saved_cover_path = os.path.abspath(cover_path)

            # Дублируем в FNV-кэш, который использует CoverFetcher (C++)
            fnv_path = os.path.join(COVERS_DIR, f"{fnv_cover_hash(artist_str, title_str)}.jpg")
            with open(fnv_path, "wb") as cf:
                cf.write(cover_bytes)
    except Exception as e:
        print(f"[ym_bridge] Warning: saving cover cache failed: {e}")

    # Атомарно заменяем файл
    try:
        os.replace(tmp_path, final_path)
    except Exception:
        if os.path.exists(tmp_path):
            try:
                os.remove(tmp_path)
            except Exception:
                pass
        raise

    return {
        "path": os.path.abspath(final_path),
        "cover_path": saved_cover_path,
        "title": title_str,
        "artist": artist_str,
        "album": album_str,
        "duration": dur_sec,
    }


# ---------------------------------------------------------------------------
# HTTP API
# ---------------------------------------------------------------------------
class YmBridgeHandler(BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        pass

    def _authorized(self) -> bool:
        # Браузерные запросы всегда содержат Origin — нативное приложение его не шлёт.
        if self.headers.get("Origin"):
            return False
        # Без ключа мост обязан отклонять всё: fail-closed, а не открытый порт.
        if len(BRIDGE_KEY) < 32:
            return False
        if self.headers.get("X-JewelFlow-Key", "") != BRIDGE_KEY:
            return False
        return True

    def send_json(self, data, status_code=200):
        body = json.dumps(data, ensure_ascii=False).encode('utf-8')
        try:
            self.send_response(status_code)
            self.send_header('Content-Type', 'application/json; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def do_POST(self):
        if not self._authorized():
            self.send_json({"status": "error", "message": "forbidden"}, 403)
            return
        parsed = urllib.parse.urlparse(self.path)
        if parsed.path != "/auth":
            self.send_json({"status": "error", "message": "not found"}, 404)
            return
        try:
            length = int(self.headers.get("Content-Length", "0") or "0")
        except ValueError:
            length = 0
        if length <= 0 or length > 65536:
            self.send_json({"status": "error", "message": "Токен не передан"}, 400)
            return
        try:
            body = self.rfile.read(length)
            data = json.loads(body.decode("utf-8"))
            token_val = data.get("token") or data.get("code") or ""
            generation = data.get("generation")
        except Exception:
            self.send_json({"status": "error", "message": "Некорректный запрос"}, 400)
            return
        result, status_code = authenticate_yandex_token(token_val, generation)
        self.send_json(result, status_code)

    def do_GET(self):
        global g_client, g_is_authenticated, g_user_name, g_auth_epoch, g_logout_blocked, g_last_logout_generation

        if not self._authorized():
            self.send_json({"status": "error", "message": "forbidden"}, 403)
            return

        parsed = urllib.parse.urlparse(self.path)
        path = parsed.path
        query = urllib.parse.parse_qs(parsed.query)

        if path == "/status":
            vk_state = VK_SERVICE.status()
            with CLIENT_LOCK:
                self.send_json({
                    "status": "ok",
                    "authenticated": g_is_authenticated,
                    "user": g_user_name,
                    "token_exists": _token_exists(),
                    "vk_authenticated": bool(vk_state.get("authenticated")),
                    "vk_account_id": int(vk_state.get("account_id") or 0),
                    "vk_user": vk_state.get("user", ""),
                    "vk_message": vk_state.get("message", ""),
                    "vk_busy": bool(vk_state.get("busy")),
                    "vk_session_expired": bool(vk_state.get("session_expired")),
                    "vk_retry_after": float(vk_state.get("retry_after", 0.0) or 0.0),
                    "vk_stopped": bool(vk_state.get("stopped")),
                    "vk_last_code": str(vk_state.get("last_code") or ""),
                    "vk_stopped_message": str(vk_state.get("stopped_message") or ""),
                    "bridge_version": BRIDGE_VERSION,
                    "pid": os.getpid(),
                    "features": ["tag", "shutdown", "soundcloud", "vk", "vk_library"],
                })
            return

        if path == "/shutdown":
            self.send_json({"status": "ok"})
            threading.Thread(target=self.server.shutdown, daemon=True).start()
            return

        if path == "/auth":
            self.send_json({"status": "error", "message": "Используйте POST /auth"}, 405)
            return

        if path == "/logout":
            generation_raw = query.get("generation", [""])[0]
            with CLIENT_LOCK:
                try:
                    generation = int(generation_raw) if generation_raw else None
                except (TypeError, ValueError):
                    generation = None
                if generation is not None and generation > g_last_logout_generation:
                    g_last_logout_generation = generation
                g_auth_epoch += 1
                g_client = _yandex_client_class()()
                g_is_authenticated = False
                g_user_name = ""
                g_logout_blocked = True
            failed = 0
            for path in [TOKEN_FILE] + LEGACY_TOKEN_FILES:
                if not os.path.exists(path):
                    continue
                try:
                    os.remove(path)
                except Exception:
                    failed += 1
                    # Не оставляем старый токен доступным для чтения после выхода.
                    try:
                        with open(path, "w", encoding="utf-8"):
                            pass
                    except Exception:
                        pass
            if failed:
                print(f"[ym_bridge] Warning: failed to remove {failed} saved Yandex token file(s)")
                self.send_json({
                    "status": "error",
                    "authenticated": False,
                    "message": "Не удалось удалить сохранённый токен Яндекса. Войдите снова или удалите файл вручную.",
                }, 500)
            else:
                self.send_json({"status": "ok", "authenticated": False})
            return

        if path == "/vk/auth":
            source_path = query.get("path", [""])[0].strip()
            if not source_path:
                self.send_json({"status": "error", "message": "Файл сессии не выбран"}, 400)
                return
            try:
                state = VK_SERVICE.import_session(source_path)
                self.send_json({"status": "ok", "authenticated": state["authenticated"],
                                "account_id": int(state.get("account_id") or 0),
                                "user": state["user"], "message": state["message"],
                                "busy": state["busy"],
                                "vk_session_expired": bool(state.get("session_expired")),
                                "retry_after": float(state.get("retry_after", 0.0) or 0.0)})
            except VKServiceError as exc:
                payload, status_code = _vk_error_payload(
                    exc, "Не удалось подключить VK", default_status=400)
                state = VK_SERVICE.status()
                payload["authenticated"] = bool(state.get("authenticated"))
                payload["vk_session_expired"] = bool(state.get("session_expired"))
                payload["session_expired"] = payload["vk_session_expired"]
                self.send_json(payload, status_code)
            except Exception:
                self.send_json({"status": "error", "message": "Не удалось подключить VK"}, 500)
            return

        if path == "/vk/login":
            try:
                state = VK_SERVICE.start_browser_login()
                self.send_json({"status": "ok", "authenticated": state["authenticated"],
                                "account_id": int(state.get("account_id") or 0),
                                "user": state["user"], "message": state["message"],
                                "busy": state["busy"],
                                "vk_session_expired": bool(state.get("session_expired")),
                                "retry_after": float(state.get("retry_after", 0.0) or 0.0)})
            except VKServiceError as exc:
                payload, status_code = _vk_error_payload(
                    exc, "Не удалось запустить вход VK через браузер", default_status=400)
                self.send_json(payload, status_code)
            except Exception:
                self.send_json({"status": "error", "message": "Не удалось запустить вход VK через браузер"}, 500)
            return

        if path == "/vk/login/cancel":
            try:
                state = VK_SERVICE.cancel_browser_login()
                self.send_json({"status": "ok", "authenticated": state["authenticated"],
                                "account_id": int(state.get("account_id") or 0),
                                "user": state["user"], "message": state["message"],
                                "busy": state["busy"],
                                "vk_session_expired": bool(state.get("session_expired")),
                                "retry_after": float(state.get("retry_after", 0.0) or 0.0)})
            except VKServiceError as exc:
                payload, status_code = _vk_error_payload(
                    exc, "Не удалось отменить вход VK", default_status=400)
                self.send_json(payload, status_code)
            except Exception:
                self.send_json({"status": "error", "message": "Не удалось отменить вход VK"}, 500)
            return

        if path == "/vk/logout":
            try:
                VK_SERVICE.logout()
                self.send_json({"status": "ok", "authenticated": False})
            except Exception:
                self.send_json({"status": "error", "message": "Не удалось выйти из аккаунта VK"}, 500)
            return

        if path == "/vk/library/status":
            try:
                state = VK_SERVICE.library_status()
                self.send_json({"status": "ok", **state})
            except Exception:
                self.send_json({"status": "error", "message": "Не удалось получить состояние библиотеки VK"}, 500)
            return

        if path == "/vk/library/page":
            try:
                offset = max(0, int(query.get("offset", ["0"])[0]))
            except (TypeError, ValueError):
                offset = 0
            try:
                limit = max(1, min(int(query.get("limit", ["50"])[0]), 100))
            except (TypeError, ValueError):
                limit = 50
            cache_only = query.get("cache_only", ["0"])[0].strip().lower() in ("1", "true", "yes")
            fetch_raw = query.get("fetch", ["1"])[0].strip().lower()
            fetch = not cache_only and fetch_raw not in ("0", "false", "no")
            try:
                result = VK_SERVICE.library_page(offset=offset, limit=limit, fetch=fetch)
                self.send_json(result)
            except VKAuthRequired as exc:
                payload, status_code = _vk_error_payload(exc, "Требуется авторизация VK")
                state = VK_SERVICE.status()
                payload["authenticated"] = bool(state.get("authenticated"))
                payload["session_expired"] = bool(state.get("session_expired"))
                payload["vk_session_expired"] = payload["session_expired"]
                payload["vk_stopped"] = bool(state.get("stopped"))
                payload["vk_last_code"] = str(state.get("last_code") or "")
                payload["vk_stopped_message"] = str(state.get("stopped_message") or "")
                self.send_json(payload, status_code)
            except VKServiceError as exc:
                payload, status_code = _vk_error_payload(
                    exc, "Не удалось загрузить библиотеку VK")
                state = VK_SERVICE.status()
                payload["authenticated"] = bool(state.get("authenticated"))
                payload["session_expired"] = bool(state.get("session_expired"))
                payload["vk_session_expired"] = payload["session_expired"]
                payload["vk_stopped"] = bool(state.get("stopped"))
                payload["vk_last_code"] = str(state.get("last_code") or "")
                payload["vk_stopped_message"] = str(state.get("stopped_message") or "")
                self.send_json(payload, status_code)
            except Exception:
                self.send_json({"status": "error", "message": "Не удалось загрузить библиотеку VK"}, 500)
            return

        if path == "/vk/library/export":
            try:
                self.send_json(VK_SERVICE.library_cache_snapshot())
            except Exception:
                self.send_json({"status": "error", "message": "Не удалось прочитать локальный кэш VK"}, 500)
            return

        if path == "/vk/library/sync":
            start = query.get("start", ["0"])[0].strip().lower() in ("1", "true", "yes")
            full = query.get("full", ["0"])[0].strip().lower() in ("1", "true", "yes")
            auto = query.get("auto", ["0"])[0].strip().lower() in ("1", "true", "yes")
            try:
                state = (VK_SERVICE.start_library_sync(full=full, auto=auto) if start
                         else VK_SERVICE.library_sync_status())
                self.send_json(state)
            except VKServiceError as exc:
                payload, status_code = _vk_error_payload(
                    exc, "Не удалось синхронизировать библиотеку VK")
                self.send_json(payload, status_code)
            except Exception:
                self.send_json({"status": "error", "message": "Не удалось синхронизировать библиотеку VK"}, 500)
            return

        if path == "/vk/library/sync/cancel":
            try:
                self.send_json(VK_SERVICE.cancel_library_sync())
            except Exception:
                self.send_json({"status": "error", "message": "Не удалось остановить синхронизацию библиотеки VK"}, 500)
            return

        if path == "/vk/search":
            q = query.get("q", [""])[0].strip()
            if not q:
                self.send_json([])
                return
            try:
                limit = max(1, min(int(query.get("limit", ["20"])[0]), 100))
            except (TypeError, ValueError):
                limit = 20
            try:
                offset = max(0, int(query.get("offset", ["0"])[0]))
            except (TypeError, ValueError):
                offset = 0
            with _VK_SEARCH_LOCK:
                global _VK_SEARCH_CANCEL
                if _VK_SEARCH_CANCEL is not None:
                    _VK_SEARCH_CANCEL.set()
                search_cancel = threading.Event()
                _VK_SEARCH_CANCEL = search_cancel
            try:
                res = VK_SERVICE.search(q, limit=limit, offset=offset, cancel_event=search_cancel)
                results = []
                for track in res.tracks:
                    results.append({
                        "id": "vk_" + track.id,
                        "title": track.title or "Без названия",
                        "artist": track.artist or "Неизвестный исполнитель",
                        "album": track.album or "",
                        "duration": int(track.duration or 0),
                        "has_thumbnail": bool(track.cover_url),
                    })
                self.send_json(results)
            except VKAuthRequired as exc:
                payload, status_code = _vk_error_payload(
                    exc, "Требуется авторизация VK")
                state = VK_SERVICE.status()
                payload["authenticated"] = bool(state.get("authenticated"))
                payload["session_expired"] = bool(state.get("session_expired"))
                payload["vk_session_expired"] = payload["session_expired"]
                self.send_json(payload, status_code)
            except VKTrackUnavailable as exc:
                payload, status_code = _vk_error_payload(
                    exc, "Трек VK недоступен")
                self.send_json(payload, status_code)
            except VKServiceError as exc:
                payload, status_code = _vk_error_payload(
                    exc, "Не удалось выполнить поиск в VK Music.")
                self.send_json(payload, status_code)
            except Exception:
                self.send_json({"status": "error", "message": "Не удалось выполнить поиск в VK Music."}, 500)
            return

        if path == "/vk/download":
            track_id = query.get("id", [""])[0].strip()
            if not track_id:
                self.send_json({"status": "error", "message": "ID трека не передан"}, 400)
                return
            try:
                restart = query.get("start", ["0"])[0] == "1"
                self.send_json(VK_SERVICE.download_status(track_id, restart=restart))
            except VKServiceError as exc:
                payload, status_code = _vk_error_payload(
                    exc, "Не удалось начать загрузку трека VK", default_status=400)
                self.send_json(payload, status_code)
            except Exception:
                self.send_json({"status": "error", "message": "Не удалось начать загрузку трека VK"}, 500)
            return

        if path == "/vk/download/cancel":
            track_id = query.get("id", [""])[0].strip()
            if not track_id:
                self.send_json({"status": "error", "message": "ID трека не передан"}, 400)
                return
            try:
                self.send_json(VK_SERVICE.cancel_download(track_id))
            except Exception:
                self.send_json({"status": "error", "message": "Не удалось отменить загрузку"}, 500)
            return

        if path in ("/soundcloud/search", "/soundcloud/download"):
            try:
                if path == "/soundcloud/search":
                    text = query.get("q", [""])[0].strip()
                    self.send_json(search_soundcloud(text) if text else [])
                else:
                    self.send_json(download_status(query.get("id", [""])[0], soundcloud=True))
            except RuntimeError as error:
                self.send_json({"status": "error", "message": str(error)}, 502)
            except Exception:
                self.send_json({"status": "error", "message": "SoundCloud не ответил на запрос"}, 502)
            return

        if path == "/search":
            _ensure_yandex_exceptions()
            q = query.get("q", [""])[0].strip()
            if not q:
                self.send_json([])
                return

            try:
                with CLIENT_LOCK:
                    client = g_client
                if client is None:
                    init_yandex_client()
                    with CLIENT_LOCK:
                        client = g_client
                if client is None:
                    raise RuntimeError("Клиент Яндекс Музыки не инициализирован")

                res = client.search(q, type_="track", timeout=(2.5, 4))
                results = []
                if res and res.tracks and res.tracks.results:
                    raw_tracks = res.tracks.results[:30]

                    for t in raw_tracks:
                        tid = str(t.id)
                        artists = [a.name for a in t.artists if a.name] if t.artists else []
                        artist_str = ", ".join(artists) if artists else "Неизвестный исполнитель"
                        album_str = t.albums[0].title if t.albums and t.albums[0].title else ""
                        duration_sec = int((t.duration_ms or 0) / 1000)

                        results.append({
                            "id": tid,
                            "title": t.title or "Без названия",
                            "artist": artist_str,
                            "album": album_str,
                            "duration": duration_sec,
                            "has_thumbnail": remember_thumbnail(tid, t),
                        })

                self.send_json(results)
            except TimedOutError:
                self.send_json({"status": "error", "message": "Яндекс Музыка не ответила на поиск. Повторите запрос."}, 504)
            except UnauthorizedError:
                self.send_json({"status": "error", "message": "Яндекс Музыка отклонила запрос. Проверьте подключение аккаунта."}, 401)
            except NetworkError:
                self.send_json({"status": "error", "message": "Нет связи с Яндекс Музыкой. Проверьте сеть и VPN."}, 502)
            except Exception as exc:
                print(f"[ym_bridge] Search failed: {type(exc).__name__}")
                self.send_json({"status": "error", "message": "Не удалось выполнить поиск в Яндекс Музыке."}, 500)
            return

        if path == "/thumbnail":
            track_id = query.get("id", [""])[0]
            self.send_json({"thumb_path": fetch_thumbnail(track_id)})
            return

        if path == "/lyrics":
            track_id = query.get("id", [""])[0]
            if not re.fullmatch(r"[0-9]{1,20}", track_id):
                self.send_json({"lyrics": ""}, 400)
                return
            with CLIENT_LOCK:
                client = g_client if g_is_authenticated else None
            if client is not None:
                for lyrics_format in ("LRC", "TEXT"):
                    try:
                        info = client.tracks_lyrics(track_id, format_=lyrics_format, timeout=3)
                        if info and info.download_url:
                            lyrics = client.request.retrieve(info.download_url, timeout=3).decode("utf-8-sig")
                            if lyrics.strip():
                                self.send_json({"lyrics": lyrics})
                                return
                    except Exception:
                        continue
            self.send_json({"lyrics": ""})
            return

        if path == "/tag":
            audio_path = query.get("path", [""])[0]
            cover_path = query.get("cover", [""])[0]
            lyrics_file = query.get("lyrics_file", [""])[0]
            if not audio_path:
                self.send_json({"status": "error", "message": "Путь к аудиофайлу не передан"}, 400)
                return
            try:
                lyrics = ""
                if lyrics_file:
                    if not os.path.isfile(lyrics_file):
                        raise RuntimeError("Файл текста не найден")
                    if os.path.getsize(lyrics_file) > 2 * 1024 * 1024:
                        raise RuntimeError("Файл текста слишком большой")
                    with open(lyrics_file, "r", encoding="utf-8", errors="replace") as f:
                        lyrics = f.read()
                info = tag_local_file(audio_path, cover_path, lyrics, query.get("title", [""])[0], query.get("artist", [""])[0])
                self.send_json(info)
            except Exception as e:
                self.send_json({"status": "error", "message": str(e)}, 500)
            return

        if path == "/download/status":
            self.send_json(download_status(query.get("id", [""])[0]))
            return

        if path == "/download":
            track_id = query.get("id", [""])[0].strip()
            if not track_id:
                self.send_json({"status": "error", "message": "ID трека не передан"}, 400)
                return

            try:
                info = download_and_tag_track(track_id)
                self.send_json({
                    "status": "ok",
                    "path": info["path"],
                    "cover_path": info.get("cover_path", ""),
                    "title": info.get("title", ""),
                    "artist": info.get("artist", ""),
                    "album": info.get("album", ""),
                    "duration": info.get("duration", 0),
                })
            except Exception as e:
                self.send_json({"status": "error", "message": str(e)}, 500)
            return

        self.send_json({"status": "error", "message": "Неизвестный эндпоинт"}, 404)


def is_already_running(port=19840) -> bool:
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.settimeout(0.5)
        s.connect(('127.0.0.1', port))
        s.close()
        return True
    except Exception:
        return False


def main():
    if len(BRIDGE_KEY) < 32:
        print("[ym_bridge] Missing or invalid ym_bridge.key; refusing to start without authentication.", file=sys.stderr)
        sys.exit(1)

    port = DEFAULT_PORT
    args = sys.argv[1:]
    for i, arg in enumerate(args):
        if arg == "--port" and i + 1 < len(args):
            try:
                port = int(args[i + 1])
            except ValueError:
                pass
        elif arg.startswith("--port="):
            try:
                port = int(arg.split("=", 1)[1])
            except ValueError:
                pass

    try:
        server = ThreadingHTTPServer(('127.0.0.1', port), YmBridgeHandler)
    except OSError:
        print(f"[ym_bridge] Another instance is already running on port {port}.")
        sys.exit(0)
    server.daemon_threads = True
    print(f"[ym_bridge] Server listening on http://127.0.0.1:{port}")
    if find_saved_token():
        def _startup_yandex_client():
            try:
                init_yandex_client()
            except Exception as exc:
                print(f"[ym_bridge] Yandex client startup failed: {type(exc).__name__}", file=sys.stderr)
        threading.Thread(target=_startup_yandex_client, daemon=True).start()
    try:
        server.serve_forever(poll_interval=0.02)
    except KeyboardInterrupt:
        pass
    finally:
        SOUNDCLOUD_CONNECTION.close()
        VK_SERVICE.close()
        server.server_close()


if __name__ == "__main__":
    if len(sys.argv) in (3, 4) and sys.argv[1] == "--soundcloud-diagnostic":
        events = []
        allow_zapret = "--allow-zapret" in sys.argv[3:]
        SOUNDCLOUD_CONNECTION = SoundCloudConnection(
            BASE_DIR, os.path.join(_appdata_dir(), "SoundCloud"),
            report=lambda **event: events.append(event), save_strategy=allow_zapret,
            allow_zapret=allow_zapret,
        )
        result = {"bridge_version": BRIDGE_VERSION, "routes": {}, "checks": events,
                  "artwork_bytes": 0, "audio_bytes": 0}
        try:
            with tempfile.TemporaryDirectory() as temporary:
                CACHE_DIR = COVERS_DIR = temporary
                try:
                    tracks = search_soundcloud(PROBE_QUERY)
                    if tracks:
                        sample = next((track for track in tracks if track["id"] == "sc_317959886"), tracks[0])
                        track_id = sample["id"]
                        cover = fetch_thumbnail(track_id)
                        if cover:
                            result["artwork_bytes"] = os.path.getsize(cover)
                        audio = download_soundcloud(track_id)
                        result["audio_bytes"] = os.path.getsize(audio["path"])
                except Exception as error:
                    result["error"] = type(error).__name__
                    result["details"] = failure_details(error)
        except OSError as error:
            result["temporary_files_error"] = failure_details(error)
        finally:
            result["routes"] = dict(SOUNDCLOUD_CONNECTION.routes)
            SOUNDCLOUD_CONNECTION.close()
            with open(sys.argv[2], "w", encoding="utf-8") as report:
                json.dump(result, report, ensure_ascii=False, indent=2)
        sys.exit(0 if result["artwork_bytes"] and result["audio_bytes"] else 1)
    main()
