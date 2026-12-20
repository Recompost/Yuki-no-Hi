/* The pipeline cache file's decision (pipecache.h): what of an existing file
 * a build keeps.  The keys survive a shader change (an update) whenever the
 * key layout matches; the driver's data survives it for the same device and
 * driver; another key layout drops everything; old "ILBPIPE1" files are
 * read. */
#include "pipecache.h"

#include <stdio.h>
#include <string.h>

static int g_fail;
#define CHECK(x)                                                         \
    do {                                                                 \
        if (!(x)) {                                                      \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #x); \
            g_fail++;                                                    \
        }                                                                \
    } while (0)

static pc_header make_want(void) {
    pc_header h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, PC_MAGIC, 8);
    h.layout = 2;
    h.vendor = 0x10DE;
    h.device = 0x2684;
    h.driver = 0x12345678;
    for (int i = 0; i < PC_UUID_SIZE; i++) h.uuid[i] = (uint8_t)(i * 7 + 1);
    h.shader_digest = 0x1111111111111111ull;
    h.key_digest = 0x2222222222222222ull;
    return h;
}

/* a file as a build wrote it: its header bytes (v2, or converted to v1) and
 * parsed back as pvr_vk.c's pc_start does */
static size_t roundtrip(const pc_header *wrote, int as_v1, uint64_t v1_digest, pc_header *out, int *v1) {
    unsigned char buf[sizeof(pc_header) + 64];
    memset(buf, 0xEE, sizeof buf);
    size_t n;
    if (as_v1) {
        pc_header_v1 o;
        memset(&o, 0, sizeof o);
        memcpy(o.magic, PC_MAGIC_V1, 8);
        o.layout = wrote->layout;
        o.vendor = wrote->vendor;
        o.device = wrote->device;
        o.driver = wrote->driver;
        memcpy(o.uuid, wrote->uuid, PC_UUID_SIZE);
        o.digest = v1_digest;
        memcpy(o.keys, wrote->keys, sizeof o.keys);
        o.data_size = wrote->data_size;
        o.data_hash = wrote->data_hash;
        memcpy(buf, &o, sizeof o);
        n = sizeof o + 64;   /* data follows */
    } else {
        memcpy(buf, wrote, sizeof *wrote);
        n = sizeof *wrote + 64;
    }
    return pc_header_parse(buf, n, out, v1);
}

int main(void) {
    const pc_header want = make_want();
    const uint64_t want_v1 = 0x3333333333333333ull;
    pc_header f, got;
    int v1;
    pc_verdict v;

    /* keys: 5 listed */
    pc_header base = want;
    base.keys[0][0] = 0x7;          /* 3 main pipelines */
    base.keys[3][1] = 1ull << 63;   /* a misc one */
    base.keys[10][0] = 1;
    base.data_size = 4096;
    base.data_hash = 0xABCD;
    CHECK(pc_count_keys(base.keys) == 5);

    /* the same build: everything */
    CHECK(roundtrip(&base, 0, 0, &got, &v1) == sizeof(pc_header) && !v1);
    CHECK(memcmp(&got, &base, sizeof got) == 0);
    v = pc_judge(&got, v1, &want, want_v1, PC_DATA_CAP);
    CHECK(v.keys && v.data && !v.shaders_changed && !v.old_format);
    CHECK(strcmp(v.why, "cache data and keys") == 0);

    /* other shaders, the same key layout (an update): the key list is kept,
     * and the cache data too (the driver keys its entries by its own hashes) */
    f = base;
    f.shader_digest ^= 0x55;
    roundtrip(&f, 0, 0, &got, &v1);
    v = pc_judge(&got, v1, &want, want_v1, PC_DATA_CAP);
    CHECK(v.keys && v.data && v.shaders_changed);
    CHECK(pc_count_keys(got.keys) == 5);
    CHECK(strstr(v.why, "shaders changed") != NULL);

    /* other shaders on another driver: the keys alone */
    f.driver++;
    roundtrip(&f, 0, 0, &got, &v1);
    v = pc_judge(&got, v1, &want, want_v1, PC_DATA_CAP);
    CHECK(v.keys && !v.data && v.shaders_changed);
    CHECK(strstr(v.why, "another device or driver") != NULL);

    /* another device, other uuid: the keys alone */
    f = base;
    f.device++;
    roundtrip(&f, 0, 0, &got, &v1);
    v = pc_judge(&got, v1, &want, want_v1, PC_DATA_CAP);
    CHECK(v.keys && !v.data && !v.shaders_changed);
    f = base;
    f.uuid[3] ^= 1;
    roundtrip(&f, 0, 0, &got, &v1);
    v = pc_judge(&got, v1, &want, want_v1, PC_DATA_CAP);
    CHECK(v.keys && !v.data);

    /* another key layout (sizes, OIT_PIPE): everything dropped, shaders or not */
    f = base;
    f.key_digest ^= 1;
    roundtrip(&f, 0, 0, &got, &v1);
    v = pc_judge(&got, v1, &want, want_v1, PC_DATA_CAP);
    CHECK(!v.keys && !v.data);
    CHECK(strcmp(v.why, "another key layout: ignored") == 0);
    f.shader_digest ^= 1;
    roundtrip(&f, 0, 0, &got, &v1);
    v = pc_judge(&got, v1, &want, want_v1, PC_DATA_CAP);
    CHECK(!v.keys && !v.data);
    /* another PC_LAYOUT (the meaning of a key) */
    f = base;
    f.layout = 3;
    roundtrip(&f, 0, 0, &got, &v1);
    v = pc_judge(&got, v1, &want, want_v1, PC_DATA_CAP);
    CHECK(!v.keys && !v.data);

    /* the data over the cap: the keys alone */
    f = base;
    f.data_size = PC_DATA_CAP;
    roundtrip(&f, 0, 0, &got, &v1);
    v = pc_judge(&got, v1, &want, want_v1, PC_DATA_CAP);
    CHECK(v.keys && !v.data && strstr(v.why, "cap") != NULL);
    /* no data at all */
    f = base;
    f.data_size = 0;
    roundtrip(&f, 0, 0, &got, &v1);
    v = pc_judge(&got, v1, &want, want_v1, PC_DATA_CAP);
    CHECK(v.keys && !v.data);

    /* the old format ("ILBPIPE1", Yuki no Hi 0.5.2): the same digest = nothing
     * changed; another one = the keys and data kept (PC_LAYOUT the same),
     * rewritten; another PC_LAYOUT = dropped */
    CHECK(roundtrip(&base, 1, want_v1, &got, &v1) == sizeof(pc_header_v1) && v1);
    CHECK(pc_count_keys(got.keys) == 5 && got.data_size == 4096 && got.data_hash == 0xABCD);
    v = pc_judge(&got, v1, &want, want_v1, PC_DATA_CAP);
    CHECK(v.keys && v.data && !v.shaders_changed && v.old_format);
    roundtrip(&base, 1, want_v1 ^ 9, &got, &v1);
    v = pc_judge(&got, v1, &want, want_v1, PC_DATA_CAP);
    CHECK(v.keys && v.data && v.shaders_changed && v.old_format);
    f = base;
    f.layout = 1;
    roundtrip(&f, 1, want_v1, &got, &v1);
    v = pc_judge(&got, v1, &want, want_v1, PC_DATA_CAP);
    CHECK(!v.keys && !v.data);

    /* not a cache, or cut short */
    {
        unsigned char junk[sizeof(pc_header)];
        memset(junk, 'x', sizeof junk);
        CHECK(pc_header_parse(junk, sizeof junk, &got, &v1) == 0);
        memcpy(junk, PC_MAGIC, 8);
        CHECK(pc_header_parse(junk, sizeof(pc_header) - 1, &got, &v1) == 0);
        memcpy(junk, PC_MAGIC_V1, 8);
        CHECK(pc_header_parse(junk, sizeof(pc_header_v1) - 1, &got, &v1) == 0);
        CHECK(pc_header_parse(junk, 0, &got, &v1) == 0);
    }
    /* the digest fields sit where tools/pipecache_check.py patches them */
    CHECK(offsetof(pc_header, shader_digest) == 40 && offsetof(pc_header, key_digest) == 48);
    CHECK(offsetof(pc_header_v1, digest) == 40);

    if (g_fail) {
        fprintf(stderr, "test_pipecache: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("test_pipecache: all passed\n");
    return 0;
}
