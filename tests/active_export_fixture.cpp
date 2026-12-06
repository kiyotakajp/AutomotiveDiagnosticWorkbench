#include "active_export_fixture.hpp"

#include "export_file.hpp"
#include "synthetic_can_log.hpp"

#include <adw/io/candump_importer.hpp>

#include <condition_variable>
#include <fstream>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace adw::test {

struct ExportGate::State {
    State(const std::filesystem::path& path, ExportStage stage) : path(path), stage(stage) {}

    void pause(io::ExportProgress progress, std::stop_token stop)
    {
        std::unique_lock lock(mutex);
        if (released || reached) {
            return;
        }
        reached.emplace(ExportObservation{progress, stop});
        changed.notify_all();
        if (!changed.wait_for(lock, std::chrono::seconds(20), [this] { return released; })) {
            reached.reset();
            throw std::runtime_error("Export gate timed out");
        }
    }

    const std::filesystem::path path;
    const ExportStage stage;
    std::mutex mutex;
    std::condition_variable changed;
    std::optional<ExportObservation> reached;
    bool released{};

    static std::mutex registry_mutex;
    static std::weak_ptr<State> armed;
};

std::mutex ExportGate::State::registry_mutex;
std::weak_ptr<ExportGate::State> ExportGate::State::armed;

ExportGate::ExportGate(const std::filesystem::path& destination, ExportStage stage)
    : state_(std::make_shared<State>(destination, stage))
{
    std::lock_guard lock(State::registry_mutex);
    if (!State::armed.expired()) {
        throw std::logic_error("An export gate is already armed");
    }
    State::armed = state_;
}

ExportGate::~ExportGate()
{
    release();
    std::lock_guard lock(State::registry_mutex);
    State::armed.reset();
}

std::optional<ExportObservation> ExportGate::observation() const
{
    std::lock_guard lock(state_->mutex);
    return state_->released ? std::nullopt : state_->reached;
}

bool ExportGate::wait(std::chrono::milliseconds timeout) const
{
    std::unique_lock lock(state_->mutex);
    return state_->changed.wait_for(lock, timeout, [this] { return state_->reached.has_value(); });
}

void ExportGate::release()
{
    std::lock_guard lock(state_->mutex);
    state_->released = true;
    state_->changed.notify_all();
}

bool write_export_fixture(const std::filesystem::path& path)
{
    std::ofstream output(path, std::ios::binary);
    write_synthetic_log(output, active_export_frames);
    output.close();
    return output.good();
}

std::size_t export_temporary_files(const std::filesystem::path& directory)
{
    std::size_t count{};
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        count += entry.path().extension() == ".tmp";
    }
    return count;
}

std::string check_export_fixture(const std::filesystem::path& path, SyntheticRows rows)
{
    const unsigned stride = rows == SyntheticRows::all ? 1 : 2;
    unsigned source_index{};
    std::uint64_t position{};
    std::string failure;
    const auto report = io::import_candump(path, {
        .on_frames = [&](const io::FrameBatch& batch) {
            for (const auto& parsed : batch) {
                ++position;
                if (source_index >= active_export_frames || parsed.line_number != position) {
                    failure = "Extra row or unexpected physical line " + std::to_string(position);
                    return false;
                }
                const bool extended = source_index % 2 != 0;
                const auto& frame = parsed.frame;
                std::uint64_t payload{};
                for (const auto byte : frame.payload) {
                    payload = (payload << 8) | byte;
                }
                if (frame.timestamp.count() != timestamp_base + source_index * timestamp_step
                    || frame.interface_name != (extended ? "can1" : "can0")
                    || frame.id != id_at(source_index)
                    || frame.id_format != (extended ? core::CanIdFormat::extended : core::CanIdFormat::standard)
                    || frame.payload_size != 8 || payload != payload_at(source_index)) {
                    failure = "Frame mismatch at exported row " + std::to_string(position)
                        + ", expected source row " + std::to_string(source_index + 1);
                    return false;
                }
                source_index += stride;
            }
            return true;
        },
    });
    if (!failure.empty()) {
        return failure;
    }
    if (report.status != io::ImportStatus::completed || report.progress.malformed != 0
        || report.progress.unsupported != 0 || position != active_export_frames / stride
        || report.progress.accepted != position || report.progress.lines != position) {
        return "Unexpected reimport status or frame count (" + std::to_string(position) + ")";
    }
    return {};
}

} // namespace adw::test

namespace adw::io {
namespace {

// Both the regular and gated paths use the original exporter and the native file.
class ObservedFile final : public detail::ExportFile {
public:
    ObservedFile(detail::ExportFile& file, std::function<void(test::ExportStage)> at_stage)
        : file_(file), at_stage_(std::move(at_stage)) {}

    std::error_code create(const std::filesystem::path& path) override { return file_.create(path); }
    std::error_code write(std::string_view bytes) override { return file_.write(bytes); }
    std::error_code close() noexcept override { return file_.close(); }
    std::error_code cleanup() noexcept override { return file_.cleanup(); }

    std::error_code flush() override
    {
        auto error = file_.flush();
        if (!error) {
            at_stage_(test::ExportStage::flushed);
        }
        return error;
    }

    std::error_code publish(const std::filesystem::path& path) override
    {
        auto error = file_.publish(path);
        if (!error) {
            at_stage_(test::ExportStage::published);
        }
        return error;
    }

private:
    detail::ExportFile& file_;
    std::function<void(test::ExportStage)> at_stage_;
};

} // namespace

// Linked only into the lifecycle test executables in place of the production entry point.
ExportReport export_candump(const std::filesystem::path& destination, const core::FrameSequence& frames,
    const ExportControl& control)
{
    using Stage = test::ExportStage;
    using State = test::ExportGate::State;
    std::shared_ptr<State> gate;
    {
        std::lock_guard lock(State::registry_mutex);
        gate = State::armed.lock();
    }
    auto native_file = detail::make_export_file();
    if (!gate || gate->path != destination) {
        return detail::export_with_file(*native_file, destination, frames, control);
    }
    ExportProgress written;
    const auto at_stage = [&](Stage stage) {
        if (stage == gate->stage) {
            gate->pause(written, control.stop);
        }
    };
    ObservedFile file(*native_file, at_stage);
    return detail::export_with_file(file, destination, frames, {control.stop, [&](ExportProgress progress) {
        written = progress;
        if (control.progress) {
            control.progress(progress);
        }
        if (progress.frames > 0 && progress.frames < frames.size && !control.stop.stop_requested()) {
            at_stage(Stage::partial_write);
        }
    }});
}

} // namespace adw::io
