/* Test-only fault injection. Compile the server with -Dfsync=test_sync
 * and compile this file normally so real fsync remains available here.
 * The production executable never includes this file. */
#define _POSIX_C_SOURCE 200809L
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
int test_sync(int fd) {
    struct stat st;
    const char *mode=getenv("HSML_TEST_FAIL_SYNC");
    if(fstat(fd,&st)<0) return -1;
    if(mode&&((!strcmp(mode,"directory")&&S_ISDIR(st.st_mode))||
              (!strcmp(mode,"file")&&S_ISREG(st.st_mode)))) {
        errno=EIO; return -1;
    }
    return fsync(fd);
}
