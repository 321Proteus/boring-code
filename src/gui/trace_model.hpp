#pragma once

#include "model/database.hpp"
#include "model/trace.hpp"
#include "model/object.hpp"
#include "model/system_module.hpp"
#include "model/view.hpp"
#include "binary/provider.hpp"
#include <QAbstractItemModel>
#include <QBrush>
#include <QGuiApplication>
#include <QColor>
#include <QCursor>
#include <algorithm>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <QVariant>
#include <cstdint>

class TraceModel : public QAbstractTableModel {
    Q_OBJECT;
public:
    TraceModel(BCDatabase* db, QObject* parent = nullptr)
        : QAbstractTableModel(parent), db(db) {}
        
    int rowCount(const QModelIndex& parent = QModelIndex()) const override {
        if (parent.isValid()) return 0;
        return hide_libraries ? (int)rows.size() : (int)db->trace.size();
    }

    int columnCount(const QModelIndex& parent = QModelIndex()) const override {
        if (parent.isValid()) return 0;
        return COLUMNS;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {

        if (role != Qt::DisplayRole) return {};
        if (orientation == Qt::Horizontal) {
            switch (section) {
                case 0: return "Name";
                case 1: return "Module";
                case 2: return "Segment";
                case THREAD_COLUMN: return "Thread";
                default: return {};
            }
        }

        if (orientation == Qt::Vertical) {
            return section + 1;
        }

        return {};

    }

    QVariant data(const QModelIndex& index, int role) const override {
        
        if (!index.isValid()) return {};

        if (is_collapsed(index.row())) {
            if (role == Qt::DisplayRole) {
                if (index.column() == 0) return QString("... (+%1)").arg(rows[index.row()].count);
                if (index.column() == 1) return summary(index.row());
                if (index.column() == THREAD_COLUMN) return thread_of(step_of(index.row()));
                return {};
            }
            if (role == Qt::ForegroundRole) return QBrush(QColor(130, 130, 130));
            if (role == Qt::ToolTipRole) return "Library code. Double-click to show it";
            return {};
        }

        const BCTraceStep e = db->trace.steps[step_of(index.row())];
        const BCObjectId id = get_id(e);

        const BCObject* obj = db->store.get(id);
        const BCModule* mod = db->store.get_module_for_obj(*obj);

        if (role == Qt::DisplayRole) {
            if (index.column() == 0) {
                
                const QString name = QString::fromStdString(obj->name);
                if (const BCLoopInstance* loop = std::get_if<BCLoopInstance>(&e))
                    return QString("%1 (x%2)").arg(name).arg(loop->iterations);
                return name;
            }

            else if (index.column() == 1) {
                if (id.type() == BCObjectType::Syscall) {
                    return "SYSCALL";
                }
                if (id.type() == BCObjectType::Exception) {
                    return "EXCEPTION";
                }
                // else return QString::fromStdString(db->store.get_module_for_obj(*obj)->name);
                else return QString("%1/%2/%3").arg(id.index()).arg((uint8_t)id.type()).arg(mod == nullptr ? "NULL" : mod->name);
            }
            else if (index.column() == 2) return segment(*obj);
            else if (index.column() == THREAD_COLUMN) return thread_of(step_of(index.row()));
        }
        if (id.type() == BCObjectType::Exception) {
            if (role == Qt::BackgroundRole) return QBrush(QColor(185, 40, 40));
            if (role == Qt::ForegroundRole) return QBrush(Qt::white);
        }
        if (role == Qt::UserRole) {
            return QVariant((quint64)id.raw);
        }
        return {};
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid()) return Qt::NoItemFlags;
        if (is_collapsed(index.row())) return Qt::ItemIsEnabled;    // nothing to select or rename

        Qt::ItemFlags currentFlags = QAbstractTableModel::flags(index);
        if (index.column() == 0) currentFlags |= Qt::ItemIsEditable;
        return currentFlags;
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role) override {
        if (index.isValid() && role == Qt::EditRole && index.column() == 0) {
            
            const BCTraceStep e = db->trace.steps[step_of(index.row())];
            const BCObjectId id = get_id(e);
            
            BCObject* obj = db->store.get(id);

            if (obj && rename && rename(id, value.toString().toStdString())) {
                emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
                return true;
            }
        }
        return false;
    }

    // Renaming goes through the owner of the session, which also saves it. False refuses the name
    std::function<bool(BCObjectId, const std::string&)> rename;

    void setProviders(const BCCodeProviderRegistry* registry) {
        beginResetModel();
        providers = registry;
        endResetModel();
    }

    // Library code (system modules) is replaced by one "... (+N)" row per run of steps.
    // Syscalls, exceptions and user code stay
    void setHideLibraries(bool hide) {
        if (hide == hide_libraries) return;
        beginResetModel();
        hide_libraries = hide;
        expanded.clear();
        build_rows();
        endResetModel();
    }

    bool hidesLibraries() const { return hide_libraries; }

    void expand(int row) {
        if (!is_collapsed(row)) return;

        beginResetModel();
        expanded.insert(rows[row].step);
        build_rows();
        endResetModel();
    }

    // The first trace step a row stands for
    uint64_t stepForRow(int row) const { return step_of(row); }

    int rowForStep(uint64_t step) {
        if (!hide_libraries) return (int)step;

        auto row = [&]() {
            auto it = std::upper_bound(rows.begin(), rows.end(), step,
                [](uint64_t s, const Row& r) { return s < r.step; });
            return (int)(it - rows.begin()) - 1;
        };

        int found = row();
        if (found >= 0 && is_collapsed(found)) {
            expand(found);
            found = row();
        }
        
        return found;
    }

    static constexpr int THREAD_COLUMN = 3;
    static constexpr int COLUMNS = 4;

private:
    int thread_of(uint64_t step) const {
        return db->trace.threads[db->trace.span_of(step)].thread;
    }

    struct Row {
        uint64_t step;      // first trace step
        uint32_t count;     // 1 for an ordinary row
        bool hidden;        // a run of library steps, shown as one row
    };

    bool is_collapsed(int row) const { return hide_libraries && rows[row].hidden; }
    uint64_t step_of(int row) const { return hide_libraries ? rows[row].step : (uint64_t)row; }

    bool is_library(BCObjectId id) {
        auto cached = library_cache.find(id.raw);
        if (cached != library_cache.end()) return cached->second;

        bool library = false;
        if (id.type() == BCObjectType::Syscall || id.type() == BCObjectType::Exception) {
            library = false;
        } else if (const BCObject* object = db->store.get(id)) {

            if (id.type() == BCObjectType::Loop) {
                const BCLoop* loop = static_cast<const BCLoop*>(object);
                library = !loop->body.empty() && std::all_of(loop->body.begin(), loop->body.end(),
                    [&](const BCObject* member) { return is_library(member->id); });
            } else {
                const BCModule* module = db->store.get_module_for_obj(*object);
                library = module && is_system_module(*module);
            }
        }

        library_cache[id.raw] = library;
        return library;
    }

    QString segment(const BCObject& object) const {
        if (!providers) return {};

        const std::vector<BCAddr> addrs = object.get_code_addrs();
        if (addrs.empty()) return {};

        const BCCodeProvider* provider = providers->find(addrs.front());
        return provider ? QString::fromStdString(provider->section_name(addrs.front())) : QString();
    }

    void build_rows() {
        rows.clear();
        summaries.clear();
        if (!hide_libraries) return;

        QGuiApplication::setOverrideCursor(Qt::WaitCursor);
        const auto& steps = db->trace.steps;
        uint64_t run_start = 0;
        uint32_t run = 0;

        auto close_run = [&]() {
            if (!run) return;
            if (expanded.count(run_start))
                for (uint32_t i = 0; i < run; i++) rows.push_back({ run_start + i, 1, false });
            else
                rows.push_back({ run_start, run, true });
            run = 0;
        };

        size_t span = 1;
        for (uint64_t i = 0; i < steps.size(); i++) {
            if (span < db->trace.threads.size() && i == db->trace.threads[span].begin) {
                close_run();
                span++;
            }
            if (is_library(get_id(steps[i]))) {
                if (!run) run_start = i;
                run++;
            } else {
                close_run();
                rows.push_back({ i, 1, false });
            }
        }
        close_run();
        QGuiApplication::restoreOverrideCursor();
    }

    QString summary(int row) const {
        auto cached = summaries.find(row);
        if (cached != summaries.end()) return cached->second;

        std::unordered_map<std::string, uint32_t> counts;
        const Row& r = rows[row];

        for (uint64_t i=r.step;i<r.step+r.count;i++) {
            const BCObject* object = db->store.get(get_id(db->trace.steps[i]));
            const BCObject* first = object;
            if (auto* loop = dynamic_cast<const BCLoop*>(object); loop && !loop->body.empty()) first = loop->body[0];
            const BCModule* module = db->store.get_module_for_obj(*first);
            counts[module ? module->name : "?"]++;
        }

        std::vector<std::pair<std::string, uint32_t>> sorted(counts.begin(), counts.end());
        std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });

        QStringList parts;
        for (size_t i=0;i<sorted.size()&&i<3;i++)
            parts << QString("%1 x%2").arg(QString::fromStdString(sorted[i].first)).arg(sorted[i].second);
        if (sorted.size() > 3) parts << QString("+%1 more").arg(sorted.size() - 3);

        return summaries[row] = parts.join(", ");
    }

    BCDatabase* db;
    const BCCodeProviderRegistry* providers = nullptr;
    bool hide_libraries = false;
    std::vector<Row> rows;                              // only when hiding libraries
    std::unordered_set<uint64_t> expanded;              // first steps of the runs shown in full
    std::unordered_map<uint64_t, bool> library_cache;
    mutable std::unordered_map<int, QString> summaries;
};