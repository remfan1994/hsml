#include "forms.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static void expect(Form *f,size_t submit,const char *wanted) {
    char *s=NULL,err[256]; assert(form_encode(f,submit,0,&s,err,sizeof err));
    if(strcmp(s,wanted)) { fprintf(stderr,"got: %s\nexpected: %s\n",s,wanted); abort(); } free(s);
}
int main(void) {
    Doc d=parse("<head><base href='hsml://127.0.0.1/'><isindex prompt='Search'></head>"
        "<body><object><form><input name=evil></form></object>"
        "<form name=contact action='/send' method=post>"
        "<input name=q value='a &amp; b' maxlength=12>"
        "<input name=secret type=password value=SECRET>"
        "<textarea name=message>\r\nHello &lt;b&gt;\nworld</textarea>"
        "<input type=checkbox name=choice value=yes checked>"
        "<input type=checkbox name=choice value=no>"
        "<input type=radio name=r value=one checked><input type=radio name=r value=two checked>"
        "<select name=opt><option value=a>A<option selected value=b>B</select>"
        "<select name=m multiple><optgroup disabled><option selected value=bad>Bad</optgroup>"
        "<optgroup><option selected value=x>X<option selected> Y  Z </optgroup></select>"
        "<input name=hidden type=hidden value='token&amp;1'>"
        "<input name=blocked disabled value=NO><input name=read readonly value=YES>"
        "<input type=submit name=action value=Save><input type=submit name=action value=Other>"
        "<input type=reset name=reset value=NO><button type=button name=button>NO</button>"
        "<input value=unnamed><fieldset disabled><input name=blocked2></fieldset></form>"
        "<form><input name=single></form></body>",0);
    Forms fs=forms_parse(&d); char err[256],*s=NULL; Form *f;
    assert(!fs.failed&&fs.n==3&&fs.v[0].index&&fs.base&&!strcmp(fs.base,"hsml://127.0.0.1/"));
    assert(field_set(&fs.v[0].fields[0],"old search & stuff")); expect(&fs.v[0],(size_t)-1,"old+search+%26+stuff");
    f=&fs.v[1]; assert(f->nf==18);
    expect(f,12,"q=a+%26+b&secret=SECRET&message=Hello+%3Cb%3E%0D%0Aworld&choice=yes&r=two&opt=b&m=x&m=Y+Z&hidden=token%261&read=YES&action=Save");
    assert(form_encode(f,12,1,&s,err,sizeof err)&&strstr(s,"secret=********")&&!strstr(s,"SECRET")); free(s);
    assert(!field_set(&f->fields[0],"1234567890123")); assert(!field_set(&f->fields[0],"\377")); assert(!field_set(&f->fields[11],"wrong"));
    assert(field_set(&f->fields[0],"\303\251 +")); form_toggle(f,3); form_toggle(f,4); form_toggle(f,5);
    expect(f,13,"q=%C3%A9+%2B&secret=SECRET&message=Hello+%3Cb%3E%0D%0Aworld&choice=no&r=one&opt=b&m=x&m=Y+Z&hidden=token%261&read=YES&action=Other");
    form_reset(f); expect(f,12,"q=a+%26+b&secret=SECRET&message=Hello+%3Cb%3E%0D%0Aworld&choice=yes&r=two&opt=b&m=x&m=Y+Z&hidden=token%261&read=YES&action=Save");
    expect(&fs.v[2],(size_t)-1,"single=");
    forms_free(&fs); doc_free(&d);
    d=parse("<form method=get><input name=p type=password><button>Go</button></form>",0); fs=forms_parse(&d); assert(!form_encode(&fs.v[0],1,0,&s,err,sizeof err)&&strstr(err,"Password")); forms_free(&fs); doc_free(&d);
    d=parse("<form method=post><input type=file name=upload><input type=submit></form>",0); fs=forms_parse(&d); assert(!form_encode(&fs.v[0],1,0,&s,err,sizeof err)&&strstr(err,"File")); forms_free(&fs); doc_free(&d);
    d=parse("<form><form><input></form></form>",0); fs=forms_parse(&d); assert(fs.failed); forms_free(&fs); doc_free(&d);
    d=parse("<form><label for='A' accesskey='z'>Explicit</label><input id='A' name='a' size=7 tabindex=2><label>Implicit <input name='b'></label><select name=c size=3><optgroup label='Group'><option>One</optgroup></select></form>",0);
    fs=forms_parse(&d); assert(!fs.failed&&fs.n==1&&fs.v[0].nf==3);
    f=&fs.v[0]; assert(!strcmp(f->fields[0].label,"Explicit")&&f->fields[0].access=='z'&&f->fields[0].width==7&&node_tab(f->fields[0].node)==2);
    assert(!strcmp(f->fields[1].label,"Implicit")); assert(f->fields[2].rows==3&&!strcmp(f->fields[2].choices[0].group,"Group"));
    { size_t form=99,field=99; assert(forms_field(&fs,f->fields[1].node,&form,&field)==&f->fields[1]&&form==0&&field==1); }
    forms_free(&fs); doc_free(&d);
    puts("PASS: historical form model, defaults, encoding, resets, exclusions and unsupported control rejection"); return 0;
}
