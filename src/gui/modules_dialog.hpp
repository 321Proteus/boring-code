#pragma once

#include "project/project.hpp"
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <functional>
#include <set>
#include <vector>

// Lets the user choose which module files the project should hold itself, and which are only referenced
class ModulesDialog : public QDialog {
    Q_OBJECT
public:
    explicit ModulesDialog(std::vector<BCFileEntry> files, QWidget* parent = nullptr)
        : QDialog(parent), entries(std::move(files)) {

        setWindowTitle("Modules in the project");
        resize(820, 520);

        QVBoxLayout* layout = new QVBoxLayout(this);
        layout->addWidget(new QLabel("Files in the project keep working when the originals move or change. "
            "The others are read from their paths."));

        table = new QTableWidget(0, 5, this);
        table->setHorizontalHeaderLabels({ "", "Module", "State", "Size", "Path" });
        table->verticalHeader()->hide();
        table->setSelectionMode(QAbstractItemView::NoSelection);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
        table->setColumnWidth(0, 28);
        table->setColumnWidth(1, 200);
        table->setColumnWidth(2, 110);
        table->setColumnWidth(3, 90);

        for (const BCFileEntry& e : entries) {
            const int row = table->rowCount();
            table->insertRow(row);

            QTableWidgetItem* check = new QTableWidgetItem;
            check->setFlags(Qt::ItemIsUserCheckable | (e.readable && !e.locked ? Qt::ItemIsEnabled : Qt::NoItemFlags));
            check->setCheckState(e.embedded ? Qt::Checked : Qt::Unchecked);
            table->setItem(row, 0, check);

            const char* state = e.locked ? "In the project (only copy)" : e.embedded ? "In the project"
                : e.readable ? "Referenced" : "Missing";
            QString name = QString::fromStdString(e.name);
            if (e.main) name += " (main)";
            table->setItem(row, 1, new QTableWidgetItem(name));
            table->setItem(row, 2, new QTableWidgetItem(state));
            table->setItem(row, 3, new QTableWidgetItem(e.readable ? size_text(e.packed_size) : QString("-")));
            table->setItem(row, 4, new QTableWidgetItem(QString::fromStdString(e.path)));

            for (int column = 1; column < 5; column++)
                if (!e.readable) table->item(row, column)->setForeground(Qt::gray);
        }
        layout->addWidget(table);

        QHBoxLayout* presets = new QHBoxLayout;
        presets->addWidget(new QLabel("Select:"));
        add_preset(presets, "Main only", [](const BCFileEntry& e) { return e.main; });
        add_preset(presets, "User code only", [](const BCFileEntry& e) { return !e.system; });
        add_preset(presets, "All", [](const BCFileEntry&) { return true; });
        add_preset(presets, "None", [](const BCFileEntry&) { return false; });
        presets->addStretch();
        layout->addLayout(presets);

        summary = new QLabel(this);
        layout->addWidget(summary);

        QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        layout->addWidget(buttons);

        connect(table, &QTableWidget::itemChanged, this, [this]() { updateSummary(); });
        updateSummary();
    }

    std::set<int64_t> selection() const {
        std::set<int64_t> ids;
        for (size_t i = 0; i < entries.size(); i++)
            if (table->item((int)i, 0)->checkState() == Qt::Checked) ids.insert(entries[i].id);
        return ids;
    }

private:
    static QString size_text(uint64_t bytes) {
        const double kb = bytes / 1024.0;
        if (kb < 1024) return QString::number(kb, 'f', 1) + " KB";
        return QString::number(kb / 1024.0, 'f', 1) + " MB";
    }

    // What the project would grow by, or shrink by if negative
    qint64 change_for(const std::function<bool(const BCFileEntry&)>& chosen) const {
        qint64 change = 0;
        for (const BCFileEntry& e : entries) {
            const bool want = e.locked || (e.readable && chosen(e));
            if (want && !e.embedded) change += (qint64)e.packed_size;
            if (!want && e.embedded) change -= (qint64)e.packed_size;
        }
        return change;
    }

    static QString change_text(qint64 change) {
        return QString(change < 0 ? "-" : "+") + size_text((uint64_t)(change < 0 ? -change : change));
    }

    void add_preset(QHBoxLayout* row, const QString& label, std::function<bool(const BCFileEntry&)> chosen) {
        QPushButton* button = new QPushButton(QString("%1 (%2)").arg(label, change_text(change_for(chosen))), this);
        row->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, chosen]() {
            QSignalBlocker blocker(table);
            for (size_t i = 0; i < entries.size(); i++) {
                const BCFileEntry& e = entries[i];
                if (e.locked || !e.readable) continue;
                table->item((int)i, 0)->setCheckState(chosen(e) ? Qt::Checked : Qt::Unchecked);
            }
            updateSummary();
        });
    }

    void updateSummary() {
        const std::set<int64_t> chosen = selection();
        const qint64 change = change_for([&](const BCFileEntry& e) { return chosen.count(e.id) != 0; });
        summary->setText(QString("%1 of %2 modules in the project, changing its size by %3")
            .arg(chosen.size()).arg(entries.size()).arg(change_text(change)));
    }

    std::vector<BCFileEntry> entries;
    QTableWidget* table = nullptr;
    QLabel* summary = nullptr;
};
