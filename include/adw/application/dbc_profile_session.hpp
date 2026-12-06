#pragma once

#include <adw/io/dbc_parser.hpp>

#include <memory>

namespace adw::application {

struct HashedDbc {
    io::LoadedDbc loaded;
    std::string sha256;
};

struct DbcProfileSnapshot {
    std::filesystem::path source;
    HashedDbc data;
};

using DbcProfilePtr = std::shared_ptr<const DbcProfileSnapshot>;
using DbcProfileId = std::uint64_t;

enum class DbcSessionError { start_failed, worker_failed };

struct DbcProfileOutcome {
    DbcProfileId id;
    std::variant<DbcProfilePtr, io::DbcLoadIssue, DbcSessionError> result;
};

// One owner thread, one worker and at most the latest pending request.
class DbcProfileSession {
public:
    using Loader = std::function<std::variant<HashedDbc, io::DbcLoadIssue>(
        const std::filesystem::path&, std::stop_token)>;

    explicit DbcProfileSession(Loader loader);
    ~DbcProfileSession();
    DbcProfileSession(const DbcProfileSession&) = delete;
    DbcProfileSession& operator=(const DbcProfileSession&) = delete;

    [[nodiscard]] DbcProfileId submit(std::filesystem::path source);
    void cancel();
    [[nodiscard]] bool active() const noexcept { return worker_ || launch_failure_; }
    [[nodiscard]] std::optional<DbcProfileOutcome> poll();

private:
    struct Request {
        DbcProfileId id;
        std::filesystem::path source;
    };
    struct Worker;
    void launch(Request request);

    Loader loader_;
    DbcProfileId current_{};
    std::optional<Request> pending_;
    std::optional<DbcProfileOutcome> launch_failure_;
    std::unique_ptr<Worker> worker_;
};

} // namespace adw::application
