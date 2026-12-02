/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_trial.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* Substitute only the marker unit's syscalls. Name and inode checks
 * always run against files in a fresh private test directory. */
static int flush_at, flush_errno, close_at;
int trial_test_fsync(int fd) {
    if (flush_at && !--flush_at) { errno = flush_errno; return -1; }
    return fsync(fd);
}
int trial_test_close(int fd) {
    int rc = close(fd);
    if (close_at && !--close_at) { errno = EIO; return -1; }
    return rc;
}

static const char marker[] = ".ece-edit-pending";

static void blocked(int dir) {
    assert(!skyrim_ece_trial_clear(dir) && skyrim_ece_trial_begin(dir) < 0);
}

static void errors(int dir) {
    flush_at = 1; flush_errno = EINTR;
    int fd = skyrim_ece_trial_begin(dir);
    assert(fd >= 0 && !flush_at);
    blocked(dir);
    flush_at = 1;
    assert(skyrim_ece_trial_finish(dir, fd) && !flush_at && skyrim_ece_trial_clear(dir));

    /* Either failed begin flush keeps the marker. On a failed final
     * directory flush or delayed close, the old marker may be gone.
     * Verify a new one blocks future use and the original fd is closed. */
    flush_errno = EIO;
    for (int when = 1; when <= 2; ++when) {
        flush_at = when;
        assert(skyrim_ece_trial_begin(dir) == -1 && !flush_at);
        blocked(dir);
        assert(!unlink(marker));
    }
    for (int when = 1; when <= 2; ++when) {
        fd = skyrim_ece_trial_begin(dir);
        assert(fd >= 0);
        flush_at = when == 1; close_at = when == 2;
        assert(!skyrim_ece_trial_finish(dir, fd) && !flush_at && !close_at);
        assert(fcntl(fd, F_GETFD) == -1 && errno == EBADF);
        blocked(dir);
        assert(!unlink(marker));
    }
}

static void substitutions(int dir) {
    int fd = skyrim_ece_trial_begin(dir);
    assert(fd >= 0 && !link(marker, "hardlink"));
    assert(!skyrim_ece_trial_finish(dir, fd));
    blocked(dir);
    assert(!unlink("hardlink") && !unlink(marker));

    fd = skyrim_ece_trial_begin(dir);
    assert(fd >= 0 && !rename(marker, "moved"));
    assert(!skyrim_ece_trial_finish(dir, fd));
    blocked(dir);
    assert(!unlink("moved") && !unlink(marker));

    fd = skyrim_ece_trial_begin(dir);
    assert(fd >= 0 && !rename(marker, "original") && !symlink("original", marker));
    assert(!skyrim_ece_trial_finish(dir, fd));
    struct stat st;
    assert(!lstat(marker, &st) && S_ISLNK(st.st_mode));
    blocked(dir);
    assert(!unlink("original"));
    blocked(dir); /* A dangling symlink is not a clear marker. */
    assert(!unlink(marker));
}

int main(void) {
    assert(!skyrim_ece_trial_clear(-1) && skyrim_ece_trial_begin(-1) == -1);
    int dir = open(".", O_DIRECTORY | O_RDONLY);
    assert(dir >= 0 && skyrim_ece_trial_clear(dir) && !skyrim_ece_trial_finish(dir, -1));
    errors(dir);
    substitutions(dir);

    pid_t child = fork();
    assert(child >= 0);
    if (!child) _exit(skyrim_ece_trial_begin(dir) >= 0 ? 0 : 1);
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
    blocked(dir); /* Interrupted process without finish. */
    assert(!close(dir) && !skyrim_ece_trial_clear(dir));
    return 0;
}
