#include "bolt_fixture.hpp"
#include "can_frame_table_model.hpp"
#include "dbc_profile_panel.hpp"
#include "main_window.hpp"
#include "native_test_window.hpp"
#include "signal_inspector_provenance_fixture.hpp"

#include <QAccessible>
#include <QAction>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QSplitter>
#include <QTabWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <iterator>
#include <memory>
#include <stdexcept>

namespace {

using namespace adw;

bool write(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
}

QByteArray read(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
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

struct Inspector {
    explicit Inspector(const QWidget& window)
        : frames(widget<QTableView>(window, "frameTable")), table(widget<QTableView>(window, "dbcSignalTable")),
          source(widget<QLineEdit>(window, "signalSourceFrame")), message(widget<QLineEdit>(window, "signalSourceMessage")),
          status(widget<QLabel>(window, "signalFrameStatus")), bind(widget<QPushButton>(window, "bindDbcInterface")),
          loadStatus(widget<QLabel>(window, "dbcLoadStatus")), analysis(widget<QLabel>(window, "analysisStatus"))
    {
    }

    QString cell(int row, int column) const
    {
        return table.model()->index(row, column).data().toString();
    }

    QTableView& frames;
    QTableView& table;
    QLineEdit& source;
    QLineEdit& message;
    QLabel& status;
    QPushButton& bind;
    QLabel& loadStatus;
    QLabel& analysis;
};

QString load_profile(desktop::MainWindow& window, const QString& path, qint64* elapsed_ns = nullptr)
{
    auto* panel = window.findChild<desktop::DbcProfilePanel*>();
    QSignalSpy completed(panel, &desktop::DbcProfilePanel::becameIdle);
    QElapsedTimer timer;
    timer.start();
    if (!window.openDbc(path) || (completed.isEmpty() && !completed.wait(10000))) {
        return QStringLiteral("DBC load timed out");
    }
    if (elapsed_ns) {
        *elapsed_ns = timer.nsecsElapsed();
    }
    return widget<QLabel>(window, "dbcLoadStatus").text();
}

bool memory(PROCESS_MEMORY_COUNTERS_EX& result)
{
    return GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&result), sizeof(result));
}

QByteArray native_uia(QWidget& window, const QString& operation)
{
    QProcess probe;
    probe.setProcessChannelMode(QProcess::MergedChannels);
    probe.start(QCoreApplication::applicationDirPath() + QStringLiteral("/adw_windows_uia_probe.exe"),
        {QString::number(static_cast<qulonglong>(window.winId())), operation});
    QElapsedTimer timeout;
    timeout.start();
    while (probe.state() != QProcess::NotRunning && timeout.elapsed() < 5000) {
        QCoreApplication::processEvents();
        probe.waitForFinished(10);
    }
    if (probe.state() != QProcess::NotRunning) {
        probe.kill();
        probe.waitForFinished(1000);
    }
    const auto output = probe.readAll();
    if (probe.exitStatus() != QProcess::NormalExit || probe.exitCode() != 0) {
        return "UIA probe failed: " + output;
    }
    return output;
}

const QByteArray status_profile = R"DBC(BO_ 291 StandardValue: 8 N
 SG_ Unsigned : 0|64@1+ (1,0) [0|1] "count" N
BO_ 2147483939 ExtendedValue: 8 N
 SG_ Signed : 0|64@1- (1,0) [-1|1] "count" N
BO_ 292 Labels: 5 N
 SG_ State : 0|8@1+ (1,0) [0|255] "" N
 SG_ FloatSignal : 8|32@1+ (1,0) [0|10] "" N
BO_ 293 Multiplexed: 1 N
 SG_ Selector M : 0|1@1+ (1,0) [0|1] "" N
BO_ 295 Normal: 1 N
 SG_ Valid : 0|8@1+ (2,0) [0|500] "kPa" N
VAL_ 292 State 254 "Not available";
SIG_VALTYPE_ 292 FloatSignal : 1;
)DBC";

} // namespace

class DesktopSignalInspectorTest final : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void bindingMnemonics()
    {
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("windows"));
        struct Binding {
            const char* interfaceName;
            const char* buttonText;
        };
        constexpr Binding bindings[]{
            {"can0&1", "Bind to can0&&1"},
            {"can01", "Bind to can01"},
            {"can&test", "Bind to can&&test"},
            {"can&&test", "Bind to can&&&&test"},
            {"can0", "Bind to can0"},
            {"canEnd&", "Bind to canEnd&&"},
        };
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto log = dir.filePath(QStringLiteral("interfaces.candump"));
        const auto dbc = dir.filePath(QStringLiteral("interfaces.dbc"));
        QByteArray frames;
        for (const auto& binding : bindings) {
            frames += QByteArray("(1.000000000) ") + binding.interfaceName + " 127#05\n";
        }
        QVERIFY(write(log, frames));
        QVERIFY(write(dbc, status_profile));
        desktop::MainWindow window;
        const auto windowIssue = adw::test::show_native_window(window);
        QVERIFY2(windowIssue.isEmpty(), qPrintable(windowIssue));
        Inspector ui(window);
        auto* panel = window.findChild<desktop::DbcProfilePanel*>();
        QVERIFY(panel);
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(ui.analysis.text(), QStringLiteral("Matches 6 of 6 frames"));
        QVERIFY(load_profile(window, dbc).startsWith(QStringLiteral("DBC loaded")));

        // Capture both names before asserting so a regression records the actual UIA collision.
        QStringList nativeNames;
        for (int row = 0; row < static_cast<int>(std::size(bindings)); ++row) {
            ui.frames.selectRow(row);
            auto uia = native_uia(window, QStringLiteral("binding"));
            uia.replace("\r\n", "\n");
            qInfo().noquote() << bindings[row].interfaceName << QString::fromLatin1(uia.trimmed());
            nativeNames.push_back(QString::fromLatin1(uia));
        }
        for (int row = 0; row < static_cast<int>(std::size(bindings)); ++row) {
            ui.frames.selectRow(row);
            const auto name = QString::fromLatin1(bindings[row].interfaceName);
            const auto expected = QStringLiteral("Bind to ") + name;
            QCOMPARE(nativeNames[row], QStringLiteral("name=%1\naccelerator=\naccess=\n").arg(expected));
            auto* accessible = QAccessible::queryAccessibleInterface(&ui.bind);
            QVERIFY(accessible);
            QCOMPARE(accessible->text(QAccessible::Name), expected);
            QCOMPARE(ui.bind.text(), QString::fromLatin1(bindings[row].buttonText));
            QVERIFY(ui.bind.shortcut().isEmpty());
            QVERIFY(ui.bind.isEnabled());
            QCOMPARE(ui.frames.model()->index(row, 1).data().toString(), name);
            QVERIFY(ui.source.text().contains(QStringLiteral(" · %1 · Standard").arg(name)));
            QVERIFY(!panel->boundProfile(name));
            QTest::keyClick(&ui.frames, Qt::Key_1, Qt::AltModifier);
            QTest::keyClick(&ui.frames, Qt::Key_T, Qt::AltModifier);
            QVERIFY(!panel->boundProfile(name));
            ui.bind.click();
            QVERIFY(panel->boundProfile(name));
            for (const auto& other : bindings) {
                if (const auto otherName = QString::fromLatin1(other.interfaceName); otherName != name) {
                    QVERIFY(!panel->boundProfile(otherName));
                }
            }
            QCOMPARE(ui.status.text(), QStringLiteral("Decoded"));
            QCOMPARE(ui.cell(0, 2), QStringLiteral("10"));
        }
    }

    void provenanceDoesNotTruncate_data()
    {
        adw::test::add_provenance_lengths();
    }

    void provenanceDoesNotTruncate()
    {
        QFETCH(int, length);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(QStringLiteral("provenance.dbc"));
        const auto replacement = dir.filePath(QStringLiteral("replacement.dbc"));
        const auto log = dir.filePath(QStringLiteral("source.candump"));
        const auto name = adw::test::provenance_name(length);
        const auto newName = adw::test::provenance_name(length, QLatin1Char('b'));
        const auto definition = "BO_ 291 " + name.toLatin1() + ": 1 N";
        if (length > 33000) {
            QCOMPARE(definition.size(), 65536);
        }
        QVERIFY(write(dbc, adw::test::provenance_profile(definition) +
            "BO_ 292 Other: 1 N\n SG_ Value : 0|8@1+ (1,0) [0|255] \"\" N\n"));
        QVERIFY(write(replacement, "\n" + adw::test::provenance_profile("BO_ 291 " + newName.toLatin1() + ": 1 N")));
        QVERIFY(write(log, "(1.000000001) can0 123#01\n(2.000000001) can0 124#02\n"));
        desktop::MainWindow window;
        const auto windowIssue = adw::test::show_native_window(window);
        QVERIFY2(windowIssue.isEmpty(), qPrintable(windowIssue));
        Inspector ui(window);
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(ui.analysis.text(), QStringLiteral("Matches 2 of 2 frames"));
        QVERIFY(load_profile(window, dbc).startsWith(QStringLiteral("DBC loaded")));
        ui.frames.selectRow(0);
        const auto originalWidth = window.width();
        ui.bind.click();
        QCOMPARE(ui.status.text(), QStringLiteral("Decoded"));
        QVERIFY(ui.message.isVisible());
        QVERIFY2(ui.message.text() == name, qPrintable(QStringLiteral(
            "Expected %1 name characters, read %2; old DBC line suffix present: %3")
            .arg(length).arg(ui.message.text().size()).arg(ui.message.text().endsWith(QStringLiteral("DBC line 3")))));
        auto& sourceLine = widget<QLineEdit>(window, "signalDbcSourceLine");
        auto& details = widget<QPushButton>(window, "toggleSignalFrameDetails");
        QVERIFY(!sourceLine.isVisible() && details.isEnabled());
        details.click();
        QVERIFY(sourceLine.isVisible());
        QCOMPARE(sourceLine.text(), QStringLiteral("3"));
        QCOMPARE(window.width(), originalWidth);
        QVERIFY(ui.message.width() < originalWidth);

        auto* accessibleName = QAccessible::queryAccessibleInterface(&ui.message);
        auto* accessibleLine = QAccessible::queryAccessibleInterface(&sourceLine);
        QVERIFY(accessibleName && accessibleLine);
        auto* text = accessibleName->textInterface();
        QVERIFY(text);
        QCOMPARE(text->characterCount(), length);
        QVERIFY(text->text(0, length) == name);
        QVERIFY(accessibleName->text(QAccessible::Value) == name);
        QCOMPARE(accessibleLine->text(QAccessible::Value), QStringLiteral("3"));

        ui.message.selectAll();
        QVERIFY(ui.message.selectedText() == name);

        ui.frames.selectRow(1);
        QCOMPARE(ui.message.text(), QStringLiteral("Other"));
        QCOMPARE(sourceLine.text(), QStringLiteral("5"));
        ui.frames.selectRow(0);
        QVERIFY(ui.message.text() == name);
        QCOMPARE(sourceLine.text(), QStringLiteral("3"));

        QVERIFY(load_profile(window, replacement).startsWith(QStringLiteral("DBC loaded")));
        QCOMPARE(ui.status.text(), QStringLiteral("Missing Profile"));
        QVERIFY(ui.message.text().isEmpty() && sourceLine.text().isEmpty());
        ui.bind.click();
        QVERIFY(ui.message.text() == newName);
        QCOMPARE(sourceLine.text(), QStringLiteral("4"));
        QVERIFY(accessibleName->text(QAccessible::Value) == newName);
        QCOMPARE(accessibleLine->text(QAccessible::Value), QStringLiteral("4"));
        ui.message.selectAll();
        QVERIFY(ui.message.selectedText() == newName);

        ui.frames.clearSelection();
        QVERIFY(ui.message.text().isEmpty());
        QVERIFY(sourceLine.text().isEmpty());
    }

    void selectionAndStatuses()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(QStringLiteral("signals.dbc"));
        const auto changed = dir.filePath(QStringLiteral("replacement.dbc"));
        const auto log = dir.filePath(QStringLiteral("frames.candump"));
        const auto newLog = dir.filePath(QStringLiteral("new.candump"));
        const auto exported = dir.filePath(QStringLiteral("unchanged.candump"));
        QVERIFY(write(dbc, status_profile));
        QByteArray replacement = status_profile;
        replacement.replace("Not available", "Different label");
        QVERIFY(write(changed, replacement));
        const QByteArray first = "(5.000000003) can0 123#FFFFFFFFFFFFFFFF\n";
        const QByteArray rest =
            "(5.000000001) can0 00000123#0000000000000080\n"
            "(5.000000005) can1 123#FFFFFFFFFFFFFFFF\n"
            "(5.000000007) can0 124#FE00000000\n"
            "(5.000000009) can0 125#01\n"
            "(5.000000011) can0 126#02\n"
            "(5.000000013) can0 123#01\n"
            "(5.000000015) can0 127#0102\n";
        QVERIFY(write(log, first + "malformed\n" + rest));
        QVERIFY(write(newLog, "(8.000000001) can0 127#05\n"));
        desktop::MainWindow window;
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        Inspector ui(window);
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(ui.analysis.text(), QStringLiteral("Matches 8 of 8 frames"));
        QVERIFY(load_profile(window, dbc).startsWith(QStringLiteral("DBC loaded")));
        ui.frames.selectRow(0);
        QCOMPARE(ui.status.text(), QStringLiteral("Missing Profile"));
        const auto expected_source = QStringLiteral("Frame 1 · Line 1 · can0 · Standard 123 · 5.000000003 s");
        QVERIFY(ui.source.text().contains(expected_source));
        ui.bind.click();
        QCOMPARE(ui.status.text(), QStringLiteral("Decoded"));
        QCOMPARE(ui.message.text(), QStringLiteral("StandardValue"));
        QCOMPARE(widget<QLineEdit>(window, "signalDbcSourceLine").text(), QStringLiteral("1"));
        QCOMPARE(ui.cell(0, 0), QStringLiteral("Unsigned"));
        QCOMPARE(ui.cell(0, 1), QStringLiteral("18446744073709551615"));
        QCOMPARE(ui.cell(0, 3), QStringLiteral("count"));
        auto& source_button = widget<QPushButton>(window, "goToSignalSource");
        QVERIFY(source_button.isVisible() && source_button.isEnabled());
        const auto source_selected = [&] {
            const auto current = ui.frames.currentIndex();
            return current.row() == 0 && ui.frames.selectionModel()->isRowSelected(0, {})
                && current.model()->headerData(current.row(), Qt::Vertical).toUInt() == 1
                && ui.source.text().contains(expected_source);
        };
        const auto focus_details = [&] {
            return QStringLiteral("%1 inspectorSource=%2")
                .arg(test::native_focus_details(window, ui.frames), ui.source.text());
        };
        {
            QWidget interruption;
            interruption.setObjectName(QStringLiteral("focusInterruption"));
            interruption.setWindowTitle(QStringLiteral("ADW test focus interruption"));
            for (const bool recovered : {false, true}) {
                if (recovered) {
                    const auto other_exposure = test::show_native_window(interruption);
                    QVERIFY2(other_exposure.isEmpty(), qPrintable(other_exposure));
                    QVERIFY2(test::activate_native_window(interruption), qPrintable(focus_details()));
                    QVERIFY2(!test::qt_window_active(window) && !ui.frames.hasFocus(), qPrintable(focus_details()));
                    source_button.click(); // A programmatic click can leave the right row selected in an inactive window.
                    QVERIFY2(test::qt_window_active(interruption) && source_selected() && !ui.frames.hasFocus(),
                             qPrintable(focus_details()));
                }
                QVERIFY2(test::prepare_native_focus(window, source_button), qPrintable(focus_details()));
                QTest::keyClick(&source_button, Qt::Key_Space);
                QVERIFY2(QTest::qWaitFor([&] { return test::native_widget_has_focus(window, ui.frames); }, 2000),
                         qPrintable(QStringLiteral("Go to Source Frame did not focus the table. %1").arg(focus_details())));
                QVERIFY2(source_selected(),
                         qPrintable(QStringLiteral("Go to Source Frame selected the wrong source. %1").arg(focus_details())));
            }
        }
        qInfo("Go to Source Frame: frame 1 selected, no table focus while inactive, table focus restored by the action");
        QTest::keyClick(&ui.frames, Qt::Key_Down);
        QCOMPARE(ui.message.text(), QStringLiteral("ExtendedValue"));
        QCOMPARE(widget<QLineEdit>(window, "signalDbcSourceLine").text(), QStringLiteral("3"));
        QCOMPARE(ui.cell(0, 1), QStringLiteral("-9223372036854775808"));
        QVERIFY(ui.source.text().contains(QStringLiteral("Frame 2 · Line 3 · can0 · Extended 00000123")));
        QVERIFY(ui.source.text().contains(QStringLiteral("Relative -0.000000002 s · Data 00 00 00 00 00 00 00 80")));

        ui.frames.selectRow(2);
        QCOMPARE(ui.status.text(), QStringLiteral("Missing Profile"));
        QCOMPARE(ui.table.model()->rowCount(), 0);
        ui.frames.selectRow(3);
        QCOMPARE(ui.cell(0, 1), QStringLiteral("254"));
        QCOMPARE(ui.cell(0, 2), QStringLiteral("—"));
        QCOMPARE(ui.cell(0, 4), QStringLiteral("Not available"));
        QCOMPARE(ui.cell(0, 5), QStringLiteral("Unavailable Value (DBC label)"));
        QCOMPARE(ui.cell(1, 5), QStringLiteral("Unsupported Signal"));
        QCOMPARE(ui.cell(1, 1), QStringLiteral("—"));
        QCOMPARE(ui.cell(1, 2), QStringLiteral("—"));
        QVERIFY(load_profile(window, changed).startsWith(QStringLiteral("DBC loaded")));
        QCOMPARE(ui.status.text(), QStringLiteral("Missing Profile"));
        QCOMPARE(ui.table.model()->rowCount(), 0);
        ui.bind.click();
        QCOMPARE(ui.cell(0, 4), QStringLiteral("Different label"));

        const QStringList statuses{QStringLiteral("Unsupported Message"), QStringLiteral("Unknown Message"),
            QStringLiteral("Short Payload"), QStringLiteral("Invalid Data (payload length mismatch)")};
        for (qsizetype i = 0; i < statuses.size(); ++i) {
            ui.frames.selectRow(4 + static_cast<int>(i));
            QCOMPARE(ui.status.text(), statuses.at(i));
            QCOMPARE(ui.table.model()->rowCount(), 0);
            if (statuses.at(i) == QStringLiteral("Short Payload")) {
                const auto& hint = widget<QLabel>(window, "signalProfileHint");
                QCOMPARE(hint.text(), QStringLiteral("Payload has 1 of the 8 bytes required by the DBC message."));
            }
        }
        QVERIFY(window.exportLog(exported, desktop::ExportScope::full_log));
        QTRY_COMPARE(read(exported), first + rest);
        QVERIFY(window.openLog(newLog));
        QTRY_COMPARE(ui.analysis.text(), QStringLiteral("Matches 1 of 1 frames"));
        QCOMPARE(ui.status.text(), QStringLiteral("No Frame Selected"));
        QVERIFY(ui.source.text().isEmpty() && ui.message.text().isEmpty());
        ui.frames.selectRow(0);
        QCOMPARE(ui.status.text(), QStringLiteral("Missing Profile"));
        ui.bind.click();
        QCOMPARE(ui.cell(0, 2), QStringLiteral("10"));
        QCOMPARE(ui.cell(0, 3), QStringLiteral("kPa"));
    }

    void filteredPagesAndSelectionReset()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(QStringLiteral("pages.dbc"));
        const auto log = dir.filePath(QStringLiteral("pages.candump"));
        QVERIFY(write(dbc, status_profile));
        QByteArray bytes;
        for (int i = 0; i < 1030; ++i) {
            bytes += "(1." + QByteArray::number(i).rightJustified(9, '0') + ") can0 ";
            bytes += i % 2 == 0 ? "127#05\n" : "123#FFFFFFFFFFFFFFFF\n";
        }
        QVERIFY(write(log, bytes));
        desktop::MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        Inspector ui(window);
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(ui.analysis.text(), QStringLiteral("Matches %1 of %1 frames").arg(QLocale().toString(1030)));
        QVERIFY(load_profile(window, dbc).startsWith(QStringLiteral("DBC loaded")));
        ui.frames.selectRow(0);
        ui.bind.click();
        auto& filter = widget<QLineEdit>(window, "filterId");
        auto& apply = widget<QPushButton>(window, "applyFilters");
        auto& page = widget<QSpinBox>(window, "framePage");
        auto& tabs = widget<QTabWidget>(window, "trafficTabs");
        filter.setText(QStringLiteral("123"));
        apply.click();
        QTRY_VERIFY(ui.analysis.text().startsWith(QStringLiteral("Matches 515")));
        QCOMPARE(ui.status.text(), QStringLiteral("No Frame Selected"));
        QCOMPARE(ui.table.model()->rowCount(), 0);
        QCOMPARE(page.maximum(), 2);
        page.setValue(2);
        ui.frames.selectRow(0);
        QVERIFY(ui.source.text().contains(QStringLiteral("Frame 1026 · Line 1026 ·")));
        QVERIFY(ui.source.text().contains(QStringLiteral("1.000001025 s · Relative 0.000001025 s")));
        QCOMPARE(ui.cell(0, 1), QStringLiteral("18446744073709551615"));
        ui.frames.setFocus();
        QTest::keyClick(&ui.frames, Qt::Key_Down);
        QVERIFY(ui.source.text().contains(QStringLiteral("Frame 1028 · Line 1028 ·")));
        const auto selected = ui.source.text();
        tabs.setCurrentIndex(1);
        auto& statistics = widget<QTableView>(window, "statisticsTable");
        statistics.sortByColumn(3, Qt::DescendingOrder);
        tabs.setCurrentIndex(0);
        QCOMPARE(ui.source.text(), selected);

        page.setValue(1);
        QCOMPARE(ui.status.text(), QStringLiteral("No Frame Selected"));
        ui.frames.selectRow(0);
        QVERIFY(ui.source.text().contains(QStringLiteral("Frame 2 · Line 2 ·")));
        QSignalSpy reset(ui.frames.model(), &QAbstractItemModel::modelReset);
        apply.click();
        QTRY_VERIFY(!reset.isEmpty());
        QCOMPARE(ui.status.text(), QStringLiteral("No Frame Selected"));
        widget<QPushButton>(window, "clearFilters").click();
        QTRY_COMPARE(page.maximum(), 3);
        ui.frames.selectRow(0);
        QVERIFY(ui.source.text().contains(QStringLiteral("Frame 1 · Line 1 ·")));
        QCOMPARE(ui.cell(0, 2), QStringLiteral("10"));
    }

    void largeLogWithNativeAccessibility()
    {
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("windows"));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(QStringLiteral("bits.dbc"));
        const auto log = dir.filePath(QStringLiteral("170000-frames.candump"));
        QByteArray definitions = "BO_ 291 Bits: 8 N\n";
        for (int bit = 0; bit < 64; ++bit) {
            const auto number = QByteArray::number(bit);
            definitions += " SG_ Bit" + number + " : " + number + "|1@1+ (1,0) [0|1] \"\" N\n";
        }
        QVERIFY(write(dbc, definitions));
        constexpr int count = 170'000;
        QByteArray bytes;
        bytes.reserve(count * 46);
        for (int i = 0; i < count; ++i) {
            bytes += "(1." + QByteArray::number(i).rightJustified(9, '0') + ") can0 123#";
            bytes += i % 2 == 0 ? "FFFFFFFFFFFFFFFF\n" : "0000000000000000\n";
        }
        QVERIFY(write(log, bytes));
        desktop::MainWindow window;
        window.resize(1200, 850);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        Inspector ui(window);
        auto& page = widget<QSpinBox>(window, "framePage");
        QVERIFY(window.openLog(log));
        QTRY_COMPARE_WITH_TIMEOUT(ui.analysis.text(),
            QStringLiteral("Matches %1 of %1 frames").arg(QLocale().toString(count)), 12000);
        qint64 load_ns{};
        QVERIFY(load_profile(window, dbc, &load_ns).startsWith(QStringLiteral("DBC loaded")));
        auto* frames = static_cast<desktop::CanFrameTableModel*>(ui.frames.model());
        ui.frames.selectRow(0);
        ui.bind.click();
        QCOMPARE(ui.table.model()->rowCount(), 64);
        const auto firstGrid = native_uia(window, QStringLiteral("signals"));
        QVERIFY2(firstGrid.contains("rows=64 columns=6") && firstGrid.contains("first=Bit0 end=Bit63"),
            firstGrid.constData());
        QVERIFY(QAccessible::isActive());
        auto* accessible = QAccessible::queryAccessibleInterface(&ui.table);
        QVERIFY(accessible);
        auto* grid = accessible->tableInterface();
        QVERIFY(grid);

        qint64 worst_selection_ns{};
        qint64 worst_reload_ns{};
        PROCESS_MEMORY_COUNTERS_EX baseline{};
        SIZE_T highest_private{}, highest_working{};
        for (int turn = 0; turn < 120; ++turn) {
            const auto previousCell = QPersistentModelIndex(ui.table.model()->index(63, 5));
            auto* cell = grid->cellAt(63, 5);
            QVERIFY(cell);
            const auto accessibleId = QAccessible::uniqueId(cell);
            page.setValue(turn % 2 == 0 ? page.maximum() : 1);
            QVERIFY(!previousCell.isValid());
            QVERIFY(!QAccessible::accessibleInterface(accessibleId));
            QElapsedTimer timer;
            timer.start();
            ui.frames.selectRow(turn % 2);
            worst_selection_ns = std::max(worst_selection_ns, timer.nsecsElapsed());
            const auto sourceIndex = frames->sourceIndex(turn % 2);
            QVERIFY(ui.source.text().contains(QStringLiteral("Frame %1 · Line %1 ·").arg(sourceIndex + 1)));
            QCOMPARE(ui.cell(63, 1), sourceIndex % 2 == 0 ? QStringLiteral("1") : QStringLiteral("0"));
            if (turn % 10 == 0) {
                qint64 reload_ns{};
                QVERIFY(load_profile(window, dbc, &reload_ns).startsWith(QStringLiteral("DBC loaded")));
                worst_reload_ns = std::max(worst_reload_ns, reload_ns);
                QCOMPARE(ui.status.text(), QStringLiteral("Missing Profile"));
                ui.bind.click();
                QCOMPARE(ui.table.model()->rowCount(), 64);
            }
            QCoreApplication::processEvents();
            PROCESS_MEMORY_COUNTERS_EX now{};
            QVERIFY(memory(now));
            if (turn == 19) {
                baseline = now;
                highest_private = now.PrivateUsage;
                highest_working = now.WorkingSetSize;
            } else if (turn > 19) {
                highest_private = std::max(highest_private, now.PrivateUsage);
                highest_working = std::max(highest_working, now.WorkingSetSize);
            }
        }
        const auto lastGrid = native_uia(window, QStringLiteral("signals"));
        QVERIFY2(lastGrid.contains("rows=64 columns=6") && lastGrid.contains("first=Bit0 end=Bit63"),
            lastGrid.constData());
        const auto private_growth = highest_private - baseline.PrivateUsage;
        const auto working_growth = highest_working - baseline.WorkingSetSize;
        qInfo("Signal Inspector 170000 frames, 120 selections, 12 reloads: first DBC %.3f ms, "
              "max reload %.3f ms, max selection %.3f ms, private/working growth %llu/%llu bytes",
              static_cast<double>(load_ns) / 1e6, static_cast<double>(worst_reload_ns) / 1e6,
              static_cast<double>(worst_selection_ns) / 1e6,
              static_cast<unsigned long long>(private_growth), static_cast<unsigned long long>(working_growth));
        QVERIFY(worst_selection_ns < 250'000'000);
        QVERIFY(private_growth < 24 * 1024 * 1024 && working_growth < 24 * 1024 * 1024);
    }

    void workspaceLayoutAndSignalSearch()
    {
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("windows"));
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(QStringLiteral("dense.dbc"));
        const auto log = dir.filePath(QStringLiteral("dense.candump"));
        const auto longName = QByteArray("LastSignal_") + QByteArray(200, 'T');
        const auto unit = QStringLiteral("µm_日本語_Кириллица_per_second").toUtf8();
        QByteArray definitions = "BO_ 291 DenseMessage: 8 N\n";
        for (int bit = 0; bit < 63; ++bit) {
            const auto number = QByteArray::number(bit);
            definitions += " SG_ Bit" + number + " : " + number + "|1@1+ (1,0) [0|1] \"\" N\n";
        }
        definitions += " SG_ " + longName + " : 63|1@1- (0.125,0) [-1|0] \"" + unit + "\" N\n";
        QVERIFY(write(dbc, definitions));
        QVERIFY(write(log, "(1.000000001) can0 123#0100000000000080\n"
                           "(1.000000002) can1 123#0000000000000000\n"));

        auto owner = std::make_unique<desktop::MainWindow>();
        auto& window = *owner;
        window.resize(1093, 575);
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        Inspector ui(window);
        auto& inspector = widget<QWidget>(window, "signalInspector");
        auto& split = widget<QSplitter>(window, "diagnosticWorkspaceSplitter");
        auto& scroll = widget<QScrollArea>(window, "workspaceScroll");
        auto& go = widget<QPushButton>(window, "goToSignalSource");
        auto& details = widget<QPushButton>(window, "toggleSignalFrameDetails");
        auto& sourcePayload = widget<QLineEdit>(window, "signalSourcePayload");
        auto& query = widget<QLineEdit>(window, "findFrameSignal");
        auto& nextMatch = widget<QPushButton>(window, "findNextFrameSignal");
        auto& fullName = widget<QLineEdit>(window, "selectedSignalName");
        auto& noMatch = widget<QLabel>(window, "signalSearchStatus");
        auto& show = widget<QAction>(window, "showSignalInspector");
        QCOMPARE(split.orientation(), Qt::Horizontal);
        QVERIFY(inspector.isVisible() && ui.frames.isVisible());
        QVERIFY(ui.frames.mapTo(&window, QPoint{}).x() < inspector.mapTo(&window, QPoint{}).x());
        QCOMPARE(ui.status.text(), QStringLiteral("No Frame Selected"));
        QVERIFY(!go.isEnabled() && !query.isEnabled());

        QVERIFY(window.openLog(log));
        QTRY_COMPARE(ui.frames.model()->rowCount(), 2);
        const auto& range = widget<QLabel>(window, "frameRange");
        QVERIFY(range.isVisible() && range.width() >= range.fontMetrics().horizontalAdvance(range.text()));
        QVERIFY(load_profile(window, dbc).startsWith(QStringLiteral("DBC loaded")));
        ui.frames.selectRow(0);
        ui.bind.click();
        QCOMPARE(ui.table.model()->rowCount(), 64);
        QCOMPARE(ui.table.model()->columnCount(), 6);
        QVERIFY(test::prepare_native_focus(window, query));
        QTest::keyClicks(&query, "lastsignal");
        QCOMPARE(ui.table.currentIndex().row(), 63);
        QCOMPARE(ui.cell(63, 1), QStringLiteral("-1"));
        QCOMPARE(ui.cell(63, 2), QStringLiteral("-0.125"));
        QCOMPARE(ui.cell(63, 3).toUtf8(), unit);
        QCOMPARE(ui.cell(0, 1), QStringLiteral("1"));
        QCOMPARE(fullName.text().toUtf8(), longName);
        auto* nameInterface = QAccessible::queryAccessibleInterface(&fullName);
        QVERIFY(nameInterface);
        QCOMPARE(nameInterface->text(QAccessible::Value), QString::fromUtf8(longName));
        QCOMPARE(ui.table.currentIndex().data(Qt::ToolTipRole).toString(), QString::fromUtf8(longName));
        const auto source = ui.source.text();
        const QPersistentModelIndex activeSignal(ui.table.currentIndex());
        query.setText(QStringLiteral("NoSuchSignal"));
        QVERIFY(noMatch.isVisible());
        QCOMPARE(ui.table.currentIndex(), QModelIndex(activeSignal));
        query.setText(QStringLiteral("Bit6"));
        QCOMPARE(ui.table.currentIndex().row(), 6);
        QVERIFY(test::prepare_native_focus(window, query));
        QTest::keyClick(&query, Qt::Key_Return);
        QCOMPARE(ui.table.currentIndex().row(), 60);
        QVERIFY(nextMatch.isEnabled());
        query.clear();
        QVERIFY(!noMatch.isVisible());
        QCOMPARE(ui.source.text(), source);

        if (qFuzzyCompare(window.devicePixelRatio(), 1.0)) {
            window.resize(1366, 704);
            QTRY_VERIFY(ui.frames.viewport()->height() >= 12 * ui.frames.rowHeight(0));
            QTRY_VERIFY(ui.table.viewport()->height() >= 4 * ui.table.rowHeight(0));
        }
        window.resize(1093, 575);
        const auto last = ui.table.model()->index(63, 0);
        QVERIFY(test::prepare_native_focus(window, ui.table));
        QTest::keyClick(&ui.table, Qt::Key_End, Qt::ControlModifier);
        QTest::keyClick(&ui.table, Qt::Key_Home);
        QCOMPARE(ui.table.currentIndex().row(), 63);
        QCOMPARE(ui.table.currentIndex().column(), 0);
        ui.table.scrollTo(last);
        const auto lastRowVisible = [&] {
            const auto cell = ui.table.visualRect(last);
            return cell.isValid() && cell.top() >= 0 && cell.bottom() < ui.table.viewport()->height();
        };
        QTRY_VERIFY(lastRowVisible());
        QVERIFY(test::native_widget_has_focus(window, ui.table));
        QTest::keyClick(&ui.table, Qt::Key_Tab);
        QCOMPARE(window.focusWidget(), &fullName);
        QTest::keyClick(&fullName, Qt::Key_Backtab, Qt::ShiftModifier);
        QCOMPARE(window.focusWidget(), &ui.table);
        const auto selectedBackground = [&] {
            const auto cell = ui.table.visualRect(ui.table.currentIndex());
            const QPoint sample(cell.right() - 8, cell.top() + 4);
            return ui.table.viewport()->rect().contains(sample)
                ? ui.table.viewport()->grab(QRect(sample, QSize(1, 1))).toImage().pixelColor(0, 0)
                : QColor{};
        };
        QCOMPARE(selectedBackground(), QColor("#283F3C"));
        const auto external = native_uia(window, QStringLiteral("signals"));
        QVERIFY2(external.contains("rows=64 columns=6") && external.contains("end=" + longName),
                 external.constData());
        QVERIFY(test::prepare_native_focus(window, ui.table));

        details.click();
        QVERIFY(sourcePayload.isVisible());
        QCOMPARE(sourcePayload.text(), QStringLiteral("DLC 8 · Data 01 00 00 00 00 00 00 80"));
        QCOMPARE(ui.table.currentIndex().row(), 63);
        details.click();
        QVERIFY(!sourcePayload.isVisible());
        window.resize(window.minimumSize());
        QTRY_COMPARE(window.size(), window.minimumSize());
        QCOMPARE(window.focusWidget(), &ui.table);
        QVERIFY(split.widget(0)->width() >= 330 && inspector.width() >= 278);
        ui.table.scrollTo(last);
        QTRY_VERIFY(lastRowVisible());
        QVERIFY(!scroll.isAncestorOf(&go));
        QVERIFY(window.rect().contains(QRect(go.mapTo(&window, QPoint{}), go.size())));
        QVERIFY(test::prepare_native_focus(window, go));
        QTest::keyClick(&go, Qt::Key_Space);
        QTRY_VERIFY(test::native_widget_has_focus(window, ui.frames));
        QCOMPARE(ui.source.text(), source);
        QCOMPARE(ui.frames.currentIndex().row(), 0);
        window.resize(1093, 575);
        widget<QAction>(window, "lightAppearance").trigger();
        QCOMPARE(ui.source.text(), source);
        QCOMPARE(ui.cell(63, 2), QStringLiteral("-0.125"));
        ui.table.scrollTo(last);
        QTRY_COMPARE(selectedBackground(), QColor("#D7EBE5"));
        show.setChecked(false);
        QVERIFY(!inspector.isVisible() && ui.frames.isVisible());
        widget<QPushButton>(window, "inspectDbcSignals").click();
        QVERIFY(inspector.isVisible() && show.isChecked());
        QTRY_VERIFY(test::native_widget_has_focus(window, ui.table));
        QCOMPARE(ui.table.currentIndex().row(), 63);

        auto& diagnostics = widget<QWidget>(window, "importDiagnosticsDialog");
        widget<QPushButton>(window, "showImportDiagnostics").click();
        QTRY_VERIFY(diagnostics.isVisible());
        QCOMPARE(widget<QPlainTextEdit>(window, "diagnosticsDetails").toPlainText(), QStringLiteral("No rejected lines."));
        diagnostics.close();
        auto* accessible = QAccessible::queryAccessibleInterface(&ui.table);
        QVERIFY(accessible && accessible->tableInterface());
        auto* cell = accessible->tableInterface()->cellAt(63, 1);
        QVERIFY(cell);
        const auto id = QAccessible::uniqueId(cell);
        ui.frames.selectRow(1);
        QCOMPARE(ui.status.text(), QStringLiteral("Missing Profile"));
        QVERIFY(fullName.text().isEmpty() && ui.table.model()->rowCount() == 0);
        QVERIFY(!activeSignal.isValid() && !QAccessible::accessibleInterface(id));
        ui.frames.selectRow(0);
        QCOMPARE(ui.cell(63, 2), QStringLiteral("-0.125"));
        cell = accessible->tableInterface()->cellAt(63, 1);
        QVERIFY(cell);
        const auto beforeClose = QAccessible::uniqueId(cell);
        window.close();
        owner.reset();
        QVERIFY(!QAccessible::accessibleInterface(beforeClose));
    }

    void compactSourceHeader()
    {
        desktop::MainWindow window;
        window.resize(360, 260);
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        Inspector ui(window);
        auto& scroll = widget<QScrollArea>(window, "workspaceScroll");
        auto& go = widget<QPushButton>(window, "goToSignalSource");
        auto& title = widget<QLabel>(window, "inspectorTitle");
        auto& inspector = widget<QWidget>(window, "signalInspector");
        auto& show = widget<QAction>(window, "showSignalInspector");
        const auto bounds = [&](QWidget& w) { return QRect(w.mapTo(&window, QPoint{}), w.size()); };
        QCOMPARE(window.size(), QSize(360, 260));
        QVERIFY(!scroll.isAncestorOf(&go));
        QVERIFY(!go.isEnabled());
        QCOMPARE(go.text(), QStringLiteral("Go to Source Frame"));
        auto* accessible = QAccessible::queryAccessibleInterface(&go);
        QVERIFY(accessible && accessible->state().disabled);
        QCOMPARE(accessible->text(QAccessible::Name), go.text());
        QVERIFY(bounds(title).right() < bounds(go).left());
        QVERIFY(bounds(title).contains(QPoint(bounds(title).center().x(), bounds(go).center().y())));
        QVERIFY(bounds(go).bottom() < bounds(*scroll.viewport()).top());
        const auto headerButton = bounds(go);

        QVERIFY(window.openLog(QFINDTESTDATA("../samples/steering-demo.candump")));
        QTRY_COMPARE(ui.frames.model()->rowCount(), 7);
        ui.frames.selectRow(2);
        QVERIFY(go.isEnabled() && !accessible->state().disabled);
        scroll.horizontalScrollBar()->setValue(scroll.horizontalScrollBar()->maximum());
        scroll.verticalScrollBar()->setValue(scroll.verticalScrollBar()->maximum());
        QCOMPARE(bounds(go), headerButton);
        QVERIFY(window.rect().contains(bounds(go)));
        QCOMPARE(QApplication::widgetAt(go.mapToGlobal(go.rect().center())), &go);
        QTest::mouseClick(&go, Qt::LeftButton);
        QTRY_VERIFY(test::native_widget_has_focus(window, ui.frames));
        QCOMPARE(ui.frames.currentIndex().row(), 2);
        QVERIFY(ui.source.text().startsWith(QStringLiteral("Frame 3 · Line 3")));

        ui.frames.selectRow(3);
        QVERIFY(test::prepare_native_focus(window, go));
        QTest::keyClick(&go, Qt::Key_Tab);
        auto* next = window.focusWidget();
        QVERIFY(next && next != &go);
        QTest::keyClick(next, Qt::Key_Backtab, Qt::ShiftModifier);
        QTRY_VERIFY(test::native_widget_has_focus(window, go));
        QTest::keyClick(&go, Qt::Key_Space);
        QTRY_VERIFY(test::native_widget_has_focus(window, ui.frames));
        QVERIFY(ui.source.text().startsWith(QStringLiteral("Frame 4 · Line 4")));

        show.setChecked(false);
        QVERIFY(!go.isVisible() && !title.isVisible());
        show.setChecked(true);
        QVERIFY(go.isVisible() && title.isVisible());
        window.resize(360, 299);
        QVERIFY(test::prepare_native_focus(window, go));
        scroll.horizontalScrollBar()->setValue(0);
        scroll.verticalScrollBar()->setValue(0);
        window.resize(360, 300);
        QTRY_VERIFY(inspector.isAncestorOf(&go));
        QTRY_VERIFY(bounds(*scroll.viewport()).contains(bounds(go)));
        QCOMPARE(QApplication::widgetAt(go.mapToGlobal(go.rect().center())), &go);
        QVERIFY(test::native_widget_has_focus(window, go));

        window.resize(1093, 575);
        QTRY_VERIFY(inspector.isAncestorOf(&go));
        QVERIFY(test::native_widget_has_focus(window, go));
        window.resize(360, 260);
        QTRY_VERIFY(!scroll.isAncestorOf(&go));
        QVERIFY(test::native_widget_has_focus(window, go));
        ui.frames.clearSelection();
        QVERIFY(!go.isEnabled());
    }

    void focusedSourceAfterResize()
    {
        desktop::MainWindow window;
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        window.resize(360, 260);
        Inspector ui(window);
        auto& go = widget<QPushButton>(window, "goToSignalSource");
        auto& scroll = widget<QScrollArea>(window, "workspaceScroll");
        QVERIFY(window.openLog(QFINDTESTDATA("../samples/steering-demo.candump")));
        QTRY_COMPARE(ui.frames.model()->rowCount(), 7);
        ui.frames.selectRow(2);
        window.resize(360, 299);
        QTest::qWait(100); // Exercise a settled compact layout before crossing the boundary.
        QVERIFY(test::prepare_native_focus(window, ui.frames));
        for (int i = 0; i < 64 && !go.hasFocus(); ++i) {
            QTest::keyClick(window.focusWidget(), Qt::Key_Tab);
        }
        QVERIFY(go.hasFocus());
        scroll.horizontalScrollBar()->setValue(0);
        scroll.verticalScrollBar()->setValue(0);
        window.resize(360, 300);
        const auto buttonVisible = [&] {
            return scroll.viewport()->rect().contains(QRect(go.mapTo(scroll.viewport(), QPoint{}), go.size()))
                && QApplication::widgetAt(go.mapToGlobal(go.rect().center())) == &go;
        };
        QTRY_VERIFY_WITH_TIMEOUT(buttonVisible(), 1500);
        QTest::qWait(100); // Later splitter and scrollbar layout passes can move the footer again.
        QVERIFY(buttonVisible());
        QVERIFY(go.hasFocus());
        QTest::keyClick(&go, Qt::Key_Space);
        QTRY_VERIFY(test::native_widget_has_focus(window, ui.frames));
        QCOMPARE(ui.frames.currentIndex().row(), 2);
    }

    void cardFollowsSelection_data()
    {
        QTest::addColumn<bool>("mouse");
        QTest::newRow("ctrl-click") << true;
        QTest::newRow("ctrl-space") << false;
    }

    void cardFollowsSelection()
    {
        QFETCH(bool, mouse);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(QStringLiteral("selection.dbc"));
        const auto log = dir.filePath(QStringLiteral("selection.candump"));
        QVERIFY(write(dbc, "BO_ 291 Original: 2 N\n"
                           " SG_ First : 0|8@1+ (1,0) [0|255] \"\" N\n"
                           " SG_ Second : 8|8@1+ (1,0) [0|255] \"\" N\n"
                           "BO_ 292 Replacement: 1 N\n"
                           " SG_ AfterReset : 0|8@1+ (1,0) [0|255] \"\" N\n"));
        QVERIFY(write(log, "(1.000000000) can0 123#1122\n(2.000000000) can0 124#33\n"));
        desktop::MainWindow window;
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        Inspector ui(window);
        auto& name = widget<QLineEdit>(window, "selectedSignalName");
        auto& value = widget<QLineEdit>(window, "selectedSignalValue");
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(ui.frames.model()->rowCount(), 2);
        QVERIFY(load_profile(window, dbc).startsWith(QStringLiteral("DBC loaded")));
        ui.frames.selectRow(0);
        ui.bind.click();
        QCOMPARE(ui.table.model()->rowCount(), 2);
        auto* selection = ui.table.selectionModel();
        const auto first = ui.table.model()->index(0, 0);
        const auto second = ui.table.model()->index(1, 0);
        QVERIFY(test::prepare_native_focus(window, ui.table));
        const auto position = ui.table.visualRect(first).center();
        QVERIFY(ui.table.viewport()->rect().contains(position));
        QTest::mouseClick(ui.table.viewport(), Qt::LeftButton, Qt::NoModifier, position);
        QCOMPARE(selection->selectedRows(), QModelIndexList{first});
        QCOMPARE(name.text(), QStringLiteral("First"));
        QCOMPARE(value.text(), QStringLiteral("17 · Raw 17"));

        if (mouse) {
            QTest::mouseClick(ui.table.viewport(), Qt::LeftButton, Qt::ControlModifier, position);
        } else {
            QTest::keyClick(&ui.table, Qt::Key_Space, Qt::ControlModifier);
        }
        QVERIFY(selection->selectedRows().isEmpty());
        QCOMPARE(selection->currentIndex(), first);
        QVERIFY(name.text().isEmpty() && value.text().isEmpty());

        QTest::keyClick(&ui.table, Qt::Key_Down);
        QCOMPARE(selection->selectedRows(), QModelIndexList{second});
        QCOMPARE(name.text(), QStringLiteral("Second"));
        QCOMPARE(value.text(), QStringLiteral("34 · Raw 34"));
        selection->setCurrentIndex(first, QItemSelectionModel::NoUpdate);
        QCOMPARE(selection->selectedRows(), QModelIndexList{second});
        QCOMPARE(name.text(), QStringLiteral("Second"));
        QCOMPARE(value.text(), QStringLiteral("34 · Raw 34"));

        const QPersistentModelIndex previous(second);
        ui.frames.selectRow(1);
        QVERIFY(!previous.isValid());
        QCOMPARE(ui.table.model()->rowCount(), 1);
        QVERIFY(selection->selectedRows().isEmpty());
        QVERIFY(name.text().isEmpty() && value.text().isEmpty());
        ui.table.selectRow(0);
        QCOMPARE(name.text(), QStringLiteral("AfterReset"));
        QCOMPARE(value.text(), QStringLiteral("51 · Raw 51"));
        ui.frames.clearSelection();
        QCOMPARE(ui.table.model()->rowCount(), 0);
        QVERIFY(name.text().isEmpty() && value.text().isEmpty());
    }

    void longSignalSearch()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(QStringLiteral("long-names.dbc"));
        const auto log = dir.filePath(QStringLiteral("long-names.candump"));
        const QByteArray prefix = QByteArray("Wheel_") + QByteArray(33'000 - 6, 'X');
        const auto firstName = QString::fromLatin1(prefix + 'B');
        const auto secondName = QString::fromLatin1(prefix + 'C');
        QCOMPARE(firstName.size(), 33'001);
        QCOMPARE(secondName.size(), 33'001);
        QVERIFY(write(dbc, "BO_ 291 LongNames: 2 N\n"
                           " SG_ " + prefix + "B : 0|8@1+ (1,0) [0|255] \"\" N\n"
                           " SG_ " + prefix + "C : 8|8@1+ (1,0) [0|255] \"\" N\n"));
        QVERIFY(write(log, "(1.000000000) can0 123#1122\n"));
        desktop::MainWindow window;
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        Inspector ui(window);
        auto& query = widget<QLineEdit>(window, "findFrameSignal");
        auto& name = widget<QLineEdit>(window, "selectedSignalName");
        auto& value = widget<QLineEdit>(window, "selectedSignalValue");
        auto& noMatch = widget<QLabel>(window, "signalSearchStatus");
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(ui.frames.model()->rowCount(), 1);
        QVERIFY(load_profile(window, dbc).startsWith(QStringLiteral("DBC loaded")));
        ui.frames.selectRow(0);
        ui.bind.click();
        QCOMPARE(ui.table.model()->rowCount(), 2);
        QVERIFY(test::prepare_native_focus(window, query));

        qint64 worst_ns{};
        qint64 insert_ns_at_worst{};
        int worst_row{-1};
        for (const int row : {0, 1}) {
            const auto& requested = row == 0 ? firstName : secondName;
            const auto expected = ui.table.model()->index(row, 0);
            QTest::keyClick(&query, Qt::Key_A, Qt::ControlModifier);
            QElapsedTimer latency;
            latency.start();
            query.insert(requested); // One editor insertion, without the system clipboard.
            const qint64 insert_ns = latency.nsecsElapsed();
            query.repaint();
            const qint64 total_ns = latency.nsecsElapsed();
            if (total_ns > worst_ns) {
                worst_ns = total_ns;
                insert_ns_at_worst = insert_ns;
                worst_row = row;
            }
            QCOMPARE(query.text().size(), requested.size());
            QCOMPARE(query.text().back(), requested.back());
            QVERIFY(query.text() == requested);
            QCOMPARE(ui.table.selectionModel()->selectedRows(), QModelIndexList{expected});
            QVERIFY(name.text() == requested);
            QCOMPARE(value.text(), row == 0 ? QStringLiteral("17 · Raw 17") : QStringLiteral("34 · Raw 34"));
            QVERIFY(!noMatch.isVisible());
        }
        qInfo("Long signal query: worst insert/search/editor repaint %.3f ms", static_cast<double>(worst_ns) / 1e6);
        qInfo().nospace() << "Long signal query breakdown (ns): row=" << worst_row
                          << " insert_and_sync_handlers=" << insert_ns_at_worst
                          << " repaint=" << (worst_ns - insert_ns_at_worst)
                          << " total=" << worst_ns;
        QVERIFY2(worst_ns < 250'000'000, "Long query blocked the GUI thread for at least 250 ms");

        QTest::keyClick(&query, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClicks(&query, "wheel_");
        QCOMPARE(ui.table.selectionModel()->selectedRows(), QModelIndexList{ui.table.model()->index(0, 0)});
        QTest::keyClick(&query, Qt::Key_Return);
        QCOMPARE(ui.table.selectionModel()->selectedRows(), QModelIndexList{ui.table.model()->index(1, 0)});
        QTest::keyClick(&query, Qt::Key_A, Qt::ControlModifier);
        const auto absent = QStringLiteral("不存在_нет_совпадения");
        query.insert(absent);
        QCOMPARE(query.text(), absent);
        QVERIFY(noMatch.isVisible());
        QCOMPARE(ui.table.selectionModel()->selectedRows(), QModelIndexList{ui.table.model()->index(1, 0)});
    }

    void workspacePaginationShortcuts_data()
    {
        QTest::addColumn<QByteArray>("focusName");
        QTest::addColumn<bool>("statistics");
        QTest::newRow("monitor") << QByteArray("frameTable") << false;
        QTest::newRow("inspector") << QByteArray("dbcSignalTable") << false;
        QTest::newRow("search") << QByteArray("findFrameSignal") << false;
        QTest::newRow("statistics") << QByteArray("statisticsTable") << true;
        QTest::newRow("statistics-inspector") << QByteArray("dbcSignalTable") << true;
        QTest::newRow("statistics-search") << QByteArray("findFrameSignal") << true;
        QTest::newRow("pinned-source") << QByteArray("goToSignalSource") << false;
        QTest::newRow("statistics-pinned-source") << QByteArray("goToSignalSource") << true;
    }

    void workspacePaginationShortcuts()
    {
        QFETCH(QByteArray, focusName);
        QFETCH(bool, statistics);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(QStringLiteral("pages.dbc"));
        const auto log = dir.filePath(QStringLiteral("pages.candump"));
        QVERIFY(write(dbc, "BO_ 291 Page: 1 N\n SG_ Marker : 0|8@1+ (1,0) [0|255] \"\" N\n"));
        QByteArray frames;
        for (int i = 0; i < 1025; ++i) {
            const auto time = QByteArray::number(i).rightJustified(9, '0');
            frames += "(1." + time + ") can1 124#FF\n";
            frames += "(1." + time + ") can0 123#" + (i < 512 ? "11\n" : (i < 1024 ? "22\n" : "33\n"));
        }
        QVERIFY(write(log, frames));
        desktop::MainWindow window;
        const bool pinned = focusName == "goToSignalSource";
        if (pinned) window.resize(360, 260);
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        Inspector ui(window);
        auto* model = static_cast<desktop::CanFrameTableModel*>(ui.frames.model());
        auto& currentPage = widget<QSpinBox>(window, "framePage");
        auto& tabs = widget<QTabWidget>(window, "trafficTabs");
        auto& target = widget<QWidget>(window, focusName.constData());
        QVERIFY(window.openLog(log));
        QTRY_COMPARE(model->frameCount(), 2050);
        QVERIFY(load_profile(window, dbc).startsWith(QStringLiteral("DBC loaded")));
        widget<QLineEdit>(window, "filterId").setText(QStringLiteral("123"));
        widget<QPushButton>(window, "applyFilters").click();
        QTRY_COMPARE(model->frameCount(), 1025);
        QCOMPARE(currentPage.maximum(), 3);
        QCOMPARE(model->sourceIndex(0), core::FrameIndex{1});
        ui.frames.selectRow(0);
        ui.bind.click();
        QCOMPARE(ui.cell(0, 1), QStringLiteral("17"));
        if (statistics) {
            tabs.setCurrentIndex(1);
            currentPage.setValue(2); // Both shortcuts could move the hidden Monitor from this page.
            ui.frames.selectRow(0);
            QCOMPARE(ui.cell(0, 1), QStringLiteral("34"));
        }

        const auto checkPage = [&](int page, core::FrameIndex source, const QString& payload) {
            QCOMPARE(currentPage.value(), page);
            QCOMPARE(model->page(), page - 1);
            QCOMPARE(model->sourceIndex(0), source);
            QCOMPARE(model->headerData(0, Qt::Vertical).toUInt(), source + 1);
            QCOMPARE(model->index(0, 1).data().toString(), QStringLiteral("can0"));
            QCOMPARE(model->index(0, 2).data().toString(), QStringLiteral("123"));
            QCOMPARE(model->index(0, 5).data().toString(), payload);
        };
        const QSignalSpy resets(model, &QAbstractItemModel::modelReset);
        QVERIFY2(test::prepare_native_focus(window, target), qPrintable(test::native_focus_details(window, ui.frames)));
        if (statistics) {
            for (const auto key : {Qt::Key_PageDown, Qt::Key_PageUp}) {
                QTest::keyClick(&target, key, Qt::ControlModifier);
                QCOMPARE(resets.size(), 0);
                checkPage(2, 1025, QStringLiteral("22"));
                QCOMPARE(tabs.currentIndex(), 1);
                QVERIFY(test::native_widget_has_focus(window, target));
            }
            return;
        }

        auto& expectedFocus = focusName == "findFrameSignal" ? static_cast<QWidget&>(ui.table) : target;
        QTest::keyClick(&target, Qt::Key_PageDown, Qt::ControlModifier);
        QCOMPARE(resets.size(), 1);
        checkPage(2, 1025, QStringLiteral("22"));
        if (pinned) {
            QVERIFY(!target.isEnabled()); // Changing the page cleared its source.
        } else {
            QVERIFY2(test::native_widget_has_focus(window, expectedFocus),
                     qPrintable(test::native_focus_details(window, ui.frames)));
        }
        QCOMPARE(ui.status.text(), QStringLiteral("No Frame Selected"));
        ui.frames.selectRow(0);
        QCOMPARE(ui.source.text(), QStringLiteral(
            "Frame 1026 · Line 1026 · can0 · Standard 123 · 1.000000512 s · Relative 0.000000512 s · Data 22"));
        QCOMPARE(ui.cell(0, 1), QStringLiteral("34"));
        QVERIFY2(test::prepare_native_focus(window, target), qPrintable(test::native_focus_details(window, ui.frames)));
        QTest::keyClick(&target, Qt::Key_PageUp, Qt::ControlModifier);
        QCOMPARE(resets.size(), 2);
        checkPage(1, 1, QStringLiteral("11"));
        QCOMPARE(tabs.currentIndex(), 0);
        if (pinned) {
            QVERIFY(!target.isEnabled());
        } else {
            QVERIFY2(test::native_widget_has_focus(window, expectedFocus),
                     qPrintable(test::native_focus_details(window, ui.frames)));
        }
        QVERIFY(ui.frames.selectionModel()->selectedRows().isEmpty());
        ui.frames.selectRow(0);
        QCOMPARE(ui.cell(0, 1), QStringLiteral("17"));
    }

    void boltEuv()
    {
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("windows"));
        const auto dbc = qEnvironmentVariable("ADW_INSPECTOR_BOLT_DBC");
        const auto capture = qEnvironmentVariable("ADW_INSPECTOR_BOLT_CANDUMP");
        QVERIFY(!dbc.isEmpty() && !capture.isEmpty());
        try {
            test::require_bolt_fixture(dbc.toStdWString(), capture.toStdWString());
        } catch (const std::exception& error) {
            QFAIL(error.what());
        }
        desktop::MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        Inspector ui(window);
        PROCESS_MEMORY_COUNTERS_EX before{};
        QVERIFY(memory(before));
        QElapsedTimer gui_interval;
        gui_interval.start();
        qint64 max_gui_interval_ns{};
        QTimer heartbeat;
        heartbeat.setTimerType(Qt::PreciseTimer);
        heartbeat.setInterval(10);
        connect(&heartbeat, &QTimer::timeout, &window, [&] {
            max_gui_interval_ns = std::max(max_gui_interval_ns, gui_interval.nsecsElapsed());
            gui_interval.start();
        });
        heartbeat.start();
        QElapsedTimer import;
        import.start();
        QVERIFY(window.openLog(capture));
        QTRY_COMPARE_WITH_TIMEOUT(ui.analysis.text(),
            QStringLiteral("Matches %1 of %1 frames").arg(QLocale().toString(8399)), 7000);
        const auto import_ns = import.nsecsElapsed();
        const auto& diagnostics = widget<QLabel>(window, "diagnosticsSummary");
        QCOMPARE(diagnostics.text(), QStringLiteral("%1 lines · %1 accepted · 0 malformed · 0 unsupported · DROPCOUNT notices: 0").arg(QLocale().toString(8399)));
        qint64 load_ns{};
        QVERIFY(load_profile(window, dbc, &load_ns).startsWith(QStringLiteral("DBC loaded · 49 messages")));
        const auto& details = widget<QPlainTextEdit>(window, "dbcProfileDetails");
        QVERIFY(details.toPlainText().contains(QStringLiteral(
            "7087641652d31d98c5b97a34fb0910fe23bb9294353a42be069daf8d61d62c30")));
        QVERIFY(details.toPlainText().contains(QStringLiteral("Line 345")));
        QVERIFY(details.toPlainText().contains(QStringLiteral("Line 352")));
        QVERIFY(details.toPlainText().contains(QDir::toNativeSeparators(dbc)));
        QVERIFY(ui.table.isVisible());
        std::array<qint64, 3> elapsed{};
        std::array<QString, 3> sources;
        struct Reference {
            core::FrameIndex source_index;
            const char* id;
            const char* payload;
            const char* name;
            const char* raw;
            const char* physical;
            const char* unit;
            int matching_frames;
            const char* message;
            const char* dbc_line;
        };
        constexpr Reference expected[]{
            {0, "348", "02 0D 02 0D 1B", "FLWheelSpd", "525", "16.3275", "km/h", 1200, "EBCMWheelSpdFront", "226"},
            {1, "34A", "02 0A 02 0A 09", "RLWheelSpd", "522", "16.2342", "km/h", 1200, "EBCMWheelSpdRear", "230"},
            {2, "1E5", "5C FF F9 30 01 00 02 C1", "SteeringWheelAngle", "-7", "-0.4375", "deg", 5999, "PSCMSteeringAngle", "152"}
        };
        const auto verify_signal = [&ui, &window](const Reference& ref) {
            QCOMPARE(ui.status.text(), QStringLiteral("Decoded"));
            QCOMPARE(ui.message.text(), QString::fromLatin1(ref.message));
            QCOMPARE(widget<QLineEdit>(window, "signalDbcSourceLine").text(), QString::fromLatin1(ref.dbc_line));
            QStringList values;
            for (int signal = 0; signal < ui.table.model()->rowCount(); ++signal) {
                if (ui.cell(signal, 0) == QString::fromLatin1(ref.name)) {
                    values << ui.cell(signal, 1) << ui.cell(signal, 2) << ui.cell(signal, 3) << ui.cell(signal, 5);
                }
            }
            QCOMPARE(values, QStringList({QString::fromLatin1(ref.raw), QString::fromLatin1(ref.physical),
                QString::fromLatin1(ref.unit), QStringLiteral("Decoded")}));
        };
        auto* frameModel = static_cast<desktop::CanFrameTableModel*>(ui.frames.model());
        QCOMPARE(frameModel->sourceIndex(0), expected[0].source_index);
        ui.frames.selectRow(0);
        ui.bind.click();
        for (int row = 0; row < 3; ++row) {
            QElapsedTimer timer;
            timer.start();
            ui.frames.clearSelection();
            ui.frames.selectRow(row);
            elapsed.at(static_cast<std::size_t>(row)) = timer.nsecsElapsed();
            const auto& ref = expected[row];
            QCOMPARE(frameModel->sourceIndex(ui.frames.currentIndex().row()), ref.source_index);
            QVERIFY(ui.source.text().contains(QStringLiteral("Frame %1 · Line %1 · can0 · Standard %2 · 0.000000000 s")
                .arg(ref.source_index + 1).arg(QString::fromLatin1(ref.id))));
            QVERIFY(ui.source.text().endsWith(QString::fromLatin1(ref.payload)));
            sources.at(static_cast<std::size_t>(row)) = ui.source.text();
            verify_signal(ref);
            widget<QPushButton>(window, "goToSignalSource").click();
            QCOMPARE(ui.frames.currentIndex().row(), row);
            QVERIFY(ui.frames.hasFocus());
        }

        auto& filter = widget<QLineEdit>(window, "filterId");
        auto& apply = widget<QPushButton>(window, "applyFilters");
        auto& page = widget<QSpinBox>(window, "framePage");
        for (std::size_t i = 0; i < std::size(expected); ++i) {
            const auto& ref = expected[i];
            filter.setText(QString::fromLatin1(ref.id));
            apply.click();
            QTRY_COMPARE(ui.analysis.text(), QStringLiteral("Matches %1 of %2 frames")
                .arg(QLocale().toString(ref.matching_frames), QLocale().toString(8399)));
            QCOMPARE(page.value(), 1);
            QVERIFY(page.maximum() > 1);
            widget<QPushButton>(window, "nextFramePage").click();
            QCOMPARE(page.value(), 2);
            QCOMPARE(ui.status.text(), QStringLiteral("No Frame Selected"));
            QCOMPARE(ui.table.model()->rowCount(), 0);
            widget<QPushButton>(window, "previousFramePage").click();
            QCOMPARE(page.value(), 1);
            ui.frames.selectRow(0);
            QCOMPARE(frameModel->sourceIndex(ui.frames.currentIndex().row()), ref.source_index);
            QCOMPARE(ui.source.text(), sources.at(i));
            verify_signal(ref);
            widget<QPushButton>(window, "goToSignalSource").click();
            QCOMPARE(ui.frames.currentIndex().row(), 0);
        }
        PROCESS_MEMORY_COUNTERS_EX before_reload{};
        QVERIFY(memory(before_reload));
        qint64 reload_ns{};
        QVERIFY(load_profile(window, dbc, &reload_ns).startsWith(QStringLiteral("DBC loaded · 49 messages")));
        QCOMPARE(ui.status.text(), QStringLiteral("Missing Profile"));
        QCOMPARE(ui.table.model()->rowCount(), 0);
        PROCESS_MEMORY_COUNTERS_EX after_reload{};
        QVERIFY(memory(after_reload));
        ui.bind.click();
        verify_signal(expected[2]);
        heartbeat.stop();
        QVERIFY(max_gui_interval_ns > 0);
        qInfo("Bolt EUV: import %.3f ms, DBC %.3f ms, max reference selection %.3f ms, reload %.3f ms, "
              "max GUI interval %.3f ms, peak working set %llu bytes, private usage initially/before/after reload %llu/%llu/%llu bytes",
              static_cast<double>(import_ns) / 1e6, static_cast<double>(load_ns) / 1e6,
              static_cast<double>(*std::max_element(elapsed.begin(), elapsed.end())) / 1e6,
              static_cast<double>(reload_ns) / 1e6, static_cast<double>(max_gui_interval_ns) / 1e6,
              static_cast<unsigned long long>(after_reload.PeakWorkingSetSize),
              static_cast<unsigned long long>(before.PrivateUsage), static_cast<unsigned long long>(before_reload.PrivateUsage),
              static_cast<unsigned long long>(after_reload.PrivateUsage));

        QElapsedTimer fixture_setup;
        fixture_setup.start();
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto malformed = dir.filePath(QStringLiteral("不正プロファイル.dbc"));
        const auto unicode_dbc = dir.filePath(QStringLiteral("有効プロファイル.dbc"));
        const auto unicode_capture = dir.filePath(QStringLiteral("記録.candump"));
        QVERIFY(write(malformed, "BO_ invalid\n"));
        QVERIFY(QFile::copy(dbc, unicode_dbc) && QFile::copy(capture, unicode_capture));
        const auto setup_ns = fixture_setup.nsecsElapsed();
        widget<QPushButton>(window, "clearFilters").click();
        QTRY_COMPARE(ui.analysis.text(), QStringLiteral("Matches %1 of %1 frames").arg(QLocale().toString(8399)));
        ui.frames.selectRow(0);
        max_gui_interval_ns = 0;
        gui_interval.restart();
        heartbeat.start();
        QElapsedTimer stage;
        stage.start();
        const auto measure_stage = [&](const char* name) {
            const auto elapsed_ms = static_cast<double>(stage.nsecsElapsed()) / 1e6;
            max_gui_interval_ns = std::max(max_gui_interval_ns, gui_interval.nsecsElapsed());
            qInfo("Bolt P0b %s: %.3f ms elapsed, %.3f ms max GUI interval so far", name, elapsed_ms,
                  static_cast<double>(max_gui_interval_ns) / 1e6);
            stage.restart();
        };
        auto* panel = window.findChild<desktop::DbcProfilePanel*>();
        QVERIFY(panel);
        const auto can0 = QStringLiteral("can0");
        const auto retained = panel->boundProfile(can0);
        QVERIFY(retained);
        verify_signal(expected[0]);
        const auto rejected = load_profile(window, malformed);
        QVERIFY(rejected.contains(QStringLiteral("Line 1")) && rejected.contains(QStringLiteral("Previous DBC retained")));
        QCOMPARE(panel->boundProfile(can0), retained);
        verify_signal(expected[0]);
        measure_stage("first Unicode replacement");
        // The standalone fresh-process probe owns cold-start acceptance. Start
        // the steady-state budget after the first real UI operation above.
        max_gui_interval_ns = 0;
        gui_interval.restart();
        QCOMPARE(load_profile(window, malformed), rejected);
        QCOMPARE(panel->boundProfile(can0), retained);
        verify_signal(expected[0]);
        measure_stage("repeated rejected replacement");
        QVERIFY(load_profile(window, unicode_dbc).startsWith(QStringLiteral("DBC loaded · 49 messages")));
        QVERIFY(!panel->boundProfile(can0));
        QCOMPARE(ui.status.text(), QStringLiteral("Missing Profile"));
        QCOMPARE(ui.table.model()->rowCount(), 0);
        ui.bind.click();
        const auto updated = panel->boundProfile(can0);
        QVERIFY(updated && updated != retained);
        QCOMPARE(updated->data.sha256, retained->data.sha256);
        verify_signal(expected[0]);
        measure_stage("Unicode profile and rebind");
        QVERIFY(window.openLog(unicode_capture));
        QTRY_COMPARE(ui.analysis.text(), QStringLiteral("Matches %1 of %1 frames").arg(QLocale().toString(8399)));
        QTRY_COMPARE(widget<QLineEdit>(window, "loadedLogPath").text(), QDir::toNativeSeparators(unicode_capture));
        QVERIFY(!panel->boundProfile(can0));
        ui.frames.selectRow(0);
        ui.bind.click();
        verify_signal(expected[0]);
        measure_stage("Unicode log and rebind");
        heartbeat.stop();
        qInfo("Bolt P0b: fixture setup %.3f ms, steady-state max GUI interval %.3f ms",
              static_cast<double>(setup_ns) / 1e6,
              static_cast<double>(max_gui_interval_ns) / 1e6);
        QVERIFY(max_gui_interval_ns > 0 && max_gui_interval_ns < 250'000'000);

        const auto probe = dir.filePath(QStringLiteral("synthetic-715.candump"));
        QVERIFY(write(probe, "(1.000000000) can0 2CB#0000000000000000\n"));
        QVERIFY(window.openLog(probe));
        QTRY_COMPARE(ui.analysis.text(), QStringLiteral("Matches 1 of 1 frames"));
        ui.frames.selectRow(0);
        QCOMPARE(ui.status.text(), QStringLiteral("Missing Profile"));
        ui.bind.click();
        QCOMPARE(ui.status.text(), QStringLiteral("Unsupported Message"));
        QCOMPARE(ui.table.model()->rowCount(), 0);
    }

    void kenworthSource()
    {
        const auto capture = qEnvironmentVariable("ADW_INSPECTOR_KENWORTH");
        QFile pinned(capture);
        QVERIFY(pinned.open(QIODevice::ReadOnly));
        QCryptographicHash hash(QCryptographicHash::Sha256);
        QVERIFY(hash.addData(&pinned));
        QCOMPARE(hash.result().toHex(), QByteArray("31f4224a3ccb7b55b0de43b4e5ffcb4c58a780495586d2128f232fee10fc06c9"));
        pinned.close();
        desktop::MainWindow window;
        const auto exposure = test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        Inspector ui(window);
        QElapsedTimer import;
        import.start();
        QVERIFY(window.openLog(capture));
        QTRY_COMPARE_WITH_TIMEOUT(ui.analysis.text(),
            QStringLiteral("Matches %1 of %1 frames").arg(QLocale().toString(169860)), 12000);
        const auto import_ns = import.nsecsElapsed();
        ui.frames.selectRow(0);
        QVERIFY(ui.source.text().contains(QStringLiteral(
            "Frame 1 · Line 1 · can1 · Extended 0CF00400 · 1594703731.591373000 s")));
        auto& page = widget<QSpinBox>(window, "framePage");
        page.setValue(page.maximum());
        QElapsedTimer timer;
        timer.start();
        ui.frames.selectRow(ui.frames.model()->rowCount() - 1);
        const auto elapsed = timer.nsecsElapsed();
        QCOMPARE(ui.source.text(), QStringLiteral(
            "Frame 169860 · Line 169860 · can1 · Extended 18F00E00 · 1594704040.266404000 s"
            " · Relative 308.675031000 s · Data 3C 1F FF FF D5 9F FF FF"));
        QCOMPARE(ui.status.text(), QStringLiteral("Missing Profile"));
        QCOMPARE(ui.table.model()->rowCount(), 0);
        const auto* model = static_cast<desktop::CanFrameTableModel*>(ui.frames.model());
        QCOMPARE(model->sourceIndex(ui.frames.currentIndex().row()), core::FrameIndex{169859});
        auto& go = widget<QPushButton>(window, "goToSignalSource");
        QVERIFY2(test::prepare_native_focus(window, go), qPrintable(test::native_focus_details(window, ui.frames)));
        QTest::keyClick(&go, Qt::Key_Space);
        QTRY_VERIFY(test::native_widget_has_focus(window, ui.frames));
        QCOMPARE(model->sourceIndex(ui.frames.currentIndex().row()), core::FrameIndex{169859});
        auto& scroll = widget<QScrollArea>(window, "workspaceScroll");
        const auto sourceCell = ui.frames.visualRect(ui.frames.currentIndex());
        const auto sourceCenter = ui.frames.viewport()->mapTo(scroll.viewport(), sourceCell.center());
        QVERIFY(ui.frames.viewport()->rect().contains(sourceCell.center()));
        QVERIFY(scroll.viewport()->rect().contains(sourceCenter));
        PROCESS_MEMORY_COUNTERS_EX peak{};
        QVERIFY(memory(peak));
        qInfo("Kenworth T270 169860 frames: import %.3f ms, last frame source selection %.3f ms, peak working set %llu bytes",
              static_cast<double>(import_ns) / 1e6, static_cast<double>(elapsed) / 1e6,
              static_cast<unsigned long long>(peak.PeakWorkingSetSize));
    }
};

QTEST_MAIN(DesktopSignalInspectorTest)
#include "desktop_signal_inspector_test.moc"
