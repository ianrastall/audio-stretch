#include <audiostretch/reference.hpp>

#include <audiostretch/media.hpp>
#include <audiostretch/render.hpp>

#include <QSet>
#include <QXmlStreamReader>

#include <string_view>

namespace audiostretch {

namespace {

QString fromUtf8(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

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