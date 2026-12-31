/*
 * lnx_updater.h — Shared GitHub Release self-updater for leleletus Switch 1 / Switch 2 ports.
 * Generalized from Funkin's proven nx_update.h:
 *   - Uses __SWITCH2__ to auto-select the Switch 2 binary (e.g. Funkin-Switch2.nro vs Funkin.nro)
 *   - Parses GitHub /releases/latest JSON with zero external JSON library
 *   - Verifies size + SHA-256 (from asset "digest" or "<asset>.sha256" sidecar file)
 *   - Swaps "<nro>.new" -> "<nro>" atomically keeping "<nro>.old"
 *   - Compiles cleanly on Switch (libnx/libounce + libcurl) and Linux PC (tests)
 */
#ifndef LNX_UPDATER_H
#define LNX_UPDATER_H

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "lnx_sha256.h"
#include "lnx_version.h"

#ifdef __SWITCH__
#include <switch.h>
#endif
#ifdef LNX_USE_CURL
#include <curl/curl.h>
#include <unistd.h>
#endif

typedef enum {
    LNX_STATE_IDLE = 0,
    LNX_STATE_RUNNING = 1,
    LNX_STATE_DONE = 2,
    LNX_STATE_FAILED = 3,
    LNX_STATE_CANCELLED = 4
} lnx_dl_state;

typedef struct {
    const char *repo;             /* e.g. "leleletus/Funkin" */
    const char *current_version;  /* e.g. "1.2.0" */
    const char *asset_switch1;    /* e.g. "Funkin.nro" */
    const char *asset_switch2;    /* e.g. "Funkin-Switch2.nro" */
    const char *user_agent;       /* e.g. "Funkin-NX-Updater/1.0" */
    const char *update_cfg_path;  /* e.g. "sdmc:/switch/Friday-Night-Funkin/update.cfg" */
    const char *api_base;         /* NULL = https://api.github.com (tests use a local server) */
    long timeout_s;               /* for the whole check; 0 = 8 */
    int is_dev_build;             /* 1 = show warning that update replaces test build with public */
} lnx_updater_cfg;

typedef struct {
    int available;                /* 1 if a newer compatible release is available */
    char tag[64];                 /* e.g. "v1.3.1" */
    char version[64];             /* e.g. "1.3.1" */
    char asset_name[128];         /* resolved asset filename for this console */
    char download_url[1024];
    char sha_url[1024];           /* optional "<asset>.sha256" URL */
    char sha256[65];              /* lowercase hex if present in API digest */
    uint64_t size;
    char body[4096];              /* release notes (plain-ish markdown) */
} lnx_update_offer;

typedef struct {
    volatile int state;           /* lnx_dl_state */
    volatile int cancel;
    volatile uint64_t bytes_done;
    uint64_t bytes_total;
    double bytes_per_second;
    long http_status;
    int mismatch;                 /* the file arrived but its SHA-256 is another one */
    char error[256];
} lnx_dl_progress;

static inline const char *lnx_target_asset(const lnx_updater_cfg *cfg) {
#if defined(__SWITCH2__)
    return cfg->asset_switch2 ? cfg->asset_switch2 : cfg->asset_switch1;
#else
    return cfg->asset_switch1;
#endif
}

/* --- Minimal JSON string extraction (handles \n, \r, \t, \", \\, \/) --- */
static inline const char *lnx_json_skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

/* Four hex digits, or a value above 0xFFFF when they are not. */
static inline unsigned long lnx_json_hex4(const char *p) {
    unsigned long v = 0;
    for (int i = 0; i < 4; i++) {
        if (!isxdigit((unsigned char)p[i])) return 0x10000;
        v = v * 16 + (unsigned long)(isdigit((unsigned char)p[i]) ? p[i] - '0' : tolower((unsigned char)p[i]) - 'a' + 10);
    }
    return v;
}

static inline size_t lnx_utf8_put(unsigned long cp, char *out, size_t i, size_t cap) {
    char b[4];
    size_t n = 0;
    if (cp < 0x80) b[n++] = (char)cp;
    else if (cp < 0x800) { b[n++] = (char)(0xC0 | cp >> 6); b[n++] = (char)(0x80 | (cp & 63)); }
    else if (cp < 0x10000) { b[n++] = (char)(0xE0 | cp >> 12); b[n++] = (char)(0x80 | (cp >> 6 & 63)); b[n++] = (char)(0x80 | (cp & 63)); }
    else { b[n++] = (char)(0xF0 | cp >> 18); b[n++] = (char)(0x80 | (cp >> 12 & 63)); b[n++] = (char)(0x80 | (cp >> 6 & 63)); b[n++] = (char)(0x80 | (cp & 63)); }
    if (i + n >= cap) return i;
    memcpy(out + i, b, n);
    return i + n;
}

static inline const char *lnx_json_read_str(const char *p, char *out, size_t cap) {
    size_t i = 0;
    if (*p != '"') return NULL;
    p++;
    while (*p && *p != '"') {
        char c = *p++;
        if (c == '\\' && *p) {
            char e = *p++;
            if (e == 'n') c = '\n';
            else if (e == 'r') c = '\r';
            else if (e == 't') c = '\t';
            else if (e == 'u') {
                unsigned long cp = lnx_json_hex4(p);
                if (cp <= 0xFFFF) p += 4; else cp = '?';
                if (cp >= 0xD800 && cp < 0xDC00 && p[0] == '\\' && p[1] == 'u') {
                    unsigned long lo = lnx_json_hex4(p + 2);
                    if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); p += 6; }
                }
                i = lnx_utf8_put(cp, out, i, cap);
                continue;
            } else c = e;
        }
        if (i + 1 < cap) out[i++] = c;
    }
    if (out && cap > 0) out[i] = '\0';
    return (*p == '"') ? p + 1 : NULL;
}

static inline int lnx_json_find_string(const char *obj, const char *end, const char *key, char *out, size_t cap) {
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    size_t plen = strlen(pat);
    const char *p = obj;
    while (p < end) {
        const char *hit = strstr(p, pat);
        if (!hit || hit >= end) return -1;
        const char *after = lnx_json_skip_ws(hit + plen);
        if (*after == ':') {
            after = lnx_json_skip_ws(after + 1);
            if (*after == '"' && lnx_json_read_str(after, out, cap) != NULL) return 0;
        }
        p = hit + plen;
    }
    return -1;
}

static inline int lnx_json_find_u64(const char *obj, const char *end, const char *key, uint64_t *out) {
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    size_t plen = strlen(pat);
    const char *p = obj;
    while (p < end) {
        const char *hit = strstr(p, pat);
        if (!hit || hit >= end) return -1;
        const char *after = lnx_json_skip_ws(hit + plen);
        if (*after == ':') {
            after = lnx_json_skip_ws(after + 1);
            if (isdigit((unsigned char)*after)) {
                *out = strtoull(after, NULL, 10);
                return 0;
            }
        }
        p = hit + plen;
    }
    return -1;
}

/*
 * Parses a GitHub API /repos/<owner>/<repo>/releases/latest JSON response.
 * Returns 0 on success (check offer->available), -1 on parse error.
 */
static inline int lnx_parse_github_release(const char *json, const lnx_updater_cfg *cfg, lnx_update_offer *offer) {
    memset(offer, 0, sizeof(*offer));
    if (!json || !cfg || !offer) return -1;
    const char *end = json + strlen(json);

    /* Find top-level tag_name (first occurrence is always release.tag_name) */
    if (lnx_json_find_string(json, end, "tag_name", offer->tag, sizeof(offer->tag)) != 0) return -1;
    snprintf(offer->version, sizeof(offer->version), "%.60s", lnx_strip_v(offer->tag));

    /* GitHub sends "body" after "assets". Quotes inside texts are escaped, so "body": only matches the key. */
    const char *assets_key = strstr(json, "\"assets\"");
    lnx_json_find_string(json, end, "body", offer->body, sizeof(offer->body));

    if (lnx_compare_versions(offer->version, cfg->current_version) <= 0) return 0;
    if (cfg->update_cfg_path && lnx_is_version_skipped(cfg->update_cfg_path, offer->version)) return 0;

    const char *target = lnx_target_asset(cfg);
    char sha_target[160];
    snprintf(sha_target, sizeof(sha_target), "%s.sha256", target);

    /* Scan asset objects inside "assets": [ ... ] */
    if (!assets_key) return 0;
    const char *arr = strchr(assets_key, '[');
    if (!arr) return 0;
    const char *p = arr + 1;
    while (*p && *p != ']') {
        const char *obj_start = strchr(p, '{');
        if (!obj_start) break;
        int depth = 0;
        const char *q = obj_start;
        while (*q) {
            if (*q == '{') depth++;
            else if (*q == '}') {
                depth--;
                if (depth == 0) break;
            } else if (*q == '"') {
                q++;
                while (*q && *q != '"') {
                    if (*q == '\\' && q[1]) q++;
                    q++;
                }
            }
            if (*q) q++;
        }
        if (depth != 0) break;
        const char *obj_end = q;

        char name[128] = {0};
        if (lnx_json_find_string(obj_start, obj_end, "name", name, sizeof(name)) == 0) {
            if (strcmp(name, target) == 0) {
                snprintf(offer->asset_name, sizeof(offer->asset_name), "%s", name);
                lnx_json_find_string(obj_start, obj_end, "browser_download_url", offer->download_url, sizeof(offer->download_url));
                lnx_json_find_u64(obj_start, obj_end, "size", &offer->size);
                char digest[128] = {0};
                if (lnx_json_find_string(obj_start, obj_end, "digest", digest, sizeof(digest)) == 0) {
                    if (strncmp(digest, "sha256:", 7) == 0) {
                        for (int i = 0; i < 64 && digest[7 + i]; i++)
                            offer->sha256[i] = (char)tolower((unsigned char)digest[7 + i]);
                        offer->sha256[64] = '\0';
                    }
                }
            } else if (strcmp(name, sha_target) == 0) {
                lnx_json_find_string(obj_start, obj_end, "browser_download_url", offer->sha_url, sizeof(offer->sha_url));
            }
        }
        p = obj_end + 1;
    }

    if (offer->download_url[0] && offer->size > 0) {
        offer->available = 1;
    }
    return 0;
}

/* Converts Markdown release notes to concise plain bullet lines for on-console display. */
static inline void lnx_format_notes(const char *md, char *out, size_t cap) {
    size_t oi = 0;
    const char *p = md;
    while (*p && oi + 4 < cap) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];
        if (len >= sizeof(line) - 2) len = sizeof(line) - 3;
        memcpy(line, p, len);
        line[len] = '\0';
        lnx_trim(line);

        /* Strip markdown noise */
        if (line[0] == '#') {
            char *h = line;
            while (*h == '#' || *h == ' ') h++;
            memmove(line, h, strlen(h) + 1);
        } else if (line[0] == '-' && line[1] == ' ') {
            memmove(line + 4, line + 2, strlen(line + 2) + 1);
            memcpy(line, "\xE2\x80\xA2 ", 4); /* bullet */
        }
        /* Drop ** and ` */
        size_t r = 0, w = 0;
        while (line[r]) {
            if (line[r] == '`') { r++; continue; }
            if (line[r] == '*' && line[r + 1] == '*') { r += 2; continue; }
            line[w++] = line[r++];
        }
        line[w] = '\0';

        if (w > 0 || (oi > 0 && out[oi - 1] != '\n')) {
            size_t copy = strlen(line);
            if (oi + copy + 2 >= cap) break;
            memcpy(out + oi, line, copy);
            oi += copy;
            out[oi++] = '\n';
        }
        if (!nl) break;
        p = nl + 1;
    }
    while (oi > 0 && out[oi - 1] == '\n') oi--;
    out[oi] = '\0';
}

/*
 * Atomic swap: verified "<nro>.new" replaces "<nro>", keeping "<nro>.old" until next boot.
 * Returns 0 on success, -1 on failure (leaves original untouched).
 */
static inline int lnx_atomic_swap(const char *nro_path, const char *new_path) {
    char old_path[1040];
    snprintf(old_path, sizeof(old_path), "%s.old", nro_path);
#ifdef __SWITCH__
    romfsExit();
#endif
    remove(old_path);
    if (rename(nro_path, old_path) != 0) goto fail;
    if (rename(new_path, nro_path) != 0) {
        rename(old_path, nro_path);
        goto fail;
    }
    return 0;
fail:
#ifdef __SWITCH__
    romfsInit();
#endif
    return -1;
}

#ifdef LNX_USE_CURL
typedef struct {
    char *data;
    size_t cap;
    size_t len;
} lnx_buf;

static inline size_t lnx_buf_write(char *ptr, size_t size, size_t nmemb, void *user) {
    lnx_buf *b = (lnx_buf *)user;
    size_t n = size * nmemb;
    if (b->len + n + 1 > b->cap) return 0;
    memcpy(b->data + b->len, ptr, n);
    b->len += n;
    b->data[b->len] = '\0';
    return n;
}

/* Releases only travel over HTTPS; the PC tests define LNX_ALLOW_HTTP to use a local server. */
static inline void lnx_curl_common(CURL *curl, const char *ua) {
    curl_easy_setopt(curl, CURLOPT_USERAGENT, ua);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
#ifdef LNX_ALLOW_HTTP
#elif LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, (long)CURLPROTO_HTTPS);
#endif
}

static inline long lnx_http_get(const char *url, const char *ua, long timeout_s, char *out, size_t cap, long *status) {
    CURL *curl = curl_easy_init();
    *status = 0;
    if (!curl) return -1;
    lnx_buf buf = { out, cap, 0 };
    out[0] = '\0';
    struct curl_slist *hdr = curl_slist_append(NULL, "Accept: application/vnd.github+json");
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdr);
    lnx_curl_common(curl, ua);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, lnx_buf_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    CURLcode rc = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, status);
    curl_slist_free_all(hdr);
    curl_easy_cleanup(curl);
    return rc == CURLE_OK ? (long)buf.len : -1;
}

typedef struct {
    FILE *file;
    lnx_sha256_ctx hash;
    uint64_t expected;
    lnx_dl_progress *p;
} lnx_sink;

static inline size_t lnx_sink_write(char *ptr, size_t size, size_t nmemb, void *user) {
    lnx_sink *s = (lnx_sink *)user;
    size_t n = size * nmemb;
    if (s->p->cancel || s->p->bytes_done + n > s->expected) return 0;
    if (fwrite(ptr, 1, n, s->file) != n) return 0;
    lnx_sha256_update(&s->hash, (const uint8_t *)ptr, n);
    s->p->bytes_done += n;
    return n;
}

static inline int lnx_dl_abort(void *user, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d) {
    (void)a; (void)b; (void)c; (void)d;
    return ((lnx_dl_progress *)user)->cancel;
}

/*
 * Downloads the offer to `dest` ("<nro>.new") and checks its size and SHA-256. Blocking: call it from a worker thread and
 * read `p` from the UI. Without a published SHA-256 it refuses. `dest` only exists afterwards when the state is DONE.
 */
static inline void lnx_download_offer(const lnx_update_offer *o, const char *dest, const char *ua, lnx_dl_progress *p) {
    char sha[65], reply[512];
    time_t t0 = time(NULL);
    p->bytes_total = o->size;
    p->bytes_done = 0;
    p->error[0] = '\0';
    p->state = LNX_STATE_RUNNING;
    snprintf(sha, sizeof(sha), "%s", o->sha256);
    if (strlen(sha) != 64 && o->sha_url[0]) { /* sidecar: "<hex>  <file>" */
        long st = 0;
        if (lnx_http_get(o->sha_url, ua, 20, reply, sizeof(reply), &st) >= 64 && st == 200)
            for (int i = 0; i < 65; i++) sha[i] = i < 64 ? (char)tolower((unsigned char)reply[i]) : '\0';
    }
    if (strlen(sha) != 64) {
        snprintf(p->error, sizeof(p->error), "The release has no SHA-256 to check the download against");
        p->state = LNX_STATE_FAILED;
        return;
    }
    for (int attempt = 0; attempt < 4 && !p->cancel; attempt++) {
        lnx_sink s;
        uint8_t digest[32];
        char hex[65];
        CURL *curl = curl_easy_init();
        if (!curl) { snprintf(p->error, sizeof(p->error), "curl_easy_init failed"); break; }
        memset(&s, 0, sizeof(s));
        s.file = fopen(dest, "wb");
        if (!s.file) {
            snprintf(p->error, sizeof(p->error), "Cannot write to the SD card (errno %d)", errno);
            curl_easy_cleanup(curl);
            break;
        }
        s.expected = o->size;
        s.p = p;
        p->bytes_done = 0;
        lnx_sha256_init(&s.hash);
        lnx_curl_common(curl, ua);
        curl_easy_setopt(curl, CURLOPT_URL, o->download_url);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, lnx_dl_abort);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, p);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, lnx_sink_write);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &s);
        CURLcode rc = curl_easy_perform(curl);
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_cleanup(curl);
        int closed = fclose(s.file);
        p->http_status = status;
        double dt = difftime(time(NULL), t0);
        if (dt > 0) p->bytes_per_second = (double)p->bytes_done / dt;
        if (rc == CURLE_OK && status == 200 && closed == 0 && p->bytes_done == o->size) {
            lnx_sha256_final(&s.hash, digest);
            lnx_hex_encode(digest, 32, hex);
            if (strcmp(hex, sha) == 0) { p->state = LNX_STATE_DONE; return; }
            p->mismatch = 1;
            snprintf(p->error, sizeof(p->error), "The downloaded file does not match the release's SHA-256");
            break; /* the same bytes would come again */
        }
        remove(dest);
        if (p->cancel) break;
        if (rc == CURLE_OK) snprintf(p->error, sizeof(p->error), "GitHub answered with HTTP %ld", status);
        else snprintf(p->error, sizeof(p->error), "%.200s", curl_easy_strerror(rc));
        if (status == 404) break;
        for (int i = 0; i < 30 * (attempt + 1) && !p->cancel; i++) usleep(100000);
    }
    remove(dest);
    p->state = p->cancel ? LNX_STATE_CANCELLED : LNX_STATE_FAILED;
}

static inline int lnx_check_latest_release(const lnx_updater_cfg *cfg, lnx_update_offer *offer, long *http_status) {
    char url[256];
    snprintf(url, sizeof(url), "%s/repos/%s/releases/latest", cfg->api_base ? cfg->api_base : "https://api.github.com", cfg->repo);
    char *reply = (char *)malloc(524288);
    if (!reply) return -1;
    long n = lnx_http_get(url, cfg->user_agent, cfg->timeout_s ? cfg->timeout_s : 8, reply, 524288, http_status);
    int rc = -1;
    if (n > 0 && *http_status == 200) {
        rc = lnx_parse_github_release(reply, cfg, offer);
    }
    free(reply);
    return rc;
}
#endif /* LNX_USE_CURL */

#endif /* LNX_UPDATER_H */
