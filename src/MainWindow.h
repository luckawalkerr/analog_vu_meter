#pragma once

#include <QActionGroup>
#include <QElapsedTimer>
#include <QMainWindow>

#include "AudioCapture.h"
#include "SkinManager.h"

class StereoVUMeterWidget;
class QSettings;
class QCloseEvent;
class QMenu;
class QAction;
class QMoveEvent;
class QResizeEvent;
class QTimer;

class MainWindow final : public QMainWindow {
    Q_OBJECT

  public:
    explicit MainWindow(const AudioCapture::Options& options, QWidget* parent = nullptr);
    ~MainWindow() override;

  protected:
    void closeEvent(QCloseEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void moveEvent(QMoveEvent* event) override;

  private slots:
    void onDeviceSelected(QAction* action);
    void onReferenceSelected(QAction* action);
    void onVectorStyleSelected(QAction* action);
    void openSkinPicker();
    void importSkin();
    void refreshDeviceMenu();
    void showAbout();

  private:
    void createMenuBar();
    void populateDeviceMenu();
    void populateReferenceMenu();
    void populateStyleMenu();
    void applySkinSelection(const QString& skinId);
    void saveAppearanceSettings();
    void saveWindowGeometry();
    void restoreWindowGeometry(QSettings& settings);
    void restoreAppearanceSettings();
    void updateMeterAnimation();
    int menuBarHeight() const;
    QSize lockedSizeForWidth(int windowWidth) const;
    QSize lockedSizeForHeight(int windowHeight) const;
    qreal sizeChangeCost(const QSize& a, const QSize& b) const;
    bool aspectLockAllowed() const;
    bool shouldKeepWidthOnResize(const QSize& oldSize, const QSize& newSize) const;
    void enforceAspectRatio();

    AudioCapture audio_;
    StereoVUMeterWidget* meter_ = nullptr;

    // A mola roda no timer da GUI (dt real), não no thread de áudio: a
    // cadência visual fica independente do quantum/latência do PipeWire.
    VUBallistics ballisticsL_{AudioCapture::kDefaultMinVu};
    VUBallistics ballisticsR_{AudioCapture::kDefaultMinVu};
    QElapsedTimer renderClock_;
    qint64 lastRenderNs_ = 0;

    // Trava de aspecto da janela ao conteúdo (arrasto e troca de skin).
    bool aspectLockActive_ = false;
    bool aspectResizeGuard_ = false;

    SkinManager skinManager_;

    // Debounces geometry saves: Hyprland open/close animations emit
    // transient sizes; only the settled size gets persisted.
    QTimer* geomSaveTimer_ = nullptr;

    // Suppresses duplicate error dialogs: a failed switchDevice already
    // reports through its return path, and the async signal fires too.
    QElapsedTimer errorDialogTimer_;
    QString lastErrorMessage_;

    // Menu components
    QMenu* audioMenu_ = nullptr;
    QMenu* deviceMenu_ = nullptr;
    QMenu* referenceMenu_ = nullptr;
    QMenu* styleMenu_ = nullptr;
    QMenu* vectorStyleMenu_ = nullptr;
    QActionGroup* deviceActionGroup_ = nullptr;
    QActionGroup* referenceActionGroup_ = nullptr;
    QActionGroup* vectorStyleActionGroup_ = nullptr;
};
