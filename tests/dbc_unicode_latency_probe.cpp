#include "dbc_profile_panel.hpp"
#include "main_window.hpp"
#include "native_test_window.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QLabel>
#include <QProcess>
#include <QTemporaryDir>
#include <QTextStream>

#include <algorithm>
#include <atomic>
#include <span>
#include <string_view>

namespace {

class PaintedDiagnostic final : public QObject {
public:
    explicit PaintedDiagnostic(QLabel& status) : status_(status)
    {
        status_.installEventFilter(this);
    }

    bool submit(adw::desktop::MainWindow& window, const QString& path)
    {
        painted_ = false;
        interval_.start();
        clock_.start();
        qint64 peak{};
        QTimer heartbeat;
        heartbeat.setTimerType(Qt::PreciseTimer);
        connect(&heartbeat, &QTimer::timeout, this, [&] {
            peak = std::max(peak, interval_.nsecsElapsed());
            interval_.restart();
        });
        heartbeat.start(5);
        const bool complete = window.openDbc(path) && QTest::qWaitFor([&] { return painted_; }, 5000);
        heartbeat.stop();
        max_gap_ns = std::max(peak, tail_ns_);
        return complete;
    }

    qint64 visible_ns{};
    qint64 max_gap_ns{};

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Paint && clock_.isValid() && !painted_
            && status_.text().contains(QStringLiteral("Invalid DBC syntax."))) {
            // Observe the next event-loop turn after the actual label paint.
            QMetaObject::invokeMethod(this, [this] {
                if (!painted_ && clock_.isValid()) {
                    visible_ns = clock_.nsecsElapsed();
                    tail_ns_ = interval_.nsecsElapsed();
                    painted_ = true;
                    clock_.invalidate();
                }
            }, Qt::QueuedConnection);
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QLabel& status_;
    QElapsedTimer clock_, interval_;
    qint64 tail_ns_{};
    bool painted_{};
};

bool write(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
}

bool ascii(const QString& text)
{
    return std::ranges::all_of(text, [](QChar c) { return c.unicode() < 128; });
}

QString unicodeFileName()
{
    return QStringLiteral("\u4e0d\u6b63\u30d7\u30ed\u30d5\u30a1\u30a4\u30eb.dbc");
}

int launchMeasurement(QCoreApplication& app)
{
    QTemporaryDir fixtures;
    const auto good = fixtures.filePath(QStringLiteral("ascii.dbc"));
    if (!fixtures.isValid() || !ascii(good)
        || !write(good, "BO_ 291 Plain: 1 N\n SG_ Value : 0|8@1+ (1,0) [0|255] \"\" N\n")
        || !write(fixtures.filePath(unicodeFileName()), "BO_ invalid\n")) {
        qCritical("Expected writable fixtures in an ASCII-only temporary directory.");
        return 2;
    }
    // Keep all fixture setup, including the first Unicode filesystem access,
    // outside the fresh GUI process being measured.
    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedChannels);
    auto args = app.arguments().mid(1);
    args << QStringLiteral("--measure") << fixtures.path();
    child.start(QCoreApplication::applicationFilePath(), args);
    if (!child.waitForStarted(5000) || !child.waitForFinished(22000)) {
        child.kill();
        child.waitForFinished(1000);
        qCritical("The fresh measurement process timed out or could not start.");
        return 2;
    }
    return child.exitStatus() == QProcess::NormalExit ? child.exitCode() : 2;
}

int measure(QApplication& app)
{
    QTextStream out(stdout);
    const auto args = app.arguments();
    const bool prewarm = args.contains(QStringLiteral("--prewarm-control"));
    const QDir fixtures(args.value(args.indexOf(QStringLiteral("--measure")) + 1));
    const auto good = fixtures.filePath(QStringLiteral("ascii.dbc"));
    if (!ascii(good)) {
        qCritical("The measurement process requires an ASCII fixture directory.");
        return 2;
    }
    const auto invalid = fixtures.filePath(unicodeFileName());
    std::atomic<qint64> loader_ns{};
    adw::desktop::MainWindow window([&](const std::filesystem::path& path, std::stop_token stop) {
        QElapsedTimer timer;
        timer.start();
        auto result = adw::desktop::loadHashedDbc(path, stop);
        loader_ns.store(timer.nsecsElapsed());
        return result;
    });
    const auto exposure = adw::test::show_native_window(window);
    if (!exposure.isEmpty()) {
        qCritical("%s", qPrintable(exposure));
        return 2;
    }
    auto* status = window.findChild<QLabel*>(QStringLiteral("dbcLoadStatus"));
    const auto openAsciiProfile = [&] {
        return window.openDbc(good) && QTest::qWaitFor([&] {
            return status->text().startsWith(QStringLiteral("DBC loaded"));
        }, 5000);
    };
    if (!status || !openAsciiProfile() || !status->isVisible()) {
        qCritical("ASCII profile setup failed.");
        return 2;
    }
    QCoreApplication::processEvents();
    if (prewarm) {
        QElapsedTimer warm;
        warm.start();
        const int width = QFontMetrics(status->font()).horizontalAdvance(QFileInfo(invalid).fileName());
        out << "prewarm_ms=" << static_cast<double>(warm.nsecsElapsed()) / 1e6 << " width=" << width << Qt::endl;
    }
    PaintedDiagnostic sample(*status);
    for (int i = 0; i < 2; ++i) {
        if (i == 1) {
            // Clear the old diagnostic with an ASCII success before measuring its next paint.
            if (!openAsciiProfile()) {
                qCritical("ASCII reset failed.");
                return 2;
            }
            QCoreApplication::processEvents();
        }
        loader_ns.store(0);
        if (!sample.submit(window, invalid) || loader_ns.load() <= 0 || sample.visible_ns <= 0) {
            qCritical("The Unicode load did not paint its diagnostic.");
            return 2;
        }
        out << (i == 0 ? (prewarm ? "prewarmed-control" : "cold") : "steady")
            << " visible_ms=" << static_cast<double>(sample.visible_ns) / 1e6
            << " max_gui_gap_ms=" << static_cast<double>(sample.max_gap_ns) / 1e6
            << " loader_ms=" << static_cast<double>(loader_ns.load()) / 1e6 << Qt::endl;
        if (i == 1 && sample.max_gap_ns >= 250'000'000) {
            qCritical("Steady-state GUI gap reached 250 ms.");
            return 1;
        }
    }
    if (prewarm) {
        qCritical("Prewarmed control is ineligible as a cold-start sample.");
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    const auto arguments = std::span(argv, static_cast<std::size_t>(argc));
    if (std::ranges::any_of(arguments, [](const char* arg) { return std::string_view(arg) == "--measure"; })) {
        QApplication app(argc, argv);
        return measure(app);
    }
    QCoreApplication app(argc, argv);
    return launchMeasurement(app);
}
