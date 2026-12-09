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

    AudioCapture audio_;
    StereoVUMeterWidget* meter_ = nullptr;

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
