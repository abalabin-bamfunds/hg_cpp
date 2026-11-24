# Benchmarks

Use the benchmark programs to measure graph workloads on your own system.
The catalog covers mapped graphs, reduction, queues, frame aggregation, and web
transports. Compare runs with the same workload and build configuration.

## Running benchmarks

Benchmark programs are built from a source checkout. Core builds need CMake 3.31,
Ninja, a C++23 compiler, ICU, and fmt; CMake fetches the remaining core dependencies.
Use Release builds and run measurements sequentially, keeping the machine and
dependency configuration consistent between comparisons.

```sh
cmake --preset benchmark
cmake --build --preset benchmark --target hg_high_count_map_benchmark hg_queue_realtime_benchmark
build/benchmark/benchmarks/hg_high_count_map_benchmark --verify-workload
build/benchmark/benchmarks/hg_high_count_map_benchmark --profile smoke --cycles 120
build/benchmark/benchmarks/hg_queue_realtime_benchmark --quick
```

The small runs validate the harnesses. The full map workload uses
`build/benchmark/benchmarks/hg_high_count_map_benchmark --profile 250k --cycles 10000`.
For reduction, these commands measure 100 single-item updates, 100 bursts, and
100 remove/restore pairs at 100,000 items. Repeat with `--size 10000` and
`--size 1000000` to compare different dictionary sizes:

```sh
cmake --build --preset benchmark --target hg_reduce_benchmark
build/benchmark/benchmarks/hg_reduce_benchmark --size 100000 --samples 100 --lifecycle-rounds 100
build/benchmark/benchmarks/hg_reduce_benchmark --size 100000 --mode source --samples 100 --lifecycle-rounds 100
```

On Linux, `taskset -c <available-cpu>` can pin a run. The HG Python
adapter requires a matching Release Python extension and accepts the same profile
and cycle arguments:

```sh
python bindings/python/benchmarks/high_count_map.py --profile smoke --cycles 120
```

Frame benchmarks use the separate `extensions/frame` CMake project with a matching
HG installation on `CMAKE_PREFIX_PATH` and `HG_FRAME_BUILD_BENCHMARKS=ON`.
Arrow workloads also require `HG_FRAME_BUILD_ARROW=ON` and the Arrow, ArrowCompute,
and ArrowAcero CMake packages. For example:

```sh
cmake -S extensions/frame -B build/frame-benchmark -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/hg-install -DBUILD_TESTING=OFF \
  -DHG_FRAME_BUILD_BENCHMARKS=ON
cmake --build build/frame-benchmark --target hg_frame_group_by_benchmark
build/frame-benchmark/hg_frame_group_by_benchmark
```

The web target needs `HG_BUILD_WEB=ON` as well as `HG_BUILD_BENCHMARKS=ON`, with
libcurl and OpenSSL available. It uses loopback listeners and test TLS material.
This command validates the protocol matrix and bypasses environment proxies for
loopback addresses:

```sh
cmake --preset benchmark -DHG_BUILD_WEB=ON
cmake --build --preset benchmark --target hg_web_extension_benchmark
env NO_PROXY=localhost,127.0.0.1,::1 no_proxy=localhost,127.0.0.1,::1 \
  build/benchmark/extensions/web/hg_web_extension_benchmark --quick
```

Replacing `--quick` with `--messages 4096 --samples 5` runs the full default matrix.
Benchmark executable paths follow the build generator; multi-configuration generators
also need `--config Release`.
