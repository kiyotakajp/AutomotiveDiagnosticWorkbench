#pragma once

#include <adw/core/can_frame.hpp>

#include <QByteArray>
#include <QString>

#include <algorithm>

namespace adw::desktop {

inline QString display_can_id(std::uint32_t id, core::CanIdFormat format)
{
    return QString::number(id, 16).toUpper().rightJustified(
        format == core::CanIdFormat::extended ? 8 : 3, QLatin1Char('0'));
}

inline QString display_nanoseconds(std::uint64_t nanos, bool negative)
{
    constexpr std::uint64_t nanos_per_second = 1'000'000'000;
    return QStringLiteral("%1%2.%3").arg(negative ? QStringLiteral("-") : QString{})
        .arg(nanos / nanos_per_second).arg(nanos % nanos_per_second, 9, 10, QLatin1Char('0'));
}

inline QString display_timestamp(core::CanTimestamp timestamp)
{
    const auto signed_ns = timestamp.count();
    const auto bits = static_cast<std::uint64_t>(signed_ns);
    return display_nanoseconds(signed_ns < 0 ? std::uint64_t{0} - bits : bits, signed_ns < 0);
}

inline QString display_relative_timestamp(core::CanTimestamp timestamp, core::CanTimestamp origin)
{
    const auto target = static_cast<std::uint64_t>(timestamp.count());
    const auto start = static_cast<std::uint64_t>(origin.count());
    return timestamp < origin ? display_nanoseconds(start - target, true) : display_nanoseconds(target - start, false);
}

inline QString display_payload(const core::CanFrame& frame)
{
    const auto bytes = QByteArray::fromRawData(reinterpret_cast<const char*>(frame.payload.data()),
        static_cast<qsizetype>(std::min(frame.payload_size, frame.payload.size())));
    return QString::fromLatin1(bytes.toHex(' ').toUpper());
}

} // namespace adw::desktop
