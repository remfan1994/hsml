/* Deterministic parser/layout stress test. Build with the sanitizer commands
 * documented in README. This is not a coverage-guided fuzzing campaign. */
#include "../src/forms.h"
#include <locale.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <assert.h>

static uint32_t state=0x4a8d12c3u;
static unsigned next(void) { state^=state<<13; state^=state>>17; state^=state<<5; return state; }
static void check(const Doc *d,int width,int blink) {
    Forms fs=forms_parse(d); Page p=layout_forms(d,&fs,width,blink); size_t i,j;
    assert(p.n>0&&p.n<=LINE_LIMIT&&p.nlinks<=LINK_LIMIT);
    for(i=0;i<p.n;i++) {
        assert(p.lines[i].cols<=width);
        for(j=0;j<p.lines[i].n;j++) assert(p.lines[i].v[j].style.link<=p.nlinks);
    }
    for(i=0;i<p.nlinks;i++) if(p.links[i].field) { assert(!fs.failed&&p.links[i].form>0&&p.links[i].form<=fs.n); assert(p.links[i].field<=fs.v[p.links[i].form-1].nf); }
    page_free(&p); forms_free(&fs);
}
int main(void) {
    static const char *parts[]={"<p>","</p>","<a href='x&amp;y'>","</a>","<b>","</b>","<font color='#abc'>","</font>","<center>","</center>","<spacer type=vertical size=99999>","<table border=1>","<tr>","<td>","</table>","<xmp>","</xmp>","<plaintext>","<script>","</script>","<pre>","</pre>","<li>","<ol>","</ol>","<img src='x' alt='y'>","<basefont color=red>","<!--x-->","<unknown>","<div hidden>","&amp; &#x10ffff; &#0; &#27; &invalid;","text text text ","\r\n\t","\033\007\xff\xc2\x9b","<","</","<a href='","\" >","<nobr>","</nobr>","<form>","</form>","<input name=q>","<input type=password value=SECRET>","<select>","<option>","</select>","<label>","</label>","<textarea>","</textarea>","<listing>","</listing>"};
    char buf[8192]; unsigned trial;
    setlocale(LC_CTYPE,"");
    for(trial=0;trial<1200;trial++) {
        size_t at=0; unsigned i,n=next()%300;
        for(i=0;i<n;i++) {
            if(next()%4==0) { unsigned char c=(unsigned char)(next()%255+1); if(at+1>=sizeof buf) break; buf[at++]=(char)c; }
            else { const char *p=parts[next()%(sizeof parts/sizeof parts[0])]; size_t len=strlen(p); if(len>=sizeof buf-at) break; memcpy(buf+at,p,len); at+=len; }
        }
        buf[at]=0;
        Doc d=parse(buf,trial%13==0);
        if(!d.failed) check(&d,20+(int)(next()%221),trial%2);
        doc_free(&d);
    }
    puts("ok - 1200 deterministic malformed/mixed document trials");
    for(trial=0;trial<500;trial++) {
        size_t at=0; unsigned row,col,rows=1+next()%12,cols=1+next()%8;
        at+=(size_t)snprintf(buf+at,sizeof buf-at,"<body bgcolor=white><table border=1 width=\"%u%%\" cellpadding=%u cellspacing=%u>",10+next()%91,next()%33,next()%33);
        for(row=0;row<rows&&at+512<sizeof buf;row++) {
            at+=(size_t)snprintf(buf+at,sizeof buf-at,"<tr>");
            for(col=0;col<cols&&at+512<sizeof buf;col++) {
                at+=(size_t)snprintf(buf+at,sizeof buf-at,"<td rowspan=%u colspan=%u valign=%s><b>word</b> <a href='dest'>link</a>%s</td>",next()%5,1+next()%4,next()%2?"bottom":"top",next()%3?"":"<table border=1><tr><td>inner<td>table</table>");
            }
            at+=(size_t)snprintf(buf+at,sizeof buf-at,"</tr>");
        }
        snprintf(buf+at,sizeof buf-at,"</table></body>");
        Doc d=parse(buf,0);
        if(!d.failed) check(&d,20+(int)(next()%221),trial%2);
        doc_free(&d);
    }
    puts("ok - 500 generated tables with spans, colors, links, nesting and viewport limits");
    return 0;
}
