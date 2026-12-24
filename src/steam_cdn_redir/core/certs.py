"""Generate the local CA / TLS certificate and install the CA on Windows."""

from __future__ import annotations

import datetime as _dt
import os
import subprocess
from dataclasses import dataclass
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

_IS_WINDOWS = os.name == "nt"
_CREATE_NO_WINDOW = 0x08000000 if _IS_WINDOWS else 0

TLS_SAN_DOMAINS: tuple[str, ...] = (
    "*.steamcontent.com",
    "*.steamchina.com",
    "*.steampowered.com.8686c.com",
    "*.steam.clngaa.com",
    "*.steamcontent.tnkjmec.com",
    "*.pphimalayanrt.com",
    "*.steam-dns.top.comcast.net",
    "steam.eca.qtlglb.com",
    "steam.naeu.qtlglb.com",
    "steam.ru.qtlglb.com",
    "*.akamaized.net",
    "*.ssl.hwcdn.net",
    "steam.cdn.on.net",
    "steam.cdn.orcon.net.nz",
    "steam.cdn.slingshot.co.nz",
    "steam.cdn.webra.ru",
    "*.bscstorage.net",
    "*.eccdnx.com",
)


@dataclass(frozen=True)
class CertPaths:
    ca_cert: Path
    ca_key: Path
    server_cert: Path
    server_key: Path
    server_chain: Path


def cert_paths(home: Path) -> CertPaths:
    cert_dir = Path(home) / "certs"
    cert_dir.mkdir(parents=True, exist_ok=True)
    return CertPaths(
        ca_cert=cert_dir / "ca.crt",
        ca_key=cert_dir / "ca.key",
        server_cert=cert_dir / "server.crt",
        server_key=cert_dir / "server.key",
        server_chain=cert_dir / "server.fullchain.crt",
    )


def _new_key() -> rsa.RSAPrivateKey:
    return rsa.generate_private_key(public_exponent=65537, key_size=2048)


def _write_key(path: Path, key: rsa.RSAPrivateKey) -> None:
    path.write_bytes(
        key.private_bytes(
            encoding=serialization.Encoding.PEM,
            format=serialization.PrivateFormat.TraditionalOpenSSL,
            encryption_algorithm=serialization.NoEncryption(),
        )
    )


def _write_cert(path: Path, cert: x509.Certificate) -> None:
    path.write_bytes(cert.public_bytes(serialization.Encoding.PEM))


def _now() -> _dt.datetime:
    return _dt.datetime.now(_dt.timezone.utc)


def _create_ca(paths: CertPaths) -> tuple[x509.Certificate, rsa.RSAPrivateKey]:
    key = _new_key()
    subject = x509.Name([
        x509.NameAttribute(NameOID.ORGANIZATION_NAME, "SteamCdnRedir"),
        x509.NameAttribute(NameOID.COMMON_NAME, "Steam Cdn Redir Local CA"),
    ])
    now = _now()
    cert = (
        x509.CertificateBuilder()
        .subject_name(subject)
        .issuer_name(subject)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - _dt.timedelta(days=1))
        .not_valid_after(now + _dt.timedelta(days=3650))
        .add_extension(x509.BasicConstraints(ca=True, path_length=None), critical=True)
        .add_extension(
            x509.KeyUsage(
                digital_signature=True,
                content_commitment=False,
                key_encipherment=False,
                data_encipherment=False,
                key_agreement=False,
                key_cert_sign=True,
                crl_sign=True,
                encipher_only=False,
                decipher_only=False,
            ),
            critical=True,
        )
        .add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()), critical=False)
        .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(key.public_key()), critical=False)
        .sign(key, hashes.SHA256())
    )
    _write_key(paths.ca_key, key)
    _write_cert(paths.ca_cert, cert)
    return cert, key


def _leaf_ok(paths: CertPaths) -> bool:
    try:
        cert = x509.load_pem_x509_certificate(paths.server_cert.read_bytes())
        san_ext = cert.extensions.get_extension_for_class(x509.SubjectAlternativeName).value
        names = set(san_ext.get_values_for_type(x509.DNSName))
        if not set(TLS_SAN_DOMAINS).issubset(names):
            return False
        not_after = cert.not_valid_after_utc
        return not_after - _now() > _dt.timedelta(days=7)
    except Exception:
        return False


def _create_leaf(paths: CertPaths, ca_cert: x509.Certificate, ca_key: rsa.RSAPrivateKey) -> None:
    key = _new_key()
    subject = x509.Name([
        x509.NameAttribute(NameOID.ORGANIZATION_NAME, "SteamCdnRedir"),
        x509.NameAttribute(NameOID.COMMON_NAME, "steam-cdn-redir"),
    ])
    now = _now()
    san = x509.SubjectAlternativeName([x509.DNSName(domain) for domain in TLS_SAN_DOMAINS])
    cert = (
        x509.CertificateBuilder()
        .subject_name(subject)
        .issuer_name(ca_cert.subject)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - _dt.timedelta(days=1))
        .not_valid_after(now + _dt.timedelta(days=825))
        .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
        .add_extension(
            x509.KeyUsage(
                digital_signature=True,
                content_commitment=False,
                key_encipherment=True,
                data_encipherment=False,
                key_agreement=False,
                key_cert_sign=False,
                crl_sign=False,
                encipher_only=False,
                decipher_only=False,
            ),
            critical=True,
        )
        .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
        .add_extension(san, critical=False)
        .add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()), critical=False)
        .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(ca_key.public_key()), critical=False)
        .sign(ca_key, hashes.SHA256())
    )
    _write_key(paths.server_key, key)
    _write_cert(paths.server_cert, cert)
    paths.server_chain.write_bytes(
        cert.public_bytes(serialization.Encoding.PEM) + ca_cert.public_bytes(serialization.Encoding.PEM)
    )


def ensure_certs(home: Path) -> CertPaths:
    """Create CA + server certificate on first use; reuse when still valid."""
    paths = cert_paths(home)
    ca_ok = paths.ca_cert.exists() and paths.ca_key.exists()
    ca_cert = ca_key = None
    if ca_ok:
        try:
            ca_cert = x509.load_pem_x509_certificate(paths.ca_cert.read_bytes())
            ca_key = serialization.load_pem_private_key(paths.ca_key.read_bytes(), password=None)
        except Exception:
            ca_ok = False
    if not ca_ok:
        ca_cert, ca_key = _create_ca(paths)
    if not (paths.server_cert.exists() and paths.server_key.exists() and _leaf_ok(paths)):
        _create_leaf(paths, ca_cert, ca_key)
    elif not paths.server_chain.exists():
        paths.server_chain.write_bytes(
            paths.server_cert.read_bytes() + ca_cert.public_bytes(serialization.Encoding.PEM)
        )
    return paths


def _fingerprint(ca_cert: Path) -> str:
    cert = x509.load_pem_x509_certificate(ca_cert.read_bytes())
    return cert.fingerprint(hashes.SHA1()).hex().upper()


def ca_installed(home: Path) -> bool:
    """Return True when the current CA is in the Windows local machine Root store."""
    paths = cert_paths(home)
    if not paths.ca_cert.exists():
        return False
    if not _IS_WINDOWS:
        return False
    try:
        result = subprocess.run(
            ["certutil", "-store", "Root", _fingerprint(paths.ca_cert)],
            capture_output=True,
            timeout=20,
            creationflags=_CREATE_NO_WINDOW,
        )
        return result.returncode == 0
    except (OSError, subprocess.SubprocessError):
        return False


def install_ca(home: Path) -> tuple[bool, str]:
    """Install the generated CA into the Windows local machine Root store."""
    if not _IS_WINDOWS:
        return False, "仅支持 Windows 系统证书库"
    paths = cert_paths(home)
    if not paths.ca_cert.exists():
        ensure_certs(home)
    try:
        result = subprocess.run(
            ["certutil", "-addstore", "-f", "Root", str(paths.ca_cert)],
            capture_output=True,
            text=True,
            timeout=30,
            creationflags=_CREATE_NO_WINDOW,
        )
    except (OSError, subprocess.SubprocessError) as exc:
        return False, f"调用 certutil 失败: {exc}"
    if result.returncode == 0:
        return True, "CA 证书已安装到受信任的根证书颁发机构"
    detail = (result.stderr or result.stdout or "").strip()
    return False, f"安装 CA 证书失败: {detail[-300:]}"
