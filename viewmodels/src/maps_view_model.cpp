#include <audiostretch/maps_view_model.hpp>

#include <audiostretch/main_view_model.hpp>
#include <audiostretch/media.hpp>
#include <audiostretch/render.hpp>
#include <audiostretch/transform.hpp>

#include <QSet>
#include <QXmlStreamReader>

#include <algorithm>

namespace audiostretch {

namespace {

QString fromUtf8(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

QString positionText(std::uint64_t frame, bool seconds, std::uint32_t rate)
{
    return seconds ? fromUtf8(format_number(static_cast<double>(frame) / rate)) : QString::number(frame);
}

}

MapsViewModel::MapsViewModel(MainViewModel& main, QObject* parent)
    : QAbstractTableModel(parent)
    , main_(main)
{
}

void MapsViewModel::reset()
{
    beginResetModel();
    for (auto& draft : drafts_) {
        draft.clear();
    }
    seconds_ = true;
    const Maps& maps = main_.maps();
    const std::uint32_t rate = main_.sourceInfo() ? main_.sourceInfo()->sample_rate : 0;
    kind_ = MapKind::time;
    if (rate > 0) {
        for (const TimeAnchor& point : maps.time_points) {
            drafts_[0].push_back({ positionText(point.source_frame, true, rate), positionText(point.target_frame, true, rate) });
        }
        const auto pitch = static_cast<std::size_t>(maps.pitch_kind == MapKind::frequency ? MapKind::frequency : MapKind::pitch);
        for (const PitchAnchor& point : maps.pitch_points) {
            drafts_[pitch].push_back({ positionText(point.source_frame, true, rate), fromUtf8(format_number(point.value)) });
        }
        if (!maps.pitch_points.empty()) {
            kind_ = static_cast<MapKind>(pitch);
        }
    }
    endResetModel();
    preview_.clear();
    setStatus({}, false);
    if (!rows().empty()) {
        validate();
    }
}

int MapsViewModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(rows().size());
}

int MapsViewModel::columnCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : 2;
}

QVariant MapsViewModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() >= rowCount() || (role != Qt::DisplayRole && role != Qt::EditRole)) {
        return {};
    }
    const Row& row = rows()[static_cast<std::size_t>(index.row())];
    return index.column() == 0 ? row.position : row.value;
}

QVariant MapsViewModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (role != Qt::DisplayRole) {
        return {};
    }
    if (orientation == Qt::Vertical) {
        return section + 1;
    }
    const QString units = seconds_ ? QStringLiteral("seconds") : QStringLiteral("frames");
    if (section == 0) {
        return QStringLiteral("Source position (%1)").arg(units);
    }
    switch (kind_) {
    case MapKind::time:
        return QStringLiteral("Output position (%1)").arg(units);
    case MapKind::pitch:
        return QStringLiteral("Shift (semitones)");
    case MapKind::frequency:
        return QStringLiteral("Frequency ratio");
    }
    return {};
}

Qt::ItemFlags MapsViewModel::flags(const QModelIndex& index) const
{
    return index.isValid() ? Qt::ItemIsSelectable | Qt::ItemIsEnabled | Qt::ItemIsEditable : Qt::NoItemFlags;
}

bool MapsViewModel::setData(const QModelIndex& index, const QVariant& value, int role)
{
    if (!index.isValid() || role != Qt::EditRole || index.row() >= rowCount()) {
        return false;
    }
    Row& row = rows()[static_cast<std::size_t>(index.row())];
    (index.column() == 0 ? row.position : row.value) = value.toString().trimmed();
    emit dataChanged(index, index);
    preview_.clear();
    setStatus({}, false);
    return true;
}

void MapsViewModel::setKind(MapKind kind)
{
    if (kind == kind_) {
        return;
    }
    beginResetModel();
    kind_ = kind;
    endResetModel();
    emit headerDataChanged(Qt::Horizontal, 0, 1);
    preview_.clear();
    setStatus({}, false);
}

void MapsViewModel::setSeconds(bool seconds)
{
    if (seconds == seconds_) {
        return;
    }
    const std::uint32_t rate = main_.sourceInfo() ? main_.sourceInfo()->sample_rate : 0;
    if (rate > 0) {
        for (std::size_t kind = 0; kind < drafts_.size(); ++kind) {
            for (Row& row : drafts_[kind]) {
                const auto convert = [&](QString& text) {
                    if (const auto frame = parse_coordinate(text.toStdString(), seconds_, rate)) {
                        text = positionText(*frame, seconds, rate);
                    }
                };
                convert(row.position);
                if (kind == static_cast<std::size_t>(MapKind::time)) {
                    convert(row.value);
                }
            }
        }
    }
    beginResetModel();
    seconds_ = seconds;
    endResetModel();
    emit headerDataChanged(Qt::Horizontal, 0, 1);
    emit stateChanged();
}

void MapsViewModel::addRow()
{
    const int row = rowCount();
    beginInsertRows({}, row, row);
    rows().push_back({});
    endInsertRows();
    emit stateChanged();
}

void MapsViewModel::removeRows(std::vector<int> selected)
{
    std::ranges::sort(selected, std::greater<>());
    const auto unique = std::ranges::unique(selected);
    selected.erase(unique.begin(), unique.end());
    for (const int row : selected) {
        if (row >= 0 && row < rowCount()) {
            beginRemoveRows({}, row, row);
            rows().erase(rows().begin() + row);
            endRemoveRows();
        }
    }
    preview_.clear();
    setStatus({}, false);
}

std::optional<Maps> MapsViewModel::parse(QString* error) const
{
    const auto& info = main_.sourceInfo();
    if (!info) {
        *error = QStringLiteral("Open the source audio before editing maps.");
        return std::nullopt;
    }
    QString text;
    for (const Row& row : rows()) {
        text += row.position + QLatin1Char(' ') + row.value + QLatin1Char('\n');
    }
    auto maps = import_map(text.toStdString(), kind_, seconds_, bind_maps(*info), *info);
    if (!maps) {
        *error = fromUtf8(maps.error());
        return std::nullopt;
    }
    return std::move(*maps);
}

QString MapsViewModel::importText(const QString& text)
{
    const auto& info = main_.sourceInfo();
    if (!info) {
        return QStringLiteral("Open the source audio before importing a map.");
    }
    // Validate first, in the chosen units, so a bad file leaves the rows as they were.
    const auto maps = import_map(text.toStdString(), kind_, seconds_, bind_maps(*info), *info);
    if (!maps) {
        return fromUtf8(maps.error());
    }
    beginResetModel();
    rows().clear();
    if (kind_ == MapKind::time) {
        for (const TimeAnchor& point : maps->time_points) {
            rows().push_back({ positionText(point.source_frame, seconds_, info->sample_rate), positionText(point.target_frame, seconds_, info->sample_rate) });
        }
    } else {
        for (const PitchAnchor& point : maps->pitch_points) {
            rows().push_back({ positionText(point.source_frame, seconds_, info->sample_rate), fromUtf8(format_number(point.value)) });
        }
    }
    endResetModel();
    validate();
    return {};
}

std::optional<QString> MapsViewModel::exportText()
{
    QString error;
    const auto maps = parse(&error);
    if (!maps) {
        setStatus(error, true);
        return std::nullopt;
    }
    return fromUtf8(export_map(*maps, kind_, seconds_));
}

bool MapsViewModel::validate()
{
    QString error;
    const auto maps = parse(&error);
    preview_.clear();
    if (!maps) {
        setStatus(error, true);
        return false;
    }
    auto request = main_.request();
    if (!request) {
        setStatus(QStringLiteral("Correct the time and pitch settings in the main window first."), true);
        return false;
    }
    request->maps = *maps;
    const auto planned = plan(*request, *main_.sourceInfo());
    if (!planned) {
        setStatus(fromUtf8(planned.error()), true);
        return false;
    }
    preview_ = fromUtf8(kind_ == MapKind::time ? export_time_map(planned->time_map) : export_pitch_map(planned->pitch_map));
    const std::size_t count = kind_ == MapKind::time ? maps->time_points.size() : maps->pitch_points.size();
    setStatus(count == 0 ? QStringLiteral("No rows. Apply clears the maps.") : QStringLiteral("Valid: %1 row(s).").arg(count), false);
    return true;
}

bool MapsViewModel::apply()
{
    if (!validate()) {
        return false;
    }
    QString error;
    const auto maps = parse(&error);
    if (!maps || maps->empty()) {
        main_.clearMaps();
    } else {
        main_.setMaps(*maps);
    }
    setStatus(QStringLiteral("Applied to the main window."), false);
    return true;
}

void MapsViewModel::setStatus(const QString& status, bool error)
{
    status_ = status;
    statusIsError_ = error;
    emit stateChanged();
}

QString MapsViewModel::sourceText() const
{
    const auto& info = main_.sourceInfo();
    if (!info) {
        return QStringLiteral("No source audio is open.");
    }
    return QStringLiteral("Bound to %1 · %2 Hz · %3 frames").arg(main_.sourcePath()).arg(info->sample_rate).arg(info->frame_count);
}

QString MapsViewModel::unitsHint() const
{
    switch (kind_) {
    case MapKind::time:
        return QStringLiteral("Time anchors move source positions to output positions; offline processing. The Time setting fixes the "
                              "total duration, and the origin 0 → 0 is implicit.");
    case MapKind::pitch:
        return QStringLiteral("Semitone shifts relative to the initial pitch, from each position onward. Forces real-time processing.");
    case MapKind::frequency:
        return QStringLiteral("Frequency multipliers relative to the initial pitch, from each position onward. Forces real-time processing.");
    }
    return {};
}

QString formatReference(const QByteArray& xml)
{
    QString out = QStringLiteral("AudioStretch links Rubber Band %1 and processes with its R3 (Finer) engine, reproducing the "
                                 "rubberband-r3 utility's file loop. The manual below describes that utility; options for the R2 "
                                 "engine and ignored compatibility switches have no controls in AudioStretch.\n\nLinked libraries: "
                                 "Rubber Band %1")
                      .arg(fromUtf8(rubberband_version()));
    for (const std::string& version : ffmpeg_versions()) {
        out += QStringLiteral(" · ") + fromUtf8(version);
    }
    out += QLatin1Char('\n');

    static const QSet<QString> skipped { QStringLiteral("navigation"), QStringLiteral("local-artifact"), QStringLiteral("index"),
        QStringLiteral("relationship-graph"), QStringLiteral("sources"), QStringLiteral("last-verified"), QStringLiteral("document-status"),
        QStringLiteral("author") };
    static const QSet<QString> blocks { QStringLiteral("subtitle"), QStringLiteral("abstract"), QStringLiteral("summary"),
        QStringLiteral("detail"), QStringLiteral("note"), QStringLiteral("description"), QStringLiteral("item"), QStringLiteral("syntax"),
        QStringLiteral("command"), QStringLiteral("formula"), QStringLiteral("status"), QStringLiteral("warning"), QStringLiteral("effect"),
        QStringLiteral("interaction"), QStringLiteral("usage"), QStringLiteral("default"), QStringLiteral("definition"),
        QStringLiteral("term"), QStringLiteral("problem"), QStringLiteral("cause"), QStringLiteral("resolution"), QStringLiteral("rule"),
        QStringLiteral("level"), QStringLiteral("stage"), QStringLiteral("outcome"), QStringLiteral("error-text"), QStringLiteral("scope"),
        QStringLiteral("exit-behavior") };

    QXmlStreamReader reader(xml);
    QString line;
    int skipDepth = 0;
    int indent = 0;
    const auto flush = [&] {
        const QString text = line.simplified();
        if (!text.isEmpty()) {
            out += QString(indent * 2, QLatin1Char(' ')) + text + QLatin1Char('\n');
        }
        line.clear();
    };
    while (!reader.atEnd()) {
        reader.readNext();
        const QString name = reader.name().toString();
        if (reader.isStartElement()) {
            if (skipDepth > 0 || skipped.contains(name)) {
                ++skipDepth;
                continue;
            }
            if (name == QLatin1String("title")) {
                flush();
                out += QLatin1Char('\n');
            } else if (name == QLatin1String("category")) {
                flush();
                out += QLatin1Char('\n') + reader.attributes().value(QLatin1String("name")).toString() + QLatin1Char('\n');
            } else if (name == QLatin1String("option")) {
                flush();
                const auto attributes = reader.attributes();
                QString heading = attributes.value(QLatin1String("long")).toString();
                if (const auto shortName = attributes.value(QLatin1String("short")); !shortName.isEmpty()) {
                    heading += QStringLiteral(", ") + shortName.toString();
                }
                if (const auto argument = attributes.value(QLatin1String("argument")); !argument.isEmpty() && argument != QLatin1String("none")) {
                    heading += QLatin1Char(' ') + argument.toString();
                }
                out += QLatin1Char('\n') + heading + QLatin1Char('\n');
                indent = 1;
            } else if (blocks.contains(name)) {
                flush();
            }
        } else if (reader.isEndElement()) {
            if (skipDepth > 0) {
                --skipDepth;
                continue;
            }
            if (name == QLatin1String("option")) {
                flush();
                indent = 0;
            } else if (name == QLatin1String("title") || blocks.contains(name)) {
                flush();
            }
        } else if (reader.isCharacters() && skipDepth == 0) {
            line += reader.text().toString() + QLatin1Char(' ');
        }
    }
    flush();
    if (reader.hasError()) {
        out += QStringLiteral("\nThe manual could not be read completely: %1\n").arg(reader.errorString());
    }
    return out;
}

}
