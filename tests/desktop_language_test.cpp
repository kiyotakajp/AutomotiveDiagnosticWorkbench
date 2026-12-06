#include "can_frame_table_model.hpp"
#include "analysis_widgets.hpp"
#include "dbc_profile_panel.hpp"
#include "desktop_language.hpp"
#include "main_window.hpp"
#include "native_test_window.hpp"
#include "signal_plot_panel.hpp"

#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QProcess>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QStatusBar>
#include <QProgressBar>
#include <QSettings>
#include <QSpinBox>
#include <QStyleOptionComboBox>
#include <QTableView>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTextLayout>
#include <QTimer>
#include <QWindow>
#include <QtTest>

#include <algorithm>
#include <semaphore>
#include <stdexcept>

namespace {
using adw::desktop::MainWindow;

template<typename T>
T& control(MainWindow& window, const char* name)
{
    if (auto* item = window.findChild<T*>(QString::fromLatin1(name))) {
        return *item;
    }
    throw std::runtime_error(name);
}

struct Language {
    const char* action;
    QString menuLabel;
    QString open;
    QString plot;
    QString source;
    QString saved;
};
const Language russian{"languageRuAction", QStringLiteral("Русский"), QStringLiteral("Открыть запись"),
                       QStringLiteral("График сигнала"), QStringLiteral("Перейти к исходному кадру"),
                       QStringLiteral("Сохранено 5 кадров в filtered.candump.")};
const Language english{"languageEnAction", QStringLiteral("English"), QStringLiteral("Open Log"),
                       QStringLiteral("Plot signal"), QStringLiteral("Go to Source Frame"),
                       QStringLiteral("Saved 5 frames to filtered.candump.")};
const Language japanese{"languageJaAction", QStringLiteral("日本語"), QStringLiteral("ログを開く"),
                        QStringLiteral("信号グラフを表示"), QStringLiteral("元のフレームへ移動"),
                        QStringLiteral("filtered.candump に 5 フレームを保存しました。")};

bool chooseFile(QAction& action, const QString& path)
{
    if (!action.isEnabled() || !QFileInfo(path).isFile()) {
        return false;
    }
    bool chosen = false;
    QTimer picker;
    QObject::connect(&picker, &QTimer::timeout, [&] {
        if (auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget())) {
            picker.stop();
            dialog->selectFile(path);
            chosen = true;
            static_cast<QDialog*>(dialog)->accept();
        }
    });
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, [] {
        if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
            dialog->reject();
        }
    });
    picker.start(20);
    timeout.start(5000);
    action.trigger();
    return chosen;
}

QString label(const QPushButton& button)
{
    return QString(button.text()).remove(QChar('&'));
}

void recordScreen(MainWindow& window, const QString& filename)
{
    const auto output = qEnvironmentVariable("ADW_TEST_SCREENSHOTS");
    if (!output.isEmpty()) {
        QVERIFY(window.grab().save(QDir(output).filePath(filename)));
    }
}

// Use actual viewport pixels so the test also sees elision introduced by the native style.
bool cellShowsFullText(QTableView& table, const QModelIndex& index)
{
    const int column = index.column();
    const int width = table.columnWidth(column);
    const int previousScroll = table.horizontalScrollBar()->value();
    const auto capture = [&] {
        table.scrollTo(index);
        table.horizontalScrollBar()->setValue(0);
        QCoreApplication::processEvents();
        const auto cell = table.visualRect(index);
        // The native selection has rounded corners whose pixels change when the column widens.
        const QRect sample(cell.x() + 2, cell.y() + 6, width - 9, cell.height() - 12);
        if (!table.viewport()->rect().contains(sample)) return QImage{};
        return table.viewport()->grab(sample).toImage();
    };
    const auto actual = capture();
    table.setColumnWidth(column, width + 80);
    const auto reference = capture();
    table.setColumnWidth(column, width);
    table.horizontalScrollBar()->setValue(previousScroll);
    if (actual.isNull() || actual != reference) {
        qInfo() << "cell comparison" << index.row() << width << actual.size() << reference.size()
                << table.visualRect(index) << table.viewport()->size();
        const auto folder = qEnvironmentVariable("ADW_TEST_SCREENSHOTS");
        if (!folder.isEmpty()) {
            actual.save(folder + QStringLiteral("/format-actual.png"));
            reference.save(folder + QStringLiteral("/format-reference.png"));
        }
    }
    return !actual.isNull() && actual == reference;
}

void isolateSettings(const QString& path)
{
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, path);
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, path);
    qApp->setOrganizationName(QStringLiteral("ADW test"));
    qApp->setApplicationName(QStringLiteral("language workflow"));
}

void checkPresentation(MainWindow& window, const Language& language, QPushButton& open,
                       QPushButton& plot, QPushButton& go)
{
    const qreal dpr = window.devicePixelRatioF();
    const auto margins = window.windowHandle()->frameMargins();
    const auto* screen = window.screen();
    const auto reserved = screen->geometry().size() - screen->availableGeometry().size()
        + QSize(margins.left() + margins.right(), margins.top() + margins.bottom());
    for (const QSize physical : {QSize(1366, 768), QSize(1920, 1080)}) {
        const QSize client(qRound(physical.width() / dpr) - reserved.width(),
                           qRound(physical.height() / dpr) - reserved.height());
        window.resize(client);
        QTRY_COMPARE(window.size(), client);
        for (const char* theme : {"lightAppearance", "graphiteAppearance"}) {
            control<QAction>(window, theme).trigger();
            QCoreApplication::processEvents();
            for (auto* button : {&open, &plot, &go}) {
                const QString text = label(*button);
                QVERIFY2(button->isVisibleTo(&window), qPrintable(text));
                QVERIFY2(button->width() >= button->fontMetrics().horizontalAdvance(text), qPrintable(text));
                QTextLayout layout(text, button->font());
                layout.beginLayout();
                const auto line = layout.createLine();
                layout.endLayout();
                QVERIFY(line.isValid());
                const auto runs = layout.glyphRuns();
                QVERIFY(!runs.isEmpty());
                for (const auto& run : runs) {
                    QVERIFY2(!run.glyphIndexes().contains(0), qPrintable(text));
                }
            }
            auto& view = control<QWidget>(window, "signalPlotView");
            QVERIFY(adw::test::prepare_native_focus(window, view));
            for (int tabs = 0; window.focusWidget() && window.focusWidget() != &go && tabs < 80; ++tabs) {
                QTest::keyClick(window.focusWidget(), Qt::Key_Tab);
            }
            QVERIFY2(go.hasFocus(), "The return-to-frame action must be reachable with Tab");
            const QWidget& viewport = *control<QScrollArea>(window, "workspaceScroll").viewport();
            QTRY_VERIFY(viewport.rect().contains(QRect(go.mapTo(&viewport, QPoint{}), go.size())));
            qInfo() << language.menuLabel << theme << "reference screen px" << physical
                    << "client DIP" << window.size() << "DPR" << dpr;
            recordScreen(window, QStringLiteral("%1-%2-%3x%4.png")
                .arg(QString::fromLatin1(language.action), QString::fromLatin1(theme))
                .arg(physical.width()).arg(physical.height()));
        }
    }
}
} // namespace

class DesktopLanguageTest final : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(settings_.isValid());
        isolateSettings(settings_.path());
    }

    void compactOpenCommand_data()
    {
        QTest::addColumn<QByteArray>("language");
        QTest::addColumn<QByteArray>("theme");
        for (const char* language : {"languageRuAction", "languageEnAction", "languageJaAction"}) {
            for (const char* theme : {"graphiteAppearance", "lightAppearance"}) {
                QTest::newRow((QByteArray(language) + "-" + theme).constData()) << QByteArray(language) << QByteArray(theme);
            }
        }
    }

    void compactOpenCommand()
    {
        QFETCH(QByteArray, language);
        QFETCH(QByteArray, theme);
        MainWindow window;
        control<QAction>(window, language.constData()).trigger();
        control<QAction>(window, theme.constData()).trigger();
        window.resize(683, 340);
        QVERIFY(adw::test::show_native_window(window).isEmpty());
        auto& scroll = control<QScrollArea>(window, "workspaceScroll");
        const auto& open = control<QPushButton>(window, "openLogButton");
        QCOMPARE(scroll.horizontalScrollBar()->value(), 0);
        QCOMPARE(scroll.verticalScrollBar()->value(), 0);
        const QRect button(open.mapTo(scroll.viewport(), QPoint{}), open.size());
        QVERIFY2(scroll.viewport()->rect().contains(button), qPrintable(QStringLiteral("Open Log x=%1, width=%2, viewport=%3")
            .arg(button.x()).arg(button.width()).arg(scroll.viewport()->width())));
        QCOMPARE(window.childAt(open.mapTo(&window, open.rect().center())), &open);
        recordScreen(window, QStringLiteral("empty-%1-%2.png").arg(QString::fromLatin1(language), QString::fromLatin1(theme)));
    }

    void compactImportMessages_data()
    {
        QTest::addColumn<QSize>("client");
        QTest::newRow("compact") << QSize(683, 340);
        QTest::newRow("wide") << QSize(1093, 544);
    }

    void compactImportMessages()
    {
        QFETCH(QSize, client);
        MainWindow window;
        control<QAction>(window, russian.action).trigger();
        window.resize(client);
        QVERIFY(adw::test::show_native_window(window).isEmpty());
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile input(dir.filePath(QStringLiteral("mixed.candump")));
        QVERIFY(input.open(QIODevice::WriteOnly));
        input.write("(1.000000) can0 123#AB\nbad line\n(2.000000) can0 123#R\n");
        input.close();
        auto& frames = control<QTableView>(window, "frameTable");
        auto& counts = control<QLabel>(window, "importCounts");
        auto& progress = control<QProgressBar>(window, "importProgress");
        const auto fits = [&window](QLabel& label) {
            const QRect area = label.contentsRect().adjusted(label.margin(), label.margin(), -label.margin(), -label.margin());
            const auto flags = Qt::AlignLeft | (label.wordWrap() ? Qt::TextWordWrap : Qt::TextSingleLine);
            const auto ink = label.fontMetrics().boundingRect(QRect(0, 0, area.width(), 10000), flags, label.text());
            return ink.width() <= area.width() && ink.height() <= area.height()
                && label.visibleRegion().contains(label.rect())
                && window.childAt(label.mapTo(&window, label.rect().center())) == &label;
        };
        QVERIFY(window.openLog(input.fileName()));
        QVERIFY(progress.isVisible());
        QTRY_COMPARE(frames.model()->rowCount(), 1);
        QTRY_VERIFY(counts.text().endsWith(QStringLiteral("Не поддерживается: 1")));
        QTRY_VERIFY2(fits(counts), qPrintable(counts.text()));
        frames.selectRow(0);
        frames.setFocus();
        const auto selected = frames.currentIndex();
        const auto path = control<QLineEdit>(window, "loadedLogPath").text();
        QVERIFY(window.openLog(dir.filePath(QStringLiteral("missing.candump"))));
        QVERIFY(progress.isVisible());
        const QString messages[]{
            QStringLiteral("Выбранный файл не найден. Сохранена прежняя запись."),
            QStringLiteral("The selected file was not found. Previous log retained."),
            QStringLiteral("選択したファイルが見つかりません。 以前のログを保持しています。")};
        const Language* languages[]{&russian, &english, &japanese};
        for (int i = 0; i < 3; ++i) {
            control<QAction>(window, languages[i]->action).trigger();
            QTRY_COMPARE(window.statusBar()->currentMessage(), messages[i]);
            auto* label = window.findChild<QLabel*>(QStringLiteral("operationMessage"));
            QVERIFY2(label, "The operation message needs a visible word-wrapping label");
            QCOMPARE(label->text(), messages[i]);
            QTRY_VERIFY2(fits(*label), qPrintable(label->text()));
            QTRY_VERIFY(fits(counts));
            // Both text rows and the diagnostics button must leave room for the Monitor.
            const int detailsHeight = std::max(counts.heightForWidth(counts.width()),
                control<QPushButton>(window, "showImportDiagnostics").sizeHint().height());
            const int statusSpace = label->heightForWidth(label->width()) + detailsHeight + label->fontMetrics().height();
            QTRY_VERIFY(window.statusBar()->height() <= statusSpace);
            const auto& viewport = *control<QScrollArea>(window, "workspaceScroll").viewport();
            QTRY_VERIFY(viewport.height() >= frames.horizontalHeader()->height() + frames.verticalHeader()->defaultSectionSize());
            qInfo() << languages[i]->menuLabel << "client" << window.size() << "status height" << window.statusBar()->height()
                    << "message height" << label->height() << "viewport" << viewport.size();
            QVERIFY(progress.isHidden());
            QCOMPARE(frames.currentIndex(), selected);
            QVERIFY(frames.hasFocus());
            QCOMPARE(control<QLineEdit>(window, "loadedLogPath").text(), path);
            recordScreen(window, QStringLiteral("retained-%1-%2.png")
                .arg(QString::fromLatin1(languages[i]->action)).arg(client.width()));
        }
    }

    void firstRun_data()
    {
        QTest::addColumn<QString>("locale");
        QTest::addColumn<QString>("expected");
        QTest::newRow("ru-RU") << QStringLiteral("ru-RU") << QStringLiteral("ru");
        QTest::newRow("ja-JP") << QStringLiteral("ja-JP") << QStringLiteral("ja");
        QTest::newRow("en-US") << QStringLiteral("en-US") << QStringLiteral("en");
        QTest::newRow("unsupported") << QStringLiteral("fr-FR") << QStringLiteral("en");
    }

    void firstRun()
    {
        QFETCH(QString, locale);
        QFETCH(QString, expected);
        QSettings{}.clear();
        auto& language = adw::desktop::DesktopLanguage::instance();
        language.initialize({locale});
        QCOMPARE(language.currentLanguage(), expected);
    }

    void explicitChoiceSurvivesRestart()
    {
        QSettings{}.clear();
        auto& language = adw::desktop::DesktopLanguage::instance();
        language.initialize({QStringLiteral("ru-RU")});
        {
            MainWindow window;
            control<QAction>(window, japanese.action).trigger();
        }
        QCOMPARE(language.currentLanguage(), QStringLiteral("ja"));
        QSettings{}.sync();
        QProcess second;
        second.start(QCoreApplication::applicationFilePath(),
                     {QStringLiteral("--read-language"), settings_.path()});
        QVERIFY(second.waitForFinished(15000));
        QCOMPARE(second.exitStatus(), QProcess::NormalExit);
        QCOMPARE(second.exitCode(), 0);
    }

    void recordedFrameCounts_data()
    {
        QTest::addColumn<int>("count");
        for (const int n : {0, 1, 2, 5}) {
            QTest::addRow("%d", n) << n;
        }
    }

    void recordedFrameCounts()
    {
        QFETCH(int, count);
        QTemporaryDir input;
        QVERIFY(input.isValid());
        QFile log(input.filePath(QStringLiteral("count.candump")));
        QVERIFY(log.open(QIODevice::WriteOnly));
        const QByteArray frames = QByteArray("(1.000000000) can0 321#32002C01\n").repeated(count);
        QCOMPARE(log.write(frames), frames.size());
        log.close();

        MainWindow window;
        control<QAction>(window, english.action).trigger();
        QVERIFY(window.openLog(log.fileName()));
        const auto& result = control<QLabel>(window, "analysisStatus");
        const auto en = count == 1 ? QStringLiteral("Matches 1 of 1 frame")
                                   : QStringLiteral("Matches %1 of %1 frames").arg(count);
        QTRY_COMPARE(result.text(), en);
        control<QAction>(window, russian.action).trigger();
        QTRY_COMPARE(result.text(), count == 1 ? QStringLiteral("Совпадения: 1 из 1 кадра")
                                               : QStringLiteral("Совпадения: %1 из %1 кадров").arg(count));
        control<QAction>(window, japanese.action).trigger();
        QTRY_COMPARE(result.text(), QStringLiteral("%1 フレーム中 %1 件が一致").arg(count));
    }

    void statisticsWholeLog()
    {
        MainWindow window;
        QVERIFY(adw::test::show_native_window(window).isEmpty());
        auto& table = control<QTableView>(window, "statisticsTable");
        auto* model = table.model();
        auto& range = control<QLabel>(window, "statisticsRange");
        control<QAction>(window, russian.action).trigger();
        QCOMPARE(range.text(), QStringLiteral("Нет групп CAN"));
        QVERIFY(window.openLog(QFINDTESTDATA("../samples/steering-demo.candump")));
        QTRY_COMPARE(model->rowCount(), 1);
        control<QLineEdit>(window, "filterEnd").setText(QStringLiteral("1.400000000"));
        control<QPushButton>(window, "applyFilters").click();
        QTRY_COMPARE(control<QTableView>(window, "frameTable").model()->rowCount(), 5);
        auto* tabs = window.findChild<QTabWidget*>();
        auto* panel = window.findChild<adw::desktop::StatisticsPanel*>();
        QVERIFY(tabs && panel);
        tabs->setCurrentWidget(panel);
        for (const auto* language : {&english, &japanese, &russian}) {
            control<QAction>(window, language->action).trigger();
            const auto cell = [model](int col) { return model->index(0, col).data(); };
            QCOMPARE(cell(0).toString(), QStringLiteral("can0"));
            QCOMPARE(cell(1).toString(), QStringLiteral("321"));
            QCOMPARE(cell(3).toInt(), 7);
            QCOMPARE(QLocale().toDouble(cell(4).toString()), 100.0);
            QCOMPARE(cell(5).toInt(), 28);
            QCOMPARE(cell(6).toString(), QStringLiteral("4–4"));
            QCOMPARE(cell(7).toString(), QStringLiteral("1.000000000"));
            QCOMPARE(cell(8).toString(), QStringLiteral("1.600000000"));
            QCOMPARE(cell(9).toInt(), 0);
            QCOMPARE(cell(10).toInt(), 0);
            QCOMPARE(cell(11).toULongLong(), 100000000ULL);
            QCOMPARE(cell(12).toULongLong(), 100000000ULL);
            QCOMPARE(QLocale().toDouble(cell(13).toString()), 100000000.0);
            QCOMPARE(QLocale().toDouble(cell(14).toString()), 10.0);
            const QString name = language == &russian ? QStringLiteral("Статистика CAN-трафика")
                : language == &japanese ? QStringLiteral("CAN通信の統計") : QStringLiteral("CAN traffic statistics");
            QCOMPARE(table.accessibleName(), name);
            QProcess uia;
            QSignalSpy finished(&uia, &QProcess::finished);
            uia.start(QCoreApplication::applicationDirPath() + QStringLiteral("/adw_windows_uia_probe.exe"),
                      {QString::number(static_cast<qulonglong>(window.winId())), QStringLiteral("name=") + name});
            QVERIFY(finished.count() || finished.wait(8000));
            QCOMPARE(uia.exitCode(), 0);
            QVERIFY(QString::fromUtf8(uia.readAllStandardOutput()).contains(name));
            const QString expectedRange = language == &russian ? QStringLiteral("Групп во всей записи: 1 · Страница 1 из 1")
                : language == &japanese ? QStringLiteral("ログ全体のグループ数: 1 · ページ 1 / 1")
                : QStringLiteral("Groups in whole log: 1 · Page 1 of 1");
            QCOMPARE(range.text(), expectedRange);
            auto& order = control<QComboBox>(window, "statisticsOrder");
            for (const QSize size : {QSize(683, 340), QSize(1093, 544)}) {
                window.resize(size);
                for (const char* theme : {"lightAppearance", "graphiteAppearance"}) {
                    control<QAction>(window, theme).trigger();
                    QVERIFY(adw::test::prepare_native_focus(window, order));
                    QTest::keyClick(&order, Qt::Key_Down);
                    QCOMPARE(order.currentIndex(), 1);
                    QTest::keyClick(&order, Qt::Key_Up);
                    QCOMPARE(order.currentIndex(), 0);
                    auto& scroll = control<QScrollArea>(window, "workspaceScroll");
                    scroll.ensureWidgetVisible(&order, 0, 0);
                    QTRY_VERIFY(scroll.viewport()->rect().contains(QRect(order.mapTo(scroll.viewport(), QPoint{}), order.size())));
                    QStyleOptionComboBox option;
                    option.initFrom(&order);
                    const int editWidth = order.style()->subControlRect(QStyle::CC_ComboBox, &option,
                                                                        QStyle::SC_ComboBoxEditField, &order).width();
                    for (int i = 0; i < order.count(); ++i) {
                        QVERIFY2(order.fontMetrics().horizontalAdvance(order.itemText(i)) <= editWidth,
                                 qPrintable(QStringLiteral("%1: text %2, field %3, box %4, hint %5, minimum %6, panel %7")
                                     .arg(order.itemText(i)).arg(order.fontMetrics().horizontalAdvance(order.itemText(i)))
                                     .arg(editWidth).arg(order.width()).arg(order.sizeHint().width())
                                     .arg(order.minimumSizeHint().width()).arg(panel->width())));
                    }
                    const auto textRect = range.fontMetrics().boundingRect(QRect(0, 0, range.width(), 10000),
                        Qt::AlignLeft | Qt::TextWordWrap, range.text());
                    QVERIFY(textRect.width() <= range.width() && textRect.height() <= range.height());
                    recordScreen(window, QStringLiteral("statistics-%1-%2-%3.png").arg(QString::fromLatin1(language->action),
                        QString::fromLatin1(theme)).arg(size.width()));
                }
            }
        }
    }

    void statisticsLanguageOnSecondPage_data()
    {
        QTest::addColumn<bool>("numericFrequency");
        QTest::newRow("backward time") << false;
        QTest::newRow("numeric frequency") << true;
    }

    void statisticsLanguageOnSecondPage()
    {
        QFETCH(bool, numericFrequency);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile input(dir.filePath(QStringLiteral("statistics.candump")));
        QVERIFY(input.open(QIODevice::WriteOnly));
        for (int id = 0x100; id <= 0x300; ++id) {
            input.write("(1.000000000) can0 " + QByteArray::number(id, 16) + "#AA\n");
        }
        input.write("(1.000000000) can0 100#AA\n");
        input.write(numericFrequency ? "(1.000000013) can0 300#AA\n" : "(0.900000000) can0 300#AA\n");
        input.close();
        MainWindow window;
        window.resize(683, 340);
        control<QAction>(window, english.action).trigger();
        QVERIFY(adw::test::show_native_window(window).isEmpty());
        auto* tabs = window.findChild<QTabWidget*>();
        auto* panel = window.findChild<adw::desktop::StatisticsPanel*>();
        QVERIFY(tabs && panel);
        tabs->setCurrentWidget(panel);
        auto& table = control<QTableView>(window, "statisticsTable");
        auto& order = control<QComboBox>(window, "statisticsOrder");
        auto& page = control<QSpinBox>(window, "statisticsPage");
        auto* model = table.model();
        QVERIFY(window.openLog(input.fileName()));
        QTRY_COMPARE(page.maximum(), 2);
        order.setCurrentIndex(2);
        for (const auto* lang : {&russian, &japanese, &english}) {
            control<QAction>(window, lang->action).trigger();
            const auto zeroSpan = lang == &russian ? QStringLiteral("При нулевой длительности частоту вычислить нельзя.")
                : lang == &japanese ? QStringLiteral("最初と最後の時刻が同じため、周波数を算出できません。")
                : QStringLiteral("Frequency is unavailable for a zero time span.");
            const auto oneFrame = lang == &russian ? QStringLiteral("Для расчёта нужны хотя бы два кадра.")
                : lang == &japanese ? QStringLiteral("算出には2フレーム以上が必要です。") : QStringLiteral("At least two frames are required.");
            QCOMPARE(model->index(0, 14).data(Qt::ToolTipRole).toString(), zeroSpan);
            QCOMPARE(model->index(1, 14).data(Qt::ToolTipRole).toString(), oneFrame);
        }
        page.setValue(2);
        QTRY_COMPARE(model->rowCount(), 1);
        table.selectRow(0);
        QVERIFY(adw::test::prepare_native_focus(window, table));
        const QPersistentModelIndex selected(table.currentIndex());
        QTRY_VERIFY(table.horizontalScrollBar()->maximum() > 0);
        table.horizontalScrollBar()->setValue(1);
        QSignalSpy reset(model, &QAbstractItemModel::modelReset);
        QSignalSpy headers(model, &QAbstractItemModel::headerDataChanged);
        QSignalSpy cells(model, &QAbstractItemModel::dataChanged);
        for (const auto* lang : {&russian, &japanese, &english}) {
            headers.clear();
            cells.clear();
            control<QAction>(window, lang->action).trigger();
            QVERIFY(!headers.isEmpty() && !cells.isEmpty());
            QCOMPARE(reset.count(), 0);
            QCOMPARE(page.value(), 2);
            QCOMPARE(order.currentIndex(), 2);
            QCOMPARE(table.currentIndex(), QModelIndex(selected));
            QCOMPARE(table.horizontalScrollBar()->value(), 1);
            QVERIFY(table.selectionModel()->isRowSelected(0) && table.hasFocus());
            QCOMPARE(model->index(0, 1).data().toString(), QStringLiteral("300"));
            QCOMPARE(model->index(0, 10).data().toInt(), numericFrequency ? 0 : 1);
            const auto title = model->headerData(14, Qt::Horizontal).toString();
            const auto expectedTitle = lang == &russian ? QStringLiteral("Частота (Гц)")
                : lang == &japanese ? QStringLiteral("周波数 (Hz)") : QStringLiteral("Frequency (Hz)");
            QCOMPARE(title, expectedTitle);
            QCOMPARE(model->headerData(14, Qt::Horizontal, Qt::ToolTipRole).toString(), title);
            const auto reason = model->index(0, 14).data(Qt::ToolTipRole).toString();
            const auto expectedReason = lang == &russian ? QStringLiteral("В порядке записи файла время идёт назад. Интервалы и частоту вычислить нельзя.")
                : lang == &japanese ? QStringLiteral("ファイル内で時刻が逆転しているため、間隔と周波数を算出できません。")
                : QStringLiteral("Timestamps go backwards in file order. Interval and frequency metrics are unavailable.");
            const auto value = model->index(0, 14).data().toString();
            if (numericFrequency) {
                QVERIFY(reason.isEmpty());
                QCOMPARE(QLocale().toDouble(value), 76923077.0);
            } else {
                QCOMPARE(reason, expectedReason);
                QCOMPARE(value, lang == &russian ? QStringLiteral("Нет данных")
                    : lang == &japanese ? QStringLiteral("算出不可") : QStringLiteral("N/A"));
            }
            QCOMPARE(order.currentText(), lang == &russian ? QStringLiteral("По первому появлению")
                : lang == &japanese ? QStringLiteral("初出順") : QStringLiteral("First seen"));
        }
        QTest::keyClick(&table, Qt::Key_End);
        const QPersistentModelIndex frequency(table.currentIndex());
        QCOMPARE(frequency.column(), 14);
        auto& outer = control<QScrollArea>(window, "workspaceScroll");
        auto* viewport = table.viewport();
        const QPoint inWorkspace = viewport->mapTo(outer.widget(), table.visualRect(frequency).center());
        outer.ensureVisible(inWorkspace.x(), inWorkspace.y(), 0, 6);
        outer.verticalScrollBar()->setValue(inWorkspace.y() - outer.viewport()->height() + 2);
        QTRY_VERIFY(viewport->visibleRegion().contains(table.visualRect(frequency).center()));
        auto* bar = table.horizontalScrollBar();
        QCOMPARE(bar->value(), bar->maximum());
        for (const auto* lang : {&russian, &japanese, &english}) {
            control<QAction>(window, lang->action).trigger();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            QCoreApplication::processEvents();
            QTRY_COMPARE(bar->value(), bar->maximum());
            QCOMPARE(table.currentIndex(), QModelIndex(frequency));
            QTRY_VERIFY(viewport->visibleRegion().contains(table.visualRect(frequency).center()));
            QTRY_VERIFY(table.visualRect(frequency).right() <= viewport->visibleRegion().boundingRect().right());
            QVERIFY(table.hasFocus());
        }
        QTest::keyClick(&table, Qt::Key_Home);
        const int nearEdge = bar->maximum() - 1;
        QVERIFY(nearEdge > 0);
        bar->setValue(nearEdge);
        for (const auto* lang : {&russian, &japanese, &english}) {
            control<QAction>(window, lang->action).trigger();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            QCoreApplication::processEvents();
            QTRY_COMPARE(bar->value(), std::min(nearEdge, bar->maximum()));
            QCOMPARE(table.currentIndex().column(), 0);
        }
    }

    void steeringWorkflow_data()
    {
        QTest::addColumn<int>("initial");
        QTest::newRow("russian") << 0;
        QTest::newRow("english") << 1;
        QTest::newRow("japanese") << 2;
    }

    void comparisonWorkflow()
    {
        MainWindow window;
        control<QAction>(window, english.action).trigger();
        window.resize(683, 340);
        QVERIFY(adw::test::show_native_window(window).isEmpty());
        const auto a = QFileInfo(QFINDTESTDATA("../samples/traffic-analysis.candump")).absoluteFilePath();
        const auto b = QFileInfo(QFINDTESTDATA("../samples/classical-synthetic.candump")).absoluteFilePath();
        QVERIFY(chooseFile(control<QAction>(window, "openLogAction"), a));
        auto& frames = control<QTableView>(window, "frameTable");
        QTRY_COMPARE(frames.model()->rowCount(), 5);
        control<QLineEdit>(window, "filterInterface").setText(QStringLiteral("can1"));
        control<QPushButton>(window, "applyFilters").click();
        QTRY_COMPARE(frames.model()->rowCount(), 1);
        QVERIFY(chooseFile(control<QAction>(window, "openComparisonAction"), b));
        auto& table = control<QTableView>(window, "comparisonTable");
        auto* model = table.model();
        QTRY_COMPARE(model->rowCount(), 6);
        auto& first = control<QLabel>(window, "comparisonSourceA");
        auto& second = control<QLabel>(window, "comparisonSourceB");
        auto& status = control<QLabel>(window, "comparisonStatus");
        const auto cell = [model](int row, int column) { return model->index(row, column).data(); };
        const auto& pathA = control<QLineEdit>(window, "comparisonPathA");
        const auto& pathB = control<QLineEdit>(window, "comparisonPathB");
        auto& outer = control<QScrollArea>(window, "workspaceScroll");
        auto* inner = qobject_cast<QScrollArea*>(control<QTabWidget>(window, "trafficTabs").currentWidget());
        QVERIFY(inner && inner->isAncestorOf(&table));
        const auto reveal = [inner, &outer](QWidget& widget, QPoint point) {
            for (auto* area : {inner, &outer}) {
                const auto pos = widget.mapTo(area->widget(), point);
                area->ensureVisible(pos.x(), pos.y(), 45, area->viewport()->height() / 2);
            }
        };
        for (const auto* lang : {&russian, &japanese, &english}) {
            window.resize(683, 340);
            table.selectRow(4);
            QVERIFY(adw::test::prepare_native_focus(window, table));
            QTest::keyClick(&table, Qt::Key_End);
            const QPersistentModelIndex selected(table.currentIndex());
            QCOMPARE(selected.column(), 5);
            reveal(*table.viewport(), table.visualRect(selected).center());
            QTRY_VERIFY(table.viewport()->visibleRegion().contains(table.visualRect(selected).center()));
            QSignalSpy resets(model, &QAbstractItemModel::modelReset);
            QSignalSpy headers(model, &QAbstractItemModel::headerDataChanged);
            control<QAction>(window, lang->action).trigger();
            QCOMPARE(resets.count(), 0);
            QVERIFY(!headers.isEmpty());
            QVERIFY(selected.isValid() && table.currentIndex() == selected && table.hasFocus());
            QCOMPARE(table.currentIndex().row(), 4);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
            QCoreApplication::processEvents();
            QTRY_VERIFY(table.viewport()->visibleRegion().contains(table.visualRect(selected).center()));
            QCOMPARE(QDir::fromNativeSeparators(pathA.text()), a);
            QCOMPARE(QDir::fromNativeSeparators(pathB.text()), b);
            QCOMPARE(frames.model()->rowCount(), 1);
            const bool ru = lang == &russian;
            const bool ja = lang == &japanese;
            const auto name = ru ? QStringLiteral("Сравнение трафика по интерфейсу, формату и CAN ID")
                : ja ? QStringLiteral("インターフェース、形式、CAN ID 別の通信比較")
                     : QStringLiteral("Traffic comparison by interface, format and CAN ID");
            QCOMPARE(table.accessibleName(), name);
            QProcess uia;
            QSignalSpy finished(&uia, &QProcess::finished);
            uia.start(QCoreApplication::applicationDirPath() + QStringLiteral("/adw_windows_uia_probe.exe"),
                {QString::number(static_cast<qulonglong>(window.winId())), QStringLiteral("name=") + name});
            QVERIFY(finished.count() || finished.wait(8000));
            QCOMPARE(uia.exitCode(), 0);
            QVERIFY(QString::fromUtf8(uia.readAllStandardOutput()).contains(name));
            QCOMPARE(model->headerData(3, Qt::Horizontal).toString(), ru ? QStringLiteral("Кадры A")
                : ja ? QStringLiteral("Aのフレーム数") : QStringLiteral("Count A"));
            QCOMPARE(cell(0, 1).toString(), ru ? QStringLiteral("Стандартный")
                : ja ? QStringLiteral("標準") : QStringLiteral("Standard"));
            QCOMPARE(cell(4, 2).toString().toUInt(nullptr, 16), 0x7ffu);
            QVERIFY(first.text().contains(ru ? QStringLiteral("Кадра нет")
                : ja ? QStringLiteral("フレームなし") : QStringLiteral("No frame")));
            QVERIFY(second.text().contains(ru ? QStringLiteral("строка 3")
                : ja ? QStringLiteral("3 行目") : QStringLiteral("line 3")));
            QVERIFY(second.text().contains(QStringLiteral("00 11 22 33 44 55 66 77")));
            QCOMPARE(status.text(), ru ? QStringLiteral("Сравнение завершено. Принято кадров в B: 4. С ошибками: 0, не поддерживается: 0.")
                : ja ? QStringLiteral("比較が完了しました。ログBの受理フレーム数: 4。 形式エラー: 0、未対応: 0。")
                     : QStringLiteral("Comparison complete. 4 accepted in B. 0 malformed, 0 unsupported."));
            QTest::keyClick(&table, Qt::Key_Home, Qt::ControlModifier);
            QCOMPARE(table.currentIndex().row(), 0);
            QCOMPARE(cell(0, 0).toString(), QStringLiteral("can0"));
            QCOMPARE(cell(0, 2).toString().toUInt(nullptr, 16), 0x123u);
            QCOMPARE(cell(0, 3).toInt(), 3);
            QCOMPARE(cell(0, 4).toInt(), 1);
            QCOMPARE(cell(0, 5).toInt(), -2);
            QVERIFY(first.text().contains(QStringLiteral("traffic-analysis.candump")) && first.text().endsWith(QStringLiteral("AA BB")));
            QVERIFY(second.text().contains(QStringLiteral("classical-synthetic.candump")) && second.text().endsWith(QStringLiteral("01 02 03 04")));
            for (const QSize size : {QSize(683, 340), QSize(960, 500)}) {
                window.resize(size);
                for (const char* theme : {"lightAppearance", "graphiteAppearance"}) {
                    control<QAction>(window, theme).trigger();
                    QCoreApplication::processEvents();
                    auto& button = control<QPushButton>(window, "openComparisonButton");
                    QVERIFY(button.width() >= button.fontMetrics().horizontalAdvance(label(button)));
                    QTest::keyClick(&table, Qt::Key_End);
                    const auto deltaRect = table.visualRect(table.currentIndex());
                    reveal(*table.viewport(), deltaRect.center());
                    QTRY_VERIFY(table.viewport()->visibleRegion().contains(table.visualRect(table.currentIndex()).center()));
                    recordScreen(window, QStringLiteral("comparison-%1-%2-%3.png").arg(QString::fromLatin1(lang->action),
                        QString::fromLatin1(theme)).arg(size.width()));
                    reveal(second, QPoint(6, second.height() / 2));
                    QTRY_VERIFY(second.visibleRegion().contains(QPoint(6, second.height() / 2)));
                    const auto screen = window.grab();
                    QVERIFY(second.visibleRegion().contains(QPoint(1, 1)));
                    const auto sample = second.mapTo(&window, QPoint(1, 1));
                    const auto background = screen.toImage().pixelColor(sample * screen.devicePixelRatio());
                    const auto text = second.palette().color(QPalette::WindowText);
                    const bool light = QString::fromLatin1(theme) == QStringLiteral("lightAppearance");
                    QVERIFY2(light ? background.lightness() > text.lightness() : background.lightness() < text.lightness(),
                             qPrintable(QStringLiteral("source text %1 on %2").arg(text.name(), background.name())));
                    for (int row : {0, 1}) {
                        QVERIFY2(cellShowsFullText(table, model->index(row, 1)), qPrintable(cell(row, 1).toString()));
                    }
                    recordScreen(window, QStringLiteral("sources-%1-%2-%3.png").arg(QString::fromLatin1(lang->action),
                        QString::fromLatin1(theme)).arg(size.width()));
                }
            }
        }
        QVERIFY(window.openLog(b));
        QTRY_COMPARE(QDir::fromNativeSeparators(pathA.text()), b);
        QVERIFY(window.openComparison(a));
        QTRY_COMPARE(model->rowCount(), 6);
        QCOMPARE(cell(0, 5).toInt(), 2);
        QVERIFY(first.text().endsWith(QStringLiteral("01 02 03 04")) && second.text().endsWith(QStringLiteral("AA BB")));
    }

    void comparisonStatusAfterLanguageChange()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MainWindow window;
        control<QAction>(window, english.action).trigger();
        auto& open = control<QAction>(window, "openComparisonAction");
        auto& status = control<QLabel>(window, "comparisonStatus");
        auto& path = control<QLineEdit>(window, "comparisonPathB");
        QVERIFY(window.openLog(QFINDTESTDATA("../samples/traffic-analysis.candump")));
        QTRY_VERIFY(open.isEnabled());
        QFile empty(dir.filePath(QStringLiteral("空.candump")));
        QVERIFY(empty.open(QIODevice::WriteOnly));
        empty.close();
        QVERIFY(window.openComparison(empty.fileName()));
        QTRY_VERIFY(status.text().contains(QStringLiteral("B is empty.")));
        control<QAction>(window, russian.action).trigger();
        QVERIFY(status.text().contains(QStringLiteral("Запись B пуста.")));
        QVERIFY(window.openComparison(QFINDTESTDATA("../samples/rejected-synthetic.candump")));
        QTRY_VERIFY(status.text().contains(QStringLiteral("С ошибками: 4, не поддерживается: 3")));
        const auto committedPath = path.text();
        control<QAction>(window, japanese.action).trigger();
        QVERIFY(status.text().contains(QStringLiteral("形式エラー: 4、未対応: 3")));
        const auto missing = dir.filePath(QStringLiteral("不存在%1.candump"));
        QVERIFY(window.openComparison(missing));
        QTRY_VERIFY(status.text().contains(QStringLiteral("選択したファイルが見つかりません。")));
        control<QAction>(window, russian.action).trigger();
        QVERIFY(status.text().contains(QStringLiteral("不存在%1.candump")) && status.text().contains(QStringLiteral("Выбранный файл не найден.")));
        QCOMPARE(path.text(), committedPath);
    }

    void comparisonCancellationAcrossLanguages()
    {
        auto release = std::make_shared<std::binary_semaphore>(0);
        MainWindow window({}, {}, [release](const auto& a, const auto& b, const adw::core::ScanControl& scan) {
            if (b.size == 1) { // The replacement recording contains one accepted frame.
                if (scan.progress) scan.progress(1);
                if (!release->try_acquire_for(std::chrono::seconds(8))) throw std::runtime_error("comparison checkpoint timed out");
            }
            return adw::core::compare_traffic(a, b, scan);
        });
        control<QAction>(window, english.action).trigger();
        auto& status = control<QLabel>(window, "comparisonStatus");
        auto& path = control<QLineEdit>(window, "comparisonPathB");
        auto& cancel = control<QPushButton>(window, "cancelComparisonButton");
        QVERIFY(window.openLog(QFINDTESTDATA("../samples/traffic-analysis.candump")));
        QTRY_VERIFY(control<QAction>(window, "openComparisonAction").isEnabled());
        QVERIFY(window.openComparison(QFINDTESTDATA("../samples/classical-synthetic.candump")));
        QTRY_VERIFY(path.text().endsWith(QStringLiteral("classical-synthetic.candump")));
        const auto previous = path.text();
        QVERIFY(window.openComparison(QFINDTESTDATA("../samples/rejected-synthetic.candump")));
        QTRY_VERIFY(status.text().startsWith(QStringLiteral("Comparing A and B:")));
        control<QAction>(window, japanese.action).trigger();
        QVERIFY(status.text().startsWith(QStringLiteral("ログAとBを比較中。")));
        QCOMPARE(path.text(), previous);
        cancel.click();
        QVERIFY(status.text().startsWith(QStringLiteral("比較のキャンセル中:")));
        control<QAction>(window, russian.action).trigger();
        QVERIFY(status.text().startsWith(QStringLiteral("Отмена сравнения:")));
        release->release();
        QTRY_COMPARE(status.text(), QStringLiteral("Сравнение отменено: rejected-synthetic.candump"));
        control<QAction>(window, japanese.action).trigger();
        QCOMPARE(status.text(), QStringLiteral("比較をキャンセルしました: rejected-synthetic.candump"));
        QCOMPARE(path.text(), previous);
    }

    void comparisonLanguageOnSecondPage()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile many(dir.filePath(QStringLiteral("stable-graphite-1.6-記録%1-many.candump")));
        QVERIFY(many.open(QIODevice::WriteOnly));
        for (int id = 0; id < 515; ++id) {
            many.write("(0.000000000) can1 " + QByteArray::number(id, 16).rightJustified(8, '0') + "#11\n");
        }
        many.close();
        MainWindow window;
        control<QAction>(window, english.action).trigger();
        window.resize(683, 340);
        QVERIFY(adw::test::show_native_window(window).isEmpty());
        QVERIFY(window.openLog(QFINDTESTDATA("../samples/traffic-analysis.candump")));
        QTRY_VERIFY(control<QAction>(window, "openComparisonAction").isEnabled());
        QVERIFY(window.openComparison(many.fileName()));
        auto& page = control<QSpinBox>(window, "comparisonPage");
        auto& table = control<QTableView>(window, "comparisonTable");
        auto& sourceB = control<QLabel>(window, "comparisonSourceB");
        QTRY_COMPARE(page.maximum(), 2);
        QVERIFY(adw::test::prepare_native_focus(window, table));
        QTest::keyClick(&table, Qt::Key_PageDown, Qt::ControlModifier);
        QTRY_COMPARE(table.model()->rowCount(), 6);
        QTest::keyClick(&table, Qt::Key_End, Qt::ControlModifier);
        const QPersistentModelIndex selected(table.currentIndex());
        QCOMPARE(selected.row(), 5);
        QCOMPARE(selected.column(), 5);
        auto& outer = control<QScrollArea>(window, "workspaceScroll");
        auto* inner = qobject_cast<QScrollArea*>(control<QTabWidget>(window, "trafficTabs").currentWidget());
        QVERIFY(inner);
        QTest::qWait(80); // Let the queued page navigation finish before positioning both scroll areas.
        for (auto* area : {inner, &outer}) {
            const auto center = table.viewport()->mapTo(area->widget(), table.visualRect(selected).center());
            area->ensureVisible(center.x(), center.y(), 46, area->viewport()->height() / 2);
        }
        const auto readable = [&] {
            const auto rect = table.visualRect(selected);
            const auto region = table.viewport()->visibleRegion();
            return region.contains(QPoint(rect.left() + 1, rect.center().y()))
                && region.contains(QPoint(rect.right() - 1, rect.center().y()))
                && window.childAt(table.viewport()->mapTo(&window, rect.center())) == table.viewport();
        };
        QTRY_VERIFY(readable());
        auto& languageMenu = control<QMenu>(window, "languageMenu");
        auto* viewMenu = qobject_cast<QMenu*>(languageMenu.parentWidget());
        QVERIFY(viewMenu);
        for (const auto* lang : {&russian, &japanese, &english}) {
            auto* menuBar = window.menuBar();
            QTest::mouseClick(menuBar, Qt::LeftButton, {}, menuBar->actionGeometry(viewMenu->menuAction()).center());
            QTRY_VERIFY(viewMenu->isVisible());
            viewMenu->setActiveAction(languageMenu.menuAction());
            QTest::keyClick(viewMenu, Qt::Key_Right);
            QTRY_VERIFY(languageMenu.isVisible());
            auto& action = control<QAction>(window, lang->action);
            languageMenu.setActiveAction(&action);
            QTest::keyClick(&languageMenu, Qt::Key_Return);
            QTRY_VERIFY(action.isChecked() && table.hasFocus());
            QTest::qWait(120); // Closing the real menu schedules further native viewport layout passes.
            QTRY_VERIFY_WITH_TIMEOUT(readable(), 2000);
            QCOMPARE(page.value(), 2);
            QCOMPARE(table.currentIndex(), QModelIndex(selected));
            QCOMPARE(table.model()->index(5, 2).data().toString().toUInt(nullptr, 16), 514u);
            QVERIFY(sourceB.text().contains(QFileInfo(many).fileName()) && sourceB.text().endsWith(QStringLiteral("11")));
            QVERIFY(sourceB.text().contains(lang == &japanese ? QStringLiteral("515 行目")
                : lang == &russian ? QStringLiteral("строка 515") : QStringLiteral("line 515")));
            QVERIFY(table.hasFocus());
        }
    }

    void steeringWorkflow()
    {
        QFETCH(int, initial);
        const Language* languages[] = {&russian, &english, &japanese};
        MainWindow window;
        window.resize(1600, 1000);
        const auto exposure = adw::test::show_native_window(window);
        QVERIFY2(exposure.isEmpty(), qPrintable(exposure));
        auto* languageMenu = window.findChild<QMenu*>(QStringLiteral("languageMenu"));
        QVERIFY2(languageMenu, "View must expose a language menu");
        auto& choice = control<QAction>(window, languages[initial]->action);
        QVERIFY(languageMenu->actions().contains(&choice));
        choice.trigger();
        auto& open = control<QPushButton>(window, "openLogButton");
        QTRY_COMPARE(label(open), languages[initial]->open);
        auto& frames = control<QTableView>(window, "frameTable");
        auto& signalsTable = control<QTableView>(window, "dbcSignalTable");
        const auto* model = static_cast<adw::desktop::CanFrameTableModel*>(frames.model());
        QVERIFY(chooseFile(control<QAction>(window, "openLogAction"), QFINDTESTDATA("../samples/steering-demo.candump")));
        QTRY_COMPARE(model->rowCount(), 7);
        QVERIFY(chooseFile(control<QAction>(window, "loadDbcAction"), QFINDTESTDATA("../samples/steering-demo.dbc")));
        auto& filter = control<QLineEdit>(window, "filterEnd");
        filter.setText(QStringLiteral("1.400000000"));
        control<QPushButton>(window, "applyFilters").click();
        QTRY_COMPARE(model->rowCount(), 5);
        frames.selectRow(2);
        auto& bind = control<QPushButton>(window, "bindDbcInterface");
        QTRY_VERIFY(bind.isEnabled());
        QTest::mouseClick(&bind, Qt::LeftButton);
        auto* dbc = window.findChild<adw::desktop::DbcProfilePanel*>();
        QVERIFY(dbc);
        QTRY_VERIFY(dbc->boundProfile(QStringLiteral("can0")));
        const auto bound = dbc->boundProfile(QStringLiteral("can0"));
        QTRY_COMPARE(signalsTable.model()->rowCount(), 2);
        const auto matches = signalsTable.model()->match(signalsTable.model()->index(0, 0),
            Qt::DisplayRole, QStringLiteral("SteeringAngle"), 1, Qt::MatchExactly);
        QCOMPARE(matches.size(), 1);
        const int angleRow = matches.first().row();
        signalsTable.selectRow(angleRow);
        auto& plot = control<QPushButton>(window, "plotSignal");
        QCOMPARE(label(plot), languages[initial]->plot);
        QTRY_VERIFY(plot.isEnabled());
        QTest::keyClick(&plot, Qt::Key_Space);
        auto& panel = control<adw::desktop::SignalPlotPanel>(window, "signalPlotPanel");
        QTRY_COMPARE(panel.source(), std::optional<adw::core::FrameIndex>{2});
        auto& go = control<QPushButton>(window, "goToPlotSource");
        auto& pointValue = control<QLineEdit>(window, "plotPointValue");
        auto& exportStatus = control<QLabel>(window, "exportStatus");
        QByteArray referenceBytes;
        for (const auto* lang : {&russian, &english, &japanese, &russian}) {
            auto& action = control<QAction>(window, lang->action);
            action.trigger();
            QTRY_VERIFY(action.isChecked());
            QCOMPARE(action.text(), lang->menuLabel);
            QTRY_COMPARE(label(open), lang->open);
            if (!referenceBytes.isEmpty()) {
                QTRY_COMPARE(exportStatus.text(), lang->saved);
            }
            QCOMPARE(label(plot), lang->plot);
            QCOMPARE(label(go), lang->source);
            const auto* accessible = QAccessible::queryAccessibleInterface(&go);
            QVERIFY(accessible);
            QCOMPARE(accessible->text(QAccessible::Name), lang->source);
            const auto valueName = pointValue.accessibleName();
            QVERIFY(!valueName.isEmpty());
            QCOMPARE(valueName == QStringLiteral("Plot point physical value or diagnostic"), lang == &english);
            QProcess uia;
            QSignalSpy finished(&uia, &QProcess::finished);
            uia.start(QCoreApplication::applicationDirPath() + QStringLiteral("/adw_windows_uia_probe.exe"),
                      {QString::number(static_cast<qulonglong>(window.winId())),
                       QStringLiteral("value=") + valueName});
            QVERIFY(finished.count() || finished.wait(8000));
            QVERIFY2(uia.exitStatus() == QProcess::NormalExit && uia.exitCode() == 0,
                     uia.readAllStandardError().constData());
            QCOMPARE(QString::fromUtf8(uia.readAllStandardOutput()).trimmed(), QStringLiteral("5 deg"));
            QCOMPARE(filter.text(), QStringLiteral("1.400000000"));
            QCOMPARE(model->rowCount(), 5);
            QVERIFY(dbc->boundProfile(QStringLiteral("can0")) == bound);
            QCOMPARE(panel.source(), std::optional<adw::core::FrameIndex>{2});
            QCOMPARE(pointValue.text(), QStringLiteral("5 deg"));
            const auto signal = [&](int column) {
                return signalsTable.model()->index(angleRow, column).data().toString();
            };
            QCOMPARE(signal(0), QStringLiteral("SteeringAngle"));
            QCOMPARE(signal(1), QStringLiteral("50"));
            QCOMPARE(signal(2), QStringLiteral("5"));
            QCOMPARE(signal(3), QStringLiteral("deg"));

            QTemporaryDir exports;
            QVERIFY(exports.isValid());
            const auto destination = exports.filePath(QStringLiteral("filtered.candump"));
            QVERIFY(window.exportLog(destination, adw::desktop::ExportScope::applied_selection));
            QTRY_VERIFY(control<QPushButton>(window, "cancelExport").isHidden());
            QCOMPARE(exportStatus.text(), lang->saved);
            QFile result(destination);
            QVERIFY(result.open(QIODevice::ReadOnly));
            const auto bytes = result.readAll();
            QCOMPARE(bytes.trimmed().split('\n').size(), 5);
            QVERIFY(bytes.contains("can0 321#32002C01"));
            if (referenceBytes.isEmpty()) {
                referenceBytes = bytes;
            }
            QCOMPARE(bytes, referenceBytes);
        }
        choice.trigger();
        QTRY_COMPARE(label(go), languages[initial]->source);
        QTest::mouseClick(&go, Qt::LeftButton);
        QTRY_VERIFY(adw::test::native_widget_has_focus(window, frames));
        QCOMPARE(model->sourceIndex(frames.currentIndex().row()), adw::core::FrameIndex{2});
        QCOMPARE(model->headerData(frames.currentIndex().row(), Qt::Vertical).toInt(), 3);
        QCOMPARE(model->index(frames.currentIndex().row(), 1).data().toString(), QStringLiteral("can0"));
        QCOMPARE(model->index(frames.currentIndex().row(), 2).data().toString(), QStringLiteral("321"));
        checkPresentation(window, *languages[initial], open, plot, go);
    }

private:
    QTemporaryDir settings_;
};

int main(int argc, char** argv)
{
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() == 3 && args[1] == QStringLiteral("--read-language")) {
        isolateSettings(args[2]);
        auto& language = adw::desktop::DesktopLanguage::instance();
        language.initialize({QStringLiteral("en-US")});
        MainWindow window;
        return language.currentLanguage() == QStringLiteral("ja")
            && control<QAction>(window, japanese.action).isChecked()
            && label(control<QPushButton>(window, "openLogButton")) == japanese.open ? 0 : 1;
    }
    DesktopLanguageTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "desktop_language_test.moc"
