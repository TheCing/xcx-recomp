// Runs runtime/mod_zip.c's mod_zip_unpack_romfs, the F1 Mods tab's library install, on one zip, for
// tests/mod_zip_test.py: mod_zip_check <zip> <empty folder>. Prints "ok" or "error: <reason>"; exit 0 either way, 2 on
// a bad call. The two platform calls the unpacker makes are plain C here, so nothing else of the runtime is linked.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "mod_zip.h"
#ifdef _WIN32
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#define make_dir(p) mkdir(p, 0777)
#endif

void plat_file_mkdir_p(const char *path) {
    char tmp[4400];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++)
        if (*p == '/' || *p == '\\') {
            char c = *p;
            *p = 0;
            make_dir(tmp);
            *p = c;
        }
    make_dir(tmp);
}

int plat_file_write(const char *path, const void *data, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    int ok = fwrite(data, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *zip = malloc(size > 0 ? (size_t)size : 1);
    if (!zip || fread(zip, 1, (size_t)size, f) != (size_t)size) return 2;
    fclose(f);
    const char *err = mod_zip_unpack_romfs(zip, (size_t)size, argv[2]);
    if (err) printf("error: %s\n", err);
    else printf("ok\n");
    free(zip);
    return 0;
}
