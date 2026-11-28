/* HSML SOURCE TOUR: Form model ownership and limits. Read before forms.c collect_fields.
 * Node pointers are borrowed; form strings and snapshots are owned.
 * See ../AUDIT-TOUR.txt and ../SOURCE-MAP.txt for review routes.
 */
#ifndef FORMS_H
#define FORMS_H
#include "hsml.h"
/* Bounds cover the entire document, not each form separately. FIELD_LIMIT
 * counts bytes of stored text; maxlen below counts Unicode scalars.
 * Multipart includes headers and boundaries as well as selected files.
 */
#define FORM_LIMIT 64u
#define CONTROL_LIMIT 256u
#define OPTION_LIMIT 1024u
#define FIELD_LIMIT 8192u
#define SUBMISSION_LIMIT 65536u
#define MULTIPART_LIMIT (1024u*1024u)
#define MULTIPART_TYPE_CAP 128u

typedef enum { F_TEXT, F_PASSWORD, F_AREA, F_CHECK, F_RADIO, F_SELECT,
               F_HIDDEN, F_SUBMIT, F_RESET, F_BUTTON, F_FILE, F_IMAGE, F_INDEX } FieldType;
/* Keep initial and current selections separately so Reset is a local
 * operation. A disabled choice is not a successful submitted control.
 */
typedef struct { char *label,*value,*group; int initial,on,disabled; } Choice;
/* A Field owns its strings, choices and selected file snapshot. node is
 * borrowed from the parsed document and must remain valid. initial is
 * immutable after parsing; value and on represent the current input.
 */
typedef struct {
    char *name,*initial,*value,*label,*id;
    const Node *node;
    char *file_data; size_t file_len;
    int width,rows,access;
    FieldType type;
    size_t maxlen;
    int disabled,readonly,multiple,initial_on,on;
    Choice *choices; size_t nc;
} Field;
/* Forms own their controls in document order, including repeated names.
 * Do not sort them or collapse them into a dictionary.
 */
typedef struct {
    char *name,*action,*method,*enctype,*target,*charset;
    Field *fields; size_t nf;
    int index;
} Form;
typedef struct Forms { Form *v; size_t n,nfields,noptions; char *base; int failed; } Forms;
/* Find a control by its original parsed node. Returned indices are
 * zero-based; the display action IDs are one-based.
 */
const Field *forms_field(const Forms *fs,const Node *node,size_t *form,size_t *field);
Page layout_forms(const Doc *d,const Forms *fs,int width,int blink);
Forms forms_parse(const Doc *doc);
void forms_free(Forms *fs);
int node_tab(const Node *n);
int node_access(const Node *n);
void form_reset(Form *f);
void form_toggle(Form *f,size_t index);
const char *field_type(FieldType type);
int field_set(Field *c,const char *value);
/* Only call for an explicitly chosen local path. No path from a document
 * may be passed here as a file selection. The bytes are copied before
 * review so submission does not reopen a changed path.
 */
int field_file(Forms *fs,Field *c,const char *path,char *err,size_t n);
/* Successful encoders return caller-owned buffers; errors return no body.
 * The preview is separate from the wire data and masks password values.
 * The wire buffer itself contains the actual values, including passwords.
 * submit is a zero-based button index, or (size_t)-1 for implicit submit.
 */
int form_multipart(const Form *f,size_t submit,char **data,size_t *length,char type[MULTIPART_TYPE_CAP],char **preview,char *err,size_t n);
int form_encode(const Form *f,size_t submit,int review,char **out,char *err,size_t n);
#endif
