# Text operations

To construct messages, inspect text, or extract fields from changing strings, use the
text operators from Python `hgraph.operators` or C++ `hg::operators` in
`<hg/library.hpp>`. Operands can be scalar strings or string time series.
Symbol operands are accepted by character and case operations; produced text is a
string. Required input invalidation invalidates the result. Operations propagate
the weakest observed input guarantee unless stated otherwise.

## Construction and queries

To build or inspect text that changes with graph inputs, use string expressions
and the following query operators:

| Expression | Result |
| --- | --- |
| `left + right` | Concatenated text |
| `text * count` | Repeated text; nonpositive count produces an empty string |
| `len_(text)` | Unicode code-point count |
| `contains_(text, part)` | Substring membership; operands have the same scalar type |
| `text[index]` | One code point as a string; out-of-range access fails |
| `substr(text, start, end)` | Half-open code-point range; omitted end means through the end |
| `lower(text)`, `upper(text)`, `casefold(text)` | Unicode case mapping, independent of locale |
| `str_(value)` | Python-style representation of built-in scalar and collection values |

Negative positions count from the end. Substring bounds clamp to the available
code points; reversed bounds produce empty text. Character operations reject
malformed UTF-8. Combining marks count separately. Text storage, concatenation,
and comparison preserve bytes, including embedded NUL bytes; they do not normalize
Unicode. Case folding also does not normalize Unicode.

<!-- runnable-example -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from hgraph import graph, run_graph
from hgraph.operators import substr, upper

@graph
def prefix(name: str) -> str:
    return "sensor: " + upper(substr(name, 0, 2))

print(run_graph(prefix, ["north", "south"]))
```

Output:

```text
['sensor: NO', 'sensor: SO']
```
:::::

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/library.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <iostream>

using namespace hg;
using namespace hg::operators;
using namespace literal;

auto prefix(wp<TS<string>> name) {
    return "sensor: " + upper(substr(name, i64{0}, i64{2}));
}

int main() {
    const auto result = run_graph(prefix, {"north", "south"});
    std::cout << result << '\n';
}
```

Output:

```text
["sensor: NO", "sensor: SO"]
```
:::

:::{tab-item} Build and run

The [C++ example project](../guide/installation.md#c-example-project) builds this code as `main.cpp`.

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/site-packages"
cmake --build build --config Release
```

Run `./build/example` on Linux or macOS, or `build/Release/example.exe` on Windows.
:::
::::
:::::
::::::

## Formatting and printing

To produce a message from changing graph values, use `format_(pattern, *values, **named)`
with `{fmt}` format specifications. The pattern
and formatting arguments must be valid. Scalar-only calls evaluate at graph start.
C++ named arguments use `"name"_n = value` with `hg::literals` imported.
`str_` and `format_` use registered scalar formatters for extension values,
including extension scalars nested in scalar collections.

To display a message as the graph runs, use `print_(pattern, *values, **named)`.
It writes formatted text followed by a newline and has no output.
`__std_err__=True` selects standard error; this option is a fixed Boolean.
Print calls produce separate nodes even when their arguments match.

`print_(series)` prints a time-series tick. Formatting arguments can also be
collection time series, for example `print_("book={}", book)`. Collections show
changed entries, including `INVALID`, dictionary `REMOVE`, and set
`REMOVED(value)` markers. Collection ticks accept only an empty format
specification (`{}`). Valid scalar arguments retain specifications such as
`{:04d}`. Use `{}` for arguments that may print `SKIP` or `INVALID`; these markers
do not accept scalar format specifications.
When another argument triggers printing, an unchanged collection prints `SKIP`;
a valid scalar argument prints its current value.
Passing a string series alone prints its tick data, including quotes around
strings. A scalar string remains a format pattern. To format a string-series
pattern, supply at least one formatting argument.

For application diagnostics with severity filtering, use `log_(series)` or
`log_(pattern, *values, **named)` to send tick data and formatted messages to the
process-level `hg` logger. The fixed string option
`__level__` selects severity and defaults to `"info"`.
Accepted values are `"trace"`, `"debug"`, `"info"`, `"warning"`, `"error"`,
`"critical"`, and `"off"`. Unknown levels are wiring errors.

```python
log_(book)
log_("book={}", book, __level__="debug")
```

```cpp
log_(book);
log_("book={}", book, "__level__"_n = "debug");
```

Disabled levels skip data capture. Enabled messages capture their data during
graph evaluation and format it on a logging thread. Logging can finish after
graph execution returns. Call `hg::logging::flush()` to wait for queued messages.

### Python node logging

To report diagnostics from a Python callback, request `LOGGER` with a `None`
default. The engine supplies it without a graph-call argument:

```python
from hgraph import LOGGER, node

@node
def report(value: int, log: LOGGER = None):
    log.info("received %d", value)
```

The logger provides `debug`, `info`, `warning`, `error`, and `critical`.
Methods accept a message and optional positional arguments using Python `%`
formatting. Without arguments, the message is converted with `str`.
The native level filter is checked before either conversion. Python still
evaluates argument expressions before calling the method.

Messages use the same native destination and filtering as `log_` and C++ node
logging. Each starts with `[graph=<id> node=<path>]`, identifying the runtime
graph instance and compiled wiring path. Dynamic map or mesh instances have
distinct graph IDs; the path describes the compiled graph.
Python formatting runs in the callback, and the asynchronous backend receives
the completed message. The logger is valid only during its callback. Generators
can use their injected logger while advancing or closing.

### C++ node logging

To report ordinary values from inside a C++ node callback, use the logging functions
in `<hg/logging.hpp>`:

```cpp
#include <hg/logging.hpp>

// Inside a node's evaluation function:
hg::log::debug("received {} items", count);
hg::log::warning("missing key {}", key);
```

These functions use the same logger and level filter as `log_`. They accept
`{fmt}` format strings with positional arguments. Borrowing `fmt::arg` wrappers
are not supported. Arguments are copied or moved into the queued message and formatted on
the logging thread. String views and C strings are copied into owning strings.
Nonprintable bytes in messages are escaped as `\xNN`.
Other view types retain their borrowed data; keep that data and the formatters
available until queued messages have been released. Use `log_` to capture time
series ticks. Disabled calls skip argument capture; C++ still
evaluates the argument expressions.

If producing a log argument is expensive, use `HG_LOG_TRACE`, `HG_LOG_DEBUG`,
`HG_LOG_INFO`, `HG_LOG_WARNING`, `HG_LOG_ERROR`, or `HG_LOG_CRITICAL` to skip argument
evaluation when the level is disabled. These statement macros accept the same
arguments as the functions:

```cpp
HG_LOG_DEBUG("received {} items", expensive_count());
HG_LOG_INFO("ready");
```

### Logging configuration

To choose a log destination, message pattern, or initial severity, configure logging
before its first use:

```python
import hgraph.logging as logging

config = logging.Config()
config.level = logging.Level.debug
config.file = "graph.log"
logging.initialize(config)
logging.set_level(logging.Level.info)
```

```cpp
#include <hg/logging.hpp>

hg::logging::initialize({
    .level = hg::logging::Level::debug,
    .file = "graph.log"
});
hg::logging::set_level(hg::logging::Level::info);
```

`initialize` accepts `hgraph.logging.Config` in Python or `hg::logging::Config`
in C++. Both expose these fields:

| Field | Default | Meaning |
| --- | --- | --- |
| `level` | `Level::info` | Minimum severity; `Level::off` disables logging |
| `file` | Empty | Nonempty appends to a file instead of console output |
| `std_err` | `false` | Selects stderr when `file` is empty; otherwise stdout |
| `pattern` | `{time} LOG_{level:<9} {logger:<12} {message}` | Output fields and literal text |
| `time_pattern` | `%H:%M:%S.%Qus` | Timestamp format; `%Qms`, `%Qus`, `%Qns` select fractional precision |
| `utc` | `false` | Selects UTC instead of local wall time |

The pattern supports `{time}`, `{level}`, `{logger}`, and `{message}`, with
optional width and alignment specifications. Each field can appear once.
Doubled braces produce literal braces. The logger name is `hg`. The default omits thread ID and source location
and uses microsecond timestamps. Invalid patterns throw `std::invalid_argument`.

Logging initializes with these defaults on first use if `initialize` was not
called. Late or repeated initialization throws `std::logic_error`.
`set_level`, `level`, and `enabled` control or query the runtime level.
Accepted levels are `trace`, `debug`, `info`, `warning`, `error`, `critical`, and
`off`, exposed by `Level` in both namespaces. Call `flush()` to wait for queued
messages. Backend errors are reported to stderr.

<!-- runnable-example -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from hgraph import graph, run_graph
from hgraph.operators import format_

@graph
def label(value: int) -> str:
    return format_("sensor {:03}", value)

print(run_graph(label, [2, 12]))
```

Output:

```text
['sensor 002', 'sensor 012']
```
:::::

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/library.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <iostream>

using namespace hg;
using namespace hg::operators;
using namespace literal;

auto label(wp<TS<i64>> value) {
    return format_("sensor {:03}", value);
}

int main() {
    const auto result = run_graph(label, {2, 12});
    std::cout << result << '\n';
}
```

Output:

```text
["sensor 002", "sensor 012"]
```
:::

:::{tab-item} Build and run

The [C++ example project](../guide/installation.md#c-example-project) builds this code as `main.cpp`.

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/site-packages"
cmake --build build --config Release
```

Run `./build/example` on Linux or macOS, or `build/Release/example.exe` on Windows.
:::
::::
:::::
::::::

## Regular expressions

If a text condition needs a pattern rather than a fixed substring, use `matches`,
`match_`, or `replace` to test, extract, or transform matching text:

| Call | Result |
| --- | --- |
| `matches(pattern, text)` | Whether a match occurs anywhere; use anchors to constrain its position |
| `match_(pattern, text)` | Fixed TSL containing capture groups, excluding the whole match |
| `replace(pattern, replacement, text)` | Text with every nonoverlapping match replaced |

Patterns and replacement templates are fixed scalars and checked during construction.
Patterns use ICU syntax, including `(?<name>...)` for named groups. Replacement
templates use `\1`, `\g<name>`, or `\g<0>` for the complete match; `$` is literal.
These operations reject malformed UTF-8.

`match_` requires at least one capture group. Group 1 occupies index 0. An unmatched
group is invalid; a matched empty group is a valid empty string. Losing the match
invalidates every item. Capture guarantees limit const to final.

<!-- runnable-example -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from hgraph import graph, run_graph
from hgraph.operators import matches

@graph
def valid_name(name: str) -> bool:
    return matches(r"^sensor-[0-9]+$", name)

print(run_graph(valid_name, ["sensor-12", "north"]))
```

Output:

```text
[True, False]
```
:::::

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/library.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <iostream>

using namespace hg;
using namespace hg::operators;
using namespace literal;

auto valid_name(wp<TS<string>> name) {
    return matches("^sensor-[0-9]+$", name);
}

int main() {
    const auto result = run_graph(valid_name, {"sensor-12", "north"});
    std::cout << result << '\n';
}
```

Output:

```text
[true, false]
```
:::

:::{tab-item} Build and run

The [C++ example project](../guide/installation.md#c-example-project) builds this code as `main.cpp`.

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/site-packages"
cmake --build build --config Release
```

Run `./build/example` on Linux or macOS, or `build/Release/example.exe` on Windows.
:::
::::
:::::
::::::

## Split and join

To break incoming text into fields, use `split(text, separator, maxsplit=-1)`,
which returns a scalar list of strings. A negative
limit means unlimited splitting. The separator must be nonempty. Leading, trailing,
and adjacent separators produce empty pieces. Splitting and joining preserve bytes.

An explicit `TSL<TS<string>, N>` result requires `N > 0`. It consumes at most `N - 1`
separators and retains the remaining text in the last item. A smaller `maxsplit`
still limits splitting; fewer than `N` pieces raises an evaluation error.

To assemble fields or messages into one string, use `join(values, separator)` on a
scalar list or fixed time series list. It joins items in their current order.
A TSL requires a valid root and valid immediate items. `join(opt(values),
separator)` skips invalid items and treats an invalid root as empty. Optional join
has an ordinary output and evaluates on input changes. Empty input produces an
empty string.

<!-- runnable-example -->
::::::{tab-set}
:sync-group: language

:::::{tab-item} Python
:sync: python

```python
from hgraph import graph, run_graph
from hgraph.operators import join, split

@graph
def path(text: str) -> str:
    return join(split(text, ","), "/")

print(run_graph(path, ["north,wind", "south,solar"]))
```

Output:

```text
['north/wind', 'south/solar']
```
:::::

:::::{tab-item} C++
:sync: cpp

::::{tab-set}

:::{tab-item} Code

```cpp
#include <hg/library.hpp>
#include <hg/node.hpp>
#include <hg/run_graph.hpp>
#include <iostream>

using namespace hg;
using namespace hg::operators;
using namespace literal;

auto path(wp<TS<string>> text) {
    return join(split(text, ","), "/");
}

int main() {
    const auto result = run_graph(path, {"north,wind", "south,solar"});
    std::cout << result << '\n';
}
```

Output:

```text
["north/wind", "south/solar"]
```
:::

:::{tab-item} Build and run

The [C++ example project](../guide/installation.md#c-example-project) builds this code as `main.cpp`.

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/site-packages"
cmake --build build --config Release
```

Run `./build/example` on Linux or macOS, or `build/Release/example.exe` on Windows.
:::
::::
:::::
::::::
