#pragma once

#include <audiostretch/model.hpp>

#include <QAbstractTableModel>
#include <QString>

#include <array>
#include <vector>

namespace audiostretch {

class MainViewModel;

// The map editor: editable rows of source position and destination, semitone shift or frequency
// ratio. Each map kind keeps its own draft while the editor is open; Apply selects one kind.
// Rows hold exactly what was typed; the core parses and validates them.
class MapsViewModel final : public QAbstractTableModel {
    Q_OBJECT

public:
    explicit MapsViewModel(MainViewModel& main, QObject* parent = nullptr);

    // Loads the main window's maps, bound to its current source.
    void reset();

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    [[nodiscard]] Qt::ItemFlags flags(const QModelIndex& index) const override;
    bool setData(const QModelIndex& index, const QVariant& value, int role) override;

    [[nodiscard]] MapKind kind() const { return kind_; }
    void setKind(MapKind kind);
    [[nodiscard]] bool seconds() const { return seconds_; }
    // Converts the typed positions between sample frames and seconds.
    void setSeconds(bool seconds);

    void addRow();
    void removeRows(std::vector<int> rows);
    // Replaces this kind's rows with native two-column text. Returns an error message, or empty.
    QString importText(const QString& text);
    // This kind's rows as native text, or nothing (with status() explaining) when invalid.
    [[nodiscard]] std::optional<QString> exportText();

    // Parses and validates the rows; updates status() and the normalized preview.
    bool validate();
    // Validates, then hands the selected kind to the main window and clears the other kinds.
    bool apply();

    [[nodiscard]] QString status() const { return status_; }
    [[nodiscard]] bool statusIsError() const { return statusIsError_; }
    [[nodiscard]] QString normalizedPreview() const { return preview_; }
    [[nodiscard]] QString sourceText() const;
    [[nodiscard]] QString unitsHint() const;

signals:
    void stateChanged();

private:
    struct Row {
        QString position;
        QString value;
    };
    [[nodiscard]] std::vector<Row>& rows() { return drafts_[static_cast<std::size_t>(kind_)]; }
    [[nodiscard]] const std::vector<Row>& rows() const { return drafts_[static_cast<std::size_t>(kind_)]; }
    [[nodiscard]] std::optional<Maps> parse(QString* error) const;
    void setStatus(const QString& status, bool error);

    MainViewModel& main_;
    std::array<std::vector<Row>, 3> drafts_;
    MapKind kind_ = MapKind::time;
    bool seconds_ = true;
    QString status_;
    bool statusIsError_ = false;
    QString preview_;
};

// The supplied Rubber Band 4.0.0 manual (XML) as readable text, headed by the linked library versions.
[[nodiscard]] QString formatReference(const QByteArray& xml);

}
