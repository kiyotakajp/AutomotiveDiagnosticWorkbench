#include "main_window.hpp"
#include "synthetic_can_log.hpp"

#include <QAbstractItemModelTester>
#include <QAction>
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QProcess>
#include <QSpinBox>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <semaphore>
#include <stdexcept>
#include <windows.h>
#include <psapi.h>

namespace {
using adw::desktop::MainWindow;
using namespace std::chrono_literals;

class IndexProbe : public QAbstractItemModel {
public:
    using QAbstractItemModel::persistentIndexList;
};

qsizetype retainedIndexes(QAbstractItemModel& model)
{
    const auto list = &IndexProbe::persistentIndexList;
    return (model.*list)().size();
}

quint64 privateBytes()
{
    PROCESS_MEMORY_COUNTERS_EX info{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&info), sizeof(info)))
        throw std::runtime_error("GetProcessMemoryInfo");
    return info.PrivateUsage;
}

qint64 steadyNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

template<class Widget>
Widget& child(const QWidget& parent, const char* name)
{
    auto* found = parent.findChild<Widget*>(QString::fromLatin1(name));
    if (!found) throw std::runtime_error(name);
    return *found;
}

QString sample(const char* file)
{
    return QDir::current().absoluteFilePath(QString::fromLatin1(file));
}

struct View {
    explicit View(MainWindow& window)
        : table(child<QTableView>(window, "comparisonTable")), status(child<QLabel>(window, "comparisonStatus")),
          sourceA(child<QLabel>(window, "comparisonSourceA")), sourceB(child<QLabel>(window, "comparisonSourceB")),
          pathA(child<QLineEdit>(window, "comparisonPathA")), pathB(child<QLineEdit>(window, "comparisonPathB")),
          cancel(child<QPushButton>(window, "cancelComparisonButton"))
    {}

    QString cell(int row, int column) const
    {
        return table.model()->index(row, column).data().toString();
    }

    bool showing(const QString& a, const QString& b) const
    {
        return QDir::fromNativeSeparators(pathA.text()) == a && QDir::fromNativeSeparators(pathB.text()) == b;
    }

    QTableView& table;
    QLabel& status;
    QLabel& sourceA;
    QLabel& sourceB;
    QLineEdit& pathA;
    QLineEdit& pathB;
    QPushButton& cancel;
};

bool chooseFile(QAction& action, const QString& path)
{
    bool selected = false;
    QTimer chooser;
    QObject::connect(&chooser, &QTimer::timeout, [&] {
        if (auto* dialog = qobject_cast<QFileDialog*>(qApp->activeModalWidget())) {
            chooser.stop();
            dialog->selectFile(path);
            selected = true;
            static_cast<QDialog*>(dialog)->accept();
        }
    });
    QTimer watchdog;
    watchdog.setSingleShot(true);
    QObject::connect(&watchdog, &QTimer::timeout, [] {
        if (auto* dialog = qobject_cast<QDialog*>(qApp->activeModalWidget())) dialog->reject();
    });
    chooser.start(10);
    watchdog.start(3000);
    action.trigger();
    return selected;
}

struct Row {
    const char* interfaceName;
    const char* format;
    unsigned id;
    int a;
    int b;
};

constexpr std::array<Row, 6> rows{{
    {"can0", "Standard", 0x123, 3, 1}, {"can0", "Extended", 0x123, 1, 0},
    {"can1", "Standard", 0x123, 1, 0}, {"can1", "Extended", 0x123, 0, 1},
    {"can0", "Standard", 0x7ff, 0, 1}, {"can1", "Extended", 0x1fffffff, 0, 1}
}};

void checkRows(const View& view, bool swapped)
{
    constexpr std::array<int, 6> swappedOrder{0, 3, 4, 5, 1, 2};
    QCOMPARE(view.table.model()->rowCount(), 6);
    QCOMPARE(view.table.model()->columnCount(), 6);
    for (int i = 0; i < 6; ++i) {
        const auto& row = rows[swapped ? swappedOrder[i] : i];
        QCOMPARE(view.cell(i, 0), QString::fromLatin1(row.interfaceName));
        QCOMPARE(view.cell(i, 1), QString::fromLatin1(row.format));
        bool ok = false;
        QCOMPARE(view.cell(i, 2).toUInt(&ok, 16), row.id);
        QVERIFY(ok);
        int a = swapped ? row.b : row.a;
        int b = swapped ? row.a : row.b;
        QCOMPARE(view.cell(i, 3), QString::number(a));
        QCOMPARE(view.cell(i, 4), QString::number(b));
        QCOMPARE(view.cell(i, 5).toInt(&ok), b - a);
        QVERIFY(ok);
    }
}

bool showsFrame(const QLabel& source, const QString& filename, int line, const QString& bytes)
{
    const QString text = source.text();
    return text.contains(QFileInfo(filename).fileName())
        && text.contains(QStringLiteral("line %1").arg(line), Qt::CaseInsensitive)
        && text.contains(bytes, Qt::CaseInsensitive);
}

class DesktopComparisonTest : public QObject {
    Q_OBJECT
private Q_SLOTS:
    void compareThroughWindow()
    {
        MainWindow window;
        window.show();
        View view(window);
        auto& openA = child<QAction>(window, "openLogAction");
        auto& openB = child<QAction>(window, "openComparisonAction");
        auto& monitor = child<QTableView>(window, "frameTable");
        auto& filter = child<QLineEdit>(window, "filterInterface");
        auto& apply = child<QPushButton>(window, "applyFilters");
        auto& bind = child<QPushButton>(window, "bindDbcInterface");
        auto& binding = child<QLabel>(window, "dbcBinding");
        QAbstractItemModelTester modelChecks(view.table.model(), QAbstractItemModelTester::FailureReportingMode::QtTest);
        const auto a = sample("traffic-analysis.candump");
        const auto b = sample("classical-synthetic.candump");
        QVERIFY(!openB.isEnabled());
        QVERIFY(chooseFile(openA, a));
        QTRY_COMPARE(monitor.model()->rowCount(), 5);
        filter.setText(QStringLiteral("can1"));
        apply.click();
        QTRY_COMPARE(monitor.model()->rowCount(), 1);
        monitor.selectRow(0);
        const QPersistentModelIndex selection(monitor.currentIndex());
        QVERIFY(selection.isValid());
        QVERIFY(window.openDbc(sample("steering-demo.dbc")));
        QTRY_VERIFY(bind.isEnabled());
        bind.click();
        QTRY_VERIFY(binding.text().contains(QStringLiteral("can1")));
        const auto previousBinding = binding.text();

        QVERIFY(chooseFile(openB, b));
        QTRY_VERIFY(view.showing(a, b));
        checkRows(view, false);
        QCOMPARE(monitor.currentIndex(), QModelIndex(selection));
        QCOMPARE(filter.text(), QStringLiteral("can1"));
        QCOMPARE(monitor.model()->rowCount(), 1);
        QCOMPARE(binding.text(), previousBinding);
        QVERIFY(view.table.isVisible());
        const auto first = view.table.model()->index(0, 0);
        QTest::mouseClick(view.table.viewport(), Qt::LeftButton, {}, view.table.visualRect(first).center());
        QVERIFY(showsFrame(view.sourceA, a, 1, QStringLiteral("AA BB")));
        QVERIFY(showsFrame(view.sourceB, b, 1, QStringLiteral("01 02 03 04")));
        QVERIFY(view.sourceA.text().contains(QStringLiteral("0x123"), Qt::CaseInsensitive));
        QVERIFY(view.sourceB.text().contains(QStringLiteral("0x123"), Qt::CaseInsensitive));
        QTest::keyClick(&view.table, Qt::Key_Down);
        QCOMPARE(view.table.currentIndex().row(), 1);
        QVERIFY(view.sourceB.text().contains(QStringLiteral("No frame"), Qt::CaseInsensitive));
        QVERIFY(showsFrame(view.sourceA, a, 2, QStringLiteral("123")));
        view.table.selectRow(4);
        QVERIFY(view.sourceA.text().contains(QStringLiteral("No frame"), Qt::CaseInsensitive));
        QVERIFY(showsFrame(view.sourceB, b, 3, QStringLiteral("00 11 22 33")));

        QVERIFY(window.openLog(b));
        QTRY_VERIFY(view.pathB.text().isEmpty() && view.table.model()->rowCount() == 0);
        QVERIFY(window.openComparison(a));
        QTRY_VERIFY(view.showing(b, a));
        checkRows(view, true);
        view.table.selectRow(0);
        QVERIFY(showsFrame(view.sourceA, b, 1, QStringLiteral("01 02 03 04")));
        QVERIFY(showsFrame(view.sourceB, a, 1, QStringLiteral("AA BB")));
    }

    void replacementAndEmpty()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto a = sample("traffic-analysis.candump");
        const auto rejected = sample("rejected-synthetic.candump");
        const auto empty = temp.filePath(QStringLiteral("空の記録.candump"));
        QFile emptyFile(empty);
        QVERIFY(emptyFile.open(QIODevice::WriteOnly));
        emptyFile.close();
        MainWindow window;
        window.show();
        View view(window);
        QVERIFY(window.openLog(a));
        QTRY_VERIFY(child<QAction>(window, "openComparisonAction").isEnabled());
        QVERIFY(window.openComparison(a));
        QTRY_VERIFY(view.showing(a, a));
        QCOMPARE(view.table.model()->rowCount(), 3);
        for (int i = 0; i < 3; ++i) QCOMPARE(view.cell(i, 5), QStringLiteral("0"));

        QVERIFY(window.openComparison(temp.filePath(QStringLiteral("missing.candump"))));
        QTRY_VERIFY(view.status.text().startsWith(QStringLiteral("Comparison failed")));
        QVERIFY(view.showing(a, a));
        QCOMPARE(view.table.model()->rowCount(), 3);
        QVERIFY(window.openComparison(empty));
        QTRY_VERIFY(view.showing(a, empty));
        QVERIFY(view.status.text().contains(QStringLiteral("empty"), Qt::CaseInsensitive));
        QCOMPARE(view.table.model()->rowCount(), 3);
        for (int i = 0; i < 3; ++i) QCOMPARE(view.cell(i, 4), QStringLiteral("0"));

        QVERIFY(window.openComparison(rejected));
        QTRY_VERIFY(view.showing(a, rejected));
        QVERIFY(view.status.text().contains(QStringLiteral("4 malformed")));
        QVERIFY(view.status.text().contains(QStringLiteral("3 unsupported")));
        QCOMPARE(view.table.model()->rowCount(), 4);
        view.table.selectRow(3);
        QVERIFY(showsFrame(view.sourceB, rejected, 8, QStringLiteral("FF")));
        QVERIFY(view.sourceA.text().contains(QStringLiteral("No frame"), Qt::CaseInsensitive));
        const auto noticePath = temp.filePath(QStringLiteral("socket-notice.candump"));
        QFile noticeFile(noticePath);
        QVERIFY(noticeFile.open(QIODevice::WriteOnly));
        const QByteArray notice = "DROPCOUNT: dropped 1 CAN frame on 'can0' socket (total drops 3)\n";
        QCOMPARE(noticeFile.write(notice), notice.size());
        noticeFile.close();
        QVERIFY(window.openComparison(noticePath));
        QTRY_VERIFY(view.showing(a, noticePath));
        QCOMPARE(view.status.text(), QStringLiteral("Comparison complete. 0 accepted in B. 0 malformed, 0 unsupported · DROPCOUNT notices: 1."));
        QCOMPARE(view.table.model()->rowCount(), 3);
        for (int i = 0; i < 3; ++i) QCOMPARE(view.cell(i, 4), QStringLiteral("0"));
        QVERIFY(window.openComparison(a));
        QVERIFY(window.openComparison(empty));
        QTRY_VERIFY(view.showing(a, empty));
        QVERIFY(window.openComparison(rejected));
        QVERIFY(window.openLog(sample("classical-synthetic.candump")));
        QTRY_VERIFY(view.table.model()->rowCount() == 0 && view.pathB.text().isEmpty());
        QTRY_COMPARE(QDir::fromNativeSeparators(view.pathA.text()), sample("classical-synthetic.candump"));

        // Equal basenames in different directories must still identify two separate recordings.
        QDir root(temp.path());
        QVERIFY(root.mkdir(QStringLiteral("朝")));
        QVERIFY(root.mkdir(QStringLiteral("夜")));
        const auto morning = temp.filePath(QStringLiteral("朝/走行.candump"));
        const auto evening = temp.filePath(QStringLiteral("夜/走行.candump"));
        QVERIFY(QFile::copy(a, morning));
        QVERIFY(QFile::copy(sample("classical-synthetic.candump"), evening));
        QVERIFY(window.openLog(morning));
        QTRY_COMPARE(QDir::fromNativeSeparators(view.pathA.text()), morning);
        QVERIFY(window.openComparison(evening));
        QTRY_VERIFY(view.showing(morning, evening));
        view.table.selectRow(0);
        QVERIFY(showsFrame(view.sourceA, morning, 1, QStringLiteral("AA BB")));
        QVERIFY(showsFrame(view.sourceB, evening, 1, QStringLiteral("01 02 03 04")));
    }

    void pagedAccessibility()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto a = sample("traffic-analysis.candump");
        const auto b = temp.filePath(QStringLiteral("many-groups.candump"));
        std::ofstream file(std::filesystem::path(b.toStdWString()), std::ios::binary);
        for (unsigned i = 0; i < 49152; ++i) {
            char line[64];
            const int n = std::snprintf(line, sizeof(line), "(1.000000) can0 %08X#%02X\n", 0x1000u + i, i % 256);
            file.write(line, n);
        }
        file.close();
        QVERIFY(file.good());
        MainWindow window;
        window.show();
        View view(window);
        QVERIFY(window.openLog(a));
        QTRY_VERIFY(child<QAction>(window, "openComparisonAction").isEnabled());
        QVERIFY(window.openComparison(b));
        QTRY_VERIFY(view.showing(a, b));
        auto& page = child<QSpinBox>(window, "comparisonPage");
        auto& range = child<QLabel>(window, "comparisonRange");
        QCOMPARE(page.maximum(), 97);
        QCOMPARE(view.table.model()->rowCount(), 512);
        QVERIFY(range.text().contains(QStringLiteral("49155")));
        view.table.selectRow(511);
        QVERIFY(showsFrame(view.sourceB, b, 509, QStringLiteral("FC")));
        const QPersistentModelIndex lastOnFirstPage(view.table.currentIndex());
        view.table.selectRow(0);
        view.table.scrollToTop();
        QCOMPARE(view.table.rowAt(0), 0);
        const auto before = privateBytes();
        const auto initialIndexes = retainedIndexes(*view.table.model());
        QElapsedTimer timer;
        timer.start();
        qint64 previous = 0, maxGap = 0;
        auto tick = [&] {
            const auto now = timer.nsecsElapsed();
            maxGap = std::max(maxGap, now - previous);
            previous = now;
        };
        QTimer heartbeat;
        heartbeat.setTimerType(Qt::PreciseTimer);
        connect(&heartbeat, &QTimer::timeout, this, tick);
        heartbeat.start(8);
        QProcess client;
        client.start(QCoreApplication::applicationDirPath() + QStringLiteral("/adw_windows_uia_probe.exe"),
                     {QString::number(window.winId()), QStringLiteral("comparison")});
        QTRY_VERIFY_WITH_TIMEOUT(client.state() == QProcess::NotRunning, 10000);
        tick();
        heartbeat.stop();
        const auto output = client.readAllStandardOutput();
        const auto errors = client.readAllStandardError();
        QVERIFY2(client.error() != QProcess::FailedToStart && client.exitStatus() == QProcess::NormalExit &&
                 client.exitCode() == 0, errors.constData());
        QVERIFY2(output.contains("rows=512 columns=6") && output.contains("last=ok"), output.constData());
        const auto indexes = retainedIndexes(*view.table.model());
        qInfo() << "UIA groups=49155 page_rows=512 persistent_before=" << initialIndexes
                << "persistent_after=" << indexes << "private_delta=" << qint64(privateBytes()) - qint64(before)
                << "max_gui_ms=" << maxGap / 1e6;
        QVERIFY(indexes <= 512 * 6 + 16);
#ifdef NDEBUG
        QVERIFY2(maxGap <= 250'000'000, "UIA blocked the GUI longer than 250 ms");
#endif
        page.setFocus();
        QTest::keyClick(&page, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClicks(&page, "97");
        QTest::keyClick(&page, Qt::Key_Return);
        QCOMPARE(page.value(), 97);
        QVERIFY(!lastOnFirstPage.isValid());
        QCOMPARE(view.table.model()->rowCount(), 3);
        QCOMPARE(view.table.currentIndex().row(), 0);
        QVERIFY(showsFrame(view.sourceB, b, 49150, QStringLiteral("FD")));
        QVERIFY(view.sourceA.text().contains(QStringLiteral("No frame")));
        QTest::keyClick(&view.table, Qt::Key_End, Qt::ControlModifier);
        QCOMPARE(view.table.currentIndex().row(), 2);
        QVERIFY(showsFrame(view.sourceB, b, 49152, QStringLiteral("FF")));
        QVERIFY(retainedIndexes(*view.table.model()) <= 3 * 6 + 16);
        QVERIFY(window.openComparison(a));
        QTRY_VERIFY(view.showing(a, a));
        QCOMPARE(page.value(), 1);
        QCOMPARE(page.maximum(), 1);
        QVERIFY(showsFrame(view.sourceA, a, 1, QStringLiteral("AA BB")));
    }

    void cancelledAfterCompletion()
    {
        struct Gates {
            std::atomic<int> calls{};
            std::binary_semaphore releaseLate{0}, releaseQueued{0};
            std::promise<void> threadExit;
            std::atomic<bool> finishedWithoutStop{};
        };
        auto gates = std::make_shared<Gates>();
        auto finished = gates->threadExit.get_future();
        MainWindow window({}, {}, [gates](const auto& a, const auto& b, const adw::core::ScanControl& control) {
            const int call = ++gates->calls;
            bool paused = false;
            auto result = adw::core::compare_traffic(a, b, {control.stop, [&](std::size_t n) {
                if (control.progress) control.progress(n);
                if (!paused && n && (call == 2 || call == 3)) {
                    paused = true;
                    auto& gate = call == 2 ? gates->releaseLate : gates->releaseQueued;
                    if (!gate.try_acquire_for(5s)) throw std::runtime_error("test checkpoint timed out");
                }
            }});
            if (call == 2) {
                gates->finishedWithoutStop = result.has_value() && !control.stop.stop_requested();
                gates->threadExit.set_value_at_thread_exit();
            }
            return result;
        });
        window.show();
        View view(window);
        const auto a = sample("traffic-analysis.candump");
        const auto b = sample("classical-synthetic.candump");
        const auto replacement = sample("rejected-synthetic.candump");
        QVERIFY(window.openLog(a));
        QTRY_VERIFY(child<QAction>(window, "openComparisonAction").isEnabled());
        QVERIFY(window.openComparison(b));
        QTRY_VERIFY(view.showing(a, b));
        QVERIFY(window.openComparison(replacement));
        QTRY_VERIFY(view.status.text().startsWith(QStringLiteral("Comparing A and B: ")));
        QVERIFY(view.status.text().contains(QFileInfo(replacement).fileName()));
        const auto staleStatus = view.status.text();
        gates->releaseLate.release();
        // Hold this GUI turn until the native worker exits. The next poll has not published its result.
        QVERIFY(finished.wait_for(3s) == std::future_status::ready);
        QCOMPARE(view.status.text(), staleStatus);
        view.cancel.click();
        QTRY_VERIFY(view.status.text().startsWith(QStringLiteral("Comparison cancelled")));
        QVERIFY(gates->finishedWithoutStop);
        QVERIFY(view.showing(a, b));
        QVERIFY(window.openComparison(replacement));
        QTRY_VERIFY(view.status.text().startsWith(QStringLiteral("Comparing A and B: ")));
        QVERIFY(window.openComparison(a));
        QVERIFY(view.status.text().startsWith(QStringLiteral("Waiting to import B")));
        QVERIFY(view.status.text().contains(QFileInfo(a).fileName()));
        QCOMPARE(QDir::fromNativeSeparators(view.status.toolTip()), a);
        QVERIFY(view.showing(a, b));
        gates->releaseQueued.release();
        QTRY_VERIFY(view.showing(a, a));
    }

    void millionFrames()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto a = temp.filePath(QStringLiteral("million-a.candump"));
        const auto b = temp.filePath(QStringLiteral("million-b.candump"));
        {
            std::ofstream out(std::filesystem::path(a.toStdWString()), std::ios::binary);
            adw::test::write_synthetic_log(out, 1'000'000);
            out.close();
            QVERIFY(out.good());
        }
        QVERIFY(QFile::copy(a, b));
        struct Scan {
            std::atomic<bool> active{}, stoppedInCore{};
            std::atomic<std::size_t> processed{};
            std::atomic<qint64> acknowledgedNs{};
        };
        auto scan = std::make_shared<Scan>();
        MainWindow window({}, {}, [scan](const auto& a, const auto& b, const adw::core::ScanControl& control) {
            scan->processed = 0;
            scan->active = true;
            auto result = adw::core::compare_traffic(a, b, {control.stop, [&](std::size_t n) {
                scan->processed = n;
                if (control.progress) control.progress(n);
            }});
            scan->active = false;
            if (!result && control.stop.stop_requested()) {
                scan->acknowledgedNs = steadyNs();
                scan->stoppedInCore = true;
            }
            return result;
        });
        window.show();
        View view(window);
        QVERIFY(window.openLog(a));
        QTRY_VERIFY_WITH_TIMEOUT(child<QAction>(window, "openComparisonAction").isEnabled(), 30000);

        QElapsedTimer clock;
        clock.start();
        qint64 previous = 0, largestGap = 0;
        int beats = 0;
        QTimer heartbeat;
        heartbeat.setTimerType(Qt::PreciseTimer);
        auto tick = [&] {
            const auto now = clock.nsecsElapsed();
            largestGap = std::max(largestGap, now - previous);
            previous = now;
            ++beats;
        };
        connect(&heartbeat, &QTimer::timeout, this, tick);
        heartbeat.start(8);
        QVERIFY(window.openComparison(b));
        QTRY_VERIFY_WITH_TIMEOUT(view.showing(a, b), 30000);
        auto& page = child<QSpinBox>(window, "comparisonPage");
        QCOMPARE(view.table.model()->rowCount(), 512);
        QCOMPARE(page.maximum(), 979);
        page.setValue(page.maximum());
        QCOMPARE(view.table.model()->rowCount(), 288);
        view.table.selectRow(287);
        QVERIFY(showsFrame(view.sourceB, b, 1'000'000, QStringLiteral("0x")));
        tick();
        const auto publicationMs = clock.elapsed();
        const auto publicationGap = largestGap;
        QVERIFY(beats > 5);

        QElapsedTimer cancellation;
        qint64 requestNs = 0;
        QString activeScan;
        QTimer observe;
        observe.setTimerType(Qt::PreciseTimer);
        connect(&observe, &QTimer::timeout, [&] {
            const auto status = view.status.text();
            if (!scan->active || scan->processed == 0 || scan->processed >= 2'000'000 ||
                !status.startsWith(QStringLiteral("Comparing A and B: ")) ||
                !status.contains(QFileInfo(b).fileName())) return;
            observe.stop();
            activeScan = status;
            cancellation.start();
            requestNs = steadyNs();
            view.cancel.click();
        });
        observe.start(2);
        QVERIFY(window.openComparison(b));
        QTRY_VERIFY_WITH_TIMEOUT(cancellation.isValid(), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(view.status.text().startsWith(QStringLiteral("Comparison cancelled")), 5000);
        QVERIFY2(scan->stoppedInCore, "The real comparator must observe stop and return an empty result");
        QVERIFY(scan->acknowledgedNs >= requestNs);
        QVERIFY(view.showing(a, b));
        QCOMPARE(page.value(), page.maximum());
        QCOMPARE(view.table.model()->rowCount(), 288);
        QVERIFY(window.openComparison(sample("classical-synthetic.candump")));
        const auto cancelAndRetryMs = cancellation.elapsed();
        tick();
        heartbeat.stop();
        qInfo().noquote() << "A=1000000 B=1000000 groups=501024 bytes_per_file=" << QFileInfo(a).size()
                          << "publish_ms=" << publicationMs << "publish_max_gui_ms=" << publicationGap / 1e6
                          << "max_gui_ms=" << largestGap / 1e6 << "cancel_retry_ms=" << cancelAndRetryMs
                          << "worker_stop_ms=" << (scan->acknowledgedNs - requestNs) / 1e6
                          << "active_before_cancel=" << activeScan;
#ifdef NDEBUG
        QVERIFY2(largestGap <= 250'000'000, "GUI timer interval exceeded 250 ms in Release");
        QVERIFY2(cancelAndRetryMs <= 1000, "Cancel and retry exceeded one second in Release");
#endif
        QVERIFY(window.close());
        QVERIFY(QTest::qWaitFor([&] { return !window.isVisible(); }, 3000));
    }
};
} // namespace

int main(int argc, char** argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    DesktopComparisonTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "desktop_comparison_test.moc"
