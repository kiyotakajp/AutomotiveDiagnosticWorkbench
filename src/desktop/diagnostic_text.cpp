#include "diagnostic_text.hpp"

#include <QAbstractTextDocumentLayout>
#include <QLayout>
#include <QScrollBar>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextLayout>

#include <algorithm>

namespace adw::desktop {
namespace {

// A report has one paragraph per retained entry. Its field order and the source
// values within each field stay the same when the surrounding labels change.
struct ReadingPoint {
    int paragraph;
    QString line;
    qsizetype column;

    explicit ReadingPoint(const QTextCursor& cursor)
        : paragraph(cursor.blockNumber()), line(cursor.block().text()), column(cursor.positionInBlock()) {}

    QTextCursor translated(QTextDocument* document) const
    {
        const auto block = document->findBlockByNumber(paragraph);
        const auto fields = line.split(QStringLiteral(" · "));
        const auto translatedFields = block.text().split(QStringLiteral(" · "));
        QTextCursor cursor(block);
        qsizetype offset = column;
        qsizetype base = 0;
        for (qsizetype i = 0; i < std::min(fields.size(), translatedFields.size()); ++i) {
            const auto& from = fields[i];
            const auto& to = translatedFields[i];
            if (offset <= from.size() + 2 || i + 1 == fields.size()) {
                // Signed-print notices contain both the normalized counter and the
                // original signed decimal. Either can occur in the middle of a field.
                static const QRegularExpression decimal(QStringLiteral("[+-]?[0-9]+"));
                auto originals = decimal.globalMatch(from);
                auto translations = decimal.globalMatch(to);
                while (originals.hasNext() && translations.hasNext()) {
                    const auto original = originals.next();
                    const auto translated = translations.next();
                    if (offset >= original.capturedStart() && offset <= original.capturedEnd()
                        && original.capturedView() == translated.capturedView()) {
                        cursor.setPosition(block.position() + static_cast<int>(
                            base + translated.capturedStart() + offset - original.capturedStart()));
                        return cursor;
                    }
                }
                // Preserve offsets inside the common suffix (socket name, printed counter,
                // etc.), including positions in the separator immediately after the field.
                qsizetype common = 0;
                while (common < std::min(from.size(), to.size())
                       && from[from.size() - common - 1] == to[to.size() - common - 1]) ++common;
                const auto pos = offset >= from.size() - common
                    ? to.size() + offset - from.size() : std::min(offset, to.size() - common);
                cursor.setPosition(block.position() + static_cast<int>(std::min(base + pos, block.text().size())));
                break;
            }
            offset -= from.size() + 3;
            base += to.size() + 3;
        }
        return cursor;
    }
};

QRect selectionBounds(const QPlainTextEdit& edit, QTextCursor cursor)
{
    const auto end = edit.cursorRect(cursor);
    cursor.setPosition(cursor.anchor());
    return end.united(edit.cursorRect(cursor));
}

void scrollToRow(QScrollBar& bar, const QTextCursor& cursor)
{
    const auto block = cursor.block();
    const auto line = block.layout()->lineForTextPosition(cursor.positionInBlock());
    if (line.isValid()) bar.setValue(block.firstLineNumber() + line.lineNumber());
}
} // namespace

void DiagnosticText::display(const QString& text, bool keepReadingPosition)
{
    if (!keepReadingPosition) {
        setPlainText(text);
        moveCursor(QTextCursor::Start);
        return;
    }
    if (toPlainText() == text) return;

    auto cursor = textCursor();
    // The language menu temporarily owns native focus. The dialog remembers its reader.
    const bool keepSelectionVisible = window()->focusWidget() == this && cursor.hasSelection()
        && viewport()->rect().contains(selectionBounds(*this, cursor));
    const ReadingPoint end(cursor);
    cursor.setPosition(cursor.anchor());
    const ReadingPoint start(cursor);
    const ReadingPoint top(cursorForPosition(QPoint(0, 0)));
    auto* bar = verticalScrollBar();
    const bool atStart = bar->value() == bar->minimum();
    const bool atEnd = bar->value() == bar->maximum();
    setPlainText(text);
    cursor = start.translated(document());
    cursor.setPosition(end.translated(document()).position(), QTextCursor::KeepAnchor);
    setTextCursor(cursor);

    // The reader can scroll independently of the selection. New wrapping changes
    // the visual line numbers used by QPlainTextEdit's scrollbar.
    // Resolve the space needed by the translated, wrapped summary and hint before scrolling.
    if (auto* layout = window()->layout()) layout->activate();
    const auto target = top.translated(document());
    for (auto block = document()->begin(); block.isValid(); block = block.next())
        document()->documentLayout()->blockBoundingRect(block);
    if (atStart) bar->setValue(bar->minimum());
    else if (atEnd) bar->setValue(bar->maximum());
    else scrollToRow(*bar, target);

    if (keepSelectionVisible && !viewport()->rect().contains(selectionBounds(*this, cursor))) {
        cursor.setPosition(cursor.selectionStart());
        scrollToRow(*bar, cursor);
    }
}

} // namespace adw::desktop
