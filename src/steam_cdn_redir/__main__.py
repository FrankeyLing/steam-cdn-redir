"""CLI entry point and Windows elevation helper."""

from __future__ import annotations

import argparse
import ctypes
import logging
import logging.handlers
import os
import subprocess
import sys
import time
from pathlib import Path

from .core.config import DEFAULT_TARGET_KEYS, MODES, TARGETS_BY_KEY, app_home, default_hosts_path
from .core.hosts import HostsManager, flush_dns
from .core.service import Service


def is_admin() -> bool:
    if os.name != "nt":
        return True
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def _elevate() -> bool:
    if os.name != "nt":
        return False
    params = subprocess.list2cmdline([sys.executable, *sys.argv])
    try:
        result = ctypes.windll.shell32.ShellExecuteW(None, "runas", sys.executable, params, os.getcwd(), 1)
    except Exception:
        return False
    return int(result) > 32


def _setup_logging(home: Path, console: bool) -> None:
    logger = logging.getLogger("steam_cdn_redir")
    logger.setLevel(logging.INFO)
    if logger.handlers:
        return
    log_dir = home / "logs"
    log_dir.mkdir(parents=True, exist_ok=True)
    file_handler = logging.handlers.RotatingFileHandler(
        log_dir / "app.log", maxBytes=2 * 1024 * 1024, backupCount=3, encoding="utf-8"
    )
    file_handler.setFormatter(logging.Formatter("%(asctime)s %(levelname)s %(message)s"))
    logger.addHandler(file_handler)
    if console:
        stream = logging.StreamHandler()
        stream.setFormatter(logging.Formatter("%(asctime)s %(message)s", "%H:%M:%S"))
        logger.addHandler(stream)


def _parse_targets(raw: str | None) -> tuple[str, ...]:
    if not raw:
        return DEFAULT_TARGET_KEYS
    keys = tuple(part.strip() for part in raw.split(",") if part.strip())
    unknown = [key for key in keys if key not in TARGETS_BY_KEY]
    if unknown:
        raise SystemExit(f"未知目标: {', '.join(unknown)}；可选: {', '.join(TARGETS_BY_KEY)}")
    return keys


def _build_service(args: argparse.Namespace) -> Service:
    home = Path(args.home) if args.home else app_home()
    hosts_path = Path(args.hosts_file) if args.hosts_file else default_hosts_path()
    include_cache = False if args.no_cache_hosts else None
    return Service(
        home=home,
        hosts_path=hosts_path,
        enabled_keys=_parse_targets(args.targets),
        http_port=args.http_port,
        https_port=args.https_port,
        include_cache_hosts=include_cache,
        auto_restore=False,
        mode=args.mode,
    )


def _run_cli(args: argparse.Namespace) -> int:
    service = _build_service(args)
    print(f"目标 CDN: {', '.join(t.host for t in service.targets)}", flush=True)
    service.start()
    stop_flag = service.home / "stop.flag"
    try:
        stop_flag.unlink(missing_ok=True)
    except OSError:
        pass
    last_log = 0.0
    last_requests = 0
    last_time = time.time()
    next_stats = time.time() + 2.0
    try:
        while not stop_flag.exists():
            time.sleep(0.2)
            now = time.time()
            if now < next_stats:
                continue
            next_stats = now + 2.0
            snap = service.snapshot()
            elapsed = max(0.001, now - last_time)
            rate = (snap["requests"] - last_requests) / elapsed
            last_requests = snap["requests"]
            last_time = now
            targets = ", ".join(f"{key}={value}" for key, value in snap["by_target"].items()) or "-"
            print(
                f"[{time.strftime('%H:%M:%S')}] 请求 {snap['requests']}  ({rate:.0f}/s)  "
                f"分布 {targets}  HTTP:{snap['listeners']['http']} HTTPS:{snap['listeners']['https']}",
                flush=True,
            )
            for timestamp, level, message in snap["logs"]:
                if timestamp > last_log:
                    print(f"  {time.strftime('%H:%M:%S', time.localtime(timestamp))} {message}", flush=True)
                    last_log = timestamp
    except KeyboardInterrupt:
        print("正在停止…", flush=True)
    finally:
        try:
            stop_flag.unlink(missing_ok=True)
        except OSError:
            pass
        service.stop()
        print("已停止，hosts 已恢复。", flush=True)
    return 0


def _run_gui(args: argparse.Namespace) -> int:
    service = _build_service(args)
    from .gui.app import run_gui

    return run_gui(service, smoke=args.gui_smoke)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="steam-cdn-redir",
        description="把 Steam 下载源重定向到指定的国内 CDN（纯 Python + PyQt6）",
    )
    parser.add_argument("--cli", action="store_true", help="不启动 GUI，在控制台运行")
    parser.add_argument("--targets", help="逗号分隔的 CDN 目标: " + ", ".join(TARGETS_BY_KEY))
    parser.add_argument("--mode", choices=MODES, default="smart", help="smart=保留国内源，force=全部重定向到目标")
    parser.add_argument("--restore-hosts", action="store_true", help="只恢复 hosts 并退出")
    parser.add_argument("--install-ca", action="store_true", help="生成并安装本地 CA 证书后退出")
    parser.add_argument("--no-elevate", action="store_true", help="不尝试以管理员身份重启")
    parser.add_argument("--home", help="数据目录（证书、备份、日志）")
    parser.add_argument("--hosts-file", help="自定义 hosts 路径（测试用）")
    parser.add_argument("--http-port", type=int, default=80, help="本地 HTTP 端口，默认 80")
    parser.add_argument("--https-port", type=int, default=443, help="本地 HTTPS 端口，默认 443")
    parser.add_argument("--no-cache-hosts", action="store_true", help="不拦截 SteamCache 的 cacheN 域名")
    parser.add_argument("--gui-smoke", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args(argv)

    home = Path(args.home) if args.home else app_home()
    _setup_logging(home, console=args.cli or args.restore_hosts or args.install_ca)

    if os.name == "nt" and not is_admin() and not args.no_elevate:
        if _elevate():
            return 0
        print("需要管理员权限才能修改 hosts / 安装证书。", file=sys.stderr)
        return 1

    if args.restore_hosts:
        manager = HostsManager(Path(args.hosts_file) if args.hosts_file else default_hosts_path(), home)
        changed = manager.restore()
        flush_dns()
        print("hosts 已恢复。" if changed else "hosts 中没有托管条目。")
        return 0

    if args.install_ca:
        service = _build_service(args)
        ok, message = service.install_ca()
        print(message)
        return 0 if ok else 1

    if args.cli:
        return _run_cli(args)
    return _run_gui(args)


if __name__ == "__main__":
    raise SystemExit(main())
