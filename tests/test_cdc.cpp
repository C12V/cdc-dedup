#include "cdc/fastcdc.hpp"
#include "cdc/sha256.hpp"
#include "cdc/snapshot.hpp"
#include "cdc/store.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <random>
#include <sstream>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_passed = 0;
int g_failed = 0;

void require(bool cond, const std::string& msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

void run_test(const std::string& name, const std::function<void()>& fn) {
    try {
        fn();
        ++g_passed;
        std::cout << "[PASS] " << name << '\n';
    } catch (const std::exception& ex) {
        ++g_failed;
        std::cerr << "[FAIL] " << name << ": " << ex.what() << '\n';
    }
}

struct TempDir {
    fs::path path;

    explicit TempDir(const std::string& prefix) {
        std::random_device rd;
        std::mt19937_64 gen(rd());
        std::string name = prefix + "-" + std::to_string(gen());
        path = fs::temp_directory_path() / name;
        fs::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::span<const uint8_t> as_bytes(const std::string& s) {
    return {reinterpret_cast<const uint8_t*>(s.data()), s.size()};
}

std::vector<uint8_t> make_random_bytes(std::size_t size, uint64_t seed) {
    std::mt19937_64 gen(seed);
    std::vector<uint8_t> data(size);
    for (std::size_t i = 0; i < size; ++i) {
        data[i] = static_cast<uint8_t>(gen() & 0xffU);
    }
    return data;
}

void write_bytes(const fs::path& path, const std::vector<uint8_t>& data) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    require(static_cast<bool>(out), "cannot write " + path.string());
    if (!data.empty()) {
        out.write(reinterpret_cast<const char*>(data.data()),
                  static_cast<std::streamsize>(data.size()));
    }
}

std::vector<uint8_t> read_bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    require(static_cast<bool>(in), "cannot read " + path.string());
    auto sz = in.tellg();
    require(sz >= 0, "bad file size");
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> data(static_cast<std::size_t>(sz));
    if (sz > 0) {
        in.read(reinterpret_cast<char*>(data.data()), sz);
    }
    return data;
}

}

int main() {
    run_test("sha256_nist_empty", [] {
        std::string got = cdc::sha256_hex(as_bytes(""));
        require(got == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
                "unexpected digest: " + got);
    });

    run_test("sha256_nist_abc", [] {
        std::string got = cdc::sha256_hex(as_bytes("abc"));
        require(got == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
                "unexpected digest: " + got);
    });

    run_test("sha256_nist_multiblock", [] {
        std::string input = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        std::string got = cdc::sha256_hex(as_bytes(input));
        require(got == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
                "unexpected digest: " + got);
    });

    run_test("sha256_nist_million_a", [] {
        cdc::Sha256 ctx;
        std::string block(1000, 'a');
        for (int i = 0; i < 1000; ++i) {
            ctx.update(as_bytes(block));
        }
        std::string got = cdc::to_hex(ctx.finalize());
        require(got == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
                "unexpected digest: " + got);
    });

    run_test("sha256_streaming_matches_oneshot", [] {
        auto data = make_random_bytes(50000, 12345);
        std::string expected = cdc::sha256_hex(data);
        cdc::Sha256 ctx;
        std::size_t off = 0;
        std::size_t step = 1;
        while (off < data.size()) {
            std::size_t take = std::min(step, data.size() - off);
            ctx.update(std::span<const uint8_t>(data.data() + off, take));
            off += take;
            step = (step * 7) % 131 + 1;
        }
        require(cdc::to_hex(ctx.finalize()) == expected, "streaming mismatch");
    });

    run_test("fastcdc_empty_and_tiny", [] {
        cdc::ChunkConfig cfg;
        std::vector<uint8_t> empty;
        require(cdc::chunk_buffer(empty, cfg).empty(), "empty must produce 0 chunks");

        auto tiny = make_random_bytes(512, 7);
        auto slices = cdc::chunk_buffer(tiny, cfg);
        require(slices.size() == 1, "tiny must produce 1 chunk");
        require(slices[0].offset == 0 && slices[0].length == 512, "wrong tiny slice");
    });

    run_test("fastcdc_min_max_bounds", [] {
        cdc::ChunkConfig cfg;
        auto data = make_random_bytes(256 * 1024, 999);
        auto slices = cdc::chunk_buffer(data, cfg);
        require(slices.size() > 10, "expected multiple chunks");
        std::size_t cursor = 0;
        for (std::size_t i = 0; i < slices.size(); ++i) {
            require(slices[i].offset == cursor, "non-contiguous slice");
            require(slices[i].length <= cfg.max_size, "chunk exceeded max_size");
            if (i + 1 < slices.size()) {
                require(slices[i].length >= cfg.min_size, "chunk below min_size");
            }
            cursor += slices[i].length;
        }
        require(cursor == data.size(), "chunks did not cover full buffer");
    });

    run_test("fastcdc_stream_matches_buffer", [] {
        cdc::ChunkConfig cfg;
        auto data = make_random_bytes(180 * 1024, 4242);
        auto expected = cdc::chunk_buffer(data, cfg);

        std::string raw(reinterpret_cast<const char*>(data.data()), data.size());
        std::istringstream iss(raw, std::ios::binary);
        std::vector<std::size_t> actual;
        cdc::chunk_stream(iss, cfg, [&](std::span<const uint8_t> c) {
            actual.push_back(c.size());
        });

        require(actual.size() == expected.size(), "chunk count mismatch");
        for (std::size_t i = 0; i < actual.size(); ++i) {
            require(actual[i] == expected[i].length, "chunk length mismatch");
        }
    });

    run_test("fastcdc_prefix_insertion_reuse_gt_85_percent", [] {
        cdc::ChunkConfig cfg;
        auto base = make_random_bytes(512 * 1024, 2026);
        auto prefix = make_random_bytes(137, 77);
        std::vector<uint8_t> shifted;
        shifted.reserve(prefix.size() + base.size());
        shifted.insert(shifted.end(), prefix.begin(), prefix.end());
        shifted.insert(shifted.end(), base.begin(), base.end());

        auto base_slices = cdc::chunk_buffer(base, cfg);
        std::unordered_set<std::string> base_hashes;
        for (const auto& s : base_slices) {
            base_hashes.insert(cdc::sha256_hex(
                std::span<const uint8_t>(base.data() + s.offset, s.length)));
        }

        auto shifted_slices = cdc::chunk_buffer(shifted, cfg);
        std::size_t reused_chunks = 0;
        for (const auto& s : shifted_slices) {
            std::string h = cdc::sha256_hex(
                std::span<const uint8_t>(shifted.data() + s.offset, s.length));
            if (base_hashes.contains(h)) {
                ++reused_chunks;
            }
        }
        double ratio = static_cast<double>(reused_chunks) /
                       static_cast<double>(shifted_slices.size());
        require(ratio > 0.85, "expected >85% chunk reuse, got " +
                                  std::to_string(ratio * 100.0) + "%");
    });

    run_test("fastcdc_invalid_config_rejected", [] {
        bool threw = false;
        try {
            cdc::ChunkConfig bad{0, 1024, 4096};
            bad.validate();
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        require(threw, "zero min_size must fail");

        threw = false;
        try {
            cdc::ChunkConfig bad{8192, 4096, 16384};
            bad.validate();
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        require(threw, "min > avg must fail");
    });

    run_test("store_put_get_dedup_verify", [] {
        TempDir tmp("cdc-store");
        auto store = cdc::ChunkStore::init(tmp.path / "repo");
        auto data = make_random_bytes(1024, 11);
        auto first = store.put(data);
        auto second = store.put(data);
        require(first.created, "first put must create");
        require(!second.created, "second put must deduplicate");
        require(first.hash == second.hash, "hashes must match");
        require(store.get(first.hash) == data, "retrieved bytes mismatch");
        require(store.verify_chunk(first.hash), "chunk verification failed");
        auto stats = store.stats();
        require(stats.chunk_count == 1 && stats.total_bytes == 1024, "bad stats");
    });

    run_test("store_rejects_invalid_hash_traversal", [] {
        TempDir tmp("cdc-traversal");
        auto store = cdc::ChunkStore::init(tmp.path / "repo");
        bool threw = false;
        try {
            store.chunk_path("../../etc/passwd");
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        require(threw, "path traversal digest must throw");
        require(!store.verify_chunk("deadbeef"), "short digest must fail verify");
    });

    run_test("snapshot_restore_bit_exact_all_file_types", [] {
        TempDir tmp("cdc-roundtrip");
        auto repo = tmp.path / "repo";
        auto src = tmp.path / "src";
        auto dst = tmp.path / "dst";
        auto store = cdc::ChunkStore::init(repo);

        std::vector<uint8_t> empty;
        auto small = make_random_bytes(300, 1);
        auto large = make_random_bytes(220 * 1024, 2);
        std::vector<uint8_t> binary(4096);
        for (std::size_t i = 0; i < binary.size(); ++i) {
            binary[i] = static_cast<uint8_t>(i % 256);
        }

        write_bytes(src / "empty.bin", empty);
        write_bytes(src / "small.bin", small);
        write_bytes(src / "sub/dir/large.bin", large);
        write_bytes(src / "with spaces/all bytes.dat", binary);

        auto res = cdc::create_snapshot(store, src, "s1");
        require(res.stats.file_count == 4, "expected 4 files");

        cdc::restore_snapshot(store, "s1", dst);
        require(read_bytes(dst / "empty.bin") == empty, "empty mismatch");
        require(read_bytes(dst / "small.bin") == small, "small mismatch");
        require(read_bytes(dst / "sub/dir/large.bin") == large, "large mismatch");
        require(read_bytes(dst / "with spaces/all bytes.dat") == binary,
                "binary mismatch");
    });

    run_test("snapshot_prefix_insert_high_dedup", [] {
        TempDir tmp("cdc-dedup-snap");
        auto store = cdc::ChunkStore::init(tmp.path / "repo");
        auto src = tmp.path / "src";
        auto base = make_random_bytes(400 * 1024, 555);
        write_bytes(src / "blob.bin", base);
        cdc::create_snapshot(store, src, "v1");

        auto prefix = make_random_bytes(250, 888);
        std::vector<uint8_t> modified = prefix;
        modified.insert(modified.end(), base.begin(), base.end());
        write_bytes(src / "blob.bin", modified);
        auto res2 = cdc::create_snapshot(store, src, "v2");

        require(res2.stats.dedup_ratio() > 0.85,
                "expected snapshot dedup >85%, got " +
                    std::to_string(res2.stats.dedup_ratio() * 100.0) + "%");
    });

    run_test("diff_detects_added_removed_modified_unchanged", [] {
        TempDir tmp("cdc-diff");
        auto store = cdc::ChunkStore::init(tmp.path / "repo");
        auto src = tmp.path / "src";

        write_bytes(src / "keep.txt", make_random_bytes(100, 1));
        write_bytes(src / "drop.txt", make_random_bytes(200, 2));
        write_bytes(src / "change.txt", make_random_bytes(300, 3));
        cdc::create_snapshot(store, src, "a");

        fs::remove(src / "drop.txt");
        write_bytes(src / "change.txt", make_random_bytes(450, 4));
        write_bytes(src / "new.txt", make_random_bytes(50, 5));
        cdc::create_snapshot(store, src, "b");

        auto diff = cdc::diff_snapshots(store, "a", "b");
        require(diff.unchanged_count == 1, "expected 1 unchanged");
        require(diff.added.size() == 1 && diff.added[0].rel_path == "new.txt",
                "bad added diff");
        require(diff.removed.size() == 1 && diff.removed[0].rel_path == "drop.txt",
                "bad removed diff");
        require(diff.modified.size() == 1 &&
                    diff.modified[0].rel_path == "change.txt",
                "bad modified diff");
    });

    run_test("verify_detects_corrupted_chunk", [] {
        TempDir tmp("cdc-corrupt");
        auto store = cdc::ChunkStore::init(tmp.path / "repo");
        auto src = tmp.path / "src";
        write_bytes(src / "data.bin", make_random_bytes(24 * 1024, 321));
        auto res = cdc::create_snapshot(store, src, "s1");
        require(cdc::verify_store(store).ok(), "store should be clean initially");

        std::string victim = res.manifest.files[0].chunks[0].hash;
        fs::path victim_path = store.chunk_path(victim);
        auto bytes = read_bytes(victim_path);
        bytes[0] ^= 0x01;
        write_bytes(victim_path, bytes);

        auto report = cdc::verify_store(store);
        require(!report.ok(), "verify must fail on corrupted chunk");
        require(report.corrupted_chunks.size() == 1 &&
                    report.corrupted_chunks[0] == victim,
                "verify did not report victim hash");

        bool restore_threw = false;
        try {
            cdc::restore_snapshot(store, "s1", tmp.path / "out");
        } catch (const std::runtime_error&) {
            restore_threw = true;
        }
        require(restore_threw, "restore must reject corrupted chunk");
    });

    run_test("verify_detects_missing_chunk", [] {
        TempDir tmp("cdc-missing");
        auto store = cdc::ChunkStore::init(tmp.path / "repo");
        auto src = tmp.path / "src";
        write_bytes(src / "data.bin", make_random_bytes(16 * 1024, 654));
        auto res = cdc::create_snapshot(store, src, "s1");

        std::string victim = res.manifest.files[0].chunks[0].hash;
        store.remove_chunk(victim);

        auto report = cdc::verify_store(store);
        require(!report.ok(), "verify must fail on missing chunk");
        require(report.missing_chunks.size() == 1 &&
                    report.missing_chunks[0] == victim,
                "missing chunk not reported");
    });

    run_test("gc_removes_only_orphans", [] {
        TempDir tmp("cdc-gc");
        auto store = cdc::ChunkStore::init(tmp.path / "repo");
        auto src = tmp.path / "src";

        auto shared = make_random_bytes(5000, 10);
        auto only_old = make_random_bytes(6000, 20);
        auto only_new = make_random_bytes(7000, 30);

        write_bytes(src / "shared.bin", shared);
        write_bytes(src / "old.bin", only_old);
        auto r1 = cdc::create_snapshot(store, src, "old");

        fs::remove(src / "old.bin");
        write_bytes(src / "new.bin", only_new);
        auto r2 = cdc::create_snapshot(store, src, "new");

        auto orphan_put = store.put(make_random_bytes(1024, 99));
        require(cdc::delete_snapshot(store, "old"), "delete old failed");

        auto gc = cdc::run_gc(store);
        require(gc.removed_chunks >= 2, "expected old and stray chunks removed");
        require(!store.has(orphan_put.hash), "stray chunk must be removed");
        require(cdc::verify_store(store).ok(), "live store must remain intact");

        for (const auto& f : r2.manifest.files) {
            for (const auto& c : f.chunks) {
                require(store.has(c.hash), "live chunk was removed by gc");
            }
        }
        (void)r1;
    });

    run_test("snapshot_rejects_duplicate_id_and_unsafe_manifest_path", [] {
        TempDir tmp("cdc-safety");
        auto store = cdc::ChunkStore::init(tmp.path / "repo");
        auto src = tmp.path / "src";
        write_bytes(src / "a.txt", make_random_bytes(100, 1));
        cdc::create_snapshot(store, src, "dup");

        bool threw = false;
        try {
            cdc::create_snapshot(store, src, "dup");
        } catch (const std::runtime_error&) {
            threw = true;
        }
        require(threw, "duplicate snapshot id must fail");

        fs::path bad_manifest = store.snapshots_dir() / "evil.manifest";
        std::ofstream out(bad_manifest);
        out << "v1\n"
            << "id evil\n"
            << "created 0\n"
            << "source /tmp\n"
            << "min_chunk 2048\n"
            << "avg_chunk 8192\n"
            << "max_chunk 32768\n"
            << "file 0 0 ../escape.txt\n";
        out.close();

        threw = false;
        try {
            cdc::restore_snapshot(store, "evil", tmp.path / "out");
        } catch (const std::runtime_error&) {
            threw = true;
        }
        require(threw, "unsafe manifest path must be rejected");
    });

    std::cout << "\nResult: " << g_passed << " passed, " << g_failed
              << " failed\n";
    return g_failed == 0 ? 0 : 1;
}
