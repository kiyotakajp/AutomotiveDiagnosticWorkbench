#include <adw/core/dbc_decoder.hpp>

#include <algorithm>
#include <bit>
#include <bitset>
#include <cmath>
#include <limits>
#include <new>
#include <unordered_set>

namespace adw::core {
namespace {

bool valid_key(DbcFrameKey key)
{
    switch (key.format) {
    case CanIdFormat::standard: return key.id <= 0x7ff;
    case CanIdFormat::extended: return key.id <= 0x1fffffff;
    }
    return false;
}

bool valid_payload_size(std::uint8_t size)
{
    constexpr std::array fd_sizes{12, 16, 20, 24, 32, 48, 64};
    return size <= classical_can_max_payload || std::ranges::find(fd_sizes, size) != fd_sizes.end();
}

std::int64_t sign_extend(std::uint64_t raw, unsigned width)
{
    const auto sign_bit = std::uint64_t{1} << (width - 1);
    if (width < 64 && (raw & sign_bit) != 0) {
        raw |= std::numeric_limits<std::uint64_t>::max() << width;
    }
    return std::bit_cast<std::int64_t>(raw);
}

bool normalize_label(DbcRaw& raw, const DbcSignalDefinition& signal)
{
    const unsigned width = signal.bit_length;
    if (signal.is_signed) {
        if (const auto* value = std::get_if<std::uint64_t>(&raw)) {
            if (*value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
                return false;
            }
            raw = static_cast<std::int64_t>(*value);
        }
        const auto value = std::get<std::int64_t>(raw);
        if (width == 64) {
            return true;
        }
        const auto half = std::int64_t{1} << (width - 1);
        return value >= -half && value < half;
    }
    if (const auto* value = std::get_if<std::int64_t>(&raw)) {
        if (*value < 0) {
            return false;
        }
        raw = static_cast<std::uint64_t>(*value);
    }
    return width == 64 || std::get<std::uint64_t>(raw) < (std::uint64_t{1} << width);
}

std::optional<DbcDefinitionIssue> validate_signal(DbcSignalDefinition& signal)
{
    using enum DbcDefinitionError;
    if (signal.name.empty() || signal.bit_length == 0 || signal.bit_length > 64
        || (signal.byte_order != DbcByteOrder::intel && signal.byte_order != DbcByteOrder::motorola)) {
        return DbcDefinitionIssue{invalid_signal, signal.line};
    }
    if (!std::isfinite(signal.factor) || !std::isfinite(signal.offset) || !std::isfinite(signal.minimum)
        || !std::isfinite(signal.maximum) || signal.minimum > signal.maximum) {
        return DbcDefinitionIssue{invalid_scale, signal.line};
    }
    for (auto& label : signal.labels) {
        if (!normalize_label(label.raw, signal)) {
            return DbcDefinitionIssue{invalid_value_label, label.line};
        }
    }
    std::ranges::sort(signal.labels, {}, &DbcValueLabel::raw);
    for (std::size_t i = 1; i < signal.labels.size(); ++i) {
        const auto& previous = signal.labels[i - 1];
        const auto& current = signal.labels[i];
        if (previous.raw == current.raw) {
            return DbcDefinitionIssue{invalid_value_label, std::max(previous.line, current.line)};
        }
    }
    return {};
}

std::optional<DbcDefinitionIssue> compile_bits(const DbcMessageDefinition& message,
    const DbcSignalDefinition& signal, std::bitset<512>& occupied, std::array<std::uint16_t, 64>& positions)
{
    auto bit = static_cast<unsigned>(signal.start_bit);
    const auto limit = static_cast<unsigned>(message.payload_size) * 8;
    const bool intel = signal.byte_order == DbcByteOrder::intel;
    for (unsigned i = 0; i < signal.bit_length; ++i) {
        if (bit >= limit) {
            return DbcDefinitionIssue{DbcDefinitionError::out_of_bounds, signal.line};
        }
        // Branch-dependent signals can share bits with definitions in another branch.
        if (!signal.multiplexed) {
            if (occupied.test(bit)) {
                return DbcDefinitionIssue{DbcDefinitionError::overlapping_signals, signal.line};
            }
            occupied.set(bit);
        }
        const auto significance = intel ? i : signal.bit_length - i - 1;
        positions[significance] = static_cast<std::uint16_t>(bit);
        // In Motorola order, the successor of bit 0 in a byte is bit 7 of the next byte.
        bit = intel ? bit + 1 : (bit % 8 == 0 ? bit + 15 : bit - 1);
    }
    return {};
}

DecodedDbcSignal decode_signal(const DbcSignalDefinition& signal,
    const std::array<std::uint16_t, 64>& positions, const CanFrame& frame, std::size_t index)
{
    using enum DbcSignalStatus;
    if (signal.unsupported_value_type) {
        return {.definition_index = index, .status = unsupported};
    }
    std::uint64_t bits{};
    for (unsigned i = 0; i < signal.bit_length; ++i) {
        const auto position = positions[i];
        const auto wire_bit = (frame.payload[position / 8] >> (position % 8)) & 1;
        bits |= static_cast<std::uint64_t>(wire_bit) << i;
    }
    const DbcRaw raw = signal.is_signed ? DbcRaw{sign_extend(bits, signal.bit_length)} : DbcRaw{bits};
    const auto label = std::ranges::lower_bound(signal.labels, raw, {}, &DbcValueLabel::raw);
    if (label != signal.labels.end() && label->raw == raw) {
        return {.definition_index = index, .status = value_label, .raw = raw,
                .label_index = static_cast<std::size_t>(label - signal.labels.begin())};
    }
    const auto number = std::visit([](auto value) { return static_cast<double>(value); }, raw);
    const auto physical = std::fma(number, signal.factor, signal.offset);
    if (!std::isfinite(physical)) {
        return {.definition_index = index, .status = physical_overflow, .raw = raw};
    }
    return {.definition_index = index, .status = decoded, .raw = raw, .physical = physical};
}

} // namespace

DbcCompileResult compile_profile(std::vector<DbcMessageDefinition> definitions)
{
    using enum DbcDefinitionError;
    if (definitions.empty()) {
        return DbcDefinitionIssue{empty_profile, 0};
    }
    try {
        std::vector<DbcProfile::Message> messages;
        messages.reserve(definitions.size());
        std::unordered_set<std::string> message_names;
        std::ranges::sort(definitions, [](const auto& a, const auto& b) {
            return a.key == b.key ? a.line < b.line : a.key < b.key;
        });
        for (auto& definition : definitions) {
            if (!valid_key(definition.key)) {
                return DbcDefinitionIssue{invalid_identifier, definition.line};
            }
            if (!valid_payload_size(definition.payload_size)) {
                return DbcDefinitionIssue{invalid_payload_size, definition.line};
            }
            if (definition.name.empty() || !message_names.insert(definition.name).second
                || (!messages.empty() && messages.back().definition.key == definition.key)) {
                return DbcDefinitionIssue{duplicate_message, definition.line};
            }

            DbcProfile::Message message{std::move(definition)};
            message.bits.resize(message.definition.signals.size());
            message.unsupported = message.definition.extended_multiplexing
                || message.definition.unresolved_value_labels
                || message.definition.payload_size > classical_can_max_payload;
            std::unordered_set<std::string> signal_names;
            std::bitset<512> occupied;
            for (std::size_t index = 0; index < message.definition.signals.size(); ++index) {
                auto& signal = message.definition.signals[index];
                if (const auto issue = validate_signal(signal)) {
                    return *issue;
                }
                if (!signal_names.insert(signal.name).second) {
                    return DbcDefinitionIssue{duplicate_signal, signal.line};
                }
                if (const auto issue = compile_bits(message.definition, signal, occupied, message.bits[index])) {
                    return *issue;
                }
                message.unsupported |= signal.multiplexed;
            }
            messages.push_back(std::move(message));
        }
        return DbcProfile(std::move(messages));
    } catch (const std::bad_alloc&) {
        return DbcDefinitionIssue{resource_error, 0};
    }
}

const DbcProfile::Message* DbcProfile::find(DbcFrameKey key) const noexcept
{
    const auto found = std::ranges::lower_bound(messages_, key, {},
        [](const Message& message) { return message.definition.key; });
    return found != messages_.end() && found->definition.key == key ? &*found : nullptr;
}

const DbcMessageDefinition* DbcProfile::definition(DbcFrameKey key) const noexcept
{
    const auto* message = find(key);
    return message ? &message->definition : nullptr;
}

DecodedDbcFrame decode_frame(const DbcProfile& profile, const CanFrame& frame)
{
    using enum DbcFrameStatus;
    const DbcFrameKey key{frame.id_format, frame.id};
    if (!valid_key(key) || frame.payload_size > frame.payload.size()) {
        return {key, frame.timestamp, invalid_frame};
    }
    const auto* message = profile.find(key);
    if (!message) {
        return {key, frame.timestamp, unknown_id};
    }
    if (message->unsupported) {
        return {key, frame.timestamp, unsupported_message};
    }
    if (frame.payload_size < message->definition.payload_size) {
        return {key, frame.timestamp, short_payload};
    }
    if (frame.payload_size != message->definition.payload_size) {
        return {key, frame.timestamp, length_mismatch};
    }
    try {
        DecodedDbcFrame result{key, frame.timestamp, decoded};
        const auto& definitions = message->definition.signals;
        result.signals.reserve(definitions.size());
        for (std::size_t index = 0; index < definitions.size(); ++index) {
            result.signals.push_back(decode_signal(definitions[index], message->bits[index], frame, index));
        }
        return result;
    } catch (const std::bad_alloc&) {
        return {key, frame.timestamp, resource_error};
    }
}

} // namespace adw::core
