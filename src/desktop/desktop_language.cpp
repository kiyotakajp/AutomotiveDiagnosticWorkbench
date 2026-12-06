#include "desktop_language.hpp"

#include <QActionGroup>
#include <QCoreApplication>
#include <QMenu>
#include <QSettings>

static void initializeCatalogResources()
{
    Q_INIT_RESOURCE(adw_catalogs);
}

namespace adw::desktop {
namespace {
struct Choice {
    const char* code;
    const char* label;
    const char* action;
};
constexpr Choice choices[] = {
    {"ru", "Русский", "languageRuAction"}, {"en", "English", "languageEnAction"}, {"ja", "日本語", "languageJaAction"}
};

QString supported(const QString& tag)
{
    const auto base = tag.section(QLatin1Char('-'), 0, 0).section(QLatin1Char('_'), 0, 0).toLower();
    for (const auto& choice : choices) {
        if (base == QLatin1String(choice.code)) return base;
    }
    return {};
}
} // namespace

DesktopLanguage::DesktopLanguage() : QObject(QCoreApplication::instance())
{
    initializeCatalogResources();
}

DesktopLanguage& DesktopLanguage::instance()
{
    static auto* language = new DesktopLanguage;
    return *language;
}

void DesktopLanguage::initialize(const QStringList& systemLanguages)
{
    auto language = supported(QSettings{}.value(QStringLiteral("ui/language")).toString());
    for (const auto& tag : systemLanguages) {
        if (!language.isEmpty()) break;
        language = supported(tag);
    }
    select(language.isEmpty() ? QStringLiteral("en") : language);
}

void DesktopLanguage::select(const QString& language)
{
    if (language_ == language && !application_catalog_.isEmpty()) return;
    QCoreApplication::removeTranslator(&application_catalog_);
    QCoreApplication::removeTranslator(&qt_catalog_);
    if (language != QStringLiteral("en") && qt_catalog_.load(QStringLiteral(":/i18n/qtbase_") + language)) {
        QCoreApplication::installTranslator(&qt_catalog_);
    }
    if (application_catalog_.load(QStringLiteral(":/i18n/adw_") + language)) {
        QCoreApplication::installTranslator(&application_catalog_);
    }
    language_ = language;
    Q_EMIT languageChanged(language_);
}

QMenu* DesktopLanguage::addMenu(QMenu& viewMenu)
{
    auto* menu = viewMenu.addMenu(QStringLiteral("Язык / Language / 言語"));
    menu->setObjectName(QStringLiteral("languageMenu"));
    auto* group = new QActionGroup(menu);
    for (const auto& choice : choices) {
        auto* action = menu->addAction(QString::fromUtf8(choice.label));
        action->setObjectName(QString::fromLatin1(choice.action));
        const auto code = QString::fromLatin1(choice.code);
        group->addAction(action);
        action->setCheckable(true);
        action->setChecked(language_ == code);
        connect(action, &QAction::triggered, this, [this, code] {
            select(code);
            QSettings{}.setValue(QStringLiteral("ui/language"), code);
        });
        connect(this, &DesktopLanguage::languageChanged, action, [action, code](const QString& language) {
            action->setChecked(language == code);
        });
    }
    return menu;
}

} // namespace adw::desktop
