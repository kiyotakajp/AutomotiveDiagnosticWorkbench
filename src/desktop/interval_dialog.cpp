#include "interval_dialog.hpp"
#include "desktop_language.hpp"
#include "frame_display.hpp"

#include <QApplication>
#include <QFocusEvent>
#include <QFormLayout>
#include <QKeyEvent>
#include <QMenuBar>
#include <QMenu>
#include <QPainter>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QVBoxLayout>

namespace adw::desktop {
namespace {

QString describe(const io::ParsedCandumpFrame& source)
{
    const auto& frame = source.frame;
    const auto format = frame.id_format == core::CanIdFormat::standard
        ? IntervalDialog::tr("Standard") : IntervalDialog::tr("Extended");
    return IntervalDialog::tr("%1 · Line %2 · %3 s · %4 0x%5").arg(QString::fromStdString(frame.interface_name),
        QString::number(source.line_number), display_timestamp(frame.timestamp), format, display_can_id(frame.id, frame.id_format));
}

} // namespace

// A single rendered value is shared by keyboard, visual and UI Automation readers.
class IntervalField final : public QLabel {
public:
    IntervalField(QLabel& caption, QScrollArea& scroll) : caption_(caption), scroll_(scroll)
    {
        setTextFormat(Qt::PlainText);
        setWordWrap(true);
        setTextInteractionFlags(Qt::TextSelectableByKeyboard | Qt::TextSelectableByMouse);
        setFocusPolicy(Qt::StrongFocus);
        setMargin(3);
        // actionTriggered reports the requested position before the viewport moves.
        // Range changes and ensureVisible() do not represent a reader's scroll action.
        const auto rememberReadingPosition = [this] {
            if (!hasFocus()) return;
            const QPoint origin(scroll_.horizontalScrollBar()->sliderPosition(),
                                scroll_.verticalScrollBar()->sliderPosition());
            const QRect page(origin, scroll_.viewport()->size());
            reading_away_ = !page.contains(mapTo(scroll_.widget(), rect().center()));
        };
        for (auto* bar : {scroll_.verticalScrollBar(), scroll_.horizontalScrollBar()}) {
            connect(bar, &QScrollBar::actionTriggered, this, rememberReadingPosition);
        }
    }

    void setValue(const QString& value)
    {
        setText(value);
        setAccessibleName(value.isEmpty() ? caption_.text() : caption_.text() + QStringLiteral(" — ") + value);
    }

protected:
    bool event(QEvent* event) override
    {
        const auto type = event->type();
        if (type == QEvent::FocusIn) {
            const auto reason = static_cast<QFocusEvent*>(event)->reason();
            if (reason == Qt::TabFocusReason || reason == Qt::BacktabFocusReason || reason == Qt::MouseFocusReason)
                reading_away_ = false;
        }
        const bool handled = QLabel::event(event);
        // Translation can lay out the field again after Windows has restored focus.
        if ((type == QEvent::FocusIn || type == QEvent::Move || type == QEvent::Resize)
            && hasFocus() && !reading_away_ && !reveal_pending_) {
            reveal_pending_ = true;
            QTimer::singleShot(0, this, [this] {
                reveal_pending_ = false;
                if (reading_away_ || !hasFocus() || !isActiveWindow() || !isVisible()) return;
                auto* viewport = scroll_.viewport();
                if (viewport->rect().contains(QRect(mapTo(viewport, QPoint{}), size()))) return;
                const auto center = mapTo(scroll_.widget(), rect().center());
                scroll_.ensureVisible(center.x(), center.y(), width() / 2 + 1, height() / 2 + 1);
            });
        }
        return handled;
    }

    void paintEvent(QPaintEvent* event) override
    {
        QLabel::paintEvent(event);
        if (hasFocus()) {
            QPainter painter(this);
            painter.setPen(QPen(palette().color(QPalette::WindowText), 2));
            painter.drawRect(rect().adjusted(1, 1, -1, -1));
        }
    }

private:
    bool reveal_pending_{};
    bool reading_away_{};
    QLabel& caption_;
    QScrollArea& scroll_;
};

IntervalDialog::IntervalDialog(QWidget* parent, QMenu& languageMenu, application::IntervalSession::Scanner scanner)
    : LocalizedResultDialog(parent, &languageMenu), session_(std::move(scanner))
{
    setObjectName(QStringLiteral("observedIntervalDialog"));
    setAttribute(Qt::WA_WindowPropagation);
    auto* layout = new QVBoxLayout(this);
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFocusPolicy(Qt::NoFocus);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* content = new QWidget;
    content->setObjectName(QStringLiteral("intervalFields"));
    auto* body = new QVBoxLayout(content);
    auto* form = new QFormLayout;
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    const auto field = [form, scroll](const char* title, const QString& name) {
        auto* label = new QLabel;
        auto* value = new IntervalField(*label, *scroll);
        label->setWordWrap(true);
        value->setObjectName(name);
        label->setBuddy(value);
        form->addRow(label, value);
        bindLanguage(value, [label, value, title] {
            label->setText(tr(title));
            value->setValue(value->text());
        });
        return value;
    };
    duration_ = field(QT_TR_NOOP("Duration (ns)"), QStringLiteral("intervalDurationNs"));
    count_ = field(QT_TR_NOOP("Frames strictly inside"), QStringLiteral("intervalInteriorCount"));
    start_label_ = field(QT_TR_NOOP("Start frame"), QStringLiteral("intervalStartFrame"));
    start_bytes_ = field(QT_TR_NOOP("Start data (hex)"), QStringLiteral("intervalStartData"));
    end_label_ = field(QT_TR_NOOP("End frame"), QStringLiteral("intervalEndFrame"));
    end_bytes_ = field(QT_TR_NOOP("End data (hex)"), QStringLiteral("intervalEndData"));
    body->addLayout(form);
    auto* scope = new QLabel;
    scope->setWordWrap(true);
    body->addWidget(scope);
    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("intervalStatus"));
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    body->addWidget(status_);
    body->addStretch();
    scroll->setWidget(content);
    layout->addWidget(scroll);
    auto* close = new QPushButton;
    close->setObjectName(QStringLiteral("closeInterval"));
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    layout->addWidget(close, 0, Qt::AlignRight);
    bindLanguage(this, [this, scope, scroll, close] {
        setWindowTitle(tr("Observed Interval"));
        scroll->setAccessibleName(windowTitle());
        scope->setText(tr("The count uses the full recording on the marked interface."));
        close->setText(tr("Close"));
        close->setAccessibleName(close->text());
        renderMarks();
    });
    timer_ = new QTimer(this);
    timer_->setInterval(16);
    connect(timer_, &QTimer::timeout, this, &IntervalDialog::poll);
    resize(520, 360);
}

void IntervalDialog::clearEnd()
{
    session_.invalidate();
    end_.reset();
    duration_->setValue({});
    count_->setValue({});
}

void IntervalDialog::setLog(std::shared_ptr<const application::CanLog> log)
{
    clearEnd();
    log_ = std::move(log);
    start_.reset();
    state_ = State::noStart;
    renderMarks();
}

void IntervalDialog::markStart(core::FrameIndex index)
{
    clearEnd();
    start_ = index;
    state_ = State::startMarked;
    renderMarks();
}

void IntervalDialog::markEnd(core::FrameIndex index)
{
    if (!start_) return;
    clearEnd();
    if (index == *start_) {
        state_ = State::sameFrame;
    } else if (log_->at(index).frame.interface_name != log_->at(*start_).frame.interface_name) {
        state_ = State::otherInterface;
    } else {
        end_ = index;
        state_ = State::measuring;
        session_.submit(log_, *start_, index);
        timer_->start();
    }
    renderMarks();
    show();
}

QString IntervalDialog::statusText() const
{
    const auto interfaceName = [this] { return QString::fromStdString(log_->at(*start_).frame.interface_name); };
    switch (state_) {
    case State::noStart: return tr("Select a frame in CAN Monitor and mark the interval start (Ctrl+Alt+1).");
    case State::startMarked: return tr("Start marked. Select a different frame on %1 and mark the end (Ctrl+Alt+2).").arg(interfaceName());
    case State::sameFrame: return tr("Select a different frame on %1.").arg(interfaceName());
    case State::otherInterface: return tr("The frames use different interfaces. Select the end on %1.").arg(interfaceName());
    case State::measuring: return tr("Measuring…");
    case State::complete: return tr("Measurement complete.");
    case State::failed: return tr("Measurement could not be completed. Select the end frame again.");
    }
    return {};
}

void IntervalDialog::renderMarks()
{
    const auto render = [this](std::optional<core::FrameIndex> index, IntervalField* source, IntervalField* data) {
        if (index) {
            const auto& frame = log_->at(*index);
            source->setValue(describe(frame));
            data->setValue(display_payload(frame.frame));
        } else {
            source->setValue({});
            data->setValue({});
        }
    };
    render(start_, start_label_, start_bytes_);
    render(end_, end_label_, end_bytes_);
    status_->setText(statusText());
}

void IntervalDialog::poll()
{
    if (const auto result = session_.poll()) {
        if (const auto* interval = std::get_if<core::ObservedInterval>(&*result)) {
            duration_->setValue(QString::number(interval->duration_ns));
            count_->setValue(QString::number(interval->interior_count));
            state_ = State::complete;
            status_->setText(statusText());
            Q_EMIT measurementReady();
        } else {
            state_ = State::failed;
            status_->setText(statusText());
        }
        Q_EMIT scanFinished();
    }
    if (!session_.active()) timer_->stop();
}

} // namespace adw::desktop
