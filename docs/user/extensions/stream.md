# Stream status and payloads

When a result can become stale, unavailable, or erroneous, use `Stream[Payload]`
to carry its status and explanation alongside its data. The `hg-adaptors`
extension provides Stream schemas and operations for combining their statuses,
messages, and origins. Python imports these APIs from `hg_adaptors.stream`;
C++ includes `<hg/adaptors/stream.hpp>` and links `hg::adaptors`.

## Combine statuses

Use `combine_statuses` when a result depends on two inputs and must retain the
more severe status. An invalid input contributes `WAITING`. Severity increases
in this order:

| Status | Value | Meaning |
| --- | --- | --- |
| `OK` | 0 | Usable data |
| `STALE` | 1 | Data that may be out of date |
| `WAITING` | 2 | Data not yet available |
| `NA` | 3 | Data not applicable |
| `ERROR` | 4 | A recoverable failure |
| `FATAL` | 5 | A failure requiring intervention |

<!-- runnable-example -->
<!-- example-libraries: hg::adaptors -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from hgraph import TS, graph, run_graph
from hgraph.operators import convert
from hg_adaptors.stream import StreamStatus, combine_statuses


@graph
def severity(first: TS[StreamStatus], second: TS[StreamStatus]) -> TS[int]:
    return convert[TS[int]](combine_statuses(first, second))


print(run_graph(
    severity,
    [StreamStatus.OK, StreamStatus.ERROR],
    [StreamStatus.STALE, StreamStatus.WAITING],
))
```

Output:

```text
[1, 4]
```
:::::

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/adaptors/stream.hpp>
#include <hg/library.hpp>
#include <hg/run_graph.hpp>

#include <iostream>

using namespace hg;
using namespace hg::adaptors;

int main() {
    const auto severity = [](wp<TS<StreamStatus>> first, wp<TS<StreamStatus>> second) {
        return operators::convert[type<TS<i64>>](combine_statuses(first, second));
    };

    std::cout << run_graph(severity,
                           {StreamStatus::OK, StreamStatus::ERROR},
                           {StreamStatus::STALE, StreamStatus::WAITING}) << '\n';
}
```

Output:

```text
[1, 4]
```
:::

:::{tab-item} Build and run

Use the [C++ example project](../guide/installation.md#c-example-project) with
`target_link_libraries(example PRIVATE hg::adaptors)`. The extension is included
in the `hg-cpp` wheel. For a source build, enable `HG_BUILD_ADAPTORS=ON` and,
for Python, `HG_BUILD_PYTHON=ON`.
:::
::::
:::::
::::::

## Define a Stream schema

Use `Stream[Payload]` in Python or `Stream<Payload>::schema` in C++ to add status
to a payload schema. The Stream declares `status` and `status_msg`, followed by
the payload fields in declaration order. Graph code accesses those fields
directly.

In Python, a dataclass payload keeps its ordinary Python representation outside
the graph. Lifting it into a Stream creates an engine schema without changing
the class:

::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from dataclasses import dataclass

from hgraph import TS, TSB, graph, run_graph
from hgraph.operators import combine
from hg_adaptors.stream import Stream, StreamStatus


@dataclass(frozen=True)
class Quote:
    price: float
    origin: str


@graph
def quote(price: TS[float]) -> TSB[Stream[Quote]]:
    return combine[TSB[Stream[Quote]]](
        status=StreamStatus.OK, status_msg="", price=price, origin="exchange",
    )


@graph
def prices(price: TS[float]) -> TS[float]:
    return quote(price).price


print(run_graph(prices, [100.0, 101.0]))
```

Output:

```text
[100.0, 101.0]
```
:::::

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/adaptors/stream.hpp>
#include <hg/library.hpp>
#include <hg/run_graph.hpp>

#include <iostream>

using namespace hg;
using namespace hg::adaptors;
using namespace hg::literals;

template <template <typename, auto...> typename Field> struct Quote {
    Field<double> price;
    Field<string> origin;
};

int main() {
    const auto prices = [](wp<TS<double>> price) {
        const auto quote = bundle<Stream<Quote>::schema>(
            "status"_n = StreamStatus::OK, "status_msg"_n = "",
            "price"_n = price, "origin"_n = "exchange");
        return quote->price;
    };

    std::cout << run_graph(prices, {100.0, 101.0}) << '\n';
}
```

Output:

```text
[100, 101]
```
:::

:::{tab-item} Build and run

Use the [C++ example project](../guide/installation.md#c-example-project) with
`target_link_libraries(example PRIVATE hg::adaptors)`.
:::
::::
:::::
::::::

An engine schema can also supply the payload, including nested collection fields.
Payload fields named `status` or `status_msg` are rejected. Generic payloads keep
their type variables until graph wiring resolves them. `Data[T]` supplies the
common payload fields `values: T` and `timestamp: datetime`. C++ uses
`Data<T>::schema` for that payload.

C++ code that discovers payloads at runtime uses
`hg::adaptors::stream_schema(const hg::Schema &payload)`. Supply the payload's
time-series schema. The returned descriptor has process lifetime and shares its
field order and identity with the typed C++ schema and Python factory.

Stream inputs use the ordinary [bundle input API](../reference/input-views.md).
Their `.value` is a read-only view. Access individual fields or construct a
scalar explicitly when calling Python dataclass methods.

## Combine messages and origins

To explain several contributing failures, use `combine_status_messages`. It
treats invalid inputs as empty strings and retains an input that already contains
the other message. New combinations remove duplicate components, sort them,
and join them with `"; "`. The scalar helper
`combine_status_messages_(first, second)` accepts Python strings or `None`.

Register a shared message format with
`register_status_message_pattern(r"For (\w+), price is stale")` to combine
messages such as `For A, price is stale` and `For B, price is stale` into
`For A, B, price is stale`. Register patterns before running graphs. Each pattern
contains one `r"(\w+)"` identifier group.

Use `merge_join(first, second, separator="/")` to combine origins. It splits
the strings at the separator, removes empty and duplicate components, sorts
them, and joins them again. An invalid input forwards the other input. When both
are invalid, the operation invalidates its output.

## Reduce a collection

Use `reduce_statuses(values)` for the worst current valid status in a `TSD` or
`TSL`. An empty collection, or one without valid items, produces `WAITING`.
Use `reduce_status_messages(values)` to combine its current valid messages;
an empty collection produces `""`. Both operations recompute from current
items, so removing an error removes its contribution.
