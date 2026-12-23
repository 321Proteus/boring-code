#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include "gui/featured_panel.hpp"
#include "gui/address_panel.hpp"
#include "view.hpp"
#include "worker.hpp"
#include "project/session.hpp"
#include "analysis/simplify/simplifier.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QToolButton>
#include <QFileSystemWatcher>
#include <QTimer>
#include <QListWidgetItem>
#include <QMainWindow>
#include <memory>

QT_BEGIN_NAMESPACE
namespace Ui {
class MainWindow;
}
QT_END_NAMESPACE

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    MainWindow(Session& sess, QWidget *parent = nullptr);
    ~MainWindow();
    void loadTraceAsync(QString path, BCWorker::LoadMode mode = BCWorker::LoadMode::Load, QString file = {}, qlonglong trace = 0);
    void addTrace();
    void addTraceFile(const QString& file);
    void showImported(const BCImportStats& stats);
    void refreshTraceBox();
    void watchProject();

private:
    void setupShortcuts();
    void updateCodeView();
    void startSimplifying();
    void setupMenu();
    void detachViews();
    void updatePageBar();
    void showPage(quint64 row, bool select);
    void saveProject();
    bool saveProjectAs();
    void showMcpSetup();
    void saveCopyForAgent();
    void projectChangedOnDisk();
    void openFile(const QString& path);
    void commentOn(QListWidgetItem* item);
    void showSimplified(const BCSimplified& result, const QStringList& notes);
    void toggleDetails(QListWidgetItem* item);

private slots:
    void jumpToNeighbor(quint64 rawId, bool predecessor);
    void onSelectionChanged(const QItemSelection& selected, const QItemSelection& deselected);
    void onTraceContextMenu(const QPoint& pos);
    void jumpToObject(quint64 rawId);

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    FeaturedPanel* featured_panel;
    AddressPanel* address_panel;
    Ui::MainWindow *ui;
    Session& session;
    QThread* worker_thread = nullptr;
    bool loading = false;
    BCWorker* worker = nullptr;
    std::unique_ptr<QtViewModel> view;

    struct CodeSelection {
        std::vector<std::vector<BCInstruction>> path;
        QStringList notes;
        bool x64 = false;
    };
    QCheckBox* simplify_box = nullptr;
    QCheckBox* flags_box = nullptr;
    QCheckBox* libraries_box = nullptr;
    CodeSelection selection;
    std::shared_ptr<BCSimplified> simplified;     // what the code view shows, if anything
    QThread* simplify_thread = nullptr;
    bool selection_changed = false;
    QAction* save_action = nullptr;
    QAction* save_as_action = nullptr;
    QAction* add_trace_action = nullptr;
    QWidget* page_bar = nullptr;            // only for traces of more than one page
    QLabel* page_label = nullptr;
    QToolButton* page_previous = nullptr;
    QToolButton* page_next = nullptr;
    QLineEdit* page_row = nullptr;
    QComboBox* trace_box = nullptr;         // the traces of the project
    QComboBox* thread_box = nullptr;        // jumps to where a thread starts
    QFileSystemWatcher* project_watcher = nullptr;
    QTimer* project_changed_timer = nullptr;    // lets a burst of writes finish
    QWidget* reload_bar = nullptr;              // in the status bar, when another program changed the project
    QAction* mcp_action = nullptr;
    QAction* agent_copy_action = nullptr;
};
#endif // MAINWINDOW_H
