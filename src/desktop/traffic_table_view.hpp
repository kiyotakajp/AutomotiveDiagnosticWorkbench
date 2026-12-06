#pragma once

#include "desktop_language.hpp"

#include <QEvent>
#include <QHeaderView>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QScrollBar>
#include <QTableView>
#include <QTimer>

namespace adw::desktop {

class TrafficTableView final : public QTableView {
public:
    TrafficTableView()
    {
        connect(&DesktopLanguage::instance(), &DesktopLanguage::languageChanged, this, [this] {
            const auto current = currentIndex();
            clearReadingCell();
            if (!current.isValid() || !hasFocus() || readingAwayFromCurrent_
                || !viewport()->visibleRegion().contains(visualRect(current).center())) {
                return;
            }
            readingCell_ = current;
            watchScrollArea(*this);
            for (auto* parent = parentWidget(); parent; parent = parent->parentWidget()) {
                if (auto* area = qobject_cast<QScrollArea*>(parent)) {
                    watchScrollArea(*area);
                }
            }
            queueReveal();
        });
        auto* bar = horizontalScrollBar();
        const auto remember = [this, bar](int position) {
            if (!updatingGeometry_) {
                horizontalPosition_ = position;
                atRightEdge_ = bar->maximum() > bar->minimum() && position == bar->maximum();
            }
        };
        connect(bar, &QScrollBar::valueChanged, this, [this, remember](int position) {
            remember(position);
            if (!updatingGeometry_ && currentIndex().isValid()) {
                const int center = visualRect(currentIndex()).center().x();
                readingAwayFromCurrent_ = center < 0 || center >= viewport()->width();
            }
        });
        connect(bar, &QScrollBar::actionTriggered, this, [bar, remember] { remember(bar->sliderPosition()); });
    }

protected:
    void currentChanged(const QModelIndex& current, const QModelIndex& previous) override
    {
        clearReadingCell();
        readingAwayFromCurrent_ = false;
        QTableView::currentChanged(current, previous);
    }

    bool viewportEvent(QEvent* event) override
    {
        const bool handled = QTableView::viewportEvent(event);
        if (event->type() == QEvent::Resize) queueReveal();
        return handled;
    }

    void updateGeometries() override
    {
        // A temporarily smaller range must not turn a manual offset into a request to follow the edge.
        QScopedValueRollback guard(updatingGeometry_, true);
        QTableView::updateGeometries();
        auto* bar = horizontalScrollBar();
        bar->setValue(atRightEdge_ ? bar->maximum() : horizontalPosition_);
        if (bar->maximum() > 0 && bar->value() == bar->maximum()) {
            // The range may stay unchanged while the last column's pixel position moves.
            horizontalHeader()->setOffsetToLastSection();
            viewport()->update();
        }
    }

private:
    void watchScrollArea(QAbstractScrollArea& area)
    {
        for (auto* bar : {area.horizontalScrollBar(), area.verticalScrollBar()}) {
            connect(bar, &QScrollBar::rangeChanged, this, &TrafficTableView::queueReveal, Qt::UniqueConnection);
            connect(bar, &QScrollBar::actionTriggered, this, &TrafficTableView::clearReadingCell, Qt::UniqueConnection);
        }
    }

    void clearReadingCell()
    {
        readingCell_ = QModelIndex{};
    }

    void queueReveal()
    {
        if (!readingCell_.isValid() || revealQueued_) return;
        revealQueued_ = true;
        // Nested scroll areas can settle after the first layout caused by a translation.
        QTimer::singleShot(0, this, [this] {
            revealQueued_ = false;
            if (!readingCell_.isValid() || currentIndex() != readingCell_ || !hasFocus() || readingAwayFromCurrent_) return;
            if (!viewport()->rect().contains(visualRect(readingCell_))) {
                scrollTo(readingCell_);
            }
            const auto cell = visualRect(readingCell_);
            for (auto* parent = parentWidget(); parent; parent = parent->parentWidget()) {
                if (auto* area = qobject_cast<QScrollArea*>(parent)) {
                    const auto center = viewport()->mapTo(area->widget(), cell.center());
                    area->ensureVisible(center.x(), center.y(), cell.width() / 2, area->viewport()->height() / 2);
                }
            }
        });
    }

    QPersistentModelIndex readingCell_;
    bool revealQueued_{};
    int horizontalPosition_{};
    bool atRightEdge_{};
    bool updatingGeometry_{};
    bool readingAwayFromCurrent_{};
};

} // namespace adw::desktop
