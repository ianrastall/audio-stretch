#include "maps_dialog.hpp"

#include "widgets.hpp"

#include <audiostretch/main_view_model.hpp>
#include <audiostretch/maps_view_model.hpp>

#include <titania/application.hpp>
#include <titania/icons.hpp>

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QTableView>
#include <QVBoxLayout>

#include <algorithm>

namespace {

constexpr qint64 max_map_bytes = 16 * 1024 * 1024;
const QString map_filter = QStringLiteral("Map files (*.txt *.map);;All files (*)");

}

audiostretch::ui::MapsDialog::MapsDialog(MainViewModel& main, QWidget* parent)
    : QDialog(parent)
    , model_(new MapsViewModel(main, this))
    , lastFolder_(main.lastFolder())
{
    setWindowTitle(QStringLiteral("Edit maps - %1").arg(titania::identity().name));
    resize(760, 640);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 24, 24, 24);
    layout->setSpacing(8);

    source_ = new QLabel(this);
    source_->setWordWrap(true);
    source_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(source_);

    auto* choices = new QHBoxLayout;
    choices->setSpacing(8);
    kind_ = new QComboBox(this);
    kind_->addItem(QStringLiteral("Time map"), static_cast<int>(MapKind::time));
    kind_->addItem(QStringLiteral("Pitch map (semitones)"), static_cast<int>(MapKind::pitch));
    kind_->addItem(QStringLiteral("Frequency map (ratio)"), static_cast<int>(MapKind::frequency));
    units_ = new QComboBox(this);
    units_->addItem(QStringLiteral("Positions in seconds"), true);
    units_->addItem(QStringLiteral("Positions in sample frames"), false);
    choices->addWidget(new QLabel(QStringLiteral("Map"), this));
    choices->addWidget(kind_, 1);
    choices->addSpacing(16);
    choices->addWidget(new QLabel(QStringLiteral("Units"), this));
    choices->addWidget(units_, 1);
    layout->addLayout(choices);

    hint_ = new QLabel(this);
    hint_->setWordWrap(true);
    layout->addWidget(hint_);

    table_ = new QTableView(this);
    table_->setModel(model_);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setAlternatingRowColors(true);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table_->verticalHeader()->hide();
    layout->addWidget(table_, 3);

    auto* rows = new QHBoxLayout;
    rows->setSpacing(8);
    auto* add = new QPushButton(titania::fluentIcon(titania::glyph::add), QStringLiteral("Add row"), this);
    auto* remove = new QPushButton(titania::fluentIcon(titania::glyph::remove), QStringLiteral("Remove rows"), this);
    import_ = new QPushButton(QStringLiteral("Import…"), this);
    export_ = new QPushButton(QStringLiteral("Export…"), this);
    auto* check = new QPushButton(QStringLiteral("Check"), this);
    for (QPushButton* button : {add, remove, import_, export_, check}) {
        button->setAutoDefault(false);
    }
    rows->addWidget(add);
    rows->addWidget(remove);
    rows->addStretch(1);
    rows->addWidget(import_);
    rows->addWidget(export_);
    rows->addWidget(check);
    layout->addLayout(rows);

    status_ = new QLabel(this);
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(status_);

    preview_ = new QPlainTextEdit(this);
    preview_->setReadOnly(true);
    preview_->setFont(fixedFont());
    preview_->setPlaceholderText(QStringLiteral("Check shows the map as it will be passed to Rubber Band."));
    layout->addWidget(preview_, 2);

    auto* buttons = new QDialogButtonBox(this);
    QPushButton* apply = buttons->addButton(QStringLiteral("Apply"), QDialogButtonBox::AcceptRole);
    buttons->addButton(QDialogButtonBox::Cancel);
    apply->setAutoDefault(false);
    layout->addWidget(buttons);

    connect(kind_, &QComboBox::currentIndexChanged, this, [this] {
        model_->setKind(static_cast<MapKind>(kind_->currentData().toInt()));
    });
    connect(units_, &QComboBox::currentIndexChanged, this, [this] { model_->setSeconds(units_->currentData().toBool()); });
    connect(add, &QPushButton::clicked, this, [this] {
        model_->addRow();
        const QModelIndex index = model_->index(model_->rowCount() - 1, 0);
        table_->setCurrentIndex(index);
        table_->edit(index);
    });
    connect(remove, &QPushButton::clicked, this, &MapsDialog::removeSelected);
    connect(import_, &QPushButton::clicked, this, &MapsDialog::importFile);
    connect(export_, &QPushButton::clicked, this, &MapsDialog::exportFile);
    connect(check, &QPushButton::clicked, this, [this] { model_->validate(); });
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        if (model_->apply()) {
            accept();
        }
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(model_, &MapsViewModel::stateChanged, this, &MapsDialog::refresh);
    connect(model_, &QAbstractItemModel::modelReset, this, &MapsDialog::refresh);

    model_->reset();
    kind_->setCurrentIndex(kind_->findData(static_cast<int>(model_->kind())));
    refresh();
}

audiostretch::ui::MapsDialog::~MapsDialog() = default;

void audiostretch::ui::MapsDialog::refresh()
{
    source_->setText(model_->sourceText());
    hint_->setText(model_->unitsHint());
    const int kind = kind_->findData(static_cast<int>(model_->kind()));
    if (kind_->currentIndex() != kind) {
        const QSignalBlocker block(kind_);
        kind_->setCurrentIndex(kind);
    }
    const int units = units_->findData(model_->seconds());
    if (units_->currentIndex() != units) {
        const QSignalBlocker block(units_);
        units_->setCurrentIndex(units);
    }
    if (model_->statusIsError()) {
        setErrorText(status_, model_->status());
    } else {
        status_->setTextFormat(Qt::PlainText);
        status_->setText(model_->status());
        status_->setVisible(!model_->status().isEmpty());
    }
    preview_->setPlainText(model_->normalizedPreview());
}

void audiostretch::ui::MapsDialog::removeSelected()
{
    std::vector<int> rows;
    const auto selected = table_->selectionModel()->selectedRows();
    for (const QModelIndex& index : selected) {
        rows.push_back(index.row());
    }
    if (rows.empty() && table_->currentIndex().isValid()) {
        rows.push_back(table_->currentIndex().row());
    }
    model_->removeRows(std::move(rows));
}

void audiostretch::ui::MapsDialog::importFile()
{
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Import map"), lastFolder_, map_filter);
    if (path.isEmpty()) {
        return;
    }
    lastFolder_ = QFileInfo(path).absolutePath();
    import_->setEnabled(false);
    export_->setEnabled(false);
    io_ = std::jthread([this, path] {
        QString text;
        QString failure;
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            failure = QStringLiteral("%1 could not be read: %2").arg(QFileInfo(path).fileName(), file.errorString());
        } else if (file.size() > max_map_bytes) {
            failure = QStringLiteral("%1 is larger than 16 MB and is not a map file.").arg(QFileInfo(path).fileName());
        } else {
            text = QString::fromUtf8(file.readAll());
        }
        QMetaObject::invokeMethod(this, [this, text, failure] {
            import_->setEnabled(true);
            export_->setEnabled(true);
            const QString error = failure.isEmpty() ? model_->importText(text) : failure;
            if (!error.isEmpty()) {
                setErrorText(status_, error);
            }
        }, Qt::QueuedConnection);
    });
}

void audiostretch::ui::MapsDialog::exportFile()
{
    const auto text = model_->exportText();
    if (!text) {
        return;
    }
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Export map"), lastFolder_, map_filter);
    if (path.isEmpty()) {
        return;
    }
    lastFolder_ = QFileInfo(path).absolutePath();
    import_->setEnabled(false);
    export_->setEnabled(false);
    io_ = std::jthread([this, path, data = text->toUtf8()] {
        QSaveFile file(path);
        QString message;
        bool failed = false;
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
            failed = true;
            message = QStringLiteral("%1 could not be written: %2").arg(QFileInfo(path).fileName(), file.errorString());
        } else {
            message = QStringLiteral("Exported %1").arg(QFileInfo(path).fileName());
        }
        QMetaObject::invokeMethod(this, [this, message, failed] {
            import_->setEnabled(true);
            export_->setEnabled(true);
            if (failed) {
                setErrorText(status_, message);
            } else {
                status_->setTextFormat(Qt::PlainText);
                status_->setText(message);
                status_->show();
            }
        }, Qt::QueuedConnection);
    });
}
