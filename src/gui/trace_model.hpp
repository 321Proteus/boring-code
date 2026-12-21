#pragma once

#include "model/database.hpp"
#include "model/trace.hpp"
#include "model/object.hpp"
#include "model/system_module.hpp"
#include "model/view.hpp"
#include "binary/provider.hpp"
#include "row_search.hpp"
#include <QAbstractItemModel>
#include <QBrush>
#include <QGuiApplication>
#include <QColor>
#include <QCursor>
#include <algorithm>
#include <array>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <QVariant>
#include <cstdint>

// Shows the trace in pages, as a table view cannot be higher than 2^31 pixels. A row number in a QModelIndex is one
// in the page, everything called global counts from the start
class TraceModel : public QAbstractTableModel, public IRowSearch {
    Q_OBJECT;
public:
    TraceModel(BCDatabase* db, QObject* parent = nullptr)
        : QAbstractTableModel(parent), db(db) {}
        
    int rowCount(const QModelIndex& parent = QModelIndex()) const override {
        if (parent.isValid()) return 0;
        return (int)std::min<uint64_t>(PAGE_ROWS, totalRows() - page_first);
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
            return (qulonglong)(page_first + section + 1);
        }

        return {};

    }

    QVariant data(const QModelIndex& index, int role) const override {
        
        if (!index.isValid()) return {};

        const uint64_t row = page_first + index.row();

        if (is_collapsed(row)) {
            if (role == Qt::DisplayRole) {
                if (index.column() == 0) return QString("... (+%1)").arg(rows[row].count);
                if (index.column() == 1) return summary(row);
                if (index.column() == THREAD_COLUMN) return thread_of(step_of(row));
                return {};
            }
            if (role == Qt::ForegroundRole) return QBrush(QColor(130, 130, 130));
            if (role == Qt::ToolTipRole) return "Library code. Double-click to show it";
            return {};
        }

        const BCTraceStep& e = db->trace.steps[step_of(row)];
        const BCObjectId id = get_id(e);

        if (role == Qt::DisplayRole) {
            if (index.column() == THREAD_COLUMN) return thread_of(step_of(row));
            return text_of(e, index.column());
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
        if (is_collapsed(page_first + index.row())) return Qt::ItemIsEnabled;    // nothing to select or rename

        Qt::ItemFlags currentFlags = QAbstractTableModel::flags(index);
        if (index.column() == 0) currentFlags |= Qt::ItemIsEditable;
        return currentFlags;
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role) override {
        if (index.isValid() && role == Qt::EditRole && index.column() == 0) {
            
            const BCTraceStep e = db->trace.steps[step_of(page_first + index.row())];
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
        version++;
        endResetModel();
    }

    // Library code (system modules) is replaced by one "... (+N)" row per run of steps.
    // Syscalls, exceptions and user code stay
    void setHideLibraries(bool hide) {
        if (hide == hide_libraries) return;
        const uint64_t step = totalRows() ? step_of(page_first) : 0;
        beginResetModel();
        hide_libraries = hide;
        expanded.clear();
        build_rows();
        page_first = page_of(global_row(step));
        endResetModel();
    }

    bool hidesLibraries() const { return hide_libraries; }

    void expand(int row) { expand_global(page_first + row); }

    // The first trace step a row stands for
    uint64_t stepForRow(int row) const { return step_of(page_first + row); }

    // The row of a step, after going to its page and opening the run it is in
    int rowForStep(uint64_t step) {
        expand_global(global_row(step));
        return showRow(global_row(step));
    }

    static constexpr uint64_t PAGE_ROWS = 50000000;

    bool paged() const { return totalRows() > PAGE_ROWS; }

    uint64_t totalRows() const override { return hide_libraries ? rows.size() : db->trace.size(); }
    uint64_t firstShownRow() const override { return page_first; }
    uint64_t rowsVersion() const override { return version; }

    int showRow(uint64_t row) override {
        if (page_of(row) != page_first) {
            beginResetModel();
            page_first = page_of(row);
            endResetModel();
        }
        return (int)(row - page_first);
    }

    void beginSearch(Matcher matcher) override {
        search_matcher = std::move(matcher);
        const BCObjectStore& store = db->store;
        const size_t sizes[] = { store.basic_blocks().size(), store.blocks().size(), store.loops().size(),
            store.modules().size(), store.syscalls().size(), store.exceptions().size() };
        for (size_t type = 0; type < object_verdicts.size(); type++) object_verdicts[type].assign(sizes[type], UNKNOWN);
        loop_verdicts.clear();
    }

    // Threads and collapsed runs are not searched. The text of an object is only looked at the first time it comes up
    void searchRows(uint64_t from, uint64_t to, RowSet& found) override {
        for (uint64_t row = from; row < to; row++) {
            if (is_collapsed(row)) continue;
            if (step_matches(db->trace.steps[step_of(row)])) found.insert(row);
        }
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

    bool is_collapsed(uint64_t row) const { return hide_libraries && rows[row].hidden; }
    uint64_t step_of(uint64_t row) const { return hide_libraries ? rows[row].step : row; }
    static uint64_t page_of(uint64_t row) { return row / PAGE_ROWS * PAGE_ROWS; }

    uint64_t global_row(uint64_t step) const {
        if (!hide_libraries) return step;
        auto it = std::upper_bound(rows.begin(), rows.end(), step,
            [](uint64_t s, const Row& r) { return s < r.step; });
        return it == rows.begin() ? 0 : (uint64_t)(it - rows.begin()) - 1;
    }

    void expand_global(uint64_t row) {
        if (row >= totalRows() || !is_collapsed(row)) return;

        beginResetModel();
        expanded.insert(rows[row].step);
        build_rows();
        endResetModel();
    }

    // The columns that are the same wherever the object runs
    QString text_of(const BCTraceStep& step, int column) const {
        const BCObjectId id = get_id(step);
        const BCObject* obj = db->store.get(id);

        if (column == 0) {
            const QString name = QString::fromStdString(obj->name);
            if (const BCLoopInstance* loop = std::get_if<BCLoopInstance>(&step))
                return QString("%1 (x%2)").arg(name).arg(loop->iterations);
            return name;
        }

        if (column == 1) {
            if (id.type() == BCObjectType::Syscall) return "SYSCALL";
            if (id.type() == BCObjectType::Exception) return "EXCEPTION";
            const BCModule* mod = db->store.get_module_for_obj(*obj);
            return QString("%1/%2/%3").arg(id.index()).arg((uint8_t)id.type()).arg(mod == nullptr ? "NULL" : mod->name);
        }

        return column == 2 ? segment(*obj) : QString();
    }

    enum Verdict : uint8_t { UNKNOWN, MATCH, NO_MATCH };

    bool step_matches(const BCTraceStep& step) {
        const BCObjectId* object = std::get_if<BCObjectId>(&step);
        Verdict& verdict = object
            ? object_verdicts[(size_t)object->type()][object->index()]
            : loop_verdicts[((uint64_t)std::get<BCLoopInstance>(step).loop_id << 32) | std::get<BCLoopInstance>(step).iterations];

        if (verdict == UNKNOWN) {
            const bool match = search_matcher(text_of(step, 0)) || search_matcher(text_of(step, 1)) || search_matcher(text_of(step, 2));
            verdict = match ? MATCH : NO_MATCH;
        }
        return verdict == MATCH;
    }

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
        version++;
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

    QString summary(uint64_t row) const {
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
    mutable std::unordered_map<uint64_t, QString> summaries;

    uint64_t page_first = 0;                            // global row of the first one shown
    uint64_t version = 0;
    Matcher search_matcher;
    std::array<std::vector<Verdict>, 6> object_verdicts;    // by type and index
    std::unordered_map<uint64_t, Verdict> loop_verdicts;    // by loop and iterations
};