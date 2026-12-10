#!/usr/bin/env python3
"""Confirm that the server and receiver completed the same RFB sample session."""
import re
import sys
from pathlib import Path

FIXTURE_SHA = 'b591eada2a0a3fd0cec31209022bbd3025d78c5fbb4dd2db6d1a95b24a4a92dd'
BITSTREAM_SHA = '752a01b2c9ae0f252c0b330693bcb7deeb1b33517ce88a1686205d3d7c206233'


def summary(path, role, fields):
    lines = Path(path).read_text(encoding='utf-8-sig').splitlines()
    last = [line for line in lines if 'V10.2 RFB50 ' in line and f'role={role} SUMMARY ' in line]
    if not last:
        raise ValueError(f'{role}: thiếu kết quả')
    record = dict(re.findall(r'(\w+)=([^\s]+)', last[-1]))
    common = dict(result='PASS', reason='complete', caseID='TVNC-OH264-50-001', updates='122',
                  fixtureBytes='68298', bitstreamBytes='65370', fixtureSHA256=FIXTURE_SHA,
                  bitstreamSHA256=BITSTREAM_SHA)
    for key, value in (common | fields).items():
        if record.get(key) != value:
            raise ValueError(f'{role}: {key}={record.get(key)}; expected={value}')
    return record['sessionID']


try:
    tls = len(sys.argv) == 4 and sys.argv[3] == "--tls"
    if len(sys.argv) != 3 and not tls:
        raise ValueError('Usage: compare-rfb-sample-logs.py A11.txt A14.txt')
    server = summary(sys.argv[1], 'A11', dict(sent='120/120'))
    receiver = summary(sys.argv[2], 'A14', dict(decoded='120/120', callbacks='120', errors='0',
                                               integrity='1', bitstreamIntegrity='1', network='RFB3.8-TLS' if tls else 'RFB3.8-TCP'))
    if tls:
        server_text = Path(sys.argv[1]).read_text()
        receiver_text = Path(sys.argv[2]).read_text()
        for text, evidence in [(server_text, ['TLS_READY version=TLS1.2 cipher=0x00a8 auth=PSK256 runtimeVerified=1', 'END verified=1 peerProcessed=1']),
                               (receiver_text, ['TLS_STATUS testCaseID=TVNC-TLS50-001 ready=1 version=TLS1.2 cipher=0x00a8', 'END verified=1', 'TLS_RESULT pass=1'])]:
            for marker in evidence:
                if not any(f'sessionID={server} ' in line and marker in line for line in text.splitlines()):
                    raise ValueError('TLS evidence missing for matched session: ' + marker)
    if server != receiver or not re.fullmatch(r'[0-9A-Fa-f-]{36}', server):
        raise ValueError('sessionID của hai log không khớp')
    print(f'RFB50 PAIR PASS sessionID={server} sent=120/120 decoded=120/120')
except (OSError, ValueError, KeyError) as error:
    sys.exit(f'RFB50 PAIR FAIL: {error}')
