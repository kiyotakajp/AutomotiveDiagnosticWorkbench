#pragma once

#include <QApplication>
#include <QDeadlineTimer>
#include <QTableView>
#include <QTimer>
#include <QWidget>
#include <QWindow>
#include <QtTest>

#include <windows.h>

namespace adw::test {

inline bool qt_window_active(const QWidget& window)
{
    // QTest sends events directly. QShortcut uses the window and focus state in Qt.
    return window.isActiveWindow() && QApplication::activeWindow() == &window;
}

inline bool activate_native_window(QWidget& window)
{
    if (qt_window_active(window)) {
        return true;
    }
    window.activateWindow();
    const QDeadlineTimer deadline{2000, Qt::PreciseTimer};
    return QTest::qWaitForWindowActive(&window, deadline)
        && QTest::qWaitFor([&] { return qt_window_active(window); }, deadline);
}

inline bool native_widget_has_focus(const QWidget& window, const QWidget& widget)
{
    return qt_window_active(window) && widget.hasFocus() && QApplication::focusWidget() == &widget;
}

inline bool prepare_native_focus(QWidget& window, QWidget& widget)
{
    if (!activate_native_window(window)) {
        return false;
    }
    widget.setFocus(Qt::OtherFocusReason);
    return QTest::qWaitFor([&] { return native_widget_has_focus(window, widget); }, 2000);
}

inline QString native_focus_details(const QWidget& window, const QTableView& table)
{
    const auto describe = [](const QWidget* widget) {
        if (!widget) {
            return QStringLiteral("<none>");
        }
        return QStringLiteral("%1(%2)")
            .arg(QString::fromLatin1(widget->metaObject()->className()), widget->objectName());
    };
    const auto current = table.currentIndex();
    const auto selected = table.selectionModel()->selectedRows();
    const auto frame = selected.isEmpty() ? QStringLiteral("<none>")
        : table.model()->headerData(selected.front().row(), Qt::Vertical).toString();
    return QStringLiteral("activeWindow=%1 focusWidget=%2 windowActive=%3 foreground=0x%4 "
                          "window=0x%5 tableHasFocus=%6 currentRow=%7 selectedFrame=%8")
        .arg(describe(QApplication::activeWindow()), describe(QApplication::focusWidget()))
        .arg(window.isActiveWindow())
        .arg(reinterpret_cast<quintptr>(GetForegroundWindow()), 0, 16)
        .arg(window.winId(), 0, 16)
        .arg(table.hasFocus()).arg(current.row()).arg(frame);
}

// An empty result means the window is ready. A failed precondition is a test failure.
inline QString show_native_window(QWidget& window, bool require_focus = false)
{
    const auto platform = QGuiApplication::platformName();
    if (platform != QStringLiteral("windows")) {
        return QStringLiteral("Expected Windows QPA, got %1").arg(platform);
    }
    bool event_loop_running = false;
    QTimer pulse;
    pulse.setSingleShot(true);
    QObject::connect(&pulse, &QTimer::timeout, &pulse, [&] { event_loop_running = true; });
    pulse.start(0);
    window.show();
    const bool exposed = QTest::qWaitForWindowExposed(&window, 5000);
    if (exposed) {
        if (!require_focus) {
            return {};
        }
        window.activateWindow();
        if (QTest::qWaitForWindowActive(&window, 5000)
            && GetForegroundWindow() == reinterpret_cast<HWND>(window.winId())) {
            return {};
        }
    }

    DWORD session{};
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    USEROBJECTFLAGS station{};
    DWORD station_size{};
    GetUserObjectInformationW(GetProcessWindowStation(), UOI_FLAGS, &station, sizeof(station), &station_size);
    const bool visible_station = (station.dwFlags & WSF_VISIBLE) != 0;
    const auto desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    const bool input_desktop = desktop != nullptr;
    if (desktop) {
        CloseDesktop(desktop);
    }
    return QStringLiteral("Timed out waiting for %1. Session=%2 visible_station=%3 input_desktop=%4 "
                          "visible=%5 exposed=%6 Qt_active=%7 Win32_foreground=%8 event_loop=%9")
        .arg(exposed ? QStringLiteral("foreground focus") : QStringLiteral("window exposure"))
        .arg(session).arg(visible_station).arg(input_desktop).arg(window.isVisible()).arg(exposed)
        .arg(window.isActiveWindow()).arg(GetForegroundWindow() == reinterpret_cast<HWND>(window.winId()))
        .arg(event_loop_running);
}

} // namespace adw::test
