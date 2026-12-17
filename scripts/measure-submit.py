#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Estimate latency bounds for sampled TVP1 frames in one matched pair of logs.

No clock sync or symmetric network assumption. End is successful enqueue,
not physical presentation. V10.27 has no capture stamp, so starts at reserve.
"""
import argparse
import csv
import math
import re
import sys
from collections import defaultdict


def read(path, client=None):
    traces = defaultdict(dict)
    with open(path, encoding="utf-8", errors="replace") as stream:
        for line in stream:
            if "RFB50 " not in line:
                continue
            fields = dict(re.findall(r"(\w+)=(\S+)", line))
            if client and fields.get("client") != client:
                continue
            phase, seq = fields.get("phase"), fields.get("seq")
            if not seq or phase not in ("framePath", "push", "pushAck"):
                continue
            if seq in traces[phase]:
                traces[phase][seq] = None  # ambiguous after reconnection
            else:
                traces[phase][seq] = fields
    return traces


def bounds(server, receiver):
    for seq, ack in server["pushAck"].items():
        submit = receiver["framePath"].get(seq)
        push = receiver["push"].get(seq)
        if not ack or not submit or not push or ack.get("refresh") != "0":
            continue
        if submit.get("submitted") != "1" or push.get("payload") != submit.get("bytes"):
            continue
        if push.get("frame") != submit.get("frame"):
            continue
        if seq in server["framePath"]:
            trace = server["framePath"][seq]
            if not trace or trace.get("payload") != submit.get("bytes"):
                continue
        else:
            trace = {}
        try:
            # Total from the Receiver header callback to successful UI enqueue.
            local = float(submit["bodyMs"]) + float(submit["readToSubmitMs"])
            hold = int(ack["receiverHoldUs"]) / 1000
            elapsed = float(ack["reserveToAckMs"])
            service = float(push["serverMs"])
            before = float(trace.get("capToReserveMs", -1))
            wire = float(trace.get("capToWireMs", -1))
        except (KeyError, ValueError):
            continue
        if not all(map(math.isfinite, (local, hold, elapsed, service, before, wire))):
            continue
        if hold <= 0 or service < 0 or local + 0.02 < hold:
            continue
        if before >= 0 and wire >= before + service - 0.01:
            start = "capture"
        else:
            start, before, wire = "reserve", 0, service
        # Forward transit cannot be negative. The receiver sends its ACK
        # before enqueue. Removing receiver hold still includes the ACK path.
        low = wire + local
        high = before + elapsed - hold + local
        if low <= high + 0.02:
            yield seq, start, round(max(0, low-0.02), 3), round(high+0.02, 3)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("server")
    parser.add_argument("receiver")
    parser.add_argument("--client", required=True, help="one Server client ID")
    args = parser.parse_args()
    writer = csv.writer(sys.stdout)
    writer.writerow(("seq", "start", "minToSubmitMs", "maxToSubmitMs"))
    writer.writerows(bounds(read(args.server, args.client), read(args.receiver)))
