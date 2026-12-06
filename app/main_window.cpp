#include "main_window.hpp"

#include "widgets.hpp"

#include <audiostretch/main_view_model.hpp>
#include <audiostretch/reference.hpp>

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
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QTextCursor>
#include <QToolBar>
#include <QVBoxLayout>
#include <QWheelEvent>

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

// m:ss, or h:mm:ss from an hour.
QString clockText(double seconds)
{
    const auto total = static_cast<long long>(std::max(0.0, seconds));
    if (total >= 3600) {
        return QStringLiteral("%1:%2:%3").arg(total / 3600).arg(total / 60 % 60, 2, 10, QLatin1Char('0')).arg(total % 60, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2").arg(total / 60).arg(total % 60, 2, 10, QLatin1Char('0'));
}

int milliseconds(double seconds)
{
    return static_cast<int>(std::clamp(seconds * 1000, 0.0, 2.0e9));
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
    connect(&viewModel_, &MainViewModel::planChanged, this, &MainWindow::refreshPlan);
    connect(&viewModel_, &MainViewModel::jobChanged, this, &MainWindow::refreshJob);
    connect(&viewModel_, &MainViewModel::playbackChanged, this, &MainWindow::refreshPlayback);
    // Only new lines are added: replacing the whole text on every line stalls the window when
    // Rubber Band writes diagnostics for every block.
    connect(&viewModel_, &MainViewModel::logAppended, this, [this](const QString& text) {
        QScrollBar* bar = log_->verticalScrollBar();
        const bool atEnd = bar->value() == bar->maximum();
        QTextCursor end(log_->document());
        end.movePosition(QTextCursor::End);
        end.insertText(text.endsWith(QLatin1Char('\n')) ? text.chopped(1) : text);
        end.insertBlock();
        if (atEnd) {
            bar->setValue(bar->maximum());
        }
    });
    connect(&viewModel_, &MainViewModel::logCleared, this, [this] { log_->clear(); });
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
    // Two columns from 760 px: room for two groups of about 360 px with the margins and spacing.
    auto* content = new PairedColumns(760, scroll);
    groups_ = content;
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
    sourceLayout->addStretch(1);
    connect(open, &QPushButton::clicked, this, &MainWindow::openAudio);

    // Preview
    auto* preview = new QGroupBox(QStringLiteral("Preview"), content);
    auto* previewLayout = new QVBoxLayout(preview);
    previewLayout->setContentsMargins(12, 12, 12, 12);
    previewLayout->setSpacing(8);
    auto* transport = new QHBoxLayout;
    transport->setSpacing(8);
    previewButton_ = new QPushButton(titania::fluentIcon(titania::glyph::play), QStringLiteral("Stretched"), preview);
    originalButton_ = new QPushButton(titania::fluentIcon(titania::glyph::play), QStringLiteral("Original"), preview);
    stopButton_ = new QPushButton(titania::fluentIcon(titania::glyph::stop), QStringLiteral("Stop"), preview);
    previewButton_->setToolTip(QStringLiteral("Play the source with the settings below (Ctrl+P)"));
    originalButton_->setToolTip(QStringLiteral("Play the source unchanged (Ctrl+Shift+P)"));
    stopButton_->setToolTip(QStringLiteral("Stop playback (Ctrl+.)"));
    for (QPushButton* button : {previewButton_, originalButton_, stopButton_}) {
        button->setAutoDefault(false);
        transport->addWidget(button);
    }
    transport->addStretch(1);
    previewButton_->setCheckable(true);
    originalButton_->setCheckable(true);
    previewLayout->addLayout(transport);
    auto* seekRow = new QHBoxLayout;
    seekRow->setSpacing(8);
    position_ = new QSlider(Qt::Horizontal, preview);
    position_->setSingleStep(1000);
    position_->setPageStep(5000);
    position_->setToolTip(QStringLiteral("Position in the source"));
    positionText_ = new QLabel(preview);
    seekRow->addWidget(position_, 1);
    seekRow->addWidget(positionText_);
    previewLayout->addLayout(seekRow);
    auto* previewHelp = textLabel(preview);
    previewHelp->setText(QStringLiteral("Changes to the settings are heard while the preview plays. Switching between Stretched and "
                                        "Original (Ctrl+B) keeps the place in the source."));
    previewLayout->addWidget(previewHelp);
    previewLayout->addStretch(1);

    connect(previewButton_, &QPushButton::clicked, &viewModel_, &MainViewModel::previewStretched);
    connect(originalButton_, &QPushButton::clicked, &viewModel_, &MainViewModel::previewOriginal);
    connect(stopButton_, &QPushButton::clicked, &viewModel_, &MainViewModel::stopPlayback);
    connect(position_, &QSlider::valueChanged, this, [this](int value) {
        if (!updatingPosition_ && !position_->isSliderDown()) {
            viewModel_.seekPlayback(value / 1000.0);
        }
    });
    connect(position_, &QSlider::sliderReleased, this, [this] { viewModel_.seekPlayback(position_->value() / 1000.0); });
    connect(position_, &QSlider::sliderMoved, this, [this](int value) {
        positionText_->setText(QStringLiteral("%1 / %2").arg(clockText(value / 1000.0), clockText(viewModel_.playbackDuration())));
    });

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

    connect(pitchMode_, &QComboBox::currentIndexChanged, this, [this] {
        viewModel_.setPitchMode(static_cast<PitchMode>(pitchMode_->currentData().toInt()));
    });
    connect(pitchValue_, &QLineEdit::textEdited, &viewModel_, &MainViewModel::setPitchValue);
    connect(pitchValue_, &QLineEdit::editingFinished, this, &MainWindow::refreshTransform);
    connect(formants_, &QCheckBox::toggled, &viewModel_, &MainViewModel::setPreserveFormants);


    // Processing
    auto* processing = new QGroupBox(QStringLiteral("Processing"), content);
    auto* processingLayout = new QVBoxLayout(processing);
    processingLayout->setContentsMargins(12, 12, 12, 12);
    processingLayout->setSpacing(8);
    normalize_ = new QCheckBox(QStringLiteral("Bring the source to −16 LUFS before stretching"), processing);
    normalize_->setToolTip(QStringLiteral("Leaves headroom so the stretched audio rarely clips. A quiet source is raised only until its "
                                          "peaks reach −1 dBFS."));
    clamp_ = new QCheckBox(QStringLiteral("Ignore clipping (--ignore-clipping)"), processing);
    clamp_->setToolTip(QStringLiteral("Clamps clipped samples. When off, a render that clips starts again from the beginning at a lower "
                                      "gain."));
    realtime_ = new QCheckBox(QStringLiteral("Real-time engine"), processing);
    shortWindow_ = new QCheckBox(QStringLiteral("Short window (faster, lower quality)"), processing);
    pitchHq_ = new QCheckBox(QStringLiteral("High-quality pitch shifting"), processing);
    centreFocus_ = new QCheckBox(QStringLiteral("Centre focus for stereo sources"), processing);
    for (QCheckBox* box : {normalize_, clamp_, realtime_, shortWindow_, pitchHq_, centreFocus_}) {
        processingLayout->addWidget(box);
    }
    auto* debugRow = new QHBoxLayout;
    debugRow->setSpacing(8);
    auto* debugLabel = new QLabel(QStringLiteral("Rubber Band debug level"), processing);
    debugLevel_ = new QSpinBox(processing);
    debugLevel_->setRange(0, 3);
    debugLabel->setBuddy(debugLevel_);
    debugRow->addWidget(debugLabel);
    debugRow->addWidget(debugLevel_);
    debugRow->addStretch(1);
    processingLayout->addLayout(debugRow);
    diagnosticTicks_ = new QCheckBox(QStringLiteral("Allow the audible ticks that level 3 adds to the output"), processing);
    processingLayout->addWidget(diagnosticTicks_);
    processingLayout->addStretch(1);

    connect(realtime_, &QCheckBox::toggled, &viewModel_, &MainViewModel::setRealtime);
    connect(shortWindow_, &QCheckBox::toggled, &viewModel_, &MainViewModel::setShortWindow);
    connect(pitchHq_, &QCheckBox::toggled, &viewModel_, &MainViewModel::setPitchHq);
    connect(clamp_, &QCheckBox::toggled, &viewModel_, &MainViewModel::setClamp);
    connect(normalize_, &QCheckBox::toggled, &viewModel_, &MainViewModel::setNormalize);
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
    cdPreset_ = new QCheckBox(QStringLiteral("Always save as 16-bit, 44.1 kHz"), output);
    hiresPreset_ = new QCheckBox(QStringLiteral("Always save as 24-bit, 96 kHz"), output);
    outputForm->addRow(QString(), cdPreset_);
    outputForm->addRow(QString(), hiresPreset_);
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

    content->addPair(source, preview);
    content->addPair(time, pitch);
    content->addPair(processing, output);

    connect(container_, &QComboBox::currentIndexChanged, this, [this] {
        viewModel_.setContainer(static_cast<Container>(container_->currentData().toInt()));
    });
    connect(encoding_, &QComboBox::currentIndexChanged, this, [this] {
        viewModel_.setEncoding(static_cast<Encoding>(encoding_->currentData().toInt()));
    });
    using Preset = MainViewModel::OutputPreset;
    connect(cdPreset_, &QCheckBox::toggled, this, [this](bool on) { viewModel_.setOutputPreset(on ? Preset::cd : Preset::none); });
    connect(hiresPreset_, &QCheckBox::toggled, this, [this](bool on) { viewModel_.setOutputPreset(on ? Preset::hires : Preset::none); });
    connect(outputPath_, &QLineEdit::textEdited, &viewModel_, &MainViewModel::setOutputPath);
    connect(browseOutput_, &QPushButton::clicked, this, &MainWindow::chooseOutput);
    connect(exportButton_, &QPushButton::clicked, this, &MainWindow::exportAudio);
    connect(cancelButton_, &QPushButton::clicked, &viewModel_, &MainViewModel::cancel);
    guardWheel(content);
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
    log_->setMaximumBlockCount(5000);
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
    previewStretched_ = audio->addAction(titania::fluentIcon(titania::glyph::play), QStringLiteral("&Preview stretched"));
    previewStretched_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_P));
    previewOriginal_ = audio->addAction(QStringLiteral("Preview &original"));
    previewOriginal_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P));
    compare_ = audio->addAction(QStringLiteral("&Switch between original and stretched"));
    compare_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_B));
    playOutput_ = audio->addAction(QStringLiteral("Play o&utput"));
    stopPlayback_ = audio->addAction(titania::fluentIcon(titania::glyph::stop), QStringLiteral("S&top playback"));
    stopPlayback_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Period));
    audio->addSeparator();
    cancelRender_ = audio->addAction(titania::fluentIcon(titania::glyph::cancel), QStringLiteral("Cancel &render"));

    connect(previewStretched_, &QAction::triggered, &viewModel_, &MainViewModel::previewStretched);
    connect(previewOriginal_, &QAction::triggered, &viewModel_, &MainViewModel::previewOriginal);
    connect(compare_, &QAction::triggered, &viewModel_, &MainViewModel::toggleComparison);
    connect(playOutput_, &QAction::triggered, &viewModel_, &MainViewModel::playOutput);
    connect(stopPlayback_, &QAction::triggered, &viewModel_, &MainViewModel::stopPlayback);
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
    tools->addAction(previewStretched_);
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
    refreshPlayback();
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
    syncChecked(normalize_, viewModel_.normalize());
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
    // A preset fixes the sample format, so the list shows the preset's and cannot be changed.
    using Preset = MainViewModel::OutputPreset;
    const Preset preset = viewModel_.outputPreset();
    syncCombo(encoding_, static_cast<int>(viewModel_.effectiveEncoding()));
    encoding_->setEnabled(preset == Preset::none && !viewModel_.busy());
    syncChecked(cdPreset_, preset == Preset::cd);
    syncChecked(hiresPreset_, preset == Preset::hires);
    syncText(outputPath_, viewModel_.outputPath());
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
             realtime_, shortWindow_, pitchHq_, clamp_, normalize_, centreFocus_, debugLevel_, container_, cdPreset_, hiresPreset_,
             outputPath_, browseOutput_}) {
        field->setEnabled(!busy);
    }
    encoding_->setEnabled(!busy && viewModel_.outputPreset() == MainViewModel::OutputPreset::none);
    diagnosticTicks_->setEnabled(!busy && viewModel_.debugLevel() == 3);
    refreshCommands();
}

void audiostretch::ui::MainWindow::refreshPlayback()
{
    using Playing = MainViewModel::Playing;
    playbackStatus_->setText(viewModel_.playbackText());
    const double duration = viewModel_.playbackDuration();
    if (!position_->isSliderDown()) {
        updatingPosition_ = true;
        position_->setRange(0, milliseconds(duration));
        position_->setValue(milliseconds(viewModel_.playbackPosition()));
        updatingPosition_ = false;
        positionText_->setText(QStringLiteral("%1 / %2").arg(clockText(viewModel_.playbackPosition()), clockText(duration)));
    }
    previewButton_->setChecked(viewModel_.playing() == Playing::stretched);
    originalButton_->setChecked(viewModel_.playing() == Playing::original);
    // Position ticks arrive twenty times a second; commands change only with the playing state.
    const int state = static_cast<int>(viewModel_.playing()) * 2 + (duration > 0 ? 1 : 0);
    if (state != shownPlayback_) {
        shownPlayback_ = state;
        refreshCommands();
    }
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
    const bool playing = viewModel_.playing() != MainViewModel::Playing::none;
    previewStretched_->setEnabled(viewModel_.canPreview());
    previewButton_->setEnabled(viewModel_.canPreview());
    previewOriginal_->setEnabled(ready);
    originalButton_->setEnabled(ready);
    compare_->setEnabled(viewModel_.canPreview());
    playOutput_->setEnabled(!viewModel_.lastOutput().isEmpty() && !busy);
    stopPlayback_->setEnabled(playing);
    stopButton_->setEnabled(playing);
    position_->setEnabled(viewModel_.playbackDuration() > 0);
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
    viewModel_.openSource(path);
}

void audiostretch::ui::MainWindow::openJob()
{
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

    // Without a source there is nothing to preview.
    const bool previewIdle = !previewStretched_->isEnabled() && !previewButton_->isEnabled() && !stopButton_->isEnabled()
        && !position_->isEnabled();

    // A preset fixes the sample format; the two presets exclude each other.
    cdPreset_->setChecked(true);
    const bool cdFixed = !encoding_->isEnabled() && encoding_->currentData().toInt() == static_cast<int>(Encoding::pcm16)
        && viewModel_.outputRate() == 44100;
    hiresPreset_->setChecked(true);
    const bool presetsExclusive = !cdPreset_->isChecked() && viewModel_.outputRate() == 96000;
    hiresPreset_->setChecked(false);
    const bool presetsCleared = encoding_->isEnabled() && viewModel_.outputRate() == 0;

    // The wheel scrolls the page over an unfocused dropdown instead of changing it.
    const int timeModeBefore = timeMode_->currentIndex();
    timeMode_->clearFocus();
    QWheelEvent wheel(QPointF(5, 5), timeMode_->mapToGlobal(QPointF(5, 5)), QPoint(), QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
        Qt::NoScrollPhase, false);
    QApplication::sendEvent(timeMode_, &wheel);
    const bool wheelGuarded = timeMode_->currentIndex() == timeModeBefore;

    // The groups sit side by side in a wide pane and one under another in a narrow one.
    const auto resizeGroups = [this](QSize size) {
        QResizeEvent event(size, groups_->size());
        QApplication::sendEvent(groups_, &event);
    };
    resizeGroups(QSize(1000, 600));
    const bool sideBySide = groups_->columns() == 2;
    resizeGroups(QSize(600, 600));
    const bool stacked = groups_->columns() == 1;
    resizeGroups(groups_->size());

    timeValue_->setText(QStringLiteral("x"));
    viewModel_.setTimeValue(QStringLiteral("x"));
    const bool errorShown = !viewModel_.timeError().isEmpty() && timeError_->isVisible();
    viewModel_.setTimeValue(QStringLiteral("5"));
    const bool errorCleared = !timeError_->isVisible();
    return settingsShown && referenceShown && previewIdle && cdFixed && presetsExclusive && presetsCleared && wheelGuarded && sideBySide
        && stacked && errorShown && errorCleared;
}
