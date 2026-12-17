#include "view.hpp"
#include "model/object.hpp"
#include "number.hpp"
#include "trace_model.hpp"
#include <cstdint>
#include <QString>
#include <QMessageBox>
#include <QLayout>
#include <qheaderview.h>
#include <qobject.h>

static void set_row_widgets(QTreeWidget& tree, QTreeWidgetItem* item, std::initializer_list<QWidget*> widgets) {
    QWidget* row_widget = new QWidget;
    QHBoxLayout* row = new QHBoxLayout(row_widget);

    row->setContentsMargins(0, 0, 0, 0);
    for (QWidget* widget : widgets) row->addWidget(widget);
    row->addStretch();

    tree.setItemWidget(item, 1, row_widget);
}

static NumberLabel* hex_label(uint64_t value) {
    return new NumberLabel(value, 0, 0, nullptr, true);
}

static QLabel* mem_preview_label(const BCSyscallMem& mem) {

    QString preview = QString::fromStdString(preview_syscall_mem(mem));

    if (mem.type != BC_MEM_RAW) {
        QLabel* label = new QLabel;
        label->setTextFormat(Qt::PlainText);
        label->setText(preview);
        return label;
    }

    size_t size = mem.data.size();
    QString decimal;

    if (size == mem.size && (size == 1 || size == 2 || size == 4 || size == 8)) {
        uint64_t value = 0;
        for (size_t i = size; i-- > 0;) value = (value << 8) | mem.data[i];
        decimal = QString::number(value);
    } else {
        QStringList bytes;
        size_t shown = std::min<size_t>(size, 16);
        for (size_t i = 0; i < shown; i++) bytes << QString::number(mem.data[i]);
        decimal = bytes.join(' ');
        if (shown < mem.size) decimal += " ...";
    }

    return new HoverLabel(preview, decimal);

}

static void make_link(QTreeWidgetItem& item) {
    item.setForeground(0, Qt::darkBlue);
    QFont font = item.font(0);
    font.setUnderline(true);
    item.setFont(0, font);
}

void show_object_info(QTreeWidget& widget, const BCObject& object) {

    QTreeWidgetItem* name_widget = new QTreeWidgetItem(&widget);
    name_widget->setText(0, "Name");
    name_widget->setText(1,
        QString::fromStdString(object.name)
    );
    
    if (!object.symbol.empty()) {
        QTreeWidgetItem* symbol_widget = new QTreeWidgetItem(&widget);
        symbol_widget->setText(0, "Resolved symbol");
        symbol_widget->setText(1, QString::fromStdString(object.symbol));
    }

    QTreeWidgetItem* usage_count_widget = new QTreeWidgetItem(&widget);
    usage_count_widget->setText(0, "Usage count");
    auto uc = object.usage_count;

    if (uc.percentile == -1)
        usage_count_widget->setText(1, QString::number(uc.value));
    else
        usage_count_widget->setText(
            1,
            QString("%1 (top %2%)")
                .arg(uc.value)
                .arg(int(uc.percentile * 10000)/10000.0)
        );

    QTreeWidgetItem* prevs_widget = new QTreeWidgetItem(&widget);
    prevs_widget->setText(0, "Predecessors");
    prevs_widget->setText(
        1,
        QString::number(object.prevs.size())
    );
    prevs_widget->takeChildren();
    QList<QTreeWidgetItem *> prevs;

    for (const Neighbor& prev : object.prevs) {
        QTreeWidgetItem* child = new QTreeWidgetItem();
        child->setText(0, QString("%1 (x%2)").arg(prev.name).arg(prev.count));
        prevs.append(child);
        make_link(*child);
        child->setData(0, PREDECESSOR_ROLE, (qulonglong)prev.id.raw);
    }

    prevs_widget->addChildren(prevs);

    QTreeWidgetItem* nexts_widget = new QTreeWidgetItem(&widget);
    nexts_widget->setText(0, "Successors");
    nexts_widget->setText(
        1,
        QString::number(object.nexts.size())
    );
    nexts_widget->takeChildren();
    QList<QTreeWidgetItem *> nexts;

    for (const Neighbor& next : object.nexts) {
        QTreeWidgetItem* child = new QTreeWidgetItem();
        child->setText(0, QString("%1 (x%2)").arg(next.name).arg(next.count));
        nexts.append(child);
        make_link(*child);
        child->setData(0, SUCCESSOR_ROLE, (qulonglong)next.id.raw);
    }

    nexts_widget->addChildren(nexts);

}

void QtViewModel::show_details(const BCBlock& block) const {

    ui.details_view->clear();

    show_object_info(*ui.details_view, block);

    QTreeWidgetItem* instr_count_widget = new QTreeWidgetItem(ui.details_view);
    instr_count_widget->setText(0, "Instruction count");
    instr_count_widget->setText(1, "TODO");

    QTreeWidgetItem* size_widget = new QTreeWidgetItem(ui.details_view);
    size_widget->setText(0, "Total size");
    size_widget->setText(1, "TODO");

    QTreeWidgetItem* members_widget = new QTreeWidgetItem(ui.details_view);
    members_widget->setText(0, "Locations");
    members_widget->setText(1, QString::number(block.members.size()));

    members_widget->takeChildren();

    QList<QTreeWidgetItem *> members;
    for (const BCObject* m : block.members) {

        QTreeWidgetItem* child = new QTreeWidgetItem();

        child->setForeground(0, Qt::darkBlue);
        QFont font = child->font(0);
        font.setUnderline(true);
        child->setFont(0, font);

        child->setText(0, QString::fromStdString(m->name));
        members.append(child);
        child->setData(0, Qt::UserRole, QVariant::fromValue(m->id));
    }

    members_widget->addChildren(members);

}

void QtViewModel::show_details(const BCBasicBlock& bb) const {

    ui.details_view->clear();

    show_object_info(*ui.details_view, bb);

}

void QtViewModel::show_details(const BCLoop& loop) const {

    ui.details_view->clear();

    show_object_info(*ui.details_view, loop);

    QTreeWidgetItem* body_widget = new QTreeWidgetItem(ui.details_view);
    body_widget->setText(0, "Members");
    body_widget->setText(1, QString::number(loop.body.size()));

    body_widget->takeChildren();

    QList<QTreeWidgetItem *> body;
    for (size_t i = 0; i < loop.body.size(); i++) {
        const BCObject* m = loop.body[i];

        QTreeWidgetItem* el = new QTreeWidgetItem();

        el->setForeground(0, Qt::darkBlue);
        QFont font = el->font(0);
        font.setUnderline(true);
        el->setFont(0, font);

        QString name = QString::fromStdString(m->name);
        if (loop.body_iterations[i]) name += QString(" (x%1)").arg(loop.body_iterations[i]);
        el->setText(0, name);
        body.append(el);
        el->setData(0, Qt::UserRole, QVariant::fromValue(m->id));
    }

    body_widget->addChildren(body);

}

void QtViewModel::show_details(const BCException& exception) const {

    ui.details_view->clear();

    show_object_info(*ui.details_view, exception);

    const bc_exception_trace_t& e = exception.info;

    auto add = [this](auto* parent, const QString& name, uint64_t value) {
        QTreeWidgetItem* item = new QTreeWidgetItem(parent);
        item->setText(0, name);
        set_row_widgets(*ui.details_view, item, { hex_label(value) });
    };

    add(ui.details_view, "Code", e.code);
    add(ui.details_view, "Address", e.pc);

    QTreeWidgetItem* thread_widget = new QTreeWidgetItem(ui.details_view);
    thread_widget->setText(0, "Thread");
    thread_widget->setText(1, QString::number(e.thread_id));

    QTreeWidgetItem* regs = new QTreeWidgetItem(ui.details_view);
    regs->setText(0, "Registers");
    add(regs, "AX", e.xax);  add(regs, "BX", e.xbx);
    add(regs, "CX", e.xcx);  add(regs, "DX", e.xdx);
    add(regs, "SI", e.xsi);  add(regs, "DI", e.xdi);
    add(regs, "BP", e.xbp);  add(regs, "SP", e.xsp);
    regs->setExpanded(true);

}

void QtViewModel::show_details(const BCSyscall& syscall) const {

    ui.details_view->clear();

    show_object_info(*ui.details_view, syscall);

    QTreeWidgetItem* gateway_widget = new QTreeWidgetItem(ui.details_view);
    gateway_widget->setText(0, "Gateway");
    gateway_widget->setText(1, QString::number(syscall.gateway));

    QTreeWidgetItem* syscall_widget = new QTreeWidgetItem(ui.details_view);
    syscall_widget->setText(0, "Syscall number");
    syscall_widget->setText(1, QString::fromStdString("0x" + to_hex(syscall.sysnum)));

    QTreeWidgetItem* args_widget = new QTreeWidgetItem(ui.details_view);
    args_widget->setText(0, "Args"); 

    args_widget->takeChildren();

    for (const BCSyscallArg& arg : syscall.args) {

        QTreeWidgetItem* el = new QTreeWidgetItem(args_widget);

        QFont font = el->font(0);
        font.setUnderline(true);
        el->setFont(0, font);

        QString arg_source = (arg.ordinal == -1)
            ? "Return value"
            : QString("#%1").arg(static_cast<int>(arg.ordinal));
        
        el->setText(0, arg_source);

        QWidget* row_widget = new QWidget;
        QHBoxLayout* row = new QHBoxLayout(row_widget);
        row->setContentsMargins(0, 0, 0, 0);

        row->addWidget(new NumberLabel(arg.value_pre, arg.size));

        if (arg.value_pre != arg.value_post) {
            row->addWidget(new QLabel(" -> "));
            row->addWidget(new NumberLabel(arg.value_post, arg.size));
        }
        row->addStretch();

        ui.details_view->setItemWidget(el, 1, row_widget);
    }

    args_widget->setExpanded(true);

    if (syscall.mems.empty()) return;

    QTreeWidgetItem* mems_widget = new QTreeWidgetItem(ui.details_view);
    mems_widget->setText(0, "Memory");

    for (const BCSyscallMem& mem : syscall.mems) {

        QTreeWidgetItem* el = new QTreeWidgetItem(mems_widget);

        el->setText(0, QString("#%1 %2")
            .arg(static_cast<int>(mem.ordinal))
            .arg(mem.pre ? "in" : "out"));

        set_row_widgets(*ui.details_view, el,
            { hex_label(mem.addr), new QLabel(QString("[%1]").arg(mem.size)), mem_preview_label(mem) });
    }

    mems_widget->setExpanded(true);

}

void QtViewModel::show_trace(BCDatabase* db) const {
    auto model = new TraceModel(db, ui.trace_view);
    ui.trace_view->setModel(model);
    qDebug() << "Header visible:" << ui.trace_view->horizontalHeader()->isVisible();
    qDebug() << "Header height:" << ui.trace_view->horizontalHeader()->height();
}

void QtViewModel::setup_job(const std::string name, uint64_t size) {
    job = { name, size, 0 };
    ui.progress_text->setText(QString::fromStdString(name));
    ui.progress_bar->setRange(0, size);
    ui.progress_bar->setValue(0);
}

void QtViewModel::update_job_progress(uint64_t progress) {
    ui.progress_bar->setValue(progress);
}

void QtViewModel::show_error(const std::string& msg) {
    QMessageBox::warning(this->ui.trace_view->parentWidget(), "BoringCode error", QString::fromStdString(msg));
}
