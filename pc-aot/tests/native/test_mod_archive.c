/* Command driver for tests/test_mod_archive.py; authored archives only. */
#include "mod_archive.h"
#include "mod_deploy.h"
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef TEST_DEPLOY_DIR_ERRORS
#include <dirent.h>
#include <sys/stat.h>

static const char *fault_path;
static unsigned files_seen;
static const char *fault_operation;

static int is_target(DIR *dir, const char *operation) {
    if (!fault_operation || strcmp(fault_operation, operation)) return 0;
    int saved_errno = errno;
    struct stat st, target;
    int match = !stat(fault_path, &target) && !fstat(dirfd(dir), &st) &&
        st.st_dev == target.st_dev && st.st_ino == target.st_ino;
    errno = saved_errno;
    return match;
}

struct dirent *__real_readdir(DIR *dir);
struct dirent *__wrap_readdir(DIR *dir) {
    struct dirent *entry = __real_readdir(dir);
    if (entry && is_target(dir, "read") && strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..") &&
        ++files_seen == 2) {
        errno = EIO;
        return NULL;
    }
    return entry;
}

int __real_closedir(DIR *dir);
int __wrap_closedir(DIR *dir) {
    int fault = is_target(dir, "close");
    int result = __real_closedir(dir);
    if (fault && !result) { errno = EIO; return -1; }
    return result;
}

/* Simulate a different volume or a race at the final named-object check.
 * The input fixtures themselves are never touched. */
int __real_fstatat(int dir, const char *name, struct stat *st, int flags);
int __wrap_fstatat(int dir, const char *name, struct stat *st, int flags) {
    int status = __real_fstatat(dir, name, st, flags);
    if (!status && fault_operation && !strcmp(name, fault_path)) {
        if (!strcmp(fault_operation, "volume")) st->st_dev ^= 1;
        else if (S_ISDIR(st->st_mode) || ++files_seen == 2) {
            if (!strcmp(fault_operation, "replace")) st->st_ino ^= 1;
            if (!strcmp(fault_operation, "change")) st->st_ctim.tv_nsec ^= 1;
        }
    }
    return status;
}

ssize_t __real_read(int fd, void *buf, size_t size);
ssize_t __wrap_read(int fd, void *buf, size_t size) {
    if (fault_operation && !strcmp(fault_operation, "short-slot"))
        return files_seen++ ? 0 : __real_read(fd, buf, 1);
    return __real_read(fd, buf, size);
}
#endif

static void print_preset(const char *relative, void *ctx) {
    (void)ctx;
    puts(relative);
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
#ifdef TEST_DEPLOY_DIR_ERRORS
    fault_operation = getenv("TEST_DEPLOY_DIR_OPERATION");
    fault_path = getenv("TEST_DEPLOY_DIR_PATH");
    if (fault_operation && !fault_path) return 2;
#endif
    if (!strcmp(argv[1], "presets") || !strcmp(argv[1], "read-preset")) {
        int dir = open(argv[2], O_RDONLY | O_DIRECTORY);
        if (dir < 0) return 2;
        int error = 0;
        if (argc == 3) error = skyrim_mod_list_racemenu_presets(dir, print_preset, NULL);
        else {
            int fd = skyrim_mod_open_racemenu_preset(dir, argv[3]);
            if (fd < 0) error = errno;
            else {
                char buf[4096];
                ssize_t n;
                while ((n = read(fd, buf, sizeof buf)) > 0) fwrite(buf, 1, n, stdout);
                if (n < 0) error = errno;
                close(fd);
            }
        }
        close(dir);
        if (error) printf("error %d\n", error);
        return 0;
    }
    if (!strcmp(argv[1], "signature") && argc == 3) {
        uint64_t signature = 0;
        int error = skyrim_tree_signature(argv[2], &signature);
        printf("signature %d %llx\n", error, (unsigned long long)signature);
        return 0;
    }
    const int enb_extract = !strcmp(argv[1], "enb-extract");
    if (enb_extract || !strcmp(argv[1], "list") || !strcmp(argv[1], "extract") || !strcmp(argv[1], "root")) {
        SkyrimZip zip;
        int s = skyrim_zip_open(argv[2], &zip);
        printf("status %s\n", skyrim_zip_error_name(s));
        if (s) return 0;
        printf("skipped %zu\n", zip.skipped);
        const char **paths = malloc((zip.count ? zip.count : 1) * sizeof *paths);
        size_t n = 0;
        for (size_t i = 0; i < zip.count; ++i) if (!zip.entries[i].is_dir) paths[n++] = zip.entries[i].path;
        char prefix[1024]; int installer = 0;
        int found = skyrim_mod_data_root(paths, n, prefix, sizeof prefix, &installer);
        if (!strcmp(argv[1], "root")) printf("root %d [%s] installer %d\n", found, prefix, installer);
        if (!strcmp(argv[1], "list")) for (size_t i = 0; i < n; ++i) printf("file %s\n", paths[i]);
        if (enb_extract) {
            int preset = !found && !installer && skyrim_archive_enb_root(paths, n, prefix, sizeof prefix);
            printf("enb-root %d [%s]\n", preset, prefix);
            if (!preset) {
                free(paths);
                skyrim_zip_close(&zip);
                return 0;
            }
        }
        if (enb_extract || !strcmp(argv[1], "extract")) {
            SkyrimArchiveSelection selection = enb_extract ? SKYRIM_ARCHIVE_ENB_PRESET : SKYRIM_ARCHIVE_GAME_DATA;
            for (size_t i = 0; i < zip.count; ++i) {
                SkyrimZipEntry *e = &zip.entries[i];
                const char *rel = skyrim_archive_selected_path(e->path, prefix, selection);
                if (e->is_dir || !rel) continue;
                int r = skyrim_zip_extract(&zip, i, argv[3], rel);
                printf("extract %s %s\n", rel, skyrim_zip_error_name(r));
            }
        }
        free(paths);
        skyrim_zip_close(&zip);
        return 0;
    }
    if (!strcmp(argv[1], "preset") && argc == 5) {
        printf("preset %d\n", skyrim_mod_stage_racemenu_preset(argv[2], argv[3], argv[4]));
        return 0;
    }
    if (!strcmp(argv[1], "ece-slot") && argc == 5) {
        int profile = open(argv[4], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        unsigned slot = 0;
        int status = profile < 0 ? errno : skyrim_mod_publish_ece_slot(profile, argv[2], argv[3], &slot);
        if (profile >= 0) close(profile);
        printf("ece-slot %d %u\n", status, slot);
        return 0;
    }
    if (!strcmp(argv[1], "ece-copy") && (argc == 4 || argc == 5)) {
        int profile = open(argv[3], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (profile < 0) return 2;
        if (argc == 5) {
            char start;
            puts("ready");
            fflush(stdout);
            if (strcmp(argv[4], "--wait") || read(STDIN_FILENO, &start, 1) != 1 || start != 'x') {
                close(profile);
                return 2;
            }
        }
        unsigned slot = 83;
        int status = skyrim_mod_publish_ece_copy(profile, argv[2], &slot);
        close(profile);
        printf("ece-copy %d %u\n", status, slot);
        return 0;
    }
    if (!strcmp(argv[1], "ece-bundled-name") && argc == 3) {
        const char *name = skyrim_mod_ece_bundled_name((unsigned)strtoul(argv[2], NULL, 10));
        if (name) puts(name);
        return 0;
    }
    if ((!strcmp(argv[1], "ece-list") || !strcmp(argv[1], "ece-bundled-list")) && argc == 3) {
        int root = open(argv[2], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        uint64_t mask = UINT64_MAX;
        int status = !strcmp(argv[1], "ece-list") ? skyrim_mod_list_ece_slots(root, &mask)
                                                  : skyrim_mod_list_ece_bundled(root, &mask);
        if (root >= 0 && close(root)) return 2;
        printf("%d %llu\n", status, (unsigned long long)mask);
        return 0;
    }
    if ((!strcmp(argv[1], "ece-read") || !strcmp(argv[1], "ece-bundled-read")) && argc == 4) {
        int root = open(argv[2], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        unsigned id = (unsigned)strtoul(argv[3], NULL, 10);
        uint8_t dummy = 0, *bytes = &dummy;
        size_t size = 42;
        int status = !strcmp(argv[1], "ece-read") ? skyrim_mod_read_ece_slot(root, id, &bytes, &size)
                                                  : skyrim_mod_read_ece_bundled(root, id, &bytes, &size);
        if (root >= 0 && close(root)) return 2;
        if (status ? (bytes || size) : (!bytes || !size)) return 2;
        printf("%d\n", status);
        if (!status && fwrite(bytes, 1, size, stdout) != size) return 2;
        free(bytes);
        return 0;
    }
    if (!strcmp(argv[1], "matches") && argc == 5) {
        printf("matches %d\n", skyrim_deploy_matches(argv[2], argv[3], argv[4]));
        return 0;
    }
    if (!strcmp(argv[1], "deploy") && argc >= 6) {
        char err[512];
        int r = skyrim_deploy_build(argv[2], (const char *const *)argv + 6, (size_t)(argc - 6), argv[3], argv[4], argv[5], err, sizeof err);
        printf("deploy %d %s matches %d\n", r, err, skyrim_deploy_matches(argv[3], argv[4], argv[5]));
        uint64_t a = 0, b = 0;
        skyrim_tree_signature(argv[2], &a); skyrim_tree_signature(argv[2], &b);
        printf("signature-stable %d\n", a == b && a != 0);
        return 0;
    }
    return 2;
}
