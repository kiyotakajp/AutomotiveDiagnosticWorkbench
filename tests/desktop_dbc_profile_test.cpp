#include "dbc_profile_panel.hpp"
#include "main_window.hpp"
#include "native_test_window.hpp"

#include <QAccessible>
#include <QAction>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScreen>
#include <QTableView>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cmath>
#include <initializer_list>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace {

using namespace adw;
using namespace std::chrono_literals;

const QByteArray dbc =
    "BO_ 291 Plain: 1 N\n SG_ Value : 0|8@1+ (1,0) [0|255] \"\" N\n"
    "BO_ 292 Multiplexed: 1 N\n SG_ Selector M : 0|1@1+ (1,0) [0|1] \"\" N\n";

bool write(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
}

template<typename T>
T& widget(const QWidget& window, const char* name)
{
    auto* result = window.findChild<T*>(QString::fromLatin1(name));
    if (!result) {
        throw std::runtime_error(name);
    }
    return *result;
}

void verifyPrimary(const QWidget& expected, std::initializer_list<const QWidget*> actions)
{
    for (const auto* action : actions) {
        QCOMPARE(action->property("adwPrimary").toBool(), action == &expected);
    }
    QVERIFY(expected.isVisible());
    QVERIFY(expected.isEnabled());
}

void captureWorkflowEvidence(QWidget& window, const QString& file)
{
    const auto evidence = qEnvironmentVariable("ADW_DBC_WORKFLOW_EVIDENCE");
    if (!evidence.isEmpty()) {
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        QVERIFY(window.screen()->grabWindow(window.winId()).save(QDir(evidence).filePath(file)));
    }
}

void verifyNativeName(QWidget& window, const QString& name, bool enabled)
{
    QProcess probe;
    probe.setProcessChannelMode(QProcess::MergedChannels);
    probe.start(QCoreApplication::applicationDirPath() + QStringLiteral("/adw_windows_uia_probe.exe"),
        {QString::number(static_cast<qulonglong>(window.winId())), QStringLiteral("name=") + name});
    QVERIFY(QTest::qWaitFor([&] { return probe.state() == QProcess::NotRunning; }, 5000));
    auto text = QString::fromLatin1(probe.readAll()).trimmed();
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    QCOMPARE(text, QStringLiteral("name=%1\nenabled=%2").arg(name).arg(enabled ? 1 : 0));
    QCOMPARE(probe.exitCode(), 0);
}

void verifyAccessibleText(QLabel& label, const QString& expected)
{
    auto* accessible = QAccessible::queryAccessibleInterface(&label);
    QVERIFY(accessible);
    QCOMPARE(label.text(), expected);
    QCOMPARE(accessible->text(QAccessible::Name), expected);
}

struct Gate {
    void pause(std::stop_token stop)
    {
        std::stop_callback on_stop(stop, [this] { stopped.store(true); });
        std::unique_lock lock(mutex);
        entered.store(true);
        if (!changed.wait_for(lock, 10s, [this] { return released; })) {
            throw std::runtime_error("DBC test gate timed out");
        }
    }

    void release()
    {
        std::lock_guard lock(mutex);
        released = true;
        changed.notify_all();
    }

    std::atomic<bool> entered{}, stopped{};
    std::mutex mutex;
    std::condition_variable changed;
    bool released{};
};

struct NativeDialog {
    HWND owner;
    bool observed{};

    static BOOL CALLBACK inspect(HWND window, LPARAM parameter)
    {
        auto& dialog = *reinterpret_cast<NativeDialog*>(parameter);
        DWORD pid{};
        GetWindowThreadProcessId(window, &pid);
        if (pid != GetCurrentProcessId() || !IsWindowVisible(window) || GetWindow(window, GW_OWNER) != dialog.owner) {
            return TRUE;
        }
        wchar_t name[16]{}, title[128]{};
        GetClassNameW(window, name, static_cast<int>(std::size(name)));
        GetWindowTextW(window, title, static_cast<int>(std::size(title)));
        if (std::wstring_view(name) != L"#32770" || std::wstring_view(title) != L"Load DBC Profile") {
            return TRUE;
        }
        dialog.observed = true;
        PostMessageW(window, WM_CLOSE, 0, 0);
        return FALSE;
    }

    void waitAndClose(std::stop_token stop)
    {
        const auto deadline = std::chrono::steady_clock::now() + 4s;
        while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
            EnumWindows(inspect, reinterpret_cast<LPARAM>(this));
            if (observed) {
                return;
            }
            std::this_thread::sleep_for(20ms); // Wait for the native dialog window to exist.
        }
    }
};

} // namespace

class DesktopDbcProfileTest final : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void nativeOpenDialog()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto profile = dir.filePath(QStringLiteral("active.dbc"));
        const auto log = dir.filePath(QStringLiteral("active.candump"));
        QVERIFY(write(profile, dbc) && write(log, "(1.000000000) can0 123#03\n"));
        desktop::MainWindow window;
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto& action = widget<QAction>(window, "loadDbcAction");
        auto* panel = window.findChild<desktop::DbcProfilePanel*>();
        QVERIFY(panel);
        auto& frames = widget<QTableView>(window, "frameTable");
        auto& signals = widget<QTableView>(window, "dbcSignalTable");
        QVERIFY(window.openLog(log) && window.openDbc(profile));
        QTRY_COMPARE(frames.model()->rowCount(), 1);
        QTRY_VERIFY(!panel->active());
        frames.selectRow(0);
        widget<QPushButton>(window, "bindDbcInterface").click();
        const auto snapshot = panel->boundProfile(QStringLiteral("can0"));
        QVERIFY(snapshot);
        QCOMPARE(signals.model()->index(0, 1).data().toString(), QStringLiteral("3"));
        NativeDialog dialog{reinterpret_cast<HWND>(window.winId())};
        std::jthread observer([&](std::stop_token stop) { dialog.waitAndClose(stop); });
        QTimer::singleShot(5000, &window, [] {
            if (auto* native = qobject_cast<QFileDialog*>(qApp->activeModalWidget())) {
                native->reject();
            }
        });
        action.trigger();
        observer.request_stop();
        observer.join();
        QVERIFY(dialog.observed);
        QVERIFY(!panel->active());
        QCOMPARE(panel->boundProfile(QStringLiteral("can0")), snapshot);
        QCOMPARE(signals.model()->index(0, 1).data().toString(), QStringLiteral("3"));
        auto& status = widget<QLabel>(window, "dbcLoadStatus");
        QCOMPARE(status.text(), QStringLiteral("DBC file selection cancelled. Previous DBC retained."));
        QCOMPARE(status.property("adwStatus").toString(), QStringLiteral("neutral"));
    }

    void keyboardBindFocus()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto profile = dir.filePath(QStringLiteral("active.dbc"));
        const auto log = dir.filePath(QStringLiteral("active.candump"));
        QVERIFY(write(profile, dbc) && write(log, "(1.000000000) can0&1 123#03\n"));
        desktop::MainWindow window;
        const auto exposure = test::show_native_window(window, true);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto* panel = window.findChild<desktop::DbcProfilePanel*>();
        QVERIFY(panel);
        auto& frames = widget<QTableView>(window, "frameTable");
        auto& signals = widget<QTableView>(window, "dbcSignalTable");
        auto& load = widget<QPushButton>(window, "loadDbcButton");
        auto& bind = widget<QPushButton>(window, "bindDbcInterface");
        auto& inspect = widget<QPushButton>(window, "inspectDbcSignals");
        auto& filter = widget<QLineEdit>(window, "filterInterface");
        QVERIFY(window.openLog(log) && window.openDbc(profile));
        QTRY_COMPARE(frames.model()->rowCount(), 1);
        QTRY_VERIFY(!panel->active());
        filter.setText(QStringLiteral("draft"));
        QVERIFY2(test::prepare_native_focus(window, frames), qPrintable(test::native_focus_details(window, frames)));
        QTest::keyClick(&frames, Qt::Key_Home, Qt::ControlModifier);
        QTest::keyClick(&frames, Qt::Key_Space);
        QCOMPARE(frames.selectionModel()->selectedRows().size(), 1);
        QCOMPARE(frames.currentIndex().row(), 0);
        QTest::keyClick(&frames, Qt::Key_Backtab, Qt::ShiftModifier);
        QVERIFY2(!frames.hasFocus(), qPrintable(test::native_focus_details(window, frames)));
        for (int step = 0; step < 30 && QApplication::focusWidget() != &load; ++step) {
            auto* current = QApplication::focusWidget();
            QVERIFY(current);
            QTest::keyClick(current, Qt::Key_Backtab, Qt::ShiftModifier);
        }
        QVERIFY2(test::native_widget_has_focus(window, load), qPrintable(test::native_focus_details(window, frames)));
        QCOMPARE(frames.selectionModel()->selectedRows().size(), 1);
        QCOMPARE(frames.currentIndex().row(), 0);
        QTest::keyClick(&load, Qt::Key_Tab);
        QVERIFY2(test::native_widget_has_focus(window, bind), qPrintable(test::native_focus_details(window, frames)));
        QTest::keyClick(&bind, Qt::Key_Backtab, Qt::ShiftModifier);
        QVERIFY2(test::native_widget_has_focus(window, load), qPrintable(test::native_focus_details(window, frames)));
        QTest::keyClick(&load, Qt::Key_Tab);
        QTest::keyClick(&bind, Qt::Key_Space);
        captureWorkflowEvidence(window, QStringLiteral("keyboard-bound-inspect.png"));
        auto* receiver = QApplication::focusWidget();
        QVERIFY(receiver);
        const auto recipient = receiver->objectName();
        QTest::keyClick(receiver, Qt::Key_Space);
        QCOMPARE(filter.text(), QStringLiteral("draft"));
        QCOMPARE(recipient, inspect.objectName());
        QVERIFY2(test::native_widget_has_focus(window, signals), qPrintable(test::native_focus_details(window, frames)));
        QVERIFY(panel->boundProfile(QStringLiteral("can0&1")));
        QCOMPARE(frames.currentIndex().row(), 0);
        QCOMPARE(signals.model()->index(0, 1).data().toString(), QStringLiteral("3"));
        QTest::keyClick(&signals, Qt::Key_Backtab, Qt::ShiftModifier);
        QVERIFY(!signals.hasFocus());
        QCOMPARE(frames.currentIndex().row(), 0);
    }

    void keyboardLoadFocus_data()
    {
        QTest::addColumn<QString>("transition");
        QTest::newRow("failed") << QStringLiteral("failed");
        QTest::newRow("cancelled") << QStringLiteral("cancelled");
        QTest::newRow("succeeded") << QStringLiteral("succeeded");
        QTest::newRow("monitor") << QStringLiteral("monitor");
        QTest::newRow("inactive") << QStringLiteral("inactive");
    }

    void keyboardLoadFocus()
    {
        QFETCH(QString, transition);
        const bool succeed = transition == QStringLiteral("succeeded");
        const bool cancelLoad = transition == QStringLiteral("cancelled");
        const bool monitor = transition == QStringLiteral("monitor");
        const bool inactive = transition == QStringLiteral("inactive");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto profile = dir.filePath(QStringLiteral("active.dbc"));
        const auto pending = dir.filePath(QStringLiteral("pending.dbc"));
        const auto log = dir.filePath(QStringLiteral("active.candump"));
        QVERIFY(write(profile, dbc) && write(pending, succeed || cancelLoad ? dbc : QByteArray("BO_ invalid\n")));
        QVERIFY(write(log, "(1.000000000) can0&1 123#03\n(2.000000000) can01 123#09\n"));
        Gate gate;
        desktop::MainWindow window([&](const std::filesystem::path& path, std::stop_token stop) {
            if (path.filename() == "pending.dbc") {
                gate.pause(stop);
            }
            return desktop::loadHashedDbc(path, stop);
        });
        const auto release = qScopeGuard([&] { gate.release(); });
        const auto exposure = test::show_native_window(window, true);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto* panel = window.findChild<desktop::DbcProfilePanel*>();
        QVERIFY(panel);
        auto& frames = widget<QTableView>(window, "frameTable");
        auto& signals = widget<QTableView>(window, "dbcSignalTable");
        auto& load = widget<QPushButton>(window, "loadDbcButton");
        auto& bind = widget<QPushButton>(window, "bindDbcInterface");
        auto& cancel = widget<QPushButton>(window, "cancelDbcLoad");
        auto& filter = widget<QLineEdit>(window, "filterInterface");
        auto& status = widget<QLabel>(window, "dbcLoadStatus");
        QVERIFY(window.openLog(log) && window.openDbc(profile));
        QTRY_COMPARE(frames.model()->rowCount(), 2);
        QTRY_VERIFY(!panel->active());
        frames.selectRow(0);
        bind.click();
        const auto snapshot = panel->boundProfile(QStringLiteral("can0&1"));
        QVERIFY(snapshot);
        frames.selectRow(1);
        filter.setText(QStringLiteral("draft"));
        QVERIFY2(test::prepare_native_focus(window, load), qPrintable(test::native_focus_details(window, frames)));
        QVERIFY(window.openDbc(pending));
        QTRY_VERIFY(gate.entered.load());
        QVERIFY2(test::native_widget_has_focus(window, cancel), qPrintable(test::native_focus_details(window, frames)));
        if (cancelLoad) {
            QTest::keyClick(&cancel, Qt::Key_Space);
            QTRY_VERIFY(gate.stopped.load());
            QVERIFY(!cancel.isEnabled());
            QVERIFY(QApplication::focusWidget());
            QTest::keyClick(QApplication::focusWidget(), Qt::Key_Space);
            QCOMPARE(filter.text(), QStringLiteral("draft"));
        }
        if (monitor) {
            QVERIFY(test::prepare_native_focus(window, frames)); // The user moves to CAN Monitor before completion.
        }
        QWidget other;
        if (inactive) {
            QVERIFY(test::show_native_window(other, true).isEmpty());
            QVERIFY(!test::qt_window_active(window));
        }
        gate.release();
        QTRY_VERIFY(!panel->active());
        QCOMPARE(frames.currentIndex().row(), 1);
        QCOMPARE(panel->boundProfile(QStringLiteral("can0&1")), succeed ? nullptr : snapshot);
        QVERIFY(!panel->boundProfile(QStringLiteral("can01")));
        QCOMPARE(signals.model()->rowCount(), 0);
        QVERIFY(status.text().contains(succeed ? QStringLiteral("DBC loaded")
            : cancelLoad ? QStringLiteral("DBC load cancelled") : QStringLiteral("Load failed")));
        if (inactive) {
            QVERIFY(test::qt_window_active(other));
            QVERIFY(test::activate_native_window(window));
        }
        if (monitor) {
            QVERIFY2(test::native_widget_has_focus(window, frames), qPrintable(test::native_focus_details(window, frames)));
            return;
        }
        if (!inactive) {
            captureWorkflowEvidence(window, QStringLiteral("keyboard-%1.png").arg(transition));
        }
        auto* receiver = QApplication::focusWidget();
        QVERIFY(receiver);
        const auto recipient = receiver->objectName();
        NativeDialog dialog{reinterpret_cast<HWND>(window.winId())};
        std::jthread observer([&](std::stop_token stop) { dialog.waitAndClose(stop); });
        QTest::keyClick(receiver, Qt::Key_Space);
        observer.request_stop();
        observer.join();
        QCOMPARE(filter.text(), QStringLiteral("draft"));
        if (succeed) {
            QCOMPARE(recipient, bind.objectName());
            QVERIFY(panel->boundProfile(QStringLiteral("can01")));
            QCOMPARE(signals.model()->index(0, 1).data().toString(), QStringLiteral("9"));
        } else {
            QCOMPARE(panel->boundProfile(QStringLiteral("can0&1")), snapshot);
            QVERIFY(!panel->boundProfile(QStringLiteral("can01")));
            QCOMPARE(recipient, load.objectName());
            QVERIFY(dialog.observed);
        }
        QCOMPARE(frames.currentIndex().row(), 1);
    }

    void contextualHintsAndBindingIndicators()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto profile = dir.filePath(QStringLiteral("active.dbc"));
        const auto pending = dir.filePath(QStringLiteral("pending.dbc"));
        const auto log = dir.filePath(QStringLiteral("active.candump"));
        QVERIFY(write(profile, dbc) && write(pending, dbc));
        QVERIFY(write(log, "(1.000000000) can0 123#03\n(2.000000000) can1 123#09\n"));
        Gate gate;
        desktop::MainWindow window([&](const std::filesystem::path& path, std::stop_token stop) {
            if (path.filename() == "pending.dbc") {
                gate.pause(stop);
            }
            return desktop::loadHashedDbc(path, stop);
        });
        const auto release = qScopeGuard([&] { gate.release(); });
        window.resize(1093, 650);
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto& frames = widget<QTableView>(window, "frameTable");
        auto& hint = widget<QLabel>(window, "dbcWorkflowHint");
        auto& inspectorHint = widget<QLabel>(window, "signalProfileHint");
        auto& binding = widget<QLabel>(window, "dbcBinding");
        auto& bind = widget<QPushButton>(window, "bindDbcInterface");
        auto& cancel = widget<QPushButton>(window, "cancelDbcLoad");
        auto& load = widget<QPushButton>(window, "loadDbcButton");
        auto& status = widget<QLabel>(window, "dbcLoadStatus");
        auto& light = widget<QAction>(window, "lightAppearance");
        auto& graphite = widget<QAction>(window, "graphiteAppearance");
        const auto nativeName = [&](const QString& name, bool enabled) { verifyNativeName(window, name, enabled); };
        QVERIFY(window.openDbc(profile));
        QTRY_VERIFY(status.text().startsWith(QStringLiteral("DBC loaded")));
        const auto openHint = QStringLiteral("Open Log to select a CAN frame.");
        verifyAccessibleText(hint, openHint);
        nativeName(openHint, true);
        captureWorkflowEvidence(window, QStringLiteral("no-log-open-hint.png"));
        nativeName(QStringLiteral("Open Log"), true);
        QVERIFY(!bind.isEnabled());

        QVERIFY(window.openLog(log));
        QTRY_COMPARE(frames.model()->rowCount(), 2);
        frames.selectRow(0);
        const auto icon = [&] {
            const auto glyph = binding.grab(QRect(0, 0, 18, binding.height()));
            return glyph.toImage();
        };
        const auto hasInk = [&](const QImage& image) {
            const auto ink = binding.palette().color(binding.foregroundRole());
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    const auto pixel = image.pixelColor(x, y);
                    if (pixel.alpha() > 128 && std::abs(pixel.red() - ink.red()) <= 10
                        && std::abs(pixel.green() - ink.green()) <= 10
                        && std::abs(pixel.blue() - ink.blue()) <= 10) {
                        return true;
                    }
                }
            }
            return false;
        };
        QVERIFY(binding.contentsRect().left() >= 18);
        for (auto* theme : {&light, &graphite}) {
            theme->trigger();
            verifyAccessibleText(binding, QStringLiteral("Unbound"));
            nativeName(QStringLiteral("Unbound"), true);
            const auto unboundIcon = icon();
            QVERIFY(hasInk(unboundIcon));
            bind.click();
            verifyAccessibleText(binding, QStringLiteral("Bound to can0"));
            nativeName(QStringLiteral("Bound to can0"), true);
            const auto boundIcon = icon();
            QVERIFY(hasInk(boundIcon) && boundIcon != unboundIcon);
            widget<QPushButton>(window, "toggleDbcDetails").click();
            widget<QPushButton>(window, "unbindDbcProfile").click();
            widget<QPushButton>(window, "toggleDbcDetails").click();
        }
        bind.click();
        frames.selectRow(1);
        QVERIFY(inspectorHint.isVisible());
        QVERIFY(bind.isEnabled());
        QVERIFY(window.openDbc(pending));
        QTRY_VERIFY(gate.entered.load());
        const auto waiting = QStringLiteral(
            "The selected frame is on can1. The profile is bound to can0. Wait for the DBC load to finish before binding.");
        QVERIFY(!bind.isEnabled());
        verifyAccessibleText(hint, waiting);
        verifyAccessibleText(inspectorHint, waiting);
        nativeName(waiting, true);
        nativeName(QStringLiteral("Bind to can1"), false);
        captureWorkflowEvidence(window, QStringLiteral("loading-bind-disabled.png"));
        cancel.click();
        QVERIFY(!cancel.isEnabled());
        const auto cancelling = QStringLiteral(
            "The selected frame is on can1. The profile is bound to can0. Wait for DBC cancellation to finish before binding.");
        verifyAccessibleText(hint, cancelling);
        verifyAccessibleText(inspectorHint, cancelling);
        nativeName(cancelling, true);
        captureWorkflowEvidence(window, QStringLiteral("cancelling-bind-disabled.png"));
        gate.release();
        QTRY_VERIFY(load.isEnabled() && bind.isEnabled());
        QVERIFY(hint.text().contains(QStringLiteral("Choose Bind to can1")));
        QCOMPARE(inspectorHint.text(), hint.text());
        bind.click();
        verifyAccessibleText(binding, QStringLiteral("Bound to can1"));
        nativeName(QStringLiteral("Bound to can1"), true);
    }

    void canLogImportHint_data()
    {
        QTest::addColumn<QByteArray>("theme");
        QTest::newRow("graphite") << QByteArray("graphiteAppearance");
        QTest::newRow("light") << QByteArray("lightAppearance");
    }

    void canLogImportHint()
    {
        QFETCH(QByteArray, theme);
        constexpr int frameCount = 100'000; // Larger than the worker's bounded queue.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto profile = dir.filePath(QStringLiteral("active.dbc"));
        const auto pending = dir.filePath(QStringLiteral("pending.dbc"));
        const auto log = dir.filePath(QStringLiteral("large.candump"));
        QVERIFY(write(profile, dbc) && write(pending, dbc));
        QVERIFY(write(log, QByteArray("(1.000000000) can0 123#03\n").repeated(frameCount)));
        Gate dbcGate;
        desktop::MainWindow window([&](const std::filesystem::path& path, std::stop_token stop) {
            if (path.filename() == "pending.dbc") {
                dbcGate.pause(stop);
            }
            return desktop::loadHashedDbc(path, stop);
        });
        const auto release = qScopeGuard([&] { dbcGate.release(); });
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        widget<QAction>(window, theme.constData()).trigger();
        auto& hint = widget<QLabel>(window, "dbcWorkflowHint");
        auto& status = widget<QLabel>(window, "dbcLoadStatus");
        auto& frames = widget<QTableView>(window, "frameTable");
        auto& open = widget<QPushButton>(window, "openLogButton");
        auto& openAction = widget<QAction>(window, "openLogAction");
        auto& cancel = widget<QPushButton>(window, "cancelImportButton");
        auto& bind = widget<QPushButton>(window, "bindDbcInterface");
        auto& progress = widget<QProgressBar>(window, "importProgress");
        QVERIFY(window.openDbc(profile));
        QTRY_VERIFY(status.text().startsWith(QStringLiteral("DBC loaded")));
        QCOMPARE(hint.text(), QStringLiteral("Open Log to select a CAN frame."));
        QVERIFY(open.isEnabled() && openAction.isEnabled() && !bind.isEnabled());

        QVERIFY(window.openLog(log));
        auto timers = window.findChildren<QTimer*>(Qt::FindDirectChildrenOnly);
        timers.removeIf([](const QTimer* timer) { return !timer->isActive(); });
        QCOMPARE(timers.size(), 1);
        auto* pollTimer = timers.front();
        // Keep the application's real importer and bounded queue. Advance the
        // GUI consumer one poll at a time until it has observed partial progress.
        pollTimer->stop();
        const auto waiting = QStringLiteral("CAN log import in progress. Please wait.");
        QVERIFY(!open.isEnabled() && !openAction.isEnabled() && cancel.isEnabled() && !bind.isEnabled());
        QCOMPARE(progress.maximum(), 0);
        QCOMPARE(frames.model()->rowCount(), 0);
        QCOMPARE(hint.text(), waiting);
        verifyAccessibleText(hint, waiting);
        QTRY_VERIFY_WITH_TIMEOUT(QMetaObject::invokeMethod(pollTimer, "timeout", Qt::DirectConnection)
                                     && progress.maximum() == 100 && progress.value() > 0 && progress.value() < 100,
                                 5000);
        QVERIFY(!open.isEnabled() && !openAction.isEnabled() && cancel.isEnabled() && !bind.isEnabled());
        QCOMPARE(frames.model()->rowCount(), 0);
        verifyAccessibleText(hint, waiting);
        verifyNativeName(window, waiting, true);
        verifyNativeName(window, QStringLiteral("Open Log"), false);
        QVERIFY(progress.value() > 0 && progress.value() < 100);
        QCOMPARE(hint.text(), waiting);

        QVERIFY(window.openDbc(pending));
        QTRY_VERIFY(dbcGate.entered.load());
        QCOMPARE(hint.text(), waiting);
        widget<QPushButton>(window, "cancelDbcLoad").click();
        QTRY_VERIFY(dbcGate.stopped.load());
        QCOMPARE(hint.text(), waiting);

        pollTimer->start();
        auto& analysis = widget<QLabel>(window, "analysisStatus");
        QTRY_COMPARE_WITH_TIMEOUT(analysis.text(), QStringLiteral("Matches %1 of %1 frames")
                                      .arg(QLocale().toString(frameCount)), 10000);
        QCOMPARE(progress.value(), 100);
        QCOMPARE(frames.model()->rowCount(), 512);
        QVERIFY(open.isEnabled() && openAction.isEnabled() && !cancel.isEnabled() && !bind.isEnabled());
        verifyAccessibleText(hint, QStringLiteral("Wait for DBC cancellation to finish before binding."));
        dbcGate.release();
        QTRY_VERIFY(status.text().startsWith(QStringLiteral("DBC load cancelled")));
        verifyAccessibleText(hint, QStringLiteral("Select a frame on the interface to bind."));
        frames.selectRow(0);
        QVERIFY(bind.isEnabled());
        verifyAccessibleText(hint, QStringLiteral("The DBC is unbound. Choose Bind to can0 to decode this frame."));
    }

    void emptyCanLogHint_data()
    {
        QTest::addColumn<QByteArray>("theme");
        QTest::newRow("graphite") << QByteArray("graphiteAppearance");
        QTest::newRow("light") << QByteArray("lightAppearance");
    }

    void emptyCanLogHint()
    {
        QFETCH(QByteArray, theme);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto profile = dir.filePath(QStringLiteral("active.dbc"));
        const auto empty = dir.filePath(QStringLiteral("empty.candump"));
        const auto rejected = dir.filePath(QStringLiteral("rejected.candump"));
        const auto normal = dir.filePath(QStringLiteral("normal.candump"));
        QVERIFY(write(profile, dbc) && write(empty, {}));
        QVERIFY(write(rejected, "broken\n(1.000000000) can0 123#R\n"));
        QVERIFY(write(normal, "(1.000000000) can0 123#03\n(2.000000000) can1 123#09\n"));
        desktop::MainWindow window;
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        widget<QAction>(window, theme.constData()).trigger();
        auto* panel = window.findChild<desktop::DbcProfilePanel*>();
        QVERIFY(panel);
        auto& hint = widget<QLabel>(window, "dbcWorkflowHint");
        auto& status = widget<QLabel>(window, "dbcLoadStatus");
        auto& name = widget<QLineEdit>(window, "currentDbcProfile");
        auto& loaded = widget<QLineEdit>(window, "loadedLogPath");
        auto& diagnostics = widget<QLabel>(window, "diagnosticsSummary");
        auto& analysis = widget<QLabel>(window, "analysisStatus");
        auto& frames = widget<QTableView>(window, "frameTable");
        auto& signals = widget<QTableView>(window, "dbcSignalTable");
        auto& frameStatus = widget<QLabel>(window, "signalFrameStatus");
        auto& open = widget<QPushButton>(window, "openLogButton");
        auto& openAction = widget<QAction>(window, "openLogAction");
        auto& cancel = widget<QPushButton>(window, "cancelImportButton");
        auto& bind = widget<QPushButton>(window, "bindDbcInterface");
        QVERIFY(window.openDbc(profile));
        QTRY_VERIFY(status.text().startsWith(QStringLiteral("DBC loaded")));
        const auto emptyHint = QStringLiteral("This log has no supported CAN frames. Open another log.");
        for (const auto& file : {empty, rejected}) {
            QVERIFY(window.openLog(file));
            QTRY_COMPARE(loaded.text(), QDir::toNativeSeparators(file));
            QCOMPARE(diagnostics.text(), file == empty
                ? QStringLiteral("0 lines · 0 accepted · 0 malformed · 0 unsupported · DROPCOUNT notices: 0")
                : QStringLiteral("2 lines · 0 accepted · 1 malformed · 1 unsupported · DROPCOUNT notices: 0"));
            QCOMPARE(frames.model()->rowCount(), 0);
            QCOMPARE(signals.model()->rowCount(), 0);
            QVERIFY(open.isEnabled() && openAction.isEnabled() && !cancel.isEnabled() && !bind.isEnabled());
            QCOMPARE(hint.text(), emptyHint);
            verifyAccessibleText(hint, emptyHint);
            QCOMPARE(name.text(), QStringLiteral("active.dbc"));
            QVERIFY(!panel->boundProfile(QStringLiteral("can0")));
            if (file == empty) {
                verifyNativeName(window, emptyHint, true);
                verifyNativeName(window, QStringLiteral("Open Log"), true);
                verifyNativeName(window, QStringLiteral("Bind to Selected Interface"), false);
            }
        }

        QVERIFY(window.openLog(normal));
        QTRY_COMPARE(analysis.text(), QStringLiteral("Matches 2 of 2 frames"));
        QVERIFY(open.isEnabled() && !bind.isEnabled());
        verifyAccessibleText(hint, QStringLiteral("Select a frame on the interface to bind."));
        frames.selectRow(0);
        QVERIFY(bind.isEnabled());
        QCOMPARE(frameStatus.text(), QStringLiteral("Missing Profile"));
        bind.click();
        const auto snapshot = panel->boundProfile(QStringLiteral("can0"));
        QVERIFY(snapshot);
        QCOMPARE(signals.model()->index(0, 1).data().toString(), QStringLiteral("3"));
        frames.selectRow(1);
        QVERIFY(bind.isEnabled());
        QCOMPARE(frameStatus.text(), QStringLiteral("Missing Profile"));
        QCOMPARE(signals.model()->rowCount(), 0);
        QCOMPARE(panel->boundProfile(QStringLiteral("can0")), snapshot);
        frames.selectRow(0);

        QVERIFY(window.openLog(empty));
        cancel.click();
        QTRY_VERIFY(open.isEnabled());
        QCOMPARE(loaded.text(), QDir::toNativeSeparators(normal));
        QCOMPARE(panel->boundProfile(QStringLiteral("can0")), snapshot);
        QCOMPARE(frames.selectionModel()->selectedRows().size(), 1);
        QCOMPARE(frames.selectionModel()->selectedRows().front().row(), 0);
        QCOMPARE(frameStatus.text(), QStringLiteral("Decoded"));
        QVERIFY(window.openLog(dir.filePath(QStringLiteral("missing.candump"))));
        QTRY_VERIFY(open.isEnabled());
        QCOMPARE(panel->boundProfile(QStringLiteral("can0")), snapshot);
        verifyAccessibleText(hint, QStringLiteral("The selected frame on can0 uses the active DBC."));

        QVERIFY(window.openLog(empty));
        QTRY_COMPARE(loaded.text(), QDir::toNativeSeparators(empty));
        QVERIFY(open.isEnabled() && !bind.isEnabled());
        QVERIFY(!panel->boundProfile(QStringLiteral("can0")));
        verifyAccessibleText(hint, emptyHint);
        QVERIFY(window.openLog(normal));
        QTRY_COMPARE(analysis.text(), QStringLiteral("Matches 2 of 2 frames"));
        frames.selectRow(0);
        QVERIFY(bind.isEnabled());
        bind.click();
        QCOMPARE(panel->boundProfile(QStringLiteral("can0")), snapshot);
    }

    void dbcActionFocusGap()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto profile = dir.filePath(QStringLiteral("active.dbc"));
        const auto pending = dir.filePath(QStringLiteral("pending.dbc"));
        const auto log = dir.filePath(QStringLiteral("active.candump"));
        QVERIFY(write(profile, dbc) && write(pending, dbc));
        QVERIFY(write(log, "(1.000000000) can0 123#03\n"));
        Gate gate;
        desktop::MainWindow window([&](const std::filesystem::path& path, std::stop_token stop) {
            if (path.filename() == "pending.dbc") {
                gate.pause(stop);
            }
            return desktop::loadHashedDbc(path, stop);
        });
        const auto release = qScopeGuard([&] { gate.release(); });
        const auto exposure = test::show_native_window(window, true);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto& frames = widget<QTableView>(window, "frameTable");
        auto& load = widget<QPushButton>(window, "loadDbcButton");
        auto& bind = widget<QPushButton>(window, "bindDbcInterface");
        auto& cancel = widget<QPushButton>(window, "cancelDbcLoad");
        auto& status = widget<QLabel>(window, "dbcLoadStatus");
        auto& light = widget<QAction>(window, "lightAppearance");
        auto& graphite = widget<QAction>(window, "graphiteAppearance");
        auto& details = widget<QPushButton>(window, "toggleDbcDetails");
        QVERIFY(window.openLog(log) && window.openDbc(profile));
        QTRY_COMPARE(frames.model()->rowCount(), 1);
        QTRY_VERIFY(status.text().startsWith(QStringLiteral("DBC loaded")));
        frames.selectRow(0);
        const auto evidence = qEnvironmentVariable("ADW_DBC_WORKFLOW_EVIDENCE");
        const double ratio = window.devicePixelRatioF();
        const auto expectedRatio = qEnvironmentVariable("ADW_EXPECTED_DPR");
        if (!expectedRatio.isEmpty()) {
            QCOMPARE(ratio, expectedRatio.toDouble());
        }
        qInfo("DBC focus-ring pixel checks at effective DPR %.2f", ratio);
        const auto verify = [&](QPushButton& button, bool lightTheme) {
            const QColor ring(lightTheme ? "#164F8C" : "#B2F1E6");
            const QColor between(lightTheme ? "#F1F4F3" : "#141719");
            for (const bool focused : {false, true}) {
                QVERIFY(test::prepare_native_focus(window, focused ? button : details));
                QCOMPARE(button.hasFocus(), focused);
                const auto origin = button.mapTo(&window, QPoint(button.width() / 2, 0));
                const auto image = window.grab().toImage();
                const auto y = [&](double dip) {
                    return static_cast<int>(std::floor((origin.y() + dip) * ratio));
                };
                const auto x = qRound(origin.x() * ratio);
                if (!evidence.isEmpty()) {
                    const auto name = QStringLiteral("gap-%1-%2-%3-%4.png")
                        .arg(button.objectName(), lightTheme ? QStringLiteral("light") : QStringLiteral("graphite"))
                        .arg(ratio).arg(focused ? QStringLiteral("focus") : QStringLiteral("idle"));
                    const auto bounds = QRect(button.mapTo(&window, QPoint{}), button.size());
                    const auto pixels = QRect((bounds.topLeft() * ratio), (bounds.size() * ratio));
                    QVERIFY(image.copy(pixels).save(QDir(evidence).filePath(name)));
                }
                QCOMPARE(image.pixelColor(x, y(0.5)), focused ? ring : between);
                QCOMPARE(image.pixelColor(x, y(1.5)), focused ? ring : between);
                QCOMPARE(image.pixelColor(x, y(2.5)), between);
                QCOMPARE(image.pixelColor(x, y(3.5)), between);
                QVERIFY(image.pixelColor(x, y(6.0)) != between);
            }
        };
        verify(bind, false);
        light.trigger();
        verify(bind, true);
        QVERIFY(test::prepare_native_focus(window, load));
        QVERIFY(window.openDbc(pending));
        QTRY_VERIFY(gate.entered.load());
        QVERIFY(!bind.isEnabled());
        verify(cancel, true);
        graphite.trigger();
        verify(cancel, false);
        gate.release();
        QTRY_VERIFY(load.isEnabled());
    }

    void loadsBindsAndKeepsPreviousOnFailure()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto profile = dir.filePath(QStringLiteral("プロファイル.dbc"));
        const auto bad = dir.filePath(QStringLiteral("bad.dbc"));
        const auto missing = dir.filePath(QStringLiteral("missing.dbc"));
        const auto new_profile = dir.filePath(QString(170, QLatin1Char('W')) + QStringLiteral(".dbc"));
        const auto log = dir.filePath(QStringLiteral("test.candump"));
        const auto replacement = dir.filePath(QStringLiteral("replacement.candump"));
        QVERIFY(write(profile, dbc));
        QVERIFY(write(bad, "BO_ invalid\n"));
        const QByteArray changed = "BO_ 291 Twice: 1 N\n SG_ Value : 0|8@1+ (2,0) [0|510] \"\" N\n";
        QVERIFY(write(new_profile, changed));
        QVERIFY(write(log, "(1.000000001) can0 123#03\n(2.000000000) can1 123#09\n"));
        QVERIFY(write(replacement, "(3.000000001) can1 123#09\n"));
        desktop::MainWindow window;
        window.resize(1093, 540); // 1366x768 at 125% with native chrome.
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto* panel = window.findChild<desktop::DbcProfilePanel*>();
        QVERIFY(panel);
        auto& table = widget<QTableView>(window, "frameTable");
        auto& signals = widget<QTableView>(window, "dbcSignalTable");
        auto& name = widget<QLineEdit>(window, "currentDbcProfile");
        auto& binding = widget<QLabel>(window, "dbcBinding");
        auto& status = widget<QLabel>(window, "dbcLoadStatus");
        auto& hint = widget<QLabel>(window, "signalProfileHint");
        auto& frameStatus = widget<QLabel>(window, "signalFrameStatus");
        auto& details = widget<QPlainTextEdit>(window, "dbcProfileDetails");
        auto& open = widget<QPushButton>(window, "openLogButton");
        auto& load = widget<QPushButton>(window, "loadDbcButton");
        auto& bind = widget<QPushButton>(window, "bindDbcInterface");
        auto& inspect = widget<QPushButton>(window, "inspectDbcSignals");
        auto& graphite = widget<QAction>(window, "graphiteAppearance");
        auto& light = widget<QAction>(window, "lightAppearance");
        auto& scroll = widget<QScrollArea>(window, "workspaceScroll");
        const auto physical = [&] { return signals.model()->index(0, 2).data().toString(); };
        const auto assertThemeCycle = [&] {
            const auto caption = name.text();
            const auto attempt = status.text();
            const auto bindingText = binding.text();
            const auto explanation = hint.text();
            const auto decoded = physical();
            const auto can0 = panel->boundProfile(QStringLiteral("can0"));
            const auto can1 = panel->boundProfile(QStringLiteral("can1"));
            for (auto* theme : {&light, &graphite}) {
                theme->trigger();
                QCOMPARE(name.text(), caption);
                QCOMPARE(status.text(), attempt);
                QCOMPARE(binding.text(), bindingText);
                QCOMPARE(hint.text(), explanation);
                QCOMPARE(physical(), decoded);
                QCOMPARE(panel->boundProfile(QStringLiteral("can0")), can0);
                QCOMPARE(panel->boundProfile(QStringLiteral("can1")), can1);
            }
        };
        verifyPrimary(open, {&open, &load, &bind, &inspect});
        QCOMPARE(binding.text(), QStringLiteral("No DBC loaded"));
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(table.model()->rowCount(), 2);
        QVERIFY(signals.isVisible());
        table.selectRow(0);
        QCOMPARE(frameStatus.text(), QStringLiteral("Missing Profile"));
        QVERIFY(hint.text().contains(QStringLiteral("Load a DBC")));
        QCOMPARE(signals.model()->rowCount(), 0);
        verifyPrimary(load, {&open, &load, &bind, &inspect});
        assertThemeCycle();

        QVERIFY(window.openDbc(missing));
        QTRY_VERIFY(!panel->active());
        QVERIFY(status.text().startsWith(QStringLiteral("Load failed")));
        QVERIFY(status.text().contains(QStringLiteral("missing.dbc")));
        QVERIFY(status.text().contains(QStringLiteral("Could not open")));
        QVERIFY(!status.text().contains(QStringLiteral("Previous DBC retained")));
        QVERIFY(name.text().isEmpty() && !panel->boundProfile(QStringLiteral("can0")));
        QVERIFY(window.openDbc(profile));
        QTRY_VERIFY(!panel->active());
        QCOMPARE(name.text(), QStringLiteral("プロファイル.dbc"));
        QCOMPARE(binding.text(), QStringLiteral("Unbound"));
        QVERIFY(details.toPlainText().contains(QDir::toNativeSeparators(profile)));
        QVERIFY(details.toPlainText().contains(QString::fromLatin1(
            QCryptographicHash::hash(dbc, QCryptographicHash::Sha256).toHex())));
        QCOMPARE(bind.text(), QStringLiteral("Bind to can0"));
        QCOMPARE(signals.model()->rowCount(), 0);
        QVERIFY(!panel->boundProfile(QStringLiteral("can0")));
        verifyPrimary(bind, {&open, &load, &bind, &inspect});
        assertThemeCycle();
        QVERIFY2(test::prepare_native_focus(window, bind), qPrintable(test::native_focus_details(window, table)));
        QTest::keyClick(&bind, Qt::Key_Space);
        const auto snapshot = panel->boundProfile(QStringLiteral("can0"));
        QVERIFY(snapshot && !panel->boundProfile(QStringLiteral("can1")));
        QCOMPARE(binding.text(), QStringLiteral("Bound to can0"));
        QCOMPARE(physical(), QStringLiteral("3"));
        verifyPrimary(inspect, {&open, &load, &bind, &inspect});
        assertThemeCycle();
        QVERIFY2(test::prepare_native_focus(window, inspect), qPrintable(test::native_focus_details(window, table)));
        QTest::keyClick(&inspect, Qt::Key_Space);
        QTRY_VERIFY(test::native_widget_has_focus(window, signals));

        table.selectRow(1);
        QCOMPARE(bind.text(), QStringLiteral("Bind to can1"));
        QCOMPARE(panel->boundProfile(QStringLiteral("can0")), snapshot);
        QVERIFY(!panel->boundProfile(QStringLiteral("can1")));
        QCOMPARE(frameStatus.text(), QStringLiteral("Missing Profile"));
        QCOMPARE(signals.model()->rowCount(), 0);
        QVERIFY(hint.text().contains(QStringLiteral("on can1")) && hint.text().contains(QStringLiteral("bound to can0")));
        auto* accessible = QAccessible::queryAccessibleInterface(&hint);
        QVERIFY(accessible);
        QCOMPARE(accessible->text(QAccessible::Name), hint.text());
        assertThemeCycle();
        table.selectRow(0);
        QCOMPARE(physical(), QStringLiteral("3"));
        QVERIFY(window.openDbc(bad));
        QTRY_VERIFY(!panel->active());
        QVERIFY(status.text().contains(QStringLiteral("Line 1")));
        QVERIFY(status.text().contains(QStringLiteral("Previous DBC retained.")));
        QVERIFY(status.text().contains(QStringLiteral("bad.dbc")));
        QCOMPARE(panel->boundProfile(QStringLiteral("can0")), snapshot);
        QCOMPARE(physical(), QStringLiteral("3"));
        QVERIFY(details.toPlainText().contains(QDir::toNativeSeparators(profile)));
        QVERIFY(details.toPlainText().contains(QDir::toNativeSeparators(bad)));
        verifyPrimary(load, {&open, &load, &bind, &inspect});
        assertThemeCycle();

        QVERIFY(window.openDbc(new_profile));
        QTRY_VERIFY(!panel->active());
        QCOMPARE(binding.text(), QStringLiteral("Unbound"));
        QVERIFY(!panel->boundProfile(QStringLiteral("can0")));
        QCOMPARE(signals.model()->rowCount(), 0);
        QCOMPARE(name.text(), QFileInfo(new_profile).fileName());
        QCOMPARE(name.toolTip(), QDir::toNativeSeparators(new_profile));
        verifyPrimary(bind, {&open, &load, &bind, &inspect});
        scroll.ensureWidgetVisible(&bind, 0, 0);
        const auto shown = QRect(bind.mapTo(scroll.viewport(), QPoint{}), bind.size());
        QTRY_VERIFY(scroll.viewport()->rect().contains(shown));
        assertThemeCycle();
        bind.click();
        const auto updated = panel->boundProfile(QStringLiteral("can0"));
        QVERIFY(updated && updated != snapshot);
        QCOMPARE(physical(), QStringLiteral("6"));
        table.selectRow(1);
        bind.click();
        QCOMPARE(panel->boundProfile(QStringLiteral("can1")), updated);
        QVERIFY(!panel->boundProfile(QStringLiteral("can0")));
        QCOMPARE(physical(), QStringLiteral("18"));
        QVERIFY(window.openDbc(new_profile));
        QTRY_VERIFY(!panel->active());
        QVERIFY(!panel->boundProfile(QStringLiteral("can1")));
        QCOMPARE(signals.model()->rowCount(), 0);
        bind.click();
        QCOMPARE(physical(), QStringLiteral("18"));
        QVERIFY(window.openLog(replacement));
        QTRY_COMPARE(table.model()->rowCount(), 1);
        QVERIFY(!panel->boundProfile(QStringLiteral("can1")));
        QCOMPARE(name.text(), QFileInfo(new_profile).fileName());
        QCOMPARE(binding.text(), QStringLiteral("Unbound"));
        QVERIFY(!bind.isEnabled());
    }

    void cancellationReplacementAndClose_data()
    {
        QTest::addColumn<QString>("action");
        QTest::newRow("cancel") << QStringLiteral("cancel");
        QTest::newRow("replace") << QStringLiteral("replace");
        QTest::newRow("close") << QStringLiteral("close");
    }

    void cancellationReplacementAndClose()
    {
        QFETCH(QString, action);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto original = dir.filePath(QStringLiteral("original.dbc"));
        const auto slow = dir.filePath(QStringLiteral("slow.dbc"));
        const auto latest = dir.filePath(QStringLiteral("latest.dbc"));
        const auto log = dir.filePath(QStringLiteral("frames.candump"));
        QVERIFY(write(original, dbc) && write(slow, dbc) && write(latest, dbc));
        QVERIFY(write(log, "(1.000000000) can0 123#03\n(2.000000000) can0 123#04\n"));
        Gate gate;
        desktop::MainWindow window([&](const std::filesystem::path& path, std::stop_token stop) {
            if (path.filename() == "slow.dbc") {
                gate.pause(stop);
                return desktop::loadHashedDbc(path, {}); // Deliberately finish after cancellation.
            }
            return desktop::loadHashedDbc(path, stop);
        });
        const auto release = qScopeGuard([&] { gate.release(); });
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto* panel = window.findChild<desktop::DbcProfilePanel*>();
        QVERIFY(panel);
        auto& name = widget<QLineEdit>(window, "currentDbcProfile");
        auto& cancel = widget<QPushButton>(window, "cancelDbcLoad");
        auto& progress = widget<QProgressBar>(window, "dbcLoadProgress");
        auto& status = widget<QLabel>(window, "dbcLoadStatus");
        auto& frames = widget<QTableView>(window, "frameTable");
        auto& signals = widget<QTableView>(window, "dbcSignalTable");
        auto& bind = widget<QPushButton>(window, "bindDbcInterface");
        auto& light = widget<QAction>(window, "lightAppearance");
        auto& graphite = widget<QAction>(window, "graphiteAppearance");
        const auto physical = [&] { return signals.model()->index(0, 2).data().toString(); };
        const auto capture = [&](const QString& file) {
            if (action == QStringLiteral("cancel")) {
                captureWorkflowEvidence(window, file);
            }
        };
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(frames.model()->rowCount(), 2);
        QVERIFY(window.openDbc(original));
        QTRY_VERIFY(!panel->active());
        QCOMPARE(name.text(), QStringLiteral("original.dbc"));
        frames.selectRow(0);
        bind.click();
        const auto snapshot = panel->boundProfile(QStringLiteral("can0"));
        QVERIFY(snapshot);
        QCOMPARE(physical(), QStringLiteral("3"));
        QVERIFY(window.openDbc(slow));
        QTRY_VERIFY(gate.entered.load());
        QVERIFY(panel->active() && cancel.isVisible() && cancel.isEnabled() && progress.isVisible());
        QVERIFY(cancel.property("adwPrimary").toBool());
        QCOMPARE(progress.maximum(), 0);
        QVERIFY(!widget<QAction>(window, "loadDbcAction").isEnabled());
        QVERIFY(status.text().contains(QStringLiteral("Loading and validating slow.dbc")));
        capture(QStringLiteral("loading-graphite.png"));
        light.trigger();
        capture(QStringLiteral("loading-light.png"));
        QCOMPARE(name.text(), QStringLiteral("original.dbc"));
        QCOMPARE(panel->boundProfile(QStringLiteral("can0")), snapshot);
        frames.selectRow(1);
        QCOMPARE(physical(), QStringLiteral("4"));
        graphite.trigger();
        QCOMPARE(physical(), QStringLiteral("4"));
        if (action == QStringLiteral("replace")) {
            QVERIFY(window.openDbc(latest));
            QVERIFY(status.text().contains(QStringLiteral("latest.dbc")));
        } else if (action == QStringLiteral("close")) {
            QVERIFY(!window.close());
            QVERIFY(window.isVisible());
        } else {
            QVERIFY2(test::prepare_native_focus(window, cancel), qPrintable(test::native_focus_details(window, frames)));
            QTest::keyClick(&cancel, Qt::Key_Space);
            QVERIFY(!cancel.isEnabled());
            QVERIFY(status.text().startsWith(QStringLiteral("Cancelling")));
            light.trigger();
            QVERIFY(status.text().startsWith(QStringLiteral("Cancelling")));
            capture(QStringLiteral("cancelling-light.png"));
        }
        QVERIFY(gate.stopped.load());
        QCOMPARE(name.text(), QStringLiteral("original.dbc"));
        QCOMPARE(panel->boundProfile(QStringLiteral("can0")), snapshot);
        QCOMPARE(physical(), QStringLiteral("4"));
        gate.release();
        QTRY_VERIFY(!panel->active());
        QCOMPARE(name.text(), action == QStringLiteral("replace")
            ? QStringLiteral("latest.dbc") : QStringLiteral("original.dbc"));
        QVERIFY(!progress.isVisible() && !cancel.isVisible());
        if (action == QStringLiteral("replace")) {
            QVERIFY(status.text().startsWith(QStringLiteral("DBC loaded")) && status.text().contains(QStringLiteral("latest.dbc")));
            QVERIFY(!panel->boundProfile(QStringLiteral("can0")));
            QCOMPARE(signals.model()->rowCount(), 0);
        } else {
            QCOMPARE(panel->boundProfile(QStringLiteral("can0")), snapshot);
            QCOMPARE(physical(), QStringLiteral("4"));
            QVERIFY(status.text().contains(QStringLiteral("cancelled")));
            QCOMPARE(status.property("adwStatus").toString(), QStringLiteral("neutral"));
        }
        QCOMPARE(window.isVisible(), action != QStringLiteral("close"));
        capture(QStringLiteral("cancelled-light.png"));
    }

    void largeProfileWhileMonitoring()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("frames.candump"));
        const auto path = dir.filePath(QStringLiteral("large.dbc"));
        QVERIFY(write(log, "(1.000000000) can0 123#030405060708090A\n(2.000000000) can0 123#0405060708090A0B\n"));
        QByteArray input;
        const auto limit = static_cast<qsizetype>(io::dbc_max_file_bytes);
        input.reserve(limit);
        for (std::size_t message = 0; message < io::dbc_max_messages; ++message) {
            const auto id = message <= 2047 ? message : (std::size_t{1} << 31) + message;
            input += "BO_ " + QByteArray::number(id) + " Message" + QByteArray::number(message) + ": 8 N\n";
            for (int byte = 0; byte < 8; ++byte) {
                input += " SG_ Value" + QByteArray::number(byte) + " : "
                    + QByteArray::number(byte * 8) + "|8@1+ (1,0) [0|255] \"\" N\n";
            }
        }
        QVERIFY(input.size() < limit);
        const QByteArray padding = QByteArray(4095, ' ') + '\n';
        while (input.size() < limit) {
            input += padding.first(std::min(padding.size(), limit - input.size()));
        }
        QVERIFY(write(path, input));

        desktop::MainWindow window;
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto* panel = window.findChild<desktop::DbcProfilePanel*>();
        QVERIFY(panel);
        auto& frames = widget<QTableView>(window, "frameTable");
        auto& signals = widget<QTableView>(window, "dbcSignalTable");
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(frames.model()->rowCount(), 2);
        QElapsedTimer clock;
        clock.start();
        qint64 last_tick{};
        qint64 max_gap{};
        QTimer pulse;
        pulse.setTimerType(Qt::PreciseTimer);
        connect(&pulse, &QTimer::timeout, &window, [&] {
            const auto now = clock.elapsed();
            max_gap = std::max(max_gap, now - last_tick);
            last_tick = now;
        });
        pulse.start(5);
        QVERIFY(window.openDbc(path));
        QVERIFY(panel->active());
        frames.selectRow(1);
        QCOMPARE(frames.currentIndex().row(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!panel->active(), 10000);
        const auto load_ms = clock.elapsed();
        pulse.stop();
        QCOMPARE(frames.currentIndex().row(), 1);
        auto& bind = widget<QPushButton>(window, "bindDbcInterface");
        QVERIFY(bind.isEnabled());
        bind.click();
        const auto snapshot = panel->boundProfile(QStringLiteral("can0"));
        QVERIFY(snapshot);
        QCOMPARE(snapshot->data.loaded.profile.message_count(), io::dbc_max_messages);
        QCOMPARE(signals.model()->rowCount(), 8);
        QCOMPARE(signals.model()->index(0, 2).data().toString(), QStringLiteral("4"));
        qInfo("8 MiB DBC with %zu messages, %zu signals: wait %lld ms, max GUI heartbeat gap %lld ms",
              io::dbc_max_messages, io::dbc_max_signals, static_cast<long long>(load_ms),
              static_cast<long long>(max_gap));
        QVERIFY(max_gap > 0 && max_gap < 250);
    }
};

QTEST_MAIN(DesktopDbcProfileTest)
#include "desktop_dbc_profile_test.moc"
