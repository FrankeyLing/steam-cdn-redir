"""PyQt6 front end for the redirector."""

from __future__ import annotations

import ctypes
import os
import sys
import time

from PyQt6.QtCore import Qt, QTimer
from PyQt6.QtGui import QFont
from PyQt6.QtWidgets import (
    QApplication,
    QCheckBox,
    QComboBox,
    QFrame,
    QGridLayout,
    QGroupBox,
    QHBoxLayout,
    QLabel,
    QMainWindow,
    QMessageBox,
    QPlainTextEdit,
    QPushButton,
    QSizePolicy,
    QVBoxLayout,
    QWidget,
)

from ..core.config import MODE_LABELS, MODES, TARGETS
from ..core.service import Service


def _is_admin() -> bool:
    if os.name != "nt":
        return True
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def _fmt_duration(seconds: float) -> str:
    seconds = int(max(0, seconds))
    hours, remainder = divmod(seconds, 3600)
    minutes, secs = divmod(remainder, 60)
    if hours:
        return f"{hours}:{minutes:02d}:{secs:02d}"
    return f"{minutes:02d}:{secs:02d}"


STYLE = """
QWidget {
    background: #0d1117;
    color: #e6edf3;
    font-size: 13px;
}
QLabel { background: transparent; }
QComboBox {
    background: #161b22;
    border: 1px solid #30363d;
    border-radius: 6px;
    padding: 5px 10px;
}
QComboBox QAbstractItemView {
    background: #161b22;
    selection-background-color: #30363d;
}
QFrame#Card, QGroupBox {
    background: #161b22;
    border: 1px solid #30363d;
    border-radius: 10px;
}
QGroupBox {
    margin-top: 12px;
    padding: 14px 14px 10px 14px;
    font-weight: 600;
}
QGroupBox::title {
    subcontrol-origin: margin;
    left: 14px;
    padding: 0 6px;
    color: #8b949e;
}
QLabel#Title { font-size: 24px; font-weight: 700; }
QLabel#Subtitle { color: #8b949e; }
QLabel#Status { font-size: 15px; font-weight: 600; }
QLabel#Meta { color: #8b949e; }
QLabel#StatLabel { color: #8b949e; }
QLabel#StatValue { font-size: 18px; font-weight: 700; }
QLabel#TargetHost { color: #79c0ff; font-family: "Cascadia Mono", "Consolas", monospace; }
QLabel#TargetNote { color: #8b949e; }
QLabel#Footer { color: #6e7681; }
QPushButton {
    background: #21262d;
    border: 1px solid #30363d;
    border-radius: 8px;
    padding: 8px 14px;
    color: #e6edf3;
}
QPushButton:hover { background: #30363d; }
QPushButton:disabled { color: #6e7681; background: #161b22; }
QPushButton#Primary { background: #238636; border-color: #2ea043; font-weight: 600; }
QPushButton#Primary:hover { background: #2ea043; }
QPushButton#Danger { background: #8b2c2c; border-color: #da3633; font-weight: 600; }
QPushButton#Danger:hover { background: #b62324; }
QCheckBox { spacing: 9px; padding: 3px 0; }
QCheckBox::indicator {
    width: 16px; height: 16px;
    border: 1px solid #30363d; border-radius: 4px; background: #0d1117;
}
QCheckBox::indicator:checked { background: #238636; border-color: #2ea043; }
QPlainTextEdit {
    background: #0b0f14;
    border: 1px solid #30363d;
    border-radius: 8px;
    color: #c9d1d9;
    padding: 6px;
}
"""


class MainWindow(QMainWindow):
    def __init__(self, service: Service):
        super().__init__()
        self.service = service
        self._last_requests = 0
        self._last_time = time.time()
        self._seen_logs: set[tuple] = set()
        self._last_running: bool | None = None
        self.setWindowTitle("Steam CDN Redirector")
        self.resize(960, 780)
        self.setMinimumSize(780, 640)
        self._build_ui()
        self._timer = QTimer(self)
        self._timer.setInterval(500)
        self._timer.timeout.connect(self._refresh)
        self._timer.start()
        self._refresh()

    # ------------------------------------------------------------------- UI
    def _build_ui(self) -> None:
        central = QWidget()
        self.setCentralWidget(central)
        root = QVBoxLayout(central)
        root.setContentsMargins(22, 18, 22, 16)
        root.setSpacing(12)

        title = QLabel("Steam CDN Redirector")
        title.setObjectName("Title")
        subtitle = QLabel("纯 Python 核心 · PyQt6 前端 · 多目标轮询 · 逐 chunk 302 不再经过 Flask / Node")
        subtitle.setObjectName("Subtitle")
        root.addWidget(title)
        root.addWidget(subtitle)

        mode_row = QHBoxLayout()
        mode_label = QLabel("工作模式")
        mode_label.setObjectName("Meta")
        self.mode_combo = QComboBox()
        for key in MODES:
            self.mode_combo.addItem(MODE_LABELS[key], key)
        self.mode_combo.setCurrentIndex(max(0, self.mode_combo.findData(self.service.mode)))
        self.mode_combo.setMinimumWidth(260)
        self.mode_combo.currentIndexChanged.connect(self._mode_changed)
        self.mode_hint = QLabel("")
        self.mode_hint.setObjectName("Meta")
        mode_row.addWidget(mode_label)
        mode_row.addWidget(self.mode_combo)
        mode_row.addWidget(self.mode_hint, 1)
        root.addLayout(mode_row)
        self._update_mode_hint()

        # status card
        status_card = QFrame()
        status_card.setObjectName("Card")
        status_layout = QHBoxLayout(status_card)
        status_layout.setContentsMargins(16, 12, 16, 12)
        left = QVBoxLayout()
        row = QHBoxLayout()
        row.setSpacing(8)
        self.status_dot = QLabel("●")
        self.status_dot.setStyleSheet("color: #6e7681; font-size: 16px;")
        self.status_label = QLabel("已停止")
        self.status_label.setObjectName("Status")
        row.addWidget(self.status_dot)
        row.addWidget(self.status_label)
        row.addStretch(1)
        left.addLayout(row)
        self.meta_label = QLabel("")
        self.meta_label.setObjectName("Meta")
        left.addWidget(self.meta_label)
        status_layout.addLayout(left, 1)
        self.start_button = QPushButton("启动重定向")
        self.start_button.setObjectName("Primary")
        self.start_button.setMinimumWidth(132)
        self.start_button.setCursor(Qt.CursorShape.PointingHandCursor)
        self.start_button.clicked.connect(self._toggle)
        status_layout.addWidget(self.start_button)
        root.addWidget(status_card)

        # targets
        target_group = QGroupBox("重定向目标（免 token，可多选，按请求轮询）")
        target_layout = QGridLayout(target_group)
        target_layout.setContentsMargins(14, 10, 14, 8)
        target_layout.setHorizontalSpacing(14)
        target_layout.setVerticalSpacing(4)
        self.target_checks: dict[str, QCheckBox] = {}
        for row_index, target in enumerate(TARGETS):
            check = QCheckBox(target.name)
            check.setChecked(target.key in self.service.enabled_keys)
            check.setCursor(Qt.CursorShape.PointingHandCursor)
            self.target_checks[target.key] = check
            host = QLabel(target.host)
            host.setObjectName("TargetHost")
            note = QLabel(target.note)
            note.setObjectName("TargetNote")
            note.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Preferred)
            target_layout.addWidget(check, row_index, 0)
            target_layout.addWidget(host, row_index, 1)
            target_layout.addWidget(note, row_index, 2)
        root.addWidget(target_group)

        # actions
        actions = QHBoxLayout()
        actions.setSpacing(8)
        self.ca_button = QPushButton("安装 CA 证书")
        self.ca_button.clicked.connect(self._install_ca)
        self.restore_button = QPushButton("恢复 hosts")
        self.restore_button.clicked.connect(self._restore_hosts)
        actions.addWidget(self.ca_button)
        actions.addWidget(self.restore_button)
        actions.addStretch(1)
        root.addLayout(actions)

        # stats
        stats_card = QFrame()
        stats_card.setObjectName("Card")
        stats_layout = QGridLayout(stats_card)
        stats_layout.setContentsMargins(16, 12, 16, 12)
        stats_layout.setHorizontalSpacing(26)
        stats_layout.setVerticalSpacing(2)
        self.stat_values: dict[str, QLabel] = {}
        specs = [
            ("requests", "累计请求"),
            ("rate", "当前速率"),
            ("uptime", "运行时长"),
            ("cache", "SteamCache 拦截"),
        ]
        for column, (key, label_text) in enumerate(specs):
            label = QLabel(label_text)
            label.setObjectName("StatLabel")
            value = QLabel("—")
            value.setObjectName("StatValue")
            stats_layout.addWidget(label, 0, column)
            stats_layout.addWidget(value, 1, column)
            self.stat_values[key] = value
        self.distribution_label = QLabel("目标分布：—")
        self.distribution_label.setObjectName("Meta")
        stats_layout.addWidget(self.distribution_label, 2, 0, 1, 4)
        root.addWidget(stats_card)

        # log
        log_group = QGroupBox("运行日志")
        log_layout = QVBoxLayout(log_group)
        log_layout.setContentsMargins(12, 10, 12, 12)
        self.log_view = QPlainTextEdit()
        self.log_view.setReadOnly(True)
        self.log_view.setMaximumBlockCount(400)
        self.log_view.setFont(QFont("Cascadia Mono", 9))
        log_layout.addWidget(self.log_view)
        root.addWidget(log_group, 1)

        footer = QLabel("提示：启动后请暂停并继续 Steam 下载，或重启 Steam，让它重新解析 CDN 域名。")
        footer.setObjectName("Footer")
        root.addWidget(footer)

        self._update_button_style(False)

    def _update_button_style(self, running: bool) -> None:
        self.start_button.setText("停止重定向" if running else "启动重定向")
        self.start_button.setObjectName("Danger" if running else "Primary")
        self.start_button.style().unpolish(self.start_button)
        self.start_button.style().polish(self.start_button)

    def _mode_changed(self, _index: int) -> None:
        self._update_mode_hint()

    def _update_mode_hint(self) -> None:
        mode = self.mode_combo.currentData()
        if mode == "smart":
            self.mode_hint.setText("国内 CDN 源保持直连，只拦截境外/SteamCache 源并转到目标")
        else:
            self.mode_hint.setText("所有 CDN 源（含国内源）都重定向到所选目标")

    # -------------------------------------------------------------- actions
    def _selected_keys(self) -> tuple[str, ...]:
        return tuple(key for key, check in self.target_checks.items() if check.isChecked())

    def _toggle(self) -> None:
        if self.service.snapshot()["running"]:
            self._stop()
        else:
            self._start()

    def _start(self) -> None:
        if not _is_admin():
            QMessageBox.critical(self, "需要管理员权限", "修改 hosts 需要管理员权限，请右键以管理员身份运行。")
            return
        keys = self._selected_keys()
        if not keys:
            QMessageBox.warning(self, "未选择 CDN", "请至少勾选一个 CDN 目标。")
            return
        mode = self.mode_combo.currentData()
        if self.service.enabled_keys != keys or self.service.mode != mode:
            self.service = Service(
                home=self.service.home,
                hosts_path=self.service.hosts.hosts_path,
                enabled_keys=keys,
                http_port=self.service.http_port,
                https_port=self.service.https_port,
                include_cache_hosts=self.service.include_cache_hosts,
                auto_restore=False,
                mode=mode,
            )
        self.start_button.setEnabled(False)
        QApplication.setOverrideCursor(Qt.CursorShape.WaitCursor)
        try:
            self.service.start()
        except Exception as exc:
            QMessageBox.critical(self, "启动失败", str(exc))
        finally:
            QApplication.restoreOverrideCursor()
            self.start_button.setEnabled(True)
            self._last_requests = 0
            self._last_time = time.time()
            self._refresh()

    def _stop(self) -> None:
        self.start_button.setEnabled(False)
        QApplication.setOverrideCursor(Qt.CursorShape.WaitCursor)
        try:
            self.service.stop()
        finally:
            QApplication.restoreOverrideCursor()
            self.start_button.setEnabled(True)
            self._last_requests = 0
            self._last_time = time.time()
            self._refresh()

    def _install_ca(self) -> None:
        answer = QMessageBox.question(
            self,
            "安装 CA 证书",
            "将生成一个本地 CA，并安装到 Windows 受信任的根证书颁发机构。\n"
            "它只用于让 Steam 信任本机对 Steam CDN 域名的 HTTPS 拦截。\n\n是否继续？",
            QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
        )
        if answer != QMessageBox.StandardButton.Yes:
            return
        QApplication.setOverrideCursor(Qt.CursorShape.WaitCursor)
        try:
            ok, message = self.service.install_ca()
        finally:
            QApplication.restoreOverrideCursor()
        if ok:
            QMessageBox.information(self, "CA 证书", message)
        else:
            QMessageBox.critical(self, "CA 证书", message)
        self._refresh()

    def _restore_hosts(self) -> None:
        try:
            self.service.restore_hosts()
            QMessageBox.information(self, "hosts", "已移除 steam-cdn-redir 的 hosts 条目。")
        except Exception as exc:
            QMessageBox.critical(self, "恢复失败", str(exc))
        self._refresh()

    # --------------------------------------------------------------- refresh
    def _refresh(self) -> None:
        snap = self.service.snapshot()
        running = bool(snap["running"])
        if self._last_running != running:
            self._last_running = running
            self._update_button_style(running)
        self.status_dot.setStyleSheet(f"color: {'#3fb950' if running else '#6e7681'}; font-size: 16px;")
        self.status_label.setText("运行中" if running else "已停止")
        listeners = snap["listeners"]
        https = str(listeners["https"]) if listeners["https"] else "未启用"
        ca_text = "CA 已安装" if snap["ca_installed"] else "CA 未安装"
        admin_text = "管理员" if _is_admin() else "非管理员"
        token_info = snap.get("token_status") or {}
        token_text = ""
        if token_info:
            if token_info.get("available"):
                token_text = f"  ·  Steam 凭据 {token_info.get('account', '已加载')}"
            else:
                token_text = "  ·  Steam 凭据不可用"
        self.meta_label.setText(
            f"HTTP {listeners['http'] or '—'}  ·  HTTPS {https}  ·  {ca_text}  ·  {admin_text}{token_text}"
        )
        self.stat_values["requests"].setText(f"{snap['requests']:,}")
        now = time.time()
        elapsed = max(0.001, now - self._last_time)
        rate = max(0.0, (snap["requests"] - self._last_requests) / elapsed)
        self._last_requests = snap["requests"]
        self._last_time = now
        self.stat_values["rate"].setText(f"{rate:,.0f} /s")
        self.stat_values["uptime"].setText(_fmt_duration(snap["uptime"]))
        self.stat_values["cache"].setText("开启" if snap["include_cache_hosts"] else "关闭")

        names = {target.key: target.name for target in self.service.targets}
        by_target = snap["by_target"]
        if by_target:
            parts = [f"{names.get(key, key)} {value:,}" for key, value in by_target.items()]
            self.distribution_label.setText("目标分布：" + "  ·  ".join(parts))
        else:
            self.distribution_label.setText("目标分布：—")

        for timestamp, level, message in snap["logs"]:
            key = (timestamp, level, message)
            if key in self._seen_logs:
                continue
            self._seen_logs.add(key)
            prefix = time.strftime("%H:%M:%S", time.localtime(timestamp))
            marker = "!" if level in ("error", "warning") else " "
            self.log_view.appendPlainText(f"{prefix} {marker} {message}")
        if len(self._seen_logs) > 3000:
            self._seen_logs.clear()

    def closeEvent(self, event) -> None:  # noqa: N802
        try:
            if self.service.snapshot()["running"]:
                self.service.stop()
        finally:
            event.accept()


def run_gui(service: Service, smoke: bool = False) -> int:
    app = QApplication.instance() or QApplication(sys.argv)
    app.setApplicationName("Steam CDN Redirector")
    app.setStyle("Fusion")
    app.setFont(QFont("Microsoft YaHei UI", 9))
    app.setStyleSheet(STYLE)
    window = MainWindow(service)
    window.show()
    if smoke:
        QTimer.singleShot(1800, app.quit)
    return app.exec()
