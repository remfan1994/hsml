#!/usr/bin/env python3
"""Native wire-protocol tests. Loopback only; no HTTP translation."""
import os, pathlib, socketserver, subprocess, threading, socket, sys, pty, select, time
BROWSER = str(pathlib.Path(sys.argv[1]).resolve())
ENV = dict(os.environ, TERM='dumb', NO_COLOR='1', http_proxy='http://127.0.0.1:1', all_proxy='http://127.0.0.1:1', NO_PROXY='', no_proxy='')
seen = []
def response(body=b'<p>Native HSML</p>', code=b'200 OK', extra=b'', media=b'text/hsml; charset=UTF-8'):
    return b'HSML/1.0 '+code+b'\r\nContent-Type: '+media+b'\r\nContent-Length: '+str(len(body)).encode()+b'\r\n'+extra+b'\r\n'+body
class Handler(socketserver.StreamRequestHandler):
    def handle(self):
        line = self.rfile.readline(8192).rstrip(b'\r\n')
        headers = []
        while True:
            field = self.rfile.readline(8192)
            if field in (b'', b'\r\n'): break
            headers.append(field)
        seen.append((line, headers))
        if not line.startswith(b'GET ') or not line.endswith(b' HSML/1.0'): return
        target = line.split(b' ')[1]
        routes = {
            b'/': response(b'<title>Native start</title><a href="sub">Sub</a><a href="#end">Jump</a><p id="end">End here</p>'),
            b'/sub': response(b'', b'301 Moved', b'Location: /sub/\r\n'),
            b'/sub/': response(b'<title>Native sub</title><p>Subdirectory success</p><a href="../?x=1">Return</a>'),
            b'/?x=1': response(b'<p>Relative query success</p>'),
            b'/caf%c3%a9.hsml': response(b'UTF-8 pathname'),
            b'/caf%C3%A9.hsml': response(b'UTF-8 pathname'),
            b'/percent%2520.txt': response(b'Encoded percent preserved'),
            b'/hello%20world.hsml': response(b'Space pathname'),
            b'/international': response('<a href="caf\u00e9.hsml">Cafe</a><a href="hello world.hsml">Space</a>'.encode('utf-8')),
            b'/plain': response(b'Literal <b>text</b>', media=b'text/plain'),
            b'/bad-version': response().replace(b'HSML/1.0',b'HTTP/1.1',1),
            b'/old-version': response().replace(b'HSML/1.0',b'HWTP/1.0',1),
            b'/duplicate': response(extra=b'Content-Length: 1\r\n'),
            b'/truncated': response()[:-2],
            b'/oversize': response().replace(b'Content-Length: '+str(len(b'<p>Native HSML</p>')).encode(),b'Content-Length: 999999999999999'),
            b'/redirect-truncated': response(b'abc',b'301 Moved',b'Location: /sub/\r\n')[:-1],
            b'/redirect-extra': response(b'',b'301 Moved',b'Location: /sub/\r\n')+b'extra',
            b'/nul': response(b'a\x00b'),
            b'/lf': response().replace(b'\r\n',b'\n'),
            b'/long-header': response(extra=b'X: '+b'x'*17000+b'\r\n'),
            b'/binary': response(media=b'application/octet-stream'),
            b'/charset': response(media=b'text/hsml; charset=latin1'),
            b'/chunked': response(extra=b'Transfer-Encoding: chunked\r\n'),
            b'/redirect-http': response(b'',b'301 Moved',b'Location: http://127.0.0.1:1/\r\n'),
            b'/redirect-file': response(b'',b'301 Moved',b'Location: file:///etc/passwd\r\n'),
            b'/loop': response(b'',b'301 Moved',b'Location: /loop\r\n'),
            b'/missing-length': b'HSML/1.0 200 OK\r\nContent-Type: text/hsml\r\n\r\nhello',
            b'/extra': response()+b'extra',
        }
        data=routes.get(target,response(b'',b'404 Not Found'))
        try: self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError): pass
class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address=True
    daemon_threads=True

def run(url, ok=True, *args):
    p=subprocess.run([BROWSER,'--dump',*args,url],env=ENV,capture_output=True,timeout=10)
    assert (p.returncode==0)==ok,(url,p.returncode,p.stdout,p.stderr)
    return p.stdout

def read_prompt(fd):
    data=b''; until=time.monotonic()+5
    while time.monotonic()<until:
        if select.select([fd],[],[],.1)[0]:
            data+=os.read(fd,65536)
            if b'hsml> ' in data: return data
    raise AssertionError(data)
with Server(('127.0.0.1',0),Handler) as srv:
    thread=threading.Thread(target=srv.serve_forever,daemon=True); thread.start()
    base='hsml://127.0.0.1:%d'%srv.server_address[1]
    try:
        assert b'Sub[1]' in run(base+'/')
        assert seen[-1][0]==b'GET / HSML/1.0'
        assert b'Host: 127.0.0.1:' in b''.join(seen[-1][1])
        assert b'Subdirectory success' in run(base+'/sub')
        assert b'Literal <b>text</b>' in run(base+'/plain')
        assert b'UTF-8 pathname' in run(base+'/caf\u00e9.hsml')
        assert seen[-1][0].lower()==b'get /caf%c3%a9.hsml hsml/1.0'
        assert b'UTF-8 pathname' in run(base+'/caf%C3%A9.hsml')
        assert seen[-1][0]==b'GET /caf%C3%A9.hsml HSML/1.0'
        assert b'Encoded percent preserved' in run(base+'/percent%2520.txt')
        assert seen[-1][0]==b'GET /percent%2520.txt HSML/1.0'
        for name in ('bad-version','old-version','duplicate','truncated','oversize','nul','lf','long-header','binary','charset','chunked','redirect-truncated','redirect-extra','redirect-http','redirect-file','loop','missing-length','extra','absent'):
            run(base+'/'+name,False)
        run(base.replace('://','://user:pass@')+'/',False)
        run(base.replace('hsml://','hwtp://')+'/',False)
        master, slave=pty.openpty()
        proc=subprocess.Popen([BROWSER,'--line','--no-config',base+'/'],stdin=slave,stdout=slave,stderr=slave,env=ENV); os.close(slave)
        try:
            assert b'Native start' in read_prompt(master)
            os.write(master,b'1\n'); assert b'Subdirectory success' in read_prompt(master)
            os.write(master,b'1\n'); assert b'Relative query success' in read_prompt(master)
            os.write(master,b'b\n'); assert b'Subdirectory success' in read_prompt(master)
            os.write(master,b'f\n'); assert b'Relative query success' in read_prompt(master)
            os.write(master,b'q\n'); assert proc.wait(timeout=5)==0
        finally:
            if proc.poll() is None: proc.kill(); proc.wait()
            os.close(master)
        master, slave=pty.openpty()
        proc=subprocess.Popen([BROWSER,'--line','--no-config',base+'/international'],stdin=slave,stdout=slave,stderr=slave,env=ENV); os.close(slave)
        try:
            read_prompt(master)
            os.write(master,b'1\n'); assert b'UTF-8 pathname' in read_prompt(master)
            os.write(master,b'b\n'); read_prompt(master)
            os.write(master,b'2\n'); assert b'Space pathname' in read_prompt(master)
            assert seen[-1][0]==b'GET /hello%20world.hsml HSML/1.0'
            os.write(master,b'q\n'); assert proc.wait(timeout=5)==0
        finally:
            if proc.poll() is None: proc.kill(); proc.wait()
            os.close(master)
    finally: srv.shutdown(); thread.join()
print('PASS: native HSML wire, proxy bypass, redirects, relative navigation/history, MIME, bounds and malformed-response rejection')
