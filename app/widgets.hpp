#pragma once

#include <QString>
#include <QWidget>

#include <utility>
#include <vector>

class QFont;
class QGridLayout;
class QLabel;

namespace audiostretch::ui {

// Cascadia Mono, falling back to Consolas, at the system size (style.md section 3).
[[nodiscard]] QFont fixedFont();

// A word-wrapped caption that shows text in the titania-ui error color, or hides when empty.
[[nodiscard]] QLabel* errorCaption(QWidget* parent);
void setErrorText(QLabel* caption, const QString& text);

// Lets the mouse wheel scroll `page` over its dropdowns, spin boxes and sliders: they take the
// wheel only after a click or Tab has given them focus.
void guardWheel(QWidget* page);

// Groups laid out two to a row, each pair side by side, or one under another when the page is
// narrower than `twoColumnWidth`. Margins 12, spacing 16 (style.md section 4).
class PairedColumns final : public QWidget {
public:
    explicit PairedColumns(int twoColumnWidth, QWidget* parent = nullptr);

    void addPair(QWidget* left, QWidget* right);
    [[nodiscard]] int columns() const noexcept { return columns_; }

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void arrange(int columns);

    QGridLayout* grid_;
    std::vector<std::pair<QWidget*, QWidget*>> pairs_;
    int twoColumnWidth_;
    int columns_ = 0;
};

}
