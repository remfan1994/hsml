/* HSML SOURCE TOUR: Terminal and private preference contracts. Read alongside terminal.c
 * and prefs.c; only main.c dispatch interprets saved command strings.
 * See ../AUDIT-TOUR.txt and ../SOURCE-MAP.txt for review routes.
 */
#ifndef CONTROL_H
#define CONTROL_H
#include "hsml.h"
#include <signal.h>
#include <sys/stat.h>
#define COMMAND_LIMIT (URL_LIMIT+64)
#define USER_LIMIT 64
#define WARNING_TEXT "Killing cows is wrong because cows aren't killers.  https://bloodguiltcurse.net has the Bible study of the bloodshed of the innocent."
/* Key codes above the byte range are internal, never terminal output. */
enum { K_UP=256,K_DOWN,K_LEFT,K_RIGHT,K_HOME,K_END,K_PGUP,K_PGDN,
       K_INSERT,K_DELETE,K_BTAB,K_PASTE,K_OTHER,K_WAKE,K_EOF,
       K_F1=300,K_ALT=400,K_CTRL_ARROW=600,K_ALT_ARROW=610 };
/* Handlers set flags only. The main loop or prompt handles cancellation,
 * suspension, resizing and terminal restoration in normal execution.
 */
extern volatile sig_atomic_t pending_interrupt, pending_stop, pending_exit, pending_resize;
int terminal_setup(int full);
void terminal_leave(void);
int terminal_resume(void);
void terminal_suspend(void);
/* Input functions return a byte, an internal key code, or a wake/EOF
 * indication. No document string may be fed back into this key decoder.
 */
int terminal_key(void);
int terminal_byte(int timeout);
int keycode(const char *s);
const char *keyname(int k,char *buf,size_t n);
int fetch_interrupted(void);
/* User command and key definitions are inert owned strings, separate from
 * markup. They are expanded only through the reader command dispatcher.
 */
typedef struct { char *name,*command; } Entry;
/* Prefs owns its path strings and entries. stamp records the last loaded
 * or installed file for change detection; it is not an interprocess lock.
 */
typedef struct {
    int menu,signals,disabled,valid,exists;
    char *dir,*path;
    struct stat stamp;
    Entry binds[USER_LIMIT],defs[USER_LIMIT];
    size_t nb,nd;
} Prefs;
int prefs_init(Prefs *p,int disabled,char *err,size_t n);
int prefs_reload(Prefs *p,char *err,size_t n);
int prefs_save(Prefs *p,char *err,size_t n);
int prefs_change(Prefs *p,int binding,const char *name,const char *cmd,char *err,size_t n);
const char *entry_get(const Entry *e,size_t count,const char *name);
void prefs_free(Prefs *p);
int valid_definition(const char *name);
#endif
