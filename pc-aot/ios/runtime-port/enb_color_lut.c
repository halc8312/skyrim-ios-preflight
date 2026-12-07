/* SPDX-License-Identifier: GPL-3.0-only */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "enb_color_lut.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* The app uses Skydream's existing byte decoder. The standalone fixtures have
 * no game runtime; use the same stb API from the pinned MOD codec checkout. */
#ifdef SKYRIM_IOS_TOUCH_MENU_FIXTURE
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_GIF
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_MAX_DIMENSIONS 4096
#include <stb_image.h>
static uint8_t *decode(const void *file, size_t bytes, int *w, int *h) {
    return stbi_load_from_memory(file, (int)bytes, w, h, NULL, 4);
}
#else
#include "d3dx_image.h"
#define decode native_d3dx_decode_rgba
#endif

static int open_lut(const char *root, const char *relative) {
    if (!root || !relative || !*relative || strlen(relative) >= 1024 || strchr(relative, '\\') || strchr(relative, ':'))
        return -1;
    const char *ext = strrchr(relative, '.');
    if (!ext || strcasecmp(ext, ".png")) return -1;
    int fd = open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    for (const char *p = relative; fd >= 0;) {
        const char *slash = strchr(p, '/');
        size_t n = slash ? (size_t)(slash - p) : strlen(p);
        if (!n || n > 255 || (n == 1 && *p == '.') || (n == 2 && !memcmp(p, "..", 2))) {
            close(fd);
            return -1;
        }
        char name[256];
        memcpy(name, p, n);
        name[n] = 0;
        int next = openat(fd, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK | (slash ? O_DIRECTORY : 0));
        close(fd);
        fd = next;
        if (!slash) break;
        p = slash + 1;
    }
    return fd;
}

static unsigned be32(const uint8_t *b) {
    return (unsigned)b[0] << 24 | (unsigned)b[1] << 16 | (unsigned)b[2] << 8 | b[3];
}

bool skyrim_enb_read_lut(const char *root, const char *relative, unsigned *edge, uint8_t **pixels) {
    if (pixels) *pixels = NULL;
    if (!edge) return false;
    *edge = 0;
    int fd = open_lut(root, relative);
    if (fd < 0) return false;
    uint8_t header[33];
    struct stat st;
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size >= (off_t)sizeof header &&
        st.st_size <= (2 << 20) && pread(fd, header, sizeof header, 0) == (ssize_t)sizeof header &&
        !memcmp(header, "\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR", 16);
    unsigned n = ok ? be32(header + 20) : 0;
    ok = ok && n >= 2 && n <= 64 && be32(header + 16) == n*n && header[24] == 8 &&
         (header[25] == 2 || header[25] == 6);
    if (ok && pixels) {
        uint8_t *file = malloc((size_t)st.st_size);
        size_t read_bytes = 0;
        while (file && read_bytes < (size_t)st.st_size) {
            ssize_t got = read(fd, file + read_bytes, (size_t)st.st_size - read_bytes);
            if (got <= 0) break;
            read_bytes += (size_t)got;
        }
        int w = 0, h = 0;
        uint8_t *rgba = read_bytes == (size_t)st.st_size && !memcmp(file, header, sizeof header)
                        ? decode(file, read_bytes, &w, &h) : NULL;
        free(file);
        ok = rgba && w == (int)(n*n) && h == (int)n;
        if (ok) *pixels = rgba;
        else free(rgba);
    }
    close(fd);
    if (ok) *edge = n;
    return ok;
}
