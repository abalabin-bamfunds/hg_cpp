import sys

import hgraph as hg
from hg_frame import Frame, NativeFrame, TSF


assert not any(
    module.partition(".")[0] in {"pyarrow", "pandas", "polars"}
    for module in sys.modules
)


@hg.schema
class Quote:
    bid: float


@hg.compute_node
def native_frame_default(value: hg.TS[Frame[Quote]]) -> hg.TS[int]:
    return value.value.size


try:

    @hg.compute_node(frame="arrow")
    def arrow_frame(value: hg.TS[Frame[Quote]]) -> hg.TS[int]:
        return value.value.num_rows

except ImportError:
    pass
else:
    raise AssertionError("the Arrow frame option was accepted without Arrow support")
