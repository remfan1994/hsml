/* HSML SOURCE TOUR: Shared document, layout and retrieval contracts and resource limits.
 * Read these types before following ownership through main.c load_view.
 * See ../AUDIT-TOUR.txt and ../SOURCE-MAP.txt for review routes.
 */
#ifndef HSML_H
#define HSML_H
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Shared limits for the reader. These are alpha implementation limits,
 * not new rules of the markup language. SOURCE_LIMIT bounds document bytes;
 * NODE_LIMIT and DEPTH_LIMIT bound the parsed tree; GLYPH_LIMIT and
 * LAYOUT_WORK_LIMIT also bound the cost of laying out nested tables.
 */
#define VERSION "0.1.13"
#define HSML_PORT "48780"
#define HSMLS_PORT "48781"
#define RELEASE_STATUS "early alpha - under development"
#define SOURCE_LIMIT (2u * 1024u * 1024u)
#define NODE_LIMIT 50000u
#define DEPTH_LIMIT 96u
#define GLYPH_LIMIT 600000u
#define LINE_LIMIT 20000u
#define LAYOUT_WORK_LIMIT (4u * GLYPH_LIMIT)
#define LINK_LIMIT 4096u
#define URL_LIMIT 8192u
#define VIEW_WIDTH_MAX 240

/* All document strings are untrusted. Only the output layer emits escapes. */
typedef struct Node Node;
struct Node {
    char *text, *attrs;
    Node *child, *last, *next;
    char tag[]; /* tag spelling stored in the node allocation */
};
/* Doc owns the root and every child, sibling, attribute string and text
 * string. Destroy it with doc_free. A form model borrows Node pointers,
 * so release the model before its document.
 */
typedef struct { Node *root; unsigned count, warnings; int failed; } Doc;
Doc parse(const char *source, int plain);
void doc_free(Doc *d);
/* attr returns a newly allocated, entity-decoded value (NULL if absent).
 * An empty value is not the same as an absent attribute. has tests presence
 * without allocating. The caller frees attr and decode results.
 */
char *attr(const Node *n, const char *key);
int has(const Node *n, const char *key);
char *decode(const char *s, size_t len);
int eq(const char *a, const char *b);
/* Allocation helpers terminate on exhaustion instead of letting a NULL
 * pointer enter the parser or renderer. Limits reduce, but do not eliminate,
 * the possibility of allocation failure.
 */
/* Best-effort erasure of an owned buffer before release. */
void wipe_bytes(void *p, size_t n);
void wipe_string(char *p);
void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *slice(const char *s, size_t n);
char *dupstr(const char *s);
int ascii_space(unsigned char c);

/* UTF-8 decoding replaces malformed sequences and terminal controls. */
uint32_t rune(const char **p);
int encode(uint32_t c, char out[5]);
int columns(uint32_t c);
void safe_print(FILE *f, const char *s);

/* Colors are packed RGB integers; -1 means the terminal default. A glyph
 * contains a Unicode scalar and style, not prebuilt terminal commands.
 * Link numbers are one-based; zero means no selectable action.
 */
typedef struct { int fg, bg; unsigned flags, link; } Style;
enum { BOLD=1, ITALIC=2, UNDER=4, STRIKE=8, REVERSE=16, DIM=32, BLINK=64 };
typedef struct { uint32_t c; Style style; } Glyph;
typedef struct { Glyph *v; size_t n, cap; int cols, align; Style fill; } Line;
/* field != 0 denotes a local form control, never a network destination.
 * url is then a display caption only; all activation goes through dispatch. */
typedef struct { char *url; size_t line; int visited_fg, visited; size_t form,field; int tab,access; } Link;
struct Forms;
typedef struct { char *name; size_t line; } Anchor;
/* Page owns the rendered lines, links, anchors and title. Its coordinates
 * are terminal rows and character cells, not pixels. Rebuild it after a
 * width or form-state change; the source document need not be parsed again.
 */
typedef struct {
    Line *lines; size_t n, cap, glyphs;
    Link *links; size_t nlinks, caplinks;
    Anchor *anchors; size_t nanchors, capanchors;
    int width, truncated, warnings, blink;
    size_t link_offset;
    char *title;
} Page;
Page layout(const Doc *d, int width, int blink);
void page_free(Page *p);
void print_line(FILE *f, const Page *p, const Line *l, int ansi);
void print_line_selected(FILE *f, const Page *p, const Line *l, int ansi, size_t selected);
size_t anchor_line(const Page *p, const char *name);

/* Resource owns a NUL-terminated document and its resolved URL/path.
 * posted identifies a response to POST, which must not be silently
 * retrieved again by the URL-only history or reload commands.
 */
typedef struct { char *source, *url; int remote, plain, posted; } Resource;
int retrieve(const char *url, Resource *out, char *err, size_t errlen);
int form_destination_allowed(const char *url,char *err,size_t errlen);
int form_source_allowed(const Resource *source,const char *dest,char *err,size_t errlen);
/* Submission borrows the body and media type for one synchronous request.
 * length is authoritative: multipart bodies may contain embedded NULs.
 */
typedef struct { const char *data,*type; size_t length; } Submission;
int retrieve_form(const char *url,const Submission *body,Resource *out,char *err,size_t errlen);
void resource_free(Resource *r);
/* Return a newly allocated destination or NULL; the Resource is borrowed.
 * Network documents are limited to supported network URL schemes.
 */
char *resolve(const Resource *r, const char *target, char *err, size_t errlen);
#endif
