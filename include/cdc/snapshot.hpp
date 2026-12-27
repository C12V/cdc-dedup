#ifndef CDC_SNAPSHOT_HPP
#define CDC_SNAPSHOT_HPP

#include "cdc/fastcdc.hpp"
#include "cdc/store.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cdc {

struct ChunkRef {
    std::string hash;
    std::uint64_t length = 0;
};

struct FileEntry {
    std::string rel_path;
    std::uint64_t size = 0;
    std::vector<ChunkRef> chunks;
};

struct Manifest {
    std::string id;
    std::uint64_t created_at = 0;
    std::string source_path;
    ChunkConfig config;
    std::vector<FileEntry> files;
};

struct SnapshotStats {
    std::size_t file_count = 0;
    std::uint64_t total_bytes = 0;
    std::size_t total_chunks = 0;
    std::size_t new_chunks = 0;
    std::size_t reused_chunks = 0;
    std::uint64_t new_bytes = 0;
    std::uint64_t reused_bytes = 0;

    double dedup_ratio() const;
};

struct SnapshotResult {
    Manifest manifest;
    SnapshotStats stats;
};

struct DiffEntry {
    std::string rel_path;
    std::uint64_t old_size = 0;
    std::uint64_t new_size = 0;
};

struct DiffResult {
    std::string from_id;
    std::string to_id;
    std::vector<DiffEntry> added;
    std::vector<DiffEntry> removed;
    std::vector<DiffEntry> modified;
    std::size_t unchanged_count = 0;
};

struct VerifyReport {
    std::size_t checked_snapshots = 0;
    std::size_t checked_chunks = 0;
    std::vector<std::string> missing_chunks;
    std::vector<std::string> corrupted_chunks;

    bool ok() const { return missing_chunks.empty() && corrupted_chunks.empty(); }
};

struct GcReport {
    std::size_t kept_chunks = 0;
    std::size_t removed_chunks = 0;
    std::uint64_t reclaimed_bytes = 0;
};

bool is_valid_snapshot_id(std::string_view id);
bool is_safe_relative_path(std::string_view path);

SnapshotResult create_snapshot(const ChunkStore& store,
                               const std::filesystem::path& source_dir,
                               std::string_view id_override = {});
Manifest load_snapshot(const ChunkStore& store, std::string_view id);
std::vector<std::string> list_snapshots(const ChunkStore& store);
bool delete_snapshot(const ChunkStore& store, std::string_view id);

void restore_snapshot(const ChunkStore& store, std::string_view id,
                      const std::filesystem::path& target_dir);
DiffResult diff_snapshots(const ChunkStore& store, std::string_view from_id,
                          std::string_view to_id);
VerifyReport verify_store(const ChunkStore& store);
GcReport run_gc(const ChunkStore& store);

}

#endif
