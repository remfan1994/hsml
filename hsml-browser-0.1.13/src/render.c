/* HSML SOURCE TOUR: Convert parsed nodes and live form state to bounded glyph layout.
 * Start at layout_forms and render_node; table_grid handles tables.
 * print_line_selected generates terminal escapes from numerical styles.
 * See ../AUDIT-TOUR.txt and ../SOURCE-MAP.txt for review routes.
 */
#include "forms.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <limits.h>
#include <ctype.h>

/* Layout owns glyphs, not terminal escape sequences. */
/* Render holds transient layout state: canvas and inherited style, line
 * alignment, pending collapsed whitespace, indentation and list state.
 * Nested table renderers share the global work and table counters.
 */
typedef struct { Page *p; const Forms *forms; int pending, indent, align, pre, nowrap, list, ordered, step; long number; Style base, canvas; int linkfg, vlinkfg, depth; size_t *work, *tables; } Render;
static int is(const Node *n,const char *s) { return eq(n->tag,s); }
static int oneof(const char *s,const char *words) {
    size_t z=strlen(s);
    while(*words) {
        const char *e=strchr(words,' ');
        size_t n=e?(size_t)(e-words):strlen(words);
        if(z==n&&!memcmp(s,words,z)) return 1;
        if(!e) break;
        words=e+1;
    }
    return 0;
}
static long number(const Node *n,const char *a,long def,long low,long high) {
    char *s=attr(n,a),*e;
    long v=def;
    if(s&&*s) {
        v=strtol(s,&e,10);
        if(*e&&*e!='%') v=def;
    }
    free(s);
    if(v<low) return low;
    if(v>high) return high;
    return v;
}
/* Convert historical color spelling to packed RGB. Unknown names retain
 * the inherited value; the name table is intentionally not a full CSS
 * color implementation.
 */
static int color(const char *s,int def) {
    static const struct {const char *name; int val;} names[]={
        {"black",0x000000},{"silver",0xc0c0c0},{"gray",0x808080},
        {"grey",0x808080},{"white",0xffffff},{"maroon",0x800000},
        {"red",0xff0000},{"purple",0x800080},{"fuchsia",0xff00ff},
        {"magenta",0xff00ff},{"green",0x008000},{"lime",0x00ff00},
        {"olive",0x808000},{"yellow",0xffff00},{"navy",0x000080},
        {"blue",0x0000ff},{"teal",0x008080},{"aqua",0x00ffff},
        {"cyan",0x00ffff},{"orange",0xffa500},{"brown",0xa52a2a},
        {"pink",0xffc0cb},{"lightgray",0xd3d3d3},{"lightgrey",0xd3d3d3},
        {"darkgray",0xa9a9a9},{"darkgrey",0xa9a9a9},{"lightblue",0xadd8e6},
        {"darkblue",0x00008b},{"darkgreen",0x006400},{"darkred",0x8b0000},
        {"gold",0xffd700},{"beige",0xf5f5dc},{"ivory",0xfffff0},
        {"tan",0xd2b48c},{"coral",0xff7f50},{"salmon",0xfa8072},
        {"lavender",0xe6e6fa},{"violet",0xee82ee},{"indigo",0x4b0082},
        {"whitesmoke",0xf5f5f5},{"aliceblue",0xf0f8ff}
    }; size_t i;
    if(!s) return def;
    if((*s=='#'&&(strlen(s)==7||strlen(s)==4))||(strlen(s)==6&&strspn(s,"0123456789abcdefABCDEF")==6)) {
        unsigned v=0;
        size_t begin=*s=='#'?1:0;
        for(i=begin;s[i];i++) {
            unsigned char c=(unsigned char)s[i];
            if(!isxdigit(c)) return def;
            v=v*16+(unsigned)(c<='9'?c-'0':tolower(c)-'a'+10);
        }
        if(strlen(s)==4) {
            unsigned a=(unsigned)strtoul(s+1,NULL,16);
            v=((a>>8)&15)*0x110000+((a>>4)&15)*0x1100+(a&15)*0x11;
        }
        return (int)v;
    }
    for(i=0;i<sizeof names/sizeof names[0];i++) if(eq(s,names[i].name)) return names[i].val;
    return def;
}
static int nodecolor(const Node *n,const char *key,int def) {
    char *s=attr(n,key);
    int v=color(s,def);
    free(s);
    return v;
}
static Line *current(Render *r) { return &r->p->lines[r->p->n-1]; }
/* Keep at least one current line; each new line remembers the canvas
 * background for later padding. A limit failure sets truncated and
 * prevents further glyph emission.
 */
static void newline(Render *r) {
    Page *p=r->p; r->pending=0;
    if(p->n>=LINE_LIMIT) { p->truncated=1; return; }
    if(p->n==p->cap) {
        p->cap=p->cap?p->cap*2:(r->depth?4:32);
        p->lines=xrealloc(p->lines,p->cap*sizeof *p->lines);
    }
    memset(&p->lines[p->n],0,sizeof *p->lines);
    p->lines[p->n].fill=r->canvas;
    p->lines[p->n++].align=r->align;
}
static void boundary(Render *r,int blank) {
    if(current(r)->n) newline(r); else r->pending=0;
    if(blank&&r->p->n>1&&r->p->lines[r->p->n-2].n) newline(r);
    current(r)->align=r->align;
}
/* Store one scalar with its style and measured cell width. Charge both
 * this page and shared layout work, including scratch table content.
 */
static void rawglyph(Render *r,uint32_t c,Style s,int w) {
    Page *p=r->p; Line *l=current(r);
    if(p->truncated) return;
    if(p->glyphs>=GLYPH_LIMIT||*r->work>=LAYOUT_WORK_LIMIT) { p->truncated=1; return; }
    (*r->work)++;
    if(l->n==l->cap) {
        l->cap=l->cap?l->cap*2:(r->depth?8:32);
        l->v=xrealloc(l->v,l->cap*sizeof *l->v);
    }
    l->v[l->n++]=(Glyph){c,s}; l->cols+=w; p->glyphs++;
}
static void startindent(Render *r) {
    int i;
    Line *l=current(r);
    if(l->n) return;
    l->align=r->align;
    for(i=0;i<r->indent&&i<r->p->width/2;i++) rawglyph(r,' ',r->canvas,1);
}
static void glyph_width(Render *r,uint32_t c,Style s,int w) {
    if(r->p->truncated) return;
    if(w>r->p->width) { c='?'; w=1; }
    if(current(r)->cols+w>r->p->width) newline(r);
    startindent(r);
    if(current(r)->cols+w>r->p->width) { c='?'; w=1; }
    rawglyph(r,c,s,w);
}
static void glyph(Render *r,uint32_t c,Style s) { glyph_width(r,c,s,columns(c)); }
static int wordwidth(const char *p,const char *end,int max) {
    int w=0;
    while(p<end&&w<=max) w+=columns(rune(&p));
    return w;
}
/* Collapse whitespace across adjacent inline nodes using pending. Measure
 * a word before placing it; split oversized runs by character cell. PRE
 * keeps line breaks and expands tabs to eight-column stops.
 */
static void text(Render *r,const char *p,Style s) {
    while(*p&&!r->p->truncated) {
        if(r->pre) {
            uint32_t c=rune(&p);
            if(c=='\r') {
                if(*p=='\n') p++;
                newline(r);
            } else if(c=='\n') newline(r);
            else if(c=='\t') {
                int i=8-current(r)->cols%8;
                while(i-->0) glyph(r,' ',s);
            } else glyph(r,c=='\f'?' ':c,s);
            continue;
        }
        if(ascii_space((unsigned char)*p)) { r->pending=1; p++; continue; }
        const char *e=p; int w; while(*e&&!ascii_space((unsigned char)*e)) e++;
        w=wordwidth(p,e,r->p->width);
        if(current(r)->n&&current(r)->cols+w+r->pending>r->p->width&&w<=r->p->width-r->indent) newline(r);
        if(r->pending&&current(r)->n&&current(r)->cols<r->p->width) glyph(r,' ',s);
        r->pending=0;
        while(p<e&&!r->p->truncated) glyph(r,rune(&p),s);
    }
}
static void spaces(Render *r,int count,Style s) {
    r->pending=0;
    while(count-->0&&!r->p->truncated) glyph(r,' ',s);
}
static void literal(Render *r,const char *s,Style st) {
    int pre=r->pre;
    r->pre=1;
    text(r,s,st);
    r->pre=pre;
}
static void anchor(Render *r,const char *name) {
    Page *p=r->p; if(!name||!*name||p->nanchors>=LINK_LIMIT||strlen(name)>URL_LIMIT) return;
    if(p->nanchors==p->capanchors) {
        p->capanchors=p->capanchors?p->capanchors*2:32;
        p->anchors=xrealloc(p->anchors,p->capanchors*sizeof *p->anchors);
    }
    p->anchors[p->nanchors++]=(Anchor){dupstr(name),p->n-1};
}
/* Record a selectable action. A nonzero field identifies a local form
 * control rather than a URL. Scratch table pages use link_offset to
 * produce document-global action numbers before committing the grid.
 */
static size_t linkadd(Render *r,const char *url,const Node *node,size_t form,size_t field) {
    Page *p=r->p;
    if(!url||!*url||strlen(url)>URL_LIMIT||p->link_offset+p->nlinks>=LINK_LIMIT) return 0;
    if(p->nlinks==p->caplinks) {
        p->caplinks=p->caplinks?p->caplinks*2:32;
        p->links=xrealloc(p->links,p->caplinks*sizeof *p->links);
    }
    p->links[p->nlinks++]=(Link){dupstr(url),p->n-1,field?-1:r->vlinkfg,0,form,field,node_tab(node),node_access(node)};
    return p->link_offset+p->nlinks;
}
static void linkmark(Render *r,size_t id,Style s) {
    char b[32];
    if(id) {
        snprintf(b,sizeof b,"[%zu]",id);
        s.flags|=UNDER;
        s.link=(unsigned)id;
        text(r,b,s);
    }
}
static int alignment(const Node *n,int def) {
    char *s=attr(n,"align");
    int a=def;
    if(eq(s,"left")||eq(s,"justify")) a=0;
    if(eq(s,"center")) a=1;
    if(eq(s,"right")) a=2;
    free(s);
    return a;
}
static void render_nodes(Render *r,const Node *n,Style s);
static void render_node(Render *r,const Node *n,Style s);

/* A bounded plain-text collector for titles and simple nobr runs. */
static int collect(const Node *n,char *b,size_t cap,size_t *at,int strict) {
    for(;n;n=n->next) {
        if(is(n,"#text")) {
            size_t len=strlen(n->text);
            if(len>=cap-*at) return 0;
            memcpy(b+*at,n->text,len);
            *at+=len;
            b[*at]=0;
        }
        else if(strict) return 0;
        else if(!collect(n->child,b,cap,at,0)) return 0;
    }
    return 1;
}
static void collapse(char *s) {
    char *a=s,*b=s;
    int pending=0;
    while(*a) {
        if(ascii_space((unsigned char)*a)) {
            pending=1;
            a++;
        } else {
            if(pending&&b>s) *b++=' ';
            pending=0;
            *b++=*a++;
        }
    }
    *b=0;
}
static int lengthcols(const char *p) { int w=0; while(*p) w+=columns(rune(&p)); return w; }
/* Approximate historical pixel dimensions as fixed terminal cells
 * (8 pixels per column, 16 per row). No actual font or pixel geometry
 * is available, and the approximation is not historical pixel parity.
 */
static int pixelcols(long px) { return (int)((px+7)/8); }
static int pixelrows(long px) { return (int)((px+15)/16); }
static int extent(const Node *n,const char *key,int available,int def) {
    char *s=attr(n,key),*e;
    long v;
    int w=def;
    if(s&&*s) {
        v=strtol(s,&e,10);
        if(v>=0&&v<=100000) {
            if(*e=='%'&&!e[1]) w=(int)(v*available/100);
            else if(!*e) w=pixelcols(v);
        }
    }
    free(s);
    if(w<1) w=1;
    if(w>available) w=available;
    return w;
}
/* Table layout works in terminal columns and rows, not pixels. Build a
 * bounded cell occupancy grid, allocate column widths, lay out each cell
 * with the normal renderer, then compose rectangular cell regions. A cell
 * spanning a boundary owns that space, so no rule crosses its contents.
 * Scratch pages have document-global link numbers; ownership is transferred
 * only after the table fits, preserving links when a linear fallback is used. */
#define TABLE_ROWS 256
#define TABLE_COLS 32
#define TABLE_DEPTH 8
#define TABLE_CELLS (TABLE_ROWS*TABLE_COLS)
typedef struct { const Node *node,*group; } Track;
typedef struct {
    const Node *node;
    int row,col,rs,cs,x,y,w,h,padx,pady,va,preferred,requested;
    Style style;
    Page content;
} Cell;
typedef struct {
    Track rows[TABLE_ROWS],cols[TABLE_COLS];
    int nr,nc,ncell,ncols;
    uint16_t grid[TABLE_ROWS][TABLE_COLS]; /* 0 = empty; otherwise cell index+1 */
    Cell *cells;
    int cap;
} Table;
static int whitespace(const Node *n) {
    const char *p;
    if(!is(n,"#text")) return 0;
    for(p=n->text;*p;p++) if(!ascii_space((unsigned char)*p)) return 0;
    return 1;
}
/* Collect row and column tracks from the table and its groups. Do not
 * descend into cell contents: nested tables have their own grid.
 */
static int table_tracks(Table *t,const Node *n,const Node *group) {
    for(;n;n=n->next) {
        if(has(n,"hidden")) continue;
        if(is(n,"tr")) {
            if(t->nr>=TABLE_ROWS) return 0;
            t->rows[t->nr++]=(Track){n,group};
        } else if(oneof(n->tag,"thead tbody tfoot")) {
            if(!table_tracks(t,n->child,n)) return 0;
        } else if(is(n,"col")||is(n,"colgroup")) {
            int span,i;
            if(is(n,"colgroup")&&n->child) {
                const Node *c; int hascols=0;
                for(c=n->child;c;c=c->next) if(is(c,"col")) hascols=1;
                if(hascols) { if(!table_tracks(t,n->child,n)) return 0; continue; }
            }
            span=(int)number(n,"span",1,1,TABLE_COLS);
            if(t->ncols+span>TABLE_COLS) return 0;
            for(i=0;i<span;i++) t->cols[t->ncols++]=(Track){n,is(n,"colgroup")?n:group};
        } else if(!is(n,"caption")&&!whitespace(n)) return 0;
    }
    return 1;
}
/* Place each cell in the first available column, respecting occupied
 * positions from earlier row/column spans. The grid stores cell index+1
 * so zero remains the unoccupied sentinel.
 */
static int table_cells(Table *t) {
    int i,j,groupend=0;
    for(i=0;i<t->nr;i++) {
        const Node *n; int c=0;
        if(i==groupend) {
            groupend=i+1;
            while(groupend<t->nr&&t->rows[groupend].group==t->rows[i].group) groupend++;
        }
        for(n=t->rows[i].node->child;n;n=n->next) {
            int rs,cs,k,ok;
            if(has(n,"hidden")) continue;
            if(!oneof(n->tag,"td th")) { if(!whitespace(n)) return 0; continue; }
            rs=(int)number(n,"rowspan",1,0,TABLE_ROWS);
            if(!rs||rs>groupend-i) rs=groupend-i;
            cs=(int)number(n,"colspan",1,1,TABLE_COLS);
            /* Find a contiguous unoccupied span. Malformed overlaps must
             * not overwrite previously placed cells. */
            for(;c+cs<=TABLE_COLS;c++) {
                ok=1;
                for(k=i;k<i+rs&&ok;k++) for(j=c;j<c+cs;j++) if(t->grid[k][j]) { ok=0; break; }
                if(ok) break;
            }
            if(c+cs>TABLE_COLS||t->ncell>=TABLE_CELLS) return 0;
            if(t->ncell==t->cap) {
                t->cap=t->cap?t->cap*2:16;
                t->cells=xrealloc(t->cells,(size_t)t->cap*sizeof *t->cells);
            }
            Cell *cell=&t->cells[t->ncell]; memset(cell,0,sizeof *cell);
            cell->node=n; cell->row=i; cell->col=c; cell->rs=rs; cell->cs=cs;
            t->ncell++;
            for(k=i;k<i+rs;k++) for(j=c;j<c+cs;j++) t->grid[k][j]=t->ncell;
            c+=cs; if(c>t->nc) t->nc=c;
        }
    }
    if(t->ncols>t->nc) t->nc=t->ncols;
    return t->nr&&t->nc&&t->ncell;
}
static int maxint(int a,int b) { return a>b?a:b; }
static int minint(int a,int b) { return a<b?a:b; }
static int inherited_align(const Node *n,int a) { return n?alignment(n,a):a; }
static int valign(const Node *n,int def) {
    char *s; int v=def; if(!n) return def; s=attr(n,"valign");
    if(eq(s,"top")||eq(s,"baseline")) v=0;
    else if(eq(s,"middle")) v=1;
    else if(eq(s,"bottom")) v=2;
    free(s); return v;
}
static Style track_style(const Node *n,Style s) {
    if(n) s.bg=nodecolor(n,"bgcolor",s.bg);
    return s;
}
/* Conservative preferred width, not an HTML/CSS intrinsic sizing engine.
 * Bounded by the available terminal width; actual wrapping is done once. */
/* Estimate intrinsic widths from text and selected block structure.
 * This supplies width preferences, not a separate full rendering pass.
 */
static void measure(const Node *n,int cap,int *run,int *best,int *pending) {
    for(;n&&*best<cap;n=n->next) {
        int block=oneof(n->tag,"br p div h1 h2 h3 h4 h5 h6 li tr pre hr table blockquote");
        if(has(n,"hidden")||oneof(n->tag,"head script style object iframe applet embed")) continue;
        if(block) { *best=maxint(*best,*run); *run=0; *pending=0; }
        if(is(n,"#text")) {
            const char *p=n->text;
            while(*p&&*run<cap) {
                if(ascii_space((unsigned char)*p)) { *pending=1; p++; }
                else { if(*pending&&*run) (*run)++; *pending=0; *run+=columns(rune(&p)); }
            }
        } else {
            measure(n->child,cap,run,best,pending);
            if(is(n,"a")&&has(n,"href")) *run+=7;
            if(is(n,"img")) {
                char *a=attr(n,"alt");
                *run+=a?minint(lengthcols(a)+9,cap):12;
                free(a);
            }
        }
        *best=maxint(*best,*run);
        if(block) { *run=0; *pending=0; }
    }
}
static int span_width(const int *w,const int *gap,int start,int count) {
    int i,total=0;
    for(i=start;i<start+count;i++) {
        total+=w[i];
        if(i>start) total+=gap[i];
    }
    return total;
}
static int vertical_extent(const Node *n,const char *key,int def) {
    char *s=attr(n,key),*end; long v; int h=def;
    if(s&&*s) { v=strtol(s,&end,10); if(!*end&&v>=0&&v<=100000) h=pixelrows(v); }
    free(s); return minint(h,1024);
}
static void grow_span(int *w,const int *gap,int start,int count,int target) {
    int i,extra=target-span_width(w,gap,start,count);
    if(extra>0) for(i=0;i<count;i++) w[start+i]+=extra/count+(i<extra%count);
}
static void trim_page(Page *p) {
    while(p->n>1&&!p->lines[p->n-1].n) { free(p->lines[p->n-1].v); p->n--; }
}
static void table_free(Table *t) {
    int i; for(i=0;i<t->ncell;i++) page_free(&t->cells[i].content);
    free(t->cells); free(t);
}
/* Copy metadata after successful layout, using the final physical row.
 * Link strings stay owned by their scratch page until this point. */
/* Transfer a fitted scratch page's link and anchor metadata into the
 * parent. Preserve global IDs and adjust anchor line positions.
 */
static void merge_page(Render *r,Page *p,size_t offset) {
    Page *out=r->p; size_t i;
    for(i=0;i<p->nlinks;i++) {
        if(out->nlinks==out->caplinks) {
            out->caplinks=out->caplinks?out->caplinks*2:32;
            out->links=xrealloc(out->links,out->caplinks*sizeof *out->links);
        }
        out->links[out->nlinks]=p->links[i];
        out->links[out->nlinks++].line+=offset;
        p->links[i].url=NULL;
    }
    for(i=0;i<p->nanchors&&out->nanchors<LINK_LIMIT;i++) {
        if(out->nanchors==out->capanchors) {
            out->capanchors=out->capanchors?out->capanchors*2:32;
            out->anchors=xrealloc(out->anchors,out->capanchors*sizeof *out->anchors);
        }
        out->anchors[out->nanchors++]=(Anchor){p->anchors[i].name,offset+p->anchors[i].line};
        p->anchors[i].name=NULL;
    }
    out->warnings+=p->warnings;
}
/* Compose a row of one cell with vertical alignment, padding, fill and
 * its already-rendered glyphs. The cell rectangle includes any crossed
 * inter-track space owned by its spans.
 */
static void table_cell_line(Render *r,const Cell *c,int y) {
    const Page *p=&c->content;
    const Line *l=NULL;
    int before=c->pady,extra=c->h-2*c->pady-(int)p->n;
    int inner=c->w-2*c->padx,leading=0,used=0; size_t j;
    if(c->va==1) before+=extra/2; else if(c->va==2) before+=extra;
    if(y>=c->y+before&&y<c->y+before+(int)p->n) l=&p->lines[y-c->y-before];
    if(l) {
        if(l->align==1) leading=maxint(0,(inner-l->cols)/2);
        else if(l->align==2) leading=maxint(0,inner-l->cols);
    }
    spaces(r,c->padx+leading,c->style);
    if(l) for(j=0;j<l->n&&!r->p->truncated;j++) {
        int cw=columns(l->v[j].c); if(used+cw>inner-leading) break;
        glyph_width(r,l->v[j].c,l->v[j].style,cw); used+=cw;
    }
    spaces(r,c->w-c->padx-leading-used,c->style);
}
static int render_caption(Render *r,const Node *n,Cell *c,size_t links) {
    Page *p=&c->content; Render sub={0}; char *id;
    p->width=c->w;
    p->blink=r->p->blink;
    p->link_offset=r->p->link_offset+r->p->nlinks+links;
    p->title=dupstr("");
    sub.p=p;
    sub.forms=r->forms;
    sub.base=c->style;
    sub.canvas=c->style;
    sub.align=alignment(n,1);
    sub.linkfg=r->linkfg;
    sub.vlinkfg=r->vlinkfg;
    sub.tables=r->tables;
    sub.depth=r->depth+1; sub.work=r->work; sub.step=1; newline(&sub);
    id=attr(n,"id"); anchor(&sub,id); free(id);
    render_nodes(&sub,n->child,c->style); trim_page(p); c->h=(int)p->n;
    if(p->truncated) { r->p->truncated=1; return 0; } return 1;
}
static void emit_caption(Render *r,Cell *c) {
    int y; size_t offset=r->p->n-1;
    for(y=0;y<c->h&&!r->p->truncated;y++) { table_cell_line(r,c,y); newline(r); }
    merge_page(r,&c->content,offset);
}
/* A bounded multi-pass layout: collect tracks/cells, assign widths,
 * render cell scratch pages, determine heights, then compose the grid.
 * Return failure for unsupported structure or insufficient space so
 * the caller can use a readable linear representation.
 */
static int table_grid(Render *r,const Node *n,Style s) {
    Table *t;
    int i,j,k,x,y,available,viewport,overhead,total,minwidth,desired,padx,pady,spacing,vgap;
    int w[TABLE_COLS]={0},want[TABLE_COLS]={0},priority[TABLE_COLS]={0},cg[TABLE_COLS+1]={0},cv[TABLE_COLS+1]={0},xs[TABLE_COLS]={0};
    int h[TABLE_ROWS]={0},rg[TABLE_ROWS+1]={0},rh[TABLE_ROWS+1]={0},ys[TABLE_ROWS]={0};
    int left,right,top,bottom,border,rows,cols,groups=0,height,width,alignold=r->align;
    char *a; uint16_t *owners=NULL; unsigned char *vr=NULL,*hr=NULL;
    Style column_fill[VIEW_WIDTH_MAX];
    Cell caption={0}; const Node *capnode=NULL; int capbottom=0;
    Style rowstyle[TABLE_ROWS],colstyle[TABLE_COLS];
    size_t offset,links=0,area,stored=0,storedlines=0;
    Style bs; int result=0;
    if(r->depth>=TABLE_DEPTH||*r->tables>=2048) return 0;
    (*r->tables)++;
    t=xmalloc(sizeof *t); memset(t,0,sizeof *t);
    if(!table_tracks(t,n->child,NULL)||!table_cells(t)) goto cleanup;
    {
        const Node *c;
        for(c=n->child;c;c=c->next) if(is(c,"caption")&&!has(c,"hidden")) {
            if(capnode) goto cleanup;
            capnode=c;
        }
    }
    /* Translate requested border/frame/rules and spacing to physical
     * character-cell gaps. Width requests are hints, subordinate to fitting
     * the viewport and leaving a minimum readable cell width.
     */
    viewport=r->p->width-minint(r->indent,r->p->width/2);
    available=extent(n,"width",viewport,viewport);
    border=has(n,"border")&&number(n,"border",1,0,100)>0;
    left=right=top=bottom=rows=cols=border;
    a=attr(n,"frame"); if(a) { char *q; for(q=a;*q;q++) *q=(char)tolower((unsigned char)*q); }
    if(a&&oneof(a,"void above below hsides vsides lhs rhs box border")) {
        left=oneof(a,"lhs vsides box border"); right=oneof(a,"rhs vsides box border");
        top=oneof(a,"above hsides box border"); bottom=oneof(a,"below hsides box border");
    } free(a);
    a=attr(n,"rules"); if(a) { char *q; for(q=a;*q;q++) *q=(char)tolower((unsigned char)*q); }
    if(a&&oneof(a,"none rows cols all groups")) {
        rows=oneof(a,"rows all");
        cols=oneof(a,"cols all");
        groups=eq(a,"groups");
    }
    free(a);
    padx=minint(4,pixelcols(number(n,"cellpadding",0,0,32)));
    pady=minint(2,(int)number(n,"cellpadding",0,0,32)/16);
    spacing=minint(4,pixelcols(number(n,"cellspacing",0,0,32)));
    vgap=minint(2,(int)number(n,"cellspacing",0,0,32)/16);
    cv[0]=left; cv[t->nc]=right; cg[0]=left; cg[t->nc]=right;
    rh[0]=top; rh[t->nr]=bottom; rg[0]=top; rg[t->nr]=bottom;
    for(i=1;i<t->nc;i++) {
        cv[i]=cols||(groups&&t->cols[i-1].group!=t->cols[i].group);
        cg[i]=maxint(1,spacing+cv[i]);
    }
    for(i=1;i<t->nr;i++) {
        rh[i]=rows||(groups&&t->rows[i-1].group!=t->rows[i].group);
        rg[i]=vgap+rh[i];
    }
    overhead=0; for(i=0;i<=t->nc;i++) overhead+=cg[i];
    while(padx>0&&overhead+t->nc*(2*padx+2)>viewport) padx--;
    minwidth=2*padx+2;
    if(overhead+t->nc*minwidth>viewport) goto cleanup;
    available=maxint(available,overhead+t->nc*minwidth);
    /* Start each column at the minimum, then compute requested and preferred
     * widths. For spans, distribute deficits across the participating tracks.
     * The final distribution below prioritizes explicit and nowrap hints.
     */
    for(i=0;i<t->nc;i++) {
        const Node *c=t->cols[i].node;
        w[i]=want[i]=priority[i]=minwidth;
        if(c) {
            int hint=extent(c,"width",available,t->cols[i].group?extent(t->cols[i].group,"width",available,minwidth):minwidth);
            want[i]=priority[i]=maxint(minwidth,hint);
        }
    }
    for(i=0;i<t->ncell;i++) {
        Cell *c=&t->cells[i]; int run=0,best=0,pending=0;
        measure(c->node->child,available,&run,&best,&pending);
        c->preferred=minint(available,best+2*padx);
        c->requested=has(c->node,"width")?extent(c->node,"width",available,1):0;
        c->padx=padx; c->pady=pady;
        grow_span(want,cg,c->col,c->cs,maxint(c->preferred,c->requested));
        grow_span(priority,cg,c->col,c->cs,maxint(c->requested,has(c->node,"nowrap")?c->preferred:0));
    }
    total=overhead+t->nc*minwidth; desired=overhead;
    for(i=0;i<t->nc;i++) desired+=want[i];
    if(capnode) {
        int run=0,best=0,pending=0;
        measure(capnode->child,available,&run,&best,&pending);
        desired=maxint(desired,best);
    }
    desired=has(n,"width")?available:minint(available,desired);
    while(total<desired) {
        int changed=0;
        for(i=0;i<t->nc&&total<desired;i++) if(w[i]<priority[i]) {
            w[i]++;
            total++;
            changed=1;
        }
        if(!changed) break;
    }
    /* Prefer allocating toward requested/intrinsic widths, one terminal
     * column at a time. The viewport is capped at 240 columns. */
    while(total<desired) {
        int changed=0;
        for(i=0;i<t->nc&&total<desired;i++) if(w[i]<want[i]) { w[i]++; total++; changed=1; }
        if(!changed) for(i=0;i<t->nc&&total<desired;i++) { w[i]++; total++; }
    }
    width=total; x=cg[0]; for(i=0;i<t->nc;i++) { xs[i]=x; x+=w[i]+cg[i+1]; }
    for(i=0;i<t->nr;i++) h[i]=maxint(1,vertical_extent(t->rows[i].node,"height",1));
    s.bg=nodecolor(n,"bgcolor",s.bg); bs=s; bs.fg=nodecolor(n,"bordercolor",s.fg); bs.link=0;
    for(i=0;i<t->nc;i++) colstyle[i]=track_style(t->cols[i].node,track_style(t->cols[i].group,s));
    for(i=0;i<t->nr;i++) rowstyle[i]=track_style(t->rows[i].node,track_style(t->rows[i].group,(Style){s.fg,-1,s.flags,0}));
    if(capnode) { a=attr(capnode,"align"); capbottom=eq(a,"bottom"); free(a); }
    if(capnode&&!capbottom) {
        caption.style=s; caption.w=width;
        if(!render_caption(r,capnode,&caption,0)) goto cleanup;
        links=caption.content.nlinks;
        stored=caption.content.glyphs;
        storedlines=caption.content.n;
    }
    /* Render each cell at its assigned interior width using the normal
     * renderer. Inherit styles from table/column/row/cell in that order.
     * Shared limits apply to nested cells; resulting heights drive row spans.
     */
    for(i=0;i<t->ncell;i++) {
        Cell *c=&t->cells[i];
        Page *p=&c->content;
        Render sub={0};
        Track row=t->rows[c->row],col=t->cols[c->col];
        int al;
        c->x=xs[c->col]; c->w=span_width(w,cg,c->col,c->cs);
        c->style=track_style(col.group,s); c->style=track_style(col.node,c->style);
        c->style=track_style(row.group,c->style);
        c->style=track_style(row.node,c->style);
        c->style=track_style(c->node,c->style);
        if(is(c->node,"th")) c->style.flags|=BOLD;
        al=inherited_align(c->node,inherited_align(row.node,inherited_align(row.group,inherited_align(col.node,inherited_align(col.group,is(c->node,"th")?1:0)))));
        c->va=valign(c->node,valign(row.node,valign(row.group,valign(col.node,valign(col.group,1)))));
        p->width=c->w-2*padx;
        p->blink=r->p->blink;
        p->link_offset=r->p->link_offset+r->p->nlinks+links;
        p->title=dupstr("");
        sub.p=p;
        sub.forms=r->forms;
        sub.base=c->style;
        sub.canvas=c->style;
        sub.align=al;
        sub.linkfg=r->linkfg;
        sub.vlinkfg=r->vlinkfg;
        sub.tables=r->tables;
        sub.depth=r->depth+1;
        sub.work=r->work;
        sub.step=1;
        newline(&sub);
        a=attr(c->node,"id"); anchor(&sub,a); free(a);
        render_nodes(&sub,c->node->child,c->style); trim_page(p);
        if(p->truncated) { r->p->truncated=1; goto cleanup; }
        stored+=p->glyphs; storedlines+=p->n;
        if(stored>GLYPH_LIMIT||storedlines>LINE_LIMIT) goto cleanup;
        links+=p->nlinks;
        grow_span(h,rg,c->row,c->rs,maxint((int)p->n+2*pady,vertical_extent(c->node,"height",1)));
    }
    if(capnode&&capbottom) {
        caption.style=s; caption.w=width;
        if(!render_caption(r,capnode,&caption,links)) goto cleanup;
        stored+=caption.content.glyphs; storedlines+=caption.content.n;
        if(stored>GLYPH_LIMIT||storedlines>LINE_LIMIT) goto cleanup;
    }
    height=rg[0]; for(i=0;i<t->nr;i++) height+=h[i]+rg[i+1];
    if(has(n,"height")) {
        int extra=vertical_extent(n,"height",height)-height;
        if(extra>0) for(i=0;i<t->nr;i++) h[i]+=extra/t->nr+(i<extra%t->nr);
    }
    y=rg[0]; for(i=0;i<t->nr;i++) { ys[i]=y; y+=h[i]+rg[i+1]; } height=y;
    area=(size_t)width*(size_t)height;
    if(capnode) area+=(size_t)width*caption.content.n;
    if(height<1||(size_t)height+caption.content.n+r->p->n+4>LINE_LIMIT||area>GLYPH_LIMIT-r->p->glyphs||area>LAYOUT_WORK_LIMIT-*r->work) goto cleanup;
    area=(size_t)width*(size_t)height;
    /* Only allocate the physical ownership map after checking its area
     * against the remaining line/glyph/work budgets. A cell owns every
     * position of its span; draw borders only in unowned positions.
     */
    owners=xmalloc(area*sizeof *owners); memset(owners,0,area*sizeof *owners);
    vr=xmalloc((size_t)width); memset(vr,0,(size_t)width);
    hr=xmalloc((size_t)height); memset(hr,0,(size_t)height);
    if(cv[0]) vr[0]=1;
    if(rh[0]) hr[0]=1;
    for(i=1;i<=t->nc;i++) if(cv[i]) vr[xs[i-1]+w[i-1]]=1;
    for(i=1;i<=t->nr;i++) if(rh[i]) hr[ys[i-1]+h[i-1]]=1;
    for(i=0;i<t->ncell;i++) {
        Cell *c=&t->cells[i]; c->y=ys[c->row]; c->h=span_width(h,rg,c->row,c->rs);
        for(y=c->y;y<c->y+c->h;y++) for(x=c->x;x<c->x+c->w;x++) owners[(size_t)y*width+x]=i+1;
    }
    /* Column background lookup is independent of the physical row. */
    for(x=0;x<width;x++) column_fill[x]=s;
    for(i=0;i<t->nc;i++) for(x=xs[i];x<xs[i]+w[i];x++) column_fill[x]=colstyle[i];
    boundary(r,1); r->align=alignment(n,alignold); current(r)->align=r->align;
    if(capnode&&!capbottom) emit_caption(r,&caption);
    offset=r->p->n-1;
    for(y=0,j=0;y<height&&!r->p->truncated;y++) {
        int rowbg=-1;
        while(j<t->nr&&y>=ys[j]+h[j]) j++;
        if(j<t->nr&&y>=ys[j]) rowbg=rowstyle[j].bg;
        for(x=0;x<width&&!r->p->truncated;) {
            k=owners[(size_t)y*width+x];
            if(k) { Cell *c=&t->cells[k-1]; table_cell_line(r,c,y); x+=c->w; }
            else {
                /* Empty slots inherit row/column/table backgrounds. Rules
                 * are one-cell ASCII lines; a span erases its interior. */
                Style fill=s; uint32_t ch=' ';
                if(vr[x]||hr[y]) {
                    int horizontal=hr[y]&&((x>0&&!owners[(size_t)y*width+x-1])||(x+1<width&&!owners[(size_t)y*width+x+1]));
                    int vertical=vr[x]&&((y>0&&!owners[(size_t)(y-1)*width+x])||(y+1<height&&!owners[(size_t)(y+1)*width+x]));
                    if(vr[x]&&hr[y]) ch=horizontal&&vertical?'+':vertical?'|':horizontal?'-':' ';
                    else ch=vr[x]?'|':'-';
                }
                else {
                    fill=column_fill[x];
                    if(rowbg>=0) fill.bg=rowbg;
                }
                glyph(r,ch,ch==' '?fill:bs); x++;
            }
        }
        newline(r);
    }
    for(i=0;i<t->ncell;i++) {
        Cell *c=&t->cells[i]; int before=c->pady,extra=c->h-2*c->pady-(int)c->content.n;
        if(c->va==1) before+=extra/2; else if(c->va==2) before+=extra;
        merge_page(r,&c->content,offset+(size_t)(c->y+before));
    }
    for(i=0;i<t->nr;i++) {
        size_t before=r->p->nanchors;
        a=attr(t->rows[i].node,"id");
        anchor(r,a);
        if(r->p->nanchors>before) r->p->anchors[before].line=offset+(size_t)ys[i];
        free(a);
    }
    if(capnode&&capbottom) emit_caption(r,&caption);
    r->align=alignold; current(r)->align=r->align; boundary(r,1); result=1;
 cleanup:
    free(owners);
    free(vr);
    free(hr);
    page_free(&caption.content);
    table_free(t);
    return result;
}


/* Paint an editable control from the same state used by the encoder.
 * No document value is interpreted as a URL or terminal escape sequence. */
static void control_line(Render *r,const char *p,int width,Style s) {
    int used=0;
    while(*p&&*p!='\r'&&*p!='\n'&&used<width) { uint32_t c=rune(&p); int w=columns(c);
        if(c=='\t'||c=='\f') { c=' '; w=1; }
        if(used+w>width) break;
        glyph_width(r,c,s,w); used+=w;
    }
    spaces(r,width-used,s);
}
/* Use the live form state, not the original attribute values, to render
 * controls. Hidden fields emit nothing; password display is masked.
 * Numbered control actions go through the same dispatch as the form view.
 */
static int render_control(Render *r,const Node *n,Style st) {
    size_t fi=0,ci=0,id=0,j; const Field *c=forms_field(r->forms,n,&fi,&ci); char label[128];
    int width,rows,oldpre=r->pre;
    if(!c) return 0;
    if(c->type==F_HIDDEN) return 1;
    if(c->type==F_IMAGE) { text(r,"[image submit unavailable]",st); return 1; }
    snprintf(label,sizeof label,"Form %zu, field %zu (%s)",fi+1,ci+1,field_type(c->type));
    if(!c->disabled) {
        id=linkadd(r,label,n,fi+1,ci+1);
        if(id) r->p->links[r->p->nlinks-1].access=c->access;
    }
    if(c->disabled) st.flags|=DIM;
    if(c->readonly) st.flags|=DIM;
    st.link=(unsigned)id;
    if(id) st.flags|=UNDER;
    if(c->type==F_INDEX) { boundary(r,0); text(r,c->label,st); text(r," ",st); }
    if(c->type==F_CHECK||c->type==F_RADIO) {
        text(r,c->type==F_CHECK?(c->on?"[x]":"[ ]"):(c->on?"(*)":"( )"),st);
    } else if(c->type==F_FILE) {
        char b[64]; text(r,"[file: ",st); text(r,c->file_data?c->value:"choose file",st);
        if(c->file_data) { snprintf(b,sizeof b," (%zu bytes)",c->file_len); text(r,b,st); }
        text(r,"]",st);
    } else if(c->type==F_PASSWORD) {
        text(r,*c->value?"[********]":"[password]",st);
    } else if(c->type==F_TEXT||c->type==F_AREA||c->type==F_INDEX||c->type==F_SELECT) {
        const char *p=c->value;
        width=maxint(1,minint(c->width,r->p->width-r->indent-2));
        rows=c->type==F_AREA?c->rows:c->type==F_SELECT?c->rows:1;
        if(c->type==F_SELECT) {
            size_t first=0;
            if(rows==1) {
                p="";
                for(j=0;j<c->nc;j++) if(c->choices[j].on) {
                    p=c->choices[j].label;
                    break;
                }
            }
            else {
                while(first<c->nc&&!c->choices[first].on) first++;
                if(first>=c->nc) first=0;
            }
            for(int row=0;row<rows&&!r->p->truncated;row++) {
                if(row) newline(r);
                if(current(r)->n&&current(r)->cols+width+2>r->p->width) newline(r);
                if(r->pending&&current(r)->n&&current(r)->cols+width+2<r->p->width) glyph(r,' ',st);
                r->pending=0; r->pre=1; glyph(r,'[',st);
                if(rows>1) {
                    if(first<c->nc) {
                        const Choice *o=&c->choices[first++];
                        glyph(r,o->on?'*':' ',st);
                        if(width>1) control_line(r,o->label,width-1,st);
                    } else spaces(r,width,st);
                }
                else control_line(r,p,width,st);
                glyph(r,']',st); r->pre=oldpre;
            }
        } else {
            for(int row=0;row<rows&&!r->p->truncated;row++) {
                if(row) newline(r);
                if(current(r)->n&&current(r)->cols+width+2>r->p->width) newline(r);
                if(r->pending&&current(r)->n&&current(r)->cols+width+2<r->p->width) glyph(r,' ',st);
                r->pending=0;
                r->pre=1;
                glyph(r,'[',st);
                control_line(r,p,width,st);
                glyph(r,']',st);
                r->pre=oldpre;
                if(c->type==F_AREA) {
                    p+=strcspn(p,"\r\n");
                    if(*p=='\r') p++;
                    if(*p=='\n') p++;
                }
            }
        }
    } else {
        text(r,"[",st);
        text(r,is(n,"button")?c->label:*c->value?c->value:field_type(c->type),st);
        text(r,"]",st);
    }
    linkmark(r,id,st);
    if(c->disabled) text(r," (disabled)",st);
    if(c->type==F_INDEX) boundary(r,0);
    return 1;
}
static void basefont(Render *r,const Node *n) { r->base.fg=nodecolor(n,"color",r->base.fg); }
/* Collect document metadata without making the HEAD part of visible
 * body text. Historical metadata does not execute code.
 */
static void metadata(Render *r,const Node *n) {
    for(;n;n=n->next) {
        if(is(n,"title")) {
            char b[1024]={0};
            size_t at=0;
            if(collect(n->child,b,sizeof b,&at,0)) {
                collapse(b);
                free(r->p->title);
                r->p->title=dupstr(b);
            }
        }
        else if(is(n,"basefont")) basefont(r,n);
        else if(is(n,"isindex")&&!has(n,"hidden")) (void)render_control(r,n,r->base);
    }
}
static void listprefix(Render *r,Style s) {
    char buf[64]; long k=r->number;
    if((r->ordered=='a'||r->ordered=='A')&&k>0) {
        char rev[32];
        size_t n=0,j;
        while(k>0&&n<sizeof rev) {
            k--;
            rev[n++]=(char)(r->ordered+k%26);
            k/=26;
        }
        for(j=0;j<n;j++) buf[j]=rev[n-1-j];
        buf[n++]='.'; buf[n++]=' '; buf[n]=0;
    }
    else if((r->ordered=='i'||r->ordered=='I')&&k>0&&k<4000) {
        static const struct { int v; const char *s; } roman[]={{1000,"M"},{900,"CM"},{500,"D"},{400,"CD"},{100,"C"},{90,"XC"},{50,"L"},{40,"XL"},{10,"X"},{9,"IX"},{5,"V"},{4,"IV"},{1,"I"}}; size_t i,at=0;
        for(i=0;i<sizeof roman/sizeof roman[0];i++) while(k>=roman[i].v) {
            const char *a=roman[i].s;
            while(*a) {
                buf[at++]=(char)(r->ordered=='i'?tolower((unsigned char)*a):*a);
                a++;
            }
            k-=roman[i].v;
        }
        buf[at++]='.'; buf[at++]=' '; buf[at]=0;
    } else if(r->ordered) snprintf(buf,sizeof buf,"%ld. ",k);
    else snprintf(buf,sizeof buf,"%c ",r->list==2?'o':r->list==3?'#':'*');
    literal(r,buf,s); if(r->ordered) r->number+=r->step;
}
/* Dispatch one element to its direct terminal representation. Save
 * local formatting state before recursing and restore it afterward.
 * Unknown tags can expose readable descendants and add warnings; no CSS
 * or script execution is involved. BASEFONT is an intentional exception
 * to ordinary local style inheritance.
 */
static void render_node(Render *r,const Node *n,Style s) {
    const char *t=n->tag;
    char *a,*b;
    int oldalign=r->align,oldindent=r->indent,oldpre=r->pre,block=0,blank=0;
    size_t id=0;
    Style st=s, oldcanvas=r->canvas;
    int oldlinkfg=r->linkfg,oldvlinkfg=r->vlinkfg;
    if(r->p->truncated) return;
    if(is(n,"#text")) { text(r,n->text,s); return; }
    if(has(n,"hidden")) return;
    if(oneof(t,"script style link meta base nextid object embed applet iframe keygen bgsound param canvas")) {
        if(oneof(t,"script style object embed applet iframe keygen bgsound canvas")) r->p->warnings++;
        return;
    }
    if(has(n,"style")) r->p->warnings++;
    if(is(n,"head")) { metadata(r,n->child); return; }
    if(is(n,"title")) { metadata(r,n); return; }
    if(is(n,"basefont")) { basefont(r,n); return; }
    if(oneof(t,"p blockquote pre xmp listing plaintext center table dl ul ol dir menu figure details")) {
        block=1;
        blank=1;
    }
    else if(oneof(t,"div address h1 h2 h3 h4 h5 h6 li dt dd caption tr form fieldset legend summary figcaption article section header footer main nav aside noframes frameset")) block=1;
    if(is(n,"menu")||(oneof(t,"ol ul dir dl")&&has(n,"compact"))) blank=0;
    if(block) boundary(r,blank);
    if(is(n,"center")) r->align=1; else r->align=alignment(n,r->align);
    if(block||!current(r)->n) current(r)->align=r->align;
    a=attr(n,"id"); anchor(r,a); free(a);
    if(is(n,"a")) { a=attr(n,"name"); anchor(r,a); free(a); }
    if(is(n,"body")) {
        if(r->base.fg>=0) st.fg=r->base.fg;
        st.fg=nodecolor(n,"text",st.fg);
        st.bg=nodecolor(n,"bgcolor",st.bg);
        r->canvas=st;
        current(r)->fill=st;
        r->linkfg=nodecolor(n,"link",r->linkfg);
        r->vlinkfg=nodecolor(n,"vlink",r->vlinkfg);
    }
    if(oneof(t,"b strong h1 h2 h3 h4 h5 h6 th dt legend summary")) st.flags|=BOLD;
    if(oneof(t,"i em cite var dfn address")) st.flags|=ITALIC;
    if(oneof(t,"u ins abbr acronym")) st.flags|=UNDER;
    if(oneof(t,"s strike del")) st.flags|=STRIKE;
    if(is(n,"mark")) st.flags|=REVERSE;
    if(is(n,"small")) st.flags|=DIM;
    if(is(n,"big")) st.flags|=BOLD;
    if(is(n,"blink")) st.flags|=r->p->blink?BLINK:UNDER;
    if(is(n,"font")) { int fg=nodecolor(n,"color",-1); if(fg>=0) { st.fg=fg; st.link=0; } }
    if(oneof(t,"table tr td th thead tbody tfoot col colgroup")) st.bg=nodecolor(n,"bgcolor",st.bg);
    if(is(n,"br")) { newline(r); goto done; }
    if(is(n,"wbr")) goto done;
    if(is(n,"hr")) {
        int w=extent(n,"width",r->p->width-r->indent,r->p->width-r->indent);
        int c=has(n,"noshade")?'=':'-', h=maxint(1,minint(4,pixelrows(number(n,"size",1,1,64))));
        st.fg=nodecolor(n,"color",st.fg);
        boundary(r,0);
        if(!has(n,"align")) r->align=1;
        current(r)->align=r->align;
        while(h-->0&&!r->p->truncated) {
            int k=w;
            while(k-->0&&!r->p->truncated) glyph(r,c,st);
            newline(r);
        }
        goto done;
    }
    if(is(n,"spacer")) {
        long px=number(n,"size",8,0,4096);
        a=attr(n,"type");
        if(eq(a,"vertical")) {
            int k=pixelrows(px);
            boundary(r,0);
            while(k-->0&&!r->p->truncated) newline(r);
        } else if(eq(a,"block")) {
            int k=pixelrows(number(n,"height",px,0,4096));
            boundary(r,0);
            int w=pixelcols(number(n,"width",px,0,4096));
            while(k-->0&&!r->p->truncated) {
                spaces(r,w,st);
                newline(r);
            }
        } else spaces(r,pixelcols(px),st);
        free(a);
        goto done;
    }
    if(is(n,"a")) {
        a=attr(n,"href");
        id=linkadd(r,a,n,0,0);
        free(a);
        if(id) {
            st.flags|=UNDER;
            st.link=(unsigned)id;
            if(r->linkfg>=0) st.fg=r->linkfg;
        }
    }
    if(is(n,"img")||is(n,"area")||is(n,"frame")||is(n,"audio")||is(n,"video")||is(n,"source")||is(n,"track")) {
        if(oneof(t,"frame audio video")) boundary(r,0);
        a=attr(n,is(n,"area")?"href":"src"); b=attr(n,is(n,"frame")?"name":"alt");
        if(!b||!*b) { free(b); b=dupstr(is(n,"img")?"image":t); }
        id=linkadd(r,a,n,0,0);
        text(r,"[",st);
        text(r,b,st);
        text(r,"]",st);
        linkmark(r,id,st);
        free(a);
        free(b);
        if(oneof(t,"audio video")) render_nodes(r,n->child,st);
        goto done;
    }
    if(is(n,"map")) { render_nodes(r,n->child,st); goto done; }
    if(oneof(t,"input textarea select button isindex")) {
        /* Live interactive controls; passive fallback for unavailable models. */
        if(render_control(r,n,st)) goto done;
        a=attr(n,"type"); if(is(n,"input")&&eq(a,"hidden")) { free(a); goto done; }
        if(is(n,"input")&&eq(a,"password")) b=dupstr("password");
        else {
            b=attr(n,"value");
            if(!b) b=attr(n,"placeholder");
        }
        if(is(n,"input")&&(eq(a,"checkbox")||eq(a,"radio"))) text(r,has(n,"checked")?"[x]":"[ ]",st);
        else {
            text(r,"[",st);
            if(b) text(r,b,st);
            else if(n->child) render_nodes(r,n->child,st);
            else text(r,is(n,"isindex")?"search":a&&*a?a:t,st);
            text(r,"]",st);
        }
        free(a); free(b); goto done;
    }
    if(is(n,"form")&&(!r->forms||r->forms->failed)) {
        text(r,"[form: unavailable]",st);
        newline(r);
    }
    if(is(n,"table")) {
        if(!table_grid(r,n,st)) {
            r->p->warnings++;
            text(r,"[table: linear view]",st);
            newline(r);
            render_nodes(r,n->child,st);
        }
        goto done;
    }
    if(is(n,"td")||is(n,"th")) { if(current(r)->n) { text(r," | ",st); } }
    if(oneof(t,"col colgroup")) goto done;
    if(is(n,"blockquote")||is(n,"dd")) r->indent+=2;
    if(oneof(t,"pre xmp listing plaintext")) r->pre=1;
    if(is(n,"q")) text(r,"\"",st);
    if(is(n,"sup")) text(r,"^(",st);
    if(is(n,"sub")) text(r,"_(",st);
    if(is(n,"rt")) text(r," (",st);
    if(is(n,"rp")) goto done;
    if(is(n,"option")) {
        if(current(r)->n) text(r," / ",st);
        if(has(n,"selected")) st.flags|=BOLD;
    }
    if(oneof(t,"ul ol dir menu")) {
        int oldlist=r->list,oldordered=r->ordered,oldstep=r->step;
        long oldnum=r->number;
        const Node *c;
        long count=0;
        a=attr(n,"type");
        r->list=eq(a,"circle")?2:eq(a,"square")?3:1;
        r->ordered=is(n,"ol")?(a&&strlen(a)==1&&strchr("1aAiI",*a)?*a:'1'):0;
        free(a);
        r->step=has(n,"reversed")?-1:1; for(c=n->child;c;c=c->next) if(is(c,"li")) count++;
        r->number=number(n,"start",r->step<0?count:1,-1000000,1000000);
        r->indent+=2;
        render_nodes(r,n->child,st);
        r->list=oldlist;
        r->ordered=oldordered;
        r->step=oldstep;
        r->number=oldnum;
        goto done;
    }
    if(is(n,"li")) { int oldtype=r->ordered,oldlist=r->list; a=attr(n,"type");
        if(r->ordered) {
            r->number=number(n,"value",r->number,-1000000,1000000);
            if(a&&strlen(a)==1&&strchr("1aAiI",*a)) r->ordered=*a;
        }
        else if(eq(a,"disc")||eq(a,"circle")||eq(a,"square")) r->list=eq(a,"circle")?2:eq(a,"square")?3:1;
        free(a); listprefix(r,st); r->ordered=oldtype; r->list=oldlist;
    }
    if(is(n,"details")) { /* Readable in a static terminal layout, even when closed. */ }
    if(is(n,"nobr")) {
        char b2[2048]={0};
        size_t at=0;
        if(collect(n->child,b2,sizeof b2,&at,1)) {
            collapse(b2);
            int w=lengthcols(b2);
            if(w<=r->p->width-r->indent) {
                if(current(r)->cols+w+r->pending>r->p->width) newline(r);
                if(r->pending&&current(r)->n) glyph(r,' ',st);
                r->pending=0;
                literal(r,b2,st);
                goto done;
            }
        }
    }
    render_nodes(r,n->child,st);
    if(is(n,"q")) text(r,"\"",st);
    if(oneof(t,"sup sub rt")) text(r,")",st);
    if(is(n,"a")) linkmark(r,id,st);
    if(!oneof(t,
        "#document html body p div span b i u s strong em big small sup sub tt font "
        "center pre code kbd samp var blockquote q cite abbr dfn mark ins del bdi bdo "
        "ruby rt rp wbr address h1 h2 h3 h4 h5 h6 a img map area ul ol li menu dl dt "
        "dd table caption tr td th thead tbody tfoot col colgroup form input textarea "
        "select option optgroup button label fieldset legend audio video source track "
        "details summary figure figcaption noscript strike acronym nobr dir xmp "
        "listing marquee spacer basefont blink isindex plaintext frame frameset "
        "noframes")) r->p->warnings++;
 done:
    if(block) boundary(r,blank);
    r->align=oldalign;
    r->indent=oldindent;
    r->pre=oldpre;
    r->canvas=oldcanvas;
    r->linkfg=oldlinkfg;
    r->vlinkfg=oldvlinkfg;
    if(!current(r)->n) current(r)->align=r->align;
}
static void render_nodes(Render *r,const Node *n,Style s) {
    int oldbase=r->base.fg;
    for(;n&&!r->p->truncated;n=n->next) {
        if(r->base.fg!=oldbase) {
            s.fg=r->base.fg;
            oldbase=r->base.fg;
        }
        render_node(r,n,s);
    }
}
/* Render from the existing Doc and optional live form state. Page owns
 * its output, but does not own either input. The parser limits and
 * layout limits are independent.
 */
Page layout_forms(const Doc *d,const Forms *fs,int width,int blink) {
    Page p={0};
    Style s={-1,-1,0,0};
    Render r={0};
    size_t work=0,tables=0;
    p.width=maxint(1,minint(width,VIEW_WIDTH_MAX));
    p.blink=blink;
    p.title=dupstr("");
    p.warnings=(int)d->warnings;
    r.p=&p;
    r.forms=fs;
    r.base=s;
    r.canvas=s;
    r.linkfg=r.vlinkfg=-1;
    r.work=&work;
    r.tables=&tables;
    r.step=1;
    newline(&r);
    render_nodes(&r,d->root->child,s);
    while(p.n>1&&!p.lines[p.n-1].n) { free(p.lines[p.n-1].v); p.n--; }
    /* Record first visible glyph for every action. This avoids searching the
     * entire rendered document on each Tab, and handles nested table offsets. */
    for(size_t i=0;i<p.nlinks;i++) p.links[i].line=(size_t)-1;
    for(size_t i=0;i<p.n;i++) for(size_t j=0;j<p.lines[i].n;j++) {
        unsigned link=p.lines[i].v[j].style.link;
        if(link&&link<=p.nlinks&&p.links[link-1].line==(size_t)-1) p.links[link-1].line=i;
    }
    return p;
}
Page layout(const Doc *d,int width,int blink) { return layout_forms(d,NULL,width,blink); }
void page_free(Page *p) {
    size_t i;
    for(i=0;i<p->n;i++) free(p->lines[i].v);
    for(i=0;i<p->nlinks;i++) free(p->links[i].url);
    for(i=0;i<p->nanchors;i++) free(p->anchors[i].name);
    free(p->lines);
    free(p->links);
    free(p->anchors);
    free(p->title);
    memset(p,0,sizeof *p);
}
size_t anchor_line(const Page *p,const char *name) {
    size_t i;
    for(i=0;i<p->nanchors;i++) if(!strcmp(p->anchors[i].name,name)) return p->anchors[i].line;
    return (size_t)-1;
}
static int same(Style a,Style b) { return a.fg==b.fg&&a.bg==b.bg&&a.flags==b.flags; }
/* Color modes: 0 plain, 1 RGB, 2 xterm 256, 3 ANSI 16. Terminal palette
 * colors are approximate; users can override automatic detection. */
static int nearest_color(int rgb,int count) {
    static const int basic[16]={0x000000,0x800000,0x008000,0x808000,0x000080,0x800080,0x008080,0xc0c0c0,0x808080,0xff0000,0x00ff00,0xffff00,0x0000ff,0xff00ff,0x00ffff,0xffffff};
    static const int level[6]={0,95,135,175,215,255};
    int i,pick=0,best=INT_MAX,rr=(rgb>>16)&255,gg=(rgb>>8)&255,bb=rgb&255;
    if(count==256) {
        /* Squared RGB distance is separable on the color cube. Find
         * its nearest point, then compare the nearest gray. Ties retain
         * the lower palette index, exactly as the exhaustive search. */
        int ch[3]={rr,gg,bb},index[3],cube=0,gray,grayerr=0,k;
        for(k=0;k<3;k++) {
            int dist=INT_MAX,which=0;
            for(i=0;i<6;i++) { int d=level[i]-ch[k]; d*=d; if(d<dist) { dist=d; which=i; } }
            index[k]=which; cube+=dist;
        }
        /* Gray levels 8+10*i; rounding the mean, ties downward. */
        gray=(rr+gg+bb-24+14)/30;
        if(gray<0) gray=0; else if(gray>23) gray=23;
        for(k=0;k<3;k++) { int d=8+10*gray-ch[k]; grayerr+=d*d; }
        return grayerr<cube?232+gray:16+36*index[0]+6*index[1]+index[2];
    }
    /* For 256 colors use the fixed cube and gray ramp; the first 16 can
     * be user-remapped. 16-color mode necessarily assumes a palette. */
    for(i=0;i<16;i++) {
        int r=(basic[i]>>16)&255,g=(basic[i]>>8)&255,b=basic[i]&255,d;
        d=(r-rr)*(r-rr)+(g-gg)*(g-gg)+(b-bb)*(b-bb); if(d<best) { best=d; pick=i; }
    }
    return pick;
}
static void sgr_color(FILE *f,int rgb,int bg,int ansi) {
    int n;
    if(rgb<0) return;
    if(ansi==1) fprintf(f,";%d;2;%d;%d;%d",bg?48:38,(rgb>>16)&255,(rgb>>8)&255,rgb&255);
    else if(ansi==2) fprintf(f,";%d;5;%d",bg?48:38,nearest_color(rgb,256));
    else if(ansi==3) { n=nearest_color(rgb,16); fprintf(f,";%d",(bg?40:30)+(n>=8?60:0)+n%8); }
}
static void sgr(FILE *f,Style s,int ansi) {
    fputs("\033[0",f);
    if(s.flags&BOLD) fputs(";1",f);
    if(s.flags&DIM) fputs(";2",f);
    if(s.flags&ITALIC) fputs(";3",f);
    if(s.flags&UNDER) fputs(";4",f);
    if(s.flags&BLINK) fputs(";5",f);
    if(s.flags&REVERSE) fputs(";7",f);
    if(s.flags&STRIKE) fputs(";9",f);
    sgr_color(f,s.fg,0,ansi); sgr_color(f,s.bg,1,ansi); fputc('m',f);
}
/* Only this output stage emits document ANSI style sequences. Compute
 * left/right padding and fill background, select visited/focused styles
 * at output time, and reset terminal style at the line end. Untrusted
 * text reaches here as sanitized glyphs, never as raw escape strings.
 */
void print_line_selected(FILE *f,const Page *p,const Line *l,int ansi,size_t selected) {
    int width=p->width;
    int pad=0,remaining;
    size_t i;
    char b[5];
    Style normal={-1,-1,0,0},last=normal,fill=l->fill;
    if(l->n&&l->align==1) pad=maxint(0,(width-l->cols)/2);
    else if(l->n&&l->align==2) pad=maxint(0,width-l->cols);
    remaining=maxint(0,width-l->cols-pad);
    if(ansi&&pad&&fill.bg>=0&&!same(last,fill)) { sgr(f,fill,ansi); last=fill; }
    for(i=0;i<(size_t)pad;i++) fputc(' ',f);
    for(i=0;i<l->n;i++) {
        Glyph g=l->v[i];
        if(g.style.link&&g.style.link<=p->nlinks) {
            const Link *link=&p->links[g.style.link-1];
            if(link->visited&&link->visited_fg>=0) g.style.fg=link->visited_fg;
            if(g.style.link==selected) g.style.flags|=REVERSE;
        }
        if(ansi&&!same(last,g.style)) {
            sgr(f,g.style,ansi);
            last=g.style;
        }
        encode(g.c,b);
        fputs(b,f);
    }
    if(ansi&&remaining&&fill.bg>=0) {
        if(!same(last,fill)) {
            sgr(f,fill,ansi);
            last=fill;
        } while(remaining-->0) fputc(' ',f);
    }
    if(ansi&&!same(last,normal)) fputs("\033[0m",f);
    fputc('\n',f);
}

void print_line(FILE *f,const Page *p,const Line *l,int ansi) {
    print_line_selected(f,p,l,ansi,0);
}
