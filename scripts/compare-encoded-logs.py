#!/usr/bin/env python3
"""Compare Server V10.4 and Receiver v0.3.5 TXT summaries for one encoded sample session."""
import argparse
import re
from pathlib import Path

PREFIX = "V10.4 RFB50 caseID=TVNC-ENCODE50-001 "


def records(path, role):
    rows = []
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        if PREFIX not in line or f"role={role} " not in line:
            continue
        rows.append((line, dict(re.findall(r"(\w+)=([^\s]+)", line))))
    return rows


def summary(rows, role, expected):
    matches = [fields for line, fields in rows if " SUMMARY " in line]
    if not matches:
        raise ValueError(f"{role}: missing summary")
    result = matches[-1]
    expected |= dict(result="PASS", reason="complete", callbacks="120", updates="120",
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
    paths = args.parse_args()
    server_rows = records(paths.server, "A11")
    receiver_rows = records(paths.receiver, "A14")
    server = summary(server_rows, "A11", dict(encoded="120", sent="120/120"))
    receiver = summary(receiver_rows, "A14", dict(decoded="120/120", errors="0"))
    for key in ("sessionID", "bitstreamBytes", "bitstreamSHA256"):
        if server[key] != receiver[key]:
            raise ValueError(f"{key} differs between Server and Receiver")
    session = server["sessionID"]
    require_tls(server_rows, session, ("TLS_READY", "TLS1.2", "0x00a8", "runtimeVerified=1"))
    require_tls(receiver_rows, session, ("TLS_STATUS", "TLS1.2", "0x00a8", "ready=1"))
    print(f"ENCODE50 PAIR PASS sessionID={session} encoded=120 sent=120 decoded=120 "
          f"enqueued={receiver.get('enqueued', 'unknown')} bytes={server['bitstreamBytes']}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError) as error:
        raise SystemExit(f"ENCODE50 PAIR FAIL: {error}") from error
