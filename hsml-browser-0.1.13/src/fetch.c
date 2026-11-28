/* HSML SOURCE TOUR: Network and local document boundary. Start at retrieve, resolve and
 * retrieve_form. HTTP(S) delegates framing and TLS to libcurl; native
 * HSML frames are written and checked here. No markup interpretation.
 * See ../AUDIT-TOUR.txt and ../SOURCE-MAP.txt for review routes.
 */
#include "control.h"
#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <limits.h>
#include <ctype.h>
#include <poll.h>
#include <time.h>

/* The network layer never executes or interprets documents. */
static int http(const char *s) { return !strncasecmp(s,"http://",7)||!strncasecmp(s,"https://",8); }
static int hsml_tls(const char *s) { return !strncasecmp(s,"hsmls://",8); }
static int hsml(const char *s) { return !strncasecmp(s,"hsml://",7)||hsml_tls(s); }
static int encrypted(const char *s) { return hsml_tls(s)||!strncasecmp(s,"https://",8); }
static int scheme(const char *s) {
    const unsigned char *p=(const unsigned char *)s;
    if(!((*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z'))) return 0;
    for(p++;*p;p++) {
        if(*p==':') return 1;
        if(!isalnum(*p)&&*p!='+'&&*p!='-'&&*p!='.') break;
    }
    return 0;
}
static int validurl(const char *s) {
    const unsigned char *p=(const unsigned char *)s;
    if(!*p||strlen(s)>URL_LIMIT) return 0;
    for(;*p;p++) if(*p<32||*p==127) return 0;
    return 1;
}
/* The renderer assumes UTF-8 or ASCII. This checks declared encodings;
 * it does not transcode older character sets or prove the bytes are valid.
 */
static int utf8_charset(const char *type) {
    const char *p=strchr(type,';');
    while(p) {
        const char *e;
        p++;
        while(ascii_space((unsigned char)*p)) p++;
        if(!strncasecmp(p,"charset",7)) {
            p+=7;
            while(ascii_space((unsigned char)*p)) p++;
            if(*p=='=') {
                p++;
                while(ascii_space((unsigned char)*p)) p++;
                if(*p=='"'||*p=='\'') p++;
                e=p;
                while(*e&&*e!=';'&&*e!='"'&&*e!='\''&&!ascii_space((unsigned char)*e)) e++;
                return ((size_t)(e-p)==5&&!strncasecmp(p,"utf-8",5))||((size_t)(e-p)==8&&!strncasecmp(p,"us-ascii",8));
            }
        }
        p=strchr(p,';');
    }
    return 1;
}
/* Determine literal loopback using libcurl's parsed host, not a string
 * prefix that could mistake an attacker-controlled hostname for localhost. */
static int loopback(CURLU *u) {
    char *host=NULL; int yes=0;
    if(curl_url_get(u,CURLUPART_HOST,&host,0)==CURLUE_OK)
        yes=!strcmp(host,"127.0.0.1")||!strcmp(host,"[::1]");
    curl_free(host); return yes;
}
static int mime(const char *s,const char *type) {
    size_t n=strlen(type);
    return !strncasecmp(s,type,n)&&(s[n]==0||s[n]==';'||ascii_space((unsigned char)s[n]));
}
/* Text-only receive buffer. Count bytes independently of strlen, reject
 * embedded NUL and maintain a terminator. The same size cap applies to
 * local files, decoded HTTP responses and native HSML document bodies.
 */
typedef struct { char *buf; size_t used,cap; int limit,nul; } Buffer;
static int append(Buffer *b,const char *s,size_t n) {
    if(n>SOURCE_LIMIT-b->used) { b->limit=1; return 0; }
    if(memchr(s,0,n)) { b->nul=1; return 0; }
    if(b->used+n+1>b->cap) {
        size_t need=b->used+n+1;
        size_t next=b->cap?b->cap*2:4096;
        if(next<need) next=need;
        if(next>SOURCE_LIMIT+1) next=SOURCE_LIMIT+1;
        b->buf=xrealloc(b->buf,next);
        b->cap=next;
    }
    memcpy(b->buf+b->used,s,n); b->used+=n; b->buf[b->used]=0; return 1;
}
static size_t receive(char *ptr,size_t size,size_t nmemb,void *user) {
    Buffer *b=user;
    size_t n;
    if(size&&nmemb>SIZE_MAX/size) return 0;
    n=size*nmemb;
    return append(b,ptr,n)?n:0;
}
static void message(char *err,size_t n,const char *s) { snprintf(err,n,"%s",s); }
/* Open first, inspect the descriptor, then read only a bounded regular
 * file. O_NONBLOCK avoids hanging on a FIFO before fstat can reject it.
 * Explicit local document access is not a filesystem sandbox.
 */
static int read_local(const char *url,Resource *out,char *err,size_t n) {
    int fd;
    struct stat st;
    char buf[8192];
    ssize_t got;
    Buffer b={0};
    char *canonical;
    const char *ext;
    if((fd=open(url,O_RDONLY|O_NONBLOCK))<0) {
        snprintf(err,n,"open: %s",strerror(errno));
        return 0;
    }
    if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_size<0||(uintmax_t)st.st_size>SOURCE_LIMIT) {
        close(fd);
        message(err,n,"only regular files up to 2 MiB are supported");
        return 0;
    }
    b.cap=(size_t)st.st_size+1; b.buf=xmalloc(b.cap); b.buf[0]=0;
    while((got=read(fd,buf,sizeof buf))!=0) {
        if(got<0) {
            if(errno==EINTR) continue;
            snprintf(err,n,"read: %s",strerror(errno));
            close(fd);
            free(b.buf);
            return 0;
        }
        if(!append(&b,buf,(size_t)got)) {
            message(err,n,b.nul?"document contains a NUL byte":"document exceeds 2 MiB");
            close(fd);
            free(b.buf);
            return 0;
        }
    }
    close(fd);
    canonical=realpath(url,NULL);
    if(!canonical) {
        snprintf(err,n,"realpath: %s",strerror(errno));
        free(b.buf);
        return 0;
    }
    ext=strrchr(canonical,'.');
    out->plain=ext&&eq(ext,".txt");
    out->remote=0;
    out->url=canonical;
    out->source=b.buf?b.buf:dupstr("");
    return 1;
}
static int transfer_progress(void *unused,curl_off_t a,curl_off_t b,curl_off_t c,curl_off_t d) {
    (void)unused; (void)a; (void)b; (void)c; (void)d; return fetch_interrupted();
}
/* Delegate HTTP framing, decompression, TLS verification and connection
 * management to libcurl. Normal reads have bounded redirects; form
 * requests disable redirects and proxies and borrow the reviewed body.
 * Transfer the buffer to Resource only on a successful document response.
 */
static int read_remote(const char *url,Resource *out,char *err,size_t n,int form,const Submission *body) {
    CURL *c=NULL;
    CURLU *u=NULL;
    CURLcode rc;
    Buffer b={0};
    char curlerr[CURL_ERROR_SIZE]={0},*effective=NULL,*type=NULL;
    long status=0;
    int ok=0;
    struct curl_slist *headers=NULL;
    char *noproxy=NULL;
    u=curl_url();
    if(!u||curl_url_set(u,CURLUPART_URL,url,CURLU_DISALLOW_USER)!=CURLUE_OK) {
        message(err,n,"invalid HTTP(S) URL or embedded credentials");
        goto done;
    }
    c=curl_easy_init(); if(!c) { message(err,n,"cannot initialize libcurl"); goto done; }
#define SET(option,value) do { if(curl_easy_setopt(c,option,value)!=CURLE_OK) { message(err,n,"libcurl option failed: " #option); goto done; } } while(0)
    SET(CURLOPT_URL,url);
    /* Loopback documents must not be fetched through an environment proxy.
     * Preserve the reader's other no-proxy entries, including wildcard *. */
    { const char *np=getenv("no_proxy"); size_t z;
      if(!np||!*np) np=getenv("NO_PROXY");
      if(!np) np="";
      z=strlen(np)+sizeof ",127.0.0.1,::1";
      noproxy=xmalloc(z);
      if(!strcmp(np,"*")) strcpy(noproxy,np);
      else snprintf(noproxy,z,"%s%s127.0.0.1,::1",np,*np?",":"");
      SET(CURLOPT_NOPROXY,noproxy);
      if(loopback(u)) SET(CURLOPT_PROXY,"");
    }
#if LIBCURL_VERSION_NUM >= 0x075500
    SET(CURLOPT_PROTOCOLS_STR,"http,https"); SET(CURLOPT_REDIR_PROTOCOLS_STR,!strncasecmp(url,"https://",8)?"https":"http,https");
#else
    SET(CURLOPT_PROTOCOLS,(long)(CURLPROTO_HTTP|CURLPROTO_HTTPS)); SET(CURLOPT_REDIR_PROTOCOLS,!strncasecmp(url,"https://",8)?(long)CURLPROTO_HTTPS:(long)(CURLPROTO_HTTP|CURLPROTO_HTTPS));
#endif
    SET(CURLOPT_DISALLOW_USERNAME_IN_URL,1L);
    SET(CURLOPT_FOLLOWLOCATION,form?0L:1L);
    SET(CURLOPT_MAXREDIRS,5L);
    if(form) { SET(CURLOPT_PROXY,""); if(body) {
        char type[160]; struct curl_slist *next;
        if(snprintf(type,sizeof type,"Content-Type: %s",body->type)>=(int)sizeof type) {
            message(err,n,"invalid form media type");
            goto done;
        }
        headers=curl_slist_append(NULL,type);
        if(!headers) {
            message(err,n,"cannot allocate form headers");
            goto done;
        }
        next=curl_slist_append(headers,"Expect:");
        if(!next) {
            message(err,n,"cannot allocate form headers");
            goto done;
        }
        headers=next;
        SET(CURLOPT_HTTPHEADER,headers);
        SET(CURLOPT_POSTFIELDS,body->data);
        SET(CURLOPT_POSTFIELDSIZE_LARGE,(curl_off_t)body->length);
    } }
    SET(CURLOPT_CONNECTTIMEOUT,10L); SET(CURLOPT_TIMEOUT,30L); SET(CURLOPT_NOSIGNAL,1L);
    SET(CURLOPT_SSL_VERIFYPEER,1L); SET(CURLOPT_SSL_VERIFYHOST,2L);
    SET(CURLOPT_SSLVERSION,(long)CURL_SSLVERSION_TLSv1_2);
    SET(CURLOPT_USERAGENT,"HSML-browser/" VERSION); SET(CURLOPT_ACCEPT_ENCODING,"");
    SET(CURLOPT_MAXFILESIZE_LARGE,(curl_off_t)SOURCE_LIMIT);
    SET(CURLOPT_NOPROGRESS,0L); SET(CURLOPT_XFERINFOFUNCTION,transfer_progress);
    SET(CURLOPT_ERRORBUFFER,curlerr);
    SET(CURLOPT_WRITEFUNCTION,receive);
    SET(CURLOPT_WRITEDATA,&b);
    rc=curl_easy_perform(c);
    if(rc!=CURLE_OK) {
        message(err,n,rc==CURLE_ABORTED_BY_CALLBACK?"request interrupted":b.limit?"response exceeds 2 MiB":b.nul?"response contains a NUL byte":curlerr[0]?curlerr:curl_easy_strerror(rc));
        goto done;
    }
    if(curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&status)!=CURLE_OK||status<200||status>=300) {
        snprintf(err,n,"HTTP status %ld",status);
        goto done;
    }
    if(curl_easy_getinfo(c,CURLINFO_CONTENT_TYPE,&type)!=CURLE_OK) type=NULL;
    if(type&&*type&&!mime(type,"text/html")&&!mime(type,"text/plain")&&!mime(type,"application/xhtml+xml")) {
        message(err,n,"unsupported response media type (documents only)");
        goto done;
    }
    if(type&&*type&&!utf8_charset(type)) {
        message(err,n,"unsupported response charset (UTF-8 or US-ASCII required)");
        goto done;
    }
    if(curl_easy_getinfo(c,CURLINFO_EFFECTIVE_URL,&effective)!=CURLE_OK||!effective||!http(effective)||!validurl(effective)) {
        message(err,n,"invalid effective URL");
        goto done;
    }
    out->source=b.buf?b.buf:dupstr("");
    b.buf=NULL;
    out->url=dupstr(effective);
    out->remote=1;
    out->plain=type&&mime(type,"text/plain");
    ok=1;
 done:
    free(b.buf);
    if(c) curl_easy_cleanup(c);
    curl_slist_free_all(headers);
    free(noproxy);
    if(u) curl_url_cleanup(u);
    return ok;
#undef SET
}
/* Native HSML/1.0. libcurl supplies DNS, TCP and (for hsmls) TLS.
 * CONNECT_ONLY=1 means it does not send or parse HTTP on this connection. */
#define HSML_HEADER_MAX 16384
#define HSML_TARGET_MAX 4096
/* Ask libcurl to encode non-ASCII path/query bytes, preserving existing
 * percent escapes. On newer libcurl, allow literal spaces for authors
 * too (path spaces become %20; query spaces become +). The initial URL
 * and the resolved link still pass the control-byte and wire checks.
 * Older libcurl remains usable with percent-encoded spaces. */
#ifdef CURLU_ALLOW_SPACE
#define HSML_URL_FLAGS (CURLU_DISALLOW_USER|CURLU_NON_SUPPORT_SCHEME|CURLU_URLENCODE|CURLU_ALLOW_SPACE)
#else
#define HSML_URL_FLAGS (CURLU_DISALLOW_USER|CURLU_NON_SUPPORT_SCHEME|CURLU_URLENCODE)
#endif
typedef struct { int status; size_t length; char type[256], location[URL_LIMIT+1]; } HsmlHeader;
static int64_t hsml_clock(void) {
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC,&ts)<0) return -1;
    return (int64_t)ts.tv_sec*1000+ts.tv_nsec/1000000;
}
/* Wait on the socket against a monotonic absolute deadline. The 100 ms
 * cap keeps cancellation responsive; unlike idle terminal input, this
 * active transfer still wakes periodically.
 */
static int hsml_wait(curl_socket_t fd,short events,int64_t until) {
    struct pollfd p={fd,events,0};
    for(;;) {
        int64_t now=hsml_clock(),left; int rc;
        if(fetch_interrupted()||now<0||(left=until-now)<=0) return 0;
        rc=poll(&p,1,left>100?100:(int)left);
        if(rc<0&&errno==EINTR) continue;
        if(rc<0||(rc>0&&(p.revents&POLLNVAL))) return 0;
        if(rc>0) return 1;
    }
}
static int hsml_active(int64_t until) {
    int64_t now=hsml_clock();
    return !fetch_interrupted()&&now>=0&&now<until;
}
static int hsml_safe_field(const char *s) {
    const unsigned char *p=(const unsigned char *)s;
    for(;*p;p++) if(*p<=32||*p>=127) return 0;
    return 1;
}
static int hsml_token(unsigned char c) {
    return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||(c&&strchr("!#$%&'*+-.^_`|~",c));
}
/* Parse only a complete CRLF-delimited header, in place. The caller
 * provides a zeroed result. Require one type and one length, reject
 * duplicates, forbidden framing headers and out-of-range body lengths.
 */
static int hsml_header(char *s,HsmlHeader *h) {
    char *e=strstr(s,"\r\n"),*p,*v,*end; int length=0,type=0,loc=0,fields=0;
    if(!e) return 0;
    *e=0;
    if(e-s<13||strncmp(s,"HSML/1.0 ",9)||s[9]<'1'||s[9]>'5'||s[10]<'0'||s[10]>'9'||s[11]<'0'||s[11]>'9'||s[12]!=' ') return 0;
    h->status=(s[9]-'0')*100+(s[10]-'0')*10+s[11]-'0';
    for(p=s+13;*p;p++) if((unsigned char)*p<32||(unsigned char)*p>=127) return 0;
    s=e+2;
    while((e=strstr(s,"\r\n"))!=NULL) {
        if(e==s) return length==1&&type==1;
        *e=0;
        if(++fields>100||(v=strchr(s,':'))==NULL||v==s) return 0;
        for(p=s;p<v;p++) if(!hsml_token((unsigned char)*p)) return 0;
        *v++=0;
        for(p=v;*p;p++) if(((unsigned char)*p<32&&*p!='\t')||(unsigned char)*p>=127) return 0;
        while(*v==' '||*v=='\t') v++;
        end=v+strlen(v); while(end>v&&(end[-1]==' '||end[-1]=='\t')) *--end=0;
        if(!strcasecmp(s,"Content-Length")) {
            if(++length!=1||!*v) return 0;
            for(p=v;*p;p++) {
                unsigned d=(unsigned char)*p-'0';
                if(d>9||h->length>(SOURCE_LIMIT-d)/10) return 0;
                h->length=h->length*10+d;
            }
        } else if(!strcasecmp(s,"Content-Type")) {
            if(++type!=1||!*v||strlen(v)>=sizeof h->type) return 0;
            strcpy(h->type,v);
        } else if(!strcasecmp(s,"Location")) {
            if(++loc!=1||!*v||strlen(v)>URL_LIMIT||!hsml_safe_field(v)) return 0;
            strcpy(h->location,v);
        } else if(!strcasecmp(s,"Transfer-Encoding")||!strcasecmp(s,"Content-Encoding")) return 0;
        s=e+2;
    }
    return 0;
}
/* Construct and parse native HSML framing directly. libcurl CONNECT_ONLY
 * is used as a TCP connection helper, not as an HTTP protocol adapter.
 * Header/body transfer uses the same absolute deadline; one request per
 * connection. Detect extra bytes in received chunks, not bytes arriving
 * after the declared response has already been accepted.
 */
static int hsml_request(const char *url,Resource *out,HsmlHeader *h,char *err,size_t n,const Submission *payload) {
    CURLU *u=NULL; CURL *c=NULL; CURLcode rc; CURLUcode urc;
    char *host=NULL,*port=NULL,*path=NULL,*query=NULL,*tcp=NULL;
    char request[HSML_HEADER_MAX],header[HSML_HEADER_MAX+1],buf[8192];
    char curlerr[CURL_ERROR_SIZE]={0}; Buffer body={0}; curl_socket_t fd=CURL_SOCKET_BAD;
    size_t used=0,sent=0,got=0,i; int reqn,parsed=0,ok=0; int64_t until;
    int secure=hsml_tls(url);
    const char *default_port=secure?HSMLS_PORT:HSML_PORT;
    message(err,n,"invalid HSML URL");
    u=curl_url();
    if(!u||!hsml(url)||curl_url_set(u,CURLUPART_URL,url,HSML_URL_FLAGS)!=CURLUE_OK||
       curl_url_get(u,CURLUPART_HOST,&host,0)!=CURLUE_OK||!hsml_safe_field(host)||
       curl_url_get(u,CURLUPART_PATH,&path,0)!=CURLUE_OK||!hsml_safe_field(path)||path[0]!='/'||path[1]=='/') goto done;
    urc=curl_url_get(u,CURLUPART_PORT,&port,0);
    if(urc!=CURLUE_OK&&urc!=CURLUE_NO_PORT) goto done;
    if(port&&(!strcmp(port,"0")||!hsml_safe_field(port))) goto done;
    urc=curl_url_get(u,CURLUPART_QUERY,&query,0);
    if(urc!=CURLUE_OK&&urc!=CURLUE_NO_QUERY) goto done;
    if(query&&!hsml_safe_field(query)) goto done;
    if(strlen(path)+(query?strlen(query)+1:0)>HSML_TARGET_MAX) {
        message(err,n,"HSML target exceeds 4096 bytes");
        goto done;
    }
    /* Request target is origin-form. Fragment stays entirely client-side. */
    if(payload) reqn=snprintf(request,sizeof request,"POST %s%s%s HSML/1.0\r\nHost: %s:%s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",path,query?"?":"",query?query:"",host,port?port:default_port,payload->type,payload->length);
    else reqn=snprintf(request,sizeof request,"GET %s%s%s HSML/1.0\r\nHost: %s:%s\r\nConnection: close\r\n\r\n",path,query?"?":"",query?query:"",host,port?port:default_port);
    if(reqn<0||(size_t)reqn>=sizeof request) goto done;
    /* The temporary URL tells libcurl which connection setup to perform.
     * https asks for a TLS handshake with the URL host as the certificate
     * identity and SNI name; no HTTP request is ever sent. Preserve the
     * original native URL for navigation and the native request for I/O. */
    if(curl_url_set(u,CURLUPART_SCHEME,secure?"https":"http",0)!=CURLUE_OK||curl_url_set(u,CURLUPART_PORT,port?port:default_port,0)!=CURLUE_OK||curl_url_get(u,CURLUPART_URL,&tcp,0)!=CURLUE_OK) goto done;
    c=curl_easy_init(); if(!c) { message(err,n,"cannot initialize libcurl"); goto done; }
#define HSET(option,value) do { if(curl_easy_setopt(c,option,value)!=CURLE_OK) { message(err,n,"libcurl option failed: " #option); goto done; } } while(0)
    HSET(CURLOPT_URL,tcp); HSET(CURLOPT_CONNECT_ONLY,1L); HSET(CURLOPT_PROXY,"");
    if(secure) {
        /* Verify both the certificate chain and the exact URL identity.
         * The CA override is chosen by the local operator, never a page.
         * No insecure switch, TOFU, TLS downgrade, or protocol fallback.
         * Disable HTTP ALPN: HSML is the application protocol on this port. */
        const char *ca=getenv("HSML_CA_FILE");
        HSET(CURLOPT_SSL_VERIFYPEER,1L);
        HSET(CURLOPT_SSL_VERIFYHOST,2L);
        HSET(CURLOPT_SSLVERSION,(long)CURL_SSLVERSION_TLSv1_2);
        HSET(CURLOPT_SSL_ENABLE_ALPN,0L);
        HSET(CURLOPT_HTTP_VERSION,(long)CURL_HTTP_VERSION_1_1);
        if(ca&&*ca) HSET(CURLOPT_CAINFO,ca);
    }
    HSET(CURLOPT_CONNECTTIMEOUT,10L); HSET(CURLOPT_TIMEOUT,30L); HSET(CURLOPT_NOSIGNAL,1L);
    HSET(CURLOPT_NOPROGRESS,0L);
    HSET(CURLOPT_XFERINFOFUNCTION,transfer_progress);
    HSET(CURLOPT_ERRORBUFFER,curlerr);
    rc=curl_easy_perform(c);
    if(rc!=CURLE_OK) { message(err,n,curlerr[0]?curlerr:curl_easy_strerror(rc)); goto done; }
    if(curl_easy_getinfo(c,CURLINFO_ACTIVESOCKET,&fd)!=CURLE_OK||fd==CURL_SOCKET_BAD||(until=hsml_clock())<0) {
        message(err,n,"HSML connection unavailable");
        goto done;
    }
    until+=30000;
    message(err,n,"HSML transfer timed out or was interrupted");
    while(sent<(size_t)reqn) {
        size_t count=0;
        if(!hsml_active(until)) goto done;
        rc=curl_easy_send(c,request+sent,(size_t)reqn-sent,&count);
        if(rc==CURLE_AGAIN) {
            if(!hsml_wait(fd,POLLOUT,until)) goto done;
            continue;
        }
        if(rc!=CURLE_OK||!count) { message(err,n,"HSML send failed"); goto done; }
        sent+=count;
    }
    if(payload) { size_t length=payload->length; sent=0;
        while(sent<length) { size_t count=0;
            if(!hsml_active(until)) goto done;
            rc=curl_easy_send(c,payload->data+sent,length-sent,&count);
            if(rc==CURLE_AGAIN) {
                if(!hsml_wait(fd,POLLOUT,until)) goto done;
                continue;
            }
            if(rc!=CURLE_OK||!count) {
                message(err,n,"HSML submission send failed");
                goto done;
            }
            sent+=count;
        }
    }
    /* Until framing is known, collect only header bytes. After it is known,
     * accept exactly the declared body length; discard bounded error/redirect
     * bodies rather than handing them to the renderer.
     */
    while(!parsed||body.used<h->length) {
        size_t start=0;
        /* Read before polling: the TLS library may already hold decrypted
         * bytes even when the kernel socket has nothing left to read. */
        if(!hsml_active(until)) goto done;
        rc=curl_easy_recv(c,buf,sizeof buf,&got);
        if(rc==CURLE_AGAIN) {
            if(!hsml_wait(fd,POLLIN,until)) goto done;
            continue;
        }
        if(rc!=CURLE_OK||!got) { message(err,n,"incomplete HSML response"); goto done; }
        if(!parsed) {
            for(i=0;i<got;i++) {
                if(used>=HSML_HEADER_MAX||!buf[i]||(buf[i]=='\n'&&(!used||header[used-1]!='\r'))||(used&&header[used-1]=='\r'&&buf[i]!='\n')) {
                    message(err,n,"invalid HSML response header");
                    goto done;
                }
                header[used++]=buf[i];
                if(used>=4&&!memcmp(header+used-4,"\r\n\r\n",4)) {
                    header[used]=0;
                    if(!hsml_header(header,h)) {
                        message(err,n,"invalid HSML/1.0 response or content length");
                        goto done;
                    }
                    parsed=1; start=i+1; break;
                }
            }
            if(!parsed) continue;
            if(h->status==200||(payload&&h->status==201)) {
                if((!mime(h->type,"text/hsml")&&!mime(h->type,"text/plain"))||!utf8_charset(h->type)) {
                    message(err,n,"unsupported HSML document media type or charset");
                    goto done;
                }
                body.cap=h->length+1; body.buf=xmalloc(body.cap); body.buf[0]=0;
            }
        }
        if(got-start>h->length-body.used) {
            message(err,n,"HSML response exceeds declared length");
            goto done;
        }
        if(body.buf) {
            if(!append(&body,buf+start,got-start)) {
                message(err,n,"invalid HSML document bytes");
                goto done;
            }
        }
        else body.used+=got-start; /* bounded discard of error/redirect body */
    }
    if(h->status!=200&&!(payload&&h->status==201)) { ok=1; goto done; }
    out->source=body.buf?body.buf:dupstr(""); body.buf=NULL;
    out->url=dupstr(url); out->remote=1; out->plain=mime(h->type,"text/plain"); ok=1;
 done:
    free(body.buf); if(c) curl_easy_cleanup(c); if(u) curl_url_cleanup(u);
    curl_free(host); curl_free(port); curl_free(path); curl_free(query); curl_free(tcp);
    return ok;
#undef HSET
}
/* Only ordinary retrieval follows native redirects, and only within the
 * native schemes; never downgrade HSMLS to HSML. Resolve relative
 * locations against the current request.
 * Form submissions take the separate no-redirect path below.
 */
static int read_hsml(const char *url,Resource *out,char *err,size_t n) {
    char *current=dupstr(url); int i,ok=0;
    for(i=0;i<=5;i++) {
        HsmlHeader h={0};
        if(!hsml_request(current,out,&h,err,n,NULL)) break;
        if(h.status==200) { ok=1; break; }
        if((h.status==301||h.status==302||h.status==303||h.status==307||h.status==308)&&h.location[0]) {
            Resource base={0}; char *next;
            base.remote=1; base.url=current;
            next=resolve(&base,h.location,err,n);
            if(!next||!hsml(next)||(hsml_tls(current)&&!hsml_tls(next))||i==5) {
                free(next);
                message(err,n,"invalid HSML redirect, downgrade or redirect limit");
                break;
            }
            /* Strip fragments before the next request, matching the HTTP path. */
            { char *hash=strchr(next,'#'); if(hash) *hash=0; }
            free(current); current=next; continue;
        }
        snprintf(err,n,"HSML status %d",h.status); break;
    }
    free(current); return ok;
}
int retrieve(const char *url,Resource *out,char *err,size_t n) {
    memset(out,0,sizeof *out);
    if(!validurl(url)) {
        message(err,n,"invalid or overlong destination");
        return 0;
    }
    if(hsml(url)) return read_hsml(url,out,err,n);
    if(http(url)) return read_remote(url,out,err,n,0,NULL);
    if(scheme(url)) { message(err,n,"unsupported URL scheme"); return 0; }
    return read_local(url,out,err,n);
}
/* Explicit submission: never follow a redirect or replay POST automatically.
 * Plaintext destinations are allowed only on literal loopback. */
/* Check the final resolved destination before review and again at send.
 * Plaintext is permitted only for literal loopback in this alpha; this
 * is a development policy, not authentication of the local recipient.
 */
int form_destination_allowed(const char *url,char *err,size_t n) {
    CURLU *u=curl_url(); char *host=NULL,*proto=NULL,*path=NULL,*query=NULL; int allowed=0;
    if(u&&validurl(url)&&curl_url_set(u,CURLUPART_URL,url,HSML_URL_FLAGS)==CURLUE_OK&&
       curl_url_get(u,CURLUPART_HOST,&host,0)==CURLUE_OK&&curl_url_get(u,CURLUPART_SCHEME,&proto,0)==CURLUE_OK)
        allowed=eq(proto,"https")||eq(proto,"hsmls")||((eq(proto,"http")||eq(proto,"hsml"))&&(!strcmp(host,"127.0.0.1")||!strcmp(host,"[::1]")));
    if(!allowed) message(err,n,"Forms require HSMLS, HTTPS or literal loopback (127.0.0.1 / [::1]) in this alpha");
    else if(eq(proto,"hsml")||eq(proto,"hsmls")) {
        CURLUcode qrc=curl_url_get(u,CURLUPART_QUERY,&query,0);
        if(curl_url_get(u,CURLUPART_PATH,&path,0)!=CURLUE_OK||
           (qrc!=CURLUE_OK&&qrc!=CURLUE_NO_QUERY)||!hsml_safe_field(path)||path[0]!='/'||path[1]=='/'||
           (query&&!hsml_safe_field(query))||strlen(path)+(query?strlen(query)+1:0)>HSML_TARGET_MAX) {
            allowed=0; message(err,n,"Invalid or overlong HSML form target (4096 byte limit)");
        }
    }
    curl_free(host);
    curl_free(proto);
    curl_free(path);
    curl_free(query);
    if(u) curl_url_cleanup(u);
    return allowed;
}
/* Do not automatically replay a submission. Successful POST responses
 * are marked for the UI; a lost reply is not proof that storage failed.
 */
/* A remote plaintext page can be modified in transit, including its form
 * action. Do not allow it to solicit submissions even to an HTTPS target.
 * A public page also cannot submit to a literal loopback service. Local
 * files and loopback development pages retain the explicit review path.
 * This is not a general private-network filter or a DNS-rebinding defense. */
int form_source_allowed(const Resource *source,const char *dest,char *err,size_t n) {
    CURLU *u=NULL,*d=NULL; int ok=0,local;
    if(!source->remote) return 1;
    message(err,n,"Cannot validate form source");
    u=curl_url(); d=curl_url();
    if(!u||!d||curl_url_set(u,CURLUPART_URL,source->url,HSML_URL_FLAGS)!=CURLUE_OK||
       curl_url_set(d,CURLUPART_URL,dest,HSML_URL_FLAGS)!=CURLUE_OK) goto done;
    local=loopback(u);
    if(!local&&!encrypted(source->url)) {
        message(err,n,"Forms disabled on non-loopback plaintext documents"); goto done;
    }
    /* An authenticated page must not send its form over plaintext,
     * even if the target is a literal loopback development service. */
    if(encrypted(source->url)&&!encrypted(dest)) {
        message(err,n,"Encrypted forms cannot downgrade to plaintext"); goto done;
    }
    if(!local&&loopback(d)) {
        message(err,n,"Remote documents cannot submit to loopback services");
        goto done;
    }
    ok=1;
 done:
    if(u) curl_url_cleanup(u);
    if(d) curl_url_cleanup(d);
    return ok;
}
int retrieve_form(const char *url,const Submission *body,Resource *out,char *err,size_t n) {
    int ok=0;
    memset(out,0,sizeof *out);
    if(!form_destination_allowed(url,err,n)) return 0;
    if(hsml(url)) { HsmlHeader h={0};
        if(!hsml_request(url,out,&h,err,n,body)) return 0;
        if(h.status==200||(body&&h.status==201)) ok=1;
        else snprintf(err,n,"HSML status %d (no redirect or retry)",h.status);
    } else ok=read_remote(url,out,err,n,1,body);
    if(ok) out->posted=body!=NULL;
    return ok;
}
void resource_free(Resource *r) { free(r->source); free(r->url); memset(r,0,sizeof *r); }
static int hex(unsigned char c) {
    if(c>='0'&&c<='9') return c-'0';
    if(c>='a'&&c<='f') return c-'a'+10;
    if(c>='A'&&c<='F') return c-'A'+10;
    return -1;
}
static char *unescape_path(const char *s,size_t n) {
    size_t i,j=0; char *d=xmalloc(n+1);
    for(i=0;i<n;i++) {
        unsigned char c=(unsigned char)s[i];
        if(c=='%'&&i+2<n&&hex((unsigned char)s[i+1])>=0&&hex((unsigned char)s[i+2])>=0) {
            c=(unsigned char)(16*hex((unsigned char)s[i+1])+hex((unsigned char)s[i+2]));
            i+=2;
        }
        if(c<32||c==127||c=='#') {
            free(d);
            return NULL;
        }
        d[j++]=(char)c;
    }
    d[j]=0;
    return d;
}
/* Let libcurl resolve remote URL syntax, then enforce the protocol
 * allowlist. Local paths have separate percent decoding; remote markup
 * never resolves directly into a local filesystem pathname.
 */
char *resolve(const Resource *r,const char *target,char *err,size_t n) {
    char *result=NULL;
    if(!validurl(target)) { message(err,n,"invalid link destination"); return NULL; }
    if(http(target)||hsml(target)||r->remote) {
        CURLU *u=curl_url(); char *v=NULL,*proto=NULL;
        if(u&&
           (!r->remote||curl_url_set(u,CURLUPART_URL,r->url,
               HSML_URL_FLAGS)==CURLUE_OK)&&
           curl_url_set(u,CURLUPART_URL,target,
               HSML_URL_FLAGS)==CURLUE_OK&&
           curl_url_get(u,CURLUPART_SCHEME,&proto,0)==CURLUE_OK&&
           (eq(proto,"http")||eq(proto,"https")||eq(proto,"hsml")||eq(proto,"hsmls"))&&
           curl_url_get(u,CURLUPART_URL,&v,0)==CURLUE_OK&&validurl(v))
            result=dupstr(v);
        curl_free(v); curl_free(proto); if(u) curl_url_cleanup(u);
        if(!result) message(err,n,"only HTTP(S) or HSML(S) links are allowed from network documents");
        return result;
    }
    if(scheme(target)||!strncmp(target,"//",2)) { message(err,n,"unsupported local link scheme"); return NULL; }
    {
        const char *hash=strchr(target,'#');
        size_t pathlen=hash?(size_t)(hash-target):strlen(target),base=0,len;
        char *path;
        if(!pathlen) path=dupstr(r->url); else path=unescape_path(target,pathlen);
        if(!path) { message(err,n,"invalid escaped local path"); return NULL; }
        if(pathlen&&*path!='/') {
            const char *slash=strrchr(r->url,'/');
            if(slash) base=(size_t)(slash-r->url+1);
        }
        len=base+strlen(path)+(hash?strlen(hash):0);
        if(len>URL_LIMIT) {
            free(path);
            message(err,n,"resolved link too long");
            return NULL;
        }
        result=xmalloc(len+1);
        memcpy(result,r->url,base);
        strcpy(result+base,path);
        if(hash) strcat(result,hash);
        free(path);
    }
    return result;
}
