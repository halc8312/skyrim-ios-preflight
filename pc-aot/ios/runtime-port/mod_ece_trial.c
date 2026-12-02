/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_trial.h"
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

static const char name[]=".ece-edit-pending";
static int flush(int fd) {
    int rc;
    do { rc=fsync(fd); } while (rc && errno==EINTR);
    return rc;
}
bool skyrim_ece_trial_clear(int directory) {
    struct stat st;
    return directory>=0 && fstatat(directory,name,&st,AT_SYMLINK_NOFOLLOW)<0 && errno==ENOENT;
}
int skyrim_ece_trial_begin(int directory) {
    if (directory<0) return -1;
    int fd=openat(directory,name,O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    if (fd<0) return -1;
    if (!flush(fd) && !flush(directory)) return fd;
    close(fd); /* Keep the marker if storage cannot promise durability. */
    return -1;
}
/* The trial directory is private to this writer. Do not remove a marker
 * substituted underneath a running trial or follow a symlink. */
bool skyrim_ece_trial_finish(int directory,int fd) {
    struct stat own,live;
    if (fd<0) return false;
    bool ok=!fstat(fd,&own) && S_ISREG(own.st_mode) && own.st_nlink==1 &&
        !fstatat(directory,name,&live,AT_SYMLINK_NOFOLLOW) && own.st_dev==live.st_dev &&
        own.st_ino==live.st_ino && !unlinkat(directory,name,0) && !flush(directory);
    if (close(fd)) ok=false;
    if (!ok) {
        /* A rename-away, failed directory flush, or delayed close error can
         * leave no name. Re-establish the block without replacing anything. */
        int block=openat(directory,name,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
        if (block>=0) { (void)flush(block); (void)close(block); (void)flush(directory); }
    }
    return ok;
}
