#pragma once

#include <QObject>
#include <QStringList>
#include <QTranslator>

class QMenu;

namespace adw::desktop {

class DesktopLanguage final : public QObject {
    Q_OBJECT
public:
    static DesktopLanguage& instance();
    void initialize(const QStringList& systemLanguages);
    [[nodiscard]] QString currentLanguage() const { return language_; }
    QMenu* addMenu(QMenu& viewMenu);

Q_SIGNALS:
    void languageChanged(const QString& language);

private:
    DesktopLanguage();
    void select(const QString& language);

    QString language_{QStringLiteral("en")};
    QTranslator application_catalog_;
    QTranslator qt_catalog_;
};

// Re-render text on the existing widgets, keeping their models, focus and selection.
template<class Update>
void bindLanguage(QObject* owner, Update update)
{
    QObject::connect(&DesktopLanguage::instance(), &DesktopLanguage::languageChanged, owner, update);
    update();
}

} // namespace adw::desktop
