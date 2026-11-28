#!/usr/bin/env python3
"""Developer tests; Python is not required to build or run the browser."""
import http.server
import os
import pathlib
import pty
import select
import ssl
import subprocess
import sys
import tempfile
import threading
import time

BROWSER = str(pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else './hsml-browser').resolve())
ROOT = pathlib.Path(__file__).resolve().parent.parent
ENV = dict(os.environ, TERM='dumb', NO_COLOR='1', NO_PROXY='127.0.0.1', no_proxy='127.0.0.1')

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        routes = {
            '/start': (200, 'text/html; charset=UTF-8', b'<title>Network start</title><p><a href="next?x=1&amp;y=2">Next</a></p><a href="file:///etc/passwd">Forbidden local</a><a href="javascript:alert(1)">Forbidden script</a><p><a href="#anchor">Jump</a></p><p id="anchor">Anchor text</p>'),
            '/next?x=1&y=2': (200, 'text/html', b'<title>Network next</title><p>Relative link success</p>'),
            '/base': (200, 'text/html', b'<head><base href="/sub/"><title>Base link test</title></head><a href="dest">Follow</a>'),
            '/sub/dest': (200, 'text/html', b'<title>Base target</title><p>BASE resolved</p>'),
            '/plain': (200, 'text/plain; charset=us-ascii', b'Plain <b>literal</b>'),
            '/binary': (200, 'application/octet-stream', b'binary'),
            '/charset': (200, 'text/html; charset=iso-8859-1', b'<p>wrong charset</p>'),
            '/nul': (200, 'text/html', b'<p>bad\x00byte</p>'),
            '/large': (200, 'text/html', b'x' * (2 * 1024 * 1024 + 1)),
            '/missing': (404, 'text/html', b'not found'),
        }
        if self.path in ('/redirect', '/file-redirect', '/loop'):
            self.send_response(302)
            self.send_header('Location', {'/redirect': '/start', '/file-redirect': 'file:///etc/passwd', '/loop': '/loop'}[self.path])
            self.end_headers()
            return
        status, kind, body = routes.get(self.path, (404, 'text/plain', b'unknown'))
        self.send_response(status)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass


def dump(url, *options, ok=True):
    result = subprocess.run([BROWSER, '--dump', *options, url], env=ENV, capture_output=True, timeout=10)
    assert (result.returncode == 0) == ok, (url, result.returncode, result.stderr)
    return result.stdout


class Terminal:
    def __init__(self, url, options=()):
        self.master, slave = pty.openpty()
        self.child = subprocess.Popen([BROWSER, '--line', '--no-config', '--width', '80', *options, url], stdin=slave, stdout=slave, stderr=slave, env=ENV)
        os.close(slave)

    def read(self):
        buf = b''
        until = time.monotonic() + 10
        while time.monotonic() < until:
            if select.select([self.master], [], [], 0.1)[0]:
                buf += os.read(self.master, 65536)
                if b'hsml> ' in buf:
                    return buf
        raise AssertionError(('prompt timeout', buf))

    def send(self, command):
        os.write(self.master, command.encode('ascii') + b'\n')
        return self.read()

    def close(self):
        if self.child.poll() is None:
            os.write(self.master, b'q\n')
            try:
                self.child.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.child.kill()
                self.child.wait()
                raise
        os.close(self.master)
        assert self.child.returncode == 0


def serve(tls=None):
    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
    if tls:
        server.socket = tls.wrap_socket(server.socket, server_side=True)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, thread


def stop(server, thread):
    server.shutdown()
    server.server_close()
    thread.join()


server, thread = serve()
base = f'http://127.0.0.1:{server.server_port}'
try:
    assert b'Next[1]' in dump(base + '/start')
    assert b'Next[1]' in dump(base + '/redirect')
    # A hostile or broken environment proxy must not receive local reads.
    proxyenv=dict(ENV,http_proxy='http://127.0.0.1:1',all_proxy='http://127.0.0.1:1',NO_PROXY='',no_proxy='')
    r=subprocess.run([BROWSER,'--dump',base+'/redirect'],env=proxyenv,capture_output=True,timeout=10)
    assert r.returncode==0 and b'Next[1]' in r.stdout,(r.returncode,r.stderr)

    assert b'Plain <b>literal</b>' in dump(base + '/plain')
    for path in ('/binary', '/charset', '/nul', '/large', '/missing', '/file-redirect', '/loop'):
        dump(base + path, ok=False)
    dump(base.replace('://', '://user:password@') + '/start', ok=False)
    print('ok - HTTP GET, redirects, MIME/charset, size, status and scheme restrictions')
    term = Terminal(base + '/start')
    try:
        assert b'Network start' in term.read()
        assert b'Relative link success' in term.send('1')
        assert b'Network start' in term.send('b')
        assert b'Relative link success' in term.send('f')
        assert b'Network start' in term.send('b')
        assert b'only HTTP(S)' in term.send('2')
        assert b'only HTTP(S)' in term.send('3')
        assert b'Anchor text' in term.send('4')
        assert b'Nodes:' in term.send('i')
        assert b'Network start' in term.send('r')
    finally:
        term.close()
    print('ok - HTTP relative links, history, fragment, reload and forbidden URL navigation')
    term=Terminal(base+'/base')
    try:
        assert b'Base link test' in term.read()
        assert b'BASE resolved' in term.send('1')
    finally: term.close()
    print('ok - ordinary BASE-relative link navigation')
finally:
    stop(server, thread)

term = Terminal(str(ROOT / 'examples/index.hsml'))
try:
    assert b'HSML-browser test page' in term.read()
    os.write(term.master,b'quit\x00hidden\n')
    assert b'invalid or overlong input discarded' in term.read()
    assert b'About HSML' in term.send('1')
    assert b'HSML-browser test page' in term.send('b')
    assert b'About HSML' in term.send('f')
    assert b'HSML-browser test page' in term.send('b')
    assert b'End of test page.' in term.send('2')
    assert b'End of test page.' in term.send('/End of test page')
finally:
    term.close()
print('ok - local terminal navigation, history and search')

with tempfile.TemporaryDirectory() as temp:
    root = pathlib.Path(temp)
    start, dest = root / 'start.hsml', root / 'dest.hsml'
    start.write_text('<title>Table links</title><body link="#0000ff" vlink="#aa00cc"><table border=1><tr><td><a href="dest.hsml">Table link</a><td><a href="#cell">Jump</a></table><table border=1><tr><td id="cell">Target cell</td></tr></table></body>', encoding='ascii')
    dest.write_text('<title>Destination</title><p>Arrived</p>', encoding='ascii')
    term = Terminal(str(start), ('--color=24',))
    try:
        out = term.read()
        assert b'early alpha - under development' in out
        assert b'38;2;0;0;255mTable link[1]' in out, out
        assert b'Arrived' in term.send('1')
        out = term.send('b')
        assert b'38;2;170;0;204mTable link[1]' in out, out
        assert b'Target cell' in term.send('2')
        out = term.send('t')
        assert b'38;2;170;0;204mJump[2]' in out, out
    finally:
        term.close()
print('ok - table links and cell fragments; body link and session visited-link colors')


# HTTPS verification must reject a locally generated untrusted certificate.
# Skip only if the openssl executable is unavailable.
import shutil
if shutil.which('openssl'):
    with tempfile.TemporaryDirectory() as temp:
        cert, key = [str(pathlib.Path(temp) / x) for x in ('cert.pem', 'key.pem')]
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1', '-subj', '/CN=localhost', '-keyout', key, '-out', cert], check=True, capture_output=True, timeout=20)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        server, thread = serve(context)
        try:
            dump(f'https://127.0.0.1:{server.server_port}/start', ok=False)
        finally:
            stop(server, thread)
        print('ok - HTTPS untrusted certificate refused')
else:
    print('SKIP - HTTPS rejection (openssl executable unavailable)')
