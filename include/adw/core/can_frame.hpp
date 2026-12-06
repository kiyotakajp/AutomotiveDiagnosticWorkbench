#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

namespace adw::core {

enum class CanIdFormat { standard, extended };

using CanTimestamp = std::chrono::duration<std::int64_t, std::nano>;
inline constexpr std::size_t classical_can_max_payload = 8;

struct CanFrame {
    CanTimestamp timestamp{};
    std::string interface_name;
    std::uint32_t id{};
    CanIdFormat id_format{CanIdFormat::standard};
    std::array<std::uint8_t, classical_can_max_payload> payload{};
    std::size_t payload_size{}; // Only the first payload_size bytes contain frame data.
};

} // namespace adw::core
