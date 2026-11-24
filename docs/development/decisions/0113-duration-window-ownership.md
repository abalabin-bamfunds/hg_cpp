# Duration window ownership

Status: accepted

`to_window()` owns duration history and its timed schedule. Ordinary output
APIs cannot construct or mutate duration history. This is required to expire
observations while the source is silent and to cancel pending work when the
owning graph stops. References and composed outputs reuse the owner's history
and schedule.

The restriction belongs to output operations. Graph compilation applies normal
type checks without recognizing particular producers.

Duration readiness measures elapsed time from the first observation after
initialization or explicit clear. Completed warmup persists through empty
intervals. This is required to distinguish initial readiness from a window
that contains no recent observations.

The [TSW design](../design/time-series-window.md) defines expiry boundaries,
reset order, readiness notifications, and supported output operations.
