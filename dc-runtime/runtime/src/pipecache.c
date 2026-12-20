/* The pipeline cache file's header and what of it is kept (pipecache.h). */
#include "pipecache.h"

#include <string.h>

uint64_t pc_fnv64(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}

size_t pc_header_parse(const void *buf, size_t n, pc_header *out, int *v1) {
    memset(out, 0, sizeof *out);
    *v1 = 0;
    if (n >= sizeof(pc_header) && !memcmp(buf, PC_MAGIC, 8)) {
        memcpy(out, buf, sizeof *out);
        return sizeof *out;
    }
    if (n >= sizeof(pc_header_v1) && !memcmp(buf, PC_MAGIC_V1, 8)) {
        pc_header_v1 o;
        memcpy(&o, buf, sizeof o);
        memcpy(out->magic, o.magic, 8);
        out->layout = o.layout;
        out->vendor = o.vendor;
        out->device = o.device;
        out->driver = o.driver;
        memcpy(out->uuid, o.uuid, PC_UUID_SIZE);
        out->shader_digest = o.digest;
        memcpy(out->keys, o.keys, sizeof out->keys);
        out->data_size = o.data_size;
        out->data_hash = o.data_hash;
        *v1 = 1;
        return sizeof o;
    }
    return 0;
}

pc_verdict pc_judge(const pc_header *file, int v1, const pc_header *want, uint64_t want_v1_digest, uint64_t data_cap) {
    pc_verdict v = {0, 0, 0, v1, "another key layout: ignored"};
    if (file->layout != want->layout) return v;
    if (v1) {
        /* one digest of both: equal = nothing changed; else the shaders or
         * the sizes changed, and PC_LAYOUT (the keys' meaning) is the same */
        v.shaders_changed = file->shader_digest != want_v1_digest;
    } else {
        if (file->key_digest != want->key_digest) return v;
        v.shaders_changed = file->shader_digest != want->shader_digest;
    }
    v.keys = 1;
    v.data = file->vendor == want->vendor && file->device == want->device && file->driver == want->driver &&
             !memcmp(file->uuid, want->uuid, PC_UUID_SIZE) && file->data_size && file->data_size < data_cap;
    if (v.data)
        v.why = v.shaders_changed ? (v1 ? "keys and cache data kept (an older file: the driver rebuilds what changed)"
                                        : "keys and cache data kept (shaders changed: the driver rebuilds only the changed ones)")
                                  : "cache data and keys";
    else if (file->vendor != want->vendor || file->device != want->device || file->driver != want->driver ||
             memcmp(file->uuid, want->uuid, PC_UUID_SIZE))
        v.why = v.shaders_changed ? "keys only (another device or driver; shaders changed)" : "keys only (another device or driver)";
    else if (file->data_size >= data_cap)
        v.why = "keys only (the cache data was over the size cap: dropped)";
    else
        v.why = v.shaders_changed ? "keys only (shaders changed)" : "keys only";
    return v;
}

unsigned pc_count_keys(const uint64_t keys[PC_KEY_KINDS][2]) {
    unsigned n = 0;
    for (int k = 0; k < PC_KEY_KINDS; k++)
        for (int i = 0; i < 128; i++) n += (unsigned)((keys[k][i >> 6] >> (i & 63)) & 1);
    return n;
}
