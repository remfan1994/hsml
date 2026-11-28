#!/usr/bin/env python3
"""Inject a sync failure before and after publication; no real disk fault needed."""
import os
from pathlib import Path
import pwd
import socket
import subprocess
import sys
import tempfile
import time

binary=str(Path(sys.argv[1]).resolve())

def demote():
    if os.getuid()==0:
        p=pwd.getpwnam('nobody')
        os.setgroups([]); os.setgid(p.pw_gid); os.setuid(p.pw_uid)

for mode in ('file','directory'):
    with tempfile.TemporaryDirectory(prefix='hsml-sync-') as tmp:
        base=Path(tmp); base.chmod(0o755)
        site=base/'site'; site.mkdir(mode=0o755)
        (site/'index.hsml').write_text('<p>Test</p>')
        spool=base/'spool'; spool.mkdir(mode=0o700)
        if os.getuid()==0:
            p=pwd.getpwnam('nobody'); os.chown(spool,p.pw_uid,p.pw_gid)
        with socket.socket() as sock:
            sock.bind(('127.0.0.1',0)); port=sock.getsockname()[1]
        env=dict(os.environ,HSML_TEST_FAIL_SYNC=mode)
        proc=subprocess.Popen([binary,'-r',str(site),'-s',str(spool),'-p',str(port),'-q'],env=env,preexec_fn=demote,stderr=subprocess.PIPE)
        try:
            for _ in range(100):
                if proc.poll() is not None: raise AssertionError(proc.stderr.read())
                try:
                    conn=socket.create_connection(('127.0.0.1',port),timeout=1); break
                except OSError: time.sleep(.02)
            else: raise AssertionError('startup timeout')
            with conn:
                data=b'a=b'
                conn.sendall(b'POST /submit HSML/1.0\r\nHost: 127.0.0.1\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: 3\r\n\r\n'+data)
                conn.shutdown(socket.SHUT_WR)
                response=b''
                while True:
                    part=conn.recv(8192)
                    if not part: break
                    response+=part
            assert response.startswith(b'HSML/1.0 500 '), response
            records=list(spool.glob('submission-*'))
            assert not list(spool.glob('.tmp-*'))
            if mode=='file': assert not records,records
            else: assert len(records)==1 and records[0].read_bytes()==data,records
        finally:
            proc.terminate(); _,err=proc.communicate(timeout=5)
            assert proc.returncode==0,err
        print('PASS: '+mode+' sync failure reports 500; '+('no record published' if mode=='file' else 'published record retained, no false receipt'))
