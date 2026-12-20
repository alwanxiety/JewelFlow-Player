"""Ошибки и безопасная диагностика: без cookies, токенов и подписанных URL."""
from __future__ import annotations

import logging
import os
import re
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable, Optional
from urllib.parse import urlsplit

ROOT = Path(__file__).resolve().parent.parent
LOCALAPPDATA = os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")
DATA_DIR = Path(os.environ.get("JEWELFLOW_VK_DATA") or (Path(LOCALAPPDATA) / "JewelFlow" / "VK"))
LOG_DIR = DATA_DIR / "logs"

_SECRET_QUERY = re.compile(r"(?i)(extra|sig|token|hash|key|access_token|cookie)=([^&\s\"']+)")


def redact_url(url: str) -> str:
    """Оставляет только схему, хост и путь: query/fragment могут содержать подписи."""
    try:
        parts = urlsplit(url)
        host = parts.hostname or ""
        if parts.port:
            host += f":{parts.port}"
        return f"{parts.scheme}://{host}{parts.path}" if parts.scheme else parts.path
    except Exception:
        return "[redacted-url]"


def sanitize(text: str) -> str:
    text = _SECRET_QUERY.sub(lambda m: f"{m.group(1)}=[REDACTED]", text)
    return text[:400]


class VKError(Exception):
    def __init__(
        self,
        code: str,
        message: str,
        *,
        stage: str = "unknown",
        http_status: Optional[int] = None,
        retryable: bool = False,
        details: Optional[dict[str, Any]] = None,
    ) -> None:
        super().__init__(message)
        self.code = code
        self.message = message
        self.stage = stage
        self.http_status = http_status
        self.retryable = retryable
        self.details = details or {}

    def public(self) -> dict[str, Any]:
        out: dict[str, Any] = {"code": self.code, "message": self.message, "stage": self.stage}
        if self.http_status is not None:
            out["http_status"] = self.http_status
        if self.details:
            out["details"] = self.details
        return out

    def __str__(self) -> str:
        return f"[{self.code}] {self.message}"


class AuthRequired(VKError):
    def __init__(self, message: str = "Требуется авторизация ВКонтакте") -> None:
        super().__init__("AUTH_REQUIRED", message, stage="auth")


class AuthCancelled(VKError):
    def __init__(self, message: str = "Авторизация отменена или окно закрыто") -> None:
        super().__init__("AUTH_CANCELLED", message, stage="auth")


class TrackUnavailable(VKError):
    def __init__(self, message: str = "Трек недоступен для воспроизведения") -> None:
        super().__init__("TRACK_UNAVAILABLE", message, stage="resolve")


@dataclass
class DiagEvent:
    stage: str
    ok: Optional[bool]
    elapsed_ms: Optional[float] = None
    data: dict[str, Any] = field(default_factory=dict)


class Diagnostics:
    """Сбор событий и запись в data/logs/diagnostics.log (только метаданные)."""

    def __init__(self) -> None:
        self.events: list[DiagEvent] = []
        self.session_requests = 0
        self.session_request_bytes = 0
        self.logger = logging.getLogger("vkmusictest.diag")
        if not self.logger.handlers:
            LOG_DIR.mkdir(parents=True, exist_ok=True)
            handler = logging.FileHandler(LOG_DIR / "diagnostics.log", encoding="utf-8")
            handler.setFormatter(logging.Formatter("%(asctime)s %(levelname)s %(message)s"))
            self.logger.addHandler(handler)
            self.logger.setLevel(logging.INFO)
            self.logger.propagate = False

    def emit(self, stage: str, ok: Optional[bool] = None, elapsed_ms: Optional[float] = None, **data: Any) -> DiagEvent:
        ev = DiagEvent(stage=stage, ok=ok, elapsed_ms=elapsed_ms, data=data)
        self.events.append(ev)
        level = logging.ERROR if ok is False else logging.INFO
        fields = " ".join(f"{k}={sanitize(str(v))}" for k, v in data.items())
        self.logger.log(level, "stage=%s ok=%s ms=%s %s", stage, ok, elapsed_ms, fields)
        return ev

    def reset(self) -> None:
        self.events.clear()


def measured(diag: Optional[Diagnostics], stage: str, **data: Any):
    """Контекстный менеджер для замера времени этапа."""
    class _Ctx:
        def __enter__(self):
            self.t0 = time.perf_counter()
            return self

        def __exit__(self, exc_type, exc, tb):
            ms = (time.perf_counter() - self.t0) * 1000
            if exc is not None:
                diag.emit(stage, False, round(ms, 1), error=getattr(exc, "code", type(exc).__name__), **data)
            else:
                diag.emit(stage, True, round(ms, 1), **data)
            return False

    return _Ctx()
