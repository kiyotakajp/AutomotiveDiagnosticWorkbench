#include "main_window.hpp"
#include "desktop_language.hpp"
#include "can_frame_table_model.hpp"
#include "native_test_window.hpp"
#include "synthetic_can_log.hpp"

#include <QAccessible>
#include <QAbstractItemModelTester>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QGlyphRun>
#include <QHeaderView>
#include <QImage>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QScopeGuard>
#include <QSettings>
#include <QUuid>
#include <QLineEdit>
#include <QLocale>
#include <QMouseEvent>
#include <QPersistentModelIndex>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStatusBar>
#include <QTabBar>
#include <QTableView>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextLayout>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <thread>
#include <vector>

#include <windows.h>
#include <psapi.h>

namespace {

constexpr int frames_per_page = 512;

struct ScopedLocale {
    explicit ScopedLocale(const QLocale& locale) { QLocale::setDefault(locale); }
    ~ScopedLocale() { QLocale::setDefault(previous); }
    const QLocale previous;
};

QColor rendered_pixel(QWidget& widget, const QPoint& position)
{
    const auto rendered = widget.grab();
    return rendered.toImage().pixelColor(position * rendered.devicePixelRatio());
}

QString next_page_with_shortcut(QWidget& window, QTableView& table,
    const adw::desktop::CanFrameTableModel& model, int expected)
{
    using namespace adw::test;
    if (!native_widget_has_focus(window, table)) {
        return QStringLiteral("Ctrl+PageDown precondition failed. %1").arg(native_focus_details(window, table));
    }
    const auto* next = window.findChild<QPushButton*>(QStringLiteral("nextFramePage"));
    if (!next) {
        return QStringLiteral("Missing next page button");
    }
    const QSignalSpy clicks(next, &QPushButton::clicked);
    QTest::keyClick(&table, Qt::Key_PageDown, Qt::ControlModifier);
    if (!QTest::qWaitFor([&] { return qt_window_active(window) && model.firstRow() == expected; }, 2000)) {
        return QStringLiteral("Ctrl+PageDown expected firstRow=%1, actual=%2, nextButtonClicks=%3. %4")
            .arg(expected).arg(model.firstRow()).arg(clicks.size()).arg(native_focus_details(window, table));
    }
    return {};
}

void query_uia(QWidget& window, const QString& operation, QByteArray& output)
{
    QProcess client;
    client.start(QCoreApplication::applicationDirPath() + QStringLiteral("/adw_windows_uia_probe.exe"),
                 {QString::number(window.winId()), operation});
    QTRY_VERIFY_WITH_TIMEOUT(client.state() == QProcess::NotRunning, 5000);
    const auto errors = client.readAllStandardError();
    QVERIFY2(client.error() != QProcess::FailedToStart && client.exitStatus() == QProcess::NormalExit
             && client.exitCode() == 0, errors.constData());
    output = client.readAllStandardOutput();
}

void click_menu_action(QMenu& menu, QAction& action)
{
    QTRY_VERIFY(menu.isVisible());
    QTest::mouseClick(&menu, Qt::LeftButton, {}, menu.actionGeometry(&action).center());
}

void open_menu(QMainWindow& window, QMenu& menu)
{
    SetActiveWindow(reinterpret_cast<HWND>(window.winId()));
    QTRY_COMPARE(QApplication::activeWindow(), &window);
    auto* bar = window.menuBar();
    QTest::mouseClick(bar, Qt::LeftButton, {}, bar->actionGeometry(menu.menuAction()).center());
    QTRY_VERIFY(menu.isVisible());
}

void choose_diagnostics_language(QMainWindow& window, const char* action)
{
    auto* languages = window.findChild<QMenu*>("languageMenu");
    auto* view = qobject_cast<QMenu*>(languages->parentWidget());
    open_menu(window, *view);
    view->setActiveAction(languages->menuAction());
    QTest::keyClick(view, Qt::Key_Right);
    click_menu_action(*languages, *window.findChild<QAction*>(action));
    QTRY_VERIFY(!languages->isVisible());
}

void open_diagnostic_input(QMainWindow& window, const QString& path)
{
    auto* action = window.findChild<QAction*>("openLogAction");
    auto* menu = qobject_cast<QMenu*>(action->parent());
    QVERIFY(menu);
    open_menu(window, *menu);
    bool chosen = false;
    QTimer picker;
    QObject::connect(&picker, &QTimer::timeout, [&] {
        if (auto* dialog = qobject_cast<QFileDialog*>(qApp->activeModalWidget())) {
            picker.stop();
            dialog->selectFile(path);
            chosen = true;
            static_cast<QDialog*>(dialog)->accept();
        }
    });
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, [] {
        if (auto* dialog = qobject_cast<QDialog*>(qApp->activeModalWidget())) dialog->reject();
    });
    picker.start(20);
    timeout.start(5000);
    click_menu_action(*menu, *action);
    QTRY_VERIFY(chosen);
    QTRY_COMPARE(QFileInfo(window.findChild<QLineEdit*>("loadedLogPath")->text()), QFileInfo(path));
}

// Identical adjacent records make a visually plausible but incorrect scroll position observable.
void verify_counter_viewport(QMainWindow& window, QPlainTextEdit& edit)
{
    auto* viewport = edit.viewport();
    const auto digitStart = [&] {
        const auto block = edit.document()->findBlockByNumber(126);
        return block.position() + block.text().indexOf(QStringLiteral("2147483648")) + 2;
    };
    const auto checkSelection = [&](bool reversed, bool visible) {
        const auto cursor = edit.textCursor();
        auto anchor = cursor;
        anchor.setPosition(cursor.anchor());
        const auto bounds = edit.cursorRect(anchor).united(edit.cursorRect(cursor));
        qInfo() << "counter selection" << cursor.blockNumber() + 1 << cursor.selectedText()
                << bounds << "viewport" << viewport->size() << "top line"
                << edit.cursorForPosition({1, 1}).blockNumber() + 1;
        QCOMPARE(cursor.blockNumber(), 126);
        QCOMPARE(cursor.selectedText(), QStringLiteral("47483"));
        QCOMPARE(cursor.anchor(), digitStart() + (reversed ? 5 : 0));
        QCOMPARE(cursor.position(), digitStart() + (reversed ? 0 : 5));
        QVERIFY(edit.hasFocus());
        if (visible) {
            QVERIFY(viewport->rect().contains(bounds));
            const auto hit = edit.cursorForPosition(bounds.center());
            QCOMPARE(hit.blockNumber(), 126);
            QVERIFY(hit.position() > cursor.selectionStart() && hit.position() < cursor.selectionEnd());
        } else {
            QVERIFY(!viewport->rect().intersects(bounds));
        }
    };
    QTest::keyClick(&edit, Qt::Key_End, Qt::ControlModifier);
    for (int i = 0; i < 600 && edit.textCursor().position() > digitStart(); ++i)
        QTest::keyClick(&edit, Qt::Key_Left);
    QCOMPARE(edit.textCursor().position(), digitStart());
    QTest::mouseClick(viewport, Qt::LeftButton, {}, edit.cursorRect().center());
    for (int i = 0; i < 5; ++i) QTest::keyClick(&edit, Qt::Key_Right, Qt::ShiftModifier);
    checkSelection(false, true);
    if (QTest::currentTestFailed()) return;
    choose_diagnostics_language(window, "languageRuAction");
    QTRY_VERIFY(edit.hasFocus());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    checkSelection(false, true);
    if (QTest::currentTestFailed()) return;

    // Leave the reverse selection in place and read a different physical record with the wheel.
    QTest::keyClick(&edit, Qt::Key_Right);
    for (int i = 0; i < 5; ++i) QTest::keyClick(&edit, Qt::Key_Left, Qt::ShiftModifier);
    const auto point = viewport->rect().center();
    for (int i = 0; i < 12; ++i) {
        QWheelEvent wheel(point, viewport->mapToGlobal(point), {}, {0, 120}, Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
        QApplication::sendEvent(viewport, &wheel);
    }
    const auto reading = edit.cursorForPosition({1, 1}).blockNumber();
    QVERIFY(reading > 0 && reading < 126);
    checkSelection(true, false);
    choose_diagnostics_language(window, "languageJaAction");
    QTRY_VERIFY(edit.hasFocus());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    QCOMPARE(edit.cursorForPosition({1, 1}).blockNumber(), reading);
    checkSelection(true, false);
}

QString expected_timestamp(unsigned index)
{
    return QStringLiteral("1700000000.%1").arg(index * adw::test::timestamp_step, 9, 10, QLatin1Char('0'));
}

bool write_log(const QString& path, const QByteArray& content, int blocks = 1)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        return false;
    }
    for (int i = 0; i < blocks; ++i) {
        if (file.write(content) != content.size()) {
            return false;
        }
    }
    return file.flush();
}

QByteArray read_log(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

bool same_files(const QString& first, const QString& second)
{
    QFile lhs(first);
    QFile rhs(second);
    if (!lhs.open(QIODevice::ReadOnly) || !rhs.open(QIODevice::ReadOnly) || lhs.size() != rhs.size()) {
        return false;
    }
    while (!lhs.atEnd()) {
        const auto block = lhs.read(64 * 1024);
        if (block.isEmpty() || block != rhs.read(block.size())) {
            return false;
        }
    }
    return rhs.atEnd() && lhs.error() == QFile::NoError && rhs.error() == QFile::NoError;
}

void choose_export_path(adw::desktop::MainWindow& window, QAction& action, const QString& destination)
{
    bool selected{};
    QTimer chooser;
    QObject::connect(&chooser, &QTimer::timeout, &window, [&] {
        if (auto* dialog = qobject_cast<QFileDialog*>(qApp->activeModalWidget())) {
            chooser.stop();
            if (dialog->acceptMode() == QFileDialog::AcceptSave) {
                dialog->selectFile(destination);
                selected = true;
                static_cast<QDialog*>(dialog)->accept();
            } else {
                dialog->reject();
            }
        }
    });
    QTimer watchdog;
    watchdog.setSingleShot(true);
    QObject::connect(&watchdog, &QTimer::timeout, &window, [] {
        if (auto* dialog = qobject_cast<QFileDialog*>(qApp->activeModalWidget())) {
            dialog->reject();
        }
    });
    chooser.start(10);
    watchdog.start(3000);
    action.trigger();
    QVERIFY(selected);
}

struct NativeSaveDialog {
    HWND owner;
    DWORD pid;
    HWND dialog{};
    bool export_title{};

    static BOOL CALLBACK find(HWND window, LPARAM param)
    {
        auto& self = *reinterpret_cast<NativeSaveDialog*>(param);
        DWORD process{};
        GetWindowThreadProcessId(window, &process);
        if (process != self.pid || !IsWindowVisible(window) || GetWindow(window, GW_OWNER) != self.owner) {
            return TRUE;
        }
        wchar_t title[256]{};
        wchar_t type[32]{};
        GetWindowTextW(window, title, static_cast<int>(std::size(title)));
        GetClassNameW(window, type, static_cast<int>(std::size(type)));
        if (std::wstring_view(type) == L"#32770") {
            self.dialog = window;
            self.export_title = std::wstring_view(title).starts_with(L"Export ");
            return FALSE;
        }
        return TRUE;
    }
};

bool write_synthetic_log(const QString& path, unsigned frames)
{
    std::ofstream output(std::filesystem::path(path.toStdWString()), std::ios::binary);
    adw::test::write_synthetic_log(output, frames);
    output.close();
    return output.good();
}

bool write_unique_id_log(const QString& path, unsigned frames)
{
    std::ofstream output(std::filesystem::path(path.toStdWString()), std::ios::binary);
    for (unsigned row = 0; row < frames; ++row) {
        char line[64];
        const auto length = std::snprintf(line, sizeof(line), "(1700000000.%09u) can0 %08X#AABB\n", row * 997, row);
        output.write(line, length);
    }
    output.close();
    return output.good();
}

bool write_statistics_log(const QString& path, int groups)
{
    QByteArray contents;
    for (int group = 0; group < groups; ++group) {
        const auto id = QByteArray::number(group + 0x10000, 16).rightJustified(8, '0');
        contents += "(1.000000000) can0 " + id + "#AABB\n";
        if (group % 2 != 0) {
            contents += "(1.000000001) can0 " + id + "#AABB\n";
        }
    }
    return write_log(path, contents);
}

void verify_frame_position(const adw::desktop::CanFrameTableModel& model, int row, int global_index)
{
    const auto index = model.index(row, 0);
    QVERIFY(index.isValid());
    QCOMPARE(index.data().toString(), expected_timestamp(static_cast<unsigned>(global_index)));
    QCOMPARE(index.data(Qt::ToolTipRole).toString(), QStringLiteral("Source line %1").arg(global_index + 1));
}

void verify_native_page(QWidget& window, int first, int rows)
{
    QByteArray output;
    query_uia(window, QStringLiteral("inspect"), output);
    QVERIFY2(output.contains("rows=" + QByteArray::number(rows) + " columns=6"), output.constData());
    QVERIFY2(output.contains("last=ok"), output.constData());
    const auto expected = "first=" + expected_timestamp(static_cast<unsigned>(first)).toLatin1()
        + " end=" + expected_timestamp(static_cast<unsigned>(first + rows - 1)).toLatin1();
    output.replace("\r\n", "\n");
    QVERIFY2(output.split('\n').contains(expected), output.constData());
    QVERIFY(QAccessible::isActive());
}

bool sample_process_memory(PROCESS_MEMORY_COUNTERS_EX& memory)
{
    return GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
                                sizeof(memory));
}

class DesktopMonitorTest final : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void captureEvidence_data()
    {
        QTest::addColumn<QByteArray>("beforeSecond");
        QTest::addColumn<QByteArray>("beforeThird");
        QTest::addColumn<QList<int>>("sourceLines");
        QTest::addColumn<int>("malformed");
        QTest::addColumn<int>("notices");
        QTest::addColumn<QStringList>("expectedDetails");
        const QList<int> withNotes{1, 3, 5, 6};
        const QByteArray initial = "DROPCOUNT: dropped 4 CAN frames on 'can0' socket (total drops 4)\n";
        const QString first = QStringLiteral("Line 2 · DROPCOUNT · Socket can0 · Reported increment +4 · Total 4");
        const QString badTimestamp = QStringLiteral(" · Malformed · Expected a timestamp in (seconds.fraction) with 6 or 9 fractional digits");
        QTest::newRow("frames-only") << QByteArray{} << QByteArray{} << QList<int>{1, 2, 3, 4}
            << 0 << 0 << QStringList{"No rejected lines."};
        QTest::newRow("ordinary-notes") << QByteArray("LOGGER: checkpoint A\n")
            << QByteArray("LOGGER: checkpoint B\n") << withNotes << 2 << 0
            << QStringList{"Line 2" + badTimestamp, "Line 4" + badTimestamp};
        QTest::newRow("one-reported-drop") << initial
            << QByteArray("DROPCOUNT: dropped 1 CAN frame on 'can0' socket (total drops 5)\n") << withNotes << 0 << 2
            << QStringList{first, "Line 4 · DROPCOUNT · Socket can0 · Reported increment +1 · Total 5"};
        QTest::newRow("seven-reported-drops") << initial
            << QByteArray("DROPCOUNT: dropped 7 CAN frames on 'can0' socket (total drops 11)\n") << withNotes << 0 << 2
            << QStringList{first, "Line 4 · DROPCOUNT · Socket can0 · Reported increment +7 · Total 11"};
        QTest::newRow("s31-counter-values-on-synthetic-frames")
            << QByteArray("DROPCOUNT: dropped 1740 CAN frames on 'can0' socket (total drops 251533)\n")
            << QByteArray("DROPCOUNT: dropped 1 CAN frame on 'can0' socket (total drops 251534)\n") << withNotes << 0 << 2
            << QStringList{"Line 2 · DROPCOUNT · Socket can0 · Reported increment +1740 · Total 251533",
                           "Line 4 · DROPCOUNT · Socket can0 · Reported increment +1 · Total 251534"};
        QTest::newRow("damaged-and-signed")
            << QByteArray("DROPCOUNT: dropped 1 CAN frames on 'can0' socket (total drops 5)\n")
            << QByteArray("DROPCOUNT: dropped -1 CAN frames on 'bus%3&x'y' socket (total drops -2147483648)\n") << withNotes << 1 << 1
            << QStringList{"Line 2 · Malformed · Invalid candump DROPCOUNT notice",
                           "Line 4 · DROPCOUNT · Socket bus%3&x'y · Reported increment +4294967295 (printed -1) · Total 2147483648 (printed -2147483648)"};
        QByteArray many;
        QStringList retained;
        for (int i = 1; i <= 129; ++i) {
            many += "DROPCOUNT: dropped 1 CAN frame on 'can1' socket (total drops " + QByteArray::number(i) + ")\n";
            if (i <= 128) retained << QStringLiteral("Line %1 · DROPCOUNT · Socket can1 · Reported increment +1 · Total %2")
                .arg(i + 1).arg(i);
        }
        retained << "Showing 128 of 130 diagnostic entries.";
        QTest::newRow("shared-diagnostic-limit") << many << QByteArray("DROPCOUNT: broken\n")
            << QList<int>{1,131,133,134} << 1 << 129 << retained;
    }

    void captureEvidence()
    {
        QFETCH(QByteArray, beforeSecond);
        QFETCH(QByteArray, beforeThird);
        QFETCH(QList<int>, sourceLines);
        QFETCH(int, malformed);
        QFETCH(int, notices);
        QFETCH(QStringList, expectedDetails);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("synthetic.candump"));
        const QByteArray contents = "(0.000000) can0 123#A1\n" + beforeSecond
            + "(0.010000) can0 456#B2\n" + beforeThird
            + "(0.030000) can0 123#C3\n(0.040000) can0 456#D4\n";
        QVERIFY(write_log(log, contents));

        adw::desktop::MainWindow window;
        window.show();
        auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        auto* summary = window.findChild<QLabel*>(QStringLiteral("diagnosticsSummary"));
        auto* details = window.findChild<QPlainTextEdit*>(QStringLiteral("diagnosticsDetails"));
        auto* loadedPath = window.findChild<QLineEdit*>(QStringLiteral("loadedLogPath"));
        QVERIFY(table && summary && details && loadedPath);
        QVERIFY(window.openLog(log));
        auto* model = table->model();
        QTRY_COMPARE(model->rowCount(), 4);
        QCOMPARE(read_log(loadedPath->text()), contents);
        QCOMPARE(model->columnCount(), 6);
        const QStringList timestamps{"0.000000000", "0.010000000", "0.030000000", "0.040000000"};
        const QStringList identifiers{"123", "456", "123", "456"};
        const QStringList payloads{"A1", "B2", "C3", "D4"};
        for (int row = 0; row < 4; ++row) {
            const QStringList expected{timestamps[row], "can0", identifiers[row], "Standard", "1", payloads[row]};
            for (int col = 0; col < expected.size(); ++col)
                QCOMPARE(model->index(row, col).data().toString(), expected[col]);
            QCOMPARE(model->index(row, 0).data(Qt::ToolTipRole).toString(),
                     QStringLiteral("Source line %1").arg(sourceLines[row]));
        }
        const auto suffix = notices ? QStringLiteral(" · DROPCOUNT notices: %1").arg(notices) : QString{};
        QCOMPARE(summary->text(), QStringLiteral("%1 lines · 4 accepted · %2 malformed · 0 unsupported · DROPCOUNT notices: %3")
            .arg(sourceLines.last()).arg(malformed).arg(notices));
        QCOMPARE(details->toPlainText().split(QLatin1Char('\n')), expectedDetails);
        auto* counts = window.findChild<QLabel*>(QStringLiteral("importCounts"));
        QVERIFY(counts);
        QCOMPARE(counts->text(), QStringLiteral("4 accepted     %1 malformed     0 unsupported").arg(malformed) + suffix);
        qInfo().noquote() << summary->text() << details->toPlainText();
    }

    void diagnosticReading_data()
    {
        QTest::addColumn<QString>("theme");
        QTest::newRow("graphite") << QStringLiteral("graphiteAppearance");
        QTest::newRow("light") << QStringLiteral("lightAppearance");
    }

    void diagnosticReading()
    {
        QFETCH(QString, theme);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        auto& language = adw::desktop::DesktopLanguage::instance();
        const auto priorLanguage = language.currentLanguage();
        const auto organization = qApp->organizationName();
        qApp->setOrganizationName(QStringLiteral("ADW-test-") + QUuid::createUuid().toString());
        const auto restore = qScopeGuard([&] {
            QSettings{}.clear();
            language.initialize({priorLanguage});
            qApp->setOrganizationName(organization);
        });
        language.initialize({QStringLiteral("en")});
        const QByteArray frame("(1.000000) can0 123#01\n");
        const auto bench = qEnvironmentVariable("ADW_TEST_CAPTURE_DIRECTORY");
        auto mixed = temp.filePath("mixed.log");
        auto control = temp.filePath("frames.candump");
        if (bench.isEmpty()) {
            QVERIFY(write_log(mixed, frame + "DROPCOUNT: dropped 1740 CAN frames on 'can0' socket (total drops 251533)\n"
                + frame + "DROPCOUNT: dropped 1 CAN frame on 'can0' socket (total drops 251534)\n" + frame + frame));
            QVERIFY(write_log(control, frame.repeated(4)));
        } else {
            mixed = QDir(bench).filePath("frames-and-notices.log");
            control = QDir(bench).filePath("frames.candump");
            QVERIFY(QFileInfo::exists(mixed) && QFileInfo::exists(control));
        }
        adw::desktop::MainWindow window;
        window.show();
        window.findChild<QAction*>(theme)->trigger();
        open_diagnostic_input(window, mixed);
        auto* model = window.findChild<QTableView*>("frameTable")->model();
        QTRY_COMPARE(model->rowCount(), 4);
        QStringList frameData;
        for (int row = 0; row < 4; ++row) {
            QCOMPARE(model->index(row, 0).data(Qt::ToolTipRole).toString(),
                     QStringLiteral("Source line %1").arg(QList<int>({1, 3, 5, 6})[row]));
            for (int col : {0, 1, 2, 4, 5}) frameData << model->index(row, col).data().toString();
        }
        auto* action = window.findChild<QAction*>("showImportDiagnosticsAction");
        auto* menu = qobject_cast<QMenu*>(action->parent());
        open_menu(window, *menu);
        click_menu_action(*menu, *action);
        auto* dialog = window.findChild<QDialog*>("importDiagnosticsDialog");
        auto* details = dialog->findChild<QPlainTextEdit*>("diagnosticsDetails");
        auto* summary = dialog->findChild<QLabel*>("diagnosticsSummary");
        auto* hint = dialog->findChild<QLabel*>("diagnosticsHint");
        dialog->resize(360, 260);
        QTRY_VERIFY(details->hasFocus());
        QTest::keyClick(details, Qt::Key_End, Qt::ControlModifier);
        QTest::keyClick(details, Qt::Key_Left, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(details->textCursor().selectedText(), QStringLiteral("251534"));
        QByteArray firstExport;
        for (const char* which : {"languageEnAction", "languageRuAction", "languageJaAction"}) {
            choose_diagnostics_language(window, which);
            QTRY_VERIFY(details->hasFocus());
            QCOMPARE(details->textCursor().selectedText(), QStringLiteral("251534"));
            QCOMPARE(details->textCursor().blockNumber(), 1);
            const auto code = language.currentLanguage();
            const QString expectedSummary = code == "en" ? QStringLiteral("6 lines · 4 accepted · 0 malformed · 0 unsupported · DROPCOUNT notices: 2")
                : code == "ru" ? QStringLiteral("Строк: 6 · Принято кадров: 4 · Повреждено: 0 · Не поддержано: 0 · Уведомлений DROPCOUNT: 2")
                               : QStringLiteral("行数: 6 · 受理フレーム: 4 · 形式不正: 0 · 未対応: 0 · DROPCOUNT通知: 2");
            QCOMPARE(summary->text(), expectedSummary);
            QCOMPARE(dialog->size(), QSize(360, 260));
            QVERIFY(summary->height() >= summary->heightForWidth(summary->width()));
            QVERIFY(hint->isVisible() && hint->height() >= hint->heightForWidth(hint->width()));
            QByteArray reader;
            query_uia(*dialog, "name=" + summary->text(), reader);
            QVERIFY2(QString::fromUtf8(reader).contains(summary->text()), reader.constData());
            query_uia(*dialog, "value=" + details->accessibleName(), reader);
            const auto read = QString::fromUtf8(reader).replace("\r\n", "\n").trimmed();
            QCOMPARE(read, details->toPlainText());
            const auto rows = read.split('\n');
            QCOMPARE(rows.size(), 2);
            QVERIFY(rows[0].contains("2 · DROPCOUNT") && rows[0].contains("can0") && rows[0].contains("+1740") && rows[0].endsWith("251533"));
            QVERIFY(rows[1].contains("4 · DROPCOUNT") && rows[1].contains("can0") && rows[1].contains("+1") && rows[1].endsWith("251534"));
            qInfo().noquote() << mixed << theme << which << dialog->devicePixelRatioF() << summary->text() << read;
            const auto folder = qEnvironmentVariable("ADW_TEST_SCREENSHOTS");
            if (!folder.isEmpty()) QVERIFY(dialog->grab().save(QDir(folder).filePath(theme + which + ".png")));
            QTest::keyClick(details, Qt::Key_Backtab);
            QTRY_VERIFY(hint->hasFocus());
            QTest::keyClick(hint, Qt::Key_Tab);
            QTRY_VERIFY(details->hasFocus());
            const auto output = temp.filePath(QString::fromLatin1(which) + ".candump");
            QVERIFY(window.exportLog(output, adw::desktop::ExportScope::full_log));
            QTRY_VERIFY(window.findChild<QPushButton*>("cancelExport")->isHidden());
            const auto bytes = read_log(output);
            QVERIFY(!bytes.isEmpty());
            if (firstExport.isEmpty()) firstExport = bytes;
            QCOMPARE(bytes, firstExport);
        }
        const auto signedPath = temp.filePath("signed.log");
        QVERIFY(write_log(signedPath, frame + "DROPCOUNT: dropped -1 CAN frames on 'can0' socket (total drops -2147483648)\n"));
        open_diagnostic_input(window, signedPath);
        for (const auto& token : {QStringLiteral("2147483648"), QStringLiteral("-2147483648")}) {
            const auto cursor = details->document()->find(token);
            QVERIFY(!cursor.isNull());
            details->setTextCursor(cursor);
            for (const char* which : {"languageEnAction", "languageJaAction"}) {
                QVERIFY(adw::test::prepare_native_focus(*dialog, *details));
                choose_diagnostics_language(window, which);
                QCOMPARE(details->textCursor().selectedText(), token);
                QCOMPARE(details->textCursor().selectionStart(), details->toPlainText().indexOf(token));
            }
        }
        const auto repeated = temp.filePath("signed-counters.log");
        QVERIFY(write_log(repeated, "DROPCOUNT: dropped -1 CAN frames on 'can0' socket (total drops -2147483648)\n", 132));
        open_diagnostic_input(window, repeated);
        QTRY_COMPARE(details->blockCount(), 129);
        QVERIFY(adw::test::prepare_native_focus(*dialog, *details));
        verify_counter_viewport(window, *details);
        if (QTest::currentTestFailed()) return;
        // The selection and the scrolled-to entry are independent reading anchors.
        const auto many = temp.filePath("many.log");
        QVERIFY(write_log(many, QByteArray("DROPCOUNT: dropped 1 CAN frame on 'can0' socket (total drops 1)\n"), 132));
        open_diagnostic_input(window, many);
        QTRY_COMPARE(details->blockCount(), 129);
        QVERIFY(!details->textCursor().hasSelection());
        QTest::keyClick(details, Qt::Key_End, Qt::ControlModifier);
        auto* bar = details->verticalScrollBar();
        bar->setValue(bar->maximum() / 2);
        const int top = details->cursorForPosition({0, 0}).blockNumber();
        QVERIFY(top > 0 && top < 127);
        QVERIFY(adw::test::prepare_native_focus(*dialog, *details));
        choose_diagnostics_language(window, "languageEnAction");
        QTRY_COMPARE(details->cursorForPosition({0, 0}).blockNumber(), top);
        QCOMPARE(details->textCursor().blockNumber(), 128);
        QVERIFY(details->toPlainText().endsWith("Showing 128 of 132 diagnostic entries."));
        QTest::keyClick(details, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->isVisible());
        open_diagnostic_input(window, control);
        QTRY_COMPARE(model->rowCount(), 4);
        QStringList controlData;
        for (int row = 0; row < 4; ++row)
            for (int col : {0, 1, 2, 4, 5}) controlData << model->index(row, col).data().toString();
        QCOMPARE(controlData, frameData);
        QCOMPARE(details->toPlainText(), QStringLiteral("No rejected lines."));
        QVERIFY(!hint->isVisible());
        QCOMPARE(summary->text(), QStringLiteral("4 lines · 4 accepted · 0 malformed · 0 unsupported · DROPCOUNT notices: 0"));
        const auto rejected = QFINDTESTDATA("../samples/rejected-synthetic.candump");
        open_diagnostic_input(window, rejected);
        QTRY_COMPARE(model->rowCount(), 1);
        QCOMPARE(summary->text(), QStringLiteral("8 lines · 1 accepted · 4 malformed · 3 unsupported · DROPCOUNT notices: 0"));
        qInfo().noquote() << summary->text() << details->toPlainText();
        const auto empty = temp.filePath("empty.log");
        QVERIFY(write_log(empty, {}));
        open_diagnostic_input(window, empty);
        QTRY_COMPARE(model->rowCount(), 0);
        QCOMPARE(summary->text(), QStringLiteral("0 lines · 0 accepted · 0 malformed · 0 unsupported · DROPCOUNT notices: 0"));
    }

    void openFromMenuAndKeepPriorData()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("ログ_проверка.candump"));
        QVERIFY(write_log(log, "(1700000000.123456789) can0 123#01AbFF\r\n"
                              "malformed\n(0.000000) can0 123#R\n"
                              "(1700000000.123456) can1 00000123#"));

        adw::desktop::MainWindow window;
        window.show();
        auto* open = window.findChild<QAction*>(QStringLiteral("openLogAction"));
        auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        auto* details = window.findChild<QPlainTextEdit*>(QStringLiteral("diagnosticsDetails"));
        auto* path = window.findChild<QLineEdit*>(QStringLiteral("loadedLogPath"));
        auto* cancel = window.findChild<QPushButton*>(QStringLiteral("cancelImportButton"));
        auto* progress = window.findChild<QProgressBar*>(QStringLiteral("importProgress"));
        QVERIFY(open && table && details && path && cancel && progress);
        QAbstractItemModelTester model_checks(table->model(), QAbstractItemModelTester::FailureReportingMode::QtTest);

        bool selected{};
        QTimer chooser;
        connect(&chooser, &QTimer::timeout, &window, [&] {
            if (auto* dialog = qobject_cast<QFileDialog*>(qApp->activeModalWidget())) {
                chooser.stop();
                dialog->selectFile(log);
                selected = true;
                static_cast<QDialog*>(dialog)->accept();
            }
        });
        QTimer safety;
        safety.setSingleShot(true);
        connect(&safety, &QTimer::timeout, &window, [] {
            if (auto* dialog = qobject_cast<QDialog*>(qApp->activeModalWidget())) {
                dialog->reject();
            }
        });
        chooser.start(10);
        safety.start(2000);
        open->trigger();
        chooser.stop();
        safety.stop();
        QVERIFY(selected);
        QVERIFY(progress->isVisible());
        QVERIFY(!open->isEnabled());
        QVERIFY(!window.openLog(log));

        QTRY_COMPARE(table->model()->rowCount(), 2);
        QCOMPARE(table->model()->columnCount(), 6);
        QCOMPARE(progress->value(), 100);
        QCOMPARE(path->text(), QDir::toNativeSeparators(log));
        const auto cell = [table](int row, int column, int role = Qt::DisplayRole) {
            auto* model = table->model();
            return model->data(model->index(row, column), role);
        };
        QCOMPARE(cell(0, 0).toString(), QStringLiteral("1700000000.123456789"));
        QCOMPARE(cell(0, 1).toString(), QStringLiteral("can0"));
        QCOMPARE(cell(0, 2).toString(), QStringLiteral("123"));
        QCOMPARE(cell(0, 3).toString(), QStringLiteral("Standard"));
        QCOMPARE(cell(0, 4).toInt(), 3);
        QCOMPARE(cell(0, 5).toString(), QStringLiteral("01 AB FF"));
        QCOMPARE(cell(1, 0).toString(), QStringLiteral("1700000000.123456000"));
        QCOMPARE(cell(1, 1).toString(), QStringLiteral("can1"));
        QCOMPARE(cell(1, 2).toString(), QStringLiteral("00000123"));
        QCOMPARE(cell(1, 3).toString(), QStringLiteral("Extended"));
        QCOMPARE(cell(1, 4).toInt(), 0);
        QCOMPARE(cell(1, 5).toString(), QString{});
        QCOMPARE(cell(1, 2, Qt::ToolTipRole).toString(), QStringLiteral("Source line 4"));
        QVERIFY(details->toPlainText().contains(QStringLiteral("Line 2 · Malformed")));
        QVERIFY(details->toPlainText().contains(QStringLiteral("Line 3 · Unsupported")));

        QVERIFY(window.openLog(dir.filePath(QStringLiteral("missing.candump"))));
        QTRY_VERIFY(open->isEnabled());
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("not found")));
        QCOMPARE(table->model()->rowCount(), 2);
        QCOMPARE(path->text(), QDir::toNativeSeparators(log));

        const auto replacement = dir.filePath(QStringLiteral("replacement.candump"));
        QVERIFY(write_log(replacement, "(0.000000) vcan9 789#A0\n"));
        QVERIFY(window.openLog(replacement));
        QTest::mouseClick(cancel, Qt::LeftButton);
        QTRY_VERIFY(open->isEnabled());
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("Import cancelled")));
        QCOMPARE(table->model()->rowCount(), 2);
        QCOMPARE(path->text(), QDir::toNativeSeparators(log));

        QVERIFY(window.openLog(replacement));
        QTRY_COMPARE(table->model()->rowCount(), 1);
        QCOMPARE(cell(0, 2).toString(), QStringLiteral("789"));
        QCOMPARE(path->text(), QDir::toNativeSeparators(replacement));
        QCOMPARE(details->toPlainText(), QStringLiteral("No rejected lines."));
    }

    void paginationBoundaries_data()
    {
        QTest::addColumn<int>("frames");
        QTest::addColumn<int>("pages");
        QTest::addColumn<int>("last_page_rows");
        QTest::newRow("empty") << 0 << 0 << 0;
        QTest::newRow("one") << 1 << 1 << 1;
        QTest::newRow("511") << 511 << 1 << 511;
        QTest::newRow("512") << 512 << 1 << 512;
        QTest::newRow("513") << 513 << 2 << 1;
        QTest::newRow("1024") << 1024 << 2 << 512;
        QTest::newRow("1025") << 1025 << 3 << 1;
    }

    void paginationBoundaries()
    {
        QFETCH(int, frames);
        QFETCH(int, pages);
        QFETCH(int, last_page_rows);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("synthetic-pagination.candump"));
        QVERIFY(write_synthetic_log(log, static_cast<unsigned>(frames)));
        adw::desktop::MainWindow window;
        window.show();
        auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        auto* page = window.findChild<QSpinBox*>(QStringLiteral("framePage"));
        auto* previous = window.findChild<QPushButton*>(QStringLiteral("previousFramePage"));
        auto* next = window.findChild<QPushButton*>(QStringLiteral("nextFramePage"));
        auto* range = window.findChild<QLabel*>(QStringLiteral("frameRange"));
        auto* open = window.findChild<QAction*>(QStringLiteral("openLogAction"));
        QVERIFY(table && page && previous && next && range && open);
        auto* model = dynamic_cast<adw::desktop::CanFrameTableModel*>(table->model());
        QVERIFY(model);
        if (frames == 0) {
            const auto prior_log = dir.filePath(QStringLiteral("synthetic-prior.candump"));
            QVERIFY(write_synthetic_log(prior_log, frames_per_page + 1));
            QVERIFY(window.openLog(prior_log));
            QTRY_VERIFY(open->isEnabled());
            QCOMPARE(model->pageCount(), 2);
            next->click();
            QCOMPARE(model->page(), 1);
        }
        QVERIFY(window.openLog(log));
        QVERIFY(!open->isEnabled());
        QTRY_VERIFY(open->isEnabled());
        QCOMPARE(model->frameCount(), frames);
        QCOMPARE(model->pageCount(), pages);
        QCOMPARE(model->columnCount(), 6);
        QCOMPARE(page->minimum(), 1);
        QCOMPARE(page->maximum(), std::max(1, pages));
        QCOMPARE(page->isEnabled(), pages > 1);
        QCOMPARE(model->page(), 0);
        QCOMPARE(page->value(), 1);
        if (frames == 0) {
            QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("Import complete")));
            QCOMPARE(model->firstRow(), 0);
            QCOMPARE(model->rowCount(), 0);
            QVERIFY(!model->index(0, 0).isValid());
            QCOMPARE(range->text(), QStringLiteral("No frames to display"));
            next->click();
            previous->click();
            QVERIFY(!next->isEnabled() && !previous->isEnabled());
            QCOMPARE(model->page(), 0);
            QCOMPARE(model->rowCount(), 0);
            return;
        }

        const QLocale locale;
        int global_index = 0;
        for (int current_page = 0; current_page < pages; ++current_page) {
            const int rows = current_page == pages - 1 ? last_page_rows : frames_per_page;
            QCOMPARE(model->page(), current_page);
            QCOMPARE(page->value(), current_page + 1);
            QCOMPARE(model->firstRow(), global_index);
            QCOMPARE(model->rowCount(), rows);
            QCOMPARE(previous->isEnabled(), current_page > 0);
            QCOMPARE(next->isEnabled(), current_page + 1 < pages);
            QCOMPARE(range->text(), QStringLiteral("Frames %1–%2 of %3 · Page %4 of %5")
                .arg(locale.toString(global_index + 1), locale.toString(global_index + rows),
                     locale.toString(frames), locale.toString(current_page + 1), locale.toString(pages)));
            for (int row = 0; row < rows; ++row, ++global_index) {
                verify_frame_position(*model, row, global_index);
                if (QTest::currentTestFailed()) {
                    return;
                }
                const auto fixture_index = static_cast<unsigned>(global_index);
                const bool extended = fixture_index % 2 != 0;
                const auto id = QString::number(adw::test::id_at(fixture_index), 16)
                    .toUpper().rightJustified(extended ? 8 : 3, QLatin1Char('0'));
                const auto hex = QByteArray::number(adw::test::payload_at(fixture_index), 16).rightJustified(16, '0');
                QCOMPARE(model->index(row, 1).data().toString(), extended ? QStringLiteral("can1") : QStringLiteral("can0"));
                QCOMPARE(model->index(row, 2).data().toString(), id);
                QCOMPARE(model->index(row, 3).data().toString(), extended ? QStringLiteral("Extended") : QStringLiteral("Standard"));
                QCOMPARE(model->index(row, 4).data().toInt(), 8);
                QCOMPARE(model->index(row, 5).data().toByteArray(), QByteArray::fromHex(hex).toHex(' ').toUpper());
            }
            QVERIFY(!model->index(rows, 0).isValid());
            next->click();
        }
        QCOMPARE(global_index, frames);
        QCOMPARE(model->page(), pages - 1);
        QCOMPARE(model->rowCount(), last_page_rows);
        model->setPage(pages);
        QCOMPARE(model->page(), pages - 1);
        for (int current_page = pages - 2; current_page >= 0; --current_page) {
            previous->click();
            QCOMPARE(page->value(), current_page + 1);
            QCOMPARE(model->page(), current_page);
            QCOMPARE(model->firstRow(), current_page * frames_per_page);
            verify_frame_position(*model, 0, current_page * frames_per_page);
        }
        previous->click();
        model->setPage(-1);
        QCOMPARE(model->page(), 0);
        QVERIFY(!previous->isEnabled());
        page->setValue(pages);
        QCOMPARE(model->page(), pages - 1);
        verify_frame_position(*model, last_page_rows - 1, frames - 1);
    }

    void paginationAccessibility()
    {
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("windows"));
        constexpr int frames = 3 * frames_per_page;
        constexpr int warmup_rounds = 4;
        constexpr int measured_rounds = 16;
        constexpr int route[] = {1, 2, 1, 0};
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("synthetic-accessibility.candump"));
        QVERIFY(write_synthetic_log(log, frames));
        adw::desktop::MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        auto* page = window.findChild<QSpinBox*>(QStringLiteral("framePage"));
        auto* open = window.findChild<QAction*>(QStringLiteral("openLogAction"));
        QVERIFY(table && page && open);
        auto* model = dynamic_cast<adw::desktop::CanFrameTableModel*>(table->model());
        QVERIFY(model);
        QVERIFY(window.openLog(log));
        QTRY_VERIFY(open->isEnabled());
        QCOMPARE(model->frameCount(), frames);
        QCOMPARE(model->pageCount(), 3);
        verify_native_page(window, 0, frames_per_page);
        QVERIFY(QAccessible::isActive());

        PROCESS_MEMORY_COUNTERS_EX baseline{};
        SIZE_T max_private{};
        SIZE_T max_working_set{};
        std::vector<QAccessible::Id> ids;
        ids.reserve(frames_per_page * 6);
        int transitions = 0;
        for (int round = 0; round < warmup_rounds + measured_rounds; ++round) {
            for (const int destination : route) {
                const QPersistentModelIndex first(model->index(0, 0));
                const QPersistentModelIndex middle(model->index(frames_per_page / 2, 0));
                const QPersistentModelIndex last(model->index(frames_per_page - 1, 5));
                QVERIFY(first.isValid() && middle.isValid() && last.isValid());
                auto* accessible = QAccessible::queryAccessibleInterface(table);
                QVERIFY(accessible);
                auto* grid = accessible->tableInterface();
                QVERIFY(grid);
                QCOMPARE(grid->rowCount(), frames_per_page);
                QCOMPARE(grid->columnCount(), 6);
                ids.clear();
                for (int row = 0; row < frames_per_page; ++row) {
                    for (int column = 0; column < 6; ++column) {
                        auto* cell = grid->cellAt(row, column);
                        QVERIFY(cell && cell->isValid());
                        const auto id = QAccessible::uniqueId(cell);
                        QCOMPARE(QAccessible::accessibleInterface(id), cell);
                        ids.push_back(id);
                    }
                }

                page->setValue(destination + 1);
                ++transitions;
                // Check the cache before the next page can allocate its own cells.
                const auto stale = std::count_if(ids.begin(), ids.end(), [](QAccessible::Id id) {
                    return QAccessible::accessibleInterface(id) != nullptr;
                });
                QVERIFY2(stale == 0, qPrintable(QStringLiteral("%1 accessible cells survived transition %2")
                    .arg(stale).arg(transitions)));
                QVERIFY(!first.isValid() && !middle.isValid() && !last.isValid());
                QCOMPARE(model->page(), destination);
                QCOMPARE(page->value(), destination + 1);
                QCOMPARE(model->rowCount(), frames_per_page);
                const int start = destination * frames_per_page;
                QCOMPARE(model->firstRow(), start);
                verify_frame_position(*model, 0, start);
                verify_frame_position(*model, frames_per_page / 2, start + frames_per_page / 2);
                verify_frame_position(*model, frames_per_page - 1, start + frames_per_page - 1);
                QCoreApplication::processEvents();
                QVERIFY(QAccessible::isActive());
                if (transitions == 2) {
                    verify_native_page(window, start, frames_per_page);
                }
            }
            // Measure on the same page and after reset to compare equivalent states.
            if (round == warmup_rounds - 1) {
                QVERIFY(sample_process_memory(baseline));
                max_private = baseline.PrivateUsage;
                max_working_set = baseline.WorkingSetSize;
            } else if (round >= warmup_rounds) {
                PROCESS_MEMORY_COUNTERS_EX sample{};
                QVERIFY(sample_process_memory(sample));
                max_private = std::max(max_private, sample.PrivateUsage);
                max_working_set = std::max(max_working_set, sample.WorkingSetSize);
            }
        }
        verify_native_page(window, 0, frames_per_page);
        constexpr SIZE_T mib = 1024 * 1024;
        const auto private_growth = max_private - baseline.PrivateUsage;
        const auto working_set_growth = max_working_set - baseline.WorkingSetSize;
        qInfo("Pagination UIA: %d transitions, %d cell ID checks, max growth after warmup: "
              "%llu bytes private commit, %llu bytes working set",
              transitions, transitions * frames_per_page * 6, static_cast<unsigned long long>(private_growth),
              static_cast<unsigned long long>(working_set_growth));
        QVERIFY2(private_growth <= 16 * mib, "Private commit grew by more than 16 MiB after warmup");
        QVERIFY2(working_set_growth <= 32 * mib, "Working set grew by more than 32 MiB after warmup");
    }

    void appearancePreservesWorkspace_data()
    {
        QTest::addColumn<QString>("locale");
        for (const auto* name : {"en_US", "de_DE", "ja_JP"}) {
            QTest::newRow(name) << QString::fromLatin1(name);
        }
    }

    void appearancePreservesWorkspace()
    {
        using namespace adw::test;
        QFETCH(QString, locale);
        const ScopedLocale localeGuard{QLocale(locale)};
        const auto expectedMatches = [](int matches) {
            return QStringLiteral("Matches %1 of %2 frames").arg(QLocale().toString(matches), QLocale().toString(2050));
        };
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("appearance.candump"));
        const auto dbc = dir.filePath(QStringLiteral("appearance.dbc"));
        QByteArray contents;
        for (int i = 0; i < 2050; ++i) {
            const auto timestamp = i == 2048 ? 1 : i;
            contents += "(1700000000." + QByteArray::number(timestamp).rightJustified(9, '0')
                + (i % 2 == 0 ? ") can0 123#1701020304050607\n" : ") can0 124#F0\n");
        }
        QVERIFY(write_log(log, contents));
        QVERIFY(write_log(dbc, "BO_ 291 Sample: 8 Node\n SG_ Count : 0|8@1+ (2,1) [0|511] \"count\" Node\n"));

        adw::desktop::MainWindow window;
        const auto exposure = show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        QVERIFY2(!adw::desktop::DesktopTheme::windowsContrastTheme(),
                 "Run Graphite/Light pixel acceptance with the Windows contrast theme off.");
        auto* graphite = window.findChild<QAction*>(QStringLiteral("graphiteAppearance"));
        auto* light = window.findChild<QAction*>(QStringLiteral("lightAppearance"));
        auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        auto* stats = window.findChild<QTableView*>(QStringLiteral("statisticsTable"));
        auto* page = window.findChild<QSpinBox*>(QStringLiteral("framePage"));
        auto* id = window.findChild<QLineEdit*>(QStringLiteral("filterId"));
        auto* path = window.findChild<QLineEdit*>(QStringLiteral("loadedLogPath"));
        auto* status = window.findChild<QLabel*>(QStringLiteral("analysisStatus"));
        auto* apply = window.findChild<QPushButton*>(QStringLiteral("applyFilters"));
        auto* bind = window.findChild<QPushButton*>(QStringLiteral("bindDbcInterface"));
        auto* binding = window.findChild<QLabel*>(QStringLiteral("dbcBinding"));
        auto* profile = window.findChild<QLineEdit*>(QStringLiteral("currentDbcProfile"));
        auto* dbcStatus = window.findChild<QLabel*>(QStringLiteral("dbcLoadStatus"));
        auto* source = window.findChild<QLineEdit*>(QStringLiteral("signalSourceFrame"));
        auto* goToSource = window.findChild<QPushButton*>(QStringLiteral("goToSignalSource"));
        auto* signals = window.findChild<QTableView*>(QStringLiteral("dbcSignalTable"));
        auto* inspector = window.findChild<QWidget*>(QStringLiteral("signalInspector"));
        QVERIFY(graphite && light && table && stats && page && id && path && status && apply && bind
                && binding && profile && dbcStatus && source && goToSource && signals && inspector);
        auto* model = dynamic_cast<adw::desktop::CanFrameTableModel*>(table->model());
        QVERIFY(model);
        QVERIFY(graphite->isChecked() && !light->isChecked());
        QCOMPARE(window.palette().color(QPalette::Window), QColor("#141719"));
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(status->text(), expectedMatches(2050));
        QCOMPARE(model->sourceFrameCount(), 2050);
        QVERIFY(window.openDbc(dbc));
        QTRY_VERIFY(dbcStatus->text().startsWith(QStringLiteral("DBC loaded")));
        id->setText(QStringLiteral("123"));
        apply->click();
        QTRY_COMPARE(status->text(), expectedMatches(1025));
        QCOMPARE(model->frameCount(), 1025);
        QVERIFY2(prepare_native_focus(window, *table), qPrintable(native_focus_details(window, *table)));
        const auto navigation = next_page_with_shortcut(window, *table, *model, 512);
        QVERIFY2(navigation.isEmpty(), qPrintable(navigation));
        table->setCurrentIndex(model->index(0, 0));
        table->scrollToTop();
        QVERIFY(bind->isEnabled());
        bind->click();
        QVERIFY(goToSource->isEnabled());
        const auto sourceText = source->text();
        QVERIFY(sourceText.contains(QStringLiteral("Frame 1025 · Line 1025 · can0 · Standard 123 · 1700000000.000001024 s")));
        QCOMPARE(signals->model()->index(0, 1).data().toString(), QStringLiteral("23"));
        QCOMPARE(signals->model()->index(0, 2).data().toString(), QStringLiteral("47"));
        const auto openedPath = path->text();
        const auto profileName = profile->text();
        QVERIFY(inspector->isVisible());
        const auto originalSelection = table->selectionModel();
        const QPersistentModelIndex selected(table->currentIndex());
        const QSignalSpy frameResets(model, &QAbstractItemModel::modelReset);
        const QSignalSpy statResets(stats->model(), &QAbstractItemModel::modelReset);
        const QSignalSpy signalResets(signals->model(), &QAbstractItemModel::modelReset);
        const auto warning = stats->model()->index(0, 10);
        QCOMPARE(warning.data().toInt(), 1);
        QCOMPARE(warning.data(Qt::ForegroundRole).value<QColor>(), QColor("#ECC383"));
        const auto reason = warning.data(Qt::ToolTipRole);
        const auto verifyWorkspace = [&] {
            QCOMPARE(path->text(), openedPath);
            QCOMPARE(table->selectionModel(), originalSelection);
            QCOMPARE(table->currentIndex(), QModelIndex(selected));
            QVERIFY(selected.isValid() && originalSelection->isRowSelected(0, {}));
            QCOMPARE(model->sourceIndex(selected.row()), adw::core::FrameIndex{1024});
            QCOMPARE(model->frameCount(), 1025);
            QCOMPARE(model->rowCount(), 512);
            QCOMPARE(model->page(), 1);
            QCOMPARE(page->value(), 2);
            QCOMPARE(id->text(), QStringLiteral("123"));
            QCOMPARE(binding->text(), QStringLiteral("Bound to can0"));
            QCOMPARE(profile->text(), profileName);
            QVERIFY(inspector->isVisible());
            QCOMPARE(source->text(), sourceText);
            QCOMPARE(signals->model()->index(0, 2).data().toString(), QStringLiteral("47"));
            QCOMPARE(warning.data(Qt::ToolTipRole), reason);
            QCOMPARE(frameResets.size(), 0);
            QCOMPARE(statResets.size(), 0);
            QCOMPARE(signalResets.size(), 0);
        };

        const auto pixel = [&](QPoint position) {
            return rendered_pixel(*table->viewport(), position);
        };
        const auto current = [&] { return table->visualRect(table->currentIndex()); };
        const auto focusPoint = [&] { return QPoint(current().left() + 16, current().top()); };
        const auto selectionPoint = [&] { return QPoint(1, current().center().y()); };

        QVERIFY2(prepare_native_focus(window, *table), qPrintable(native_focus_details(window, *table)));
        QVERIFY(table->viewport()->rect().contains(selectionPoint()));
        QCOMPARE(pixel(selectionPoint()), QColor("#83D1C2"));
        QCOMPARE(pixel(selectionPoint() + QPoint(2, 0)), QColor("#283F3C"));
        QCOMPARE(pixel(focusPoint()), QColor("#B2F1E6"));
        QCOMPARE(pixel(focusPoint() + QPoint(0, 1)), QColor("#B2F1E6"));
        QCOMPARE(pixel(focusPoint() + QPoint(0, 2)), QColor("#283F3C"));
        auto* accessible = QAccessible::queryAccessibleInterface(table);
        QVERIFY(accessible && accessible->tableInterface());
        QCOMPARE(accessible->tableInterface()->selectedRowCount(), 1);
        const auto selectedRows = accessible->tableInterface()->selectedRows();
        QCOMPARE(selectedRows, QList<int>{0});

        light->trigger();
        QVERIFY(light->isChecked() && !graphite->isChecked());
        QCOMPARE(window.palette().color(QPalette::Window), QColor("#F1F4F3"));
        QCOMPARE(warning.data(Qt::ForegroundRole).value<QColor>(), QColor("#805310"));
        QCOMPARE(pixel(selectionPoint()), QColor("#21685B"));
        QCOMPARE(pixel(focusPoint()), QColor("#164F8C"));
        verifyWorkspace();
        QByteArray uia;
        query_uia(window, QStringLiteral("inspect"), uia);
        QVERIFY2(uia.contains("rows=512 columns=6") && uia.contains("first=1700000000.000001024"), uia.constData());
        query_uia(window, QStringLiteral("signals"), uia);
        QVERIFY2(uia.contains("first=Count end=Count"), uia.constData());

        QWidget interruption;
        interruption.resize(250, 120);
        interruption.show();
        QVERIFY(activate_native_window(interruption));
        QVERIFY(!table->hasFocus());
        QCOMPARE(pixel(selectionPoint()), QColor("#21685B"));
        QCOMPARE(pixel(focusPoint()), QColor("#D7EBE5"));
        verifyWorkspace();
        graphite->trigger();
        QVERIFY(graphite->isChecked() && !light->isChecked());
        QCOMPARE(window.palette().color(QPalette::Window), QColor("#141719"));
        QCOMPARE(warning.data(Qt::ForegroundRole).value<QColor>(), QColor("#ECC383"));
        QCOMPARE(pixel(selectionPoint()), QColor("#83D1C2"));
        verifyWorkspace();

        QVERIFY(activate_native_window(window));
        goToSource->setFocus();
        QTRY_VERIFY(native_widget_has_focus(window, *goToSource));
        QCOMPARE(pixel(selectionPoint()), QColor("#83D1C2"));
        QCOMPARE(pixel(focusPoint()), QColor("#283F3C"));
        QTest::keyClick(goToSource, Qt::Key_Space);
        QTRY_VERIFY(native_widget_has_focus(window, *table));
        QCOMPARE(pixel(focusPoint()), QColor("#B2F1E6"));
        verifyWorkspace();

        const QRect secondRow = table->visualRect(model->index(1, 0));
        QVERIFY(table->viewport()->rect().contains(secondRow.topLeft()));
        const QPoint hoverPoint(secondRow.left() + 3, secondRow.center().y());
        QMouseEvent movement(QEvent::MouseMove, hoverPoint, table->viewport()->mapToGlobal(hoverPoint),
                             Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(table->viewport(), &movement);
        QCOMPARE(pixel(hoverPoint), QColor("#243633"));
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(table->viewport(), &leave);
        QCOMPARE(pixel(hoverPoint), QColor("#1D2225"));
        verifyWorkspace();

        const auto finalNavigation = next_page_with_shortcut(window, *table, *model, 1024);
        QVERIFY2(finalNavigation.isEmpty(), qPrintable(finalNavigation));
        QCOMPARE(model->rowCount(), 1);
        QCOMPARE(model->sourceIndex(0), adw::core::FrameIndex{2048});
        QCOMPARE(page->value(), 3);
        qInfo("Both appearances preserved page, applied filter, source index, DBC, inspector, selection and UIA.");
    }

    void sourceFrameVisibility_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::newRow("review-480x300") << QSize(480, 300);
        QTest::newRow("1366x768-100-client") << QSize(1366, 700);
        QTest::newRow("1366x768-125-client") << QSize(1093, 540);
    }

    void sourceFrameVisibility()
    {
        using namespace adw::test;
        QFETCH(QSize, size);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("source-visibility.candump"));
        QVERIFY(write_log(log, "(0.000000000) can0 123#00\n(0.000000001) can0 124#01\n", 1025));
        adw::desktop::MainWindow window;
        window.resize(size);
        const auto exposure = show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        auto* scroll = window.findChild<QScrollArea*>(QStringLiteral("workspaceScroll"));
        auto* inspector = window.findChild<QWidget*>(QStringLiteral("signalInspector"));
        auto* page = window.findChild<QSpinBox*>(QStringLiteral("framePage"));
        auto* id = window.findChild<QLineEdit*>(QStringLiteral("filterId"));
        auto* apply = window.findChild<QPushButton*>(QStringLiteral("applyFilters"));
        auto* go = window.findChild<QPushButton*>(QStringLiteral("goToSignalSource"));
        auto* source = window.findChild<QLineEdit*>(QStringLiteral("signalSourceFrame"));
        QVERIFY(table && scroll && inspector && page && id && apply && go && source);
        auto* model = dynamic_cast<adw::desktop::CanFrameTableModel*>(table->model());
        QVERIFY(model);
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(model->sourceFrameCount(), 2050);
        id->setText(QStringLiteral("123"));
        apply->click();
        QTRY_COMPARE(model->frameCount(), 1025);
        QVERIFY(inspector->isVisible());

        const auto cellVisible = [&](const QModelIndex& idx) {
            const auto* viewport = table->viewport();
            const auto cell = table->visualRect(idx);
            const QRect outer(viewport->mapFrom(scroll->viewport(), QPoint{}), scroll->viewport()->size());
            return !cell.isEmpty() && viewport->rect().intersected(outer).contains(cell);
        };
        struct Target { int page, row, global; };
        for (const auto target : {Target{1, 511, 1022}, Target{2, 0, 1024}}) {
            page->setValue(target.page);
            const auto cell = model->index(target.row, 0);
            QVERIFY(cell.isValid());
            table->setCurrentIndex(cell);
            table->verticalScrollBar()->setValue(target.page == 1 ? 0 : table->verticalScrollBar()->maximum());
            scroll->ensureWidgetVisible(go, 0, 0);
            QVERIFY2(prepare_native_focus(window, *go), qPrintable(native_focus_details(window, *table)));
            QVERIFY(!cellVisible(cell));
            QVERIFY(go->isEnabled());
            const auto resets = QSignalSpy(model, &QAbstractItemModel::modelReset);
            QTest::keyClick(go, Qt::Key_Space);
            QTRY_VERIFY(native_widget_has_focus(window, *table));
            QVERIFY2(cellVisible(cell), qPrintable(QStringLiteral("cell=%1,%2 size=%3×%4, scroll=%5,%6")
                .arg(table->visualRect(cell).x()).arg(table->visualRect(cell).y())
                .arg(table->visualRect(cell).width()).arg(table->visualRect(cell).height())
                .arg(scroll->horizontalScrollBar()->value()).arg(scroll->verticalScrollBar()->value())));
            QCOMPARE(page->value(), target.page);
            QCOMPARE(table->currentIndex(), cell);
            QVERIFY(table->selectionModel()->isRowSelected(target.row, {}));
            QCOMPARE(model->sourceIndex(target.row), static_cast<adw::core::FrameIndex>(target.global));
            QVERIFY(source->text().contains(QStringLiteral("Frame %1 · Line %1").arg(target.global + 1)));
            QCOMPARE(resets.size(), 0);
        }

        id->setText(QStringLiteral("124"));
        apply->click();
        QTRY_COMPARE(model->index(0, 2).data().toString(), QStringLiteral("124"));
        QVERIFY(table->selectionModel()->selectedRows().isEmpty());
        QVERIFY(!go->isEnabled());
        QVERIFY(source->text().isEmpty());
    }

    void typographyAndInterfaceWidth_data()
    {
        QTest::addColumn<bool>("typography");
        QTest::newRow("fonts") << true;
        QTest::newRow("interface") << false;
    }

    void typographyAndInterfaceWidth()
    {
        QFETCH(bool, typography);
        struct RestoreFont {
            const QFont previous = QApplication::font();
            ~RestoreFont() { QApplication::setFont(previous); }
        } restore;
        QFont system(QStringLiteral("Yu Gothic UI"));
        system.setPixelSize(12);
        QApplication::setFont(system);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("long-interface.candump"));
        const auto longName = QString(15, QLatin1Char('W'));
        QVERIFY(write_log(log, "(0.000000000) " + longName.toLatin1() + " 1FFFFFFF#00112233445566FF\n"));
        adw::desktop::MainWindow window;
        const auto exposure = adw::test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        auto* title = window.findChild<QLabel*>(QStringLiteral("inspectorTitle"));
        auto* open = window.findChild<QPushButton*>(QStringLiteral("openLogButton"));
        auto* field = window.findChild<QLineEdit*>(QStringLiteral("filterId"));
        auto* diagnostics = window.findChild<QPlainTextEdit*>(QStringLiteral("diagnosticsDetails"));
        auto* light = window.findChild<QAction*>(QStringLiteral("lightAppearance"));
        QVERIFY(table && title && open && field && diagnostics && light);
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(table->model()->rowCount(), 1);

        for (const bool lightTheme : {false, true}) {
            if (lightTheme) {
                light->trigger();
            }
            if (typography) {
                for (auto* widget : {static_cast<QWidget*>(table), static_cast<QWidget*>(title),
                                 static_cast<QWidget*>(open), static_cast<QWidget*>(field)}) {
                    widget->ensurePolished();
                    QCOMPARE(QFontInfo(widget->font()).family(), QStringLiteral("Segoe UI"));
                }
                QCOMPARE(QFontInfo(table->font()).pixelSize(), 14);
                QCOMPARE(QFontInfo(open->font()).pixelSize(), 13);
                QCOMPARE(QFontInfo(title->font()).pixelSize(), 26);
                QVERIFY(QFontInfo(diagnostics->font()).fixedPitch());
                for (const int column : {0, 2, 4, 5}) {
                    QVERIFY(QFontInfo(table->model()->index(0, column).data(Qt::FontRole).value<QFont>()).fixedPitch());
                }
                QTextLayout text(QStringLiteral("LatinКириллица日本語"), field->font());
                text.beginLayout();
                QVERIFY(text.createLine().isValid());
                text.endLayout();
                const auto runs = text.glyphRuns();
                QVERIFY(!runs.isEmpty());
                for (const auto& run : runs) {
                    QVERIFY(!run.glyphIndexes().contains(0u));
                }
            } else {
                const auto interfaceCell = table->model()->index(0, 1);
                QCOMPARE(interfaceCell.data().toString(), longName);
                const QFontMetricsF metrics(table->font(), table->viewport());
                QVERIFY(table->columnWidth(1) - 20 >= metrics.horizontalAdvance(longName));
                QVERIFY(table->columnWidth(1) - 20 >= metrics.boundingRect(longName).right());
                QVERIFY(interfaceCell.data(Qt::ToolTipRole).toString().contains(longName));
            }
        }
    }

    void hoverAfterScrolling()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("hover.candump"));
        QVERIFY(write_log(log, "(0.000000000) can0 123#00\n", 64));
        adw::desktop::MainWindow window;
        window.resize(1200, 950);
        const auto exposure = adw::test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        auto* light = window.findChild<QAction*>(QStringLiteral("lightAppearance"));
        QVERIFY(table && light);
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(table->model()->rowCount(), 64);
        table->selectRow(0);
        for (const bool lightTheme : {false, true}) {
            if (lightTheme) {
                light->trigger();
            }
            table->scrollToTop();
            auto* viewport = table->viewport();
            const QPoint spot(7, table->visualRect(table->model()->index(1, 0)).center().y());
            QVERIFY(viewport->rect().contains(spot));
            const auto global = viewport->mapToGlobal(spot);
            QMouseEvent motion(QEvent::MouseMove, spot, global, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(viewport, &motion);
            const QColor hover(lightTheme ? "#E5F2ED" : "#243633");
            QCOMPARE(rendered_pixel(*viewport, spot), hover);
            for (const int delta : {-120, 120}) {
                const auto row = table->indexAt(spot).row();
                QWheelEvent wheel(spot, global, {}, QPoint(0, delta), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
                QApplication::sendEvent(viewport, &wheel);
                QTRY_VERIFY((table->indexAt(spot).row() - row) * delta < 0);
                QCOMPARE(rendered_pixel(*viewport, spot), hover);
                QVERIFY(table->selectionModel()->isRowSelected(0, {}));
            }
        }
    }

    void openLogFocusGap()
    {
        adw::desktop::MainWindow window;
        const auto exposure = adw::test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto* open = window.findChild<QPushButton*>(QStringLiteral("openLogButton"));
        auto* light = window.findChild<QAction*>(QStringLiteral("lightAppearance"));
        QVERIFY(open && light);
        for (const bool lightTheme : {false, true}) {
            if (lightTheme) {
                light->trigger();
            }
            QVERIFY(adw::test::prepare_native_focus(window, *open));
            QCOMPARE(open->height(), 40);
            const auto top = open->mapTo(&window, QPoint(open->width() / 2, 0));
            const QColor focus(lightTheme ? "#164F8C" : "#B2F1E6");
            const QColor surroundings(lightTheme ? "#F1F4F3" : "#141719");
            QCOMPARE(rendered_pixel(window, top), focus);
            QCOMPARE(rendered_pixel(window, top + QPoint(0, 1)), focus);
            QCOMPARE(rendered_pixel(window, top + QPoint(0, 2)), surroundings);
            QCOMPARE(rendered_pixel(window, top + QPoint(0, 3)), surroundings);
            QVERIFY(rendered_pixel(window, top + QPoint(0, 5)) != surroundings);
        }
    }

    void semanticThemeStatuses()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("semantic.candump"));
        const auto dbc = dir.filePath(QStringLiteral("semantic.dbc"));
        const auto invalid = dir.filePath(QStringLiteral("bad.dbc"));
        QVERIFY(write_log(log, "(0.000000001) can0 123#1242\n(0.000000002) can0 123#42\n"));
        QVERIFY(write_log(dbc, "BO_ 291 Sample: 2 Node\n SG_ Count : 8|8@1+ (1,0) [0|255] \"count\" Node\n"));
        QVERIFY(write_log(invalid, "BO_ incomplete\n"));
        adw::desktop::MainWindow window;
        const auto exposure = adw::test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        auto* signals = window.findChild<QTableView*>(QStringLiteral("dbcSignalTable"));
        auto* bind = window.findChild<QPushButton*>(QStringLiteral("bindDbcInterface"));
        auto* state = window.findChild<QLabel*>(QStringLiteral("signalFrameStatus"));
        auto* load = window.findChild<QLabel*>(QStringLiteral("dbcLoadStatus"));
        auto* light = window.findChild<QAction*>(QStringLiteral("lightAppearance"));
        QVERIFY(table && signals && bind && state && load && light);
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(table->model()->rowCount(), 2);
        QVERIFY(window.openDbc(dbc));
        QTRY_VERIFY(load->text().startsWith(QStringLiteral("DBC loaded")));
        table->selectRow(0);
        QVERIFY(bind->isEnabled());
        bind->click();
        QCOMPARE(state->text(), QStringLiteral("Decoded"));
        QVERIFY(window.openDbc(invalid));
        QTRY_VERIFY(load->text().contains(QStringLiteral("Previous DBC retained")));
        for (const bool lightTheme : {false, true}) {
            if (lightTheme) {
                light->trigger();
            }
            QCOMPARE(load->palette().color(load->foregroundRole()), QColor(lightTheme ? "#993A36" : "#F5A4A0"));
            table->selectRow(0);
            QCOMPARE(state->text(), QStringLiteral("Decoded"));
            QCOMPARE(state->palette().color(state->foregroundRole()), QColor(lightTheme ? "#2C6943" : "#9DD7AF"));
            QCOMPARE(signals->model()->index(0, 1).data().toString(), QStringLiteral("66"));
            for (const int column : {1, 2}) {
                QVERIFY(QFontInfo(signals->model()->index(0, column).data(Qt::FontRole).value<QFont>()).fixedPitch());
            }
            table->selectRow(1);
            QCOMPARE(state->text(), QStringLiteral("Short Payload"));
            QCOMPARE(state->palette().color(state->foregroundRole()), QColor(lightTheme ? "#805310" : "#ECC383"));
        }
    }

    void compactAppearanceLayout()
    {
        adw::desktop::MainWindow window;
        auto* scroll = window.findChild<QScrollArea*>(QStringLiteral("workspaceScroll"));
        auto* frames = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        auto* open = window.findChild<QPushButton*>(QStringLiteral("openLogButton"));
        auto* apply = window.findChild<QPushButton*>(QStringLiteral("applyFilters"));
        auto* next = window.findChild<QPushButton*>(QStringLiteral("nextFramePage"));
        auto* detail = window.findChild<QPushButton*>(QStringLiteral("toggleSignalFrameDetails"));
        QVERIFY(scroll && frames && open && apply && next && detail);
        window.resize(1500, 800);
        const auto exposure = adw::test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        const auto geometry = [&] {
            return QStringLiteral("window=%1×%2 viewport=%3×%4 workspace=%5×%6 minimum=%7×%8 "
                                  "splitter=%9 detail=%10 frames=%11 scroll Y=%12")
                .arg(window.width()).arg(window.height())
                .arg(scroll->viewport()->width()).arg(scroll->viewport()->height())
                .arg(scroll->widget()->width()).arg(scroll->widget()->height())
                .arg(scroll->widget()->minimumSizeHint().width()).arg(scroll->widget()->minimumSizeHint().height())
                .arg(frames->parentWidget()->height()).arg(detail->height()).arg(frames->height())
                .arg(scroll->verticalScrollBar()->maximum());
        };
        qInfo().noquote() << geometry();
        QCOMPARE(frames->verticalHeader()->defaultSectionSize(), 32);
        QVERIFY2(scroll->verticalScrollBar()->maximum() == 0, qPrintable(geometry()));

        window.resize(650, 365);
        QTRY_VERIFY(scroll->verticalScrollBar()->maximum() > 0);
        QCOMPARE(frames->verticalHeader()->defaultSectionSize(), 26);
        const auto reachable = [&](QWidget& child) {
            scroll->ensureWidgetVisible(&child, 0, 0);
            const auto center = child.mapTo(scroll->viewport(), child.rect().center());
            return scroll->viewport()->rect().contains(center);
        };
        QVERIFY(reachable(*open));
        QVERIFY(reachable(*apply));
        QVERIFY(reachable(*next));
        QVERIFY(reachable(*detail));
        qInfo().noquote() << geometry();
    }

    void trafficControls()
    {
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("windows"));
        adw::desktop::MainWindow window;
        window.show();
        auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        auto* stats = window.findChild<QTableView*>(QStringLiteral("statisticsTable"));
        auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("trafficTabs"));
        auto* order = window.findChild<QComboBox*>(QStringLiteral("statisticsOrder"));
        auto* iface = window.findChild<QLineEdit*>(QStringLiteral("filterInterface"));
        auto* id = window.findChild<QLineEdit*>(QStringLiteral("filterId"));
        auto* format = window.findChild<QComboBox*>(QStringLiteral("filterFormat"));
        auto* start = window.findChild<QLineEdit*>(QStringLiteral("filterStart"));
        auto* end = window.findChild<QLineEdit*>(QStringLiteral("filterEnd"));
        auto* payload = window.findChild<QLineEdit*>(QStringLiteral("filterPayload"));
        auto* apply = window.findChild<QPushButton*>(QStringLiteral("applyFilters"));
        auto* clear = window.findChild<QPushButton*>(QStringLiteral("clearFilters"));
        auto* cancel = window.findChild<QPushButton*>(QStringLiteral("cancelAnalysis"));
        auto* status = window.findChild<QLabel*>(QStringLiteral("analysisStatus"));
        QVERIFY(table && stats && tabs && order && iface && id && format && start && end && payload && apply && clear
                && cancel && status);
        QVERIFY(!apply->isEnabled());
        QVERIFY(window.openLog(QDir::current().absoluteFilePath(QStringLiteral("traffic-analysis.candump"))));
        const QLocale locale;
        const auto summary = [&locale](int results, int total) {
            return QStringLiteral("Matches %1 of %2 frames").arg(locale.toString(results), locale.toString(total));
        };
        QTRY_COMPARE(status->text(), summary(5, 5));
        auto* model = dynamic_cast<adw::desktop::CanFrameTableModel*>(table->model());
        QVERIFY(model);
        QCOMPARE(model->sourceFrameCount(), 5);
        iface->setText(QStringLiteral("can0"));
        id->setText(QStringLiteral("123"));
        format->setCurrentIndex(1);
        start->setText(QStringLiteral("10.250"));
        end->setText(QStringLiteral("10.750"));
        payload->setText(QStringLiteral("AA BB"));
        apply->click();
        QTRY_COMPARE(status->text(), summary(1, 5));
        QCOMPARE(model->rowCount(), 1);
        QCOMPARE(model->index(0, 0).data().toString(), QStringLiteral("10.750000000"));
        QCOMPARE(model->index(0, 0).data(Qt::ToolTipRole).toString(), QStringLiteral("Source line 4"));
        QCOMPARE(model->headerData(0, Qt::Vertical).toUInt(), 4U);

        tabs->setCurrentIndex(1);
        auto* groups = stats->model();
        QCOMPARE(groups->rowCount(), 3);
        QCOMPARE(groups->index(0, 1).data().toString(), QStringLiteral("123"));
        QCOMPARE(groups->index(0, 3).data().toInt(), 3);
        QCOMPARE(locale.toDouble(groups->index(0, 4).data().toString()), 60.0);
        QCOMPARE(groups->index(0, 5).data().toInt(), 7);
        QCOMPARE(groups->index(0, 6).data().toString(), QStringLiteral("2–3"));
        QCOMPARE(groups->index(0, 11).data().toULongLong(), 250'000'000ULL);
        QCOMPARE(groups->index(0, 12).data().toULongLong(), 500'000'000ULL);
        QCOMPARE(locale.toDouble(groups->index(0, 13).data().toString()), 375'000'000.0);
        QVERIFY(qAbs(locale.toDouble(groups->index(0, 14).data().toString()) - 2.66666667) < 1e-7);
        QCOMPARE(groups->index(1, 14).data().toString(), QStringLiteral("N/A"));
        order->setCurrentIndex(1);
        QCOMPARE(groups->index(0, 3).data().toInt(), 1);
        QCOMPARE(groups->index(2, 3).data().toInt(), 3);
        tabs->setCurrentIndex(0);

        id->setText(QStringLiteral("800"));
        apply->click();
        QVERIFY(status->text().contains(QStringLiteral("selected format")));
        QCOMPARE(model->frameCount(), 1);
        id->setText(QStringLiteral("7FF"));
        apply->click();
        QTRY_COMPARE(status->text(), summary(0, 5));
        QCOMPARE(model->rowCount(), 0);
        QCOMPARE(groups->rowCount(), 3);
        clear->click();
        QTRY_COMPARE(status->text(), summary(5, 5));
        QCOMPARE(model->rowCount(), 5);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto many = dir.filePath(QStringLiteral("synthetic-filter-pages.candump"));
        {
            std::ofstream output(std::filesystem::path(many.toStdWString()), std::ios::binary);
            output << "malformed\n";
            adw::test::write_synthetic_log(output, 2051);
            output.close();
            QVERIFY(output);
        }
        // Submit a query and open another file before the UI can read the old outcome.
        format->setCurrentIndex(2);
        apply->click();
        QVERIFY(cancel->isEnabled());
        QVERIFY(window.openLog(many));
        QTRY_COMPARE(status->text(), summary(2051, 2051));
        QCOMPARE(model->sourceFrameCount(), 2051);
        QCOMPARE(model->frameCount(), 2051);
        format->setCurrentIndex(2);
        apply->click();
        QTRY_COMPARE(status->text(), summary(1025, 2051));
        QCOMPARE(model->pageCount(), 3);
        QCOMPARE(model->rowCount(), 512);
        QCOMPARE(model->sourceIndex(0), 1U);
        QCOMPARE(model->index(0, 0).data(Qt::ToolTipRole).toString(), QStringLiteral("Source line 3"));
        auto* page = window.findChild<QSpinBox*>(QStringLiteral("framePage"));
        auto* first = window.findChild<QPushButton*>(QStringLiteral("firstFramePage"));
        auto* last = window.findChild<QPushButton*>(QStringLiteral("lastFramePage"));
        QVERIFY(page && first && last);
        page->setValue(2);
        QCOMPARE(model->rowCount(), 512);
        QCOMPARE(model->sourceIndex(0), 1025U);
        QCOMPARE(model->sourceIndex(511), 2047U);
        last->click();
        QCOMPARE(page->value(), 3);
        QCOMPARE(model->rowCount(), 1);
        QCOMPARE(model->sourceIndex(0), 2049U);
        QCOMPARE(model->headerData(0, Qt::Vertical).toUInt(), 2050U);
        first->click();
        QCOMPARE(page->value(), 1);
        QCOMPARE(model->sourceIndex(0), 1U);
    }

    void statisticsPagination_data()
    {
        QTest::addColumn<int>("groups");
        QTest::addColumn<QList<int>>("rows_per_page");
        QTest::newRow("0") << 0 << QList<int>{};
        QTest::newRow("1") << 1 << QList<int>{1};
        QTest::newRow("511") << 511 << QList<int>{511};
        QTest::newRow("512") << 512 << QList<int>{512};
        QTest::newRow("513") << 513 << QList<int>{512, 1};
        QTest::newRow("1024") << 1024 << QList<int>{512, 512};
        QTest::newRow("1025") << 1025 << QList<int>{512, 512, 1};
    }

    void statisticsPagination()
    {
        QFETCH(int, groups);
        QFETCH(QList<int>, rows_per_page);
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("windows"));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("synthetic-statistics.candump"));
        QVERIFY(write_statistics_log(log, groups));
        adw::desktop::MainWindow window;
        window.show();
        auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("trafficTabs"));
        auto* status = window.findChild<QLabel*>(QStringLiteral("analysisStatus"));
        QVERIFY(tabs && status);
        auto* panel = tabs->widget(1);
        QVERIFY(panel);
        tabs->setCurrentWidget(panel);
        auto* table = panel->findChild<QTableView*>(QStringLiteral("statisticsTable"));
        auto* page = panel->findChild<QSpinBox*>(QStringLiteral("statisticsPage"));
        auto* order = panel->findChild<QComboBox*>(QStringLiteral("statisticsOrder"));
        auto* range = panel->findChild<QLabel*>(QStringLiteral("statisticsRange"));
        const auto buttons = panel->findChildren<QPushButton*>();
        const auto button = [&](const QString& name) -> QPushButton* {
            const auto found = std::find_if(buttons.begin(), buttons.end(), [&](const auto* candidate) {
                return candidate->accessibleName() == name;
            });
            return found == buttons.end() ? nullptr : *found;
        };
        auto* previous = button(QStringLiteral("Previous statistics page"));
        auto* next = button(QStringLiteral("Next statistics page"));
        QVERIFY(table && page && order && range && previous && next);
        auto* model = table->model();
        QVERIFY(model);
        const QLocale locale;
        const auto analyzed = [&locale](int frames) {
            return QStringLiteral("Matches %1 of %1 frames").arg(locale.toString(frames));
        };

        if (groups == 0) {
            const auto prior_log = dir.filePath(QStringLiteral("synthetic-prior-statistics.candump"));
            QVERIFY(write_statistics_log(prior_log, 513));
            QVERIFY(window.openLog(prior_log));
            QTRY_COMPARE(status->text(), analyzed(769));
            page->setValue(2);
            QCOMPARE(page->value(), 2);
            QCOMPARE(model->rowCount(), 1);
        }
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(status->text(), analyzed(groups + groups / 2));

        const int pages = static_cast<int>(rows_per_page.size());
        QCOMPARE(page->minimum(), 1);
        QCOMPARE(page->maximum(), std::max(1, pages));
        QCOMPARE(page->value(), 1);
        QCOMPARE(page->isEnabled(), pages > 1);
        QCOMPARE(order->isEnabled(), pages > 0);
        const auto rejected = [](const QAbstractSpinBox& spin_box, int number) {
            auto input = QString::number(number);
            int cursor = static_cast<int>(input.size());
            return spin_box.validate(input, cursor) != QValidator::Acceptable;
        };
        QVERIFY(!rejected(*page, 1));
        QVERIFY(rejected(*page, 0));
        QVERIFY(rejected(*page, std::max(1, pages) + 1));
        if (groups == 0) {
            QCOMPARE(range->text(), QStringLiteral("No CAN groups"));
            QVERIFY(!previous->isEnabled() && !next->isEnabled());
            page->setValue(0);
            next->click();
            previous->click();
            page->setValue(2);
            QCOMPARE(page->value(), 1);
            QCOMPARE(model->rowCount(), 0);
            QVERIFY(!model->index(0, 0).isValid());
            return;
        }

        std::vector<int> first_seen(groups);
        std::iota(first_seen.begin(), first_seen.end(), 0);
        // The fixture gives odd IDs two frames and even IDs one. Each band has a known order.
        std::vector<int> descending;
        for (int group = 1; group < groups; group += 2) {
            descending.push_back(group);
        }
        for (int group = 0; group < groups; group += 2) {
            descending.push_back(group);
        }
        const std::vector<int> ascending(descending.rbegin(), descending.rend());

        const auto check_page = [&](int current, const std::vector<int>& expected) {
            QCOMPARE(page->value(), current + 1);
            const auto rows = rows_per_page.at(current);
            QCOMPARE(model->rowCount(), rows);
            QCOMPARE(previous->isEnabled(), current > 0);
            QCOMPARE(next->isEnabled(), current + 1 < pages);
            QCOMPARE(range->text(), QStringLiteral("Groups in whole log: %1 · Page %2 of %3")
                .arg(locale.toString(groups), locale.toString(current + 1), locale.toString(pages)));
            const auto offset = std::accumulate(rows_per_page.cbegin(), rows_per_page.cbegin() + current, 0);
            for (int row = 0; row < rows; ++row) {
                const auto group = expected.at(offset + row);
                const auto id = QString::number(group + 0x10000, 16).toUpper().rightJustified(8, QLatin1Char('0'));
                const int count = group % 2 == 0 ? 1 : 2;
                QCOMPARE(model->index(row, 0).data().toString(), QStringLiteral("can0"));
                QCOMPARE(model->index(row, 1).data().toString(), id);
                QCOMPARE(model->index(row, 2).data().toString(), QStringLiteral("Extended"));
                QCOMPARE(model->index(row, 3).data().toInt(), count);
                QCOMPARE(model->index(row, 5).data().toInt(), count * 2);
            }
            QVERIFY(!model->index(rows, 0).isValid());
        };
        const auto walk_forward = [&](const std::vector<int>& expected) {
            for (int current = 0; current < pages; ++current) {
                check_page(current, expected);
                if (QTest::currentTestFailed()) {
                    return;
                }
                next->click();
            }
            page->setValue(pages + 1);
            check_page(pages - 1, expected);
        };

        QCOMPARE(order->currentIndex(), 0);
        walk_forward(descending);
        if (QTest::currentTestFailed()) {
            return;
        }
        for (int current = pages - 2; current >= 0; --current) {
            previous->click();
            check_page(current, descending);
            if (QTest::currentTestFailed()) {
                return;
            }
        }
        previous->click();
        check_page(0, descending);
        page->setValue(pages);
        check_page(pages - 1, descending);
        page->setValue(0);
        check_page(0, descending);
        page->setValue(pages);

        order->setCurrentIndex(1);
        walk_forward(ascending);
        if (QTest::currentTestFailed()) {
            return;
        }
        order->setCurrentIndex(2);
        walk_forward(first_seen);
    }

    void trafficLoad()
    {
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("windows"));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("million-unique-analysis.candump"));
        QVERIFY(write_unique_id_log(log, 1'000'000));
        adw::desktop::MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* status = window.findChild<QLabel*>(QStringLiteral("analysisStatus"));
        auto* id = window.findChild<QLineEdit*>(QStringLiteral("filterId"));
        auto* apply = window.findChild<QPushButton*>(QStringLiteral("applyFilters"));
        auto* clear = window.findChild<QPushButton*>(QStringLiteral("clearFilters"));
        auto* cancel = window.findChild<QPushButton*>(QStringLiteral("cancelAnalysis"));
        auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        auto* stats = window.findChild<QTableView*>(QStringLiteral("statisticsTable"));
        auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("trafficTabs"));
        auto* stats_page = window.findChild<QSpinBox*>(QStringLiteral("statisticsPage"));
        auto* open = window.findChild<QAction*>(QStringLiteral("openLogAction"));
        QVERIFY(status && id && apply && clear && cancel && table && stats && tabs && stats_page && open);
        auto* model = dynamic_cast<adw::desktop::CanFrameTableModel*>(table->model());
        QVERIFY(model);
        QByteArray uia;
        query_uia(window, QStringLiteral("grid"), uia);
        QVERIFY2(uia.contains("rows=0 columns=6"), uia.constData());
        QVERIFY(QAccessible::isActive());

        const auto total = QLocale().toString(1'000'000);
        const auto all = QStringLiteral("Matches %1 of %1 frames").arg(total);
        const auto none = QStringLiteral("Matches 0 of %1 frames").arg(total);
        const auto one = QStringLiteral("Matches 1 of %1 frames").arg(total);
        QElapsedTimer elapsed;
        elapsed.start();
        qint64 previous{};
        qint64 longest{};
        QTimer heartbeat;
        heartbeat.setTimerType(Qt::PreciseTimer);
        connect(&heartbeat, &QTimer::timeout, &window, [&] {
            const auto now = elapsed.elapsed();
            longest = std::max(longest, now - previous);
            previous = now;
        });
        heartbeat.start(5);
        QVERIFY(window.openLog(log));
        QTRY_VERIFY_WITH_TIMEOUT(open->isEnabled(), 15'000);
        const auto imported = elapsed.elapsed();
        QTRY_COMPARE_WITH_TIMEOUT(status->text(), all, 15'000);
        const auto analyzed = elapsed.elapsed();
        QCOMPARE(model->frameCount(), 1'000'000);
        QCOMPARE(model->rowCount(), 512);

        id->setText(QStringLiteral("1FFFFFFF"));
        apply->click();
        id->setText(QStringLiteral("F423F"));
        apply->click();
        QTRY_COMPARE(status->text(), one);
        QCOMPARE(model->sourceIndex(0), 999'999U);
        QCOMPARE(model->index(0, 0).data().toString(), expected_timestamp(999'999));
        verify_native_page(window, 999'999, 1);

        clear->click();
        QVERIFY(cancel->isEnabled());
        const auto cancel_start = elapsed.elapsed();
        cancel->click();
        QCOMPARE(model->frameCount(), 1);
        QVERIFY(status->text().contains(QStringLiteral("Analysis cancelled")));
        clear->click();
        QTRY_COMPARE(status->text(), all);
        const auto cancel_and_retry = elapsed.elapsed() - cancel_start;
        QVERIFY2(cancel_and_retry < 1000, "Cancellation and retry took more than a second");

        tabs->setCurrentIndex(1);
        QCOMPARE(stats->model()->rowCount(), 512);
        QCOMPARE(stats_page->maximum(), 1954);
        uia.clear();
        query_uia(window, QStringLiteral("statistics"), uia);
        QVERIFY2(uia.contains("rows=512 columns=15") && uia.contains("last=ok") && uia.contains("first=can0 end=can0"),
                 uia.constData());
        auto* accessible = QAccessible::queryAccessibleInterface(stats);
        QVERIFY(accessible && accessible->tableInterface());
        auto* cell = accessible->tableInterface()->cellAt(0, 0);
        QVERIFY(cell);
        const auto old = QAccessible::uniqueId(cell);
        stats_page->setValue(stats_page->maximum());
        QVERIFY(QAccessible::accessibleInterface(old) == nullptr);
        QCOMPARE(stats->model()->rowCount(), 64);
        QCOMPARE(stats->model()->index(63, 1).data().toString(), QStringLiteral("000F423F"));
        uia.clear();
        query_uia(window, QStringLiteral("statistics"), uia);
        QVERIFY2(uia.contains("rows=64 columns=15") && uia.contains("last=ok"), uia.constData());
        QVERIFY(QAccessible::isActive());
        tabs->setCurrentIndex(0);

        PROCESS_MEMORY_COUNTERS_EX baseline{};
        SIZE_T max_private{};
        SIZE_T max_working_set{};
        for (int round = 0; round < 10; ++round) {
            id->setText(QStringLiteral("1FFFFFFF"));
            apply->click();
            QTRY_COMPARE(status->text(), none);
            QCOMPARE(model->rowCount(), 0);
            clear->click();
            QTRY_COMPARE(status->text(), all);
            QCOMPARE(model->frameCount(), 1'000'000);
            if (round >= 2) {
                PROCESS_MEMORY_COUNTERS_EX memory{};
                QVERIFY(sample_process_memory(memory));
                if (round == 2) {
                    baseline = memory;
                }
                max_private = std::max(max_private, memory.PrivateUsage);
                max_working_set = std::max(max_working_set, memory.WorkingSetSize);
            }
        }
        heartbeat.stop();
        longest = std::max(longest, elapsed.elapsed() - previous);
        constexpr SIZE_T mib = 1024 * 1024;
        PROCESS_MEMORY_COUNTERS_EX memory{};
        QVERIFY(sample_process_memory(memory));
        const auto private_growth = max_private - baseline.PrivateUsage;
        const auto working_growth = max_working_set - baseline.WorkingSetSize;
        qInfo("Traffic 1M unique IDs: import %lld ms; search/statistics %lld ms; cancel and retry %lld ms; "
              "max GUI interval %lld ms; peak working set %llu bytes; growth after warmup %llu private / %llu resident bytes",
              imported, analyzed - imported, cancel_and_retry, longest,
              static_cast<unsigned long long>(memory.PeakWorkingSetSize), static_cast<unsigned long long>(private_growth),
              static_cast<unsigned long long>(working_growth));
        QVERIFY(longest <= 250);
        QVERIFY(memory.PeakWorkingSetSize <= 512 * mib);
        QVERIFY(private_growth <= 16 * mib && working_growth <= 32 * mib);

        apply->click();
        QVERIFY(cancel->isEnabled());
        QVERIFY(!window.close());
        QTRY_VERIFY_WITH_TIMEOUT(!window.isVisible(), 1000);
    }

    void exportControls()
    {
        using enum adw::desktop::ExportScope;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto original = dir.filePath(QStringLiteral("ログ_исходник.candump"));
        const auto golden = read_log(QDir::current().absoluteFilePath(QStringLiteral("can-export.candump")));
        QVERIFY(!golden.isEmpty() && write_log(original, golden));
        adw::desktop::MainWindow window;
        window.show();
        auto* full_action = window.findChild<QAction*>(QStringLiteral("exportFullAction"));
        auto* selection_action = window.findChild<QAction*>(QStringLiteral("exportSelectionAction"));
        auto* export_status = window.findChild<QLabel*>(QStringLiteral("exportStatus"));
        auto* analysis_status = window.findChild<QLabel*>(QStringLiteral("analysisStatus"));
        auto* payload = window.findChild<QLineEdit*>(QStringLiteral("filterPayload"));
        auto* apply = window.findChild<QPushButton*>(QStringLiteral("applyFilters"));
        QVERIFY(full_action && selection_action && export_status && analysis_status && payload && apply);
        QVERIFY(!full_action->isEnabled() && !selection_action->isEnabled());
        QVERIFY(window.openLog(original));
        QTRY_COMPARE(analysis_status->text(), QStringLiteral("Matches 5 of 5 frames"));
        QVERIFY(full_action->isEnabled() && !selection_action->isEnabled());

        const auto full = dir.filePath(QStringLiteral("全体.candump"));
        choose_export_path(window, *full_action, full);
        QTRY_VERIFY(export_status->text().startsWith(QStringLiteral("Saved 5 frames")));
        QCOMPARE(read_log(full), golden);

        payload->setText(QStringLiteral("AA55"));
        apply->click();
        QTRY_COMPARE(analysis_status->text(), QStringLiteral("Matches 1 of 5 frames"));
        QVERIFY(selection_action->isEnabled());
        payload->setText(QStringLiteral("AB")); // Draft text is not part of the applied result.
        const auto subset = dir.filePath(QStringLiteral("subset.candump"));
        choose_export_path(window, *selection_action, subset);
        QTRY_VERIFY(export_status->text().startsWith(QStringLiteral("Saved 1 frame to")));
        QCOMPARE(read_log(subset), QByteArray("(1700000000.123456781) can0 00000123#00017F80FEFFAA55\n"));

        QVERIFY(window.exportLog(original, full_log));
        QTRY_VERIFY(export_status->text().startsWith(QStringLiteral("Export failed.")));
        QVERIFY(export_status->text().contains(QStringLiteral("already exists")));
        QCOMPARE(read_log(original), golden);

        payload->setText(QStringLiteral("DEAD"));
        apply->click();
        QTRY_COMPARE(analysis_status->text(), QStringLiteral("Matches 0 of 5 frames"));
        QVERIFY(selection_action->isEnabled());
        const auto empty = dir.filePath(QStringLiteral("empty.candump"));
        QVERIFY(window.exportLog(empty, applied_selection));
        QVERIFY(export_status->text().contains(QStringLiteral("empty CAN log")));
        QTRY_VERIFY(export_status->text().startsWith(QStringLiteral("Saved 0 frames")));
        QVERIFY(QFileInfo::exists(empty));
        QCOMPARE(QFileInfo(empty).size(), 0);

        const auto next_source = dir.filePath(QStringLiteral("other.candump"));
        const auto captured = dir.filePath(QStringLiteral("captured.candump"));
        QVERIFY(write_log(next_source, "(1.000000000) can1 7FF#01\n"));
        QVERIFY(window.exportLog(captured, full_log));
        QVERIFY(!window.exportLog(full, full_log));
        QVERIFY(window.openLog(next_source));
        QTRY_COMPARE(analysis_status->text(), QStringLiteral("Matches 1 of 1 frames"));
        QTRY_VERIFY(export_status->text().startsWith(QStringLiteral("Saved 5 frames")));
        QCOMPARE(read_log(captured), golden);
        QVERIFY(export_status->toolTip().contains(QDir::toNativeSeparators(original)));
        QVERIFY(!selection_action->isEnabled());
        QCOMPARE(read_log(original), golden);
    }

    void exportNativeDialog()
    {
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("windows"));
        adw::desktop::MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* action = window.findChild<QAction*>(QStringLiteral("exportFullAction"));
        auto* status = window.findChild<QLabel*>(QStringLiteral("exportStatus"));
        QVERIFY(action && status);
        QVERIFY(window.openLog(QDir::current().absoluteFilePath(QStringLiteral("can-export.candump"))));
        QTRY_VERIFY(action->isEnabled());
        NativeSaveDialog native{reinterpret_cast<HWND>(window.winId()), GetCurrentProcessId()};
        std::jthread observer([&native](std::stop_token stop) {
            using namespace std::chrono_literals;
            const auto deadline = std::chrono::steady_clock::now() + 4s;
            while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
                EnumWindows(NativeSaveDialog::find, reinterpret_cast<LPARAM>(&native));
                if (native.dialog) {
                    PostMessageW(native.dialog, WM_CLOSE, 0, 0);
                    return;
                }
                std::this_thread::sleep_for(15ms);
            }
        });
        QTimer watchdog;
        watchdog.setSingleShot(true);
        connect(&watchdog, &QTimer::timeout, &window, [] {
            if (auto* dialog = qobject_cast<QFileDialog*>(qApp->activeModalWidget())) {
                dialog->reject();
            }
        });
        watchdog.start(5000);
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, false);
        action->trigger();
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        observer.request_stop();
        observer.join();
        QVERIFY2(native.dialog && native.export_title, "Native Windows Save dialog was not observed");
        QVERIFY(status->text().isEmpty());
        QVERIFY(action->isEnabled());
    }

    void exportLoad()
    {
        using enum adw::desktop::ExportScope;
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("windows"));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto source = dir.filePath(QStringLiteral("million.candump"));
        QVERIFY(write_unique_id_log(source, 1'000'000));
        adw::desktop::MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* status = window.findChild<QLabel*>(QStringLiteral("exportStatus"));
        auto* analysis_status = window.findChild<QLabel*>(QStringLiteral("analysisStatus"));
        auto* progress = window.findChild<QProgressBar*>(QStringLiteral("exportProgress"));
        auto* cancel = window.findChild<QPushButton*>(QStringLiteral("cancelExport"));
        auto* iface = window.findChild<QLineEdit*>(QStringLiteral("filterInterface"));
        auto* id = window.findChild<QLineEdit*>(QStringLiteral("filterId"));
        auto* apply = window.findChild<QPushButton*>(QStringLiteral("applyFilters"));
        auto* applied = window.findChild<QAction*>(QStringLiteral("exportSelectionAction"));
        auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        auto* stats = window.findChild<QTableView*>(QStringLiteral("statisticsTable"));
        auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("trafficTabs"));
        auto* page = window.findChild<QSpinBox*>(QStringLiteral("framePage"));
        auto* stats_page = window.findChild<QSpinBox*>(QStringLiteral("statisticsPage"));
        QVERIFY(status && analysis_status && progress && cancel && iface && id && apply && applied && table && stats
                && tabs && page && stats_page);
        auto* model = dynamic_cast<adw::desktop::CanFrameTableModel*>(table->model());
        QVERIFY(model);
        const auto million = QLocale().toString(1'000'000);
        QVERIFY(window.openLog(source));
        QTRY_COMPARE_WITH_TIMEOUT(analysis_status->text(), QStringLiteral("Matches %1 of %1 frames").arg(million), 12000);
        iface->setText(QStringLiteral("can0"));
        apply->click();
        QTRY_VERIFY(applied->isEnabled());
        QCOMPARE(model->frameCount(), 1'000'000);
        page->setValue(page->maximum());
        QCOMPARE(model->rowCount(), 64);
        verify_native_page(window, 999'936, 64);
        tabs->setCurrentIndex(1);
        QVERIFY(QAccessible::isActive());
        QCOMPARE(stats->model()->rowCount(), 512);
        QByteArray uia;
        query_uia(window, QStringLiteral("statistics"), uia);
        QVERIFY2(uia.contains("rows=512 columns=15") && uia.contains("last=ok"), uia.constData());
        tabs->setCurrentIndex(0);

        const auto full = dir.filePath(QStringLiteral("applied-million.candump"));
        QElapsedTimer elapsed;
        elapsed.start();
        qint64 longest{}, previous{};
        QTimer heartbeat;
        heartbeat.setTimerType(Qt::PreciseTimer);
        connect(&heartbeat, &QTimer::timeout, &window, [&] {
            const auto now = elapsed.elapsed();
            longest = std::max(longest, now - previous);
            previous = now;
        });
        heartbeat.start(5);
        QVERIFY(window.exportLog(full, applied_selection));
        QVERIFY(progress->isVisible() && cancel->isEnabled());
        QCOMPARE(progress->maximum(), 1'000'000);
        QVERIFY(!applied->isEnabled());
        page->setValue(2);
        QCOMPARE(model->sourceIndex(0), 512U);
        tabs->setCurrentIndex(1);
        stats_page->setValue(stats_page->maximum());
        QCOMPARE(stats->model()->rowCount(), 64);
        QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith(QStringLiteral("Saved %1 frames").arg(million)), 12000);
        const auto write_ms = elapsed.elapsed();
        heartbeat.stop();
        longest = std::max(longest, write_ms - previous);
        QVERIFY2(longest <= 250, "GUI heartbeat was stalled while exporting");
        QVERIFY(same_files(source, full));
        QCOMPARE(QFileInfo(full).size(), 42'000'000);
        QVERIFY(QFile::remove(full));
        tabs->setCurrentIndex(0);

        const auto cancelled = dir.filePath(QStringLiteral("cancelled.candump"));
        elapsed.restart();
        QVERIFY(window.exportLog(cancelled, full_log));
        cancel->click();
        QTRY_COMPARE_WITH_TIMEOUT(status->text(), QStringLiteral("Export cancelled."), 1000);
        const auto cancel_ms = elapsed.elapsed();
        QVERIFY(!QFileInfo::exists(cancelled));

        PROCESS_MEMORY_COUNTERS_EX baseline{};
        SIZE_T max_private{}, max_resident{};
        for (int run = 0; run < 6; ++run) {
            const auto path = dir.filePath(QStringLiteral("repeated-%1.candump").arg(run));
            QVERIFY(window.exportLog(path, full_log));
            QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith(QStringLiteral("Saved %1 frames").arg(million)), 12000);
            QCOMPARE(QFileInfo(path).size(), 42'000'000);
            QVERIFY(QFile::remove(path));
            if (run >= 1) {
                PROCESS_MEMORY_COUNTERS_EX snapshot{};
                QVERIFY(sample_process_memory(snapshot));
                if (run == 1) {
                    baseline = snapshot;
                }
                max_private = std::max(max_private, snapshot.PrivateUsage);
                max_resident = std::max(max_resident, snapshot.WorkingSetSize);
            }
        }
        id->setText(QStringLiteral("F423F"));
        apply->click();
        QTRY_COMPARE(analysis_status->text(), QStringLiteral("Matches 1 of %1 frames").arg(million));
        const auto single = dir.filePath(QStringLiteral("one-of-a-million.candump"));
        QVERIFY(window.exportLog(single, applied_selection));
        QTRY_VERIFY(status->text().startsWith(QStringLiteral("Saved 1 frame to")));
        QCOMPARE(read_log(single), QByteArray("(1700000000.996999003) can0 000F423F#AABB\n"));
        QVERIFY(QFile::remove(single));
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden), QStringList{QStringLiteral("million.candump")});

        PROCESS_MEMORY_COUNTERS_EX memory{};
        QVERIFY(sample_process_memory(memory));
        const auto private_growth = max_private - baseline.PrivateUsage;
        const auto resident_growth = max_resident - baseline.WorkingSetSize;
        constexpr SIZE_T mib = 1024 * 1024;
        qInfo("Export 1M: 42000000 bytes, %lld ms; cancel %lld ms; max GUI interval %lld ms; "
              "peak working set %llu bytes; repeat growth %llu private / %llu resident bytes",
              write_ms, cancel_ms, longest, static_cast<unsigned long long>(memory.PeakWorkingSetSize),
              static_cast<unsigned long long>(private_growth), static_cast<unsigned long long>(resident_growth));
        QVERIFY(memory.PeakWorkingSetSize <= 512 * mib && private_growth <= 16 * mib && resident_growth <= 32 * mib);
        QVERIFY(QAccessible::isActive());

        const auto closing = dir.filePath(QStringLiteral("closed-while-exporting.candump"));
        QVERIFY(window.exportLog(closing, full_log));
        QVERIFY(!window.close());
        QTRY_VERIFY_WITH_TIMEOUT(!window.isVisible(), 1000);
        QVERIFY(!QFileInfo::exists(closing));
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden), QStringList{QStringLiteral("million.candump")});
    }

    void shortcutFocusRecovery()
    {
        using namespace adw::test;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("focus-pagination.candump"));
        QVERIFY(write_synthetic_log(log, 1025));

        adw::desktop::MainWindow window;
        const auto exposure = show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        QVERIFY(table);
        auto* model = dynamic_cast<adw::desktop::CanFrameTableModel*>(table->model());
        QVERIFY(model);
        QVERIFY(window.openLog(log));
        QTRY_COMPARE_WITH_TIMEOUT(model->frameCount(), 1025, 5000);
        QCOMPARE(model->firstRow(), 0);

        QVERIFY2(prepare_native_focus(window, *table), qPrintable(native_focus_details(window, *table)));
        const auto normal = next_page_with_shortcut(window, *table, *model, 512);
        QVERIFY2(normal.isEmpty(), qPrintable(normal));

        QWidget interruption;
        interruption.setObjectName(QStringLiteral("focusInterruption"));
        interruption.setWindowTitle(QStringLiteral("ADW test focus interruption"));
        const auto other_exposure = show_native_window(interruption);
        QVERIFY2(other_exposure.isEmpty(), qPrintable(other_exposure));
        QVERIFY2(activate_native_window(interruption), qPrintable(native_focus_details(window, *table)));
        QVERIFY2(!qt_window_active(window) && !table->hasFocus(), qPrintable(native_focus_details(window, *table)));
        // Direct delivery reproduces the old test's input while the shortcut context is inactive.
        QTest::keyClick(table, Qt::Key_PageDown, Qt::ControlModifier);
        QVERIFY2(qt_window_active(interruption) && model->firstRow() == 512,
                 qPrintable(QStringLiteral("Inactive Ctrl+PageDown moved to firstRow=%1. %2")
                      .arg(model->firstRow()).arg(native_focus_details(window, *table))));

        QVERIFY2(prepare_native_focus(window, *table), qPrintable(native_focus_details(window, *table)));
        const auto recovered = next_page_with_shortcut(window, *table, *model, 1024);
        QVERIFY2(recovered.isEmpty(), qPrintable(recovered));
        qInfo("Ctrl+PageDown: active firstRow=512, inactive firstRow=512, recovered firstRow=1024");
    }

    void loadAndClose()
    {
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("windows"));
        const HANDLE job = CreateJobObjectW(nullptr, nullptr);
        QVERIFY(job != nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        limit.ProcessMemoryLimit = 640ULL * 1024 * 1024;
        const bool capped = SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit))
            && AssignProcessToJobObject(job, GetCurrentProcess());
        CloseHandle(job);
        QVERIFY2(capped, "Could not bound addressable memory for the UIA regression test");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("synthetic-load.candump"));
        QVERIFY(write_synthetic_log(log, 1'000'000));

        adw::desktop::MainWindow window;
        window.show();
        auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        auto* page = window.findChild<QSpinBox*>(QStringLiteral("framePage"));
        auto* open = window.findChild<QAction*>(QStringLiteral("openLogAction"));
        QVERIFY(table && page && open);
        auto* model = dynamic_cast<adw::desktop::CanFrameTableModel*>(table->model());
        QVERIFY(model);
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QByteArray uia;
        query_uia(window, QStringLiteral("grid"), uia);
        QVERIFY2(uia.contains("rows=0 columns=6"), uia.constData());
        QVERIFY(QAccessible::isActive());

        QElapsedTimer elapsed;
        elapsed.start();
        qint64 previous{};
        qint64 longest{};
        int ticks{};
        QTimer heartbeat;
        heartbeat.setTimerType(Qt::PreciseTimer);
        connect(&heartbeat, &QTimer::timeout, &window, [&] {
            const auto now = elapsed.elapsed();
            longest = std::max(longest, now - previous);
            previous = now;
            ++ticks;
        });
        heartbeat.start(5);
        QVERIFY(window.openLog(log));
        QTRY_COMPARE_WITH_TIMEOUT(model->frameCount(), 1'000'000, 15'000);
        const auto initial_ms = elapsed.elapsed();
        QCOMPARE(model->rowCount(), 512);
        QVERIFY(QAccessible::isActive());
        QVERIFY(!table->selectionModel()->hasSelection());
        query_uia(window, QStringLiteral("inspect"), uia);
        QVERIFY2(uia.contains("rows=512 columns=6") && uia.contains("last=ok")
            && uia.contains("first=" + expected_timestamp(0).toLatin1())
            && uia.contains("end=" + expected_timestamp(511).toLatin1()), uia.constData());
        QTest::qWait(450); // Stay in the event loop after publication and native UIA traversal.

        QVERIFY2(adw::test::prepare_native_focus(window, *table),
                 qPrintable(adw::test::native_focus_details(window, *table)));
        const auto last = model->index(511, 0);
        table->scrollTo(last);
        table->setCurrentIndex(last);
        QVERIFY(table->visualRect(last).intersects(table->viewport()->rect()));
        QTest::keyClick(table, Qt::Key_Up);
        QCOMPARE(table->currentIndex().row(), 510);
        QVERIFY(table->selectionModel()->isRowSelected(510, {}));
        const auto navigation = next_page_with_shortcut(window, *table, *model, 512);
        QVERIFY2(navigation.isEmpty(), qPrintable(navigation));

        page->setValue(page->maximum());
        QCOMPARE(model->firstRow(), 999'936);
        QCOMPARE(model->rowCount(), 64);
        QCOMPARE(model->data(model->index(63, 0)).toString(), expected_timestamp(999'999));
        query_uia(window, QStringLiteral("inspect"), uia);
        QVERIFY2(uia.contains("rows=64 columns=6") && uia.contains("last=ok")
            && uia.contains("first=" + expected_timestamp(999'936).toLatin1())
            && uia.contains("end=" + expected_timestamp(999'999).toLatin1()), uia.constData());

        const auto again_start = elapsed.elapsed();
        QVERIFY(window.openLog(log));
        QCOMPARE(model->firstRow(), 999'936);
        QTRY_VERIFY_WITH_TIMEOUT(open->isEnabled(), 15'000);
        const auto again_ms = elapsed.elapsed() - again_start;
        QCOMPARE(model->frameCount(), 1'000'000);
        QCOMPARE(model->firstRow(), 0);
        query_uia(window, QStringLiteral("inspect"), uia);
        QVERIFY2(uia.contains("rows=512 columns=6") && uia.contains("last=ok"), uia.constData());
        QTest::qWait(450);
        QCOMPARE(QAccessible::isActive(), true);

        heartbeat.stop();
        longest = std::max(longest, elapsed.elapsed() - previous);
        PROCESS_MEMORY_COUNTERS memory{};
        QVERIFY(GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)));
        qInfo("Windows UIA with 1000000 distinct frames: first %lld ms, reimport %lld ms, "
              "max GUI interval %lld ms, peak working set %llu bytes",
              initial_ms, again_ms, longest, static_cast<unsigned long long>(memory.PeakWorkingSetSize));
        QVERIFY(memory.PeakWorkingSetSize <= 512ULL * 1024 * 1024);
        QVERIFY(ticks > 10);
        QVERIFY2(longest <= 250, "The GUI event loop exceeded the 250 ms responsiveness target");

        elapsed.restart();
        QVERIFY(window.openLog(log));
        QVERIFY(!window.close());
        QVERIFY(window.isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!window.isVisible(), 1'000);
        qInfo("Cancel and close: %lld ms", elapsed.elapsed());
        QVERIFY(elapsed.elapsed() <= 1'000);
    }
};

} // namespace

int main(int argc, char** argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    DesktopMonitorTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "desktop_monitor_test.moc"
