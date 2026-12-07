/* Command driver for tests/test_mod_optimize.py; authored files only. */
#include "mod_analyze.h"
#include "mod_archive.h"
#include "mod_file_generation.h"
#include "mod_optimize.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef TEST_TEXTURE_READS
static size_t payload_read, header_read;
static int count_reads, fail_payload, alter_during_header;
ssize_t __real_read(int, void *, size_t);
ssize_t __real_pread(int, void *, size_t, off_t);
ssize_t __wrap_read(int fd, void *buffer, size_t length) {
    if (count_reads && fail_payload) { errno = EIO; return -1; }
    ssize_t n = __real_read(fd, buffer, length);
    if (count_reads && n > 0) payload_read += (size_t)n;
    return n;
}
ssize_t __wrap_pread(int fd, void *buffer, size_t length, off_t offset) {
    ssize_t n = __real_pread(fd, buffer, length, offset);
    if (count_reads && n > 0) header_read += (size_t)n;
    if (count_reads && alter_during_header) {
        alter_during_header = 0;
        assert(!fchmod(fd, 0400));
    }
    return n;
}
#ifdef __GLIBC__
/* GCC can emit fortified variants under ASan. Keep the bounds check and
 * count the same calls as an unfortified build. */
ssize_t __real___read_chk(int, void *, size_t, size_t);
ssize_t __real___pread_chk(int, void *, size_t, off_t, size_t);
ssize_t __wrap___read_chk(int fd, void *buffer, size_t length, size_t capacity) {
    return length > capacity ? __real___read_chk(fd, buffer, length, capacity) : __wrap_read(fd, buffer, length);
}
ssize_t __wrap___pread_chk(int fd, void *buffer, size_t length, off_t offset, size_t capacity) {
    return length > capacity ? __real___pread_chk(fd, buffer, length, offset, capacity) : __wrap_pread(fd, buffer, length, offset);
}
#endif
#endif

static unsigned observed;
static void record_extraction(const char *relative, int fd, void *context) {
    struct stat st;
    assert(!strcmp(relative, "input.dds") && !fstat(fd, &st));
    *(SkyrimFileGeneration *)context = skyrim_file_generation(&st);
    ++observed;
}

static unsigned char *slurp(const char *path, size_t *length) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    unsigned char *bytes = malloc((size_t)size + 1);
    if (bytes && fread(bytes, 1, (size_t)size, file) != (size_t)size) {
        free(bytes);
        bytes = NULL;
    }
    fclose(file);
    *length = (size_t)size;
    return bytes;
}
int main(int argc, char **argv) {
    if (argc < 3) return 2;
    if (!strcmp(argv[1], "stage-zip") && argc == 7) {
        SkyrimZip zip;
        SkyrimFileGeneration verified;
        assert(!skyrim_zip_open(argv[2], &zip) && zip.count == 1);
        int error = skyrim_zip_extract_observed(&zip, 0, argv[3], "input.dds", record_extraction, &verified);
        skyrim_zip_close(&zip);
        if (error) { printf("archive error %d observed %u\n", error, observed); return 0; }
        assert(observed == 1);
        char path[4096];
        assert((size_t)snprintf(path, sizeof path, "%s/input.dds", argv[3]) < sizeof path);
        if (!strcmp(argv[4], "changed")) assert(!chmod(path, 0400));
#ifdef TEST_TEXTURE_READS
        count_reads = 1;
        fail_payload = atoi(argv[6]);
        alter_during_header = !strcmp(argv[4], "during");
#endif
        int result = skyrim_texture_optimize_staged(path, (unsigned)atoi(argv[5]),
                    strcmp(argv[4], "unverified") ? &verified : NULL);
        printf("action %d\n", result);
#ifdef TEST_TEXTURE_READS
        printf("payload %zu header %zu\n", payload_read, header_read);
#endif
        return 0;
    }
    if (!strcmp(argv[1], "convert") && argc == 5) {
        size_t n, on = 0; int action;
        unsigned char *b = slurp(argv[2], &n);
        if (!b) return 2;
        unsigned char *o = skyrim_texture_convert(b, n, (unsigned)atoi(argv[4]), &on, &action);
        printf("action %d\n", action);
        if (o) {
            FILE *f = fopen(argv[3], "wb"); fwrite(o, 1, on, f); fclose(f);
            SkyrimDDSInfo info; skyrim_dds_info(o, on, &info);
            size_t chain = 0;
            for (unsigned i = 0; i < info.mips; ++i) {
                unsigned w = info.width >> i, h = info.height >> i;
                chain += skyrim_dds_level_bytes(info.format, w ? w : 1, h ? h : 1);
            }
            printf("out %ux%u mips %u format %u dx10 %u exact %d\n", info.width, info.height, info.mips, info.format, info.dx10, 128 + chain == on);
            free(o);
        }
        free(b);
        return 0;
    }
    if (!strcmp(argv[1], "file") && argc == 4) {
        printf("action %d\n", skyrim_texture_optimize(argv[2], (unsigned)atoi(argv[3])));
        return 0;
    }
    if (!strcmp(argv[1], "bsa") && argc == 4) {
        unsigned files = 0;
        int r = skyrim_bsa_extract_se(argv[2], argv[3], &files);
        printf("bsa %d files %u\n", r, files);
        return 0;
    }
    if (argc == 4 && (!strcmp(argv[1], "option-file") || !strcmp(argv[1], "option-dir"))) {
        SkyrimModReport r = {0};
        if (!strcmp(argv[1], "option-file")) skyrim_mod_analyze_add_file(argv[2], argv[3], &r);
        else skyrim_mod_analyze_add_dir(argv[2], argv[3], &r);
        printf("plugins %u dlls %u\nhkx64 %u\n", r.plugins, r.skse_dlls, r.hkx_64bit);
        return 0;
    }
    if (!strcmp(argv[1], "analyze")) {
        SkyrimModReport r;
        skyrim_mod_analyze(argv[2], &r);
        printf("plugins %u se %u esl %u bsas %u se_bsas %u textures %u dx10 %u bc7 %u 4k %u nomips %u max %u meshes %u se_meshes %u scripts %u skse %u mcm %u dlls %u bytes %llu\nincomplete %u\n",
               r.plugins, r.se_plugins, r.esl, r.bsas, r.se_bsas, r.textures, r.dx10_textures, r.bc7_textures, r.textures_4k,
               r.textures_no_mips, r.max_texture, r.meshes, r.se_meshes, r.scripts, r.skse_scripts, r.mcm_scripts, r.skse_dlls,
               (unsigned long long)r.texture_bytes, r.incomplete);
        printf("hkx64 %u\n", r.hkx_64bit);
        return 0;
    }
    if (!strcmp(argv[1], "save")) {
        char *names; unsigned count;
        int r = skyrim_save_plugins(argv[2], &names, &count);
        printf("save %d count %u\n", r, count);
        for (unsigned i = 0, o = 0; i < count; ++i) { printf("plugin %s\n", names + o); o += (unsigned)strlen(names + o) + 1; }
        free(names);
        return 0;
    }
    return 2;
}
