#pragma once

#include <adw/core/can_frame.hpp>

#include <array>
#include <compare>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace adw::core {

struct DbcFrameKey {
    CanIdFormat format{};
    std::uint32_t id{};
    auto operator<=>(const DbcFrameKey&) const = default;
};

enum class DbcByteOrder { intel, motorola };
using DbcRaw = std::variant<std::uint64_t, std::int64_t>;

struct DbcValueLabel {
    DbcRaw raw;
    std::string label;
    std::size_t line{};
};

struct DbcSignalDefinition {
    std::string name;
    std::string unit;
    std::uint16_t start_bit{};
    std::uint8_t bit_length{};
    DbcByteOrder byte_order{};
    bool is_signed{};
    double factor{1};
    double offset{};
    double minimum{};
    double maximum{};
    std::vector<DbcValueLabel> labels;
    std::size_t line{};
    bool multiplexed{};
    bool unsupported_value_type{};
};

struct DbcMessageDefinition {
    DbcFrameKey key;
    std::string name;
    std::uint8_t payload_size{};
    std::vector<DbcSignalDefinition> signals;
    std::size_t line{};
    bool extended_multiplexing{};
    bool unresolved_value_labels{};
};

enum class DbcDefinitionError {
    empty_profile, invalid_identifier, duplicate_message, invalid_payload_size,
    invalid_signal, duplicate_signal, invalid_scale, out_of_bounds, overlapping_signals,
    invalid_value_label, resource_error
};

struct DbcDefinitionIssue {
    DbcDefinitionError code{};
    std::size_t line{};
};

enum class DbcFrameStatus { decoded, unknown_id, unsupported_message, invalid_frame, short_payload,
                            length_mismatch, resource_error };
enum class DbcSignalStatus { decoded, value_label, unsupported, physical_overflow };

struct DecodedDbcSignal {
    // Resolves against the message definition in the same profile.
    std::size_t definition_index{};
    DbcSignalStatus status{};
    std::optional<DbcRaw> raw;
    std::optional<double> physical;
    std::optional<std::size_t> label_index;
};

struct DecodedDbcFrame {
    DbcFrameKey key;
    CanTimestamp timestamp;
    DbcFrameStatus status{};
    std::vector<DecodedDbcSignal> signals;
};

class DbcProfile {
public:
    [[nodiscard]] const DbcMessageDefinition* definition(DbcFrameKey key) const noexcept;
    [[nodiscard]] std::size_t message_count() const noexcept { return messages_.size(); }

private:
    using BitPositions = std::array<std::uint16_t, 64>;
    struct Message {
        DbcMessageDefinition definition;
        std::vector<BitPositions> bits;
        bool unsupported{};
    };

    explicit DbcProfile(std::vector<Message> messages) : messages_(std::move(messages)) {}
    [[nodiscard]] const Message* find(DbcFrameKey key) const noexcept;

    std::vector<Message> messages_;

    friend std::variant<DbcProfile, DbcDefinitionIssue> compile_profile(std::vector<DbcMessageDefinition>);
    friend DecodedDbcFrame decode_frame(const DbcProfile&, const CanFrame&);
};

using DbcCompileResult = std::variant<DbcProfile, DbcDefinitionIssue>;

[[nodiscard]] DbcCompileResult compile_profile(std::vector<DbcMessageDefinition> definitions);
[[nodiscard]] DecodedDbcFrame decode_frame(const DbcProfile& profile, const CanFrame& frame);

} // namespace adw::core
