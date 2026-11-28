#!/usr/bin/env python3
"""Regression tests for traditional layout and terminal output."""
import os
import pathlib
import re
import subprocess
import sys
import tempfile
import unicodedata

BROWSER = str(pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else './hsml-browser').resolve())
ENV = dict(os.environ, LC_ALL=os.environ.get('HSML_TEST_LOCALE', 'C.UTF-8'))
SGR = re.compile(r'\x1b\[[0-9;]*m')

def width(s):
    return sum(0 if unicodedata.combining(c) else 2 if unicodedata.east_asian_width(c) in ('W', 'F') else 1 for c in s)

with tempfile.TemporaryDirectory() as tmp:
    file = pathlib.Path(tmp) / 'test.hsml'

    def run(html, cols=80, *args):
        file.write_text(html, encoding='utf-8')
        p = subprocess.run([BROWSER, '--dump', '--width', str(cols), *args, str(file)], env=ENV, capture_output=True, timeout=15)
        assert p.returncode == 0, (p.returncode, p.stderr)
        return p.stdout.decode('utf-8')

    def bounded(text, cols):
        assert all(width(line) <= cols for line in SGR.sub('', text).splitlines()), text

    grid = '''<table border=1 width="100%" cellpadding=8>
    <caption>Title <a href="cap.hsml">caption</a></caption>
    <tr><th colspan=3>HEAD</th></tr>
    <tr><td rowspan=2 valign=bottom id="cell"><b>ONE</b><br><a href="a.hsml">TWO</a></td>
    <td>Words that must wrap at a narrow viewport.</td><td align=right>3</td></tr>
    <tr><td colspan=2><table border=1><tr><td>left</td><td><i>right</i> <a href="b.hsml">nested</a></td></tr></table></td></tr></table>
    <a href="c.hsml">After</a>'''
    text = run(grid, 80, '--links')
    assert '[table: linear view]' not in text, text
    for label in ('caption[1]', 'ONE', 'TWO[2]', 'nested[3]', 'After[4]', '[1] cap.hsml', '[2] a.hsml', '[3] b.hsml', '[4] c.hsml'):
        assert label in text, (label, text)
    assert text.index('Title caption') < text.index('HEAD') < text.index('After')
    bounded(text, 80)
    for cols in (20, 24, 32, 40, 60, 120, 240):
        text = run(grid, cols)
        bounded(text, cols)
        assert 'HEAD' in text and 'After[4]' in text, (cols, text)
    print('ok - wrapping, spans, nested cells, captions and global link numbering at seven widths')

    text = run('<table border=1><caption align=bottom>Bottom <a href="b">B</a></caption><tr><td><a href="a">A</a></td></tr></table>', 40, '--links')
    assert text.index('A[1]') < text.index('Bottom B[2]'), text
    assert '[1] a' in text and '[2] b' in text, text
    print('ok - bottom caption ordering')

    text = run('<table border=1 width="100%" frame=VOID rules=ROWS><tr><td>A<td>B<tr><td>C<td>D</table>', 30)
    assert '|' not in text and '+' not in text and '-' in text, text
    assert all(len(line) == 30 for line in text.splitlines() if line.strip()), text
    text = run('<table frame=BOX rules=NONE width="100%"><tr><td>A<td>B<tr><td>C<td>D</table>', 30)
    lines = [line for line in text.splitlines() if line.strip()]
    assert len(lines) == 4 and lines[0] == '+' + '-' * 28 + '+' and lines[3] == lines[0], text
    assert lines[1].count('|') == 2 and lines[2].count('|') == 2, text
    text = run('<table frame=void rules=groups><colgroup span=1><colgroup span=1><thead><tr><th>A<th>B<tbody><tr><td>C<td>D<tr><td>E<td>F</table>', 40)
    assert '|' in text and '-' in text and '[table: linear view]' not in text, text
    print('ok - frame/rules, group divisions and omitted table end tags')

    text = run('<table border=1 width="100%"><tr><td height=64 valign=top>TOP<td valign=middle>MIDDLE<td valign=bottom>BOTTOM</table>', 40)
    lines = text.splitlines()
    pos = lambda word: next(i for i, line in enumerate(lines) if word in line)
    assert pos('TOP') < pos('MIDDLE') < pos('BOTTOM'), text
    text = run('<table border=1 width="100%" cellpadding=8><tr><td nowrap>Keep words together<td width="70%">Lots of words in the other cell</table>', 80)
    assert 'Keep words together' in text, text
    text = run('<table border=1 width="10%"><tr><td>A<td>B</table>', 40)
    assert '[table: linear view]' not in text, text
    print('ok - vertical alignment, height hints, nowrap preference and minimum table width')

    text = run('<body bgcolor="#010203" text="#102030" link="#0000ff"><p align=center>BODY</p><table border=1 bgcolor="#ffffff" bordercolor="#123456" cellpadding=8 width="100%"><colgroup bgcolor="#eeeeee"><col><col></colgroup><tr bgcolor="#aabbcc"><td bgcolor="#ff0000"><font color="#00ff00"><b>COLOR</b></font><td><a href="a">LINK</a></table><p>END</p></body>', 40, '--color=24')
    for sgr in ('48;2;1;2;3m', '38;2;16;32;48', '38;2;18;52;86', '48;2;255;0;0', '48;2;170;187;204', '38;2;0;255;0', '38;2;0;0;255'):
        assert sgr in text, (sgr, text)
    assert all(width(line) == 40 for line in SGR.sub('', text).splitlines()), text
    assert re.search(r'\x1b\[0;1;38;2;0;255;0;48;2;255;0;0mCOLOR', text), text
    for mode, code in [('256', ';48;5;'), ('16', ';40m')]:
        text = run('<body bgcolor="black" text="white"><p>Color</p></body>', 40, '--color='+mode)
        assert code in text and ';48;2;' not in text, text
    text = run('<body bgcolor="red"><p>Plain</p></body>', 40, '--no-color')
    assert '\x1b' not in text and text.strip() == 'Plain', text
    print('ok - RGB foreground/background, body fill, table/row/cell colors and palette fallbacks')

    text = run('<table border=1 width="100%"><tr><td>&#x4e2d;&#x6587; e&#x301;<td><b>wide &#x754c; text</b></table>', 24)
    assert '\u4e2d\u6587' in text and 'e\u0301' in text, text
    bounded(text, 24)
    text = run('<table border=1>' + '<tr>' + '<td>X</td>' * 33 + '<td><a href="last">Last</a></td></tr></table>', 80, '--links')
    assert '[table: linear view]' in text and 'Last[1]' in text and '[1] last' in text, text
    print('ok - wide and combining characters; bounded oversized-table fallback preserves links')
