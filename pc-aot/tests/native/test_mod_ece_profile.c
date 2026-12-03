/* SPDX-License-Identifier: GPL-3.0-only */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "mod_ece_profile.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned digest_calls;
static const char *python;

/* The synthetic profile cases inject successful digest observations. */
static bool replay_digest(int fd, size_t length, uint8_t result[32]) {
    assert(length >= 32);
    ++digest_calls;
    return read(fd, result, 32) == 32;
}

static bool hash_file(int fd, size_t length, uint8_t result[32]) {
    ++digest_calls;
    int channel[2];
    assert(pipe(channel) == 0);
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        close(channel[0]);
        assert(dup2(fd, STDIN_FILENO) == STDIN_FILENO);
        assert(dup2(channel[1], STDOUT_FILENO) == STDOUT_FILENO);
        close(channel[1]);
        char bound[32];
        snprintf(bound, sizeof bound, "%zu", length);
        execl(python, python, "-c",
              "import hashlib, sys; n = int(sys.argv[1]); data = sys.stdin.buffer.read(n + 1); "
              "assert len(data) == n; sys.stdout.buffer.write(hashlib.sha256(data).digest())",
              bound, (char *)NULL);
        _exit(2);
    }
    close(channel[1]);
    FILE *reader = fdopen(channel[0], "rb");
    assert(reader);
    bool success = fread(result, 1, 32, reader) == 32 && fgetc(reader) == EOF && !ferror(reader);
    fclose(reader);
    int status;
    return waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0 && success;
}

static const void *preview_input[2];
static size_t preview_length[2];
static unsigned preview_calls;
static bool refuse_second;

static bool digest_preview(const void *bytes, size_t length, uint8_t result[32]) {
    assert(preview_calls < 2 && length >= 32);
    preview_input[preview_calls] = bytes;
    preview_length[preview_calls++] = length;
    if (refuse_second && preview_calls == 2) return false;
    if (!python) {
        memcpy(result, bytes, 32);
        return true;
    }
    FILE *temp = tmpfile();
    assert(temp && fwrite(bytes, 1, length, temp) == length && !fflush(temp));
    rewind(temp);
    bool ok = hash_file(fileno(temp), length, result);
    assert(!fclose(temp));
    return ok;
}

static int check_preview(int data) {
    uint8_t sentinel = 0;
    SkyrimEcePreviewAssets assets = {.ini = &sentinel, .tri = &sentinel, .ini_size = 10, .tri_size = 20};
    SkyrimEceProfileStatus status = skyrim_ece_profile_preview_assets(data, digest_preview, &assets);
    if (status == SKYRIM_ECE_PROFILE_MATCH) {
        assert(preview_calls == 2 && assets.ini == preview_input[0] && assets.tri == preview_input[1]);
        assert(assets.ini_size == preview_length[0] && assets.tri_size == preview_length[1]);
    } else {
        assert(!assets.ini && !assets.tri && !assets.ini_size && !assets.tri_size);
    }
    printf("%u %u %zu %zu\n", (unsigned)status, preview_calls, assets.ini_size, assets.tri_size);
    free(assets.ini);
    free(assets.tri);
    return 0;
}

int main(int argc, char **argv) {
    assert(argc == 3 || argc == 4);
    const bool preview = !strncmp(argv[2], "preview-", 8);
    const char *mode = preview ? argv[2] + 8 : argv[2];
    const bool real = !strcmp(mode, "sha256");
    refuse_second = preview && !strcmp(mode, "refuse-second");
    assert((real && argc == 4) || (!real && argc == 3 && (!strcmp(mode, "replay") || refuse_second)));
    if (real) python = argv[3];

    int data = open(argv[1], O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    assert(data >= 0);
    if (preview) {
        int result = check_preview(data);
        close(data);
        return result;
    }
    SkyrimEceProfileStatus status = skyrim_ece_profile_check_female_nord(data, real ? hash_file : replay_digest);
    close(data);
    printf("%u %u\n", (unsigned)status, digest_calls);
    return 0;
}
