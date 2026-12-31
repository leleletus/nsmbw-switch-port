/*
 * lnx_version.h — Shared version parsing, comparison and release/update config
 * for leleletus Switch 1 / Switch 2 homebrew ports.
 *
 * Pure C99, zero external dependencies.
 */
#ifndef LNX_VERSION_H
#define LNX_VERSION_H

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char version[64];
    char repo[128];
    char channel[32];
} lnx_release_info;

static inline void lnx_trim(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' || s[len - 1] == ' ' || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

static inline const char *lnx_strip_v(const char *tag) {
    if (!tag) return "";
    if ((tag[0] == 'v' || tag[0] == 'V') && isdigit((unsigned char)tag[1])) return tag + 1;
    return tag;
}

/*
 * Compares two numeric dot-separated versions (optional leading 'v').
 * Returns -1 if a < b, 0 if a == b, +1 if a > b.
 * Trailing suffixes like "-beta" or "+build" stop numeric parsing of the segment.
 */
static inline int lnx_compare_versions(const char *a, const char *b) {
    const char *pa = lnx_strip_v(a);
    const char *pb = lnx_strip_v(b);
    for (int i = 0; i < 6; i++) {
        unsigned long na = 0, nb = 0;
        while (isdigit((unsigned char)*pa)) { na = na * 10 + (unsigned long)(*pa - '0'); pa++; }
        while (isdigit((unsigned char)*pb)) { nb = nb * 10 + (unsigned long)(*pb - '0'); pb++; }
        if (na < nb) return -1;
        if (na > nb) return 1;
        while (*pa && *pa != '.') pa++;
        while (*pb && *pb != '.') pb++;
        if (*pa == '.') pa++;
        if (*pb == '.') pb++;
        if (!*pa && !*pb) break;
    }
    return 0;
}

/*
 * Reads release.txt: "version 1.3.1\nrepo leleletus/Funkin\n" (as Funkin writes it) or the same with "=".
 * Returns 0 if at least version and repo are non-empty.
 */
static inline int lnx_read_release_file(const char *path, lnx_release_info *out) {
    memset(out, 0, sizeof(*out));
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        lnx_trim(line);
        if (!line[0] || line[0] == '#') continue;
        char *eq = strpbrk(line, "= \t"); /* "key=value" or Funkin's "key value" */
        if (!eq) continue;
        *eq = '\0';
        char *val = eq + 1;
        lnx_trim(line);
        lnx_trim(val);
        if (strcmp(line, "version") == 0) snprintf(out->version, sizeof(out->version), "%s", lnx_strip_v(val));
        else if (strcmp(line, "repo") == 0) snprintf(out->repo, sizeof(out->repo), "%s", val);
        else if (strcmp(line, "channel") == 0) snprintf(out->channel, sizeof(out->channel), "%s", val);
    }
    fclose(f);
    return (out->version[0] && out->repo[0]) ? 0 : -1;
}

/*
 * Checks if `version` is recorded as skipped in `update_cfg_path` (e.g. "skip=1.3.1").
 */
static inline int lnx_is_version_skipped(const char *update_cfg_path, const char *version) {
    FILE *f = fopen(update_cfg_path, "r");
    if (!f) return 0;
    char line[256];
    const char *target = lnx_strip_v(version);
    int skipped = 0;
    while (fgets(line, sizeof(line), f)) {
        lnx_trim(line);
        if (strncmp(line, "skip=", 5) == 0) {
            if (strcmp(lnx_strip_v(line + 5), target) == 0) {
                skipped = 1;
                break;
            }
        }
    }
    fclose(f);
    return skipped;
}

static inline int lnx_write_skip_version(const char *update_cfg_path, const char *version) {
    FILE *f = fopen(update_cfg_path, "w");
    if (!f) return -1;
    fprintf(f, "skip=%s\n", lnx_strip_v(version));
    fclose(f);
    return 0;
}

/* Formats bytes into human-readable string (e.g. "95.1 MB"). */
static inline void lnx_format_bytes(double bytes, char *out, size_t cap) {
    if (bytes >= 1024.0 * 1024.0 * 1024.0)
        snprintf(out, cap, "%.2f GB", bytes / (1024.0 * 1024.0 * 1024.0));
    else if (bytes >= 1024.0 * 1024.0)
        snprintf(out, cap, "%.1f MB", bytes / (1024.0 * 1024.0));
    else if (bytes >= 1024.0)
        snprintf(out, cap, "%.0f KB", bytes / 1024.0);
    else
        snprintf(out, cap, "%.0f B", bytes);
}

#endif /* LNX_VERSION_H */
