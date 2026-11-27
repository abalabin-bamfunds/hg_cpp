"""Graph operators."""

from ._hg import operators as _native


DivideByZero = _native.DivideByZero


class CmpResult:
    """Integer comparison results returned by cmp_()."""

    LT = -1
    EQ = 0
    GT = 1


add = _native.add
sub = _native.sub
mul = _native.mul
substr = _native.substr
lower = _native.lower
upper = _native.upper
casefold = _native.casefold
str_ = _native.str_
format_ = _native.format_
print_ = _native.print_
log_ = _native.log_
matches = _native.matches
replace = _native.replace
match_ = _native.match_
split = _native.split
join = _native.join
div = _native.div
divmod = _native.divmod
floordiv = _native.floordiv
ln = _native.ln
mod = _native.mod
pow = _native.pow
lshift = _native.lshift
rshift = _native.rshift
round = _native.round
sign = _native.sign
convert = _native.convert
cast = _native.cast
downcast = _native.downcast
serialise = _native.serialise
deserialise = _native.deserialise
combine = _native.combine
copy_with = _native.copy_with
collect = _native.collect
emit = _native.emit
pos = _native.pos
neg = _native.neg
abs = _native.abs
invert = _native.invert
eq = _native.eq
ne = _native.ne
lt = _native.lt
le = _native.le
gt = _native.gt
ge = _native.ge
and_ = _native.and_
or_ = _native.or_
not_ = _native.not_
valid = _native.valid
all_valid = _native.all_valid
assert_ = _native.assert_
null_sink = _native.null_sink
stop_engine = _native.stop_engine
count = _native.count
sample = _native.sample
dedup = _native.dedup
if_ = _native.if_
filter_ = _native.filter_
until_true = _native.until_true
freeze = _native.freeze
gate = _native.gate
batch = _native.batch
union = _native.union
intersection = _native.intersection
difference = _native.difference
symmetric_difference = _native.symmetric_difference
merge = _native.merge
race = _native.race
route_by_index = _native.route_by_index
if_true = _native.if_true
take = _native.take
drop = _native.drop
step = _native.step
slice_ = _native.slice_
if_then_else = _native.if_then_else
if_cmp = _native.if_cmp
lag = _native.lag
cmp_ = _native.cmp_
last_modified_time = _native.last_modified_time
modified = _native.modified
last_modified_wall_clock_time = _native.last_modified_wall_clock_time
in_range = _native.in_range
elapsed = _native.elapsed
diff = _native.diff
clip = _native.clip
ewma = _native.ewma
random = _native.random
delay = _native.delay
schedule = _native.schedule
throttle = _native.throttle
debounce = _native.debounce
timeout = _native.timeout
resample = _native.resample
to_window = _native.to_window
sums = _native.sums
mins = _native.mins
maxs = _native.maxs
means = _native.means
len_ = _native.len_
sum_ = _native.sum_
min_ = _native.min_
max_ = _native.max_
mean = _native.mean
all_ = _native.all_
any_ = _native.any_
filter_by = _native.filter_by
contains_ = _native.contains_
is_empty = _native.is_empty
keys_ = _native.keys_
values = _native.values
index_of = _native.index_of
keys_where_true = _native.keys_where_true
bit_or = _native.bit_or
bit_and = _native.bit_and
bit_xor = _native.bit_xor
rekey = _native.rekey
partition = _native.partition
unpartition = _native.unpartition
flip = _native.flip
flip_keys = _native.flip_keys
collapse_keys = _native.collapse_keys
uncollapse_keys = _native.uncollapse_keys
const_ = _native.const_
default = _native.default_
default_ = default
nothing = _native.nothing
getitem = _native.getitem
getattr = _native.getattr

__all__ = [
    "abs",
    "CmpResult",
    "DivideByZero",
    "RangeClosed",
    "all_valid",
    "assert_",
    "add",
    "and_",
    "clip",
    "const_",
    "contains_",
    "union",
    "intersection",
    "difference",
    "symmetric_difference",
    "is_empty",
    "keys_",
    "values",
    "index_of",
    "keys_where_true",
    "bit_or",
    "bit_and",
    "bit_xor",
    "rekey",
    "partition",
    "unpartition",
    "flip",
    "flip_keys",
    "collapse_keys",
    "uncollapse_keys",
    "convert",
    "cast",
    "serialise",
    "deserialise",
    "combine",
    "copy_with",
    "collect",
    "count",
    "default",
    "default_",
    "debounce",
    "delay",
    "dedup",
    "dispatch",
    "diff",
    "drop",
    "elapsed",
    "in_range",
    "div",
    "divmod",
    "eq",
    "ewma",
    "floordiv",
    "feedback",
    "filter_by",
    "filter_",
    "freeze",
    "if_",
    "invert",
    "if_true",
    "gate",
    "batch",
    "emit",
    "format_",
    "ge",
    "getattr",
    "getitem",
    "if_then_else",
    "if_cmp",
    "cmp_",
    "gt",
    "le",
    "lower",
    "lag",
    "last_modified_time",
    "last_modified_wall_clock_time",
    "len_",
    "log_",
    "ln",
    "lshift",
    "lt",
    "map",
    "try_except",
    "merge",
    "race",
    "random",
    "match_",
    "matches",
    "modified",
    "max_",
    "mesh",
    "maxs",
    "mean",
    "all_",
    "any_",
    "means",
    "min_",
    "mins",
    "mod",
    "mul",
    "ne",
    "neg",
    "not_",
    "null_sink",
    "nothing",
    "or_",
    "pow",
    "rshift",
    "print_",
    "replace",
    "pos",
    "reduce",
    "round",
    "sign",
    "resample",
    "route_by_index",
    "sample",
    "schedule",
    "casefold",
    "sub",
    "substr",
    "str_",
    "sum_",
    "step",
    "stop_engine",
    "slice_",
    "take",
    "switch_",
    "split",
    "join",
    "sums",
    "throttle",
    "timeout",
    "to_window",
    "until_true",
    "upper",
    "valid",
]
