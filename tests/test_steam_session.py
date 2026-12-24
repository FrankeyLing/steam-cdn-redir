from __future__ import annotations

import steam_cdn_redir.core.steam_session as steam_session


def test_varint_and_field_roundtrip():
    payload = (
        steam_session._field_varint(1, 2347770)
        + steam_session._field_string(2, "dl.steam.clngaa.com")
        + steam_session._field_varint(3, 553850)
    )
    fields = steam_session._decode_fields(payload)
    assert fields[1] == [2347770]
    assert fields[2] == [b"dl.steam.clngaa.com"]
    assert fields[3] == [553850]


def test_decode_token_response_fields():
    payload = steam_session._field_string(1, "?t=1&k=abc") + steam_session._field_varint(2, 1798142205)
    fields = steam_session._decode_fields(payload)
    assert fields[1] == [b"?t=1&k=abc"]
    assert fields[2] == [1798142205]


def test_missing_credentials_is_graceful(monkeypatch, tmp_path):
    monkeypatch.setattr(steam_session, "load_steam_credentials", lambda steam_dir=None: None)
    manager = steam_session.SteamTokenManager(steam_dir=tmp_path)
    assert manager.credentials() is None
    assert manager.status()["available"] is False
