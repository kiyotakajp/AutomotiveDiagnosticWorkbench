#include "bolt_fixture.hpp"
#include "can_frame_table_model.hpp"
#include "dbc_profile_panel.hpp"
#include "desktop_language.hpp"
#include "main_window.hpp"
#include "native_test_window.hpp"
#include "signal_plot_panel.hpp"
#include "signal_plot_view.hpp"

#include <QAccessible>
#include <QComboBox>
#include <QDialog>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QMenuBar>
#include <QMenu>
#include <QSettings>
#include <QScopeGuard>
#include <QStyleOptionSlider>
#include <QUuid>
#include <QPointer>
#include <QLineEdit>
#include <QProcess>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QSplitter>
#include <QTemporaryDir>
#include <QTextStream>
#include <QTranslator>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace {

using namespace adw;
using namespace std::chrono_literals;
using namespace Qt::StringLiterals;

template<typename Widget>
Widget& find(QWidget& parent, const char* name)
{
    auto* widget = parent.findChild<Widget*>(QString::fromLatin1(name));
    if (!widget) {
        throw std::runtime_error(name);
    }
    return *widget;
}

struct PlotUi {
    explicit PlotUi(QWidget& window)
        : frames(find<QTableView>(window, "frameTable")),
          signals_table(find<QTableView>(window, "dbcSignalTable")),
          bind(find<QPushButton>(window, "bindDbcInterface")),
          plot(find<QPushButton>(window, "plotSignal")),
          panel(find<desktop::SignalPlotPanel>(window, "signalPlotPanel")),
          view(find<desktop::SignalPlotView>(window, "signalPlotView")),
          status(find<QLabel>(window, "plotStatus")),
          time(find<QLineEdit>(window, "plotPointTime")),
          source(find<QLineEdit>(window, "plotPointSource")),
          value(find<QLineEdit>(window, "plotPointValue")) {}

    int selectSource() const
    {
        const auto selected = frames.selectionModel()->selectedRows();
        return selected.isEmpty() ? -1 : static_cast<int>(
            static_cast<desktop::CanFrameTableModel*>(frames.model())->sourceIndex(selected.front().row()));
    }

    QTableView &frames, &signals_table;
    QPushButton &bind, &plot;
    desktop::SignalPlotPanel& panel;
    desktop::SignalPlotView& view;
    QLabel& status;
    QLineEdit &time, &source, &value;
};

bool write(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
}

// Start with a real row click, then operate only the widget holding keyboard focus.
void openSecondEvent(QTableView& table, bool paged, bool confirmation)
{
    auto& dialog = *table.window();
    auto& page = find<QSpinBox>(dialog, "eventPage");
    auto& crossing = find<QPushButton>(dialog, "eventCrossingFrame");
    auto& confirmed = find<QPushButton>(dialog, "eventConfirmationFrame");
    QCOMPARE(page.isEnabled(), paged);
    QTRY_VERIFY(test::qt_window_active(dialog));
    QTest::mouseClick(table.viewport(), Qt::LeftButton, {}, table.visualRect(table.model()->index(0, 0)).center());
    QTRY_VERIFY(test::native_widget_has_focus(dialog, table));
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Down);
    const auto second = table.model()->index(1, 0);
    QCOMPARE(table.selectionModel()->selectedRows(), QModelIndexList{second});

    struct Step { Qt::Key key; QWidget* destination; };
    QList<Step> steps{{Qt::Key_Backtab, &find<QPushButton>(dialog, "findEvents")}, {Qt::Key_Tab, &table}};
    if (paged) steps.append({Qt::Key_Tab, &page});
    steps.append({Qt::Key_Tab, &crossing});
    steps.append({Qt::Key_Tab, &confirmed});
    steps.append({Qt::Key_Backtab, &crossing});
    if (paged) steps.append({Qt::Key_Backtab, &page});
    steps.append({Qt::Key_Backtab, &table});
    if (paged) steps.append({Qt::Key_Tab, &page});
    steps.append({Qt::Key_Tab, &crossing});
    if (confirmation) steps.append({Qt::Key_Tab, &confirmed});
    for (const auto& step : steps) {
        QTest::keyClick(QApplication::focusWidget(), step.key,
                        step.key == Qt::Key_Backtab ? Qt::ShiftModifier : Qt::NoModifier);
        QTRY_VERIFY2_WITH_TIMEOUT(test::native_widget_has_focus(dialog, *step.destination),
                                  qPrintable(test::native_focus_details(dialog, table)), 1500);
        QCOMPARE(table.selectionModel()->selectedRows(), QModelIndexList{second});
    }
    qInfo() << "Tab and Shift+Tab preserved event 2; page selector enabled:" << paged
            << "Space on" << QApplication::focusWidget()->objectName();
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Space);
    QTRY_VERIFY(!dialog.isVisible());
}

constexpr int dense_frame_count = 1'000'000;

bool writeDenseLog(const QString& path, bool gaps)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    QByteArray chunk;
    for (int i = 0; i < dense_frame_count; ++i) {
        chunk += "(1." + QByteArray::number(dense_frame_count - i).rightJustified(9, '0') + ") can0 123#";
        if (!gaps) {
            const auto period = i % 510;
            chunk += QByteArray::number(std::min(period, 510 - period), 16).rightJustified(2, '0');
        } else if (i == 0) {
            chunk += "08";
        }
        chunk += '\n';
        if (i % 4096 == 4095) {
            if (file.write(chunk) != chunk.size()) {
                return false;
            }
            chunk.clear();
        }
    }
    return file.write(chunk) == chunk.size() && file.flush();
}

constexpr auto profile_text = "BO_ 291 Message: 1 Unit\n SG_ Sample : 0|8@1+ (1,0) [0|255] \"deg\" Unit\n";

QByteArray uiProbe(QWidget& window, const QString& operation)
{
    QProcess probe;
    probe.start(QCoreApplication::applicationDirPath() + u"/adw_windows_uia_probe.exe"_s,
                {QString::number(window.winId()), operation});
    if (!QTest::qWaitFor([&] { return probe.state() == QProcess::NotRunning; }, 5000) || probe.exitCode() != 0) {
        qWarning().noquote() << probe.readAllStandardError();
        return {};
    }
    auto result = probe.readAllStandardOutput().trimmed();
    return result;
}

void wheel(QWidget& widget, int delta)
{
    const auto cursor = widget.rect().center();
    QWheelEvent event(cursor, widget.mapToGlobal(cursor), {}, QPoint(0, delta),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(&widget, &event);
}

// Use the scrollbar or wheel without changing the keyboard focus.
void scrollToRead(QScrollArea& area, QWidget& field, bool drag, Qt::Edge edge = Qt::BottomEdge)
{
    auto* bar = area.verticalScrollBar();
    const int top = field.mapTo(area.widget(), QPoint{}).y();
    const int position = edge == Qt::TopEdge ? top - 2 : top + field.height() + 4 - area.viewport()->height();
    QVERIFY(position > 0 && position < bar->maximum());
    if (drag) {
        QStyleOptionSlider option;
        option.initFrom(bar);
        option.orientation = bar->orientation();
        option.minimum = bar->minimum();
        option.maximum = bar->maximum();
        option.pageStep = bar->pageStep();
        const auto thumb = [&](int value) {
            option.sliderValue = option.sliderPosition = value;
            return bar->style()->subControlRect(QStyle::CC_ScrollBar, &option, QStyle::SC_ScrollBarSlider, bar).center();
        };
        const auto from = thumb(bar->value());
        const auto to = thumb(position);
        QCOMPARE(QApplication::widgetAt(bar->mapToGlobal(from)), bar);
        QTest::mousePress(bar, Qt::LeftButton, {}, from);
        QMouseEvent move(QEvent::MouseMove, QPointF(to), QPointF(bar->mapToGlobal(to)),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(bar, &move);
        QTest::mouseRelease(bar, Qt::LeftButton, {}, to);
    } else {
        bar->triggerAction(QAbstractSlider::SliderToMinimum);
        for (int steps = 0; bar->value() < position && steps < 1000; ++steps)
            wheel(*area.viewport(), -8);
    }
    QVERIFY(qAbs(bar->value() - position) < 12);
}

void checkReadingField(QScrollArea& area, QLineEdit& field, const char* stage)
{
    const QRect bounds(field.mapTo(area.viewport(), QPoint{}), field.size());
    const auto visible = bounds.intersected(area.viewport()->rect());
    qInfo() << stage << "Dwell viewport" << bounds << "visible" << visible
            << "scroll" << area.verticalScrollBar()->value() << "DPR" << area.devicePixelRatioF();
    QCOMPARE(visible, bounds);
    QCOMPARE(QApplication::widgetAt(field.mapToGlobal(field.rect().center())), &field);
    QCOMPARE(field.displayText(), "100000000");
    QCOMPARE(field.cursorPositionAt(QPoint(1, field.height()/2)), 0);
    QCOMPARE(field.cursorPositionAt(QPoint(field.width()-2, field.height()/2)), field.text().size());
}

void pan(QWidget& widget, int pixels)
{
    const auto start = widget.rect().center();
    const auto finish = start + QPoint(pixels, 0);
    QTest::mousePress(&widget, Qt::LeftButton, Qt::NoModifier, start);
    QMouseEvent move(QEvent::MouseMove, finish, widget.mapToGlobal(finish), Qt::NoButton,
                     Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&widget, &move);
    QTest::mouseRelease(&widget, Qt::LeftButton, Qt::NoModifier, finish);
}

struct Gate {
    std::mutex mutex;
    std::condition_variable condition;
    std::atomic<unsigned> entered{};
    std::atomic<unsigned> stopped{};
    std::atomic<unsigned> completed{};
    unsigned released{};

    void release(unsigned through)
    {
        std::lock_guard lock(mutex);
        released = through;
        condition.notify_all();
    }
};

struct GateRelease {
    Gate& gate;
    ~GateRelease() { gate.release(100); }
};

std::shared_ptr<const application::CanLog> import(const QString& path)
{
    application::ImportSession reader;
    if (!reader.start(std::filesystem::path(path.toStdWString()))) {
        throw std::runtime_error("Import did not start");
    }
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    do {
        if (auto outcome = reader.poll().outcome; outcome && outcome->log) {
            return std::make_shared<const application::CanLog>(std::move(*outcome->log));
        }
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("Import did not complete");
}

std::pair<qulonglong, qulonglong> memory()
{
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
        throw std::runtime_error("GetProcessMemoryInfo");
    }
    return {counters.WorkingSetSize, counters.PrivateUsage};
}

class Measurement {
public:
    Measurement() : baseline(memory()), peak(baseline)
    {
        operation.start();
        heartbeat.start();
        pulse.setTimerType(Qt::PreciseTimer);
        QObject::connect(&pulse, &QTimer::timeout, &pulse, [this] { sample(); });
        pulse.start(5);
    }

    void sample()
    {
        delay = std::max(delay, heartbeat.nsecsElapsed());
        heartbeat.restart();
        const auto current = memory();
        peak.first = std::max(peak.first, current.first);
        peak.second = std::max(peak.second, current.second);
    }

    const std::pair<qulonglong, qulonglong> baseline;
    std::pair<qulonglong, qulonglong> peak;
    QElapsedTimer operation, heartbeat;
    QTimer pulse;
    qint64 delay{};
};

class PlotPaints final : public QObject {
public:
    int count{};

protected:
    bool eventFilter(QObject*, QEvent* event) override
    {
        if (event->type() == QEvent::Paint) {
            ++count;
        }
        return false;
    }
};

} // namespace

class DesktopSignalPlotTest final : public QObject {
    Q_OBJECT
private Q_SLOTS:
    void timeAxisCaption_data()
    {
        QTest::addColumn<QString>("language");
        QTest::addColumn<int>("height");
        QTest::newRow("ru-compact") << u"ru"_s << 95;
        QTest::newRow("ja-compact") << u"ja"_s << 95;
        QTest::newRow("ru-tall") << u"ru"_s << 230;
        QTest::newRow("ja-tall") << u"ja"_s << 230;
    }

    void timeAxisCaption()
    {
        QFETCH(QString, language);
        QFETCH(int, height);
        QTemporaryDir dir;
        const auto path = dir.filePath(u"axis.candump"_s);
        QVERIFY(write(path, "(0.000000000) can0 123#01\n"));
        application::TimeSeriesSnapshot snapshot{import(path), {}, {}, {{{0, 1, 0}}, {}}};
        desktop::SignalPlotView view;
        QTranslator translator;
        QVERIFY(translator.load(u":/i18n/adw_"_s + language));
        QVERIFY(QCoreApplication::installTranslator(&translator));
        const auto caption = view.tr("Relative time (s)");
        QVERIFY(caption != u"Relative time (s)"_s);
        auto font = view.font();
        font.setPixelSize(22);
        view.setFont(font);
        auto palette = view.palette();
        palette.setColor(QPalette::Base, Qt::white);
        palette.setColor(QPalette::Text, Qt::black);
        view.setPalette(palette);
        view.resize(560, height);
        view.setSeries(&snapshot);
        const auto actual = view.grab().toImage();
        const auto dpr = actual.devicePixelRatio();
        // Find the bottom border in the actual raster, independently of plotRect().
        int bottom = -1;
        for (int y = 0; y < actual.height(); ++y) {
            int run = 0;
            for (int x = 0; x < actual.width(); ++x) {
                run = qGray(actual.pixel(x, y)) < 128 ? run + 1 : 0;
                if (run > actual.width() / 2) {
                    bottom = y;
                    break;
                }
            }
        }
        QVERIFY(bottom > 0);

        // Compare to the complete localized glyphs drawn on an unclipped reference surface.
        QImage reference(actual.size(), QImage::Format_RGB32);
        reference.setDevicePixelRatio(dpr);
        reference.fill(Qt::white);
        QPainter painter(&reference);
        painter.setPen(Qt::black);
        painter.setFont(view.font());
        painter.drawText(QRectF(0, 0, view.width(), view.height()), Qt::AlignTop | Qt::AlignHCenter, caption);
        painter.end();
        const auto inkHeight = [](const QImage& image, int start) {
            int first = image.height(), last = -1;
            for (int y = start; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    if (qGray(image.pixel(x, y)) < 128) {
                        first = std::min(first, y);
                        last = y;
                        break;
                    }
                }
            }
            return std::max(0, last - first + 1);
        };
        const auto expected = inkHeight(reference, 0);
        const auto visible = inkHeight(actual, bottom + qRound((2 + view.fontMetrics().height()) * dpr));
        QVERIFY(expected > 0);
        QVERIFY2(std::abs(visible - expected) <= qCeil(dpr),
                 qPrintable(u"Caption ink %1 px; unclipped %2 px; widget %3 DIP; DPR %4"_s
                            .arg(visible).arg(expected).arg(view.height()).arg(dpr)));
    }

    void navigation()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(u"plot.dbc"_s);
        const auto file = dir.filePath(u"plot.candump"_s);
        QByteArray input("(9007199.254741010) can0 123#0A\n");
        for (int i = 1; i < 511; ++i) {
            input += "(9007199.254741005) can0 124#AA\n";
        }
        input += "(9007199.254741000) can0 123#0A\n"
                 "(9007199.254741000) can0 123#0A\n"
                 "(9007199.254741000) can0 123#\n"
                 "(9007199.254741000) can0 123#14\n"
                 "(9007199.254741001) can0 123#15\n";
        QVERIFY(write(dbc, profile_text) && write(file, input));
        desktop::MainWindow window;
        const auto exposed = test::show_native_window(window);
        QVERIFY2(exposed.isEmpty(), qPrintable(exposed));
        PlotUi ui(window);
        QVERIFY(window.openLog(file) && window.openDbc(dbc));
        QTRY_COMPARE(ui.frames.model()->rowCount(), 512);
        QTRY_VERIFY(find<QLabel>(window, "dbcLoadStatus").text().startsWith(u"DBC loaded"_s));
        ui.frames.selectRow(511);
        QVERIFY(!ui.plot.isEnabled());
        ui.bind.click();
        ui.signals_table.selectRow(0);
        QVERIFY(ui.plot.isEnabled());

        QVERIFY(uiProbe(window, u"grid"_s).contains("rows=512"));
        auto* accessible = QAccessible::queryAccessibleInterface(&ui.frames);
        QVERIFY(accessible && accessible->tableInterface());
        auto* cell = accessible->tableInterface()->cellAt(511, 0);
        QVERIFY(cell);
        const auto old = QAccessible::uniqueId(cell);
        const QPersistentModelIndex oldIndex(ui.frames.model()->index(511, 0));

        ui.plot.click();
        QTRY_COMPARE(ui.status.text(), u"5 samples · 1 gaps"_s);
        QCOMPARE(ui.source.text(), u"Frame 512 · Line 512"_s);
        QCOMPARE(ui.time.text(), u"9007199.254741000 s · Relative -0.000000010 s"_s);
        QVERIFY(test::prepare_native_focus(window, ui.view));
        QTest::keyClick(&ui.view, Qt::Key_Right);
        QCOMPARE(ui.selectSource(), 512);
        QCOMPARE(ui.source.text(), u"Frame 513 · Line 513"_s);
        QCOMPARE(ui.value.text(), u"10 deg"_s);
        QVERIFY(!oldIndex.isValid() && !QAccessible::accessibleInterface(old));
        QVERIFY(test::native_widget_has_focus(window, ui.view));
        QCOMPARE(uiProbe(window, u"value=Plot point physical value or diagnostic"_s), QByteArray("10 deg"));
        const auto provenance = uiProbe(window, u"value=Plot point CAN source frame and file line"_s);
        QVERIFY(provenance.startsWith("Frame 513") && provenance.endsWith("Line 513"));
        QTest::keyClick(&ui.view, Qt::Key_Right);
        QCOMPARE(ui.selectSource(), 513);
        QCOMPARE(ui.value.text(), u"Short payload"_s);
        QTest::keyClick(&ui.view, Qt::Key_Right);
        QCOMPARE(ui.selectSource(), 514);
        QCOMPARE(ui.value.text(), u"20 deg"_s);
        QTest::keyClick(&ui.view, Qt::Key_Left);
        QCOMPARE(ui.selectSource(), 513);
        find<QPushButton>(window, "goToPlotSource").click();
        QVERIFY(test::native_widget_has_focus(window, ui.frames));
        ui.frames.selectRow(3);
        QCOMPARE(ui.selectSource(), 515);
        QCOMPARE(ui.time.text(), u"9007199.254741001 s · Relative -0.000000009 s"_s);

        find<QLineEdit>(window, "filterId").setText(u"124"_s);
        find<QPushButton>(window, "applyFilters").click();
        QTRY_COMPARE(ui.frames.model()->rowCount(), 510);
        QCOMPARE(ui.source.text(), u"Frame 516 · Line 516"_s);
        QVERIFY(find<QLabel>(window, "plotSourceHint").text().contains(u"hidden"_s));
        find<QPushButton>(window, "clearFiltersForPlotSource").click();
        ui.frames.selectRow(0); // Select another source before processing the analysis outcome.
        QTRY_COMPARE(static_cast<desktop::CanFrameTableModel*>(ui.frames.model())->frameCount(), 516);
        QCOMPARE(ui.selectSource(), -1);
        QCOMPARE(ui.source.text(), QString{});
        find<QPushButton>(window, "nextFramePage").click();
        ui.frames.selectRow(3);
        find<QLineEdit>(window, "filterId").setText(u"124"_s);
        find<QPushButton>(window, "applyFilters").click();
        QTRY_COMPARE(ui.frames.model()->rowCount(), 510);
        find<QPushButton>(window, "clearFiltersForPlotSource").click();
        QTRY_COMPARE(ui.selectSource(), 515);
        QVERIFY(test::native_widget_has_focus(window, ui.frames));
        QCOMPARE(ui.status.text(), u"5 samples · 1 gaps"_s);

        auto& collapse = find<QPushButton>(window, "collapsePlot");
        auto& close = find<QPushButton>(window, "closePlot");
        auto& scroll = find<QScrollArea>(window, "workspaceScroll");
        window.resize(420, 305);
        scroll.ensureWidgetVisible(&collapse);
        QVERIFY(test::prepare_native_focus(window, collapse));
        const int expanded = ui.panel.height();
        QTest::keyClick(&collapse, Qt::Key_Space);
        QVERIFY(!ui.view.isVisible());
        QTRY_VERIFY(ui.panel.height() < expanded);
        QTest::keyClick(&collapse, Qt::Key_Space);
        QVERIFY(ui.view.isVisible());
        QCOMPARE(ui.source.text(), u"Frame 516 · Line 516"_s);
        find<QPushButton>(window, "plotFit").click();
        ui.view.repaint();
        QTest::mouseClick(&ui.view, Qt::LeftButton, Qt::NoModifier, ui.view.plotRect().bottomLeft().toPoint());
        QCOMPARE(ui.selectSource(), 511); // Same pixel for two frames. Resolve by source index.
        QVERIFY(test::prepare_native_focus(window, collapse));
        QTest::keyClick(&collapse, Qt::Key_Tab);
        QVERIFY(test::native_widget_has_focus(window, close));
        QTest::keyClick(&close, Qt::Key_Space);
        QVERIFY(ui.panel.isHidden());
        QVERIFY(test::native_widget_has_focus(window, ui.signals_table));
        qInfo("Native navigation and focus, Qt device pixel ratio %.2f", window.devicePixelRatioF());
    }

    void emptyAndSegments()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(u"plot.dbc"_s);
        const auto file = dir.filePath(u"plot.candump"_s);
        QVERIFY(write(dbc, profile_text));
        const auto data = desktop::loadHashedDbc(std::filesystem::path(dbc.toStdWString()), {});
        const auto profile = std::make_shared<const application::DbcProfileSnapshot>(
            application::DbcProfileSnapshot{"plot.dbc", std::get<application::HashedDbc>(data)});
        desktop::SignalPlotPanel panel;
        panel.resize(700, 270);
        const auto exposed = test::show_native_window(panel);
        QVERIFY2(exposed.isEmpty(), qPrintable(exposed));
        const auto open = [&] {
            panel.open({import(file), profile, "can0", {"can0", {core::CanIdFormat::standard, 0x123}, "Sample"}}, 0);
        };
        auto& status = find<QLabel>(panel, "plotStatus");
        auto& value = find<QLineEdit>(panel, "plotPointValue");
        auto& view = find<desktop::SignalPlotView>(panel, "signalPlotView");
        QVERIFY(write(file, ""));
        open();
        QTRY_COMPARE(status.text(), u"No numeric samples · 0 gaps"_s);
        QVERIFY(view.isHidden());
        QVERIFY(write(file, "(1.000000000) can0 123#\n"));
        open();
        QTRY_COMPARE(status.text(), u"No numeric samples · 1 gaps"_s);
        QCOMPARE(value.text(), u"Short payload"_s);
        QVERIFY(find<QPushButton>(panel, "goToPlotSource").isEnabled());
        QVERIFY(write(file, "(1.000000000) can0 123#0A\n"));
        open();
        QTRY_COMPARE(status.text(), u"1 samples · 0 gaps"_s);
        QCOMPARE(value.text(), u"10 deg"_s);
        QVERIFY(write(file, "(1.000000000) can0 123#0A\n(1.000000001) can0 123#0A\n"));
        open();
        QTRY_COMPARE(status.text(), u"2 samples · 0 gaps"_s);
        QTest::keyClick(&view, Qt::Key_Right);
        QCOMPARE(panel.source(), std::optional<core::FrameIndex>(1));
        QCOMPARE(value.text(), u"10 deg"_s);

        const QByteArray first("(1.000000000) can0 123#0A\n");
        const QByteArray last("(1.000000000) can0 123#14\n");
        const auto center_pixel = [&] {
            view.clearSelection();
            auto image = view.grab().toImage();
            const auto dpr = view.devicePixelRatioF();
            return image.pixelColor(qRound(((77 + view.width() - 15) / 2.) * dpr),
                                    qRound(view.plotRect().center().y() * dpr));
        };
        QVERIFY(write(file, first + last));
        open();
        QTRY_COMPARE(status.text(), u"2 samples · 0 gaps"_s);
        const auto line = center_pixel();
        QVERIFY(line != view.palette().color(QPalette::Base));
        QVERIFY(write(file, first + "(1.000000000) can0 123#\n" + last));
        open();
        QTRY_COMPARE(status.text(), u"2 samples · 1 gaps"_s);
        QCOMPARE(center_pixel(), view.palette().color(QPalette::Base));
    }

    void gapMarkersAndZoom()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(u"plot.dbc"_s);
        const auto file = dir.filePath(u"gaps.candump"_s);
        QVERIFY(write(dbc, profile_text));
        QVERIFY(write(file, "(1.000000000) can0 123#0A\n"
                            "(1.000499990) can0 123#\n"
                            "(1.000500010) can0 123#0000\n"
                            "(1.001000000) can0 123#14\n"));
        auto loaded = desktop::loadHashedDbc(std::filesystem::path(dbc.toStdWString()), {});
        QVERIFY(std::holds_alternative<application::HashedDbc>(loaded));
        const auto profile = std::make_shared<const application::DbcProfileSnapshot>(application::DbcProfileSnapshot{
            "plot.dbc", std::get<application::HashedDbc>(std::move(loaded))});
        desktop::SignalPlotPanel panel;
        panel.resize(700, 270);
        panel.open({import(file), profile, "can0", {"can0", {core::CanIdFormat::standard, 0x123}, "Sample"}}, 0);
        const auto exposed = test::show_native_window(panel);
        QVERIFY2(exposed.isEmpty(), qPrintable(exposed));
        QTRY_COMPARE(find<QLabel>(panel, "plotStatus").text(), u"2 samples · 2 gaps"_s);
        auto& view = find<desktop::SignalPlotView>(panel, "signalPlotView");
        QVERIFY(test::prepare_native_focus(panel, view));
        QTest::keyClick(&view, Qt::Key_Right);
        QCOMPARE(panel.source(), std::optional<core::FrameIndex>{1});
        QCOMPARE(find<QLineEdit>(panel, "plotPointValue").text(), u"Short payload"_s);
        QTest::keyClick(&view, Qt::Key_Right);
        QCOMPARE(panel.source(), std::optional<core::FrameIndex>{2});
        QCOMPARE(find<QLineEdit>(panel, "plotPointValue").text(), u"Payload length mismatch"_s);
        QCOMPARE(find<QLineEdit>(panel, "plotPointSource").text(), u"Frame 3 · Line 3"_s);
        QTest::keyClick(&view, Qt::Key_Right);
        QCOMPARE(panel.source(), std::optional<core::FrameIndex>{3});

        // Read the marker band as device pixels, away from axes and the selection overlay.
        const auto markerRuns = [&] {
            view.clearSelection();
            const auto image = view.grab().toImage();
            const auto dpr = view.devicePixelRatioF();
            const int middle = qRound((77 + view.width() - 15) * dpr / 2);
            const int row = qRound((view.plotRect().bottom() - 5) * dpr);
            const int margin = qRound(2 * dpr);
            const auto ink = view.palette().color(QPalette::Text);
            int runs = 0;
            bool previous = false;
            for (int x = middle - 70; x <= middle + 70; ++x) {
                bool marked = false;
                for (int y = row - margin; y <= row + margin; ++y) {
                    marked |= image.pixelColor(x, y) == ink;
                }
                runs += marked && !previous;
                previous = marked;
            }
            return runs;
        };
        view.fit();
        QCOMPARE(markerRuns(), 1);
        for (int i = 0; i < 26; ++i) {
            view.zoom(true);
        }
        QCOMPARE(markerRuns(), 2);
    }

    void cancelsAndCloses()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(u"plot.dbc"_s);
        const auto file = dir.filePath(u"plot.candump"_s);
        QVERIFY(write(dbc, profile_text) && write(file, "(1.000000000) can0 123#0A\n"));
        auto gate = std::make_shared<Gate>();
        GateRelease release{*gate};
        auto window = std::make_unique<desktop::MainWindow>(desktop::loadHashedDbc, [gate](const auto& input, std::stop_token stop) {
            std::unique_lock lock(gate->mutex);
            const auto call = ++gate->entered;
            gate->condition.wait_for(lock, 5s, [&] { return gate->released >= call; });
            gate->stopped += stop.stop_requested() ? 1U : 0U;
            const auto result = application::build_time_series(input.log, input.profile, input.bound_interface, input.selection);
            ++gate->completed;
            return result; // Intentionally return a late success after cancellation.
        });
        const auto exposed = test::show_native_window(*window);
        QVERIFY2(exposed.isEmpty(), qPrintable(exposed));
        PlotUi ui(*window);
        QVERIFY(window->openLog(file) && window->openDbc(dbc));
        QTRY_COMPARE(ui.frames.model()->rowCount(), 1);
        QTRY_VERIFY(find<QLabel>(*window, "dbcLoadStatus").text().startsWith(u"DBC loaded"_s));
        ui.frames.selectRow(0);
        ui.bind.click();
        ui.signals_table.selectRow(0);
        ui.plot.click();
        QTRY_COMPARE(gate->entered.load(), 1U);
        find<QPushButton>(*window, "cancelPlot").click();
        QCOMPARE(ui.status.text(), u"Cancelling…"_s);
        gate->release(1);
        QTRY_VERIFY(ui.status.text().startsWith(u"Plot cancelled"_s));
        QVERIFY(ui.source.text().isEmpty());
        find<QPushButton>(*window, "retryPlot").click();
        QTRY_COMPARE(gate->entered.load(), 2U);
        find<QPushButton>(*window, "unbindDbcProfile").click();
        QVERIFY(ui.status.text().contains(u"DBC binding changed"_s));
        gate->release(2);
        QTRY_COMPARE(gate->completed.load(), 2U);
        QVERIFY(ui.status.text().contains(u"DBC binding changed"_s));
        ui.bind.click();
        ui.signals_table.selectRow(0);
        ui.plot.click();
        QTRY_COMPARE(gate->entered.load(), 3U);
        find<QPushButton>(*window, "closePlot").click();
        QVERIFY(ui.panel.isHidden());
        QCOMPARE(gate->completed.load(), 2U);
        ui.signals_table.selectRow(0);
        ui.plot.click();
        QCOMPARE(gate->entered.load(), 3U);
        gate->release(3);
        QTRY_COMPARE(gate->entered.load(), 4U);
        QVERIFY(window->close());
        window.reset();
        QCOMPARE(gate->completed.load(), 3U);
        gate->release(4);
        QTRY_COMPARE(gate->stopped.load(), 4U);
        QTRY_COMPARE(gate->completed.load(), 4U);
    }

    void invalidationReleasesSnapshots_data()
    {
        QTest::addColumn<bool>("changeSource");
        QTest::addColumn<int>("late");
        QTest::addColumn<bool>("comparison");
        for (const bool change : {false, true}) {
            const auto action = change ? QByteArray("source-change") : QByteArray("close-plot");
            for (const bool comparison : {false, true}) {
                const auto prefix = comparison ? QByteArray("comparison-") + action : action;
                QTest::newRow((prefix + "-success").constData()) << change << 0 << comparison;
                QTest::newRow((prefix + "-error").constData()) << change << 1 << comparison;
                QTest::newRow((prefix + "-cancelled").constData()) << change << 2 << comparison;
            }
        }
    }

    void invalidationReleasesSnapshots()
    {
        QFETCH(bool, changeSource);
        QFETCH(int, late);
        QFETCH(bool, comparison);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(u"old.dbc"_s);
        const auto file = dir.filePath(u"old.candump"_s);
        QVERIFY(write(dbc, QByteArray(profile_text) + "BO_ 292 Other: 1 Unit\n SG_ Second : 0|8@1+ (1,0) [0|255] \"u\" Unit\n")
                && write(file, "(1.000000000) can0 123#08\n(1.000000000) can0 124#11\n"));
        auto loaded = desktop::loadHashedDbc(std::filesystem::path(dbc.toStdWString()), {});
        QVERIFY(std::holds_alternative<application::HashedDbc>(loaded));
        auto profile = std::make_shared<const application::DbcProfileSnapshot>(application::DbcProfileSnapshot{
            "old.dbc", std::get<application::HashedDbc>(std::move(loaded))});
        auto log = import(file);
        const std::weak_ptr<const application::CanLog> oldLog = log;
        const std::weak_ptr<const application::DbcProfileSnapshot> oldProfile = profile;

        auto gate = std::make_shared<Gate>();
        auto threadId = std::make_shared<std::atomic<DWORD>>();
        GateRelease release{*gate};
        QWidget window;
        QVBoxLayout layout(&window);
        QPushButton sentinel(u"Keep keyboard focus"_s);
        desktop::SignalPlotPanel panel([gate, threadId, late](const auto& input, std::stop_token stop)
            -> application::TimeSeriesSnapshotResult {
            if (input.selection.signal_name == "Second") {
                return application::build_time_series(input.log, input.profile, input.bound_interface, input.selection, stop);
            }
            {
                std::unique_lock lock(gate->mutex);
                threadId->store(GetCurrentThreadId());
                ++gate->entered;
                gate->condition.wait_for(lock, 10s, [&] { return gate->released != 0; });
                gate->stopped += stop.stop_requested() ? 1U : 0U;
            }
            if (late == 1) {
                return core::TimeSeriesError::invalid_source;
            }
            if (late == 2) {
                return core::TimeSeriesError::cancelled;
            }
            return application::build_time_series(input.log, input.profile, input.bound_interface, input.selection);
        });
        layout.addWidget(&sentinel);
        layout.addWidget(&panel);
        window.resize(750, 400);
        const auto exposed = test::show_native_window(window);
        QVERIFY2(exposed.isEmpty(), qPrintable(exposed));
        if (comparison) {
            panel.open({log, profile, "can0", {"can0", {core::CanIdFormat::standard, 0x124}, "Second"}}, 1);
            QTRY_VERIFY(panel.canAdd());
            panel.add({log, profile, "can0", {"can0", {core::CanIdFormat::standard, 0x123}, "Sample"}}, 0);
        } else {
            panel.open({log, profile, "can0", {"can0", {core::CanIdFormat::standard, 0x123}, "Sample"}}, 0);
        }
        QVERIFY(test::prepare_native_focus(window, sentinel));
        QTRY_COMPARE(gate->entered.load(), 1U);
        std::unique_ptr<void, decltype(&CloseHandle)> worker(OpenThread(SYNCHRONIZE, FALSE, threadId->load()), &CloseHandle);
        QVERIFY(worker);
        const auto timers = panel.findChildren<QTimer*>(Qt::FindDirectChildrenOnly);
        QCOMPARE(timers.size(), 1);
        auto* pollTimer = timers.front();
        QVERIFY(pollTimer->isActive());
        QSignalSpy published(&panel, &desktop::SignalPlotPanel::sourceChanged);
        if (changeSource) {
            panel.contextChanged(std::make_shared<const application::CanLog>(), {});
        } else {
            panel.dismiss();
        }
        QCOMPARE(panel.isHidden(), !changeSource);
        QVERIFY(!panel.request());
        log.reset();
        profile.reset();
        QVERIFY(!oldLog.expired() && !oldProfile.expired());
        const auto fields = [&] {
            return QStringList{find<QLabel>(panel, "plotStatus").text(), find<QLineEdit>(panel, "plotTitle").text(),
                find<QLineEdit>(panel, "plotPointTime").text(), find<QLineEdit>(panel, "plotPointValue").text(),
                find<QLineEdit>(panel, "plotPointSource").text()};
        };
        const auto expected = fields();
        QVERIFY(expected[2].isEmpty() && expected[3].isEmpty() && expected[4].isEmpty());
        const bool pollingDuringInvalidation = pollTimer->isActive();
        QCOMPARE(WaitForSingleObject(worker.get(), 0), DWORD{WAIT_TIMEOUT});
        gate->release(1);
        QVERIFY(QTest::qWaitFor([&] { return WaitForSingleObject(worker.get(), 0) == WAIT_OBJECT_0; }, 5000));
        const bool reclaimed = QTest::qWaitFor([&] {
            return oldLog.expired() && oldProfile.expired() && !pollTimer->isActive();
        }, 1000);
        const bool sameFields = fields() == expected;
        const bool sameFocus = test::native_widget_has_focus(window, sentinel);
        qInfo("worker_exited=1 stop=%u poll_during=%d log_expired=%d dbc_expired=%d poll_after=%d stale_ui=%d focus_preserved=%d",
              gate->stopped.load(), pollingDuringInvalidation, oldLog.expired(), oldProfile.expired(),
              pollTimer->isActive(), !sameFields, sameFocus);
        QCOMPARE(gate->stopped.load(), 1U);
        QCOMPARE(published.size(), 0);
        QVERIFY(sameFields);
        QVERIFY(sameFocus);
        QVERIFY2(reclaimed, "Finished invalidated job still owns the old snapshots or its poll timer is still active");
        QVERIFY(pollingDuringInvalidation);
    }

    void thresholdLifecycle()
    {
        QTemporaryDir dir;
        const auto dbc = dir.filePath(u"events.dbc"_s), file = dir.filePath(u"events.candump"_s);
        QVERIFY(write(dbc, "BO_ 291 Test: 2 Node\n SG_ A : 0|8@1+ (1,0) [0|255] \"km/h\" Node\n"
                           " SG_ B : 8|8@1+ (1,0) [0|255] \"V\" Node\n"));
        // Confirmation comes first in file order; times are ordered by M7a.
        QVERIFY(write(file, "(0.000000007) can0 123#0B00\n(0.000000000) can0 123#0800\n"
                            "(0.000000002) can0 123#0A00\n"));
        desktop::MainWindow window;
        QVERIFY(test::show_native_window(window).isEmpty());
        PlotUi ui(window);
        QVERIFY(window.openLog(file) && window.openDbc(dbc));
        QTRY_COMPARE(ui.frames.model()->rowCount(), 3);
        QTRY_VERIFY(find<QLabel>(window, "dbcLoadStatus").text().startsWith(u"DBC loaded"_s));
        ui.frames.selectRow(0);
        ui.bind.click();
        ui.signals_table.selectRow(0);
        ui.plot.click();
        QTRY_COMPARE(ui.status.text(), u"3 samples · 0 gaps"_s);
        auto& open = find<QPushButton>(window, "openThresholdEvents");
        open.click();
        auto& table = find<QTableView>(window, "eventTable");
        auto& level = find<QLineEdit>(window, "eventThreshold");
        auto& dwell = find<QLineEdit>(window, "eventDwell");
        auto& run = find<QPushButton>(window, "findEvents");
        auto& status = find<QLabel>(window, "eventStatus");
        level.setText(u"10"_s);
        find<QLineEdit>(window, "eventHysteresis").setText(u"1"_s);
        for (auto bad : {u"-1"_s, u"5.5"_s, u"18446744073709551616"_s}) {
            dwell.setText(bad);
            run.click();
            QVERIFY(status.text().contains(u"nonnegative"_s));
            QCOMPARE(table.model()->rowCount(), 0);
        }
        dwell.setText(u"5"_s);
        run.click();
        find<QPushButton>(window, "cancelEvents").click();
        QCOMPARE(status.text(), u"Scan cancelled."_s);
        QCOMPARE(table.model()->rowCount(), 0);
        run.click();
        QTRY_COMPARE(table.model()->rowCount(), 1);
        QCOMPARE(table.model()->index(0,0).data().toInt(), 3);
        QCOMPARE(table.model()->index(0,3).data().toInt(), 1);
        find<QPushButton>(window, "eventCrossingFrame").click();
        QCOMPARE(ui.selectSource(), 2);
        QCOMPARE(ui.value.text(), u"10 km/h"_s);
        QCOMPARE(ui.source.text(), u"Frame 3 · Line 3"_s);
        open.click();
        find<QPushButton>(window, "eventConfirmationFrame").click();
        QCOMPARE(ui.selectSource(), 0);
        QCOMPARE(ui.value.text(), u"11 km/h"_s);
        open.click();
        level.setText(u"15"_s);
        QCOMPARE(table.model()->rowCount(), 0);
        QVERIFY(!find<QPushButton>(window, "eventCrossingFrame").isEnabled());
        run.click();
        QTRY_VERIFY(status.text().startsWith(u"Events found: 0"_s));
        level.setText(u"10"_s);
        run.click();
        QTRY_COMPARE(table.model()->rowCount(), 1);
        ui.signals_table.selectRow(1);
        find<QPushButton>(window, "addPlotSignal").click();
        QCOMPARE(table.model()->rowCount(), 0);
        QTRY_COMPARE(ui.value.text(), u"0 V"_s);
        open.click();
        run.click();
        QTRY_VERIFY(status.text().startsWith(u"Events found: 0"_s));
        find<QComboBox>(window, "activePlotSignal").setFocus();
        auto& selector = find<QComboBox>(window, "activePlotSignal");
        QTest::keyClick(&selector, Qt::Key_Up);
        QTRY_COMPARE(ui.value.text(), u"11 km/h"_s);
        QVERIFY(status.text().isEmpty());
        run.click();
        QTRY_COMPARE(table.model()->rowCount(), 1);
        QVERIFY(window.openDbc(dbc));
        QTRY_COMPARE(table.model()->rowCount(), 0);
        QVERIFY(!table.isVisible());
        QVERIFY(!open.isEnabled());
    }

    void thresholdRuleLabel_data()
    {
        QTest::addColumn<QByteArray>("unit");
        QTest::addColumn<QString>("expected");
        QTest::newRow("percent-placeholder") << QByteArray("rate%1")
            << u"Events found: 1 · Rising 1 rate%1 · hysteresis 0 · dwell 2 ns"_s;
        QTest::newRow("ordinary-unit") << QByteArray("deg")
            << u"Events found: 1 · Rising 1 deg · hysteresis 0 · dwell 2 ns"_s;
    }

    void thresholdRuleLabel()
    {
        QFETCH(QByteArray, unit);
        QFETCH(QString, expected);
        QTemporaryDir dir;
        const auto dbc = dir.filePath(u"units.dbc"_s), file = dir.filePath(u"units.candump"_s);
        QVERIFY(write(dbc, QByteArray(profile_text).replace("\"deg\"", "\"" + unit + "\"")));
        QVERIFY(write(file, "(0.000000000) can0 123#00\n(0.000000002) can0 123#01\n(0.000000004) can0 123#02\n"));
        desktop::MainWindow window;
        QVERIFY(test::show_native_window(window).isEmpty());
        PlotUi ui(window);
        QVERIFY(window.openLog(file) && window.openDbc(dbc));
        QTRY_COMPARE(ui.frames.model()->rowCount(), 3);
        QTRY_VERIFY(find<QLabel>(window, "dbcLoadStatus").text().startsWith(u"DBC loaded"_s));
        ui.frames.selectRow(0);
        ui.bind.click();
        ui.signals_table.selectRow(0);
        ui.plot.click();
        QTRY_COMPARE(ui.status.text(), u"3 samples · 0 gaps"_s);
        find<QPushButton>(window, "openThresholdEvents").click();
        find<QLineEdit>(window, "eventThreshold").setText(u"1"_s);
        find<QLineEdit>(window, "eventDwell").setText(u"2"_s);
        find<QPushButton>(window, "findEvents").click();
        auto& table = find<QTableView>(window, "eventTable");
        QTRY_COMPARE(table.model()->rowCount(), 1);
        QCOMPARE(table.model()->index(0, 0).data().toInt(), 2);
        QCOMPARE(table.model()->index(0, 3).data().toInt(), 3);
        QCOMPARE(find<QLabel>(window, "eventStatus").text(), expected);
        qInfo().noquote() << expected;
    }

    void thresholdPages()
    {
        QTemporaryDir dir;
        const auto dbc = dir.filePath(u"pages.dbc"_s), file = dir.filePath(u"pages.candump"_s);
        QVERIFY(write(dbc, profile_text));
        QByteArray input;
        for (int i = 0; i < 513; ++i) {
            input += "(0.000000000) can0 123#00\n(0.000000000) can0 123#01\n";
        }
        QVERIFY(write(file, input));
        desktop::MainWindow window;
        QVERIFY(test::show_native_window(window).isEmpty());
        PlotUi ui(window);
        QVERIFY(window.openLog(file) && window.openDbc(dbc));
        QTRY_COMPARE(ui.frames.model()->rowCount(), 512);
        QTRY_VERIFY(find<QLabel>(window, "dbcLoadStatus").text().startsWith(u"DBC loaded"_s));
        ui.frames.selectRow(0);
        ui.bind.click();
        ui.signals_table.selectRow(0);
        ui.plot.click();
        QTRY_COMPARE(ui.status.text(), u"1026 samples · 0 gaps"_s);
        find<QPushButton>(window, "openThresholdEvents").click();
        find<QLineEdit>(window, "eventThreshold").setText(u"1"_s);
        find<QPushButton>(window, "findEvents").click();
        auto& table = find<QTableView>(window, "eventTable");
        QTRY_COMPARE(table.model()->rowCount(), 512);
        QCOMPARE(table.model()->index(511,0).data().toInt(), 1024);
        openSecondEvent(table, true, false);
        if (QTest::currentTestFailed()) return;
        QCOMPARE(ui.selectSource(), 3);
        find<QPushButton>(window, "openThresholdEvents").click();
        QVERIFY(!table.model()->headerData(-1, Qt::Horizontal).isValid());
        table.clearSelection();
        QVERIFY(!find<QPushButton>(window, "eventConfirmationFrame").isEnabled());
        QPersistentModelIndex old = table.model()->index(0,0);
        auto& page = find<QSpinBox>(window, "eventPage");
        QCOMPARE(page.maximum(), 2);
        page.setValue(2);
        QVERIFY(!old.isValid());
        QCOMPARE(table.model()->rowCount(), 1);
        QCOMPARE(table.model()->index(0,0).data().toInt(), 1026);
        find<QPushButton>(window, "eventConfirmationFrame").click();
        QCOMPARE(ui.selectSource(), 1025);
        QCOMPARE(ui.source.text(), u"Frame 1026 · Line 1026"_s);
    }

    void thresholdLanguages()
    {
        const auto organization = QCoreApplication::organizationName();
        auto& desktopLanguage = desktop::DesktopLanguage::instance();
        const auto originalLanguage = desktopLanguage.currentLanguage();
        QCoreApplication::setOrganizationName("ADW-threshold-test-" + QUuid::createUuid().toString(QUuid::WithoutBraces));
        const auto restore = qScopeGuard([&] {
            QSettings isolated;
            isolated.setValue("ui/language", originalLanguage);
            desktopLanguage.initialize({originalLanguage});
            isolated.clear();
            QCoreApplication::setOrganizationName(organization);
        });
        desktopLanguage.initialize({"en"});
        auto owner = std::make_unique<desktop::MainWindow>();
        auto& window = *owner;
        QVERIFY(test::show_native_window(window).isEmpty());
        PlotUi ui(window);
        QVERIFY(window.openLog(QFileInfo("steering-demo.candump").absoluteFilePath()));
        QVERIFY(window.openDbc(QFileInfo("steering-demo.dbc").absoluteFilePath()));
        QTRY_COMPARE(ui.frames.model()->rowCount(), 7);
        QTRY_VERIFY(find<QLabel>(window, "dbcLoadStatus").text().startsWith("DBC loaded"));
        QTest::mouseClick(ui.frames.viewport(), Qt::LeftButton, {}, ui.frames.visualRect(ui.frames.model()->index(0,0)).center());
        QTest::mouseClick(&ui.bind, Qt::LeftButton);
        QTRY_COMPARE(ui.signals_table.model()->index(0,0).data().toString(), "SteeringAngle");
        ui.signals_table.selectRow(0);
        QTest::mouseClick(&ui.plot, Qt::LeftButton);
        auto& open = find<QPushButton>(window, "openThresholdEvents");
        QTRY_VERIFY(open.isEnabled());
        QVERIFY(test::prepare_native_focus(window, open));
        QTest::keyClick(&open, Qt::Key_Space);
        auto& dialog = find<QDialog>(window, "thresholdDialog");
        dialog.resize(360, 260);
        auto& level = find<QLineEdit>(dialog, "eventThreshold");
        auto& margin = find<QLineEdit>(dialog, "eventHysteresis");
        auto& dwell = find<QLineEdit>(dialog, "eventDwell");
        auto& run = find<QPushButton>(dialog, "findEvents");
        auto& table = find<QTableView>(dialog, "eventTable");
        auto& cross = find<QPushButton>(dialog, "eventCrossingFrame");
        auto& confirm = find<QPushButton>(dialog, "eventConfirmationFrame");
        auto* scroll = dialog.findChild<QScrollArea*>();
        QVERIFY(scroll);
        auto& summary = find<QLabel>(dialog, "eventSelection");
        for (auto [field, value] : {std::pair{&level,"5"}, {&margin,"1"}, {&dwell,"100000000"}}) {
            QVERIFY(test::prepare_native_focus(dialog, *field));
            field->selectAll();
            QTest::keyClicks(field, value);
        }
        QTest::keyClick(&dwell, Qt::Key_Tab);
        QTRY_VERIFY(run.hasFocus());
        QTest::keyClick(&run, Qt::Key_Space);
        QTRY_COMPARE(table.model()->rowCount(), 1);
        const QStringList expected{"3","1.200000000","5","4","1.300000000","8"};
        const auto checkValues = [&] {
            QCOMPARE(table.selectionModel()->selectedRows(), QModelIndexList{table.model()->index(0,0)});
            for (int col = 0; col < expected.size(); ++col)
                QCOMPARE(table.model()->index(0,col).data().toString(), expected[col]);
            QCOMPARE(level.text(), "5");
            QCOMPARE(margin.text(), "1");
            QCOMPARE(dwell.text(), "100000000");
        };
        const auto choose = [&](const char* id) {
            auto& language = find<QMenu>(window, "languageMenu");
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
            QTest::mouseClick(&language, Qt::LeftButton, {}, language.actionGeometry(&find<QAction>(window,id)).center());
            QTRY_VERIFY(!language.isVisible());
        };
        const auto probe = [&](const QString& query, const QString& expectedText) {
            const auto read = QString::fromUtf8(uiProbe(dialog, query)).remove('\r');
            QCOMPARE(read, expectedText);
            qInfo().noquote() << "External UIA:" << query << read;
        };
        struct Language { const char* action; QString title, threshold; };
        for (const auto* theme : {"lightAppearance","graphiteAppearance"}) {
            find<QAction>(window,theme).trigger();
            const bool drag = QByteArray(theme) == "lightAppearance";
            QVERIFY(test::prepare_native_focus(dialog, confirm));
            scrollToRead(*scroll, dwell, drag);
            checkReadingField(*scroll, dwell, "Dwell before clicking editor");
            QTest::mouseClick(&dwell, Qt::LeftButton);
            QTRY_VERIFY(dwell.hasFocus());
            QTest::keyClick(&dwell, Qt::Key_Home);
            QTest::keyClick(&dwell, Qt::Key_Right);
            scrollToRead(*scroll, dwell, drag, Qt::TopEdge);
            checkReadingField(*scroll, dwell, "Editing at top in EN");
            QVERIFY(dwell.mapTo(scroll->viewport(), QPoint{}).y() < 12);
            for (const auto* action : {"languageRuAction", "languageEnAction"}) {
                choose(action);
                QTRY_VERIFY(test::native_widget_has_focus(dialog, dwell));
                probe("value=" + dwell.accessibleName(), "100000000");
                checkReadingField(*scroll, dwell, action);
                if (QTest::currentTestFailed()) return;
                QCOMPARE(dwell.cursorPosition(), 1);
                checkValues();
            }
            QTest::keyClick(&dwell, Qt::Key_Tab);
            QTRY_VERIFY(run.hasFocus());
            QTest::keyClick(&run, Qt::Key_Backtab, Qt::ShiftModifier);
            QTRY_VERIFY(dwell.hasFocus());

            for (const auto& language : {Language{"languageRuAction",u"Пороговые события"_s,u"Порог (deg)"_s},
                     Language{"languageJaAction",u"しきい値イベント"_s,u"しきい値 (deg)"_s},
                     Language{"languageEnAction","Threshold events","Threshold (deg)"}}) {
                QVERIFY(test::prepare_native_focus(dialog, confirm));
                const bool readDwell = language.title == u"Пороговые события"_s;
                const bool readEnd = language.title == u"しきい値イベント"_s;
                auto* bar = scroll->verticalScrollBar();
                if (readDwell) {
                    scrollToRead(*scroll, dwell, drag);
                    checkReadingField(*scroll, dwell, "EN before translation");
                } else {
                    bar->triggerAction(readEnd ? QAbstractSlider::SliderToMaximum : QAbstractSlider::SliderToMinimum);
                }
                choose(language.action);
                QTRY_COMPARE(dialog.windowTitle(), language.title);
                QTRY_VERIFY(test::native_widget_has_focus(dialog, confirm));
                if (!readDwell) QTRY_COMPARE(bar->value(), readEnd ? bar->maximum() : bar->minimum());
                checkValues();
                QCOMPARE(level.accessibleName(), language.threshold);
                probe("value=" + language.threshold, "5");
                probe("value=" + margin.accessibleName(), "1");
                probe("value=" + dwell.accessibleName(), "100000000");
                QVERIFY(summary.text().contains("1.200000000") && summary.text().contains("5 deg"));
                QVERIFY(summary.text().contains("1.300000000") && summary.text().contains("8 deg"));
                for (auto* button : {&cross, &confirm}) {
                    const auto name = button->accessibleName();
                    QVERIFY(name.contains(button == &cross ? "5 deg" : "8 deg"));
                    probe("name=" + name, "name=" + name + "\nenabled=1");
                }
                // External UIA reads pump the event loop through the translated layout.
                if (readDwell) {
                    checkReadingField(*scroll, dwell, "RU after layout");
                    for (const auto* action : {"languageJaAction", "languageRuAction"}) {
                        choose(action);
                        QTRY_VERIFY(test::native_widget_has_focus(dialog, confirm));
                        probe("value=" + dwell.accessibleName(), "100000000");
                        checkReadingField(*scroll, dwell, action);
                    }
                } else {
                    QCOMPARE(bar->value(), readEnd ? bar->maximum() : bar->minimum());
                }
                QVERIFY(confirm.hasFocus());
                QTest::keyClick(&confirm, Qt::Key_Backtab, Qt::ShiftModifier);
                QTRY_VERIFY(cross.hasFocus());
                QTRY_VERIFY(scroll->viewport()->rect().contains(cross.mapTo(scroll->viewport(), cross.rect().center())));
                const auto folder = qEnvironmentVariable("ADW_TEST_SCREENSHOTS");
                if (!folder.isEmpty())
                    QVERIFY(dialog.grab().save(folder + "/threshold-" + theme + "-" + language.action + ".png"));
                QTest::keyClick(&cross, Qt::Key_Tab);
                QTRY_VERIFY(confirm.hasFocus());
                qInfo() << theme << language.title << dialog.size() << "DPR" << dialog.devicePixelRatioF();
                QTest::keyClick(&confirm, Qt::Key_Space);
                QTRY_COMPARE(ui.selectSource(), 3);
                QCOMPARE(ui.frames.model()->index(3,5).data().toString(), "50 00 27 01");
                QTest::mouseClick(&open, Qt::LeftButton);
                QTRY_VERIFY(test::qt_window_active(dialog));
                QTest::mouseClick(&cross, Qt::LeftButton);
                QTRY_COMPARE(ui.selectSource(), 2);
                QCOMPARE(ui.frames.model()->index(2,5).data().toString(), "32 00 2C 01");
                QTest::mouseClick(&open, Qt::LeftButton);
                QTRY_VERIFY(test::qt_window_active(dialog));
            }
        }
        dwell.setText("0");
        QVERIFY(run.isEnabled());
        run.click();
        QTRY_VERIFY2(run.isEnabled(), qPrintable(find<QLabel>(dialog,"eventStatus").text()));
        qInfo() << "Zero dwell:" << find<QLabel>(dialog,"eventStatus").text();
        QTRY_COMPARE(table.model()->rowCount(), 1);
        QCOMPARE(table.model()->index(0,3).data().toInt(), 3);
        QVERIFY(test::prepare_native_focus(dialog, cross));
        QTest::keyClick(&cross, Qt::Key_Escape);
        QTRY_VERIFY(!dialog.isVisible());
        QTRY_VERIFY(open.hasFocus());
        QTest::keyClick(&open, Qt::Key_Space);
        QTRY_VERIFY(dialog.isVisible());
        SetActiveWindow(reinterpret_cast<HWND>(window.winId()));
        QTest::mouseClick(ui.frames.viewport(), Qt::LeftButton, {}, ui.frames.visualRect(ui.frames.model()->index(0,0)).center());
        choose("languageRuAction");
        QTRY_COMPARE(QApplication::activeWindow(), &window);
        QPointer<QDialog> lifetime(&dialog);
        window.close();
        owner.reset();
        QCoreApplication::processEvents();
        QVERIFY(lifetime.isNull());
    }

    void thresholdBolt()
    {
        const auto dbc = qEnvironmentVariable("ADW_INSPECTOR_BOLT_DBC");
        const auto file = qEnvironmentVariable("ADW_INSPECTOR_BOLT_CANDUMP");
        test::require_bolt_fixture(dbc.toStdWString(), file.toStdWString());
        desktop::MainWindow window;
        QVERIFY(test::show_native_window(window).isEmpty());
        PlotUi ui(window);
        QVERIFY(window.openLog(file) && window.openDbc(dbc));
        QTRY_COMPARE(ui.frames.model()->rowCount(), 512);
        QTRY_VERIFY(find<QLabel>(window, "dbcLoadStatus").text().startsWith(u"DBC loaded"_s));
        find<QLineEdit>(window, "filterEnd").setText(u"0.000000000"_s);
        find<QPushButton>(window, "applyFilters").click();
        QTRY_COMPARE(ui.frames.model()->rowCount(), 3);
        ui.frames.selectRow(2);
        ui.bind.click();
        ui.signals_table.selectRow(0);
        ui.plot.click();
        QTRY_COMPARE(ui.status.text(), u"5999 samples · 0 gaps"_s);
        ui.view.zoom(true);
        auto& open = find<QPushButton>(window, "openThresholdEvents");
        open.click();
        find<QLineEdit>(window, "eventThreshold").setText(u"1"_s);
        find<QLineEdit>(window, "eventHysteresis").setText(u"0.5"_s);
        find<QLineEdit>(window, "eventDwell").setText(u"100000000"_s);
        find<QPushButton>(window, "findEvents").click();
        auto& table = find<QTableView>(window, "eventTable");
        QTRY_COMPARE(table.model()->rowCount(), 2);
        const std::array<QStringList,2> expected{QStringList{u"1636"_s,u"11.670394682"_s,u"1"_s,
            u"1651"_s,u"11.780261609"_s,u"1.5625"_s}, QStringList{u"7006"_s,u"50.029672269"_s,u"1"_s,
            u"7020"_s,u"50.130472165"_s,u"1.875"_s}};
        for (int row=0; row<2; ++row) {
            for (int col=0; col<6; ++col) {
                QCOMPARE(table.model()->index(row,col).data().toString(), expected[row][col]);
            }
            qInfo() << "Observed event" << expected[row];
        }
        openSecondEvent(table, false, true);
        if (QTest::currentTestFailed()) return;
        QCOMPARE(ui.selectSource(), 2);
        QCOMPARE(ui.source.text(), u"Frame 7020 · Line 7020"_s);
        auto& clear = find<QPushButton>(window, "clearFiltersForPlotSource");
        QVERIFY(clear.isVisible());
        clear.click();
        QTRY_COMPARE(ui.selectSource(), 7019);
        qInfo() << "Confirmation FrameIndex" << ui.selectSource();
        QCOMPARE(find<QSpinBox>(window, "framePage").value(), 14);
        QCOMPARE(ui.value.text(), u"1.875 deg"_s);
        QCOMPARE(ui.time.text(), u"50.130472165 s"_s);
        open.click();
        openSecondEvent(table, false, false);
        if (QTest::currentTestFailed()) return;
        QCOMPARE(ui.selectSource(), 7005);
        qInfo() << "Crossing FrameIndex" << ui.selectSource();
        QCOMPARE(ui.source.text(), u"Frame 7006 · Line 7006"_s);
        open.click();
        QTest::mouseClick(table.viewport(), Qt::LeftButton, {}, table.visualRect(table.model()->index(0, 0)).center());
        find<QPushButton>(window, "eventCrossingFrame").click();
        QCOMPARE(ui.selectSource(), 1635);
        QCOMPARE(find<QSpinBox>(window, "framePage").value(), 4);
        QCOMPARE(ui.source.text(), u"Frame 1636 · Line 1636"_s);
        QVERIFY(window.openLog(file));
        QTRY_COMPARE(table.model()->rowCount(), 0);
        QVERIFY(!open.isEnabled());
    }

    void bolt()
    {
        const auto dbc = qEnvironmentVariable("ADW_INSPECTOR_BOLT_DBC");
        const auto file = qEnvironmentVariable("ADW_INSPECTOR_BOLT_CANDUMP");
        QVERIFY(!dbc.isEmpty() && !file.isEmpty());
        test::require_bolt_fixture(dbc.toStdWString(), file.toStdWString());
        desktop::MainWindow window;
        const auto exposed = test::show_native_window(window);
        QVERIFY2(exposed.isEmpty(), qPrintable(exposed));
        PlotUi ui(window);
        QVERIFY(window.openLog(file) && window.openDbc(dbc));
        QTRY_COMPARE(ui.frames.model()->rowCount(), 512);
        QTRY_VERIFY(find<QLabel>(window, "dbcLoadStatus").text().startsWith(u"DBC loaded"_s));
        find<QLineEdit>(window, "filterId").setText(u"1E5"_s);
        find<QLineEdit>(window, "filterEnd").setText(u"0.000000000"_s);
        find<QPushButton>(window, "applyFilters").click();
        QTRY_COMPARE(ui.frames.model()->rowCount(), 1);
        ui.frames.selectRow(0);
        QCOMPARE(ui.selectSource(), 2);
        ui.bind.click();
        ui.signals_table.selectRow(0);
        QCOMPARE(ui.signals_table.model()->index(0, 0).data().toString(), u"SteeringWheelAngle"_s);
        QCOMPARE(ui.signals_table.model()->index(0, 1).data().toString(), u"-7"_s);
        Measurement probe;
        ui.plot.click();
        QTRY_COMPARE(ui.status.text(), u"5999 samples · 0 gaps"_s);
        ui.view.repaint();
        const auto first = probe.operation.nsecsElapsed();
        probe.sample();
        QCOMPARE(ui.time.text(), u"0.000000000 s"_s);
        QCOMPARE(ui.source.text(), u"Frame 3 · Line 3"_s);
        QCOMPARE(ui.value.text(), u"-0.4375 deg"_s);
        QVERIFY(test::activate_native_window(window));
        find<QPushButton>(window, "goToPlotSource").click();
        QCOMPARE(ui.selectSource(), 2);
        QVERIFY(test::native_widget_has_focus(window, ui.frames));
        qInfo("Bolt: can0 standard 0x1E5; frameIndex=2 frame=3 line=3 time_ns=0 raw=-7 physical=-0.4375 deg");
        if (qEnvironmentVariableIsSet("ADW_MEASURE_PLOT")) {
            measure(window, ui, "Bolt", 5999, probe, first);
        }
        probe.pulse.stop();
        find<QPushButton>(window, "clearFilters").click();
        QTRY_COMPARE(static_cast<desktop::CanFrameTableModel*>(ui.frames.model())->frameCount(), 8399);
        auto& page = find<QSpinBox>(window, "framePage");
        page.setValue(6);
        ui.frames.selectRow(441);
        QCOMPARE(ui.selectSource(), 3001);
        QCOMPARE(ui.source.text(), u"Frame 3002 · Line 3002"_s);
        QCOMPARE(ui.time.text(), u"21.430643793 s"_s);
        QCOMPARE(ui.value.text(), u"0.3125 deg"_s);
        page.setValue(1);
        find<QPushButton>(window, "goToPlotSource").click();
        QCOMPARE(page.value(), 6);
        QCOMPARE(ui.selectSource(), 3001);
        QVERIFY(test::native_widget_has_focus(window, ui.frames));
    }

    void compareBolt_data()
    {
        QTest::addColumn<int>("contextChange");
        QTest::newRow("remove-to-one") << 0;
        QTest::newRow("replace-log") << 1;
        QTest::newRow("replace-profile") << 2;
    }

    void compareBolt()
    {
        const auto dbc = qEnvironmentVariable("ADW_INSPECTOR_BOLT_DBC");
        const auto file = qEnvironmentVariable("ADW_INSPECTOR_BOLT_CANDUMP");
        test::require_bolt_fixture(dbc.toStdWString(), file.toStdWString());
        desktop::MainWindow window;
        QVERIFY(test::show_native_window(window).isEmpty());
        PlotUi ui(window);
        QVERIFY(window.openLog(file) && window.openDbc(dbc));
        QTRY_COMPARE(ui.frames.model()->rowCount(), 512);
        QTRY_VERIFY(find<QLabel>(window, "dbcLoadStatus").text().startsWith(u"DBC loaded"_s));
        ui.frames.selectRow(2);
        ui.bind.click();
        const std::array rows{2, 0, 1};
        const std::array names{u"SteeringWheelAngle"_s, u"FLWheelSpd"_s, u"RLWheelSpd"_s};
        const std::array values{u"-0.4375 deg"_s, u"16.3275 km/h"_s, u"16.2342 km/h"_s};
        auto& add = find<QPushButton>(window, "addPlotSignal");
        auto& selector = find<QComboBox>(window, "activePlotSignal");
        auto& remove = find<QPushButton>(window, "removePlotSignal");
        for (int n = 0; n < 3; ++n) {
            ui.frames.selectRow(rows[n]);
            ui.signals_table.selectRow(0);
            QCOMPARE(ui.signals_table.currentIndex().siblingAtColumn(0).data().toString(), names[n]);
            if (n) {
                QVERIFY(test::prepare_native_focus(window, add));
                QTest::keyClick(&add, Qt::Key_Space);
            } else {
                ui.plot.click();
            }
            QTRY_COMPARE(ui.value.text(), values[n]);
            QCOMPARE(selector.count(), n + 1);
        }
        const auto lanes = ui.panel.findChildren<desktop::SignalPlotView*>();
        QCOMPARE(lanes.size(), 3);
        for (auto* lane : lanes) {
            lane->grab();
        }
        QCOMPARE(lanes[1]->valueRange(), lanes[2]->valueRange());
        QVERIFY(lanes[0]->valueRange() != lanes[1]->valueRange());
        QVERIFY(QAccessible::queryAccessibleInterface(&selector)->role() == QAccessible::ComboBox);
        QVERIFY(QAccessible::queryAccessibleInterface(&remove)->role() == QAccessible::Button);
        ui.signals_table.selectRow(0);
        for (const auto& name : {u"Active plotted signal"_s, u"Add selected signal to comparison"_s, u"Remove signal"_s}) {
            QVERIFY(uiProbe(window, u"name="_s + name).contains("enabled=1"));
        }
        for (int n = 2; n >= 0; --n) {
            QVERIFY(test::prepare_native_focus(window, selector));
            if (n != 2) {
                QTest::keyClick(&selector, Qt::Key_Up);
            }
            QCOMPARE(ui.value.text(), values[n]);
            QCOMPARE(ui.time.text(), u"0.000000000 s"_s);
            QCOMPARE(ui.source.text(), u"Frame %1 · Line %1"_s.arg(rows[n] + 1));
            find<QPushButton>(window, "goToPlotSource").click();
            QCOMPARE(ui.selectSource(), rows[n]);
            QCOMPARE(ui.frames.selectionModel()->selectedRows().front().row(), rows[n]);
            QVERIFY(test::native_widget_has_focus(window, ui.frames));
            qInfo() << names[n] << values[n] << ui.source.text();
        }
        QFETCH(int, contextChange);
        if (contextChange) {
            const std::weak_ptr<const application::CanLog> previousLog = ui.panel.request()->log;
            const std::weak_ptr<const application::DbcProfileSnapshot> previousProfile = ui.panel.request()->profile;
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            if (contextChange == 1) {
                const auto replacement = dir.filePath(u"replacement.candump"_s);
                QVERIFY(write(replacement, "(0.000000000) can0 123#FF\n"));
                QVERIFY(window.openLog(replacement));
                QTRY_COMPARE(ui.frames.model()->rowCount(), 1);
                QTRY_VERIFY(previousLog.expired());
            } else {
                const auto replacement = dir.filePath(u"replacement.dbc"_s);
                QVERIFY(write(replacement, profile_text));
                QVERIFY(window.openDbc(replacement));
                QTRY_VERIFY(previousProfile.expired());
            }
            QTRY_VERIFY(!ui.panel.request());
            QCOMPARE(selector.count(), 0);
            QVERIFY(ui.source.text().isEmpty() && ui.value.text().isEmpty());
            QVERIFY(!find<QPushButton>(window, "goToPlotSource").isEnabled());
            return;
        }
        QVERIFY(test::prepare_native_focus(window, remove));
        QTest::keyClick(&remove, Qt::Key_Space);
        QCOMPARE(selector.count(), 2);
        remove.click();
        QCOMPARE(selector.count(), 1);
        QVERIFY(selector.isHidden() && remove.isHidden());
        QCOMPARE(ui.value.text(), values[2]);
        QCOMPARE(ui.selectSource(), 1);
        find<QPushButton>(window, "unbindDbcProfile").click();
        QVERIFY(!ui.panel.request());
        QVERIFY(ui.value.text().isEmpty());
    }

    void singletonRaster()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(u"markers.dbc"_s);
        const auto file = dir.filePath(u"markers.candump"_s);
        QVERIFY(write(dbc, profile_text));
        QVERIFY(write(file, "(1.000000000) can0 123#00\n(1.000000001) can0 123#\n"
                            "(1.000499900) can0 123#0A\n(1.000499900) can0 123#\n"
                            "(1.000499900) can0 123#14\n(1.000499901) can0 123#\n"
                            "(1.000500100) can0 123#0A\n(1.000500101) can0 123#\n"
                            "(1.001000000) can0 123#1E\n"));
        auto loaded = desktop::loadHashedDbc(std::filesystem::path(dbc.toStdWString()), {});
        auto profile = std::make_shared<const application::DbcProfileSnapshot>(application::DbcProfileSnapshot{
            "markers.dbc", std::get<application::HashedDbc>(std::move(loaded))});
        desktop::SignalPlotPanel panel;
        panel.resize(700, 300);
        panel.open({import(file), profile, "can0", {"can0", {core::CanIdFormat::standard, 0x123}, "Sample"}}, 0);
        QVERIFY(test::show_native_window(panel).isEmpty());
        QTRY_COMPARE(find<QLabel>(panel, "plotStatus").text(), u"5 samples · 4 gaps"_s);
        auto& view = find<desktop::SignalPlotView>(panel, "signalPlotView");
        view.clearSelection();
        const auto verify = [&](bool separated) {
            const auto actual = view.grab().toImage();
            const auto dpr = actual.devicePixelRatio();
            const auto ink = view.palette().color(QPalette::Accent);
            const QRectF plot = view.plotRect();
            const auto range = view.viewport();
            const auto center = [&](int ns, int value) {
                const double dx = double(view.timeline().first + ns - range.first) / double(range.last - range.first);
                return QPointF(plot.left() + dx * plot.width(), plot.bottom() - value / 30.0 * plot.height()).toPoint();
            };
            const auto left = center(499900, 10);
            const auto right = center(500100, 10);
            QCOMPARE(right.x() > left.x() + 4, separated);
            QImage expected(actual.size(), QImage::Format_RGB32);
            expected.setDevicePixelRatio(dpr);
            expected.fill(Qt::black);
            QPainter reference(&expected);
            reference.setPen(QPen(ink, 0));
            for (const auto& point : {left, center(499900, 20), right}) {
                reference.drawEllipse(point, 2, 2);
            }
            reference.end();
            // Compare the entire marker group, including the empty pixels between ellipses.
            for (int y = qFloor((center(499900, 20).y() - 4) * dpr); y <= qCeil((left.y() + 4) * dpr); ++y) {
                for (int x = qFloor((left.x() - 4) * dpr); x <= qCeil((right.x() + 4) * dpr); ++x) {
                    QCOMPARE(actual.pixel(x, y) == ink.rgba(), expected.pixel(x, y) == ink.rgba());
                }
            }
        };
        verify(false);
        for (int n = 0; n < 16; ++n) {
            view.zoom(true);
        }
        verify(true);
        pan(view, 13);
        verify(true);
    }

    void fragmentRaster()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(u"raster.dbc"_s);
        const auto file = dir.filePath(u"raster.candump"_s);
        QVERIFY(write(dbc, profile_text));
        QByteArray input;
        int row = 0;
        const auto append = [&](int value) {
            // Repeated times exercise source-order ties. The final extent places
            // many different polygons on exactly the same device column at Fit.
            input += "(1." + QByteArray::number(row++ / 2).rightJustified(9, '0') + ") can0 123#";
            if (value >= 0) {
                input += QByteArray::number(value, 16).rightJustified(2, '0');
            }
            input += '\n';
        };
        for (int i = 0; i < 240; ++i) {
            const int length = i == 132 ? 260 : 1 + i % 7;
            for (int j = 0; j < length; ++j) {
                append(i < 120 ? (j % 3) * 80 : (i + j * 67) % 256);
            }
            append(-1);
        }
        input += "(1.000080000) can0 123#FE\n";
        QVERIFY(write(file, input));
        auto loaded = desktop::loadHashedDbc(std::filesystem::path(dbc.toStdWString()), {});
        auto profile = std::make_shared<const application::DbcProfileSnapshot>(application::DbcProfileSnapshot{
            "raster.dbc", std::get<application::HashedDbc>(std::move(loaded))});
        application::TimeSeriesSession worker;
        (void)worker.submit({import(file), profile, "can0", {"can0", {core::CanIdFormat::standard, 0x123}, "Sample"}});
        std::optional<application::TimeSeriesOutcome> outcome;
        QVERIFY(QTest::qWaitFor([&] { outcome = worker.poll(); return outcome.has_value(); }));
        const auto& indexed = std::get<application::TimeSeriesSnapshot>(outcome->result);
        QVERIFY(!indexed.fragments.empty());
        auto original = indexed;
        original.fragments.clear(); // The reviewed per-segment QPainter path supplies the reference pixels.
        desktop::SignalPlotView actual, reference;
        for (auto* view : {&actual, &reference}) {
            view->resize(530, 165);
            view->setFocusPolicy(Qt::NoFocus);
        }
        const auto dpr = actual.devicePixelRatioF();
        for (int alpha : {255, 83}) {
            auto colors = actual.palette();
            colors.setColor(QPalette::Accent, QColor(192, 66, 159, alpha));
            actual.setPalette(colors);
            reference.setPalette(colors);
            actual.setSeries(&indexed);
            reference.setSeries(&original);
            const auto full = actual.timeline();
            for (auto range : {full, desktop::SignalPlotView::Interval{full.first + 25, full.first + 474},
                               desktop::SignalPlotView::Interval{full.first + 153, full.first + 378}}) {
                actual.setTimeline(full, range);
                reference.setTimeline(full, range);
                const auto drawn = actual.grab().toImage();
                const auto expected = reference.grab().toImage();
                QCOMPARE(drawn.size(), expected.size());
                if (drawn != expected) {
                    for (int y = 0; y < drawn.height(); ++y) {
                        for (int x = 0; x < drawn.width(); ++x) {
                            if (drawn.pixel(x, y) != expected.pixel(x, y)) {
                                qWarning("alpha=%d offset=%llu span=%llu pixel=(%d,%d) actual=%08x expected=%08x",
                                         alpha, static_cast<unsigned long long>(range.first - full.first),
                                         static_cast<unsigned long long>(range.last - range.first), x, y,
                                         drawn.pixel(x, y), expected.pixel(x, y));
                                QFAIL("Indexed and per-segment raster differ");
                            }
                        }
                    }
                }
            }
            qInfo("per-segment reference pixels match for Fit and two clipped windows, alpha=%d DPR=%.2f", alpha, dpr);
        }
    }

    void fragmentedFit_data()
    {
        QTest::addColumn<QByteArray>("cycle");
        QTest::addColumn<int>("peak");
        QTest::addColumn<int>("sampleCount");
        QTest::newRow("singletons") << QByteArray("10") << 500000 << 500000;
        QTest::newRow("pairs") << QByteArray("110") << 499999 << 666667;
        QTest::newRow("triples") << QByteArray("1110") << 500002 << 750000;
        QTest::newRow("mixed") << QByteArray("1011011110") << 500008 << 700000;
    }

    void fragmentedFit()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(u"four.dbc"_s);
        const auto file = dir.filePath(u"alternating.candump"_s);
        const std::array units{"km/h", "km/h", "deg", "V"};
        QByteArray definitions("BO_ 291 Four: 4 ECU\n");
        for (int n = 0; n < 4; ++n) {
            definitions += " SG_ S" + QByteArray::number(n) + " : " + QByteArray::number(n * 8)
                + "|8@1+ (1,0) [0|255] \"" + units[n] + "\" ECU\n";
        }
        QVERIFY(write(dbc, definitions));
        QFile out(file);
        QVERIFY(out.open(QIODevice::WriteOnly));
        QByteArray chunk;
        QFETCH(QByteArray, cycle);
        QFETCH(int, peak);
        QFETCH(int, sampleCount);
        for (int row = 0; row < dense_frame_count; ++row) {
            const int ns = row == peak + 1 ? peak : row > peak + 1 ? row + 100000 : row;
            chunk += "(0." + QByteArray::number(ns).rightJustified(9, '0') + ") can0 123#";
            if (cycle.at(row % cycle.size()) == '1') {
                const int value = row == 0 ? 35 : row == 250000 ? 1 : row == peak ? 255 : row == 999999 ? 42 : 128;
                chunk += QByteArray::number(value, 16).rightJustified(2, '0') + (row % 2 ? "140307" : "150407");
            }
            chunk += '\n';
            if (row % 5000 == 4999) {
                QCOMPARE(out.write(chunk), chunk.size());
                chunk.clear();
            }
        }
        out.close();
        desktop::MainWindow window;
        QVERIFY(test::show_native_window(window).isEmpty());
        PlotUi ui(window);
        QVERIFY(window.openLog(file) && window.openDbc(dbc));
        QTRY_VERIFY_WITH_TIMEOUT(find<QLabel>(window, "analysisStatus").text().startsWith(u"Matches "_s), 30000);
        QTRY_VERIFY(find<QLabel>(window, "dbcLoadStatus").text().startsWith(u"DBC loaded"_s));
        ui.frames.selectRow(0);
        ui.bind.click();
        auto& add = find<QPushButton>(window, "addPlotSignal");
        for (int n = 0; n < 4; ++n) {
            ui.signals_table.selectRow(n);
            (n ? add : ui.plot).click();
            QTRY_COMPARE_WITH_TIMEOUT(ui.status.text(), u"%1 samples · %2 gaps"_s.arg(sampleCount).arg(dense_frame_count - sampleCount), 30000);
            QCOMPARE(find<QComboBox>(window, "activePlotSignal").count(), n + 1);
        }
        const auto lanes = ui.panel.findChildren<desktop::SignalPlotView*>();
        QCOMPARE(lanes.size(), 4);
        std::array<PlotPaints, 4> paints;
        for (int n = 0; n < 4; ++n) {
            lanes[n]->setFixedSize(1108, 95);
            lanes[n]->installEventFilter(&paints[n]);
        }
        window.showMaximized();
        find<QSplitter>(window, "signalPlotSplitter").setSizes({140, 690});
        auto& scroll = find<QScrollArea>(window, "workspaceScroll");
        scroll.ensureWidgetVisible(&ui.panel, 0, 0);
        const auto visible = [&] {
            return std::ranges::all_of(lanes, [&](auto* lane) {
                return lane->isVisible() && lane->visibleRegion() == QRegion(lane->rect())
                    && scroll.viewport()->rect().contains(QRect(lane->mapTo(scroll.viewport(), QPoint{}), lane->size()));
            });
        };
        QVERIFY(test::prepare_native_focus(window, *lanes[1]));
        const auto revealLanes = [&] {
            QRect bounds;
            for (auto* lane : lanes) {
                bounds |= QRect(lane->mapTo(scroll.widget(), QPoint{}), lane->size());
            }
            scroll.verticalScrollBar()->setValue(bounds.center().y() - scroll.viewport()->height() / 2);
            scroll.horizontalScrollBar()->setValue(bounds.center().x() - scroll.viewport()->width() / 2);
            return visible();
        };
        const auto visibilityDetails = [&] {
            QString message;
            QDebug output(&message);
            output << scroll.viewport()->rect();
            for (auto* lane : lanes) {
                output << lane->visibleRegion().boundingRect() << lane->mapTo(scroll.viewport(), QPoint{});
            }
            return message;
        };
        QTRY_VERIFY_WITH_TIMEOUT(window.isMaximized(), 5000);
        QVERIFY2(QTest::qWaitFor(revealLanes), qPrintable(visibilityDetails()));
        auto& fit = find<QPushButton>(window, "plotFit");
        qint64 worstFit{};
        for (int run = 1; run <= 3; ++run) {
            std::array<int, 4> before;
            const auto record = [&] {
                for (int n = 0; n < 4; ++n) {
                    before[n] = paints[n].count;
                }
            };
            const auto repainted = [&] {
                for (int n = 0; n < 4; ++n) {
                    if (paints[n].count <= before[n]) {
                        return false;
                    }
                }
                return true;
            };
            record();
            ui.view.zoom(true);
            QTRY_VERIFY(repainted());
            QVERIFY(ui.view.viewport() != ui.view.timeline());
            QVERIFY2(QTest::qWaitFor(revealLanes), qPrintable(visibilityDetails()));
            record();
            QElapsedTimer elapsed;
            elapsed.start();
            QTimer pulse;
            pulse.setTimerType(Qt::PreciseTimer);
            qint64 previous{}, worst{};
            int ticks{};
            connect(&pulse, &QTimer::timeout, &pulse, [&] {
                const auto now = elapsed.nsecsElapsed();
                worst = std::max(worst, now - previous);
                previous = now;
                ++ticks;
            });
            pulse.start(5);
            QVERIFY(QTest::qWaitFor([&] { return ticks >= 2; }));
            QVERIFY2(visible(), qPrintable(visibilityDetails()));
            record();
            worst = 0;
            fit.click();
            QVERIFY(QTest::qWaitFor(repainted, 5000));
            const int afterPaint = ticks;
            QVERIFY(QTest::qWaitFor([&] { return ticks > afterPaint; }));
            pulse.stop();
            QVERIFY2(visible(), qPrintable(visibilityDetails()));
            for (auto* lane : lanes) {
                QCOMPARE(lane->viewport(), lane->timeline());
            }
            qInfo("native fragmented Fit %d four fully visible lanes 1108x95 DIP DPR=%.2f interval_ms=%.3f",
                  run, ui.view.devicePixelRatioF(), worst / 1e6);
            worstFit = std::max(worstFit, worst);
        }

        // Check trace pixels independently of hit testing: the spike and plateau project
        // to the same X, with a blank vertical interval. The temporal hole is also blank.
        const QRectF area = ui.view.plotRect();
        const auto full = ui.view.timeline();
        const auto verifyRaster = [&] {
            const auto range = ui.view.viewport();
            const auto image = ui.view.grab().toImage();
            const auto dpr = image.devicePixelRatio();
            const auto x = [&](int ns) {
                return area.left() + double(full.first + ns - range.first) / double(range.last - range.first) * area.width();
            };
            const auto hasTrace = [&](double logicalX, double y) {
                const int cx = qRound(logicalX * dpr), cy = qRound(y * dpr);
                const int radius = qCeil(3 * dpr);
                for (int yy = cy - radius; yy <= cy + radius; ++yy) {
                    for (int xx = cx - radius; xx <= cx + radius; ++xx) {
                        if (image.pixel(xx, yy) == ui.view.palette().color(QPalette::Accent).rgba()) {
                            return true;
                        }
                    }
                }
                return false;
            };
            QVERIFY(hasTrace(x(peak), area.top()));
            QVERIFY(hasTrace(x(peak), area.center().y()));
            QCOMPARE(hasTrace(x(peak), (area.top() + area.center().y()) / 2),
                     cycle.at((peak - 1) % cycle.size()) == '1');
            QVERIFY(!hasTrace(x(peak + 50000), area.center().y()));
        };
        verifyRaster();
        ui.view.zoom(true);
        pan(ui.view, 12);
        verifyRaster();
        const auto range = ui.view.viewport();
        const int peakX = qRound(area.left() + double(full.first + peak - range.first)
                                 / double(range.last - range.first) * area.width());
        QTest::mouseClick(&ui.view, Qt::LeftButton, Qt::NoModifier, {peakX, qRound(area.top())});
        QCOMPARE(ui.selectSource(), peak);
        QCOMPARE(ui.value.text(), u"255 km/h"_s);
        QTest::keyClick(&ui.view, Qt::Key_Right);
        QCOMPARE(ui.selectSource(), peak + 1);
        QCOMPARE(ui.value.text(), u"Short payload"_s);
        QVERIFY2(worstFit <= 250000000, "Four-lane fragmented Fit exceeded the 250 ms GUI interval");
    }

    void compareDense()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(u"four.dbc"_s);
        const auto log = dir.filePath(u"four.candump"_s);
        QByteArray definitions("BO_ 291 Four: 4 Unit\n");
        for (int i = 0; i < 4; ++i) {
            definitions += " SG_ S" + QByteArray::number(i) + " : " + QByteArray::number(8*i)
                         + "|8@1+ (1,0) [0|255] \"u\" Unit\n";
        }
        QVERIFY(write(dbc, definitions));
        QFile file(log);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QByteArray chunk;
        constexpr int peakRow = dense_frame_count / 2;
        for (int row = 0; row < dense_frame_count; ++row) {
            constexpr qint64 last = std::numeric_limits<qint64>::max();
            constexpr qint64 stride = last / (dense_frame_count - 1);
            const qint64 ns = row == dense_frame_count - 1 ? last : (row == peakRow + 1 ? peakRow : row) * stride;
            chunk += "(" + QByteArray::number(ns / 1000000000) + "."
                   + QByteArray::number(ns % 1000000000).rightJustified(9, '0') + ") can0 123#";
            if (row != peakRow + 1) {
                chunk += row == peakRow ? "FF020304" : "01020304";
            }
            chunk += '\n';
            if (row % 4096 == 4095) {
                QCOMPARE(file.write(chunk), chunk.size());
                chunk.clear();
            }
        }
        QCOMPARE(file.write(chunk), chunk.size());
        file.close();

        struct ScanState {
            std::atomic<unsigned> builds{};
            std::atomic<bool> scanning{};
        };
        auto scan = std::make_shared<ScanState>();
        desktop::MainWindow window(desktop::loadHashedDbc, [scan](const auto& request, std::stop_token stop)
            -> application::TimeSeriesSnapshotResult {
            if (++scan->builds != 5) {
                return application::build_time_series(request.log, request.profile, request.bound_interface,
                                                      request.selection, stop);
            }
            const core::FrameSequence frames{request.log->size(), [&](core::FrameIndex index) -> const core::CanFrame& {
                if (index == 250000) {
                    std::mutex mutex;
                    std::unique_lock lock(mutex);
                    std::condition_variable_any gate;
                    scan->scanning = true;
                    gate.wait(lock, stop, [] { return false; });
                }
                return request.log->at(index).frame;
            }};
            auto outcome = core::build_time_series(frames, request.profile->data.loaded.profile, request.selection, stop);
            return std::get<core::TimeSeriesError>(outcome);
        });
        QVERIFY(test::show_native_window(window).isEmpty());
        PlotUi ui(window);
        QVERIFY(window.openLog(log) && window.openDbc(dbc));
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<desktop::CanFrameTableModel*>(ui.frames.model())->frameCount(),
                                  dense_frame_count, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(find<QLabel>(window, "analysisStatus").text().startsWith(u"Matches "_s), 30000);
        QTRY_VERIFY(find<QLabel>(window, "dbcLoadStatus").text().startsWith(u"DBC loaded"_s));
        ui.frames.selectRow(0);
        ui.bind.click();
        auto& add = find<QPushButton>(window, "addPlotSignal");
        auto& selector = find<QComboBox>(window, "activePlotSignal");
        Measurement probe;
        qint64 first{};
        for (int n = 0; n < 4; ++n) {
            ui.signals_table.selectRow(n);
            (n ? add : ui.plot).click();
            QTRY_VERIFY_WITH_TIMEOUT(ui.status.text().startsWith(u"999999 samples"_s), 30000);
            QCOMPARE(ui.value.text(), u"%1 u"_s.arg(n + 1));
            QCOMPARE(selector.count(), n + 1);
            window.repaint();
            if (!n) {
                ui.view.grab();
                first = probe.operation.nsecsElapsed();
            }
        }
        QVERIFY(add.isHidden());
        auto views = ui.panel.findChildren<desktop::SignalPlotView*>();
        QCOMPARE(views.size(), 4);
        for (auto* lane : views) {
            lane->grab();
            QCOMPARE(lane->valueRange(), (std::pair{1.0, 255.0}));
        }
        // Windows can clip a lane outside the scroll area. Force every native widget to
        // paint into a reusable surface so an invisible repaint cannot improve the p95.
        QImage surface((QSizeF(ui.panel.size()) * ui.panel.devicePixelRatioF()).toSize(), QImage::Format_RGB32);
        QVERIFY(!surface.isNull());
        surface.setDevicePixelRatio(ui.panel.devicePixelRatioF());
        PlotPaints paints;
        for (auto* lane : views) {
            lane->installEventFilter(&paints);
        }
        std::vector<qint64> redraws, zooms;
        for (int pass = 0; pass < 20; ++pass) {
            const int before = paints.count;
            QElapsedTimer clock;
            clock.start();
            for (auto* lane : views) {
                lane->render(&surface);
            }
            redraws.push_back(clock.nsecsElapsed());
            clock.restart();
            if (pass % 2 == 0) {
                ui.view.zoom(true);
            } else {
                ui.view.fit();
            }
            for (auto* lane : views) {
                QCOMPARE(lane->viewport(), ui.view.viewport());
                lane->render(&surface);
            }
            zooms.push_back(clock.nsecsElapsed());
            QVERIFY(paints.count >= before + 8);
            QCoreApplication::processEvents();
        }
        QSignalSpy finalPulse(&probe.pulse, &QTimer::timeout);
        QVERIFY(finalPulse.wait(1000));
        qInfo("native four-lane cache benchmark width=%d height=%d dpr=%.2f paints=%d",
              ui.view.width(), ui.view.height(), ui.view.devicePixelRatioF(), paints.count);
        std::ranges::sort(redraws);
        std::ranges::sort(zooms);
        probe.pulse.stop();
        qInfo("four signals 1M first_ms=%.3f cached_p95_ms=%.3f zoom_fit_p95_ms=%.3f max_gui_ms=%.3f "
              "additional_peak_private_bytes=%llu additional_peak_working_set_bytes=%llu",
              first / 1e6, redraws[18] / 1e6, zooms[18] / 1e6, probe.delay / 1e6,
              probe.peak.second - probe.baseline.second, probe.peak.first - probe.baseline.first);
        // The unique maximum is at the exact midpoint, the following gap has the same timestamp.
        QVERIFY(test::prepare_native_focus(window, ui.view));
        find<QScrollArea>(window, "workspaceScroll").ensureWidgetVisible(&ui.view);
        const auto plot = ui.view.plotRect().toRect();
        for (int zoom = 0; zoom < 2; ++zoom) {
            QTest::mouseClick(&ui.view, Qt::LeftButton, Qt::NoModifier, {plot.center().x(), plot.top()});
            QCOMPARE(ui.selectSource(), peakRow);
            QCOMPARE(ui.value.text(), u"255 u"_s);
            QTest::keyClick(&ui.view, Qt::Key_Right);
            QCOMPARE(ui.selectSource(), peakRow + 1);
            QCOMPARE(ui.value.text(), u"Short payload"_s);
            ui.view.zoom(true);
        }
        ui.view.fit();
        QTest::mouseClick(&ui.view, Qt::LeftButton, Qt::NoModifier, plot.bottomLeft());
        QCOMPARE(ui.selectSource(), 0);
        // Equal raster positions resolve to the earliest source. Select the final frame from Monitor.
        find<QSpinBox>(window, "framePage").setValue((dense_frame_count - 1) / 512 + 1);
        ui.frames.selectRow((dense_frame_count - 1) % 512);
        QCOMPARE(ui.panel.source(), std::optional<core::FrameIndex>{dense_frame_count - 1});
        QCOMPARE(ui.time.text(), u"9223372036.854775807 s"_s);
        find<QPushButton>(window, "removePlotSignal").click();
        ui.signals_table.selectRow(0);
        add.click();
        QVERIFY(QTest::qWaitFor([&] { return scan->scanning.load(); }, 15000));
        QElapsedTimer cancellation;
        cancellation.start();
        find<QPushButton>(window, "cancelPlot").click();
        QVERIFY(QTest::qWaitFor([&] { return ui.status.text().startsWith(u"Plot cancelled"_s); }, 1000));
        qInfo("four signals cancellation_ms=%.3f", cancellation.nsecsElapsed() / 1e6);
        find<QPushButton>(window, "unbindDbcProfile").click();
        QVERIFY(!ui.panel.request() && ui.value.text().isEmpty());
        QCOMPARE(ui.panel.findChildren<desktop::SignalPlotView*>().size(), 1);
    }

    void dense()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(u"plot.dbc"_s);
        const auto file = dir.filePath(u"million.candump"_s);
        QVERIFY(write(dbc, profile_text));
        QVERIFY(writeDenseLog(file, false));
        struct ScanEntry {
            std::mutex mutex;
            std::condition_variable_any resume;
            std::atomic<unsigned> requests{};
            std::atomic<bool> midway{};
        };
        auto scan = std::make_shared<ScanEntry>();
        desktop::MainWindow window(desktop::loadHashedDbc, [scan](const auto& input, std::stop_token stop)
            -> application::TimeSeriesSnapshotResult {
            if (++scan->requests == 1) {
                return application::build_time_series(input.log, input.profile, input.bound_interface, input.selection, stop);
            }
            const core::FrameSequence sequence{input.log->size(), [&](core::FrameIndex index) -> const core::CanFrame& {
                if (index == 250'000) {
                    std::unique_lock lock(scan->mutex);
                    scan->midway = true;
                    scan->resume.wait(lock, stop, [] { return false; });
                }
                return input.log->at(index).frame;
            }};
            auto result = core::build_time_series(sequence, input.profile->data.loaded.profile, input.selection, stop);
            if (auto* error = std::get_if<core::TimeSeriesError>(&result)) {
                return *error;
            }
            return application::TimeSeriesSnapshot{input.log, input.profile, input.selection,
                                                    std::get<core::TimeSeries>(std::move(result))};
        });
        const auto exposed = test::show_native_window(window);
        QVERIFY2(exposed.isEmpty(), qPrintable(exposed));
        PlotUi ui(window);
        QVERIFY(window.openLog(file) && window.openDbc(dbc));
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<desktop::CanFrameTableModel*>(ui.frames.model())->frameCount(), dense_frame_count, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(find<QLabel>(window, "analysisStatus").text().startsWith(u"Matches "_s), 15000);
        QTRY_VERIFY(find<QLabel>(window, "dbcLoadStatus").text().startsWith(u"DBC loaded"_s));
        ui.frames.selectRow(0);
        ui.bind.click();
        ui.signals_table.selectRow(0);
        Measurement probe;
        ui.plot.click();
        QTRY_COMPARE_WITH_TIMEOUT(ui.status.text(), u"1000000 samples · 0 gaps"_s, 15000);
        ui.view.repaint();
        const auto first = probe.operation.nsecsElapsed();
        probe.sample();
        ui.signals_table.selectRow(0);
        // Run a separate request for cancellation after measuring the current series.
        measure(window, ui, "1M reverse-order", dense_frame_count, probe, first);
        measureFit(window, ui.view, "numeric");
        ui.plot.click();
        QVERIFY(QTest::qWaitFor([&] { return scan->midway.load(); }, 5000));
        QElapsedTimer timer;
        timer.start();
        find<QPushButton>(window, "cancelPlot").click();
        QTRY_VERIFY(ui.status.text().startsWith(u"Plot cancelled"_s));
        const auto cancellation = timer.nsecsElapsed();
        qInfo("1M reverse-order cancellation %.3f ms", static_cast<double>(cancellation) / 1e6);
        QVERIFY(cancellation <= 1'000'000'000);
    }

    void denseGaps()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dbc = dir.filePath(u"plot.dbc"_s);
        const auto file = dir.filePath(u"dense-gaps.candump"_s);
        QVERIFY(write(dbc, profile_text) && writeDenseLog(file, true));
        desktop::MainWindow window;
        const auto exposed = test::show_native_window(window);
        QVERIFY2(exposed.isEmpty(), qPrintable(exposed));
        PlotUi ui(window);
        QVERIFY(window.openLog(file) && window.openDbc(dbc));
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<desktop::CanFrameTableModel*>(ui.frames.model())->frameCount(), dense_frame_count, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(find<QLabel>(window, "analysisStatus").text().startsWith(u"Matches "_s), 15000);
        QTRY_VERIFY(find<QLabel>(window, "dbcLoadStatus").text().startsWith(u"DBC loaded"_s));
        ui.frames.selectRow(0);
        ui.bind.click();
        ui.signals_table.selectRow(0);
        ui.plot.click();
        QTRY_COMPARE_WITH_TIMEOUT(ui.status.text(), u"1 samples · 999999 gaps"_s, 15000);
        QCOMPARE(ui.value.text(), u"8 deg"_s);
        measureFit(window, ui.view, "gaps");
        QCOMPARE(ui.panel.source(), std::optional<core::FrameIndex>{0});
        QCOMPARE(ui.value.text(), u"8 deg"_s);
        for (const core::FrameIndex frame : {1, 2}) {
            QTest::keyClick(&ui.view, Qt::Key_Left);
            QCOMPARE(ui.panel.source(), std::optional<core::FrameIndex>{frame});
            QCOMPARE(ui.selectSource(), static_cast<int>(frame));
            QCOMPARE(ui.value.text(), u"Short payload"_s);
            QCOMPARE(ui.source.text(), u"Frame %1 · Line %1"_s.arg(frame + 1));
        }
        QVERIFY(test::native_widget_has_focus(window, ui.view));
        find<QPushButton>(window, "goToPlotSource").click();
        QCOMPARE(ui.selectSource(), 2);
        QVERIFY(test::native_widget_has_focus(window, ui.frames));
    }

private:
    void measureFit(QWidget& window, desktop::SignalPlotView& view, const char* label)
    {
        view.setFixedSize(1108, 95);
        find<QScrollArea>(window, "workspaceScroll").ensureWidgetVisible(&view);
        QVERIFY(test::prepare_native_focus(window, view));
        QCOMPARE(view.size(), QSize(1108, 95));
        PlotPaints paints;
        view.installEventFilter(&paints);
        qint64 worstGui{};
        for (int run = 1; run <= 5; ++run) {
            view.zoom(true);
            view.repaint();
            const auto previousPaints = paints.count;
            QElapsedTimer tick;
            qint64 paintTime{};
            qint64 maxInterval{};
            bool measured = false;
            QTimer pulse;
            pulse.setTimerType(Qt::PreciseTimer);
            connect(&pulse, &QTimer::timeout, this, [&] {
                if (!tick.isValid()) {
                    tick.start();
                    QTimer::singleShot(0, &pulse, [&] {
                        view.fit(); // Invalidates the cached image for the zoomed viewport.
                        QElapsedTimer paint;
                        paint.start();
                        view.repaint();
                        paintTime = paint.nsecsElapsed();
                    });
                } else {
                    maxInterval = std::max(maxInterval, tick.nsecsElapsed());
                    tick.restart();
                    measured = paintTime > 0;
                }
            });
            pulse.start(5);
            QVERIFY(QTest::qWaitFor([&] { return measured; }, 3000));
            pulse.stop();
            QVERIFY(paints.count > previousPaints);
            worstGui = std::max(worstGui, maxInterval);
            qInfo("fit %s run=%d paint_ms=%.3f gui_interval_ms=%.3f size=%dx%d dpr=%.2f",
                  label, run, static_cast<double>(paintTime) / 1e6, static_cast<double>(maxInterval) / 1e6,
                  view.width(), view.height(), view.devicePixelRatioF());
        }
        QVERIFY2(worstGui <= 250'000'000, "Full Fit stalled the GUI for more than 250 ms");
    }

    void measure(QWidget& window, PlotUi& ui, const char* label, int count,
                 Measurement& probe, qint64 first)
    {
        find<QScrollArea>(window, "workspaceScroll").ensureWidgetVisible(&ui.view);
        QVERIFY(test::prepare_native_focus(window, ui.view));
        const auto timings = [&](bool closeUp, bool dragging) {
            std::vector<qint64> times;
            for (int i = 0; i < 20; ++i) {
                find<QPushButton>(window, "plotFit").click();
                if (closeUp || dragging) {
                    for (int step = 0; step < (closeUp ? 14 : 1); ++step) {
                        wheel(ui.view, 120);
                    }
                }
                QCoreApplication::processEvents();
                probe.heartbeat.restart();
                QElapsedTimer clock;
                clock.start();
                if (dragging) {
                    pan(ui.view, 35);
                } else {
                    wheel(ui.view, 120);
                }
                ui.view.repaint();
                times.push_back(clock.nsecsElapsed());
                QCoreApplication::processEvents();
                probe.sample();
            }
            std::ranges::sort(times);
            return static_cast<double>(times[18]) / 1e6;
        };
        const auto denseZoom = timings(false, false);
        const auto densePan = timings(false, true);
        const auto nearZoom = timings(true, false);
        const auto nearPan = timings(true, true);
        probe.pulse.stop();
        qInfo("%s points=%d first_ms=%.3f p95_zoom_pan_ms=%.3f/%.3f near_zoom_pan_ms=%.3f/%.3f "
              "max_gui_ms=%.3f baseline_ws_private=%llu/%llu extra_peak_ws_private=%llu/%llu",
              label, count, static_cast<double>(first) / 1e6, denseZoom, densePan, nearZoom, nearPan,
              static_cast<double>(probe.delay) / 1e6, probe.baseline.first, probe.baseline.second,
              probe.peak.first - std::min(probe.baseline.first, probe.peak.first),
              probe.peak.second - std::min(probe.baseline.second, probe.peak.second));
        QVERIFY(probe.delay <= 250'000'000);
    }
};

QTEST_MAIN(DesktopSignalPlotTest)
#include "desktop_signal_plot_test.moc"
