import ctypes
from ctypes import wintypes
from contextlib import contextmanager
import hashlib
import hmac
import json
import msvcrt
import os
from pathlib import Path
import secrets
import socket
import threading
import time


ZAPRET_PROFILES = {"timestamp-fakedsplit": b"1", "badseq-multisplit": b"2", "sequence-overlap": b"3"}


class ZapretUnavailable(OSError):
    pass


def profile_order(path):
    try:
        catalog = json.loads(path.read_text(encoding="utf-8-sig"))
        names = catalog["profiles"]
        if (catalog["schema"] == 1 and catalog["engine"] == "flowseal-1.10.2"
                and isinstance(names, list) and 1 <= len(names) <= len(ZAPRET_PROFILES)
                and all(isinstance(name, str) and name in ZAPRET_PROFILES for name in names)):
            return tuple(dict.fromkeys(names))
    except (OSError, ValueError, TypeError, KeyError):
        pass
    return ()


class ZapretSession:
    def __init__(self, base_dir, config_dir, allowed):
        self.helper = Path(base_dir).resolve() / "SoundCloudNetworkHelper.exe"
        self.profiles = ()
        if allowed and self.helper.is_file():
            self.profiles = (profile_order(Path(config_dir) / "zapret-strategies.json")
                             or profile_order(self.helper.parent / "Zapret" / "strategies.json"))
        self.channel = None
        self.condition = threading.Condition()
        self.regular_requests = 0
        self.zapret_requests = 0
        self.filter_active = False
        self.attempted = False

    @contextmanager
    def regular_access(self):
        with self.condition:
            self.condition.wait_for(lambda: not self.zapret_requests)
            self.regular_requests += 1
        try:
            yield
        finally:
            with self.condition:
                self.regular_requests -= 1
                self.condition.notify_all()

    @contextmanager
    def exclusive_access(self):
        with self.condition:
            self.zapret_requests += 1
            self.condition.wait_for(lambda: not self.regular_requests and not self.filter_active)
            self.filter_active = True
        try:
            yield
        finally:
            with self.condition:
                self.filter_active = False
                self.zapret_requests -= 1
                self.condition.notify_all()

    def _locked_helper(self):
        """Проверяет SHA-256 helper и держит файл открытым до запуска, закрывая TOCTOU."""
        expected = os.environ.get("JEWELFLOW_HELPER_SHA256", "").strip().lower()
        if len(expected) != 64 or any(ch not in "0123456789abcdef" for ch in expected):
            raise ZapretUnavailable("WinDivert helper hash is missing")
        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        create_file = kernel32.CreateFileW
        create_file.restype = wintypes.HANDLE
        create_file.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD,
                                wintypes.LPVOID, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
        close_handle = kernel32.CloseHandle
        close_handle.argtypes = [wintypes.HANDLE]
        close_handle.restype = wintypes.BOOL
        invalid = ctypes.c_void_p(-1).value
        handle = create_file(str(self.helper), 0x80000000, 0x00000001, None,
                             3, 0x00000080, None)
        if handle in (None, 0, invalid):
            raise ZapretUnavailable("WinDivert helper is unavailable")
        try:
            fd = msvcrt.open_osfhandle(handle, os.O_RDONLY)
        except OSError as error:
            close_handle(handle)
            raise ZapretUnavailable("WinDivert helper is unavailable") from error
        stream = os.fdopen(fd, "rb")
        try:
            digest = hashlib.sha256()
            while True:
                chunk = stream.read(1024 * 1024)
                if not chunk:
                    break
                digest.update(chunk)
            if not hmac.compare_digest(digest.hexdigest(), expected):
                raise ZapretUnavailable("WinDivert helper failed integrity check")
        except Exception:
            stream.close()
            raise
        return stream

    def _connect(self):
        if self.attempted:
            raise ZapretUnavailable("WinDivert helper declined or unavailable")
        self.attempted = True
        token = secrets.token_hex(16)
        outcome = []
        locked = self._locked_helper()
        try:
            with socket.socket() as listener:
                listener.bind(("127.0.0.1", 0))
                listener.listen(2)
                listener.settimeout(0.25)
                port = listener.getsockname()[1]

                def ask_uac():
                    execute = ctypes.windll.shell32.ShellExecuteW
                    execute.restype = ctypes.c_void_p
                    execute.argtypes = [ctypes.c_void_p, ctypes.c_wchar_p, ctypes.c_wchar_p,
                                        ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_int]
                    outcome.append(execute(None, "runas", str(self.helper),
                                           f"{port} {token}", str(self.helper.parent), 0))

                threading.Thread(target=ask_uac, daemon=True).start()
                deadline = time.monotonic() + 40
                while time.monotonic() < deadline and not (outcome and (outcome[0] or 0) <= 32):
                    try:
                        channel, _ = listener.accept()
                    except TimeoutError:
                        continue
                    try:
                        channel.settimeout(1)
                        received = b""
                        while len(received) < 32:
                            chunk = channel.recv(32 - len(received))
                            if not chunk:
                                break
                            received += chunk
                        if hmac.compare_digest(received, token.encode()):
                            channel.settimeout(5)
                            self.channel = channel
                            return
                    except OSError:
                        pass
                    channel.close()
        finally:
            locked.close()
        raise ZapretUnavailable("WinDivert helper declined or unavailable")

    def _command(self, command):
        channel = self.channel
        if channel is None:
            raise ZapretUnavailable("WinDivert helper disconnected")
        try:
            channel.sendall(command)
            return channel.recv(1)
        except OSError as error:
            self.close()
            raise ZapretUnavailable("WinDivert helper disconnected") from error

    def run(self, profile, operation):
        with self.exclusive_access():
            if self.channel is None:
                self._connect()
            response = self._command(ZAPRET_PROFILES[profile])
            if response == b"C":
                self.close()
                raise ZapretUnavailable("An existing packet filter is running")
            if response != b"0":
                raise ZapretUnavailable("WinDivert profile did not start")
            try:
                return operation("")
            finally:
                try:
                    if self._command(b"S") != b"0":
                        self.close()
                except ZapretUnavailable:
                    self.close()

    def close(self):
        channel, self.channel = self.channel, None
        if channel is not None:
            try:
                channel.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            channel.close()
