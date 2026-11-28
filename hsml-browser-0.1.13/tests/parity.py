#!/usr/bin/env python3
"""Historical document syntax tests, using the HTML 4 name-to-codepoint table."""
import html.entities
import os
import pathlib
import subprocess
import sys
import tempfile

browser = str(pathlib.Path(sys.argv[1]).resolve())
with tempfile.TemporaryDirectory() as td:
    path = pathlib.Path(td) / 'test.hsml'
    def dump(src, width=80, *args):
        path.write_text(src, encoding='utf-8')
        p = subprocess.run([browser, '--dump', '--no-color', '--width', str(width), *args, str(path)], capture_output=True, timeout=10, env=dict(os.environ, LC_ALL=os.environ.get('HSML_TEST_LOCALE', 'C.UTF-8')))
        assert p.returncode == 0, p.stderr
        return p.stdout.decode('utf-8')
    entities = dict(html.entities.name2codepoint, apos=39)
    source = '<pre>\n' + '\n'.join(f'{k}=&{k};!' for k in entities) + '\n</pre>'
    text = dump(source, 80)
    for k, code in entities.items():
        assert f'{k}={chr(code)}!\n' in text, (k, code, text[:1000])
    print(f'ok - all {len(entities)-1} HTML 4 named entities plus apos')
    text = dump('<html><head><title>Metadata</title><nextid n=Z100><body><p>Visible body<p>Second paragraph'
                '<menu><li>One<li>Two</menu><ol type=A start=26><li>Last<li>Next<li type=i>Roman<li>Again</ol>'
                '<ul><li type=circle>Round<li type=square>Square<li>Default</ul>'
                '<listing>\n<a href="ignored">&amp;</a>\n</listing><p>End')
    for wanted in ('Visible body', 'Second paragraph', '* One', '* Two', 'Z. Last', 'AA. Next', 'xxviii. Roman', 'AC. Again', 'o Round', '# Square', '* Default', '<a href="ignored">&amp;</a>', 'End'):
        assert wanted in text, (wanted,text)
    assert 'Metadata' not in text
    print('ok - omitted HEAD/P/LI ends, MENU, NEXTID metadata, LISTING, and historical list numbering')
    text = dump('<head><isindex prompt="Keyword search:"><title>Hidden title</title></head>'
                '<body><form><label for=q>Query</label><input id=q name=q size=7 value=abc>'
                '<textarea name=m rows=2 cols=8>Line one\nLine two</textarea>'
                '<select name=sel size=2><optgroup label=Choices><option selected>First<option>Second</optgroup></select>'
                '<input type=checkbox disabled checked><input type=hidden value=HIDDEN>'
                '<input type=password name=pass value=SECRET><input type=submit></form></body>',80,'--links')
    for wanted in ('Keyword search:', '[abc    ]', '[Line one]', '[Line two]', 'First', 'Second', '(disabled)', '[********]', 'Form 1, field 1 (isindex)', 'Form 2, field 1 (text)'):
        assert wanted in text,(wanted,text)
    for unwanted in ('SECRET','HIDDEN','Hidden title','Form 2, field 4 (checkbox)'):
        assert unwanted not in text,(unwanted,text)
    print('ok - live document previews, historical dimensions, head ISINDEX and disabled/hidden/password handling')
    # Verify typed actions survive narrow-grid fallback and retain their model identity.
    for width in (20,40,80,240):
        text = dump('<form><table border=1 width="100%"><tr><td><input name=q size=6 value=Hello>'
                    '<td><a href="next.hsml">Next</a><tr><td colspan=2><button>Send</button></table></form>',width,'--links')
        for wanted in ('Form 1, field 1 (text)', 'Form 1, field 2 (submit)', 'next.hsml'):
            assert wanted in text,(width,wanted,text)
    print('ok - typed form actions in tables at four viewport widths')
