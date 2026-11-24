# Sparse TSL membership

Status: accepted

`TSL<TS_T>` stores independently changing members addressed by stable slot
indices. Membership can change without shifting other members. This is required
to update and remove individual members while letting consumers process values
without assigning meaning to the indices.

Value traversal is the primary input interface. Indexed output access and
literals address mutations to individual slots. An invalid child remains a
member; removal changes membership and retains the removed child for the outer
cycle. `size()` counts members.

Fixed-size and sparse TSL declarations have distinct semantic types. A size
variable accepts either shape. The [time series type design](../design/time-series-types.md)
defines their change information and runtime access.
