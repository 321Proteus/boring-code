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
    BCWorker(std::shared_ptr<Session> sess, QString path, QtStatusProxy* proxy)
        : session(std::move(sess)), path(std::move(path)), proxy(proxy) {};

signals:
    void finished();
    void failed();
    void error(QString msg);

public slots:
    void load_trace() {
        std::cout << "Started loading " << path.toStdString() << std::endl;
        try {
            const std::string file = path.toStdString();
            if (detect_type(file) == BCFileType::BCPROJECT) session->open_project(file, proxy);
            else session->load_trace(file, proxy);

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
    std::atomic<bool> cancelled = false;
};