#include "main_window.hpp"

#include "maps_dialog.hpp"
#include "widgets.hpp"

#include <audiostretch/main_view_model.hpp>
#include <audiostretch/maps_view_model.hpp>

#include <titania/application.hpp>
#include <titania/docking.hpp>
#include <titania/icons.hpp>
#include <titania/settings_window.hpp>

#include <DockManager.h>
#include <DockWidget.h>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QToolBar>
#include <QVBoxLayout>

using namespace audiostretch;

namespace {

const QString audio_filter = QStringLiteral(
    "Audio files (*.wav *.flac *.mp3 *.m4a *.aac *.ogg *.opus *.aif *.aiff *.wma *.mka *.mp4);;All files (*)");
const QString job_filter = QStringLiteral("Render jobs (*.json);;All files (*)");

ads::CDockWidget* dock(ads::CDockManager& manager, const char* name, const QString& title, QWidget* content)
{
    auto* panel = new ads::CDockWidget(&manager, title);
    panel->setObjectName(QString::fromLatin1(name));
    panel->setWidget(content);
    return panel;
}

QLabel* textLabel(QWidget* parent)
{
    auto* label = new QLabel(parent);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

QFormLayout* formLayout(QGroupBox* group)
{
    auto* form = new QFormLayout(group);
    form->setContentsMargins(12, 12, 12, 12);
    form->setSpacing(8);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    return form;
}

// Updates a field from the view model without disturbing typing that already matches it.
void syncText(QLineEdit* edit, const QString& text)
{
    if (edit->text() != text) {
        edit->setText(text);
    }
}

void syncChecked(QCheckBox* box, bool checked)
{
    if (box->isChecked() != checked) {
        const QSignalBlocker block(box);
        box->setChecked(checked);
    }
}

void syncCombo(QComboBox* combo, int value)
{
    const int index = combo->findData(value);
    if (combo->currentIndex() != index) {
        const QSignalBlocker block(combo);
        combo->setCurrentIndex(index);
    }
}

// Errors appear when focus leaves the field, and disappear as soon as the value is valid.
void showFieldError(QLabel* caption, const QString& error, std::initializer_list<const QWidget*> fields)
{
    bool editing = false;
    for (const QWidget* field : fields) {
        editing = editing || (field->isVisible() && field->hasFocus());
    }
    if (error.isEmpty() || !editing || caption->isVisible()) {
        audiostretch::ui::setErrorText(caption, error);
    }
}

bool confirm(QWidget* parent, const QString& title, const QString& text, const QString& action)
{
    QMessageBox box(QMessageBox::Question, title, text, QMessageBox::NoButton, parent);
    QPushButton* accept = box.addButton(action, QMessageBox::AcceptRole);
    QPushButton* cancel = box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(cancel);
    box.setEscapeButton(cancel);
    box.exec();
    return box.clickedButton() == accept;
}

}

audiostretch::ui::MainWindow::MainWindow(MainViewModel& viewModel, QWidget* parent)
    : QMainWindow(parent)
    , viewModel_(viewModel)
{
    setWindowTitle(titania::identity().name);
    setMinimumSize(800, 500);
    setAcceptDrops(true);

    docks_ = new ads::CDockManager(this);
    setCentralWidget(docks_);
    titania::styleDockManager(*docks_);
    docks_->setCentralWidget(dock(*docks_, "transform", QStringLiteral("Transform"), buildTransformPane()));
    ads::CDockAreaWidget* side = docks_->addDockWidget(ads::RightDockWidgetArea, dock(*docks_, "plan", QStringLiteral("Plan"), buildPlanPane()));
    docks_->addDockWidget(ads::BottomDockWidgetArea, dock(*docks_, "log", QStringLiteral("Log"), buildLogPane()), side);

    status_ = new QLabel(viewModel_.status(), this);
    playbackStatus_ = new QLabel(this);
    statusBar()->addWidget(status_, 1);
    statusBar()->addPermanentWidget(playbackStatus_);

    buildMenus();

    connect(&viewModel_, &MainViewModel::statusChanged, this, [this] { status_->setText(viewModel_.status()); });
    connect(&viewModel_, &MainViewModel::sourceChanged, this, &MainWindow::refreshSource);
    connect(&viewModel_, &MainViewModel::transformChanged, this, &MainWindow::refreshTransform);
    connect(&viewModel_, &MainViewModel::outputChanged, this, &MainWindow::refreshOutput);
    connect(&viewModel_, &MainViewModel::mapsChanged, this, &MainWindow::refreshMaps);
    connect(&viewModel_, &MainViewModel::planChanged, this, &MainWindow::refreshPlan);
    connect(&viewModel_, &MainViewModel::jobChanged, this, &MainWindow::refreshJob);
    connect(&viewModel_, &MainViewModel::playbackChanged, this, &MainWindow::refreshPlayback);
    connect(&viewModel_, &MainViewModel::logChanged, this, [this] {
        log_->setPlainText(viewModel_.log());
        log_->verticalScrollBar()->setValue(log_->verticalScrollBar()->maximum());
    });
    connect(&viewModel_, &MainViewModel::artifactFinished, this, [this](const QString& message, bool failed) {
        if (failed) {
            QMessageBox::warning(this, QStringLiteral("The file was not saved"), message);
        } else {
            status_->setText(message);
        }
    });

    refreshSource();
    refreshTransform();
    refreshOutput();
    refreshMaps();
    refreshPlan();
    refreshJob();
    refreshPlayback();
    log_->setPlainText(viewModel_.log());
    restoreLayout();
}

QWidget* audiostretch::ui::MainWindow::buildTransformPane()
{
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* content = new QWidget(scroll);
    auto* column = new QVBoxLayout(content);
    column->setContentsMargins(12, 12, 12, 12);
    column->setSpacing(16);
    scroll->setWidget(content);

    // Source
    auto* source = new QGroupBox(QStringLiteral("Source"), content);
    auto* sourceLayout = new QVBoxLayout(source);
    sourceLayout->setContentsMargins(12, 12, 12, 12);
    sourceLayout->setSpacing(8);
    auto* sourceRow = new QHBoxLayout;
    sourceRow->setSpacing(8);
    sourcePath_ = textLabel(source);
    auto* open = new QPushButton(titania::fluentIcon(titania::glyph::open), QStringLiteral("Open audio…"), source);
    open->setAutoDefault(false);
    sourceRow->addWidget(sourcePath_, 1);
    sourceRow->addWidget(open);
    sourceLayout->addLayout(sourceRow);
    sourceSummary_ = textLabel(source);
    sourceLayout->addWidget(sourceSummary_);
    sourceProgress_ = new QProgressBar(source);
    sourceProgress_->setRange(0, 1000);
    sourceProgress_->setTextVisible(false);
    sourceLayout->addWidget(sourceProgress_);
    sourceError_ = errorCaption(source);
    sourceLayout->addWidget(sourceError_);
    column->addWidget(source);
    connect(open, &QPushButton::clicked, this, &MainWindow::openAudio);

    // Time
    auto* time = new QGroupBox(QStringLiteral("Time"), content);
    auto* timeForm = formLayout(time);
    timeMode_ = new QComboBox(time);
    timeMode_->addItem(QStringLiteral("Tempo change (%)"), static_cast<int>(TimeMode::tempo_change));
    timeMode_->addItem(QStringLiteral("Speed multiplier"), static_cast<int>(TimeMode::tempo_multiplier));
    timeMode_->addItem(QStringLiteral("Source and target BPM"), static_cast<int>(TimeMode::bpm));
    timeMode_->addItem(QStringLiteral("Time ratio"), static_cast<int>(TimeMode::time_ratio));
    timeMode_->addItem(QStringLiteral("Output duration"), static_cast<int>(TimeMode::duration));
    timeForm->addRow(QStringLiteral("Set by"), timeMode_);
    timeLabel_ = new QLabel(time);
    timeValue_ = new QLineEdit(time);
    timeForm->addRow(timeLabel_, timeValue_);
    sourceBpmLabel_ = new QLabel(QStringLiteral("Source BPM"), time);
    sourceBpm_ = new QLineEdit(time);
    timeForm->addRow(sourceBpmLabel_, sourceBpm_);
    targetBpmLabel_ = new QLabel(QStringLiteral("Target BPM"), time);
    targetBpm_ = new QLineEdit(time);
    timeForm->addRow(targetBpmLabel_, targetBpm_);
    timeError_ = errorCaption(time);
    timeForm->addRow(QString(), timeError_);
    column->addWidget(time);

    connect(timeMode_, &QComboBox::currentIndexChanged, this, [this] {
        viewModel_.setTimeMode(static_cast<TimeMode>(timeMode_->currentData().toInt()));
    });
    connect(timeValue_, &QLineEdit::textEdited, &viewModel_, &MainViewModel::setTimeValue);
    connect(sourceBpm_, &QLineEdit::textEdited, &viewModel_, &MainViewModel::setSourceBpm);
    connect(targetBpm_, &QLineEdit::textEdited, &viewModel_, &MainViewModel::setTargetBpm);
    for (QLineEdit* edit : {timeValue_, sourceBpm_, targetBpm_}) {
        connect(edit, &QLineEdit::editingFinished, this, &MainWindow::refreshTransform);
    }

    // Pitch
    auto* pitch = new QGroupBox(QStringLiteral("Pitch"), content);
    auto* pitchForm = formLayout(pitch);
    pitchMode_ = new QComboBox(pitch);
    pitchMode_->addItem(QStringLiteral("Unchanged"), static_cast<int>(PitchMode::unchanged));
    pitchMode_->addItem(QStringLiteral("Semitones"), static_cast<int>(PitchMode::semitones));
    pitchMode_->addItem(QStringLiteral("Cents"), static_cast<int>(PitchMode::cents));
    pitchMode_->addItem(QStringLiteral("Frequency ratio"), static_cast<int>(PitchMode::frequency));
    pitchForm->addRow(QStringLiteral("Shift by"), pitchMode_);
    pitchLabel_ = new QLabel(pitch);
    pitchValue_ = new QLineEdit(pitch);
    pitchForm->addRow(pitchLabel_, pitchValue_);
    pitchError_ = errorCaption(pitch);
    pitchForm->addRow(QString(), pitchError_);
    formants_ = new QCheckBox(QStringLiteral("Preserve formants"), pitch);
    pitchForm->addRow(QString(), formants_);
    column->addWidget(pitch);

    connect(pitchMode_, &QComboBox::currentIndexChanged, this, [this] {
        viewModel_.setPitchMode(static_cast<PitchMode>(pitchMode_->currentData().toInt()));
    });
    connect(pitchValue_, &QLineEdit::textEdited, &viewModel_, &MainViewModel::setPitchValue);
    connect(pitchValue_, &QLineEdit::editingFinished, this, &MainWindow::refreshTransform);
    connect(formants_, &QCheckBox::toggled, &viewModel_, &MainViewModel::setPreserveFormants);

    // Maps
    auto* maps = new QGroupBox(QStringLiteral("Maps"), content);
    auto* mapsLayout = new QHBoxLayout(maps);
    mapsLayout->setContentsMargins(12, 12, 12, 12);
    mapsLayout->setSpacing(8);
    mapsSummary_ = textLabel(maps);
    editMapsButton_ = new QPushButton(QStringLiteral("Edit maps…"), maps);
    clearMapsButton_ = new QPushButton(QStringLiteral("Clear maps…"), maps);
    editMapsButton_->setAutoDefault(false);
    clearMapsButton_->setAutoDefault(false);
    mapsLayout->addWidget(mapsSummary_, 1);
    mapsLayout->addWidget(editMapsButton_);
    mapsLayout->addWidget(clearMapsButton_);
    column->addWidget(maps);
    connect(editMapsButton_, &QPushButton::clicked, this, &MainWindow::editMaps);
    connect(clearMapsButton_, &QPushButton::clicked, this, &MainWindow::clearMaps);

    // Processing
    auto* processing = new QGroupBox(QStringLiteral("Processing"), content);
    auto* processingForm = formLayout(processing);
    realtime_ = new QCheckBox(QStringLiteral("Real-time engine"), processing);
    shortWindow_ = new QCheckBox(QStringLiteral("Short window (faster, lower quality)"), processing);
    pitchHq_ = new QCheckBox(QStringLiteral("High-quality pitch shifting"), processing);
    clamp_ = new QCheckBox(QStringLiteral("Clamp clipped samples instead of reducing gain"), processing);
    centreFocus_ = new QCheckBox(QStringLiteral("Centre focus for stereo sources"), processing);
    for (QCheckBox* box : {realtime_, shortWindow_, pitchHq_, clamp_, centreFocus_}) {
        processingForm->addRow(QString(), box);
    }
    debugLevel_ = new QSpinBox(processing);
    debugLevel_->setRange(0, 3);
    processingForm->addRow(QStringLiteral("Rubber Band debug level"), debugLevel_);
    diagnosticTicks_ = new QCheckBox(QStringLiteral("Allow the audible ticks that level 3 adds to the output"), processing);
    processingForm->addRow(QString(), diagnosticTicks_);
    column->addWidget(processing);

    connect(realtime_, &QCheckBox::toggled, &viewModel_, &MainViewModel::setRealtime);
    connect(shortWindow_, &QCheckBox::toggled, &viewModel_, &MainViewModel::setShortWindow);
    connect(pitchHq_, &QCheckBox::toggled, &viewModel_, &MainViewModel::setPitchHq);
    connect(clamp_, &QCheckBox::toggled, &viewModel_, &MainViewModel::setClamp);
    connect(centreFocus_, &QCheckBox::toggled, &viewModel_, &MainViewModel::setCentreFocus);
    connect(debugLevel_, &QSpinBox::valueChanged, &viewModel_, &MainViewModel::setDebugLevel);
    connect(diagnosticTicks_, &QCheckBox::toggled, &viewModel_, &MainViewModel::setDiagnosticTicks);

    // Output
    auto* output = new QGroupBox(QStringLiteral("Output"), content);
    auto* outputForm = formLayout(output);
    container_ = new QComboBox(output);
    container_->addItem(QStringLiteral("WAV"), static_cast<int>(Container::wav));
    container_->addItem(QStringLiteral("FLAC"), static_cast<int>(Container::flac));
    outputForm->addRow(QStringLiteral("Format"), container_);
    encoding_ = new QComboBox(output);
    encoding_->addItem(QStringLiteral("32-bit float"), static_cast<int>(Encoding::float32));
    encoding_->addItem(QStringLiteral("24-bit integer"), static_cast<int>(Encoding::pcm24));
    encoding_->addItem(QStringLiteral("16-bit integer"), static_cast<int>(Encoding::pcm16));
    outputForm->addRow(QStringLiteral("Samples"), encoding_);
    auto* pathRow = new QHBoxLayout;
    pathRow->setSpacing(8);
    outputPath_ = new QLineEdit(output);
    browseOutput_ = new QPushButton(QStringLiteral("Browse…"), output);
    browseOutput_->setAutoDefault(false);
    pathRow->addWidget(outputPath_, 1);
    pathRow->addWidget(browseOutput_);
    outputForm->addRow(QStringLiteral("File"), pathRow);

    auto* renderRow = new QHBoxLayout;
    renderRow->setSpacing(8);
    exportButton_ = new QPushButton(titania::fluentIcon(titania::glyph::save), QStringLiteral("Export audio"), output);
    cancelButton_ = new QPushButton(titania::fluentIcon(titania::glyph::cancel), QStringLiteral("Cancel"), output);
    exportButton_->setAutoDefault(false);
    cancelButton_->setAutoDefault(false);
    renderProgress_ = new QProgressBar(output);
    renderProgress_->setRange(0, 1000);
    renderProgress_->setTextVisible(false);
    renderRow->addWidget(exportButton_);
    renderRow->addWidget(cancelButton_);
    renderRow->addWidget(renderProgress_, 1);
    outputForm->addRow(QString(), renderRow);
    jobText_ = textLabel(output);
    outputForm->addRow(QString(), jobText_);
    resultText_ = textLabel(output);
    outputForm->addRow(QString(), resultText_);
    column->addWidget(output);
    column->addStretch(1);

    connect(container_, &QComboBox::currentIndexChanged, this, [this] {
        viewModel_.setContainer(static_cast<Container>(container_->currentData().toInt()));
    });
    connect(encoding_, &QComboBox::currentIndexChanged, this, [this] {
        viewModel_.setEncoding(static_cast<Encoding>(encoding_->currentData().toInt()));
    });
    connect(outputPath_, &QLineEdit::textEdited, &viewModel_, &MainViewModel::setOutputPath);
    connect(browseOutput_, &QPushButton::clicked, this, &MainWindow::chooseOutput);
    connect(exportButton_, &QPushButton::clicked, this, &MainWindow::exportAudio);
    connect(cancelButton_, &QPushButton::clicked, &viewModel_, &MainViewModel::cancel);
    return scroll;
}

QWidget* audiostretch::ui::MainWindow::buildPlanPane()
{
    auto* pane = new QWidget;
    auto* layout = new QVBoxLayout(pane);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);
    planSummary_ = textLabel(pane);
    planDuration_ = textLabel(pane);
    planWarnings_ = textLabel(pane);
    planError_ = errorCaption(pane);
    layout->addWidget(planSummary_);
    layout->addWidget(planDuration_);
    layout->addWidget(planWarnings_);
    layout->addWidget(planError_);
    layout->addSpacing(8);
    layout->addWidget(new QLabel(QStringLiteral("Equivalent command"), pane));
    command_ = new QPlainTextEdit(pane);
    command_->setReadOnly(true);
    command_->setFont(fixedFont());
    command_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    layout->addWidget(command_, 1);
    return pane;
}

QWidget* audiostretch::ui::MainWindow::buildLogPane()
{
    log_ = new QPlainTextEdit;
    log_->setReadOnly(true);
    log_->setFont(fixedFont());
    log_->setLineWrapMode(QPlainTextEdit::NoWrap);
    log_->setPlaceholderText(QStringLiteral("Rubber Band messages and render results appear here."));
    return log_;
}

void audiostretch::ui::MainWindow::buildMenus()
{
    QMenu* file = menuBar()->addMenu(QStringLiteral("&File"));
    openAudio_ = file->addAction(titania::fluentIcon(titania::glyph::open), QStringLiteral("&Open audio…"));
    openAudio_->setShortcut(QKeySequence::Open);
    openJob_ = file->addAction(QStringLiteral("Open render &job…"));
    file->addSeparator();
    exportAudio_ = file->addAction(titania::fluentIcon(titania::glyph::save), QStringLiteral("&Export audio"));
    exportAudio_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_E));
    exportJob_ = file->addAction(QStringLiteral("Export render job…"));
    exportReceipt_ = file->addAction(QStringLiteral("Export render receipt…"));
    exportScript_ = file->addAction(QStringLiteral("Export replay script…"));
    file->addSeparator();
    QAction* settings = file->addAction(titania::fluentIcon(titania::glyph::settings), QStringLiteral("Settings"));
    settings->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Comma));
    file->addSeparator();
    QAction* exit = file->addAction(QStringLiteral("E&xit"));

    connect(openAudio_, &QAction::triggered, this, &MainWindow::openAudio);
    connect(openJob_, &QAction::triggered, this, &MainWindow::openJob);
    connect(exportAudio_, &QAction::triggered, this, &MainWindow::exportAudio);
    connect(exportJob_, &QAction::triggered, this, &MainWindow::exportJob);
    connect(exportReceipt_, &QAction::triggered, this, &MainWindow::exportReceipt);
    connect(exportScript_, &QAction::triggered, this, &MainWindow::exportReplayScript);
    connect(settings, &QAction::triggered, this, &MainWindow::showSettings);
    connect(exit, &QAction::triggered, this, &QWidget::close);

    QMenu* view = menuBar()->addMenu(QStringLiteral("&View"));
    const auto panels = docks_->dockWidgetsMap();
    for (ads::CDockWidget* panel : panels) {
        if (panel != docks_->centralWidget()) {
            view->addAction(panel->toggleViewAction());
        }
    }

    QMenu* audio = menuBar()->addMenu(QStringLiteral("&Audio"));
    playSource_ = audio->addAction(titania::fluentIcon(titania::glyph::play), QStringLiteral("Play &source"));
    playOutput_ = audio->addAction(titania::fluentIcon(titania::glyph::play), QStringLiteral("Play &output"));
    stopPlayback_ = audio->addAction(titania::fluentIcon(titania::glyph::stop), QStringLiteral("S&top playback"));
    audio->addSeparator();
    editMaps_ = audio->addAction(QStringLiteral("Edit &maps…"));
    editMaps_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_M));
    clearMaps_ = audio->addAction(QStringLiteral("&Clear maps…"));
    audio->addSeparator();
    cancelRender_ = audio->addAction(titania::fluentIcon(titania::glyph::cancel), QStringLiteral("Cancel &render"));

    connect(playSource_, &QAction::triggered, &viewModel_, &MainViewModel::playSource);
    connect(playOutput_, &QAction::triggered, &viewModel_, &MainViewModel::playOutput);
    connect(stopPlayback_, &QAction::triggered, &viewModel_, &MainViewModel::stopPlayback);
    connect(editMaps_, &QAction::triggered, this, &MainWindow::editMaps);
    connect(clearMaps_, &QAction::triggered, this, &MainWindow::clearMaps);
    connect(cancelRender_, &QAction::triggered, &viewModel_, &MainViewModel::cancel);

    QMenu* help = menuBar()->addMenu(QStringLiteral("&Help"));
    QAction* reference = help->addAction(QStringLiteral("Rubber Band &reference"));
    reference->setShortcut(QKeySequence::HelpContents);
    help->addSeparator();
    QAction* about = help->addAction(QStringLiteral("&About %1").arg(titania::identity().name));
    connect(reference, &QAction::triggered, this, &MainWindow::showReference);
    connect(about, &QAction::triggered, this, [this] { titania::showAbout(this); });

    QToolBar* tools = addToolBar(QStringLiteral("Commands"));
    tools->setObjectName(QStringLiteral("commands"));
    tools->setMovable(false);
    tools->addAction(openAudio_);
    tools->addAction(exportAudio_);
    tools->addSeparator();
    tools->addAction(playSource_);
    tools->addAction(playOutput_);
    tools->addAction(stopPlayback_);
}

void audiostretch::ui::MainWindow::restoreLayout()
{
    const QSettings settings;
    if (restoreGeometry(settings.value(QStringLiteral("window/geometry")).toByteArray())) {
        restoreState(settings.value(QStringLiteral("window/state")).toByteArray());
        docks_->restoreState(settings.value(QStringLiteral("window/docks")).toByteArray());
        return;
    }
    resize(1280, 800);
    if (const QScreen* screen = QApplication::primaryScreen()) {
        move(screen->availableGeometry().center() - rect().center());
    }
}

void audiostretch::ui::MainWindow::refreshSource()
{
    using State = MainViewModel::SourceState;
    const State state = viewModel_.sourceState();
    sourcePath_->setText(state == State::empty ? QStringLiteral("No source audio. Open a file or drop one on the window.")
                                               : viewModel_.sourcePath());
    sourceSummary_->setText(state == State::checking ? QStringLiteral("Reading and fingerprinting the source…") : viewModel_.sourceSummary());
    sourceSummary_->setVisible(state == State::checking || state == State::ready);
    sourceProgress_->setVisible(state == State::checking);
    if (viewModel_.sourceProgress() >= 0) {
        sourceProgress_->setValue(static_cast<int>(viewModel_.sourceProgress() * 1000));
    }
    setErrorText(sourceError_, state == State::failed ? viewModel_.sourceError() : QString());
    refreshCommands();
}

void audiostretch::ui::MainWindow::refreshTransform()
{
    const TimeMode mode = viewModel_.timeMode();
    syncCombo(timeMode_, static_cast<int>(mode));
    const bool bpm = mode == TimeMode::bpm;
    timeLabel_->setVisible(!bpm);
    timeValue_->setVisible(!bpm);
    sourceBpmLabel_->setVisible(bpm);
    sourceBpm_->setVisible(bpm);
    targetBpmLabel_->setVisible(bpm);
    targetBpm_->setVisible(bpm);
    switch (mode) {
    case TimeMode::tempo_change:
        timeLabel_->setText(QStringLiteral("Tempo change (%)"));
        timeValue_->setPlaceholderText(QStringLiteral("Positive is faster, such as 5 or -12.5"));
        break;
    case TimeMode::tempo_multiplier:
        timeLabel_->setText(QStringLiteral("Speed (×)"));
        timeValue_->setPlaceholderText(QStringLiteral("Above 1 is faster, such as 1.25"));
        break;
    case TimeMode::time_ratio:
        timeLabel_->setText(QStringLiteral("Time ratio (×)"));
        timeValue_->setPlaceholderText(QStringLiteral("Above 1 is longer, such as 0.8"));
        break;
    case TimeMode::duration:
        timeLabel_->setText(QStringLiteral("Duration"));
        timeValue_->setPlaceholderText(QStringLiteral("Seconds, m:ss.fff or h:mm:ss.fff"));
        break;
    case TimeMode::bpm:
        break;
    }
    syncText(timeValue_, viewModel_.timeValue());
    syncText(sourceBpm_, viewModel_.sourceBpm());
    syncText(targetBpm_, viewModel_.targetBpm());
    showFieldError(timeError_, viewModel_.timeError(), {timeValue_, sourceBpm_, targetBpm_});

    const PitchMode pitch = viewModel_.pitchMode();
    syncCombo(pitchMode_, static_cast<int>(pitch));
    pitchLabel_->setVisible(pitch != PitchMode::unchanged);
    pitchValue_->setVisible(pitch != PitchMode::unchanged);
    switch (pitch) {
    case PitchMode::semitones:
        pitchLabel_->setText(QStringLiteral("Semitones"));
        pitchValue_->setPlaceholderText(QStringLiteral("Such as 2 or -1.5"));
        break;
    case PitchMode::cents:
        pitchLabel_->setText(QStringLiteral("Cents"));
        pitchValue_->setPlaceholderText(QStringLiteral("Such as 50 or -25"));
        break;
    case PitchMode::frequency:
        pitchLabel_->setText(QStringLiteral("Frequency ratio (×)"));
        pitchValue_->setPlaceholderText(QStringLiteral("Such as 1.05"));
        break;
    case PitchMode::unchanged:
        break;
    }
    syncText(pitchValue_, viewModel_.pitchValue());
    showFieldError(pitchError_, viewModel_.pitchError(), {pitchValue_});
    syncChecked(formants_, viewModel_.preserveFormants());

    syncChecked(realtime_, viewModel_.realtime());
    syncChecked(shortWindow_, viewModel_.shortWindow());
    syncChecked(pitchHq_, viewModel_.pitchHq());
    syncChecked(clamp_, viewModel_.clamp());
    syncChecked(centreFocus_, viewModel_.centreFocus());
    if (debugLevel_->value() != viewModel_.debugLevel()) {
        const QSignalBlocker block(debugLevel_);
        debugLevel_->setValue(viewModel_.debugLevel());
    }
    syncChecked(diagnosticTicks_, viewModel_.diagnosticTicks());
    diagnosticTicks_->setEnabled(viewModel_.debugLevel() == 3);
}

void audiostretch::ui::MainWindow::refreshOutput()
{
    syncCombo(container_, static_cast<int>(viewModel_.container()));
    auto* items = qobject_cast<QStandardItemModel*>(encoding_->model());
    for (int row = 0; row < encoding_->count(); ++row) {
        const auto encoding = static_cast<Encoding>(encoding_->itemData(row).toInt());
        items->item(row)->setEnabled(supports(viewModel_.container(), encoding));
    }
    syncCombo(encoding_, static_cast<int>(viewModel_.encoding()));
    syncText(outputPath_, viewModel_.outputPath());
    refreshCommands();
}

void audiostretch::ui::MainWindow::refreshMaps()
{
    mapsSummary_->setText(viewModel_.hasMaps() ? viewModel_.mapsSummary() : QStringLiteral("No maps. The settings above apply to the whole file."));
    refreshCommands();
}

void audiostretch::ui::MainWindow::refreshPlan()
{
    // Field errors follow the plan, which the view model recomputes after every change.
    showFieldError(timeError_, viewModel_.timeError(), {timeValue_, sourceBpm_, targetBpm_});
    showFieldError(pitchError_, viewModel_.pitchError(), {pitchValue_});
    const bool hasPlan = viewModel_.plan().has_value();
    if (hasPlan) {
        planSummary_->setText(viewModel_.planSummary());
    } else if (viewModel_.sourceState() != MainViewModel::SourceState::ready) {
        planSummary_->setText(QStringLiteral("Open a source to see the plan."));
    } else {
        planSummary_->setText(QStringLiteral("Correct the highlighted settings to see the plan."));
    }
    planDuration_->setText(hasPlan ? QStringLiteral("Output duration: %1").arg(viewModel_.outputDurationText()) : QString());
    planDuration_->setVisible(hasPlan);
    const QStringList warnings = viewModel_.planWarnings();
    planWarnings_->setText(warnings.join(QLatin1Char('\n')));
    planWarnings_->setVisible(!warnings.isEmpty());
    setErrorText(planError_, viewModel_.planError());
    command_->setPlainText(viewModel_.commandPreview());
    refreshCommands();
}

void audiostretch::ui::MainWindow::refreshJob()
{
    using State = MainViewModel::JobState;
    const State state = viewModel_.jobState();
    const bool busy = viewModel_.busy();
    renderProgress_->setVisible(busy);
    cancelButton_->setVisible(busy);
    cancelButton_->setEnabled(state == State::running);
    if (busy) {
        if (viewModel_.progress() >= 0) {
            renderProgress_->setRange(0, 1000);
            renderProgress_->setValue(static_cast<int>(viewModel_.progress() * 1000));
        } else {
            renderProgress_->setRange(0, 0);
        }
        jobText_->setText(viewModel_.phase().isEmpty() ? viewModel_.jobStateText()
                                                       : QStringLiteral("%1 · %2").arg(viewModel_.jobStateText(), viewModel_.phase()));
    } else {
        jobText_->setText(viewModel_.jobStateText());
    }
    jobText_->setVisible(!jobText_->text().isEmpty());
    if (state == State::failed) {
        setErrorText(resultText_, viewModel_.resultText());
    } else {
        resultText_->setTextFormat(Qt::PlainText);
        resultText_->setText(viewModel_.resultText());
        resultText_->setVisible(!viewModel_.resultText().isEmpty());
    }
    for (QWidget* field : std::initializer_list<QWidget*> {timeMode_, timeValue_, sourceBpm_, targetBpm_, pitchMode_, pitchValue_, formants_,
             realtime_, shortWindow_, pitchHq_, clamp_, centreFocus_, debugLevel_, container_, encoding_, outputPath_, browseOutput_}) {
        field->setEnabled(!busy);
    }
    diagnosticTicks_->setEnabled(!busy && viewModel_.debugLevel() == 3);
    refreshCommands();
}

void audiostretch::ui::MainWindow::refreshPlayback()
{
    playbackStatus_->setText(viewModel_.playbackText());
    refreshCommands();
}

void audiostretch::ui::MainWindow::refreshCommands()
{
    if (!openAudio_) {
        return;
    }
    const bool busy = viewModel_.busy();
    const bool ready = viewModel_.sourceState() == MainViewModel::SourceState::ready;
    openAudio_->setEnabled(!busy);
    openJob_->setEnabled(!busy);
    exportAudio_->setEnabled(viewModel_.canExport());
    exportButton_->setEnabled(viewModel_.canExport());
    exportJob_->setEnabled(viewModel_.request().has_value());
    exportReceipt_->setEnabled(viewModel_.hasReceipt());
    exportScript_->setEnabled(viewModel_.request().has_value());
    playSource_->setEnabled(ready);
    playOutput_->setEnabled(!viewModel_.lastOutput().isEmpty() && !busy);
    stopPlayback_->setEnabled(viewModel_.playing() != MainViewModel::Playing::none);
    editMaps_->setEnabled(ready && !busy);
    editMapsButton_->setEnabled(ready && !busy);
    clearMaps_->setEnabled(viewModel_.hasMaps() && !busy);
    clearMapsButton_->setEnabled(viewModel_.hasMaps() && !busy);
    cancelRender_->setEnabled(viewModel_.jobState() == MainViewModel::JobState::running);
}

void audiostretch::ui::MainWindow::openAudio()
{
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Open audio"), viewModel_.lastFolder(), audio_filter);
    if (!path.isEmpty()) {
        openSourcePath(path);
    }
}

void audiostretch::ui::MainWindow::openSourcePath(const QString& path)
{
    if (viewModel_.busy()) {
        return;
    }
    if (viewModel_.hasMaps()
        && !confirm(this, QStringLiteral("Clear the maps and open %1?").arg(QFileInfo(path).fileName()),
            QStringLiteral("Maps are bound to the current source and are cleared when another source opens."), QStringLiteral("Open"))) {
        return;
    }
    viewModel_.openSource(path);
}

void audiostretch::ui::MainWindow::openJob()
{
    if (viewModel_.hasMaps()
        && !confirm(this, QStringLiteral("Replace the current maps?"),
            QStringLiteral("Opening a render job replaces the current settings and maps."), QStringLiteral("Open"))) {
        return;
    }
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Open render job"), viewModel_.lastFolder(), job_filter);
    if (!path.isEmpty()) {
        viewModel_.openJob(path);
    }
}

void audiostretch::ui::MainWindow::chooseOutput()
{
    const bool flac = viewModel_.container() == Container::flac;
    const QString filter = flac ? QStringLiteral("FLAC audio (*.flac)") : QStringLiteral("WAV audio (*.wav)");
    QString start = viewModel_.outputPath();
    if (start.isEmpty()) {
        start = viewModel_.lastFolder();
    }
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Export audio to"), start, filter, nullptr,
        QFileDialog::DontConfirmOverwrite);
    if (!path.isEmpty()) {
        viewModel_.setOutputPath(QDir::toNativeSeparators(path));
    }
}

void audiostretch::ui::MainWindow::exportAudio()
{
    if (!viewModel_.canExport()) {
        return;
    }
    const QFileInfo output(viewModel_.outputPath());
    bool replace = false;
    if (output.exists()) {
        if (!confirm(this, QStringLiteral("Replace %1?").arg(output.fileName()),
                QStringLiteral("%1 already exists in %2. It is replaced only after the new audio has been rendered and checked.")
                    .arg(output.fileName(), QDir::toNativeSeparators(output.absolutePath())),
                QStringLiteral("Replace"))) {
            return;
        }
        replace = true;
    }
    viewModel_.exportAudio(replace);
}

QString audiostretch::ui::MainWindow::saveFileName(const QString& title, const QString& name, const QString& filter)
{
    QString folder = viewModel_.lastFolder();
    if (!viewModel_.outputPath().isEmpty()) {
        folder = QFileInfo(viewModel_.outputPath()).absolutePath();
    }
    return QFileDialog::getSaveFileName(this, title, QDir(folder).filePath(name), filter);
}

void audiostretch::ui::MainWindow::exportJob()
{
    const QString stem = QFileInfo(viewModel_.outputPath()).completeBaseName();
    const QString path = saveFileName(QStringLiteral("Export render job"), stem + QStringLiteral(".job.json"), job_filter);
    if (!path.isEmpty()) {
        viewModel_.exportJob(path);
    }
}

void audiostretch::ui::MainWindow::exportReceipt()
{
    const QString stem = QFileInfo(viewModel_.lastOutput()).completeBaseName();
    const QString path = saveFileName(QStringLiteral("Export render receipt"), stem + QStringLiteral(".receipt.json"),
        QStringLiteral("Render receipts (*.json);;All files (*)"));
    if (!path.isEmpty()) {
        viewModel_.saveReceipt(path);
    }
}

void audiostretch::ui::MainWindow::exportReplayScript()
{
    const QString stem = QFileInfo(viewModel_.outputPath()).completeBaseName();
    const QString path = saveFileName(QStringLiteral("Export replay script"), stem + QStringLiteral(".replay.ps1"),
        QStringLiteral("PowerShell scripts (*.ps1);;All files (*)"));
    if (!path.isEmpty()) {
        viewModel_.saveReplayScript(path);
    }
}

void audiostretch::ui::MainWindow::editMaps()
{
    if (viewModel_.sourceState() != MainViewModel::SourceState::ready || viewModel_.busy()) {
        return;
    }
    MapsDialog dialog(viewModel_, this);
    dialog.exec();
}

void audiostretch::ui::MainWindow::clearMaps()
{
    if (viewModel_.hasMaps()
        && confirm(this, QStringLiteral("Clear the maps?"), viewModel_.mapsSummary(), QStringLiteral("Clear"))) {
        viewModel_.clearMaps();
    }
}

void audiostretch::ui::MainWindow::showReference()
{
    if (!reference_) {
        QFile file(QStringLiteral(":/reference/rubberband-r3-help.xml"));
        const QByteArray xml = file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        auto* text = new QPlainTextEdit(this);
        text->setWindowFlag(Qt::Window);
        text->setAttribute(Qt::WA_DeleteOnClose);
        text->setWindowTitle(QStringLiteral("Rubber Band reference - %1").arg(titania::identity().name));
        text->setReadOnly(true);
        text->setFont(fixedFont());
        text->setPlainText(formatReference(xml));
        text->resize(900, 700);
        reference_ = text;
    }
    reference_->show();
    reference_->raise();
    reference_->activateWindow();
}

void audiostretch::ui::MainWindow::showSettings()
{
    if (!settings_) {
        settings_ = new titania::SettingsWindow(this);
    }
    settings_->present();
}

void audiostretch::ui::MainWindow::dragEnterEvent(QDragEnterEvent* event)
{
    const QMimeData* mime = event->mimeData();
    if (!viewModel_.busy() && mime->hasUrls() && mime->urls().size() == 1 && mime->urls().front().isLocalFile()) {
        event->acceptProposedAction();
    }
}

void audiostretch::ui::MainWindow::dropEvent(QDropEvent* event)
{
    const QString path = event->mimeData()->urls().front().toLocalFile();
    event->acceptProposedAction();
    if (path.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive)) {
        viewModel_.openJob(path);
    } else {
        openSourcePath(path);
    }
}

void audiostretch::ui::MainWindow::closeEvent(QCloseEvent* event)
{
    if (viewModel_.busy()) {
        if (!confirm(this, QStringLiteral("Cancel the render and exit?"),
                QStringLiteral("The output file is left unchanged when a render is cancelled."), QStringLiteral("Exit"))) {
            event->ignore();
            return;
        }
        viewModel_.cancel();
    }
    viewModel_.stopPlayback();
    viewModel_.saveSettings();
    QSettings settings;
    settings.setValue(QStringLiteral("window/geometry"), saveGeometry());
    settings.setValue(QStringLiteral("window/state"), saveState());
    settings.setValue(QStringLiteral("window/docks"), docks_->saveState());
    if (settings_) {
        settings_->close();
    }
    if (reference_) {
        reference_->close();
    }
    event->accept();
}

bool audiostretch::ui::MainWindow::smokeTest()
{
    const auto menus = menuBar()->actions();
    if (menus.size() != 4 || status_->text() != QStringLiteral("Ready") || docks_->dockWidgetsMap().size() != 3) {
        return false;
    }
    showSettings();
    const bool settingsShown = settings_ && settings_->isVisible()
        && settings_->windowTitle() == QStringLiteral("Settings - %1").arg(titania::identity().name);
    settings_->close();

    showReference();
    const auto* reference = qobject_cast<QPlainTextEdit*>(reference_.data());
    const bool referenceShown = reference && reference->toPlainText().contains(QStringLiteral("--time"));
    reference_->close();

    MapsDialog maps(viewModel_, this);
    maps.show();
    const bool mapsShown = maps.isVisible();
    maps.reject();

    timeValue_->setText(QStringLiteral("x"));
    viewModel_.setTimeValue(QStringLiteral("x"));
    const bool errorShown = !viewModel_.timeError().isEmpty() && timeError_->isVisible();
    viewModel_.setTimeValue(QStringLiteral("5"));
    const bool errorCleared = !timeError_->isVisible();
    return settingsShown && referenceShown && mapsShown && errorShown && errorCleared;
}
