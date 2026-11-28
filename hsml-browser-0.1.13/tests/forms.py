#!/usr/bin/env python3
"""Real PTY interaction, including terminal-generated SIGINT and SIGTSTP."""
import errno
import fcntl
import socketserver
import queue
import os
import pathlib
import pty
import select
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time

BIN = str(pathlib.Path(sys.argv[1] if len(sys.argv)>1 else './hsml-browser').resolve())
ROOT = pathlib.Path(__file__).resolve().parent.parent
WARN = b"Killing cows is wrong because cows aren't killers.  https://bloodguiltcurse.net has the Bible study of the bloodshed of the innocent."

class Terminal:
    def __init__(self, url, config, *options):
        env = dict(os.environ, TERM='xterm-256color', COLORTERM='truecolor', XDG_CONFIG_HOME=str(config), NO_PROXY='127.0.0.1', no_proxy='127.0.0.1')
        env.pop('NO_COLOR', None)
        pid, self.fd = pty.fork()
        if not pid:
            os.execve(BIN, [BIN, *options, str(url)], env)
        self.pid=pid
        self.buffer=b''
        self.status=None
        fcntl.ioctl(self.fd,termios.TIOCSWINSZ,struct.pack('HHHH',24,100,0,0))

    def wait(self, marker, timeout=8):
        end=time.monotonic()+timeout
        while marker not in self.buffer and time.monotonic()<end:
            if select.select([self.fd],[],[],.1)[0]:
                try:
                    self.buffer+=os.read(self.fd,65536)
                except OSError as exc:
                    if exc.errno==errno.EIO: break
                    raise
        assert marker in self.buffer, (marker,self.buffer[-4000:])
        # Discard through the marker but leave later bytes for subsequent waits.
        n=self.buffer.index(marker)+len(marker)
        out=self.buffer[:n]; self.buffer=self.buffer[n:]
        return out

    def drain(self):
        self.buffer=b''
        while select.select([self.fd],[],[],.05)[0]:
            try: b=os.read(self.fd,65536)
            except OSError as exc:
                if exc.errno==errno.EIO: return
                raise
            if not b: return

    def key(self, data):
        os.write(self.fd,data)

    def command(self, command, marker):
        self.drain()
        self.key(b'\x1b'); self.wait(b'Command> ')
        self.key(command.encode('utf-8')+b'\r'); self.wait(marker)

    def start(self, marker=b'HSML-browser test page'):
        self.wait(b'BLOODGUILT CURSE')
        self.key(b'\r'); self.wait(marker)

    def wait_exit(self, code=0):
        end=time.monotonic()+8
        while time.monotonic()<end:
            pid,st=os.waitpid(self.pid,os.WNOHANG)
            if pid:
                self.status=st
                assert os.waitstatus_to_exitcode(st)==code, st
                assert termios.tcgetattr(self.fd)[3]&termios.ICANON, 'terminal still raw after exit'
                assert termios.tcgetattr(self.fd)[3]&termios.ECHO, 'terminal echo still off'
                return
            # Drain PTY while the browser exits.
            if select.select([self.fd],[],[],.05)[0]:
                try: self.buffer+=os.read(self.fd,65536)
                except OSError: pass
        raise AssertionError('browser failed to exit')

    def close(self):
        if self.status is None:
            try: os.kill(self.pid,signal.SIGKILL)
            except ProcessLookupError: pass
            try: os.waitpid(self.pid,0)
            except ChildProcessError: pass
        os.close(self.fd)


class Receiver(socketserver.StreamRequestHandler):
    def handle(self):
        line=self.rfile.readline(16385)
        method,target,version=line.rstrip(b"\r\n").split(b" ")
        headers={}
        while True:
            line=self.rfile.readline(16385)
            if line in (b"\r\n",b""): break
            name,val=line.split(b":",1); headers[name.lower()]=val.strip()
        body=self.rfile.read(int(headers.get(b"content-length",b"0")))
        self.server.requests.put((method,target,version,headers,body))
        native=version==b"HSML/1.0"
        doc=b"<title>Submission received</title><p>Response from test receiver</p>"
        if target==b'/insecure-page':
            # Use a nonliteral source hostname, but a literal loopback action.
            # Both connections would reach this local fixture; no external DNS
            # or remote traffic is needed to verify refusal before submission.
            doc=(f'<title>Plaintext source test</title><form action="hsml://127.0.0.1:{self.server.server_address[1]}/submit" method=post><input name=q value=secret><input type=submit></form>').encode('ascii')

        self.wfile.write((b"HSML/1.0" if native else b"HTTP/1.1")+b" 200 OK\r\nContent-Type: "+(b"text/hsml" if native else b"text/html")+b"; charset=UTF-8\r\nContent-Length: "+str(len(doc)).encode()+b"\r\nConnection: close\r\n\r\n"+doc)

class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address=True
    daemon_threads=True

with Server(("127.0.0.1",0),Receiver) as srv, tempfile.TemporaryDirectory() as tmp:
    srv.requests=queue.Queue(); threading.Thread(target=srv.serve_forever,daemon=True).start()
    port=srv.server_address[1]; temp=pathlib.Path(tmp); doc=temp/"forms.hsml"
    doc.write_text(f"""<title>Form test</title><h1>Form test</h1>
      <form name=search action="hsml://127.0.0.1:{port}/search?old=1#ignored" method=get>
      <input name=q value=original><input type=hidden name=hidden value=token>
      <input type=submit name=go value=Search></form>
      <form name=send action="hsml://127.0.0.1:{port}/send" method=post>
      <input type=password name=pass><textarea name=message>old</textarea><input type=submit name=go value=Send></form>
      <form action="http://127.0.0.1:{port}/http" method=post><input name=q value=test><button name=go value=ok>Send</button></form>
      <form action="hsml://192.0.2.1/send" method=post><input name=q value=test><input type=submit></form>
      <form action="hsml://127.0.0.1:{port}/search" method=get><input name=q value="{"a"*4100}"><input type=submit></form>""")
    term=Terminal(doc,temp,"--no-config","--cli","--signals")
    try:
        term.start(b"Form test")
        term.command("form 1",b"Field> ")
        term.key(b"1\r"); term.wait(b"Value> "); term.key(b"\x15hello & world\r"); term.wait(b"Field> ")
        term.key(b"3\r"); term.wait(b"Send? (y/N) "); assert srv.requests.empty()
        term.key(b"n\r"); term.wait(b"Field> "); assert srv.requests.empty()
        term.key(b"3\r"); term.wait(b"Send? (y/N) "); term.key(b"y\r"); term.wait(b"Response from test receiver")
        method,target,version,headers,body=srv.requests.get(timeout=2)
        assert (method,target,version,body)==(b"GET",b"/search?q=hello+%26+world&hidden=token&go=Search",b"HSML/1.0",b""),(method,target,version,body)
        term.command("back",b"Form test")
        term.command("form 2",b"Field> "); term.key(b"1\r"); term.wait(b"Password> "); term.key(b"test-secret-123\r"); output=term.wait(b"Field> "); assert b"test-secret-123" not in output
        term.key(b"2\r"); term.wait(b"Line> "); term.key(b"Hello\r"); term.wait(b"Line> "); term.key(b"World\r"); term.wait(b"Line> "); term.key(b".\r"); term.wait(b"Field> ")
        term.key(b"3\r"); output=term.wait(b"Send? (y/N) "); assert b"test-secret-123" not in output and b"pass=********" in output
        term.key(b"y\r"); term.wait(b"Response from test receiver")
        method,target,version,headers,body=srv.requests.get(timeout=2)
        assert (method,target,version,body)==(b"POST",b"/send",b"HSML/1.0",b"pass=test-secret-123&message=Hello%0D%0AWorld&go=Send")
        assert headers[b"content-type"]==b"application/x-www-form-urlencoded"
        term.command("reload",b"POST response: reload refused"); assert srv.requests.empty()
        term.command("back",b"Form test"); term.command("forward",b"no history in that direction"); assert srv.requests.empty()
        term.command("form 3",b"Field> "); term.key(b"2\r"); term.wait(b"Send? (y/N) "); term.key(b"y\r"); term.wait(b"Response from test receiver")
        method,target,version,headers,body=srv.requests.get(timeout=2)
        assert method==b"POST" and target==b"/http" and version.startswith(b"HTTP/") and body==b"q=test&go=ok"
        term.command("back",b"Form test"); term.command("form 4",b"Field> "); term.key(b"2\r"); term.wait(b"Forms require HSMLS, HTTPS or literal loopback"); term.wait(b"Field> "); assert srv.requests.empty()
        term.key(b"done\r"); term.wait(b"Form test")
        term.command("form 5",b"Field> "); term.key(b"2\r"); term.wait(b"Invalid or overlong HSML form target"); term.wait(b"Field> "); assert srv.requests.empty()
        term.key(b"done\r"); term.wait(b"Form test"); term.command("quit",WARN); term.wait_exit()
    finally: term.close(); srv.shutdown()
print("PASS: PTY form edits, cancelled review, native GET and POST, HTTP POST, masked passwords, no reload replay and remote plaintext rejection")

with Server(("127.0.0.1",0),Receiver) as srv, tempfile.TemporaryDirectory() as tmp:
    srv.requests=queue.Queue(); threading.Thread(target=srv.serve_forever,daemon=True).start()
    port=srv.server_address[1]; temp=pathlib.Path(tmp); doc=temp/'inline.hsml'
    doc.write_text(f'''<head><title>Inline controls</title><base href="hsml://127.0.0.1:{port}/base/"></head>
      <form action="send" method=post><table border=1><tr><td><label for=q accesskey=x>Query label</label>
      <input id=q name=q value=original size=12 tabindex=2><td><label><input type=checkbox name=check value=yes tabindex=1>Check label</label></table>
      <input name=skip value=untouched tabindex=-1><input disabled value=disabled>
      <select name=choice><optgroup label=Options><option value=a>Alpha<option value=b>Beta</optgroup></select>
      <input name=secret type=password value=secret-original><input type=submit name=go value=Go><input type=reset value=Reset></form>''')
    term=Terminal(doc,temp,'--no-config','--cli','--signals')
    try:
        term.start(b'Inline controls'); term.drain()
        # Positive tabindex values take priority over document order.
        term.key(b'\t'); term.wait(b'Form 1, field 2 (checkbox)'); term.drain()
        term.key(b' '); term.wait(b'Form 1, field 2 (checkbox)'); term.drain()
        term.key(b'\t'); term.wait(b'Form 1, field 1 (text)'); term.drain()
        term.key(b'\r'); term.wait(b'Value> '); term.key(b'\x15changed\r'); term.wait(b'Form 1, field 1 (text)'); term.drain()
        # User-defined key bindings still take precedence; label accesskey is fallback.
        term.key(b'\x1bx'); term.wait(b'Value> '); term.key(b'\x15final\r'); term.wait(b'Form 1, field 1 (text)'); term.drain()
        # Resize preserves model values and selection, and negative tabindex is skipped.
        fcntl.ioctl(term.fd,termios.TIOCSWINSZ,struct.pack('HHHH',24,72,0,0)); term.wait(b'Form 1, field 1 (text)'); term.drain()
        term.key(b'\t'); term.wait(b'Form 1, field 5 (select)'); term.drain()
        term.key(b'\r'); term.wait(b'Options:'); term.wait(b'Choice> '); term.key(b'2\r'); term.wait(b'Form 1, field 5 (select)'); term.drain()
        term.key(b'\t'); term.wait(b'Form 1, field 6 (password)'); term.drain()
        term.key(b'\r'); term.wait(b'Password> '); term.key(b'new-secret\r'); output=term.wait(b'Form 1, field 6 (password)'); assert b'new-secret' not in output; term.drain()
        term.key(b'\t'); term.wait(b'Form 1, field 7 (submit)'); term.drain()
        term.key(b'\r'); output=term.wait(b'Send? (y/N) '); assert b'new-secret' not in output and b'secret=********' in output
        term.key(b'n\r'); term.wait(b'Submission cancelled'); assert srv.requests.empty(); term.drain()
        term.key(b'\r'); term.wait(b'Send? (y/N) '); term.key(b'y\r'); term.wait(b'Response from test receiver')
        method,target,version,headers,body=srv.requests.get(timeout=2)
        assert (method,target,version,body)==(b'POST',b'/base/send',b'HSML/1.0',b'q=final&check=yes&skip=untouched&choice=b&secret=new-secret&go=Go'),(method,target,version,body)
        term.command('quit',WARN); term.wait_exit()
    finally: term.close(); srv.shutdown()
print('PASS: inline focus order, labels/access keys, toggle, live editing, resize, optgroup display, password masking, cancellation and native POST')

from email.parser import BytesParser
from email import policy
with Server(('127.0.0.1',0),Receiver) as srv, tempfile.TemporaryDirectory() as tmp:
    srv.requests=queue.Queue(); threading.Thread(target=srv.serve_forever,daemon=True).start()
    port=srv.server_address[1]; temp=pathlib.Path(tmp); doc=temp/'upload.hsml'
    binary=temp/'sample.bin'; payload=b'\x00\xff\r\n--not-a-boundary\r\n'+bytes(range(256))*300
    binary.write_bytes(payload); symlink=temp/'link.bin'; symlink.symlink_to(binary)
    doc.write_text(f'''<title>Upload test</title><form action="hsml://127.0.0.1:{port}/upload" method=post enctype="multipart/form-data">
    <input name=tag value=one><input type=hidden name=tag value=two>
    <input type=file name=upload value="/etc/passwd"><input type=submit name=go value=Send></form>
    <form action="http://127.0.0.1:{port}/http" method=post enctype="multipart/form-data"><input name=tag value=three><input type=file name=upload><input type=submit></form>''')
    term=Terminal(doc,temp,'--no-config','--cli','--signals')
    try:
        term.start(b'Upload test'); term.command('form 1',b'Field> ')
        term.key(b'3\r'); term.wait(b'File path (blank clears)> '); term.key(str(symlink).encode()+b'\r'); term.wait(b'Select a readable regular file'); term.wait(b'Field> ')
        term.key(b'3\r'); term.wait(b'File path (blank clears)> '); term.key(str(binary).encode()+b'\r'); term.wait(b'Field> ')
        binary.write_bytes(b'CHANGED after selection')
        term.key(b'4\r'); review=term.wait(b'Send? (y/N) '); assert b'sample.bin' in review and str(temp).encode() not in review
        term.key(b'n\r'); term.wait(b'Field> '); assert srv.requests.empty()
        term.key(b'4\r'); term.wait(b'Send? (y/N) '); term.key(b'y\r'); term.wait(b'Response from test receiver')
        method,target,version,headers,body=srv.requests.get(timeout=2)
        assert (method,target,version)==(b'POST',b'/upload',b'HSML/1.0')
        msg=BytesParser(policy=policy.default).parsebytes(b'Content-Type: '+headers[b'content-type']+b'\r\n\r\n'+body)
        parts=list(msg.iter_parts()); assert [(p.get_param('name',header='content-disposition'),p.get_payload(decode=True)) for p in parts]==[('tag',b'one'),('tag',b'two'),('upload',payload),('go',b'Send')]
        assert parts[2].get_filename()=='sample.bin' and str(temp).encode() not in body
        term.command('back',b'Upload test'); term.command('form 2',b'Field> ')
        term.key(b'2\r'); term.wait(b'File path (blank clears)> '); term.key(str(binary).encode()+b'\r'); term.wait(b'Field> ')
        term.key(b'3\r'); term.wait(b'Send? (y/N) '); term.key(b'y\r'); term.wait(b'Response from test receiver')
        method,target,version,headers,body=srv.requests.get(timeout=2)
        assert method==b'POST' and target==b'/http' and version.startswith(b'HTTP/')
        msg=BytesParser(policy=policy.default).parsebytes(b'Content-Type: '+headers[b'content-type']+b'\r\n\r\n'+body)
        parts=list(msg.iter_parts()); assert parts[1].get_payload(decode=True)==b'CHANGED after selection'
        term.command('quit',WARN); term.wait_exit()
    finally: term.close(); srv.shutdown()
print('PASS: native and HTTP multipart binary bytes, repeated names, file snapshot, symlink refusal, review/cancel and filename privacy')

with Server(('127.0.0.1',0),Receiver) as srv, tempfile.TemporaryDirectory() as tmp:
    srv.requests=queue.Queue(); threading.Thread(target=srv.serve_forever,daemon=True).start()
    term=Terminal(f'hsml://localhost:{srv.server_address[1]}/insecure-page',tmp,'--no-config','--cli','--signals')
    try:
        term.start(b'Plaintext source test')
        assert srv.requests.get(timeout=2)[1]==b'/insecure-page'
        term.command('form 1',b'Field> '); term.key(b'2\r')
        term.wait(b'Forms disabled on non-loopback plaintext documents')
        assert srv.requests.empty()
        term.key(b'\x1b'); term.command('quit',WARN); term.wait_exit()
    finally: term.close(); srv.shutdown()
print('PASS: nonliteral plaintext source cannot submit to a loopback receiver')
