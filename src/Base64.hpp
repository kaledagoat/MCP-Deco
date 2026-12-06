#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace dm {
    std::string base64Encode(uint8_t const* data, size_t size);
    inline std::string base64Encode(std::vector<uint8_t> const& data) { return base64Encode(data.data(), data.size()); }
}
