#pragma once

#include <QDialog>

#include <thread>

class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTableView;

namespace audiostretch {
class MainViewModel;
class MapsViewModel;
}

namespace audiostretch::ui {

// Audio > Edit maps…: one map kind at a time, typed in a table or imported from a two-column
// text file. Apply hands the selected kind to the main window; Cancel leaves its maps unchanged.
class MapsDialog final : public QDialog {
    Q_OBJECT

public:
    explicit MapsDialog(MainViewModel& main, QWidget* parent = nullptr);
    ~MapsDialog() override;

private:
    void refresh();
    void importFile();
    void exportFile();
    void removeSelected();

    MapsViewModel* model_ = nullptr;
    QComboBox* kind_ = nullptr;
    QComboBox* units_ = nullptr;
    QLabel* source_ = nullptr;
    QLabel* hint_ = nullptr;
    QTableView* table_ = nullptr;
    QLabel* status_ = nullptr;
    QPlainTextEdit* preview_ = nullptr;
    QPushButton* import_ = nullptr;
    QPushButton* export_ = nullptr;
    QString lastFolder_;
    std::jthread io_;
};

}
