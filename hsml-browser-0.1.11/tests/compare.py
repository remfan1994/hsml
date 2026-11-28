#!/usr/bin/env python3
"""Compare rendering bytes and local process timings with the previous release.
Usage: python3 tests/compare.py OLD_BROWSER NEW_BROWSER
These synthetic fixtures do not establish general network/UI performance.
"""
import os
from pathlib import Path
import random
import statistics
import subprocess
import sys
import tempfile
import time

old, new = (str(Path(p).resolve()) for p in sys.argv[1:])
rng = random.Random(48780)
env = dict(os.environ, LC_ALL=os.environ.get('HSML_TEST_LOCALE', 'C.UTF-8'))
fixtures = {
    'many-tags': '<body>' + '<b title="text">word</b> <span>x</span> '*7000 + '</body>',
    'many-colors': '<body>' + ''.join('<font color="#%06x">x</font>' % rng.randrange(1<<24) for _ in range(12000)) + '</body>',
    'table': '<table border="1" width="100%">' + ''.join('<tr bgcolor="#eee">'+ '<td align="center">x</td>'*16 + '</tr>' for _ in range(256)) + '</table>',
    'plain-text': '<p>' + 'The ordinary human author publishes directly. '*7000 + '</p>',
    'palette-ties': ''.join('<font color="#%02x%02x%02x">x</font>'%(r,g,b) for r in [0,47,48,95,115,135,155,175,195,215,235,255] for g in [0,47,48,95,115,135,155,175,195,215,235,255] for b in [0,47,48,95,115,135,155,175,195,215,235,255]),
    'unicode': '<pre>wide: \u65e5\u672c, combining: e\u0301</pre><table border="1"><tr><td bgcolor="blue">\u65e5<td>word</table>',
    'sparse-table': '<table rules="groups" width="100%"><colgroup><col bgcolor="red" span="4"></colgroup>' + '<tbody>'+('<tr><td rowspan="2">a<td>b</tr><tr bgcolor="green"><td>c</tr>'*100)+'</tbody></table>',
}

def args(binary, path, mode, width):
    return [binary, '--dump', '--color='+mode if mode!='plain' else '--no-color', '--width', str(width), '--links', str(path)]

with tempfile.TemporaryDirectory() as root:
    for label, doc in fixtures.items():
        path = Path(root)/'test.hsml'; path.write_text(doc, encoding='utf-8')
        for width in (20,80,240):
            for mode in ('plain','16','256','24'):
                a,b = (subprocess.run(args(x,path,mode,width),capture_output=True,env=env) for x in (old,new))
                assert (a.returncode,a.stdout,a.stderr)==(b.returncode,b.stdout,b.stderr), (label,width,mode,a.returncode,b.returncode,a.stderr,b.stderr)
        print('PASS byte-identical: '+label)
        if label in ('many-tags','many-colors','table','plain-text'):
            times = [[],[]]
            for trial in range(9):
                for i in ([0,1] if trial%2==0 else [1,0]):
                    start = time.perf_counter()
                    subprocess.run(args((old,new)[i],path,'256',240),stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,check=True,env=env)
                    times[i].append(time.perf_counter()-start)
            a,b=map(statistics.median,times)
            print('MEDIAN %s: %.2f -> %.2f ms (%.1f%% change)'%(label,a*1000,b*1000,(b/a-1)*100))
