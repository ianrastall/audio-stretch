#include "widgets.hpp"

#include <titania/theme.hpp>

#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QEvent>
#include <QFont>
#include <QLabel>
#include <QScrollBar>

namespace {

// Passes the wheel to the scrolling page unless the control has focus.
class WheelGuard final : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Wheel) {
            if (const auto* widget = qobject_cast<QWidget*>(watched); widget && !widget->hasFocus()) {
                // Ignored and filtered: Qt offers the event to the parents, so the page scrolls.
                event->ignore();
                return true;
            }
        }
        return QObject::eventFilter(watched, event);
    }
};

}

void audiostretch::ui::guardWheel(QWidget* page)
{
    auto* guard = new WheelGuard(page);
    for (QWidget* widget : page->findChildren<QWidget*>()) {
        const bool slider = qobject_cast<QAbstractSlider*>(widget) && !qobject_cast<QScrollBar*>(widget);
        if (slider || qobject_cast<QComboBox*>(widget) || qobject_cast<QAbstractSpinBox*>(widget)) {
            widget->setFocusPolicy(Qt::StrongFocus);
            widget->installEventFilter(guard);
        }
    }
}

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
