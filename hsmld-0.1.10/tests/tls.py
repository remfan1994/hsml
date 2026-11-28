#!/usr/bin/env python3
"""Exercise both real programs and the native TLS boundary, with disposable certificates."""
import os
import pwd
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

SERVER, BROWSER = (str(Path(p).resolve()) for p in sys.argv[1:])
count = 0

def check(condition, label):
    global count
    assert condition, label
    count += 1
    print('PASS:', label, flush=True)

def demote():
    if os.getuid() == 0:
        acct = pwd.getpwnam('nobody')
        os.setgroups([]); os.setgid(acct.pw_gid); os.setuid(acct.pw_uid)

def owned(path, mode):
    if os.getuid() == 0:
        acct = pwd.getpwnam('nobody')
        os.chown(path, acct.pw_uid, acct.pw_gid)
    path.chmod(mode)

def free_port():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0)); return s.getsockname()[1]

def openssl(*args):
    subprocess.run(['openssl', *map(str,args)], check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL, timeout=15)

with tempfile.TemporaryDirectory(prefix='hsml-tls-') as tmp:
    base = Path(tmp); base.chmod(0o755)
    root = base/'site'; root.mkdir()
    spool = base/'spool'; spool.mkdir(); owned(spool, 0o700)
    ca = base/'ca.pem'; cakey = base/'ca.key'; cert = base/'server.pem'; key = base/'server.key'
    config = base/'cert.cnf'
    config.write_text('[req]\ndistinguished_name=dn\n[dn]\n[ca_ext]\nbasicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\n[leaf]\nbasicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature,keyEncipherment\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:localhost,IP:127.0.0.1\n[wrong]\nbasicConstraints=critical,CA:FALSE\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:wrong.example\n')
    openssl('req','-x509','-newkey','rsa:2048','-nodes','-days','2','-subj','/CN=HSML Test CA','-config',config,'-extensions','ca_ext','-keyout',cakey,'-out',ca)
    openssl('req','-new','-newkey','rsa:2048','-nodes','-subj','/CN=localhost','-config',config,'-keyout',key,'-out',base/'request.pem')
    for leaf, ext, days in [(cert,'leaf','2'),(base/'wrong.pem','wrong','2'),(base/'expired.pem','leaf','0')]:
        openssl('x509','-req','-in',base/'request.pem','-CA',ca,'-CAkey',cakey,'-CAcreateserial','-days',days,'-extfile',config,'-extensions',ext,'-out',leaf)
    owned(key,0o600)
    for file in (cert,ca,base/'wrong.pem',base/'expired.pem'): file.chmod(0o644)
    page = b'<title>TLS test</title><p>Encrypted HSML</p><a href="sub/">Next</a>'
    (root/'index.hsml').write_bytes(page)
    (root/'sub').mkdir(); (root/'sub'/'index.hsml').write_bytes(b'<p>Native redirect</p>')
    big = b'<pre>'+b'A'*79+b'\n'+(b'0123456789'*7+b'\n')*3000+b'END-OF-LARGE-RECORD</pre>'
    (root/'large.hsml').write_bytes(big)
    (root/'form.hsml').write_bytes(b'<title>Server form test</title><h1>Server form test</h1><form action="/submit" method="post"><input name="message" value="Hello world"><input type="hidden" name="tag" value="one"><input type="hidden" name="tag" value="two"><input type="submit" name="go" value="Send"></form>')
    (root/'upload.hsml').write_bytes(b'<title>Server upload test</title><form action="/submit" method="post" enctype="multipart/form-data"><input name="tag" value="one"><input type="file" name="upload"><input type="submit" name="go" value="Send"></form>')
    upload = bytes(range(256))*300; (base/'upload.bin').write_bytes(upload)
    ctx = ssl.create_default_context(cafile=str(ca)); ctx.minimum_version=ssl.TLSVersion.TLSv1_2
    env = dict(os.environ, HSML_CA_FILE=str(ca), https_proxy='http://127.0.0.1:1', HTTPS_PROXY='http://127.0.0.1:1', NO_PROXY='', no_proxy='', XDG_CONFIG_HOME=str(base))
    def args(port, chain=cert, private=key, secure=True, collect=True, workers=4):
        return [SERVER,'-r',str(root),'-p',str(port),'-n',str(workers),'-t','2','-w','4','-q']+(['-C',str(chain),'-K',str(private)] if secure else [])+(['-s',str(spool)] if collect else [])
    def start(**opts):
        port=free_port(); proc=subprocess.Popen(args(port,**opts),stderr=subprocess.PIPE,preexec_fn=demote)
        for _ in range(100):
            if proc.poll() is not None: raise RuntimeError(proc.stderr.read())
            try:
                with socket.create_connection(('127.0.0.1',port),timeout=.2): return proc,port
            except OSError: time.sleep(.03)
        proc.kill(); raise RuntimeError('listener not ready')
    def stop(proc):
        proc.terminate(); _,err=proc.communicate(timeout=6)
        check(proc.returncode==0 and b'AddressSanitizer' not in err and b'runtime error:' not in err,'clean TLS server shutdown')
    def browser(url, trusted=True, source=True):
        e=env.copy()
        if not trusted: e.pop('HSML_CA_FILE')
        return subprocess.run([BROWSER,'--source' if source else '--dump',url],env=e,capture_output=True,timeout=18)
    def request(port, path='/', method='GET', context=ctx, payload=None):
        with socket.create_connection(('127.0.0.1',port),timeout=5) as raw:
            with context.wrap_socket(raw,server_hostname='localhost') as conn:
                line=('%s %s HSML/1.0\r\nHost: localhost:%d\r\n' %(method,path,port)).encode()
                if payload is not None: line+=b'Content-Type: application/x-www-form-urlencoded\r\nContent-Length: '+str(len(payload)).encode()+b'\r\n'
                conn.sendall(line+b'\r\n'+(payload or b'')); out=b''
                while True:
                    part=conn.recv(8192)
                    if not part: break
                    out+=part
                return conn.version(),out
    def reject(cmd,label):
        p=subprocess.run(cmd,preexec_fn=demote,capture_output=True,timeout=4)
        check(p.returncode!=0,label)
    reject([SERVER,'-r',str(root),'-C',str(cert)],'incomplete TLS configuration fails startup')
    key.chmod(0o644); reject(args(free_port()),'shared private key mode rejected'); key.chmod(0o600)
    inside=root/'key.pem'; inside.write_bytes(key.read_bytes()); owned(inside,0o600)
    reject(args(free_port(),private=inside),'private key inside document root rejected'); inside.unlink()
    link=base/'key-link'; link.symlink_to(key)
    reject(args(free_port(),private=link),'symlink private key rejected')
    hard=base/'key-hard'; os.link(key,hard); reject(args(free_port()),'hardlinked private key rejected'); hard.unlink()
    reject(args(free_port(),private=base/'missing.key'),'missing private key rejected')
    reject(args(free_port(),chain=base/'missing.pem'),'missing certificate rejected')
    other=base/'other.key'; other.write_bytes(cakey.read_bytes()); owned(other,0o600)
    reject(args(free_port(),private=other),'certificate/private key mismatch rejected')
    reject(args(free_port())+['-a','0.0.0.0'],'public form collector still rejected even with TLS')
    proc,port=start()
    try:
        url=f'hsmls://localhost:{port}'
        result=browser(url+'/'); check(result.returncode==0 and b'Encrypted HSML' in result.stdout,'verified DNS certificate and actual native client; ignores HTTP proxy')
        result=browser(f'HSMLS://127.0.0.1:{port}/'); check(result.returncode==0 and b'Encrypted HSML' in result.stdout,'verified IP SAN and uppercase scheme')
        result=browser(url+'/large.hsml'); check(result.returncode==0 and b'END-OF-LARGE-RECORD' in result.stdout,'large native TLS transfer including buffered records')
        result=browser(url+'/sub'); check(result.returncode==0 and b'Native redirect' in result.stdout,'relative directory redirect stays encrypted')
        result=browser(url+'/',trusted=False); check(result.returncode!=0 and not result.stdout,'untrusted certificate rejected')
        result=browser(f'hsml://localhost:{port}/'); check(result.returncode!=0 and b'Encrypted HSML' not in result.stdout,'plaintext client cannot retrieve TLS listener')
        with socket.create_connection(('127.0.0.1',port),timeout=5) as sock:
            sock.sendall(b'GET / HSML/1.0\r\nHost: localhost\r\n\r\n')
            try: data=sock.recv(4096)
            except ConnectionResetError: data=b''
            check(b'HSML/1.0' not in data and page not in data,'TLS listener never answers plaintext')
        ctx12=ssl.create_default_context(cafile=str(ca)); ctx12.minimum_version=ctx12.maximum_version=ssl.TLSVersion.TLSv1_2
        v,data=request(port,context=ctx12); check(v=='TLSv1.2' and data.endswith(page),'TLS 1.2 interoperability')
        if ssl.HAS_TLSv1_3:
            ctx13=ssl.create_default_context(cafile=str(ca)); ctx13.minimum_version=ctx13.maximum_version=ssl.TLSVersion.TLSv1_3
            v,data=request(port,context=ctx13); check(v=='TLSv1.3' and data.endswith(page),'TLS 1.3 interoperability')
        ctx11=ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT); ctx11.check_hostname=False; ctx11.verify_mode=ssl.CERT_NONE
        import warnings
        with warnings.catch_warnings():
            warnings.simplefilter('ignore',DeprecationWarning)
            ctx11.minimum_version=ctx11.maximum_version=ssl.TLSVersion.TLSv1_1
        ctx11.set_ciphers('ALL:@SECLEVEL=0')
        try: request(port,context=ctx11)
        except (ssl.SSLError,ConnectionResetError): check(True,'obsolete TLS 1.1 rejected (client or server policy)')
        else: raise AssertionError('obsolete TLS accepted')
        v,data=request(port,method='HEAD'); check(data.endswith(b'\r\n\r\n') and b'200 OK' in data,'encrypted HEAD framing')
        v,data=request(port,'/submit','POST',payload=b'field=a&field=b'); check(b'201 Created' in data,'encrypted native POST collected')
        check(any(p.read_bytes()==b'field=a&field=b' for p in spool.glob('submission-*.txt')),'POST exact encoded bytes preserved')
        # Real PTY test: both normal and multipart form submissions, cancellation and no replay.
        subprocess.run([sys.executable,str(Path(__file__).with_name('browser-form.py')),BROWSER,str(port),tmp],env=dict(env,HSML_TEST_SCHEME='hsmls'),check=True,timeout=35)
        saved=[p.read_bytes() for p in spool.glob('submission-*')]
        check(len(saved)==3 and any(upload in b for b in saved),'real browser TLS form and binary multipart submission; cancellation and no replay')
        # An incomplete handshake must not hold a worker indefinitely.
        with socket.create_connection(('127.0.0.1',port),timeout=5) as sock:
            starttime=time.monotonic()
            check(sock.recv(1)==b'' and time.monotonic()-starttime<4,'idle TLS handshake bounded by request deadline')
        check(browser(url+'/').returncode==0,'normal request after handshake timeout')
    finally: stop(proc)
    proc,port=start(chain=base/'wrong.pem',collect=False)
    try:
        r=browser(f'hsmls://localhost:{port}/'); check(r.returncode!=0 and not r.stdout,'trusted chain with wrong DNS identity rejected')
        r=browser(f'hsmls://127.0.0.1:{port}/'); check(r.returncode!=0 and not r.stdout,'trusted chain with wrong IP identity rejected')
    finally: stop(proc)
    proc,port=start(chain=base/'expired.pem',collect=False)
    try:
        r=browser(f'hsmls://localhost:{port}/'); check(r.returncode!=0 and not r.stdout,'expired certificate rejected')
    finally: stop(proc)
    # Verify the project-selected default port where it is free. Bind probe
    # is not a reservation; another process racing the test causes failure.
    try:
        with socket.socket() as probe: probe.bind(('127.0.0.1',48781))
    except OSError:
        print('SKIP: default TLS port 48781 in use')
    else:
        proc=subprocess.Popen([SERVER,'-r',str(root),'-C',str(cert),'-K',str(key),'-q'],stderr=subprocess.PIPE,preexec_fn=demote)
        try:
            for _ in range(100):
                if proc.poll() is not None: raise RuntimeError(proc.stderr.read())
                try:
                    with socket.create_connection(('127.0.0.1',48781),timeout=.2): break
                except OSError: time.sleep(.03)
            else: raise AssertionError('default listener not ready')
            r=browser('hsmls://localhost/'); check(r.returncode==0 and b'Encrypted HSML' in r.stdout,'native TLS default port 48781')
        finally: stop(proc)
    proc,port=start(secure=False,collect=False)
    try:
        r=browser(f'hsmls://127.0.0.1:{port}/'); check(r.returncode!=0 and b'Encrypted HSML' not in r.stdout,'TLS client cannot fall back to plaintext listener')
    finally: stop(proc)
    # A deliberately nonconforming TLS peer sends a downgrade redirect.
    ctx_server=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); ctx_server.load_cert_chain(str(cert),str(key))
    with socket.socket() as listener:
        listener.bind(('127.0.0.1',0)); listener.listen(1); port=listener.getsockname()[1]
        def redirect_peer():
            raw,_=listener.accept()
            with ctx_server.wrap_socket(raw,server_side=True) as conn:
                data=b''
                while b'\r\n\r\n' not in data: data+=conn.recv(4096)
                assert data.startswith(b'GET / HSML/1.0\r\n'),data
                conn.sendall(b'HSML/1.0 301 Moved\r\nContent-Type: text/plain\r\nContent-Length: 0\r\nLocation: hsml://127.0.0.1:1/\r\n\r\n')
        thread=threading.Thread(target=redirect_peer,daemon=True); thread.start()
        r=browser(f'hsmls://localhost:{port}/'); thread.join(5)
        check(r.returncode!=0 and b'downgrade' in r.stderr and not thread.is_alive(),'native encrypted redirect cannot downgrade to hsml')
print('PASS: %d native TLS assertions' % count)
