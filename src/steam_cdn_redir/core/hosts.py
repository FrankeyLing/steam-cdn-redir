"""Safe, idempotent hosts file editing."""

from __future__ import annotations

import os
import subprocess
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

BEGIN_MARKER = b"# >>> steam-cdn-redir managed block >>>"
END_MARKER = b"# <<< steam-cdn-redir managed block <<<"
_IS_WINDOWS = os.name == "nt"
_CREATE_NO_WINDOW = 0x08000000 if _IS_WINDOWS else 0


@dataclass
class HostsApplyResult:
    changed: bool
    entries: int
    backup_path: str


def strip_managed_block(data: bytes) -> bytes:
    """Remove our marker block, keeping every other line byte-for-byte."""
    out: list[bytes] = []
    inside = False
    for line in data.splitlines(keepends=True):
        stripped = line.strip()
        if stripped == BEGIN_MARKER:
            inside = True
            continue
        if inside:
            if stripped == END_MARKER:
                inside = False
            continue
        out.append(line)
    result = b"".join(out)
    # An unterminated block is a crash leftover; it consumes the tail.
    return result


class HostsManager:
    def __init__(self, hosts_path: Path | str, backup_dir: Path | str):
        self.hosts_path = Path(hosts_path)
        self.backup_dir = Path(backup_dir)
        self.backup_dir.mkdir(parents=True, exist_ok=True)
        self.backup_path = self.backup_dir / "hosts.backup"

    def read_bytes(self) -> bytes:
        return self.hosts_path.read_bytes()

    def is_applied(self) -> bool:
        try:
            return BEGIN_MARKER in self.read_bytes()
        except OSError:
            return False

    @staticmethod
    def _render_block(entries: Iterable[str]) -> bytes:
        unique = list(dict.fromkeys(entries))
        body = b"\r\n".join(entry.encode("ascii") for entry in unique)
        return BEGIN_MARKER + b"\r\n" + body + b"\r\n" + END_MARKER + b"\r\n"

    def _write_atomic(self, data: bytes) -> None:
        target = self.hosts_path
        tmp = target.with_name(f".{target.name}.steam-cdn-redir.{os.getpid()}.tmp")
        try:
            tmp.write_bytes(data)
            try:
                os.replace(tmp, target)
            except PermissionError:
                # Extremely rare fallback when the hosts file is locked.
                with open(target, "wb") as handle:
                    handle.write(data)
        finally:
            try:
                tmp.unlink(missing_ok=True)
            except OSError:
                pass

    def clean_copy(self) -> bytes:
        data = self.read_bytes()
        return strip_managed_block(data)

    def apply(self, entries: Iterable[str]) -> HostsApplyResult:
        data = self.read_bytes()
        clean = strip_managed_block(data)
        # Preserve a clean copy (never our own block) for manual recovery.
        try:
            self.backup_path.write_bytes(clean)
        except OSError:
            pass
        block = self._render_block(entries)
        prefix = clean.rstrip(b"\r\n")
        if prefix:
            new_data = prefix + b"\r\n" + block
        else:
            new_data = block
        changed = new_data != data
        if changed:
            self._write_atomic(new_data)
        return HostsApplyResult(changed=changed, entries=len(list(dict.fromkeys(entries))), backup_path=str(self.backup_path))

    def restore(self) -> bool:
        data = self.read_bytes()
        clean = strip_managed_block(data)
        if clean == data:
            return False
        self._write_atomic(clean)
        return True


def flush_dns() -> bool:
    """Flush the Windows DNS resolver cache.  No-op elsewhere."""
    if not _IS_WINDOWS:
        return False
    try:
        subprocess.run(
            ["ipconfig", "/flushdns"],
            capture_output=True,
            timeout=15,
            creationflags=_CREATE_NO_WINDOW,
        )
        return True
    except (OSError, subprocess.SubprocessError):
        return False
