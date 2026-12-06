#pragma once

#include <functional>

#include "desktop_theme.hpp"

#include <adw/application/analysis_session.hpp>
#include <adw/application/comparison_session.hpp>
#include <adw/application/dbc_profile_session.hpp>
#include <adw/application/export_session.hpp>
#include <adw/application/interval_session.hpp>
#include <adw/application/time_series_session.hpp>

#include <QMainWindow>

class QAction;
class QBoxLayout;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QMenu;
class QProgressBar;
class QPushButton;
class QScrollArea;
class QSpinBox;
class QSplitter;
class QTabWidget;
class QTimer;
class QVBoxLayout;

namespace adw::desktop {

class CanFrameTableModel;
class ComparisonPanel;
class DbcProfilePanel;
class DiagnosticText;
class FilterPanel;
class IntervalDialog;
class SignalInspector;
class SignalPlotPanel;
class StatisticsPanel;
enum class ExportScope { full_log, applied_selection };

class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    MainWindow();
    explicit MainWindow(application::DbcProfileSession::Loader dbcLoader);
    MainWindow(application::DbcProfileSession::Loader dbcLoader, application::TimeSeriesSession::Builder plotBuilder,
               application::ComparisonSession::Comparator comparator = core::compare_traffic,
               application::IntervalSession::Scanner intervalScanner = core::measure_interval);
    [[nodiscard]] bool openLog(const QString& fileName);
    [[nodiscard]] bool openComparison(const QString& fileName);
    [[nodiscard]] bool openDbc(const QString& fileName);
    [[nodiscard]] bool exportLog(const QString& destination, ExportScope scope);

Q_SIGNALS:
    void observedIntervalReady();

protected:
    void closeEvent(QCloseEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;

private:
    void applyAppearance();
    void showIntervalStatus();
    bool interval_owns_status_{};
    void setOperationStatus(std::function<QString()> text);
    std::function<QString()> operation_text_;
    std::function<QString()> progress_text_;
    void updateInspectorHeader();
    void revealSourceFrame();
    [[nodiscard]] std::optional<core::FrameIndex> selectedFrameIndex() const;
    void updateInspector(bool languageOnly = false);
    std::optional<io::ImportReport> diagnostic_report_;
    void openPlot(bool append);
    void closePlot();
    void updatePlotContext();
    void updatePlotSourceVisibility();
    void navigatePlotSource(bool focus, bool clearFilters);
    void selectSourceFrame(core::FrameIndex frame, int position, bool focus);
    [[nodiscard]] std::optional<int> displayedPosition(core::FrameIndex frame) const;
    void chooseLog();
    void cancelImport();
    void pollImport();
    void showOutcome(application::ImportOutcome outcome);
    void showDiagnostics(const io::ImportReport& report, bool keepReadingPosition = false);
    void setImportControls(bool active);
    void showPage(int page);
    void updatePageControls();
    void applyFilters();
    void startAnalysis(core::TrafficFilter filter);
    void cancelAnalysis();
    void updateIntervalActions();
    void pollAnalysis();
    void createExportControls(QMenu& menu, QVBoxLayout& layout);
    void updateExportActions();
    [[nodiscard]] application::ExportSelection exportSelection(ExportScope scope) const;
    void chooseExport(ExportScope scope);
    [[nodiscard]] bool startExport(const QString& destination, const QString& source, application::ExportSelection selection);
    void cancelExport();
    void pollExport();

    application::ImportSession import_;
    application::AnalysisSession analysis_;
    application::ExportSession export_;
    std::shared_ptr<const application::CanLog> log_;
    std::optional<application::AnalysisId> analysis_id_;
    struct PlotReveal {
        application::AnalysisId analysis;
        core::FrameIndex frame;
    };
    std::optional<PlotReveal> plot_reveal_;
    bool selecting_plot_source_{};
    bool cancelling_{};
    bool close_when_idle_{};
    QAction* open_action_{};
    QAction* comparison_action_{};
    ComparisonPanel* comparison_{};
    IntervalDialog* interval_{};
    QAction* mark_start_{};
    QAction* mark_end_{};
    QAction* show_interval_{};
    FocusRingButton* open_button_{};
    QPushButton* cancel_button_{};
    QLineEdit* file_path_{};
    QLabel* progress_counts_{};
    QLabel* diagnostic_summary_{};
    QLabel* diagnostic_hint_{};
    DiagnosticText* diagnostic_details_{};
    QProgressBar* progress_bar_{};
    QLabel* frame_range_{};
    QPushButton* first_page_{};
    QPushButton* previous_page_{};
    QPushButton* next_page_{};
    QPushButton* last_page_{};
    QSpinBox* page_number_{};
    FrameTableView* table_{};
    QScrollArea* workspace_scroll_{};
    QHBoxLayout* inspector_header_{};
    QBoxLayout* status_layout_{};
    QVBoxLayout* workspace_layout_{};
    QLabel* contrast_status_{};
    Appearance appearance_{Appearance::graphite};
    std::optional<bool> compact_;
    CanFrameTableModel* model_{};
    QTimer* timer_{};
    DbcProfilePanel* dbc_{};
    SignalInspector* inspector_{};
    SignalPlotPanel* plot_{};
    QSplitter* plot_split_{};
    int expanded_plot_height_{};
    QTabWidget* traffic_tabs_{};
    FilterPanel* filters_{};
    StatisticsPanel* statistics_{};
    QTimer* analysis_timer_{};
    QAction* export_all_action_{};
    QAction* export_filtered_action_{};
    QWidget* export_panel_{};
    QLabel* export_status_{};
    QProgressBar* export_progress_{};
    QPushButton* cancel_export_{};
    QTimer* export_timer_{};
    static QString exportResultText(const io::ExportReport& result, const QString& file);
    void setExportStatus(std::function<QString()> text);
    std::function<QString()> export_text_;
    QString export_source_path_;
    QString export_source_;
    QString export_destination_;
};

} // namespace adw::desktop
