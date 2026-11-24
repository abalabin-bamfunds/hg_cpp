# Reference lifetime retention

Status: accepted

## Context

Provider-wide scans made item release proportional to every cached representation
and inferred ownership from notification records. The inference confused stored
references with external consumers.

## Decision

Use immediate-use counts on item references and representations. Each reference
retains its parent only while it has at least one retained use. Use the selected
reference's dependency records to retire dependent representations. Internal
representation observers do not acquire separate retentions because their
dependent representation is retired with its source; external consumers retain
the selected reference and its parent chain.

## Consequences

Item release follows local ownership and dependency state instead of scanning
the provider's representation list. See [time-series reference lifetime
retention](../design/time-series-references.md#lifetime-retention).
