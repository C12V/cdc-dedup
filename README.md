# cdc-dedup

Content-defined chunking deduplication store written in pure C++20 with zero external dependencies. Combines a standalone FIPS 180-4 SHA-256 implementation and normalized FastCDC chunking using a 64-bit Gear rolling hash.

## Why FastCDC Instead of Fixed-Size Blocks

Fixed-size block splitting shifts every subsequent block boundary whenever bytes are inserted or removed near the beginning of a file. A single 137-byte prefix turns a 512 KB file into a completely disjoint set of blocks.

FastCDC avoids this shift penalty by choosing boundaries from the content itself:

1. Bytes before `min_size` (2 KB default) are skipped; the Gear rolling register is warmed up on the 64 bytes immediately preceding `min_size`.
2. Between `min_size` and `avg_size` (8 KB default), a stricter bitmask (`mask_s`) suppresses prematurely small chunks.
3. Between `avg_size` and `max_size` (32 KB default), a looser bitmask (`mask_l`) increases cut probability to limit maximum chunk variance.
4. Once `max_size` is reached, a boundary is forced.

Because the rolling state depends only on the preceding 64 bytes, an insertion at offset 0 affects only the first chunk; all remaining boundaries re-synchronize and reuse existing chunks in the store. In practice, prefix insertion on a 512 KB random blob preserves over 90% of chunks.

The mask bits are spaced across the upper portion of the 64-bit word to avoid correlation under the Gear left shift (`fp = (fp << 1) + gear[byte]`).

## On-Disk Layout

```text
<repo>/
  config
  chunks/
    <first-2-hex>/
      <64-char-sha256-hex>
  snapshots/
    <snapshot-id>.manifest
```

- `config` records format version and the chunker bounds (`min_chunk`, `avg_chunk`, `max_chunk`).
- Chunks are sharded across 256 prefix directories to keep per-directory entry counts manageable. Writes go to a temporary file and are atomically renamed into place.
- Manifests are line-oriented `v1` records listing files in lexicographic path order with size, chunk count, and ordered `(sha256, length)` pairs. Special characters in paths are backslash-escaped.
- Restore and verify both reject path traversal (`..` or absolute paths) and validate SHA-256 digests before accepting chunk payloads.

## Build and Test

```sh
make
make test
make clean
```

Compiles with `g++ -std=c++20 -O2 -Wall -Wextra` without warnings.

## Routine Commands

Initialize a repository (optional custom chunk sizes):

```sh
./build/cdc-dedup init /path/to/repo --min 2048 --avg 8192 --max 32768
```

Create a snapshot:

```sh
./build/cdc-dedup snapshot /path/to/repo /path/to/source --id snap-001
```

Compare two snapshots:

```sh
./build/cdc-dedup diff /path/to/repo snap-001 snap-002
```

Restore a snapshot to a target directory:

```sh
./build/cdc-dedup restore /path/to/repo snap-001 /path/to/restore
```

Verify integrity of all referenced and unreferenced chunks:

```sh
./build/cdc-dedup verify /path/to/repo
```

Collect orphan chunks not referenced by any snapshot manifest:

```sh
./build/cdc-dedup gc /path/to/repo
```

## Architecture

- `include/cdc/sha256.hpp`, `src/sha256.cpp`: streaming and one-shot SHA-256 with digest validation.
- `include/cdc/fastcdc.hpp`, `src/fastcdc.cpp`: normalized 64-bit Gear FastCDC for buffers and streams.
- `include/cdc/store.hpp`, `src/store.cpp`: content-addressed chunk store with atomic writes and verification.
- `include/cdc/snapshot.hpp`, `src/snapshot.cpp`: snapshot creation, manifest serialization, restore, diff, verify, and garbage collection.
- `src/main.cpp`: CLI frontend.
- `tests/test_cdc.cpp`: unit and integration test suite covering NIST SHA-256 vectors, FastCDC bounds, prefix deduplication, diff, corruption detection, path safety, and GC.

## License

MIT. See `LICENSE`.
