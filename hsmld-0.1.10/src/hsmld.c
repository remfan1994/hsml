/* HSML SOURCE TOUR: Start at main for authority and worker creation.
 * Follow serve -> read_request -> parse_request -> decode_path.
 * GET/HEAD: open_document and send_all. POST: receive_form, save_form,
 * spool_room and save_form_locked. The server does not parse markup.
 * See ../AUDIT-TOUR.txt and ../SOURCE-MAP.txt for review routes.
 */
/* hsmld: a small HSML server for human-written documents. */
#define _POSIX_C_SOURCE 200809L
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <fcntl.h>
#include <dirent.h>
#include <signal.h>
#include <unistd.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/pem.h>

/* Server-wide resource policy. The limits constrain one request, one
 * worker, and the shared submission spool separately. A bounded worker
 * count limits concurrent request buffers and open connections.
 */
#define VERSION "0.1.10"
#define HSML_PORT "48780"
#define HSMLS_PORT "48781"
#define HEADER_MAX 16384
#define FORM_MAX 65536
#define MULTIPART_MAX (1024u * 1024u)
#define PART_MAX 2048
#define PART_HEADER_MAX 16384
#define MULTIPART_TYPE "multipart/form-data; boundary="
#define FORM_TYPE "application/x-www-form-urlencoded"
#define FORM_PATH "/submit"
#define SPOOL_LOCK ".hsmld-lock"
#define SPOOL_BYTES_DEFAULT (64 * 1024 * 1024)
#define SPOOL_FILES_DEFAULT 1024
#define TARGET_MAX 4096
#define HEADER_COUNT_MAX 100
#define CHILD_MAX 64
#define FILE_MAX ((uintmax_t)256 * 1024 * 1024)
#define WARNING "Killing cows is wrong because cows aren't killers.  https://bloodguiltcurse.net has the Bible study of the bloodshed of the innocent."

/* A request owns the optional body allocated after framing validation.
 * target preserves the wire path/query; path is the decoded pathname
 * used for filesystem access. body is length-delimited, not a C string.
 */
struct request {
    char target[TARGET_MAX+1];
    char path[TARGET_MAX+1];
    int head, post, trailing;
    char boundary[71];
    size_t length;
    char *body;
};
/* One connection belongs to one worker. A non-NULL tls object means all
 * request and response bytes pass through the verified TLS record layer.
 * Document and spool file descriptors never pass through these helpers. */
struct connection { int fd; SSL *tls; };
static volatile sig_atomic_t stopping;
static pid_t children[CHILD_MAX];
static int read_seconds = 10, write_seconds = 30, quiet = 0;
/* No write capability unless an administrator explicitly opens this directory. */
static int spool = -1, spool_lock = -1;
static int spool_bytes = SPOOL_BYTES_DEFAULT, spool_files = SPOOL_FILES_DEFAULT;

/* The parent does all bookkeeping in its normal loop. SIGCHLD merely
 * wakes pselect so reap can collect completed workers; no wait or I/O
 * is performed in the signal handler.
 */
static void stop_signal(int sig) { (void)sig; stopping = 1; }
static void child_signal(int sig) { (void)sig; }
static int set_handler(int sig, void (*handler)(int)) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = handler;
    sigemptyset(&sa.sa_mask);
    return sigaction(sig, &sa, NULL);
}
static int nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL);
    return flags < 0 ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}
static int64_t now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return -1;
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static int64_t deadline(int sec) {
    int64_t n = now_ms();
    return n < 0 ? 0 : n + (int64_t)sec * 1000;
}
/* Absolute deadlines, not a new timeout for each byte. */
static int ready(int fd, short events, int64_t until) {
    struct pollfd p = {fd, events, 0};
    for (;;) {
        int64_t n = now_ms(), left;
        int rc;
        if (n < 0) return -1;
        left = until - n;
        if (left <= 0) { errno = ETIMEDOUT; return 0; }
        rc = poll(&p, 1, left > INT_MAX ? INT_MAX : (int)left);
        if (rc < 0 && errno == EINTR) continue;
        if (rc == 0) errno = ETIMEDOUT;
        if (rc <= 0) return rc;
        if (p.revents & POLLNVAL) { errno = EBADF; return -1; }
        return 1; /* read/write handles EOF, hangup or error */
    }
}
/* Callers clear the error queue and call SSL_get_error immediately after
 * a failed TLS operation, in the same thread. WANT_READ and WANT_WRITE
 * can occur during either direction of I/O; honor the library's choice.
 * A deadline covers all retries, including partial TLS records. */
static int tls_ready(struct connection *c, int why, int64_t until) {
    if (why == SSL_ERROR_WANT_READ) return ready(c->fd, POLLIN, until);
    if (why == SSL_ERROR_WANT_WRITE) return ready(c->fd, POLLOUT, until);
    if (why == SSL_ERROR_SYSCALL && errno == EINTR) return 1;
    errno = EIO;
    return -1;
}
/* A TLS listener never serves plaintext if the handshake fails. The
 * handshake consumes the same absolute deadline as the request read. */
static int tls_accept(struct connection *c, SSL_CTX *context, int64_t until) {
    c->tls = SSL_new(context);
    if (!c->tls || SSL_set_fd(c->tls, c->fd) != 1) return -1;
    for (;;) {
        int rc;
        int64_t now = now_ms();
        if (now < 0 || now >= until) return -1;
        ERR_clear_error();
        errno = 0;
        rc = SSL_accept(c->tls);
        if (rc == 1) return 0;
        if (tls_ready(c, SSL_get_error(c->tls, rc), until) <= 0) return -1;
    }
}
/* Try I/O before polling: TLS can already have a decrypted record in
 * memory. The plaintext path uses the same deadlines and short reads.
 * Return -1 with ETIMEDOUT when the absolute deadline expires. */
static ssize_t connection_read(struct connection *c, void *data, size_t len,
                               int64_t until) {
    for (;;) {
        ssize_t n;
        int64_t now = now_ms();
        if (now < 0 || now >= until) { errno = ETIMEDOUT; return -1; }
        if (c->tls) {
            int rc, why;
            ERR_clear_error();
            errno = 0;
            rc = SSL_read(c->tls, data, (int)len); /* all buffers <= 1 MiB */
            if (rc > 0) return rc;
            why = SSL_get_error(c->tls, rc);
            if (why == SSL_ERROR_ZERO_RETURN) return 0;
            if (tls_ready(c, why, until) <= 0) return -1;
            continue;
        }
        n = read(c->fd, data, len);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (ready(c->fd, POLLIN, until) <= 0) return -1;
            continue;
        }
        return n;
    }
}
/* Write all bytes or fail; retry a TLS WANT with exactly the same
 * pointer and length, as required by SSL_write. No unbounded waits. */
static int send_all(struct connection *c, const void *data, size_t len, int64_t until) {
    const unsigned char *p = data;
    while (len) {
        ssize_t n;
        int64_t now = now_ms();
        if (now < 0 || now >= until) return -1;
        if (c->tls) {
            ERR_clear_error();
            errno = 0;
            n = SSL_write(c->tls, p, (int)len);
            if (n <= 0) {
                if (tls_ready(c, SSL_get_error(c->tls, (int)n), until) <= 0) return -1;
                continue;
            }
        } else {
            n = write(c->fd, p, len);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                if (ready(c->fd, POLLOUT, until) <= 0) return -1;
                continue;
            }
            if (n <= 0) return -1;
        }
        p += n; len -= (size_t)n;
    }
    return 0;
}
/* Send close_notify if possible, but never wait for the peer to close
 * its side. A separate one-second deadline bounds a final alert. */
static void tls_close(struct connection *c) {
    int64_t until = deadline(1);
    if (!c->tls) return;
    if (SSL_is_init_finished(c->tls)) {
        for (;;) {
            int rc;
            int64_t now = now_ms();
            if (now < 0 || now >= until) break;
            ERR_clear_error();
            errno = 0;
            rc = SSL_shutdown(c->tls);
            if (rc >= 0 || tls_ready(c, SSL_get_error(c->tls, rc), until) <= 0) break;
        }
    }
    SSL_free(c->tls);
    c->tls = NULL;
}
static int is_token(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || (c && strchr("!#$%&'*+-.^_`|~", c) != NULL);
}
static int hexval(unsigned char c) {
    if (c >= '0' && c <= '9') return c-'0';
    if (c >= 'a' && c <= 'f') return c-'a'+10;
    if (c >= 'A' && c <= 'F') return c-'A'+10;
    return -1;
}
/* No encoded separators, dot segments, hidden entries or controls.
 * Decode exactly once; openat walks the resulting names, never a URL. */
static int decode_path(struct request *r) {
    const unsigned char *p = (const unsigned char *)r->target;
    size_t out = 0, start = 1, i;
    if (*p != '/' || p[1] == '/') return 400;
    for (i=0; p[i]; ++i) {
        if (p[i] <= 32 || p[i] >= 127 || p[i] == '#' || p[i] == '\\') return 400;
    }
    while (*p && *p != '?') {
        unsigned char c = *p++;
        if (c == '%') {
            int a, b;
            if (!p[0] || !p[1]) return 400;
            a = hexval(p[0]); b = hexval(p[1]);
            if (a < 0 || b < 0) return 400;
            c = (unsigned char)(a*16+b); p += 2;
            if (c == '/' || c == '\\') return 400;
        }
        if (c < 32 || c == 127 || c == '\\' || out >= TARGET_MAX) return 400;
        r->path[out++] = (char)c;
    }
    r->path[out] = '\0';
    r->trailing = out && r->path[out-1] == '/';
    for (i=1; i<=out; ++i) {
        if (i == out || r->path[i] == '/') {
            size_t n = i-start;
            if (!n && i != out) return 400;
            if (n && r->path[start] == '.') return 403;
            start = i+1;
        }
    }
    return 0;
}
/* Parse one request in place. Only an explicitly enabled POST endpoint
 * accepts a bounded body; no transfer coding or persistent connections. */
/* Restricted, unambiguous MIME boundary token (also accepts quoted form). */
static int multipart_boundary(const char *v, char out[71]) {
    size_t n, i; int quoted;
    if (strncasecmp(v, MULTIPART_TYPE, sizeof MULTIPART_TYPE-1)) return 0;
    v += sizeof MULTIPART_TYPE-1;
    quoted = *v == '"'; if (quoted) ++v;
    n = strlen(v);
    if (quoted) { if (!n || v[n-1] != '"') return 0; --n; }
    if (!n || n > 70) return 0;
    for (i=0; i<n; ++i) {
        unsigned char c = (unsigned char)v[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')) return 0;
    }
    memcpy(out, v, n); out[n] = 0; return 1;
}
/* Validate a complete header in place before allocating any request body.
 * Return zero on success or the response status to send on rejection.
 * Only GET/HEAD and explicitly enabled POST /submit are accepted.
 * Host is syntax-checked but never used as a filesystem or routing key.
 */
static int parse_request(char *buf, struct request *r) {
    char *line, *end, *method, *target, *version, *colon, *v, *tail, *p;
    int host = 0, length = 0, content_type = 0, form_type = 0, fields = 0, method_ok;
    end = strstr(buf, "\r\n");
    if (!end) return 400;
    *end = '\0'; line = end+2;
    method = buf; target = strchr(method, ' ');
    if (!target || target == method) return 400;
    *target++ = '\0';
    version = strchr(target, ' ');
    if (!version || version == target) return 400;
    *version++ = '\0';
    for (p=method; *p; ++p) if (!is_token((unsigned char)*p)) return 400;
    r->head = strcmp(method, "HEAD") == 0;
    r->post = strcmp(method, "POST") == 0;
    method_ok = r->head || strcmp(method, "GET") == 0 || (r->post && spool >= 0);
    if (strcmp(version, "HSML/1.0")) return 505;
    if (strlen(target) > TARGET_MAX) return 414;
    memcpy(r->target, target, strlen(target)+1);
    while (*line) {
        end = strstr(line, "\r\n");
        if (!end) return 400;
        if (end == line) break;
        *end = '\0';
        if (++fields > HEADER_COUNT_MAX) return 431;
        colon = strchr(line, ':');
        if (!colon || colon == line) return 400;
        for (p=line; p<colon; ++p) if (!is_token((unsigned char)*p)) return 400;
        *colon = '\0'; v = colon+1;
        for (p=v; *p; ++p) {
            unsigned char c = (unsigned char)*p;
            if ((c < 32 && c != '\t') || c >= 127) return 400;
        }
        while (*v == ' ' || *v == '\t') ++v;
        tail = v+strlen(v);
        while (tail > v && (tail[-1] == ' ' || tail[-1] == '\t')) *--tail = '\0';
        if (!strcasecmp(line, "Host")) {
            if (++host != 1 || !*v) return 400;
            /* We do not use Host to route requests or construct redirects. */
            for (p=v; *p; ++p) {
                unsigned char c = (unsigned char)*p;
                if (c <= 32 || c >= 127 || strchr(",/\\@?#", c)) return 400;
            }
        } else if (!strcasecmp(line, "Transfer-Encoding")) return 400;
        else if (!strcasecmp(line, "Content-Length")) {
            if (++length != 1 || !*v) return 400;
            for (p=v; *p; ++p) {
                if (*p < '0' || *p > '9') return 400;
                /* Accumulate only while bounded, including on 32-bit systems. */
                if (r->length > (MULTIPART_MAX-(unsigned)(*p-'0'))/10)
                    return r->post && spool >= 0 ? 413 : 400;
                r->length = r->length*10+(unsigned)(*p-'0');
            }
        } else if (!strcasecmp(line, "Content-Type")) {
            if (++content_type != 1) return 400;
            form_type = !strcasecmp(v, FORM_TYPE) || multipart_boundary(v, r->boundary);
        } else if (!strcasecmp(line, "Content-Encoding")) {
            /* No compressed request bodies. */
            if (r->post) return 415;
        } else if (!strcasecmp(line, "Expect")) return 417;
        line = end+2;
    }
    if (host != 1) return 400;
    if (!r->post && r->length) return 400;
    if (!method_ok) return 405;
    if (r->post) {
        int status = decode_path(r);
        if (status) return status;
        if (strcmp(r->target, FORM_PATH)) return 405;
        if (!length) return 411;
        if (!form_type) return 415;
        if (!*r->boundary && r->length > FORM_MAX) return 413;
        return 0;
    }
    return decode_path(r);
}
/* Read a bounded header incrementally; scan each header byte once for
 * CRLF and the blank line. Read exactly the declared POST body under
 * the same deadline. Surplus bytes in the final buffered read are
 * rejected; delayed bytes are not awaited. One request per connection.
 */
static int read_request(struct connection *c, struct request *r, int64_t until) {
    char buf[HEADER_MAX+1];
    size_t used = 0, scan = 0;
    while (used < HEADER_MAX) {
        ssize_t n;
        n = connection_read(c, buf+used, HEADER_MAX-used, until);
        if (n < 0 && errno == ETIMEDOUT) return 408;
        if (n <= 0) return used ? 400 : -1;
        used += (size_t)n;
        for (; scan < used; ++scan) {
            if (!buf[scan]) return 400;
            if (buf[scan] == '\n' && (scan == 0 || buf[scan-1] != '\r')) return 400;
            if (scan && buf[scan-1] == '\r' && buf[scan] != '\n') return 400;
            if (scan >= 3 && !memcmp(buf+scan-3, "\r\n\r\n", 4)) {
                size_t extra = used-(scan+1), got;
                int status;
                /* Terminate at the blank line, not at the first body byte. */
                buf[scan-1] = '\0';
                status = parse_request(buf, r);
                if (status) return status;
                if (extra > r->length) return 400;
                if (!r->post) return 0;
                /* One extra byte detects surplus data in the final read.
                 * Do not wait for EOF: clients wait for the response. */
                r->body = malloc(r->length+1);
                if (!r->body) return 500;
                memcpy(r->body, buf+scan+1, extra);
                got = extra;
                /* Header and body share the same absolute read deadline. */
                while (got < r->length) {
                    ssize_t part;
                    part = connection_read(c, r->body+got, r->length-got+1, until);
                    if (part < 0 && errno == ETIMEDOUT) return 408;
                    if (part <= 0) return 400;
                    got += (size_t)part;
                    if (got > r->length) return 400;
                }
                return 0;
            }
        }
    }
    return 431;
}
static const char *reason(int status) {
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 301: return "Moved Permanently";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 411: return "Length Required";
    case 413: return "Content Too Large";
    case 414: return "URI Too Long";
    case 415: return "Unsupported Media Type";
    case 417: return "Expectation Failed";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    case 505: return "HSML Version Not Supported";
    case 507: return "Insufficient Storage";
    default: return "Error";
    }
}
static int send_headers(struct connection *c, int status,
                        const char *type, uintmax_t size, const char *location,
                        int form_endpoint,
                        int64_t until) {
    char buf[TARGET_MAX+1024], date[80];
    time_t t = time(NULL);
    struct tm tm;
    int n;
    if (!gmtime_r(&t, &tm) || !strftime(date, sizeof date, "%a, %d %b %Y %H:%M:%S GMT", &tm)) return -1;
    n = snprintf(buf, sizeof buf,
        "HSML/1.0 %d %s\r\nDate: %s\r\nServer: hsmld/" VERSION "\r\n"
        "Content-Type: %s\r\nContent-Length: %" PRIuMAX "\r\nConnection: close\r\n"
        "Cache-Control: no-cache\r\n%s%s%s%s\r\n",
        status, reason(status), date, type, size,
        status == 405 ? (form_endpoint ? "Allow: GET, HEAD, POST\r\n" : "Allow: GET, HEAD\r\n") : "",
        location ? "Location: " : "", location ? location : "", location ? "\r\n" : "");
    if (n < 0 || (size_t)n >= sizeof buf) return -1;
    return send_all(c, buf, (size_t)n, until);
}
static void log_response(int status, uintmax_t size, int ok) {
    char line[128];
    int n;
    if (quiet) return;
    n = snprintf(line, sizeof line, "hsmld: %d (%" PRIuMAX " body bytes%s)\n", status, size,
                 ok ? "" : ", incomplete response");
    if (n > 0 && (size_t)n < sizeof line) (void)write(STDERR_FILENO, line, (size_t)n);
}
static void error_response(struct connection *c, const struct request *r, int status, const char *loc) {
    char body[128];
    int n = snprintf(body, sizeof body, "%d %s\n", status, reason(status));
    int64_t until = deadline(write_seconds);
    int ok = n > 0 && (size_t)n < sizeof body &&
        send_headers(c, status, "text/plain; charset=UTF-8", (uintmax_t)n, loc, spool >= 0 && !strcmp(r->target, FORM_PATH), until) == 0;
    if (ok && !r->head) ok = send_all(c, body, (size_t)n, until) == 0;
    log_response(status, r->head ? 0 : (uintmax_t)n, ok);
}
static const char *mime(const char *name) {
    static const struct { const char *ext, *type; } map[] = {
        {".hsml", "text/hsml; charset=UTF-8"}, {".html", "text/hsml; charset=UTF-8"},
        {".htm", "text/hsml; charset=UTF-8"}, {".txt", "text/plain; charset=UTF-8"},
        {".md", "text/plain; charset=UTF-8"}, {".vtt", "text/vtt; charset=UTF-8"},
        {".png", "image/png"}, {".jpg", "image/jpeg"}, {".jpeg", "image/jpeg"},
        {".gif", "image/gif"}, {".webp", "image/webp"}, {".ico", "image/x-icon"},
        {".svg", "image/svg+xml"}, {".avif", "image/avif"},
        {".mp3", "audio/mpeg"}, {".ogg", "audio/ogg"}, {".oga", "audio/ogg"},
        {".wav", "audio/wav"}, {".flac", "audio/flac"}, {".mp4", "video/mp4"},
        {".webm", "video/webm"}, {".ogv", "video/ogg"},
        {".epub", "application/epub+zip"}, {".pdf", "application/pdf"},
        {".zip", "application/zip"}, {".gz", "application/gzip"},
        {".tar", "application/x-tar"}, {".xml", "application/xml"},
        {".json", "application/json"}, {".csv", "text/csv; charset=UTF-8"}
    };
    const char *ext = strrchr(name, '.');
    size_t i;
    if (ext) for (i=0; i<sizeof map/sizeof map[0]; ++i)
        if (!strcasecmp(ext, map[i].ext)) return map[i].type;
    return "application/octet-stream";
}
/* Root is an open directory descriptor, not a string prefix. Each
 * component is opened with O_NOFOLLOW; intermediate ones must be dirs.
 * O_NONBLOCK prevents a FIFO from blocking a worker before fstat. */
/* Walk the already-validated path relative to the opened document root.
 * Each openat uses O_NOFOLLOW; intermediate components must be directories.
 * Serve only regular files; no listing. Directory redirects preserve
 * the query and never trust Host. This is path confinement, not a full
 * OS sandbox: administrators must control directory contents, including
 * hard links and mounted filesystems.
 */
static int open_document(int root, struct request *r, const char **type,
                         struct stat *st, int *status, char *location) {
    char *part = r->path+1, *slash;
    int fd = dup(root), next;
    const char *name = "";
    *status = 404;
    if (fd < 0) { *status = 500; return -1; }
    while (*part) {
        slash = strchr(part, '/');
        if (slash) *slash = '\0';
        next = openat(fd, part, O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC|
                      (slash ? O_DIRECTORY : 0));
        close(fd); fd = next;
        if (fd < 0) return -1;
        name = part;
        if (!slash) break;
        part = slash+1;
    }
    if (fstat(fd, st) < 0) { close(fd); return -1; }
    if (S_ISDIR(st->st_mode)) {
        if (!r->trailing) {
            const char *q = strchr(r->target, '?');
            size_t n = q ? (size_t)(q-r->target) : strlen(r->target);
            memcpy(location, r->target, n); location[n++] = '/';
            if (q) strcpy(location+n, q); else location[n] = '\0';
            *status = 301; close(fd); return -1;
        }
        next = openat(fd, "index.hsml", O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
        name = "index.hsml";
        if (next < 0 && errno == ENOENT) {
            next = openat(fd, "index.html", O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
            name = "index.html";
        }
        close(fd); fd = next;
        if (fd < 0) return -1;
        if (fstat(fd, st) < 0) { close(fd); return -1; }
    }
    if (!S_ISREG(st->st_mode)) { close(fd); return -1; }
    if (st->st_size < 0 || (uintmax_t)st->st_size > FILE_MAX) {
        *status = 403; close(fd); return -1;
    }
    *type = mime(name); *status = 200;
    return fd;
}
/* Validate the wire representation, not the meaning of user data. No
 * decoding, path interpolation or markup generation from submitted values. */
/* Decode only for validation; retain the original encoded bytes. Each
 * component must be valid UTF-8, matching the browser's text policy. */
typedef struct { uint32_t cp, min; unsigned left; } Utf8;
/* Incremental UTF-8 validation permits checking percent-decoded bytes
 * without constructing a second copy. Track continuation count and
 * minimum scalar to reject overlong, surrogate and out-of-range values.
 */
static int utf8_byte(Utf8 *u, unsigned char c) {
    if (u->left) {
        if ((c & 0xc0) != 0x80) return 0;
        u->cp = (u->cp << 6) | (c & 63);
        if (--u->left == 0 && (u->cp < u->min || u->cp > 0x10ffff ||
            (u->cp >= 0xd800 && u->cp <= 0xdfff) || (u->cp >= 127 && u->cp <= 159))) return 0;
    } else if (c < 128) {
        if ((c < 32 && c != '\t' && c != '\n' && c != '\r' && c != '\f') || c == 127) return 0;
    } else if (c >= 0xc2 && c <= 0xdf) { u->cp = c & 31; u->left = 1; u->min = 0x80; }
    else if (c >= 0xe0 && c <= 0xef) { u->cp = c & 15; u->left = 2; u->min = 0x800; }
    else if (c >= 0xf0 && c <= 0xf4) { u->cp = c & 7; u->left = 3; u->min = 0x10000; }
    else return 0;
    return 1;
}
static int valid_text_bytes(const char *p, size_t n, int parameter) {
    Utf8 u = {0}; size_t i;
    for (i=0; i<n; ++i) {
        unsigned char c = (unsigned char)p[i];
        if (parameter && (c < 32 || c == '"' || c == '\\')) return 0;
        if (!utf8_byte(&u,c)) return 0;
    }
    return !u.left;
}
/* Validate the URL-encoded pairs and UTF-8 without changing the payload.
 * Repeated names and empty values are stored exactly as transmitted;
 * there is no interpretation of field meaning or filename construction.
 */
static int valid_form(const char *p, size_t n) {
    size_t i;
    Utf8 u = {0};
    int equals = 0, name = 0;
    for (i=0; i<n; ++i) {
        unsigned char c = (unsigned char)p[i];
        if (c == '%') {
            int a, b;
            if (n-i < 3) return 0;
            a = hexval((unsigned char)p[i+1]); b = hexval((unsigned char)p[i+2]);
            if (a < 0 || b < 0) return 0;
            c = (unsigned char)(a*16+b); i += 2;
        } else if (c == '&') {
            if (u.left || !equals || !name) return 0;
            equals = name = 0; continue;
        } else if (c == '=') {
            if (u.left || equals || !name) return 0;
            equals = 1; continue;
        } else if (c == '+') c = ' ';
        else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                   c == '.' || c == '*' || c == '~')) return 0;
        if (!utf8_byte(&u,c)) return 0;
        if (!equals) name = 1;
    }
    return !u.left && (!n || (equals && name));
}
/* Parse only the supported form-data profile; never interpret a filename
 * as a path. File payloads are opaque bytes. Text uses the same UTF-8 rules
 * as URL-encoded fields. No preamble, epilogue, folded or arbitrary headers. */
static const char *part_line(const char *p, const char *end) {
    const char *q = memchr(p, '\r', (size_t)(end-p));
    return q && end-q >= 2 && q[1]=='\n' ? q : NULL;
}
static const char *quoted_parameter(const char *p, const char *end, int empty) {
    const char *q = memchr(p, '"', (size_t)(end-p));
    return q && (empty || q!=p) && valid_text_bytes(p,(size_t)(q-p),1) ? q+1 : NULL;
}
static int part_prefix(const char *p, const char *end, const char *prefix) {
    size_t n=strlen(prefix);
    return (size_t)(end-p)>=n && !strncasecmp(p,prefix,n);
}
/* Validate the restricted multipart grammar shared with hsml-browser.
 * Bound header search and part count; text parts must be valid UTF-8,
 * file bodies may contain arbitrary bytes. No attachments are extracted
 * or executed here.
 */
static int valid_multipart(const char *p, size_t n, const char *boundary) {
    static const char disposition[]="Content-Disposition: form-data; name=\"";
    static const char filename[]="; filename=\"";
    static const char ctype[]="Content-Type: ";
    char delimiter[75]; size_t dlen; unsigned parts=0;
    const char *end=p+n, *line, *q, *data;
    snprintf(delimiter,sizeof delimiter,"\r\n--%s",boundary); dlen=strlen(delimiter);
    if (n<dlen-2 || memcmp(p,delimiter+2,dlen-2)) return 0;
    p+=dlen-2;
    for (;;) {
        int file=0;
        if (end-p==4 && !memcmp(p,"--\r\n",4)) return 1;
        if (end-p<2 || memcmp(p,"\r\n",2) || ++parts>PART_MAX) return 0;
        p+=2;
        /* Restrict header search so malformed data cannot masquerade as a
         * megabyte-long header. The browser emits only these two lines. */
        q=(size_t)(end-p)>PART_HEADER_MAX ? p+PART_HEADER_MAX : end;
        line=part_line(p,q);
        if (!line || !part_prefix(p,line,disposition)) return 0;
        p=quoted_parameter(p+sizeof disposition-1,line,0);
        if (!p) return 0;
        if (p!=line) {
            if (!part_prefix(p,line,filename)) return 0;
            p=quoted_parameter(p+sizeof filename-1,line,1);
            if (!p || p!=line) return 0;
            file=1;
        }
        p=line+2;
        if (file && part_prefix(p,q,ctype)) {
            const char *v;
            line=part_line(p,q); if (!line || line==p+sizeof ctype-1) return 0;
            for (v=p+sizeof ctype-1; v<line; ++v) if ((unsigned char)*v<32 || (unsigned char)*v>=127) return 0;
            p=line+2;
        }
        if (q-p<2 || memcmp(p,"\r\n",2)) return 0;
        data=p+=2;
        /* Delimiter must have a valid suffix. A boundary-like byte sequence
         * inside a binary file with another suffix remains file content. */
        for (;;) {
            p=memchr(p,'\r',(size_t)(end-p));
            if (!p || (size_t)(end-p)<dlen+2) return 0;
            if (!memcmp(p,delimiter,dlen) && (!memcmp(p+dlen,"\r\n",2) ||
                ((size_t)(end-p)>=dlen+4 && !memcmp(p+dlen,"--\r\n",4)))) break;
            ++p;
        }
        if (!file && !valid_text_bytes(data,(size_t)(p-data),0)) return 0;
        p+=dlen;
    }
}
/* Write a private temporary regular file, then publish it atomically
 * without replacing any prior submission. A killed worker can leave a
 * hidden temporary file; it is not a completed submission. */
static int save_form_locked(const char *body, size_t len, const char *prefix, size_t plen) {
    char tmp[96], name[96];
    struct timespec ts;
    unsigned attempt;
    int fd;
    if (clock_gettime(CLOCK_REALTIME, &ts) < 0) return -1;
    for (attempt=0; attempt<100; ++attempt) {
        int failed = 0, saved, part;
        snprintf(name, sizeof name, "submission-%" PRIdMAX "-%09ld-%" PRIdMAX "-%u.%s",
                 (intmax_t)ts.tv_sec, ts.tv_nsec, (intmax_t)getpid(), attempt, plen ? "mime" : "txt");
        snprintf(tmp, sizeof tmp, ".tmp-%" PRIdMAX "-%09ld-%" PRIdMAX "-%u",
                 (intmax_t)ts.tv_sec, ts.tv_nsec, (intmax_t)getpid(), attempt);
        fd = openat(spool, tmp, O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0600);
        if (fd < 0) { if (errno == EEXIST) continue; return -1; }
        for (part=0; part<2 && !failed; ++part) {
            const char *data=part ? body : prefix;
            size_t size=part ? len : plen, done=0;
            while (done<size) {
                ssize_t n=write(fd,data+done,size-done);
                if (n<0 && errno==EINTR) continue;
                if (n<=0) { failed=1; break; }
                done+=(size_t)n;
            }
        }
        if (!failed && fsync(fd) < 0) failed = 1;
        if (close(fd) < 0) failed = 1;
        if (failed) { (void)unlinkat(spool, tmp, 0); return -1; }
        saved = linkat(spool, tmp, spool, name, 0);
        if (saved < 0) {
            int error = errno;
            (void)unlinkat(spool, tmp, 0);
            if (error == EEXIST) continue;
            return -1;
        }
        /* The record is visible after linkat. Sync the directory before
         * acknowledging it. If cleanup or fsync fails, the record may
         * already exist; do not delete it or falsely promise success. */
        if (unlinkat(spool, tmp, 0) < 0) return -1;
        if (fsync(spool) < 0) return -1;
        return 0;
    }
    return -1;
}
/* POSIX record locks are process-owned, even on the inherited descriptor.
 * Serialize only the quota check and publication; network reads and static
 * retrieval remain concurrent. Directory scan uses a fresh file description
 * (dup of the inherited root descriptor would share its directory offset).
 * Stale temporary files count toward both limits. No filename from the
 * client is used, and no directory entry is followed. */
static int spool_room(size_t len) {
    int fd, result = -1;
    DIR *dir;
    uintmax_t bytes = 0, limit = (uintmax_t)spool_bytes;
    unsigned files = 0;
    struct dirent *e;
    if ((uintmax_t)len > limit) return 0;
    fd = openat(spool, ".", O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if (fd < 0) return -1;
    dir = fdopendir(fd);
    if (!dir) { close(fd); return -1; }
    for (;;) {
        struct stat st;
        errno = 0; e = readdir(dir);
        if (!e) { if (!errno) result = 1; break; }
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || !strcmp(e->d_name, SPOOL_LOCK)) continue;
        if (fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0 || !S_ISREG(st.st_mode) || st.st_size < 0) break;
        if (++files >= (unsigned)spool_files || (uintmax_t)st.st_size > limit - bytes - len) {
            result = 0;
            break;
        }
        bytes += (uintmax_t)st.st_size;
    }
    if (closedir(dir) < 0) return -1;
    return result;
}
/* One process-owned POSIX write lock covers quota scan plus publication.
 * Without that critical section simultaneous workers could each observe
 * the same free space and exceed the configured aggregate limit.
 * F_SETLKW has no deadline: an external holder could occupy every worker.
 * Try immediately, then sleep only on contention, bounded by -w. No
 * signal timers or changes to the idle listener. File I/O after acquiring
 * the lock can still block; this is not a filesystem operation deadline.
 */
static int lock_spool(struct flock *lock) {
    int64_t until = deadline(write_seconds);
    for (;;) {
        int64_t now = now_ms(), left;
        struct timespec delay;
        if (now < 0 || (left = until-now) <= 0) return -1;
        if (fcntl(spool_lock, F_SETLK, lock) == 0) return 0;
        if (errno == EINTR) continue;
        if (errno != EACCES && errno != EAGAIN) return -1;
        delay.tv_sec = 0;
        delay.tv_nsec = (long)(left < 20 ? left : 20)*1000000L;
        /* Recompute the absolute deadline after any interruption. */
        if (nanosleep(&delay, NULL) < 0 && errno != EINTR) return -1;
    }
}
static int save_form(const char *body, size_t len, const char *prefix, size_t plen) {
    struct flock lock;
    int room, status;
    memset(&lock, 0, sizeof lock); lock.l_type = F_WRLCK; lock.l_whence = SEEK_SET;
    if (lock_spool(&lock) < 0) return 500;
    room = spool_room(len+plen);
    status = room < 0 ? 500 : !room ? 507 : save_form_locked(body, len, prefix, plen) < 0 ? 500 : 201;
    lock.l_type = F_UNLCK;
    /* Closing/exiting the worker also releases its POSIX lock. */
    (void)fcntl(spool_lock, F_SETLK, &lock);
    return status;
}
/* Validate before writing, then send 201 only if publication succeeded.
 * Use a constant confirmation document; never reflect submitted markup
 * or filenames into the response. A lost response can follow successful
 * collection, so clients must not automatically repeat POST.
 */
static void receive_form(struct connection *client, const struct request *r) {
    static const char reply[] = "<html><head><title>Submission received</title></head>"
        "<body><h1>Submission received</h1><p>Your form has been collected.</p>"
        "<p><a href=\"/\">Return to the home page</a></p></body></html>\n";
    int ok, status;
    int64_t until;
    char prefix[192]; size_t plen=0;
    if (*r->boundary) {
        if (!valid_multipart(r->body,r->length,r->boundary)) {
            error_response(client,r,400,NULL);
            return;
        }
        plen=(size_t)snprintf(prefix,sizeof prefix,"Content-Type: " MULTIPART_TYPE "%s\r\nContent-Length: %zu\r\n\r\n",r->boundary,r->length);
        if (plen>=sizeof prefix) { error_response(client,r,500,NULL); return; }
    } else if (!valid_form(r->body,r->length)) { error_response(client,r,400,NULL); return; }
    status = save_form(r->body,r->length,prefix,plen);
    if (status != 201) { error_response(client, r, status, NULL); return; }
    until = deadline(write_seconds);
    ok = send_headers(client, 201, "text/hsml; charset=UTF-8", sizeof reply-1, NULL, 1, until) == 0;
    if (ok) ok = send_all(client, reply, sizeof reply-1, until) == 0;
    log_response(201, sizeof reply-1, ok);
}
/* Handle one connection in an unprivileged child. Validate the request,
 * then either collect a form or stream a regular file with a declared
 * length. HEAD sends the same metadata without document bytes.
 * The descriptor pins the file identity, not its contents. In-place edits
 * during streaming can change bytes or shorten the response; publishers
 * should replace documents by rename when a consistent version matters.
 */
/* The allocation includes one surplus-byte detection slot. Erase it
 * on both valid and rejected requests before freeing the buffer. */
static void release_body(struct request *r) {
    if (r->body) {
        volatile unsigned char *p=(volatile unsigned char *)r->body;
        size_t n=r->length+1;
        while(n--) *p++=0;
        free(r->body); r->body=NULL;
    }
}
static void serve(struct connection *client, int root, int64_t read_until) {
    struct request r;
    struct stat st;
    char location[TARGET_MAX+2], buf[16384];
    const char *type = NULL;
    int fd, status, ok;
    uintmax_t remaining, sent = 0;
    int64_t until;
    memset(&r, 0, sizeof r);
    status = read_request(client, &r, read_until);
    if (status < 0) { release_body(&r); return; }
    if (status) { error_response(client, &r, status, NULL); release_body(&r); return; }
    if (r.post) { receive_form(client, &r); release_body(&r); return; }
    fd = open_document(root, &r, &type, &st, &status, location);
    if (fd < 0) {
        error_response(client, &r, status, status == 301 ? location : NULL);
        return;
    }
    remaining = (uintmax_t)st.st_size;
    until = deadline(write_seconds);
    ok = send_headers(client, 200, type, remaining, NULL, 0, until) == 0;
    while (ok && !r.head && remaining) {
        size_t want = remaining > sizeof buf ? sizeof buf : (size_t)remaining;
        ssize_t n = read(fd, buf, want);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0 || send_all(client, buf, (size_t)n, until) < 0) { ok = 0; break; }
        remaining -= (uintmax_t)n; sent += (uintmax_t)n;
    }
    close(fd); log_response(200, sent, ok);
}
/* Resolve numeric listen address/port only; no DNS needed to bind.
 * The listener is nonblocking, and IPv6 sockets are explicitly IPv6-only.
 */
static int listener(const char *addr, const char *port) {
    struct addrinfo hints, *list, *p;
    int fd = -1, rc, yes = 1;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICHOST|AI_NUMERICSERV;
    rc = getaddrinfo(addr, port, &hints, &list);
    if (rc) { fprintf(stderr, "hsmld: address: %s\n", gai_strerror(rc)); return -1; }
    for (p=list; p; p=p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;
        if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes) == 0 &&
            (p->ai_family != AF_INET6 || setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &yes, sizeof yes) == 0) &&
            bind(fd, p->ai_addr, p->ai_addrlen) == 0 && listen(fd, 64) == 0 && nonblock(fd) == 0) break;
        close(fd); fd = -1;
    }
    freeaddrinfo(list);
    if (fd < 0) fprintf(stderr, "hsmld: could not listen on %s port %s\n", addr, port);
    return fd;
}
/* Clear worker slots only after waitpid confirms that the recorded child
 * exited. Called with parent stop and child signals blocked.
 */
static void reap(void) {
    int i;
    pid_t pid;
    while ((pid = waitpid(-1, NULL, WNOHANG)) > 0)
        for (i=0; i<CHILD_MAX; ++i) if (children[i] == pid) { children[i] = 0; break; }
}
static int number(const char *s, int min, int max) {
    unsigned long n;
    char *end;
    const char *p;
    if (!s || !*s) return -1;
    for (p=s; *p; ++p) if (*p < '0' || *p > '9') return -1;
    errno = 0; n = strtoul(s, &end, 10);
    if (errno || *end || n < (unsigned long)min || n > (unsigned long)max) return -1;
    return (int)n;
}
/* Return 1 if ancestor is dir or one of its parents, 0 if separate,
 * -1 on error. Use opened directories, not textual path-prefix tests. */
static int contains_dir(int ancestor, int dir) {
    struct stat a, d, parent;
    int fd = dup(dir), next, result = -1;
    if (fd < 0) return -1;
    if (fstat(ancestor, &a) < 0 || fstat(fd, &d) < 0) goto done;
    for (;;) {
        if (a.st_dev == d.st_dev && a.st_ino == d.st_ino) { result = 1; break; }
        next = openat(fd, "..", O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if (next < 0) break;
        if (fstat(next, &parent) < 0) { close(next); break; }
        if (parent.st_dev == d.st_dev && parent.st_ino == d.st_ino) {
            close(next); result = 0; break;
        }
        close(fd); fd = next; d = parent;
    }
done:
    close(fd); return result;
}
/* No passphrase prompt in a daemon. Administrators provision an unencrypted
 * PEM key readable only by the service account. Encrypted keys fail closed. */
static int no_passphrase(char *buf, int size, int rwflag, void *arg) {
    (void)buf; (void)size; (void)rwflag; (void)arg;
    return 0;
}
/* Open the key relative to its parent directory, outside the public root.
 * Reject symlinks at the file itself, nonregular files, shared modes and
 * hard links. Read from that descriptor, avoiding a check/reopen race.
 * Administrators must control parent directories and document-root contents. */
static EVP_PKEY *load_private_key(int root, const char *path) {
    char *copy = strdup(path), *name, *slash;
    int dir = -1, fd = -1;
    struct stat st;
    BIO *bio = NULL;
    EVP_PKEY *key = NULL;
    if (!copy) return NULL;
    slash = strrchr(copy, '/');
    if (slash) {
        *slash = 0;
        name = slash+1;
        dir = open(*copy ? copy : "/", O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    } else {
        name = copy;
        dir = open(".", O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    }
    if (dir < 0 || !*name || contains_dir(root, dir) != 0) goto done;
    fd = openat(dir, name, O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) ||
        st.st_uid != geteuid() || (st.st_mode & 0777) != 0600 ||
        st.st_nlink != 1) goto done;
    bio = BIO_new_fd(fd, BIO_NOCLOSE);
    if (bio) key = PEM_read_bio_PrivateKey(bio, NULL, no_passphrase, NULL);
 done:
    BIO_free(bio);
    if (fd >= 0) close(fd);
    if (dir >= 0) close(dir);
    free(copy);
    return key;
}
/* Use the system TLS implementation, not custom cryptography. A fixed
 * certificate chain per listener; TLS 1.2+ with authenticated encryption
 * and forward-secret key exchange for TLS 1.2. TLS 1.3 uses library defaults.
 * No early data or client auth. Disable compression and resumption;
 * disable renegotiation where the library exposes that option.
 * Construct the context before listening: any failure prevents startup. */
static SSL_CTX *tls_context(int root, const char *cert, const char *keypath) {
    SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
    EVP_PKEY *key = NULL;
    if (!ctx) goto failed;
    if (SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION) != 1 ||
        SSL_CTX_set_cipher_list(ctx, "ECDHE+AESGCM:ECDHE+CHACHA20") != 1) goto failed;
    SSL_CTX_set_options(ctx, SSL_OP_NO_COMPRESSION | SSL_OP_NO_TICKET);
#ifdef SSL_OP_NO_RENEGOTIATION
    SSL_CTX_set_options(ctx, SSL_OP_NO_RENEGOTIATION);
#endif
    SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_OFF);
    /* OpenSSL 1.1.1+ has an explicit TLS 1.3 ticket-count API.
     * LibreSSL uses its own ticket/cache policy and may not expose it. */
#if !defined(LIBRESSL_VERSION_NUMBER) && OPENSSL_VERSION_NUMBER >= 0x10101000L
    if (SSL_CTX_set_num_tickets(ctx, 0) != 1) goto failed;
#endif
    SSL_CTX_set_default_passwd_cb(ctx, no_passphrase);
    if (SSL_CTX_use_certificate_chain_file(ctx, cert) != 1) goto failed;
    key = load_private_key(root, keypath);
    if (!key || SSL_CTX_use_PrivateKey(ctx, key) != 1 ||
        SSL_CTX_check_private_key(ctx) != 1) goto failed;
    EVP_PKEY_free(key);
    return ctx;
 failed:
    EVP_PKEY_free(key);
    SSL_CTX_free(ctx);
    fputs("hsmld: TLS setup failed (check PEM certificate chain and private key; key must be mode 0600, service-owned and outside document root)\n", stderr);
    ERR_print_errors_fp(stderr);
    return NULL;
}
static void usage(FILE *f) {
    fprintf(f, "hsmld " VERSION " (early alpha - under development)\n"
        "Usage: hsmld -r DOCUMENT_ROOT [-a ADDRESS] [-p PORT] [-n WORKERS]\n"
        "             [-t READ_SECONDS] [-w SEND_SECONDS] [-s PRIVATE_SPOOL] [-q]\n"
        "             [-Q SPOOL_BYTES] [-M SPOOL_FILES] [-C CERT_CHAIN -K PRIVATE_KEY]\n"
        "       hsmld --help | --version | --about\n"
        "Defaults: 127.0.0.1, port 48780 (TLS: 48781), 16 workers, 10s handshake/request, 30s send.\n"
        "Run in the foreground as a dedicated unprivileged user.\n"
        "HSML/1.0 only; -C and -K enable TLS 1.2+ (hsmls://), otherwise plaintext.\n"
        "Keep this alpha on loopback; TLS does not provide client authentication.\n"
        "GET/HEAD; -s enables POST /submit on loopback only.\n"
        "Collection limits: 67108864 bytes and 1024 files; -Q and -M override.\n"
        "POST limits: 64 KiB URL-encoded or 1 MiB multipart body.\n"
        "No directory listing, CGI or scripts.\n");
}
/* Validate command-line policy, open root and optional private spool
 * before listening, then manage a bounded pool of forked workers.
 * There is no root execution, CGI or document-supplied command dispatch.
 */
int main(int argc, char **argv) {
    const char *rootpath = NULL, *addr = "127.0.0.1", *port = NULL, *spoolpath = NULL;
    const char *cert = NULL, *keypath = NULL;
    SSL_CTX *context = NULL;
    int limit = 16, root, sock, opt, i, exitcode = 0, quota_set = 0;
    sigset_t blocked, oldmask, waitmask;
    if (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        usage(stdout);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--version")) {
        puts("hsmld " VERSION " (early alpha - under development)");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--about")) {
        usage(stdout);
        puts("Published by ThatIAm.vip\n\nBLOODGUILT CURSE\n" WARNING);
        return 0;
    }
    while ((opt = getopt(argc, argv, "r:a:p:n:t:w:s:Q:M:qC:K:")) != -1) {
        switch (opt) {
        case 'r': rootpath = optarg; break;
        case 'a': addr = optarg; break;
        case 'p': port = optarg; break;
        case 'n': limit = number(optarg, 1, CHILD_MAX); break;
        case 't': read_seconds = number(optarg, 1, 120); break;
        case 'w': write_seconds = number(optarg, 1, 600); break;
        case 's': spoolpath = optarg; break;
        case 'Q': spool_bytes = number(optarg, 1, INT_MAX); quota_set = 1; break;
        case 'M': spool_files = number(optarg, 1, 65536); quota_set = 1; break;
        case 'q': quiet = 1; break;
        case 'C': cert = optarg; break;
        case 'K': keypath = optarg; break;
        default: usage(stderr); return 2;
        }
    }
    if (!port) port = cert ? HSMLS_PORT : HSML_PORT;
    if (!!cert != !!keypath || (cert && (!*cert || !*keypath))) { usage(stderr); return 2; }
    if (!rootpath || !*rootpath || optind != argc || number(port, 1, 65535) < 0 ||
        limit < 1 || read_seconds < 1 || write_seconds < 1 || spool_bytes < 1 || spool_files < 1 || (quota_set && !spoolpath)) { usage(stderr); return 2; }
    if (getuid() == 0 || geteuid() == 0 || getuid() != geteuid() || getgid() != getegid()) {
        fputs("hsmld: refusing root execution; use an unprivileged service account\n", stderr);
        return 1;
    }
    /* Workers handle private form data. Suppress ordinary core files,
     * not a promise against privileged inspection or OS crash collectors. */
    { struct rlimit lim;
      if (getrlimit(RLIMIT_CORE, &lim) < 0) { perror("hsmld: core limit"); return 1; }
      lim.rlim_cur = 0;
      if (setrlimit(RLIMIT_CORE, &lim) < 0) { perror("hsmld: core limit"); return 1; }
    }
    root = open(rootpath, O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if (root < 0) { perror("hsmld: document root"); return 1; }
    /* Collection remains opt-in and limited to a literal loopback bind
     * even with TLS in this alpha. The spool must be private, separate from the
     * document root, and owned by the service account.
     */
    if (spoolpath) {
        struct stat st;
        if (strcmp(addr, "127.0.0.1") && strcmp(addr, "::1")) {
            fputs("hsmld: form collection requires a literal loopback bind\n", stderr);
            close(root); return 1;
        }
        spool = open(spoolpath, O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if (spool < 0 || fstat(spool, &st) < 0 || st.st_uid != geteuid() ||
            (st.st_mode & 0777) != 0700 || contains_dir(root, spool) != 0 ||
            contains_dir(spool, root) != 0) {
            fputs("hsmld: spool must be an existing separate directory, owned by the service user, mode 0700\n", stderr);
            if (spool >= 0) close(spool);
            close(root); return 1;
        }
        umask(077);
        spool_lock = openat(spool, SPOOL_LOCK, O_RDWR|O_CREAT|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC, 0600);
        if (spool_lock < 0 || fstat(spool_lock, &st) < 0 || !S_ISREG(st.st_mode) ||
            st.st_uid != geteuid() || (st.st_mode & 0777) != 0600 || st.st_nlink != 1 || st.st_size != 0) {
            fputs("hsmld: invalid private spool lock\n", stderr);
            if (spool_lock >= 0) close(spool_lock);
            close(spool); close(root); return 1;
        }
    }
    if (cert) {
        context = tls_context(root, cert, keypath);
        if (!context) { close(root); return 1; }
    }
    sock = listener(addr, port);
    if (sock < 0) { close(root); return 1; }
    if (set_handler(SIGINT, stop_signal) < 0 || set_handler(SIGTERM, stop_signal) < 0 ||
        set_handler(SIGPIPE, SIG_IGN) < 0 || set_handler(SIGCHLD, child_signal) < 0) {
        perror("hsmld: signals"); close(root); close(sock); return 1;
    }
    fprintf(stderr, "hsmld " VERSION " (early alpha - under development) HSML/1.0 %s listening on %s port %s\n", context ? "TLS" : "PLAINTEXT", addr, port);
    /* Operator notice only, once in the parent; never part of a response. */
    fputs("BLOODGUILT CURSE\n" WARNING "\n", stderr);
    /* Keep signals blocked while reaping and registering new workers.
     * pselect atomically unmasks them while asleep: no periodic poll,
     * self-pipe, threads, or signal-handler bookkeeping. */
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGTERM); sigaddset(&blocked, SIGINT); sigaddset(&blocked, SIGCHLD);
    if (sock >= FD_SETSIZE || sigprocmask(SIG_BLOCK, &blocked, &oldmask) < 0) {
        fputs("hsmld: cannot initialize signal-aware listener\n", stderr);
        close(sock); close(root); return 1;
    }
    waitmask = oldmask;
    sigdelset(&waitmask, SIGTERM); sigdelset(&waitmask, SIGINT); sigdelset(&waitmask, SIGCHLD);
    while (!stopping) {
        int rc, client;
        pid_t pid;
        fd_set input;
        reap();
        for (i=0; i<limit && children[i]; ++i) {}
        FD_ZERO(&input);
        if (i < limit) FD_SET(sock, &input);
        /* At capacity wait only for a child to finish or a stop signal. */
        rc = pselect(i < limit ? sock+1 : 0, &input, NULL, NULL, NULL, &waitmask);
        if (rc < 0 && errno == EINTR) continue;
        if (rc < 0) { perror("hsmld: pselect"); exitcode = 1; break; }
        if (!rc || stopping || i == limit) continue;
        client = accept(sock, NULL, NULL);
        if (client < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNABORTED) continue;
            perror("hsmld: accept"); exitcode = 1; break;
        }
        /* Stop and child signals remain blocked until the next pselect. */
        /* The child handles only this connection and inherits opened directories.
         * The parent closes its client descriptor immediately and records the PID
         * before unblocking signals, avoiding the early-exit registration race.
         */
        pid = fork();
        if (pid == 0) {
            close(sock);
            if (set_handler(SIGTERM, SIG_DFL) < 0 || set_handler(SIGINT, SIG_DFL) < 0 ||
                set_handler(SIGCHLD, SIG_DFL) < 0 ||
                sigprocmask(SIG_SETMASK, &waitmask, NULL) < 0) _exit(1);
            { struct connection conn = {client, NULL};
              int64_t until = deadline(read_seconds);
              if (nonblock(client) == 0 &&
                  (!context || tls_accept(&conn, context, until) == 0))
                  serve(&conn, root, until);
              tls_close(&conn);
            }
            close(client); close(root);
            if (spool >= 0) close(spool);
            if (spool_lock >= 0) close(spool_lock);
            _exit(0);
        }
        close(client);
        if (pid > 0) children[i] = pid;
        if (pid < 0) perror("hsmld: fork");
        if (pid < 0) {
            struct timespec delay = {0, 200000000};
            (void)pselect(0, NULL, NULL, NULL, &delay, &waitmask);
        }
    }
    /* Stop accepting connections before terminating and waiting for workers.
     * A killed worker may leave a private temporary spool file; it counts
     * toward quotas and must be inspected before administrative removal.
     */
    close(sock); close(root);
    if (spool >= 0) close(spool);
    if (spool_lock >= 0) close(spool_lock);
    for (i=0; i<limit; ++i) if (children[i]) (void)kill(children[i], SIGTERM);
    for (;;) {
        pid_t pid = waitpid(-1, NULL, 0);
        if (pid < 0 && errno != EINTR) break;
    }
    SSL_CTX_free(context);
    fputs("hsmld: stopped\n", stderr);
    return exitcode;
}
