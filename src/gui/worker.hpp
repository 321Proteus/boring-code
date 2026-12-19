#pragma once

#include "view.hpp"
#include "project/session.hpp"
#include "util/file_type.hpp"
#include <QObject>
#include <atomic>
#include <iostream>
#include <memory>

class BCWorker : public QObject {
    Q_OBJECT
public:
    enum class LoadMode {
        Load,       // path is trace or a project
        AddTrace,   // path is a project, file the trace to put in it
        SelectTrace // path is a project, trace the one to show
    };

    BCWorker(std::shared_ptr<Session> sess, QString path, QtStatusProxy* proxy, LoadMode mode = LoadMode::Load,
            QString file = {}, qlonglong trace = 0)
        : session(std::move(sess)), path(std::move(path)), proxy(proxy), mode(mode), file(std::move(file)), trace(trace) {};

    BCImportStats stats;    // after an AddTrace

signals:
    void finished();
    void failed();
    void error(QString msg);

public slots:
    void load_trace() {
        std::cout << "Started loading " << path.toStdString() << std::endl;
        try {
            const std::string target = path.toStdString();
            if (mode == LoadMode::AddTrace) {
                session->project = BCProject::open(target);
                stats = session->add_trace(file.toStdString(), proxy);
            } else if (mode == LoadMode::SelectTrace) {
                session->open_project(target, proxy, trace);
            } else if (detect_type(target) == BCFileType::BCPROJECT) {
                session->open_project(target, proxy);
            } else {
                session->load_trace(target, proxy);
            }

        } catch (const std::exception& e) {
            proxy->show_error(e.what());
            emit failed();
            return;
        }
        
        if (cancelled) return;
        emit finished();
    }
    void request_cancel() { cancelled = true; }

private:
    std::shared_ptr<Session> session;
    QString path;
    QtStatusProxy* proxy;
    LoadMode mode;
    QString file;
    qlonglong trace;
    std::atomic<bool> cancelled = false;
};