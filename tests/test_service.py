from __future__ import annotations

from steam_cdn_redir.core.service import Service


def test_service_apply_and_restore(tmp_path):
    hosts = tmp_path / "hosts"
    original = b"127.0.0.1 localhost\r\n"
    hosts.write_bytes(original)
    service = Service(
        home=tmp_path / "home",
        hosts_path=hosts,
        enabled_keys=("baishan",),
        http_port=0,
        https_port=0,
        include_cache_hosts=False,
        auto_restore=False,
        mode="smart",
    )
    try:
        service.start()
        snap = service.snapshot()
        assert snap["running"] is True
        assert snap["listeners"]["http"] > 0
        assert snap["hosts_applied"] is True
        data = hosts.read_bytes()
        # smart mode: domestic CDN hosts stay direct, foreign hosts are intercepted
        assert b"127.0.0.1 dl.steam.clngaa.com" not in data
        assert b"127.0.0.1 st.dl.bscstorage.net" not in data
        assert b"127.0.0.1 steampipe.akamaized.net" in data
        assert "hosts 条目" in snap["logs"][-1][2]
    finally:
        service.stop()
    assert hosts.read_bytes() == original
    snap = service.snapshot()
    assert snap["running"] is False
    assert snap["hosts_applied"] is False


def test_force_mode_intercepts_domestic(tmp_path):
    hosts = tmp_path / "hosts"
    hosts.write_bytes(b"127.0.0.1 localhost\r\n")
    service = Service(
        home=tmp_path / "home",
        hosts_path=hosts,
        enabled_keys=("baishan",),
        http_port=0,
        https_port=0,
        include_cache_hosts=False,
        auto_restore=False,
        mode="force",
    )
    try:
        service.start()
        data = hosts.read_bytes()
        assert b"127.0.0.1 dl.steam.clngaa.com" in data
        assert b"127.0.0.1 xz.pphimalayanrt.com" in data
        assert b"127.0.0.1 st.dl.bscstorage.net" not in data
    finally:
        service.stop()


def test_install_ca_not_required_for_http(tmp_path):
    service = Service(home=tmp_path / "home", enabled_keys=("baishan",), auto_restore=False)
    assert service.targets[0].host == "st.dl.bscstorage.net"
    assert service.mode == "smart"
