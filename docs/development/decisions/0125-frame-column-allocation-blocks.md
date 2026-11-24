# Frame column allocation blocks

Status: accepted

## Decision

Native frame column values use allocation blocks capped at 32 KiB. The utility
default block limit remains 256 KiB.

## Reason

For wide owned joins with 32 payload columns per input, 32 KiB blocks reduced
retained RuntimeGraph PMR memory from 30.46 MB to 21.58 MB with two matches and
from 69.90 MB to 58.84 MB with eight matches. Construction improved from
10.94 ms to 10.26 ms and from 37.09 ms to 34.43 ms, respectively. Eight-match
native summation time increased by 2.5%, and borrowed Arrow export followed by
summation took 11.3% longer. This reduces unused column capacity while keeping
downstream batch and chunk overhead limited.

The [batch-copy design](../../../extensions/frame/docs/design/batch-copy.md)
defines transfer capacity separately from value allocation size.
