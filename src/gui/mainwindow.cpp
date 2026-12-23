#include "mainwindow.h"
#include <cassert>
#include <iostream>
#include <memory>
#include "./ui_mainwindow.h"
#include "model/address.hpp"
#include "model/database.hpp"
#include "util/file_type.hpp"
#include "model/object.hpp"
#include "binary/provider.hpp"
#include <capstone/capstone.h>
#include "view.hpp"
#include "worker.hpp"
#include "modules_dialog.hpp"
#include "mcp_dialog.hpp"
#include "trace_model.hpp"
#include "project/session.hpp"
#include "model/view.hpp"
#include <QDragEnterEvent>
#include <QHBoxLayout>
#include <QMimeData>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QPushButton>
#include <QStatusBar>
#include <QInputDialog>
#include <QLocale>
#include <QRegularExpression>
#include <QMenu>
#include <QMessageBox>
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
#include <functional>
#include <set>
#include <string>
#include <vector>
#include "panel.hpp"
#include "view_actions.hpp"

static constexpr int ADDRESS_ROLE = Qt::UserRole + 2;    // the instruction a code line shows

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
    setupMenu();

    ui->CodeView->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(ui->CodeView, &QListWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        QListWidgetItem* item = ui->CodeView->itemAt(pos);
        if (!item || !item->data(ADDRESS_ROLE).isValid()) return;
        QMenu menu(this);
        connect(menu.addAction("Comment..."), &QAction::triggered, this, [this, item]() { commentOn(item); });
        menu.exec(ui->CodeView->viewport()->mapToGlobal(pos));
    });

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
    
    PanelWidget::attach(ui->TraceView);
    PanelWidget::attach(ui->CodeView);

    simplify_box = new QCheckBox("Simplify", this);
    simplify_box->setEnabled(analysis_available());
    simplify_box->setToolTip(analysis_available()
        ? "Show what the selected steps do instead of their instructions"
        : "BoringCode was built without Triton");
    flags_box = new QCheckBox("Show flags", this);
    flags_box->setEnabled(false);

    QHBoxLayout* toggles = new QHBoxLayout;
    toggles->addWidget(simplify_box);
    toggles->addWidget(flags_box);
    libraries_box = new QCheckBox("Hide library code", this);
    libraries_box->setToolTip("Replace system library code in the trace with \"... (+N)\" rows");
    toggles->addWidget(libraries_box);
    toggles->addStretch();

    thread_box = new QComboBox(this);
    thread_box->setToolTip("Go to the first step of a thread");
    thread_box->hide();

    trace_box = new QComboBox(this);
    trace_box->setToolTip("Show another trace of the project");
    trace_box->hide();

    QHBoxLayout* selectors = new QHBoxLayout;
    selectors->addWidget(trace_box);
    selectors->addWidget(thread_box);
    selectors->addStretch();

    page_bar = new QWidget(this);
    QHBoxLayout* pages = new QHBoxLayout(page_bar);
    pages->setContentsMargins(0, 0, 0, 0);
    page_previous = new QToolButton(page_bar);
    page_previous->setText("<");
    page_previous->setToolTip("Previous page");
    page_label = new QLabel(page_bar);
    page_next = new QToolButton(page_bar);
    page_next->setText(">");
    page_next->setToolTip("Next page");
    page_row = new QLineEdit(page_bar);
    page_row->setPlaceholderText("Go to row");
    page_row->setMaximumWidth(110);
    for (QWidget* w : std::initializer_list<QWidget*> { page_previous, page_label, page_next, page_row }) pages->addWidget(w);
    page_bar->hide();
    selectors->addWidget(page_bar);

    connect(page_previous, &QToolButton::clicked, this, [this]() {
        if (auto* model = qobject_cast<TraceModel*>(ui->TraceView->model()); model && model->firstShownRow())
            showPage(model->firstShownRow() - 1, false);
    });
    connect(page_next, &QToolButton::clicked, this, [this]() {
        if (auto* model = qobject_cast<TraceModel*>(ui->TraceView->model()))
            showPage(model->firstShownRow() + TraceModel::PAGE_ROWS, false);
    });
    connect(page_row, &QLineEdit::returnPressed, this, [this]() {
        bool valid = false;
        const quint64 row = page_row->text().remove(QRegularExpression("[\\s,.]")).toULongLong(&valid);
        if (valid && row) showPage(row - 1, true);
    });
    ui->rightLayout->insertLayout(ui->rightLayout->indexOf(ui->TraceView->parentWidget()), selectors);

    connect(trace_box, &QComboBox::activated, this, [this](int index) {
        const qlonglong id = trace_box->itemData(index).toLongLong();
        if (id == session.trace_id || !session.project) return;
        if (loading) refreshTraceBox();
        loadTraceAsync(QString::fromStdString(session.project->path()), BCWorker::LoadMode::SelectTrace, {}, id);
    });

    connect(thread_box, &QComboBox::activated, this, [this](int index) {
        auto* model = qobject_cast<TraceModel*>(ui->TraceView->model());
        if (!model) return;
        const int row = model->rowForStep(thread_box->itemData(index).toULongLong());
        ui->tabWidget->setCurrentIndex(0);
        ui->TraceView->selectRow(row);
        ui->TraceView->scrollTo(model->index(row, 0), QAbstractItemView::PositionAtTop);
    });
    
    ui->leftLayout->insertLayout(0, toggles);
    
    connect(simplify_box, &QCheckBox::toggled, flags_box, &QWidget::setEnabled);
    connect(simplify_box, &QCheckBox::toggled, this, &MainWindow::updateCodeView);
    connect(flags_box, &QCheckBox::toggled, this, [this]() {
        if (simplified) showSimplified(*simplified, selection.notes);
    });
    connect(ui->CodeView, &QListWidget::itemDoubleClicked, this, &MainWindow::toggleDetails);
    
    connect(ui->DetailsView, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item) {
        const QVariant before = item->data(0, PREDECESSOR_ROLE), after = item->data(0, SUCCESSOR_ROLE);
        if (!before.isValid() && !after.isValid()) return;
        const bool predecessor = before.isValid();
        const quint64 id = (predecessor ? before : after).toULongLong();
        // later, as selecting the step rebuilds the tree the click came from
        QTimer::singleShot(0, this, [this, id, predecessor]() { jumpToNeighbor(id, predecessor); });
    });

    connect(libraries_box, &QCheckBox::toggled, this, [this](bool hide) {
        if (auto* model = qobject_cast<TraceModel*>(ui->TraceView->model())) model->setHideLibraries(hide);
    });
    connect(ui->TraceView, &QTableView::doubleClicked, this, [this](const QModelIndex& index) {
        if (auto* model = qobject_cast<TraceModel*>(ui->TraceView->model())) model->expand(index.row());
    });

    ui->TraceView->horizontalHeader()->setVisible(true);

    featured_panel = new FeaturedPanel(ui->tab_2);
    ui->gridLayout_2->addWidget(featured_panel);
    connect(featured_panel, &FeaturedPanel::entryActivated, this, &MainWindow::jumpToObject);

    address_panel = new AddressPanel(this);
    const int address_tab = ui->tabWidget->addTab(address_panel, "Address Lookup");
    connect(address_panel, &AddressPanel::entryActivated, this, &MainWindow::jumpToObject);

    QShortcut* goto_address = new QShortcut(QKeySequence("Ctrl+G"), this);
    connect(goto_address, &QShortcut::activated, this, [this, address_tab]() {
        ui->tabWidget->setCurrentIndex(address_tab);
        address_panel->focusInput();
    });

    if (session.has("path")) {
        loadTraceAsync(QString::fromStdString(session.get<std::string>("path")));
    }

}

void MainWindow::setupMenu() {

    QMenu* file = ui->menubar->addMenu("&File");

    QAction* open = file->addAction("&Open...");
    open->setShortcut(QKeySequence::Open);
    connect(open, &QAction::triggered, this, [this]() {
        const QString path = QFileDialog::getOpenFileName(this, "Open a trace or a project", {},
            "Traces and projects (*.bin *.bcproj);;All files (*)");
        if (!path.isEmpty()) openFile(path);
    });

    save_action = file->addAction("&Save project...");
    save_action->setShortcut(QKeySequence::Save);
    save_action->setEnabled(false);
    connect(save_action, &QAction::triggered, this, &MainWindow::saveProject);

    save_as_action = file->addAction("Save project &as...");
    save_as_action->setShortcut(QKeySequence("Ctrl+Shift+S"));
    save_as_action->setEnabled(false);
    connect(save_as_action, &QAction::triggered, this, &MainWindow::saveProjectAs);

    add_trace_action = file->addAction("&Add trace to project...");
    add_trace_action->setEnabled(false);
    connect(add_trace_action, &QAction::triggered, this, &MainWindow::addTrace);

    QMenu* tools = ui->menubar->addMenu("&Tools");

    agent_copy_action = tools->addAction("Save a &copy for an agent...");
    agent_copy_action->setToolTip("Writes a copy of the project that an AI agent can work on, leaving this one as it is");
    agent_copy_action->setEnabled(false);
    connect(agent_copy_action, &QAction::triggered, this, &MainWindow::saveCopyForAgent);

    mcp_action = tools->addAction("&MCP server for AI agents...");
    mcp_action->setEnabled(false);
    connect(mcp_action, &QAction::triggered, this, &MainWindow::showMcpSetup);

    // When an agent (or anything else) changes the project file, this offers to open it again
    project_watcher = new QFileSystemWatcher(this);
    project_changed_timer = new QTimer(this);
    project_changed_timer->setSingleShot(true);
    project_changed_timer->setInterval(500);
    connect(project_watcher, &QFileSystemWatcher::fileChanged, this, [this]() {
        watchProject();     // a file that was replaced is not watched any more
        project_changed_timer->start();
    });
    connect(project_changed_timer, &QTimer::timeout, this, &MainWindow::projectChangedOnDisk);

    reload_bar = new QWidget(this);
    auto* bar = new QHBoxLayout(reload_bar);
    bar->setContentsMargins(4, 0, 4, 0);
    bar->addWidget(new QLabel("The project was changed by another program."));
    auto* reload = new QPushButton("Reload", reload_bar);
    bar->addWidget(reload);
    ui->statusbar->addPermanentWidget(reload_bar);
    reload_bar->hide();
    connect(reload, &QPushButton::clicked, this, [this]() {
        if (!session.project || loading) return;
        reload_bar->hide();
        loadTraceAsync(QString::fromStdString(session.project->path()), BCWorker::LoadMode::SelectTrace, {}, session.trace_id);
    });
}

void MainWindow::watchProject() {
    const QStringList watched = project_watcher->files();
    if (!watched.isEmpty()) project_watcher->removePaths(watched);
    if (session.project) project_watcher->addPath(QString::fromStdString(session.project->path()));
}

void MainWindow::projectChangedOnDisk() {
    if (!session.project || loading) return;
    // Our own writes do not count, only those of another connection
    if (session.project->changed_elsewhere()) reload_bar->show();
}

void MainWindow::showMcpSetup() {
    if (!session.project) return;
    McpDialog(QString::fromStdString(session.project->path()), this).exec();
}

// The agent gets a copy to work on, and this window stays on the original
void MainWindow::saveCopyForAgent() {
    if (!session.project) return;

    const QFileInfo original(QString::fromStdString(session.project->path()));
    const QString start = original.dir().filePath(original.completeBaseName() + "_agent.bcproj");
    QString path = QFileDialog::getSaveFileName(this, "Save a copy for an agent", start, "BoringCode projects (*.bcproj)");
    if (path.isEmpty()) return;
    if (!path.endsWith(".bcproj")) path += ".bcproj";

    QApplication::setOverrideCursor(Qt::WaitCursor);
    QString error;
    try {
        session.project->copy_to(path.toStdString());
    } catch (const std::exception& e) {
        error = e.what();
    }
    QApplication::restoreOverrideCursor();

    if (!error.isEmpty()) {
        session.status_view->show_error(error.toStdString());
        return;
    }
    McpDialog(path, this).exec();
}

void MainWindow::addTrace() {
    if (!session.project) return;
    if (loading) {
        session.status_view->show_error("Another file is still loading");
        return;
    }

    const QString file = QFileDialog::getOpenFileName(this, "Add a trace of the same program", {},
        "Traces (*.bin);;All files (*)");
    if (!file.isEmpty()) addTraceFile(file);
}

void MainWindow::addTraceFile(const QString& file) {
    if (!session.project) return;
    if (loading) {
        session.status_view->show_error("Another file is still loading");
        return;
    }

    // The import writes the project over again, which needs it to be closed here
    const QString project_path = QString::fromStdString(session.project->path());
    session.project.reset();
    loadTraceAsync(project_path, BCWorker::LoadMode::AddTrace, file);
}

// Lists the traces of the project, only if there is more than one
void MainWindow::refreshTraceBox() {
    trace_box->clear();
    if (session.project) {
        const auto traces = session.project->traces();
        for (const auto& [id, name] : traces) {
            trace_box->addItem(QString("Trace %1: %2").arg(id).arg(QString::fromStdString(name)), (qlonglong)id);
            if (id == session.trace_id) trace_box->setCurrentIndex(trace_box->count() - 1);
        }
        trace_box->setVisible(traces.size() > 1);
    } else {
        trace_box->hide();
    }
    add_trace_action->setEnabled(session.project != nullptr);
    mcp_action->setEnabled(session.project != nullptr);
    agent_copy_action->setEnabled(session.project != nullptr);
}

// Asks where to put the project, and goes on working on it there. Returns whether it did
bool MainWindow::saveProjectAs() {

    const QString start = session.project ? QString::fromStdString(session.project->path()) : QString();
    QString path = QFileDialog::getSaveFileName(this, "Save project as", start, "BoringCode projects (*.bcproj)");
    if (path.isEmpty()) return false;
    if (!path.endsWith(".bcproj")) path += ".bcproj";

    QApplication::setOverrideCursor(Qt::WaitCursor);
    QString error;
    try {
        session.save_project_as(path.toStdString());
    } catch (const std::exception& e) {
        error = e.what();
    }
    QApplication::restoreOverrideCursor();

    if (!error.isEmpty()) {
        session.status_view->show_error(error.toStdString());
        return false;
    }
    setWindowTitle("BoringCode - " + QFileInfo(path).fileName());
    refreshTraceBox();
    watchProject();
    reload_bar->hide();
    return true;
}

void MainWindow::saveProject() {

    // Without a project (it could not be saved next to the trace) one is made first
    if (!session.project && !saveProjectAs()) return;

    QApplication::setOverrideCursor(Qt::WaitCursor);
    std::vector<BCFileEntry> files;
    QString error;
    try {
        files = session.project->file_entries();
    } catch (const std::exception& e) {
        error = e.what();
    }
    QApplication::restoreOverrideCursor();
    if (!error.isEmpty()) {
        session.status_view->show_error(error.toStdString());
        return;
    }

    ModulesDialog dialog(std::move(files), this);
    if (dialog.exec() != QDialog::Accepted) return;

    QApplication::setOverrideCursor(Qt::WaitCursor);
    QStringList problems;
    try {
        for (const std::string& name : session.project->set_embedded(dialog.selection()))
            problems << QString::fromStdString(name);
    } catch (const std::exception& e) {
        error = e.what();
    }
    QApplication::restoreOverrideCursor();

    if (!error.isEmpty()) session.status_view->show_error(error.toStdString());
    else if (!problems.isEmpty())
        QMessageBox::warning(this, "Modules", "These could not be changed, as their files cannot be found:\n\n"
            + problems.join("\n"));
}

void MainWindow::commentOn(QListWidgetItem* item) {

    const BCAddr address = item->data(ADDRESS_ROLE).toULongLong();

    bool accepted = false;
    const QString text = QInputDialog::getText(this, "Comment",
        QString("Comment at %1 (leave empty to remove)").arg(QString::fromStdString(to_hex(address))),
        QLineEdit::Normal, QString::fromStdString(session.database->comment_at(address)), &accepted);
    if (!accepted) return;

    try {
        session.set_comment(address, text.trimmed().toStdString());
    } catch (const std::exception& e) {
        session.status_view->show_error(e.what());
    }
    updateCodeView();
}

void MainWindow::openFile(const QString& path) {

    switch (detect_type(path.toStdString())) {

        case BCFileType::BCTRACE:
            if (session.project && !loading) {
                // A trace the project already has is just shown
                const BCTraceSource source = fingerprint_of(path.toStdString());
                bool known = false;
                for (const BCTraceInfo& info : session.project->trace_infos())
                    if (source.size && info.source.size == source.size && info.source.crc == source.crc) known = true;

                if (!known) {
                    QMessageBox ask(this);
                    ask.setWindowTitle("Open a trace");
                    ask.setText(QString("A project is open (%1).\nAdd this trace to it?")
                        .arg(QFileInfo(QString::fromStdString(session.project->path())).fileName()));
                    ask.setInformativeText("A trace of the same program shares the project's names and comments. "
                        "Otherwise it is opened with a project of its own.");
                    QPushButton* add = ask.addButton("Add to the project", QMessageBox::AcceptRole);
                    QPushButton* separate = ask.addButton("Open separately", QMessageBox::DestructiveRole);
                    ask.addButton(QMessageBox::Cancel);
                    ask.exec();

                    if (ask.clickedButton() == add) { addTraceFile(path); break; }
                    if (ask.clickedButton() != separate) break;
                }
            }
            loadTraceAsync(path);
            break;

        case BCFileType::BCPROJECT:
            loadTraceAsync(path);
            break;

        case BCFileType::UNKNOWN:
            session.status_view->show_error("The provided file is not a valid BoringCode trace or project!");
            break;

        default:
            session.status_view->show_error("TODO: Pending reimplementation");
            break;

    }
}

void MainWindow::setupShortcuts() {
    ViewActions::installCopy(this);  // Ctrl+C for whichever item view has focus
}

MainWindow::~MainWindow()
{
    if (simplify_thread) simplify_thread->wait();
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
    
    openFile(path);

}

void MainWindow::onSelectionChanged(const QItemSelection& selected, const QItemSelection& deselected) {

    auto rows = ui->TraceView->selectionModel()->selectedRows();
    BCDatabase* db = this->session.database.get();

    updateCodeView();

    if (rows.size() == 1) {
        BCObjectId id((quint64)rows.first().data(Qt::UserRole).toULongLong());
        BCObject* object = db->store.get(id);
        object->dispatch_details(*session.details_view);
    }

    if (rows.isEmpty()) {
        for (int i=0;i<ui->DetailsView->topLevelItemCount();i++) {
            auto item = ui->DetailsView->topLevelItem(i);
            item->takeChildren();
            item->setText(1, "");
        }
    }

}

void MainWindow::updateCodeView() {

    BCDatabase* db = session.database.get();
    BCCodeProviderRegistry* prov_reg = session.provider_registry.get();
    if (!db || !ui->TraceView->selectionModel()) return;

    auto rows = ui->TraceView->selectionModel()->selectedRows();
    std::sort(rows.begin(), rows.end(), [](const QModelIndex& a, const QModelIndex& b) { return a.row() < b.row(); });

    ui->CodeView->clear();
    selection = {};
    simplified.reset();
    if (rows.isEmpty() || !prov_reg) return;

    if (auto* model = qobject_cast<TraceModel*>(ui->TraceView->model())) {
        const QVariant first = model->index(rows.first().row(), TraceModel::THREAD_COLUMN).data();
        if (first != model->index(rows.last().row(), TraceModel::THREAD_COLUMN).data())
            selection.notes << "The selection spans threads, which did not run one after the other";
    }

    for (const QModelIndex& index : rows) {

        BCObjectId id((quint64)index.data(Qt::UserRole).toULongLong());
        BCObject* object = db->store.get(id);

        if (id.type() == BCObjectType::Loop)
            selection.notes << QString("Only one iteration of %1 is shown").arg(QString::fromStdString(object->name));
        if (id.type() == BCObjectType::Syscall)
            selection.notes << QString("%1 is not modelled").arg(QString::fromStdString(object->name));

        for (const BCAddr address : object->get_code_addrs()) {
            BCCodeProvider* prov = prov_reg->find(address);
            if (prov != nullptr) selection.x64 = prov->is_64bit();
            selection.path.push_back(prov ? prov->get_bb(address) : std::vector<BCInstruction>{});
        }
    }

    if (simplify_box->isChecked()) {
        ui->CodeView->addItem("Simplifying...");
        startSimplifying();
        return;
    }

    for (const auto& bb : selection.path) {
        for (const BCInstruction& in : bb) {
            QString line = QString("%1\t%2\t%3").arg(to_hex(in.va), in.mnemonic, in.op_str);
            const std::string comment = db->comment_at(in.va);
            if (!comment.empty()) line += "\t; " + QString::fromStdString(comment);

            QListWidgetItem* item = new QListWidgetItem(line, ui->CodeView);
            item->setData(ADDRESS_ROLE, (qulonglong)in.va);
        }
    }

}

void MainWindow::startSimplifying() {

    if (simplify_thread) {
        selection_changed = true;
        return;
    }
    selection_changed = false;

    auto result = std::make_shared<BCSimplified>();
    simplify_thread = QThread::create([result, path = selection.path, x64 = selection.x64]() {
        *result = simplify_path(path, x64);
    });

    simplify_thread->setStackSize(64 * 1024 * 1024);

    connect(simplify_thread, &QThread::finished, this, [this, result, notes = selection.notes]() {
        simplify_thread->deleteLater();
        simplify_thread = nullptr;
        if (!simplify_box->isChecked()) return;
        if (selection_changed) {
            if (!selection.path.empty()) startSimplifying();
        } else if (!selection.path.empty()) {
            simplified = result;
            showSimplified(*result, notes);
        }
    });

    simplify_thread->start();

}

namespace {

constexpr int DETAILS_ROLE = Qt::UserRole;          // QStringList, empty on ordinary lines
constexpr int SHOWN_ROLE = Qt::UserRole + 1;        // how many lines are currently underneath
constexpr int SHORT_LINE = 120;
constexpr int DETAIL_LINE = 100;

bool isFlag(const std::string& target) {
    static const std::set<std::string> flags = { "cf", "pf", "af", "zf", "sf", "of", "df" };
    return flags.count(target) != 0;
}

QStringList wrapLine(const QString& text) {
    QStringList lines;
    int from = 0, depth = 0;

    while (from < text.size()) {
        const int indent = 4 + 2 * std::min(depth, 20);

        int length = std::min<int>(DETAIL_LINE, text.size() - from);
        if (from + length < text.size()) {
            const int space = text.lastIndexOf(' ', from + length - 1);
            if (space > from) length = space - from + 1;
        }

        const QString piece = text.mid(from, length);
        lines << QString(indent, ' ') + piece;
        depth = std::max<int>(0, depth + piece.count('(') - piece.count(')'));
        from += length;
    }
    
    return lines;
}

}

void MainWindow::showSimplified(const BCSimplified& result, const QStringList& notes) {

    ui->CodeView->clear();

    auto comment = [this](const QString& text, const QColor& colour = Qt::darkGray) {
        QListWidgetItem* item = new QListWidgetItem(text, ui->CodeView);
        item->setForeground(colour);
    };

    if (!result.error.empty()) {
        comment("Could not simplify: " + QString::fromStdString(result.error), Qt::darkRed);
        return;
    }

    const bool show_flags = flags_box->isChecked();
    const qsizetype hidden = show_flags ? 0 : std::count_if(result.effects.begin(), result.effects.end(),
        [](const BCEffect& effect) { return isFlag(effect.target); });

    comment(QString("; %1 instructions, %2 effects%3. Right-hand sides are values from before the selection")
        .arg(result.instructions).arg(result.effects.size())
        .arg(hidden ? QString(" (%1 flags hidden)").arg(hidden) : QString()));
    for (const QString& note : notes) comment("; " + note);
    for (const std::string& note : result.notes) comment("; " + QString::fromStdString(note));

    for (const BCEffect& effect : result.effects) {
        if (!show_flags && isFlag(effect.target)) continue;
        const QString target = QString::fromStdString(effect.target);
        const QString line = target + (effect.target == "jumps to" ? " " : " = ") + QString::fromStdString(effect.value);

        QListWidgetItem* item = new QListWidgetItem(ui->CodeView);
        if (line.size() <= SHORT_LINE && effect.where.empty()) {
            item->setText(line);
            continue;
        }

        QStringList details;
        if (line.size() > SHORT_LINE) details << wrapLine(line);
        if (!effect.where.empty()) details << "  where";
        for (const std::string& definition : effect.where) details << wrapLine(QString::fromStdString(definition));

        item->setText(line.size() > SHORT_LINE
            ? line.left(SHORT_LINE) + QString("...  [+] %1 characters").arg(line.size())
            : line + "  [+]");
        item->setData(DETAILS_ROLE, details);
        item->setToolTip("Double click to expand or collapse");
    }

}

void MainWindow::toggleDetails(QListWidgetItem* item) {

    const QStringList details = item->data(DETAILS_ROLE).toStringList();
    if (details.isEmpty()) return;

    const int row = ui->CodeView->row(item);
    const int shown = item->data(SHOWN_ROLE).toInt();

    if (shown) {
        for (int i = 0; i < shown; i++) delete ui->CodeView->takeItem(row + 1);
    } else {
        for (int i = 0; i < details.size(); i++) {
            ui->CodeView->insertItem(row + 1 + i, details[i]);
            ui->CodeView->item(row + 1 + i)->setForeground(Qt::darkBlue);
        }
    }

    item->setData(SHOWN_ROLE, shown ? 0 : (int)details.size());
    item->setText(shown ? item->text().replace("[-]", "[+]") : item->text().replace("[+]", "[-]"));

}


void MainWindow::loadTraceAsync(QString path, BCWorker::LoadMode mode, QString file, qlonglong trace) {
    if (loading) {
        session.status_view->show_error("Another file is still loading");
        return;
    }
    loading = true;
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

    connect(proxy, &QtStatusProxy::jobError,
        this, [this](QString message) {
            view->show_error(message.toStdString());
        });

    // The views keep reading the current session, so the new file is loaded beside it
    auto loaded = std::make_shared<Session>();

    worker_thread = new QThread;
    worker_thread->setStackSize(64 * 1024 * 1024);      // rules may run the simplifier here
    worker = new BCWorker(loaded, path, proxy, mode, file, trace);
    worker->moveToThread(worker_thread);

    connect(worker_thread, &QThread::started,
        worker, &BCWorker::load_trace);


    connect(worker, &BCWorker::failed,
        worker_thread, [this, path, mode]() {

            if (mode == BCWorker::LoadMode::AddTrace) {
                try { session.project = BCProject::open(path.toStdString()); }
                catch (const std::exception& e) { session.status_view->show_error(e.what()); }
            }
            
            refreshTraceBox();
            watchProject();
            ui->ProgressBar->setValue(0);
            ui->ProgressText->setText("Idle");
            loading = false;
            worker_thread->quit();
        });

    connect(worker, &BCWorker::finished,
        worker_thread, [this, timer, path, loaded, mode, worker = this->worker]() {

            std::cout << "Worker thread quit peacefully after " << timer.elapsed() << " miliseconds" << std::endl;
            ui->ProgressBar->setValue(0);
            ui->ProgressText->setText("Idle");
            loading = false;

            // Nothing may repaint between these two, and the events are not processed until we return
            detachViews();
            session.take(std::move(*loaded));

            session.trace_view->show_trace(session.database.get());
            if (auto* model = qobject_cast<TraceModel*>(ui->TraceView->model())) {
                connect(model, &QAbstractItemModel::modelReset, this, &MainWindow::updatePageBar);
                model->setProviders(session.provider_registry.get());
                model->rename = [this](BCObjectId id, const std::string& name) {
                    try {
                        if (session.rename(id, name)) {
                            featured_panel->setEntries(*session.database, session.featured);
                            return true;
                        }
                        session.status_view->show_error("The name is empty or already taken");
                    } catch (const std::exception& e) {
                        session.status_view->show_error(e.what());
                    }
                    return false;
                };
                if (libraries_box->isChecked()) model->setHideLibraries(true);
            }
            
            const BCTrace& trace = session.database->trace;
            const bool threaded = trace.threads.size() > 1;
            thread_box->clear();
            for (size_t k = 0; k < trace.threads.size(); k++)
                thread_box->addItem(QString("Thread %1 (%2 steps)").arg(trace.threads[k].thread)
                    .arg(trace.span_end(k) - trace.threads[k].begin), (qulonglong)trace.threads[k].begin);
            thread_box->setVisible(threaded);
            ui->TraceView->setColumnHidden(TraceModel::THREAD_COLUMN, !threaded);
            save_action->setEnabled(true);
            save_as_action->setEnabled(true);
            refreshTraceBox();
            watchProject();
            reload_bar->hide();
            setWindowTitle(session.project ? "BoringCode - " + QFileInfo(QString::fromStdString(session.project->path())).fileName()
                : QString("BoringCode"));
            featured_panel->setEntries(*session.database, session.featured);
            address_panel->setDatabase(*session.database, session.provider_registry.get());
            connect(ui->TraceView->selectionModel(), &QItemSelectionModel::selectionChanged,
                    this, &MainWindow::onSelectionChanged);

            if (mode == BCWorker::LoadMode::AddTrace) showImported(worker->stats);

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

void MainWindow::showImported(const BCImportStats& s) {
    QString text = QString("Added as trace %1\n\n"
            "Basic blocks: %2 (%3 already known, %4 new)\n"
            "Blocks: %5 used (%6 already known, %7 new)\n"
            "Blocks split because of this trace: %8\n"
            "Loops: %9 used (%10 already known, %11 new)\n"
            "Syscalls: %12, exceptions: %13")
            .arg(s.trace_id)
            .arg(s.basic_blocks).arg(s.basic_blocks_shared).arg(s.basic_blocks - s.basic_blocks_shared)
            .arg(s.blocks).arg(s.blocks_shared).arg(s.blocks - s.blocks_shared)
            .arg(s.blocks_split)
            .arg(s.loops).arg(s.loops_shared).arg(s.loops_new)
            .arg(s.syscalls).arg(s.exceptions);

    if (s.files_referenced)
        text += QString("\n\n%1 new module file(s) are only referenced from where they were found, "
            "not held by the project. Use Save project (Ctrl+S) to keep them in it.").arg(s.files_referenced);

    if (s.files_same_image)
        text += QString("\n\n%1 module file(s) differ from the project's but load the same image "
            "(they differ only in parts that are not loaded, such as a signature or symbols), so their code is the same as in the other traces.").arg(s.files_same_image);

    QMessageBox::information(this, "Trace imported", text);
}

// Drops what refers to the loaded database, before it is replaced
void MainWindow::detachViews() {
    QAbstractItemModel* model = ui->TraceView->model();
    QItemSelectionModel* selected_rows = ui->TraceView->selectionModel();
    ui->TraceView->setModel(nullptr);
    delete selected_rows;
    delete model;

    ui->CodeView->clear();
    ui->DetailsView->clear();
    selection = {};
    simplified.reset();
}

void MainWindow::updatePageBar() {
    auto* model = qobject_cast<TraceModel*>(ui->TraceView->model());
    const bool paged = model && model->paged();
    page_bar->setVisible(paged);
    if (!paged) return;

    const quint64 first = model->firstShownRow(), end = first + model->rowCount(), total = model->totalRows();
    const QLocale numbers(QLocale::English);
    page_label->setText(QString("Rows %1-%2 of %3").arg(numbers.toString(first + 1), numbers.toString(end), numbers.toString(total)));
    page_previous->setEnabled(first > 0);
    page_next->setEnabled(end < total);
}

void MainWindow::showPage(quint64 row, bool select) {
    auto* model = qobject_cast<TraceModel*>(ui->TraceView->model());
    if (!model || row >= model->totalRows()) return;

    ui->TraceView->clearSelection();
    const int shown = model->showRow(row);
    if (select) {
        ui->TraceView->selectRow(shown);
        ui->TraceView->scrollTo(model->index(shown, 0), QAbstractItemView::PositionAtCenter);
        ui->TraceView->setFocus();
    } else {
        ui->TraceView->scrollToTop();
    }
}

// Goes to where the object comes right before (or after) the selected step, the closest such place
void MainWindow::jumpToNeighbor(quint64 rawId, bool predecessor) {

    BCDatabase* db = session.database.get();
    auto* model = qobject_cast<TraceModel*>(ui->TraceView->model());
    if (!db || !model) return;

    const auto rows = ui->TraceView->selectionModel()->selectedRows();
    if (rows.size() != 1) return;

    const BCTrace& trace = db->trace;
    const BCObjectId target(rawId);
    const size_t current = model->stepForRow(rows.first().row());
    const BCObjectId self = get_id(trace.steps[current]);

    auto matches = [&](size_t first) {
        if (first + 1 >= trace.size() || trace.span_of(first) != trace.span_of(first + 1)) return false;
        return get_id(trace.steps[first]) == (predecessor ? target : self)
            && get_id(trace.steps[first + 1]) == (predecessor ? self : target);
    };
    auto neighbor_of = [&](size_t step) { return predecessor ? step - 1 : step + 1; };
    
    auto matches_at = [&](size_t step) {
        if (predecessor && step == 0) return false;
        return matches(predecessor ? step - 1 : step);
    };

    for (size_t distance = 0; distance < trace.size(); distance++) {
        size_t at;

        if (current >= distance && matches_at(current - distance)) at = current - distance;
        else if (current + distance < trace.size() && matches_at(current + distance)) at = current + distance;
        else continue;

        const int row = model->rowForStep(neighbor_of(at));
        ui->TraceView->selectRow(row);
        ui->TraceView->scrollTo(model->index(row, 0), QAbstractItemView::PositionAtCenter);
        ui->TraceView->setFocus();
        return;
    }
}

void MainWindow::jumpToObject(quint64 rawId) {

    BCDatabase* db = session.database.get();
    if (!db) return;

    const BCObjectId target(rawId);
    const auto& steps = db->trace.steps;

    // The target may only occur inside a loop, in which case the loop's row is the place to go
    std::function<bool(const BCObject*)> contains = [&](const BCObject* object) {
        if (object->id == target) return true;
        if (auto* loop = dynamic_cast<const BCLoop*>(object))
            return std::any_of(loop->body.begin(), loop->body.end(), contains);
        if (auto* block = dynamic_cast<const BCBlock*>(object))
            return std::any_of(block->members.begin(), block->members.end(), contains);
        return false;
    };

    int found = -1;
    for (size_t row = 0; row < steps.size(); row++) {
        const BCObjectId id = get_id(steps[row]);
        if (id == target) { found = (int)row; break; }
        if (found < 0 && id.type() == BCObjectType::Loop && contains(db->store.get(id))) found = (int)row;
    }

    if (found >= 0) {
        // With library code hidden, the step may sit in a collapsed run, which then opens
        int shown = found;
        if (auto* model = qobject_cast<TraceModel*>(ui->TraceView->model())) shown = model->rowForStep(found);
        const size_t row = shown;

        ui->tabWidget->setCurrentIndex(0);
        QModelIndex idx = ui->TraceView->model()->index((int)row, 0);
        ui->TraceView->selectRow((int)row);
        ui->TraceView->scrollTo(idx, QAbstractItemView::PositionAtCenter);
        ui->TraceView->setFocus();
        return;
    }

    session.status_view->show_error("This block does not appear in the trace");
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
