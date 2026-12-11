#!/usr/bin/env python3
"""Compare Server V10.4 and Receiver v0.3.5 TXT summaries for one encoded sample session."""
import argparse
import re
from pathlib import Path

ENCODE_PREFIX = "V10.4 RFB50 caseID=TVNC-ENCODE50-001 "
LIVE_PREFIX = "V10.5 RFB50 caseID=TVNC-LIVE50-001 "


def records(path, role, prefix):
    rows = []
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        if prefix not in line or f"role={role} " not in line:
            continue
        rows.append((line, dict(re.findall(r"(\w+)=([^\s]+)", line))))
    return rows


def summary(rows, role, expected, total):
    matches = [fields for line, fields in rows if " SUMMARY " in line]
    if not matches:
        raise ValueError(f"{role}: missing summary")
    result = matches[-1]
    expected |= dict(result="PASS", reason="complete", callbacks=total, updates=total,
                     resets="2", endVerified="1")
    for key, value in expected.items():
        if result.get(key) != value:
            raise ValueError(f"{role}: {key}={result.get(key)}, expected {value}")
    if not re.fullmatch(r"[0-9a-f]{64}", result.get("bitstreamSHA256", "")):
        raise ValueError(f"{role}: invalid Annex B digest")
    if not result.get("bitstreamBytes", "").isdigit() or int(result["bitstreamBytes"]) <= 0:
        raise ValueError(f"{role}: missing Annex B data")
    if not re.fullmatch(r"[0-9A-Fa-f-]{36}", result.get("sessionID", "")):
        raise ValueError(f"{role}: invalid session ID")
    return result


def require_tls(rows, session_id, markers):
    if not any(fields.get("sessionID") == session_id and all(m in line for m in markers)
               for line, fields in rows):
        raise ValueError(f"{session_id}: missing verified TLS evidence")


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("server", type=Path)
    args.add_argument("receiver", type=Path)
    args.add_argument("--live", action="store_true", help="Verify the V10.5 ReplayKit stream.")
    paths = args.parse_args()
    prefix = LIVE_PREFIX if paths.live else ENCODE_PREFIX
    server_rows = records(paths.server, "A11", prefix)
    receiver_rows = records(paths.receiver, "A14", prefix)
    total = "600" if paths.live else "120"
    count = f"{total}/{total}"
    server = summary(server_rows, "A11", dict(encoded=total, sent=count), total)
    receiver = summary(receiver_rows, "A14", dict(decoded=count, errors="0"), total)
    for key in ("sessionID", "bitstreamBytes", "bitstreamSHA256"):
        if server[key] != receiver[key]:
            raise ValueError(f"{key} differs between Server and Receiver")
    session = server["sessionID"]
    require_tls(server_rows, session, ("TLS_READY", "TLS1.2", "0x00a8", "runtimeVerified=1"))
    require_tls(receiver_rows, session, ("TLS_STATUS", "TLS1.2", "0x00a8", "ready=1"))
    if paths.live and not any(
        fields.get("sessionID") == session and "CAPTURE_START ok=1 scope=app-foreground" in line
        for line, fields in server_rows
    ):
        raise ValueError(f"{session}: missing ReplayKit source evidence")
    mode = "LIVE50" if paths.live else "ENCODE50"
    print(f"{mode} PAIR PASS sessionID={session} encoded={total} sent={total} decoded={total} "
          f"enqueued={receiver.get('enqueued', 'unknown')} bytes={server['bitstreamBytes']}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError) as error:
        raise SystemExit(f"ENCODE50 PAIR FAIL: {error}") from error
