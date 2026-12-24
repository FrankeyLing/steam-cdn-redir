"""Static configuration, CDN catalog and hosts generation."""

from __future__ import annotations

import os
from dataclasses import dataclass
from pathlib import Path


APP_NAME = "SteamCdnRedir"


def app_home() -> Path:
    """Directory for certs, hosts backup and logs."""
    override = os.environ.get("STEAM_CDN_REDIR_HOME")
    if override:
        path = Path(override)
    else:
        base = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
        path = Path(base) / APP_NAME
    path.mkdir(parents=True, exist_ok=True)
    return path


def default_hosts_path() -> Path:
    override = os.environ.get("STEAM_CDN_REDIR_HOSTS")
    if override:
        return Path(override)
    if os.name == "nt":
        root = os.environ.get("SystemRoot", r"C:\Windows")
        return Path(root) / "System32" / "drivers" / "etc" / "hosts"
    return Path("/etc/hosts")


@dataclass(frozen=True)
class CdnTarget:
    key: str
    name: str
    host: str
    note: str
    weight: float = 1.0
    requires_token: bool = False


# Targets verified in 2026-12 to serve /depot/<id>/chunk/<sha> without a CDN
# auth token.  Steam's CM no longer responds to ClientGetCDNAuthToken for
# anonymous third-party clients (verified with both this package and
# node-steam-user 5.0.9), so token-required hosts (dl.steam.clngaa.com,
# xz.pphimalayanrt.com, st.dl.eccdnx.com) cannot be used as redirect targets.
# Only tokenless hosts are listed here.
TARGETS: tuple[CdnTarget, ...] = (
    CdnTarget("baishan", "白山云", "st.dl.bscstorage.net", "国内 CDN · 免 token", weight=100.0),
    CdnTarget("clngaa", "金山云 / 新流云", "dl.steam.clngaa.com", "国内 CDN · 使用本机 Steam 登录 token", weight=100.0, requires_token=True),
    CdnTarget("aliyun", "阿里云", "xz.pphimalayanrt.com", "国内 CDN · 使用本机 Steam 登录 token", weight=100.0, requires_token=True),
    CdnTarget("eccdnx", "白山云 eccdnx", "st.dl.eccdnx.com", "国内 CDN · 使用本机 Steam 登录 token", weight=100.0, requires_token=True),
    CdnTarget("alibaba", "阿里云 SteamPipe", "alibaba.cdn.steampipe.steamcontent.com", "国内 CDN · 免 token（实测很慢）", weight=0.5),
    CdnTarget("google2", "Google Cloud CDN", "google2.cdn.steampipe.steamcontent.com", "海外 · 免 token", weight=10.0),
    CdnTarget("akamai_partner", "Akamai Partner", "steampipe-partner.akamaized.net", "海外 · 免 token", weight=5.0),
    CdnTarget("akamai_kr", "Akamai KR", "steampipe-kr.akamaized.net", "海外 · 免 token", weight=5.0),
)
TARGETS_BY_KEY = {target.key: target for target in TARGETS}
DEFAULT_TARGET_KEYS = ("baishan", "clngaa", "aliyun")

MODES = ("smart", "force")
MODE_LABELS = {
    "smart": "智能：保留国内源（推荐）",
    "force": "强制：全部重定向到所选目标",
}

# Domestic CDN hosts kept direct in smart mode, preserving Steam's native
# multi-source parallelism (in China Steam usually picks several of these).
DOMESTIC_ALLOWLIST: frozenset[str] = frozenset({
    "dl.steam.clngaa.com",
    "xz.pphimalayanrt.com",
    "st.dl.eccdnx.com",
    "st.dl.bscstorage.net",
    "alibaba.cdn.steampipe.steamcontent.com",
    "cdn-ws.content.steamchina.com",
    "cdn-qc.content.steamchina.com",
    "cdn-ali.content.steamchina.com",
    "cdn.mileweb.cs.steampowered.com.8686c.com",
    "steampipe.steamcontent.tnkjmec.com",
})


# Domains that Steam uses for download sources.  Everything listed here is
# mapped to 127.0.0.1 unless it is an enabled target (those stay direct).
INTERCEPTED_CDN_HOSTS: tuple[str, ...] = tuple(sorted({
    "google.cdn.steampipe.steamcontent.com",
    "google2.cdn.steampipe.steamcontent.com",
    "edge.steam-dns.top.comcast.net",
    "steam.eca.qtlglb.com",
    "steam.naeu.qtlglb.com",
    "steam.ru.qtlglb.com",
    "steampipe-kr.akamaized.net",
    "steampipe-partner.akamaized.net",
    "steampipe.akamaized.net",
    "f3b7q2p3.ssl.hwcdn.net",
    "telus.cdn.steampipe.steamcontent.com",
    "steam.cdn.on.net",
    "steam.cdn.orcon.net.nz",
    "steam.cdn.slingshot.co.nz",
    "steam.cdn.webra.ru",
    "alibaba.cdn.steampipe.steamcontent.com",
    "cdn-ws.content.steamchina.com",
    "cdn.mileweb.cs.steampowered.com.8686c.com",
    "dl.steam.clngaa.com",
    "steampipe.steamcontent.tnkjmec.com",
    "cdn-qc.content.steamchina.com",
    "cdn-ali.content.steamchina.com",
    "xz.pphimalayanrt.com",
    "st.dl.eccdnx.com",
    "st.dl.bscstorage.net",
}))


# SteamCache shard names: cache{N}-{locale}{J}.steamcontent.com
CACHE_LOCALES: tuple[str, ...] = (
    "lax", "iad", "fra", "atl", "sto", "hkg", "gru", "ord", "man", "sea",
    "lhr", "tyo", "mad", "par", "syd", "scl", "ams", "waw", "sgp", "vie",
    "jnb", "seo",
)
CACHE_SHARDS = 31
CACHE_NODES = 41


def build_hosts_entries(
    enabled_target_keys: tuple[str, ...] | list[str] | set[str],
    include_cache_hosts: bool = True,
    mode: str = "smart",
) -> list[str]:
    """Return hostnames that should resolve to 127.0.0.1.

    Enabled target hosts are left untouched so Steam keeps its direct path to
    them (and their own tokens remain valid).  In ``smart`` mode the known
    domestic CDN hosts are also left direct, so Steam's native multi-source
    fan-out keeps working at full speed; only foreign / SteamCache hosts are
    redirected to the selected tokenless target(s).
    """
    if mode not in MODES:
        raise ValueError(f"未知模式: {mode}")
    targets = {TARGETS_BY_KEY[key].host.lower() for key in enabled_target_keys}
    bypass = set(targets)
    if mode == "smart":
        bypass |= {host.lower() for host in DOMESTIC_ALLOWLIST}
    entries = [host for host in INTERCEPTED_CDN_HOSTS if host.lower() not in bypass]
    if include_cache_hosts:
        for shard in range(CACHE_SHARDS):
            prefix = f"cache{shard}-"
            for locale in CACHE_LOCALES:
                for node in range(CACHE_NODES):
                    host = f"{prefix}{locale}{node}.steamcontent.com"
                    if host not in bypass:
                        entries.append(host)
    return entries
