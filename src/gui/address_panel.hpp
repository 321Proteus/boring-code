#pragma once

#include "model/database.hpp"
#include "analysis/lookup.hpp"
#include "panel.hpp"
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QWidget>
#include <memory>

// Finds the basic block, block and loops that addresses belong to. Accepts pasted debugger dumps
class AddressPanel : public QWidget {
    Q_OBJECT
public:
    explicit AddressPanel(QWidget* parent = nullptr) : QWidget(parent) {

        QVBoxLayout* root = new QVBoxLayout(this);

        input = new QPlainTextEdit(this);
        input->setPlaceholderText("Addresses or a memory dump. Ctrl+Enter to search");
        input->setMaximumHeight(100);
        root->addWidget(input);

        QHBoxLayout* bar = new QHBoxLayout();
        summary = new QLabel(this);
        bar->addWidget(summary);
        bar->addStretch();
        QPushButton* find = new QPushButton("Find", this);
        bar->addWidget(find);
        root->addLayout(bar);

        table = new QTableWidget(0, 6, this);
        table->setHorizontalHeaderLabels({ "Address", "Basic block", "Offset", "Block", "Loops", "Module" });
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::ExtendedSelection);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setAlternatingRowColors(true);
        table->verticalHeader()->setVisible(false);
        table->horizontalHeader()->setStretchLastSection(true);
        root->addWidget(table);
        findPanel = PanelWidget::attach(table);

        connect(find, &QPushButton::clicked, this, &AddressPanel::search);
        for (const char* keys : { "Ctrl+Return", "Ctrl+Enter" }) {
            QShortcut* run = new QShortcut(QKeySequence(keys), input);
            run->setContext(Qt::WidgetShortcut);
            connect(run, &QShortcut::activated, this, &AddressPanel::search);
        }

        connect(table, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
            const QVariant id = table->item(row, 0)->data(Qt::UserRole);
            if (id.isValid()) emit entryActivated(id.toULongLong());
        });
    }

    // Must be called whenever a new trace is loaded, since the index points into the database
    void setDatabase(const BCDatabase& db, const BCCodeProviderRegistry* registry) {
        this->db = &db;
        index = std::make_unique<BCAddressIndex>(db, registry);
        table->setRowCount(0);
        summary->clear();
        if (findPanel) findPanel->refreshSearch();
    }

    void focusInput() {
        input->setFocus();
        input->selectAll();
    }

signals:
    void entryActivated(quint64 rawObjectId);

private slots:
    void search() {

        if (!index) {
            summary->setText("No trace loaded");
            return;
        }

        const std::vector<BCAddr> addresses = parse_addresses(input->toPlainText().toStdString());
        table->setRowCount(0);
        int found = 0;

        for (const BCAddr address : addresses) {

            const std::vector<BCAddressMatch> matches = index->find(address);
            if (matches.empty()) {
                addRow(address, { "not found" });
                continue;
            }
            found++;

            for (const BCAddressMatch& m : matches) {

                QStringList blocks, loops;
                for (const BCBlock* b : m.blocks) blocks << QString::fromStdString(b->name);
                for (const BCLoop* l : m.loops) loops << QString::fromStdString(l->name);

                QString offset = m.offset ? "+0x" + QString::number(m.offset, 16) : QString("start");
                if (m.mid_instruction) offset += " (mid-instruction)";

                const BCModule* mod = db->store.get_module_for_obj(*m.bb);
                const int row = addRow(address, {
                    QString::fromStdString(m.bb->name), offset, blocks.join(", "), loops.join(", "),
                    mod ? QString::fromStdString(mod->name) : QString()
                });

                const BCObjectId target = m.blocks.empty() ? m.bb->id : m.blocks.front()->id;
                table->item(row, 0)->setData(Qt::UserRole, (qulonglong)target.raw);
            }
        }

        summary->setText(QString("Found %1 of %2 addresses").arg(found).arg(addresses.size()));
        table->resizeColumnsToContents();
        if (findPanel) findPanel->refreshSearch();
    }

private:
    int addRow(BCAddr address, const QStringList& cells) {
        const int row = table->rowCount();
        table->insertRow(row);
        table->setItem(row, 0, new QTableWidgetItem(QString::fromStdString(to_hex(address))));
        for (int c = 0; c < cells.size(); c++) table->setItem(row, c + 1, new QTableWidgetItem(cells[c]));
        return row;
    }

    QPlainTextEdit* input;
    QLabel* summary;
    QTableWidget* table;
    PanelWidget* findPanel = nullptr;
    const BCDatabase* db = nullptr;
    std::unique_ptr<BCAddressIndex> index;
};
