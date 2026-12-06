#include "Base64.hpp"

namespace dm {
    std::string base64Encode(uint8_t const* data, size_t size) {
        static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve((size + 2) / 3 * 4);
        size_t i = 0;
        for (; i + 2 < size; i += 3) {
            uint32_t n = (uint32_t(data[i]) << 16) | (uint32_t(data[i + 1]) << 8) | data[i + 2];
            out += kTable[(n >> 18) & 63];
            out += kTable[(n >> 12) & 63];
            out += kTable[(n >> 6) & 63];
            out += kTable[n & 63];
        }
        if (i < size) {
            uint32_t n = uint32_t(data[i]) << 16;
            if (i + 1 < size) n |= uint32_t(data[i + 1]) << 8;
            out += kTable[(n >> 18) & 63];
            out += kTable[(n >> 12) & 63];
            out += i + 1 < size ? kTable[(n >> 6) & 63] : '=';
            out += '=';
        }
        return out;
    }
}
