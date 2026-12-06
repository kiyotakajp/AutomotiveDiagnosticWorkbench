#pragma once

#include <adw/io/candump_exporter.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <string>

namespace adw::test {

enum class ExportStage { partial_write, flushed, published };
enum class SyntheticRows { all, standard };

struct ExportObservation {
    io::ExportProgress written;
    std::stop_token stop;
};

// One scoped gate per test process. Its destructor releases a blocked writer.
class ExportGate {
public:
    ExportGate(const std::filesystem::path& destination, ExportStage stage);
    ~ExportGate();
    ExportGate(const ExportGate&) = delete;
    ExportGate& operator=(const ExportGate&) = delete;

    [[nodiscard]] std::optional<ExportObservation> observation() const;
    [[nodiscard]] bool wait(std::chrono::milliseconds timeout) const;
    void release();

private:
    struct State;
    std::shared_ptr<State> state_;

    friend io::ExportReport io::export_candump(const std::filesystem::path&, const core::FrameSequence&,
        const io::ExportControl&);
};

inline constexpr unsigned active_export_frames = 4096;

[[nodiscard]] bool write_export_fixture(const std::filesystem::path& path);
[[nodiscard]] std::size_t export_temporary_files(const std::filesystem::path& directory);
// Empty output means the reimport preserved all expected fields and their order.
[[nodiscard]] std::string check_export_fixture(const std::filesystem::path& path, SyntheticRows rows);

} // namespace adw::test
