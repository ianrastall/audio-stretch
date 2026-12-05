#include "widgets.hpp"

#include <titania/theme.hpp>

#include <QApplication>
#include <QFont>
#include <QLabel>

QFont audiostretch::ui::fixedFont()
{
    QFont font = QApplication::font();
    font.setFamilies({QStringLiteral("Cascadia Mono"), QStringLiteral("Consolas")});
    font.setStyleHint(QFont::Monospace);
    return font;
}

QLabel* audiostretch::ui::errorCaption(QWidget* parent)
{
    auto* label = new QLabel(parent);
    label->setWordWrap(true);
    label->setTextFormat(Qt::RichText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->hide();
    return label;
}

void audiostretch::ui::setErrorText(QLabel* caption, const QString& text)
{
    if (text.isEmpty()) {
        caption->clear();
        caption->hide();
        return;
    }
    caption->setTextFormat(Qt::RichText);
    caption->setText(QStringLiteral("<span style=\"color:%1\">%2</span>")
                         .arg(QColor(titania::colors::error).name(), text.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>"))));
    caption->show();
}
