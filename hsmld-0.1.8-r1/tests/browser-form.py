#!/usr/bin/env python3
"""Optional real browser/server submission and no-replay test."""
import errno
import fcntl
import os
import pty
import select
import signal
import struct
import sys
import time
import termios

binary, port, tmp = sys.argv[1:]
scheme = os.environ.get("HSML_TEST_SCHEME", "hsml")
assert scheme in ("hsml", "hsmls")
base = scheme + "://127.0.0.1:" + port
pid, fd = pty.fork()
if not pid:
    env = dict(os.environ, TERM='xterm-256color', XDG_CONFIG_HOME=tmp)
    os.execve(binary, [binary, '--no-config', '--cli', '--signals',
                      base+'/form.hsml'], env)
fcntl.ioctl(fd, termios.TIOCSWINSZ,
            struct.pack('HHHH', 24, 100, 0, 0))
buf = b''
def wait(mark):
    global buf
    end = time.monotonic()+6
    while mark not in buf and time.monotonic() < end:
        if select.select([fd], [], [], .1)[0]:
            try: buf += os.read(fd, 65536)
            except OSError as exc:
                if exc.errno == errno.EIO: break
                raise
    assert mark in buf, (mark, buf[-3000:])
    buf = buf[buf.index(mark)+len(mark):]
def key(data): os.write(fd, data)
def command(text, marker):
    key(b'\x1b'); wait(b'Command> ')
    key(text+b'\r'); wait(marker)
try:
    wait(b'BLOODGUILT CURSE'); key(b'\r'); wait(b'Server form test')
    # Real inline focus: the hidden controls are skipped, and the second
    # visible action is the named submit button.
    key(b'\t'); wait(b'Form 1, field 1 (text)')
    key(b'\t'); wait(b'Form 1, field 4 (submit)')
    key(b'\r'); wait(b'Send? (y/N) ')
    key(b'n\r'); wait(b'Submission cancelled')
    key(b'\r'); wait(b'Send? (y/N) ')
    key(b'y\r'); wait(b'Submission received')
    command(b'reload', b'POST response: reload refused')
    command(b'back', b'Server form test')
    command(b'forward', b'no history in that direction')
    command(b'open '+base.encode()+b'/upload.hsml', b'Server upload test')
    key(b'\t'); wait(b'Form 1, field 1 (text)')
    key(b'\t'); wait(b'Form 1, field 2 (file)')
    key(b'\r'); wait(b'File path (blank clears)> ')
    key(os.fsencode(tmp+'/upload.bin')+b'\r'); wait(b'Form 1, field 2 (file)')
    key(b'\t'); wait(b'Form 1, field 3 (submit)')
    key(b'\r'); wait(b'Send? (y/N) '); key(b'y\r'); wait(b'Submission received')
    command(b'quit', b'BLOODGUILT CURSE')
    _, status = os.waitpid(pid, 0); pid = None
    assert os.waitstatus_to_exitcode(status) == 0
finally:
    if pid is not None:
        try: os.kill(pid, signal.SIGKILL)
        except ProcessLookupError: pass
        os.waitpid(pid, 0)
    os.close(fd)
