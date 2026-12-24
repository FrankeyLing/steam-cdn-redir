"""Use the local Steam client's remembered login to obtain CDN auth tokens.

The Steam client stores a per-account refresh token in
``%LOCALAPPDATA%\\Steam\\local.vdf`` under ``ConnectCache``.  The value is
DPAPI-encrypted with the ASCII account name as optional entropy.

This module reads that token (read-only, in memory only), logs on to Steam CM
over WebSocket, and calls the modern unified service
``ContentServerDirectory.GetCDNAuthToken#1`` for a depot + CDN host.  Tokens
are cached in memory until shortly before their expiration and are never
written to disk or logged.
"""

from __future__ import annotations

import asyncio
import base64
import binascii
import gzip
import json
import os
import re
import struct
import time
import zlib
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

os.environ.setdefault("PROTOCOL_BUFFERS_PYTHON_IMPLEMENTATION", "python")

try:
    import websockets
    from steam.core.msg import Msg, MsgProto
    from steam.core import crypto
    from steam.enums import EResult, EOSType
    from steam.enums.emsg import EMsg
    from steam.steamid import SteamID
    from steam.utils.proto import clear_proto_bit, is_proto

    _IMPORT_ERROR: Exception | None = None
except Exception as exc:  # pragma: no cover - optional dependency at runtime
    websockets = None  # type: ignore[assignment]
    _IMPORT_ERROR = exc

# The CM accepts any owned app id for GetCDNAuthToken; the depot id from the
# Steam request is what matters.  Keep the value the original project used.
DEFAULT_APP_ID = 553850
METHOD_GET_CDN_AUTH_TOKEN = "ContentServerDirectory.GetCDNAuthToken#1"

# Common Steam CM WebSocket endpoints.  The first reachable one is used.
CM_ENDPOINTS: tuple[str, ...] = (
    "wss://cmp1-fra1.steamserver.net:443/cmsocket/",
    "wss://cmp2-fra1.steamserver.net:27019/cmsocket/",
    "wss://cmp2-fra2.steamserver.net:27018/cmsocket/",
    "wss://cmp1-fra2.steamserver.net:27024/cmsocket/",
    "wss://cmp1-tyo3.steamserver.net:27018/cmsocket/",
)


@dataclass(frozen=True)
class SteamCredentials:
    account_name: str
    steamid64: str
    refresh_token: str


@dataclass
class ConnectionState:
    key: bytes | None = None
    hmac: bytes | None = None
    steamid: object | None = None
    session: int | None = None
    pending_key: tuple[bytes, bytes] | None = None


# --------------------------------------------------------------------------- #
# Local credential extraction
# --------------------------------------------------------------------------- #
def _dpapi_decrypt(raw: bytes, entropy: bytes) -> bytes:
    import ctypes

    class DataBlob(ctypes.Structure):
        _fields_ = [("cbData", ctypes.c_uint32), ("pbData", ctypes.POINTER(ctypes.c_char))]

    buf = ctypes.create_string_buffer(raw, len(raw))
    ent = ctypes.create_string_buffer(entropy, len(entropy))
    in_blob = DataBlob(len(raw), buf)
    ent_blob = DataBlob(len(entropy), ent)
    out = DataBlob()
    ok = ctypes.windll.crypt32.CryptUnprotectData(
        ctypes.byref(in_blob), None, ctypes.byref(ent_blob), None, None, 0, ctypes.byref(out)
    )
    if not ok:
        raise OSError(ctypes.GetLastError())
    try:
        return ctypes.string_at(out.pbData, out.cbData)
    finally:
        ctypes.windll.kernel32.LocalFree(out.pbData)


def _b64url_decode(text: str) -> bytes:
    return base64.urlsafe_b64decode(text + "=" * (-len(text) % 4))


def _token_claims(token: str) -> dict | None:
    try:
        payload = json.loads(_b64url_decode(token.split(".")[1]))
    except Exception:
        return None
    return payload if isinstance(payload, dict) else None


def _steam_dir() -> Path | None:
    override = os.environ.get("STEAM_DIR")
    if override and Path(override).exists():
        return Path(override)
    if os.name == "nt":
        try:
            import winreg

            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as key:
                value, _ = winreg.QueryValueEx(key, "SteamPath")
                path = Path(value)
                if path.exists():
                    return path
        except Exception:
            pass
    for candidate in (r"C:\Program Files (x86)\Steam", r"C:\Program Files\Steam"):
        if Path(candidate).exists():
            return Path(candidate)
    return None


def load_steam_credentials(steam_dir: Path | str | None = None) -> SteamCredentials | None:
    """Read and validate the remembered account refresh token, if present.

    Returns ``None`` when no valid, decryptable refresh token is available.
    The token is never logged or written anywhere.
    """
    if os.name != "nt":
        return None
    steam_root = Path(steam_dir) if steam_dir else _steam_dir()
    if steam_root is None:
        return None
    loginusers = steam_root / "config" / "loginusers.vdf"
    local_vdf = Path(os.environ.get("LOCALAPPDATA", "")) / "Steam" / "local.vdf"
    try:
        login_text = loginusers.read_text(encoding="utf-8", errors="ignore")
        local_text = local_vdf.read_text(encoding="utf-8", errors="ignore")
    except OSError:
        return None

    accounts: list[tuple[int, str, str]] = []
    for match in re.finditer(r'"(\d{17})"\s*\{(.*?)\n\t*\}', login_text, re.S):
        steamid, block = match.group(1), match.group(2)
        name_match = re.search(r'"AccountName"\s+"([^"]+)"', block)
        ts_match = re.search(r'"timestamp"\s+"(\d+)"', block)
        if name_match:
            accounts.append((int(ts_match.group(1)) if ts_match else 0, steamid, name_match.group(1)))
    accounts.sort(reverse=True)

    cache_match = re.search(r'"ConnectCache"\s*\{(.*?)\n\t*\}', local_text, re.S)
    if not cache_match:
        return None
    entries = dict(re.findall(r'"([0-9a-fA-F]+)"\s+"([0-9a-fA-F]{50,})"', cache_match.group(1)))

    for _, steamid, account in accounts:
        crc = zlib.crc32(account.encode()) & 0xFFFFFFFF
        key = next(
            (name for name in entries if name.lower() in (f"{crc:x}1", f"{crc:08x}1")),
            None,
        )
        if not key:
            continue
        try:
            plain = _dpapi_decrypt(bytes.fromhex(entries[key]), account.encode())
            token = plain.decode("utf-8")
            claims = _token_claims(token)
        except Exception:
            continue
        if not claims or str(claims.get("sub")) != steamid:
            continue
        if claims.get("iss") != "steam" or "client" not in (claims.get("aud") or []):
            continue
        if int(claims.get("exp", 0)) <= time.time():
            continue
        return SteamCredentials(account_name=account, steamid64=steamid, refresh_token=token)
    return None


# --------------------------------------------------------------------------- #
# CM WebSocket + unified messaging
# --------------------------------------------------------------------------- #
def _encode_varint(value: int) -> bytes:
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def _field_varint(number: int, value: int) -> bytes:
    return _encode_varint(number << 3) + _encode_varint(value)


def _field_string(number: int, value: str) -> bytes:
    raw = value.encode("utf-8")
    return _encode_varint((number << 3) | 2) + _encode_varint(len(raw)) + raw


def _decode_varint(data: bytes, position: int) -> tuple[int, int]:
    result = 0
    shift = 0
    while True:
        byte = data[position]
        position += 1
        result |= (byte & 0x7F) << shift
        if not (byte & 0x80):
            return result, position
        shift += 7


def _decode_fields(data: bytes) -> dict[int, list]:
    position = 0
    out: dict[int, list] = {}
    while position < len(data):
        tag, position = _decode_varint(data, position)
        field, wire = tag >> 3, tag & 7
        if wire == 0:
            value, position = _decode_varint(data, position)
        elif wire == 2:
            length, position = _decode_varint(data, position)
            value = data[position:position + length]
            position += length
        elif wire == 1:
            value = data[position:position + 8]
            position += 8
        elif wire == 5:
            value = data[position:position + 4]
            position += 4
        else:
            break
        out.setdefault(field, []).append(value)
    return out


class SteamTokenManager:
    """Owns one authenticated CM WebSocket session and a token cache."""

    def __init__(
        self,
        log: Callable[[str, str], None] | None = None,
        steam_dir: Path | str | None = None,
    ):
        self._log = log or (lambda message, level: None)
        self._steam_dir = steam_dir
        self._credentials: SteamCredentials | None = None
        self._credentials_loaded = False
        self._ws = None
        self._reader_task: asyncio.Task | None = None
        self._heartbeat_task: asyncio.Task | None = None
        self._lock = asyncio.Lock()
        self._conn = ConnectionState()
        self._logon_event = asyncio.Event()
        self._logon_result: int | None = None
        self._pending: dict[int, asyncio.Future] = {}
        self._tokens: dict[tuple[int, str], tuple[str, float]] = {}
        self._host_cooldown: dict[str, float] = {}
        self._next_job = 100
        self._closed = False
        self._warned_missing = False
        self.last_error: str | None = None

    # ------------------------------------------------------------- public
    def credentials(self) -> SteamCredentials | None:
        if not self._credentials_loaded:
            self._credentials_loaded = True
            if _IMPORT_ERROR is not None:
                self.last_error = f"缺少 Python 依赖: {_IMPORT_ERROR}"
                self._log(self.last_error, "warning")
                self._credentials = None
                return None
            try:
                self._credentials = load_steam_credentials(self._steam_dir)
            except Exception as exc:
                self._credentials = None
                self.last_error = f"读取 Steam 登录凭据失败: {exc}"
        if self._credentials is None and not self._warned_missing:
            self._warned_missing = True
            if self.last_error is None:
                self.last_error = "未找到 Steam 客户端可用的登录凭据"
            self._log(
                "未读取到 Steam 客户端登录凭据；需 token 的 CDN 目标将自动跳过。"
                "请确认 Steam 已登录并勾选“记住密码”。",
                "warning",
            )
        return self._credentials

    def status(self) -> dict:
        creds = self._credentials
        return {
            "available": creds is not None,
            "account": creds.account_name if creds else None,
            "connected": self._ws is not None and self._logon_event.is_set(),
            "cached_tokens": len(self._tokens),
            "last_error": self.last_error,
        }

    async def close(self) -> None:
        self._closed = True
        self._logon_event.clear()
        for task in (self._heartbeat_task, self._reader_task):
            if task is not None:
                task.cancel()
        self._heartbeat_task = None
        self._reader_task = None
        ws = self._ws
        self._ws = None
        if ws is not None:
            try:
                await ws.close()
            except Exception:
                pass
        for future in list(self._pending.values()):
            if not future.done():
                future.cancel()
        self._pending.clear()

    async def get_token(self, depot_id: int, host: str) -> str | None:
        """Return the signed URL suffix for this depot/host, or None.

        The result is a string such as ``?t=...&k=...``.  Tokenless CDNs return
        an empty response from the service, which is treated as no token.
        """
        creds = self.credentials()
        if creds is None:
            return None
        now = time.time()
        cached = self._tokens.get((depot_id, host))
        if cached and cached[1] - 60 > now:
            return cached[0]
        if now < self._host_cooldown.get(host, 0):
            return None
        if self._closed:
            return None
        async with self._lock:
            cached = self._tokens.get((depot_id, host))
            now = time.time()
            if cached and cached[1] - 60 > now:
                return cached[0]
            if now < self._host_cooldown.get(host, 0):
                return None
            try:
                await self._ensure_connected()
                token, expiration = await self._request_token(depot_id, host)
            except Exception as exc:
                self.last_error = f"{host}: {exc}"
                self._host_cooldown[host] = now + 30
                self._log(f"获取 CDN token 失败（{host}）: {exc}", "warning")
                return None
            if not token:
                # Tokenless host, or the service refused this host.
                self._host_cooldown[host] = now + 30
                return None
            expiration = expiration or int(now + 600)
            self._tokens[(depot_id, host)] = (token, float(expiration))
            return token

    # ------------------------------------------------------------ connection
    async def _ensure_connected(self) -> None:
        if self._ws is not None and self._logon_event.is_set():
            return
        if self._ws is not None:
            await self.close()
        self._closed = False
        last_exc: Exception | None = None
        for url in CM_ENDPOINTS:
            try:
                ws = await websockets.connect(url, open_timeout=8, max_size=None, ping_interval=20)
                self._ws = ws
                self._conn = ConnectionState()
                self._logon_event.clear()
                self._logon_result = None
                self._reader_task = asyncio.create_task(self._reader(ws))
                await ws.send(self._build_logon().serialize())
                await asyncio.wait_for(self._logon_event.wait(), timeout=20)
                if self._logon_result == int(EResult.OK):
                    creds = self._credentials
                    if creds is not None:
                        self._log(f"已使用本机 Steam 登录凭据连接 CM（账号 {creds.account_name}）", "info")
                    return
                raise RuntimeError(f"Steam 登录失败: EResult {self._logon_result}")
            except Exception as exc:
                last_exc = exc
                await self.close()
                self._closed = False
        self.last_error = f"连接 Steam CM 失败: {last_exc}"
        raise RuntimeError(self.last_error)

    def _build_logon(self):
        creds = self._credentials
        if creds is None:
            raise RuntimeError("没有 Steam 登录凭据")
        message = MsgProto(EMsg.ClientLogon)
        message.header.steamid = SteamID(creds.steamid64)
        message.header.client_sessionid = 0
        message.body.protocol_version = 65580
        message.body.client_package_version = 1561159470
        message.body.client_os_type = int(EOSType.Windows10)
        message.body.client_language = "english"
        message.body.chat_mode = 2
        message.body.machine_name = "python-cdn-redir"
        message.body.machine_name_userchosen = "python-cdn-redir"
        message.body.supports_rate_limit_response = True
        message.body.should_remember_password = True
        message.body.access_token = creds.refresh_token
        return message

    async def _send(self, message, raw_payload: bytes | None = None) -> None:
        ws = self._ws
        if ws is None:
            raise RuntimeError("CM 未连接")
        if self._conn.steamid is not None:
            try:
                message.steamID = self._conn.steamid
                if self._conn.session is not None:
                    message.sessionID = self._conn.session
            except Exception:
                pass
        if raw_payload is not None:
            data = message._header.serialize() + raw_payload
        else:
            data = message.serialize()
        if self._conn.key:
            if self._conn.hmac:
                data = crypto.symmetric_encrypt_HMAC(data, self._conn.key, self._conn.hmac)
            else:
                data = crypto.symmetric_encrypt(data, self._conn.key)
        await ws.send(data)

    async def _reader(self, ws) -> None:
        try:
            async for data in ws:
                if isinstance(data, str):
                    data = data.encode()
                if self._conn.key:
                    data = (
                        crypto.symmetric_decrypt_HMAC(data, self._conn.key, self._conn.hmac)
                        if self._conn.hmac
                        else crypto.symmetric_decrypt(data, self._conn.key)
                    )
                await self._dispatch(data)
        except asyncio.CancelledError:
            return
        except Exception as exc:
            self.last_error = f"CM 连接异常: {exc}"
            if os.environ.get("STEAM_TOKEN_DEBUG"):
                import traceback
                traceback.print_exc()
            self._log(self.last_error, "warning")
        finally:
            self._logon_event.clear()
            if self._ws is ws:
                self._ws = None

    async def _dispatch(self, data: bytes) -> None:
        try:
            emsg_id, = struct.unpack_from("<I", data)
            emsg = EMsg(clear_proto_bit(emsg_id))
        except Exception:
            return
        if emsg == EMsg.Multi:
            msg = MsgProto(emsg, data, parse=False)
            msg.parse()
            payload = msg.body.message_body
            if msg.body.size_unzipped:
                payload = gzip.decompress(payload)
            while len(payload) >= 4:
                size, = struct.unpack_from("<I", payload)
                await self._dispatch(payload[4:4 + size])
                payload = payload[4 + size:]
            return
        if emsg in (EMsg.ChannelEncryptRequest, EMsg.ChannelEncryptResult):
            msg = Msg(emsg, data, parse=False)
            msg.parse()
            if emsg == EMsg.ChannelEncryptRequest:
                key, encrypted = crypto.generate_session_key(msg.body.challenge)
                response = Msg(EMsg.ChannelEncryptResponse)
                response.body.key = encrypted
                response.body.crc = binascii.crc32(encrypted) & 0xFFFFFFFF
                await self._ws.send(response.serialize())
                self._conn.pending_key = (key, msg.body.challenge)
            else:
                if EResult(msg.body.eresult) != EResult.OK or self._conn.pending_key is None:
                    raise RuntimeError("CM 通道加密失败")
                key, challenge = self._conn.pending_key
                self._conn.key = key
                self._conn.hmac = key[:16] if challenge else None
                await self._send(self._build_logon())
            return
        if emsg == EMsg.ClientLogOnResponse:
            msg = MsgProto(emsg, data, parse=False)
            msg.parse()
            result = EResult(msg.body.eresult)
            self._logon_result = int(result)
            if result == EResult.OK:
                self._conn.steamid = msg.header.steamid
                self._conn.session = msg.header.client_sessionid
                self._logon_event.set()
                interval = max(5, int(getattr(msg.body, "heartbeat_seconds", 10) or 10))
                if self._heartbeat_task is None or self._heartbeat_task.done():
                    self._heartbeat_task = asyncio.create_task(self._heartbeat(interval))
            return
        if not is_proto(emsg_id):
            return
        msg = MsgProto(emsg, data, parse=False)
        header = msg.header
        if emsg in (EMsg.ServiceMethod, EMsg.ServiceMethodResponse):
            target = getattr(header, "jobid_target", None)
            if target in self._pending and not self._pending[target].done():
                self._pending[target].set_result(msg.payload or b"")

    async def _heartbeat(self, interval: int) -> None:
        try:
            while self._ws is not None and not self._closed:
                await asyncio.sleep(interval)
                if self._ws is None or self._closed:
                    return
                await self._send(MsgProto(EMsg.ClientHeartBeat))
        except asyncio.CancelledError:
            return
        except Exception:
            return

    async def _request_token(self, depot_id: int, host: str) -> tuple[str, int]:
        job = self._next_job
        self._next_job += 1
        future = asyncio.get_running_loop().create_future()
        self._pending[job] = future
        payload = _field_varint(1, depot_id) + _field_string(2, host) + _field_varint(3, DEFAULT_APP_ID)
        message = MsgProto(EMsg.ServiceMethodCallFromClient)
        message.header.target_job_name = METHOD_GET_CDN_AUTH_TOKEN
        message.header.jobid_source = job
        try:
            await self._send(message, raw_payload=payload)
            raw = await asyncio.wait_for(future, timeout=8)
        finally:
            self._pending.pop(job, None)
        fields = _decode_fields(raw)
        token_bytes = fields.get(1, [b""])[0]
        token = token_bytes.decode("utf-8", "replace") if isinstance(token_bytes, (bytes, bytearray)) else str(token_bytes)
        expiration = int(fields.get(2, [0])[0])
        return token, expiration
