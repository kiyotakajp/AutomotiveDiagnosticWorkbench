#include "main_window.hpp"
#include "desktop_language.hpp"

#include <QLocale>

#include <QApplication>
#include <QString>

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("Automotive Diagnostic Workbench"));
    app.setApplicationVersion(QStringLiteral(ADW_VERSION));

    app.setOrganizationName(QStringLiteral("ADW"));
    adw::desktop::DesktopLanguage::instance().initialize(QLocale::system().uiLanguages());
    adw::desktop::MainWindow window;
    window.show();

    return app.exec();
}
