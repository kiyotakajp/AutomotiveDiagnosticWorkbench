#pragma once

#include <QColor>
#include <QPersistentModelIndex>
#include <QPushButton>
#include <QTableView>

#include <optional>

class QLabel;

namespace adw::desktop {

enum class Appearance { graphite, light };
enum class StatusTone { neutral, success, warning, error };

namespace DesktopTheme {

[[nodiscard]] bool windowsContrastTheme();
void apply(QWidget& window, std::optional<Appearance> appearance, bool compact);
[[nodiscard]] QColor warningColor(std::optional<Appearance> appearance);
void setStatus(QLabel& label, const QString& text, StatusTone tone = StatusTone::neutral);
void setPrimary(QPushButton& button, bool primary);

} // namespace DesktopTheme

class FocusRingButton final : public QPushButton {
public:
    explicit FocusRingButton(const QString& text = {});
    void applyAppearance(std::optional<Appearance> appearance);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    std::optional<Appearance> appearance_;
};

class FrameTableView final : public QTableView {
public:
    explicit FrameTableView(QWidget* parent = nullptr);
    void applyAppearance(std::optional<Appearance> appearance, bool compact);

protected:
    bool viewportEvent(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void scrollContentsBy(int dx, int dy) override;

private:
    class Delegate;
    void refreshHoveredRow();

    std::optional<Appearance> appearance_;
    std::optional<QPoint> pointer_;
    QPersistentModelIndex hovered_;
};

} // namespace adw::desktop
