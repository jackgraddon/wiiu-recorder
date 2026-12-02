/* wiiu-recorder Viewer: recordings on the SD card, info files, views, delete. */
#include <dirent.h>
#ifdef __WIIU__
#include <malloc.h>
#endif
#include <nn/acp/title.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "codec.h"
#include "viewer.h"
#include <SDL_image.h>

rec_t *g_recs;
int g_nrecs;
view_opts_t g_view_opts;
int g_view[MAX_RECS], g_nview;

uint32_t be32(const uint8_t *p) {
    return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 8 | p[3];
}

static int part_cmp(const void *a, const void *b) { return strcmp((const char *) a, (const char *) b); }

/* Part files of a folder, sorted. Returns the count (0 = not a recording). */
int list_parts(const char *dir, char (*parts)[32], int max) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        size_t l = strlen(e->d_name);
        if (l < 31 && strncmp(e->d_name, "part-", 5) == 0 && l > 4 && strcmp(e->d_name + l - 4, ".rwu") == 0) {
            strcpy(parts[n++], e->d_name);
        }
    }
    closedir(d);
    qsort(parts, n, 32, part_cmp);
    return n;
}

/* A part is finished when it ends with the 20-byte END! record. */
static int part_finished(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t e[4] = {0};
    int ok = fseek(f, -20, SEEK_END) == 0 && fread(e, 1, 4, f) == 4 && memcmp(e, "END!", 4) == 0;
    fclose(f);
    return ok;
}

const char *codec_name(uint32_t codec) {
    switch (codec) {
    case 0: return "XOR-RLE (lossless)";
    case 1: return "Lossless";
    case 2: return "Smaller (slightly lossy)";
    case 3: return "Fast (lossy)";
    }
    return "?";
}

const char *rec_label(const rec_t *r) { return r->title[0] ? r->title : r->game; }

/* ---- scanning a recording ------------------------------------------------------------------------------------- */
typedef struct {
    int any;
    uint32_t t_first, t_last;
    uint32_t mark_us[MAX_MARKS], nmarks;
    int codec; /* -1 until the first TV frame */
} walk_t;

/* Walks the record headers of a part (payloads skipped). want_thumb: decode a TV frame into `thumb` (the first one
 * that isn't nearly black, within ~3 s). Returns 1 if a thumbnail was made. */
static int walk_part(const char *path, walk_t *w, rec_t *r, int want_thumb) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    setvbuf(f, NULL, _IOFBF, 64 * 1024);
    uint8_t h[32];
    int got_thumb = 0, tried = 0;
    if (fread(h, 1, 32, f) != 32 || memcmp(h, "RWU1", 4) != 0) {
        fclose(f);
        return 0;
    }
    uint32_t tv_w = be32(h + 8), tv_h = be32(h + 12);
    if (be32(h + 4) >= 3 && !r->tv_w) {
        r->tv_w = tv_w;
        r->tv_h = tv_h;
        r->gp_w = be32(h + 24);
        r->gp_h = be32(h + 28);
    }
    for (;;) {
        if (fread(h, 1, 16, f) != 16) break;
        if (memcmp(h, "FRAM", 4) == 0) {
            uint8_t rr[16];
            if (fread(rr, 1, 16, f) != 16) break;
            uint32_t t = be32(h + 8), flags = be32(h + 12), size = be32(rr);
            if (!w->any) w->t_first = t;
            w->t_last = t;
            w->any    = 1;
            uint32_t codec = (flags >> 8) & 0xFF, stream = (flags >> 16) & 0xFF;
            if (stream == 0 && w->codec < 0) w->codec = (int) codec;
            if (want_thumb && !got_thumb && stream == 0 && codec >= 1 && codec <= 3 && tv_w && tv_h &&
                tv_w * tv_h <= 1280u * 720u) {
                uint8_t *payload = malloc(size);
                uint16_t *frame  = malloc(tv_w * tv_h * 2u);
                int ok           = payload && frame && fread(payload, 1, size, f) == size &&
                         (codec == 3 ? codec_c420_decode(payload, size, frame, tv_h, tv_w)
                                     : codec_q565_decode(payload, size, frame, tv_w * tv_h)) == 0;
                if (ok) {
                    uint32_t lum = 0;
                    for (int y = 0; y < THUMB_H; y++)
                        for (int x = 0; x < THUMB_W; x++) {
                            uint16_t v                = frame[(y * tv_h / THUMB_H) * tv_w + x * tv_w / THUMB_W];
                            r->thumb[y * THUMB_W + x] = v;
                            lum += (v >> 11) + ((v >> 5) & 63) / 2u + (v & 31);
                        }
                    tried++;
                    got_thumb = lum / (THUMB_W * THUMB_H) >= 6u || tried >= 45;
                }
                free(payload);
                free(frame);
                if (!ok) break;
                continue;
            }
            if (fseek(f, size, SEEK_CUR) != 0) break;
        } else if (memcmp(h, "AUDI", 4) == 0) {
            if (fseek(f, (long) be32(h + 8) * (be32(h + 12) & 0xFFFF) * 2, SEEK_CUR) != 0) break;
        } else if (memcmp(h, "MARK", 4) == 0) {
            if (w->nmarks < MAX_MARKS) w->mark_us[w->nmarks++] = be32(h + 4);
        } else {
            break; /* END! or unknown */
        }
    }
    fclose(f);
    return got_thumb || tried;
}

/* ---- thumbnail cache (v2, 320x180): "RWV2", duration ms, then THUMB_W x THUMB_H RGB565 ------------------------ */
static int load_thumb(rec_t *r) {
    if (!r->thumb) r->thumb = malloc(THUMB_W * THUMB_H * 2);
    if (!r->thumb) return 0;
    char p[192];
    snprintf(p, sizeof p, "%s/%s.bin", THUMBDIR, r->name);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    uint8_t h[8];
    int ok = fread(h, 1, 8, f) == 8 && memcmp(h, "RWV2", 4) == 0 &&
             fread(r->thumb, 2, THUMB_W * THUMB_H, f) == THUMB_W * THUMB_H;
    fclose(f);
    return ok;
}

/* Thumbnails are read from the cache when first drawn (a few per frame), not at start-up. */
int g_thumb_budget;

SDL_Texture *rec_texture(rec_t *r) {
    int k = g_scr;
    if (r->tex[k] || !r->has_thumb) return r->tex[k];
    if (!r->thumb) {
        if (g_thumb_budget <= 0) return NULL;
        g_thumb_budget--;
        if (!load_thumb(r)) {
            r->has_thumb = 0;
            return NULL;
        }
    }
    r->tex[k] = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STATIC, THUMB_W, THUMB_H);
    if (r->tex[k]) SDL_UpdateTexture(r->tex[k], NULL, r->thumb, THUMB_W * 2);
    return r->tex[k];
}

static SDL_Texture *load_title_icon(const char *tid_hex) {
    char dir[512] = {0};
    uint64_t tid = strtoull(tid_hex, NULL, 16);
    if (ACPGetTitleMetaDir(tid, dir, sizeof dir) != ACP_RESULT_SUCCESS || !dir[0]) return NULL;
    char path[560];
    snprintf(path, sizeof path, "%s/iconTex.tga", dir);
    SDL_Surface *s = IMG_Load(path);
    if (!s) {
        /* some layouts keep iconTex.tga next to meta */
        snprintf(path, sizeof path, "%s/../meta/iconTex.tga", dir);
        s = IMG_Load(path);
    }
    if (!s) return NULL;
    SDL_Texture *t = SDL_CreateTextureFromSurface(g_ren, s);
    SDL_FreeSurface(s);
    return t;
}

SDL_Texture *rec_icon(rec_t *r) {
    int k = g_scr;
    if (r->icon[k]) return r->icon[k];
    if (r->icon_state < 0) return NULL;
    if (r->icon_state == 0) {
        if (g_thumb_budget <= 0) return NULL;
        g_thumb_budget--;
        char tid[17];
        memcpy(tid, r->name, 16); tid[16] = 0;
        /* load icon for current renderer; others will load on demand */
        r->icon[k] = load_title_icon(tid);
        r->icon_state = 1;
        if (!r->icon[k]) { r->icon_state = -1; return NULL; }
        return r->icon[k];
    }
    /* state 1 means we tried; load for this renderer if missing */
    if (g_thumb_budget <= 0) return NULL;
    g_thumb_budget--;
    char tid[17]; memcpy(tid, r->name, 16); tid[16] = 0;
    r->icon[k] = load_title_icon(tid);
    return r->icon[k];
}

static void save_thumb(const rec_t *r) {
    mkdir(ROOT "/.viewer", 0777);
    mkdir(THUMBDIR, 0777);
    char p[192];
    snprintf(p, sizeof p, "%s/%s.bin", THUMBDIR, r->name);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    uint8_t h[8] = {'R', 'W', 'V', '2', (uint8_t) (r->duration_ms >> 24), (uint8_t) (r->duration_ms >> 16),
                    (uint8_t) (r->duration_ms >> 8), (uint8_t) r->duration_ms};
    fwrite(h, 1, 8, f);
    fwrite(r->thumb, 2, THUMB_W * THUMB_H, f);
    fclose(f);
}

/* ---- info.txt ------------------------------------------------------------------------------------------------- */
static void clean_value(char *dst, size_t cap, const char *src) {
    size_t n = 0;
    for (; *src && n + 1 < cap; src++)
        if (*src != '\n' && *src != '\r') dst[n++] = *src;
    dst[n] = 0;
}

/* Reads info.txt. Returns 1 if the derived fields are present and match `nparts`. */
static int load_info(rec_t *r, uint32_t nparts) {
    char p[200], line[512];
    snprintf(p, sizeof p, "%s/%s/info.txt", ROOT, r->name);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    uint32_t parts = 0;
    int have_len = 0, have_thumb = 0;
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (line[0] == '#' || !eq) continue;
        *eq             = 0;
        const char *k   = line;
        char *v         = eq + 1;
        v[strcspn(v, "\r\n")] = 0;
        if (!strcmp(k, "title")) clean_value(r->title, sizeof r->title, v);
        else if (!strcmp(k, "tags")) clean_value(r->tags, sizeof r->tags, v);
        else if (!strcmp(k, "favorite")) r->favorite = atoi(v) != 0;
        else if (!strcmp(k, "parts")) parts = (uint32_t) strtoul(v, NULL, 10);
        else if (!strcmp(k, "length_ms")) r->duration_ms = (uint32_t) strtoul(v, NULL, 10), have_len = 1;
        else if (!strcmp(k, "bytes")) r->bytes = strtoull(v, NULL, 10);
        else if (!strcmp(k, "tv")) sscanf(v, "%ux%u", &r->tv_w, &r->tv_h);
        else if (!strcmp(k, "gamepad")) sscanf(v, "%ux%u", &r->gp_w, &r->gp_h);
        else if (!strcmp(k, "codec")) r->codec = (uint32_t) strtoul(v, NULL, 10);
        else if (!strcmp(k, "thumb")) r->has_thumb = atoi(v) != 0, have_thumb = 1;
        else if (!strcmp(k, "markers")) {
            r->nmarks = 0;
            for (char *s = v; *s && r->nmarks < MAX_MARKS;) {
                r->marks[r->nmarks++] = (uint32_t) strtoul(s, &s, 10);
                if (*s == ',') s++;
                else break;
            }
        }
    }
    fclose(f);
    r->nparts = parts;
    if (!have_thumb) r->has_thumb = 1; /* info.txt from v0.4-0.5.3: assume the cache has one; drawing checks */
    return have_len && parts == nparts;
}

int library_save_info(rec_t *r) {
    char p[200], tmp[208];
    snprintf(p, sizeof p, "%s/%s/info.txt", ROOT, r->name);
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    FILE *f = fopen(tmp, "w");
    if (!f) return 0;
    char tid[17];
    memcpy(tid, r->name, 16);
    tid[16] = 0;
    fprintf(f, "# wiiu-recorder recording info (written by the Viewer app; read by rwu2mp4.py)\n");
    fprintf(f, "v=1\ntitle=%s\ntags=%s\nfavorite=%d\ngame=%s\ntitle_id=%s\nkind=%s\n", r->title, r->tags,
            r->favorite, r->game, tid, r->clip ? "clip" : "recording");
    fprintf(f, "length_ms=%u\nparts=%u\nbytes=%llu\ntv=%ux%u\ngamepad=%ux%u\ncodec=%u\nthumb=%d\nmarkers=",
            r->duration_ms, r->nparts, (unsigned long long) r->bytes, r->tv_w, r->tv_h, r->gp_w, r->gp_h, r->codec,
            r->has_thumb);
    for (uint32_t i = 0; i < r->nmarks; i++) fprintf(f, "%s%u", i ? "," : "", r->marks[i]);
    fprintf(f, "\n");
    int ok = fclose(f) == 0;
    remove(p); /* FAT rename doesn't replace */
    return ok && rename(tmp, p) == 0;
}

/* Game name from the console's title metadata (falls back to the title ID). Cached per title. */
static void title_name(const char *tid_hex, char *out, size_t out_size) {
    static struct {
        char tid[17];
        char name[64];
    } cache[32];
    static int ncache;
    for (int i = 0; i < ncache; i++)
        if (strcmp(cache[i].tid, tid_hex) == 0) {
            snprintf(out, out_size, "%s", cache[i].name);
            return;
        }
    snprintf(out, out_size, "%s", tid_hex);
    ACPMetaXml *meta = memalign(0x40, sizeof(ACPMetaXml));
    if (meta) {
        memset(meta, 0, sizeof(ACPMetaXml));
        uint64_t tid = strtoull(tid_hex, NULL, 16);
        if (ACPGetTitleMetaXml(tid, meta) == ACP_RESULT_SUCCESS && meta->longname_en[0]) {
            snprintf(out, out_size, "%.63s", meta->longname_en);
            for (char *c = out; *c; c++)
                if (*c == '\n') *c = ' ';
        }
        free(meta);
    }
    if (ncache < 32) {
        snprintf(cache[ncache].tid, sizeof cache[ncache].tid, "%s", tid_hex);
        snprintf(cache[ncache].name, sizeof cache[ncache].name, "%s", out);
        ncache++;
    }
}

static int mtime_cmp(const void *a, const void *b) {
    const rec_t *x = a, *y = b;
    return x->mtime < y->mtime ? 1 : x->mtime > y->mtime ? -1 : 0;
}

void library_scan(void (*progress)(uint32_t done, uint32_t total, int nnew)) {
    for (int i = 0; i < g_nrecs; i++) {
        for (int k = 0; k < 2; k++) {
            if (g_recs[i].tex[k]) SDL_DestroyTexture(g_recs[i].tex[k]);
            if (g_recs[i].icon[k]) SDL_DestroyTexture(g_recs[i].icon[k]);
        }
        free(g_recs[i].thumb);
    }
    g_nrecs = 0;
    uint64_t t0 = SDL_GetTicks64();
    ulog("scan: start");
    DIR *d  = opendir(ROOT);
    if (!d) {
        view_rebuild();
        return;
    }
    struct dirent *e;
    while ((e = readdir(d)) && g_nrecs < MAX_RECS) {
        const char *n = e->d_name;
        if (n[0] == '.' || strlen(n) < 18 || n[16] != '-' || strlen(n) >= sizeof g_recs[0].name) continue;
        rec_t *r = &g_recs[g_nrecs];
        memset(r, 0, sizeof *r);
        snprintf(r->name, sizeof r->name, "%s", n);
        char path[160];
        snprintf(path, sizeof path, "%s/%s", ROOT, n);
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        /* The recording's start time is in its name: seconds since 2000-01-01 in the console's local time (the
         * folder's own date changes whenever its info.txt is written). Shown with gmtime() so it stays local. */
        unsigned long secs = strtoul(n + 17, NULL, 16);
        r->mtime           = secs ? (time_t) (946684800ul + secs) : st.st_mtime;
        r->clip  = strstr(n, "-replay") != NULL;
        g_nrecs++;
    }
    closedir(d);
    ulog("scan: %d folders listed in %u ms", g_nrecs, (unsigned) (SDL_GetTicks64() - t0));
    qsort(g_recs, g_nrecs, sizeof(rec_t), mtime_cmp);

    /* Pass 1 (fast): finished folders, game names, info.txt and thumbnails already made. Pass 2: walk every part of
     * the new or changed ones (thumbnail, length, markers), reporting progress by parts. */
    static char parts[256][32];
    static uint8_t need[MAX_RECS];
    int keep = 0, nnew = 0;
    uint32_t total_parts = 0;
    if (progress) progress(0, 0, 0);
    for (int i = 0; i < g_nrecs; i++) {
        rec_t *r = &g_recs[i];
        char dir[160], p[200], tid[17];
        snprintf(dir, sizeof dir, "%s/%s", ROOT, r->name);
        int np = list_parts(dir, parts, 256);
        if (np == 0) continue;
        int info_ok = load_info(r, (uint32_t) np); /* only written for finished folders with these parts */
        snprintf(p, sizeof p, "%s/%s", dir, parts[np - 1]);
        if (!info_ok && !part_finished(p)) continue; /* still being written */
        memcpy(tid, r->name, 16);
        tid[16] = 0;
        title_name(tid, r->game, sizeof r->game);
        r->nparts    = (uint32_t) np; /* thumbnails are read from the cache when drawn */
        need[keep]   = !info_ok ? (uint8_t) (1 + (load_thumb(r) ? 1 : 0)) : 0; /* 1 needs a thumbnail, 2 doesn't */
        if (need[keep] == 2) r->has_thumb = 1;
        if (need[keep]) {
            nnew++;
            total_parts += (uint32_t) np;
        }
        if (keep != i) g_recs[keep] = *r;
        keep++;
    }
    g_nrecs = keep;
    ulog("scan: %d folders read in %u ms, %d new", g_nrecs, (unsigned) (SDL_GetTicks64() - t0), nnew);
    uint32_t done_parts = 0;
    for (int i = 0; i < g_nrecs && nnew; i++) {
        if (!need[i]) continue;
        rec_t *r = &g_recs[i];
        char dir[160], p[200];
        snprintf(dir, sizeof dir, "%s/%s", ROOT, r->name);
        int np       = list_parts(dir, parts, 256);
        int thumb_ok = need[i] == 2;
        if (!r->thumb) r->thumb = malloc(THUMB_W * THUMB_H * 2);
        walk_t w;
        memset(&w, 0, sizeof w);
        w.codec  = -1;
        r->bytes = 0;
        r->tv_w = r->tv_h = r->gp_w = r->gp_h = 0;
        for (int k = 0; k < np; k++) {
            if (progress) progress(done_parts + (uint32_t) k, total_parts, nnew);
            snprintf(p, sizeof p, "%s/%s", dir, parts[k]);
            struct stat st;
            if (stat(p, &st) == 0) r->bytes += (uint64_t) st.st_size;
            if (r->thumb && walk_part(p, &w, r, !thumb_ok && !r->has_thumb)) r->has_thumb = 1;
        }
        done_parts += (uint32_t) np;
        r->nparts      = (uint32_t) np;
        r->duration_ms = w.any ? (w.t_last - w.t_first) / 1000u : 0;
        r->codec       = w.codec < 0 ? 0u : (uint32_t) w.codec;
        r->nmarks      = 0;
        for (uint32_t m = 0; m < w.nmarks; m++)
            r->marks[r->nmarks++] = w.mark_us[m] > w.t_first ? (w.mark_us[m] - w.t_first) / 1000u : 0u;
        if (r->has_thumb && !thumb_ok) save_thumb(r);
        library_save_info(r);
    }
    if (progress && nnew) progress(total_parts, total_parts, nnew);
    view_rebuild();
}

/* Deletes every file in the folder, the folder, and its thumbnail. */
int library_delete(rec_t *r) {
    char dir[160], p[300];
    snprintf(dir, sizeof dir, "%s/%s", ROOT, r->name);
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
            remove(p);
        }
        closedir(d);
    }
    snprintf(p, sizeof p, "%s/%s.bin", THUMBDIR, r->name);
    remove(p);
    int ok = rmdir(dir) == 0;
    vlog("delete %s: %s", r->name, ok ? "ok" : "failed");
    for (int k = 0; k < 2; k++) {
        if (r->tex[k]) SDL_DestroyTexture(r->tex[k]), r->tex[k] = NULL;
        if (r->icon[k]) SDL_DestroyTexture(r->icon[k]), r->icon[k] = NULL;
    }
    free(r->thumb);
    r->thumb = NULL;
    r->icon_state = 0;
    return ok;
}

int sd_space(uint64_t *free_b, uint64_t *total_b) {
    struct statvfs s;
    if (statvfs(ROOT, &s) != 0 || !s.f_blocks) return 0;
    *free_b  = (uint64_t) s.f_bavail * s.f_frsize;
    *total_b = (uint64_t) s.f_blocks * s.f_frsize;
    return 1;
}

/* ---- tags ----------------------------------------------------------------------------------------------------- */
/* Tags are comma-separated, compared case-insensitively, spaces around them ignored. */
static const char *next_tag(const char *s, char *out, size_t cap) {
    while (*s == ' ' || *s == ',') s++;
    if (!*s) return NULL;
    size_t n = 0;
    while (*s && *s != ',') {
        if (n + 1 < cap) out[n++] = *s;
        s++;
    }
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
    return s;
}

int tags_has(const char *tags, const char *tag) {
    char t[48];
    for (const char *s = tags; (s = next_tag(s, t, sizeof t));)
        if (!strcasecmp(t, tag)) return 1;
    return 0;
}

void tags_add(char *tags, size_t cap, const char *tag) {
    if (!tag[0] || tags_has(tags, tag)) return;
    size_t l = strlen(tags);
    snprintf(tags + l, cap - l, "%s%s", l ? ", " : "", tag);
}

void tags_remove(char *tags, const char *tag) {
    char out[128] = "", t[48];
    for (const char *s = tags; (s = next_tag(s, t, sizeof t));)
        if (strcasecmp(t, tag)) tags_add(out, sizeof out, t);
    strcpy(tags, out);
}

/* ---- views ---------------------------------------------------------------------------------------------------- */
const char *sort_name(int s) {
    static const char *n[] = {"Newest", "Oldest", "Longest", "Shortest", "Game", "Title"};
    return s >= 0 && s < SORT_COUNT ? n[s] : "?";
}

const char *kind_name(int k) {
    static const char *n[] = {"Everything", "Clips", "Recordings"};
    return k >= 0 && k < KIND_COUNT ? n[k] : "?";
}

static int view_cmp(const void *a, const void *b) {
    const rec_t *x = &g_recs[*(const int *) a], *y = &g_recs[*(const int *) b];
    int c = 0;
    switch (g_view_opts.sort) {
    case SORT_OLDEST: c = x->mtime < y->mtime ? -1 : x->mtime > y->mtime; break;
    case SORT_LONGEST: c = x->duration_ms > y->duration_ms ? -1 : x->duration_ms < y->duration_ms; break;
    case SORT_SHORTEST: c = x->duration_ms < y->duration_ms ? -1 : x->duration_ms > y->duration_ms; break;
    case SORT_GAME: c = strcasecmp(x->game, y->game); break;
    case SORT_TITLE: c = strcasecmp(rec_label(x), rec_label(y)); break;
    }
    if (!c) c = x->mtime > y->mtime ? -1 : x->mtime < y->mtime; /* then newest first */
    return c;
}

void view_rebuild(void) {
    g_nview = 0;
    for (int i = 0; i < g_nrecs; i++) {
        const rec_t *r = &g_recs[i];
        if (g_view_opts.kind == KIND_CLIPS && !r->clip) continue;
        if (g_view_opts.kind == KIND_RECORDINGS && r->clip) continue;
        if (g_view_opts.favorites && !r->favorite) continue;
        if (g_view_opts.game[0] && strcmp(r->game, g_view_opts.game)) continue;
        if (g_view_opts.tag[0] && !tags_has(r->tags, g_view_opts.tag)) continue;
        g_view[g_nview++] = i;
    }
    qsort(g_view, g_nview, sizeof(int), view_cmp);
}

int distinct_games(const char **out, int max) {
    int n = 0;
    for (int i = 0; i < g_nrecs; i++) {
        int seen = 0;
        for (int k = 0; k < n && !seen; k++) seen = !strcmp(out[k], g_recs[i].game);
        if (!seen && n < max) out[n++] = g_recs[i].game;
    }
    return n;
}

int distinct_tags(char (*out)[48], int max) {
    int n = 0;
    char t[48];
    for (int i = 0; i < g_nrecs; i++)
        for (const char *s = g_recs[i].tags; (s = next_tag(s, t, sizeof t));) {
            int seen = 0;
            for (int k = 0; k < n && !seen; k++) seen = !strcasecmp(out[k], t);
            if (!seen && n < max) strcpy(out[n++], t);
        }
    return n;
}
