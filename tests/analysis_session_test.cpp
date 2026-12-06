#include <adw/application/analysis_session.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace {
using namespace adw;
using namespace std::chrono_literals;

#define CHECK(...) do { if (!(__VA_ARGS__)) { std::cerr << __LINE__ << ": " << #__VA_ARGS__ << '\n'; std::exit(1); } } while (false)

std::shared_ptr<const application::CanLog> read(const char* path)
{
    application::ImportSession importer;
    CHECK(importer.start(path));
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto result = importer.poll().outcome) {
            CHECK(result->report.status == io::ImportStatus::completed && result->log);
            return std::make_shared<const application::CanLog>(std::move(*result->log));
        }
        std::this_thread::sleep_for(1ms);
    }
    CHECK(false);
    return {};
}

std::optional<application::AnalysisOutcome> finish(application::AnalysisSession& session)
{
    std::optional<application::AnalysisOutcome> outcome;
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (session.active() && std::chrono::steady_clock::now() < deadline) {
        if (auto update = session.poll(); update.outcome) {
            CHECK(!outcome);
            outcome = std::move(update.outcome);
        }
        if (session.active()) {
            std::this_thread::sleep_for(1ms);
        }
    }
    CHECK(!session.active());
    return outcome;
}

} // namespace

int main()
{
    application::AnalysisSession session;
    auto original = read("traffic-analysis.candump");
    const auto first = session.submit(original, {.id = 0x123});
    const auto intermediate = session.submit(original, {.payload = {0xFF, 0xAA}});
    const auto latest = session.submit(original, {.format = core::CanIdFormat::extended});
    CHECK(first < intermediate && intermediate < latest);
    const auto selected = finish(session);
    CHECK(selected && selected->id == latest && selected->status == application::AnalysisStatus::completed);
    CHECK(selected->result && selected->result->indices == std::vector<core::FrameIndex>{1});
    CHECK(!selected->result->unfiltered && selected->result->statistics->frame_count == 5);

    const auto repeated = session.submit(original, {.payload = {0xAA, 0xBB}});
    const auto filtered = finish(session);
    CHECK(filtered && filtered->id == repeated && filtered->result);
    CHECK(filtered->result->statistics == selected->result->statistics);
    CHECK(filtered->result->indices == std::vector<core::FrameIndex>{0, 3});

    const auto stale = session.submit(original, {});
    const auto replacement = read("classical-synthetic.candump");
    const auto new_file = session.submit(replacement, {});
    CHECK(stale < new_file);
    std::weak_ptr<const application::CanLog> prior = original;
    original.reset();
    const auto outcome = finish(session);
    CHECK(prior.expired());
    CHECK(outcome && outcome->id == new_file && outcome->result && outcome->result->unfiltered);
    CHECK(outcome->result->indices.size() == replacement->size() && replacement->size() == 4);
    CHECK(outcome->result->statistics != filtered->result->statistics);
    CHECK(outcome->result->statistics->frame_count == 4);

    const auto cancelled = session.submit(replacement, {.id = 0x7FF});
    CHECK(cancelled > new_file && session.active());
    session.cancel();
    CHECK(!finish(session));
    const auto next = session.submit(replacement, {});
    CHECK(next > cancelled);
    const auto restarted = finish(session);
    CHECK(restarted && restarted->id == next && restarted->status == application::AnalysisStatus::completed);
}
