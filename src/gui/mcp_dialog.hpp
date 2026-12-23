#pragma once

#include <QCheckBox>
#include <QClipboard>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QTabWidget>
#include <QVBoxLayout>

// Tells how to connect an AI agent to a project: the command that starts the MCP server on it, ready to be pasted
// into the settings of the agent. The agent works on the project file while it is not open for changes here
class McpDialog : public QDialog {
public:
    McpDialog(const QString& project, QWidget* parent = nullptr) : QDialog(parent) {
        setWindowTitle("MCP server for AI agents");
        setMinimumWidth(640);

        const QString server = serverPath();
        const bool found = QFileInfo::exists(server);

        auto* layout = new QVBoxLayout(this);
        auto* intro = new QLabel(QString(
            "An AI agent can read this project through the BoringCode MCP server: its traces, blocks, loops and code, "
            "and compare traces. It works on the project file by itself, so <b>save and close what you do not want it to "
            "change</b>, or give it a copy.<br><br>Project: <b>%1</b>").arg(project.toHtmlEscaped()), this);
        intro->setWordWrap(true);
        layout->addWidget(intro);

        if (!found) {
            auto* missing = new QLabel(QString("<font color='#b00020'>BoringCodeMCP was not found next to the program (%1). "
                "Build it, or change the path below.</font>").arg(server.toHtmlEscaped()), this);
            missing->setWordWrap(true);
            layout->addWidget(missing);
        }

        auto* write = new QCheckBox("Let the agent rename blocks and write comments (changes the project)", this);
        layout->addWidget(write);

        auto* tabs = new QTabWidget(this);
        auto* command = new QPlainTextEdit(this);
        auto* json = new QPlainTextEdit(this);
        for (QPlainTextEdit* box : { command, json }) {
            box->setReadOnly(true);
            box->setLineWrapMode(QPlainTextEdit::WidgetWidth);
            box->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        }
        tabs->addTab(command, "Claude Code (command)");
        tabs->addTab(json, "JSON (Claude Desktop, .mcp.json)");
        layout->addWidget(tabs);

        auto refresh = [=]() {
            QStringList args = { project };
            if (write->isChecked()) args << "--write";

            QStringList words = { "claude", "mcp", "add", "boringcode", "--", server };
            words += args;
            QStringList quoted;
            for (const QString& word : words) quoted << quote(word);
            command->setPlainText(quoted.join(' '));

            QJsonObject entry { { "command", server }, { "args", QJsonArray::fromStringList(args) } };
            QJsonObject config { { "mcpServers", QJsonObject { { "boringcode", entry } } } };
            json->setPlainText(QString::fromUtf8(QJsonDocument(config).toJson(QJsonDocument::Indented)));
        };
        connect(write, &QCheckBox::toggled, this, refresh);
        refresh();

        auto* buttons = new QHBoxLayout;
        auto* copy = new QPushButton("Copy", this);
        auto* close = new QPushButton("Close", this);
        buttons->addStretch();
        buttons->addWidget(copy);
        buttons->addWidget(close);
        layout->addLayout(buttons);

        connect(copy, &QPushButton::clicked, this, [=]() {
            auto* box = qobject_cast<QPlainTextEdit*>(tabs->currentWidget());
            if (box) QGuiApplication::clipboard()->setText(box->toPlainText());
        });
        connect(close, &QPushButton::clicked, this, &QDialog::accept);
    }

    // Where BoringCodeMCP is: next to this program, or one folder up in a build tree
    static QString serverPath() {
#ifdef Q_OS_WIN
        const QString file = "BoringCodeMCP.exe";
#else
        const QString file = "BoringCodeMCP";
#endif
        const QString dir = QCoreApplication::applicationDirPath();
        for (const QString& candidate : { dir + "/" + file, dir + "/../" + file })
            if (QFileInfo::exists(candidate)) return QDir::cleanPath(candidate);
        return QDir::cleanPath(dir + "/" + file);
    }

private:
    static QString quote(const QString& word) {
        if (!word.isEmpty() && !word.contains(QRegularExpression("[\\s\"']"))) return word;
        QString escaped = word;
        escaped.replace('"', "\\\"");
        return "\"" + escaped + "\"";
    }
};
