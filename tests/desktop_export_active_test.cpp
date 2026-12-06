#include "active_export_fixture.hpp"
#include "main_window.hpp"

#include <QAction>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QProgressBar>
#include <QPushButton>
#include <QTableView>
#include <QTemporaryDir>
#include <QtTest>

namespace {

using namespace adw;
using desktop::MainWindow;
using desktop::ExportScope;
using test::ExportGate;
using test::ExportStage;
using test::SyntheticRows;

std::filesystem::path file_path(const QString& path)
{
    return std::filesystem::path(path.toStdWString());
}

struct ExportControls {
    explicit ExportControls(const MainWindow& window)
        : full(window.findChild<QAction*>(QStringLiteral("exportFullAction"))),
          status(window.findChild<QLabel*>(QStringLiteral("exportStatus"))),
          progress(window.findChild<QProgressBar*>(QStringLiteral("exportProgress"))),
          cancel(window.findChild<QPushButton*>(QStringLiteral("cancelExport")))
    {
    }

    QAction* full;
    QLabel* status;
    QProgressBar* progress;
    QPushButton* cancel;
};

QString matches(int selected, int total)
{
    return QStringLiteral("Matches %1 of %2 frames").arg(QLocale().toString(selected), QLocale().toString(total));
}

void open_log(MainWindow& window, const QString& source, int count)
{
    const auto* loaded = window.findChild<QLineEdit*>(QStringLiteral("loadedLogPath"));
    const auto* analysis = window.findChild<QLabel*>(QStringLiteral("analysisStatus"));
    QVERIFY(loaded && analysis);
    QVERIFY(window.openLog(source));
    QTRY_COMPARE_WITH_TIMEOUT(analysis->text(), matches(count, count), 5000);
    QCOMPARE(QDir::fromNativeSeparators(loaded->text()), QDir::fromNativeSeparators(source));
}

void await_write(const ExportControls& ui, const ExportGate& gate, const QString& target, int total,
    ExportStage stage = ExportStage::partial_write)
{
    QVERIFY(ui.full && ui.status && ui.progress && ui.cancel);
    QTRY_VERIFY_WITH_TIMEOUT(gate.observation().has_value(), 5000);
    const auto held = gate.observation();
    QVERIFY(held);
    QVERIFY(held->written.bytes > 0 && held->written.frames > 0);
    if (stage == ExportStage::partial_write) {
        QVERIFY(held->written.frames < static_cast<std::size_t>(total));
    } else {
        QCOMPARE(held->written.frames, static_cast<std::size_t>(total));
    }
    QTRY_COMPARE_WITH_TIMEOUT(ui.progress->value(), static_cast<int>(held->written.frames), 5000);
    QCOMPARE(ui.progress->maximum(), total);
    QVERIFY(ui.progress->isVisible() && ui.cancel->isVisible() && ui.cancel->isEnabled());
    QVERIFY(!ui.full->isEnabled() && !held->stop.stop_requested());
    const bool published = stage == ExportStage::published;
    QCOMPARE(QFileInfo::exists(target), published);
    QCOMPARE(test::export_temporary_files(file_path(target).parent_path()), published ? 0u : 1u);
}

void request_cancel(const ExportControls& ui, const ExportGate& gate)
{
    ui.cancel->click();
    const auto held = gate.observation();
    QVERIFY(held && held->stop.stop_requested());
    QCOMPARE(ui.status->text(), QStringLiteral("Cancelling export…"));
    QVERIFY(!ui.cancel->isEnabled() && !ui.full->isEnabled());
}

void check_saved(const ExportControls& ui, const QString& target, SyntheticRows rows)
{
    const auto count = rows == SyntheticRows::all ? test::active_export_frames : test::active_export_frames / 2;
    QTRY_COMPARE_WITH_TIMEOUT(ui.status->text(),
        QStringLiteral("Saved %L1 frames to %2.").arg(count).arg(QFileInfo(target).fileName()), 5000);
    QVERIFY(ui.full->isEnabled() && !ui.progress->isVisible());
    const auto failure = test::check_export_fixture(file_path(target), rows);
    QVERIFY2(failure.empty(), failure.c_str());
    QCOMPARE(test::export_temporary_files(file_path(target).parent_path()), 0u);
}

void check_cancelled(const ExportControls& ui, const QString& target)
{
    QTRY_COMPARE_WITH_TIMEOUT(ui.status->text(), QStringLiteral("Export cancelled."), 5000);
    QVERIFY(!ui.progress->isVisible() && !ui.cancel->isVisible());
    QCOMPARE(test::export_temporary_files(file_path(target).parent_path()), 0u);
}

bool write_bytes(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly) || file.write(bytes) != bytes.size()) {
        return false;
    }
    file.close();
    return file.error() == QFileDevice::NoError;
}

struct Fixture {
    QTemporaryDir dir;
    QString source = dir.filePath(QStringLiteral("source.candump"));
    QString target = dir.filePath(QStringLiteral("target.candump"));
    MainWindow window;
    ExportControls ui{window};

    void open()
    {
        QVERIFY(dir.isValid());
        QVERIFY(test::write_export_fixture(file_path(source)));
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        open_log(window, source, test::active_export_frames);
    }
};

} // namespace

class DesktopExportActiveTest final : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void replacesLogWhileWriting()
    {
        Fixture fixture;
        fixture.open();
        if (QTest::currentTestFailed()) {
            return;
        }
        const auto other = fixture.dir.filePath(QStringLiteral("replacement.candump"));
        QVERIFY(write_bytes(other, "(1730000000.000000001) can9 555#ABCD\n"
                                   "(1730000000.000000002) can9 00000555#98\n"));
        ExportGate gate(file_path(fixture.target), ExportStage::partial_write);
        QVERIFY(fixture.window.exportLog(fixture.target, ExportScope::full_log));
        await_write(fixture.ui, gate, fixture.target, test::active_export_frames);
        if (QTest::currentTestFailed()) {
            return;
        }
        open_log(fixture.window, other, 2);
        if (QTest::currentTestFailed()) {
            return;
        }
        const auto held = gate.observation();
        QVERIFY(held && !held->stop.stop_requested());
        QVERIFY(!QFileInfo::exists(fixture.target) && !fixture.ui.full->isEnabled());
        gate.release();
        check_saved(fixture.ui, fixture.target, SyntheticRows::all);
    }

    void replacesFilterWhileWriting()
    {
        Fixture fixture;
        fixture.open();
        if (QTest::currentTestFailed()) {
            return;
        }
        auto& window = fixture.window;
        auto* input = window.findChild<QLineEdit*>(QStringLiteral("filterInterface"));
        auto* apply = window.findChild<QPushButton*>(QStringLiteral("applyFilters"));
        const auto* status = window.findChild<QLabel*>(QStringLiteral("analysisStatus"));
        const auto* table = window.findChild<QTableView*>(QStringLiteral("frameTable"));
        QVERIFY(input && apply && status && table && table->model());
        const auto first_interface = [&] { return table->model()->index(0, 1).data().toString(); };
        const auto selected = test::active_export_frames / 2;
        input->setText(QStringLiteral("can0"));
        apply->click();
        QTRY_COMPARE_WITH_TIMEOUT(status->text(), matches(selected, test::active_export_frames), 5000);
        QCOMPARE(first_interface(), QStringLiteral("can0"));

        ExportGate gate(file_path(fixture.target), ExportStage::partial_write);
        QVERIFY(window.exportLog(fixture.target, ExportScope::applied_selection));
        await_write(fixture.ui, gate, fixture.target, selected);
        if (QTest::currentTestFailed()) {
            return;
        }
        input->setText(QStringLiteral("can1"));
        QVERIFY(status->text().startsWith(QStringLiteral("Filters edited")));
        QCOMPARE(first_interface(), QStringLiteral("can0"));
        QVERIFY(gate.observation() && !QFileInfo::exists(fixture.target));
        apply->click();
        QTRY_COMPARE_WITH_TIMEOUT(status->text(), matches(selected, test::active_export_frames), 5000);
        QCOMPARE(first_interface(), QStringLiteral("can1"));
        const auto held = gate.observation();
        QVERIFY(held && !held->stop.stop_requested());
        QVERIFY(!QFileInfo::exists(fixture.target) && !fixture.ui.full->isEnabled());
        gate.release();
        check_saved(fixture.ui, fixture.target, SyntheticRows::standard);
    }

    void cancelAndRestart_data()
    {
        QTest::addColumn<bool>("competing_file");
        QTest::newRow("new-destination") << false;
        QTest::newRow("competing-destination") << true;
    }

    void cancelAndRestart()
    {
        QFETCH(bool, competing_file);
        Fixture fixture;
        fixture.open();
        if (QTest::currentTestFailed()) {
            return;
        }
        {
            ExportGate gate(file_path(fixture.target), ExportStage::partial_write);
            QVERIFY(fixture.window.exportLog(fixture.target, ExportScope::full_log));
            await_write(fixture.ui, gate, fixture.target, test::active_export_frames);
            if (QTest::currentTestFailed()) {
                return;
            }
            const QByteArray marker("keep\0these bytes\n", 17);
            if (competing_file) {
                QVERIFY(write_bytes(fixture.target, marker));
            }
            request_cancel(fixture.ui, gate);
            gate.release();
            check_cancelled(fixture.ui, fixture.target);
            if (competing_file) {
                QFile existing(fixture.target);
                QVERIFY(existing.open(QIODevice::ReadOnly));
                QCOMPARE(existing.readAll(), marker);
            } else {
                QVERIFY(!QFileInfo::exists(fixture.target));
            }
        }
        QVERIFY(fixture.ui.full->isEnabled());
        const auto retry = fixture.dir.filePath(QStringLiteral("retry.candump"));
        QVERIFY(fixture.window.exportLog(retry, ExportScope::full_log));
        check_saved(fixture.ui, retry, SyntheticRows::all);
    }

    void closesWhileWriting()
    {
        Fixture fixture;
        fixture.open();
        if (QTest::currentTestFailed()) {
            return;
        }
        ExportGate gate(file_path(fixture.target), ExportStage::partial_write);
        QVERIFY(fixture.window.exportLog(fixture.target, ExportScope::full_log));
        await_write(fixture.ui, gate, fixture.target, test::active_export_frames);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(!fixture.window.close());
        QVERIFY(fixture.window.isVisible());
        const auto held = gate.observation();
        QVERIFY(held && held->stop.stop_requested());
        QVERIFY(!QFileInfo::exists(fixture.target) && !fixture.ui.full->isEnabled());
        gate.release();
        QTRY_VERIFY_WITH_TIMEOUT(!fixture.window.isVisible(), 5000);
        check_cancelled(fixture.ui, fixture.target);
        QVERIFY(!QFileInfo::exists(fixture.target));
    }

    void cancelAroundPublication_data()
    {
        QTest::addColumn<bool>("published");
        QTest::newRow("before") << false;
        QTest::newRow("after") << true;
    }

    void cancelAroundPublication()
    {
        QFETCH(bool, published);
        Fixture fixture;
        fixture.open();
        if (QTest::currentTestFailed()) {
            return;
        }
        const auto stage = published ? ExportStage::published : ExportStage::flushed;
        ExportGate gate(file_path(fixture.target), stage);
        QVERIFY(fixture.window.exportLog(fixture.target, ExportScope::full_log));
        await_write(fixture.ui, gate, fixture.target, test::active_export_frames, stage);
        if (QTest::currentTestFailed()) {
            return;
        }
        request_cancel(fixture.ui, gate);
        gate.release();
        if (published) {
            check_saved(fixture.ui, fixture.target, SyntheticRows::all);
        } else {
            check_cancelled(fixture.ui, fixture.target);
            QVERIFY(!QFileInfo::exists(fixture.target));
        }
    }
};

QTEST_MAIN(DesktopExportActiveTest)
#include "desktop_export_active_test.moc"
