#!/usr/bin/env python3
"""Ensure TLS pair verification cannot accept plain TCP or unconfirmed sessions."""
from pathlib import Path
import subprocess
import sys
import tempfile
root=Path(__file__).resolve().parents[1]
session='C56A3D6A-466A-446A-A15C-A54790FFF34E'
prefix=f'V10.2 RFB50 caseID=TVNC-OH264-50-001 sessionID={session} '
common='SUMMARY result=PASS reason=complete updates=122 fixtureBytes=68298 bitstreamBytes=65370 fixtureSHA256=b591eada2a0a3fd0cec31209022bbd3025d78c5fbb4dd2db6d1a95b24a4a92dd bitstreamSHA256=752a01b2c9ae0f252c0b330693bcb7deeb1b33517ce88a1686205d3d7c206233 '
a=prefix+'role=A11 '+common+'sent=120/120\n'
b=prefix+'role=A14 '+common+'decoded=120/120 callbacks=120 errors=0 integrity=1 bitstreamIntegrity=1 network=RFB3.8-TCP\n'
with tempfile.TemporaryDirectory() as tmp:
 s=Path(tmp)/'server';r=Path(tmp)/'receiver'
 def check(left,right,tls,expected):
  s.write_text(left);r.write_text(right)
  args=[sys.executable,str(root/'scripts/compare-rfb-sample-logs.py'),str(s),str(r)]
  result=subprocess.run(args+(['--tls'] if tls else []),capture_output=True,text=True)
  assert (result.returncode==0)==expected,(result.stdout,result.stderr)
 check(a,b,False,True);check(a,b,True,False)
 at=a+prefix+'TLS_READY version=TLS1.2 cipher=0x00a8 auth=PSK256 runtimeVerified=1\n'+prefix+'END verified=1 peerProcessed=1\n'
 bt=b.replace('network=RFB3.8-TCP','network=RFB3.8-TLS')+prefix+'TLS_STATUS testCaseID=TVNC-TLS50-001 ready=1 version=TLS1.2 cipher=0x00a8\n'+prefix+'END verified=1\n'+prefix+'TLS_RESULT pass=1\n'
 check(at,bt,True,True);check(at,bt.replace('END verified=1','END verified=0'),True,False)
 check(at,bt.replace('TLS_RESULT pass=1','TLS_RESULT pass=0'),True,False)
 check(at,bt.replace('cipher=0x00a8','cipher=0x0000'),True,False)
 # Valid TLS evidence attached to a different session cannot repair this summary.
 check(at,bt.replace(prefix+'TLS_STATUS',prefix.replace(session,'00000000-0000-0000-0000-000000000000')+'TLS_STATUS'),True,False)
print('Log comparator PASS: legacy TCP, TLS, wrong cipher, failed/missing END, foreign-session evidence')
