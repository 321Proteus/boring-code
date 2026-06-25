#pragma once

#include "core/database.hpp"
#include "core/loader.hpp"
#include "core/object.hpp"
#include "core/view.hpp"
#include <QAbstractItemModel>
#include <QVariant>

class TraceModel : public QAbstractTableModel {
    Q_OBJECT;
public:
    TraceModel(BCDatabase* db, QObject* parent = nullptr)
        : QAbstractTableModel(parent), db(db) {}
        
    int rowCount(const QModelIndex& parent = QModelIndex()) const override {
        if (parent.isValid()) return 0;
        return (int)db->trace.size();
    }

    int columnCount(const QModelIndex& parent = QModelIndex()) const override {
        if (parent.isValid()) return 0;
        return 2;
    }

    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid()) return {};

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

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid()) return Qt::NoItemFlags;

        Qt::ItemFlags currentFlags = QAbstractTableModel::flags(index);
        if (index.column() == 0) currentFlags |= Qt::ItemIsEditable;
        return currentFlags;
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role) override {
        if (index.isValid() && role == Qt::EditRole && index.column() == 0) {
            
            const BCTraceStep e = db->trace.steps[index.row()];
            const BCObjectId id = get_id(e);
            
            BCObject* obj = db->store.get(id);
            
            if (obj) {
                db->store.rename(obj->name, value.toString().toStdString());
                emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
                return true;
            }
        }
        return false;
    }

private:
    BCDatabase* db;
};