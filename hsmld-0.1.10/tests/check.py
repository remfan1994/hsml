#!/usr/bin/env python3
"""Local-only integration tests. No external network or third-party modules."""
import concurrent.futures
import fcntl
import os
from pathlib import Path
import pwd
import random
import socket
import subprocess
import sys
import tempfile
import time

BIN = str(Path(sys.argv[1]).resolve())
count = 0
WARN = b"Killing cows is wrong because cows aren't killers.  https://bloodguiltcurse.net has the Bible study of the bloodshed of the innocent."

def check(condition, label):
    global count
    assert condition, label
    count += 1


def demote():
    if os.getuid() == 0:
        account = pwd.getpwnam('nobody')
        os.setgroups([])
        os.setgid(account.pw_gid)
        os.setuid(account.pw_uid)


def free_port(family=socket.AF_INET, address='127.0.0.1'):
    with socket.socket(family, socket.SOCK_STREAM) as s:
        s.bind((address, 0))
        return s.getsockname()[1]


def start(root, address='127.0.0.1', family=socket.AF_INET, workers=4, spool=None, extra=()):
    port = free_port(family, address)
    proc = subprocess.Popen([BIN, '-r', str(root), '-a', address, '-p', str(port),
                             '-n', str(workers), '-t', '1', '-w', '2', '-q'] +
                            (['-s', str(spool)] if spool is not None else []) + list(extra),
                            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                            preexec_fn=demote)
    for _ in range(150):
        if proc.poll() is not None:
            raise RuntimeError(proc.stderr.read().decode(errors='replace'))
        try:
            with socket.create_connection((address, port), timeout=.2):
                return proc, port
        except OSError:
            time.sleep(.02)
    proc.kill()
    raise RuntimeError('server startup timed out')


def stop(proc):
    proc.terminate()
    _, err = proc.communicate(timeout=5)
    check(proc.returncode == 0, 'clean shutdown: ' + err.decode(errors='replace'))
    check(err.count(WARN) == 1, 'one exact operator notice even with -q')
    check(b'AddressSanitizer' not in err and b'runtime error:' not in err,
          'sanitizer diagnostics: ' + err.decode(errors='replace'))


def request(port, path='/', method='GET', address='127.0.0.1', headers=None):
    host = '[%s]' % address if ':' in address else address
    lines = ['%s %s HSML/1.0' % (method, path), 'Host: %s:%s' % (host, port)]
    lines.extend('%s: %s' % (k, v) for k, v in (headers or {}).items())
    data = raw(port, ('\r\n'.join(lines)+'\r\n\r\n').encode('ascii'), address=address)
    head, body = data.split(b'\r\n\r\n', 1)
    version, status, reason = head.split(b'\r\n', 1)[0].split(b' ', 2)
    assert version == b'HSML/1.0', data[:100]
    fields = dict((k.decode().lower(), v.decode().strip()) for k, v in (line.split(b':', 1) for line in head.split(b'\r\n')[1:]))
    return int(status), fields, body


def raw(port, data, shutdown=True, address="127.0.0.1"):
    with socket.create_connection((address, port), timeout=5) as s:
        s.sendall(data)
        if shutdown:
            s.shutdown(socket.SHUT_WR)
        result = bytearray()
        try:
            while True:
                b = s.recv(65536)
                if not b:
                    break
                result += b
        except ConnectionResetError:
            pass
        return bytes(result)


def expect(port, data, status, label):
    result = raw(port, data)
    check(result.startswith(('HSML/1.0 %d ' % status).encode()), label + ': ' + repr(result[:100]))
    return result


check(WARN in subprocess.check_output([BIN, '--about']), 'exact about notice')
check(WARN not in subprocess.check_output([BIN, '--version']), 'version output stays clean')

with tempfile.TemporaryDirectory(prefix='hsmld-test-') as tmp:
    base = Path(tmp)
    base.chmod(0o755)
    root = base / 'site'
    root.mkdir(mode=0o755)
    page = b'<html><body><b>HSML test</b><a href="sub/">Next</a></body></html>\n'
    (root / 'index.hsml').write_bytes(page)
    (root / 'index.html').write_bytes(b'wrong index')
    sub = root / 'sub'
    sub.mkdir()
    (sub / 'index.html').write_bytes(b'<html>HTML fallback</html>')
    (root / 'empty').mkdir()
    (root / 'empty.txt').write_bytes(b'')
    (root / 'blob.epub').write_bytes(bytes(range(256))*64)
    (root / 'hello world.hsml').write_bytes(b'encoded space')
    (root / 'caf\u00e9.hsml').write_bytes(b'UTF-8 filename')
    (root / 'percent%20.txt').write_bytes(b'decode once')
    (root / '.hidden').write_bytes(b'hidden')
    (root / 'unknown').write_bytes(b'unknown')
    (root / 'script.js').write_bytes(b'alert(1)')
    (root / 'big').touch()
    with (root / 'big').open('wb') as f:
        f.truncate(257 * 1024 * 1024)
    (base / 'secret').write_bytes(b'PRIVATE OUTSIDE ROOT')
    (root / 'link').symlink_to(base / 'secret')
    (root / 'dirlink').symlink_to(base, target_is_directory=True)
    (root / 'badindex').mkdir()
    (root / 'badindex' / 'index.hsml').symlink_to(base / 'secret')
    os.mkfifo(root / 'fifo')
    for p in root.rglob('*'):
        if p.is_file() and not p.is_symlink():
            p.chmod(0o644)
    check('early alpha - under development' in subprocess.check_output([BIN, '--version'], text=True), 'version')
    check(subprocess.run([BIN, '-r', str(root), '-p', '0'], capture_output=True).returncode == 2, 'bad port')
    if os.getuid() == 0:
        p = subprocess.run([BIN, '-r', str(root)], capture_output=True)
        check(p.returncode != 0 and b'refusing root' in p.stderr, 'refuse root')
    proc, port = start(root)
    try:
        s, h, b = request(port)
        check(s == 200 and b == page, 'root prefers index.hsml')
        check(h['content-type'] == 'text/hsml; charset=UTF-8', 'HSML MIME')
        check(h['content-length'] == str(len(page)), 'length')
        check(h['connection'] == 'close', 'response headers')
        s, h, b = request(port, method='HEAD')
        check(s == 200 and b == b'' and h['content-length'] == str(len(page)), 'HEAD')
        s, h, b = request(port, '/sub?x=1')
        check(s == 301 and h['location'] == '/sub/?x=1', 'directory redirect, query preserved')
        check(request(port, '/sub/')[2] == b'<html>HTML fallback</html>', 'index.html fallback')
        check(request(port, '/hello%20world.hsml')[2] == b'encoded space', 'percent encoded filename')
        check(request(port, '/caf%C3%A9.hsml')[2] == b'UTF-8 filename', 'UTF-8 filename')
        check(request(port, '/percent%2520.txt')[2] == b'decode once', 'one decode only')
        s, h, b = request(port, '/blob.epub')
        check(s == 200 and h['content-type'] == 'application/epub+zip' and b == bytes(range(256))*64, 'binary byte fidelity')
        check(request(port, '/empty.txt')[2] == b'', 'empty file')
        check(request(port, '/unknown')[1]['content-type'] == 'application/octet-stream', 'unknown MIME')
        check(request(port, '/script.js')[1]['content-type'] == 'application/octet-stream', 'no JS MIME')
        for path in ['/missing', '/empty/', '/link', '/dirlink/secret', '/badindex/', '/fifo', '/index.hsml/']:
            s, h, b = request(port, path)
            check(s == 404 and b'PRIVATE' not in b, 'safe 404: '+path)
        for path in ['/../secret', '/%2e%2e/secret', '/.hidden', '/%2ehidden', '/big']:
            check(request(port, path)[0] == 403, 'forbidden: '+path)
        for path in ['/%00', '/%0d', '/%2fsecret', '/%5csecret', '/%GG', '/sub//x']:
            check(request(port, path)[0] == 400, 'bad target: '+path)
        check(request(port, '/?x=1')[2] == page, 'ignore query')
        check(request(port, '/missing', 'HEAD')[2] == b'', 'HEAD error has no body')
        check(request(port, '/', 'POST')[0] == 405, 'no POST')
        check(request(port, '/', 'PUT')[1]['allow'] == 'GET, HEAD', 'method allow')
        prefix = b'GET / HSML/1.0\r\n'
        expect(port, b'GET / HTTP/1.0\r\n\r\n', 505, 'reject HTTP/1.0')
        expect(port, b'GET / HTTP/1.1\r\nHost: a\r\n\r\n', 505, 'reject HTTP/1.1')
        expect(port, b'GET / HWTP/1.0\r\nHost: a\r\n\r\n', 505, 'reject superseded HWTP/1.0')
        expect(port, prefix+b'\r\n', 400, 'missing Host')
        expect(port, prefix+b'Host: a\r\nHost: b\r\n\r\n', 400, 'duplicate Host')
        expect(port, prefix+b'Host: a\r\nContent-Length: 1\r\n\r\na', 400, 'nonzero body')
        expect(port, prefix+b'Host: a\r\nContent-Length: 0\r\nContent-Length: 0\r\n\r\n', 400, 'duplicate length')
        expect(port, prefix+b'Host: a\r\nTransfer-Encoding: chunked\r\n\r\n', 400, 'transfer encoding')
        expect(port, prefix+b'Host: a\r\n Expect: foo\r\n\r\n', 400, 'folded header')
        expect(port, prefix+b'Host: a\r\nExpect: 100-continue\r\n\r\n', 417, 'expect')
        expect(port, prefix+b'Host : a\r\n\r\n', 400, 'invalid header name')
        expect(port, prefix+b'Host: a\x00b\r\n\r\n', 400, 'NUL')
        expect(port, b'GET / HSML/1.0\nHost: a\n\n', 400, 'LF only')
        expect(port, b'GET / HTTP/2.0\r\nHost: a\r\n\r\n', 505, 'version')
        expect(port, b'GET //example.org/a HSML/1.0\r\nHost: a\r\n\r\n', 400, 'no open redirect')
        expect(port, b'GET http://example.org/ HSML/1.0\r\nHost: a\r\n\r\n', 400, 'no proxy')
        expect(port, b'GET /'+b'x'*4096+b' HSML/1.0\r\nHost: a\r\n\r\n', 414, 'target limit')
        expect(port, prefix+b'Host: a\r\nX: '+b'a'*17000+b'\r\n\r\n', 431, 'header limit')
        expect(port, prefix+b'Host: a\r\n'+b'X: a\r\n'*100+b'\r\n', 431, 'header count limit')
        expect(port, prefix+b'Host: a\r\n\r\n'+prefix+b'Host: a\r\n\r\n', 400, 'buffered second request rejected')
        expect(port, prefix+b'Host: a\r\n\r\nextra', 400, 'unframed GET body rejected')
        expect(port, b'HEAD / HSML/1.0\r\nHost: a\r\n\r\nextra', 400, 'unframed HEAD body rejected')
        expect(port, prefix+b'Host: a\r\nX-Test: \xff\r\n\r\n', 400, 'non-ASCII header rejected')
        with socket.create_connection(('127.0.0.1', port), timeout=4) as slow:
            slow.sendall(b'GET /')
            with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
                check(all(x == 200 for x in pool.map(lambda _: request(port)[0], range(9))), 'concurrent clients while one is slow')
            check(slow.recv(4096).startswith(b'HSML/1.0 408'), 'absolute header timeout')
        rng = random.Random(20261127)
        for _ in range(200):
            # Mutate a complete bounded request. Crash detection uses final server health
            # and, under sanitizers, worker diagnostics on the shared stderr pipe.
            data = bytearray(prefix+b'Host: a\r\nX-Test: abc\r\n\r\n')
            for _ in range(rng.randint(1, 5)):
                data[rng.randrange(len(data))] = rng.randrange(256)
            raw(port, bytes(data))
        check(request(port)[2] == page, 'health after 200 malformed-request trials')
        browser = os.environ.get('HSML_BROWSER')
        if browser:
            result = subprocess.run([browser, '--dump', '--no-color', 'hsml://127.0.0.1:%d/' % port], capture_output=True, timeout=5)
            check(result.returncode == 0 and b'HSML test' in result.stdout, 'HSML-browser real HSML: '+repr(result.stderr))
        # Shutdown while a client is connected.
        live = socket.create_connection(('127.0.0.1', port), timeout=3)
        live.sendall(b'GET /')
        stop(proc)
        live.close()
    finally:
        if proc.poll() is None:
            stop(proc)
    proc, port = start(root, workers=1)
    try:
        # A queued request must proceed as soon as the only worker exits.
        for _ in range(12):
            with socket.create_connection(('127.0.0.1', port), timeout=4) as first:
                first.sendall(b'GET / HSML/1.0\r\n')
                with socket.create_connection(('127.0.0.1', port), timeout=4) as queued:
                    queued.sendall(b'GET / HSML/1.0\r\nHost: localhost\r\n\r\n')
                    first.sendall(b'Host: localhost\r\n\r\n')
                    first_result = bytearray()
                    while True:
                        data=first.recv(4096)
                        if not data: break
                        first_result.extend(data)
                    second_result = bytearray()
                    while True:
                        data=queued.recv(4096)
                        if not data: break
                        second_result.extend(data)
                    check(first_result.endswith(page) and second_result.endswith(page), 'single worker slot reused')
        # Stop while the parent has no free slot.
        with socket.create_connection(('127.0.0.1', port), timeout=4) as held:
            held.sendall(b'GET /')
            time.sleep(.05)
            stop(proc)
    finally:
        if proc.poll() is None: stop(proc)
    if socket.has_ipv6:
        try:
            port6 = free_port(socket.AF_INET6, '::1')
        except OSError:
            print('SKIP: IPv6 loopback not available')
        else:
            proc, port6 = start(root, '::1', socket.AF_INET6)
            try:
                check(request(port6, address='::1')[2] == page, 'IPv6 loopback')
            finally:
                stop(proc)
    # Explicit receiver: preserve form order, never expose the private spool.
    spool = base / 'forms'
    spool.mkdir(mode=0o700)
    account = pwd.getpwnam('nobody') if os.getuid() == 0 else None
    def own_dir(path):
        if account: os.chown(path, account.pw_uid, account.pw_gid)
        path.chmod(0o700)
    own_dir(spool)
    inside = root / 'private'
    inside.mkdir(); own_dir(inside)
    bad_spool = base / 'bad-spool'; bad_spool.symlink_to(spool)
    def reject_start(path, address='127.0.0.1', docroot=root):
        p = subprocess.run([BIN, '-r', str(docroot), '-a', address,
                            '-p', str(free_port()), '-s', str(path)],
                           preexec_fn=demote, capture_output=True, timeout=4)
        check(p.returncode != 0 and b'hsmld: ' in p.stderr, 'refuse invalid spool: '+str(path))
    reject_start(inside)
    reject_start(bad_spool)
    reject_start(spool, '0.0.0.0')
    reject_start(spool, docroot=spool)
    outside_root = spool / 'public'; outside_root.mkdir(); own_dir(outside_root)
    reject_start(spool, docroot=outside_root)
    outside_root.rmdir()
    spool.chmod(0o755); reject_start(spool); spool.chmod(0o700)
    (root / 'spoollink').symlink_to(spool, target_is_directory=True)
    formpage = (b'<title>Server form test</title><h1>Server form test</h1>'
                b'<form action="/submit" method="post"><input name="message" value="Hello world">'
                b'<input type="hidden" name="tag" value="one"><input type="hidden" name="tag" value="two">'
                b'<input type="submit" name="go" value="Send"></form>')
    (root / 'form.hsml').write_bytes(formpage)
    (root / 'upload.hsml').write_bytes(b'<title>Server upload test</title><form action="/submit" method="post" enctype="multipart/form-data"><input name="tag" value="one"><input type="file" name="upload"><input type="submit" name="go" value="Send"></form>')
    (base / 'upload.bin').write_bytes(bytes(range(256))*300)
    def post_bytes(body, target='/submit', headers=None):
        fields = {'Host':'localhost', 'Content-Type':'application/x-www-form-urlencoded',
                  'Content-Length':str(len(body))}
        if headers: fields.update(headers)
        return ('POST '+target+' HSML/1.0\r\n'+''.join(k+': '+v+'\r\n' for k,v in fields.items())+'\r\n').encode()+body
    def files(): return sorted(spool.glob('submission-*.txt'))
    proc, port = start(root, spool=spool)
    try:
        body = b'name=Alice&choice=one&choice=two&message=Hello+%26+%E2%98%83%0D%0AWorld&empty='
        result = expect(port, post_bytes(body), 201, 'collect form')
        check(b'Submission received' in result and body not in result, 'confirmation is not reflected input')
        check(len(files()) == 1 and files()[0].read_bytes() == body, 'exact encoded data, including repeats')
        check(files()[0].stat().st_mode & 0o777 == 0o600, 'private file mode')
        check(request(port, '/spoollink/'+files()[0].name)[0] == 404, 'spool not served through symlink')
        check(request(port, '/submit?name=Alice')[0] == 404 and len(files()) == 1, 'GET does not collect')
        check(request(port, '/submit', 'PUT')[1]['allow'] == 'GET, HEAD, POST', 'endpoint methods')
        check(request(port, '/', 'PUT')[1]['allow'] == 'GET, HEAD', 'other path methods')
        for target in ['/other', '/submit/', '/submit?x=1', '/%73ubmit']:
            expect(port, post_bytes(b'a=b', target), 405, 'unregistered POST '+target)
        expect(port, post_bytes(b'a=b', '/../private'), 403, 'POST traversal')
        expect(port, post_bytes(b'a=b', headers={'Content-Type':'multipart/form-data'}), 415, 'missing multipart boundary')
        expect(port, post_bytes(b'a=b', headers={'Content-Encoding':'gzip'}), 415, 'no compression')
        expect(port, post_bytes(b'', headers={'Content-Length':'65537'}), 413, 'body limit')
        expect(port, post_bytes(b'', headers={'Content-Length':'99999999999999999999999'}), 413, 'length overflow')
        expect(port, post_bytes(b'', headers={'Content-Length':'-1'}), 400, 'negative length')
        expect(port, post_bytes(b'a=b', headers={'Content-Length':'5'}), 400, 'truncated body')
        expect(port, post_bytes(b'a=bc', headers={'Content-Length':'3'}), 400, 'surplus body byte')
        with socket.create_connection(('127.0.0.1',port),timeout=4) as split:
            split.sendall(post_bytes(b'', headers={'Content-Length':'3'}))
            time.sleep(.05)
            split.sendall(b'a=bc')
            check(split.recv(4096).startswith(b'HSML/1.0 400'), 'surplus byte in final body read')
        expect(port, b'POST /submit HSML/1.0\r\nHost: a\r\nContent-Type: application/x-www-form-urlencoded\r\n\r\n', 411, 'length required')
        expect(port, b'POST /submit HSML/1.0\r\nHost: a\r\nContent-Length: 0\r\n\r\n', 415, 'type required')
        expect(port, post_bytes(b'a=b', headers={'Transfer-Encoding':'chunked'}), 400, 'no chunking')
        expect(port, post_bytes(b'a=b', headers={'Expect':'100-continue'}), 417, 'no expectation')
        expect(port, post_bytes(b'', headers={'Content-Length':'0\r\nContent-Length: 0'}), 400, 'duplicate length')
        expect(port, post_bytes(b'', headers={'Content-Type':'application/x-www-form-urlencoded\r\nContent-Type: application/x-www-form-urlencoded'}), 400, 'duplicate type')
        for bad in (b'a', b'=v', b'a=b&', b'a=b=c', b'a=%', b'a=%GG', b'a=%00', b'a=%FF', b'a=%C0%AF', b'a=%ED%A0%80', b'a=%E2%82', b'a=%C2%80', b'a=%1B', b'%F4%90%80%80=x', b'a=\x00', b'a=\r\n', b'a=<script>'):
            expect(port, post_bytes(bad), 400, 'invalid encoded form '+repr(bad))
        check(len(files()) == 1, 'rejected requests do not collect')
        with socket.create_connection(('127.0.0.1',port),timeout=4) as slow:
            slow.sendall(post_bytes(b'a=b', headers={'Content-Length':'5'}))
            check(slow.recv(4096).startswith(b'HSML/1.0 408'), 'body read deadline')
        check(len(files()) == 1, 'timeout leaves no collected file')
        # An independent process can hold this same POSIX record lock.
        # Do not let that process monopolize a worker forever. No record
        # may appear until the lock has actually been acquired.
        with (spool / '.hsmld-lock').open('r+b') as lockfile:
            fcntl.lockf(lockfile, fcntl.LOCK_EX | fcntl.LOCK_NB)
            began = time.monotonic()
            with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
                blocked = pool.submit(raw, port, post_bytes(b'lock=blocked'))
                check(request(port)[2] == page, 'static service during spool lock contention')
                result = blocked.result(timeout=4)
                check(result.startswith(b'HSML/1.0 500 '), 'contended lock returns failure, not success')
                check(1.5 <= time.monotonic()-began < 4, 'spool lock wait obeys response timeout')
            check(len(files()) == 1, 'lock timeout leaves no collected file')
            fcntl.lockf(lockfile, fcntl.LOCK_UN)
        # Successful subsequent collection below also verifies recovery.

        # Body may arrive after header or straddle a read boundary.
        payload = b'x='+b'y'*65534
        expect(port, post_bytes(payload), 201, '64 KiB body accepted')
        check(any(p.read_bytes() == payload for p in files()), 'large body exact')
        expect(port, post_bytes(b''), 201, 'empty successful-control set')
        submissions = [b'concurrent='+str(i).encode() for i in range(16)]
        with concurrent.futures.ThreadPoolExecutor(max_workers=6) as pool:
            results = list(pool.map(lambda data: raw(port, post_bytes(data)), submissions))
        check(all(b'HSML/1.0 201' in r for r in results), 'concurrent POST success')
        check(len(files()) == 19 and set(submissions).issubset({p.read_bytes() for p in files()}), 'no loss or overwrite')
        # Force a real write failure without requiring root or a full disk.
        spool.chmod(0o500)
        try: expect(port, post_bytes(b'a=failed'), 500, 'storage failure is not success')
        finally: spool.chmod(0o700)
        check(len(files()) == 19 and not list(spool.glob('.tmp-*')), 'failure leaves no completed file')
        # Direct multipart receiver cases, independently of browser encoding.
        from email.parser import BytesParser
        from email import policy
        mp_type='multipart/form-data; boundary=Test-123'
        mp_headers={'Content-Type':mp_type}
        def part(name, value, filename=None):
            h=b'--Test-123\r\nContent-Disposition: form-data; name="'+name+b'"'
            if filename is not None: h+=b'; filename="'+filename+b'"\r\nContent-Type: application/octet-stream'
            return h+b'\r\n\r\n'+value+b'\r\n'
        finish=b'--Test-123--\r\n'
        data=bytes(range(256))*300+b'\r\n--Test-123-not-a-delimiter'
        mp=part(b'tag',b'one')+part(b'tag',b'two')+part(b'upload',data,b'../../untrusted.bin')+finish
        expect(port,post_bytes(mp,headers=mp_headers),201,'multipart binary body')
        mfiles=lambda: sorted(spool.glob('submission-*.mime'))
        check(len(mfiles())==1,'private MIME record')
        check(mfiles()[0].read_bytes()==b'Content-Type: '+mp_type.encode()+b'\r\nContent-Length: '+str(len(mp)).encode()+b'\r\n\r\n'+mp,'exact MIME bytes')
        parsed=BytesParser(policy=policy.default).parsebytes(mfiles()[0].read_bytes())
        check(list(parsed.iter_parts())[-1].get_payload(decode=True)==data,'binary file unchanged')
        check(not (base/'untrusted.bin').exists() and mfiles()[0].stat().st_mode&0o777==0o600,'filename is not a path')
        for bad in (b'',mp[:-1],mp+b'extra',mp.replace(b'name="tag"',b'name=""',1),part(b'text',b'\xff')+finish,part(b'text',b'\x00')+finish,part(b'text',b'a').replace(b'\r\n\r\n',b'\r\nBad: header\r\n\r\n')+finish,part(b'a',b'x')*2049+finish):
            expect(port,post_bytes(bad,headers=mp_headers),400,'malformed multipart')
        expect(port,post_bytes(b'',headers=dict(mp_headers,**{'Content-Length':str(1024*1024+1)})),413,'multipart body limit')
        check(len(mfiles())==1,'invalid multipart never collected')
        expect(port,post_bytes(finish,headers={'Content-Type':'multipart/form-data; boundary="Test-123"'}),201,'empty multipart and quoted boundary')
        check(len(mfiles())==2,'empty multipart collected')
        browser = os.environ.get('HSML_BROWSER')
        if browser:
            subprocess.run([sys.executable, str(Path(__file__).with_name('browser-form.py')),
                            browser, str(port), str(base)], check=True, timeout=35)
            check(len(files()) == 20 and any(p.read_bytes() == b'message=Hello+world&tag=one&tag=two&go=Send' for p in files()), 'real browser POST collected once')
            check(len(mfiles())==3,'real browser multipart collected once')
            upload=[list(BytesParser(policy=policy.default).parsebytes(p.read_bytes()).iter_parts()) for p in mfiles()]
            check(any(len(parts)==3 and parts[1].get_filename()=='upload.bin' and parts[1].get_payload(decode=True)==(base/'upload.bin').read_bytes() for parts in upload),'real browser file preserved')
    finally:
        stop(proc)
    proc, port = start(root)
    try:
        expect(port, post_bytes(b'name=off'), 405, 'default still read-only')
        check(len(files()) == (20 if os.environ.get('HSML_BROWSER') else 19), 'disabled receiver does not collect')
    finally: stop(proc)
    # Aggregate limits must be atomic across simultaneous workers, and persist
    # across daemon restart without an in-memory counter or a separate database.
    quota = base / 'quota'; quota.mkdir(); own_dir(quota)
    proc, port = start(root, spool=quota, extra=['-M','3','-Q','100'])
    def qfiles(): return sorted(quota.glob('submission-*.txt'))
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
            results = list(pool.map(lambda i: raw(port, post_bytes(b'n='+str(i).encode())), range(12)))
        codes = [int(r.split(b' ',2)[1]) for r in results]
        check(codes.count(201)==3 and codes.count(507)==9, 'atomic file-count quota under concurrency')
        check(len(qfiles())==3, 'quota never overcommits file slots')
        check((quota/'.hsmld-lock').stat().st_mode & 0o777 == 0o600, 'private quota lock')
        qfiles()[0].unlink()
        expect(port,post_bytes(b'a='+b'z'*98),507,'aggregate byte quota')
        expect(port,post_bytes(b'a=b'),201,'deleting a submission frees a slot')
        check(len(qfiles())==3,'slot reused without overcommit')
    finally: stop(proc)
    proc, port = start(root, spool=quota, extra=['-M','3','-Q','100'])
    try:
        expect(port,post_bytes(b'a=b'),507,'quota survives restart')
        for f in qfiles(): f.unlink()
        stale=quota/'.tmp-stale'; stale.write_bytes(b'z'*98)
        if account: os.chown(stale,account.pw_uid,account.pw_gid)
        expect(port,post_bytes(b'a=b'),507,'stale temporary bytes count')
        stale.unlink()
        expect(port,post_bytes(b'a='+b'x'*98),201,'exact byte quota accepted')
        expect(port,post_bytes(b'a=b'),507,'no byte overcommit')
        check(sum(f.stat().st_size for f in qfiles())==100,'exact byte cap')
        expect(port,post_bytes(finish,headers=mp_headers),507,'multipart shares aggregate quota')
    finally: stop(proc)
    (quota/'.hsmld-lock').unlink(); (quota/'.hsmld-lock').symlink_to(root/'index.hsml')
    reject_start(quota)
    print('PASS: %d assertions and 200 malformed-request trials' % count)
