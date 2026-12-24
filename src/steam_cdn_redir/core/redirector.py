"""Async, keep-alive HTTP/HTTPS redirector.

The old implementation used Flask's development server, which sends
``Connection: close`` on every response and performs each TLS handshake in the
accept loop.  This server keeps HTTP/1.1 connections alive and handles TLS in
the asyncio event loop, so a chunk request costs one small parse plus a 302
response instead of a fresh TCP/TLS connection, a Python thread and a
stdin/stdout round trip through a Node.js process.
"""

from __future__ import annotations

import asyncio
import collections
import re
import ssl
import time
from dataclasses import dataclass, field
from typing import Iterable
from urllib.parse import urljoin, urlsplit

from .config import CdnTarget

_MAX_HEADER_BYTES = 64 * 1024
_MAX_HEADERS = 100
_DEPOT_RE = re.compile(r"^/depot/(\d+)(?:/|$)")


async def _probe_http_get(host: str, path: str, redirects: int = 3) -> tuple[int, int]:
    """Fetch a Range of a chunk, following CDN 302 redirects, return (status, bytes)."""
    current_host = host
    current_path = path
    status = 0
    for _ in range(redirects):
        writer = None
        try:
            reader, writer = await asyncio.wait_for(asyncio.open_connection(current_host, 80), timeout=4)
            request = (
                f"GET {current_path} HTTP/1.1\r\n"
                f"Host: {current_host}\r\n"
                "Range: bytes=0-131071\r\n"
                "Connection: close\r\n\r\n"
            )
            writer.write(request.encode("ascii", "ignore"))
            await writer.drain()
            header = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), timeout=5)
            lines = header.decode("latin-1").split("\r\n")
            status = int(lines[0].split(" ", 2)[1])
            headers: dict[str, str] = {}
            for line in lines[1:]:
                if ":" in line:
                    key, value = line.split(":", 1)
                    headers[key.strip().lower()] = value.strip()
            if status in (301, 302, 303, 307, 308) and "location" in headers:
                location = urljoin(f"http://{current_host}{current_path}", headers["location"])
                parsed = urlsplit(location)
                if parsed.scheme != "http" or not parsed.hostname:
                    return status, 0
                current_host = parsed.hostname
                current_path = parsed.path + (f"?{parsed.query}" if parsed.query else "")
                continue
            if status in (200, 206):
                try:
                    content_length = int(headers.get("content-length", "0") or "0")
                except ValueError:
                    content_length = 0
                want = min(content_length, 131072) if content_length else 131072
                body = await asyncio.wait_for(reader.readexactly(want), timeout=8)
                return status, len(body)
            return status, 0
        finally:
            if writer is not None:
                try:
                    writer.close()
                except Exception:
                    pass
    return status, 0


@dataclass
class Stats:
    requests: int = 0
    errors: int = 0
    by_target: collections.Counter = field(default_factory=collections.Counter)
    recent: collections.deque = field(default_factory=lambda: collections.deque(maxlen=200))
    started_at: float = field(default_factory=time.time)

    def snapshot(self) -> dict:
        return {
            "requests": self.requests,
            "errors": self.errors,
            "by_target": dict(self.by_target),
            "recent": list(self.recent),
            "started_at": self.started_at,
            "uptime": max(0.0, time.time() - self.started_at),
        }


class Redirector:
    def __init__(
        self,
        targets: Iterable[CdnTarget],
        host: str = "127.0.0.1",
        http_port: int = 80,
        https_port: int = 443,
        tls_cert: str | None = None,
        tls_key: str | None = None,
        token_manager=None,
    ):
        self.targets = list(targets)
        if not self.targets:
            raise ValueError("至少需要一个 CDN 目标")
        self.host = host
        self.http_port = http_port
        self.https_port = https_port
        self.tls_cert = tls_cert
        self.tls_key = tls_key
        self.token_manager = token_manager
        self.stats = Stats()
        self._servers: list[asyncio.AbstractServer] = []
        self._connections: set[asyncio.StreamWriter] = set()
        self._closed = False
        self._static_weights = {t.key: max(0.001, float(t.weight)) for t in self.targets}
        self._current_weights = {t.key: 0.0 for t in self.targets}
        self._health: dict[str, dict] = {}
        self._probe_tasks: set[asyncio.Task] = set()
        self._last_probe_at = 0.0
        self._probe_interval = 30.0

    # ------------------------------------------------------------------ life
    async def start(self) -> None:
        self._servers = []
        self._closed = False
        self.stats = Stats()
        self._current_weights = {t.key: 0.0 for t in self.targets}
        self._health = {}
        self._last_probe_at = 0.0
        if self.token_manager is not None and any(t.requires_token for t in self.targets):
            self.token_manager.credentials()
        http_server = await asyncio.start_server(
            self._handle_client,
            host=self.host,
            port=self.http_port,
            backlog=1024,
            reuse_address=True,
            limit=_MAX_HEADER_BYTES,
        )
        self._servers.append(http_server)
        self.http_port = self._bound_port(http_server, self.http_port)

        if self.tls_cert and self.tls_key:
            try:
                context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
                context.minimum_version = ssl.TLSVersion.TLSv1_2
                context.load_cert_chain(self.tls_cert, self.tls_key)
                try:
                    context.num_tickets = 4
                except AttributeError:
                    pass
                https_server = await asyncio.start_server(
                    self._handle_client,
                    host=self.host,
                    port=self.https_port,
                    backlog=1024,
                    reuse_address=True,
                    limit=_MAX_HEADER_BYTES,
                    ssl=context,
                    ssl_handshake_timeout=10,
                )
                self._servers.append(https_server)
                self.https_port = self._bound_port(https_server, self.https_port)
            except OSError:
                # Port 443 unavailable or certificate rejected.  HTTP is still
                # useful for current Steam CDN sources; report it as disabled.
                self.https_port = 0
            except ssl.SSLError:
                self.https_port = 0
        else:
            self.https_port = 0

    @staticmethod
    def _bound_port(server: asyncio.AbstractServer, fallback: int) -> int:
        try:
            return int(server.sockets[0].getsockname()[1])
        except (IndexError, OSError):
            return fallback

    async def stop(self) -> None:
        self._closed = True
        for task in list(self._probe_tasks):
            task.cancel()
        self._probe_tasks.clear()
        for writer in list(self._connections):
            try:
                writer.close()
            except Exception:
                pass
        for writer in list(self._connections):
            try:
                await writer.wait_closed()
            except Exception:
                pass
        self._connections.clear()
        for server in self._servers:
            server.close()
        for server in self._servers:
            try:
                await server.wait_closed()
            except Exception:
                pass
        self._servers.clear()
        if self.token_manager is not None:
            try:
                await self.token_manager.close()
            except Exception:
                pass

    # --------------------------------------------------------------- request
    def _effective_weights(self, candidates: list[CdnTarget]) -> dict[str, float]:
        base = {t.key: self._static_weights[t.key] for t in candidates}
        measured = {
            t.key: float(self._health[t.key].get("mbps", 0.0))
            for t in candidates
            if t.key in self._health and self._health[t.key].get("ok")
        }
        if not measured:
            return base
        best = max(measured.values())
        weights: dict[str, float] = {}
        for t in candidates:
            health = self._health.get(t.key)
            if health is None:
                weights[t.key] = base[t.key]
            elif not health.get("ok"):
                weights[t.key] = 0.0
            else:
                mbps = float(health.get("mbps", 0.0))
                # A target below 5% of the best measured target is effectively
                # dead for this download; keep probing so it can come back.
                weights[t.key] = 0.0 if best > 0 and mbps < max(1.0, best * 0.05) else max(0.001, mbps)
        if sum(weights.values()) <= 0:
            return base
        return weights

    def _pick_target(self, original_host: str, exclude: set[str] | None = None) -> CdnTarget | None:
        excluded = exclude or set()
        candidates = [
            t for t in self.targets
            if t.host.lower() != original_host
            and t.key not in excluded
            and (not t.requires_token or self.token_manager is not None)
        ]
        if not candidates:
            return None
        weights = self._effective_weights(candidates)
        total = sum(weights.values())
        for t in candidates:
            self._current_weights[t.key] = self._current_weights.get(t.key, 0.0) + weights[t.key]
        best = max(candidates, key=lambda t: self._current_weights[t.key])
        self._current_weights[best.key] -= total
        return best

    @staticmethod
    def _depot_id(path: str) -> int | None:
        match = _DEPOT_RE.match(path or "")
        return int(match.group(1)) if match else None

    async def _resolve_target(self, original_host: str, path: str) -> tuple[CdnTarget | None, str]:
        """Pick a target and obtain its per-depot token when required."""
        depot_id = self._depot_id(path)
        excluded: set[str] = set()
        while True:
            target = self._pick_target(original_host, excluded)
            if target is None:
                return None, ""
            if not target.requires_token:
                return target, ""
            if self.token_manager is None or depot_id is None:
                excluded.add(target.key)
                continue
            token = await self.token_manager.get_token(depot_id, target.host)
            if token:
                return target, token
            excluded.add(target.key)

    def health_snapshot(self) -> dict:
        return {key: dict(value) for key, value in self._health.items()}

    # ---------------------------------------------------------------- probes
    def _maybe_schedule_probe(self, path: str) -> None:
        if self._closed or not path or not path.startswith("/depot/"):
            return
        now = time.time()
        if now - self._last_probe_at < self._probe_interval:
            return
        self._last_probe_at = now
        task = asyncio.create_task(self._probe_all(path))
        self._probe_tasks.add(task)
        task.add_done_callback(self._probe_tasks.discard)

    async def _probe_all(self, path: str) -> None:
        depot_id = self._depot_id(path)
        await asyncio.gather(*(self._probe_target(t, path, depot_id) for t in self.targets), return_exceptions=True)

    async def _probe_target(self, target: CdnTarget, path: str, depot_id: int | None = None) -> None:
        started = 0.0
        try:
            probe_path = path
            if target.requires_token:
                if self.token_manager is None or depot_id is None:
                    raise RuntimeError("no token manager")
                token = await asyncio.wait_for(self.token_manager.get_token(depot_id, target.host), timeout=12)
                if not token:
                    raise RuntimeError("token unavailable")
                probe_path = path + token
            started = time.perf_counter()
            status, byte_count = await _probe_http_get(target.host, probe_path)
            elapsed = max(0.001, time.perf_counter() - started)
            if status in (200, 206) and byte_count:
                mbps = byte_count * 8 / elapsed / 1_000_000
                self._health[target.key] = {
                    "ok": True,
                    "mbps": round(mbps, 1),
                    "status": status,
                    "bytes": byte_count,
                    "at": time.time(),
                }
            else:
                self._health[target.key] = {
                    "ok": False,
                    "mbps": 0.0,
                    "status": status,
                    "error": f"HTTP {status}",
                    "at": time.time(),
                }
        except Exception as exc:
            self._health[target.key] = {
                "ok": False,
                "mbps": 0.0,
                "error": type(exc).__name__,
                "at": time.time(),
            }

    async def _handle_client(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        self._connections.add(writer)
        try:
            sock = writer.get_extra_info("socket")
            if sock is not None:
                try:
                    import socket as _socket
                    sock.setsockopt(_socket.IPPROTO_TCP, _socket.TCP_NODELAY, 1)
                except OSError:
                    pass
            while not self._closed:
                request_line = await reader.readline()
                if not request_line:
                    break
                if len(request_line) > 8192:
                    break
                try:
                    method, raw_target, version = request_line.decode("latin-1").strip().split()
                except ValueError:
                    self.stats.errors += 1
                    break
                headers: dict[str, str] = {}
                too_large = False
                for _ in range(_MAX_HEADERS):
                    line = await reader.readline()
                    if not line or line in (b"\r\n", b"\n"):
                        break
                    if len(line) > 8192:
                        too_large = True
                        break
                    try:
                        name, value = line.decode("latin-1").split(":", 1)
                    except ValueError:
                        continue
                    headers[name.strip().lower()] = value.strip()
                if too_large:
                    self.stats.errors += 1
                    break

                # Drain an optional request body (Steam uses GET/HEAD only).
                try:
                    body_len = int(headers.get("content-length", "0") or "0")
                except ValueError:
                    body_len = 0
                if body_len > 0:
                    if body_len > 1_000_000:
                        break
                    await reader.readexactly(body_len)

                if method not in ("GET", "HEAD"):
                    await self._write_response(writer, b"HTTP/1.1 405 Method Not Allowed\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                    break

                parsed = urlsplit(raw_target)
                path = parsed.path or "/"
                original_host = headers.get("host", "").split(":", 1)[0].strip().lower()
                self._maybe_schedule_probe(path)
                target, target_token = await self._resolve_target(original_host, path)
                if target is None:
                    await self._write_response(writer, b"HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                    break

                location = f"http://{target.host}{path}{target_token}"
                connection_header = b"keep-alive"
                if version.upper() == "HTTP/1.0" and headers.get("connection", "").lower() != "keep-alive":
                    connection_header = b"close"
                if headers.get("connection", "").lower() == "close":
                    connection_header = b"close"
                response = (
                    b"HTTP/1.1 302 Found\r\n"
                    b"Location: " + location.encode("ascii", "ignore") + b"\r\n"
                    b"Content-Length: 0\r\n"
                    b"Cache-Control: no-store\r\n"
                    b"Connection: " + connection_header + b"\r\n\r\n"
                )
                await self._write_response(writer, response)
                self.stats.requests += 1
                self.stats.by_target[target.key] += 1
                if len(self.stats.recent) < 200 or self.stats.requests % 50 == 0:
                    self.stats.recent.append((time.time(), original_host, target.key, path))
                if connection_header == b"close":
                    break
        except (ConnectionError, asyncio.IncompleteReadError, asyncio.LimitOverrunError, ssl.SSLError, OSError):
            pass
        except Exception:
            self.stats.errors += 1
        finally:
            self._connections.discard(writer)
            try:
                writer.close()
            except Exception:
                pass
            try:
                await writer.wait_closed()
            except Exception:
                pass

    @staticmethod
    async def _write_response(writer: asyncio.StreamWriter, data: bytes) -> None:
        writer.write(data)
        await writer.drain()
