# mlp_bench

Single-core Memory-Level Parallelism (MLP) microbenchmark comparing Lemire's N-lane pointer chase against a cache-line block fan-out over a 1 GiB random permutation (Sattolo cycle).

## Why Block Fan-Out?

On x86-64, chasing more than ~12–13 independent pointers spills lane indices to the stack, turning the benchmark into a Load/Store Queue and register-allocator test. Block fan-out holds a small number of live chain pointers (`Chains`), reads `Width` local indices from each L1-hot cache line, and fires `Width` random DRAM misses per step (`8x8` = 64 in-flight misses using 8 live pointers).

Auto-vectorization is disabled in `CMakeLists.txt` (`-fno-vectorize -fno-slp-vectorize`, `-fno-tree-vectorize`, `/Qvec-`) so compilers emit scalar loads instead of microcoded gathers (e.g. `vpgatherqq`).

## Build & Run

Requires CMake 3.20+ and a C++20 compiler (GCC, Clang, or MSVC).

```bash
cmake --preset linux-gcc-release      # or linux-clang-release / windows presets
cmake --build --preset linux-gcc-release
./build/linux-gcc-release/mlp_bench
