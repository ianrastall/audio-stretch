#pragma once

#include <QString>

class QFont;
class QLabel;
class QWidget;

namespace audiostretch::ui {

// Cascadia Mono, falling back to Consolas, at the system size (style.md section 3).
[[nodiscard]] QFont fixedFont();

// A word-wrapped caption that shows text in the titania-ui error color, or hides when empty.
[[nodiscard]] QLabel* errorCaption(QWidget* parent);
void setErrorText(QLabel* caption, const QString& text);

// Lets the mouse wheel scroll `page` over its dropdowns, spin boxes and sliders: they take the
// wheel only after a click or Tab has given them focus.
void guardWheel(QWidget* page);

}
