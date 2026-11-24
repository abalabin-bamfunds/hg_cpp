# Dynamic delay ordering

Scalar and time-series durations share the retained-tick implementation.
Time-series durations are sampled on input events. Retained deadlines strictly
increase by at least the minimum tick interval. This is required to preserve
separate events and collection-delta order when the requested duration decreases.

The duration input is passive and optional. This is required to release retained
events while the duration is invalid, without creating events on duration changes.

See the [delay reference](../../user/reference/library-time.md#delay) for the
public behavior.
