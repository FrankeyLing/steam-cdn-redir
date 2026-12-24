from __future__ import annotations

import asyncio
import ssl
import time

from steam_cdn_redir.core.certs import ensure_certs
from steam_cdn_redir.core.config import CdnTarget, TARGETS, TARGETS_BY_KEY
from steam_cdn_redir.core.redirector import Redirector


async def _one_request(port: int, host: str, path: str, ssl_ctx=None, server_hostname=None):
    reader, writer = await asyncio.open_connection("127.0.0.1", port, ssl=ssl_ctx, server_hostname=server_hostname)
    request = f"GET {path} HTTP/1.1\r\nHost: {host}\r\nConnection: keep-alive\r\n\r\n".encode()
    writer.write(request)
    await writer.drain()
    raw = await reader.readuntil(b"\r\n\r\n")
    headers = {}
    for line in raw.decode("latin-1").split("\r\n")[1:]:
        if ":" in line:
            key, value = line.split(":", 1)
            headers[key.strip().lower()] = value.strip()
    writer.close()
    await writer.wait_closed()
    return raw, headers


def test_redirect_round_robin_and_path():
    async def run():
        targets = [
            CdnTarget("a", "A", "st.dl.bscstorage.net", "", weight=1.0),
            CdnTarget("b", "B", "google2.cdn.steampipe.steamcontent.com", "", weight=1.0),
        ]
        redirector = Redirector(targets, http_port=0, https_port=0)
        await redirector.start()
        port = redirector.http_port
        reader, writer = await asyncio.open_connection("127.0.0.1", port)
        locations = []
        for index in range(4):
            path = f"/depot/1245624/chunk/sha{index}?token=old"
            writer.write(
                f"GET {path} HTTP/1.1\r\nHost: cache1-hkg1.steamcontent.com\r\nConnection: keep-alive\r\n\r\n".encode()
            )
            await writer.drain()
            head = await reader.readuntil(b"\r\n\r\n")
            text = head.decode("latin-1")
            assert text.startswith("HTTP/1.1 302 Found"), text
            assert "Connection: keep-alive" in text
            for line in text.split("\r\n"):
                if line.lower().startswith("location:"):
                    locations.append(line.split(":", 1)[1].strip())
        writer.close()
        await writer.wait_closed()
        targets_order = [location.split("/")[2] for location in locations]
        assert targets_order == [
            "st.dl.bscstorage.net",
            "google2.cdn.steampipe.steamcontent.com",
            "st.dl.bscstorage.net",
            "google2.cdn.steampipe.steamcontent.com",
        ]
        assert locations[0].endswith("/depot/1245624/chunk/sha0")
        assert "token=old" not in locations[0]
        assert redirector.stats.requests == 4
        await redirector.stop()

    asyncio.run(run())


def test_https_interception(tmp_path):
    paths = ensure_certs(tmp_path)

    async def run():
        redirector = Redirector(
            [TARGETS_BY_KEY["baishan"]],
            http_port=0,
            https_port=0,
            tls_cert=str(paths.server_chain),
            tls_key=str(paths.server_key),
        )
        await redirector.start()
        assert redirector.https_port > 0
        context = ssl.create_default_context(cafile=str(paths.ca_cert))
        raw, headers = await _one_request(
            redirector.https_port,
            "cache1-hkg1.steamcontent.com",
            "/depot/1245624/chunk/abc",
            ssl_ctx=context,
            server_hostname="cache1-hkg1.steamcontent.com",
        )
        assert b"302 Found" in raw
        assert headers["location"].startswith("http://st.dl.bscstorage.net/depot/1245624/chunk/abc")
        await redirector.stop()

    asyncio.run(run())


def test_slow_target_is_avoided():
    async def run():
        redirector = Redirector(
            [TARGETS_BY_KEY["baishan"], TARGETS_BY_KEY["alibaba"]], http_port=0, https_port=0
        )
        # Before probes, static weights strongly prefer Baishan over the known
        # slow Alibaba endpoint, but never fully deadlock the slow one.
        picks = [redirector._pick_target("cache1-hkg1.steamcontent.com").key for _ in range(200)]
        assert picks.count("baishan") >= 190
        # After a probe, a 1 Mbps target against 100 Mbps is dropped entirely.
        redirector._health["baishan"] = {"ok": True, "mbps": 100.0}
        redirector._health["alibaba"] = {"ok": True, "mbps": 1.0}
        picks = [redirector._pick_target("cache1-hkg1.steamcontent.com").key for _ in range(50)]
        assert set(picks) == {"baishan"}
        # If the best target dies, selection falls back instead of deadlocking.
        redirector._health["baishan"] = {"ok": False, "mbps": 0.0}
        redirector._health["alibaba"] = {"ok": True, "mbps": 5.0}
        assert redirector._pick_target("cache1-hkg1.steamcontent.com").key == "alibaba"

    asyncio.run(run())


class _FakeTokenManager:
    def __init__(self, tokens):
        self.tokens = tokens
        self.calls = []

    def credentials(self):
        return object()

    async def get_token(self, depot_id, host):
        self.calls.append((depot_id, host))
        return self.tokens.get(host)

    async def close(self):
        return None


def test_token_target_redirects_with_token_and_falls_back():
    async def run():
        manager = _FakeTokenManager({"dl.steam.clngaa.com": "?t=123&k=abc"})
        redirector = Redirector(
            [TARGETS_BY_KEY["clngaa"], TARGETS_BY_KEY["baishan"]],
            http_port=0,
            https_port=0,
            token_manager=manager,
        )
        redirector._probe_interval = 10 ** 9
        redirector._last_probe_at = time.time()
        await redirector.start()
        redirector._probe_interval = 10 ** 9
        redirector._last_probe_at = time.time()
        port = redirector.http_port
        raw, headers = await _one_request(
            port, "cache1-hkg1.steamcontent.com", "/depot/730/chunk/abc"
        )
        assert b"302 Found" in raw
        assert headers["location"] == "http://dl.steam.clngaa.com/depot/730/chunk/abc?t=123&k=abc"
        assert manager.calls == [(730, "dl.steam.clngaa.com")]
        await redirector.stop()

        # A failed token lookup falls back to the tokenless target.
        manager2 = _FakeTokenManager({})
        redirector2 = Redirector(
            [TARGETS_BY_KEY["clngaa"], TARGETS_BY_KEY["baishan"]],
            http_port=0,
            https_port=0,
            token_manager=manager2,
        )
        redirector2._probe_interval = 10 ** 9
        redirector2._last_probe_at = time.time()
        await redirector2.start()
        redirector2._probe_interval = 10 ** 9
        redirector2._last_probe_at = time.time()
        raw2, headers2 = await _one_request(
            redirector2.http_port, "cache1-hkg1.steamcontent.com", "/depot/730/chunk/abc"
        )
        assert b"302 Found" in raw2
        assert headers2["location"] == "http://st.dl.bscstorage.net/depot/730/chunk/abc"
        await redirector2.stop()

    asyncio.run(run())


def test_keep_alive_throughput_smoke():
    async def run():
        targets = list(TARGETS)
        redirector = Redirector(targets, http_port=0, https_port=0)
        await redirector.start()
        port = redirector.http_port

        async def worker(count: int):
            reader, writer = await asyncio.open_connection("127.0.0.1", port)
            for index in range(count):
                writer.write(
                    f"GET /depot/1/chunk/{index} HTTP/1.1\r\nHost: cache1-hkg1.steamcontent.com\r\n\r\n".encode()
                )
                await writer.drain()
                head = await reader.readuntil(b"\r\n\r\n")
                assert b"302 Found" in head
            writer.close()
            await writer.wait_closed()

        await asyncio.gather(*(worker(100) for _ in range(20)))
        assert redirector.stats.requests == 2000
        await redirector.stop()

    asyncio.run(run())
