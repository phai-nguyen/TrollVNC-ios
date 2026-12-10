#!/usr/bin/env python3
"""Compare the last complete offline run in each exported TXT (A11 and A14)."""
import re
import sys
from pathlib import Path

def latest(path, role):
    lines = Path(path).read_text(encoding='utf-8-sig').splitlines()
    begins = [i for i, line in enumerate(lines) if f'BEGIN role={role} ' in line and 'V10.1 OFFLINE' in line]
    if not begins:
        raise ValueError(f'{role}: missing BEGIN')
    begin = lines[begins[-1]]
    run = re.search(r'runID=(\S+)', begin)[1]
    case = re.search(r'caseID=(\S+)', begin)[1]
    runs = [line for line in lines[begins[-1]:] if f'runID={run} ' in line]
    if not any('negativeChecks=PASS ' in line for line in runs):
        raise ValueError(f'{role}: negative checks missing')
    summaries = [line for line in runs if ' SUMMARY ' in line]
    if len(summaries) != 1:
        raise ValueError(f'{role}: missing or duplicate SUMMARY')
    values = dict(re.findall(r'(\w+)=([^\s]+)', summaries[0]))
    required = dict(result='PASS', integrity='1', bitstreamIntegrity='1', updates='122',
                    decoded='120/120', callbacks='120', errors='0', controls='2',
                    resetAll='1', resetContext='4', ignoredFlagUpdates='1', network='none')
    if any(values.get(k) != v for k, v in required.items()):
        raise ValueError(f'{role}: incomplete/failed run')
    return case, values['fixtureSHA256'], values['bitstreamSHA256']

try:
    if len(sys.argv) != 3:
        raise ValueError('Usage: compare-unified-logs.py A11.txt A14.txt')
    a = latest(sys.argv[1], 'A11')
    b = latest(sys.argv[2], 'A14')
    if a != b or a != ('TVNC-OH264-50-001',
                       'b591eada2a0a3fd0cec31209022bbd3025d78c5fbb4dd2db6d1a95b24a4a92dd',
                       '752a01b2c9ae0f252c0b330693bcb7deeb1b33517ce88a1686205d3d7c206233'):
        raise ValueError('case or bitstream mismatch')
    print(f'PAIR PASS caseID={a[0]} fixtureSHA256={a[1]} bitstreamSHA256={a[2]}')
    print('Both offline decode runs passed. Hardware active, live RFB and latency remain unverified.')
except (ValueError, IndexError, KeyError) as exc:
    sys.exit(f'PAIR FAIL: {exc}')
