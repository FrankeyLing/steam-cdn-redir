from __future__ import annotations

from steam_cdn_redir.core.config import (
    CACHE_LOCALES,
    CACHE_NODES,
    CACHE_SHARDS,
    INTERCEPTED_CDN_HOSTS,
    TARGETS_BY_KEY,
    build_hosts_entries,
)
from steam_cdn_redir.core.hosts import (
    BEGIN_MARKER,
    END_MARKER,
    HostsManager,
    strip_managed_block,
)


def test_build_hosts_entries_force_mode():
    entries = build_hosts_entries(("baishan",), include_cache_hosts=True, mode="force")
    assert TARGETS_BY_KEY["baishan"].host not in entries
    assert "dl.steam.clngaa.com" in entries
    assert "xz.pphimalayanrt.com" in entries
    assert "cache1-hkg1.steamcontent.com" in entries
    expected_cache = CACHE_SHARDS * len(CACHE_LOCALES) * CACHE_NODES
    assert len(entries) == expected_cache + len(INTERCEPTED_CDN_HOSTS) - 1
    assert len(entries) == len(set(entries))


def test_build_hosts_entries_smart_mode_keeps_domestic_direct():
    entries = build_hosts_entries(("baishan",), include_cache_hosts=True, mode="smart")
    for host in ("dl.steam.clngaa.com", "xz.pphimalayanrt.com", "st.dl.eccdnx.com", "st.dl.bscstorage.net"):
        assert host not in entries
    assert "steampipe.akamaized.net" in entries
    assert "steam.eca.qtlglb.com" in entries
    assert "cache1-hkg1.steamcontent.com" in entries


def test_build_hosts_entries_cache_toggle():
    without = build_hosts_entries(("baishan",), include_cache_hosts=False, mode="force")
    assert not any(host.startswith("cache") for host in without)
    assert "dl.steam.clngaa.com" in without
    assert "xz.pphimalayanrt.com" in without


def test_hosts_apply_replace_restore(tmp_path):
    hosts = tmp_path / "hosts"
    original = b"# user line\r\n127.0.0.1 localhost\r\n"
    hosts.write_bytes(original)
    manager = HostsManager(hosts, tmp_path / "backup")

    result = manager.apply(["127.0.0.1 a.example", "127.0.0.1 b.example"])
    assert result.changed and result.entries == 2
    data = hosts.read_bytes()
    assert BEGIN_MARKER in data and END_MARKER in data
    assert b"127.0.0.1 a.example" in data
    assert data.startswith(original.rstrip(b"\r\n"))
    assert manager.is_applied()
    assert manager.backup_path.read_bytes() == original

    # Applying again replaces the managed block instead of appending a second.
    manager.apply(["127.0.0.1 c.example"])
    data2 = hosts.read_bytes()
    assert data2.count(BEGIN_MARKER) == 1
    assert b"a.example" not in data2 and b"c.example" in data2

    assert manager.restore() is True
    assert hosts.read_bytes() == original
    assert not manager.is_applied()
    assert manager.restore() is False


def test_strip_managed_block_removes_unterminated_tail():
    data = b"keep-me\r\n" + BEGIN_MARKER + b"\r\n127.0.0.1 x\r\n"
    assert strip_managed_block(data) == b"keep-me\r\n"
