#pragma once

#include "core/database.hpp"
#include "data/featured.hpp"
#include "panel.hpp"
#include <QWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <array>

class FeaturedPanel : public QWidget {
    Q_OBJECT
public:
    explicit FeaturedPanel(QWidget* parent = nullptr) : QWidget(parent) {

        QVBoxLayout* root = new QVBoxLayout(this);

        QHBoxLayout* bar = new QHBoxLayout();
        summary = new QLabel("No trace loaded", this);
        bar->addWidget(summary);
        bar->addStretch();

        for (int k = 0; k < (int)BCFeatureKind::Count; k++) {
            QToolButton* b = new QToolButton(this);
            b->setCheckable(true);
            b->setChecked(true);
            b->setText(feature_name((BCFeatureKind)k));
            b->setToolTip(tooltip((BCFeatureKind)k));
            b->setStyleSheet("QToolButton { padding: 3px 8px; border: 1px solid #aaa; border-radius: 3px; color: #777; }"
                             "QToolButton:checked { background: #d6e6ff; border-color: #5b8fd6; color: #000; }");
            connect(b, &QToolButton::toggled, this, &FeaturedPanel::applyFilter);
            filters[k] = b;
            bar->addWidget(b);
        }
        root->addLayout(bar);

        table = new QTableWidget(0, 7, this);
        table->setHorizontalHeaderLabels({ "Block", "Module", "Traits", "Instr.", "Uses", "Neighbors", "Reason" });
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::ExtendedSelection);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSortingEnabled(true);
        table->setAlternatingRowColors(true);
        table->verticalHeader()->setVisible(false);
        table->horizontalHeader()->setStretchLastSection(true);
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        table->setColumnWidth(0, 200);
        table->setColumnWidth(1, 110);
        table->setColumnWidth(2, 150);
        root->addWidget(table);
        findPanel = PanelWidget::attach(table);  // Ctrl+F; Ctrl+C works on any item view by itself

        connect(table, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
            emit entryActivated(table->item(row, 0)->data(Qt::UserRole).toULongLong());
        });
    }

    void setEntries(const BCDatabase& db, const std::vector<BCFeaturedEntry>& entries) {

        table->setSortingEnabled(false);  // otherwise rows move while they are being filled
        table->setRowCount((int)entries.size());

        std::array<int, (size_t)BCFeatureKind::Count> counts{};

        for (int row = 0; row < (int)entries.size(); row++) {

            const BCFeaturedEntry& e = entries[row];
            const BCObject* obj = db.store.get(e.id);
            const BCModule* mod = obj ? db.store.get_module_for_obj(*obj) : nullptr;

            QStringList traits, reasons;
            for (const BCFeature& f : e.features) {
                traits << feature_name(f.kind);
                reasons << QString("%1: %2").arg(feature_name(f.kind), QString::fromStdString(f.reason));
                counts[(size_t)f.kind]++;
            }

            QTableWidgetItem* name = new QTableWidgetItem(QString::fromStdString(obj ? obj->name : "?"));
            name->setData(Qt::UserRole, (qulonglong)e.id.raw);
            name->setData(Qt::UserRole + 1, e.kinds());
            name->setToolTip(reasons.join('\n'));

            table->setItem(row, 0, name);
            table->setItem(row, 1, new QTableWidgetItem(mod ? QString::fromStdString(mod->name) : ""));
            table->setItem(row, 2, new QTableWidgetItem(traits.join(", ")));
            table->setItem(row, 3, number(e.instr_count));
            table->setItem(row, 4, number(e.uses));
            table->setItem(row, 5, number(e.neighbors));
            table->setItem(row, 6, new QTableWidgetItem(reasons.join("  |  ")));

            if (e.kinds() & (1u << (uint8_t)BCFeatureKind::Suspicious)) {
                QFont f = name->font(); f.setBold(true);
                name->setFont(f);
                name->setForeground(QColor(170, 40, 40));
            }
        }

        for (int k = 0; k < (int)BCFeatureKind::Count; k++)
            filters[k]->setText(QString("%1 (%2)").arg(feature_name((BCFeatureKind)k)).arg(counts[k]));

        summary->setText(QString("%1 featured blocks").arg(entries.size()));
        // Keep the strategy ranking as the initial order until the user clicks a column header
        table->horizontalHeader()->setSortIndicator(-1, Qt::AscendingOrder);
        table->setSortingEnabled(true);
        applyFilter();
    }

signals:
    void entryActivated(quint64 rawObjectId);

private slots:
    void applyFilter() {
        uint32_t mask = 0;
        for (int k = 0; k < (int)BCFeatureKind::Count; k++)
            if (filters[k]->isChecked()) mask |= 1u << k;

        for (int row = 0; row < table->rowCount(); row++)
            table->setRowHidden(row, !(table->item(row, 0)->data(Qt::UserRole + 1).toUInt() & mask));

        if (findPanel) findPanel->refreshSearch();  // matches in hidden rows no longer count
    }

private:
    static QTableWidgetItem* number(uint32_t v) {
        QTableWidgetItem* it = new QTableWidgetItem();
        it->setData(Qt::DisplayRole, (qulonglong)v);  // numeric, so sorting is not alphabetical
        return it;
    }

    static QString tooltip(BCFeatureKind k) {
        switch (k) {
            case BCFeatureKind::Large:      return "100+ instructions";
            case BCFeatureKind::Frequent:   return "Executed very often";
            case BCFeatureKind::Central:    return "Many distinct predecessors or successors";
            case BCFeatureKind::Suspicious: return "Syscalls, Heaven's Gate, anti-analysis instructions, computed calls into exports";
            case BCFeatureKind::Repetitive: return "Reappears at regular intervals (possible unpacking or decryption loop)";
            case BCFeatureKind::Starred:    return "Marked by you (needs project serialization)";
            case BCFeatureKind::Matched:    return "Picked by a match rule from a custom ruleset";
            default:                        return "";
        }
    }

    QLabel* summary;
    QTableWidget* table;
    PanelWidget* findPanel = nullptr;
    std::array<QToolButton*, (size_t)BCFeatureKind::Count> filters{};
};
