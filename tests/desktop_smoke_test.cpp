#include "main_window.hpp"

#include <QAction>
#include <QApplication>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>

class DesktopSmokeTest final : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void opensAndExits()
    {
        adw::desktop::MainWindow window;
        window.show();

        QVERIFY(QTest::qWaitForWindowExposed(&window, 5000));
        QCOMPARE(window.windowTitle(), QStringLiteral("Automotive Diagnostic Workbench"));

        auto* exitAction = window.findChild<QAction*>(QStringLiteral("exitAction"));
        QVERIFY(exitAction);

        QSignalSpy lastWindowClosed(qApp, &QGuiApplication::lastWindowClosed);
        QVERIFY(lastWindowClosed.isValid());
        QTimer timeout;
        timeout.setSingleShot(true);
        connect(&timeout, &QTimer::timeout, qApp, [] { QApplication::exit(1); });
        timeout.start(5000);
        QTimer::singleShot(0, exitAction, &QAction::trigger);

        QCOMPARE(QApplication::exec(), 0);
        QVERIFY(!window.isVisible());
        QCOMPARE(lastWindowClosed.size(), 1);
    }
};

QTEST_MAIN(DesktopSmokeTest)
#include "desktop_smoke_test.moc"
