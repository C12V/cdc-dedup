#ifndef CDC_SHA256_HPP
#define CDC_SHA256_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace cdc {

using Digest = std::array<uint8_t, 32>;

class Sha256 {
public:
    Sha256();

    void update(std::span<const uint8_t> data);
    void update(const void* data, std::size_t size);
    Digest finalize();

private:
    void transform(const uint8_t block[64]);

    std::array<uint32_t, 8> state_;
    std::array<uint8_t, 64> buffer_{};
    uint64_t bit_count_ = 0;
    std::size_t buffer_len_ = 0;
    bool finalized_ = false;
};

Digest sha256(std::span<const uint8_t> data);
std::string sha256_hex(std::span<const uint8_t> data);
std::string to_hex(const Digest& digest);
bool is_valid_hex_digest(std::string_view value);

}

#endif
