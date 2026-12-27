#include "cdc/store.hpp"

#include "cdc/sha256.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unistd.h>

namespace cdc {

namespace fs = std::filesystem;

namespace {

void write_file_atomic(const fs::path& target, std::span<const uint8_t> data) {
    fs::create_directories(target.parent_path());
    fs::path tmp = target;
    tmp += ".tmp." + std::to_string(static_cast<unsigned long>(::getpid()));

    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw std::runtime_error("failed to open temp file: " + tmp.string());
        }
        if (!data.empty()) {
            out.write(reinterpret_cast<const char*>(data.data()),
                      static_cast<std::streamsize>(data.size()));
        }
        out.flush();
        if (!out) {
            std::error_code ec;
            fs::remove(tmp, ec);
            throw std::runtime_error("failed to write temp file: " + tmp.string());
        }
    }

    std::error_code ec;
    fs::rename(tmp, target, ec);
    if (ec) {
        fs::remove(tmp);
        throw std::runtime_error("failed to rename chunk file: " + ec.message());
    }
}

ChunkConfig read_config(const fs::path& config_path) {
    std::ifstream in(config_path);
    if (!in) {
        throw std::runtime_error("missing repository config: " + config_path.string());
    }

    ChunkConfig cfg;
    std::string key;
    std::string val;
    while (in >> key >> val) {
        if (key == "min_chunk") {
            cfg.min_size = std::stoull(val);
        } else if (key == "avg_chunk") {
            cfg.avg_size = std::stoull(val);
        } else if (key == "max_chunk") {
            cfg.max_size = std::stoull(val);
        }
    }
    cfg.validate();
    return cfg;
}

void write_config(const fs::path& config_path, const ChunkConfig& cfg) {
    std::ostringstream oss;
    oss << "version 1\n"
        << "min_chunk " << cfg.min_size << '\n'
        << "avg_chunk " << cfg.avg_size << '\n'
        << "max_chunk " << cfg.max_size << '\n';
    std::string text = oss.str();
    write_file_atomic(
        config_path,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()),
                                 text.size()));
}

}

ChunkStore::ChunkStore(fs::path root)
    : root_(std::move(root)),
      chunks_dir_(root_ / "chunks"),
      snapshots_dir_(root_ / "snapshots") {}

ChunkStore ChunkStore::init(const fs::path& root, const ChunkConfig& cfg) {
    cfg.validate();
    if (fs::exists(root / "config")) {
        throw std::runtime_error("repository already initialized: " + root.string());
    }
    fs::create_directories(root / "chunks");
    fs::create_directories(root / "snapshots");
    write_config(root / "config", cfg);

    ChunkStore store(root);
    store.config_ = cfg;
    return store;
}

ChunkStore ChunkStore::open(const fs::path& root) {
    if (!fs::is_directory(root)) {
        throw std::runtime_error("repository directory not found: " + root.string());
    }
    ChunkStore store(root);
    store.config_ = read_config(root / "config");
    if (!fs::is_directory(store.chunks_dir_) ||
        !fs::is_directory(store.snapshots_dir_)) {
        throw std::runtime_error("incomplete repository layout: " + root.string());
    }
    return store;
}

fs::path ChunkStore::chunk_path(std::string_view hash) const {
    if (!is_valid_hex_digest(hash)) {
        throw std::invalid_argument("invalid SHA-256 hex digest");
    }
    std::string h(hash);
    return chunks_dir_ / h.substr(0, 2) / h;
}

PutResult ChunkStore::put(std::span<const uint8_t> data) const {
    std::string hash = sha256_hex(data);
    fs::path path = chunk_path(hash);
    if (fs::exists(path)) {
        return PutResult{std::move(hash), false};
    }
    write_file_atomic(path, data);
    return PutResult{std::move(hash), true};
}

std::vector<uint8_t> ChunkStore::get(std::string_view hash) const {
    fs::path path = chunk_path(hash);
    if (!fs::is_regular_file(path)) {
        throw std::runtime_error("chunk not found: " + std::string(hash));
    }
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        throw std::runtime_error("failed to open chunk: " + std::string(hash));
    }
    std::streamsize size = in.tellg();
    if (size < 0) {
        throw std::runtime_error("failed to stat chunk: " + std::string(hash));
    }
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> data(static_cast<std::size_t>(size));
    if (size > 0 && !in.read(reinterpret_cast<char*>(data.data()), size)) {
        throw std::runtime_error("failed to read chunk: " + std::string(hash));
    }
    return data;
}

bool ChunkStore::has(std::string_view hash) const {
    return fs::is_regular_file(chunk_path(hash));
}

bool ChunkStore::verify_chunk(std::string_view hash) const {
    if (!is_valid_hex_digest(hash) || !has(hash)) {
        return false;
    }
    std::vector<uint8_t> data = get(hash);
    return sha256_hex(data) == hash;
}

bool ChunkStore::remove_chunk(std::string_view hash) const {
    fs::path path = chunk_path(hash);
    std::error_code ec;
    bool removed = fs::remove(path, ec);
    if (ec) {
        throw std::runtime_error("failed to remove chunk: " + ec.message());
    }
    if (removed) {
        fs::path shard = path.parent_path();
        if (fs::is_directory(shard) && fs::is_empty(shard)) {
            fs::remove(shard, ec);
        }
    }
    return removed;
}

std::vector<std::string> ChunkStore::list_chunks() const {
    std::vector<std::string> result;
    if (!fs::is_directory(chunks_dir_)) {
        return result;
    }
    for (const auto& entry : fs::recursive_directory_iterator(chunks_dir_)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        std::string name = entry.path().filename().string();
        if (is_valid_hex_digest(name)) {
            result.push_back(std::move(name));
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

StoreStats ChunkStore::stats() const {
    StoreStats s;
    for (const auto& hash : list_chunks()) {
        std::error_code ec;
        auto sz = fs::file_size(chunk_path(hash), ec);
        if (!ec) {
            ++s.chunk_count;
            s.total_bytes += sz;
        }
    }
    return s;
}

}
