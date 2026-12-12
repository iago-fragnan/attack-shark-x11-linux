#include "atsx11.h"
#include "./ui_atsx11.h"
#include "settings.h"
#include "core/profile_store.h"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusReply>
#include <QColorDialog>
#include <QAction>
#include <QIcon>
#include <QListView>
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QSystemTrayIcon>
#include <algorithm>
#include <limits>

namespace {
constexpr auto kSettingsOrg = "AttackShark";
constexpr auto kSettingsApp = "X11";
constexpr int kAutoApplyDebounceMs = 350;
constexpr int kLowBatteryThreshold = 20;
constexpr int kCriticalBatteryThreshold = 5;
constexpr int kLowBatteryTimeoutMs = 10000;
constexpr int kNoBatteryAlert = std::numeric_limits<int>::max();
constexpr auto kUdevInstallCommand =
    "sudo curl -fsSL https://raw.githubusercontent.com/iago-fragnan/attack-shark-x11-linux/main/packaging/70-attackshark.rules"
    " -o /etc/udev/rules.d/70-attackshark.rules"
    " && sudo udevadm control --reload-rules && sudo udevadm trigger";
} // namespace

atsx11::atsx11(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::atsx11)
    , m_device(this)
{
    ui->setupUi(this);
    setWindowIcon(QIcon(QStringLiteral(":/images/packaging/icons/attackshark-x11.png")));
    ui->btn_settings->setIcon(QIcon(QStringLiteral(":/images/assets/wgear.png")));
    ui->lbl_isCharging->setPixmap(QPixmap());
    ui->lbl_isCharging->setVisible(false);

    m_autoApplyTimer = new QTimer(this);
    m_autoApplyTimer->setSingleShot(true);
    connect(m_autoApplyTimer, &QTimer::timeout, this, &atsx11::performAutoApply);

    m_dpiLedRestoreTimer = new QTimer(this);
    m_dpiLedRestoreTimer->setSingleShot(true);
    connect(m_dpiLedRestoreTimer, &QTimer::timeout, this, [this]() {
        const attackshark::MouseConfig cfg = collectUiConfig();
        if (cfg.colorMode != attackshark::ColorMode::StaticDpi) {
            m_device.sendColorReport(cfg);
        }
    });

    m_stageRadios = {
        ui->radio_dpiStage1,
        ui->radio_dpiStage2,
        ui->radio_dpiStage3,
        ui->radio_dpiStage4,
        ui->radio_dpiStage5
    };
    m_stageSpins = {
        ui->spin_dpiStage1,
        ui->spin_dpiStage2,
        ui->spin_dpiStage3,
        ui->spin_dpiStage4,
        ui->spin_dpiStage5
    };

    for (int i = 0; i < attackshark::kDpiStagesCount; ++i) {
        connect(m_stageRadios[i], &QRadioButton::toggled, this, [this](bool checked) {
            if (checked)
                onUserSettingChanged(true);
        });
        connect(m_stageSpins[i], &QSpinBox::valueChanged, this, [this]() {
            onUserSettingChanged(false);
        });
    }

    connect(ui->cbox_pollingrate, &QComboBox::currentIndexChanged, this, [this]() {
        onUserSettingChanged(true);
    });
    connect(ui->cbox_colormodes, &QComboBox::currentIndexChanged, this, [this]() {
        updateLedColorButton();
        onUserSettingChanged(true);
    });
    connect(ui->chbox_anglesnap, &QCheckBox::toggled, this, [this]() {
        onUserSettingChanged(true);
    });
    connect(ui->chbox_rippleCTRL, &QCheckBox::toggled, this, [this]() {
        onUserSettingChanged(true);
    });

    connect(&m_device, &attackshark::AttackSharkDevice::batteryStatusChanged,
            this, &atsx11::onBatteryStatusUpdated);
    connect(&m_device, &attackshark::AttackSharkDevice::connectionModeChanged,
            this, &atsx11::onConnectionModeChanged);
    connect(&m_device, &attackshark::AttackSharkDevice::activeDpiStageChanged,
            this, &atsx11::onHardwareDpiStageChanged);
    connect(&m_device, &attackshark::AttackSharkDevice::mouseModelDetected,
            this, &atsx11::onMouseModelDetected);
    connect(&m_device, &attackshark::AttackSharkDevice::devicePermissionDenied,
            this, &atsx11::onDevicePermissionDenied);
    connect(&m_device, &attackshark::AttackSharkDevice::deviceDisconnected,
            this, &atsx11::onDeviceDisconnected);

    connect(ui->lbl_debug, &QLabel::linkActivated, this, [this]() {
        showUdevPermissionHint(m_lastPermissionDeniedPath);
    });

    ui->pbar_batteryinfo->setEnabled(false);
    ui->lbl_isCharging->setEnabled(false);
    ui->btn_apply->setEnabled(false);

    loadSettings();
    setupTrayIcon();
}

atsx11::~atsx11()
{
    delete ui;
}

bool atsx11::isMinimizeToTrayEnabled() const
{
    return m_trayIcon && QSettings(kSettingsOrg, kSettingsApp).value(QStringLiteral("minimizeToTray"), true).toBool();
}

void atsx11::setupTrayIcon()
{
    if (!QSystemTrayIcon::isSystemTrayAvailable())
        return;

    auto *menu = new QMenu(this);
    menu->addAction(QStringLiteral("Show"), this, &atsx11::showFromTray);
    menu->addAction(QStringLiteral("Quit"), this, &atsx11::quitApplication);

    m_trayIcon = new QSystemTrayIcon(QIcon(QStringLiteral(":/images/assets/ats-icon-white.png")), this);
    m_trayIcon->setToolTip(QStringLiteral("Attack Shark X11"));
    m_trayIcon->setContextMenu(menu);
    connect(m_trayIcon, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger)
            showFromTray();
    });
    updateTrayVisibility();
}

void atsx11::updateTrayVisibility()
{
    if (m_trayIcon)
        m_trayIcon->setVisible(isMinimizeToTrayEnabled());
}

void atsx11::showFromTray()
{
    showNormal();
    raise();
    activateWindow();
}

void atsx11::quitApplication()
{
    m_isQuitting = true;
    close();
}

void atsx11::closeEvent(QCloseEvent *event)
{
    saveSettings();
    if (!m_isQuitting && isMinimizeToTrayEnabled()) {
        hide();
        event->ignore();
        return;
    }
    QMainWindow::closeEvent(event);
    qApp->quit();
}

void atsx11::onHardwareDpiStageChanged(int stageIndex)
{
    if (stageIndex < 0 || stageIndex >= attackshark::kDpiStagesCount)
        return;

    m_isHardwareUpdating = true;
    m_stageRadios[stageIndex]->setChecked(true);
    m_isHardwareUpdating = false;

    updateInfoLabels();
    saveSettings();

    const int activeDpi = m_stageSpins[stageIndex]->value();
    ui->lbl_debug->setText(
        QStringLiteral("<span style='color:#51cf66; font-weight:bold;'>\u26A1 DPI Switch: Stage %1 (%2 DPI)</span>")
            .arg(stageIndex + 1)
            .arg(activeDpi));

    // When the physical DPI button is pressed on the mouse, the firmware autonomously
    // turns the LED to the stage indicator color.
    // If the configured mode is StaticDpi, that's already what the user wants.
    // Otherwise (Breathing, Neon, Static, Disabled, BreathingDpi), we let the user
    // see the stage indicator for 1 second, then restore their configured lighting effect.
    const auto mode = static_cast<attackshark::ColorMode>(ui->cbox_colormodes->currentIndex());
    if (mode != attackshark::ColorMode::StaticDpi) {
        m_dpiLedRestoreTimer->start(1000);
    }
}

void atsx11::onUserSettingChanged(bool immediate)
{
    if (m_isLoadingSettings || m_isHardwareUpdating)
        return;

    updateInfoLabels();
    saveSettings();

    if (!m_device.isConnected())
        return;

    if (immediate) {
        if (m_autoApplyTimer->isActive())
            m_autoApplyTimer->stop();
        performAutoApply();
    } else {
        m_autoApplyTimer->start(kAutoApplyDebounceMs);
    }
}

void atsx11::performAutoApply()
{
    if (m_isLoadingSettings || m_isHardwareUpdating || !m_device.isConnected())
        return;

    const attackshark::MouseConfig cfg = collectUiConfig();
    QString errMsg;
    const bool ok = m_device.applyConfiguration(cfg, &errMsg);

    if (ok) {
        saveSettings();
        ui->lbl_debug->setText(
            QStringLiteral("<span style='color:#51cf66;'>Applied to mouse (Stage %1 — %2 DPI)</span>")
                .arg(cfg.activeDpiStage + 1)
                .arg(cfg.activeDpiValue()));
    } else {
        ui->lbl_debug->setText(
            QStringLiteral("<span style='color:#ff6b6b;'>Auto-apply error: %1</span>").arg(errMsg));
    }
}

attackshark::MouseConfig atsx11::collectUiConfig() const
{
    attackshark::MouseConfig cfg;
    for (int i = 0; i < attackshark::kDpiStagesCount; ++i) {
        cfg.dpiStages[i].dpi = m_stageSpins[i]->value();
        if (m_stageRadios[i]->isChecked())
            cfg.activeDpiStage = i;
    }

    cfg.pollingRate       = static_cast<attackshark::PollingRate>(ui->cbox_pollingrate->currentIndex());
    cfg.colorMode         = static_cast<attackshark::ColorMode>(ui->cbox_colormodes->currentIndex());
    cfg.ledRed            = static_cast<uint8_t>(m_ledColor.red());
    cfg.ledGreen          = static_cast<uint8_t>(m_ledColor.green());
    cfg.ledBlue           = static_cast<uint8_t>(m_ledColor.blue());
    cfg.angleSnap         = ui->chbox_anglesnap->isChecked();
    cfg.rippleControl     = ui->chbox_rippleCTRL->isChecked();
    cfg.keyResponseTimeMs = ui->sld_keyresptime->value();
    cfg.sleepTimeMin      = ui->sldr_sleeptime->value();
    cfg.deepSleepTimeMin  = ui->sldr_deepSleepTime->value();

    if (cfg.keyResponseTimeMs % 2 != 0)
        cfg.keyResponseTimeMs += 1;

    return cfg;
}

void atsx11::applyConfigToUi(const attackshark::MouseConfig &cfg)
{
    m_isLoadingSettings = true;

    for (int i = 0; i < attackshark::kDpiStagesCount; ++i) {
        m_stageSpins[i]->setValue(cfg.dpiStages[i].clampedDpi());
        m_stageRadios[i]->setChecked(i == cfg.activeDpiStage);
    }

    const int pollIdx = std::clamp(static_cast<int>(cfg.pollingRate), 0, ui->cbox_pollingrate->count() - 1);
    ui->cbox_pollingrate->setCurrentIndex(pollIdx);

    const int colorIdx = std::clamp(static_cast<int>(cfg.colorMode), 0, ui->cbox_colormodes->count() - 1);
    ui->cbox_colormodes->setCurrentIndex(colorIdx);
    m_ledColor = QColor(cfg.ledRed, cfg.ledGreen, cfg.ledBlue);
    updateLedColorButton();

    ui->chbox_anglesnap->setChecked(cfg.angleSnap);
    ui->chbox_rippleCTRL->setChecked(cfg.rippleControl);

    ui->sldr_sleeptime->setValue(cfg.sleepTimeMin);
    ui->lbl_sleepTimerValue->setText(QStringLiteral("Sleep: %1 min").arg(cfg.sleepTimeMin));

    ui->sldr_deepSleepTime->setValue(cfg.deepSleepTimeMin);
    ui->lbl_deepsleeptimeValue->setText(QStringLiteral("Deep Sleep: %1 min").arg(cfg.deepSleepTimeMin));

    ui->sld_keyresptime->setValue(cfg.keyResponseTimeMs);
    ui->lbl_kreptimeValueDisplay->setText(QStringLiteral("%1 ms").arg(cfg.keyResponseTimeMs));

    m_isLoadingSettings = false;
    updateInfoLabels();
}

void atsx11::on_btn_ledColor_clicked()
{
    const QColor chosen = QColorDialog::getColor(m_ledColor, this, tr("Select LED Color"));
    if (chosen.isValid()) {
        m_ledColor = chosen;
        updateLedColorButton();
        onUserSettingChanged(true);
    }
}

void atsx11::updateLedColorButton()
{
    const auto mode = static_cast<attackshark::ColorMode>(ui->cbox_colormodes->currentIndex());
    const bool supportsColor = (mode == attackshark::ColorMode::Static || mode == attackshark::ColorMode::Breathing);
    ui->btn_ledColor->setEnabled(supportsColor);

    if (supportsColor) {
        const QString hex = m_ledColor.name().toUpper();
        const double luminance = (0.299 * m_ledColor.red() + 0.587 * m_ledColor.green() + 0.114 * m_ledColor.blue()) / 255.0;
        const QString textColor = (luminance > 0.5) ? QStringLiteral("#000000") : QStringLiteral("#FFFFFF");
        ui->btn_ledColor->setStyleSheet(
            QStringLiteral("QPushButton { background-color: %1; color: %2; font-weight: bold; border: 1px solid #555; border-radius: 4px; padding: 4px; }")
                .arg(hex, textColor));
        ui->btn_ledColor->setText(hex);
        ui->btn_ledColor->setToolTip(tr("Current color: %1. Click to change.").arg(hex));
    } else if (mode == attackshark::ColorMode::StaticDpi || mode == attackshark::ColorMode::BreathingDpi) {
        ui->btn_ledColor->setStyleSheet(QString());
        ui->btn_ledColor->setText(tr("DPI Stage Color"));
        ui->btn_ledColor->setToolTip(tr("Color is automatically determined by the active DPI stage."));
    } else {
        ui->btn_ledColor->setStyleSheet(QString());
        ui->btn_ledColor->setText(tr("N/A (%1)").arg(ui->cbox_colormodes->currentText()));
        ui->btn_ledColor->setToolTip(tr("Color selection is available only in Static and Breathing modes."));
    }
}

void atsx11::updateInfoLabels()
{
    const attackshark::MouseConfig cfg = collectUiConfig();
    ui->lbl_activeDpiValue->setText(
        QStringLiteral("%1 DPI (S%2)")
            .arg(cfg.activeDpiValue())
            .arg(cfg.activeDpiStage + 1));
    ui->lbl_PLRValue->setText(ui->cbox_pollingrate->currentText());
    ui->lbl_infoLEDValue->setText(ui->cbox_colormodes->currentText());
    ui->info_ripplectrlValue->setText(
        QStringLiteral("AS: %1 | RC: %2")
            .arg(cfg.angleSnap ? QStringLiteral("On") : QStringLiteral("Off"),
                 cfg.rippleControl ? QStringLiteral("On") : QStringLiteral("Off")));
}

void atsx11::setPermissionDeniedStatus(const QString &hidrawPath)
{
    m_lastPermissionDeniedPath = hidrawPath;
    ui->btn_apply->setEnabled(false);
    ui->pbar_batteryinfo->setEnabled(false);
    ui->lbl_isCharging->setEnabled(false);
    ui->lbl_isCharging->setVisible(false);
    ui->lbl_debug->setText(
        QStringLiteral("<span style='color:#ff6b6b;'>Permission denied (%1) — "
                       "<a href='udev' style='color:#74c0fc;'>Install udev rules</a></span>")
            .arg(hidrawPath));
}

void atsx11::showUdevPermissionHint(const QString &hidrawPath)
{
    m_permissionHintShown = true;
    const QString target = hidrawPath.isEmpty() ? QStringLiteral("/dev/hidraw*") : hidrawPath;
    const QString command = QString::fromLatin1(kUdevInstallCommand);

    QMessageBox box(this);
    box.setIcon(QMessageBox::Warning);
    box.setWindowTitle(QStringLiteral("udev Rules Required"));
    box.setTextFormat(Qt::RichText);
    box.setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    box.setText(
        QStringLiteral("<p>Cannot access <b>%1</b> (permission denied).</p>"
                       "<p>Run this one-time command in a terminal to install the udev rules, "
                       "then reconnect your mouse or receiver if needed:</p>"
                       "<pre>%2</pre>")
            .arg(target.toHtmlEscaped(), command.toHtmlEscaped()));

    QPushButton *copyButton = box.addButton(QStringLiteral("Copy Command"), QMessageBox::ActionRole);
    box.addButton(QMessageBox::Ok);
    box.exec();

    if (box.clickedButton() == copyButton) {
        if (QClipboard *clipboard = QApplication::clipboard())
            clipboard->setText(command);
    }
}

void atsx11::onDevicePermissionDenied(const QString &hidrawPath)
{
    setPermissionDeniedStatus(hidrawPath);
    if (!m_permissionHintShown && isVisible()) {
        showUdevPermissionHint(hidrawPath);
    }
}

void atsx11::connectToDevice(const QString &devicePath, bool promptOnPermissionDenied)
{
    if (!m_device.openDevice(devicePath)) {
        if (m_device.isPermissionDenied()) {
            const QString failedPath = m_device.lastFailedHidrawPath().isEmpty()
                ? devicePath
                : m_device.lastFailedHidrawPath();
            setPermissionDeniedStatus(failedPath);
            if (promptOnPermissionDenied) {
                showUdevPermissionHint(failedPath);
            } else if (!m_permissionHintShown) {
                QTimer::singleShot(0, this, [this, failedPath]() {
                    if (isVisible() && !m_permissionHintShown && m_device.isPermissionDenied())
                        showUdevPermissionHint(failedPath);
                });
            }
            return;
        }

        ui->btn_apply->setEnabled(false);
        ui->pbar_batteryinfo->setEnabled(false);
        ui->lbl_isCharging->setEnabled(false);
        ui->lbl_isCharging->setVisible(false);
        ui->lbl_debug->setText(
            QStringLiteral("<span style='color:#ff6b6b;'>Device not found or permission denied (%1)</span>")
                .arg(devicePath));
        return;
    }

    m_lastPermissionDeniedPath.clear();
    ui->btn_apply->setEnabled(true);
    ui->pbar_batteryinfo->setEnabled(true);

    const attackshark::BatteryStatus initial = m_device.pollBatteryOnce(300);
    if (initial.isValid()) {
        onBatteryStatusUpdated(initial);
    }
}

void atsx11::onConnectionModeChanged(bool isWired, const QString &hidrawPath)
{
    ui->btn_apply->setEnabled(true);
    ui->pbar_batteryinfo->setEnabled(true);

    if (isWired) {
        ui->lbl_debug->setText(
            QStringLiteral("<span style='color:#51cf66;'>Connected via USB Cable (Charging) — %1</span>")
                .arg(hidrawPath));
    } else {
        ui->lbl_debug->setText(
            QStringLiteral("Connected via 2.4G Wireless — %1").arg(hidrawPath));
    }
}

void atsx11::updateModelUi()
{
    const attackshark::MouseModel model = m_device.effectiveModel();
    const QString modelName = attackshark::mouseModelDisplayName(model);
    const QString imageRes = (model == attackshark::MouseModel::X6)
        ? QStringLiteral(":/images/assets/mouse-x6.png")
        : QStringLiteral(":/images/assets/mouse-2.png");

    QPixmap pixmap(imageRes);
    if (!pixmap.isNull()) {
        pixmap = pixmap.scaled(ui->lbl_image->maximumSize(),
                               Qt::KeepAspectRatio,
                               Qt::SmoothTransformation);
        ui->lbl_image->setPixmap(pixmap);
    }

    setWindowTitle(QStringLiteral("%1 \u2014 Configuration Suite").arg(modelName));
    ui->grp_deviceOverview->setTitle(QStringLiteral("%1 \u2014 Telemetry").arg(modelName));
    if (m_trayIcon)
        m_trayIcon->setToolTip(modelName);

    updateLightingUi();
}

void atsx11::updateLightingUi()
{
    const attackshark::MouseModel model = m_device.effectiveModel();
    auto *view = qobject_cast<QListView *>(ui->cbox_colormodes->view());
    auto *items = qobject_cast<QStandardItemModel *>(ui->cbox_colormodes->model());

    for (int i = 0; i < ui->cbox_colormodes->count(); ++i) {
        const bool supported = attackshark::isColorModeSupported(model, static_cast<attackshark::ColorMode>(i));
        if (view)
            view->setRowHidden(i, !supported);
        if (items)
            items->item(i)->setEnabled(supported);
    }

    const auto mode = static_cast<attackshark::ColorMode>(ui->cbox_colormodes->currentIndex());
    if (!attackshark::isColorModeSupported(model, mode)) {
        const QSignalBlocker blocker(ui->cbox_colormodes);
        ui->cbox_colormodes->setCurrentIndex(static_cast<int>(attackshark::ColorMode::StaticDpi));
    }

    const bool hasRgb = attackshark::modelHasRgbStrip(model);
    ui->lbl_ledColor->setVisible(hasRgb);
    ui->btn_ledColor->setVisible(hasRgb);

    updateLedColorButton();
    updateInfoLabels();
}

void atsx11::onMouseModelDetected(attackshark::MouseModel model)
{
    QSettings qSettings(kSettingsOrg, kSettingsApp);
    qSettings.setValue(QStringLiteral("lastDetectedModel"), static_cast<int>(model));
    updateModelUi();
}

void atsx11::onSettingsModelChanged()
{
    const QSettings qSettings(kSettingsOrg, kSettingsApp);
    const int modelIdx = std::clamp(qSettings.value(QStringLiteral("mouseModelOverride"), 0).toInt(), 0, attackshark::kMaxMouseModelIndex);
    m_device.setModelOverride(static_cast<attackshark::MouseModel>(modelIdx));
    updateModelUi();

    if (m_device.isConnected()) {
        onUserSettingChanged(true);
    }
}

void atsx11::loadSettings()
{
    QSettings qSettings(kSettingsOrg, kSettingsApp);

    const int overrideIdx = std::clamp(qSettings.value(QStringLiteral("mouseModelOverride"), 0).toInt(), 0, attackshark::kMaxMouseModelIndex);
    m_device.setModelOverride(static_cast<attackshark::MouseModel>(overrideIdx));

    const int lastModelIdx = std::clamp(qSettings.value(QStringLiteral("lastDetectedModel"), 0).toInt(), 0, attackshark::kMaxMouseModelIndex);
    m_device.setFallbackModel(static_cast<attackshark::MouseModel>(lastModelIdx));

    applyConfigToUi(attackshark::profiles::readConfig(qSettings));
    updateModelUi();

    QString devPath = qSettings.value(QStringLiteral("devicePath")).toString();
    const QString resolved = attackshark::AttackSharkDevice::resolveConfigHidrawPath(devPath);
    if (!resolved.isEmpty()) {
        devPath = resolved;
    } else {
        devPath = attackshark::AttackSharkDevice::findDefaultDevicePath();
    }

    if (!devPath.isEmpty()) {
        qSettings.setValue(QStringLiteral("devicePath"), devPath);
        connectToDevice(devPath);
    } else {
        ui->lbl_debug->setText(QStringLiteral("No Attack Shark mouse detected. Click 'Device & Profiles' to select."));
    }
}

void atsx11::saveSettings()
{
    QSettings qSettings(kSettingsOrg, kSettingsApp);
    attackshark::profiles::writeConfig(qSettings, collectUiConfig());
    qSettings.sync();
}

void atsx11::on_btn_apply_clicked()
{
    if (!m_device.isConnected()) {
        QMessageBox::warning(this, QStringLiteral("Error"),
            QStringLiteral("No device connected. Open 'Device & Profiles' to select your mouse."));
        return;
    }

    const attackshark::MouseConfig cfg = collectUiConfig();
    ui->btn_apply->setEnabled(false);
    ui->lbl_debug->setText(QStringLiteral("Flashing configuration to mouse\u2026"));
    QCoreApplication::processEvents();

    QString errMsg;
    const bool ok = m_device.applyConfiguration(cfg, &errMsg);
    ui->btn_apply->setEnabled(true);

    if (!ok) {
        ui->lbl_debug->setText(
            QStringLiteral("<span style='color:#ff6b6b;'>Error: %1</span>").arg(errMsg));
        QMessageBox::warning(this, QStringLiteral("Configuration Error"),
            QStringLiteral("Failed to apply settings to %1:\n%2")
                .arg(m_device.currentHidrawPath(), errMsg));
        return;
    }

    saveSettings();
    updateInfoLabels();
    ui->lbl_debug->setText(
        QStringLiteral("<span style='color:#51cf66;'>Settings flashed to %1 (Active: %2 DPI)</span>")
            .arg(m_device.currentHidrawPath())
            .arg(cfg.activeDpiValue()));
}

void atsx11::sendLowBatteryNotification(int percentage)
{
    const bool isCritical = percentage <= kCriticalBatteryThreshold;
    const QString title = QStringLiteral("Mouse battery at %1%").arg(percentage);
    const QString body = isCritical ? QStringLiteral("Critical! Plug in the USB cable now.")
                                    : QStringLiteral("Plug in the USB cable to charge.");
    const int timeoutMs = isCritical ? 0 : kLowBatteryTimeoutMs;

    QDBusInterface notifications(QStringLiteral("org.freedesktop.Notifications"),
                                 QStringLiteral("/org/freedesktop/Notifications"),
                                 QStringLiteral("org.freedesktop.Notifications"),
                                 QDBusConnection::sessionBus());
    if (notifications.isValid()) {
        const QDBusReply<uint> reply = notifications.call(
            QStringLiteral("Notify"), QStringLiteral("Attack Shark X11"), 0u,
            QStringLiteral("input-mouse"), title, body,
            QStringList(), QVariantMap { { QStringLiteral("urgency"), QVariant::fromValue<uchar>(isCritical ? 2 : 1) } }, timeoutMs);
        if (reply.isValid())
            return;
    }

    if (m_trayIcon && m_trayIcon->isVisible())
        m_trayIcon->showMessage(title, body, QSystemTrayIcon::Warning);
    else
        QMessageBox::warning(this, title, body);
}

void atsx11::onBatteryStatusUpdated(const attackshark::BatteryStatus &status)
{
    int alertLevel = kNoBatteryAlert;
    if (!status.isCharging && status.percentage >= 0) {
        if (status.percentage <= kCriticalBatteryThreshold)
            alertLevel = kCriticalBatteryThreshold;
        else if (status.percentage <= kLowBatteryThreshold)
            alertLevel = kLowBatteryThreshold;
    }
    if (alertLevel < m_lastBatteryAlertLevel)
        sendLowBatteryNotification(status.percentage);
    if (status.isCharging || status.percentage > kLowBatteryThreshold || alertLevel < m_lastBatteryAlertLevel)
        m_lastBatteryAlertLevel = alertLevel;

    if (status.isCharging) {
        ui->lbl_isCharging->setEnabled(true);
        ui->lbl_isCharging->setVisible(true);
        ui->lbl_isCharging->setPixmap(QPixmap(QStringLiteral(":/images/assets/lightning.png")));
    } else {
        ui->lbl_isCharging->setEnabled(false);
        ui->lbl_isCharging->setVisible(false);
        ui->lbl_isCharging->setPixmap(QPixmap());
    }

    if (status.percentage >= 0 && status.percentage <= 100) {
        ui->pbar_batteryinfo->setValue(status.percentage);
        if (status.isCharging) {
            ui->pbar_batteryinfo->setFormat(QStringLiteral("%p% (Charging)"));
            ui->lbl_debug->setText(
                QStringLiteral("<span style='color:#51cf66;'>Connected (%1) — Charging (%2%)</span>")
                    .arg(m_device.currentHidrawPath())
                    .arg(status.percentage));
        } else {
            ui->pbar_batteryinfo->setFormat(QStringLiteral("%p%"));
            ui->lbl_debug->setText(
                QStringLiteral("Connected (%1) — Battery: %2%")
                    .arg(m_device.currentHidrawPath())
                    .arg(status.percentage));
        }
    } else if (status.isCharging) {
        ui->pbar_batteryinfo->setValue(100);
        ui->pbar_batteryinfo->setFormat(QStringLiteral("Charging (USB)"));
        ui->lbl_debug->setText(
            QStringLiteral("<span style='color:#51cf66;'>Connected (%1) — Charging via USB</span>")
                .arg(m_device.currentHidrawPath()));
    } else {
        ui->pbar_batteryinfo->setValue(0);
        ui->pbar_batteryinfo->setFormat(QStringLiteral("Waiting\u2026"));
    }
}

void atsx11::onDeviceDisconnected()
{
    ui->btn_apply->setEnabled(false);
    ui->pbar_batteryinfo->setEnabled(false);
    ui->pbar_batteryinfo->setFormat(QStringLiteral("Disconnected"));
    ui->lbl_isCharging->setEnabled(false);
    ui->lbl_isCharging->setVisible(false);
    ui->lbl_debug->setText(QStringLiteral("<span style='color:#ffa94d;'>Device disconnected</span>"));
}

void atsx11::on_sld_keyresptime_valueChanged(int value)
{
    if (value % 2 != 0) {
        value += 1;
        ui->sld_keyresptime->blockSignals(true);
        ui->sld_keyresptime->setValue(value);
        ui->sld_keyresptime->blockSignals(false);
    }
    ui->lbl_kreptimeValueDisplay->setText(QStringLiteral("%1 ms").arg(value));
    onUserSettingChanged(false);
}

void atsx11::on_sldr_sleeptime_valueChanged(int value)
{
    ui->lbl_sleepTimerValue->setText(QStringLiteral("Sleep: %1 min").arg(value));
    onUserSettingChanged(false);
}

void atsx11::on_sldr_deepSleepTime_valueChanged(int value)
{
    ui->lbl_deepsleeptimeValue->setText(QStringLiteral("Deep Sleep: %1 min").arg(value));
    onUserSettingChanged(false);
}

void atsx11::on_btn_settings_clicked()
{
    if (!m_settingsDialog) {
        m_settingsDialog = new settings(this);
        connect(m_settingsDialog, &settings::deviceSelected,
                this, &atsx11::onSettingsDeviceSelected);
        connect(m_settingsDialog, &settings::minimizeToTrayChanged,
                this, &atsx11::updateTrayVisibility);
        connect(m_settingsDialog, &settings::modelOverrideChanged,
                this, &atsx11::onSettingsModelChanged);
        connect(m_settingsDialog, &settings::profileApplied,
                this, &atsx11::reloadSettingsUi);
    }
    m_settingsDialog->show();
    m_settingsDialog->raise();
    m_settingsDialog->activateWindow();
}

void atsx11::onSettingsDeviceSelected(const QString &devicePath)
{
    connectToDevice(devicePath, true);
}

void atsx11::reloadSettingsUi(const QString &profileName)
{
    loadSettings();
    if (!m_device.isConnected()) {
        QMessageBox::warning(m_settingsDialog, QStringLiteral("No valid mouse selected"),
            QStringLiteral("Mouse not selected or connected."));
        return;
    }

    performAutoApply();
    QMessageBox::information(m_settingsDialog, QStringLiteral("Success"),
        QStringLiteral("Profile \"%1\" applied to %2.").arg(profileName, m_device.currentHidrawPath()));
}
