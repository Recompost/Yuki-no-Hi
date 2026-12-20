/* The installed game data file (runtime/include/discdata.h): writer,
 * header reader and verifier.  discimg.c reads it (kind "data").
 * Plain C; the SHA-256 and CRC-32 are written here from FIPS 180-4 and the
 * IEEE 802.3 polynomial (no library), so the installer and the runtime share
 * them. */
#include "discdata.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <io.h>
#define dd_fseek64 _fseeki64
#define dd_ftell64 _ftelli64
#else
#include <unistd.h>
#define dd_fseek64 fseeko
#define dd_ftell64 ftello
#endif

static void dd_seterr(char *err, size_t cap, const char *fmt, const char *a, const char *b) {
    if (err && cap) snprintf(err, cap, fmt, a ? a : "", b ? b : "");
}

/* ---------------------------------------------------------------- CRC-32 */

/* slicing-by-8 (eight bytes per step; the byte-wise table loop ran at about
 * 0.6 GB/s, and the game checks every 16-sector chunk of the data file on
 * its first read, on the emulation thread).  Same CRC-32 (IEEE, reflected). */
static uint32_t crc_tab[8][256];
static int crc_ready;

static void dd_crc_init(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_tab[0][i] = c;
    }
    for (uint32_t i = 0; i < 256; i++)
        for (int t = 1; t < 8; t++) crc_tab[t][i] = (crc_tab[t - 1][i] >> 8) ^ crc_tab[0][crc_tab[t - 1][i] & 0xFF];
    __atomic_store_n(&crc_ready, 1, __ATOMIC_RELEASE);
}

uint32_t discdata_crc32(uint32_t crc, const void *p, size_t n) {
    if (!__atomic_load_n(&crc_ready, __ATOMIC_ACQUIRE)) dd_crc_init();   /* idempotent: two threads at once write the same tables */
    const uint8_t *b = (const uint8_t *)p;
    crc = ~crc;
    for (; n >= 8; n -= 8, b += 8) {
        uint32_t lo = ((uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24) ^ crc;
        uint32_t hi = (uint32_t)b[4] | (uint32_t)b[5] << 8 | (uint32_t)b[6] << 16 | (uint32_t)b[7] << 24;
        crc = crc_tab[7][lo & 0xFF] ^ crc_tab[6][(lo >> 8) & 0xFF] ^ crc_tab[5][(lo >> 16) & 0xFF] ^ crc_tab[4][lo >> 24] ^
              crc_tab[3][hi & 0xFF] ^ crc_tab[2][(hi >> 8) & 0xFF] ^ crc_tab[1][(hi >> 16) & 0xFF] ^ crc_tab[0][hi >> 24];
    }
    while (n--) crc = crc_tab[0][(crc ^ *b++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

/* ---------------------------------------------------------------- SHA-256 */

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha_block(discdata_sha *s, const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

void discdata_sha_init(discdata_sha *s) {
    static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->h, iv, sizeof iv);
    s->len = 0;
    s->n = 0;
}

void discdata_sha_update(discdata_sha *s, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    s->len += n;
    if (s->n) {
        size_t k = 64 - s->n < n ? 64 - s->n : n;
        memcpy(s->buf + s->n, b, k);
        s->n += k; b += k; n -= k;
        if (s->n == 64) { sha_block(s, s->buf); s->n = 0; }
    }
    while (n >= 64) { sha_block(s, b); b += 64; n -= 64; }
    if (n) { memcpy(s->buf, b, n); s->n = n; }
}

void discdata_sha_final(discdata_sha *s, uint8_t out[32]) {
    uint64_t bits = s->len * 8;
    uint8_t pad = 0x80;
    discdata_sha_update(s, &pad, 1);
    uint8_t z = 0;
    while (s->n != 56) discdata_sha_update(s, &z, 1);
    uint8_t L[8];
    for (int i = 0; i < 8; i++) L[i] = (uint8_t)(bits >> (56 - 8 * i));
    discdata_sha_update(s, L, 8);
    for (int i = 0; i < 8; i++) {
        out[4 * i] = (uint8_t)(s->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(s->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)s->h[i];
    }
}

static void hex32(const uint8_t b[32], char hex[65]) {
    static const char d[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) { hex[2 * i] = d[b[i] >> 4]; hex[2 * i + 1] = d[b[i] & 15]; }
    hex[64] = 0;
}

/* ---------------------------------------------------------------- header */

static void dd_put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void put64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t get64(const uint8_t *p) { return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32; }

enum {
    H_MAGIC = 0, H_VERSION = 8, H_HSIZE = 12, H_NTRACKS = 16, H_CHUNK = 20, H_DATAOFF = 24, H_DATABYTES = 32,
    H_SECTORS = 40, H_CRCOFF = 48, H_NCHUNKS = 56, H_TABCRC = 60, H_SHA = 64, H_KIND = 96, H_HCRC = 104,
    H_TRACKS = 128, H_TRACK = 32
};

static void encode(const discdata_header *h, uint32_t tab_crc, uint8_t *b) {
    memset(b, 0, DISCDATA_HEADER);
    memcpy(b + H_MAGIC, DISCDATA_MAGIC, 8);
    dd_put32(b + H_VERSION, h->version);
    dd_put32(b + H_HSIZE, DISCDATA_HEADER);
    dd_put32(b + H_NTRACKS, h->ntracks);
    dd_put32(b + H_CHUNK, h->chunk);
    put64(b + H_DATAOFF, h->data_offset);
    put64(b + H_DATABYTES, h->data_bytes);
    put64(b + H_SECTORS, h->total_sectors);
    put64(b + H_CRCOFF, h->crc_offset);
    dd_put32(b + H_NCHUNKS, h->nchunks);
    dd_put32(b + H_TABCRC, tab_crc);
    memcpy(b + H_SHA, h->sha256, 32);
    memcpy(b + H_KIND, h->kind, 8);
    for (uint32_t i = 0; i < h->ntracks; i++) {
        uint8_t *t = b + H_TRACKS + i * H_TRACK;
        const discdata_track *s = &h->tracks[i];
        dd_put32(t, (uint32_t)s->num);
        dd_put32(t + 4, s->fad);
        dd_put32(t + 8, s->nsect);
        dd_put32(t + 12, (uint32_t)s->is_data);
        dd_put32(t + 16, (uint32_t)s->sector_size);
        put64(t + 24, s->first);
    }
    dd_put32(b + H_HCRC, discdata_crc32(0, b, DISCDATA_HEADER));   /* computed with the field at 0 */
}

static FILE *dd_open(const char *path, const char *mode) { return discimg_fopen(path, mode); }

int discdata_is(const char *path) {
    FILE *f = dd_open(path, "rb");
    if (!f) return 0;
    char m[8];
    int ok = fread(m, 1, 8, f) == 8 && !memcmp(m, DISCDATA_MAGIC, 8);
    fclose(f);
    return ok;
}

int discdata_read_header(const char *path, discdata_header *h, uint32_t **crc_out, char *err, size_t cap) {
    if (crc_out) *crc_out = NULL;
    memset(h, 0, sizeof *h);
    FILE *f = dd_open(path, "rb");
    if (!f) { dd_seterr(err, cap, "cannot open %s%s", path, NULL); return -1; }
    uint8_t *b = (uint8_t *)malloc(DISCDATA_HEADER);
    uint32_t *tab = NULL;
    const char *why = NULL;
    if (!b) { fclose(f); return -1; }
    if (fread(b, 1, DISCDATA_HEADER, f) != DISCDATA_HEADER) { why = "it is shorter than its header"; goto bad; }
    if (memcmp(b, DISCDATA_MAGIC, 8)) { why = "it is not a game data file setup wrote"; goto bad; }
    if (get32(b + H_VERSION) != DISCDATA_VERSION) { why = "it has an unknown format version"; goto bad; }
    {
        uint32_t want = get32(b + H_HCRC);
        dd_put32(b + H_HCRC, 0);
        if (discdata_crc32(0, b, DISCDATA_HEADER) != want) { why = "its header is damaged (checksum)"; goto bad; }
    }
    h->version = get32(b + H_VERSION);
    h->ntracks = get32(b + H_NTRACKS);
    h->chunk = get32(b + H_CHUNK);
    h->data_offset = get64(b + H_DATAOFF);
    h->data_bytes = get64(b + H_DATABYTES);
    h->total_sectors = get64(b + H_SECTORS);
    h->crc_offset = get64(b + H_CRCOFF);
    h->nchunks = get32(b + H_NCHUNKS);
    memcpy(h->sha256, b + H_SHA, 32);
    memcpy(h->kind, b + H_KIND, 8);
    h->kind[7] = 0;
    /* the chunk size is fixed (review 4 A-4): every reader indexes the CRC
     * table by sector / DISCDATA_CHUNK, so any other value would index past
     * a table sized for it */
    if (h->ntracks < 1 || h->ntracks > DISCIMG_MAX_TRACKS || h->chunk != DISCDATA_CHUNK ||
        h->data_bytes != h->total_sectors * DISCDATA_SECTOR ||
        h->nchunks != (uint32_t)((h->total_sectors + h->chunk - 1) / h->chunk) || h->crc_offset != DISCDATA_HEADER ||
        h->data_offset < h->crc_offset + (uint64_t)h->nchunks * 4u) {
        why = "its header does not add up";
        goto bad;
    }
    uint64_t next = 0;
    uint32_t last_end = 0;
    for (uint32_t i = 0; i < h->ntracks; i++) {
        const uint8_t *t = b + H_TRACKS + i * H_TRACK;
        discdata_track *o = &h->tracks[i];
        o->num = (int32_t)get32(t);
        o->fad = get32(t + 4);
        o->nsect = get32(t + 8);
        o->is_data = (int32_t)get32(t + 12);
        o->sector_size = (int32_t)get32(t + 16);
        o->first = get64(t + 24);
        /* fad + nsect must not wrap (A-4): the track would then end before it starts */
        if (o->num < 1 || o->num > 99 || o->first != next || o->fad < last_end ||
            (uint64_t)o->fad + o->nsect > UINT32_MAX ||
            (o->sector_size != 2352 && o->sector_size != 2336 && o->sector_size != 2048)) {
            why = "its track table is damaged";
            goto bad;
        }
        next += o->nsect;
        last_end = o->fad + o->nsect;
    }
    if (next != h->total_sectors) { why = "its track table does not match its size"; goto bad; }
    if (dd_fseek64(f, 0, SEEK_END) != 0 || (uint64_t)dd_ftell64(f) != h->data_offset + h->data_bytes) {
        why = "it is incomplete or has the wrong length (an interrupted install?)";
        goto bad;
    }
    tab = (uint32_t *)malloc(sizeof(uint32_t) * (h->nchunks ? h->nchunks : 1));
    if (!tab) goto bad;
    {
        uint8_t *raw = (uint8_t *)malloc((size_t)h->nchunks * 4u + 1);
        if (!raw || dd_fseek64(f, (int64_t)h->crc_offset, SEEK_SET) != 0 ||
            fread(raw, 4, h->nchunks, f) != h->nchunks) {
            free(raw);
            why = "its checksum table cannot be read";
            goto bad;
        }
        if (discdata_crc32(0, raw, (size_t)h->nchunks * 4u) != get32(b + H_TABCRC)) {
            free(raw);
            why = "its checksum table is damaged";
            goto bad;
        }
        for (uint32_t i = 0; i < h->nchunks; i++) tab[i] = get32(raw + 4 * i);
        free(raw);
    }
    fclose(f);
    free(b);
    if (crc_out) *crc_out = tab;
    else free(tab);
    return 0;
bad:
    if (why) dd_seterr(err, cap, "%s is damaged: %s", path, why);
    free(tab);
    free(b);
    fclose(f);
    return -1;
}

/* ---------------------------------------------------------------- writer */

uint64_t discdata_size_for(const discimg *src) {
    uint64_t total = 0;
    for (int i = 0; i < discimg_track_count(src); i++) total += discimg_track_at(src, i)->nsect;
    uint64_t nch = (total + DISCDATA_CHUNK - 1) / DISCDATA_CHUNK;
    uint64_t off = ((uint64_t)DISCDATA_HEADER + nch * 4u + 4095u) & ~(uint64_t)4095u;
    return off + total * DISCDATA_SECTOR;
}

#define RUN 128u   /* sectors per read */

int discdata_write(discimg *src, const char *out_path, discdata_progress cb, void *user, char sha_hex[65],
                   char *err, size_t cap) {
    discdata_header h;
    memset(&h, 0, sizeof h);
    h.version = DISCDATA_VERSION;
    h.chunk = DISCDATA_CHUNK;
    h.ntracks = (uint32_t)discimg_track_count(src);
    if (h.ntracks < 1 || h.ntracks > DISCIMG_MAX_TRACKS) { dd_seterr(err, cap, "the image has no tracks%s%s", NULL, NULL); return -1; }
    snprintf(h.kind, sizeof h.kind, "%s", discimg_kind(src));
    uint64_t total = 0;
    for (uint32_t i = 0; i < h.ntracks; i++) {
        const discimg_track *t = discimg_track_at(src, (int)i);
        discdata_track *o = &h.tracks[i];
        o->num = t->num;
        o->fad = t->fad;
        o->nsect = t->nsect;
        o->is_data = t->is_data;
        o->sector_size = t->sector_size;
        o->first = total;
        total += t->nsect;
    }
    h.total_sectors = total;
    h.data_bytes = total * DISCDATA_SECTOR;
    h.nchunks = (uint32_t)((total + DISCDATA_CHUNK - 1) / DISCDATA_CHUNK);
    h.crc_offset = DISCDATA_HEADER;
    h.data_offset = ((uint64_t)DISCDATA_HEADER + (uint64_t)h.nchunks * 4u + 4095u) & ~(uint64_t)4095u;

    uint32_t *crcs = (uint32_t *)calloc(h.nchunks ? h.nchunks : 1, sizeof(uint32_t));
    uint8_t *buf = (uint8_t *)malloc((size_t)RUN * DISCDATA_SECTOR);
    uint8_t *zero = (uint8_t *)calloc(1, (size_t)h.data_offset);
    FILE *f = dd_open(out_path, "wb");
    int rc = -1;
    if (!crcs || !buf || !zero) goto out;
    if (!f) { dd_seterr(err, cap, "cannot write %s%s", out_path, NULL); goto out; }
    if (fwrite(zero, 1, (size_t)h.data_offset, f) != (size_t)h.data_offset) goto werr;
    {
        discdata_sha sha;
        discdata_sha_init(&sha);
        uint64_t idx = 0;   /* global sector index */
        uint32_t ccrc = 0;  /* the current chunk's CRC so far */
        for (uint32_t ti = 0; ti < h.ntracks; ti++) {
            const discdata_track *t = &h.tracks[ti];
            for (uint32_t s = 0; s < t->nsect;) {
                uint32_t n = t->nsect - s < RUN ? t->nsect - s : RUN;
                if (discimg_read(src, t->fad + s, n, buf, 1) != 0) {
                    char what[64];
                    snprintf(what, sizeof what, "%u", t->fad + s);
                    dd_seterr(err, cap, "the disc image cannot be read at FAD %s%s (damaged or truncated?)", what, NULL);
                    goto out;
                }
                size_t bytes = (size_t)n * DISCDATA_SECTOR;
                if (fwrite(buf, 1, bytes, f) != bytes) goto werr;
                discdata_sha_update(&sha, buf, bytes);
                for (uint32_t k = 0; k < n; k++, idx++) {
                    ccrc = discdata_crc32(ccrc, buf + (size_t)k * DISCDATA_SECTOR, DISCDATA_SECTOR);
                    if ((idx + 1) % DISCDATA_CHUNK == 0 || idx + 1 == total) {
                        crcs[idx / DISCDATA_CHUNK] = ccrc;
                        ccrc = 0;
                    }
                }
                s += n;
                if (cb && cb(user, idx * DISCDATA_SECTOR, h.data_bytes)) { rc = -2; dd_seterr(err, cap, "cancelled%s%s", NULL, NULL); goto out; }
            }
        }
        discdata_sha_final(&sha, h.sha256);
    }
    {
        uint8_t *raw = (uint8_t *)malloc((size_t)h.nchunks * 4u + 1);
        if (!raw) goto out;
        for (uint32_t i = 0; i < h.nchunks; i++) dd_put32(raw + 4 * i, crcs[i]);
        uint8_t hb[DISCDATA_HEADER];
        encode(&h, discdata_crc32(0, raw, (size_t)h.nchunks * 4u), hb);
        int ok = dd_fseek64(f, 0, SEEK_SET) == 0 && fwrite(hb, 1, DISCDATA_HEADER, f) == DISCDATA_HEADER &&
                 fwrite(raw, 4, h.nchunks, f) == h.nchunks;
        free(raw);
        if (!ok) goto werr;
    }
    if (fflush(f) != 0) goto werr;
#ifdef _WIN32
    _commit(_fileno(f));
#else
    fsync(fileno(f));
#endif
    if (fclose(f) != 0) { f = NULL; goto werr; }
    f = NULL;
    if (sha_hex) hex32(h.sha256, sha_hex);
    rc = 0;
    goto out;
werr:
    dd_seterr(err, cap, "cannot write %s (disk full?)%s", out_path, NULL);
out:
    if (f) fclose(f);
    if (rc != 0) remove(out_path);
    free(crcs);
    free(buf);
    free(zero);
    return rc;
}

int discdata_verify(const char *path, discdata_progress cb, void *user, char sha_hex[65], char *err, size_t cap) {
    discdata_header h;
    uint32_t *tab = NULL;
    if (discdata_read_header(path, &h, &tab, err, cap)) return -1;
    FILE *f = dd_open(path, "rb");
    uint8_t *buf = (uint8_t *)malloc((size_t)DISCDATA_CHUNK * DISCDATA_SECTOR * 8);
    int rc = -1;
    if (!f || !buf || dd_fseek64(f, (int64_t)h.data_offset, SEEK_SET) != 0) goto out;
    {
        discdata_sha sha;
        discdata_sha_init(&sha);
        uint64_t left = h.total_sectors, idx = 0;
        while (left) {
            uint64_t n = left < (uint64_t)DISCDATA_CHUNK * 8 ? left : (uint64_t)DISCDATA_CHUNK * 8;
            size_t bytes = (size_t)n * DISCDATA_SECTOR;
            if (fread(buf, 1, bytes, f) != bytes) { dd_seterr(err, cap, "%s cannot be read to the end%s", path, NULL); goto out; }
            discdata_sha_update(&sha, buf, bytes);
            for (uint64_t c = 0; c < n; c += DISCDATA_CHUNK) {
                uint64_t m = n - c < DISCDATA_CHUNK ? n - c : DISCDATA_CHUNK;
                uint32_t want = tab[(idx + c) / DISCDATA_CHUNK];
                if (discdata_crc32(0, buf + (size_t)c * DISCDATA_SECTOR, (size_t)m * DISCDATA_SECTOR) != want) {
                    char where[48];
                    snprintf(where, sizeof where, "%llu", (unsigned long long)(idx + c));
                    dd_seterr(err, cap, "%s is damaged: sectors from %s fail their checksum", path, where);
                    goto out;
                }
            }
            idx += n;
            left -= n;
            if (cb && cb(user, idx * DISCDATA_SECTOR, h.data_bytes)) { rc = -2; goto out; }
        }
        uint8_t got[32];
        discdata_sha_final(&sha, got);
        if (sha_hex) hex32(got, sha_hex);
        if (memcmp(got, h.sha256, 32)) { dd_seterr(err, cap, "%s is damaged: its SHA-256 does not match its header%s", path, NULL); goto out; }
    }
    rc = 0;
out:
    if (f) fclose(f);
    free(buf);
    free(tab);
    return rc;
}
