#include "ui/MainWindow.h"

#include "core/AppPaths.h"
#include "core/Logger.h"
#include "core/TargetCatalog.h"
#include "core/WindowsAdmin.h"
#include "ui_mainwindow.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFontDatabase>
#include <QInputDialog>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QStackedWidget>
#include <QStyle>
#include <QTextCursor>
#include <QUrl>

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
    , m_service(new ServiceController(this))
{
    ui->setupUi(this);
    ui->logView->setMaximumBlockCount(1000);
    ui->logView->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

    bindTargetRows();
    loadSettings();
    updateModeDescription();
    updateSelectedCount();

    connect(ui->btnNavDashboard, &QPushButton::clicked, this, [this]() { ui->stackedWidget->setCurrentWidget(ui->pageDashboard); });
    connect(ui->btnNavTargets, &QPushButton::clicked, this, [this]() { ui->stackedWidget->setCurrentWidget(ui->pageTargets); });
    connect(ui->btnNavLog, &QPushButton::clicked, this, [this]() { ui->stackedWidget->setCurrentWidget(ui->pageLog); });
    connect(ui->btnNavAbout, &QPushButton::clicked, this, [this]() { ui->stackedWidget->setCurrentWidget(ui->pageAbout); });

    connect(ui->btnToggleService, &QPushButton::clicked, this, &MainWindow::onToggleService);
    connect(ui->comboMode, &QComboBox::currentIndexChanged, this, &MainWindow::onModeChanged);
    connect(ui->btnInstallCa, &QPushButton::clicked, this, &MainWindow::onInstallCa);
    connect(ui->btnSteamCredentials, &QPushButton::clicked, this, &MainWindow::onManageSteamCredentials);
    connect(ui->btnRestoreHosts, &QPushButton::clicked, this, &MainWindow::onRestoreHosts);
    connect(ui->btnOpenDataDir, &QPushButton::clicked, this, &MainWindow::onOpenDataDirectory);
    connect(ui->btnOpenAboutDataDir, &QPushButton::clicked, this, &MainWindow::onOpenDataDirectory);
    connect(ui->btnSelectDomestic, &QPushButton::clicked, this, &MainWindow::onSelectDomestic);
    connect(ui->btnSelectNone, &QPushButton::clicked, this, &MainWindow::onSelectNone);
    connect(ui->btnCopyLog, &QPushButton::clicked, this, &MainWindow::onCopyLog);
    connect(ui->btnClearLog, &QPushButton::clicked, ui->logView, &QPlainTextEdit::clear);

    Logger::instance().addSink(this, [this](const QString &line, int level) {
        appendLog(line, level);
    });
    Logger::instance().info(QStringLiteral("界面已就绪，等待启动重定向"));

    m_refreshTimer.setInterval(500);
    connect(&m_refreshTimer, &QTimer::timeout, this, &MainWindow::onRefresh);
    m_refreshTimer.start();

    m_uptime.start();
    m_lastRefreshMs = m_uptime.elapsed();
    m_lastRunning = false;
    updateControlAvailability(false);
    restoreSavedCredential(true);
    applySnapshot(m_service->snapshot());
}

MainWindow::~MainWindow()
{
    delete ui;
}

void MainWindow::showPage(int index)
{
    if (index < 0 || index > 3) {
        return;
    }
    ui->stackedWidget->setCurrentIndex(index);
    QPushButton *buttons[] = {ui->btnNavDashboard, ui->btnNavTargets, ui->btnNavLog, ui->btnNavAbout};
    buttons[index]->setChecked(true);
}

void MainWindow::restoreSavedCredential(bool promptIfUndecided)
{
    QSettings settings;
    const QString choice = settings.value(QStringLiteral("credentials/choice")).toString();
    if (choice == QStringLiteral("account")) {
        const QString account = settings.value(QStringLiteral("credentials/account")).toString();
        if (!account.isEmpty() && m_service->selectSteamAccount(account)) {
            return;
        }
        settings.setValue(QStringLiteral("credentials/choice"), QStringLiteral("missing"));
        Logger::instance().warning(QStringLiteral("已授权的 Steam 凭据不可用，请重新选择或撤销授权"));
        return;
    }
    if (choice.isEmpty() && promptIfUndecided) {
        const QStringList args = QCoreApplication::arguments();
        const bool unattended = args.contains(QStringLiteral("--screenshot"))
                                || args.contains(QStringLiteral("--ui-smoke"))
                                || args.contains(QStringLiteral("--no-consent-prompt"));
        if (!unattended) {
            QTimer::singleShot(250, this, &MainWindow::promptSteamCredentials);
        }
    }
}

void MainWindow::promptSteamCredentials()
{
    if (m_service->snapshot().tokenStatus.hasCredentials) {
        showSteamAccountSelection();
        return;
    }
    QMessageBox::StandardButton answer = QMessageBox::question(
        this,
        QStringLiteral("Steam 凭据访问授权"),
        QStringLiteral("是否允许本程序读取本机 Steam 客户端保存的登录凭据？\n\n"
                       "只有在你下一步明确选择账号后，凭据才会在内存中用于向 Steam CM "
                       "请求 CDN 鉴权 token；凭据与 token 不会写入日志或磁盘。\n\n"
                       "选择“否”则完全不读取，程序仍可使用免 token 的 CDN 目标。"),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        QSettings settings;
        settings.setValue(QStringLiteral("credentials/choice"), QStringLiteral("none"));
        settings.remove(QStringLiteral("credentials/account"));
        Logger::instance().info(QStringLiteral("用户未授权读取本机 Steam 凭据；需要 token 的目标将被跳过"));
        applySnapshot(m_service->snapshot());
        return;
    }
    showSteamAccountSelection();
}

void MainWindow::showSteamAccountSelection()
{
    const QVector<SteamAccount> accounts = m_service->discoverSteamAccounts();
    const QString decline = QStringLiteral("不使用 Steam 凭据");
    QStringList items;
    for (const SteamAccount &account : accounts) {
        items.append(account.name);
    }
    items.append(decline);

    QSettings settings;
    const QString saved = settings.value(QStringLiteral("credentials/account")).toString();
    int current = items.indexOf(saved);
    if (current < 0) {
        current = items.size() - 1;
    }

    bool ok = false;
    const QString chosen = QInputDialog::getItem(
        this,
        QStringLiteral("选择 Steam 凭据"),
        QStringLiteral("已列出本机可用的 Steam 凭据。请选择要用于请求 CDN token 的账号，或选择不使用："),
        items,
        current,
        false,
        &ok);
    if (!ok) {
        Logger::instance().info(QStringLiteral("未更改 Steam 凭据选择"));
        applySnapshot(m_service->snapshot());
        return;
    }

    if (chosen == decline) {
        m_service->clearSteamAccount();
        settings.setValue(QStringLiteral("credentials/choice"), QStringLiteral("none"));
        settings.remove(QStringLiteral("credentials/account"));
        Logger::instance().info(QStringLiteral("用户选择不使用 Steam 凭据；仅免 token 目标可用"));
    } else if (m_service->selectSteamAccount(chosen)) {
        settings.setValue(QStringLiteral("credentials/choice"), QStringLiteral("account"));
        settings.setValue(QStringLiteral("credentials/account"), chosen);
    } else {
        QMessageBox::warning(this, QStringLiteral("选择 Steam 凭据失败"),
                             QStringLiteral("无法使用账号“%1”的 Steam 凭据，请重新选择。").arg(chosen));
    }
    applySnapshot(m_service->snapshot());
}

void MainWindow::bindTargetRows()
{
    m_targetRows = {
        {QStringLiteral("baishan"), ui->chkTargetBaishan, ui->lblHealthBaishan},
        {QStringLiteral("clngaa"), ui->chkTargetClngaa, ui->lblHealthClngaa},
        {QStringLiteral("aliyun"), ui->chkTargetAliyun, ui->lblHealthAliyun},
        {QStringLiteral("eccdnx"), ui->chkTargetEccdnx, ui->lblHealthEccdnx},
        {QStringLiteral("alibaba"), ui->chkTargetAlibaba, ui->lblHealthAlibaba},
        {QStringLiteral("google2"), ui->chkTargetGoogle2, ui->lblHealthGoogle2},
        {QStringLiteral("akamai_partner"), ui->chkTargetAkamaiPartner, ui->lblHealthAkamaiPartner},
        {QStringLiteral("akamai_kr"), ui->chkTargetAkamaiKr, ui->lblHealthAkamaiKr},
    };
    for (const TargetRow &row : m_targetRows) {
        connect(row.check, &QCheckBox::toggled, this, &MainWindow::onTargetSelectionChanged);
    }
}

void MainWindow::loadSettings()
{
    QSettings settings;
    const QString mode = settings.value(QStringLiteral("service/mode"), QStringLiteral("smart")).toString();
    ui->comboMode->setCurrentIndex(mode == QStringLiteral("force") ? 1 : 0);
    m_service->setMode(mode == QStringLiteral("force") ? QStringLiteral("force") : QStringLiteral("smart"));

    const QStringList defaults = TargetCatalog::defaultKeys();
    int selected = 0;
    for (const TargetRow &row : m_targetRows) {
        const bool defaultChecked = defaults.contains(row.key);
        const bool checked = settings.value(QStringLiteral("targets/") + row.key, defaultChecked).toBool();
        row.check->blockSignals(true);
        row.check->setChecked(checked);
        row.check->blockSignals(false);
        if (checked) {
            ++selected;
        }
    }
    if (selected == 0) {
        setCheckedForKeys(defaults);
    }
    applySelectionToService();
}

void MainWindow::saveSettings()
{
    QSettings settings;
    settings.setValue(QStringLiteral("service/mode"), m_service->mode());
    for (const TargetRow &row : m_targetRows) {
        settings.setValue(QStringLiteral("targets/") + row.key, row.check->isChecked());
    }
}

QStringList MainWindow::selectedKeys() const
{
    QStringList keys;
    for (const TargetRow &row : m_targetRows) {
        if (row.check->isChecked()) {
            keys.append(row.key);
        }
    }
    return keys;
}

void MainWindow::setTargetChecked(const QString &key, bool checked, bool emitSignals)
{
    for (const TargetRow &row : m_targetRows) {
        if (row.key == key) {
            if (emitSignals) {
                row.check->setChecked(checked);
            } else {
                row.check->blockSignals(true);
                row.check->setChecked(checked);
                row.check->blockSignals(false);
            }
            return;
        }
    }
}

void MainWindow::setCheckedForKeys(const QStringList &keys)
{
    for (const TargetRow &row : m_targetRows) {
        row.check->blockSignals(true);
        row.check->setChecked(keys.contains(row.key));
        row.check->blockSignals(false);
    }
    updateSelectedCount();
    applySelectionToService();
    saveSettings();
}

void MainWindow::applySelectionToService()
{
    if (!m_service->isRunning()) {
        m_service->setEnabledTargets(selectedKeys());
    }
}

void MainWindow::updateSelectedCount()
{
    const int count = selectedKeys().size();
    ui->lblSelectedCount->setText(QStringLiteral("已选 %1 个目标").arg(count));
}

void MainWindow::onTargetSelectionChanged()
{
    updateSelectedCount();
    applySelectionToService();
    saveSettings();
}

void MainWindow::onModeChanged(int index)
{
    const QString mode = index == 1 ? QStringLiteral("force") : QStringLiteral("smart");
    if (!m_service->isRunning()) {
        m_service->setMode(mode);
        saveSettings();
    }
    updateModeDescription();
}

void MainWindow::updateModeDescription()
{
    if (ui->comboMode->currentIndex() == 1) {
        ui->modeDescription->setText(QStringLiteral(
            "所有 Steam CDN 源（包括国内源）都解析到本机并 302 到所选目标；需要 token 的目标会自动拼上 CDN token。"));
    } else {
        ui->modeDescription->setText(QStringLiteral(
            "国内 CDN 源保持直连，只拦截境外与 SteamCache 源。Steam 原生多源并行不受影响。"));
    }
}

void MainWindow::onSelectDomestic()
{
    if (m_service->isRunning()) {
        return;
    }
    setCheckedForKeys(TargetCatalog::domesticKeys());
}

void MainWindow::onSelectNone()
{
    if (m_service->isRunning()) {
        return;
    }
    setCheckedForKeys({});
}

void MainWindow::onToggleService()
{
    if (m_service->isRunning()) {
        m_service->stop();
        const ServiceSnapshot snapshot = m_service->snapshot();
        m_lastRequests = snapshot.requestCount;
        m_lastRefreshMs = m_uptime.elapsed();
        applySnapshot(snapshot);
        return;
    }

    if (!WindowsAdmin::isElevated()) {
        QMessageBox::warning(this, QStringLiteral("需要管理员权限"),
                             QStringLiteral("修改 hosts 文件和安装证书需要管理员权限。请以管理员身份重新运行程序。"));
        return;
    }
    if (selectedKeys().isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("未选择目标"), QStringLiteral("请至少勾选一个 CDN 目标。"));
        ui->btnNavTargets->click();
        return;
    }
    m_service->setMode(ui->comboMode->currentIndex() == 1 ? QStringLiteral("force") : QStringLiteral("smart"));
    m_service->setEnabledTargets(selectedKeys());

    QApplication::setOverrideCursor(Qt::WaitCursor);
    QString error;
    const bool started = m_service->start(&error);
    QApplication::restoreOverrideCursor();
    if (!started) {
        QMessageBox::critical(this, QStringLiteral("启动失败"), error);
        return;
    }
    m_lastRequests = 0;
    m_uptime.restart();
    m_lastRefreshMs = 0;
    applySnapshot(m_service->snapshot());
}

void MainWindow::onInstallCa()
{
    if (m_service->isRunning()) {
        return;
    }
    const auto answer = QMessageBox::question(
        this, QStringLiteral("安装本地 CA 证书"),
        QStringLiteral("将生成一个本地 CA 并安装到“受信任的根证书颁发机构”。\n"
                       "它只用于让 Steam 信任本机对 CDN 域名的 HTTPS 拦截。\n\n是否继续？"),
        QMessageBox::StandardButton::Yes | QMessageBox::StandardButton::No,
        QMessageBox::StandardButton::No);
    if (answer != QMessageBox::StandardButton::Yes) {
        return;
    }
    QApplication::setOverrideCursor(Qt::WaitCursor);
    QString error;
    const bool ok = m_service->installCa(&error);
    QApplication::restoreOverrideCursor();
    if (ok) {
        QMessageBox::information(this, QStringLiteral("CA 证书"),
                                 QStringLiteral("CA 证书已安装。下次启动服务时将启用 SteamCache 拦截。"));
    } else {
        QMessageBox::critical(this, QStringLiteral("安装失败"), error);
    }
    applySnapshot(m_service->snapshot());
}

void MainWindow::onManageSteamCredentials()
{
    if (m_service->isRunning()) {
        return;
    }
    if (m_service->snapshot().tokenStatus.hasCredentials) {
        showSteamAccountSelection();
    } else {
        promptSteamCredentials();
    }
}

void MainWindow::onRestoreHosts()
{
    if (m_service->isRunning()) {
        return;
    }
    QString error;
    if (!m_service->restoreHosts(&error)) {
        QMessageBox::critical(this, QStringLiteral("恢复 hosts 失败"), error);
        return;
    }
    QMessageBox::information(this, QStringLiteral("hosts 已恢复"),
                             QStringLiteral("steam-cdn-redir 的 hosts 托管块已移除。"));
}

void MainWindow::onOpenDataDirectory()
{
    QString error;
    AppPaths::ensureDirectories(&error);
    QDesktopServices::openUrl(QUrl::fromLocalFile(AppPaths::dataDir()));
}

void MainWindow::onCopyLog()
{
    QApplication::clipboard()->setText(ui->logView->toPlainText());
    ui->btnCopyLog->setText(QStringLiteral("已复制"));
    QTimer::singleShot(1200, this, [this]() {
        ui->btnCopyLog->setText(QStringLiteral("复制日志"));
    });
}

void MainWindow::appendLog(const QString &line, int level)
{
    Q_UNUSED(level);
    ui->logView->appendPlainText(line);
    if (ui->chkAutoScroll->isChecked()) {
        QTextCursor cursor = ui->logView->textCursor();
        cursor.movePosition(QTextCursor::End);
        ui->logView->setTextCursor(cursor);
        ui->logView->ensureCursorVisible();
    }
}

void MainWindow::refreshStyle(QWidget *widget)
{
    if (!widget) {
        return;
    }
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}

void MainWindow::setDynamicProperty(QWidget *widget, const char *name, const QVariant &value)
{
    if (!widget || widget->property(name) == value) {
        return;
    }
    widget->setProperty(name, value);
    refreshStyle(widget);
}

QString MainWindow::targetName(const QString &key) const
{
    const CdnTarget *target = TargetCatalog::find(key);
    return target ? target->name : key;
}

void MainWindow::updateControlAvailability(bool running)
{
    ui->comboMode->setEnabled(!running);
    for (const TargetRow &row : m_targetRows) {
        row.check->setEnabled(!running);
    }
    ui->btnSelectDomestic->setEnabled(!running);
    ui->btnSelectNone->setEnabled(!running);
    ui->btnInstallCa->setEnabled(!running);
    ui->btnSteamCredentials->setEnabled(!running);
    ui->btnRestoreHosts->setEnabled(!running);
    ui->btnToggleService->setEnabled(true);
}

void MainWindow::applySnapshot(const ServiceSnapshot &snapshot)
{
    const bool running = snapshot.running;
    setDynamicProperty(ui->statusPill, "state", running ? QStringLiteral("running") : QStringLiteral("stopped"));
    ui->statusPill->setText(running ? QStringLiteral("● 运行中") : QStringLiteral("● 已停止"));
    setDynamicProperty(ui->sidebarDot, "state", running ? QStringLiteral("running") : QStringLiteral("stopped"));
    ui->sidebarState->setText(running ? QStringLiteral("服务运行中") : QStringLiteral("服务已停止"));
    ui->sidebarHint->setText(running
                                 ? QStringLiteral("hosts 与本地 302 服务正在生效。")
                                 : QStringLiteral("启动后 hosts 与本地重定向服务同时生效。"));
    ui->btnToggleService->setText(running ? QStringLiteral("停止重定向") : QStringLiteral("启动重定向"));
    setDynamicProperty(ui->btnToggleService, "variant", running ? QStringLiteral("stop") : QStringLiteral("start"));

    if (m_lastRunning != running) {
        m_lastRunning = running;
        updateControlAvailability(running);
    }

    const TokenClientStatus token = snapshot.tokenStatus;
    if (token.hasCredentials) {
        ui->credentialBadge->setText(QStringLiteral("Steam 凭据：已授权 · %1").arg(token.accountName));
        setDynamicProperty(ui->credentialBadge, "state", QStringLiteral("ok"));
        ui->sidebarAccount->setText(QStringLiteral("Steam 凭据：%1").arg(token.accountName));
        ui->btnSteamCredentials->setText(QStringLiteral("管理 Steam 凭据（已授权）"));
    } else {
        const QString choice = QSettings().value(QStringLiteral("credentials/choice")).toString();
        const QString statusText = choice == QStringLiteral("missing")
                                       ? QStringLiteral("Steam 凭据：已授权账号不可用（请重新授权）")
                                       : QStringLiteral("Steam 凭据：未授权（可在右侧授权）");
        ui->credentialBadge->setText(statusText);
        setDynamicProperty(ui->credentialBadge, "state", QStringLiteral("idle"));
        ui->sidebarAccount->setText(QStringLiteral("Steam 凭据：未授权"));
        ui->btnSteamCredentials->setText(QStringLiteral("Steam 凭据授权 / 管理"));
    }

    const qint64 nowMs = m_uptime.elapsed();
    const double elapsedSeconds = qMax<double>(0.001, (nowMs - m_lastRefreshMs) / 1000.0);
    const double rate = double(snapshot.requestCount - m_lastRequests) / elapsedSeconds;
    m_lastRequests = snapshot.requestCount;
    m_lastRefreshMs = nowMs;

    ui->statValueRequests->setText(QLocale().toString(snapshot.requestCount));
    ui->statValueRate->setText(QStringLiteral("%1 /s").arg(qRound64(qMax(0.0, rate))));
    if (running) {
        const qint64 seconds = m_uptime.elapsed() / 1000;
        ui->statValueUptime->setText(QStringLiteral("%1:%2:%3")
                                         .arg(seconds / 3600, 2, 10, QLatin1Char('0'))
                                         .arg((seconds / 60) % 60, 2, 10, QLatin1Char('0'))
                                         .arg(seconds % 60, 2, 10, QLatin1Char('0')));
    } else {
        ui->statValueUptime->setText(QStringLiteral("00:00:00"));
    }

    QStringList distribution;
    for (const TargetRow &row : m_targetRows) {
        const quint64 count = snapshot.byTarget.value(row.key, 0);
        if (count > 0) {
            distribution.append(QStringLiteral("%1 %2").arg(targetName(row.key)).arg(count));
        }
    }
    ui->distributionLabel->setText(distribution.isEmpty()
                                       ? QStringLiteral("目标分布：—")
                                       : QStringLiteral("目标分布：%1").arg(distribution.join(QStringLiteral("  ·  "))));

    for (const TargetRow &row : m_targetRows) {
        const bool hasHealth = snapshot.health.contains(row.key);
        if (!hasHealth || snapshot.health.value(row.key).timestamp == 0) {
            row.health->setText(QStringLiteral("待探测"));
            setDynamicProperty(row.health, "state", QStringLiteral("idle"));
            continue;
        }
        const TargetHealth health = snapshot.health.value(row.key);
        if (health.ok) {
            row.health->setText(QStringLiteral("正常 · %1 Mbps").arg(health.mbps, 0, 'f', 1));
            setDynamicProperty(row.health, "state", QStringLiteral("ok"));
        } else {
            row.health->setText(QStringLiteral("不可用"));
            setDynamicProperty(row.health, "state", QStringLiteral("bad"));
        }
    }

    ui->btnRestoreHosts->setEnabled(!running);
    ui->btnInstallCa->setEnabled(!running);
    ui->btnSteamCredentials->setEnabled(!running);
}

void MainWindow::onRefresh()
{
    applySnapshot(m_service->snapshot());
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_service->isRunning()) {
        m_service->stop();
    }
    saveSettings();
    event->accept();
}
