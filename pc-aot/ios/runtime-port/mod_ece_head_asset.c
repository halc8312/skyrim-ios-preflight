/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_head_asset.h"
#include "mod_fuz_host.h"
#include "rt.h"
#include <errno.h>
#include <strings.h>
#include <string.h>

enum { MODEL_PATH = 260, CHUNK = 16384, STREAM_BYTES = 64,
       STREAM_CTOR = 0xB08630, STREAM_DTOR = 0xB08970, STREAM_READ = 0xB083E0,
       STREAM_VTABLE = 0x111EAF8 };

static int model_name(const char *path, char out[MODEL_PATH]) {
    if (!path) return EINVAL;
    const size_t n = strnlen(path, MODEL_PATH);
    if (n == MODEL_PATH) return ENAMETOOLONG;
    if (n < 5 || strcasecmp(path+n-4, ".nif")) return EINVAL;
    size_t off = 0;
    if (strncasecmp(path, "meshes", 6) || (path[6] != '/' && path[6] != '\\')) {
        memcpy(out, "meshes\\", 7);
        off = 7;
    }
    if (n+off >= MODEL_PATH) return ENAMETOOLONG;
    size_t start = 0;
    for (size_t i = 0; i <= n; ++i) {
        unsigned char ch = (unsigned char)path[i];
        if (!ch || ch == '/' || ch == '\\') {
            size_t len = i-start;
            if (!len || (len == 1 && path[start] == '.') ||
                (len == 2 && !memcmp(path+start, "..", 2))) return EINVAL;
            start = i+1;
            out[off+i] = ch ? '\\' : 0;
        } else {
            if (ch < 32 || ch == 127 || ch == ':') return EINVAL;
            out[off+i] = (char)ch;
        }
    }
    return 0;
}

static uint32_t invoke(const CPU *frame, uint32_t method, uint32_t object,
                       int count, const uint32_t *args) {
    CPU copy = *frame;
    copy.r[1] = object;
    return rt_invoke(&copy, method, count, args);
}

static int read_stream(const CPU *frame, uint32_t object, uint32_t scratch,
                       size_t limit, uint8_t **bytes, size_t *length) {
    uint32_t stream = M32(object+4);
    if (!M32(object+12)) return EIO;
    if (!stream) return M8(object+8) ? EIO : ENOENT;
    if (!M8(object+8) || stream < 0x10000 || stream > GUEST_VA_END-12) return EIO;
    /* BSResource::StreamBase stores the uncompressed length at +4 for
     * both loose and archive streams in 1.9.32. */
    size_t size = M32(stream+4);
    if (!size) return EIO;
    if (size > limit) return EFBIG;
    uint8_t *result = malloc(size);
    if (!result) return ENOMEM;
    for (size_t off = 0; off < size;) {
        uint32_t count = size-off > CHUNK ? CHUNK : (uint32_t)(size-off);
        const uint32_t args[] = {scratch,count};
        uint32_t n = invoke(frame, STREAM_READ, object+4, 2, args);
        if (!M8(object+8) || !n || n > count) {
            free(result);
            return EIO;
        }
        memcpy(result+off, MEM+scratch, n);
        off += n;
    }
    *bytes = result;
    *length = size;
    return 0;
}

int skyrim_ece_read_head_asset(CPU *cpu, const char *model_path, size_t limit,
                               uint8_t **bytes, size_t *length) {
    if (!bytes || !length) return EINVAL;
    *bytes = NULL;
    *length = 0;
    char path[MODEL_PATH];
    int error = model_name(model_path, path);
    if (error) return error;
    if (!cpu || !MEM || rt_current_cpu() != cpu) return EPERM;
    static _Thread_local int active;
    if (active) return EBUSY;
    uint32_t lo, hi;
    if (!skyrim_fuz_app_stack(cpu->fs_base, &lo, &hi) ||
        cpu->r[4] > hi || cpu->r[4] < lo ||
        cpu->r[4]-lo < CHUNK+MODEL_PATH+STREAM_BYTES+128+SKYRIM_FUZ_NESTED_BYTES) return ERANGE;
    CPU frame = *cpu;
    uint32_t name = (frame.r[4]-MODEL_PATH-32) & ~15u;
    uint32_t object = name-STREAM_BYTES;
    uint32_t scratch = object-CHUNK;
    frame.r[4] = scratch;
    active = 1;
    memcpy(MEM+name, path, strlen(path)+1);
    memset(MEM+object, 0, STREAM_BYTES);
    uint32_t args[] = {name,0};
    if (invoke(&frame, STREAM_CTOR, object, 2, args) == object && M32(object) == STREAM_VTABLE) {
        error = read_stream(&frame, object, scratch, limit, bytes, length);
        uint32_t no_free = 0;
        invoke(&frame, STREAM_DTOR, object, 1, &no_free);
    } else {
        error = EIO;
    }
    active = 0;
    return error;
}
