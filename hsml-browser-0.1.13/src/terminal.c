/* HSML SOURCE TOUR: Terminal input/output modes and signal flags. Start at terminal_setup,
 * terminal_resume and terminal_leave; terminal_byte waits for input.
 * No markup or network string is interpreted as a key sequence.
 * See ../AUDIT-TOUR.txt and ../SOURCE-MAP.txt for review routes.
 */
/* OpenBSD hides SIGWINCH under strict POSIX.1-2008/XSI feature selection.
 * Request the public BSD extensions before any system header is included.
 * Keep the normal resize signal; do not guess its numeric value or disable it.
 */
#if defined(__OpenBSD__) && !defined(_BSD_SOURCE)
#define _BSD_SOURCE 1
#endif
#include "control.h"
#include <termios.h>
#include <unistd.h>
#include <sys/select.h>
#include <time.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <strings.h>

volatile sig_atomic_t pending_interrupt,pending_stop,pending_exit,pending_resize;
static struct termios saved;
static sigset_t watched;
static int fullscreen,active,registered;
/* Signal handlers must not allocate, print or manipulate termios.
 * Record only sig_atomic_t flags; the regular event loop performs work.
 */
static void signal_notice(int sig) {
    if(sig==SIGINT) pending_interrupt=1;
    else if(sig==SIGTSTP) pending_stop=1;
    else if(sig==SIGWINCH||sig==SIGCONT) pending_resize=1;
    else pending_exit=sig;
}
void terminal_leave(void) {
    if(!active) return;
    /* Restore modes even if the screen output cannot be written. */
    (void)tcsetattr(STDIN_FILENO,TCSANOW,&saved);
    fputs("\033[0m\033[?2004l\033[?25h\033[?1049l",stdout); fflush(stdout);
    active=0;
}
/* Use noncanonical, no-echo terminal input while retaining ISIG for
 * Ctrl-C and Ctrl-Z. The saved termios is the original shell state.
 * Enter the alternate screen only after the mode change succeeds.
 */
int terminal_resume(void) {
    struct termios raw=saved;
    if(!fullscreen||active) return 1;
    raw.c_lflag &= (tcflag_t)~(ICANON|ECHO|IEXTEN);
    raw.c_lflag |= ISIG;
    raw.c_iflag &= (tcflag_t)~(IXON|IXOFF|ICRNL|INLCR|IGNCR|ISTRIP);
    raw.c_cc[VMIN]=1; raw.c_cc[VTIME]=0;
    if(tcsetattr(STDIN_FILENO,TCSANOW,&raw)<0) return 0;
    active=1;
    fputs("\033[?1049h\033[?2004h\033[?25l\033[0m\033[2J\033[H",stdout); fflush(stdout);
    return 1;
}
/* Capture terminal modes before any changes and register the normal-exit
 * cleanup once. The watched signals wake the blocking input loop.
 */
int terminal_setup(int full) {
    struct sigaction sa; int sigs[]={SIGINT,SIGTERM,SIGHUP,SIGTSTP,SIGCONT,SIGWINCH}; size_t i;
    fullscreen=full;
    if(full&&tcgetattr(STDIN_FILENO,&saved)<0) return 0;
    if(!registered) { if(atexit(terminal_leave)!=0) return 0; registered=1; }
    memset(&sa,0,sizeof sa); sa.sa_handler=signal_notice; sigemptyset(&sa.sa_mask);
    sigemptyset(&watched);
    for(i=0;i<sizeof sigs/sizeof sigs[0];i++) {
        sigaddset(&watched,sigs[i]);
        if(sigaction(sigs[i],&sa,NULL)<0) return 0;
    }
    return 1;
}
void terminal_suspend(void) {
    pending_stop=0; terminal_leave(); fflush(stdout);
    /* SIGSTOP is used after cleanup so inherited/orphaned process groups
     * cannot silently discard the user's suspension request. */
    (void)raise(SIGSTOP);
    if(!pending_exit&&!terminal_resume()) pending_exit=SIGTERM;
    pending_resize=1;
}
int fetch_interrupted(void) { return pending_interrupt||pending_exit||pending_stop; }
int terminal_byte(int timeout) {
    sigset_t old;
    fd_set input;
    struct timespec delay={0,0};
    unsigned char ch;
    int r,err;
    /* Atomically unblock the watched signals while waiting for input.
     * No timer is needed for idle input; only Escape decoding times out. */
    if(sigprocmask(SIG_BLOCK,&watched,&old)<0) return K_EOF;
    if(fetch_interrupted()||pending_resize) {
        (void)sigprocmask(SIG_SETMASK,&old,NULL); return K_WAKE;
    }
    FD_ZERO(&input); FD_SET(STDIN_FILENO,&input);
    if(timeout>=0) { delay.tv_sec=timeout/1000; delay.tv_nsec=(long)(timeout%1000)*1000000; }
    r=pselect(STDIN_FILENO+1,&input,NULL,NULL,timeout<0?NULL:&delay,&old);
    err=errno;
    if(sigprocmask(SIG_SETMASK,&old,NULL)<0) return K_EOF;
    if(fetch_interrupted()||pending_resize) return K_WAKE;
    if(r<0) return err==EINTR?K_WAKE:K_EOF;
    if(!r) return K_OTHER;
    r=(int)read(STDIN_FILENO,&ch,1);
    if(r!=1) return r<0&&errno==EINTR?K_WAKE:K_EOF;
    return ch;
}
/* Distinguish a lone Escape from VT cursor/function-key sequences by
 * a short bounded input wait. Internal key IDs are not ASCII bytes.
 */
static int esc_key(void) {
    char seq[32]; size_t n=0; int c=terminal_byte(45);
    if(c==K_OTHER) return 27;
    if(c>=256) return c;
    if(c!='['&&c!='O') return c>=32&&c<127?K_ALT+c:K_OTHER;
    seq[n++]=(char)c;
    while(n<sizeof seq-1) {
        c=terminal_byte(45); if(c>=256) return c;
        seq[n++]=(char)c;
        if(c>=0x40&&c<=0x7e&&!(n==2&&seq[0]=='['&&c=='[')) break;
    }
    seq[n]=0;
    if(n==5&&seq[0]=='['&&seq[1]=='1'&&seq[2]==';'&&(seq[3]=='3'||seq[3]=='5')&&seq[4]>='A'&&seq[4]<='D') {
        static const int order[]={0,1,3,2};
        return (seq[3]=='5'?K_CTRL_ARROW:K_ALT_ARROW)+order[seq[4]-'A'];
    }
    if(n==3&&seq[0]=='['&&seq[1]=='['&&seq[2]>='A'&&seq[2]<='E') return K_F1+seq[2]-'A';
    if(!strcmp(seq,"[200~")) return K_PASTE;
    if(!strcmp(seq,"[Z")) return K_BTAB;
    if(!strcmp(seq,"[A")||!strcmp(seq,"OA")) return K_UP;
    if(!strcmp(seq,"[B")||!strcmp(seq,"OB")) return K_DOWN;
    if(!strcmp(seq,"[C")||!strcmp(seq,"OC")) return K_RIGHT;
    if(!strcmp(seq,"[D")||!strcmp(seq,"OD")) return K_LEFT;
    if(!strcmp(seq,"[H")||!strcmp(seq,"OH")||!strcmp(seq,"[1~")||!strcmp(seq,"[7~")) return K_HOME;
    if(!strcmp(seq,"[F")||!strcmp(seq,"OF")||!strcmp(seq,"[4~")||!strcmp(seq,"[8~")) return K_END;
    if(!strcmp(seq,"[5~")) return K_PGUP;
    if(!strcmp(seq,"[6~")) return K_PGDN;
    if(!strcmp(seq,"[2~")) return K_INSERT;
    if(!strcmp(seq,"[3~")) return K_DELETE;
    if(n==2&&seq[0]=='O'&&seq[1]>='P'&&seq[1]<='S') return K_F1+seq[1]-'P';
    { static const char *fn[]={"[11~","[12~","[13~","[14~","[15~","[17~","[18~","[19~","[20~","[21~","[23~","[24~"}; size_t i;
      for(i=0;i<sizeof fn/sizeof fn[0];i++) if(!strcmp(seq,fn[i])) return K_F1+(int)i; }
    return K_OTHER;
}
int terminal_key(void) { int c=terminal_byte(-1); return c==27?esc_key():c; }
static const struct { const char *name; int code; } named[]={
    {"Up",K_UP},{"Down",K_DOWN},{"Left",K_LEFT},{"Right",K_RIGHT},{"Home",K_HOME},{"End",K_END},
    {"PgUp",K_PGUP},{"PageUp",K_PGUP},{"PgDn",K_PGDN},{"PageDown",K_PGDN},{"Insert",K_INSERT},{"Delete",K_DELETE},
    {"Tab",9},{"Shift-Tab",K_BTAB},{"Enter",13},{"Space",32},{"Backspace",127}};
/* Translate saved, human-readable binding names to internal keys.
 * Escape, Ctrl-C and Ctrl-Z are reserved for browser/signal behavior.
 */
int keycode(const char *s) {
    size_t i; int c; char *end; long v;
    if(!s||!*s) return -1;
    for(i=0;i<sizeof named/sizeof named[0];i++) if(eq(s,named[i].name)) return named[i].code;
    if((s[0]=='F'||s[0]=='f')&&s[1]>='1'&&s[1]<='9') {
        v=strtol(s+1,&end,10);
        if(!*end&&v>=1&&v<=12) return K_F1+(int)v-1;
    }
    { static const char *arrows[]={"Up","Down","Left","Right"};
      for(i=0;i<4;i++) {
          if((!strncasecmp(s,"Ctrl-",5)||!strncasecmp(s,"Ctrl+",5))&&eq(s+5,arrows[i])) return K_CTRL_ARROW+(int)i;
          if((!strncasecmp(s,"Alt-",4)||!strncasecmp(s,"Alt+",4))&&eq(s+4,arrows[i])) return K_ALT_ARROW+(int)i;
      }
    }
    if((!strncasecmp(s,"Ctrl-",5)||!strncasecmp(s,"Ctrl+",5))&&strlen(s)==6) {
        c=toupper((unsigned char)s[5]);
        if(c>='A'&&c<='Z'&&c!='C'&&c!='Z'&&c!='I'&&c!='M'&&c!='J'&&c!='H') return c-'A'+1;
    }
    if((!strncasecmp(s,"Alt-",4)||!strncasecmp(s,"Alt+",4))&&strlen(s)==5&&(unsigned char)s[4]>=32&&(unsigned char)s[4]<127&&s[4]!='['&&s[4]!='O') return K_ALT+(unsigned char)s[4];
    if(strlen(s)==1&&(unsigned char)*s>=33&&(unsigned char)*s<127) return (unsigned char)*s;
    return -1;
}
/* Canonicalize a key name for consistent config lookup; buf is caller
 * storage for generated names, while fixed names use static strings.
 */
const char *keyname(int k,char *buf,size_t n) {
    size_t i;
    for(i=0;i<sizeof named/sizeof named[0];i++) if(k==named[i].code) return named[i].name;
    if(k>=K_F1&&k<K_F1+12) snprintf(buf,n,"F%d",k-K_F1+1);
    else if((k>=K_CTRL_ARROW&&k<K_CTRL_ARROW+4)||(k>=K_ALT_ARROW&&k<K_ALT_ARROW+4)) {
        static const char *arrows[]={"Up","Down","Left","Right"};
        snprintf(buf,n,"%s-%s",k>=K_ALT_ARROW?"Alt":"Ctrl",arrows[k-(k>=K_ALT_ARROW?K_ALT_ARROW:K_CTRL_ARROW)]);
    }
    else if(k>=K_ALT+32&&k<K_ALT+127) snprintf(buf,n,"Alt-%c",k-K_ALT);
    else if(k>0&&k<27) snprintf(buf,n,"Ctrl-%c",k+'A'-1);
    else if(k>=33&&k<127) snprintf(buf,n,"%c",k);
    else return NULL;
    return buf;
}
