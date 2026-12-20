"""Безопасная авторизация VK через официальную страницу в отдельном профиле браузера.

Cookies сохраняются только в зашифрованном Windows DPAPI файле data/session.dat.
Пароль никогда не запрашивается в консоли и не сохраняется проектом.
"""
from __future__ import annotations

import base64
import ctypes
import json
import os
import shutil
import sys
import threading
import time
from ctypes import wintypes
from pathlib import Path
from typing import Any, Callable, Optional

from .diagnostics import AuthCancelled, DATA_DIR, VKError, sanitize

SESSION_FILE = DATA_DIR / "session.dat"
PROFILE_DIR = DATA_DIR / "browser_profile"
_MAGIC = b"VKM1"
_ENTROPY = b"VKMusicTest/session/v1"
_AUTH_COOKIE_HINTS = ("remixsid", "session", "auth", "vk_session")


def _dpapi(data: bytes, decrypt: bool = False) -> bytes:
    class DATA_BLOB(ctypes.Structure):
        _fields_ = [("cbData", wintypes.DWORD), ("pbData", ctypes.POINTER(ctypes.c_byte))]

    def blob(raw: bytes) -> tuple[DATA_BLOB, Any]:
        buf = ctypes.create_string_buffer(raw, len(raw))
        return DATA_BLOB(len(raw), ctypes.cast(buf, ctypes.POINTER(ctypes.c_byte))), buf

    src, _src_buf = blob(data)
    entropy, _entropy_buf = blob(_ENTROPY)
    out = DATA_BLOB()
    crypt32 = ctypes.windll.crypt32
    kernel32 = ctypes.windll.kernel32
    fn = crypt32.CryptUnprotectData if decrypt else crypt32.CryptProtectData
    if decrypt:
        ok = fn(ctypes.byref(src), None, ctypes.byref(entropy), None, None, 0, ctypes.byref(out))
    else:
        ok = fn(ctypes.byref(src), "VKMusicTest", ctypes.byref(entropy), None, None, 0, ctypes.byref(out))
    if not ok:
        raise OSError("Windows DPAPI operation failed")
    try:
        return ctypes.string_at(out.pbData, out.cbData)
    finally:
        kernel32.LocalFree(out.pbData)


def is_vk_cookie_domain(domain: str) -> bool:
    d = (domain or "").lstrip(".").lower()
    return any(d == root or d.endswith("." + root) for root in ("vk.com", "vk.ru", "vk.me"))


def filter_cookies(cookies: list[dict[str, Any]]) -> list[dict[str, Any]]:
    result = []
    for c in cookies:
        if not is_vk_cookie_domain(str(c.get("domain", ""))):
            continue
        result.append(
            {
                "name": str(c.get("name", "")),
                "value": str(c.get("value", "")),
                "domain": str(c.get("domain", "")),
                "path": str(c.get("path", "/")),
                "expires": float(c.get("expires", -1) or -1),
                "secure": bool(c.get("secure", False)),
                "httpOnly": bool(c.get("httpOnly", False)),
            }
        )
    return result


def cookie_header_for(cookies: list[dict[str, Any]], host: str, path: str = "/", now: Optional[float] = None) -> Optional[str]:
    """Строит Cookie только для разрешённого первого домена VK."""
    host = host.lower()
    if not any(host == r or host.endswith("." + r) for r in ("vk.com", "vk.ru")):
        return None
    now = time.time() if now is None else now
    pairs = []
    for c in cookies:
        domain = str(c.get("domain", "")).lstrip(".").lower()
        if not (host == domain or host.endswith("." + domain)):
            continue
        cpath = str(c.get("path", "/") or "/")
        if not path.startswith(cpath):
            continue
        expires = float(c.get("expires", -1) or -1)
        if expires > 0 and expires <= now:
            continue
        name = str(c.get("name", ""))
        value = str(c.get("value", ""))
        if not name or any(ch in name for ch in "\r\n;="):
            continue
        pairs.append(f"{name}={value}")
    return "; ".join(pairs) if pairs else None


class AuthManager:
    def __init__(self, data_dir: Optional[Path] = None) -> None:
        self.data_dir = Path(data_dir) if data_dir else DATA_DIR
        self.session_file = self.data_dir / "session.dat"
        self.profile_dir = self.data_dir / "browser_profile"
        self._cookies: Optional[list[dict[str, Any]]] = None
        self._account_id: Optional[int] = None

    # --- защищённое хранилище ---
    def load_session(self) -> Optional[dict[str, Any]]:
        if not self.session_file.exists():
            return None
        try:
            raw = self.session_file.read_bytes()
            if not raw.startswith(_MAGIC):
                return None
            data = json.loads(_dpapi(raw[len(_MAGIC):], decrypt=True).decode("utf-8"))
            cookies = data.get("cookies")
            if not isinstance(cookies, list) or not cookies:
                return None
            self._cookies = cookies
            account = data.get("account_id")
            self._account_id = int(account) if account else None
            return {"cookies": cookies, "account_id": self._account_id, "saved_at": data.get("saved_at")}
        except Exception:
            return None

    def save_session(self, cookies: list[dict[str, Any]], account_id: Optional[int] = None) -> None:
        filtered = filter_cookies(cookies)
        if not filtered:
            raise VKError("AUTH_EMPTY", "Не удалось получить cookies авторизации VK", stage="auth")
        self.data_dir.mkdir(parents=True, exist_ok=True)
        payload = {
            "cookies": filtered,
            "account_id": account_id,
            "saved_at": int(time.time()),
        }
        encrypted = _dpapi(json.dumps(payload, ensure_ascii=False).encode("utf-8"))
        tmp = self.session_file.with_suffix(".tmp")
        tmp.write_bytes(_MAGIC + encrypted)
        os.replace(tmp, self.session_file)
        self._cookies = filtered
        self._account_id = account_id

    def import_session(self, source_path: str | Path) -> dict[str, Any]:
        """Импортирует защищённый файл сессии VK (session.dat) в хранилище JewelFlow."""
        source = Path(source_path)
        try:
            raw = source.read_bytes()
        except OSError as exc:
            raise VKError("AUTH_FILE_ERROR", f"Не удалось прочитать файл сессии: {sanitize(str(exc))}", stage="auth") from exc
        if not raw.startswith(_MAGIC):
            raise VKError("AUTH_INVALID_FILE", "Файл не является сохранённой сессией VK", stage="auth")
        try:
            data = json.loads(_dpapi(raw[len(_MAGIC):], decrypt=True).decode("utf-8"))
        except Exception as exc:
            raise VKError("AUTH_INVALID_FILE", "Не удалось расшифровать файл сессии VK", stage="auth") from exc
        cookies = filter_cookies(data.get("cookies") or [])
        if not cookies:
            raise VKError("AUTH_EMPTY", "В файле сессии нет cookies авторизации VK", stage="auth")
        account = data.get("account_id")
        account_id = int(account) if account else None
        self.save_session(cookies, account_id)
        return {"cookies": cookies, "account_id": account_id, "saved_at": data.get("saved_at")}

    def cookies(self) -> list[dict[str, Any]]:
        if self._cookies is None:
            self.load_session()
        return self._cookies or []

    def has_session(self) -> bool:
        return bool(self.cookies())

    def clear_session(self) -> None:
        self._cookies = None
        self._account_id = None
        for path in (self.session_file, self.session_file.with_suffix(".tmp")):
            try:
                path.unlink()
            except FileNotFoundError:
                pass

    def logout(self) -> dict[str, Any]:
        """Удаляет локальную сессию и отдельный браузерный профиль проекта."""
        had_session = self.session_file.exists()
        self.clear_session()
        removed_profile = False
        if self.profile_dir.exists():
            shutil.rmtree(self.profile_dir, ignore_errors=True)
            removed_profile = not self.profile_dir.exists()
        return {"logged_out": True, "session_removed": had_session, "profile_removed": removed_profile}

    # --- официальный вход через браузер ---
    def login(
        self,
        authenticate_callback: Callable[[list[dict[str, Any]]], Optional[int]],
        *,
        timeout: int = 900,
        progress: Callable[[str], None] = lambda m: print(m, file=sys.stderr),
        cancel_event: Optional[threading.Event] = None,
    ) -> dict[str, Any]:
        """Открывает vk.com в выделенном профиле; пользователь входит сам.

        authenticate_callback(cookies) -> account_id или None. Вызывается только
        после появления cookie, похожих на сессионные, и проверяет сессию сетевым запросом.
        """
        try:
            from playwright.sync_api import Error as PWError
            from playwright.sync_api import sync_playwright
        except Exception as exc:  # pragma: no cover
            raise VKError("AUTH_NO_PLAYWRIGHT", f"Playwright не установлен: {sanitize(str(exc))}", stage="auth")

        if cancel_event is not None and cancel_event.is_set():
            raise AuthCancelled("Вход отменён")
        self.profile_dir.mkdir(parents=True, exist_ok=True)
        progress("Открываю официальную страницу ВКонтакте в отдельном окне браузера…")
        progress("Войдите в аккаунт (включая 2FA, если включена). Пароль вводится только на сайте VK.")
        progress("Окно закроется автоматически после успешной проверки сессии.")

        with sync_playwright() as p:
            context = None
            last_error = None
            for channel in ("msedge", "chrome"):
                try:
                    context = p.chromium.launch_persistent_context(
                        str(self.profile_dir),
                        channel=channel,
                        headless=False,
                        no_viewport=True,
                        args=["--start-maximized"],
                    )
                    break
                except PWError as exc:
                    last_error = exc
            if context is None:
                raise VKError(
                    "AUTH_NO_BROWSER",
                    "Не удалось запустить Edge/Chrome для входа. Установите Microsoft Edge или Google Chrome.",
                    stage="auth",
                    details={"reason": sanitize(str(last_error))},
                )
            try:
                page = context.pages[0] if context.pages else context.new_page()
                try:
                    page.goto("https://vk.com/", wait_until="domcontentloaded", timeout=60000)
                except PWError:
                    pass
                deadline = time.time() + timeout
                while time.time() < deadline:
                    if cancel_event is not None and cancel_event.is_set():
                        raise AuthCancelled("Вход отменён")
                    try:
                        if not context.pages:
                            raise AuthCancelled("Окно браузера закрыто до завершения входа")
                        raw_cookies = context.cookies()
                    except PWError:
                        raise AuthCancelled("Окно браузера закрыто до завершения входа")
                    cookies = filter_cookies(raw_cookies)
                    names = {c["name"].lower() for c in cookies}
                    if any(any(hint in n for hint in _AUTH_COOKIE_HINTS) for n in names):
                        account = authenticate_callback(cookies)
                        if account:
                            self.save_session(cookies, account)
                            progress("Вход подтверждён, сессия сохранена в защищённом хранилище.")
                            return {"account_id": account, "cookies_count": len(cookies)}
                    for _ in range(4):
                        if cancel_event is not None and cancel_event.is_set():
                            raise AuthCancelled("Вход отменён")
                        try:
                            page.wait_for_timeout(250)
                        except PWError:
                            time.sleep(0.25)
                raise VKError("AUTH_TIMEOUT", "Время ожидания входа истекло", stage="auth")
            finally:
                try:
                    context.close()
                except Exception:
                    pass
