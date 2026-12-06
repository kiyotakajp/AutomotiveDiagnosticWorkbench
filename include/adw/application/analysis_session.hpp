#pragma once

#include <adw/application/import_session.hpp>
#include <adw/core/traffic_analysis.hpp>

namespace adw::application {

using AnalysisId = std::uint64_t;

enum class AnalysisPhase { search, statistics };
enum class AnalysisStatus { completed, cancelled, resource_error, failed };

struct AnalysisResult {
    std::vector<core::FrameIndex> indices;
    std::shared_ptr<const core::TrafficStatistics> statistics;
    bool unfiltered{};
};

struct AnalysisOutcome {
    AnalysisId id{};
    AnalysisStatus status{};
    std::optional<AnalysisResult> result;
};

struct AnalysisUpdate {
    AnalysisId id{};
    AnalysisPhase phase{};
    std::size_t scanned{};
    std::size_t total{};
    std::optional<AnalysisOutcome> outcome;
};

// Use from one owner thread. One worker and one replaceable request bound the in-flight work.
class AnalysisSession {
public:
    AnalysisSession();
    ~AnalysisSession();
    AnalysisSession(const AnalysisSession&) = delete;
    AnalysisSession& operator=(const AnalysisSession&) = delete;

    [[nodiscard]] AnalysisId submit(std::shared_ptr<const CanLog> log, core::TrafficFilter filter);
    void cancel();
    [[nodiscard]] bool active() const noexcept { return worker_ || launch_failure_; }
    [[nodiscard]] AnalysisUpdate poll();

private:
    struct Request {
        AnalysisId id;
        std::shared_ptr<const CanLog> log;
        core::TrafficFilter filter;
    };
    struct Worker;

    void launch(Request request);

    AnalysisId current_{};
    std::optional<Request> pending_;
    std::optional<AnalysisOutcome> launch_failure_;
    std::weak_ptr<const CanLog> statistics_log_;
    std::shared_ptr<const core::TrafficStatistics> statistics_;
    std::unique_ptr<Worker> worker_;
};

} // namespace adw::application
