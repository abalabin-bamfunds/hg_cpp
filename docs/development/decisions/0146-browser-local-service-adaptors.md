# Browser-local service adaptors

Status: accepted.

Browser queue and sink boundaries use existing service implementations and
clients. `browser::implementation` and root `browser::client` use the normal
`ServiceCatalogue` and service wiring lifecycle.

The browser wiring scope collects adaptor metadata through catalogue
finalization. JavaScript discovers each resolved service instance and its
scalar arguments before graph start. The browser extension owns port conversion
and metadata serialization; core service semantics remain unchanged.

See [browser extension](../design/browser.md) and [graph services](../design/services.md).
