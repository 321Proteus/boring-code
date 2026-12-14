#pragma once

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QShortcut>
#include <QTextEdit>
#include <algorithm>

/**
 * @brief Window-wide actions that work on whatever view has focus
 *
 * Copy: any QAbstractItemView (list, table, tree, ...) copies its selected rows as tab separated
 *      text, in the order they appear on screen. A widget that is not an item view (or wants
 *      different text) can implement IClipboardSource instead.
 * Find: wrap an item view with PanelWidget::attach(view) (see panel.hpp)
 *
 * Usage: ViewActions::installCopy(mainWindow) in the window constructor
 * 
*/

class IClipboardSource {
public:
    virtual ~IClipboardSource() = default;
    virtual QString clipboardText() const = 0;
};

namespace ViewActions {

inline QString selectionText(QAbstractItemView* view) {

    if (!view->selectionModel()) return {};

    struct Cell { int y; int column; QString text; };
    QList<Cell> cells;

    for (const QModelIndex& i : view->selectionModel()->selectedIndexes()) {
        QRect r = view->visualRect(i);
        if (r.isNull()) continue;
        QString text = i.data(Qt::DisplayRole).toString();

        if (QWidget* widget = text.isEmpty() ? view->indexWidget(i) : nullptr) {
            QStringList parts;
            for (const QLabel* label : widget->findChildren<QLabel*>()) parts << label->text();
            text = parts.join(' ');
        }
        
        cells.append({ r.y(), i.column(), text });
    }

    std::sort(cells.begin(), cells.end(), [](const Cell& a, const Cell& b) {
        return a.y != b.y ? a.y < b.y : a.column < b.column;
    });

    QStringList lines, row; int y = 0;
    for (int n = 0; n < cells.size(); n++) {
        if (n > 0 && cells[n].y != y) { lines << row.join('\t'); row.clear(); }
        y = cells[n].y;
        row << cells[n].text;
    }
    if (!row.isEmpty()) lines << row.join('\t');

    return lines.join('\n');
}

inline QString copyTextFor(QWidget* focus) {

    if (qobject_cast<QLineEdit*>(focus) ||
        qobject_cast<QTextEdit*>(focus) ||
        qobject_cast<QPlainTextEdit*>(focus)
    )
        return {};

    for (QWidget* w = focus; w; w = w->parentWidget()) {
        if (auto* src = dynamic_cast<IClipboardSource*>(w)) return src->clipboardText();
        if (auto* view = qobject_cast<QAbstractItemView*>(w)) return selectionText(view);
    }
    return {};
}

inline void installCopy(QWidget* window) {
    QShortcut* copy = new QShortcut(QKeySequence::Copy, window);

    QObject::connect(copy, &QShortcut::activated, window, []() {
        QWidget* fw = QApplication::focusWidget();
        if (!fw) return;

        QString text = copyTextFor(fw);
        if (!text.isEmpty()) QApplication::clipboard()->setText(text);
    });

}

} // namespace ViewActions
