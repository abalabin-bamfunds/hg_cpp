# Remote reconnect policies

Remote registration selects reply retention and request resend independently at
wiring time. Neither behavior is enabled by default. This lets a graph keep its
last reply without repeating work that has external effects.

Retaining a reply also retains its decoder graph while any current client selects
its output. Each client switches its reply reference when its replacement reply
becomes valid. This is required to keep the referenced storage alive. Switching
the reply reference replaces collections without copying or merging their values.

Without request resend, a client waits for a new request tick after reconnect.
Activating its request reference supplies the full current value to the new
encoder before later deltas. This is required to give collection deltas a complete
initial value. Changes made while disconnected do not activate the request.
Pending requests are sent on the first connection with either policy.

See [remote services](../design/services.md#remote-requestreply-services) for the
lifecycle and [service registration](../../user/reference/services.md#remote-requestreply-implementations)
for the API.
