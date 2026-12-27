#ifndef CDC_STORE_HPP
#define CDC_STORE_HPP

#include "cdc/fastcdc.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cdc {

struct StoreStats {
    std::size_t chunk_count = 0;
    std::uint64_t total_bytes = 0;
};

struct PutResult {
    std::string hash;
    bool created = false;
};

class ChunkStore {
public:
    explicit ChunkStore(std::filesystem::path root);

    static ChunkStore init(const std::filesystem::path& root,
                           const ChunkConfig& cfg = {});
    static ChunkStore open(const std::filesystem::path& root);

    const std::filesystem::path& root() const { return root_; }
    const std::filesystem::path& snapshots_dir() const { return snapshots_dir_; }
    const std::filesystem::path& chunks_dir() const { return chunks_dir_; }
    const ChunkConfig& config() const { return config_; }

    PutResult put(std::span<const uint8_t> data) const;
    std::vector<uint8_t> get(std::string_view hash) const;
    bool has(std::string_view hash) const;
    bool verify_chunk(std::string_view hash) const;
    bool remove_chunk(std::string_view hash) const;
    std::vector<std::string> list_chunks() const;
    std::filesystem::path chunk_path(std::string_view hash) const;
    StoreStats stats() const;

private:
    std::filesystem::path root_;
    std::filesystem::path chunks_dir_;
    std::filesystem::path snapshots_dir_;
    ChunkConfig config_;
};

}

#endif
