/* SPDX-License-Identifier: GPL-3.0-only */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "event_bridge.h"
#include "immutable_ess.h"
#include "records.h"
#include <pthread.h>
#include "save_paths.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(__APPLE__) || defined(__linux__)
#include <sys/xattr.h>
#endif
#include <unistd.h>

struct SkseEventBridge {
    SkseGameScope running;
    SksePairStore *store;
    int directory;
    bool readonly;
    char path[PATH_MAX];
    SkseSaveHandoff *handoff;
};
struct SkseSaveHandoff {
    pthread_mutex_t lock;
    SkseGameScope scope;
    dev_t device;
    ino_t inode;
    SkseDeferredSave *active[2];
    SksePairKey *failed;
    size_t failures, capacity;
    bool uncertain_missing, first_database;
};
struct SksePendingSave {
    SkseEventBridge *bridge;
    SksePairStage *stage;
    SkseGameEvent requested;
    int held_fd, edited, rejected;
    SksePairResult edit_result;
};
struct SkseDeferredSave {
    SkseGameEvent event;
    SksePairStage *stage;
    SkseImmutableEss *snapshot;
    int directory;
};
struct SkseLoadInput {
    SkseEventBridge *bridge;
    SkseGameEvent requested;
    SkseLoadScopeCurrent scope_current;
    uint64_t owner_generation;
    int held_fd;
    struct stat at_open;
};

static int has_id(const uint8_t id[16]) {
    static const uint8_t zero[16] = {0};
    return memcmp(id, zero, sizeof zero) != 0;
}

static int same_scope(const SkseGameScope *a, const SkseGameScope *b) {
    return !memcmp(a->launch, b->launch, sizeof a->launch) && !memcmp(a->profile, b->profile, sizeof a->profile)
        && a->text == b->text && a->voices == b->voices;
}

SkseSaveHandoff *skse_save_handoff_create(const SkseGameScope *scope, int store) {
    struct stat st;
    if (!scope || fstat(store, &st) || !S_ISDIR(st.st_mode)) return NULL;
    SkseSaveHandoff *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    if (pthread_mutex_init(&h->lock, NULL)) { free(h); return NULL; }
    h->first_database = skse_pair_store_absent(store);
    h->scope = *scope;
    h->device = st.st_dev;
    h->inode = st.st_ino;
    return h;
}

void skse_save_handoff_destroy(SkseSaveHandoff *h) {
    if (h) { free(h->failed); pthread_mutex_destroy(&h->lock); free(h); }
}

static bool same_store(SkseSaveHandoff *h, const SkseGameScope *scope, int directory) {
    struct stat st;
    return h && same_scope(&h->scope, scope) && !fstat(directory, &st) &&
           st.st_dev == h->device && st.st_ino == h->inode;
}

SksePairResult skse_save_handoff_track(SkseSaveHandoff *h, SkseDeferredSave *job) {
    if (!job || !same_store(h, &job->event.scope, job->directory)) return SKSE_PAIR_ARGUMENT;
    pthread_mutex_lock(&h->lock);
    SksePairResult result = SKSE_PAIR_BUSY;
    for (size_t i = 0; i < 2; ++i) {
        if (!h->active[i]) { h->active[i] = job; result = SKSE_PAIR_OK; break; }
    }
    pthread_mutex_unlock(&h->lock);
    return result;
}

/* Called under the mutex. Overflow can suppress an uncertain reset for
 * the rest of this launch, but can never make an unconfirmed save empty. */
static void note_generation(SkseSaveHandoff *h, const SksePairKey *key, bool published) {
    size_t i = 0;
    while (i < h->failures && memcmp(&h->failed[i], key, sizeof *key)) ++i;
    if (published) {
        if (i < h->failures) h->failed[i] = h->failed[--h->failures];
    } else if (i == h->failures) {
        if (i == h->capacity && h->capacity < 1024) {
            size_t capacity = h->capacity ? h->capacity * 2 : 8;
            SksePairKey *grown = realloc(h->failed, capacity * sizeof *grown);
            if (grown) { h->failed = grown; h->capacity = capacity; }
        }
        if (i < h->capacity) h->failed[h->failures++] = *key;
        else h->uncertain_missing = true;
    }
}

void skse_save_handoff_finish(SkseSaveHandoff *h, SkseDeferredSave *job, bool published) {
    if (!h || !job) return;
    pthread_mutex_lock(&h->lock);
    for (size_t i = 0; i < 2; ++i) {
        if (h->active[i] != job) continue;
        note_generation(h, &job->event.saved, published);
        h->first_database = false;
        h->active[i] = NULL;
        break;
    }
    pthread_mutex_unlock(&h->lock);
}

/* No SQLite operation or ESS read holds the handoff mutex. */
static SksePairResult find_handoff(SkseSaveHandoff *h, const SksePairKey *key, SksePairImage *copy, int *file, bool *first_database) {
    if (!h) return SKSE_PAIR_MISSING;
    pthread_mutex_lock(&h->lock);
    SksePairResult result = SKSE_PAIR_MISSING;
    SkseDeferredSave *match = NULL;
    for (size_t i = 0; i < 2; ++i) {
        SkseDeferredSave *job = h->active[i];
        if (!job || memcmp(&job->event.saved, key, sizeof *key)) continue;
        if (match) { result = SKSE_PAIR_CONFLICT; break; }
        match = job;
        result = SKSE_PAIR_OK;
    }
    if (result == SKSE_PAIR_MISSING) {
        for (size_t i = 0; i < h->failures; ++i)
            if (!memcmp(&h->failed[i], key, sizeof *key)) result = SKSE_PAIR_STORAGE;
    }
    if (result == SKSE_PAIR_OK && copy) {
        *first_database = h->first_database;
        *file = skse_ess_dup_immutable_fd(match->snapshot);
        result = *file < 0 ? SKSE_PAIR_STORAGE : skse_pair_copy_frozen_image(match->stage, copy);
    }
    if (copy && result == SKSE_PAIR_MISSING && h->uncertain_missing) result = SKSE_PAIR_STORAGE;
    pthread_mutex_unlock(&h->lock);
    return result;
}

static SkseBridgeResult from_pair(SksePairResult result, SksePairResult *detail) {
    if (detail) *detail = result;
    return result == SKSE_PAIR_OK || result == SKSE_PAIR_ALREADY ? SKSE_BRIDGE_OK : SKSE_BRIDGE_PAIR;
}

static SkseBridgeResult request_matches(SkseEventBridge *bridge, const SkseGameEvent *requested) {
    if (!bridge || !requested || !requested->ticket || requested->ticket > SkyrimLifecycleCapacity ||
        !has_id(requested->saved.slot) || !has_id(requested->saved.event)) return SKSE_BRIDGE_ARGUMENT;
    if (!same_scope(&requested->scope, &bridge->running) ||
        memcmp(requested->saved.profile, bridge->running.profile, sizeof requested->saved.profile))
        return SKSE_BRIDGE_SCOPE;
    return SKSE_BRIDGE_OK;
}

static SkseBridgeResult bridge_open(const char *root, const SkseGameScope *running,
                                    SkseEventBridge **out, SksePairResult *detail, bool readonly, SkseSaveHandoff *handoff) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (!out) return SKSE_BRIDGE_ARGUMENT;
    *out = NULL;
    if (!root || !*root || !running || !has_id(running->launch) || !has_id(running->profile) ||
        running->text > 1 || running->voices > 1) return SKSE_BRIDGE_ARGUMENT;
    struct stat st;
    if (lstat(root, &st) || !S_ISDIR(st.st_mode)) return SKSE_BRIDGE_IO;
    char path[PATH_MAX];
    int length = snprintf(path, sizeof path, "%s/text-%s-voice-%s", root,
                          running->text ? "ja" : "en", running->voices ? "ja" : "en");
    if (length < 0 || (size_t)length >= sizeof path ||
        (!readonly && mkdir(path, 0700) && errno != EEXIST)) return SKSE_BRIDGE_IO;
    SkseEventBridge *bridge = calloc(1, sizeof *bridge);
    if (!bridge) return SKSE_BRIDGE_IO;
    bridge->directory = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (bridge->directory < 0) { free(bridge); return SKSE_BRIDGE_IO; }
    if (handoff && !same_store(handoff, running, bridge->directory)) {
        skse_bridge_close(bridge);
        return SKSE_BRIDGE_SCOPE;
    }
    /* The first writer can be creating the database as the loader opens.
     * Delay this connection until the base load is proved. */
    SksePairResult pair = handoff ? SKSE_PAIR_OK : readonly ? skse_pair_open_readonly(path, bridge->directory, &bridge->store)
                                   : skse_pair_open(path, &bridge->store);
    SkseBridgeResult status = from_pair(pair, detail);
    if (status == SKSE_BRIDGE_OK) {
        bridge->running = *running;
        bridge->readonly = readonly;
        bridge->handoff = handoff;
        memcpy(bridge->path, path, (size_t)length + 1);
        *out = bridge;
    } else skse_bridge_close(bridge);
    return status;
}

SkseBridgeResult skse_bridge_open(const char *root, const SkseGameScope *running,
                                 SkseEventBridge **out, SksePairResult *detail) {
    return bridge_open(root, running, out, detail, false, NULL);
}

SkseBridgeResult skse_bridge_open_readonly(const char *root, const SkseGameScope *running,
                                          SkseEventBridge **out, SksePairResult *detail) {
    return bridge_open(root, running, out, detail, true, NULL);
}

SkseBridgeResult skse_bridge_open_load(const char *root, const SkseGameScope *running, SkseSaveHandoff *handoff,
                                      SkseEventBridge **out, SksePairResult *detail) {
    return bridge_open(root, running, out, detail, true, handoff);
}

void skse_bridge_close(SkseEventBridge *bridge) {
    if (bridge) { skse_pair_close(bridge->store); close(bridge->directory); free(bridge); }
}

static SkseBridgeResult bind_named_ess(const SkseGameScope *scope,
    int saves, const char *leaf, int source, SkseGameEvent *event, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (!event) return SKSE_BRIDGE_ARGUMENT;
    *event = (SkseGameEvent){0};
    const size_t stem = skse_save_stem(leaf);
    if (!scope || !stem) return SKSE_BRIDGE_ARGUMENT;
    const int flags = fcntl(source, F_GETFL);
    struct stat directory, original, named, checked;
    if (flags < 0 || (flags & O_ACCMODE) != O_RDONLY || fstat(saves, &directory) ||
        !S_ISDIR(directory.st_mode) || fstat(source, &original) || !S_ISREG(original.st_mode) ||
        original.st_size <= 0) return SKSE_BRIDGE_ARGUMENT;
    if ((uint64_t)original.st_size > SKSE_PAIR_MAX_ESS) return from_pair(SKSE_PAIR_LIMIT, detail);
    if (fstatat(saves, leaf, &named, AT_SYMLINK_NOFOLLOW))
        return from_pair(errno == ENOENT ? SKSE_PAIR_ESS_CHANGED : SKSE_PAIR_STORAGE, detail);
    if (named.st_nlink != 1 || !skse_save_same_version(&original, &named) ||
        fstat(source, &checked) || !skse_save_same_version(&original, &checked))
        return from_pair(SKSE_PAIR_ESS_CHANGED, detail);
    SkseGameEvent bound = {.scope = *scope};
    if (!skse_pair_named_key(bound.scope.profile, leaf, stem + 4, &original, &bound.saved))
        return from_pair(SKSE_PAIR_STORAGE, detail);
    *event = bound;
    return SKSE_BRIDGE_OK;
}

void skse_save_handoff_expect(SkseSaveHandoff *h, int saves, const char *leaf, int source) {
    if (!h) return;
    SkseGameEvent event;
    const SkseBridgeResult bound = bind_named_ess(&h->scope, saves, leaf, source, &event, NULL);
    pthread_mutex_lock(&h->lock);
    if (bound == SKSE_BRIDGE_OK) note_generation(h, &event.saved, false);
    else h->uncertain_missing = true;
    pthread_mutex_unlock(&h->lock);
}

#if defined(__APPLE__) || defined(__linux__)
#if defined(__APPLE__)
static const char copy_attribute[] = "org.skyrimios.cosave-copy.v1";
#else
static const char copy_attribute[] = "user.org.skyrimios.cosave-copy.v1";
#endif
#endif

static int read_copy_token(int fd, uint8_t token[16]) {
#if defined(__APPLE__)
    ssize_t size = fgetxattr(fd, copy_attribute, token, 16, 0, 0);
    if (size < 0 && (errno == ENOATTR || errno == ENOTSUP)) return 0;
#elif defined(__linux__)
    ssize_t size = fgetxattr(fd, copy_attribute, token, 16);
    if (size < 0 && (errno == ENODATA || errno == ENOTSUP)) return 0;
#else
    (void)fd; (void)token;
    return 0;
#endif
#if defined(__APPLE__) || defined(__linux__)
    return size == 16 && has_id(token) ? 1 : -1;
#endif
}

static bool mark_copy(int fd, const uint8_t suggested[16], uint8_t token[16]) {
    int marked = read_copy_token(fd, token);
    if (marked) return marked > 0;
#if defined(__APPLE__)
    if (fsetxattr(fd, copy_attribute, suggested, 16, 0, XATTR_CREATE)) return false;
#elif defined(__linux__)
    if (fsetxattr(fd, copy_attribute, suggested, 16, XATTR_CREATE)) return false;
#else
    (void)suggested;
    return false;
#endif
    memcpy(token, suggested, 16);
    return fsync(fd) == 0;
}

/* A current ordinary save takes precedence even if an in-place writer kept
 * older file attributes. A copied key still needs the full database proof. */
static SkseBridgeResult bind_named_read(SkseEventBridge *bridge, int saves, const char *leaf,
    int source, SkseGameEvent *event, SksePairResult *detail) {
    SkseBridgeResult result = bind_named_ess(bridge ? &bridge->running : NULL, saves, leaf, source, event, detail);
    if (result != SKSE_BRIDGE_OK) return result;
    uint8_t token[16];
    int marked = read_copy_token(source, token);
    if (!marked) return SKSE_BRIDGE_OK;
    if (find_handoff(bridge->handoff, &event->saved, NULL, NULL, NULL) != SKSE_PAIR_MISSING) return SKSE_BRIDGE_OK;
    SksePairStore *fresh = NULL;
    SksePairResult row = SKSE_PAIR_OK;
    if (bridge->handoff) row = skse_pair_open_readonly(bridge->path, bridge->directory, &fresh);
    if (row == SKSE_PAIR_OK) row = skse_pair_contains(fresh ? fresh : bridge->store, &event->saved);
    skse_pair_close(fresh);
    if (row == SKSE_PAIR_OK) return SKSE_BRIDGE_OK;
    if (row != SKSE_PAIR_MISSING) return from_pair(row, detail);
    if (marked < 0) return from_pair(SKSE_PAIR_DAMAGED, detail);
    struct stat version;
    if (fstat(source, &version) || !skse_pair_copied_key(bridge->running.profile, leaf, strlen(leaf),
                                                       &version, token, &event->saved))
        return from_pair(SKSE_PAIR_STORAGE, detail);
    return SKSE_BRIDGE_OK;
}

SkseBridgeResult skse_bridge_bind_named_ess(SkseEventBridge *bridge, uint32_t ticket,
    int saves, const char *leaf, int source, SkseGameEvent *event, SksePairResult *detail) {
    if (!ticket || ticket > SkyrimLifecycleCapacity) {
        if (detail) *detail = SKSE_PAIR_OK;
        if (event) *event = (SkseGameEvent){0};
        return SKSE_BRIDGE_ARGUMENT;
    }
    const SkseBridgeResult status = bind_named_ess(bridge ? &bridge->running : NULL, saves, leaf, source, event, detail);
    if (status == SKSE_BRIDGE_OK) event->ticket = ticket;
    return status;
}

SkseBridgeResult skse_bridge_check_copy_source(SkseEventBridge *source, int source_dir, int original,
    const char *leaf, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (!source || !source->readonly) return SKSE_BRIDGE_ARGUMENT;
    SkseGameEvent bound;
    SkseBridgeResult result = bind_named_read(source, source_dir, leaf, original, &bound, detail);
    return result == SKSE_BRIDGE_OK ? from_pair(skse_pair_contains(source->store, &bound.saved), detail) : result;
}

SkseBridgeResult skse_bridge_prepare_copied_ess(SkseEventBridge *source, int source_dir, int original,
    SkseEventBridge *destination, int staged, const char *leaf, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (!source || !source->readonly || !destination || destination->readonly) return SKSE_BRIDGE_ARGUMENT;
    const SkseGameScope *from = &source->running, *to = &destination->running;
    if (!memcmp(from->profile, to->profile, sizeof from->profile) ||
        from->text != to->text || from->voices != to->voices) return SKSE_BRIDGE_SCOPE;
    SkseGameEvent bound;
    SkseBridgeResult status = bind_named_read(source, source_dir, leaf, original, &bound, detail);
    if (status != SKSE_BRIDGE_OK) return status;
    SksePairResult row = skse_pair_contains(source->store, &bound.saved);
    if (row != SKSE_PAIR_OK) return from_pair(row, detail);
    struct stat before, after, original_info;
    const int flags = fcntl(staged, F_GETFL);
    if (flags < 0 || (flags & O_ACCMODE) != O_RDONLY || fstat(original, &original_info) || fstat(staged, &before) ||
        !S_ISREG(before.st_mode) || before.st_uid != geteuid() || (before.st_mode & 0077) || before.st_nlink != 1 ||
        skse_save_same_file(&original_info, &before)) return SKSE_BRIDGE_ARGUMENT;
    uint8_t token[16];
    if (!mark_copy(staged, to->launch, token) || fstat(staged, &before)) return from_pair(SKSE_PAIR_STORAGE, detail);
    const SksePairGeneration original_generation = {bound.saved, original};
    SksePairGeneration staged_generation = {.ess_fd = staged};
    if (!skse_pair_copied_key(to->profile, leaf, strlen(leaf), &before, token, &staged_generation.key))
        return from_pair(SKSE_PAIR_STORAGE, detail);
    row = skse_pair_rebind_copy(source->store, &original_generation, destination->store, &staged_generation);
    if (row != SKSE_PAIR_OK && row != SKSE_PAIR_ALREADY) return from_pair(row, detail);
    SkseGameEvent fresh;
    status = bind_named_read(source, source_dir, leaf, original, &fresh, detail);
    if (status != SKSE_BRIDGE_OK) return status;
    if (fstat(staged, &after) || !skse_save_same_version(&before, &after) ||
        memcmp(&fresh.saved, &bound.saved, sizeof bound.saved)) return from_pair(SKSE_PAIR_ESS_CHANGED, detail);
    return from_pair(row, detail);
}

static SkseBridgeResult confirm_named_ess(const SkseGameEvent *requested,
    int saves, const char *leaf, int source, SksePairResult *detail) {
    SkseGameEvent actual;
    SkseBridgeResult result = bind_named_ess(&requested->scope, saves, leaf, source, &actual, detail);
    if (result != SKSE_BRIDGE_OK) return result;
    if (memcmp(&actual.saved, &requested->saved, sizeof actual.saved))
        return from_pair(SKSE_PAIR_ESS_CHANGED, detail);
    return SKSE_BRIDGE_OK;
}

SkseBridgeResult skse_bridge_begin_save(SkseEventBridge *bridge, const SkseGameEvent *requested,
                                       const SksePairGeneration *verified_base,
                                       SksePendingSave **out, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (!out) return SKSE_BRIDGE_ARGUMENT;
    *out = NULL;
    SkseBridgeResult result = request_matches(bridge, requested);
    if (result != SKSE_BRIDGE_OK) return result;
    if (bridge->readonly) return SKSE_BRIDGE_STATE;
    SksePendingSave *save = calloc(1, sizeof *save);
    if (!save) return SKSE_BRIDGE_IO;
    save->held_fd = -1;
    save->bridge = bridge;
    save->requested = *requested;
    result = from_pair(skse_pair_begin(bridge->store, &requested->saved, verified_base, &save->stage), detail);
    if (result == SKSE_BRIDGE_OK) *out = save;
    else free(save);
    return result;
}

SkseBridgeResult skse_bridge_begin_published_save(SkseEventBridge *bridge, const SkseEventTrace *trace,
    uint32_t ticket, int saves, const char *leaf, int source,
    SksePendingSave **out, SkseBaseEvidence *proof, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (out) *out = NULL;
    if (proof) *proof = (SkseBaseEvidence){.ess_fd = -1};
    if (!bridge || !out || !proof || !ticket || ticket > SkyrimLifecycleCapacity)
        return SKSE_BRIDGE_ARGUMENT;

    const SkseGameEvent request = {.scope = bridge->running, .ticket = ticket};
    SkseBridgeResult result = skse_bridge_check_call(&request, SkyrimSaveSlot, trace);
    if (result != SKSE_BRIDGE_OK) return result;

    SkseGameEvent bound;
    result = skse_bridge_bind_named_ess(bridge, ticket, saves, leaf, source, &bound, detail);
    if (result != SKSE_BRIDGE_OK) return result;
    result = skse_bridge_begin_save(bridge, &bound, NULL, out, detail);
    if (result == SKSE_BRIDGE_OK) *proof = (SkseBaseEvidence){bound, SKSE_BASE_SAVED, source};
    return result;
}

SksePairResult skse_bridge_write_owner(SksePendingSave *save, uint32_t uid,
                                      const SksePairRecord *records, size_t count) {
    if (!save) return SKSE_PAIR_ARGUMENT;
    if (!save->stage || save->rejected || save->held_fd >= 0) return SKSE_PAIR_SEALED;
    save->edit_result = skse_pair_replace(save->stage, uid, records, count);
    if (save->edit_result == SKSE_PAIR_OK) save->edited = 1;
    return save->edit_result;
}

SksePairResult skse_bridge_write_mod_history(SksePendingSave *save, const SkseLoadedMod *mods, size_t count) {
    if (!save) return SKSE_PAIR_ARGUMENT;
    if (!save->stage || save->rejected || save->held_fd >= 0) return SKSE_PAIR_SEALED;
    save->edit_result = skse_pair_write_mod_history(save->stage, mods, count);
    if (save->edit_result == SKSE_PAIR_OK) save->edited = 1;
    return save->edit_result;
}

SksePairResult skse_bridge_write_plugins(SksePendingSave *save, SksePluginRegistry *plugins,
                                        size_t *participants) {
    if (participants) *participants = 0;
    if (!save || !plugins) return SKSE_PAIR_ARGUMENT;
    if (!save->stage || save->rejected || save->held_fd >= 0) return SKSE_PAIR_SEALED;
    size_t completed = 0;
    SksePairResult result = skse_plugins_stage(plugins, save->stage, &completed);
    if (result == SKSE_PAIR_BUSY) return result;
    save->edit_result = result;
    if (result == SKSE_PAIR_OK && completed) save->edited = 1;
    if (participants) *participants = completed;
    return result;
}

static SkseBridgeResult verify(const SkseGameEvent *requested, uint32_t site, const SkseEventTrace *trace,
                               const SkseBaseEvidence *base) {
    if (base) {
        if (!same_scope(&requested->scope, &base->event.scope)) return SKSE_BRIDGE_SCOPE;
        if (requested->ticket != base->event.ticket || memcmp(&requested->saved, &base->event.saved, sizeof requested->saved))
            return SKSE_BRIDGE_EVENT;
        if (base->outcome == SKSE_BASE_FAILED) return SKSE_BRIDGE_REJECTED;
    }
    SkseBridgeResult status = skse_bridge_check_call(requested, site, trace);
    if (status != SKSE_BRIDGE_OK) return status;
    SkseBaseOutcome required = site == SkyrimSaveSlot ? SKSE_BASE_SAVED : SKSE_BASE_LOADED;
    return base && base->outcome == required && base->ess_fd >= 0 ? SKSE_BRIDGE_OK : SKSE_BRIDGE_NEEDS_BASE;
}

static SkseBridgeResult capture_ready(SksePendingSave *save, const SkseEventTrace *trace,
                                     const SkseBaseEvidence *base, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (!save) return SKSE_BRIDGE_ARGUMENT;
    if (!save->stage || save->rejected || save->held_fd >= 0) return SKSE_BRIDGE_STATE;
    SkseBridgeResult status = verify(&save->requested, SkyrimSaveSlot, trace, base);
    if (status == SKSE_BRIDGE_REJECTED) save->rejected = 1;
    if (status != SKSE_BRIDGE_OK) return status;
    if (save->edit_result != SKSE_PAIR_OK) return from_pair(save->edit_result, detail);
    return save->edited ? SKSE_BRIDGE_OK : SKSE_BRIDGE_NO_EDITS;
}

SkseBridgeResult skse_bridge_capture_save(SksePendingSave *save, const SkseEventTrace *trace,
                                         const SkseBaseEvidence *base, SksePairResult *detail) {
    SkseBridgeResult status = capture_ready(save, trace, base, detail);
    if (status != SKSE_BRIDGE_OK) return status;
    int fd = fcntl(base->ess_fd, F_DUPFD_CLOEXEC, 0);
    if (fd < 0) return SKSE_BRIDGE_IO;
    SksePairGeneration generation = {save->requested.saved, fd};
    status = from_pair(skse_pair_pin(save->stage, &generation), detail);
    if (status == SKSE_BRIDGE_OK) save->held_fd = fd;
    else close(fd);
    return status;
}

static SkseBridgeResult defer_ready_save(const SkseGameEvent *event, int directory, SksePairStage **stage,
                                        int source, int scratch,
                                        SkseDeferredSave **out, SksePairResult *detail) {
    SkseDeferredSave *job = calloc(1, sizeof *job);
    if (!job) return SKSE_BRIDGE_IO;
    job->directory = fcntl(directory, F_DUPFD_CLOEXEC, 0);
    if (job->directory < 0) { free(job); return SKSE_BRIDGE_IO; }
    SkseBridgeResult status = from_pair(skse_ess_capture_immutable(source, scratch, &job->snapshot), detail);
    if (status != SKSE_BRIDGE_OK) { skse_bridge_drop_deferred(job); return status; }
    job->event = *event;
    job->stage = *stage;
    *stage = NULL;
    *out = job;
    return SKSE_BRIDGE_OK;
}

SkseBridgeResult skse_bridge_defer_save(SksePendingSave *save, const SkseEventTrace *trace,
                                       const SkseBaseEvidence *base, int scratch,
                                       SkseDeferredSave **out, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (!out) return SKSE_BRIDGE_ARGUMENT;
    *out = NULL;
    SkseBridgeResult status = capture_ready(save, trace, base, detail);
    if (status != SKSE_BRIDGE_OK) return status;
    return defer_ready_save(&save->requested, save->bridge->directory, &save->stage,
                            base->ess_fd, scratch, out, detail);
}

SkseBridgeResult skse_bridge_defer_named_save(SksePendingSave *save, const SkseEventTrace *trace,
    const SkseBaseEvidence *base, int saves, const char *leaf, int scratch,
    SkseDeferredSave **out, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (!out) return SKSE_BRIDGE_ARGUMENT;
    *out = NULL;
    SkseBridgeResult status = capture_ready(save, trace, base, detail);
    if (status != SKSE_BRIDGE_OK) return status;
    status = confirm_named_ess(&save->requested, saves, leaf, base->ess_fd, detail);
    if (status != SKSE_BRIDGE_OK) return status;
    SkseDeferredSave *job = NULL;
    status = defer_ready_save(&save->requested, save->bridge->directory, &save->stage,
                              base->ess_fd, scratch, &job, detail);
    if (status != SKSE_BRIDGE_OK) return status;
    status = confirm_named_ess(&save->requested, saves, leaf, base->ess_fd, detail);
    if (status == SKSE_BRIDGE_OK) *out = job;
    else skse_bridge_drop_deferred(job);
    return status;
}

SkseBridgeResult skse_bridge_defer_published_save(const SkseGameScope *scope, int store,
    const SkseEventTrace *trace, uint32_t ticket, int saves, const char *leaf, int source,
    int scratch, const SksePublishedRecords *records, SkseDeferredSave **out, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (!out) return SKSE_BRIDGE_ARGUMENT;
    *out = NULL;
    if (!scope || !has_id(scope->launch) || !has_id(scope->profile) || scope->text > 1 || scope->voices > 1 ||
        !ticket || ticket > SkyrimLifecycleCapacity || !records || !records->mods || !records->mod_count ||
        !records->uid) return SKSE_BRIDGE_ARGUMENT;
    struct stat directory;
    if (fstat(store, &directory) || !S_ISDIR(directory.st_mode)) return SKSE_BRIDGE_IO;
    const SkseGameEvent request = {.scope = *scope, .ticket = ticket};
    SkseBridgeResult status = skse_bridge_check_call(&request, SkyrimSaveSlot, trace);
    if (status != SKSE_BRIDGE_OK) return status;

    SkseGameEvent bound;
    status = bind_named_ess(scope, saves, leaf, source, &bound, detail);
    if (status != SKSE_BRIDGE_OK) return status;
    bound.ticket = ticket;
    SksePairStage *stage = NULL;
    SksePairResult result = skse_pair_begin_empty(&bound.saved, &stage);
    if (result == SKSE_PAIR_OK) result = skse_pair_write_mod_history(stage, records->mods, records->mod_count);
    if (result == SKSE_PAIR_OK) result = skse_pair_replace(stage, records->uid, records->records, records->count);
    SkseDeferredSave *job = NULL;
    status = from_pair(result, detail);
    if (status == SKSE_BRIDGE_OK) status = defer_ready_save(&bound, store, &stage, source, scratch, &job, detail);
    if (status == SKSE_BRIDGE_OK) status = confirm_named_ess(&bound, saves, leaf, source, detail);
    skse_pair_discard(stage);
    if (status == SKSE_BRIDGE_OK) *out = job;
    else skse_bridge_drop_deferred(job);
    return status;
}
SkseBridgeResult skse_bridge_publish_deferred(SkseEventBridge *worker, SkseDeferredSave *job,
                                             SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (!worker || !job) return SKSE_BRIDGE_ARGUMENT;
    if (worker->readonly) return SKSE_BRIDGE_STATE;
    if (!same_scope(&worker->running, &job->event.scope)) return SKSE_BRIDGE_SCOPE;
    struct stat here, origin;
    if (fstat(worker->directory, &here) || fstat(job->directory, &origin)) return SKSE_BRIDGE_IO;
    if (here.st_dev != origin.st_dev || here.st_ino != origin.st_ino) return SKSE_BRIDGE_SCOPE;
    return from_pair(skse_pair_commit_immutable(worker->store, job->stage, &job->event.saved, job->snapshot), detail);
}
void skse_bridge_drop_deferred(SkseDeferredSave *job) {
    if (job) {
        skse_pair_discard(job->stage);
        skse_ess_release_immutable(job->snapshot);
        close(job->directory);
        free(job);
    }
}

SkseBridgeResult skse_bridge_publish(SksePendingSave *save, const SkseGameScope *running, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (!save || !running) return SKSE_BRIDGE_ARGUMENT;
    if (!same_scope(&save->requested.scope, running)) return SKSE_BRIDGE_SCOPE;
    if (save->held_fd < 0 || save->rejected) return SKSE_BRIDGE_STATE;
    SksePairGeneration generation = {save->requested.saved, save->held_fd};
    return from_pair(skse_pair_commit(save->bridge->store, save->stage, &generation), detail);
}

void skse_bridge_drop(SksePendingSave *save) {
    if (save) {
        if (save->held_fd >= 0) close(save->held_fd);
        skse_pair_discard(save->stage);
        free(save);
    }
}

static SkseBridgeResult prepare_load_input(SkseEventBridge *bridge, const SkseGameEvent *requested,
    int source, int scratch, SkseLoadInput **out, int *loader_fd, SksePairResult *detail) {
    SkseImmutableEss *snapshot = NULL;
    SkseBridgeResult status = from_pair(skse_ess_capture_immutable(source, scratch, &snapshot), detail);
    if (status != SKSE_BRIDGE_OK) return status;
    int held_fd = skse_ess_take_immutable_fd(snapshot);
    if (held_fd < 0) return SKSE_BRIDGE_IO;
    struct stat first;
    if (fstat(held_fd, &first)) { close(held_fd); return SKSE_BRIDGE_IO; }
    int guest_fd = fcntl(held_fd, F_DUPFD_CLOEXEC, 0);
    if (guest_fd < 0) { close(held_fd); return SKSE_BRIDGE_IO; }
    SkseLoadInput *input = malloc(sizeof *input);
    if (!input) { close(held_fd); close(guest_fd); return SKSE_BRIDGE_IO; }
    *input = (SkseLoadInput){.bridge = bridge, .requested = *requested, .held_fd = held_fd, .at_open = first};
    *out = input;
    *loader_fd = guest_fd;
    return SKSE_BRIDGE_OK;
}

SkseBridgeResult skse_bridge_prepare_load_input(SkseEventBridge *bridge, const SkseGameEvent *requested,
    int source, int scratch, SkseLoadInput **out, int *loader_fd, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (out) *out = NULL;
    if (loader_fd) *loader_fd = -1;
    if (!out || !loader_fd) return SKSE_BRIDGE_ARGUMENT;
    SkseBridgeResult status = request_matches(bridge, requested);
    if (status != SKSE_BRIDGE_OK) return status;
    return prepare_load_input(bridge, requested, source, scratch, out, loader_fd, detail);
}

static SkseBridgeResult prepare_named_load(SkseEventBridge *bridge, uint32_t ticket,
    int saves, const char *leaf, int source, int scratch, SkseGameEvent *event, SkseLoadInput **out,
    int *loader_fd, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (event) *event = (SkseGameEvent){0};
    if (out) *out = NULL;
    if (loader_fd) *loader_fd = -1;
    if (!event || !out || !loader_fd) return SKSE_BRIDGE_ARGUMENT;
    SkseGameEvent bound;
    SkseBridgeResult status = bind_named_read(bridge, saves, leaf, source, &bound, detail);
    if (status != SKSE_BRIDGE_OK) return status;
    bound.ticket = ticket;
    if (ticket) {
        status = request_matches(bridge, &bound);
        if (status != SKSE_BRIDGE_OK) return status;
    }
    SkseLoadInput *input = NULL;
    int fd = -1;
    status = prepare_load_input(bridge, &bound, source, scratch, &input, &fd, detail);
    if (status != SKSE_BRIDGE_OK) return status;
    SkseGameEvent still_named;
    status = bind_named_read(bridge, saves, leaf, source, &still_named, detail);
    if (status == SKSE_BRIDGE_OK && memcmp(&still_named.saved, &bound.saved, sizeof bound.saved))
        status = from_pair(SKSE_PAIR_ESS_CHANGED, detail);
    if (status == SKSE_BRIDGE_OK) {
        *event = bound;
        *out = input;
        *loader_fd = fd;
    } else {
        close(fd);
        skse_bridge_drop_load_input(input);
    }
    return status;
}

SkseBridgeResult skse_bridge_prepare_named_load(SkseEventBridge *bridge, uint32_t ticket,
    int saves, const char *leaf, int source, int scratch, SkseGameEvent *event,
    SkseLoadInput **out, int *loader_fd, SksePairResult *detail) {
    if (!ticket || ticket > SkyrimLifecycleCapacity) {
        if (detail) *detail = SKSE_PAIR_OK;
        if (event) *event = (SkseGameEvent){0};
        if (out) *out = NULL;
        if (loader_fd) *loader_fd = -1;
        return SKSE_BRIDGE_ARGUMENT;
    }
    return prepare_named_load(bridge, ticket, saves, leaf, source, scratch, event, out, loader_fd, detail);
}

SkseBridgeResult skse_bridge_capture_named_load(SkseEventBridge *bridge, SkseLoadScopeCurrent scope_current,
    int saves, const char *leaf,
    int source, int scratch, SkseLoadInput **out, int *loader_fd, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (out) *out = NULL;
    if (loader_fd) *loader_fd = -1;
    if (!out || !loader_fd || !scope_current) return SKSE_BRIDGE_ARGUMENT;
    const SkyrimLifecycleCall owner = scope_current();
    if (!owner.generation || owner.ticket) return SKSE_BRIDGE_STATE;

    SkseGameEvent bound;
    const SkseBridgeResult status = prepare_named_load(bridge, 0, saves, leaf, source, scratch,
                                                       &bound, out, loader_fd, detail);
    if (status == SKSE_BRIDGE_OK) {
        (*out)->scope_current = scope_current;
        (*out)->owner_generation = owner.generation;
    }
    return status;
}

SkseBridgeResult skse_bridge_bind_load_slot(SkseLoadInput *input, SkseGameEvent *event) {
    if (!event) return SKSE_BRIDGE_ARGUMENT;
    *event = (SkseGameEvent){0};
    if (!input || !input->scope_current || input->requested.ticket) return SKSE_BRIDGE_STATE;
    const SkyrimLifecycleCall call = input->scope_current();
    if (call.generation != input->owner_generation) return SKSE_BRIDGE_SCOPE;
    if (call.site != SkyrimLoadSlot || !call.ticket || call.parent) return SKSE_BRIDGE_EVENT;
    input->requested.ticket = call.ticket;
    *event = input->requested;
    return SKSE_BRIDGE_OK;
}

void skse_bridge_drop_load_input(SkseLoadInput *input) {
    if (input) { close(input->held_fd); free(input); }
}

static SksePairResult check_open_input(SkseLoadInput *input) {
    struct stat now;
    if (fstat(input->held_fd, &now)) return SKSE_PAIR_STORAGE;
    return now.st_mode == input->at_open.st_mode && skse_ess_same_version(&now, &input->at_open)
        ? SKSE_PAIR_OK : SKSE_PAIR_ESS_CHANGED;
}

static SksePairResult check_consumed_input(SkseLoadInput *input, int fd) {
    SksePairResult status = check_open_input(input);
    if (status != SKSE_PAIR_OK) return status;
    struct stat consumed;
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fstat(fd, &consumed)) return SKSE_PAIR_STORAGE;
    return (flags & O_ACCMODE) == O_RDONLY && skse_ess_same_version(&input->at_open, &consumed)
        ? SKSE_PAIR_OK : SKSE_PAIR_WRONG_GENERATION;
}

static SksePairResult export_loaded(SkseEventBridge *bridge, const SksePairGeneration *g,
                                    void **data, size_t *length) {
    if (!bridge->handoff) return skse_pair_export(bridge->store, g, data, length);
    int file = -1;
    bool first_database = false;
    SksePairImage staged = {0};
    /* Acquire any still-pending data BEFORE reopening the store. A writer
     * removing its handoff on success has already committed to SQLite. */
    SksePairResult pending = find_handoff(bridge->handoff, &g->key, &staged, &file, &first_database);
    SksePairStore *fresh = NULL;
    SksePairResult disk = skse_pair_open_readonly(bridge->path, bridge->directory, &fresh);
    const bool open_failed = disk != SKSE_PAIR_OK;
    if (disk == SKSE_PAIR_OK) disk = skse_pair_export(fresh, g, data, length);
    skse_pair_close(fresh);
    /* A just-created SQLite file may temporarily have no header or schema.
     * This exception requires a matching frozen job and known initial absence.
     * Durable rows, including digest failures in them, take precedence. */
    if (disk == SKSE_PAIR_MISSING || (first_database && pending == SKSE_PAIR_OK &&
        (disk == SKSE_PAIR_BUSY || disk == SKSE_PAIR_DAMAGED || disk == SKSE_PAIR_UNSUPPORTED) && open_failed)) {
        disk = pending;
        if (pending == SKSE_PAIR_OK) {
            SkseEssDigest saved, consumed;
            disk = skse_ess_digest(file, &saved);
            if (disk == SKSE_PAIR_OK) disk = skse_ess_digest(g->ess_fd, &consumed);
            if (disk == SKSE_PAIR_OK && (saved.size != consumed.size ||
                memcmp(saved.hash, consumed.hash, sizeof saved.hash))) disk = SKSE_PAIR_WRONG_GENERATION;
            if (disk == SKSE_PAIR_OK) {
                *data = staged.data;
                *length = staged.size;
                staged.data = NULL;
            }
        }
    }
    free(staged.data);
    if (file >= 0) close(file);
    return disk;
}

SkseBridgeResult skse_bridge_finish_load_input(SkseLoadInput **pending, const SkseEventTrace *trace,
    const SkseBaseEvidence *completed, void **companion, size_t *length, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (companion) *companion = NULL;
    if (length) *length = 0;
    if (!pending) return SKSE_BRIDGE_ARGUMENT;
    SkseLoadInput *input = *pending;
    if (!input) return SKSE_BRIDGE_STATE;
    *pending = NULL;
    if (!companion || !length) {
        skse_bridge_drop_load_input(input);
        return SKSE_BRIDGE_ARGUMENT;
    }
    SkseBridgeResult status = SKSE_BRIDGE_OK;
    if (input->scope_current) {
        const SkyrimLifecycleCall owner = input->scope_current();
        if (owner.generation != input->owner_generation) status = SKSE_BRIDGE_SCOPE;
        else if (owner.ticket || !input->requested.ticket) status = SKSE_BRIDGE_STATE;
    }
    if (status == SKSE_BRIDGE_OK) status = verify(&input->requested, SkyrimLoadSlot, trace, completed);
    if (status == SKSE_BRIDGE_OK) status = from_pair(check_consumed_input(input, completed->ess_fd), detail);
    if (status == SKSE_BRIDGE_OK) {
        SksePairGeneration generation = {input->requested.saved, input->held_fd};
        status = from_pair(export_loaded(input->bridge, &generation, companion, length), detail);
    }
    if (status == SKSE_BRIDGE_OK) {
        status = from_pair(check_open_input(input), detail);
        if (status != SKSE_BRIDGE_OK) {
            free(*companion);
            *companion = NULL;
            *length = 0;
        }
    }
    skse_bridge_drop_load_input(input);
    return status;
}

SkseBridgeResult skse_bridge_load(SkseEventBridge *bridge, const SkseGameEvent *requested,
                                 const SkseEventTrace *trace, const SkseBaseEvidence *base,
                                 uint32_t uid, SksePairRevert reset, SksePairVisitor visit,
                                 void *scratch, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (!uid || !reset || !visit) return SKSE_BRIDGE_ARGUMENT;
    SkseBridgeResult status = request_matches(bridge, requested);
    if (status == SKSE_BRIDGE_OK) status = verify(requested, SkyrimLoadSlot, trace, base);
    if (status != SKSE_BRIDGE_OK) { reset(scratch); return status; }
    SksePairGeneration generation = {requested->saved, base->ess_fd};
    return from_pair(skse_pair_restore(bridge->store, &generation, uid, reset, visit, scratch), detail);
}

SkseBridgeResult skse_bridge_open_loaded_core(SkseEventBridge *bridge, const SkseGameEvent *requested,
    const SkseEventTrace *trace, const SkseBaseEvidence *base, const SkseLoadedMod *current, size_t count,
    SkseCoreSnapshot **out, SkseModMapResult *map_status, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (map_status) *map_status = SKSE_MAP_SOURCE_ERROR;
    if (!out) return SKSE_BRIDGE_ARGUMENT;
    *out = NULL;
    if (!current && count) return SKSE_BRIDGE_ARGUMENT;
    SkseBridgeResult result = request_matches(bridge, requested);
    if (result == SKSE_BRIDGE_OK) result = verify(requested, SkyrimLoadSlot, trace, base);
    if (result != SKSE_BRIDGE_OK) return result;
    SksePairGeneration loaded = {requested->saved, base->ess_fd};
    SkseCoreSnapshotResult core = skse_core_snapshot_open(bridge->store, &loaded, current, count, out, detail, map_status);
    if (core == SKSE_CORE_SOURCE_ERROR) return SKSE_BRIDGE_PAIR;
    return core == SKSE_CORE_OK ? SKSE_BRIDGE_OK : SKSE_BRIDGE_CORE;
}

SkseBridgeResult skse_bridge_load_plugins(SkseEventBridge *bridge, const SkseGameEvent *requested,
                                         const SkseEventTrace *trace, const SkseBaseEvidence *base,
                                         SksePluginRegistry *plugins, const SkseLoadedMod *current, size_t count,
                                         SkseModMapResult *map_status, SksePairResult *detail) {
    if (detail) *detail = SKSE_PAIR_OK;
    if (map_status) *map_status = SKSE_MAP_SOURCE_ERROR;
    if (!plugins) return SKSE_BRIDGE_ARGUMENT;
    SkseBridgeResult status = request_matches(bridge, requested);
    if (status == SKSE_BRIDGE_OK) status = verify(requested, SkyrimLoadSlot, trace, base);
    if (status != SKSE_BRIDGE_OK) {
        SksePairResult reset = skse_plugins_reset_scratch(plugins);
        return reset == SKSE_PAIR_OK ? status : from_pair(reset, detail);
    }
    SksePairGeneration generation = {requested->saved, base->ess_fd};
    return from_pair(skse_plugins_load(plugins, bridge->store, &generation, current, count, map_status), detail);
}
