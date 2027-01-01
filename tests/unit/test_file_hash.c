#include "common/common.h"

#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#define GETPID _getpid
#else
#include <unistd.h>
#define GETPID getpid
#endif

static int write_file(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    if (len && fwrite(data, 1, len, f) != len) { fclose(f); return -1; }
    return fclose(f);
}

static int check_blob(const char *path, const void *data, size_t len) {
    if (write_file(path, data, len) != 0) return -1;
    Arena *a = arena_create();
    char *src = NULL;
    size_t got = 0;
    uint64_t hash = 0;
    FileSig sig;
    memset(&sig, 0, sizeof sig);
    if (read_entire_file_hashed(a, path, &src, &got, &hash, &sig) != 0) {
        arena_destroy(a);
        return -1;
    }
    uint64_t want = zag_hash64(data, len);
    int ok = got == len && hash == want && sig.size == (uint64_t)len;
    if (len) ok = ok && memcmp(src, data, len) == 0;
    FileSig sig2;
    if (!file_signature(path, &sig2) || !file_sig_eq(&sig, &sig2)) ok = 0;
    arena_destroy(a);
    return ok;
}

int main(void) {
    char path[128];
    snprintf(path, sizeof path, "zag_hash_tmp_%ld.bin", (long)GETPID());
    int fails = 0;
    static const char *words[] = {"", "a", "abc", "hello, zag", "fn main() {}"};
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
        if (!check_blob(path, words[i], strlen(words[i]))) {
            fprintf(stderr, "FAIL blob %zu\n", i);
            fails++;
        }
    }
    unsigned char big[10000];
    for (size_t i = 0; i < sizeof big; i++) big[i] = (unsigned char)(i * 131u + 17u);
    if (!check_blob(path, big, sizeof big)) {
        fprintf(stderr, "FAIL large blob (streaming chunk boundaries)\n");
        fails++;
    }
    remove(path);
    if (fails) return 1;
    printf("file hash: %d blobs ok\n", 6);
    return 0;
}
