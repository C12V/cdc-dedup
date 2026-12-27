#ifndef CDC_FASTCDC_HPP
#define CDC_FASTCDC_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <istream>
#include <span>
#include <vector>

namespace cdc {

struct ChunkConfig {
    std::size_t min_size = 2048;
    std::size_t avg_size = 8192;
    std::size_t max_size = 32768;

    void validate() const;
};

struct ChunkSlice {
    std::size_t offset = 0;
    std::size_t length = 0;
};

std::size_t find_boundary(std::span<const uint8_t> data, const ChunkConfig& cfg);
std::vector<ChunkSlice> chunk_buffer(std::span<const uint8_t> data,
                                     const ChunkConfig& cfg = {});

using ChunkCallback = std::function<void(std::span<const uint8_t>)>;
void chunk_stream(std::istream& in, const ChunkConfig& cfg,
                  const ChunkCallback& on_chunk);

}

#endif
