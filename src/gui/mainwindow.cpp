#include "mainwindow.h"
#include <cassert>
#include <iostream>
#include <memory>
#include "./ui_mainwindow.h"
#include "core/address.hpp"
#include "core/database.hpp"
#include "core/loader.hpp"
#include "core/object.hpp"
#include "data/provider.hpp"
#include <capstone/capstone.h>
#include "view.hpp"
#include "worker.hpp"
#include "data/session.hpp"
#include "core/view.hpp"
#include <QDragEnterEvent>
#include <QMimeData>
#include <QDropEvent>
#include <QThread>
#include <QElapsedTimer>
#include <QItemSelectionModel>
#include <QAbstractItemModel>
#include <QClipboard>
#include <QShortcut>
#include <QApplication>
#include <QTreeWidget>
#include <QListWidget>
#include <algorithm>
#include <string>
#include <vector>
#include <zlib.h>
#include "panel.hpp"

MainWindow::MainWindow(Session& sess, QWidget *parent)
    : QMainWindow(parent), session(sess)
    , ui(new Ui::MainWindow)
{
    ui->setupUi(this);
    
    ui->TraceView->setSelectionMode(QAbstractItemView::ContiguousSelection);
    ui->TraceView->setSelectionBehavior(QAbstractItemView::SelectRows);
    ui->TraceView->setContextMenuPolicy(Qt::CustomContextMenu);

    connect(ui->TraceView, &QTableView::customContextMenuRequested, 
        this, &MainWindow::onTraceContextMenu);

    ui->CodeView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    ui->CodeView->setSelectionBehavior(QAbstractItemView::SelectItems);

    ui->DetailsView->setMouseTracking(true);
    
    setAcceptDrops(true);

    setupShortcuts();

    QtUI qtui {
        ui->TraceView,
        ui->DetailsView,
        ui->CodeView,
        ui->ProgressBar,
        ui->ProgressText
    };

    view = std::make_unique<QtViewModel>(qtui);

    session.trace_view = view.get();
    session.details_view = view.get();
    session.status_view = view.get();
    
    TracePanel* trace_panel = new TracePanel(ui->rightLayout, ui->TraceView);
    CodePanel* code_panel = new CodePanel(ui->leftLayout, ui->CodeView);

    ui->TraceView->horizontalHeader()->setVisible(true);

    if (session.has("path")) {
        loadTraceAsync(QString::fromStdString(session.get<std::string>("path")));
    }

}

void MainWindow::setupShortcuts() {
    QShortcut* copyShortcut = new QShortcut(QKeySequence::Copy, this);
    connect(copyShortcut, &QShortcut::activated, this, &MainWindow::copySelection);
}

void MainWindow::copySelection() {

    QWidget* fw = QApplication::focusWidget();
    if (!fw) return;

    auto focused = [&](QWidget* w) { return fw == w || w->isAncestorOf(fw); };
    QStringList lines;

    if (focused(ui->CodeView)) {

        QList<QListWidgetItem*> items = ui->CodeView->selectedItems();
        std::sort(items.begin(), items.end(), [&](QListWidgetItem* a, QListWidgetItem* b) {
            return ui->CodeView->row(a) < ui->CodeView->row(b);
        });
        
        for (QListWidgetItem* item : items) lines << item->text();

    } else if (focused(ui->TraceView)) {

        QModelIndexList idx = ui->TraceView->selectionModel()->selectedIndexes();
        std::sort(idx.begin(), idx.end(), [](const QModelIndex& a, const QModelIndex& b) {
            return a.row() != b.row() ? a.row() < b.row() : a.column() < b.column();
        });

        QStringList cells; int row = -1;
        for (const QModelIndex& i : idx) {
            if (i.row() != row && row != -1) { lines << cells.join('\t'); cells.clear(); }
            row = i.row();
            cells << i.data(Qt::DisplayRole).toString();
        }

        if (!cells.isEmpty()) lines << cells.join('\t');

    } else if (focused(ui->DetailsView)) {

        for (QTreeWidgetItem* item : ui->DetailsView->selectedItems())
            lines << QString("%1\t%2").arg(item->text(0), item->text(1));

    }

    if (!lines.isEmpty()) QApplication::clipboard()->setText(lines.join("\n"));
}

MainWindow::~MainWindow()
{
    delete ui;
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
}

void MainWindow::dropEvent(QDropEvent* event) {
    const auto urls = event->mimeData()->urls();
    if (urls.isEmpty()) return;
    QString path = urls.first().toLocalFile();
    if (path.isEmpty()) return;
    
    BCFileType type = detect_type(path.toStdString());
    
    switch (type) {

        case BCFileType::BCTRACE:
            loadTraceAsync(path);
            break;

        case BCFileType::UNKNOWN:
            session.status_view->show_error("The provided file is not a valid BoringCode trace!");
            break;
            
        default:
            session.status_view->show_error("TODO: Pending reimplementation");
            break;

    }

}

void MainWindow::onSelectionChanged(const QItemSelection& selected, const QItemSelection& deselected) {

    auto rows = ui->TraceView->selectionModel()->selectedRows();
    BCDatabase* db = this->session.database.get();
    BCCodeProviderRegistry* prov_reg = this->session.provider_registry.get();

    if (rows.size() >= 1) {

        ui->CodeView->clear();
        QList<QString> code;

        if (prov_reg != nullptr) {

            for (const QModelIndex& index : rows) {

                BCObjectId id((quint64)index.data(Qt::UserRole).toULongLong());
                BCObject* object = db->store.get(id);
                std::vector<BCAddr> code_addrs = object->get_code_addrs();

                for (const BCAddr address : code_addrs) {

                    BCCodeProvider* prov = prov_reg->find(address);
                    if (prov != nullptr) {
                        std::vector<BCInstruction> bb = prov->get_bb(address);

                        for (const BCInstruction& in : bb) {
                            QListWidgetItem* el = new QListWidgetItem();
                            QString line = QString("%1\t%2\t%3").arg(to_hex(in.va), in.mnemonic, in.op_str);
                            code.append(line);
                        }
                    }

                }
            }
            
            ui->CodeView->addItems(code);

        }

        if (rows.size() == 1) {
            BCObjectId id((quint64)rows.first().data(Qt::UserRole).toULongLong());
            BCObject* object = db->store.get(id);
            object->dispatch_details(*session.details_view);
        }
        
    } else {

        for (int i=0;i<ui->DetailsView->topLevelItemCount();i++) {
            auto item = ui->DetailsView->topLevelItem(i);
            item->takeChildren();
            item->setText(1, "");
        }
    }

}


void MainWindow::loadTraceAsync(QString path) {
    if (worker_thread) {
        // worker->request_cancel();
        // worker_thread->quit();
        // worker_thread->wait();
    }
    QtStatusProxy* proxy = new QtStatusProxy();
    QElapsedTimer timer;
    timer.start();
    connect(proxy, &QtStatusProxy::jobSetup,
        this, [this](QString name, uint64_t size) {
            view->setup_job(name.toStdString(), size);
        });
    connect(proxy, &QtStatusProxy::jobProgress,
        this, [this](uint64_t progress) {
            view->update_job_progress(progress);
        });

    worker_thread = new QThread;
    worker = new BCWorker(session, path, proxy);
    worker->moveToThread(worker_thread);

    connect(worker_thread, &QThread::started,
        worker, &BCWorker::load_trace);


    connect(worker, &BCWorker::finished,
        worker_thread, [this, timer]() {

            std::cout << "Worker thread quit peacefully after " << timer.elapsed() << " miliseconds" << std::endl;
            ui->ProgressBar->setValue(0);
            ui->ProgressText->setText("Idle");

            session.trace_view->show_trace(session.database.get());
            connect(ui->TraceView->selectionModel(), &QItemSelectionModel::selectionChanged,
                    this, &MainWindow::onSelectionChanged);

            worker_thread->quit();
        });

    connect(worker_thread, &QThread::finished,
        worker, &QObject::deleteLater);

    connect(worker_thread, &QThread::finished,
        this, [timer]() { std::cout << "Thread finished\n"; });
    connect(worker_thread, &QThread::finished,
        worker_thread, &QObject::deleteLater);

    worker_thread->start();
}

void MainWindow::onTraceContextMenu(const QPoint& pos) {

    QModelIndex index = ui->TraceView->indexAt(pos);
    if (!index.isValid()) return;

    QMenu contextMenu(tr("TraceStep menu"), this);
    QAction actionRename(tr("Rename object"), this);

    contextMenu.addAction(&actionRename);

    int row = index.row();

    connect(&actionRename, &QAction::triggered, this, [this, row]() {
        QModelIndex target = ui->TraceView->model()->index(row, 0);
        ui->TraceView->setCurrentIndex(target);
        ui->TraceView->edit(target);
    });

    contextMenu.exec(ui->TraceView->viewport()->mapToGlobal(pos));

}
