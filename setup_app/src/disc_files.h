/*
 * disc_files.h - Are all the files of the disc on the SD card? Compares files/ with fst.bin, the disc's own list
 * (names and sizes). Only reads.
 *
 * Each folder is listed once instead of asking for every file: on the console a stat() opens the file.
 */
#ifndef DISC_FILES_H
#define DISC_FILES_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifdef __SWITCH__
#include <switch.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

typedef struct {
    int listed;      /* fst.bin could be read */
    int total;       /* files listed in fst.bin */
    int missing;     /* not there */
    int other_size;  /* there with another size: cut copies, or files changed on purpose */
    char first[160]; /* the first one that is wrong, relative to the data folder; missing ones go first */
} disc_report;

typedef struct {
    char name[256];
    uint64_t size;
} disc_entry;

typedef struct {
    const uint8_t *fst;
    const char *strings;
    size_t strings_size;
    uint32_t count;
    size_t root; /* length of the data folder and its '/' in path */
    char path[1024];
    disc_report *r;
    volatile int *cancel;
} disc_walk;

static inline uint32_t disc_be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

static inline void disc_bad(disc_report *r, const char *name, int missing) {
    if (missing ? !r->missing : !r->missing && !r->other_size) snprintf(r->first, sizeof(r->first), "%s", name);
    if (missing) r->missing++;
    else r->other_size++;
}

static inline int disc_add(disc_entry **list, size_t *n, size_t *cap, const char *name, uint64_t size) {
    if (*n == *cap) {
        size_t more = *cap ? *cap * 2 : 64;
        disc_entry *p = (disc_entry *)realloc(*list, more * sizeof(**list));
        if (!p) return 0;
        *list = p;
        *cap = more;
    }
    snprintf((*list)[*n].name, sizeof((*list)[0].name), "%s", name);
    (*list)[(*n)++].size = size;
    return 1;
}

/* The files (not the folders) of one folder; none when it cannot be read. */
static inline disc_entry *disc_list(const char *path, size_t *n) {
    disc_entry *list = NULL;
    size_t cap = 0;
    *n = 0;
#ifdef __SWITCH__
    enum { CHUNK = 64 };
    char inner[FS_MAX_PATH];
    FsFileSystem *fs = NULL;
    FsDir dir;
    s64 got = 0;
    if (fsdevTranslatePath(path, &fs, inner) != 0 || !fs || R_FAILED(fsFsOpenDirectory(fs, inner, FsDirOpenMode_ReadFiles, &dir))) return NULL;
    FsDirectoryEntry *buf = (FsDirectoryEntry *)malloc(CHUNK * sizeof(*buf));
    while (buf && R_SUCCEEDED(fsDirRead(&dir, &got, CHUNK, buf)) && got > 0)
        for (s64 i = 0; i < got; i++) disc_add(&list, n, &cap, buf[i].name, (uint64_t)buf[i].file_size);
    free(buf);
    fsDirClose(&dir);
#else
    char file[1400];
    struct dirent *e;
    struct stat st;
    DIR *dir = opendir(path);
    if (!dir) return NULL;
    while ((e = readdir(dir)) != NULL) {
        snprintf(file, sizeof(file), "%s/%s", path, e->d_name);
        if (stat(file, &st) == 0 && !S_ISDIR(st.st_mode)) disc_add(&list, n, &cap, e->d_name, (uint64_t)st.st_size);
    }
    closedir(dir);
#endif
    return list;
}

/* Entries [i, end) of fst.bin, all inside the folder w->path. An entry: type (1), name offset (3), offset or parent (4),
 * size or end (4). 0 = fst.bin is damaged. */
static inline int disc_folder(disc_walk *w, uint32_t i, uint32_t end, int depth) {
    size_t n = 0, at = 0, len = strlen(w->path);
    disc_entry *list = disc_list(w->path, &n);
    int ok = 1;
    while (ok && i < end && !(w->cancel && *w->cancel)) {
        const uint8_t *e = w->fst + (size_t)i * 12;
        const uint32_t name_at = disc_be32(e) & 0xFFFFFF, size = disc_be32(e + 8);
        const char *name = w->strings + name_at;
        if (name_at >= w->strings_size || !memchr(name, 0, w->strings_size - name_at) ||
            len + strlen(name) + 2 > sizeof(w->path)) {
            ok = 0;
            break;
        }
        snprintf(w->path + len, sizeof(w->path) - len, "/%s", name);
        if (e[0]) { /* folder: size = the entry after its last one */
            ok = size > i && size <= end && depth < 16 && disc_folder(w, i + 1, size, depth + 1);
            i = size;
        } else {
            size_t k = 0;
            w->r->total++;
            while (k < n && strcasecmp(list[(at + k) % n].name, name) != 0) k++; /* almost always the next one */
            if (k == n) disc_bad(w->r, w->path + w->root, 1);
            else {
                at = (at + k) % n;
                if (list[at].size != size) disc_bad(w->r, w->path + w->root, 0);
                at = (at + 1) % n;
            }
            i++;
        }
        w->path[len] = '\0';
    }
    free(list);
    return ok;
}

/* `data` holds sys/ and files/. The report counts sys/fst.bin itself when it is missing or damaged. *cancel (or NULL) stops it. */
static inline void disc_files_check(const char *data, disc_report *r, volatile int *cancel) {
    disc_walk w;
    uint8_t *fst = NULL;
    long size = 0;
    int ok = 0;
    memset(r, 0, sizeof(*r));
    memset(&w, 0, sizeof(w));
    w.r = r;
    w.cancel = cancel;
    snprintf(w.path, sizeof(w.path), "%s/sys/fst.bin", data);
    FILE *f = fopen(w.path, "rb");
    if (f) {
        if (fseek(f, 0, SEEK_END) == 0 && (size = ftell(f)) >= 12 && size <= (4 << 20) && fseek(f, 0, SEEK_SET) == 0 &&
            (fst = (uint8_t *)malloc((size_t)size)) != NULL)
            ok = fread(fst, 1, (size_t)size, f) == (size_t)size;
        fclose(f);
    }
    if (ok) {
        w.fst = fst;
        w.count = disc_be32(fst + 8);
        ok = w.count > 0 && w.count <= (size_t)size / 12;
    }
    if (ok) {
        w.strings = (const char *)fst + (size_t)w.count * 12;
        w.strings_size = (size_t)size - (size_t)w.count * 12;
        snprintf(w.path, sizeof(w.path), "%s/files", data);
        w.root = strlen(data) + 1;
        ok = disc_folder(&w, 1, w.count, 0);
    }
    r->listed = ok;
    if (!ok) disc_bad(r, "sys/fst.bin", 1);
    free(fst);
}

#endif
