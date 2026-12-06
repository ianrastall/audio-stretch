#include "widgets.hpp"

#include <titania/theme.hpp>

#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QEvent>
#include <QFont>
#include <QGridLayout>
#include <QLabel>
#include <QResizeEvent>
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

audiostretch::ui::PairedColumns::PairedColumns(int twoColumnWidth, QWidget* parent)
    : QWidget(parent)
    , grid_(new QGridLayout(this))
    , twoColumnWidth_(twoColumnWidth)
{
    grid_->setContentsMargins(12, 12, 12, 12);
    grid_->setSpacing(16);
}

void audiostretch::ui::PairedColumns::addPair(QWidget* left, QWidget* right)
{
    left->setParent(this);
    right->setParent(this);
    pairs_.emplace_back(left, right);
    columns_ = 0;
    arrange(width() >= twoColumnWidth_ ? 2 : 1);
}

void audiostretch::ui::PairedColumns::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    arrange(event->size().width() >= twoColumnWidth_ ? 2 : 1);
}

void audiostretch::ui::PairedColumns::arrange(int columns)
{
    if (columns == columns_) {
        return;
    }
    columns_ = columns;
    for (const auto& [left, right] : pairs_) {
        grid_->removeWidget(left);
        grid_->removeWidget(right);
    }
    for (int row = 0; row < grid_->rowCount(); ++row) {
        grid_->setRowStretch(row, 0);
    }
    int row = 0;
    for (const auto& [left, right] : pairs_) {
        if (columns == 2) {
            grid_->addWidget(left, row, 0);
            grid_->addWidget(right, row, 1);
            ++row;
        } else {
            grid_->addWidget(left, row++, 0, 1, 2);
            grid_->addWidget(right, row++, 0, 1, 2);
        }
    }
    grid_->setColumnStretch(0, 1);
    grid_->setColumnStretch(1, columns == 2 ? 1 : 0);
    // Spare height goes below the last row, so the groups keep their natural height.
    grid_->setRowStretch(row, 1);
}
