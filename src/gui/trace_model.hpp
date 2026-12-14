#pragma once

#include "core/database.hpp"
#include "core/loader.hpp"
#include "core/object.hpp"
#include "core/view.hpp"
#include <QAbstractItemModel>
#include <QBrush>
#include <QVariant>
#include <cstdint>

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

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {

        if (role != Qt::DisplayRole) return {};
        if (orientation == Qt::Horizontal) {
            switch (section) {
                case 0: return "Name";      break;
                case 1: return "Module";    break;
                default: return {};         break;
            }
        }

        if (orientation == Qt::Vertical) {
            return section + 1;
        }

        return {};

    }

    QVariant data(const QModelIndex& index, int role) const override {
        
        if (!index.isValid()) return {};

        const BCTraceStep e = db->trace.steps[index.row()];
        const BCObjectId id = get_id(e);

        const BCObject* obj = db->store.get(id);
        const BCModule* mod = db->store.get_module_for_obj(*obj);

        if (role == Qt::DisplayRole) {
            if (index.column() == 0) return QString::fromStdString(obj->name);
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
                db->store.rename(id, value.toString().toStdString());
                emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
                return true;
            }
        }
        return false;
    }

private:
    BCDatabase* db;
};