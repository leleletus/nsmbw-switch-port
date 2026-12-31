#include "checks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "lnx_sha256.h"

/* main.dol of SMNE01 revision 1, as in tools/preparar_sd: the port only works with this one */
#define DOL_SHA256 "42014a070cdecdcfb9a0cde45b3a4f07eed6036b1fb09ec940567f8953c6b5b0"
#define NACP_VERSION 0x3060

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[3] | (uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24; }

int check_nro(const char *path, char *version, size_t cap) {
    uint8_t h[0x40];
    char v[17] = {0};
    int ok = 0;
    FILE *f = fopen(path, "rb");
    version[0] = 0;
    if (!f) return -1;
    if (fread(h, 1, 0x20, f) == 0x20 && memcmp(h + 0x10, "NRO0", 4) == 0) {
        long size = (long)le32(h + 0x18); /* the icon and the NACP follow the program */
        if (fseek(f, size, SEEK_SET) == 0 && fread(h, 1, 0x38, f) == 0x38 && memcmp(h, "ASET", 4) == 0 &&
            fseek(f, size + (long)le32(h + 0x18) + NACP_VERSION, SEEK_SET) == 0 && fread(v, 1, 16, f) == 16)
            ok = 1;
    }
    fclose(f);
    if (!ok) return -2;
    snprintf(version, cap, "%s", v);
    return 0;
}

static uint8_t *read_file(const char *path, size_t *size, size_t max) {
    FILE *f = fopen(path, "rb");
    uint8_t *p = NULL;
    long n;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) > 0 && (size_t)n <= max && fseek(f, 0, SEEK_SET) == 0 &&
        (p = malloc((size_t)n)) != NULL) {
        *size = (size_t)n;
        if (fread(p, 1, *size, f) != *size) {
            free(p);
            p = NULL;
        }
    }
    fclose(f);
    return p;
}

static void bad_file(data_report *r, const char *name) {
    if (!r->files_bad++) snprintf(r->first_bad, sizeof(r->first_bad), "%s", name);
}

/* Compares files/ with fst.bin, the disc's own list. Entry: type (1) + name offset (3), offset or parent (4), size or end (4). */
static void check_files(const char *data, const uint8_t *fst, size_t size, data_report *r, volatile int *cancel) {
    char path[1024], names[16][256];
    uint32_t ends[16];
    int depth = 0;
    uint32_t count = size >= 12 ? be32(fst + 8) : 0;
    if (!count || count > size / 12) {
        bad_file(r, "sys/fst.bin");
        return;
    }
    const char *strings = (const char *)fst + count * 12;
    size_t strings_size = size - (size_t)count * 12;
    for (uint32_t i = 1; i < count && !*cancel; i++) {
        const uint8_t *e = fst + i * 12;
        uint32_t name = be32(e) & 0xFFFFFF, len = be32(e + 8);
        while (depth && i >= ends[depth - 1]) depth--;
        if (name >= strings_size || !memchr(strings + name, 0, strings_size - name)) {
            bad_file(r, "sys/fst.bin");
            return;
        }
        if (e[0]) {
            if (depth == 16) {
                bad_file(r, "sys/fst.bin");
                return;
            }
            snprintf(names[depth], sizeof(names[0]), "%s", strings + name);
            ends[depth++] = len;
            continue;
        }
        size_t n = (size_t)snprintf(path, sizeof(path), "%s/", data), start = n;
        n += (size_t)snprintf(path + n, sizeof(path) - n, "files");
        for (int d = 0; d < depth && n < sizeof(path); d++) n += (size_t)snprintf(path + n, sizeof(path) - n, "/%s", names[d]);
        if (n < sizeof(path)) snprintf(path + n, sizeof(path) - n, "/%s", strings + name);
        struct stat st;
        r->files_total++;
        if (stat(path, &st) != 0 || (uint64_t)st.st_size != len) bad_file(r, path + start);
    }
}

void check_data(const char *data, data_report *r, volatile int *cancel) {
    char path[1024], hex[65];
    uint8_t digest[32], *p;
    size_t size = 0;
    lnx_sha256_ctx sha;
    struct stat st;
    memset(r, 0, sizeof(*r));
    snprintf(path, sizeof(path), "%s/sys/main.dol", data);
    p = read_file(path, &size, 16u << 20);
    if (!p) {
        snprintf(path, sizeof(path), "%s/files", data);
        r->state = stat(path, &st) == 0 ? DATA_INCOMPLETE : DATA_NONE;
        if (r->state == DATA_INCOMPLETE) bad_file(r, "sys/main.dol");
        return;
    }
    lnx_sha256_init(&sha);
    lnx_sha256_update(&sha, p, size);
    lnx_sha256_final(&sha, digest);
    lnx_hex_encode(digest, 32, hex);
    free(p);
    if (strcmp(hex, DOL_SHA256) != 0) {
        r->state = DATA_WRONG_GAME;
        return;
    }
    snprintf(path, sizeof(path), "%s/sys/boot.bin", data);
    if (stat(path, &st) != 0) bad_file(r, "sys/boot.bin");
    snprintf(path, sizeof(path), "%s/sys/fst.bin", data);
    p = read_file(path, &size, 4u << 20);
    if (!p) bad_file(r, "sys/fst.bin");
    else check_files(data, p, size, r, cancel);
    free(p);
    r->state = r->files_bad ? DATA_INCOMPLETE : DATA_OK;
}
