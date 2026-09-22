# axiom-cpp

C++ implementation of the Axiom project.

Current named implementation checkpoint: [V39, oversized-incoming rolling bottom](docs/v39_checkpoint_2026-09-22.md).
This is an implementation label, not a storage-format version.

## Building

```bash
mkdir build
cd build
cmake ..
make
```

## Running

```bash
./axiom-cpp
```

## Documentation

Implementation notes, TRLMap design (including **`Chunk`** `elementCount` / `capacityBytes`, level widen migration, and benchmarks) live in **`PROGRESS.md`** at the repo root.
