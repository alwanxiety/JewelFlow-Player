import hashlib
import json
from pathlib import Path
import re
import socket
import subprocess
import tempfile
import threading
import time
from urllib.parse import urlsplit
from soundcloud_zapret import ZapretSession, ZapretUnavailable

# Limit profiles to packet shaping options. Bind address, port and process mode belong to the bridge.
BYEDPI_VERSION = "0.17.3"
POSITION = r"-?\d{1,4}(?::\d{1,2}(?::\d{1,4})?)?(?:\+[shnem]{1,5})?"
PROFILE_ARGS = {
    **dict.fromkeys(("-s", "-d", "-r", "-o", "-q", "-f", "-O"), POSITION),
    "-t": r"[1-9]\d{0,2}", "-T": r"[1-9]\d?",
    "-A": r"(?:torst|redirect|ssl_err|none)(?:,(?:torst|redirect|ssl_err|none)){0,3}",
    "-Q": r"(?:rand|orig|msize=\d{1,4})(?:,(?:rand|orig|msize=\d{1,4})){0,2}",
}


def load_strategies(path):
    with path.open("rb") as source:
        content = source.read(16385)
    if len(content) > 16384:
        raise ValueError("ByeDPI profile catalog is too large")
    document = json.loads(content)
    if (not isinstance(document, dict) or document.get("schema") != 1
            or document.get("engine") != BYEDPI_VERSION):
        raise ValueError("Incompatible ByeDPI profile catalog")
    profiles = document.get("strategies")
    if not isinstance(profiles, dict) or not 1 <= len(profiles) <= 8:
        raise ValueError("Invalid ByeDPI profile count")
    for name, args in profiles.items():
        if (not re.fullmatch(r"[a-z0-9][a-z0-9-]{0,31}", name) or name in ("direct", "manual")
                or name.startswith("zapret-")
                or not isinstance(args, list) or not 2 <= len(args) <= 32 or len(args) % 2
                or not all(isinstance(arg, str) for arg in args)):
            raise ValueError("Invalid ByeDPI profile")
        for flag, value in zip(args[::2], args[1::2]):
            if flag not in PROFILE_ARGS or not re.fullmatch(PROFILE_ARGS[flag], value):
                raise ValueError("Unsupported ByeDPI profile argument")
    return profiles
AUDIO_FORMAT = "/".join(
    f"bestaudio[protocol^={protocol}][ext={extension}][format_id!$=preview]"
    for protocol in ("http", "m3u8_native")
    for extension in ("mp3", "m4a")
)
PROBE_QUERY = "Tobu Candy"


class MediaUnavailable(Exception):
    pass


def diagnostic_text(message):
    without_headers = re.sub(r"(?im)\b(authorization|proxy-authorization|cookie|set-cookie)\s*:[^\r\n]*",
                             r"\1: [redacted]", str(message))
    normalized = " ".join(without_headers.split())
    return re.sub(r"[a-z][a-z0-9+.-]*://[^\s<>\"']+", "[URL]", normalized,
                  flags=re.IGNORECASE)[:350]


def failure_details(error):
    details = []
    seen = set()
    while error is not None and id(error) not in seen:
        seen.add(id(error))
        item = {"type": type(error).__name__}
        message = diagnostic_text(error)
        if message:
            item["message"] = message
        for field in ("status", "errno", "winerror"):
            value = getattr(error, field, None)
            if isinstance(value, int):
                item[field] = value
        response = getattr(error, "response", None)
        if response is not None and getattr(response, "url", None):
            item["host"] = urlsplit(response.url).hostname
        step = getattr(error, "soundcloud_step", None)
        if step:
            item["step"] = step
        details.append(item)
        exc_info = getattr(error, "exc_info", None)
        error = (getattr(error, "cause", None) or error.__cause__ or
                 (exc_info[1] if exc_info else None) or error.__context__)
    return details


class SoundCloudConnection:
    def __init__(self, base_dir, config_dir, report=None, *, save_strategy=True, allow_zapret=True):
        self.binary = Path(base_dir) / "ByeDPI" / "ciadpi.exe"
        source_binary = Path(base_dir) / "third_party" / "byedpi" / "ciadpi.exe"
        if not self.binary.is_file() and source_binary.is_file():
            self.binary = source_binary
        self.config_dir = Path(config_dir)
        self.report = report or (lambda **event: None)
        self.zapret = ZapretSession(base_dir, config_dir, allow_zapret)
        self.zapret_routes = tuple("zapret-" + name for name in self.zapret.profiles)
        self.strategies = {}
        for path in (self.config_dir / "strategies.json", self.binary.with_name("strategies.json")):
            try:
                self.strategies = load_strategies(path)
                break
            except FileNotFoundError:
                continue
            except (OSError, ValueError) as error:
                self.report(stage="profile-config", ok=False, error=type(error).__name__)
        payload = json.dumps([BYEDPI_VERSION, self.strategies, self.zapret_routes], sort_keys=True).encode("utf-8")
        self.catalog_id = hashlib.sha256(payload).hexdigest()
        self.save_strategy = save_strategy
        self.lock = threading.Lock()
        self.closed = threading.Event()
        self.routes = {}
        self.processes = {}
        self.retry_after = {}

    def close(self):
        self.closed.set()
        self.zapret.close()
        with self.lock:
            for process, _ in self.processes.values():
                self._stop_proxy(process)
            self.processes.clear()

    @staticmethod
    def _stop_proxy(process):
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()

    def _start_proxy(self, strategy):
        if not self.binary.is_file():
            raise FileNotFoundError("ciadpi.exe")
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            port = listener.getsockname()[1]
        process = subprocess.Popen(
            [str(self.binary), "-i", "127.0.0.1", "-p", str(port),
             "-U", "-c", "64", *self.strategies[strategy]],
            stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        deadline = time.monotonic() + 2
        while not self.closed.is_set() and process.poll() is None and time.monotonic() < deadline:
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=0.15) as check:
                    check.sendall(b"\x05\x01\x00")
                    if check.recv(2) == b"\x05\x00":
                        return process, f"socks5h://127.0.0.1:{port}"
            except OSError:
                self.closed.wait(0.05)
        self._stop_proxy(process)
        raise OSError("ByeDPI SOCKS5 startup failed")

    def _cached_strategies(self):
        try:
            values = json.loads((self.config_dir / "byedpi-strategy.json").read_text(encoding="utf-8"))
            if values.get("catalog") != self.catalog_id:
                return {}
            return {key: value for key, value in values.items()
                    if key in ("search", "artwork", "audio") and isinstance(value, str)
                    and (value in self.strategies or value in self.zapret_routes)}
        except (OSError, ValueError, AttributeError):
            return {}

    def _save(self, stage, strategy):
        if not self.save_strategy or (strategy not in self.strategies and strategy not in self.zapret_routes):
            return
        try:
            self.config_dir.mkdir(parents=True, exist_ok=True)
            values = self._cached_strategies()
            values[stage] = strategy
            with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=self.config_dir,
                                             delete=False) as output:
                temporary = Path(output.name)
                try:
                    json.dump({"catalog": self.catalog_id, **values}, output)
                    output.close()
                    temporary.replace(self.config_dir / "byedpi-strategy.json")
                finally:
                    output.close()
                    temporary.unlink(missing_ok=True)
        except OSError:
            pass

    def _proxy_for(self, route):
        with self.lock:
            if self.closed.is_set():
                raise RuntimeError("Подключение SoundCloud закрыто")
            if route == "direct":
                return ""
            if route == "manual":
                return self._manual_proxy()
            process, proxy = self.processes.get(route, (None, None))
            if process is None or process.poll() is not None:
                process, proxy = self._start_proxy(route)
                self.processes[route] = (process, proxy)
            return proxy

    def _manual_proxy(self):
        try:
            value = (self.config_dir / "proxy.txt").read_text(encoding="utf-8-sig").strip()
            address = urlsplit(value)
            if (address.scheme in ("socks5", "socks5h") and address.hostname and address.port
                    and not address.path and not address.query and not address.fragment):
                return address._replace(scheme="socks5h").geturl()
        except (OSError, ValueError):
            pass
        return None

    def client(self, proxy, *, downloader=False, **options):
        # An empty proxy explicitly disables yt-dlp's system proxy discovery for direct requests.
        params = {"proxy": proxy, "quiet": True, "no_warnings": True, "noprogress": True,
                  "socket_timeout": 4, "retries": 0, "extractor_retries": 0, "fragment_retries": 0,
                  "extractor_args": {"soundcloud": {"formats": [
                      "http_mp3", "http_aac", "hls_mp3", "hls_aac",
                  ]}}, **options}
        if downloader:
            from soundcloud_downloader import SoundCloudDownloadClient
            return SoundCloudDownloadClient(params, self.report)
        from yt_dlp import YoutubeDL
        return YoutubeDL(params)

    def run(self, stage, operation, *, use_discovery_budget=False):
        from yt_dlp.networking.exceptions import RequestError
        from yt_dlp.utils import DownloadError, ExtractorError

        tried = set()
        while not self.closed.is_set():
            with self.lock:
                preferred = self.routes.get(stage)
                cached = self._cached_strategies()
                cached_route = cached.get(stage)
                candidates = (preferred, cached_route, "direct", *self.strategies,
                              *self.zapret_routes, "manual")
                now = time.monotonic()
                route = next((name for name in candidates if name and name not in tried
                              and self.retry_after.get((stage, name), 0) <= now), None)
            if route is None:
                break
            tried.add(route)
            started = time.monotonic()
            try:
                proxy = "" if route in self.zapret_routes else self._proxy_for(route)
            except OSError as error:
                self.report(route=route, stage=stage, ok=False, error=type(error).__name__,
                            details=failure_details(error))
                with self.lock:
                    self.retry_after[(stage, route)] = time.monotonic() + 5
                continue
            if proxy is None:
                continue
            attempt = operation
            if use_discovery_budget:
                # Only a previously successful route receives retries before failover.
                known = route in (preferred, cached_route)
                attempt = lambda address: operation(address, known)
            try:
                if route in self.zapret_routes:
                    result = self.zapret.run(route.removeprefix("zapret-"), attempt)
                else:
                    with self.zapret.regular_access():
                        result = attempt(proxy)
            except (DownloadError, ExtractorError, RequestError, MediaUnavailable, ZapretUnavailable) as error:
                self.report(route=route, stage=stage, ok=False, error=type(error).__name__,
                            elapsed_ms=round((time.monotonic() - started) * 1000),
                            details=failure_details(error))
                with self.lock:
                    if not isinstance(error, MediaUnavailable):
                        self.retry_after[(stage, route)] = time.monotonic() + 5
                    if self.routes.get(stage) == route:
                        self.routes.pop(stage, None)
                continue
            with self.lock:
                if self.routes.get(stage) != route:
                    self.routes[stage] = route
                    self._save(stage, route)
            self.report(route=route, stage=stage, ok=True,
                        elapsed_ms=round((time.monotonic() - started) * 1000))
            return result
        raise RuntimeError("SoundCloud не ответил на запрос после проверки доступных маршрутов")
