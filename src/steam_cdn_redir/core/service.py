"""Service lifecycle: hosts file, async redirector and status for the UI."""

from __future__ import annotations

import asyncio
import atexit
import collections
import logging
import os
import ssl
import threading
import time
from pathlib import Path

from .certs import ca_installed, ensure_certs, install_ca as install_ca_windows
from .config import (
    DEFAULT_TARGET_KEYS,
    MODES,
    TARGETS_BY_KEY,
    app_home,
    build_hosts_entries,
    default_hosts_path,
)
from .hosts import HostsManager, flush_dns
from .redirector import Redirector
from .steam_session import SteamTokenManager

_LOG = logging.getLogger("steam_cdn_redir")


class Service:
    def __init__(
        self,
        home: Path | str | None = None,
        hosts_path: Path | str | None = None,
        enabled_keys: tuple[str, ...] | list[str] | None = None,
        http_port: int = 80,
        https_port: int = 443,
        bind: str = "127.0.0.1",
        include_cache_hosts: bool | None = None,
        auto_restore: bool = True,
        mode: str = "smart",
    ):
        self.home = Path(home) if home else app_home()
        self.hosts = HostsManager(hosts_path or default_hosts_path(), self.home)
        if mode not in MODES:
            raise ValueError(f"未知模式: {mode}")
        self.mode = mode
        keys = tuple(enabled_keys) if enabled_keys else DEFAULT_TARGET_KEYS
        unknown = [key for key in keys if key not in TARGETS_BY_KEY]
        if unknown:
            raise ValueError(f"未知 CDN 目标: {', '.join(unknown)}")
        if not keys:
            raise ValueError("至少选择一个 CDN 目标")
        self.enabled_keys = keys
        self.targets = [TARGETS_BY_KEY[key] for key in keys]
        self.http_port = http_port
        self.https_port = https_port
        self.bind = bind
        self.include_cache_hosts = include_cache_hosts
        self._lock = threading.RLock()
        self._running = False
        self._loop: asyncio.AbstractEventLoop | None = None
        self._thread: threading.Thread | None = None
        self._redirector: Redirector | None = None
        self._hosts_applied = False
        self._include_cache_actual = False
        self._last_error: str | None = None
        self._started_at: float | None = None
        try:
            self._ca_installed: bool | None = ca_installed(self.home)
        except Exception:
            self._ca_installed = False
        self._logs: collections.deque = collections.deque(maxlen=1000)
        self._listeners = {"http": 0, "https": 0}
        if auto_restore:
            atexit.register(self.restore_hosts)

    # ------------------------------------------------------------------ log
    def log(self, message: str, level: str = "info") -> None:
        with self._lock:
            self._logs.append((time.time(), level, message))
        _LOG.log(getattr(logging, level.upper(), logging.INFO), message)

    # -------------------------------------------------------------- lifecycle
    def start(self) -> None:
        with self._lock:
            if self._running:
                return
            self._last_error = None
            certs = None
            try:
                certs = ensure_certs(self.home)
            except Exception as exc:  # pragma: no cover - environment dependent
                self.log(f"生成证书失败，将只启用 HTTP 重定向: {exc}", "warning")
            try:
                ca_ok = ca_installed(self.home)
            except Exception:
                ca_ok = False
            self._ca_installed = ca_ok
            include_cache = ca_ok if self.include_cache_hosts is None else self.include_cache_hosts
            hostnames = build_hosts_entries(
                self.enabled_keys, include_cache_hosts=include_cache, mode=self.mode
            )
            entries = [f"127.0.0.1 {host}" for host in hostnames]

            loop = asyncio.new_event_loop()
            loop.set_exception_handler(self._loop_exception_handler)
            thread = threading.Thread(target=loop.run_forever, name="cdn-redirector", daemon=True)
            thread.start()
            token_manager = (
                SteamTokenManager(log=self.log)
                if any(target.requires_token for target in self.targets)
                else None
            )
            redirector = Redirector(
                self.targets,
                host=self.bind,
                http_port=self.http_port,
                https_port=self.https_port,
                tls_cert=str(certs.server_chain) if certs else None,
                tls_key=str(certs.server_key) if certs else None,
                token_manager=token_manager,
            )
            try:
                future = asyncio.run_coroutine_threadsafe(redirector.start(), loop)
                future.result(timeout=20)
            except Exception as exc:
                self.log(f"启动本地重定向服务失败: {exc}", "error")
                self._shutdown_loop(loop, thread, redirector)
                self._last_error = str(exc)
                raise RuntimeError(f"启动本地重定向服务失败: {exc}") from exc

            try:
                result = self.hosts.apply(entries)
                flush_dns()
            except Exception as exc:
                self.log(f"写入 hosts 失败: {exc}", "error")
                self._shutdown_loop(loop, thread, redirector)
                self._last_error = str(exc)
                raise RuntimeError(f"写入 hosts 失败（请以管理员身份运行）: {exc}") from exc

            self._loop = loop
            self._thread = thread
            self._redirector = redirector
            self._running = True
            self._hosts_applied = True
            self._include_cache_actual = include_cache
            self._started_at = time.time()
            self._listeners = {"http": redirector.http_port, "https": redirector.https_port}
            cache_note = "开启" if include_cache else "关闭（CA 未安装）"
            https_note = f"{redirector.https_port}" if redirector.https_port else "未启用"
            self.log(
                f"重定向已启动（{'智能' if self.mode == 'smart' else '强制'}模式）：HTTP {redirector.http_port} / HTTPS {https_note}，"
                f"hosts 条目 {result.entries}，SteamCache 拦截{cache_note}，目标 {', '.join(t.name for t in self.targets)}"
            )

    def stop(self) -> None:
        with self._lock:
            if not self._running and self._loop is None:
                return
            if self._hosts_applied:
                try:
                    changed = self.hosts.restore()
                    flush_dns()
                    self._hosts_applied = False
                    self.log("hosts 已恢复" + ("（已移除托管条目）" if changed else "（无托管条目）"))
                except Exception as exc:
                    self._last_error = str(exc)
                    self.log(f"恢复 hosts 失败: {exc}", "error")
            redirector = self._redirector
            loop = self._loop
            thread = self._thread
            self._redirector = None
            self._loop = None
            self._thread = None
            self._running = False
            self._shutdown_loop(loop, thread, redirector)
            self._listeners = {"http": 0, "https": 0}
            self.log("重定向已停止")

    def _shutdown_loop(
        self,
        loop: asyncio.AbstractEventLoop | None,
        thread: threading.Thread | None,
        redirector: Redirector | None,
    ) -> None:
        if loop is not None and redirector is not None:
            try:
                future = asyncio.run_coroutine_threadsafe(redirector.stop(), loop)
                future.result(timeout=10)
            except Exception:
                pass
        if loop is not None:
            try:
                loop.call_soon_threadsafe(loop.stop)
            except Exception:
                pass
        if thread is not None:
            thread.join(timeout=5)
        if loop is not None:
            try:
                loop.close()
            except Exception:
                pass

    @staticmethod
    def _loop_exception_handler(loop: asyncio.AbstractEventLoop, context: dict) -> None:
        exc = context.get("exception")
        if isinstance(exc, (ssl.SSLError, ConnectionError, OSError)):
            return
        loop.default_exception_handler(context)

    # ------------------------------------------------------------- operations
    def restore_hosts(self) -> None:
        """Emergency restore, safe to call from atexit or another thread."""
        try:
            self.hosts.restore()
            flush_dns()
            self._hosts_applied = False
            self.log("已恢复 hosts（退出清理）")
        except Exception:
            pass

    def install_ca(self) -> tuple[bool, str]:
        try:
            ensure_certs(self.home)
        except Exception as exc:
            return False, f"生成证书失败: {exc}"
        ok, message = install_ca_windows(self.home)
        self._ca_installed = ok
        self.log(message, "info" if ok else "error")
        return ok, message

    def ca_status(self) -> bool:
        try:
            return ca_installed(self.home)
        except Exception:
            return False

    # ---------------------------------------------------------------- status
    def snapshot(self) -> dict:
        with self._lock:
            redirector = self._redirector
            stats = redirector.stats.snapshot() if redirector else {
                "requests": 0,
                "errors": 0,
                "by_target": {},
                "recent": [],
                "started_at": 0.0,
                "uptime": 0.0,
            }
            return {
                "running": self._running,
                "mode": self.mode,
                "hosts_applied": self._hosts_applied,
                "started_at": self._started_at,
                "uptime": time.time() - self._started_at if self._started_at else 0.0,
                "listeners": dict(self._listeners),
                "targets": [
                    {"key": target.key, "name": target.name, "host": target.host, "note": target.note}
                    for target in self.targets
                ],
                "include_cache_hosts": self._include_cache_actual,
                "ca_installed": bool(self._ca_installed),
                "requests": stats["requests"],
                "errors": stats["errors"],
                "by_target": stats["by_target"],
                "target_health": redirector.health_snapshot() if redirector else {},
                "token_status": redirector.token_manager.status() if redirector and redirector.token_manager else {},
                "recent": stats["recent"],
                "logs": list(self._logs)[-300:],
                "last_error": self._last_error,
            }
