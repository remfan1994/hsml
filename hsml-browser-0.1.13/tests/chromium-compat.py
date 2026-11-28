#!/usr/bin/env python3
"""Optional local, author-controlled compatibility probe. Not a runtime dependency.
Uses JavaScript ONLY inside the temporary test harness to inspect computed
styles and native form controls; no HSML document needs scripting.
Run as an ordinary user with a working Chromium sandbox on real systems.
No sandbox bypass is supplied.
"""
import html
import json
import os
import pathlib
import re
import subprocess
import sys
import tempfile

exe = sys.argv[1] if len(sys.argv)>1 else 'chromium'
print(subprocess.check_output([exe,'--version'],text=True).strip(),flush=True)
fixture = '''<!doctype html><html lang="en"><head><meta charset="UTF-8"><title>Compatibility probe</title></head>
<body><b id="b">Bold</b><i id="i">Italic</i><u id="u">Underline</u><strike id="strike">Strike</strike>
<font id="font" color="#123456">Color</font><center id="center">Center</center>
<span id="normal">Normal</span><big id="big">Large</big><tt id="tt">Mono</tt>
<nobr id="nobr">No wrap</nobr><xmp id="xmp"><b>Literal</b></xmp>
<table id="table" border="1" cellpadding="7"><tr><td id="cell">Cell</td></tr></table>
<basefont color="#ff0000"><span id="after">After basefont</span>
<spacer id="spacer" type="block" width="40" height="20"></spacer>
<form id="form" action="/submit" method="post"><label for="q">Query</label><input name="q" id="q" value="hello">
<input type="checkbox" name="c" checked><input name="d" disabled value="omit"><select name="s"><option>One<option selected>Two</select></form>
<pre id="result"></pre><script>
const el = id => document.getElementById(id);
const style = id => getComputedStyle(el(id));
const d = {};
d.b = Number(style('b').fontWeight) >= 700;
d.i = style('i').fontStyle === 'italic';
d.u = style('u').textDecorationLine.includes('underline');
d.strike = style('strike').textDecorationLine.includes('line-through');
d.font = style('font').color === 'rgb(18, 52, 86)';
d.center = style('center').textAlign.includes('center');
d.big = parseFloat(style('big').fontSize) > parseFloat(style('normal').fontSize);
d.tt = style('tt').fontFamily.toLowerCase().includes('monospace');
d.nobr = style('nobr').whiteSpace === 'nowrap';
d.xmp = el('xmp').textContent === '<b>Literal</b>' && !el('xmp').children.length;
d.table = parseFloat(style('table').borderTopWidth) > 0 && style('cell').paddingTop === '7px';
d.forms = JSON.stringify([...new FormData(el('form'))]) === JSON.stringify([['q','hello'],['c','on'],['s','Two']]);
d.basefont_color = style('after').color === 'rgb(255, 0, 0)';
d.spacer_geometry = el('spacer').getBoundingClientRect().width >= 40 && el('spacer').getBoundingClientRect().height >= 20;
el('result').textContent = JSON.stringify(d);
</script></body></html>'''
with tempfile.TemporaryDirectory(prefix='hsml-compat-') as td:
    p=pathlib.Path(td)/'probe.html'; p.write_text(fixture,encoding='ascii')
    args=[exe,'--headless','--disable-background-networking','--no-first-run','--no-default-browser-check','--disable-gpu',f'--user-data-dir={td}/profile','--dump-dom',p.as_uri()]
    if os.getuid()==0:
        sys.exit('Refuse root; run this optional probe as a normal user.')
    result=subprocess.run(args,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,timeout=35,check=True)
    match=re.search(r'<pre id="result">(.*?)</pre>',result.stdout,re.S)
    assert match, result.stdout[-2000:]
    d=json.loads(html.unescape(match.group(1)))
    for k,v in d.items():
        print(k+': '+('observed' if v else 'not observed'))
    assert all(d[k] for k in ('b','i','u','strike','font','center','big','tt','nobr','xmp','table','forms')),d
    print('PASS 12 expected shared behaviors; 2 restoration probes recorded without assuming results.')
