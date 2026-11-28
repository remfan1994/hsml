/* HSML SOURCE TOUR: Local form state and serialization. Start at forms_parse, collect_fields,
 * field_file and form_encode/form_multipart. No network calls here;
 * main.c owns review and consent before transmission.
 * See ../AUDIT-TOUR.txt and ../SOURCE-MAP.txt for review routes.
 */
#include "forms.h"
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

static int tag(const Node *n,const char *t) { return eq(n->tag,t); }
static char *value(const Node *n,const char *key,const char *def) {
    char *s=attr(n,key);
    return s?s:dupstr(def);
}
static int excluded(const Node *n) {
    return has(n,"hidden")||tag(n,"script")||tag(n,"style")||tag(n,"object")||tag(n,"embed")||tag(n,"applet")||tag(n,"iframe")||tag(n,"textarea")||tag(n,"xmp")||tag(n,"listing")||tag(n,"plaintext")||tag(n,"title")||tag(n,"canvas");
}
/* A bounded textual representation for captions and default option values. */
/* Collect descendant text into a bounded buffer for defaults and labels.
 * This is independent of line wrapping and terminal display width.
 */
static int copy_text(const Node *n,char *buf,size_t *used) {
    for(;n;n=n->next) {
        if(n->text) {
            size_t z=strlen(n->text);
            if(z>FIELD_LIMIT-*used) return 0;
            memcpy(buf+*used,n->text,z);
            *used+=z;
        }
        else if(!excluded(n)&&!copy_text(n->child,buf,used)) return 0;
    }
    return 1;
}
static char *node_text(Forms *fs,const Node *n,int collapse) {
    char buf[FIELD_LIMIT+1]; size_t len=0,i,j=0; int space=0;
    if(!copy_text(n->child,buf,&len)) { fs->failed=1; return dupstr(""); }
    if(!collapse) {
        size_t start=0;
        if(len&&buf[0]=='\r') start++;
        if(start<len&&buf[start]=='\n') start++;
        return slice(buf+start,len-start);
    }
    for(i=0;i<len;i++) {
        if(ascii_space((unsigned char)buf[i])) {
            if(j) space=1;
        } else {
            if(space) buf[j++]=' ';
            space=0;
            buf[j++]=buf[i];
        }
    }
    return slice(buf,j);
}
const char *field_type(FieldType t) {
    static const char *names[]={"text","password","textarea","checkbox","radio","select","hidden","submit","reset","button","file","image","isindex"};
    return names[t];
}
static FieldType input_type(const Node *n) {
    char *s=attr(n,"type"); FieldType t=F_TEXT;
    if(tag(n,"button")) t=eq(s,"reset")?F_RESET:eq(s,"button")?F_BUTTON:F_SUBMIT;
    else {
        FieldType i;
        for(i=F_TEXT;i<=F_IMAGE;i++) if(i!=F_AREA&&i!=F_SELECT&&eq(s,field_type(i))) {
            t=i;
            break;
        }
    }
    free(s); return t;
}
/* Flatten OPTION and OPTGROUP into a document-order list, preserving
 * labels, submitted values and inherited disabled state.
 */
static void choices(Forms *fs,Field *c,const Node *n,int disabled,const char *group) {
    for(;n&&!fs->failed;n=n->next) {
        if(has(n,"hidden")) continue;
        if(tag(n,"optgroup")) { char *label=value(n,"label","");
            if(strlen(label)>FIELD_LIMIT) fs->failed=1;
            else choices(fs,c,n->child,disabled||has(n,"disabled"),label);
            free(label);
        }
        else if(tag(n,"option")) {
            Choice *o; char *caption;
            if(fs->noptions==OPTION_LIMIT) { fs->failed=1; break; }
            fs->noptions++;
            c->choices=xrealloc(c->choices,(c->nc+1)*sizeof *c->choices);
            o=&c->choices[c->nc++];
            memset(o,0,sizeof *o);
            caption=node_text(fs,n,1);
            o->value=value(n,"value",caption);
            o->label=value(n,"label",caption);
            free(caption);
            o->group=dupstr(group);
            o->initial=has(n,"selected");
            o->disabled=disabled||has(n,"disabled");
            if(strlen(o->value)>FIELD_LIMIT||strlen(o->label)>FIELD_LIMIT) fs->failed=1;
        }
    }
}
static int dimension(const Node *n,const char *key,int def,int max) {
    char *s=attr(n,key),*end; long z=def;
    if(s&&*s) { errno=0; z=strtol(s,&end,10); if(*end||errno||z<=0) z=def; }
    free(s); return z>max?max:(int)z;
}
/* Construct a control from its historical attributes. Keep initial state
 * for Reset, resolve a single selected option, and normalize competing
 * initial radio selections within the same named group.
 */
static void add_field(Forms *fs,Form *f,const Node *n,int disabled,int isindex) {
    Field *c; char *max; size_t i; int last=-1;
    if(fs->nfields==CONTROL_LIMIT) { fs->failed=1; return; }
    fs->nfields++;
    f->fields=xrealloc(f->fields,(f->nf+1)*sizeof *f->fields);
    c=&f->fields[f->nf++];
    memset(c,0,sizeof *c);
    c->type=isindex?F_INDEX:tag(n,"textarea")?F_AREA:tag(n,"select")?F_SELECT:input_type(n);
    c->node=n; c->id=value(n,"id",""); c->access=node_access(n);
    c->width=c->type==F_SELECT?20:dimension(n,c->type==F_AREA?"cols":"size",20,240);
    c->rows=dimension(n,c->type==F_AREA?"rows":"size",c->type==F_AREA?2:c->type==F_SELECT&&has(n,"multiple")?4:1,40);
    c->name=value(n,"name",""); c->disabled=disabled||has(n,"disabled");
    c->readonly=(c->type==F_TEXT||c->type==F_PASSWORD||c->type==F_AREA)&&has(n,"readonly");
    c->multiple=c->type==F_SELECT&&has(n,"multiple"); c->maxlen=FIELD_LIMIT;
    max=attr(n,"maxlength");
    if(max&&(c->type==F_TEXT||c->type==F_PASSWORD)) {
        char *end;
        unsigned long z;
        errno=0;
        z=strtoul(max,&end,10);
        if(*max>='0'&&*max<='9'&&!*end&&!errno&&z<FIELD_LIMIT) c->maxlen=(size_t)z;
    }
    free(max);
    if(c->type==F_AREA) c->initial=node_text(fs,n,0);
    else if(c->type==F_SELECT||c->type==F_INDEX||c->type==F_FILE) c->initial=dupstr("");
    else c->initial=value(n,"value",(c->type==F_CHECK||c->type==F_RADIO)?"on":tag(n,"input")&&c->type==F_SUBMIT?"Submit":tag(n,"input")&&c->type==F_RESET?"Reset":"");
    c->value=dupstr(c->initial);
    c->label=isindex?value(n,"prompt","Search"):tag(n,"button")?node_text(fs,n,1):value(n,"title",*c->name?c->name:field_type(c->type));
    c->initial_on=c->on=(c->type==F_CHECK||c->type==F_RADIO)&&has(n,"checked");
    if(c->type==F_RADIO&&c->on&&*c->name) for(i=0;i+1<f->nf;i++) if(f->fields[i].type==F_RADIO&&!strcmp(f->fields[i].name,c->name)) f->fields[i].initial_on=f->fields[i].on=0;
    if(c->type==F_SELECT) {
        choices(fs,c,n->child,0,"");
        if(!c->multiple) {
            for(i=0;i<c->nc;i++) if(c->choices[i].initial) last=(int)i;
            if(last<0) for(i=0;i<c->nc;i++) if(!c->choices[i].disabled) {
                last=(int)i;
                break;
            }
            for(i=0;i<c->nc;i++) c->choices[i].initial=(int)i==last;
        }
        for(i=0;i<c->nc;i++) c->choices[i].on=c->choices[i].initial;
    }
    if(strlen(c->id)>FIELD_LIMIT||strlen(c->name)>FIELD_LIMIT||strlen(c->label)>FIELD_LIMIT||strlen(c->initial)>FIELD_LIMIT) fs->failed=1;
}
/* Walk one form subtree, excluding inactive content and propagating
 * fieldset disabled state. Reject nested forms rather than guessing
 * which destination owns a control.
 */
static void walk_fields(Forms *fs,Form *f,const Node *n,int disabled) {
    for(;n&&!fs->failed;n=n->next) {
        if(tag(n,"form")) { fs->failed=1; break; } /* No ambiguous nesting. */
        if(has(n,"hidden")) continue;
        if(tag(n,"input")||tag(n,"textarea")||tag(n,"select")||tag(n,"button")) add_field(fs,f,n,disabled,0);
        else if(!excluded(n)) walk_fields(fs,f,n->child,disabled||(tag(n,"fieldset")&&has(n,"disabled")));
    }
}
/* Discover forms and the first BASE href in the head. A historical
 * ISINDEX is represented internally as its own one-field GET form.
 */
static void walk_forms(Forms *fs,const Node *n,int head) {
    for(;n&&!fs->failed;n=n->next) {
        if(has(n,"hidden")) continue;
        if(head&&tag(n,"base")&&!fs->base) fs->base=attr(n,"href");
        if((!head&&tag(n,"form"))||tag(n,"isindex")) {
            Form *f;
            if(fs->n==FORM_LIMIT) { fs->failed=1; break; }
            fs->v=xrealloc(fs->v,(fs->n+1)*sizeof *fs->v);
            f=&fs->v[fs->n++];
            memset(f,0,sizeof *f);
            f->index=tag(n,"isindex");
            f->name=value(n,"name",f->index?"ISINDEX":"");
            f->action=value(n,"action","");
            f->method=value(n,"method","get");
            f->enctype=value(n,"enctype","application/x-www-form-urlencoded");
            f->target=value(n,"target","");
            f->charset=value(n,"accept-charset","");
            if(f->index) add_field(fs,f,n,0,1); else walk_fields(fs,f,n->child,0);
        } else if(!excluded(n)) walk_forms(fs,n->child,head||tag(n,"head"));
    }
}
/* Node identity is stable for the lifetime of the Doc. Bounded linear
 * lookup avoids a second index and is independent of display order.
 */
const Field *forms_field(const Forms *fs,const Node *node,size_t *form,size_t *field) {
    size_t i,j;
    if(!fs||fs->failed) return NULL;
    for(i=0;i<fs->n;i++) for(j=0;j<fs->v[i].nf;j++) if(fs->v[i].fields[j].node==node) {
        if(form) *form=i;
        if(field) *field=j;
        return &fs->v[i].fields[j];
    }
    return NULL;
}
/* A label may precede its control, follow it, or enclose it. Resolve after
 * building the bounded form model; identifiers are case-sensitive. */
static const Node *label_control(const Node *n) {
    for(;n;n=n->next) {
        const Node *found;
        if(has(n,"hidden")||(excluded(n)&&!tag(n,"textarea"))) continue;
        if(tag(n,"input")||tag(n,"textarea")||tag(n,"button")||tag(n,"select")) return n;
        if((found=label_control(n->child))!=NULL) return found;
    }
    return NULL;
}
static void associate_labels(Forms *fs,const Node *n) {
    for(;n&&!fs->failed;n=n->next) {
        if(excluded(n)) continue;
        if(tag(n,"label")) {
            char *id=attr(n,"for");
            const Node *inside=id?NULL:label_control(n->child);
            size_t i,j;
            Field *found=NULL;
            for(i=0;i<fs->n&&!found;i++) for(j=0;j<fs->v[i].nf;j++) {
                Field *c=&fs->v[i].fields[j];
                if(c->type!=F_HIDDEN&&((id&&*id&&!strcmp(c->id,id))||(!id&&c->node==inside))) {
                    found=c;
                    break;
                }
            }
            if(found) {
                char *caption=node_text(fs,n,1);
                if(!found->access) found->access=node_access(n);
                if(*caption) {
                    free(found->label);
                    found->label=caption;
                } else free(caption);
            }
            free(id);
        } else associate_labels(fs,n->child);
    }
}
Forms forms_parse(const Doc *doc) {
    Forms fs={0};
    if(!doc->failed) {
        walk_forms(&fs,doc->root,0);
        associate_labels(&fs,doc->root);
    }
    return fs;
}
/* Release every owned allocation, including binary file snapshots.
 * Node pointers are borrowed and are not freed here. Wipe owned form
 * values and file snapshots; other copies are outside this guarantee.
 */
void forms_free(Forms *fs) {
    size_t i,j,k;
    for(i=0;i<fs->n;i++) { Form *f=&fs->v[i];
        for(j=0;j<f->nf;j++) {
            Field *c=&f->fields[j];
            if(c->file_data) {
                wipe_bytes(c->file_data,c->file_len);
                free(c->file_data);
            }
            free(c->name);
            free(c->id);
            wipe_string(c->initial);
            wipe_string(c->value);
            free(c->label);
            for(k=0;k<c->nc;k++) {
                free(c->choices[k].value);
                free(c->choices[k].label);
                free(c->choices[k].group);
            }
            free(c->choices);
        }
        free(f->fields);
        free(f->name);
        free(f->action);
        free(f->method);
        free(f->enctype);
        free(f->target);
        free(f->charset);
    }
    free(fs->v); free(fs->base); memset(fs,0,sizeof *fs);
}
/* Reset releases selected files and restores the markup defaults.
 * It does not send anything, reload the document or recreate controls.
 */
void form_reset(Form *f) {
    size_t i,j;
    for(i=0;i<f->nf;i++) {
        Field *c=&f->fields[i];
        if(c->file_data) {
            wipe_bytes(c->file_data,c->file_len);
            free(c->file_data);
        }
        c->file_data=NULL;
        c->file_len=0;
        wipe_string(c->value);
        c->value=dupstr(c->initial);
        c->on=c->initial_on;
        for(j=0;j<c->nc;j++) c->choices[j].on=c->choices[j].initial;
    }
}
/* Checkboxes are independent; named radio buttons share state only
 * within their owning form.
 */
void form_toggle(Form *f,size_t i) {
    Field *c;
    size_t j;
    if(i>=f->nf) return;
    c=&f->fields[i];
    if(c->disabled) return;
    if(c->type==F_CHECK) c->on=!c->on;
    else if(c->type==F_RADIO) {
        if(*c->name) for(j=0;j<f->nf;j++) if(f->fields[j].type==F_RADIO&&!strcmp(c->name,f->fields[j].name)) f->fields[j].on=0;
        c->on=1;
    }
}
/* rune() replaces malformed bytes and forbidden terminal controls. Refuse
 * those rather than transmitting text the reader could not review accurately. */
static int valid_text(const char *s,size_t *count,int multiline) {
    size_t n=0;
    while(*s) { const char *start=s; char bytes[5]; uint32_t c=rune(&s); int z=encode(c,bytes);
        if((size_t)z!=(size_t)(s-start)||memcmp(bytes,start,(size_t)z)||(!multiline&&(c=='\n'||c=='\r'))) return 0;
        n++;
    }
    if(count) *count=n;
    return 1;
}
/* Validate before replacing the old value. Byte limit and scalar-count
 * maxlength are separate checks; rejected edits leave the value intact.
 */
int field_set(Field *c,const char *v) {
    size_t count=0;
    if(c->disabled||c->readonly||strlen(v)>FIELD_LIMIT) return 0;
    if(c->type!=F_TEXT&&c->type!=F_AREA&&c->type!=F_PASSWORD&&c->type!=F_INDEX) return 0;
    if(!valid_text(v,&count,c->type==F_AREA)||count>c->maxlen) return 0;
    { char *next=dupstr(v); wipe_string(c->value); c->value=next; } return 1;
}
/* MIME header parameters must not inject headers or ambiguous quoting.
 * UTF-8 is accepted, but control characters, quote and backslash are not. */
static int mime_parameter(const char *s) {
    const unsigned char *p=(const unsigned char *)s;
    if(!valid_text(s,NULL,0)) return 0;
    for(;*p;p++) if(*p<32||*p==127||*p=='"'||*p=='\\') return 0;
    return 1;
}
/* Only called after a reader enters a path. Never open a path taken from
 * source markup. Snapshot exactly the bytes that will later be reviewed
 * and transmitted; retain the basename, not the local directory path. */
int field_file(Forms *fs,Field *c,const char *path,char *err,size_t n) {
    struct stat st;
    char *data=NULL;
    const char *name;
    size_t used=0,total=0,len,i,j;
    int fd=-1;
    ssize_t z;
    const char *problem="File selection failed; previous selection retained";
    if(c->type!=F_FILE||c->disabled) goto fail;
    if(!*path) {
        if(c->file_data) {
            wipe_bytes(c->file_data,c->file_len);
            free(c->file_data);
        }
        c->file_data=NULL;
        c->file_len=0;
        wipe_string(c->value);
        c->value=dupstr("");
        return 1;
    }
    name=strrchr(path,'/'); name=name?name+1:path;
    if(!*name||strlen(name)>FIELD_LIMIT||!mime_parameter(name)) {
        problem="Unsupported filename (empty, invalid UTF-8, quote, backslash or controls)";
        goto fail;
    }
    for(i=0;i<fs->n;i++) for(j=0;j<fs->v[i].nf;j++) if(&fs->v[i].fields[j]!=c) total+=fs->v[i].fields[j].file_len;
    fd=open(path,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
    if(fd<0||fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_size<0) {
        problem="Select a readable regular file (not a symlink, device or FIFO)";
        goto fail;
    }
    if((uintmax_t)st.st_size>MULTIPART_LIMIT-total) {
        problem="Selected files exceed the 1 MiB per-document limit";
        goto fail;
    }
    len=(size_t)st.st_size; data=xmalloc(len+1);
    while(used<len+1) {
        z=read(fd,data+used,len+1-used);
        if(z<0) goto fail;
        if(!z) break;
        used+=(size_t)z;
    }
    if(used!=len) { problem="File size changed during selection; select it again"; goto fail; }
    if(close(fd)<0) { fd=-1; goto fail; }
    if(c->file_data) {
        wipe_bytes(c->file_data,c->file_len);
        free(c->file_data);
    }
    wipe_string(c->value);
    c->file_data=data;
    c->file_len=len;
    c->value=dupstr(name);
    return 1;
fail:
    if(fd>=0) close(fd);
    if(data) { wipe_bytes(data,used); free(data); } snprintf(err,n,"%s",problem); return 0;
}
/* Encode in document order; no sorting or map that could lose repeated names.
 * Normalize line endings to CR LF before percent-encoding. */
typedef struct { char *p; size_t n; int failed,invalid; } Encoder;
static void byte(Encoder *e,unsigned char c) {
    if(e->n==SUBMISSION_LIMIT) e->failed=1;
    else e->p[e->n++]=(char)c;
}
static void escaped(Encoder *e,unsigned char c) {
    static const char hex[]="0123456789ABCDEF";
    if((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='*') byte(e,c);
    else if(c==' ') byte(e,'+');
    else {
        byte(e,'%');
        byte(e,(unsigned char)hex[c>>4]);
        byte(e,(unsigned char)hex[c&15]);
    }
}
static void encstr(Encoder *e,const char *p) {
    if(!valid_text(p,NULL,1)) {
        e->failed=e->invalid=1;
        return;
    } while(*p&&!e->failed) {
        unsigned char c=(unsigned char)*p++;
        if(c=='\r'||c=='\n') {
            if(c=='\r'&&*p=='\n') p++;
            escaped(e,'\r');
            escaped(e,'\n');
        } else escaped(e,c);
    }
}
/* Append one name/value occurrence in order. Never merge repeated
 * names. The separator is added only after a preceding pair.
 */
static void pair(Encoder *e,const char *name,const char *v) {
    if(e->n) byte(e,'&');
    encstr(e,name);
    byte(e,'=');
    encstr(e,v);
}
/* Common successful-control traversal. A POST encoding must not invent,
 * reorder or drop a control merely because it uses a different wire format. */
typedef const char *(*Emit)(void *,const Field *,const char *);
static const char *collect_fields(const Form *f,size_t submit,Emit emit,void *ctx) {
    size_t i,j; const char *problem;
    if(submit==(size_t)-1) {
        size_t fields=0;
        for(i=0;i<f->nf;i++) { const Field *c=&f->fields[i]; if(c->disabled) continue;
            if(c->type==F_SUBMIT) return "Choose an enabled submit control";
            if(c->type==F_TEXT) fields++;
            else if(c->type!=F_HIDDEN&&c->type!=F_RESET&&c->type!=F_BUTTON) return "Use an explicit submit control for this form";
        }
        if(fields!=1) return "Implicit submission requires one text field";
    } else if(submit>=f->nf||f->fields[submit].type!=F_SUBMIT||f->fields[submit].disabled) return "Choose an enabled submit control";
    for(i=0;i<f->nf;i++) { const Field *c=&f->fields[i];
        if(c->disabled||!*c->name||c->type==F_RESET||c->type==F_BUTTON||c->type==F_IMAGE||(c->type==F_SUBMIT&&i!=submit)||((c->type==F_CHECK||c->type==F_RADIO)&&!c->on)) continue;
        if(c->type==F_PASSWORD&&!eq(f->method,"post")) return "Password fields cannot be sent by GET";
        if(c->type==F_SELECT) {
            for(j=0;j<c->nc;j++) if(c->choices[j].on&&!c->choices[j].disabled) {
                problem=emit(ctx,c,c->choices[j].value);
                if(problem) return problem;
            }
        }
        else { problem=emit(ctx,c,c->value); if(problem) return problem; }
    }
    return NULL;
}
typedef struct { Encoder *e; int review; } Encoded;
static const char *encoding_problem(const Encoder *e) {
    return e->invalid?"Form contains invalid UTF-8 or control bytes; nothing sent":e->failed?"Encoded submission exceeds 64 KiB":NULL;
}
static const char *emit_encoded(void *ctx,const Field *c,const char *v) {
    Encoded *x=ctx;
    if(c->type==F_FILE) return "File submission requires POST with multipart/form-data; nothing sent";
    pair(x->e,c->name,x->review&&c->type==F_PASSWORD?"********":v);
    return encoding_problem(x->e);
}
/* Use the same eligibility rules for the payload and redacted review.
 * ISINDEX is the historical exception: encode the search string without
 * a name/value pair. The caller owns the returned string.
 */
int form_encode(const Form *f,size_t submit,int review,char **out,char *err,size_t n) {
    Encoder e={0}; Encoded x={&e,review}; const char *problem=NULL;
    *out=NULL; e.p=xmalloc(SUBMISSION_LIMIT+1);
    if(f->index) { encstr(&e,f->fields[0].value); problem=encoding_problem(&e); }
    else problem=collect_fields(f,submit,emit_encoded,&x);
    if(problem) { wipe_bytes(e.p,e.n); free(e.p); snprintf(err,n,"%s",problem); return 0; }
    e.p[e.n]=0; *out=e.p; return 1;
}
/* Binary-safe multipart encoder. Random delimiter is checked against each
 * actual part, so even adversarial file contents cannot forge another part. */
typedef struct { char *data; size_t len; int full; char boundary[38]; Encoder review; } Multipart;
static void mp_append(Multipart *m,const void *p,size_t len) {
    if(len>MULTIPART_LIMIT-m->len) { m->full=1; return; }
    if(len) memcpy(m->data+m->len,p,len);
    m->len+=len;
}
static void mp_text(Multipart *m,const char *s) { mp_append(m,s,strlen(s)); }
/* Generate a fresh 128-bit random suffix for a restricted ASCII MIME
 * boundary. No weak or predictable fallback if randomness fails.
 */
static int boundary_make(char out[38]) {
    static const char hex[]="0123456789abcdef";
    unsigned char buf[16];
    size_t at=0,i;
    int fd=open("/dev/urandom",O_RDONLY|O_CLOEXEC);
    if(fd<0) return 0;
    while(at<sizeof buf) {
        ssize_t z=read(fd,buf+at,sizeof buf-at);
        if(z<=0) {
            close(fd);
            return 0;
        }
        at+=(size_t)z;
    }
    if(close(fd)<0) return 0;
    memcpy(out,"hsml-",5);
    for(i=0;i<sizeof buf;i++) {
        out[5+i*2]=hex[buf[i]>>4];
        out[6+i*2]=hex[buf[i]&15];
    }
    out[37]=0;
    return 1;
}
static int has_boundary(const char *p,size_t n,const char *boundary) {
    size_t b=strlen(boundary),i;
    if(n<b) return 0;
    for(i=0;i<=n-b;i++) if(p[i]=='h'&&!memcmp(p+i,boundary,b)) return 1;
    return 0;
}
/* Emit each successful control as one MIME part. File bytes are binary,
 * text line endings become CRLF, and filenames are display basenames.
 * The separate review lists size/name, never raw binary or passwords.
 */
static const char *emit_multipart(void *ctx,const Field *c,const char *v) {
    Multipart *m=ctx; size_t before; const char *problem,*original=v;
    if(!mime_parameter(c->name)) return "Unsupported multipart field name (quote, backslash, control or invalid UTF-8)";
    mp_text(m,"--");
    mp_text(m,m->boundary);
    mp_text(m,"\r\nContent-Disposition: form-data; name=\"");
    mp_text(m,c->name);
    mp_text(m,"\"");
    if(c->type==F_FILE) {
        char amount[64]; size_t z=strlen(v); char *label;
        if(!mime_parameter(v)) return "Unsupported multipart filename";
        mp_text(m,"; filename=\"");
        mp_text(m,v);
        mp_text(m,"\"\r\nContent-Type: application/octet-stream\r\n\r\n");
        if(c->file_len&&!c->file_data) return "Invalid selected file state";
        if(c->file_data&&has_boundary(c->file_data,c->file_len,m->boundary)) return "Multipart boundary collision; submit again";
        mp_append(m,c->file_data,c->file_len);
        snprintf(amount,sizeof amount," (%zu bytes)]",c->file_len);
        label=xmalloc(z+strlen(amount)+8);
        strcpy(label,"[file: ");
        strcat(label,v);
        strcat(label,amount);
        pair(&m->review,c->name,label); free(label);
    } else {
        if(!valid_text(v,NULL,1)) return "Form contains invalid UTF-8 or control bytes; nothing sent";
        mp_text(m,"\r\n\r\n"); before=m->len;
        while(*v&&!m->full) {
            const char *start=v;
            if(*v=='\r'||*v=='\n') {
                if(*v=='\r'&&v[1]=='\n') v++;
                mp_text(m,"\r\n");
                v++;
            } else {
                while(*v&&*v!='\r'&&*v!='\n') v++;
                mp_append(m,start,(size_t)(v-start));
            }
        }
        if(has_boundary(m->data+before,m->len-before,m->boundary)) return "Multipart boundary collision; submit again";
        pair(&m->review,c->name,c->type==F_PASSWORD?"********":original);
    }
    mp_text(m,"\r\n");
    if(m->full) return "Multipart submission exceeds 1 MiB; nothing sent";
    problem=encoding_problem(&m->review);
    return problem?"Multipart review exceeds 64 KiB or contains invalid data; nothing sent":NULL;
}
/* Build one bounded immutable body and one bounded text review before
 * asking the reader to send. On any failure release both allocations;
 * no partial body is returned to the network layer.
 */
int form_multipart(const Form *f,size_t submit,char **data,size_t *length,char type[MULTIPART_TYPE_CAP],char **preview,char *err,size_t n) {
    Multipart m={0}; const char *problem;
    *data=NULL; *length=0; *preview=NULL;
    if(f->index||!eq(f->method,"post")) {
        snprintf(err,n,"Multipart requires POST");
        return 0;
    }
    if(!boundary_make(m.boundary)) {
        snprintf(err,n,"Cannot obtain multipart boundary randomness");
        return 0;
    }
    m.data=xmalloc(MULTIPART_LIMIT+1); m.review.p=xmalloc(SUBMISSION_LIMIT+1);
    problem=collect_fields(f,submit,emit_multipart,&m);
    if(!problem) {
        mp_text(&m,"--");
        mp_text(&m,m.boundary);
        mp_text(&m,"--\r\n");
        if(m.full) problem="Multipart submission exceeds 1 MiB; nothing sent";
    }
    if(problem) {
        wipe_bytes(m.data,m.len);
        wipe_bytes(m.review.p,m.review.n);
        free(m.data);
        free(m.review.p);
        snprintf(err,n,"%s",problem);
        return 0;
    }
    m.data[m.len]=0; m.review.p[m.review.n]=0;
    snprintf(type,MULTIPART_TYPE_CAP,"multipart/form-data; boundary=%s",m.boundary);
    *data=m.data; *length=m.len; *preview=m.review.p; return 1;
}
