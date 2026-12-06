#include "dbc_profile_panel.hpp"
#include "native_clipboard_sandbox.hpp"
#include "native_test_window.hpp"
#include "signal_inspector.hpp"
#include "signal_inspector_provenance_fixture.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QLineEdit>
#include <QProcess>
#include <QTemporaryDir>

#include <iostream>

namespace {

UINT press_copy()
{
    INPUT keys[4]{};
    for (auto& event : keys) {
        event.type = INPUT_KEYBOARD;
    }
    keys[0].ki.wVk = VK_CONTROL;
    keys[1].ki.wVk = 'C';
    keys[2].ki.wVk = 'C';
    keys[2].ki.dwFlags = KEYEVENTF_KEYUP;
    keys[3].ki.wVk = VK_CONTROL;
    keys[3].ki.dwFlags = KEYEVENTF_KEYUP;
    return SendInput(4, keys, sizeof(INPUT));
}

class NativeClipboardAcceptance final : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void copyMessage_data() { adw::test::add_provenance_lengths(); }

    void copyMessage()
    {
        QFETCH(int, length);
        const auto expected = adw::test::provenance_name(length);
        const auto bytes = adw::test::provenance_profile("BO_ 291 " + expected.toLatin1() + ": 1 N");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("clipboard-test.dbc"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), bytes.size());
        QVERIFY(file.flush());
        file.close();

        const std::filesystem::path source(path.toStdWString());
        auto loaded = adw::desktop::loadHashedDbc(source, {});
        auto* profile = std::get_if<adw::application::HashedDbc>(&loaded);
        QVERIFY2(profile, "The synthetic DBC could not be loaded.");
        auto retained = std::make_shared<const adw::application::DbcProfileSnapshot>(
            adw::application::DbcProfileSnapshot{source, std::move(*profile)});
        const auto parsed = adw::io::parse_candump_line("(1.000000001) can0 123#01", 1);
        const auto* frame = std::get_if<adw::io::ParsedCandumpFrame>(&parsed);
        QVERIFY(frame);
        adw::desktop::SignalInspector window;
        window.showFrame(*frame, 0, frame->frame.timestamp, std::move(retained));
        const auto windowIssue = adw::test::show_native_window(window, true);
        QVERIFY2(windowIssue.isEmpty(), qPrintable(windowIssue));
        auto* message = window.findChild<QLineEdit*>(QStringLiteral("signalSourceMessage"));
        QVERIFY(message && message->isVisible());
        message->setFocus();
        QTRY_VERIFY_WITH_TIMEOUT(message->hasFocus(), 2000);
        message->selectAll();
        QVERIFY2(message->selectedText() == expected, "The full DBC message was not selected.");

        QCOMPARE(GetForegroundWindow(), reinterpret_cast<HWND>(window.winId()));
        const auto before = GetClipboardSequenceNumber();
        QCOMPARE(press_copy(), UINT{4});

        QProcess reader;
        reader.start(QCoreApplication::applicationDirPath() + QStringLiteral("/adw_native_clipboard_probe.exe"),
            {QString::number(before)});
        QElapsedTimer timer;
        timer.start();
        while (reader.state() != QProcess::NotRunning && timer.elapsed() < 5000) {
            QCoreApplication::processEvents();
            reader.waitForFinished(10);
        }
        if (reader.state() != QProcess::NotRunning) {
            reader.kill();
            reader.waitForFinished(1000);
            QFAIL("Independent Win32 Clipboard reader timed out.");
        }
        QVERIFY2(reader.exitStatus() == QProcess::NormalExit && reader.exitCode() == 0,
            reader.readAllStandardError().constData());
        const auto copied = reader.readAllStandardOutput();
        QCOMPARE(copied.size(), static_cast<qsizetype>(length) * 2);
        const QByteArray expectedUtf16(reinterpret_cast<const char*>(expected.utf16()), copied.size());
        QVERIFY2(copied == expectedUtf16, "CF_UNICODETEXT differs from the complete DBC message.");
    }
};

} // namespace

int main(int argc, char** argv)
{
    if (!adw::test::in_clipboard_sandbox()) {
        std::cerr << "Native Clipboard Acceptance: NOT RUN. Use the ADW Windows Sandbox launcher.\n";
        return 2;
    }
    QApplication app(argc, argv);
    NativeClipboardAcceptance test;
    return QTest::qExec(&test, argc, argv);
}

#include "native_clipboard_acceptance.moc"
