#pragma once

#include <algorithm>
#include <string_view>

namespace adw::io::detail {

inline bool valid_interface(std::string_view name)
{
    return !name.empty() && name.size() <= 15 && name != "." && name != ".."
        && std::ranges::all_of(name, [](unsigned char byte) {
               return byte >= 0x21 && byte <= 0x7E && byte != '/' && byte != ':';
           });
}

} // namespace adw::io::detail
