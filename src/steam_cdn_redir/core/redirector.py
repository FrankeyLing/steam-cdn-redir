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
import ssl
import time
from dataclasses import dataclass, field
from typing import Iterable
from urllib.parse import urlsplit

from .config import CdnTarget

_MAX_HEADER_BYTES = 64 * 1024
_MAX_HEADERS = 100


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
    ):
        self.targets = list(targets)
        if not self.targets:
            raise ValueError("至少需要一个 CDN 目标")
        self.host = host
        self.http_port = http_port
        self.https_port = https_port
        self.tls_cert = tls_cert
        self.tls_key = tls_key
        self.stats = Stats()
        self._servers: list[asyncio.AbstractServer] = []
        self._connections: set[asyncio.StreamWriter] = set()
        self._rr = 0
        self._closed = False

    # ------------------------------------------------------------------ life
    async def start(self) -> None:
        self._servers = []
        self._closed = False
        self.stats = Stats()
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

    # --------------------------------------------------------------- request
    def _pick_target(self, original_host: str) -> CdnTarget | None:
        count = len(self.targets)
        start = self._rr
        self._rr = (self._rr + 1) % count
        for offset in range(count):
            target = self.targets[(start + offset) % count]
            if target.host.lower() != original_host:
                return target
        return None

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
                target = self._pick_target(original_host)
                if target is None:
                    await self._write_response(writer, b"HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                    break

                location = f"http://{target.host}{path}"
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
