#pragma once

#include <QPlainTextEdit>

namespace adw::desktop {

class DiagnosticText final : public QPlainTextEdit {
public:
    void display(const QString& text, bool keepReadingPosition);
};

} // namespace adw::desktop
