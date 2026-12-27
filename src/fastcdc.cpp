#include "cdc/fastcdc.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <stdexcept>

namespace cdc {

namespace {

constexpr uint64_t splitmix64(uint64_t& state) {
    state += 0x9e3779b97f4a7c15ULL;
    uint64_t z = state;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

constexpr std::array<uint64_t, 256> build_gear_table() {
    std::array<uint64_t, 256> table{};
    uint64_t state = 0x5f3759df2a7c1b3eULL;
    for (std::size_t i = 0; i < 256; ++i) {
        table[i] = splitmix64(state);
    }
    return table;
}

constexpr std::array<uint64_t, 256> kGear = build_gear_table();

// Bits distributed across the upper word reduce correlation under fp << 1.
uint64_t build_mask(unsigned bits) {
    if (bits == 0) {
        return 0;
    }
    if (bits >= 64) {
        return ~uint64_t{0};
    }
    uint64_t mask = 0;
    for (unsigned i = 0; i < bits; ++i) {
        unsigned pos = 63U - ((i * 53U) / bits);
        if (pos < 64 && ((mask >> pos) & 1ULL) == 0) {
            mask |= (uint64_t{1} << pos);
        } else {
            for (unsigned p = 63; p > 0; --p) {
                if (((mask >> p) & 1ULL) == 0) {
                    mask |= (uint64_t{1} << p);
                    break;
                }
            }
        }
    }
    return mask;
}

unsigned avg_bits(std::size_t avg_size) {
    unsigned bits = std::bit_width(avg_size) - 1;
    return bits == 0 ? 1 : bits;
}

}

void ChunkConfig::validate() const {
    if (min_size == 0) {
        throw std::invalid_argument("min_size must be greater than zero");
    }
    if (min_size > avg_size) {
        throw std::invalid_argument("min_size must be <= avg_size");
    }
    if (avg_size > max_size) {
        throw std::invalid_argument("avg_size must be <= max_size");
    }
}

std::size_t find_boundary(std::span<const uint8_t> data, const ChunkConfig& cfg) {
    std::size_t len = data.size();
    if (len <= cfg.min_size) {
        return len;
    }

    std::size_t limit = std::min(len, cfg.max_size);
    std::size_t normal = std::min(limit, cfg.avg_size);

    unsigned k = avg_bits(cfg.avg_size);
    uint64_t mask_s = build_mask(k + 1);
    uint64_t mask_l = build_mask(k > 1 ? k - 1 : 1);

    uint64_t fp = 0;
    std::size_t i = cfg.min_size;

    // Warm up the Gear register with up to 64 bytes preceding min_size so the
    // boundary decision does not depend on earlier chunk starts.
    std::size_t warm_start = i > 64 ? i - 64 : 0;
    for (std::size_t w = warm_start; w < i; ++w) {
        fp = (fp << 1) + kGear[data[w]];
    }

    for (; i < normal; ++i) {
        fp = (fp << 1) + kGear[data[i]];
        if ((fp & mask_s) == 0) {
            return i + 1;
        }
    }

    for (; i < limit; ++i) {
        fp = (fp << 1) + kGear[data[i]];
        if ((fp & mask_l) == 0) {
            return i + 1;
        }
    }

    return limit;
}

std::vector<ChunkSlice> chunk_buffer(std::span<const uint8_t> data,
                                     const ChunkConfig& cfg) {
    cfg.validate();
    std::vector<ChunkSlice> slices;
    std::size_t offset = 0;
    while (offset < data.size()) {
        std::size_t len = find_boundary(data.subspan(offset), cfg);
        slices.push_back(ChunkSlice{offset, len});
        offset += len;
    }
    return slices;
}

void chunk_stream(std::istream& in, const ChunkConfig& cfg,
                  const ChunkCallback& on_chunk) {
    cfg.validate();
    const std::size_t buf_cap = cfg.max_size * 4;
    std::vector<uint8_t> buf(buf_cap);
    std::size_t head = 0;
    std::size_t tail = 0;
    bool eof = false;

    while (true) {
        if (!eof && (tail - head) < cfg.max_size) {
            if (head > 0) {
                std::size_t remaining = tail - head;
                std::move(buf.begin() + static_cast<std::ptrdiff_t>(head),
                          buf.begin() + static_cast<std::ptrdiff_t>(tail),
                          buf.begin());
                head = 0;
                tail = remaining;
            }
            std::size_t space = buf.size() - tail;
            in.read(reinterpret_cast<char*>(buf.data() + tail),
                    static_cast<std::streamsize>(space));
            std::streamsize got = in.gcount();
            if (got > 0) {
                tail += static_cast<std::size_t>(got);
            }
            if (in.eof() || got == 0) {
                eof = true;
            } else if (in.bad()) {
                throw std::runtime_error("I/O error while reading input stream");
            }
        }

        std::size_t avail = tail - head;
        if (avail == 0) {
            break;
        }
        if (!eof && avail < cfg.max_size) {
            continue;
        }

        std::span<const uint8_t> window(buf.data() + head, avail);
        std::size_t cut = find_boundary(window, cfg);
        on_chunk(window.first(cut));
        head += cut;
    }
}

}
