#pragma once

#include <QMainWindow>
#include <QPointer>

class QAction;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSpinBox;

namespace ads {
class CDockManager;
}

namespace titania {
class SettingsWindow;
}

namespace audiostretch {
class MainViewModel;
}

namespace audiostretch::ui {

// One window: the Transform pane in the centre, Plan and Log panes docked around it.
class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(MainViewModel& viewModel, QWidget* parent = nullptr);

    // Exercises the panes, menus, maps editor, reference and settings; used by the offscreen app.smoke test.
    [[nodiscard]] bool smokeTest();

protected:
    void closeEvent(QCloseEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    QWidget* buildTransformPane();
    QWidget* buildPlanPane();
    QWidget* buildLogPane();
    void buildMenus();
    void restoreLayout();

    void refreshSource();
    void refreshTransform();
    void refreshOutput();
    void refreshMaps();
    void refreshPlan();
    void refreshJob();
    void refreshPlayback();
    void refreshCommands();

    void openAudio();
    void openSourcePath(const QString& path);
    void openJob();
    void chooseOutput();
    void exportAudio();
    void exportJob();
    void exportReceipt();
    void exportReplayScript();
    void editMaps();
    void clearMaps();
    void showReference();
    void showSettings();
    [[nodiscard]] QString saveFileName(const QString& title, const QString& name, const QString& filter);

    MainViewModel& viewModel_;
    ads::CDockManager* docks_ = nullptr;

    QLabel* status_ = nullptr;
    QLabel* playbackStatus_ = nullptr;

    QLabel* sourcePath_ = nullptr;
    QLabel* sourceSummary_ = nullptr;
    QLabel* sourceError_ = nullptr;
    QProgressBar* sourceProgress_ = nullptr;

    QComboBox* timeMode_ = nullptr;
    QLabel* timeLabel_ = nullptr;
    QLineEdit* timeValue_ = nullptr;
    QLabel* sourceBpmLabel_ = nullptr;
    QLineEdit* sourceBpm_ = nullptr;
    QLabel* targetBpmLabel_ = nullptr;
    QLineEdit* targetBpm_ = nullptr;
    QLabel* timeError_ = nullptr;
    QComboBox* pitchMode_ = nullptr;
    QLabel* pitchLabel_ = nullptr;
    QLineEdit* pitchValue_ = nullptr;
    QLabel* pitchError_ = nullptr;
    QCheckBox* formants_ = nullptr;

    QCheckBox* realtime_ = nullptr;
    QCheckBox* shortWindow_ = nullptr;
    QCheckBox* pitchHq_ = nullptr;
    QCheckBox* clamp_ = nullptr;
    QCheckBox* centreFocus_ = nullptr;
    QSpinBox* debugLevel_ = nullptr;
    QCheckBox* diagnosticTicks_ = nullptr;

    QLabel* mapsSummary_ = nullptr;
    QPushButton* editMapsButton_ = nullptr;
    QPushButton* clearMapsButton_ = nullptr;

    QComboBox* container_ = nullptr;
    QComboBox* encoding_ = nullptr;
    QLineEdit* outputPath_ = nullptr;
    QPushButton* browseOutput_ = nullptr;
    QPushButton* exportButton_ = nullptr;
    QPushButton* cancelButton_ = nullptr;
    QProgressBar* renderProgress_ = nullptr;
    QLabel* jobText_ = nullptr;
    QLabel* resultText_ = nullptr;

    QLabel* planSummary_ = nullptr;
    QLabel* planDuration_ = nullptr;
    QLabel* planWarnings_ = nullptr;
    QLabel* planError_ = nullptr;
    QPlainTextEdit* command_ = nullptr;
    QPlainTextEdit* log_ = nullptr;

    QAction* openAudio_ = nullptr;
    QAction* openJob_ = nullptr;
    QAction* exportAudio_ = nullptr;
    QAction* exportJob_ = nullptr;
    QAction* exportReceipt_ = nullptr;
    QAction* exportScript_ = nullptr;
    QAction* playSource_ = nullptr;
    QAction* playOutput_ = nullptr;
    QAction* stopPlayback_ = nullptr;
    QAction* editMaps_ = nullptr;
    QAction* clearMaps_ = nullptr;
    QAction* cancelRender_ = nullptr;

    QPointer<titania::SettingsWindow> settings_;
    QPointer<QWidget> reference_;
};

}
