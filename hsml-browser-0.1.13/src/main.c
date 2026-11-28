/* HSML SOURCE TOUR: Entry point and reader-controlled actions. Follow main -> load_view ->
 * retrieve/parse/layout. For external effects read activate, dispatch and
 * submit_form; this is the only interactive form submission gate.
 * See ../AUDIT-TOUR.txt and ../SOURCE-MAP.txt for review routes.
 */
#include "control.h"
#include "forms.h"
#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <locale.h>
#include <langinfo.h>
#include <limits.h>
#include <termios.h>

#define HISTORY_LIMIT 64
#define VISITED_LIMIT 256
/* A View owns the complete current document: source, parsed tree, live
 * forms and rendered page. The UI may replace or reflow the page without
 * refetching the source or discarding form edits.
 */
typedef struct { Resource resource; Doc doc; Page page; Forms forms; size_t top; int forms_ready; } View;
typedef struct { char *url; size_t top; } Visit;
static void view_free(View *v) {
    forms_free(&v->forms);
    page_free(&v->page);
    doc_free(&v->doc);
    resource_free(&v->resource);
    memset(v,0,sizeof *v);
}
static int terminal_width(void) {
    struct winsize ws;
    if(ioctl(STDOUT_FILENO,TIOCGWINSZ,&ws)==0&&ws.ws_col>=20) return ws.ws_col>VIEW_WIDTH_MAX?VIEW_WIDTH_MAX:ws.ws_col;
    return 80;
}
static size_t terminal_height(void) {
    struct winsize ws;
    if(ioctl(STDOUT_FILENO,TIOCGWINSZ,&ws)==0&&ws.ws_row>=8) return (size_t)ws.ws_row-5;
    return 19;
}
static char *error_status;
static void error(const char *s) {
    if(error_status) {
        snprintf(error_status,512,"%s",s);
        return;
    }
    fputs("hsml-browser: ",stderr);
    safe_print(stderr,s);
    fputc('\n',stderr);
}
static void usage(FILE *f) {
    fputs("HSML-browser " VERSION " (" RELEASE_STATUS ")\n"
          "Usage: hsml-browser [--dump | --source] [--width N] [--color=MODE | --ansi | --no-color]\n"
          "                    [--blink] [--links] [--] FILE-OR-URL\n"
          "       hsml-browser --version\n"
          "Native: hsml://localhost/ (TCP port " HSML_PORT "); hsmls://localhost/ (TLS port " HSMLS_PORT ").\n"
          "HTTP(S) and local files also supported.\n"
          "Fullscreen mode is selected on VT-compatible terminals; --line uses the original pager.\n"
          "--dump        Render the complete document without a prompt.\n"
          "--source      Show sanitized source instead of rendering.\n"
          "--width N     Set layout width (20-240 columns).\n"
          "--ansi        Force truecolor ANSI output, even in dump mode.\n"
          "--color=24    Force 24-bit RGB colors.\n"
          "--color=256   Force xterm 256-color approximation.\n"
          "--color=16    Force ANSI 16-color approximation.\n"
          "--color=auto  Detect terminal capability (default).\n"
          "--no-color    Suppress document colors and text effects.\n"
          "--blink       Request terminal blink for legacy blink elements.\n"
          "--links       List numbered links after a dump.\n"
          "--cli / --menu  Escape opens Command> or the menu.\n"
          "--line        Keep the original line-command interface.\n"
          "--accessible  Plain line interface; no colors, blink or screen clearing.\n"
          "--locale-info Show the active character locale and encoding.\n"
          "--signals / --no-signals  Ctrl-C cancels or exits; Ctrl-Z suspends.\n"
          "--no-keys     Ignore saved key bindings for this session.\n"
          "--no-config   Use session-only settings and definitions.\n"
          "--about       Show project information and warning.\n"
          "--help        Show this help.\n",f);
}
static int hex(char c) {
    if(c>='0'&&c<='9') return c-'0';
    if(c>='a'&&c<='f') return c-'a'+10;
    if(c>='A'&&c<='F') return c-'A'+10;
    return -1;
}
static char *fragment(const char *s) {
    size_t j=0;
    char *p=xmalloc(strlen(s)+1);
    while(*s) {
        unsigned char c=(unsigned char)*s++;
        if(c=='%'&&s[0]&&s[1]&&hex(s[0])>=0&&hex(s[1])>=0) {
            c=(unsigned char)(hex(s[0])*16+hex(s[1]));
            s+=2;
        }
        if(!c||c<32||c==127) {
            free(p);
            return NULL;
        }
        p[j++]=(char)c;
    }
    p[j]=0;
    return p;
}
static int jump(View *v,const char *name) {
    size_t l;
    int ok=1;
    char *a=fragment(name);
    if(a&&!*a) v->top=0;
    else if(a&&(l=anchor_line(&v->page,a))!=(size_t)-1) v->top=l<v->page.n?l:v->page.n-1;
    else {
        error("document fragment not found");
        ok=0;
    }
    free(a);
    return ok;
}
/* Build a replacement View off to the side. A failed fetch, parse or
 * interrupted layout leaves the old document intact. Once the candidate
 * is usable, transfer ownership in one assignment.
 */
static int load_view(View *v,const char *dest,int width,int blink,int form,const Submission *body) {
    View next={0}; char err[512],*url=dupstr(dest),*hash=strchr(url,'#');
    if(hash) *hash++=0;
    if(!(form?retrieve_form(url,body,&next.resource,err,sizeof err):retrieve(url,&next.resource,err,sizeof err))) {
        error(err);
        free(url);
        return 0;
    }
    next.doc=parse(next.resource.source,next.resource.plain);
    if(next.doc.failed) {
        error("parser resource limit exceeded (depth or node count)");
        free(url);
        view_free(&next);
        return 0;
    }
    next.forms=forms_parse(&next.doc); next.forms_ready=1;
    next.page=layout_forms(&next.doc,&next.forms,width,blink);
    if(fetch_interrupted()) {
        view_free(&next);
        free(url);
        error("request interrupted");
        return 0;
    }
    if(hash) jump(&next,hash);
    view_free(v); *v=next; free(url); return 1;
}
static int open_view(View *v,const char *dest,int width,int blink) {
    return load_view(v,dest,width,blink,0,NULL);
}
/* A numbered form action has a human label as well as its internal type.
 * Expose that label to readers who use a spoken/plain-text link list.
 * Never append a field value (especially a password). */
static const char *action_label(const View *v,const Link *l) {
    if(l->form&&l->form<=v->forms.n&&l->field&&l->field<=v->forms.v[l->form-1].nf)
        return v->forms.v[l->form-1].fields[l->field-1].label;
    return NULL;
}
static void links(const View *v) {
    size_t i;
    for(i=0;i<v->page.nlinks;i++) {
        printf("[%zu] ",i+1);
        const char *label=action_label(v,&v->page.links[i]);
        safe_print(stdout,v->page.links[i].url);
        if(label&&*label) { fputs(" - ",stdout); safe_print(stdout,label); }
        putchar('\n');
    }
    if(!v->page.nlinks) puts("(no links)");
}
static void info(const View *v) {
    printf("HSML-browser %s (%s)\nDocument: ",VERSION,RELEASE_STATUS);
    safe_print(stdout,v->resource.url);
    printf("\nSource bytes: %zu | Nodes: %u | Lines: %zu | Links: %zu\n",strlen(v->resource.source),v->doc.count,v->page.n,v->page.nlinks);
    printf("Parser/renderer warnings: %d%s\n",v->page.warnings,v->page.truncated?" | Layout limit reached":"");
}
static void screen(const View *v,int ansi,size_t height) {
    size_t i,end=v->top+height; if(end>v->page.n) end=v->page.n;
    fputs("\n--- ",stdout);
    safe_print(stdout,*v->page.title?v->page.title:v->resource.url);
    puts(" ---");
    for(i=v->top;i<end;i++) print_line(stdout,&v->page,&v->page.lines[i],ansi);
    printf("--- Lines %zu-%zu of %zu | %zu links%s ---\n",v->top+1,end,v->page.n,v->page.nlinks,v->page.truncated?" | TRUNCATED":"");
}
/* Count actual input bytes, not strlen(fgets(...)): a NUL byte must
 * never hide part of a command or make us consume the following line.
 * 1 = complete input, 0 = EOF/interruption, -1 = invalid input. */
static int read_line(char *buf,size_t size) {
    size_t n=0; int c,invalid=0,seen=0;
    while((c=fgetc(stdin))!=EOF&&c!='\n') {
        seen=1;
        if(!c||n>=size-1) invalid=1;
        else buf[n++]=(char)c;
    }
    if(ferror(stdin)) { clearerr(stdin); return 0; }
    if(c==EOF&&!seen) return 0;
    if(invalid) { buf[0]=0; error("invalid or overlong input discarded"); return -1; }
    if(n&&buf[n-1]=='\r') n--;
    buf[n]=0; return 1;
}
static void source_pager(const View *v,size_t height) {
    const char *p=v->resource.source; size_t lines=0; char b[5],cmd[32];
    while(*p) {
        uint32_t c=rune(&p);
        if(c=='\r'||c=='\f') c=' ';
        encode(c,b);
        fputs(b,stdout);
        if(c=='\n'&&++lines>=height&&*p) {
            fputs("-- source: Enter=more, q=return -- ",stdout);
            fflush(stdout);
            if(read_line(cmd,sizeof cmd)!=1||eq(cmd,"q")) return;
            lines=0;
        }
    }
    putchar('\n');
}
/* History contains retrieval URLs, not POST transactions. Never turn a
 * POST result into a GET on back/forward, and never retain request bodies. */
static void push(Visit *history,size_t *count,const char *url,size_t top,int posted) {
    if(posted) return;
    if(*count>=HISTORY_LIMIT) {
        free(history[0].url);
        memmove(history,history+1,(HISTORY_LIMIT-1)*sizeof *history);
        (*count)--;
    }
    history[(*count)++]=(Visit){dupstr(url),top};
}
static void clear(Visit *history,size_t *count) { while(*count) free(history[--*count].url); }
typedef struct { char *url[VISITED_LIMIT]; size_t n; } Visited;
static int visited_has(const Visited *s,const char *url) {
    size_t i; for(i=0;i<s->n;i++) if(!strcmp(s->url[i],url)) return 1; return 0;
}
static void visited_add(Visited *s,const char *url) {
    if(!url||visited_has(s,url)) return;
    if(s->n>=VISITED_LIMIT) {
        free(s->url[0]);
        memmove(s->url,s->url+1,(VISITED_LIMIT-1)*sizeof *s->url);
        s->n--;
    }
    s->url[s->n++]=dupstr(url);
}
/* HTML BASE changes relative document targets, not explicit user open
 * commands. The same resolver is used for visited links and form actions. */
static char *document_target(const View *v,const char *target,char *err,size_t n) {
    Resource base=v->resource; char *newbase=NULL,*dest;
    if(v->forms.base&&*v->forms.base) {
        newbase=resolve(&base,v->forms.base,err,n);
        if(!newbase) return NULL;
        base.url=newbase; base.remote=strstr(newbase,"://")!=NULL;
    }
    dest=*target?resolve(&base,target,err,n):dupstr(base.url);
    free(newbase); return dest;
}
/* Resolve visited-link colors only when the view/history changes, not
 * for every keystroke. Local form actions are never visited URLs.
 */
static void visited_update(View *v,const Visited *s) {
    size_t i; char err[128];
    for(i=0;i<v->page.nlinks;i++) {
        Link *l=&v->page.links[i]; char *url;
        if(l->field||l->visited_fg<0) continue;
        url=document_target(v,l->url,err,sizeof err);
        l->visited=url&&visited_has(s,url); free(url);
    }
}
static int follow(View *v,const char *target,int width,int blink,Visited *visited,int user_open) {
    char err[512],*dest,*hash; int ok;
    dest=user_open?resolve(&v->resource,target,err,sizeof err):document_target(v,target,err,sizeof err);
    if(!dest) { error(err); return 0; }
    hash=strchr(dest,'#');
    if(hash&&(size_t)(hash-dest)==strlen(v->resource.url)&&!memcmp(dest,v->resource.url,(size_t)(hash-dest))) {
        if(jump(v,hash+1)) visited_add(visited,dest);
        free(dest);
        return 0;
    }
    ok=open_view(v,dest,width,blink); if(ok) visited_add(visited,dest); free(dest); return ok;
}
/* The canonical command names are stable. Factory synonyms are deliberately
 * resolved AFTER custom names, matching editor's command conventions. */
enum { C_OPEN=1,C_BACK,C_FORWARD,C_RELOAD,C_UP,C_DOWN,C_NEXT,C_PREV,C_TOP,C_END,C_FOLLOW,C_LINKS,C_SOURCE,C_INFO,C_FIND,C_HELP,C_LIST,C_SETTINGS,C_TOGGLE_ESC,C_TOGGLE_SIGNALS,C_BIND,C_UNBIND,C_BINDINGS,C_DEFINE,C_UNDEFINE,C_FUNCTIONS,C_ABOUT,C_SUSPEND,C_QUIT,C_BROWSE,C_FORMS,C_FORM };
static const struct { int id; const char *name,*aliases,*usage,*desc; } commands[]={
 {C_OPEN,"open","g read goto","open [FILE-OR-URL]","Open a document; no argument prompts for a destination."},
 {C_BACK,"back","b","back","Go back in document history."},
 {C_FORWARD,"forward","f","forward","Go forward in document history."},
 {C_RELOAD,"reload","r","reload","Reload the current document."},
 {C_UP,"up","","up","Scroll up one line."},{C_DOWN,"down","","down","Scroll down one line."},
 {C_NEXT,"next-page","n","next-page","Scroll down one screen."},{C_PREV,"previous-page","p","previous-page","Scroll up one screen."},
 {C_TOP,"top","t bof","top","Go to the beginning."},{C_END,"end","e eof","end","Go to the end."},
 {C_FOLLOW,"follow","","follow NUMBER","Follow a numbered document link."},
 {C_LINKS,"links","l","links","Show numbered link destinations."},
 {C_SOURCE,"source","s","source","Read the sanitized document source."},
 {C_INFO,"info","i","info","Show document information."},
 {C_FIND,"find","search","find [TEXT]","Find next case-sensitive match; no text prompts."},
 {C_HELP,"help","?","help [COMMAND]","Show navigation help or command details."},
 {C_LIST,"list","commands","list [WORD]","List commands, optionally filtered."},
 {C_SETTINGS,"settings","options preferences","settings [show]","Open settings or show saved and active values."},
 {C_TOGGLE_ESC,"toggle-esc","","toggle-esc","Switch Escape between command prompt and menu; save."},
 {C_TOGGLE_SIGNALS,"toggle-signals","","toggle-signals","Switch Ctrl-C between exit and cancel; save. Ctrl-Z suspends."},
 {C_BIND,"bind","key","bind KEY COMMAND","Save a hotkey; e.g. bind F2 reload."},
 {C_UNBIND,"unbind","unkey","unbind KEY","Remove a user-defined hotkey."},
 {C_BINDINGS,"bindings","keys keymap","bindings","Show saved user hotkeys."},
 {C_DEFINE,"define","def","define NAME COMMAND","Save a custom name; e.g. define home open https://example.org/."},
 {C_UNDEFINE,"undefine","undef delete-function","undefine NAME","Remove a custom command; restore any displaced synonym."},
 {C_FUNCTIONS,"functions","user-commands definitions","functions [reload]","List definitions or reload saved configuration."},
 {C_ABOUT,"about","","about","Show project information and Bloodguilt Curse warning."},
 {C_SUSPEND,"suspend","pause","suspend","Restore the terminal and suspend; use fg to resume."},
 {C_QUIT,"quit","q q!","quit","Exit the browser."},
 {C_BROWSE,"browse","movement","browse","Return to document navigation."},
 {C_FORMS,"forms","","forms","List historical forms in this document."},
 {C_FORM,"form","","form [NUMBER]","Open a form for reader-controlled editing and submission."}
};
#define NCMD (sizeof commands/sizeof commands[0])
static int canonical(const char *name) {
    size_t i;
    for(i=0;i<NCMD;i++) if(!strcmp(name,commands[i].name)) return commands[i].id;
    return 0;
}
static int synonym(const char *name) {
    size_t i,n=strlen(name);
    for(i=0;i<NCMD;i++) {
        const char *p=commands[i].aliases;
        while(*p) {
            const char *end=strchr(p,' ');
            size_t z=end?(size_t)(end-p):strlen(p);
            if(z==n&&!strncmp(p,name,n)) return commands[i].id;
            if(!end) break;
            p=end+1;
        }
    }
    return 0;
}
int valid_definition(const char *name) {
    const unsigned char *p=(const unsigned char *)name;
    if(!*p||strlen(name)>48||canonical(name)) return 0;
    if(!strcmp(name,"?")||!strcmp(name,"q!")) return 1;
    if(*p<'a'||*p>'z') return 0;
    for(;*p;p++) if(!((*p>='a'&&*p<='z')||(*p>='0'&&*p<='9')||*p=='-'||*p=='_')) return 0;
    return 1;
}
static const char about_text[]="HSML-browser " VERSION " (" RELEASE_STATUS ")\n"
    "Independent terminal reference browser for Human Scale Markup Language.\n"
    "Design by remfan1994 | Published by ThatIAm.vip\n\n"
    "BLOODGUILT CURSE\n" WARNING_TEXT "\n";
static const char navigation_help[]=
    "MOVEMENT\n"
    "  Up/Down or k/j: scroll one line.\n"
    "  Left/Right or h/l: previous/next link or control. Tab/Shift-Tab also select.\n"
    "  Enter: follow link or edit/activate control; otherwise next page.\n"
    "  PgUp/PgDn or p/n, y/v: page up/down. Space: next page.\n"
    "  Home/End or g/G: document beginning/end.\n"
    "  b/f: back/forward. /: find.\n"
    "  Esc: command prompt or menu. Blank command returns to movement.\n"
    "  Esc from Command>: quit confirmation. Esc in a viewer: return.\n"
    "  Ctrl-C: exit or cancel, according to settings. Ctrl-Z: suspend.\n"
    "\nCOMMANDS\n"
    "  list [WORD], help NAME, settings, bind KEY COMMAND, bindings,\n"
    "  define NAME COMMAND, functions, unbind KEY, undefine NAME.\n"
    "  Space toggles selected checkbox/radio; Alt+accesskey activates.\n  forms lists forms; form NUMBER opens its fields.\n  No user hotkeys are installed by default. No shell execution.\n"
    "\nLINE MODE\n"
    "  Enter/n: next page; p: previous; t/e: top/end; NUMBER: follow;\n"
    "  g URL: open; b/f: history; r: reload; /TEXT: find; s: source;\n"
    "  l: links; i: information; ?: help; q: quit.\n";
typedef struct {
    View *v; Page aux; char *aux_text; const char *aux_title; size_t aux_top,selected;
    Visit back[HISTORY_LIMIT],forward[HISTORY_LIMIT]; size_t nb,nf;
    Visited visited; Prefs prefs;
    int full,ansi,blink,fixedwidth,width,menu,signals,no_keys,done,rc;
    int menu_request, visited_dirty;
    size_t height; char status[512],last_find[COMMAND_LIMIT];
    char *history[24]; size_t nh;
} Ui;
static void notice(Ui *u,const char *s) {
    snprintf(u->status,sizeof u->status,"%s",s);
    if(!u->full) {
        safe_print(stdout,s);
        putchar('\n');
    }
}
/* Auxiliary help, source and review pages have their own layout and
 * scroll position. Closing one returns to the live document unchanged.
 */
static void close_aux(Ui *u) {
    page_free(&u->aux);
    wipe_string(u->aux_text);
    u->aux_text=NULL;
    u->aux_title=NULL;
    u->aux_top=0;
}
static void layout_aux(Ui *u) {
    Doc d=parse(u->aux_text,1);
    page_free(&u->aux);
    u->aux=layout(&d,u->width,0);
    doc_free(&d);
    if(u->aux_top>=u->aux.n) u->aux_top=u->aux.n?u->aux.n-1:0;
}
static void show_text(Ui *u,const char *title,const char *text) {
    if(!u->full) {
        safe_print(stdout,text);
        putchar('\n');
        return;
    }
    close_aux(u);
    u->aux_text=dupstr(text);
    u->aux_title=title;
    layout_aux(u);
}
static const Page *current_page(Ui *u) { return u->aux_text?&u->aux:&u->v->page; }
static size_t *current_top(Ui *u) { return u->aux_text?&u->aux_top:&u->v->top; }
static size_t last_top(Ui *u) {
    size_t n=current_page(u)->n;
    return n>u->height?n-u->height:0;
}
static void scroll(Ui *u,int direction,size_t step) {
    size_t *top=current_top(u),end=last_top(u);
    if(direction<0) *top=*top>step?*top-step:0;
    else if(*top<end) *top=step>end-*top?end:*top+step;
}
static void focus_visible(Ui *u) {
    Page *p=&u->v->page; size_t ln;
    if(!u->selected||u->selected>p->nlinks) return;
    ln=p->links[u->selected-1].line;
    if(ln>=p->n) { u->selected=0; return; }
    if(ln<u->v->top||ln>=u->v->top+u->height) u->v->top=ln;
}
/* Reflow from the parsed document and live form state. Never retrieve the
 * page or reconstruct field values merely to redraw the terminal. */
static void reflow(Ui *u) {
    Page *p=&u->v->page; size_t old=u->v->top,n=p->n,i,form=0,field=0; char *url=NULL;
    if(u->selected&&u->selected<=p->nlinks) {
        const Link *l=&p->links[u->selected-1];
        form=l->form;
        field=l->field;
        if(!field) url=dupstr(l->url);
    }
    page_free(p);
    *p=layout_forms(&u->v->doc,&u->v->forms,u->width,u->blink);
    u->visited_dirty=1;
    u->v->top=n?old*p->n/n:0; if(u->v->top>=p->n) u->v->top=p->n-1;
    if(field||url) {
        /* Keep the same selected control across table fallback or resize. */
        size_t oldselected=u->selected; u->selected=0;
        if(url&&oldselected<=p->nlinks&&!p->links[oldselected-1].field&&!strcmp(p->links[oldselected-1].url,url)) u->selected=oldselected;
        else for(i=0;i<p->nlinks;i++) if(field?(p->links[i].field==field&&p->links[i].form==form):(!p->links[i].field&&!strcmp(p->links[i].url,url))) {
            u->selected=i+1;
            break;
        }
        focus_visible(u);
    } else u->selected=0;
    free(url);
}
static void geometry(Ui *u) {
    int width=u->fixedwidth?u->fixedwidth:terminal_width();
    if(u->full&&width>terminal_width()) width=terminal_width();
    u->height=terminal_height(); u->width=width;
    if(width!=u->v->page.width) reflow(u);
    if(u->aux_text&&u->aux.width!=width) layout_aux(u);
}
static void clipped(const char *s,int width) {
    char b[5];
    while(*s&&width>0) {
        uint32_t c=rune(&s);
        int w;
        if(c=='\n'||c=='\r'||c=='\t'||c=='\f') c=' ';
        w=columns(c);
        if(w>width) break;
        encode(c,b);
        fputs(b,stdout);
        width-=w;
    }
}
static void row(size_t n) { printf("\033[%zu;1H\033[0m\033[2K",n); }
/* Redraw the terminal viewport from the current page. Document glyphs
 * use the renderer; chrome/status strings use the clipped safe printer.
 * This alpha redraws the whole viewport, not only changed rows.
 */
static void draw(Ui *u) {
    const Page *p=current_page(u);
    size_t top=*current_top(u),i,end=top+u->height;
    char buf[256];
    int width=terminal_width(); struct winsize ws;
    if(!u->full) { screen(u->v,u->ansi,u->height); return; }
    if(ioctl(STDOUT_FILENO,TIOCGWINSZ,&ws)==0&&((ws.ws_col&&ws.ws_col<20)||(ws.ws_row&&ws.ws_row<8))) {
        fputs("\033[0m\033[2J\033[HResize terminal (20x8 minimum)",stdout);
        fflush(stdout);
        return;
    }
    fputs("\033[?25l\033[0m\033[2J\033[H",stdout);
    clipped(u->aux_title?u->aux_title:*p->title?p->title:u->v->resource.url,width);
    if(end>p->n) end=p->n;
    for(i=top;i<end;i++) {
        row(i-top+2);
        print_line_selected(stdout,p,&p->lines[i],u->ansi,u->aux_text?0:u->selected);
    }
    row(u->height+2);
    snprintf(buf,sizeof buf,"%zu-%zu/%zu | %zu links%s | early alpha",p->n?top+1:0,end,p->n,p->nlinks,p->truncated?" | TRUNCATED":"");
    clipped(buf,width);
    row(u->height+3);
    if(*u->status) clipped(u->status,width);
    else if(u->selected&&!u->aux_text&&u->selected<=p->nlinks) { snprintf(buf,sizeof buf,"[%zu] ",u->selected); clipped(buf,width); { const Link *l=&p->links[u->selected-1];
        clipped(l->url,width-(int)strlen(buf));
        if(width>(int)(strlen(buf)+strlen(l->url)+3)&&l->field&&l->form&&l->form<=u->v->forms.n&&l->field<=u->v->forms.v[l->form-1].nf) {
            fputs(" - ",stdout);
            clipped(u->v->forms.v[l->form-1].fields[l->field-1].label,width-(int)strlen(buf)-(int)strlen(l->url)-3);
        }
    } }
    else clipped(u->aux_text?"Esc returns to document":"Esc: commands/menu | Arrows/hjkl: move | Enter: follow",width);
    row(u->height+4);
    clipped(u->aux_text?"PgUp/PgDn: scroll | Esc: return":"Tab: link/control | /: find | b/f: history",width);
    fflush(stdout);
}
/* All signal handling occurs here in normal control flow, never inside a
 * signal handler. No malloc, stdio or terminal changes in a handler. */
/* Process signal flags outside the signal handler. Stop/continue restores
 * terminal modes; Ctrl-C either cancels or exits according to settings.
 * Resize recomputes geometry without fetching the current document.
 */
static int events(Ui *u) {
    if(pending_exit) { u->rc=128+(int)pending_exit; u->done=1; return 1; }
    if(pending_stop) { terminal_suspend(); return 1; }
    if(pending_interrupt) {
        pending_interrupt=0;
        if(u->signals) notice(u,"Cancelled (Ctrl-C)");
        else {
            u->rc=130;
            u->done=1;
        }
        return 1;
    }
    if(pending_resize) { pending_resize=0; geometry(u); return 1; }
    return 0;
}
static void history_add(Ui *u,const char *s) {
    if(!*s||(u->nh&&!strcmp(s,u->history[u->nh-1]))) return;
    if(u->nh==24) {
        free(u->history[0]);
        memmove(u->history,u->history+1,23*sizeof u->history[0]);
        u->nh--;
    }
    u->history[u->nh++]=dupstr(s);
}
static size_t prevchar(const char *b,size_t p) {
    if(p) {
        --p;
        while(p&&((unsigned char)b[p]&0xc0)==0x80) --p;
    }
    return p;
}
static size_t nextchar(const char *b,size_t p,size_t n) {
    if(p<n) {
        p++;
        while(p<n&&((unsigned char)b[p]&0xc0)==0x80) p++;
    }
    return p;
}
/* Bracketed paste is consumed as data, never as movement commands or Enter.
 * In a command prompt, line breaks are converted to spaces. */
static int paste(Ui *u,char *b,size_t cap,size_t *len,size_t *pos) {
    static const char end[]="\033[201~"; size_t match=0; int k,overflow=0;
    for(;;) {
        k=terminal_byte(-1);
        if(k==K_WAKE) {
            int cancelled=pending_interrupt||pending_stop||pending_exit;
            events(u);
            if(u->done||cancelled) {
                /* Flush queued paste before any subsequent commands. */
                (void)tcflush(STDIN_FILENO,TCIFLUSH);
                return -1;
            }
            continue;
        }
        if(k==K_EOF) {
            u->done=1;
            return -1;
        }
        if(k>=256) continue;
        if(k==(unsigned char)end[match]) {
            if(++match==sizeof end-1) return overflow;
            continue;
        }
        match=0; if(k==27) { match=1; continue; }
        if(k=='\r'||k=='\n'||k=='\t') k=' ';
        if(b&&k>=32&&k!=127) {
            if(*len+1>=cap) overflow=1;
            else { memmove(b+*pos+1,b+*pos,*len-*pos+1); b[(*pos)++]=(char)k; (*len)++; }
        }
    }
}
/* Return 1 for Enter, 0 for a cancelled prompt, -1 for Escape. */
/* Prompt is a separate input mode: editing keys work on its own buffer,
 * not the document or user hotkeys. hist controls command history and
 * password masking; form values never enter command history.
 */
static int prompt(Ui *u,const char *label,char *b,size_t cap,int hist) {
    size_t n=strlen(b),pos=n,hidx=u->nh; int k,overflow=0;
    if(!u->full) {
        struct termios saved,masked; int rc,secret=hist<0;
        if(secret) {
            if(tcgetattr(STDIN_FILENO,&saved)<0) return 0;
            masked=saved;
            masked.c_lflag&=(tcflag_t)~ECHO;
            if(tcsetattr(STDIN_FILENO,TCSAFLUSH,&masked)<0) return 0;
        }
        printf("%s",label); fflush(stdout); rc=read_line(b,cap);
        if(secret) { (void)tcsetattr(STDIN_FILENO,TCSANOW,&saved); putchar('\n'); }
        return rc==1&&!fetch_interrupted();
    }
    for(;;) {
        int avail=terminal_width()-(int)strlen(label),cursorcols=0;
        size_t start=0,j;
        const char *p;
        char tmp[COMMAND_LIMIT];
        if(avail<1) avail=1;
        /* Keep the insertion point on-screen. Rendering is sanitized even
         * when a pasted URL or command contains malformed UTF-8. */
        for(j=0;j<pos;) {
            p=b+j;
            cursorcols+=hist<0?(p++,1):columns(rune(&p));
            j=(size_t)(p-b);
        }
        while(cursorcols>=avail&&start<pos) {
            p=b+start;
            cursorcols-=hist<0?(p++,1):columns(rune(&p));
            start=(size_t)(p-b);
        }
        row(u->height+4);
        clipped(label,terminal_width());
        if(hist<0) {
            size_t z=strlen(b+start);
            if(z>=sizeof tmp) z=sizeof tmp-1;
            memset(tmp,'*',z);
            tmp[z]=0;
        } else snprintf(tmp,sizeof tmp,"%s",b+start);
        clipped(tmp,avail);
        printf("\033[%zu;%dH\033[?25h",u->height+4,(int)strlen(label)+cursorcols+1);
        fflush(stdout);
        k=terminal_key();
        if(k==K_WAKE) {
            int cancel=pending_interrupt||pending_stop||pending_exit;
            events(u);
            if(u->done||cancel) return 0;
            draw(u);
            continue;
        }
        if(k==K_EOF) { u->done=1; return 0; }
        if(k==27) return -1;
        if(k==13||k==10) {
            if(overflow) {
                notice(u,"Overlong input discarded; nothing executed");
                return 0;
            }
            if(hist>0) history_add(u,b);
            return 1;
        }
        if(k==K_PASTE) {
            int r=paste(u,b,cap,&n,&pos);
            if(r<0||u->done) return 0;
            if(r>0) overflow=1;
            continue;
        }
        if(k==K_LEFT||k==2) pos=prevchar(b,pos);
        else if(k==K_RIGHT||k==6) pos=nextchar(b,pos,n);
        else if(k==K_HOME||k==1) pos=0;
        else if(k==K_END||k==5) pos=n;
        else if(k==127||k==8) {
            if(pos) {
                size_t q=prevchar(b,pos);
                memmove(b+q,b+pos,n-pos+1);
                n-=pos-q;
                pos=q;
            }
        }
        else if(k==K_DELETE) {
            if(pos<n) {
                size_t q=nextchar(b,pos,n);
                memmove(b+pos,b+q,n-q+1);
                n-=q-pos;
            }
        }
        else if(k==21) { b[0]=0; n=pos=0; overflow=0; }
        else if(hist>0&&(k==K_UP||k==K_DOWN)) {
            if(k==K_UP&&hidx) hidx--;
            else if(k==K_DOWN&&hidx<u->nh) hidx++;
            snprintf(b,cap,"%s",hidx<u->nh?u->history[hidx]:"");
            pos=n=strlen(b);
            overflow=0;
        }
        else if(u->aux_text&&(k==K_PGUP||k==K_PGDN)) {
            scroll(u,k==K_PGUP?-1:1,u->height);
            draw(u);
        }
        else if(k>=32&&k<256&&k!=127) {
            if(n+1>=cap) overflow=1;
            else {
                memmove(b+pos+1,b+pos,n-pos+1);
                b[pos++]=(char)k;
                n++;
            }
        }
    }
}
static int confirm_quit(Ui *u) {
    char b[16]="";
    int r=prompt(u,"Really quit? (Y/n) ",b,sizeof b,0);
    return r==1&&(!*b||eq(b,"y")||eq(b,"yes"));
}
/* Positive tabindex values precede zero/default; equal values retain
 * document order. Negative values can be invoked by number, not Tab. */
static size_t focus_rank(const Link *l,size_t index) {
    return (size_t)(l->tab>0?l->tab:32768)*(LINK_LIMIT+1u)+index;
}
/* Find the next or previous eligible action using historical focus rank.
 * The bounded scan skips invisible and negative-tabindex actions, wraps
 * at either end, and scrolls the selected action into view.
 */
static void select_link(Ui *u,int dir) {
    Page *p=&u->v->page; size_t i,best=0,wrap=0,rank=0,br=0,wr=0;
    if(u->aux_text||!p->nlinks) {
        notice(u,"No document links or controls to select");
        return;
    }
    if(u->selected&&u->selected<=p->nlinks) rank=focus_rank(&p->links[u->selected-1],u->selected);
    for(i=0;i<p->nlinks;i++) {
        const Link *l=&p->links[i]; size_t r;
        if(l->tab<0||l->line>=p->n) continue;
        r=focus_rank(l,i+1);
        if(!wrap||(dir>0?r<wr:r>wr)) { wrap=i+1; wr=r; }
        if((!u->selected||(dir>0?r>rank:r<rank))&&(!best||(dir>0?r<br:r>br))) {
            best=i+1;
            br=r;
        }
    }
    u->selected=best?best:wrap; focus_visible(u); *u->status=0;
}
/* Copy the destination before replacing a View: it may point into the
 * current page link table. Only successful navigation updates history;
 * a same-document fragment moves the current scroll position.
 */
static void navigate(Ui *u,const char *target,int user_open) {
    char *oldurl=dupstr(u->v->resource.url),*copy=dupstr(target);
    size_t oldtop=u->v->top;
    int changed,posted=u->v->resource.posted;
    if(u->full) {
        row(u->height+3);
        clipped("Opening document...",terminal_width());
        fflush(stdout);
    }
    changed=(user_open&&copy[0]=='/'&&copy[1]!='/')?open_view(u->v,copy,u->width,u->blink):follow(u->v,copy,u->width,u->blink,&u->visited,user_open);
    if(changed||copy[0]=='#') u->visited_dirty=1;
    if(changed) {
        push(u->back,&u->nb,oldurl,oldtop,posted);
        clear(u->forward,&u->nf);
        close_aux(u);
        u->selected=0;
    }
    else if(copy[0]=='#'&&u->v->top!=oldtop) {
        push(u->back,&u->nb,oldurl,oldtop,posted);
        clear(u->forward,&u->nf);
        close_aux(u);
    }
    free(oldurl); free(copy);
}
/* History contains URLs and scroll positions, not cached documents or
 * form values. Fetch before moving entries between stacks so a failed
 * request does not erase the way back.
 */
static void go_history(Ui *u,int backwards) {
    Visit *from=backwards?u->back:u->forward,*to=backwards?u->forward:u->back;
    size_t *nc=backwards?&u->nb:&u->nf,*nt=backwards?&u->nf:&u->nb;
    Visit *dest; if(!*nc) { error("no history in that direction"); return; } dest=&from[*nc-1];
    { char *oldurl=dupstr(u->v->resource.url); size_t oldtop=u->v->top; int posted=u->v->resource.posted;
      if(open_view(u->v,dest->url,u->width,u->blink)) {
          u->visited_dirty=1; u->v->top=dest->top<u->v->page.n?dest->top:u->v->page.n-1;
          free(dest->url);
          --*nc;
          push(to,nt,oldurl,oldtop,posted);
          close_aux(u);
          u->selected=0;
      }
      free(oldurl);
    }
}
/* Search rendered lines, reusing a UTF-8 buffer across the scan. This
 * is a case-sensitive display search, not raw-source or Unicode-normalized
 * search; it wraps once around the current page.
 */
static void find_text(Ui *u,const char *s) {
    size_t k,*top=current_top(u); const Page *p=current_page(u); if(!*s||!p->n) return;
    size_t cap=256; char *buf=xmalloc(cap);
    for(k=1;k<=p->n;k++) { size_t i=(*top+k)%p->n,j,at=0,need; const Line *l=&p->lines[i]; char b[5];
        need=l->n*4+1;
        if(need>cap) { cap=need>cap*2?need:cap*2; buf=xrealloc(buf,cap); }
        for(j=0;j<l->n;j++) {
            int z=encode(l->v[j].c,b);
            memcpy(buf+at,b,(size_t)z);
            at+=(size_t)z;
        }
        buf[at]=0;
        if(strstr(buf,s)) { free(buf); *top=i; return; }
    }
    free(buf); error("text not found (case-sensitive)");
}
/* Bounded text builder for local UI pages, not a document interpreter. */
typedef struct { char *s; size_t n,cap; } Text;
static void text_add(Text *t,const char *s) {
    size_t n=strlen(s);
    if(n>SOURCE_LIMIT-t->n) return;
    if(t->n+n+1>t->cap) {
        size_t c=t->cap?t->cap*2:1024;
        if(c<t->n+n+1) c=t->n+n+1;
        t->s=xrealloc(t->s,c);
        t->cap=c;
    }
    memcpy(t->s+t->n,s,n+1);
    t->n+=n;
}
static void text_show(Ui *u,const char *title,Text *t) {
    show_text(u,title,t->s?t->s:"(empty)");
    wipe_string(t->s);
}
static void command_list(Ui *u,const char *filter,int detailed) {
    Text t={0}; size_t i; char buf[1024]; int matches=0;
    if(detailed&&!*filter) { show_text(u,"Help",navigation_help); return; }
    if(detailed&&*filter&&!canonical(filter)) {
        const char *custom=entry_get(u->prefs.defs,u->prefs.nd,filter);
        if(custom) {
            text_add(&t,"Custom command: ");
            text_add(&t,filter);
            text_add(&t," = ");
            text_add(&t,custom);
            text_add(&t,"\n");
            text_show(u,"Help",&t);
            return;
        }
    }
    for(i=0;i<NCMD;i++) {
        if(*filter&&(detailed?(commands[i].id!=canonical(filter)&&commands[i].id!=synonym(filter)):(!strstr(commands[i].name,filter)&&!strstr(commands[i].aliases,filter)&&!strstr(commands[i].desc,filter)))) continue;
        snprintf(buf,sizeof buf,"%s\n  %s\n",commands[i].usage,commands[i].desc);
        text_add(&t,buf);
        { char *a=dupstr(commands[i].aliases),*p=a,*word; int any=0;
          while(p&&*p) {
              word=p;
              p=strchr(p,' ');
              if(p) *p++=0;
              if(*word&&!entry_get(u->prefs.defs,u->prefs.nd,word)) {
                  text_add(&t,any?", ":"  Synonyms: ");
                  text_add(&t,word);
                  any=1;
              }
          }
          if(any) text_add(&t,"\n");
          free(a); }
        text_add(&t,"\n"); matches++;
    }
    if(!matches) text_add(&t,"No matching built-in commands. Use functions to see custom names.\n");
    text_show(u,detailed?"Help":"Command list",&t);
}
static void entries_show(Ui *u,int binding) {
    Entry *e=binding?u->prefs.binds:u->prefs.defs;
    size_t i,n=binding?u->prefs.nb:u->prefs.nd;
    Text t={0};
    if(!n) text_add(&t,binding?"No user-defined hotkeys.\n":"No custom commands.\n");
    for(i=0;i<n;i++) {
        text_add(&t,e[i].name);
        text_add(&t," = ");
        text_add(&t,e[i].command);
        text_add(&t,"\n");
    }
    if(binding&&u->no_keys) text_add(&t,"Saved keys are disabled for this session.\n");
    text_show(u,binding?"Bindings":"Custom commands",&t);
}
static void settings_show(Ui *u) {
    Text t={0};
    char buf[256];
    snprintf(buf,sizeof buf,"Escape: %s (saved: %s)\nCtrl-C: %s (saved: %s)\nCtrl-Z: suspend, restore terminal\nUser hotkeys: %s\nConfig: ",u->menu?"Menu":"Command line",u->prefs.menu?"Menu":"Command line",u->signals?"Cancel":"Exit",u->prefs.signals?"Cancel":"Exit",u->no_keys?"Disabled":"Enabled");
    text_add(&t,buf);
    text_add(&t,u->prefs.path?u->prefs.path:"session only / unavailable");
    text_add(&t,"\n\ntoggle-esc\ntoggle-signals\nfunctions reload\n");
    text_show(u,"Settings",&t);
}
static void toggle_setting(Ui *u,int menu) {
    int *active=menu?&u->menu:&u->signals,*saved=menu?&u->prefs.menu:&u->prefs.signals,old=*saved;
    char err[256];
    *saved=!*active;
    if(!prefs_save(&u->prefs,err,sizeof err)) {
        *saved=old;
        error(err);
        return;
    }
    *active=*saved;
    notice(u,menu?(*active?"Escape: Menu":"Escape: Command line"):(*active?"Ctrl-C: Cancel":"Ctrl-C: Exit"));
}
static char *split(char *s) {
    while(*s&&!ascii_space((unsigned char)*s)) s++;
    if(*s) {
        *s++=0;
        while(ascii_space((unsigned char)*s)) s++;
    }
    return s;
}
static char *trim(char *s) {
    size_t n;
    while(ascii_space((unsigned char)*s)) s++;
    n=strlen(s);
    while(n&&ascii_space((unsigned char)s[n-1])) s[--n]=0;
    return s;
}
static int positive_id(const char *s,size_t max,size_t *id) {
    unsigned long n;
    char *end;
    if(*s<'0'||*s>'9') return 0;
    errno=0;
    n=strtoul(s,&end,10);
    if(errno||*end||!n||n>max) return 0;
    *id=(size_t)n;
    return 1;
}
/* Forms live with the current document, independently of terminal geometry.
 * No value entry goes through the command dispatcher or command history. */
static int ready_forms(Ui *u) {
    if(!u->v->forms_ready) { u->v->forms=forms_parse(&u->v->doc); u->v->forms_ready=1; }
    if(u->v->forms.failed) {
        error("Form limit or ambiguous nested form; no submissions permitted");
        return 0;
    }
    return 1;
}
static void list_forms(Ui *u) {
    Text t={0}; size_t i; char b[96];
    if(!ready_forms(u)) return;
    for(i=0;i<u->v->forms.n;i++) { const Form *f=&u->v->forms.v[i];
        snprintf(b,sizeof b,"%zu. %s ",i+1,f->index?"ISINDEX":f->method);
        text_add(&t,b);
        text_add(&t,*f->name?f->name:"(unnamed)");
        text_add(&t," -> ");
        text_add(&t,*f->action?f->action:"(document URL)");
        text_add(&t,"\n");
    }
    if(!u->v->forms.n) text_add(&t,"No forms in this document.\n");
    text_add(&t,"\nCommand> form NUMBER opens the selected form.\n"); text_show(u,"Forms",&t);
}
static void field_list(Ui *u,const Form *f,size_t id) {
    Text t={0}; size_t i,j; char b[128];
    snprintf(b,sizeof b,"Form %zu - %s\n",id+1,f->index?"ISINDEX":f->method); text_add(&t,b);
    for(i=0;i<f->nf;i++) { const Field *c=&f->fields[i];
        if(c->type==F_HIDDEN) continue;
        snprintf(b,sizeof b,"%zu. [%s%s%s] ",i+1,field_type(c->type),c->disabled?", disabled":"",c->readonly?", readonly":"");
        text_add(&t,b);
        text_add(&t,c->label);
        text_add(&t,": ");
        if(c->type==F_PASSWORD) text_add(&t,*c->value?"(masked)":"(empty)");
        else if(c->type==F_CHECK||c->type==F_RADIO) {
            text_add(&t,c->on?"[x] ":"[ ] ");
            text_add(&t,c->value);
        }
        else if(c->type==F_SELECT) {
            for(j=0;j<c->nc;j++) if(c->choices[j].on) {
                text_add(&t,"[");
                text_add(&t,c->choices[j].label);
                text_add(&t,"] ");
            }
        }
        else if(c->type==F_FILE) {
            if(c->file_data) {
                text_add(&t,c->value);
                snprintf(b,sizeof b," (%zu bytes)",c->file_len);
                text_add(&t,b);
            } else text_add(&t,"(no file selected)");
        }
        else if(c->type==F_IMAGE) text_add(&t,"(not yet supported)");
        else text_add(&t,c->value);
        text_add(&t,"\n");
    }
    text_add(&t,"\nField number: edit/activate | reset | send (ISINDEX/single-field form) | done\n");
    text_add(&t,u->full?"PgUp/PgDn: scroll | Esc: leave form\n":"Type done to leave the form. Ctrl-C cancels if signals are enabled.\n");
    text_show(u,"Form controls",&t);
    if(u->full) draw(u);
}
/* Edit multiple selections in a temporary array and commit on acceptance.
 * Cancel leaves the original values unchanged. For single selection,
 * choosing one enabled option commits immediately.
 */
static void edit_choices(Ui *u,Field *c) {
    size_t i,id; char cmd[64],b[64]; int *selected=xmalloc((c->nc?c->nc:1)*sizeof *selected);
    for(i=0;i<c->nc;i++) selected[i]=c->choices[i].on;
    while(!u->done) { Text t={0};
        for(i=0;i<c->nc;i++) { if(*c->choices[i].group&&(!i||strcmp(c->choices[i-1].group,c->choices[i].group))) { text_add(&t,c->choices[i].group); text_add(&t,":\n"); }
            snprintf(b,sizeof b,"%zu. [%c] %s",i+1,selected[i]?'x':' ',c->choices[i].disabled?"(disabled) ":"");
            text_add(&t,b);
            text_add(&t,c->choices[i].label);
            text_add(&t,"\n");
            }
        text_add(&t,c->multiple?"Number toggles; Enter on blank accepts. ":"Number selects. ");
        text_add(&t,u->full?"Esc cancels.\n":"Ctrl-C cancels if signals are enabled.\n");
        text_show(u,"Choices",&t);
        if(u->full) draw(u);
        *cmd=0; if(prompt(u,"Choice> ",cmd,sizeof cmd,0)!=1) break;
        if(!*cmd&&c->multiple) { for(i=0;i<c->nc;i++) c->choices[i].on=selected[i]; break; }
        if(!positive_id(cmd,c->nc,&id)||c->choices[id-1].disabled) {
            notice(u,"Choose an enabled option");
            continue;
        }
        if(c->multiple) selected[id-1]=!selected[id-1];
        else {
            for(i=0;i<c->nc;i++) c->choices[i].on=i==id-1;
            break;
        }
    }
    free(selected);
}
/* Collect a bounded multiline replacement before committing it. Dot
 * terminates; doubled dot escapes a literal leading dot. Cancelling
 * leaves the previous textarea value intact.
 */
static void edit_area(Ui *u,Field *c) {
    char buf[FIELD_LIMIT+1],line[FIELD_LIMIT+1]; size_t used=0; int first=1;
    show_text(u,"Replace textarea (one line at a time)",u->full?
        "Enter replacement lines. A single dot finishes; two leading dots encode one literal dot. Esc cancels and preserves the previous value.\n":
        "Enter replacement lines. A single dot finishes; two leading dots encode one literal dot. Ctrl-C cancels if signals are enabled.\n");
    if(u->full) draw(u);
    buf[0]=0;
    while(!u->done) { const char *p=line; size_t n; line[0]=0;
        if(prompt(u,"Line> ",line,sizeof line,0)!=1) return;
        if(!strcmp(line,".")) {
            if(!field_set(c,buf)) notice(u,"Textarea exceeds limit");
            return;
        }
        if(line[0]=='.'&&line[1]=='.') p++;
        n=strlen(p);
        if(n+(first?0:1)>FIELD_LIMIT-used) {
            notice(u,"Textarea exceeds limit; no change made");
            return;
        }
        if(!first) buf[used++]='\n';
        memcpy(buf+used,p,n+1); used+=n; first=0;
    }
}
static int form_charset(const char *s) {
    if(!*s) return 1;
    while(*s) { const char *p; char *word; int ok;
        while(*s&&(ascii_space((unsigned char)*s)||*s==',')) s++;
        p=s; while(*s&&!ascii_space((unsigned char)*s)&&*s!=',') s++;
        word=slice(p,(size_t)(s-p)); ok=eq(word,"utf-8"); free(word); if(ok) return 1;
    }
    return 0;
}
static char *form_destination(Ui *u,const Form *f,char *err,size_t n) {
    char *url=document_target(u->v,f->action,err,n);
    if(url) {
        char *hash=strchr(url,'#');
        if(hash) *hash=0;
        if(strncasecmp(url,"hsml://",7)&&strncasecmp(url,"hsmls://",8)&&strncasecmp(url,"http://",7)&&
           strncasecmp(url,"https://",8)) {
            free(url);
            url=NULL;
            snprintf(err,n,"Form destination must be a network URL");
        }
    }
    return url;
}
/* Resolve the action and encode the exact payload before review. Check
 * method, target, charset and transport policy. Send only on explicit
 * affirmation; do not retry an ambiguous POST failure. The separate
 * review masks password controls, not arbitrary sensitive text fields.
 */
/* Use unambiguous ASCII in the security review. In particular, bidi or
 * combining characters in a URL must not reorder the apparent destination.
 * This does not change the URL on the wire. */
static void review_url(Text *t,const char *s) {
    const unsigned char *p=(const unsigned char *)s; char b[5];
    while(*p) { unsigned char c=*p++;
        if(c>=32&&c<127&&c!='\\') { b[0]=(char)c; b[1]=0; }
        else snprintf(b,sizeof b,"\\x%02X",(unsigned)c);
        text_add(t,b);
    }
}
static int submit_form(Ui *u,Form *f,size_t button) {
    char *url=NULL,*payload=NULL,*preview=NULL,*actual=NULL,err[512],answer[16]="";
    int post=eq(f->method,"post")&&!f->index,ok=0,multipart=post&&eq(f->enctype,"multipart/form-data");
    Text t={0};
    Submission body={0}; char type[MULTIPART_TYPE_CAP];
    if(!f->index&&!post&&!eq(f->method,"get")) {
        error("Only GET and POST are supported");
        return 0;
    }
    if(post&&!multipart&&!eq(f->enctype,"application/x-www-form-urlencoded")) {
        error("Unsupported form encoding");
        return 0;
    }
    if(*f->target&&!eq(f->target,"_self")) {
        error("Frame targets are not implemented; nothing sent");
        return 0;
    }
    if(!form_charset(f->charset)) { error("Only UTF-8 form encoding is supported"); return 0; }
    url=form_destination(u,f,err,sizeof err); if(!url) { error(err); goto done; }
    if(multipart) {
        if(!form_multipart(f,button,&payload,&body.length,type,&preview,err,sizeof err)) {
            error(err);
            goto done;
        }
        body.type=type;
    }
    else {
        if(!form_encode(f,button,0,&payload,err,sizeof err)||!form_encode(f,button,1,&preview,err,sizeof err)) {
            error(err);
            goto done;
        }
        body.length=strlen(payload);
        body.type="application/x-www-form-urlencoded";
    }
    body.data=payload;
    /* GET includes the payload in the destination URL and may retain it
     * in history. collect_fields rejects password controls in GET, but
     * cannot identify secrets entered into ordinary text fields. */
    if(!post) {
        size_t z=strcspn(url,"?"),len=strlen(payload);
        if(z+1+len>URL_LIMIT) {
            error("GET form destination too long");
            goto done;
        }
        actual=xmalloc(z+len+2);
        memcpy(actual,url,z);
        actual[z]='?';
        memcpy(actual+z+1,payload,len+1);
    }
    else actual=dupstr(url);
    if(!form_destination_allowed(actual,err,sizeof err)||!form_source_allowed(&u->v->resource,actual,err,sizeof err)) {
        error(err);
        goto done;
    }
    text_add(&t,"Source: ");
    if(u->v->resource.remote) review_url(&t,u->v->resource.url);
    else text_add(&t,"Local document (path not transmitted)");
    text_add(&t,"\nDestination: ");
    text_add(&t,post?"POST ":"GET ");
    review_url(&t,actual);
    text_add(&t,multipart?"\n\nMultipart fields (passwords masked; files listed by basename and byte count):\n":"\n\nEncoded fields (passwords masked):\n");
    text_add(&t,preview);
    text_add(&t,"\n\nDestination must be HTTPS or literal loopback. PgUp/PgDn scroll.\n");
    text_show(u,"Review form submission",&t);
    if(u->full) draw(u);
    if(prompt(u,"Send? (y/N) ",answer,sizeof answer,0)!=1||(!eq(answer,"y")&&!eq(answer,"yes"))) {
        notice(u,"Submission cancelled; nothing sent");
        goto done;
    }
    { char *oldurl=dupstr(u->v->resource.url); size_t oldtop=u->v->top; int posted=u->v->resource.posted;
      if(u->full) {
          row(u->height+3);
          clipped("Submitting form...",terminal_width());
          fflush(stdout);
      }
      if(load_view(u->v,actual,u->width,u->blink,1,post?&body:NULL)) {
          push(u->back,&u->nb,oldurl,oldtop,posted);
          clear(u->forward,&u->nf);
          close_aux(u);
          u->visited_dirty=1;
          u->selected=0;
          notice(u,"Response received");
          ok=1;
      }
      else if(post) {
          /* In line mode the underlying error was already printed. */
          char detail[512];
          snprintf(detail,sizeof detail,"POST not confirmed; no automatic retry. %.440s",
                   u->full?u->status:"");
          notice(u,detail);
      }
      free(oldurl);
    }
done:
    free(url);
    if(payload) {
        wipe_bytes(payload,multipart?body.length:strlen(payload));
        free(payload);
    }
    wipe_string(preview);
    wipe_string(actual);
    return ok;
}
static int implicit_form(const Form *f) {
    size_t i,n=0;
    if(f->index) return 1;
    for(i=0;i<f->nf;i++) { const Field *c=&f->fields[i]; if(c->disabled) continue;
        if(c->type==F_TEXT) n++;
        else if(c->type!=F_HIDDEN&&c->type!=F_RESET&&c->type!=F_BUTTON) return 0;
    }
    return n==1;
}
static int edit_field(Ui *u,Form *f,size_t num,int inline_field) {
    Field *c=&f->fields[num]; char buf[FIELD_LIMIT+1];
    if(c->disabled||c->type==F_HIDDEN||c->readonly) {
        notice(u,"Field is not editable");
        return 0;
    }
    switch(c->type) {
    case F_TEXT: case F_PASSWORD: case F_INDEX: {
        int changed=0;
        /* Never show a password or put it in command history. */
        snprintf(buf,sizeof buf,"%s",c->type==F_PASSWORD?"":c->value);
        if(prompt(u,c->type==F_PASSWORD?"Password> ":"Value> ",buf,sizeof buf,c->type==F_PASSWORD?-1:0)==1) {
            changed=field_set(c,buf);
            if(!changed) notice(u,"Value exceeds maxlength or field limit");
        }
        if(c->type==F_PASSWORD) wipe_bytes(buf,sizeof buf);
        if(changed&&inline_field&&implicit_form(f)) return submit_form(u,f,(size_t)-1);
        break;
    }
    case F_AREA: edit_area(u,c); break;
    case F_FILE: {
        char err[256]; *buf=0;
        if(prompt(u,"File path (blank clears)> ",buf,sizeof buf,0)==1&&!field_file(&u->v->forms,c,buf,err,sizeof err)) notice(u,err);
        break;
    }
    case F_CHECK: case F_RADIO: form_toggle(f,num); break;
    case F_SELECT: edit_choices(u,c); break;
    case F_RESET: form_reset(f); break;
    case F_SUBMIT: return submit_form(u,f,num);
    case F_BUTTON: notice(u,"Ordinary button: no script or native action"); break;
    default: notice(u,"Control not implemented in this alpha"); break;
    }
    return 0;
}
static void edit_form(Ui *u,size_t id) {
    Form *f=&u->v->forms.v[id]; char cmd[64]; size_t num;
    while(!u->done) {
        field_list(u,f,id); *cmd=0;
        if(prompt(u,"Field> ",cmd,sizeof cmd,0)!=1||eq(cmd,"done")) break;
        if(eq(cmd,"reset")) { form_reset(f); continue; }
        if(eq(cmd,"send")) { if(submit_form(u,f,(size_t)-1)) return; continue; }
        if(!positive_id(cmd,f->nf,&num)) {
            notice(u,"Enter a field number, reset, send, or done");
            continue;
        }
        if(edit_field(u,f,num-1,0)) return;
    }
    close_aux(u); reflow(u);
}
/* A numeric action can represent a link or a control. Do not send a
 * local form caption to the URL resolver. All UI paths use this function. */
/* One entry point for numbered actions, focus activation and access
 * keys. A local control is dispatched by form/field index; only ordinary
 * links go to the URL navigator. Reflow after a local edit.
 */
static void activate(Ui *u,size_t id) {
    Link *l; size_t form,field;
    if(!id||id>u->v->page.nlinks) return;
    l=&u->v->page.links[id-1]; form=l->form; field=l->field;
    if(!field) { navigate(u,l->url,0); return; }
    if(!ready_forms(u)||!form||form>u->v->forms.n||field>u->v->forms.v[form-1].nf) {
        error("Form control unavailable");
        return;
    }
    close_aux(u); u->selected=id; focus_visible(u);
    if(u->full) draw(u);
    if(edit_field(u,&u->v->forms.v[form-1],field-1,1)) return;
    close_aux(u); reflow(u);
}
/* Interpret user commands only. Canonical names win; custom definitions
 * precede factory synonyms. Limit expansion to 16 steps, so a cycle
 * cannot recurse indefinitely. This dispatcher is not a shell.
 */
static void dispatch(Ui *u,const char *input) {
    char buf[COMMAND_LIMIT],argbuf[COMMAND_LIMIT],err[512],*name,*arg,*body;
    int id,depth;
    size_t num;
    if(strlen(input)>=sizeof buf) { error("command too long"); return; }
    strcpy(buf,input); *u->status=0;
    for(depth=0;depth<16;depth++) {
        const char *custom;
        name=trim(buf);
        if(!*name) {
            if(u->full) close_aux(u);
            else scroll(u,1,u->height);
            return;
        }
        if(*name=='/') { id=C_FIND; arg=name+1; break; }
        if(positive_id(name,u->v->page.nlinks,&num)) { activate(u,num); return; }
        arg=split(name); id=canonical(name);
        if(!id&&(custom=entry_get(u->prefs.defs,u->prefs.nd,name))!=NULL) {
            if(*arg) {
                error("custom names take no arguments; define the full command");
                return;
            }
            snprintf(buf,sizeof buf,"%s",custom); continue;
        }
        if(!id) id=synonym(name);
        break;
    }
    if(depth==16) { error("custom command expansion limit (possible cycle)"); return; }
    if(!id) { error("unknown command or link number; use list or help"); return; }
    if(*arg&&id!=C_OPEN&&id!=C_FOLLOW&&id!=C_FIND&&id!=C_HELP&&id!=C_LIST&&id!=C_SETTINGS&&id!=C_BIND&&id!=C_UNBIND&&id!=C_DEFINE&&id!=C_UNDEFINE&&id!=C_FUNCTIONS&&id!=C_FORM) {
        error("this command takes no arguments");
        return;
    }
    switch(id) {
    case C_OPEN:
        if(!*arg) {
            *argbuf=0;
            if(prompt(u,"Open> ",argbuf,sizeof argbuf,0)!=1||!*argbuf) return;
            arg=argbuf;
        }
        navigate(u,arg,1); break;
    case C_BACK: go_history(u,1); break;
    case C_FORWARD: go_history(u,0); break;
    case C_RELOAD: {
        if(u->v->resource.posted) {
            error("POST response: reload refused to avoid replay; use open for an explicit GET");
            break;
        }
        char *url=dupstr(u->v->resource.url);
        size_t top=u->v->top;
        if(open_view(u->v,url,u->width,u->blink)) {
            u->visited_dirty=1;
            u->v->top=top<u->v->page.n?top:u->v->page.n-1;
            close_aux(u);
            u->selected=0;
        }
        free(url);
        break;
    }
    case C_UP: scroll(u,-1,1); break; case C_DOWN: scroll(u,1,1); break;
    case C_NEXT: scroll(u,1,u->height); break; case C_PREV: scroll(u,-1,u->height); break;
    case C_TOP: *current_top(u)=0; break; case C_END: *current_top(u)=last_top(u); break;
    case C_FOLLOW: if(positive_id(arg,u->v->page.nlinks,&num)) activate(u,num);
    else error("use follow NUMBER from the link list");
    break;
    case C_LINKS: if(!u->full) links(u->v);
    else {
        Text t={0};
        size_t i;
        for(i=0;i<u->v->page.nlinks;i++) {
            char b[48];
            snprintf(b,sizeof b,"[%zu] ",i+1);
            text_add(&t,b);
            const char *label=action_label(u->v,&u->v->page.links[i]);
            text_add(&t,u->v->page.links[i].url);
            if(label&&*label) { text_add(&t," - "); text_add(&t,label); }
            text_add(&t,"\n");
        }
        if(!u->v->page.nlinks) text_add(&t,"(no links)\n");
        text_show(u,"Links (Command> follow NUMBER)",&t);
    }
    break;
    case C_SOURCE: if(u->full) show_text(u,"Source (sanitized)",u->v->resource.source);
    else source_pager(u->v,u->height);
    break;
    case C_INFO: if(!u->full) info(u->v);
    else {
        Text t={0};
        char b[256];
        text_add(&t,"Document: ");
        text_add(&t,u->v->resource.url);
        snprintf(b,sizeof b,"\nSource bytes: %zu\nNodes: %u\nLines: %zu\nLinks: %zu\nParser/renderer warnings: %d%s\n",strlen(u->v->resource.source),u->v->doc.count,u->v->page.n,u->v->page.nlinks,u->v->page.warnings,u->v->page.truncated?" (truncated)":"");
        text_add(&t,b);
        text_show(u,"Document information",&t);
    }
    break;
    case C_FIND: if(!*arg) {
        snprintf(argbuf,sizeof argbuf,"%s",u->last_find);
        if(prompt(u,"Find> ",argbuf,sizeof argbuf,0)!=1||!*argbuf) return;
        arg=argbuf;
    }
    snprintf(u->last_find,sizeof u->last_find,"%s",arg);
    find_text(u,arg);
    break;
    case C_HELP: command_list(u,arg,1); break;
    case C_LIST: command_list(u,arg,0); break;
    case C_SETTINGS: if(!*arg&&u->full) u->menu_request=3;
    else if(!*arg||eq(arg,"show")) settings_show(u);
    else error("settings [show]");
    break;
    case C_TOGGLE_ESC: toggle_setting(u,1); break;
    case C_TOGGLE_SIGNALS: toggle_setting(u,0); break;
    case C_BIND: case C_DEFINE: case C_UNBIND: case C_UNDEFINE:
        body=split(arg);
        if(!*arg||((id==C_BIND||id==C_DEFINE)?!*body:*body)) {
            error(id==C_BIND?"bind KEY COMMAND":id==C_DEFINE?"define NAME COMMAND":id==C_UNBIND?"unbind KEY":"undefine NAME");
            break;
        }
        if(prefs_change(&u->prefs,id==C_BIND||id==C_UNBIND,arg,(id==C_BIND||id==C_DEFINE)?body:NULL,err,sizeof err)) notice(u,u->prefs.disabled?"Updated (session only)":"Saved");
        else error(err);
        break;
    case C_BINDINGS: entries_show(u,1); break;
    case C_FUNCTIONS: if(!*arg) entries_show(u,0);
    else if(eq(arg,"reload")) {
        if(prefs_reload(&u->prefs,err,sizeof err)) {
            u->menu=u->prefs.menu;
            u->signals=u->prefs.signals;
            notice(u,"Configuration reloaded; no commands executed");
        } else error(err);
    } else error("functions [reload]");
    break;
    case C_ABOUT: show_text(u,"About HSML-browser",about_text); break;
    case C_SUSPEND: terminal_suspend(); break;
    case C_QUIT: u->done=1; break;
    case C_BROWSE: close_aux(u); break;
    case C_FORMS: list_forms(u); break;
    case C_FORM: if(!*arg) {
        *argbuf=0;
        list_forms(u);
        if(u->full) draw(u);
        if(prompt(u,"Form number> ",argbuf,sizeof argbuf,0)!=1) break;
        arg=argbuf;
    }
    if(ready_forms(u)&&positive_id(arg,u->v->forms.n,&num)) edit_form(u,num-1);
    else error("Use forms, then form NUMBER");
    break;
    default: break;
    }
}
static void command_prompt(Ui *u) {
    char cmd[COMMAND_LIMIT]=""; int r=prompt(u,"Command> ",cmd,sizeof cmd,1);
    if(r==1&&*cmd) dispatch(u,cmd);
    else if(r==-1&&confirm_quit(u)) u->done=1;
}
static void menu_loop(Ui *u,int which) {
    int index=0,k; char labels[9][128]; const char *actions[9]; size_t n,i;
    while(!u->done) {
        const char *title=which==1?"Browser menu":which==2?"Help menu":"Settings";
        if(which==1) {
            const char *a[]={"open","back","forward","reload","links","source",NULL,NULL,"form"};
            const char *l[]={"Open document","Back","Forward","Reload","Links","Source","Command line","Help","Forms"};
            n=9;
            for(i=0;i<n;i++) {
                snprintf(labels[i],sizeof labels[i],"%s",l[i]);
                actions[i]=a[i];
            }
        } else if(which==2) {
            const char *a[]={"help","list","bindings","functions",NULL,"about","quit"};
            const char *l[]={"Navigation help","Command list","Bindings","Custom commands","Settings","About / Bloodguilt Curse","Quit"};
            n=7;
            for(i=0;i<n;i++) {
                snprintf(labels[i],sizeof labels[i],"%s",l[i]);
                actions[i]=a[i];
            }
        } else {
            n=3;
            snprintf(labels[0],sizeof labels[0],"Escape: %s",u->menu?"Menu":"Command line");
            actions[0]="toggle-esc";
            snprintf(labels[1],sizeof labels[1],"Ctrl-C: %s (Ctrl-Z suspends)",u->signals?"Cancel":"Exit");
            actions[1]="toggle-signals";
            snprintf(labels[2],sizeof labels[2],"Show settings and path");
            actions[2]="settings show";
        }
        if(index<0) index=(int)n-1;
        if(index>=(int)n) index=0;
        { size_t shown=u->height>1?u->height:1,start=(size_t)index>=shown?(size_t)index-shown+1:0; char line[160];
          fputs("\033[?25l\033[0m\033[2J\033[H",stdout); clipped(title,terminal_width());
          for(i=start;i<n&&i<start+shown;i++) {
              row(i-start+2);
              if((int)i==index&&u->ansi) fputs("\033[7m",stdout);
              snprintf(line,sizeof line,"%c %zu. %s",(int)i==index?'>':' ',i+1,labels[i]);
              clipped(line,terminal_width());
              fputs("\033[0m",stdout);
          }
          row(u->height+2);
          clipped(*u->status?u->status:"Arrows/jk: select | Enter/l: open | Esc/h: back",terminal_width());
          row(u->height+3);
          clipped("Number then Enter also selects. Ctrl-Z suspends.",terminal_width());
          fflush(stdout);
          }
        k=terminal_key();
        if(k==K_WAKE) {
            int cancel=pending_interrupt||pending_stop||pending_exit;
            events(u);
            if(cancel) return;
            continue;
        }
        if(k==K_EOF) { u->done=1; return; }
        if(k==K_PASTE) { size_t z=0; paste(u,NULL,0,&z,&z); continue; }
        if(k==27||k=='h'||k==K_LEFT) { if(which==1) return; which--; index=0; continue; }
        if(k=='j'||k==K_DOWN) { index++; continue; }
        if(k=='k'||k==K_UP) { index--; continue; }
        if(k>='1'&&k<='0'+(int)n) { index=k-'1'; continue; }
        if(k!=13&&k!=10&&k!='l'&&k!=K_RIGHT) continue;
        if(which==1&&index==6) { draw(u); command_prompt(u); return; }
        if(which==1&&index==7) { which=2; index=0; continue; }
        if(which==2&&index==4) { which=3; index=0; continue; }
        if(which==2&&index==6) { draw(u); if(confirm_quit(u)) u->done=1; return; }
        draw(u); dispatch(u,actions[index]);
        if(which==3&&index<2) continue;
        return;
    }
}
static void movement(Ui *u,int k) {
    char key[32]; const char *name,*bound; size_t z=0;
    if(k==K_PASTE) {
        paste(u,NULL,0,&z,&z);
        notice(u,"Paste ignored outside Command> or an input prompt");
        return;
    }
    if(k==27) {
        if(u->aux_text) {
            close_aux(u);
            *u->status=0;
        } else if(u->menu) menu_loop(u,1);
        else command_prompt(u);
        return;
    }
    /* Bindings apply in movement/viewer mode only. Prompt and menu input
     * remain literal and predictable, and Esc/signals cannot be overridden. */
    if(k==10) k=13;
    name=keyname(k,key,sizeof key);
    if(!u->no_keys&&name&&(bound=entry_get(u->prefs.binds,u->prefs.nb,name))!=NULL) {
        char *copy=dupstr(bound);
        dispatch(u,copy);
        free(copy);
        return;
    }
    *u->status=0;
    if(!u->aux_text&&k>K_ALT+32&&k<K_ALT+127) {
        size_t i;
        for(i=0;i<u->v->page.nlinks;i++) if(u->v->page.links[i].access==k-K_ALT&&u->v->page.links[i].line<u->v->page.n) {
            u->selected=i+1;
            activate(u,i+1);
            return;
        }
    }
    if(k==' '&&!u->aux_text&&u->selected&&u->selected<=u->v->page.nlinks) {
        Link *l=&u->v->page.links[u->selected-1];
        if(l->field) {
            FieldType t=u->v->forms.v[l->form-1].fields[l->field-1].type;
            if(t==F_CHECK||t==F_RADIO) {
                activate(u,u->selected);
                return;
            }
        }
    }
    switch(k) {
    case K_UP: case 'k': case 16: scroll(u,-1,1); break;
    case K_DOWN: case 'j': case 14: scroll(u,1,1); break;
    case K_LEFT: case 'h': case K_BTAB: select_link(u,-1); break;
    case K_RIGHT: case 'l': case 9: select_link(u,1); break;
    case K_PGUP: case 'p': case 'y': scroll(u,-1,u->height); break;
    case K_PGDN: case 'n': case 'v': case ' ': scroll(u,1,u->height); break;
    case K_HOME: case 'g': *current_top(u)=0; break;
    case K_END: case 'G': *current_top(u)=last_top(u); break;
    case 'b': dispatch(u,"back"); break; case 'f': dispatch(u,"forward"); break;
    case '/': dispatch(u,"find"); break;
    case 13:
        if(u->aux_text&&u->aux_title&&!strcmp(u->aux_title,"About HSML-browser")) close_aux(u);
        else if(u->selected&&!u->aux_text&&u->selected<=u->v->page.nlinks) activate(u,u->selected);
        else scroll(u,1,u->height);
        break;
    case 'q': if(u->aux_text) close_aux(u); else if(confirm_quit(u)) u->done=1; break;
    case '?': dispatch(u,"help"); break;
    default: break;
    }
}
/* The outer loop is the owner of UI preferences, history and terminal
 * state. Draw, sleep for input, dispatch, and handle pending events.
 * Release state and restore the terminal on every normal exit path.
 */
static int interactive(View *v,int fixedwidth,int ansi,int blink,int line,int mode,int signals,int no_keys,int no_config) {
    Ui u={0}; char cmd[COMMAND_LIMIT],err[512]; size_t i; const char *term=getenv("TERM");
    u.v=v; u.fixedwidth=fixedwidth; u.ansi=ansi; u.blink=blink; u.no_keys=no_keys;
    u.full=!line&&term&&*term&&!eq(term,"dumb");
    if(!prefs_init(&u.prefs,no_config,err,sizeof err)) snprintf(u.status,sizeof u.status,"%s",err);
    u.menu=mode<0?u.prefs.menu:mode; u.signals=signals<0?u.prefs.signals:signals;
    if(!terminal_setup(u.full)||!terminal_resume()) {
        error("cannot initialize interactive terminal");
        u.rc=1;
        goto done;
    }
    if(u.full) error_status=u.status;
    geometry(&u); u.visited_dirty=1;
    if(u.full) show_text(&u,"About HSML-browser",about_text);
    else { puts(about_text); if(*u.status) error(u.status); }
    while(!u.done) {
        int k;
        if(events(&u)&&u.done) break;
        geometry(&u);
        if(u.visited_dirty) {
            visited_add(&u.visited,v->resource.url);
            if(ansi&&u.visited.n) visited_update(v,&u.visited);
            u.visited_dirty=0;
        }
        if(u.menu_request&&u.full) {
            int which=u.menu_request;
            u.menu_request=0;
            menu_loop(&u,which);
            continue;
        }
        draw(&u);
        if(u.full) {
            k=terminal_key();
            if(k==K_WAKE) continue;
            if(k==K_EOF) break;
            movement(&u,k);
        }
        else {
            int input;
            fputs("hsml> ",stdout);
            fflush(stdout);
            input=read_line(cmd,sizeof cmd);
            if(input<0) continue;
            if(!input) {
                if(fetch_interrupted()||pending_resize) continue;
                break;
            }
            dispatch(&u,cmd);
        }
    }
 done:
    error_status=NULL; terminal_leave();
    /* Warnings do not contaminate --dump or --source output. No exit delay. */
    puts("\nBLOODGUILT CURSE\n" WARNING_TEXT);
    close_aux(&u); clear(u.back,&u.nb); clear(u.forward,&u.nf);
    while(u.visited.n) free(u.visited.url[--u.visited.n]);
    for(i=0;i<u.nh;i++) free(u.history[i]);
    prefs_free(&u.prefs); return u.rc;
}
/* The layout uses wcwidth in the active LC_CTYPE locale. Do not guess a
 * different locale or silently reinterpret input bytes. Tell the reader
 * when the selected locale cannot supply reliable UTF-8 column widths. */
static int utf8_locale(void) {
    const char *encoding=nl_langinfo(CODESET);
    return eq(encoding,"UTF-8")||eq(encoding,"UTF8");
}
int main(int argc,char **argv) {
    int i,width=0,dump=0,source=0,ansi=-1,blink=0,list=0,options=1,rc=0,line=0,mode=-1,signals=-1,no_keys=0,no_config=0,accessible=0;
    const char *dest=NULL;
    View v={0};
    size_t j;
    (void)setlocale(LC_CTYPE,"");
    for(i=1;i<argc;i++) {
        const char *a=argv[i];
        if(options&&eq(a,"--")) { options=0; continue; }
        if(options&&eq(a,"--version")) {
            puts("HSML-browser " VERSION " (" RELEASE_STATUS ")");
            return 0;
        }
        if(options&&eq(a,"--locale-info")) {
            printf("LC_CTYPE: %s\nEncoding: %s\nUTF-8 layout: %s\n",setlocale(LC_CTYPE,NULL),nl_langinfo(CODESET),utf8_locale()?"available":"limited; select an installed UTF-8 locale");
            return 0;
        }
        if(options&&eq(a,"--about")) { puts(about_text); return 0; }
        if(options&&eq(a,"--help")) { usage(stdout); return 0; }
        if(options&&eq(a,"--dump")) dump=1;
        else if(options&&eq(a,"--source")) source=1;
        else if(options&&(eq(a,"--ansi")||eq(a,"--color=24"))) ansi=1;
        else if(options&&eq(a,"--color=256")) ansi=2;
        else if(options&&eq(a,"--color=16")) ansi=3;
        else if(options&&eq(a,"--color=auto")) ansi=-1;
        else if(options&&eq(a,"--no-color")) ansi=0;
        else if(options&&eq(a,"--blink")) blink=1;
        else if(options&&eq(a,"--line")) line=1;
        else if(options&&eq(a,"--accessible")) accessible=1;
        else if(options&&eq(a,"--cli")) mode=0;
        else if(options&&eq(a,"--menu")) mode=1;
        else if(options&&eq(a,"--signals")) signals=1;
        else if(options&&eq(a,"--no-signals")) signals=0;
        else if(options&&eq(a,"--no-keys")) no_keys=1;
        else if(options&&eq(a,"--no-config")) no_config=1;
        else if(options&&eq(a,"--links")) list=1;
        else if(options&&eq(a,"--width")) {
            char *end;
            long w;
            if(++i>=argc) {
                error("--width requires a number");
                return 2;
            }
            w=strtol(argv[i],&end,10);
            if(*end||w<20||w>VIEW_WIDTH_MAX) {
                error("width must be 20-240");
                return 2;
            }
            width=(int)w;
        }
        else if((options&&a[0]=='-')||dest) { usage(stderr); return 2; }
        else dest=a;
    }
    if(!dest||(dump&&source)||(source&&list)) { usage(stderr); return 2; }
    /* Do not write document and form contents into conventional core dumps.
     * This is not a guarantee against OS crash collectors or memory access. */
    { struct rlimit lim; if(getrlimit(RLIMIT_CORE,&lim)<0) { error("cannot read core dump limit"); return 1; }
      lim.rlim_cur=0;
      if(setrlimit(RLIMIT_CORE,&lim)<0) {
          error("cannot disable core dumps");
          return 1;
      }
      }
    if(getuid()!=geteuid()||getgid()!=getegid()) {
        error("refusing setuid/setgid execution");
        return 1;
    }
    if(!isatty(STDIN_FILENO)||!isatty(STDOUT_FILENO)) dump=1;
    if(list) dump=1;
    /* Accessibility is an explicit session override, never an author
     * instruction. No option order can restore color or flashing here. */
    if(accessible) {
        line=1; ansi=0; blink=0; no_keys=1;
        if(signals<0) signals=1;
    }
    if(!dump&&!source&&!utf8_locale())
        fputs("hsml-browser: active locale is not UTF-8; wide/combining text layout may be wrong. See --locale-info.\n",stderr);
    if(ansi<0) {
        const char *term=getenv("TERM"),*ct=getenv("COLORTERM");
        ansi=0;
        if(!dump&&!source&&isatty(STDOUT_FILENO)&&term&&*term&&!eq(term,"dumb")&&!getenv("NO_COLOR")) {
            if(eq(ct,"truecolor")||eq(ct,"24bit")||strstr(term,"direct")||strstr(term,"truecolor")) ansi=1;
            else if(strstr(term,"256color")) ansi=2;
            else ansi=3;
        }
    }
    if(curl_global_init(CURL_GLOBAL_DEFAULT)!=CURLE_OK) {
        error("cannot initialize libcurl");
        return 1;
    }
    if(source) {
        char err[512],*url=dupstr(dest),*hash=strchr(url,'#');
        int loaded;
        /* Fragments locate rendered content; they are not part of a
         * local filename or network request, even in source mode. */
        if(hash) *hash=0;
        loaded=retrieve(url,&v.resource,err,sizeof err);
        free(url);
        if(!loaded) {
            error(err);
            rc=1;
            goto done;
        }
        safe_print(stdout,v.resource.source);
        if(*v.resource.source&&v.resource.source[strlen(v.resource.source)-1]!='\n') putchar('\n');
        goto done;
    }
    if(!open_view(&v,dest,width?width:terminal_width(),blink)) { rc=1; goto done; }
    if(dump) {
        for(j=v.top;j<v.page.n;j++) print_line(stdout,&v.page,&v.page.lines[j],ansi);
        if(list) {
            putchar('\n');
            links(&v);
        }
        if(v.page.truncated) {
            error("layout truncated by resource limits");
            rc=1;
        }
    }
    else rc=interactive(&v,width,ansi,blink,line,mode,signals,no_keys,no_config);
 done:
    view_free(&v); curl_global_cleanup(); return rc;
}
