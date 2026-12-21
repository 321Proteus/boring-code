#pragma once

#include "row_search.hpp"
#include <QWidget>
#include <QAbstractItemView>
#include <QLabel>
#include <QTableView>
#include <QListWidget>
#include <QLineEdit>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QSizePolicy>
#include <QPainter>
#include <QShortcut>
#include <QScrollBar>
#include <algorithm>
#include <QElapsedTimer>
#include <QPushButton>
#include <QCheckBox>
#include <QRegularExpression>
#include <qevent.h>
#include <QHeaderView>
#include <QListView>
#include <QTreeView>
#include <QPointer>
#include <QTimer>
#include <QPointer>
#include <QTimer>
#include <iterator>
#include <vector>

class SearchBarWidget : public QWidget {
    Q_OBJECT
public:
    explicit SearchBarWidget(QWidget* parent = nullptr) : QWidget(parent) {

        setAttribute(Qt::WA_StyledBackground, true);
        setStyleSheet(" \
            SearchBarWidget { background-color: lightgray; border-radius: 4px 4px 0px 0px; } \
            QPushButton { padding: 3 5px; } \
        ");

        searchEdit = new QLineEdit(this);
        matchLabel = new QLabel(this);
        matchLabel->setText("0");

        wholeBox = new QCheckBox("Whole word", this);
        wholeBox->setToolTip("BLK_11 does not match BLK_117");

        prevButton = new QPushButton("Prev", this);
        nextButton = new QPushButton("Next", this);

        QHBoxLayout* layout = new QHBoxLayout(this);
        layout->setContentsMargins(6, 0, 6, 0);
        layout->addWidget(searchEdit);
        layout->addWidget(wholeBox);
        layout->addWidget(matchLabel);
        layout->addWidget(prevButton);
        layout->addWidget(nextButton);

        this->setFixedHeight(30);
        this->setVisible(false);

    }

    QPushButton* prevButton;
    QPushButton* nextButton;
    QLineEdit* searchEdit;
    QLabel* matchLabel;
    QCheckBox* wholeBox;

};

class MatchScrollBar : public QScrollBar {
    Q_OBJECT
public:
    explicit MatchScrollBar(QWidget* parent = nullptr) : QScrollBar(parent) {}

    void setMatches(const QList<QModelIndex>& rows, int total) {
        this->rows = rows;
        this->total = total;
        this->set = nullptr;
        update();
    }

    // The same for the rows [first, first + total) of a set, which must stay around until other matches are set
    void setMatches(const RowSet* set, uint64_t first, int total) {
        this->rows.clear();
        this->total = total;
        this->set = set;
        this->first = first;
        update();
    }

protected:
    void paintEvent(QPaintEvent* event) override {
        QScrollBar::paintEvent(event);
        QStyleOptionSlider opt;
        initStyleOption(&opt);

        QRect bb = style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarGroove, this);

        QPainter painter(this);
        painter.setClipRect(event->rect());
        painter.setBrush(QColor(255, 12, 0, 180));
        painter.setPen(Qt::NoPen);

        QList<QRect> marks;
        // Many matches share a pixel row, and drawing each of them again is slow
        std::vector<bool> used(std::max(bb.height(), 0) + 1);

        for (const QModelIndex& row : rows) {
            double pos = (double)row.row() / total;

            int x = bb.top();
            int y = pos * bb.height();
            if (y >= 0 && y < (int)used.size()) {
                if (used[y]) continue;
                used[y] = true;
            }
            int w = width();
            int h = std::max(bb.height() / total, 1);

            marks.append(QRect(x, y, w, h));
        }

        for (int y = 0; set && total > 0 && y < bb.height(); y++) {
            const uint64_t from = first + (uint64_t)total * y / bb.height(), to = first + (uint64_t)total * (y + 1) / bb.height();
            if (set->next(from, std::max(to, from + 1)) >= 0) marks.append(QRect(bb.top(), y, width(), 1));
        }

        painter.drawRects(marks);
    }

private:
    QList<QModelIndex> rows;
    int total = 0;
    const RowSet* set = nullptr;
    uint64_t first = 0;

};

class PanelWidget : public QWidget {
    Q_OBJECT
public:
    // Adds the find bar (Ctrl+F), match markers and scrolling to any item view that already sits in
    // a layout. This is all a new view needs to support searching:
    //     PanelWidget::attach(myTableView);
    static PanelWidget* attach(QAbstractItemView* view) {
        QWidget* host = view->parentWidget();
        QLayout* layout = host ? findLayoutOf(host->layout(), view) : nullptr;
        if (!layout) {
            qWarning("PanelWidget::attach: the view must be placed in a layout first");
            return nullptr;
        }
        return new PanelWidget(layout, view);
    }

    // Call when rows were hidden/shown without the model knowing (e.g. a filter), so old matches go away
    void refreshSearch() {
        resetResults();
        search();
    }

    explicit PanelWidget(QLayout* parent = nullptr, QAbstractItemView* view = nullptr)
        : QWidget(parent->parentWidget()), view(view) {

        setAttribute(Qt::WA_StyledBackground, true);
        parent->replaceWidget(view, this);
        view->setParent(this);

        if (QBoxLayout* parentBox = qobject_cast<QBoxLayout*>(parent))
            parentBox->setStretch(parentBox->indexOf(this), 1);

        if (QTableView* tableView = qobject_cast<QTableView*>(view)) {
            QHeaderView* header = tableView->horizontalHeader();
            header->setSectionResizeMode(QHeaderView::Interactive);
            header->setStretchLastSection(true);
        }

        m_searchBar = new SearchBarWidget(this);

        view->setSizePolicy(QSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding));

        QShortcut* searchShortcut = new QShortcut(QKeySequence::Find, this);
        searchShortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(searchShortcut, &QShortcut::activated, this, &PanelWidget::toggleSearchBar);
        
        connect(m_searchBar->searchEdit, &QLineEdit::textChanged, this, &PanelWidget::search);
        // Old results can't be refined across modes, so start from scratch
        connect(m_searchBar->wholeBox, &QCheckBox::toggled, this, &PanelWidget::refreshSearch);

        this->scrollbar = new MatchScrollBar;
        view->setVerticalScrollBar(this->scrollbar);

        currentMatch = 0;

        searchTimer = new QTimer(this);
        searchTimer->setInterval(0);
        connect(searchTimer, &QTimer::timeout, this, &PanelWidget::searchStep);
        
        connect(m_searchBar->prevButton, &QPushButton::clicked, this, &PanelWidget::searchPrev);
        connect(m_searchBar->nextButton, &QPushButton::clicked, this, &PanelWidget::searchNext);

    };

    // A QTableWidget resets its model while being destroyed, when the scrollbar is already gone
    ~PanelWidget() override {
        if (searchModel) searchModel->disconnect(this);
    }

    void paintEvent(QPaintEvent* event) override {
        QStyleOption opt;
        opt.initFrom(this);
        QPainter p(this);
        style()->drawPrimitive(QStyle::PE_FrameWindow, &opt, &p, this);
    }

    void resizeEvent(QResizeEvent* event) override {
        int margin = 6;
        view->resize(width() - margin*2, height() - margin*2);
        view->move(margin, margin);
        m_searchBar->resize(0.8 * width(), 30);
        m_searchBar->move(0.1 * width(), height() - 30);
    }

private slots:
    void toggleSearchBar() {

        if (m_searchBar->isVisible()) {
            m_searchBar->hide();
            m_searchBar->searchEdit->clearFocus();
            scrollbar->setMatches({}, 0);
        } else {
            m_searchBar->show();
            m_searchBar->searchEdit->setFocus();
            if (rowSearch()) markRows();
            else if (view->model() && view->model() == searchModel)
                scrollbar->setMatches(lastMatches, view->model()->rowCount());
        }
    }

    // Drops any running search and starts over with the current query
    void search() {

        searchTimer->stop();

        QAbstractItemModel* model = view->model();
        if (!model) return;
        trackModel(model);

        const QString newQuery = m_searchBar->searchEdit->text();

        const bool whole = m_searchBar->wholeBox->isChecked();

        // A longer query can only match a subset of the last completed search. Not true for whole
        // words: BLK_11 is not among the matches of BLK_1
        refining = !whole && !lastQuery.isEmpty() && newQuery.startsWith(lastQuery);
        candidates = refining ? lastMatches : QModelIndexList();

        resetResults();
        clearSelectionQuietly();

        if (newQuery.trimmed().isEmpty()) {
            m_searchBar->matchLabel->setText("0");
            return;
        }

        query = newQuery;
        wholeRegex = whole
            ? QRegularExpression("(?<!\\w)" + QRegularExpression::escape(query) + "(?!\\w)",
                QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption)
            : QRegularExpression();
        found.clear();
        nextCandidate = 0;
        if (IRowSearch* source = rowSearch()) {
            foundRows.reset(source->totalRows());
            source->beginSearch([this](const QString& text) { return matches(text); });
        }
        m_searchBar->matchLabel->setText("Searching...");
        searchTimer->start();

    }

private:
    static QLayout* findLayoutOf(QLayout* layout, QWidget* widget) {
        if (!layout) return nullptr;
        if (layout->indexOf(widget) >= 0) return layout;
        for (int i = 0; i < layout->count(); i++)
            if (QLayout* sub = layout->itemAt(i)->layout())
                if (QLayout* found = findLayoutOf(sub, widget)) return found;
        return nullptr;
    }

    static bool rowHidden(QAbstractItemView* v, const QModelIndex& i) {
        if (auto* t = qobject_cast<QTableView*>(v)) return t->isRowHidden(i.row());
        if (auto* l = qobject_cast<QListView*>(v))  return l->isRowHidden(i.row());
        if (auto* t = qobject_cast<QTreeView*>(v))  return t->isRowHidden(i.row(), i.parent());
        return false;
    }

    static constexpr int SLICE_MS = 10;

    QString lastQuery;
    QModelIndexList lastMatches;
    MatchScrollBar* scrollbar;

    QTimer* searchTimer;
    QPointer<QAbstractItemModel> searchModel;
    QString query;
    QModelIndexList candidates;
    QModelIndexList found;
    qint64 nextCandidate = 0;
    bool refining = false;
    QRegularExpression wholeRegex;  // empty pattern = plain substring search

    bool matches(const QString& text) const {
        return wholeRegex.pattern().isEmpty()
            ? text.contains(query, Qt::CaseInsensitive)
            : text.contains(wholeRegex);
    }

    // Null for a model that is searched cell by cell
    IRowSearch* rowSearch() const {
        return searchModel && searchModel == view->model() ? dynamic_cast<IRowSearch*>(searchModel.data()) : nullptr;
    }

    void searchRowsStep(IRowSearch* source) {

        constexpr uint64_t PART = 1 << 16;
        const uint64_t total = source->totalRows();

        QElapsedTimer slice;
        slice.start();

        while ((uint64_t)nextCandidate < total) {
            const uint64_t to = std::min<uint64_t>(nextCandidate + PART, total);
            source->searchRows(nextCandidate, to, foundRows);
            nextCandidate = to;

            if (slice.elapsed() >= SLICE_MS && to < total) {
                m_searchBar->matchLabel->setText(QString("Searching... %1%").arg(100 * to / total));
                return;
            }
        }

        searchTimer->stop();

        currentRow = foundRows.next(0);
        currentMatch = 0;
        if (currentRow < 0) {
            m_searchBar->matchLabel->setText("Not found");
            return;
        }

        view->selectionModel()->blockSignals(true);
        select();
        view->selectionModel()->blockSignals(false);
        view->viewport()->update();
        markRows();
    }

    void markRows() {
        IRowSearch* source = rowSearch();
        if (source && currentRow >= 0 && m_searchBar->isVisible())
            scrollbar->setMatches(&foundRows, source->firstShownRow(), view->model()->rowCount());
    }

    void searchStep() {

        QAbstractItemModel* model = searchModel;
        if (!model || model != view->model()) {
            searchTimer->stop();
            resetResults();
            return;
        }

        if (IRowSearch* source = rowSearch()) {
            searchRowsStep(source);
            return;
        }

        const int rows = model->rowCount();
        const qint64 total = refining ? candidates.size() : (qint64)rows * model->columnCount();

        QElapsedTimer slice;
        slice.start();

        while (nextCandidate < total) {
            const QModelIndex index = refining
                ? candidates[nextCandidate]
                : model->index(int(nextCandidate % rows), int(nextCandidate / rows));
            nextCandidate++;

            if (!rowHidden(view, index) && matches(index.data(Qt::DisplayRole).toString()))
                found.append(index);

            if (nextCandidate % 256 == 0 && slice.elapsed() >= SLICE_MS) return;
        }

        searchTimer->stop();

        lastQuery = query;
        lastMatches = found;
        currentMatch = 0;
        scrollbar->setMatches(lastMatches, rows);

        if (lastMatches.empty()) m_searchBar->matchLabel->setText("Not found");
        else {
            view->selectionModel()->blockSignals(true);
            select();
            view->selectionModel()->blockSignals(false);
            view->viewport()->update();
        }

    }

    void resetResults() {
        lastQuery.clear();
        lastMatches.clear();
        currentMatch = 0;
        scrollbar->setMatches({}, 0);
        foundRows.reset(0);
        currentRow = -1;
    }

    void trackModel(QAbstractItemModel* model) {

        if (model == searchModel) return;
        if (searchModel) searchModel->disconnect(this);
        searchModel = model;
        resetResults();
        if (IRowSearch* source = rowSearch()) rowsVersion = source->rowsVersion();

        auto invalidate = [this]() {
            if (IRowSearch* source = rowSearch()) {
                if (source->rowsVersion() == rowsVersion) {     // only another page
                    markRows();
                    return;
                }
                rowsVersion = source->rowsVersion();
            }
            searchTimer->stop();
            candidates.clear();
            found.clear();
            resetResults();
            m_searchBar->matchLabel->setText("0");
        };
        connect(model, &QAbstractItemModel::modelReset, this, invalidate);
        connect(model, &QAbstractItemModel::layoutChanged, this, invalidate);
        connect(model, &QAbstractItemModel::rowsInserted, this, invalidate);
        connect(model, &QAbstractItemModel::rowsRemoved, this, invalidate);

    }

    void clearSelectionQuietly() {
        view->selectionModel()->blockSignals(true);
        view->selectionModel()->clearSelection();
        view->selectionModel()->blockSignals(false);
        view->viewport()->update();
    }

    // Goes to the next match, or to the previous one, starting over at the end
    void stepRow(bool forward) {
        if (currentRow < 0) return;
        const int64_t count = (int64_t)foundRows.count();
        const int64_t row = forward ? foundRows.next(currentRow + 1) : foundRows.previous(currentRow);
        currentMatch = row < 0 ? (forward ? 0 : count - 1) : currentMatch + (forward ? 1 : -1);
        currentRow = row >= 0 ? row : forward ? foundRows.next(0) : foundRows.previous(UINT64_MAX);
        select();
    }

    void searchNext() {
        if (rowSearch()) return stepRow(true);
        if (lastMatches.empty()) return;
        currentMatch = (currentMatch + 1) % lastMatches.size();
        select();
    }
    
    void searchPrev() {
        if (rowSearch()) return stepRow(false);
        if (lastMatches.empty()) return;
        currentMatch = (currentMatch - 1 + lastMatches.size()) % lastMatches.size();
        select();
    }

    void select() {
        IRowSearch* source = rowSearch();
        if (source ? currentRow < 0 : lastMatches.empty()) return;

        const QModelIndex idx = source ? view->model()->index(source->showRow(currentRow), 0) : lastMatches[currentMatch];
        if (idx.model() != view->model()) return;
        view->scrollTo(idx, QAbstractItemView::PositionAtCenter);
        view->selectionModel()->clearSelection();
        view->selectionModel()->select(idx, QItemSelectionModel::Select | QItemSelectionModel::Rows);
        m_searchBar->matchLabel->setText(QString("%1/%2").arg(currentMatch+1)
            .arg(source ? (qint64)foundRows.count() : (qint64)lastMatches.size()));
    }

    QAbstractItemView* view;
    SearchBarWidget* m_searchBar;
    qint64 currentMatch;

    // For an IRowSearch
    RowSet foundRows;
    int64_t currentRow = -1;
    uint64_t rowsVersion = 0;
};
