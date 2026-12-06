#pragma once

#include <QDialog>

class QMenu;

namespace adw::desktop {

// A modeless result returns to the reader after using its owner's language menu.
class LocalizedResultDialog : public QDialog {
public:
    LocalizedResultDialog(QWidget* parent, QMenu* languageMenu);

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    bool return_from_language_menu_{};
};

} // namespace adw::desktop
