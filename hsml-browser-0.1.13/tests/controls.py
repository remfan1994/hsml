#!/usr/bin/env python3
"""Real PTY interaction, including terminal-generated SIGINT and SIGTSTP."""
import errno
import fcntl
import http.server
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

assert WARN in subprocess.check_output([BIN,'--about'])
assert WARN not in subprocess.check_output([BIN,'--dump',str(ROOT/'examples/index.hsml')])
assert WARN not in subprocess.check_output([BIN,'--source',str(ROOT/'examples/index.hsml')])
assert WARN not in subprocess.check_output([BIN,'--version'])
print('ok - exact warning in about; dump output unaffected')

with tempfile.TemporaryDirectory() as temp:
    config=pathlib.Path(temp)
    t=Terminal(ROOT/'examples/index.hsml',config,'--cli','--signals')
    try:
        t.start()
        # Link selection uses actual key presses, without an Enter-terminated command.
        t.key(b'\t'); t.wait(b'[1] about.hsml')
        t.key(b'\r'); t.wait(b'About HSML')
        t.key(b'b'); t.wait(b'HSML-browser test page')
        t.command('define home open about.hsml',b'Saved')
        t.command('bind F2 home',b'Saved')
        t.command('bind Ctrl-Right home',b'Saved')
        t.drain(); t.key(b'\x1b[1;5C'); t.wait(b'About HSML')
        t.key(b'b'); t.wait(b'HSML-browser test page')
        t.command('unbind Ctrl-Right',b'Saved')
        t.command('define read top',b'Saved')
        t.command('help read',b'Custom command: read = top'); t.key(b'\x1b'); t.wait(b'HSML-browser test page')
        t.command('define open top',b'invalid name or reserved canonical command')
        t.command('bind Ctrl-C reload',b'unknown or reserved key')
        t.command('bind Ctrl-Z reload',b'unknown or reserved key')
        t.command('define cycle cycle',b'Saved')
        t.command('cycle',b'expansion limit')
        t.drain(); t.key(b'\x1bOQ'); t.wait(b'About HSML')
        t.key(b'b'); t.wait(b'HSML-browser test page')
        t.command('functions',b'home = open about.hsml'); t.key(b'\x1b'); t.wait(b'HSML-browser test page')
        t.command('bindings',b'F2 = home'); t.key(b'\x1b'); t.wait(b'HSML-browser test page')
        # Synonym displacement and restoration, canonical name remains protected.
        t.command('read',b'HSML-browser test page')
        t.command('undefine read',b'Saved')
        t.command('read about.hsml',b'About HSML')
        t.key(b'b'); t.wait(b'HSML-browser test page')
        # Paste in movement cannot execute a command, and paste inside prompt
        # must not accept embedded Enter as a separate command.
        t.drain(); t.key(b'\x1b[200~q\r\x1b[201~'); t.wait(b'Paste ignored')
        t.drain(); t.key(b'\x1b'); t.wait(b'Command> ')
        t.key(b'\x1b[200~open about.hsml\x1b[201~'); t.wait(b'open about.hsml')
        t.key(b'\r'); t.wait(b'About HSML')
        t.key(b'b'); t.wait(b'HSML-browser test page')
        # Reject overlong paste instead of executing truncated input.
        t.drain(); t.key(b'\x1b'); t.wait(b'Command> ')
        t.key(b'\x1b[200~'+b'x'*9000+b'\x1b[201~\r'); t.wait(b'Overlong input discarded')
        # Ctrl-C generated by the terminal cancels a live prompt.
        t.drain(); t.key(b'\x1b'); t.wait(b'Command> '); t.key(b'open bad'); t.key(b'\x03'); t.wait(b'Cancelled (Ctrl-C)')
        # Ctrl-Z generated by the terminal restores modes before stopping.
        t.drain(); t.key(b'\x1a'); until=time.monotonic()+5
        while time.monotonic()<until:
            pid,st=os.waitpid(t.pid,os.WNOHANG|os.WUNTRACED)
            if pid: break
            time.sleep(.05)
        assert pid and os.WIFSTOPPED(st), (pid,st)
        assert termios.tcgetattr(t.fd)[3]&termios.ICANON
        assert termios.tcgetattr(t.fd)[3]&termios.ECHO
        os.kill(t.pid,signal.SIGCONT); t.wait(b'HSML-browser test page')
        t.command('toggle-signals',b'Ctrl-C: Exit')
        t.command('toggle-signals',b'Ctrl-C: Cancel')
        t.command('toggle-esc',b'Escape: Menu')
        t.drain(); t.key(b'\x1b'); t.wait(b'Browser menu'); t.key(b'8\r'); t.wait(b'Help menu'); t.key(b'5\r'); t.wait(b'Ctrl-C: Cancel')
        t.key(b'1\r'); t.wait(b'Escape: Command line')
        # Leave settings -> Help -> Browser -> document.
        for marker in (b'Help menu',b'Browser menu',b'HSML-browser test page'):
            t.drain(); t.key(b'\x1b'); t.wait(marker)
        t.command('quit',b'BLOODGUILT CURSE'); t.wait_exit()
    finally: t.close()
    path=config/'hsml-browser'/'config'
    assert path.stat().st_mode&0o777==0o600
    assert path.parent.stat().st_mode&0o777==0o700
    assert 'bind F2 home' in path.read_text() and 'signals 1' in path.read_text()
    print('ok - fullscreen navigation, command names/synonyms, bindings, paste, settings, Ctrl-C cancel, Ctrl-Z suspend/resume')
    t=Terminal(ROOT/'examples/index.hsml',config)
    try:
        t.start(); t.drain(); t.key(b'\x1bOQ'); t.wait(b'About HSML')
        t.key(b'b'); t.wait(b'HSML-browser test page')
        # External edit must not be silently overwritten.
        with path.open('a') as f: f.write('# externally edited\n')
        t.command('define external top',b'configuration changed externally')
        assert 'define external' not in path.read_text()
        t.command('functions reload',b'Configuration reloaded')
        t.command('define external top',b'Saved')
        t.command('unbind F2',b'Saved')
        t.command('quit',b'BLOODGUILT CURSE'); t.wait_exit()
    finally: t.close()
    print('ok - persistent custom commands and keys, external-edit detection and reload')
    # Cooperating writers lock the opened configuration directory. Refuse
    # rather than overwrite an update or wait indefinitely for another writer.
    t=Terminal(ROOT/'examples/index.hsml',config,'--cli')
    lockfd=os.open(path.parent,os.O_RDONLY|os.O_DIRECTORY)
    try:
        t.start(); fcntl.flock(lockfd,fcntl.LOCK_EX|fcntl.LOCK_NB)
        original=path.read_bytes()
        t.command('define busy top',b'configuration busy')
        assert path.read_bytes()==original
        fcntl.flock(lockfd,fcntl.LOCK_UN)
        t.command('define busy top',b'Saved')
        assert b'define busy top' in path.read_bytes()
        t.command('quit',b'BLOODGUILT CURSE'); t.wait_exit()
    finally: os.close(lockfd); t.close()
    print('ok - competing configuration writer refused; retry succeeds after unlock')

    t=Terminal(ROOT/'examples/index.hsml',config,'--no-signals','--no-config')
    try:
        t.start(); t.key(b'\x03'); t.wait_exit(130)
    finally: t.close()
    print('ok - normal Ctrl-C exit and terminal restoration')
    # Unsafe settings cannot execute or overwrite their target.
    path.unlink(); outside=config/'outside'; outside.write_text('untouched'); path.symlink_to(outside)
    t=Terminal(ROOT/'examples/index.hsml',config,'--cli')
    try:
        t.start(); t.command('define unsafe top',b'saved configuration unavailable')
        t.command('quit',b'BLOODGUILT CURSE'); t.wait_exit()
    finally: t.close()
    assert outside.read_text()=='untouched' and path.is_symlink()
    print('ok - unsafe symbolic-link configuration refused')

# A cancellation must preserve the current view while a slow request is active.
class Slow(http.server.BaseHTTPRequestHandler):
    def log_message(self,*args): pass
    def do_GET(self):
        started.set(); time.sleep(3)
        try:
            self.send_response(200); self.send_header('Content-Type','text/html'); self.end_headers(); self.wfile.write(b'<p>Slow result</p>')
        except (BrokenPipeError,ConnectionResetError): pass
started=threading.Event(); server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Slow)
thread=threading.Thread(target=server.serve_forever,daemon=True); thread.start()
try:
    with tempfile.TemporaryDirectory() as temp:
        t=Terminal(ROOT/'examples/index.hsml',temp,'--signals','--no-config')
        try:
            t.start(); t.drain(); t.key(b'\x1b'); t.wait(b'Command> ')
            t.key(f'open http://127.0.0.1:{server.server_port}/slow\r'.encode('ascii'))
            assert started.wait(3)
            t.key(b'\x03'); t.wait(b'Cancelled (Ctrl-C)'); t.command('info',b'Nodes:')
            t.key(b'\x1b'); t.wait(b'HSML-browser test page'); t.command('quit',b'BLOODGUILT CURSE'); t.wait_exit()
        finally: t.close()
    print('ok - Ctrl-C cancels active HTTP retrieval and preserves current view')
finally:
    server.shutdown(); server.server_close(); thread.join()
