# SPDX-License-Identifier: GPL-2.0-only
import runpy
from pathlib import Path

bounds = runpy.run_path(str(Path(__file__).parents[1]/"scripts"/"measure-submit.py"))["bounds"]
s = {"pushAck": {"3": dict(refresh="0", reserveToAckMs="50", receiverHoldUs="8000")},
     "framePath": {"3": dict(payload="567", capToReserveMs="15", capToWireMs="31")}}
r = {"push": {"3": dict(payload="567", frame="42", serverMs="15")},
     "framePath": {"3": dict(submitted="1", frame="42", bytes="567", bodyMs="3", readToSubmitMs="8")}}
assert list(bounds(s, r)) == [("3", "capture", 41.98, 68.02)]
for field, value in [("submitted","0"), ("bytes","888"), ("frame","1"), ("bodyMs","nan")]:
    row = r["framePath"]["3"]
    previous = row[field]
    row[field] = value
    assert not list(bounds(s, r))
    row[field] = previous
s["framePath"]["3"] = None
assert not list(bounds(s, r))
s["framePath"].clear()
assert list(bounds(s, r)) == [("3", "reserve", 25.98, 53.02)]
s["pushAck"]["3"]["refresh"] = "1"
assert not list(bounds(s, r))
print("PASS capture and reserve bounds, mismatched/ambiguous frames, UI failure and refresh")
