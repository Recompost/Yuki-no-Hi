/* The pipeline cache file (pvr_vk.c "Pipeline cache and warm-up"): its
 * header and what of an existing file is kept.  No Vulkan here, so the
 * decision is unit tested (runtime/tests/test_pipecache.c); game-agnostic.
 *
 * The file is a header, then the driver's VkPipelineCache data.  It keeps
 * two things of different lifetimes:
 *   - the pipeline KEY LIST (a bit per slot of the renderer's pipeline
 *     tables): its meaning depends only on the key layout (PC_LAYOUT, the
 *     vertex and push-constant sizes, OIT_PIPE), so it is kept whenever that
 *     matches (key_digest), even when the shaders changed: the warm-up thread
 *     then builds every listed pipeline at start, off the emulation thread;
 *   - the driver's cache DATA: kept for the same vendor / device / driver /
 *     pipelineCacheUUID even when the shaders changed.  vkCreatePipelineCache
 *     validates its own header, and the driver looks entries up by its own
 *     hashes of the shaders and state, so unchanged shaders hit and changed
 *     ones are compiled again (by the warm-up).  At most PC_DATA_CAP.
 * Before Yuki no Hi 0.5.3 ("ILBPIPE1", as STILLBLEED 1.1.1 writes) one digest covered the
 * shaders and the key layout, and any shader change dropped the whole file:
 * the first boot after an update compiled its pipelines on the emulation
 * thread (281 / 285 / 105 ms stalls, three audio underruns in the owner's
 * first 0.5.2 session).  Such a file is still read: its digest matching this
 * build's old-style digest means nothing changed; otherwise its keys are kept
 * when its PC_LAYOUT matches (the sizes cannot be checked: a stale key only
 * builds a pipeline nobody uses), and it is rewritten in the new format. */
#ifndef PIPECACHE_H
#define PIPECACHE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PC_MAGIC     "ILBPIPE2"
#define PC_MAGIC_V1  "ILBPIPE1"
#define PC_UUID_SIZE 16             /* VK_UUID_SIZE */
#define PC_KEY_KINDS 11             /* pvr_vk.c PCK_KINDS (checked there) */
#define PC_DATA_CAP  ((uint64_t)256 << 20)
#define PC_FNV_BASIS 0xCBF29CE484222325ull

typedef struct {
    char magic[8];
    uint32_t layout, vendor, device, driver;
    uint8_t uuid[PC_UUID_SIZE];
    uint64_t shader_digest;         /* the SPIR-V */
    uint64_t key_digest;            /* the key layout (PC_LAYOUT, sizes, OIT_PIPE) */
    uint64_t keys[PC_KEY_KINDS][2];
    uint64_t data_size, data_hash;
} pc_header;

/* the "ILBPIPE1" header (Yuki no Hi 0.5.2 and older, STILLBLEED 1.1.1 and older) */
typedef struct {
    char magic[8];
    uint32_t layout, vendor, device, driver;
    uint8_t uuid[PC_UUID_SIZE];
    uint64_t digest;                /* shaders and key layout together */
    uint64_t keys[PC_KEY_KINDS][2];
    uint64_t data_size, data_hash;
} pc_header_v1;

/* what to keep of a file */
typedef struct {
    int keys;               /* the key list is kept */
    int data;               /* the cache data may be given to the driver (still to be read and its hash checked) */
    int shaders_changed;    /* the file is from other shaders (or can not tell: an old file): rewrite it after the warm-up */
    int old_format;         /* an "ILBPIPE1" file */
    const char *why;        /* for the log */
} pc_verdict;

uint64_t pc_fnv64(uint64_t h, const void *p, size_t n);
/* the file's first `n` bytes (n >= sizeof(pc_header) when the file had
 * them) into *out (an old header converted: its digest in shader_digest,
 * key_digest 0); returns the header's size in the file (the data follows),
 * 0 when it is no pipeline cache header; *v1 = 1 for the old format */
size_t pc_header_parse(const void *buf, size_t n, pc_header *out, int *v1);
/* the decision: `file` (from pc_header_parse, v1 as it said) against this
 * build's `want` (pc_ident) and its old-style digest want_v1_digest
 * (shaders and key layout together, as "ILBPIPE1" files have) */
pc_verdict pc_judge(const pc_header *file, int v1, const pc_header *want, uint64_t want_v1_digest, uint64_t data_cap);
/* the number of listed keys */
unsigned pc_count_keys(const uint64_t keys[PC_KEY_KINDS][2]);

#ifdef __cplusplus
}
#endif
#endif
