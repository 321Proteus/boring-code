#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include "gui/featured_panel.hpp"
#include "gui/address_panel.hpp"
#include "view.hpp"
#include "worker.hpp"
#include "data/session.hpp"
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
    void loadTraceAsync(QString path);

private:
    void setupShortcuts();

private slots:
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
    BCWorker* worker = nullptr;
    std::unique_ptr<QtViewModel> view;
};
#endif // MAINWINDOW_H
