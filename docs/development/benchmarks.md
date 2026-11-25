# Benchmark catalog

The [user benchmark guide](../user/benchmarks.md) describes common workloads.
This catalog identifies maintained harnesses and build options.

## Optimized native builds

Use `release-lto` to build Release with CMake interprocedural optimization. With
GCC on Linux, it enables full LTO with automatic LTRANS parallelism, balanced
partitions, `-fdevirtualize-at-ltrans`, `-fno-semantic-interposition`, `-fno-plt`,
and linker `-O2`. CMake and compiler/linker checks reject unsupported settings.
Other supported compilers use the IPO mode selected by CMake. The preset keeps
CPU-specific tuning off.

```sh
cmake --preset release-lto
cmake --build --preset release-lto --target hg_reduce_benchmark
```

Pass `-DHG_ENABLE_NATIVE_OPTIMIZATIONS=ON` to the configure command only when
the build should target the current machine. Such binaries may not run on other
CPUs.

`release-pgo` enables LTO and starts in GCC profile-generation mode. Use the
helper to build selected targets, run a training command that exits normally,
and build those same targets with profile-use:

```sh
python3 tools/pgo.py train --target hg_reduce_benchmark -- \
  build/release-pgo/benchmarks/hg_reduce_benchmark --size 10000 --samples 10 --lifecycle-rounds 1
python3 tools/pgo.py profile-use
```

Repeat `--target` for each CMake target that the workload needs. The training
command must load and exercise those targets and exit normally so GCC can write
its profiles. The helper rejects an empty profile set and records source
contents, compiler identity, effective CMake settings, targets, and command.
`profile-use` rejects changed source, compiler, or build settings and builds
only the recorded targets. GCC treats missing or source-incompatible profiles
as errors. Keep plain `release` as the control when comparing benchmark
results. `release-pgo` requires GCC; other compilers fail only when PGO is
requested.

PGO instruments executables, shared libraries, and extension modules. Static and
object libraries can contain object files omitted from the final binary, so they
receive LTO without requiring training profiles.

Configure optional features before training. For example:

```sh
cmake --preset release-pgo -DHG_BUILD_PYTHON=ON -DHG_ENABLE_NATIVE_OPTIMIZATIONS=ON
```

`bindings/python/benchmarks/hgraph_suite/runner.py` ends with `os._exit` and
cannot write GCC profiles. Use a training command with normal process exit.
Run the provenance unit checks with:

```sh
python3 -m unittest discover -s tools/tests -p 'test_pgo.py' -v
```

The opt-in CMake/LTO integration fixture checks missing and source-incompatible
profile failures. Enable it with `HG_RUN_PGO_INTEGRATION=1`.

### Distribution builds in CI

GitHub Actions uses GCC LTO and PGO for Linux wheels and the Linux SDK install
tree. macOS builds enable CMake IPO. Windows builds use Release because automatic
DLL export scanning requires object symbols unavailable with MSVC `/GL`. Native
CPU tuning stays disabled to preserve the wheel architecture requirements.

Use the wheel command to reproduce the Linux build through the distribution
backend:

```sh
python3 tools/pgo.py wheel --source-dir . --build-dir build/pgo-wheel --wheel-dir dist --jobs 4
```

The command builds an instrumented wheel, installs it into a temporary directory,
runs the maintained training workloads with normal process exit, and rebuilds
with profile-use in the same CMake build directory. The final wheel directory
receives only the profile-use wheel. The source directory can be an extracted
source distribution.

Repeat `--config-setting KEY=VALUE` to pass build-backend settings. Source,
compiler, and build configuration checks protect profile reuse; temporary backend
installation paths are excluded from the comparison. The command disables
compiler launchers so compilation reads the current training profiles.

For training that needs an external library directory, pass
`--training-library-dir /path/to/lib`. This changes `LD_LIBRARY_PATH` only for the
training process. The manylinux job uses this option for its pinned libcurl.

## Core and Python harnesses

The `benchmark` CMake preset enables `HG_BUILD_BENCHMARKS` and uses Release
builds. Native targets have prefix `hg_` and suffix `_benchmark`; for example,
`queue_realtime` builds `hg_queue_realtime_benchmark`.

| Target stem | Source under `benchmarks/` | Workload |
| --- | --- | --- |
| `high_count_map` | [high_count_map_benchmark.cpp](../../benchmarks/high_count_map_benchmark.cpp) | Sparse updates, lifecycle changes, broadcasts, serial and nested maps; [guide](../../benchmarks/high_count_map.md) |
| `reduce` | [reduce_benchmark.cpp](../../benchmarks/reduce_benchmark.cpp) | Tree reduction, sparse and burst updates, lifecycle changes, source-only control |
| `runtime_scheduling` | [runtime_scheduling_benchmark.cpp](../../benchmarks/runtime_scheduling_benchmark.cpp) | Dense and sparse scheduling, runtime storage |
| `queue_realtime` | [queue_realtime_benchmark.cpp](../../benchmarks/queue_realtime_benchmark.cpp) | Writes, preloaded drains, delivery latency, timer callbacks; [guide](../../benchmarks/queue_realtime.md) |
| `evaluation_context` | [evaluation_context_benchmark.cpp](../../benchmarks/evaluation_context_benchmark.cpp) | Child contexts and flat or nested evaluation; [guide](../../benchmarks/evaluation_context.md) |
| `container` | [container_benchmark.cpp](../../benchmarks/container_benchmark.cpp) | Custom and standard hash dictionaries |
| `scalar_associative` | [scalar_associative_benchmark.cpp](../../benchmarks/scalar_associative_benchmark.cpp) | Set and Dict construction, copies, release, lookup, iteration, and allocation |
| `scalar_dict` | [scalar_dict_benchmark.cpp](../../benchmarks/scalar_dict_benchmark.cpp) | Lookup and iteration; [guide](../../benchmarks/scalar_dict_benchmark.md) |
| `scalar_list` | [scalar_list_benchmark.cpp](../../benchmarks/scalar_list_benchmark.cpp) | Construction, owning copies, indexed reads, and traversal |
| `view` | [view_benchmark.cpp](../../benchmarks/view_benchmark.cpp) | Node input invocation and fixed/free TSL access |
| `tsd_selected_reference` | [tsd_selected_reference_benchmark.cpp](../../benchmarks/tsd_selected_reference_benchmark.cpp) | Direct and selected dictionary references |
| `tsd_membership` | [tsd_membership_benchmark.cpp](../../benchmarks/tsd_membership_benchmark.cpp) | Membership notifications, shared hits, absent-key churn |
| `string_regex` | [string_regex_benchmark.cpp](../../benchmarks/string_regex_benchmark.cpp) | Matching and capture groups |

Additional maintained programs:

| Program | Workload and execution |
| --- | --- |
| [Python high-count map](../../bindings/python/benchmarks/high_count_map.py) | Python callbacks and library arithmetic; use a matching Release extension |
| [Python map and reduce](../../bindings/python/benchmarks/map_reduce.py) | Repeated 10,000-key dictionary ticks, measured with `EvaluationProfiler`; [hgraph 0.5 comparison](../../benchmarks/hgraph_05_high_count_map/map_reduce.py) uses lifecycle timing. Both accept `--count`, `--iterations`, and `--changing-values`. |
| [Python dictionary mappings](../../bindings/python/benchmarks/dict_mapping.py) | Lazy mappings, eager conversion, lookup, traversal, materialization, wrapper and buffer sizes |
| [hgraph comparative suite](../../bindings/python/benchmarks/hgraph_suite/README.md) | Timing and RSS for matched HG and hgraph workloads; `compare.py` takes both interpreters |
| [Wakeup control](../../benchmarks/wakeup_latency_control.cpp) | Semaphore and engine wakeup controls; standalone C++23, `-O3 -DNDEBUG -pthread -Iinclude` |

## Web extension

[web_extension_benchmark.cpp](../../benchmarks/web_extension_benchmark.cpp)
builds as `hg_web_extension_benchmark` when `HG_BUILD_WEB` and
`HG_BUILD_BENCHMARKS` are enabled. It runs HTTP/HTTPS and WS/WSS echo graphs
plus raw HTTP client controls. Dependencies are libcurl, OpenSSL, and Boost
headers/URL. The harness uses loopback sockets and test TLS files.

## Frame harnesses

The separate `extensions/frame` project uses a matching HG installation.
Enable `HG_FRAME_BUILD_BENCHMARKS`. Arrow targets also require
`HG_FRAME_BUILD_ARROW` and Arrow, ArrowCompute, and ArrowAcero packages.
Targets have prefix `hg_frame_` and suffix `_benchmark`.

| Target stem | Source under `extensions/frame/benchmarks/` | Workload |
| --- | --- | --- |
| `expression` | [expression_benchmark.cpp](../../extensions/frame/benchmarks/expression_benchmark.cpp) | Payload, predicate, scalar, and membership changes |
| `incremental_sum` | [incremental_sum_benchmark.cpp](../../extensions/frame/benchmarks/incremental_sum_benchmark.cpp) | Incremental versus full scan; [method](../../extensions/frame/benchmarks/incremental_sum.md) |
| `group_by` | [group_by_benchmark.cpp](../../extensions/frame/benchmarks/group_by_benchmark.cpp) | Grouped sums, row changes, scalar captures, node profiling, overflow recovery; [method](../../extensions/frame/benchmarks/group_by.md) |
| `group_by_arrow` | Same source with `HG_FRAME_GROUP_BY_ARROW_BENCHMARK` | Acero `hash_sum` with borrowed or dense input; [method](../../extensions/frame/benchmarks/group_by_arrow.md) |
| `arrow` | [arrow_benchmark.cpp](../../extensions/frame/benchmarks/arrow_benchmark.cpp) | Native, borrowed Arrow, dense gather, and plain Arrow controls |
| `compaction` | [compaction_benchmark.cpp](../../extensions/frame/benchmarks/compaction_benchmark.cpp) | Movement, allocations, traversal, export, repeated consumers; [method](../../extensions/frame/benchmarks/compaction.md) |

## Recording results

Keep benchmark results, test output, profiling captures, and investigation reports
in build directories or CI artifacts. Keep the harnesses and instructions in source
control. Record the source revision, build configuration, workload, environment,
and validation with each retained run.
