/* HSML SOURCE TOUR: Private configuration I/O. Start at prefs_reload and prefs_save.
 * This module stores data only; main.c dispatch interprets commands
 * after deliberate user input. Locks cover cooperating writers.
 * See ../AUDIT-TOUR.txt and ../SOURCE-MAP.txt for review routes.
 */
#include "control.h"
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/file.h>

/* Plain data, never evaluated on load. Only the interactive dispatcher may
 * invoke a saved command. The private directory and no-follow checks keep
 * other users' files and symbolic links out of the configuration path. */
static int fail(char *err,size_t n,const char *s) { snprintf(err,n,"%s",s); return 0; }
static int private_dir(const struct stat *st) {
    return S_ISDIR(st->st_mode)&&st->st_uid==geteuid()&&!(st->st_mode&077);
}
static int private_file(const struct stat *st) {
    return S_ISREG(st->st_mode)&&st->st_uid==geteuid()&&st->st_nlink==1&&!(st->st_mode&077)&&st->st_size>=0&&st->st_size<=2*1024*1024;
}
/* Compare file identity, size and high-resolution modification/change
 * times to detect external edits. Cooperating writers also hold a lock;
 * external editors that ignore the lock can still race a replacement.
 */
static int same_file(const struct stat *a,const struct stat *b) {
    return a->st_dev==b->st_dev&&a->st_ino==b->st_ino&&
           a->st_size==b->st_size&&
           a->st_mtim.tv_sec==b->st_mtim.tv_sec&&a->st_mtim.tv_nsec==b->st_mtim.tv_nsec&&
           a->st_ctim.tv_sec==b->st_ctim.tv_sec&&a->st_ctim.tv_nsec==b->st_ctim.tv_nsec;
}
static char *join(const char *a,const char *b) {
    size_t n=strlen(a)+strlen(b)+2;
    char *s=xmalloc(n);
    snprintf(s,n,"%s/%s",a,b);
    return s;
}
static void entries_free(Entry *e,size_t *count) {
    while(*count) {
        --*count;
        free(e[*count].name);
        free(e[*count].command);
    }
}
void prefs_free(Prefs *p) {
    entries_free(p->binds,&p->nb);
    entries_free(p->defs,&p->nd);
    free(p->dir);
    free(p->path);
    memset(p,0,sizeof *p);
}
const char *entry_get(const Entry *e,size_t count,const char *name) {
    size_t i;
    for(i=0;i<count;i++) if(!strcmp(e[i].name,name)) return e[i].command;
    return NULL;
}
static int valid_command(const char *s) {
    const unsigned char *p=(const unsigned char *)s;
    if(!*p||strlen(s)>=COMMAND_LIMIT) return 0;
    for(;*p;p++) if(*p<32||*p==127) return 0;
    return 1;
}
static int add_loaded(Prefs *p,int binding,const char *name,const char *cmd) {
    Entry *e=binding?p->binds:p->defs;
    size_t *count=binding?&p->nb:&p->nd;
    char key[32];
    const char *normalized=name;
    if(binding) {
        int k=keycode(name);
        if(k<0||!(normalized=keyname(k,key,sizeof key))) return 0;
    }
    else if(!valid_definition(name)) return 0;
    if(*count>=USER_LIMIT||entry_get(e,*count,normalized)||!valid_command(cmd)) return 0;
    e[(*count)++]=(Entry){dupstr(normalized),dupstr(cmd)}; return 1;
}
/* Load into temporary state, verify the complete file, then replace the
 * live entries. Malformed or externally changed data never becomes a
 * partially loaded command set. Nothing is dispatched during reload.
 */
int prefs_reload(Prefs *p,char *err,size_t n) {
    Prefs tmp={0};
    struct stat st,end,ds;
    int dfd=-1,fd=-1,ok=0,eof=0;
    FILE *f=NULL;
    char buf[COMMAND_LIMIT+80];
    size_t total=0;
    if(p->disabled) return fail(err,n,"configuration disabled for this session");
    if(!p->dir) return fail(err,n,"HOME or absolute XDG_CONFIG_HOME is required for saved settings");
    dfd=open(p->dir,O_RDONLY|O_DIRECTORY|O_NOFOLLOW);
    if(dfd<0) {
        if(errno==ENOENT) {
            ok=1;
            goto done;
        }
        return fail(err,n,"cannot open private configuration directory");
    }
    if(fstat(dfd,&ds)<0||!private_dir(&ds)) {
        fail(err,n,"configuration directory must be user-owned and private (0700)");
        goto done;
    }
    fd=openat(dfd,"config",O_RDONLY|O_NOFOLLOW|O_NONBLOCK);
    if(fd<0) {
        if(errno==ENOENT) {
            ok=1;
            goto done;
        }
        fail(err,n,"cannot open configuration file");
        goto done;
    }
    if(fstat(fd,&st)<0||!private_file(&st)) {
        fail(err,n,"configuration must be a user-owned regular private file (0600), <=2 MiB");
        goto done;
    }
    f=fdopen(fd,"r"); if(!f) { fail(err,n,"cannot read configuration"); goto done; } fd=-1;
    /* Use an explicit byte count so embedded NUL and truncated lines cannot
     * turn an invalid entry into a different, valid command. */
    while(!eof) {
        size_t len=0; int c; char *name,*cmd; int binding;
        while((c=fgetc(f))!=EOF&&c!='\n') {
            if(++total>2u*1024u*1024u||!c||len>=sizeof buf-1) {
                fail(err,n,"invalid or overlong configuration line");
                goto done;
            }
            buf[len++]=(char)c;
        }
        if(c=='\n'&&++total>2u*1024u*1024u) {
            fail(err,n,"configuration exceeds size limit");
            goto done;
        }
        if(c==EOF) {
            if(ferror(f)) { fail(err,n,"configuration read failed"); goto done; }
            eof=1; if(!len) break;
        }
        buf[len]=0;
        if(!len||buf[0]=='#') continue;
        if(!strcmp(buf,"menu 0")) { tmp.menu=0; continue; }
        if(!strcmp(buf,"menu 1")) { tmp.menu=1; continue; }
        if(!strcmp(buf,"signals 0")) { tmp.signals=0; continue; }
        if(!strcmp(buf,"signals 1")) { tmp.signals=1; continue; }
        binding=!strncmp(buf,"bind ",5);
        if(binding) name=buf+5;
        else if(!strncmp(buf,"define ",7)) name=buf+7;
        else {
            fail(err,n,"unknown configuration entry");
            goto done;
        }
        cmd=strchr(name,' ');
        if(!cmd) {
            fail(err,n,"missing configuration command");
            goto done;
        }
        *cmd++=0;
        if(!add_loaded(&tmp,binding,name,cmd)) {
            fail(err,n,"invalid, duplicate or excessive configuration entry");
            goto done;
        }
    }
    if(ferror(f)||fstat(fileno(f),&end)<0||!same_file(&st,&end)) {
        fail(err,n,"configuration changed or could not be read");
        goto done;
    }
    tmp.exists=1; tmp.stamp=st; ok=1;
 done:
    if(f) fclose(f);
    if(fd>=0) close(fd);
    if(dfd>=0) close(dfd);
    if(ok) {
        entries_free(p->binds,&p->nb); entries_free(p->defs,&p->nd);
        memcpy(p->binds,tmp.binds,sizeof p->binds); memcpy(p->defs,tmp.defs,sizeof p->defs);
        p->nb=tmp.nb;
        p->nd=tmp.nd;
        p->menu=tmp.menu;
        p->signals=tmp.signals;
        p->exists=tmp.exists;
        p->stamp=tmp.stamp;
        p->valid=1;
    } else { entries_free(tmp.binds,&tmp.nb); entries_free(tmp.defs,&tmp.nd); }
    return ok;
}
int prefs_init(Prefs *p,int disabled,char *err,size_t n) {
    const char *root=getenv("XDG_CONFIG_HOME"),*home=getenv("HOME"); char *base=NULL;
    memset(p,0,sizeof *p); p->disabled=disabled;
    if(disabled) { p->valid=1; return 1; }
    if(root&&*root=='/') base=dupstr(root);
    else if(home&&*home=='/') base=join(home,".config");
    if(base) { p->dir=join(base,"hsml-browser"); p->path=join(p->dir,"config"); free(base); }
    return prefs_reload(p,err,n);
}
static int current_matches(int dfd,const Prefs *p) {
    struct stat st;
    if(fstatat(dfd,"config",&st,AT_SYMLINK_NOFOLLOW)<0) return errno==ENOENT&&!p->exists;
    return p->exists&&private_file(&st)&&same_file(&st,&p->stamp);
}
/* Write a private temporary file and sync its contents before replacing
 * the old config with renameat. Recheck the old file before replacement.
 * Lock the opened directory across the check/rename sequence so cooperating
 * instances cannot both replace the same version. Temporary files are created
 * relative to that directory descriptor. Directory fsync is best-effort.
 */
int prefs_save(Prefs *p,char *err,size_t n) {
    char *parent=NULL,*slash,temp[80];
    struct stat ds,st;
    int fd=-1,dfd=-1,ok=0,created=0;
    FILE *f=NULL;
    size_t i;
    if(p->disabled) return 1;
    if(!p->valid||!p->dir) return fail(err,n,"saved configuration unavailable; use functions reload after fixing it");
    parent=dupstr(p->dir);
    slash=strrchr(parent,'/');
    if(slash&&slash!=parent) {
        *slash=0;
        if(mkdir(parent,0700)<0&&errno!=EEXIST) {
            fail(err,n,"cannot create configuration parent directory");
            goto done;
        }
    }
    if(mkdir(p->dir,0700)<0&&errno!=EEXIST) {
        fail(err,n,"cannot create configuration directory");
        goto done;
    }
    dfd=open(p->dir,O_RDONLY|O_DIRECTORY|O_NOFOLLOW);
    if(dfd<0||fstat(dfd,&ds)<0||!private_dir(&ds)) {
        fail(err,n,"configuration directory must be user-owned and private (0700)");
        goto done;
    }
    /* Nonblocking lock keeps the UI responsive. The second writer must
     * reload the changed snapshot, not overwrite it. External programs
     * that ignore this lock are still outside the guarantee. */
    if(flock(dfd,LOCK_EX|LOCK_NB)<0) {
        fail(err,n,"configuration busy or lock unavailable; try again");
        goto done;
    }
    if(!current_matches(dfd,p)) {
        fail(err,n,"configuration changed externally; use functions reload");
        goto done;
    }
    for(i=0;i<100;i++) {
        snprintf(temp,sizeof temp,".config.%ld.%zu",(long)getpid(),i);
        fd=openat(dfd,temp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
        if(fd>=0) { created=1; break; }
        if(errno!=EEXIST) break;
    }
    if(fd<0||fchmod(fd,0600)<0) {
        fail(err,n,"cannot create private temporary configuration");
        goto done;
    }
    f=fdopen(fd,"w"); if(!f) { fail(err,n,"cannot write configuration"); goto done; } fd=-1;
    fprintf(f,"# HSML-browser settings; commands are inert until invoked.\nmenu %d\nsignals %d\n",p->menu,p->signals);
    for(i=0;i<p->nb;i++) fprintf(f,"bind %s %s\n",p->binds[i].name,p->binds[i].command);
    for(i=0;i<p->nd;i++) fprintf(f,"define %s %s\n",p->defs[i].name,p->defs[i].command);
    if(fflush(f)!=0||ferror(f)||fsync(fileno(f))<0||fstat(fileno(f),&st)<0) {
        fail(err,n,"configuration write failed");
        goto done;
    }
    { int r=fclose(f); f=NULL; if(r) { fail(err,n,"configuration close failed"); goto done; } }
    if(!current_matches(dfd,p)) {
        fail(err,n,"configuration changed externally; use functions reload");
        goto done;
    }
    if(renameat(dfd,temp,dfd,"config")<0) {
        fail(err,n,"configuration replacement failed");
        goto done;
    }
    created=0;
    /* Rename may update ctime. Re-read the installed file identity. */
    p->exists=1; p->stamp=st;
    if(fstatat(dfd,"config",&st,AT_SYMLINK_NOFOLLOW)==0&&st.st_dev==p->stamp.st_dev&&st.st_ino==p->stamp.st_ino) p->stamp=st;
    ok=1; (void)fsync(dfd);
 done:
    if(f) fclose(f);
    if(fd>=0) close(fd);
    if(created) (void)unlinkat(dfd,temp,0);
    if(dfd>=0) close(dfd);
    free(parent); return ok;
}
/* Stage a single insertion, deletion or replacement. If persistence
 * fails, roll back the in-memory change and keep the old definition.
 * Session-only mode deliberately skips disk persistence.
 */
int prefs_change(Prefs *p,int binding,const char *name,const char *cmd,char *err,size_t n) {
    Entry *e=binding?p->binds:p->defs;
    size_t *count=binding?&p->nb:&p->nd,i;
    Entry old={0};
    char key[32];
    if(binding) {
        int k=keycode(name);
        if(k<0||!(name=keyname(k,key,sizeof key))) return fail(err,n,"unknown or reserved key (Esc, Ctrl-C and Ctrl-Z are reserved)");
    }
    else if(!valid_definition(name)) return fail(err,n,"invalid name or reserved canonical command");
    if(cmd&&!valid_command(cmd)) return fail(err,n,"command must be a nonempty single line without control characters");
    for(i=0;i<*count;i++) if(!strcmp(e[i].name,name)) break;
    if(i==*count) {
        if(!cmd) return fail(err,n,"no such saved entry");
        if(*count==USER_LIMIT) return fail(err,n,"saved entry limit reached");
        e[(*count)++]=(Entry){dupstr(name),dupstr(cmd)};
        if(!prefs_save(p,err,n)) { free(e[i].name); free(e[i].command); --*count; return 0; }
        return 1;
    }
    old=e[i];
    if(cmd) e[i]=(Entry){dupstr(name),dupstr(cmd)};
    else { memmove(e+i,e+i+1,(*count-i-1)*sizeof *e); --*count; }
    if(!prefs_save(p,err,n)) {
        if(cmd) { free(e[i].name); free(e[i].command); }
        else { memmove(e+i+1,e+i,(*count-i)*sizeof *e); ++*count; }
        e[i]=old; return 0;
    }
    free(old.name); free(old.command); return 1;
}
