#include "MainWindow.h"

#include <algorithm>
#include <cmath>

#include <QCloseEvent>
#include <QFileDialog>
#include <QGuiApplication>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QSettings>
#include <QTimer>

#if defined(ANALOGVU_HAS_LIBZIP) && (ANALOGVU_HAS_LIBZIP == 1)
#include "SkinImporter.h"
#endif
#include "SkinPickerDialog.h"
#include "StereoVUMeterWidget.h"
#include "VuMeterModel.h"
#include "version.h"

namespace {

QSettings appSettings() {
    return QSettings(QStringLiteral("AnalogVUMeterQt"), QStringLiteral("AnalogVUMeterQt"));
}

bool isValidStyleValue(int v) {
    return v >= static_cast<int>(VUMeterStyle::Original) && v <= static_cast<int>(VUMeterStyle::Skin);
}

// CLI --device-name stays authoritative; otherwise restore the last
// menu-selected source so a non-default mic survives restarts.
AudioCapture::Options effectiveAudioOptions(AudioCapture::Options options) {
    if (options.deviceName.isEmpty()) {
        const QString saved = appSettings().value(QStringLiteral("audioSource")).toString();
        if (!saved.isEmpty()) {
            options.deviceName = saved;
            options.deviceType = saved.endsWith(QLatin1String(".monitor")) ? 0 : 1;
        }
    }

    // Referência dBFS persiste entre execuções (CLI continua autoritativo
    // quando explicitamente setado — referenceDbfsOverride é true). Sem
    // escolha salva, mantém override=false para o DSP usar o default por tipo
    // de dispositivo (-14 dBFS sistema, -0 dBFS microfone).
    if (!options.referenceDbfsOverride) {
        const QSettings settings = appSettings();
        const QString key = QStringLiteral("audio/referenceDbfs");
        if (settings.contains(key)) {
            bool ok = false;
            const int savedRef = settings.value(key).toInt(&ok);
            if (ok && savedRef >= -60 && savedRef <= 24) {
                options.referenceDbfs = savedRef;
                options.referenceDbfsOverride = true;
            }
        }
    }
    return options;
}

// The DSP clamps the needle to the active skin's scale limits
// (skin.ini MinLevel/MaxLevel) instead of the fixed built-in range.
// Pass nullptr when no skin is active to restore the defaults.
void applyVuRange(AudioCapture& audio, const VUSkinPackage* package) {
    if (!package) {
        audio.setVuRange(AudioCapture::kDefaultMinVu, AudioCapture::kDefaultMaxVu);
        return;
    }
    const VUMeterCalibration& calib = package->single.calib;
    audio.setVuRange(static_cast<float>(calib.minLevel), static_cast<float>(calib.maxLevel));
}

} // namespace

MainWindow::MainWindow(const AudioCapture::Options& options, QWidget* parent)
    : QMainWindow(parent), audio_(effectiveAudioOptions(options)) {
    setWindowTitle("Analog VU Meter");

    meter_ = new StereoVUMeterWidget(this);
    setCentralWidget(meter_);

    resize(820, 340);

    // Create the menu bar
    createMenuBar();
    restoreAppearanceSettings();
    aspectLockActive_ = true;
    enforceAspectRatio();

    // Audio failures used to be silent: errorOccurred was emitted but never
    // connected. Show them; dedup because a failed switchDevice already
    // warns through its return path while the async signal fires too.
    connect(&audio_, &AudioCapture::errorOccurred, this, [this](const QString& message) {
        if (message == lastErrorMessage_ && errorDialogTimer_.isValid() && errorDialogTimer_.elapsed() < 2000) {
            return;
        }
        lastErrorMessage_ = message;
        errorDialogTimer_.start();
        QMessageBox::warning(this, tr("Audio capture error"), message);
    });

    connect(&audio_, &AudioCapture::deviceSwitchFinished, this,
            [this](const QString& deviceUID, bool ok, const QString& error) {
                if (ok) {
                    appSettings().setValue(QStringLiteral("audioSource"), deviceUID);
                    return;
                }
                if (!error.isEmpty() && error != lastErrorMessage_) {
                    lastErrorMessage_ = error;
                    errorDialogTimer_.start();
                    QMessageBox::warning(this,
                                         tr("Device Switch Failed"),
                                         tr("Failed to switch device.\n\nError: %1").arg(error));
                }
                QTimer::singleShot(0, this, &MainWindow::refreshDeviceMenu);
            });

    QString err;
    if (!audio_.start(&err)) {
        // Show warning but continue - widget should still appear
        QMessageBox::warning(
            this,
            "Audio capture error",
            QString("Audio initialization failed: %1\n\nThe VU meter will be displayed but won't show audio levels.")
                .arg(err));
    }
    auto* timer = new QTimer(this);
    timer->setTimerType(Qt::PreciseTimer);
    timer->setInterval(16);
    renderClock_.start();
    lastRenderNs_ = renderClock_.nsecsElapsed();
    connect(timer, &QTimer::timeout, this, &MainWindow::updateMeterAnimation);
    timer->start();

    geomSaveTimer_ = new QTimer(this);
    geomSaveTimer_->setSingleShot(true);
    geomSaveTimer_->setInterval(300);
    connect(geomSaveTimer_, &QTimer::timeout, this, [this]() { saveWindowGeometry(); });
}

MainWindow::~MainWindow() { audio_.stop(); }

void MainWindow::updateMeterAnimation() {
    const qint64 nowNs = renderClock_.nsecsElapsed();
    float dt = static_cast<float>(nowNs - lastRenderNs_) / 1.0e9f;
    lastRenderNs_ = nowNs;
    // Mesma guarda de stall do DSP; ticks normais (~17 ms) não são cortados.
    dt = std::min(std::max(dt, 0.000001f), 0.250f);

    const float targetL = audio_.targetLeftVuDb();
    const float targetR = audio_.targetRightVuDb();
    const float minVu = audio_.minVu();
    const float maxVu = audio_.maxVu();

    // The movement is linear in normalized coil current; the skin's printed
    // scale table stays the final VU-to-angle reticle.
    const float targetDeflectionL =
        static_cast<float>(VuMeterModel::normalizedCurrentForLevelDb(targetL));
    const float targetDeflectionR =
        static_cast<float>(VuMeterModel::normalizedCurrentForLevelDb(targetR));

    float deflectionL = 0.0f;
    float deflectionR = 0.0f;
    if (audio_.consumeVuReset()) {
        deflectionL = targetDeflectionL;
        deflectionR = targetDeflectionR;
        ballisticsL_.reset(deflectionL);
        ballisticsR_.reset(deflectionR);
    } else {
        deflectionL = ballisticsL_.process(targetDeflectionL, dt);
        deflectionR = ballisticsR_.process(targetDeflectionR, dt);
    }

    const float vuL = std::clamp(
        static_cast<float>(VuMeterModel::levelDbFromNormalizedCurrent(deflectionL)), minVu, maxVu);
    const float vuR = std::clamp(
        static_cast<float>(VuMeterModel::levelDbFromNormalizedCurrent(deflectionR)), minVu, maxVu);
    meter_->setLevels(vuL, vuR);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (geomSaveTimer_) {
        geomSaveTimer_->stop();
    }
    // Hyprland kill (super+Q) delivers close during surface teardown:
    // size reads back clamped and state as maximized.
    // Never persist physically-impossible states over last good geometry.
    const bool teardownArtifact = isMinimized() || (isMaximized() && size() == minimumSize());
    if (!teardownArtifact) {
        saveWindowGeometry();
    }
    saveAppearanceSettings();
    audio_.stop();
    QMainWindow::closeEvent(event);
}

int MainWindow::menuBarHeight() const {
    const QMenuBar* bar = menuBar();
    if (!bar || bar->isHidden()) {
        return 0;
    }
    return bar->height() > 0 ? bar->height() : bar->sizeHint().height();
}

QSize MainWindow::lockedSizeForWidth(int windowWidth) const {
    const int width = std::max(1, windowWidth);
    const int menuH = menuBarHeight();
    const int centralH = std::max(1, static_cast<int>(std::ceil(meter_->preferredHeightForWidth(width))));
    return QSize(width, centralH + menuH);
}

QSize MainWindow::lockedSizeForHeight(int windowHeight) const {
    const int height = std::max(1, windowHeight);
    const int menuH = menuBarHeight();
    const qreal centralH = std::max<qreal>(1.0, height - menuH);
    const int width = std::max(1, static_cast<int>(std::ceil(meter_->preferredWidthForHeight(centralH))));
    return QSize(width, height);
}

qreal MainWindow::sizeChangeCost(const QSize& a, const QSize& b) const {
    const qreal bw = std::max(1, b.width());
    const qreal bh = std::max(1, b.height());
    return std::abs(a.width() - b.width()) / bw + std::abs(a.height() - b.height()) / bh;
}

bool MainWindow::aspectLockAllowed() const {
    return aspectLockActive_ && !aspectResizeGuard_ && !isMaximized() && !isFullScreen() && !isMinimized();
}

bool MainWindow::shouldKeepWidthOnResize(const QSize& oldSize, const QSize& newSize) const {
    if (!oldSize.isValid() || oldSize.width() <= 0 || oldSize.height() <= 0) {
        return true;
    }
    const qreal relW = std::abs(newSize.width() - oldSize.width()) / qreal(oldSize.width());
    const qreal relH = std::abs(newSize.height() - oldSize.height()) / qreal(oldSize.height());
    return relW >= relH;
}

void MainWindow::enforceAspectRatio() {
    if (!aspectLockAllowed()) {
        return;
    }
    const QSize byWidth = lockedSizeForWidth(width());
    const QSize byHeight = lockedSizeForHeight(height());
    const QSize target =
        sizeChangeCost(byWidth, size()) <= sizeChangeCost(byHeight, size()) ? byWidth : byHeight;
    if (target == size()) {
        return;
    }
    aspectResizeGuard_ = true;
    resize(target);
    aspectResizeGuard_ = false;
}

void MainWindow::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    if (aspectLockAllowed()) {
        const QSize newSize = event->size();
        const QSize target = shouldKeepWidthOnResize(event->oldSize(), newSize)
                                 ? lockedSizeForWidth(newSize.width())
                                 : lockedSizeForHeight(newSize.height());
        if (target != newSize) {
            aspectResizeGuard_ = true;
            resize(target);
            aspectResizeGuard_ = false;
        }
    }
    // Debounced (not immediate): kills via terminal (Ctrl+C) never fire
    // closeEvent, and open/close animations emit transient sizes.
    // QSettings buffers in memory, flush cost is negligible.
    if (isVisible() && geomSaveTimer_) {
        geomSaveTimer_->start();
    }
}

void MainWindow::moveEvent(QMoveEvent* event) {
    QMainWindow::moveEvent(event);
    if (isVisible() && geomSaveTimer_) {
        geomSaveTimer_->start();
    }
}

void MainWindow::createMenuBar() {
    QMenuBar* menuBar = this->menuBar();

    // Audio menu
    audioMenu_ = menuBar->addMenu(tr("&Audio"));

    // Input Device submenu
    deviceMenu_ = audioMenu_->addMenu(tr("&Input Device"));

    // Create action group for exclusive device selection
    deviceActionGroup_ = new QActionGroup(this);
    deviceActionGroup_->setExclusive(true);
    connect(deviceActionGroup_, &QActionGroup::triggered, this, &MainWindow::onDeviceSelected);

    // Populate the device menu
    populateDeviceMenu();

    // dBFS Reference submenu
    referenceMenu_ = audioMenu_->addMenu(tr("d&BFS Reference"));

    // Create action group for exclusive reference selection
    referenceActionGroup_ = new QActionGroup(this);
    referenceActionGroup_->setExclusive(true);
    connect(referenceActionGroup_, &QActionGroup::triggered, this, &MainWindow::onReferenceSelected);

    // Populate the reference menu
    populateReferenceMenu();

    // Add separator and refresh action
    audioMenu_->addSeparator();
    QAction* refreshAction = audioMenu_->addAction(tr("&Refresh Devices"));
    connect(refreshAction, &QAction::triggered, this, &MainWindow::refreshDeviceMenu);

    // Style menu
    styleMenu_ = menuBar->addMenu(tr("&Style"));

    vectorStyleMenu_ = styleMenu_->addMenu(tr("&Vector"));
    styleMenu_->addSeparator();

    // Skins open a Spotlight-style picker dialog: 70+ skins do not fit
    // a readable QMenu, and Import belongs next to the picker.
    QAction* skinPickerAction = styleMenu_->addAction(tr("&Skin..."));
    connect(skinPickerAction, &QAction::triggered, this, &MainWindow::openSkinPicker);

    QAction* importSkinAction = styleMenu_->addAction(tr("Import Skin..."));
    connect(importSkinAction, &QAction::triggered, this, &MainWindow::importSkin);
#if !defined(ANALOGVU_HAS_LIBZIP) || (ANALOGVU_HAS_LIBZIP == 0)
    importSkinAction->setEnabled(false);
#endif

    vectorStyleActionGroup_ = new QActionGroup(this);
    vectorStyleActionGroup_->setExclusive(true);
    connect(vectorStyleActionGroup_, &QActionGroup::triggered, this, &MainWindow::onVectorStyleSelected);

    skinManager_.scan();
    populateStyleMenu();

    // About action - Qt automatically moves this to the app menu on macOS
    QAction* aboutAction = new QAction(tr("About Analog VU Meter"), this);
    aboutAction->setMenuRole(QAction::AboutRole);
    connect(aboutAction, &QAction::triggered, this, &MainWindow::showAbout);
    audioMenu_->addAction(aboutAction);
}

void MainWindow::showAbout() {
    QMessageBox::about(this,
                       tr("About Analog VU Meter"),
                       tr("<h3>Analog VU Meter</h3>"
                          "<p><b>Version %1</b></p>"
                          "<p>A real‑time audio level meter with classic analog styling, "
                          "developed with community contributions.</p>"
                          "<p>© 2026 Paul Hentschel — MIT License<br>"
                          "Notable contributor: jansenkarl</p>")
                           .arg(APP_VERSION));
}

void MainWindow::populateDeviceMenu() {
    // Clear existing actions from device menu
    deviceMenu_->clear();

    // Remove old actions from action group
    for (QAction* action : deviceActionGroup_->actions()) {
        deviceActionGroup_->removeAction(action);
    }

    // Get list of input devices
    QList<AudioCapture::DeviceInfo> devices = AudioCapture::enumerateInputDevices();

    QString currentUID = audio_.currentDeviceUID();

    for (const AudioCapture::DeviceInfo& device : devices) {
        QString displayName = device.name;
        if (device.isDefault) {
            displayName += tr(" (Default)");
        }

        QAction* action = deviceMenu_->addAction(displayName);
        action->setCheckable(true);
        action->setData(device.uid); // Store UID in action data
        deviceActionGroup_->addAction(action);

        // Check if this is the currently selected device
        if (device.uid == currentUID) {
            action->setChecked(true);
        }
    }

    // If no device is checked (e.g., using default), check the default one
    if (!deviceActionGroup_->checkedAction()) {
        for (QAction* action : deviceActionGroup_->actions()) {
            // Find and check the default device
            for (const AudioCapture::DeviceInfo& device : devices) {
                if (device.uid == action->data().toString() && device.isDefault) {
                    action->setChecked(true);
                    break;
                }
            }
        }
    }
}

void MainWindow::populateReferenceMenu() {
    // dBFS reference values: +6 to -20 in 2 dB steps
    const int referenceValues[] = {6, 4, 2, 0, -2, -4, -6, -8, -10, -12, -14, -16, -18, -20};

    double currentRef = audio_.referenceDbfs();

    for (int value : referenceValues) {
        QString displayName = QString("%1 dB").arg(value);

        QAction* action = referenceMenu_->addAction(displayName);
        action->setCheckable(true);
        action->setData(value); // Store the dB value
        referenceActionGroup_->addAction(action);

        // Check if this is the current reference value
        // Use a small epsilon for floating point comparison
        if (qAbs(static_cast<double>(value) - currentRef) < 0.5) {
            action->setChecked(true);
        }
    }

    // If nothing is checked, default to -14 dB (system output default)
    if (!referenceActionGroup_->checkedAction()) {
        for (QAction* action : referenceActionGroup_->actions()) {
            if (action->data().toInt() == -14) {
                action->setChecked(true);
                break;
            }
        }
    }
}

void MainWindow::onDeviceSelected(QAction* action) {
    QString deviceUID = action->data().toString();

    if (deviceUID.isEmpty()) {
        return;
    }

    // Don't switch if it's already the current device
    if (deviceUID == audio_.currentDeviceUID()) {
        return;
    }

    const QString requestedText = action->text();
    QString err;
    if (!audio_.switchDevice(deviceUID, &err)) {
        // Register this message so the queued errorOccurred signal for the
        // same failure does not pop a second dialog.
        lastErrorMessage_ = err;
        errorDialogTimer_.start();
        QMessageBox::warning(this,
                             tr("Device Switch Failed"),
                             tr("Failed to switch to device: %1\n\nError: %2").arg(requestedText).arg(err));

        // Refresh menu to restore correct selection. Deferred: clearing the
        // menu destroys the QAction that is still on the triggered() stack.
        QTimer::singleShot(0, this, &MainWindow::refreshDeviceMenu);
    } else if (audio_.currentDeviceUID() == deviceUID) {
        // Synchronous backends (macOS) already finished the switch here.
        appSettings().setValue(QStringLiteral("audioSource"), deviceUID);
    }
    // Linux finishes asynchronously and persists on deviceSwitchFinished().
}

void MainWindow::onReferenceSelected(QAction* action) {
    const int referenceDb = action->data().toInt();
    audio_.setReferenceDbfs(static_cast<double>(referenceDb));
    appSettings().setValue(QStringLiteral("audio/referenceDbfs"), referenceDb);
}

void MainWindow::refreshDeviceMenu() { populateDeviceMenu(); }

void MainWindow::populateStyleMenu() {
    if (!styleMenu_ || !vectorStyleMenu_)
        return;

    for (QAction* a : vectorStyleActionGroup_->actions()) {
        vectorStyleActionGroup_->removeAction(a);
    }

    vectorStyleMenu_->clear();

    struct VectorStyleInfo {
        QString name;
        VUMeterStyle style;
    };

    const VectorStyleInfo vectorStyles[] = {
        {tr("Classic"), VUMeterStyle::Original},
        {tr("Sony"), VUMeterStyle::Sony},
        {tr("Vintage"), VUMeterStyle::Vintage},
        {tr("Modern"), VUMeterStyle::Modern},
        {tr("Black"), VUMeterStyle::Black},
    };

    const VUMeterStyle currentStyle = meter_->style();
    const bool inSkinMode = (currentStyle == VUMeterStyle::Skin);

    for (const VectorStyleInfo& info : vectorStyles) {
        QAction* action = vectorStyleMenu_->addAction(info.name);
        action->setCheckable(true);
        action->setData(static_cast<int>(info.style));
        vectorStyleActionGroup_->addAction(action);
        if (!inSkinMode && info.style == currentStyle) {
            action->setChecked(true);
        }
    }
}

void MainWindow::openSkinPicker() {
    SkinPickerDialog dlg(skinManager_.activeSkinId(), skinManager_.availableSkins(), this);
    if (dlg.exec() != QDialog::Accepted)
        return;
    applySkinSelection(dlg.selectedSkinId());
}

void MainWindow::applySkinSelection(const QString& skinId) {
    if (skinId.isEmpty())
        return;

    if (vectorStyleActionGroup_->checkedAction())
        vectorStyleActionGroup_->checkedAction()->setChecked(false);

    if (skinId == QStringLiteral("__default__")) {
        skinManager_.clearActiveSkin();
        meter_->clearSkin();
        meter_->setStyle(VUMeterStyle::Skin);
        applyVuRange(audio_, nullptr);
        enforceAspectRatio();
        saveAppearanceSettings();
        return;
    }

    const SkinManager::LoadedSkin loaded = skinManager_.loadSkin(skinId);
    if (!loaded.ok) {
        QMessageBox::warning(this, tr("Skin Load Failed"), loaded.error);
        return;
    }

    skinManager_.setActiveSkinId(skinId);
    meter_->setSkinPackage(loaded.package, loaded.singleScale, loaded.leftScale, loaded.rightScale);
    meter_->setStyle(VUMeterStyle::Skin);
    applyVuRange(audio_, &loaded.package);
    enforceAspectRatio();
    saveAppearanceSettings();
}

void MainWindow::onVectorStyleSelected(QAction* action) {
    const int styleValue = action->data().toInt();
    const VUMeterStyle style = static_cast<VUMeterStyle>(styleValue);

    if (style == VUMeterStyle::Skin)
        return;

    skinManager_.clearActiveSkin();
    meter_->clearSkin();
    meter_->setStyle(style);
    applyVuRange(audio_, nullptr);
    enforceAspectRatio();
    saveAppearanceSettings();
}

void MainWindow::saveAppearanceSettings() {
    QSettings settings = appSettings();
    settings.setValue(QStringLiteral("appearance/style"), static_cast<int>(meter_->style()));
    settings.setValue(QStringLiteral("appearance/skinId"), skinManager_.activeSkinId());
}

void MainWindow::saveWindowGeometry() {
    QSettings settings = appSettings();
    settings.setValue(QStringLiteral("window/geometry"), saveGeometry());
    settings.setValue(QStringLiteral("window/width"), width());
    settings.setValue(QStringLiteral("window/height"), height());
    settings.setValue(QStringLiteral("window/maximized"), isMaximized());
}

void MainWindow::restoreWindowGeometry(QSettings& settings) {
    const QByteArray geom = settings.value(QStringLiteral("window/geometry")).toByteArray();
    if (!geom.isEmpty()) {
        restoreGeometry(geom);
    }

    // Fallback when restoreGeometry was clamped or ignored (tiling
    // compositors like Hyprland, screen changes): reapply explicit size.
    // A maximized flag paired with minimum size is a teardown artifact
    // already on disk: ignore the flag, keep the size.
    const int savedW = settings.value(QStringLiteral("window/width"), 0).toInt();
    const int savedH = settings.value(QStringLiteral("window/height"), 0).toInt();
    const bool coherentMax = settings.value(QStringLiteral("window/maximized"), false).toBool() &&
                             (savedW > 0 || savedH > 0);
    // On Wayland never rely on maximize: compositors (Hyprland
    // suppress-maximize rule) can swallow the request and the window
    // falls back to minimum size. Explicit resize always wins there.
    const bool isWayland =
        QGuiApplication::platformName().startsWith(QStringLiteral("wayland"), Qt::CaseInsensitive);
    if (coherentMax && !isWayland) {
        showMaximized();
    } else if (savedW > 0 && savedH > 0 && size() != QSize(savedW, savedH)) {
        resize(savedW, savedH);
    }
}

void MainWindow::restoreAppearanceSettings() {
    QSettings settings = appSettings();

    restoreWindowGeometry(settings);

    const int styleValue =
        settings.value(QStringLiteral("appearance/style"), static_cast<int>(VUMeterStyle::Skin)).toInt();
    if (!isValidStyleValue(styleValue)) {
        populateStyleMenu();
        return;
    }

    const VUMeterStyle style = static_cast<VUMeterStyle>(styleValue);
    if (style != VUMeterStyle::Skin) {
        skinManager_.clearActiveSkin();
        meter_->clearSkin();
        meter_->setStyle(style);
        populateStyleMenu();
        return;
    }

    const QString skinId = settings.value(QStringLiteral("appearance/skinId")).toString();
    if (skinId.isEmpty()) {
        meter_->setStyle(VUMeterStyle::Skin);
        populateStyleMenu();
        return;
    }

    const SkinManager::LoadedSkin loaded = skinManager_.loadSkin(skinId);
    if (!loaded.ok) {
        skinManager_.clearActiveSkin();
        meter_->clearSkin();
        meter_->setStyle(VUMeterStyle::Skin);
        populateStyleMenu();
        return;
    }

    skinManager_.setActiveSkinId(skinId);
    meter_->setSkinPackage(loaded.package, loaded.singleScale, loaded.leftScale, loaded.rightScale);
    meter_->setStyle(VUMeterStyle::Skin);
    applyVuRange(audio_, &loaded.package);
    populateStyleMenu();
}

void MainWindow::importSkin() {
    const QString filePath = QFileDialog::getOpenFileName(this, tr("Import AIMP Skin"), QString(), tr("ZIP files (*.zip)"));
    if (filePath.isEmpty())
        return;

#if !defined(ANALOGVU_HAS_LIBZIP) || (ANALOGVU_HAS_LIBZIP == 0)
    QMessageBox::warning(this,
                         tr("Import Unavailable"),
                         tr("Skin import is disabled because libzip was not found at build time."));
    return;
#else
    SkinImporter importer;
    const SkinImporter::ImportResult r = importer.importAimpZip(filePath);
    if (!r.ok) {
        QMessageBox::warning(this, tr("Import Failed"), r.error);
        return;
    }

    skinManager_.scan();

    const SkinManager::LoadedSkin loaded = skinManager_.loadSkin(r.skinName);
    if (!loaded.ok) {
        QMessageBox::warning(this, tr("Skin Load Failed"), loaded.error);
        return;
    }

    skinManager_.setActiveSkinId(r.skinName);
    meter_->setSkinPackage(loaded.package, loaded.singleScale, loaded.leftScale, loaded.rightScale);
    meter_->setStyle(VUMeterStyle::Skin);
    applyVuRange(audio_, &loaded.package);
    enforceAspectRatio();
    saveAppearanceSettings();
#endif
}
