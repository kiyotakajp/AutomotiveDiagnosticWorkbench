#include "main_window.hpp"
#include "native_test_window.hpp"
#include "synthetic_can_log.hpp"

#include <QAction>
#include <QCryptographicHash>
#include <QDialog>
#include <QMenu>
#include <QMenuBar>
#include <QFormLayout>
#include <QProcess>
#include <QSettings>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QWheelEvent>
#include <QTest>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <semaphore>
#include <stdexcept>

namespace {
using adw::desktop::MainWindow;

template<class Widget>
Widget& child(MainWindow& window, const char* name)
{
    auto* widget = window.findChild<Widget*>(QString::fromLatin1(name));
    if (!widget) throw std::runtime_error(name);
    return *widget;
}

bool writeLog(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::NewOnly | QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
}

constexpr const char* fields[] = {"intervalDurationNs", "intervalInteriorCount", "intervalStartFrame",
                                  "intervalStartData", "intervalEndFrame", "intervalEndData"};

void checkExternalFields(QDialog& dialog)
{
    QProcess probe;
    probe.start(QCoreApplication::applicationDirPath() + "/adw_windows_uia_probe.exe",
                {QString::number(dialog.winId()), QStringLiteral("interval")});
    QTRY_VERIFY_WITH_TIMEOUT(probe.state() == QProcess::NotRunning, 8000);
    QCOMPARE(probe.exitStatus(), QProcess::NormalExit);
    QCOMPARE(probe.exitCode(), 0);
    const auto lines = QString::fromUtf8(probe.readAllStandardOutput()).remove('\r').split('\n');
    auto* form = dialog.findChild<QFormLayout*>();
    QVERIFY(form);
    for (const auto* id : fields) {
        auto* field = dialog.findChild<QLabel*>(id);
        QVERIFY(field);
        auto* caption = qobject_cast<QLabel*>(form->labelForField(field));
        QVERIFY(caption && !caption->text().isEmpty());
        const auto expected = QString::fromLatin1(id) + '=' + caption->text()
            + (field->text().isEmpty() ? QString{} : QStringLiteral(" — ") + field->text());
        QCOMPARE(lines.count(expected), 1);
        qInfo().noquote() << "UIA" << expected;
    }
}

void chooseLanguage(MainWindow& window, const char* action)
{
    auto& language = child<QMenu>(window, "languageMenu");
    auto* view = qobject_cast<QMenu*>(language.parentWidget());
    QVERIFY(view);
    SetActiveWindow(reinterpret_cast<HWND>(window.winId()));
    QTRY_COMPARE(QApplication::activeWindow(), &window);
    auto* bar = window.menuBar();
    QTest::mouseClick(bar, Qt::LeftButton, {}, bar->actionGeometry(view->menuAction()).center());
    QTRY_VERIFY(view->isVisible());
    view->setActiveAction(language.menuAction());
    QTest::keyClick(view, Qt::Key_Right);
    QTRY_VERIFY(language.isVisible());
    QTest::mouseClick(&language, Qt::LeftButton, {}, language.actionGeometry(&child<QAction>(window, action)).center());
    QTRY_VERIFY(!language.isVisible());
}

void openResultFromMonitor(MainWindow& window)
{
    auto& action = child<QAction>(window, "showObservedIntervalAction");
    auto* menu = qobject_cast<QMenu*>(action.parent());
    QVERIFY(menu);
    SetActiveWindow(reinterpret_cast<HWND>(window.winId()));
    QTRY_COMPARE(QApplication::activeWindow(), &window);
    auto* bar = window.menuBar();
    QTest::mouseClick(bar, Qt::LeftButton, {}, bar->actionGeometry(menu->menuAction()).center());
    QTRY_VERIFY(menu->isVisible());
    QTest::mouseClick(menu, Qt::LeftButton, {}, menu->actionGeometry(&action).center());
    QTRY_COMPARE(QApplication::activeWindow(), &child<QDialog>(window, "observedIntervalDialog"));
}

void checkReopenedStatus(MainWindow& window, const QString& expected)
{
    auto& dialog = child<QDialog>(window, "observedIntervalDialog");
    auto& message = child<QLabel>(window, "operationMessage");
    QVERIFY(!expected.isEmpty());
    dialog.reject();
    openResultFromMonitor(window);
    QTRY_COMPARE(message.text(), expected);
    QVERIFY(QApplication::focusWidget());
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    QTRY_VERIFY(child<QTableView>(window, "frameTable").hasFocus());
    QVERIFY(!dialog.isVisible());
    QCOMPARE(message.text(), expected);
}

void checkVisibleAfterLayout(QDialog& dialog, QLabel& field)
{
    QTRY_COMPARE(QApplication::focusWidget(), &field);
    auto* scroll = dialog.findChild<QScrollArea*>();
    QVERIFY(scroll);
    auto* viewport = scroll->viewport();
    const auto fieldRect = [&] { return QRect(field.mapTo(viewport, QPoint{}), field.size()); };
    QRect previous;
    QElapsedTimer stable;
    stable.start();
    QVERIFY(QTest::qWaitFor([&] {
        const auto current = fieldRect();
        if (current != previous) {
            previous = current;
            stable.restart();
        }
        return stable.elapsed() >= 150;
    }, 3000));
    QCOMPARE(QApplication::activeWindow(), &dialog);
    QCOMPARE(QApplication::focusWidget(), &field);
    QVERIFY2(viewport->rect().contains(previous), qPrintable(field.objectName()));
    QCOMPARE(viewport->childAt(previous.center()), &field);
    const auto image = dialog.grab();
    const auto rim = field.mapTo(&dialog, QPoint(1, field.height() / 2));
    QCOMPARE(image.toImage().pixelColor(rim * image.devicePixelRatio()), field.palette().color(QPalette::WindowText));
}

void checkManualReading(MainWindow& window, QDialog& dialog, QLabel& end, bool useWheel, bool changeLanguage)
{
    auto& duration = child<QLabel>(window, "intervalDurationNs");
    auto& close = child<QPushButton>(window, "closeInterval");
    auto* scroll = dialog.findChild<QScrollArea*>();
    QVERIFY(scroll);
    auto* viewport = scroll->viewport();
    auto* bar = scroll->verticalScrollBar();

    chooseLanguage(window, "languageRuAction");
    checkVisibleAfterLayout(dialog, end);
    // Return to the field and scroll before its queued focus reveal can run.
    QTest::keyClick(&end, Qt::Key_Tab);
    QCOMPARE(QApplication::focusWidget(), &close);
    QTest::keyClick(&close, Qt::Key_Tab, Qt::ShiftModifier);
    QCOMPARE(QApplication::focusWidget(), &end);
    QVERIFY(bar->value() > bar->minimum());
    if (useWheel) {
        const auto point = viewport->rect().center();
        for (int i = 0; i < 20 && bar->value() > bar->minimum(); ++i) {
            QWheelEvent wheel(point, viewport->mapToGlobal(point), {}, QPoint(0, 120),
                              Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(viewport, &wheel);
        }
    } else {
        bar->triggerAction(QAbstractSlider::SliderToMinimum);
    }
    const auto stillReadingDuration = [&] {
        return bar->value() == bar->minimum() && end.hasFocus()
            && viewport->childAt(duration.mapTo(viewport, duration.rect().center())) == &duration;
    };
    QVERIFY(stillReadingDuration());
    QVERIFY(!QTest::qWaitFor([&] { return !stillReadingDuration(); }, 200));

    if (changeLanguage) {
        chooseLanguage(window, "languageJaAction");
        QTRY_COMPARE(dialog.windowTitle(), QStringLiteral("観測区間"));
    } else {
        dialog.resize(344, 260);
        QCOMPARE(dialog.size(), QSize(344, 260));
    }
    QTRY_COMPARE(QApplication::focusWidget(), &end);
    QVERIFY(!QTest::qWaitFor([&] { return !stillReadingDuration(); }, 250));
    QCOMPARE(duration.text(), QStringLiteral("600000000"));
    QTest::keyClick(&end, Qt::Key_Tab);
    QCOMPARE(QApplication::focusWidget(), &close);
    QTest::keyClick(&close, Qt::Key_Tab, Qt::ShiftModifier);
    checkVisibleAfterLayout(dialog, end);
    QCOMPARE(end.text(), QStringLiteral("F6 FF 22 01"));
    dialog.resize(360, 260);
    chooseLanguage(window, "languageEnAction");
    checkVisibleAfterLayout(dialog, end);
}

void traverseFields(QDialog& dialog, QPushButton& close, bool backwards, const QString& screenshot)
{
    QVERIFY(adw::test::prepare_native_focus(dialog, close));
    constexpr int count = static_cast<int>(std::size(fields));
    for (int i = 0; i < count; ++i) {
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab, backwards ? Qt::ShiftModifier : Qt::NoModifier);
        auto* field = dialog.findChild<QLabel*>(fields[backwards ? count - i - 1 : i]);
        QTRY_COMPARE(QApplication::focusWidget(), field);
        QTRY_VERIFY(field->visibleRegion().contains(field->rect().adjusted(1, 1, -1, -1)));
        const auto pixels = field->grab();
        const auto color = pixels.toImage().pixelColor(QPoint(1, field->height()/2) * pixels.devicePixelRatio());
        QCOMPARE(color, field->palette().color(QPalette::WindowText));
        if (!backwards && i == count - 1 && !screenshot.isEmpty()) {
            QVERIFY(dialog.grab().save(screenshot));
        }
    }
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab, backwards ? Qt::ShiftModifier : Qt::NoModifier);
    QTRY_VERIFY(close.hasFocus());
}

struct View {
    MainWindow& window;
    QTableView& table = child<QTableView>(window, "frameTable");
    QSpinBox& page = child<QSpinBox>(window, "framePage");
    QAction& markA = child<QAction>(window, "markIntervalStartAction");
    QAction& markB = child<QAction>(window, "markIntervalEndAction");

    QString text(const char* label) const { return child<QLabel>(window, label).text(); }

    bool open(const QString& path, int total)
    {
        const auto full = QDir::fromNativeSeparators(QFileInfo(path).absoluteFilePath());
        const auto n = QLocale().toString(total);
        return window.openLog(full) && QTest::qWaitFor([&] {
            return QDir::fromNativeSeparators(child<QLineEdit>(window, "loadedLogPath").text()) == full
                && text("analysisStatus") == QStringLiteral("Matches %1 of %1 frames").arg(n);
        }, 30000);
    }

    int lineAt(int row) const
    {
        const auto tip = table.model()->index(row, 0).data(Qt::ToolTipRole).toString();
        return tip.startsWith("Source line ") ? tip.sliced(12).toInt() : -1;
    }

    bool selectLine(int line)
    {
        if (!table.model()->rowCount()) return false;
        int low = 1, high = page.maximum();
        while (low < high) {
            const int mid = low + (high - low) / 2;
            page.setValue(mid);
            if (lineAt(table.model()->rowCount() - 1) < line) low = mid + 1;
            else high = mid;
        }
        page.setValue(low);
        for (int row = 0; row < table.model()->rowCount(); ++row) {
            if (lineAt(row) == line) {
                table.selectRow(row);
                return table.currentIndex().row() == row;
            }
        }
        return false;
    }

    void filterById(const QString& id)
    {
        child<QLineEdit>(window, "filterId").setText(id);
        child<QPushButton>(window, "applyFilters").click();
    }

    void checkResult(qint64 ns, unsigned frames)
    {
        QTRY_COMPARE(text("intervalStatus"), QStringLiteral("Measurement complete."));
        QCOMPARE(text("intervalDurationNs"), QString::number(ns));
        QCOMPARE(text("intervalInteriorCount"), QString::number(frames));
        QVERIFY(child<QDialog>(window, "observedIntervalDialog").isVisible());
    }

    void measure(qint64 ns, unsigned frames)
    {
        QVERIFY(markB.isEnabled());
        QSignalSpy ready(&window, &MainWindow::observedIntervalReady);
        markB.trigger();
        QTRY_COMPARE(ready.size(), 1);
        checkResult(ns, frames);
    }
};

class DesktopIntervalTest : public QObject {
    Q_OBJECT
private Q_SLOTS:
    void selectionAndFilter()
    {
        QTemporaryDir dir;
        const auto log = dir.filePath("interval.candump");
        QByteArray bytes = "malformed\n"
            "(1700000000.000000007) can0 123#01\n"
            "(1700000000.000000006) can1 123#02\n"
            "(1700000000.000000006) can0 456#03\n";
        bytes += QByteArray("(1700000000.000000007) can0 456#04\n").repeated(510);
        bytes += "(1700000000.000000005) can0 00000123#05\n"
                 "(1700000000.000000006) can0 456#06\n"
                 "(1700000000.000000005) can0 456#07\n";
        QVERIFY(writeLog(log, bytes));
        MainWindow window;
        window.show();
        View view{window};
        QVERIFY(view.open(log, 516));
        QVERIFY(view.selectLine(2));
        QVERIFY(adw::test::prepare_native_focus(window, view.table));
        QTest::keyClick(&view.table, Qt::Key_1, Qt::ControlModifier | Qt::AltModifier);
        const QString first = QStringLiteral("can0 · Line 2 · 1700000000.000000007 s · Standard 0x123");
        const QString second = QStringLiteral("can0 · Line 515 · 1700000000.000000005 s · Extended 0x00000123");
        QTRY_COMPARE(view.text("intervalStartFrame"), first);
        view.markB.trigger();
        QCOMPARE(view.text("intervalStatus"), QStringLiteral("Select a different frame on can0."));
        QVERIFY(view.selectLine(3));
        view.markB.trigger();
        QCOMPARE(view.text("intervalStatus"), QStringLiteral("The frames use different interfaces. Select the end on can0."));
        QCOMPARE(view.text("intervalStartFrame"), first);
        QVERIFY(view.text("intervalDurationNs").isEmpty());

        QVERIFY(view.selectLine(515));
        QCOMPARE(view.page.value(), 2);
        view.measure(2, 2);
        QCOMPARE(view.text("intervalEndFrame"), second);

        view.markA.trigger();
        view.filterById("123");
        QTRY_COMPARE(view.text("analysisStatus"), QStringLiteral("Matches 3 of 516 frames"));
        QVERIFY(view.selectLine(2));
        view.measure(2, 2);
        QCOMPARE(view.text("intervalStartFrame"), second);
        QCOMPARE(view.text("intervalEndFrame"), first);

        view.markA.trigger();
        view.filterById({});
        QTRY_COMPARE(view.text("analysisStatus"), QStringLiteral("Matches 516 of 516 frames"));
        QVERIFY(view.selectLine(4));
        view.measure(1, 0);
        QVERIFY(view.selectLine(5));
        view.measure(0, 0);
    }

    void languageAndKeyboard()
    {
        QTemporaryDir settings;
        QVERIFY(settings.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        qApp->setOrganizationName(QStringLiteral("ADW interval test"));
        qApp->setApplicationName(QStringLiteral("localized interval"));

        MainWindow window;
        window.resize(720, 480);
        window.show();
        View view{window};
        QVERIFY(view.open(QStringLiteral("steering-demo.candump"), 7));
        auto& dialog = child<QDialog>(window, "observedIntervalDialog");
        auto& reopen = child<QAction>(window, "showObservedIntervalAction");
        auto& close = child<QPushButton>(window, "closeInterval");
        auto* menu = qobject_cast<QMenu*>(reopen.parent());
        QVERIFY(menu);
        for (auto* action : {&view.markA, &view.markB, &reopen}) {
            QVERIFY(menu->actions().contains(action));
            QVERIFY(view.table.actions().contains(action));
        }
        const auto keyboardOpen = [&] {
            menu->popup(window.mapToGlobal(QPoint(24, 24)));
            menu->setActiveAction(&reopen);
            QTest::keyClick(menu, Qt::Key_Return);
            QTRY_VERIFY(dialog.isVisible());
        };
        const auto keyboardClose = [&] {
            QTRY_COMPARE(QApplication::activeWindow(), &dialog);
            QVERIFY(QApplication::focusWidget());
            QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
            QTRY_VERIFY(!dialog.isVisible());
            QTRY_VERIFY(view.table.hasFocus());
        };
        keyboardOpen();
        QCOMPARE(view.text("intervalStatus"), QStringLiteral("Select a frame in CAN Monitor and mark the interval start (Ctrl+Alt+1)."));
        keyboardClose();

        for (bool reverse : {false, true}) {
            view.table.selectRow(reverse ? 6 : 0);
            QVERIFY(adw::test::prepare_native_focus(window, view.table));
            QTest::keyClick(&view.table, Qt::Key_1, Qt::ControlModifier | Qt::AltModifier);
            QTRY_VERIFY(view.markB.isEnabled());
            view.table.selectRow(reverse ? 0 : 6);
            QSignalSpy ready(&window, &MainWindow::observedIntervalReady);
            QTest::keyClick(&view.table, Qt::Key_2, Qt::ControlModifier | Qt::AltModifier);
            QTRY_COMPARE(ready.size(), 1);
            view.checkResult(600000000, 5);
            QCOMPARE(view.text("operationMessage"), view.text("intervalStatus"));
            keyboardClose();
            keyboardOpen();
            dialog.resize(360, 260);
            QTRY_COMPARE(dialog.size(), QSize(360, 260));

            struct Language {
                const char* action;
                QString title, unit, start, end, completed, menuStart;
            };
            for (const Language& lang : {
                    Language{"languageRuAction", "Измерение интервала", "Длительность (нс)", "Строка 1", "Строка 7", "Измерение завершено.", "Отметить &начало интервала"},
                    Language{"languageJaAction", "観測区間", "経過時間（ns）", "1 行目", "7 行目", "計測が完了しました。", "区間の開始を指定(&S)"},
                    Language{"languageEnAction", "Observed Interval", "Duration (ns)", "Line 1", "Line 7", "Measurement complete.", "Mark Interval &Start"}}) {
                QVERIFY(adw::test::prepare_native_focus(dialog, close));
                chooseLanguage(window, lang.action);
                QCoreApplication::processEvents();
                QCOMPARE(dialog.windowTitle(), lang.title);
                QCOMPARE(view.markA.text(), lang.menuStart);
                QCOMPARE(view.text("intervalStatus"), lang.completed);
                QTRY_VERIFY2(close.hasFocus(), lang.action);
                QCOMPARE(child<QLabel>(window, "intervalDurationNs").accessibleName(), lang.unit + QStringLiteral(" — 600000000"));
                QCOMPARE(view.text("intervalDurationNs"), QStringLiteral("600000000"));
                QCOMPARE(view.text("intervalInteriorCount"), QStringLiteral("5"));
                QVERIFY(view.text("intervalStartFrame").contains(reverse ? lang.end : lang.start));
                QVERIFY(view.text("intervalEndFrame").contains(reverse ? lang.start : lang.end));
                QCOMPARE(view.text("intervalStartData"), reverse ? "F6 FF 22 01" : "00 00 2C 01");
                QCOMPARE(view.text("intervalEndData"), reverse ? "00 00 2C 01" : "F6 FF 22 01");
                checkExternalFields(dialog);
                keyboardClose();
                QCOMPARE(view.table.currentIndex().row(), reverse ? 0 : 6);
                keyboardOpen();
                for (const char* theme : {"lightAppearance", "graphiteAppearance"}) {
                    child<QAction>(window, theme).trigger();
                    QCoreApplication::processEvents();
                    for (const auto* label : dialog.findChildren<QLabel*>()) {
                        QVERIFY2(label->height() >= label->heightForWidth(label->width()), qPrintable(label->text()));
                    }
                    QVERIFY(adw::test::prepare_native_focus(dialog, close));
                    QTest::keyClick(&close, Qt::Key_Tab);
                    QTRY_VERIFY(child<QLabel>(window, "intervalDurationNs").hasFocus());
                    const auto& value = child<QLabel>(window, "intervalDurationNs");
                    const QPoint sample(4, 3);
                    QVERIFY(value.visibleRegion().contains(sample));
                    const auto screen = dialog.grab();
                    const auto background = screen.toImage().pixelColor(value.mapTo(&dialog, sample) * screen.devicePixelRatio());
                    const auto foreground = value.palette().color(QPalette::WindowText);
                    const bool light = QString::fromLatin1(theme) == QStringLiteral("lightAppearance");
                    QVERIFY2(light ? background.lightness() > foreground.lightness() : background.lightness() < foreground.lightness(),
                             qPrintable(QStringLiteral("Text %1, painted background %2").arg(foreground.name(), background.name())));
                    const auto dir = qEnvironmentVariable("ADW_TEST_SCREENSHOTS");
                    const auto lower = dir.isEmpty() || reverse ? QString{} :
                        QDir(dir).filePath(QString("lower-%1-%2.png").arg(lang.action, theme));
                    traverseFields(dialog, close, false, lower);
                    traverseFields(dialog, close, true, {});
                    if (!dir.isEmpty() && !reverse) {
                        QVERIFY(screen.save(QDir(dir).filePath(QString("interval-%1-%2.png").arg(lang.action, theme))));
                    }
                }
            }
            qInfo() << "steering-demo reverse" << reverse << view.text("intervalStartFrame") << view.text("intervalEndFrame")
                    << "ns" << view.text("intervalDurationNs") << "inside" << view.text("intervalInteriorCount")
                    << "DPR" << dialog.devicePixelRatioF() << "dialog DIP" << dialog.size();
            keyboardClose();
        }

        keyboardOpen();
        SetActiveWindow(reinterpret_cast<HWND>(window.winId()));
        QTRY_COMPARE(QApplication::activeWindow(), &window);
        QVERIFY(adw::test::prepare_native_focus(window, view.table));
        QTest::keyClick(&view.table, Qt::Key_Down);
        chooseLanguage(window, "languageRuAction");
        QTRY_VERIFY(view.table.hasFocus());
        QVERIFY(dialog.isVisible());
        chooseLanguage(window, "languageEnAction");

        const auto path = settings.filePath("interfaces.candump");
        QVERIFY(writeLog(path, "(2.000000000) can0 123#01\n(2.000000000) can1 123#02\n(2.000000000) can0 123#03\n"));
        QVERIFY(view.open(path, 3));
        QVERIFY(!view.markB.isEnabled());
        QVERIFY(view.text("intervalStartFrame").isEmpty());
        QVERIFY(view.text("intervalDurationNs").isEmpty());
        keyboardOpen();
        checkExternalFields(dialog);
        child<QAction>(window, "languageRuAction").trigger();
        QCOMPARE(view.text("intervalStatus"), QStringLiteral("Выберите кадр в мониторе CAN и отметьте начало интервала (Ctrl+Alt+1)."));
        keyboardClose();
        view.table.selectRow(0);
        view.markA.trigger();
        view.table.selectRow(1);
        view.markB.trigger();
        QCOMPARE(view.text("intervalStatus"), QStringLiteral("Кадры относятся к разным интерфейсам. Выберите конечный кадр на can0."));
        child<QAction>(window, "languageJaAction").trigger();
        QCOMPARE(view.text("intervalStatus"), QStringLiteral("フレームのインターフェースが異なります。can0 の終了フレームを選んでください。"));
        QVERIFY(view.text("intervalEndFrame").isEmpty());
        QCOMPARE(view.text("operationMessage"), view.text("intervalStatus"));
        keyboardClose();
        checkReopenedStatus(window, view.text("intervalStatus"));
        view.table.selectRow(2);
        QSignalSpy ready(&window, &MainWindow::observedIntervalReady);
        view.markB.trigger();
        QTRY_COMPARE(ready.size(), 1);
        QCOMPARE(view.text("intervalDurationNs"), QStringLiteral("0"));
        QCOMPARE(view.text("intervalInteriorCount"), QStringLiteral("0"));
        QCOMPARE(view.text("intervalStartData"), QStringLiteral("01"));
        QCOMPARE(view.text("intervalEndData"), QStringLiteral("03"));
        checkExternalFields(dialog);
        child<QAction>(window, "languageEnAction").trigger();
    }

    void translatedFieldVisibility()
    {
        MainWindow window;
        window.show();
        View view{window};
        QVERIFY(view.open("steering-demo.candump", 7));
        QVERIFY(view.selectLine(1));
        view.markA.trigger();
        QVERIFY(view.selectLine(7));
        view.measure(600000000, 5);
        auto& dialog = child<QDialog>(window, "observedIntervalDialog");
        dialog.resize(360, 260);
        checkReopenedStatus(window, QStringLiteral("Measurement complete."));
        openResultFromMonitor(window);
        auto& close = child<QPushButton>(window, "closeInterval");
        for (const char* theme : {"lightAppearance", "graphiteAppearance"}) {
            child<QAction>(window, theme).trigger();
            QVERIFY(adw::test::prepare_native_focus(dialog, close));
            for (auto it = std::rbegin(fields); it != std::rend(fields); ++it) {
                auto& field = child<QLabel>(window, *it);
                QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab, Qt::ShiftModifier);
                checkVisibleAfterLayout(dialog, field);
                const std::pair<const char*, QString> languages[] = {
                    {"languageRuAction", QStringLiteral("Измерение интервала")},
                    {"languageJaAction", QStringLiteral("観測区間")},
                    {"languageEnAction", QStringLiteral("Observed Interval")}
                };
                for (const auto& [lang, title] : languages) {
                    chooseLanguage(window, lang);
                    QTRY_COMPARE(dialog.windowTitle(), title);
                    checkVisibleAfterLayout(dialog, field);
                    if (field.objectName() == QStringLiteral("intervalEndData")) {
                        QCOMPARE(field.text(), QStringLiteral("F6 FF 22 01"));
                        const auto dir = qEnvironmentVariable("ADW_TEST_SCREENSHOTS");
                        if (!dir.isEmpty()) {
                            QVERIFY(dialog.grab().save(QDir(dir).filePath(QString("translated-end-%1-%2.png").arg(lang, theme))));
                        }
                    }
                }
                if (field.objectName() == QStringLiteral("intervalEndData")) {
                    for (bool useWheel : {true, false}) {
                        for (bool changeLanguage : {false, true})
                            checkManualReading(window, dialog, field, useWheel, changeLanguage);
                    }
                }
            }
        }
    }

    void replacementDuringScan()
    {
        struct Gate {
            std::atomic_bool entered{}, finished{}, stopObserved{};
            std::binary_semaphore resume{0};
        };
        const auto gate = std::make_shared<Gate>();
        MainWindow window({}, {}, adw::core::compare_traffic, [gate](const adw::core::FrameSequence& log,
                adw::core::FrameIndex a, adw::core::FrameIndex b, std::stop_token stop) {
            if (!gate->entered.exchange(true)) {
                gate->resume.try_acquire_for(std::chrono::seconds(8));
                gate->stopObserved = stop.stop_requested();
                // Return a late success even if the source change cancelled this request.
                auto result = adw::core::measure_interval(log, a, b, {});
                gate->finished = true;
                return result;
            }
            return adw::core::measure_interval(log, a, b, stop);
        });
        QTemporaryDir dir;
        const auto oldPath = dir.filePath("old.candump"), nextPath = dir.filePath("replacement.candump");
        QVERIFY(writeLog(oldPath, "(1.000000) can0 123#\n(9.000000) can0 456#\n"));
        QVERIFY(writeLog(nextPath, "(2.000000) can1 321#\n(2.000003) can1 654#\n"));
        window.show();
        View view{window};
        QSignalSpy ready(&window, &MainWindow::observedIntervalReady);
        QVERIFY(view.open(oldPath, 2));
        QVERIFY(view.selectLine(1));
        view.markA.trigger();
        QVERIFY(view.selectLine(2));
        view.markB.trigger();
        QTRY_VERIFY(gate->entered.load());
        QVERIFY(view.open(nextPath, 2));
        checkReopenedStatus(window, view.text("operationMessage"));
        QVERIFY(!gate->finished.load());
        QVERIFY(view.text("intervalStartFrame").isEmpty());
        QVERIFY(view.text("intervalEndFrame").isEmpty());
        QVERIFY(view.text("intervalDurationNs").isEmpty());
        QVERIFY(view.selectLine(1));
        view.markA.trigger();
        QVERIFY(view.selectLine(2));
        view.markB.trigger();
        gate->resume.release();
        view.checkResult(3000, 0);
        QTRY_VERIFY(gate->finished.load());
        QVERIFY(gate->stopObserved.load());
        QCOMPARE(ready.size(), 1);
    }

    void destroyOwnerWithResultOpen()
    {
        MainWindow window;
        window.show();
        View view{window};
        QVERIFY(view.open("steering-demo.candump", 7));
        QVERIFY(view.selectLine(1));
        view.markA.trigger();
        QVERIFY(view.selectLine(7));
        view.measure(600000000, 5);
        auto& dialog = child<QDialog>(window, "observedIntervalDialog");
        dialog.reject();
        child<QAction>(window, "showObservedIntervalAction").trigger();
        QTRY_COMPARE(QApplication::activeWindow(), &dialog);
        // The owner's menu bar can be destroyed while the modeless result still receives events.
    }

    void statusDuringLateScan()
    {
        struct Gate {
            std::atomic_bool started{};
            std::binary_semaphore finish{0};
        };
        const auto gate = std::make_shared<Gate>();
        MainWindow window({}, {}, adw::core::compare_traffic, [gate](const adw::core::FrameSequence& log,
            adw::core::FrameIndex start, adw::core::FrameIndex end, std::stop_token stop) -> adw::core::IntervalResult {
            if (gate->started.exchange(true)) return adw::core::IntervalError::failed;
            if (!gate->finish.try_acquire_for(std::chrono::seconds(10))) return adw::core::IntervalError::cancelled;
            return adw::core::measure_interval(log, start, end, stop);
        });
        QTemporaryDir dir;
        window.show();
        View view{window};
        QVERIFY(view.open("steering-demo.candump", 7));
        QVERIFY(view.selectLine(1));
        view.markA.trigger();
        QCOMPARE(view.text("operationMessage"), view.text("intervalStatus"));
        QVERIFY(view.selectLine(7));
        view.markB.trigger();
        QTRY_VERIFY(gate->started.load());
        QCOMPARE(view.text("operationMessage"), QStringLiteral("Measuring…"));
        QVERIFY(window.openLog(dir.filePath("missing.candump")));
        QTRY_VERIFY(view.text("operationMessage").endsWith("Previous log retained."));
        const auto importError = view.text("operationMessage");
        gate->finish.release();
        view.checkResult(600000000, 5);
        QCOMPARE(view.text("operationMessage"), importError);
        checkReopenedStatus(window, importError);
        QVERIFY(view.selectLine(7));
        view.markB.trigger();
        QTRY_COMPARE(view.text("operationMessage"), QStringLiteral("Measurement could not be completed. Select the end frame again."));
        QCOMPARE(view.text("operationMessage"), view.text("intervalStatus"));
        QVERIFY(view.text("intervalDurationNs").isEmpty());
        checkReopenedStatus(window, view.text("intervalStatus"));
    }

    void recordings_data()
    {
        QTest::addColumn<QString>("path");
        QTest::addColumn<QByteArray>("hash");
        QTest::addColumn<int>("total");
        QTest::addColumn<int>("firstLine");
        QTest::addColumn<int>("lastLine");
        QTest::addColumn<QString>("firstFrame");
        QTest::addColumn<QString>("lastFrame");
        QTest::addColumn<qint64>("ns");
        QTest::addColumn<unsigned>("inside");
        QTest::newRow("synthetic") << QDir::current().absoluteFilePath("traffic-gaps/recorder.candump")
            << QByteArray("17e0d5ec2a331a215e80d463254ef3b936e7bbb6b9d94ac8249a54b9bec82b73")
            << 28 << 12 << 13 << QStringLiteral("can0 · Line 12 · 0.051000000 s · Standard 0x456")
            << QStringLiteral("can0 · Line 13 · 0.070000000 s · Standard 0x123") << qint64{19000000} << 0U;
        QTest::newRow("toyota") << qEnvironmentVariable("ADW_INTERVAL_TOYOTA_LOG")
            << QByteArray("b3fe6c4196b99eedb168789261dd619336b7e6fcdd9e696e083baaffa0fd5a63")
            << 53802 << 42415 << 42416 << QStringLiteral("can0 · Line 42415 · 12412.716599794 s · Standard 0x320")
            << QStringLiteral("can0 · Line 42416 · 12412.738976461 s · Standard 0x260") << qint64{22376667} << 0U;
        QTest::newRow("kenworth") << qEnvironmentVariable("ADW_INTERVAL_KENWORTH_LOG")
            << QByteArray("24bced2894eed27741140ea8312b23dafbbc624a4ea2c9b47f4c331c30cda991")
            << 169860 << 5665 << 27375 << QStringLiteral("can1 · Line 5665 · 1594703740.222387000 s · Extended 0x0C000003")
            << QStringLiteral("can1 · Line 27375 · 1594703772.948176000 s · Extended 0x0C000003") << qint64{32725789000} << 21709U;
    }

    void recordings()
    {
        QFETCH(QString, path);
        QFETCH(QByteArray, hash);
        QFETCH(int, total);
        QFETCH(int, firstLine);
        QFETCH(int, lastLine);
        QFETCH(QString, firstFrame);
        QFETCH(QString, lastFrame);
        QFETCH(qint64, ns);
        QFETCH(unsigned, inside);
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCryptographicHash sha(QCryptographicHash::Sha256);
        QVERIFY(sha.addData(&file));
        QCOMPARE(sha.result().toHex(), hash);
        file.close();
        MainWindow window;
        window.show();
        View view{window};
        QVERIFY(view.open(path, total));
        QVERIFY(view.selectLine(firstLine));
        view.markA.trigger();
        QVERIFY(view.selectLine(lastLine));
        view.measure(ns, inside);
        QCOMPARE(view.text("intervalStartFrame"), firstFrame);
        QCOMPARE(view.text("intervalEndFrame"), lastFrame);
        qInfo().noquote() << "sha256" << hash << view.text("intervalStartFrame") << view.text("intervalEndFrame")
                          << "ns" << view.text("intervalDurationNs") << "interior" << view.text("intervalInteriorCount");
        if (QByteArray(QTest::currentDataTag()) == "kenworth") {
            view.filterById("0C000003");
            QTRY_VERIFY(view.text("analysisStatus").startsWith("Matches ") &&
                        view.text("analysisStatus") != QStringLiteral("Matches %1 of %1 frames").arg(QLocale().toString(total)));
            QVERIFY(view.selectLine(lastLine));
            view.measure(ns, inside);
            QCOMPARE(view.text("intervalStartFrame"), firstFrame);
            QCOMPARE(view.text("intervalEndFrame"), lastFrame);
            qInfo().noquote() << "filtered" << view.text("analysisStatus") << "interior" << view.text("intervalInteriorCount");
        }
    }

    void millionFrames()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath("million.candump");
        std::ofstream stream(std::filesystem::path(path.toStdWString()), std::ios::binary);
        adw::test::write_synthetic_log(stream, 1000000);
        stream.close();
        QVERIFY(stream.good());
        MainWindow window;
        window.show();
        View view{window};
        QVERIFY(view.open(path, 1000000));
        QVERIFY(view.selectLine(1));
        view.markA.trigger();
        QVERIFY(view.selectLine(999999));
        QSignalSpy ready(&window, &MainWindow::observedIntervalReady);
        QElapsedTimer clock;
        clock.start();
        qint64 previous{}, maximumGap{};
        auto tick = [&] {
            const auto now = clock.nsecsElapsed();
            maximumGap = std::max(maximumGap, now - previous);
            previous = now;
        };
        QTimer heartbeat;
        heartbeat.setTimerType(Qt::PreciseTimer);
        connect(&heartbeat, &QTimer::timeout, &window, tick);
        heartbeat.start(5);
        view.markB.trigger();
        QVERIFY(QTest::qWaitFor([&] { return ready.size() == 1; }, 15000));
        tick();
        heartbeat.stop();
        view.checkResult(996998006, 499998);
        qInfo() << "frames=1000000 scan_to_publication_ms=" << clock.elapsed() << "max_gui_ms=" << maximumGap / 1e6;
        QVERIFY2(maximumGap <= 250000000, "GUI paused for more than 250 ms during interval measurement");
    }
};
} // namespace

QTEST_MAIN(DesktopIntervalTest)
#include "desktop_interval_test.moc"
