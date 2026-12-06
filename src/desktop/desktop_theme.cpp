#include "desktop_theme.hpp"

#include <QApplication>
#include <QFontDatabase>
#include <QHeaderView>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QStylePainter>
#include <QStyledItemDelegate>
#include <QtMath>

#include <algorithm>
#include <array>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace adw::desktop {
namespace {

constexpr int cellPadding = 10;

struct Colors {
    QColor window, chrome, surface, raised, canvas, divider, border;
    QColor text, secondary, meta, accent, onAccent, hover, selected;
    QColor primaryHover, primaryPressed, disabled, disabledText, focus;
    QColor success, warning, error;
};

const Colors& colors(Appearance appearance)
{
    static const Colors graphite{
        "#141719", "#181C1F", "#1D2225", "#242A2D", "#191D20", "#353D40", "#73817F",
        "#EDF1F0", "#AAB6B5", "#8F9C9B", "#83D1C2", "#122B26", "#243633", "#283F3C",
        "#9BDFD1", "#6CB7A9", "#303735", "#8B9792", "#B2F1E6", "#9DD7AF", "#ECC383", "#F5A4A0"
    };
    static const Colors light{
        "#F1F4F3", "#E9EEED", "#FFFFFF", "#EEF2F1", "#F8FAF9", "#D3DBD8", "#71827B",
        "#202928", "#4C5D59", "#596B65", "#21685B", "#FFFFFF", "#E5F2ED", "#D7EBE5",
        "#1A5B50", "#174F46", "#E2E7E5", "#65716B", "#164F8C", "#2C6943", "#805310", "#993A36"
    };
    return appearance == Appearance::graphite ? graphite : light;
}

QPalette colorPalette(const Colors& c)
{
    auto palette = QApplication::palette();
    palette.setColor(QPalette::Window, c.window);
    palette.setColor(QPalette::Base, c.surface);
    palette.setColor(QPalette::AlternateBase, c.canvas);
    palette.setColor(QPalette::WindowText, c.text);
    palette.setColor(QPalette::Text, c.text);
    palette.setColor(QPalette::Button, c.raised);
    palette.setColor(QPalette::ButtonText, c.text);
    palette.setColor(QPalette::Highlight, c.selected);
    palette.setColor(QPalette::HighlightedText, c.text);
    palette.setColor(QPalette::PlaceholderText, c.meta);
    palette.setColor(QPalette::ToolTipBase, c.raised);
    palette.setColor(QPalette::ToolTipText, c.text);
    palette.setColor(QPalette::Accent, c.accent);
    palette.setColor(QPalette::Light, c.border);
    palette.setColor(QPalette::Midlight, c.divider);
    palette.setColor(QPalette::Mid, c.divider);
    palette.setColor(QPalette::Dark, c.canvas);
    palette.setColor(QPalette::Shadow, c.window);
    palette.setColor(QPalette::Disabled, QPalette::Button, c.disabled);
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::PlaceholderText}) {
        palette.setColor(QPalette::Disabled, role, c.disabledText);
    }
    return palette;
}

QPalette systemContrastPalette()
{
    auto palette = QApplication::palette();
#ifdef Q_OS_WIN
    const auto sys = [](int index) {
        const auto native = GetSysColor(index);
        return QColor(GetRValue(native), GetGValue(native), GetBValue(native));
    };
    palette.setColor(QPalette::Window, sys(COLOR_BTNFACE));
    palette.setColor(QPalette::Base, sys(COLOR_WINDOW));
    palette.setColor(QPalette::AlternateBase, sys(COLOR_WINDOW));
    palette.setColor(QPalette::WindowText, sys(COLOR_BTNTEXT));
    palette.setColor(QPalette::Text, sys(COLOR_WINDOWTEXT));
    palette.setColor(QPalette::Button, sys(COLOR_BTNFACE));
    palette.setColor(QPalette::ButtonText, sys(COLOR_BTNTEXT));
    palette.setColor(QPalette::Highlight, sys(COLOR_HIGHLIGHT));
    palette.setColor(QPalette::Accent, sys(COLOR_HIGHLIGHT));
    palette.setColor(QPalette::HighlightedText, sys(COLOR_HIGHLIGHTTEXT));
    palette.setColor(QPalette::PlaceholderText, sys(COLOR_WINDOWTEXT));
    palette.setColor(QPalette::ToolTipBase, sys(COLOR_INFOBK));
    palette.setColor(QPalette::ToolTipText, sys(COLOR_INFOTEXT));
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::PlaceholderText}) {
        palette.setColor(QPalette::Disabled, role, sys(COLOR_GRAYTEXT));
    }
#endif
    return palette;
}

QString stylesheet(const Colors& c, bool compact, double textScale)
{
    return QStringLiteral(R"(
        QWidget { font-family: "Segoe UI"; font-size: %25px; }
        QMainWindow { background: %1; }
        QMenuBar, QStatusBar { background: %2; color: %8; }
        QStatusBar { border-top: 1px solid %6; }
        QLabel { color: %9; }
        QLabel:disabled { color: %18; }
        QLabel#inspectorTitle { color: %8; font-size: %20px; font-weight: 600; }
        QLabel#diagnosticsTitle { color: %8; font-size: %21px; font-weight: 600; }
        QLabel#importCounts, QLabel#frameRange, QLabel#statisticsRange, QLabel#diagnosticsSummary { color: %10; }
        QLabel[adwStatus="success"] { color: %26; }
        QLabel[adwStatus="warning"] { color: %27; }
        QLabel[adwStatus="error"] { color: %28; }

        QMenu { background: %3; color: %8; border: 1px solid %7; }
        QMenu::item:selected, QMenuBar::item:selected { background: %14; color: %8; }
        QMenu::item:disabled, QMenuBar::item:disabled { color: %18; }
        QScrollArea#workspaceScroll { border: 0; background: %1; }
        QScrollArea#comparisonScroll, QWidget#comparisonPanel { border: 0; background: %3; }
        QWidget#workspace, QDialog#observedIntervalDialog, QWidget#intervalFields,
        QDialog#thresholdDialog, QWidget#thresholdFields { background: %1; }
        QWidget#signalInspector { background: %3; border: 1px solid %6; border-radius: 7px; }
        QTabWidget::pane { border: 1px solid %6; border-radius: 7px; background: %3; }
        QTabBar::tab {
            background: %3; color: %9; padding: 5px 12px;
            border: 2px solid transparent; border-radius: 5px;
        }
        QTabBar::tab:hover { background: %13; }
        QTabBar::tab:selected { color: %8; border-bottom-color: %11; }
        QTabBar::tab:focus { border-color: %19; }

        QLineEdit, QPlainTextEdit, QSpinBox, QComboBox {
            background: %5; color: %8; border: 1px solid %7; border-radius: 5px;
            selection-background-color: %14; selection-color: %8;
        }
        QLineEdit, QSpinBox, QComboBox {
            padding: 3px 10px; min-height: %22px; font-size: %23px;
        }
        QPlainTextEdit { padding: 4px; }
        QPlainTextEdit#diagnosticsDetails { font-family: "%29"; }
        QLineEdit:focus, QPlainTextEdit:focus, QSpinBox:focus, QComboBox:focus {
            border-color: %19;
        }
        QComboBox QAbstractItemView {
            background: %3; color: %8; border: 1px solid %7;
            selection-background-color: %14; selection-color: %8;
        }
        QLineEdit:disabled, QPlainTextEdit:disabled, QSpinBox:disabled, QComboBox:disabled {
            background: %17; color: %18; border-color: %6;
        }

        QTableView {
            background: %3; alternate-background-color: %5; color: %8;
            selection-background-color: %14; selection-color: %8;
            border: 1px solid %6; gridline-color: %6;
        }
        QTableView#dbcSignalTable::item:selected { background: %14; color: %8; }
        QTableView#dbcSignalTable::item:focus { border: 2px solid %19; }
        QTableView:disabled { color: %18; }
        QHeaderView { background: %4; }
        QHeaderView::section, QTableCornerButton::section {
            background: %4; color: %9;
            padding: 4px 8px; border: 0; border-bottom: 1px solid %6;
        }
        QHeaderView::section:checked { background: %14; color: %8; }
        QSplitter::handle { background: %1; }
        QSplitter::handle:hover { background: %6; }

        QPushButton {
            background: %4; color: %8; border: 1px solid %7;
            border-radius: 5px; padding: 3px 11px; min-height: %24px; font-size: %23px;
        }
        QPushButton:hover { background: %13; }
        QPushButton:pressed { background: %14; }
        QPushButton[adwPrimary="true"]:enabled {
            background: %11; color: %12; border-color: %11; font-weight: 600;
        }
        QPushButton[adwPrimary="true"]:enabled:hover { background: %15; }
        QPushButton[adwPrimary="true"]:enabled:pressed { background: %16; }
        QPushButton[adwFocusGap="true"] { margin: 4px; }
        QPushButton#openLogButton {
            padding: 0px 7px; min-height: %30px;
        }
        QPushButton:focus {
            border: 2px solid %19; padding: 2px 10px;
        }
        QPushButton[adwPrimary="true"]:enabled:focus { border-color: %19; }
        QPushButton#openLogButton:focus { border: 1px solid %7; padding: 0px 7px; }
        QPushButton#openLogButton[adwPrimary="true"]:enabled:focus { border-color: %11; }
        QPushButton:disabled, QPushButton#openLogButton:disabled {
            background: %17; color: %18; border-color: %6;
        }
        QProgressBar {
            color: %8; background: %4; border: 1px solid %7;
            border-radius: 5px; text-align: center;
        }
        QProgressBar::chunk { background: %14; }
        QToolTip { color: %8; background: %4; border: 1px solid %7; }
    )").arg(c.window.name(), c.chrome.name(), c.surface.name(), c.raised.name(), c.canvas.name(),
            c.divider.name(), c.border.name(), c.text.name(), c.secondary.name(), c.meta.name(),
            c.accent.name(), c.onAccent.name(), c.hover.name(), c.selected.name(), c.primaryHover.name(),
            c.primaryPressed.name(), c.disabled.name(), c.disabledText.name(), c.focus.name(),
            QString::number(qRound((compact ? 26 : 30) * textScale)), QString::number(qRound(16 * textScale)),
            QString::number(compact ? 22 : 26), QString::number(qRound(13 * textScale)),
            QString::number(compact ? 22 : 26), QString::number(qRound(14 * textScale)),
            c.success.name(), c.warning.name(), c.error.name(),
            QFontDatabase::systemFont(QFontDatabase::FixedFont).family(), QString::number(compact ? 20 : 24));
}

void drawFocus(QPainter& painter, const QRect& rect, const QColor& color)
{
    constexpr int width = 2;
    if (rect.width() < 2 * width || rect.height() < 2 * width) {
        return;
    }
    painter.fillRect(rect.x(), rect.y(), rect.width(), width, color);
    painter.fillRect(rect.x(), rect.bottom() - width + 1, rect.width(), width, color);
    painter.fillRect(rect.x(), rect.y() + width, width, rect.height() - 2 * width, color);
    painter.fillRect(rect.right() - width + 1, rect.y() + width, width, rect.height() - 2 * width, color);
}

} // namespace

bool DesktopTheme::windowsContrastTheme()
{
#ifdef Q_OS_WIN
    HIGHCONTRASTW info{};
    info.cbSize = sizeof(info);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, info.cbSize, &info, 0)
        && (info.dwFlags & HCF_HIGHCONTRASTON) != 0;
#else
    return false;
#endif
}

void DesktopTheme::apply(QWidget& window, std::optional<Appearance> appearance, bool compact)
{
    if (!appearance) {
        window.setStyleSheet({});
        window.setFont({});
        window.setPalette(systemContrastPalette());
        return;
    }
    const auto& c = colors(*appearance);
    const auto font = QApplication::font();
    const double baseline = font.pixelSize() > 0 ? font.pixelSize() : font.pointSizeF() * (96.0 / 72.0);
    const double textScale = std::max(1.0, baseline / 14.0);
    window.setPalette(colorPalette(c));
    window.setStyleSheet(stylesheet(c, compact, textScale));
}

QColor DesktopTheme::warningColor(std::optional<Appearance> appearance)
{
    return appearance ? colors(*appearance).warning : QColor{};
}

void DesktopTheme::setStatus(QLabel& label, const QString& text, StatusTone tone)
{
    constexpr std::array names{"neutral", "success", "warning", "error"};
    const auto name = QString::fromLatin1(names[static_cast<std::size_t>(tone)]);
    if (label.property("adwStatus").toString() != name) {
        label.setProperty("adwStatus", name);
        label.style()->unpolish(&label);
        label.style()->polish(&label);
    }
    label.setText(text);
}

void DesktopTheme::setPrimary(QPushButton& button, bool primary)
{
    if (button.property("adwPrimary").toBool() != primary) {
        button.setProperty("adwPrimary", primary);
        button.style()->unpolish(&button);
        button.style()->polish(&button);
        button.update();
    }
}

FocusRingButton::FocusRingButton(const QString& text) : QPushButton(text)
{
    setProperty("adwFocusGap", true);
}

void FocusRingButton::applyAppearance(std::optional<Appearance> appearance)
{
    appearance_ = appearance;
    update();
}

void FocusRingButton::paintEvent(QPaintEvent* event)
{
    if (!appearance_) {
        QPushButton::paintEvent(event);
        return;
    }
    QStyleOptionButton option;
    initStyleOption(&option);
    option.state &= ~QStyle::State_HasFocus;
    QStylePainter painter(this);
    painter.drawControl(QStyle::CE_PushButton, option);
    if (isEnabled() && hasFocus() && isActiveWindow()) {
        drawFocus(painter, rect(), colors(*appearance_).focus);
    }
}

class FrameTableView::Delegate final : public QStyledItemDelegate {
public:
    explicit Delegate(FrameTableView& view) : QStyledItemDelegate(&view), view_(view) {}

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        if (!view_.appearance_) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }
        QStyleOptionViewItem item(option);
        initStyleOption(&item, index);
        const auto& c = colors(*view_.appearance_);
        const bool selected = item.state.testFlag(QStyle::State_Selected);
        const bool enabled = item.state.testFlag(QStyle::State_Enabled);
        const bool hover = enabled && view_.hovered_.row() == index.row();
        const auto& background = selected ? c.selected : hover ? c.hover : c.surface;
        painter->save();
        painter->setClipRect(item.rect, Qt::IntersectClip);
        painter->fillRect(item.rect, background);
        painter->fillRect(item.rect.x(), item.rect.bottom(), item.rect.width(), 1, selected ? c.selected : c.divider);
        painter->setFont(item.font);
        painter->setPen(enabled ? c.text : c.disabledText);
        const auto alignment = QStyle::visualAlignment(item.direction, item.displayAlignment);
        const auto textFlags = static_cast<int>(alignment) | Qt::TextSingleLine;
        painter->drawText(item.rect.adjusted(cellPadding, 0, -cellPadding, -1), textFlags, item.text);
        if (item.state.testFlag(QStyle::State_HasFocus) && view_.hasFocus() && view_.isActiveWindow()) {
            const int left = item.rect.left() < 5 ? 5 - item.rect.left() : 0;
            drawFocus(*painter, item.rect.adjusted(left, 0, 0, -1), c.focus);
        }
        painter->restore();
    }

private:
    const FrameTableView& view_;
};

FrameTableView::FrameTableView(QWidget* parent) : QTableView(parent)
{
    setItemDelegate(new Delegate(*this));
    setMouseTracking(true);
    setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    setTextElideMode(Qt::ElideNone);
    setWordWrap(false);
}

void FrameTableView::applyAppearance(std::optional<Appearance> appearance, bool compact)
{
    appearance_ = appearance;
    const QFontMetrics mono(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    ensurePolished();
    const auto ui = fontMetrics();
    const QFontMetricsF textMetrics(font(), viewport());
    const auto widestInterface = QString(15, QLatin1Char('W'));
    const int height = std::max(compact ? 26 : 32, std::max(mono.height(), ui.height()) + 6);
    verticalHeader()->setMinimumSectionSize(appearance ? height : -1);
    verticalHeader()->setDefaultSectionSize(height);
    verticalHeader()->setFixedWidth(std::max(68, ui.horizontalAdvance(QStringLiteral("1000000")) + 20));
    horizontalHeader()->setMinimumHeight(std::max(31, ui.height() + 10));
    if (model()) {
        const std::array widths{
            mono.horizontalAdvance(QStringLiteral("9223372036.854775807")),
            qCeil(std::max(textMetrics.horizontalAdvance(widestInterface), textMetrics.boundingRect(widestInterface).right())),
            mono.horizontalAdvance(QStringLiteral("1FFFFFFF")),
            ui.horizontalAdvance(tr("Extended")),
            ui.horizontalAdvance(QStringLiteral("8")),
            mono.horizontalAdvance(QStringLiteral("00 11 22 33 44 55 66 FF"))
        };
        // Resize the columns only when they would otherwise clip technical values.
        const int last = model()->columnCount() - 1;
        for (int column = 0; column < model()->columnCount(); ++column) {
            const auto header = model()->headerData(column, Qt::Horizontal).toString();
            const int minimum = std::max(widths[static_cast<std::size_t>(column)], ui.horizontalAdvance(header))
                + 2 * cellPadding;
            if (columnWidth(column) < minimum || (column == last && !horizontalHeader()->stretchLastSection())) {
                if (column == last) {
                    horizontalHeader()->setStretchLastSection(false);
                }
                setColumnWidth(column, minimum);
                if (column == last) {
                    horizontalHeader()->setStretchLastSection(true);
                }
            }
        }
    }
    viewport()->update();
}

bool FrameTableView::viewportEvent(QEvent* event)
{
    if (event->type() == QEvent::MouseMove) {
        pointer_ = static_cast<QMouseEvent*>(event)->globalPosition().toPoint();
        refreshHoveredRow();
    } else if (event->type() == QEvent::Leave) {
        pointer_.reset();
        refreshHoveredRow();
    }
    return QTableView::viewportEvent(event);
}

void FrameTableView::scrollContentsBy(int dx, int dy)
{
    QTableView::scrollContentsBy(dx, dy);
    refreshHoveredRow();
}

void FrameTableView::refreshHoveredRow()
{
    const auto hovered = appearance_ && pointer_ ? indexAt(viewport()->mapFromGlobal(*pointer_)) : QModelIndex{};
    if (hovered_.row() == hovered.row()) {
        return;
    }
    for (const int row : {hovered_.row(), hovered.row()}) {
        if (row >= 0) {
            viewport()->update(0, rowViewportPosition(row), viewport()->width(), rowHeight(row));
        }
    }
    hovered_ = hovered;
}

void FrameTableView::paintEvent(QPaintEvent* event)
{
    refreshHoveredRow();
    QTableView::paintEvent(event);
    if (!appearance_ || !model()) {
        return;
    }
    const auto& c = colors(*appearance_);
    QPainter painter(viewport());
    const auto selection = selectionModel()->selection();
    if (!selection.isEmpty()) {
        const int row = selection.front().top();
        painter.fillRect(0, rowViewportPosition(row), 3, rowHeight(row), c.accent);
    } else if (model()->rowCount() == 0 && hasFocus() && isActiveWindow()) {
        drawFocus(painter, viewport()->rect(), c.focus);
    }
}

} // namespace adw::desktop
