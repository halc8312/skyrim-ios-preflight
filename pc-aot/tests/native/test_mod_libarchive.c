/* Command driver for tests/test_mod_libarchive.py; authored archives only. */
#include "mod_archive.h"
#include "mod_deploy.h"
#include "mod_libarchive.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
static void observe_output(const char *relative, int fd, void *context) {
    struct stat st;
    assert(!fstat(fd, &st) && S_ISREG(st.st_mode));
    printf("verified %s %llu\n", relative, (unsigned long long)st.st_size);
    ++*(size_t *)context;
}
int main(int argc, char **argv) {
    if (argc < 3) return 2;
    SkyrimArchiveList list;
    int s = skyrim_archive_list(argv[2], &list);
    printf("status %s count %zu\n", skyrim_zip_error_name(s), s ? 0 : list.count);
    if (s) return 0;
    char prefix[1024]; int installer = 0;
    int found = skyrim_mod_data_root((const char *const *)list.paths, list.count, prefix, sizeof prefix, &installer);
    printf("root %d [%s] installer %d\n", found, prefix, installer);
    SkyrimArchiveSelection selection = SKYRIM_ARCHIVE_GAME_DATA;
    if (!strcmp(argv[1], "enb-extract")) {
        const int preset = !found && !installer &&
            skyrim_archive_enb_root((const char *const *)list.paths, list.count, prefix, sizeof prefix);
        printf("enb-root %d [%s]\n", preset, prefix);
        if (!preset) {
            skyrim_archive_list_free(&list);
            return 0;
        }
        selection = SKYRIM_ARCHIVE_ENB_PRESET;
    }
    skyrim_archive_list_free(&list);
    if ((!strcmp(argv[1], "extract") || selection == SKYRIM_ARCHIVE_ENB_PRESET) && argc == 4) {
        size_t files; uint64_t bytes;
        size_t observed = 0;
        int r = selection == SKYRIM_ARCHIVE_GAME_DATA ?
            skyrim_archive_extract_observed(argv[2], prefix, selection, argv[3], &files, &bytes, observe_output, &observed) :
            skyrim_archive_extract(argv[2], prefix, selection, argv[3], &files, &bytes);
        if (!r && selection == SKYRIM_ARCHIVE_GAME_DATA) assert(observed == files);
        printf("extract %s files %zu bytes %llu\n", skyrim_zip_error_name(r), files, (unsigned long long)bytes);
    }
    return 0;
}
