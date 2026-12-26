/* Integration test harness: invokes `zag test` over the integration suite.
 * Usage: harness <zag-executable> <tests-directory> */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <zag> <tests-dir>\n", argv[0]);
        return 2;
    }
    char cmd[4096];
#ifdef _WIN32
    snprintf(cmd, sizeof cmd, "\"\"%s\" test \"%s\"\"", argv[1], argv[2]);
    for (char *p = cmd; *p; p++)
        if (*p == '/') *p = '\\';
#else
    snprintf(cmd, sizeof cmd, "\"%s\" test \"%s\"", argv[1], argv[2]);
#endif
    int rc = system(cmd);
    if (rc == -1) return 1;
#ifdef _WIN32
    return rc;
#else
    return rc / 256; /* shell exit status encoding on POSIX */
#endif
}
