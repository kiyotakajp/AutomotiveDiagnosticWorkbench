#pragma once

#include <cstdint>
#include <cstdio>
#include <ostream>

namespace adw::test {

// This fixture has no vehicle data. Every timestamp is distinct and encodes its position.
inline constexpr unsigned timestamp_step = 997;
inline constexpr std::int64_t timestamp_base = 1'700'000'000'000'000'000;

inline unsigned id_at(unsigned row) { return row % 2 ? row : row % 2048; }
inline std::uint64_t payload_at(unsigned row) { return 0x9E3779B97F4A7C15ULL ^ (row * 0x100000001B3ULL); }

inline void write_synthetic_log(std::ostream& output, unsigned count)
{
    for (unsigned row = 0; row < count; ++row) {
        const bool extended = row % 2 != 0;
        char line[80];
        const auto length = std::snprintf(line, sizeof(line), "(1700000000.%09u) %s %0*X#%016llX\n",
            row * timestamp_step, extended ? "can1" : "can0", extended ? 8 : 3, id_at(row),
            static_cast<unsigned long long>(payload_at(row)));
        output.write(line, length);
    }
}

} // namespace adw::test
