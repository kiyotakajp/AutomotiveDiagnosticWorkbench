#include "localized_result_dialog.hpp"

#include <QApplication>
#include <QKeyEvent>
#include <QMenu>
#include <QMenuBar>

namespace adw::desktop {

LocalizedResultDialog::LocalizedResultDialog(QWidget* parent, QMenu* languageMenu) : QDialog(parent)
{
    if (languageMenu) connect(languageMenu, &QMenu::triggered, this, [this] {
        if (return_from_language_menu_ && isVisible() && parentWidget() && QApplication::activeWindow() == parentWidget()->window()) {
            activateWindow();
        }
    });
}

void LocalizedResultDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    qApp->installEventFilter(this);
}

void LocalizedResultDialog::hideEvent(QHideEvent* event)
{
    qApp->removeEventFilter(this);
    return_from_language_menu_ = false;
    QDialog::hideEvent(event);
}

bool LocalizedResultDialog::eventFilter(QObject* watched, QEvent* event)
{
    // Opening View > Language activates the owner before Qt delivers the menu action.
    // A deliberate click or keyboard command in the workspace ends that return path.
    if (!parentWidget()) return QDialog::eventFilter(watched, event);
    auto* widget = qobject_cast<QWidget*>(watched);
    if (event->type() == QEvent::ApplicationStateChange && qApp->applicationState() != Qt::ApplicationActive) {
        return_from_language_menu_ = false;
    } else if (widget && event->type() == QEvent::WindowActivate && widget->isWindow()) {
        if (widget == this) return_from_language_menu_ = true;
        else if (widget != parentWidget()->window() && widget->windowType() != Qt::Popup) return_from_language_menu_ = false;
    } else if (widget && widget->window() == parentWidget()->window() && !qobject_cast<QMenuBar*>(widget)) {
        if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::Wheel
            || (event->type() == QEvent::KeyPress && !(static_cast<QKeyEvent*>(event)->modifiers() & Qt::AltModifier)
                && static_cast<QKeyEvent*>(event)->key() != Qt::Key_F10)) {
            return_from_language_menu_ = false;
        }
    }
    return QDialog::eventFilter(watched, event);
}

} // namespace adw::desktop
