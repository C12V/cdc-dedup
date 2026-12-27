#include "cdc/snapshot.hpp"

#include "cdc/sha256.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

namespace cdc {

namespace fs = std::filesystem;

namespace {

std::string escape_field(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (unsigned char c : input) {
        if (c == '\\') {
            out += "\\\\";
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c == ' ') {
            out += "\\s";
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::string unescape_field(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (input[i] != '\\') {
            out.push_back(input[i]);
            continue;
        }
        if (i + 1 >= input.size()) {
            throw std::runtime_error("truncated escape sequence in manifest");
        }
        char next = input[++i];
        if (next == '\\') {
            out.push_back('\\');
        } else if (next == 'n') {
            out.push_back('\n');
        } else if (next == 'r') {
            out.push_back('\r');
        } else if (next == 't') {
            out.push_back('\t');
        } else if (next == 's') {
            out.push_back(' ');
        } else {
            throw std::runtime_error("invalid escape sequence in manifest");
        }
    }
    return out;
}

std::string generate_snapshot_id() {
    auto now = std::chrono::system_clock::now();
    auto tt = std::chrono::system_clock::to_time_t(now);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  now.time_since_epoch()) %
              1000;
    std::tm utc{};
    gmtime_r(&tt, &utc);
    std::ostringstream oss;
    oss << "snap-" << std::put_time(&utc, "%Y%m%dT%H%M%S") << '-'
        << std::setw(3) << std::setfill('0') << ms.count();
    return oss.str();
}

bool is_inside_dir(const fs::path& candidate, const fs::path& dir) {
    std::error_code ec;
    auto c = fs::weakly_canonical(candidate, ec);
    if (ec) {
        return false;
    }
    auto d = fs::weakly_canonical(dir, ec);
    if (ec) {
        return false;
    }
    auto cit = c.begin();
    auto dit = d.begin();
    for (; dit != d.end(); ++dit, ++cit) {
        if (cit == c.end() || *cit != *dit) {
            return false;
        }
    }
    return true;
}

bool entries_equal(const FileEntry& a, const FileEntry& b) {
    if (a.size != b.size || a.chunks.size() != b.chunks.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.chunks.size(); ++i) {
        if (a.chunks[i].hash != b.chunks[i].hash ||
            a.chunks[i].length != b.chunks[i].length) {
            return false;
        }
    }
    return true;
}

void write_manifest(const fs::path& path, const Manifest& manifest) {
    std::ostringstream oss;
    oss << "v1\n"
        << "id " << manifest.id << '\n'
        << "created " << manifest.created_at << '\n'
        << "source " << escape_field(manifest.source_path) << '\n'
        << "min_chunk " << manifest.config.min_size << '\n'
        << "avg_chunk " << manifest.config.avg_size << '\n'
        << "max_chunk " << manifest.config.max_size << '\n';
    for (const auto& file : manifest.files) {
        oss << "file " << file.size << ' ' << file.chunks.size() << ' '
            << escape_field(file.rel_path) << '\n';
        for (const auto& chunk : file.chunks) {
            oss << "chunk " << chunk.hash << ' ' << chunk.length << '\n';
        }
    }

    fs::path tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw std::runtime_error("failed to write manifest: " + tmp.string());
        }
        std::string content = oss.str();
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out) {
            std::error_code ec;
            fs::remove(tmp, ec);
            throw std::runtime_error("failed to flush manifest: " + tmp.string());
        }
    }
    fs::rename(tmp, path);
}

}

double SnapshotStats::dedup_ratio() const {
    if (total_bytes == 0) {
        return 0.0;
    }
    return static_cast<double>(reused_bytes) / static_cast<double>(total_bytes);
}

bool is_valid_snapshot_id(std::string_view id) {
    if (id.empty() || id.size() > 128) {
        return false;
    }
    for (char c : id) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) {
            return false;
        }
    }
    if (id == "." || id == "..") {
        return false;
    }
    return true;
}

bool is_safe_relative_path(std::string_view path) {
    if (path.empty() || path.find('\0') != std::string_view::npos) {
        return false;
    }
    fs::path p(path);
    if (p.is_absolute() || p.has_root_name() || p.has_root_directory()) {
        return false;
    }
    for (const auto& part : p) {
        if (part == "..") {
            return false;
        }
    }
    return true;
}

SnapshotResult create_snapshot(const ChunkStore& store,
                               const fs::path& source_dir,
                               std::string_view id_override) {
    if (!fs::is_directory(source_dir)) {
        throw std::runtime_error("source directory not found: " +
                                 source_dir.string());
    }

    std::string id =
        id_override.empty() ? generate_snapshot_id() : std::string(id_override);
    if (!is_valid_snapshot_id(id)) {
        throw std::invalid_argument("invalid snapshot id: " + id);
    }

    fs::path manifest_path = store.snapshots_dir() / (id + ".manifest");
    if (fs::exists(manifest_path)) {
        throw std::runtime_error("snapshot already exists: " + id);
    }

    std::vector<fs::path> rel_paths;
    fs::path abs_source = fs::weakly_canonical(source_dir);
    for (const auto& entry : fs::recursive_directory_iterator(abs_source)) {
        if (is_inside_dir(entry.path(), store.root())) {
            continue;
        }
        if (entry.is_symlink() || !entry.is_regular_file()) {
            continue;
        }
        fs::path rel = fs::relative(entry.path(), abs_source);
        rel_paths.push_back(rel);
    }

    std::sort(rel_paths.begin(), rel_paths.end(),
              [](const fs::path& a, const fs::path& b) {
                  return a.generic_string() < b.generic_string();
              });

    Manifest manifest;
    manifest.id = id;
    manifest.created_at = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    manifest.source_path = abs_source.string();
    manifest.config = store.config();

    SnapshotStats stats;
    for (const auto& rel : rel_paths) {
        fs::path full = abs_source / rel;
        std::ifstream in(full, std::ios::binary);
        if (!in) {
            throw std::runtime_error("failed to open source file: " +
                                     full.string());
        }

        FileEntry file_entry;
        file_entry.rel_path = rel.generic_string();

        chunk_stream(in, store.config(), [&](std::span<const uint8_t> chunk) {
            PutResult pr = store.put(chunk);
            file_entry.chunks.push_back(ChunkRef{pr.hash, chunk.size()});
            file_entry.size += chunk.size();
            stats.total_bytes += chunk.size();
            ++stats.total_chunks;
            if (pr.created) {
                ++stats.new_chunks;
                stats.new_bytes += chunk.size();
            } else {
                ++stats.reused_chunks;
                stats.reused_bytes += chunk.size();
            }
        });

        ++stats.file_count;
        manifest.files.push_back(std::move(file_entry));
    }

    write_manifest(manifest_path, manifest);
    return SnapshotResult{std::move(manifest), stats};
}

Manifest load_snapshot(const ChunkStore& store, std::string_view id) {
    if (!is_valid_snapshot_id(id)) {
        throw std::invalid_argument("invalid snapshot id: " + std::string(id));
    }
    fs::path manifest_path = store.snapshots_dir() / (std::string(id) + ".manifest");
    if (!fs::is_regular_file(manifest_path)) {
        throw std::runtime_error("snapshot not found: " + std::string(id));
    }

    std::ifstream in(manifest_path);
    if (!in) {
        throw std::runtime_error("failed to open manifest: " +
                                 manifest_path.string());
    }

    std::string header;
    if (!std::getline(in, header) || header != "v1") {
        throw std::runtime_error("unsupported manifest format");
    }

    Manifest manifest;
    std::string line;
    FileEntry* current_file = nullptr;
    std::size_t expected_chunks = 0;

    while (std::getline(in, line)) {
        if (line.empty()) {
            continue;
        }
        std::istringstream iss(line);
        std::string tag;
        iss >> tag;

        if (tag == "id") {
            iss >> manifest.id;
        } else if (tag == "created") {
            iss >> manifest.created_at;
        } else if (tag == "source") {
            std::string raw;
            iss >> raw;
            manifest.source_path = unescape_field(raw);
        } else if (tag == "min_chunk") {
            iss >> manifest.config.min_size;
        } else if (tag == "avg_chunk") {
            iss >> manifest.config.avg_size;
        } else if (tag == "max_chunk") {
            iss >> manifest.config.max_size;
        } else if (tag == "file") {
            if (current_file != nullptr &&
                current_file->chunks.size() != expected_chunks) {
                throw std::runtime_error("chunk count mismatch in manifest");
            }
            FileEntry entry;
            std::string raw_path;
            if (!(iss >> entry.size >> expected_chunks >> raw_path)) {
                throw std::runtime_error("malformed file entry in manifest");
            }
            entry.rel_path = unescape_field(raw_path);
            if (!is_safe_relative_path(entry.rel_path)) {
                throw std::runtime_error("unsafe relative path in manifest: " +
                                         entry.rel_path);
            }
            manifest.files.push_back(std::move(entry));
            current_file = &manifest.files.back();
        } else if (tag == "chunk") {
            if (current_file == nullptr) {
                throw std::runtime_error("chunk entry before file entry");
            }
            ChunkRef ref;
            if (!(iss >> ref.hash >> ref.length) ||
                !is_valid_hex_digest(ref.hash)) {
                throw std::runtime_error("malformed chunk entry in manifest");
            }
            current_file->chunks.push_back(std::move(ref));
        } else {
            throw std::runtime_error("unknown tag in manifest: " + tag);
        }
    }

    if (current_file != nullptr &&
        current_file->chunks.size() != expected_chunks) {
        throw std::runtime_error("chunk count mismatch at end of manifest");
    }
    return manifest;
}

std::vector<std::string> list_snapshots(const ChunkStore& store) {
    std::vector<std::string> ids;
    if (!fs::is_directory(store.snapshots_dir())) {
        return ids;
    }
    for (const auto& entry : fs::directory_iterator(store.snapshots_dir())) {
        if (!entry.is_regular_file()) {
            continue;
        }
        if (entry.path().extension() == ".manifest") {
            ids.push_back(entry.path().stem().string());
        }
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

bool delete_snapshot(const ChunkStore& store, std::string_view id) {
    if (!is_valid_snapshot_id(id)) {
        throw std::invalid_argument("invalid snapshot id: " + std::string(id));
    }
    fs::path manifest_path = store.snapshots_dir() / (std::string(id) + ".manifest");
    std::error_code ec;
    return fs::remove(manifest_path, ec);
}

void restore_snapshot(const ChunkStore& store, std::string_view id,
                      const fs::path& target_dir) {
    Manifest manifest = load_snapshot(store, id);
    fs::create_directories(target_dir);

    for (const auto& file : manifest.files) {
        if (!is_safe_relative_path(file.rel_path)) {
            throw std::runtime_error("unsafe path in manifest: " + file.rel_path);
        }
        fs::path dest = target_dir / file.rel_path;
        fs::create_directories(dest.parent_path());

        std::ofstream out(dest, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw std::runtime_error("failed to create restored file: " +
                                     dest.string());
        }

        std::uint64_t written = 0;
        for (const auto& ref : file.chunks) {
            std::vector<uint8_t> data = store.get(ref.hash);
            if (data.size() != ref.length || sha256_hex(data) != ref.hash) {
                throw std::runtime_error("corrupted chunk during restore: " +
                                         ref.hash);
            }
            if (!data.empty()) {
                out.write(reinterpret_cast<const char*>(data.data()),
                          static_cast<std::streamsize>(data.size()));
            }
            written += data.size();
        }
        out.flush();
        if (!out) {
            throw std::runtime_error("failed to flush restored file: " +
                                     dest.string());
        }
        if (written != file.size) {
            throw std::runtime_error("restored size mismatch for: " +
                                     file.rel_path);
        }
    }
}

DiffResult diff_snapshots(const ChunkStore& store, std::string_view from_id,
                          std::string_view to_id) {
    Manifest a = load_snapshot(store, from_id);
    Manifest b = load_snapshot(store, to_id);

    DiffResult diff;
    diff.from_id = a.id;
    diff.to_id = b.id;

    std::size_t i = 0;
    std::size_t j = 0;
    while (i < a.files.size() && j < b.files.size()) {
        const auto& fa = a.files[i];
        const auto& fb = b.files[j];
        if (fa.rel_path < fb.rel_path) {
            diff.removed.push_back(DiffEntry{fa.rel_path, fa.size, 0});
            ++i;
        } else if (fa.rel_path > fb.rel_path) {
            diff.added.push_back(DiffEntry{fb.rel_path, 0, fb.size});
            ++j;
        } else {
            if (entries_equal(fa, fb)) {
                ++diff.unchanged_count;
            } else {
                diff.modified.push_back(DiffEntry{fa.rel_path, fa.size, fb.size});
            }
            ++i;
            ++j;
        }
    }
    while (i < a.files.size()) {
        diff.removed.push_back(
            DiffEntry{a.files[i].rel_path, a.files[i].size, 0});
        ++i;
    }
    while (j < b.files.size()) {
        diff.added.push_back(DiffEntry{b.files[j].rel_path, 0, b.files[j].size});
        ++j;
    }
    return diff;
}

VerifyReport verify_store(const ChunkStore& store) {
    VerifyReport report;
    std::unordered_set<std::string> checked;

    for (const auto& id : list_snapshots(store)) {
        ++report.checked_snapshots;
        Manifest m = load_snapshot(store, id);
        for (const auto& file : m.files) {
            for (const auto& ref : file.chunks) {
                if (!checked.insert(ref.hash).second) {
                    continue;
                }
                ++report.checked_chunks;
                if (!store.has(ref.hash)) {
                    report.missing_chunks.push_back(ref.hash);
                    continue;
                }
                std::vector<uint8_t> data = store.get(ref.hash);
                if (data.size() != ref.length || sha256_hex(data) != ref.hash) {
                    report.corrupted_chunks.push_back(ref.hash);
                }
            }
        }
    }

    for (const auto& hash : store.list_chunks()) {
        if (!checked.insert(hash).second) {
            continue;
        }
        ++report.checked_chunks;
        if (!store.verify_chunk(hash)) {
            report.corrupted_chunks.push_back(hash);
        }
    }

    return report;
}

GcReport run_gc(const ChunkStore& store) {
    std::unordered_set<std::string> live;
    for (const auto& id : list_snapshots(store)) {
        Manifest m = load_snapshot(store, id);
        for (const auto& file : m.files) {
            for (const auto& ref : file.chunks) {
                live.insert(ref.hash);
            }
        }
    }

    GcReport report;
    for (const auto& hash : store.list_chunks()) {
        if (live.contains(hash)) {
            ++report.kept_chunks;
            continue;
        }
        std::error_code ec;
        auto sz = fs::file_size(store.chunk_path(hash), ec);
        if (store.remove_chunk(hash)) {
            ++report.removed_chunks;
            if (!ec) {
                report.reclaimed_bytes += sz;
            }
        }
    }
    return report;
}

}
