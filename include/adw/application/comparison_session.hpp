#pragma once

#include <adw/application/import_session.hpp>
#include <adw/core/traffic_analysis.hpp>

#include <functional>

namespace adw::application {

struct ComparisonSource {
    std::filesystem::path path;
    std::shared_ptr<const CanLog> log;
};

struct ComparisonSnapshot {
    ComparisonSource a, b;
    core::TrafficComparison traffic;
};

enum class ComparisonStatus { completed, import_error, cancelled, failed };

struct ComparisonOutcome {
    ComparisonStatus status{ComparisonStatus::failed};
    io::ImportReport import;
    std::shared_ptr<const ComparisonSnapshot> snapshot;
};

enum class ComparisonPhase { waiting, importing, comparing };

struct ComparisonUpdate {
    ComparisonPhase phase{ComparisonPhase::waiting};
    std::size_t scanned{};
    std::optional<ComparisonOutcome> outcome;
};

// Owner-thread API. One active worker and at most one replaceable pending request.
class ComparisonSession {
public:
    using Comparator = std::function<std::optional<core::TrafficComparison>(
        const core::FrameSequence&, const core::FrameSequence&, const core::ScanControl&)>;
    explicit ComparisonSession(Comparator comparator = core::compare_traffic);
    ~ComparisonSession();
    ComparisonSession(const ComparisonSession&) = delete;
    ComparisonSession& operator=(const ComparisonSession&) = delete;

    void submit(ComparisonSource a, std::filesystem::path path_b, io::ImportLimits limits = {});
    void cancel();
    [[nodiscard]] bool active() const { return worker_ || ready_; }
    [[nodiscard]] ComparisonUpdate poll();

private:
    struct Request {
        ComparisonSource a;
        std::filesystem::path path_b;
        io::ImportLimits limits;
    };
    struct Job;
    void launch(Request request);

    Comparator comparator_;
    std::shared_ptr<Job> worker_;
    std::optional<Request> pending_;
    std::optional<ComparisonOutcome> ready_;
    std::uint64_t generation_{};
};

} // namespace adw::application
