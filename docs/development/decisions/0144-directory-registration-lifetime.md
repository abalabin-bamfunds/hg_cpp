# Directory registration lifetime

Status: accepted

The directory implements registration and discovery as ordinary remote services
in one multiservice graph. Publisher registrations belong to their service
clients. Remote stub removal withdraws those clients when their connection closes.
This is required to reuse the existing service lifetime and transport failure
detection without adding directory-specific leases or heartbeats.

Each service identity selects the publisher whose address became valid first.
The selection remains stable while that address stays valid. Other publishers
provide failover. Registration and discovery proxies resend their current
requests after reconnect so a restarted directory can rebuild its entries and
answer existing consumers.

The interfaces and selection rules are defined in
[service discovery](../design/services.md#discovery).
