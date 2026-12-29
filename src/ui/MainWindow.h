#pragma once

#include "core/ServiceController.h"

#include <QCheckBox>
#include <QElapsedTimer>
#include <QLabel>
#include <QMainWindow>
#include <QStringList>
#include <QTimer>
#include <QVector>

QT_BEGIN_NAMESPACE
namespace Ui {
class MainWindow;
}
QT_END_NAMESPACE

/// Main window. Every visual control is declared in MainWindow.ui; code only
/// binds state, settings and signals. This keeps the form 1:1 editable in Qt Designer.
class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    /// Switches the stacked page and keeps the sidebar navigation in sync.
    void showPage(int index);

protected:
    void closeEvent(QCloseEvent *event) override;

private slots:
    void onToggleService();
    void onInstallCa();
    void onManageSteamCredentials();
    void onRestoreHosts();
    void onOpenDataDirectory();
    void onTargetSelectionChanged();
    void onModeChanged(int index);
    void onSelectDomestic();
    void onSelectNone();
    void onCopyLog();
    void onRefresh();

private:
    struct TargetRow
    {
        QString key;
        QCheckBox *check = nullptr;
        QLabel *health = nullptr;
    };

    void bindTargetRows();
    void loadSettings();
    void saveSettings();
    void applySelectionToService();
    QStringList selectedKeys() const;
    void setTargetChecked(const QString &key, bool checked, bool emitSignals = true);
    void setCheckedForKeys(const QStringList &keys);
    void updateModeDescription();
    void updateSelectedCount();
    void appendLog(const QString &line, int level);
    void applySnapshot(const ServiceSnapshot &snapshot);
    void updateControlAvailability(bool running);
    void refreshStyle(QWidget *widget);
    void setDynamicProperty(QWidget *widget, const char *name, const QVariant &value);
    QString targetName(const QString &key) const;
    void restoreSavedCredential(bool promptIfUndecided);
    void promptSteamCredentials();
    void showSteamAccountSelection();

    Ui::MainWindow *ui = nullptr;
    ServiceController *m_service = nullptr;
    QTimer m_refreshTimer;
    QVector<TargetRow> m_targetRows;
    QElapsedTimer m_uptime;
    quint64 m_lastRequests = 0;
    qint64 m_lastRefreshMs = 0;
    bool m_lastRunning = false;
};
