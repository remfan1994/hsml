/* HSML SOURCE TOUR: Untrusted text becomes a bounded document tree. Start at parse, then
 * decode and attrspan; rune/safe_print protect terminal text output.
 * The source string is borrowed; Doc owns its allocated nodes.
 * See ../AUDIT-TOUR.txt and ../SOURCE-MAP.txt for review routes.
 */
#include "hsml.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <errno.h>
#include <wchar.h>
#include <limits.h>

/* Small shared allocation/string helpers. Keeping the tag spelling in its
 * node allocation and attribute values as spans avoids extra allocations.
 */
/* Volatile writes cannot be removed as dead stores by the compiler.
 * This only erases the specified allocation, not every copy in libraries,
 * registers, parsed markup, swap or the terminal's scrollback. */
void wipe_bytes(void *p,size_t n) { volatile unsigned char *v=p; while(n--) *v++=0; }
void wipe_string(char *p) { if(p) { wipe_bytes(p,strlen(p)); free(p); } }
void *xmalloc(size_t n) {
    void *p=malloc(n?n:1);
    if (!p) {
        fputs("hsml-browser: out of memory\n",stderr);
        exit(1);
    }
    return p;
}
void *xrealloc(void *p,size_t n) {
    void *q=realloc(p,n?n:1);
    if (!q) {
        fputs("hsml-browser: out of memory\n",stderr);
        exit(1);
    }
    return q;
}
char *slice(const char *s,size_t n) { char *p=xmalloc(n+1); memcpy(p,s,n); p[n]=0; return p; }
char *dupstr(const char *s) { return slice(s,strlen(s)); }
int eq(const char *a,const char *b) { return a&&b&&!strcasecmp(a,b); }
int ascii_space(unsigned char c) { return c==' '||c=='\t'||c=='\r'||c=='\n'||c=='\f'; }
static int namechar(unsigned char c) {
    return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c==':'||c=='_';
}
static int in(const char *list,const char *s) {
    size_t n=strlen(s); const char *p=list;
    while (*p) {
        const char *e=strchr(p,' ');
        size_t z=e?(size_t)(e-p):strlen(p);
        if (n==z&&!strncasecmp(p,s,n)) return 1;
        if (!e) break;
        p=e+1;
    }
    return 0;
}

int encode(uint32_t c,char o[5]) {
    int n;
    if (c<=0x7f) { o[0]=(char)c; n=1; }
    else if (c<=0x7ff) { o[0]=(char)(0xc0|(c>>6)); o[1]=(char)(0x80|(c&63)); n=2; }
    else if (c<=0xffff) {
        o[0]=(char)(0xe0|(c>>12));
        o[1]=(char)(0x80|((c>>6)&63));
        o[2]=(char)(0x80|(c&63));
        n=3;
    }
    else {
        o[0]=(char)(0xf0|(c>>18));
        o[1]=(char)(0x80|((c>>12)&63));
        o[2]=(char)(0x80|((c>>6)&63));
        o[3]=(char)(0x80|(c&63));
        n=4;
    }
    o[n]=0; return n;
}
/* Advance by one valid UTF-8 scalar, or by one byte on malformed input.
 * The replacement character ensures forward progress; terminal C0/C1
 * controls other than whitespace are also replaced. This is display
 * sanitization, not validation for a network form submission.
 */
uint32_t rune(const char **p) {
    const unsigned char *s=(const unsigned char *)*p;
    uint32_t c=*s;
    unsigned n=1,i;
    uint32_t min=0;
    if (!c) return 0;
    if (c<128) { (*p)++; }
    else {
        if (c>=0xc2&&c<=0xdf) { n=2; c&=31; min=0x80; }
        else if (c>=0xe0&&c<=0xef) { n=3; c&=15; min=0x800; }
        else if (c>=0xf0&&c<=0xf4) { n=4; c&=7; min=0x10000; }
        else { (*p)++; return 0xfffd; }
        for(i=1;i<n;i++) {
            if (!s[i]||(s[i]&0xc0)!=0x80) {
                (*p)++;
                return 0xfffd;
            }
            c=(c<<6)|(s[i]&63);
        }
        if(c<min||c>0x10ffff||(c>=0xd800&&c<=0xdfff)) { (*p)++; return 0xfffd; }
        *p+=n;
    }
    if ((c<32&&c!='\n'&&c!='\r'&&c!='\t'&&c!='\f')||(c>=127&&c<=159)) return 0xfffd;
    return c;
}
int columns(uint32_t c) {
    int w;
    if(c>=32&&c<127) return 1; /* printable ASCII is one terminal cell */
    w=wcwidth((wchar_t)c); return w<0?1:w;
}
/* Use for untrusted strings printed outside the glyph renderer. Newlines
 * and tabs remain readable; document-supplied escape bytes do not pass.
 */
void safe_print(FILE *f,const char *s) {
    char o[5];
    while(*s) {
        uint32_t c=rune(&s);
        if(c=='\r'||c=='\f') c=' ';
        encode(c,o);
        fputs(o,f);
    }
}

/* Decode named or numeric references with a terminating semicolon. Unknown
 * references remain literal. The named table is in case-sensitive lexical
 * order for binary search; keep it sorted when correcting entries.
 */
char *decode(const char *s,size_t len) {
    /* Entities never expand to more bytes than their source spelling. */
    char *out=xmalloc(len+1); size_t i=0,j=0;
    static const struct { const char *n; uint32_t c; } entities[]={
        {"AElig",198},{"Aacute",193},{"Acirc",194},{"Agrave",192},{"Alpha",913},
        {"Aring",197},{"Atilde",195},{"Auml",196},{"Beta",914},{"Ccedil",199},
        {"Chi",935},{"Dagger",8225},{"Delta",916},{"ETH",208},{"Eacute",201},
        {"Ecirc",202},{"Egrave",200},{"Epsilon",917},{"Eta",919},{"Euml",203},
        {"Gamma",915},{"Iacute",205},{"Icirc",206},{"Igrave",204},{"Iota",921},
        {"Iuml",207},{"Kappa",922},{"Lambda",923},{"Mu",924},{"Ntilde",209},
        {"Nu",925},{"OElig",338},{"Oacute",211},{"Ocirc",212},{"Ograve",210},
        {"Omega",937},{"Omicron",927},{"Oslash",216},{"Otilde",213},{"Ouml",214},
        {"Phi",934},{"Pi",928},{"Prime",8243},{"Psi",936},{"Rho",929},
        {"Scaron",352},{"Sigma",931},{"THORN",222},{"Tau",932},{"Theta",920},
        {"Uacute",218},{"Ucirc",219},{"Ugrave",217},{"Upsilon",933},{"Uuml",220},
        {"Xi",926},{"Yacute",221},{"Yuml",376},{"Zeta",918},{"aacute",225},
        {"acirc",226},{"acute",180},{"aelig",230},{"agrave",224},{"alefsym",8501},
        {"alpha",945},{"amp",38},{"and",8743},{"ang",8736},{"apos",39},
        {"aring",229},{"asymp",8776},{"atilde",227},{"auml",228},{"bdquo",8222},
        {"beta",946},{"brvbar",166},{"bull",8226},{"cap",8745},{"ccedil",231},
        {"cedil",184},{"cent",162},{"chi",967},{"circ",710},{"clubs",9827},
        {"cong",8773},{"copy",169},{"crarr",8629},{"cup",8746},{"curren",164},
        {"dArr",8659},{"dagger",8224},{"darr",8595},{"deg",176},{"delta",948},
        {"diams",9830},{"divide",247},{"eacute",233},{"ecirc",234},{"egrave",232},
        {"empty",8709},{"emsp",8195},{"ensp",8194},{"epsilon",949},{"equiv",8801},
        {"eta",951},{"eth",240},{"euml",235},{"euro",8364},{"exist",8707},
        {"fnof",402},{"forall",8704},{"frac12",189},{"frac14",188},{"frac34",190},
        {"frasl",8260},{"gamma",947},{"ge",8805},{"gt",62},{"hArr",8660},
        {"harr",8596},{"hearts",9829},{"hellip",8230},{"iacute",237},{"icirc",238},
        {"iexcl",161},{"igrave",236},{"image",8465},{"infin",8734},{"int",8747},
        {"iota",953},{"iquest",191},{"isin",8712},{"iuml",239},{"kappa",954},
        {"lArr",8656},{"lambda",955},{"lang",9001},{"laquo",171},{"larr",8592},
        {"lceil",8968},{"ldquo",8220},{"le",8804},{"lfloor",8970},{"lowast",8727},
        {"loz",9674},{"lrm",8206},{"lsaquo",8249},{"lsquo",8216},{"lt",60},
        {"macr",175},{"mdash",8212},{"micro",181},{"middot",183},{"minus",8722},
        {"mu",956},{"nabla",8711},{"nbsp",160},{"ndash",8211},{"ne",8800},
        {"ni",8715},{"not",172},{"notin",8713},{"nsub",8836},{"ntilde",241},
        {"nu",957},{"oacute",243},{"ocirc",244},{"oelig",339},{"ograve",242},
        {"oline",8254},{"omega",969},{"omicron",959},{"oplus",8853},{"or",8744},
        {"ordf",170},{"ordm",186},{"oslash",248},{"otilde",245},{"otimes",8855},
        {"ouml",246},{"para",182},{"part",8706},{"permil",8240},{"perp",8869},
        {"phi",966},{"pi",960},{"piv",982},{"plusmn",177},{"pound",163},
        {"prime",8242},{"prod",8719},{"prop",8733},{"psi",968},{"quot",34},
        {"rArr",8658},{"radic",8730},{"rang",9002},{"raquo",187},{"rarr",8594},
        {"rceil",8969},{"rdquo",8221},{"real",8476},{"reg",174},{"rfloor",8971},
        {"rho",961},{"rlm",8207},{"rsaquo",8250},{"rsquo",8217},{"sbquo",8218},
        {"scaron",353},{"sdot",8901},{"sect",167},{"shy",173},{"sigma",963},
        {"sigmaf",962},{"sim",8764},{"spades",9824},{"sub",8834},{"sube",8838},
        {"sum",8721},{"sup",8835},{"sup1",185},{"sup2",178},{"sup3",179},
        {"supe",8839},{"szlig",223},{"tau",964},{"there4",8756},{"theta",952},
        {"thetasym",977},{"thinsp",8201},{"thorn",254},{"tilde",732},{"times",215},
        {"trade",8482},{"uArr",8657},{"uacute",250},{"uarr",8593},{"ucirc",251},
        {"ugrave",249},{"uml",168},{"upsih",978},{"upsilon",965},{"uuml",252},
        {"weierp",8472},{"xi",958},{"yacute",253},{"yen",165},{"yuml",255},
        {"zeta",950},{"zwj",8205},{"zwnj",8204},
    };
    while(i<len) {
        if(s[i]=='&') {
            size_t end=i+1,k; uint32_t c=0; int known=0; char o[5];
            while(end<len&&end-i<40&&s[end]!=';'&&!ascii_space((unsigned char)s[end])&&s[end]!='&'&&s[end]!='<') end++;
            if(end<len&&s[end]==';') {
                if(s[i+1]=='#') {
                    size_t st=i+2;
                    int base=10;
                    if(st<end&&(s[st]=='x'||s[st]=='X')) {
                        base=16;
                        st++;
                    }
                    if(st<end) {
                        known=1;
                        for(k=st;k<end;k++) {
                            unsigned char z=(unsigned char)s[k];
                            unsigned v;
                            if(z>='0'&&z<='9') v=z-'0';
                            else if(z>='a'&&z<='f') v=z-'a'+10;
                            else if(z>='A'&&z<='F') v=z-'A'+10;
                            else {
                                known=0;
                                break;
                            }
                            if(v>=(unsigned)base||c>0x10ffffu/(unsigned)base) {
                                known=0;
                                break;
                            }
                            c=c*(unsigned)base+v;
                        }
                    }
                    if(known&&(!c||c>0x10ffff||(c>=0xd800&&c<=0xdfff))) c=0xfffd;
                } else {
                    size_t lo=0,hi=sizeof entities/sizeof entities[0],lenname=end-i-1;
                    while(lo<hi) { size_t mid=lo+(hi-lo)/2; const char *name=entities[mid].n; int cmp=strncmp(s+i+1,name,lenname);
                        if(!cmp&&name[lenname]) cmp=-1;
                        if(cmp<0) hi=mid;
                        else if(cmp>0) lo=mid+1;
                        else {
                            c=entities[mid].c;
                            known=1;
                            break;
                        }
                    }
                }
                if(known) {
                    int n=encode(c,o);
                    memcpy(out+j,o,(size_t)n);
                    j+=(size_t)n;
                    i=end+1;
                    continue;
                }
            }
        }
        out[j++]=s[i++];
    }
    out[j]=0; return out;
}

/* Return a borrowed span; presence tests never decode or allocate. */
static const char *attrspan(const Node *n,const char *key,size_t *len) {
    const char *p=n->attrs; size_t keylen;
    if(!p||!*p) return NULL;
    keylen=strlen(key);
    while(*p) {
        const char *a,*v; size_t an,vn; char quote;
        while(ascii_space((unsigned char)*p)||*p=='/') p++;
        if(!*p) break;
        a=p; while(namechar((unsigned char)*p)) p++; an=(size_t)(p-a);
        if(!an) { p++; continue; }
        while(ascii_space((unsigned char)*p)) p++;
        v=p; vn=0;
        if(*p=='=') {
            p++;
            while(ascii_space((unsigned char)*p)) p++;
            quote=(*p=='\''||*p=='"')?*p++:0;
            v=p;
            if(quote) {
                while(*p&&*p!=quote) p++;
            } else while(*p&&!ascii_space((unsigned char)*p)) p++;
            vn=(size_t)(p-v);
            if(quote&&*p) p++;
        }
        if(an==keylen&&!strncasecmp(a,key,an)) { if(len) *len=vn; return v; }
    }
    return NULL;
}
char *attr(const Node *n,const char *key) {
    size_t len;
    const char *p=attrspan(n,key,&len);
    return p?decode(p,len):NULL;
}
int has(const Node *n,const char *key) { return attrspan(n,key,NULL)!=NULL; }

/* Append to the parent using its cached last child in constant time.
 * Stop creating nodes at the document limit; the caller discards a failed
 * tree rather than treating a partial parse as a complete form.
 */
static Node *node(Doc *d,Node *parent,const char *tag) {
    Node *n; size_t len=strlen(tag)+1;
    if(d->count>=NODE_LIMIT) { d->failed=1; return NULL; }
    n=xmalloc(sizeof *n+len); memset(n,0,sizeof *n); memcpy(n->tag,tag,len); d->count++;
    if(parent) { if(parent->last) parent->last->next=n; else parent->child=n; parent->last=n; }
    return n;
}
static void textnode(Doc *d,Node *parent,const char *s,size_t len,int literal) {
    Node *n;
    if(!len) return;
    n=node(d,parent,"#text");
    if(n) n->text=literal?slice(s,len):decode(s,len);
}
/* Raw-text elements need a matching closing name, not merely the next
 * less-than character. The scan is deliberately simpler than HTML5
 * tokenization and recognizes a restricted historical closing spelling.
 */
static const char *endtag(const char *p,const char *tag) {
    size_t n=strlen(tag);
    while((p=strchr(p,'<'))!=NULL) {
        if(p[1]=='/'&&!strncasecmp(p+2,tag,n)) {
            const char *e=p+2+n;
            while(ascii_space((unsigned char)*e)) e++;
            if(*e=='>') return p;
        }
        p++;
    }
    return NULL;
}
/* Historical omitted-end-tag recovery for the current stack top. This
 * is not a complete SGML grammar or modern HTML tree builder.
 */
static int optional_close(const char *incoming,const char *top) {
    if(eq(top,"head")&&!in("title base isindex link meta nextid script style object basefont",incoming)) return 1;
    if(eq(top,"p")&&in("p div h1 h2 h3 h4 h5 h6 ul ol dl menu dir li dt dd td th tr thead tbody tfoot table blockquote pre listing xmp center hr form fieldset address noscript",incoming)) return 1;
    if(eq(incoming,"li")&&eq(top,"li")) return 1;
    if(in("dt dd",incoming)&&in("dt dd",top)) return 1;
    if(in("td th tr thead tbody tfoot",incoming)&&in("td th",top)) return 1;
    if(in("tr thead tbody tfoot",incoming)&&eq(top,"tr")) return 1;
    if(in("colgroup thead tbody tfoot tr",incoming)&&eq(top,"colgroup")) return 1;
    if(in("option optgroup",incoming)&&eq(top,"option")) return 1;
    if(eq(incoming,"optgroup")&&eq(top,"optgroup")) return 1;
    if(in("thead tbody tfoot",incoming)&&in("thead tbody tfoot",top)) return 1;
    return 0;
}
/* Single forward scan with a bounded stack of open elements. Lowercase
 * tag names, retain raw attributes and decode ordinary text once. Quotes
 * protect the greater-than sign while scanning an opening tag. Raw text
 * for scripts/styles is skipped, never executed; XMP/LISTING are literal.
 */
Doc parse(const char *s,int plain) {
    Doc d={0}; Node *stack[DEPTH_LIMIT]; unsigned depth=1; const char *p=s;
    /* A UTF-8 signature at the very start of markup is not document
     * content. Keep it in the fetched source for inspection; skip it
     * only here, and never remove an interior U+FEFF or plain text. */
    if(!plain&&!strncmp(p,"\xef\xbb\xbf",3)) p+=3;
    d.root=node(&d,NULL,"#document"); stack[0]=d.root;
    if(plain) { Node *n=node(&d,d.root,"pre"); if(n) textnode(&d,n,s,strlen(s),1); return d; }
    while(*p&&!d.failed) {
        const char *a,*e,*name; char tag[64],quote=0; size_t len,i; int close=0; Node *n;
        if(*p!='<') {
            e=strchr(p,'<');
            if(!e) e=p+strlen(p);
            textnode(&d,stack[depth-1],p,(size_t)(e-p),0);
            p=e;
            continue;
        }
        if(!strncmp(p,"<!--",4)) {
            e=strstr(p+4,"-->");
            if(!e) {
                d.warnings++;
                break;
            }
            p=e+3;
            continue;
        }
        if(p[1]=='!'||p[1]=='?') {
            e=strchr(p,'>');
            if(!e) {
                d.warnings++;
                break;
            }
            p=e+1;
            continue;
        }
        a=p+1; if(*a=='/') { close=1; a++; }
        if(!((*a>='A'&&*a<='Z')||(*a>='a'&&*a<='z'))) {
            textnode(&d,stack[depth-1],p++,1,1);
            continue;
        }
        name=a; while(namechar((unsigned char)*a)) a++; len=(size_t)(a-name);
        e=a;
        while(*e) {
            if(quote) {
                if(*e==quote) quote=0;
            } else if(*e=='"'||*e=='\'') quote=*e;
            else if(*e=='>') break;
            e++;
        }
        if(!*e) { d.warnings++; textnode(&d,stack[depth-1],p,strlen(p),1); break; }
        if(len>=sizeof tag) { d.warnings++; p=e+1; continue; }
        for(i=0;i<len;i++) tag[i]=(char)tolower((unsigned char)name[i]);
        tag[len]=0;
        /* Find a matching open tag and pop it and its descendants. Unmatched
         * non-void end tags add a diagnostic rather than inventing elements.
         */
        if(close) {
            unsigned k=depth;
            while(k>1&&!eq(stack[k-1]->tag,tag)) k--;
            if(k>1) depth=k-1;
            else if(!in("area base basefont br col hr img input link meta nextid source track wbr spacer frame isindex",tag)) d.warnings++;
            p=e+1;
            continue;
        }
        while(depth>1&&optional_close(tag,stack[depth-1]->tag)) depth--;
        n=node(&d,stack[depth-1],tag); if(!n) break;
        while(a<e&&ascii_space((unsigned char)*a)) a++;
        if(a<e) n->attrs=slice(a,(size_t)(e-a));
        p=e+1;
        /* Skip executable/style contents entirely. TITLE and TEXTAREA are text
         * with entity decoding; XMP and LISTING preserve the original spelling.
         * PLAINTEXT below consumes the rest of the source unconditionally.
         */
        if(in("script style xmp listing textarea title",tag)) {
            const char *r=endtag(p,tag);
            if(!r) { r=p+strlen(p); d.warnings++; }
            if(!in("script style",tag)) textnode(&d,n,p,(size_t)(r-p),in("xmp listing",tag));
            if(*r) { const char *end=strchr(r,'>'); p=end?end+1:r+strlen(r); } else p=r;
            continue;
        }
        if(eq(tag,"plaintext")) { textnode(&d,n,p,strlen(p),1); break; }
        if(in("area base basefont br col embed frame hr img input isindex keygen link meta nextid param source spacer track wbr bgsound",tag)) continue;
        if(depth>=DEPTH_LIMIT) { d.failed=1; break; }
        stack[depth++]=n;
    }
    if(depth>1) d.warnings+=depth-1;
    return d;
}
/* Postorder release: children before parent, siblings in a loop. Parser
 * depth limits bound the recursion for trees produced by parse.
 */
static void freenodes(Node *n) {
    while(n) {
        Node *next=n->next;
        freenodes(n->child);
        free(n->text);
        free(n->attrs);
        free(n);
        n=next;
    }
}
void doc_free(Doc *d) { freenodes(d->root); memset(d,0,sizeof *d); }

/* Historical focus attributes: bounded integer; Alt+ASCII access keys.
 * Multi-byte access keys have no portable encoding in the VT input layer. */
int node_tab(const Node *n) {
    char *s=attr(n,"tabindex"),*end; long z=0;
    if(s&&*s) { errno=0; z=strtol(s,&end,10); if(*end||errno||z < -32768||z>32767) z=0; }
    free(s); return (int)z;
}
int node_access(const Node *n) {
    char *s=attr(n,"accesskey"); int k=0;
    if(s&&s[0]&&!s[1]&&(unsigned char)s[0]>=33&&(unsigned char)s[0]<127&&s[0]!='['&&s[0]!='O') k=(unsigned char)s[0];
    free(s); return k;
}
