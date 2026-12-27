#include "cdc/fastcdc.hpp"
#include "cdc/snapshot.hpp"
#include "cdc/store.hpp"

#include <exception>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>

namespace {

void print_usage() {
    std::cerr << "usage:\n"
              << "  cdc-dedup init <repo> [--min N] [--avg N] [--max N]\n"
              << "  cdc-dedup snapshot <repo> <source_dir> [--id NAME]\n"
              << "  cdc-dedup restore <repo> <snapshot_id> <dest_dir>\n"
              << "  cdc-dedup diff <repo> <snap_a> <snap_b>\n"
              << "  cdc-dedup verify <repo>\n"
              << "  cdc-dedup gc <repo>\n";
}

std::size_t parse_size(std::string_view arg, std::string_view flag) {
    std::size_t pos = 0;
    std::string s(arg);
    unsigned long long value = std::stoull(s, &pos);
    if (pos != s.size()) {
        throw std::invalid_argument("invalid integer for " + std::string(flag));
    }
    return static_cast<std::size_t>(value);
}

int cmd_init(int argc, char* argv[]) {
    if (argc < 3) {
        print_usage();
        return 2;
    }
    std::string repo = argv[2];
    cdc::ChunkConfig cfg;
    for (int i = 3; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--min" && i + 1 < argc) {
            cfg.min_size = parse_size(argv[++i], "--min");
        } else if (arg == "--avg" && i + 1 < argc) {
            cfg.avg_size = parse_size(argv[++i], "--avg");
        } else if (arg == "--max" && i + 1 < argc) {
            cfg.max_size = parse_size(argv[++i], "--max");
        } else {
            std::cerr << "unknown or incomplete option: " << arg << '\n';
            return 2;
        }
    }
    cdc::ChunkStore::init(repo, cfg);
    std::cout << "initialized " << repo << " (min=" << cfg.min_size
              << " avg=" << cfg.avg_size << " max=" << cfg.max_size << ")\n";
    return 0;
}

int cmd_snapshot(int argc, char* argv[]) {
    if (argc < 4) {
        print_usage();
        return 2;
    }
    std::string repo = argv[2];
    std::string source = argv[3];
    std::string id;
    for (int i = 4; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--id" && i + 1 < argc) {
            id = argv[++i];
        } else {
            std::cerr << "unknown or incomplete option: " << arg << '\n';
            return 2;
        }
    }
    auto store = cdc::ChunkStore::open(repo);
    auto result = cdc::create_snapshot(store, source, id);
    const auto& s = result.stats;
    std::cout << "snapshot " << result.manifest.id << '\n'
              << "  files: " << s.file_count << '\n'
              << "  bytes: " << s.total_bytes << '\n'
              << "  chunks: " << s.total_chunks << " (new=" << s.new_chunks
              << ", reused=" << s.reused_chunks << ")\n"
              << "  dedup: " << std::fixed << std::setprecision(1)
              << (s.dedup_ratio() * 100.0) << "%\n";
    return 0;
}

int cmd_restore(int argc, char* argv[]) {
    if (argc != 5) {
        print_usage();
        return 2;
    }
    auto store = cdc::ChunkStore::open(argv[2]);
    cdc::restore_snapshot(store, argv[3], argv[4]);
    std::cout << "restored " << argv[3] << " -> " << argv[4] << '\n';
    return 0;
}

int cmd_diff(int argc, char* argv[]) {
    if (argc != 5) {
        print_usage();
        return 2;
    }
    auto store = cdc::ChunkStore::open(argv[2]);
    auto d = cdc::diff_snapshots(store, argv[3], argv[4]);
    for (const auto& e : d.added) {
        std::cout << "+ " << e.rel_path << " (" << e.new_size << " B)\n";
    }
    for (const auto& e : d.removed) {
        std::cout << "- " << e.rel_path << " (" << e.old_size << " B)\n";
    }
    for (const auto& e : d.modified) {
        std::cout << "~ " << e.rel_path << " (" << e.old_size << " B -> "
                  << e.new_size << " B)\n";
    }
    std::cout << "summary: " << d.added.size() << " added, "
              << d.removed.size() << " removed, " << d.modified.size()
              << " modified, " << d.unchanged_count << " unchanged\n";
    return 0;
}

int cmd_verify(int argc, char* argv[]) {
    if (argc != 3) {
        print_usage();
        return 2;
    }
    auto store = cdc::ChunkStore::open(argv[2]);
    auto report = cdc::verify_store(store);
    std::cout << "checked " << report.checked_snapshots << " snapshots, "
              << report.checked_chunks << " chunks\n";
    for (const auto& h : report.missing_chunks) {
        std::cerr << "missing chunk: " << h << '\n';
    }
    for (const auto& h : report.corrupted_chunks) {
        std::cerr << "corrupted chunk: " << h << '\n';
    }
    return report.ok() ? 0 : 1;
}

int cmd_gc(int argc, char* argv[]) {
    if (argc != 3) {
        print_usage();
        return 2;
    }
    auto store = cdc::ChunkStore::open(argv[2]);
    auto report = cdc::run_gc(store);
    std::cout << "kept " << report.kept_chunks << " chunks, removed "
              << report.removed_chunks << " orphan chunks ("
              << report.reclaimed_bytes << " B reclaimed)\n";
    return 0;
}

}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        print_usage();
        return 2;
    }
    std::string_view cmd = argv[1];
    try {
        if (cmd == "init") {
            return cmd_init(argc, argv);
        }
        if (cmd == "snapshot") {
            return cmd_snapshot(argc, argv);
        }
        if (cmd == "restore") {
            return cmd_restore(argc, argv);
        }
        if (cmd == "diff") {
            return cmd_diff(argc, argv);
        }
        if (cmd == "verify") {
            return cmd_verify(argc, argv);
        }
        if (cmd == "gc") {
            return cmd_gc(argc, argv);
        }
        std::cerr << "unknown command: " << cmd << '\n';
        print_usage();
        return 2;
    } catch (const std::exception& ex) {
        std::cerr << "error: " << ex.what() << '\n';
        return 1;
    }
}
