import ctypes
from contextlib import contextmanager
import hmac
import json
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

    def _connect(self):
        if self.attempted:
            raise ZapretUnavailable("WinDivert helper declined or unavailable")
        self.attempted = True
        token = secrets.token_hex(16)
        outcome = []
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
