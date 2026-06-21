#pragma once

#include "core/database.hpp"
#include "core/loader.hpp"
#include "core/object.hpp"
#include "core/view.hpp"
#include <QAbstractListModel>
#include <QAbstractItemModel>
#include <QVariant>

class TraceModel : public QAbstractListModel {
    Q_OBJECT;
public:
    TraceModel(const BCDatabase* db, QObject* parent = nullptr)
        : QAbstractListModel(parent), db(db) {}
        
    int rowCount(const QModelIndex& parent = QModelIndex()) const override {
        if (parent.isValid()) return 0;
        return (int)db->trace.size();
    }

    int columnCount(const QModelIndex& parent = QModelIndex()) const override {
        if (parent.isValid()) return 0;
        return 2;
    }

    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid())
            return {};

        const BCTraceStep e = db->trace.steps[index.row()];
        const BCObjectId id = get_id(e);
        const BCObject* obj = db->store.get(id);

        if (role == Qt::DisplayRole) {
            if (index.column() == 0) return QString::fromStdString(obj->name);
            else if (index.column() == 1) return QString::fromStdString(db->store.get_module_for_obj(*obj)->name);
        }
        if (role == Qt::UserRole) return QVariant((quint64)id.raw);

        return {};
    }

private:
    const BCDatabase* db;
};