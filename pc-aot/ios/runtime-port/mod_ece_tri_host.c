/* SPDX-License-Identifier: GPL-3.0-only */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "mod_ece_tri_host.h"
#include "ece_nose_witness.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern uint8_t *MEM;
extern struct CPU *rt_current_cpu(void);
static bool same_file(const struct stat *actual, const struct stat *expected_file);

enum {
    FIRST_MAPPED = 0x10000, LOOSE_STREAM = 0x110CD68,
    ARCHIVE_STREAM = 0x110CBB4, ARCHIVE_ENTRY_STREAM = 0x110CBE4,
    LOOSE_FILE_HANDLE = 0x1C, LOOSE_BACKING_STREAM = 0x30, LOOSE_READ_RETURN = 0xA580E2,
    TRI_FROM_ENTRY = 0x2C, RUNTIME_TRI_VTABLE = 0x10BE9D4, TRI_CACHE_LIMIT = 2 * SKYRIM_ECE_PART_COUNT,
    UNKNOWN = 0, LOOSE = 1, BSA = 2
};

static bool allowed;
typedef struct {
    int fd;
    struct stat identity;
    SkyrimEcePartInfo info;
} EceFile;
static EceFile files[SKYRIM_ECE_PART_COUNT];
static bool configured;
static atomic_uint reported;
/* Configuration/retirement bracket the guest threads. Only the historical
 * boolean crosses to the UI, never a guest address or resource reference. */
static uint64_t launch;
static atomic_bool nose_observed;
static atomic_uint nose_attempts;
static bool detailed_diagnostics;
static atomic_uint argonian_reports;
static atomic_uint argonian_member_reports;
enum ArgonianPhase { NoPreview, Preview, Face, Head, Lookup, Returned, HeadEnded };
enum ArgonianStream { NoLocalParse, LooseParser, ArchiveParser, OtherParser };
static _Thread_local struct {
    enum ArgonianPhase phase;
    uint32_t menu, actor, preview, race, face, path;
    uint32_t reader_slot, member_stream;
    enum ArgonianStream stream;
    enum EceArgonianMember member;
    bool entry, saw_reader, completed_reader;
} argonian;
static pthread_mutex_t tri_cache_lock = PTHREAD_MUTEX_INITIALIZER;
typedef struct { uint32_t entry, tri; uint64_t serial; SkyrimEcePart part; } EceCachedTri;
static EceCachedTri tri_cache[TRI_CACHE_LIMIT];
static uint64_t next_serial;
static _Thread_local EceCachedTri selected_tri;
static _Thread_local uint64_t observer_launch;
static _Thread_local const struct CPU *nose_owner;
static _Thread_local bool nose_attempt;
typedef struct {
    const struct CPU *owner;
    uint64_t ticket;
    SkyrimEcePart part;
    bool witness;
} EceParseProof;
static _Thread_local EceParseProof parsed_tri;
static _Thread_local struct {
    const struct CPU *owner;
    uint64_t next, ticket;
    uint32_t stream, reference;
    unsigned source;
    SkyrimEcePart part;
    bool nose, witness;
} current;
_Thread_local bool skyrim_ece_tri_read_pending;

bool skyrim_ece_nose_app_observed(void) {
    return atomic_load_explicit(&nose_observed, memory_order_relaxed);
}

static bool verified_input;
void skyrim_ece_tri_enable_verified_trial(void) { if (!configured) allowed=verified_input; }
void skyrim_ece_tri_allow_input(const char *sha256, bool detailed) {
    if (configured) skyrim_ece_tri_retire();
    verified_input = sha256 &&
        !strcmp(sha256, "d97eb0cc0ceef0923d2234d42b382c0d033853356528b271bc043542b1f5e605");
    allowed=verified_input && detailed;
    detailed_diagnostics = allowed;
}

bool skyrim_ece_tri_configure(int data, SkyrimEceProfileDigest digest) {
    if (!allowed || configured || launch == UINT64_MAX) return false;
    EceFile *head = &files[SKYRIM_ECE_PART_HEAD];
    if (skyrim_ece_profile_open_female_nord(data, digest, &head->fd, &head->identity) != SKYRIM_ECE_PROFILE_MATCH)
        return false;
    struct stat after;
    if (fstat(head->fd, &after) || !same_file(&after, &head->identity)) {
        close(head->fd);
        head->fd = -1;
        return false;
    }
    head->info = skyrim_ece_profile_head_info;
    /* Authenticate installed face parts once per explicitly enabled ECE launch.
     * No directory enumeration or hashing inside a guest call. An absent
     * scar must not disqualify the parts of a face that has no such scar. */
    for (SkyrimEcePart part = SKYRIM_ECE_PART_EYES; part < SKYRIM_ECE_PART_COUNT; ++part) {
        EceFile *file = &files[part];
        if (skyrim_ece_profile_open_part(data, digest, part, &file->fd, &file->identity,
                                          &file->info) != SKYRIM_ECE_PROFILE_MATCH)
            file->fd = -1;
    }
    ++launch;
    atomic_store_explicit(&argonian_reports, 0, memory_order_relaxed);
    atomic_store_explicit(&argonian_member_reports, 0, memory_order_relaxed);
    atomic_store_explicit(&nose_attempts, 0, memory_order_relaxed);
    configured = true;
    return true;
}

void skyrim_ece_tri_retire(void) {
    atomic_store_explicit(&nose_observed, false, memory_order_relaxed);
    if (!configured) return;
    configured = false;
    for (SkyrimEcePart p = SKYRIM_ECE_PART_HEAD; p < SKYRIM_ECE_PART_COUNT; ++p) {
        if (files[p].fd >= 0) close(files[p].fd);
        files[p].fd = -1;
    }
    pthread_mutex_lock(&tri_cache_lock);
    memset(tri_cache, 0, sizeof tri_cache);
    pthread_mutex_unlock(&tri_cache_lock);
}

/* A reused host thread may have left the previous launch inside a menu
 * or parse. Drop unfinished scopes, keeping its ticket counter monotonic. */
static void enter_launch(void) {
    if (observer_launch == launch) return;
    ece_nose_witness_disarm();
    selected_tri = (EceCachedTri){0};
    parsed_tri = (EceParseProof){0};
    nose_owner = current.owner = NULL;
    nose_attempt = skyrim_ece_tri_read_pending = false;
    current.ticket = 0;
    observer_launch = launch;
    argonian.phase = NoPreview;
}

static SkyrimEcePart configured_path(uint32_t name, bool allow_relative) {
    if (name < FIRST_MAPPED || name > UINT32_MAX - SKYRIM_ECE_PART_PATH_LIMIT)
        return SKYRIM_ECE_PART_UNKNOWN;
    const char *s = (const char *)MEM + name;
    const bool relative = s[0] == 'A' || s[0] == 'a';
    if (relative && !allow_relative) return SKYRIM_ECE_PART_UNKNOWN;
    const SkyrimEcePart part = skyrim_ece_profile_part(s, strnlen(s, SKYRIM_ECE_PART_PATH_LIMIT), relative);
    return part && files[part].fd >= 0 ? part : SKYRIM_ECE_PART_UNKNOWN;
}

static uint32_t word(uint32_t address) {
    uint32_t value;
    memcpy(&value, MEM + address, sizeof value);
    return value;
}

/* The stock FaceGen loader passes a borrowed smart-pointer slot to its
 * parser. The alternate direct TRI notification already supplies its value. */
static uint32_t referenced_stream(uint32_t slot) {
    if (slot < FIRST_MAPPED || (slot & 3) || slot > UINT32_MAX - 3) return 0;
    const uint32_t object = word(slot);
    return object >= FIRST_MAPPED && !(object & 3) && object != slot &&
           object <= UINT32_MAX - LOOSE_BACKING_STREAM - 3 ? object : 0;
}

/* All guest dereferences are synchronous on a stock-owned entry. The
 * cache only records its identity and never owns a guest reference. */
static uint32_t entry_tri(uint32_t entry) {
    if (entry < FIRST_MAPPED || (entry & 3) || entry > UINT32_MAX - TRI_FROM_ENTRY - 3) return 0;
    const uint32_t tri = word(entry + TRI_FROM_ENTRY);
    return tri >= FIRST_MAPPED && !(tri & 3) && tri <= UINT32_MAX - 3 &&
           word(tri) == RUNTIME_TRI_VTABLE ? tri : 0;
}

static bool argonian_path(uint32_t address) {
    static const char member[] = "meshes\\actors\\character\\character assets\\femaleheadargonianchargen.tri";
    if (address < FIRST_MAPPED || address > UINT32_MAX - sizeof member) return false;
    const char *p = (const char *)MEM + address;
    const char *expected = (*p == 'a' || *p == 'A') ? member + sizeof("meshes\\") - 1 : member;
    for (size_t i = 0; ; ++i) {
        char c = p[i];
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c == '/') c = '\\';
        if (expected[i] != c) return false;
        if (!c) return true;
    }
}

/* Only called for the current player's scoped female Argonian descriptor.
 * The original callbacks borrow live objects and never grant edit permission.
 * No cache pointers or identifiers survive the owning descriptor call. */
static bool argonian_event(enum SkyrimEceNoseNotice site, uint32_t a, uint32_t b,
                           uint32_t c, uint32_t d, uint64_t ticket) {
    switch (site) {
    case SkyrimEceNoseFace:
        if (argonian.phase == Preview && a == 0x885611 && b == argonian.menu &&
            c == argonian.actor && d == argonian.preview && ticket && ticket <= UINT32_MAX) {
            argonian.face = (uint32_t)ticket;
            argonian.phase = Face;
        }
        break;
    case SkyrimEceNoseHead:
        if (argonian.phase == Face && a == 0x5A48D2 && b == argonian.face && c >= FIRST_MAPPED &&
            c <= UINT32_MAX - 0x80 && d && MEM[c + 0x12] == 0x0C &&
            word(c + 0x0C) == 0x51613 && word(c + 0x3C) == 1 && argonian_path(word(c + 0x7C))) {
            argonian.path = word(c + 0x7C);
            argonian.phase = Head;
            return true;
        }
        if (argonian.phase == Head || argonian.phase == Lookup || argonian.phase == Returned)
            argonian.phase = NoPreview;
        break;
    case SkyrimEceNoseLookup:
        if (argonian.phase == Head && a == argonian.path && argonian_path(a)) {
            argonian.phase = Lookup;
            return true;
        }
        if (argonian.phase == Lookup) argonian.phase = NoPreview;
        break;
    case SkyrimEceNoseParse:
        if (argonian.phase == Lookup) {
            if (argonian.stream != NoLocalParse || !argonian_path(a)) {
                argonian.phase = NoPreview;
                break;
            }
            const uint32_t stream = referenced_stream(b);
            const uint32_t type = stream ? word(stream) : 0;
            if (type == ARCHIVE_STREAM || type == ARCHIVE_ENTRY_STREAM) argonian.stream = ArchiveParser;
            else if (type == LOOSE_STREAM && !word(stream + LOOSE_BACKING_STREAM)) argonian.stream = LooseParser;
            else argonian.stream = OtherParser;
            if (type == ARCHIVE_ENTRY_STREAM && c == 1) {
                argonian.member = UnknownMember;
                argonian.reader_slot = b;
                argonian.member_stream = stream;
                argonian.saw_reader = argonian.completed_reader = false;
                return true;
            }
        }
        break;
    case SkyrimEceNoseReaderReady:
        if (argonian.phase == Lookup && argonian.member != NoReaderRequest) {
            const bool expected = a == argonian.reader_slot && !argonian.saw_reader && !argonian.completed_reader;
            argonian.saw_reader = true;
            argonian.member = UnknownMember;
            if (!expected || !a || b < FIRST_MAPPED || (b & 3) || b > UINT32_MAX - 0x13 ||
                referenced_stream(a) != argonian.member_stream || word(b) != 0x11191D8 ||
                word(b + 0x10) != argonian.member_stream || word(argonian.member_stream) != ARCHIVE_ENTRY_STREAM ||
                word(ARCHIVE_ENTRY_STREAM + 4) != 0xA3B950) break;
            argonian.member = ece_argonian_member_layout(word(argonian.member_stream + 0x10),
                                                         word(argonian.member_stream + 0x14),
                                                         word(argonian.member_stream + 4));
        }
        break;
    case SkyrimEceNoseReaderDone:
        if (argonian.phase == Lookup && argonian.member != NoReaderRequest) {
            if (argonian.completed_reader || !argonian.saw_reader || !b || a != argonian.reader_slot ||
                referenced_stream(a) != argonian.member_stream) argonian.member = UnknownMember;
            argonian.completed_reader = true;
            argonian.reader_slot = 0;
        }
        break;
    case SkyrimEceNoseLookupEnd:
        if (argonian.phase == Lookup) {
            if (argonian.member != NoReaderRequest && !argonian.completed_reader) argonian.member = UnknownMember;
            argonian.entry = entry_tri(a) != 0;
            argonian.phase = Returned;
        }
        break;
    case SkyrimEceNoseHeadEnd:
        argonian.phase = argonian.phase == Returned ? HeadEnded : NoPreview;
        break;
    case SkyrimEceNoseEnd:
        if (argonian.phase == HeadEnded && word(0x1B2E8E4) == argonian.actor &&
            ece_nose_argonian_player(argonian.menu, argonian.preview, argonian.race)) {
            static const char *const names[] = {"none", "loose", "archive", "other"};
            const unsigned bit = 1u << (2u * (unsigned)argonian.stream + (unsigned)argonian.entry);
            if (!(atomic_fetch_or_explicit(&argonian_reports, bit, memory_order_relaxed) & bit)) {
                const int previous = errno;
                fprintf(stderr, "IOS_ECE_ARGONIAN schema=1 stream=%s entry=%u\n",
                        names[argonian.stream], (unsigned)argonian.entry);
                errno = previous;
            }
            if (argonian.member != NoReaderRequest) {
                static const char *const layout[] = {"", "unknown", "different", "matches"};
                const unsigned mask = 1u << (unsigned)argonian.member;
                if (!(atomic_fetch_or_explicit(&argonian_member_reports, mask, memory_order_relaxed) & mask)) {
                    const int previous = errno;
                    fprintf(stderr, "IOS_ECE_ARGONIAN_MEMBER schema=1 layout=%s\n", layout[argonian.member]);
                    errno = previous;
                }
            }
        }
        argonian.phase = NoPreview;
        break;
    default: break;
    }
    return false;
}

static void invalidate_entry(uint32_t entry) {
    pthread_mutex_lock(&tri_cache_lock);
    for (size_t i = 0; i < TRI_CACHE_LIMIT; ++i) {
        if (tri_cache[i].entry == entry) tri_cache[i] = (EceCachedTri){0};
    }
    pthread_mutex_unlock(&tri_cache_lock);
}

static bool proof_matches(const struct CPU *cpu, uint64_t ticket) {
    return ticket && parsed_tri.owner == cpu && parsed_tri.ticket == ticket;
}

static bool record_entry(const struct CPU *cpu, uint64_t ticket, uint32_t entry) {
    if (!proof_matches(cpu, ticket)) return false;
    const SkyrimEcePart part = parsed_tri.part;
    parsed_tri = (EceParseProof){0};
    const uint32_t tri = entry_tri(entry);
    if (!tri) return false;
    pthread_mutex_lock(&tri_cache_lock);
    size_t slot = TRI_CACHE_LIMIT;
    for (size_t i = 0; i < TRI_CACHE_LIMIT; ++i) {
        if (tri_cache[i].entry == entry) {
            slot = i;
            break;
        }
        if (slot == TRI_CACHE_LIMIT && !tri_cache[i].entry) slot = i;
    }
    const bool recorded = slot < TRI_CACHE_LIMIT && next_serial < UINT64_MAX;
    if (slot < TRI_CACHE_LIMIT)
        tri_cache[slot] = recorded ? (EceCachedTri){entry, tri, ++next_serial, part} : (EceCachedTri){0};
    pthread_mutex_unlock(&tri_cache_lock);
    return recorded;
}

static bool winner_unchanged(SkyrimEcePart part) {
    if (!configured || part == SKYRIM_ECE_PART_UNKNOWN) return false;
    const int saved_errno = errno;
    struct stat stat;
    const bool same = files[part].fd >= 0 && !fstat(files[part].fd, &stat) &&
                      same_file(&stat, &files[part].identity);
    errno = saved_errno;
    return same;
}

static EceCachedTri verified_cached_tri(uint32_t entry, uint64_t expected_serial, SkyrimEcePart part) {
    EceCachedTri result = {0};
    if (!entry) return result;
    pthread_mutex_lock(&tri_cache_lock);
    for (size_t i = 0; i < TRI_CACHE_LIMIT; ++i) {
        if (tri_cache[i].entry == entry && tri_cache[i].part == part &&
            (!expected_serial || tri_cache[i].serial == expected_serial) &&
            tri_cache[i].tri == entry_tri(entry)) {
            result = tri_cache[i];
            break;
        }
    }
    pthread_mutex_unlock(&tri_cache_lock);
    return result.serial && winner_unchanged(part) ? result : (EceCachedTri){0};
}

uint64_t skyrim_ece_tri_part_source(const struct CPU *cpu, uint32_t path, uint32_t entry,
                                    uint32_t tri, SkyrimEcePartInfo *info) {
    if (!info) return 0;
    *info = (SkyrimEcePartInfo){0, 0, SKYRIM_ECE_MORPH_UNKNOWN, SKYRIM_ECE_MORPH_UNKNOWN};
    if (!MEM || !configured || !cpu || rt_current_cpu() != cpu || !tri) return 0;
    const SkyrimEcePart part = configured_path(path, true);
    if (!part) return 0;
    const EceCachedTri cached = verified_cached_tri(entry, 0, part);
    if (!cached.serial || cached.tri != tri) return 0;
    *info = files[part].info;
    return cached.serial;
}

static uint64_t begin_read(const struct CPU *cpu, uint32_t path, uint32_t stream, bool nose) {
    if (!configured || !MEM || !cpu || cpu != rt_current_cpu()) return 0;
    const SkyrimEcePart part = configured_path(path, nose);
    if (!part || (!nose && part != SKYRIM_ECE_PART_HEAD)) return 0;
    enter_launch();
    if (current.ticket) {
        if (nose) return 0;
        // Preserve the original observation if a direct nose read invokes it.
        // A nested legacy read still invalidates a legacy outer observation.
        if (!current.nose) {
            current.source = UNKNOWN;
            skyrim_ece_tri_read_pending = false;
            return 0;
        }
        skyrim_ece_tri_read_pending = false;
    }
    current.owner = cpu;
    current.nose = nose;
    current.part = part;
    current.witness = false;
    if (current.next >= UINT64_MAX - 1) current.next = 0;
    current.ticket = ++current.next;
    current.reference = nose ? stream : 0;
    if (nose) stream = referenced_stream(stream);
    current.stream = stream;
    current.source = UNKNOWN;
    if (stream >= FIRST_MAPPED && stream <= UINT32_MAX - LOOSE_BACKING_STREAM - 3 && !(stream & 3)) {
        const uint32_t type = word(stream);
        skyrim_ece_tri_read_pending = type == LOOSE_STREAM && !word(stream + LOOSE_BACKING_STREAM);
        if (type == ARCHIVE_STREAM || type == ARCHIVE_ENTRY_STREAM) current.source = BSA;
    }
    return current.ticket;
}

uint64_t skyrim_ece_tri_app_begin(const struct CPU *cpu, uint32_t path, uint32_t stream) {
    return begin_read(cpu, path, stream, false);
}

static bool same_file(const struct stat *actual, const struct stat *expected_file) {
#ifdef __APPLE__
    const struct timespec mtime = actual->st_mtimespec, expected = expected_file->st_mtimespec;
    const struct timespec ctime = actual->st_ctimespec, expected_change = expected_file->st_ctimespec;
#else
    const struct timespec mtime = actual->st_mtim, expected = expected_file->st_mtim;
    const struct timespec ctime = actual->st_ctim, expected_change = expected_file->st_ctim;
#endif
    return S_ISREG(actual->st_mode) && actual->st_dev == expected_file->st_dev && actual->st_ino == expected_file->st_ino &&
           actual->st_size == expected_file->st_size && mtime.tv_sec == expected.tv_sec && mtime.tv_nsec == expected.tv_nsec &&
           ctime.tv_sec == expected_change.tv_sec && ctime.tv_nsec == expected_change.tv_nsec;
}

void skyrim_ece_tri_app_read(const struct CPU *cpu, uint32_t caller, uint32_t handle, int fd, ssize_t bytes) {
    if (!configured || observer_launch != launch || !skyrim_ece_tri_read_pending ||
        current.owner != cpu || cpu != rt_current_cpu()) return;
    if (current.reference && referenced_stream(current.reference) != current.stream) {
        current.source = UNKNOWN;
        skyrim_ece_tri_read_pending = false;
        return;
    }
    if (caller != LOOSE_READ_RETURN || bytes <= 0 || fd < 0 ||
        word(current.stream) != LOOSE_STREAM || word(current.stream + LOOSE_BACKING_STREAM) ||
        handle != word(current.stream + LOOSE_FILE_HANDLE)) return;
    const int saved_errno = errno;
    struct stat actual;
    current.source = fstat(fd, &actual) == 0 && same_file(&actual, &files[current.part].identity) ? LOOSE : UNKNOWN;
    skyrim_ece_tri_read_pending = false;
    errno = saved_errno;
}

static bool finish_read(const struct CPU *cpu, uint64_t ticket, bool nose, unsigned *source) {
    if (!configured || observer_launch != launch || !ticket || current.ticket != ticket || current.nose != nose ||
        cpu != current.owner || cpu != rt_current_cpu()) return false;
    *source = !current.reference || referenced_stream(current.reference) == current.stream ? current.source : UNKNOWN;
    current.ticket = 0;
    current.owner = NULL;
    current.stream = 0;
    current.reference = 0;
    current.source = UNKNOWN;
    skyrim_ece_tri_read_pending = false;
    return true;
}

void skyrim_ece_tri_app_finish(const struct CPU *cpu, uint64_t ticket, uint8_t parsed) {
    unsigned source;
    if (!finish_read(cpu, ticket, false, &source)) return;
    if (!parsed) source = UNKNOWN;
    const unsigned result = (unsigned)!!parsed * 3u + source;
    const unsigned bit = 1u << result;
    if (atomic_fetch_or_explicit(&reported, bit, memory_order_relaxed) & bit) return;
    const int saved_errno = errno;
    fprintf(stderr, "IOS_ECE_TRI schema=1 source=%u parsed=%u\n", source, (unsigned)!!parsed);
    errno = saved_errno;
}

enum { NOSE_ATTEMPT_LIMIT = 64 };
static _Atomic uint64_t nose_reports;
static atomic_uint layout_reports, cache_reports;

static bool read_nose_field(void *memory, uint32_t address, void *output, size_t size) {
    if (!memory || address < FIRST_MAPPED || (size != 1 && size != 4) ||
        address > UINT32_MAX - (size - 1)) return false;
    memcpy(output, (const uint8_t *)memory + address, size);
    return true;
}

static uint64_t begin_nose_read(void *memory, const struct CPU *cpu, uint32_t path, uint32_t stream) {
    return memory == MEM && cpu == nose_owner ? begin_read(cpu, path, stream, true) : 0;
}

static bool finish_nose_read(void *memory, const struct CPU *cpu, uint64_t receipt) {
    unsigned source;
    return memory == MEM && finish_read(cpu, receipt, true, &source) &&
           source == LOOSE && winner_unchanged(current.part);
}

static void report_nose(void *memory, EceNoseWitnessReport result) {
    if (memory != MEM || !nose_attempt) return;
    /* Deduplicated log lines may come from different calls. Publish only
     * this completed call's selector check, independent of those logs. */
    if (result.observed_head && winner_unchanged(SKYRIM_ECE_PART_HEAD))
        atomic_store_explicit(&nose_observed, true, memory_order_relaxed);
    if (result.layout_checked) {
        const unsigned bit = 1u << (unsigned)result.layout_complete;
        if (!(atomic_fetch_or_explicit(&layout_reports, bit, memory_order_relaxed) & bit)) {
            const int previous_errno = errno;
            fprintf(stderr, "IOS_ECE_LAYOUT schema=1 complete=%u\n", (unsigned)result.layout_complete);
            errno = previous_errno;
        }
    }
    if (result.selected_path && result.morph_record && !result.fresh_tri) {
        const unsigned bit = 1u << (unsigned)result.cached_tri;
        if (!(atomic_fetch_or_explicit(&cache_reports, bit, memory_order_relaxed) & bit)) {
            const int previous_errno = errno;
            fprintf(stderr, "IOS_ECE_CACHE schema=1 verified=%u\n", (unsigned)result.cached_tri);
            errno = previous_errno;
        }
    }
    const unsigned key = (unsigned)result.female_nord << 5 | (unsigned)result.head << 4 |
                         (unsigned)result.geometry << 3 | (unsigned)result.selected_path << 2 |
                         (unsigned)result.fresh_tri << 1 | (unsigned)result.morph_record;
    const uint64_t bit = UINT64_C(1) << key;
    if (atomic_fetch_or_explicit(&nose_reports, bit, memory_order_relaxed) & bit) return;
    const int saved_errno = errno;
    fprintf(stderr, "IOS_ECE_NOSE schema=1 female_nord=%u head=%u geometry=%u path=%u fresh=%u record=%u\n",
            (unsigned)result.female_nord, (unsigned)result.head, (unsigned)result.geometry,
            (unsigned)result.selected_path, (unsigned)result.fresh_tri, (unsigned)result.morph_record);
    errno = saved_errno;
}

static bool claim_nose_attempt(void) {
    unsigned count = atomic_load_explicit(&nose_attempts, memory_order_relaxed);
    while (count < NOSE_ATTEMPT_LIMIT)
        if (atomic_compare_exchange_weak_explicit(&nose_attempts, &count, count + 1,
                                                  memory_order_relaxed, memory_order_relaxed)) return true;
    return false;
}

uint64_t skyrim_ece_nose_app_observe(const struct CPU *cpu, enum SkyrimEceNoseNotice site, uint32_t first,
                                    uint32_t second, uint32_t third, uint32_t fourth, uint64_t ticket) {
    if (!MEM || !configured || !cpu || rt_current_cpu() != cpu) return 0;
    enter_launch();
    if (detailed_diagnostics && cpu == nose_owner) {
        if (site == SkyrimEceNoseMenu || site == SkyrimEceNoseMenuEnd) {
            argonian.phase = NoPreview;
        } else if (site == SkyrimEceNoseBegin) {
            if (argonian.phase != NoPreview) { argonian.phase = NoPreview; return 0; }
            if (third && ece_nose_argonian_player(first, second, third)) {
                argonian.menu = first;
                argonian.actor = word(0x1B2E8E4);
                argonian.preview = second;
                argonian.race = third;
                argonian.phase = Preview;
                argonian.stream = NoLocalParse;
                argonian.member = NoReaderRequest;
                argonian.entry = false;
                return 1;
            }
        } else if (argonian.phase != NoPreview) {
            const bool follow = argonian_event(site, first, second, third, fourth, ticket);
            if (site == SkyrimEceNoseParse && follow) return PC_GUEST_ECE_READER_REQUEST;
            /* Keep independent, pre-existing resource lifetime callbacks active. */
            if (site != SkyrimEceNoseParse && site != SkyrimEceNoseParsed && site != SkyrimEceNoseConstructed &&
                site != SkyrimEceNoseRetiring && site != SkyrimEceNoseParseDone) return follow;
        }
    }
    /* The stock loader can populate the cache before any preview exists. */
    if (site == SkyrimEceNoseParse) {
        uint64_t source = 0;
        if (cpu == nose_owner && configured_path(first, true) == SKYRIM_ECE_PART_HEAD) {
            source = ece_nose_parse(cpu, first, second);
            if (source) current.witness = true;
        }
        if (!source) source = begin_read(cpu, first, second, true);
        if (source) parsed_tri = (EceParseProof){0};
        return source;
    }
    if (site == SkyrimEceNoseParsed) {
        const bool witness = current.witness && cpu == nose_owner;
        const bool verified = witness ? ece_nose_parsed(cpu, ticket, first != 0) :
                              finish_nose_read(MEM, cpu, ticket) && first != 0;
        if (verified) parsed_tri = (EceParseProof){cpu, ticket, current.part, witness};
        return verified;
    }
    if (site == SkyrimEceNoseConstructed) {
        const bool witness = parsed_tri.witness && parsed_tri.part == SKYRIM_ECE_PART_HEAD;
        if (record_entry(cpu, ticket, first) && witness && cpu == nose_owner) ece_nose_constructed(true, first);
        return 0;
    }
    if (site == SkyrimEceNoseParseDone) {
        if (proof_matches(cpu, ticket)) parsed_tri = (EceParseProof){0};
        return 0;
    }
    /* Both a reused allocation and a destroyed entry invalidate the same
     * slot before the guest changes the underlying TRI pointer. */
    if (site == SkyrimEceNoseRetiring) {
        if (first) invalidate_entry(first);
        if (cpu == nose_owner) ece_nose_retiring(first);
        return 0;
    }
    if (site == SkyrimEceNoseMenu) {
        if (nose_owner) {
            if (cpu == nose_owner) ece_nose_menu(first, second); /* Discard a reentrant menu scope. */
            return 0;
        }
        if (atomic_load_explicit(&nose_attempts, memory_order_relaxed) >= NOSE_ATTEMPT_LIMIT ||
            !ece_nose_witness_arm(read_nose_field, begin_nose_read, finish_nose_read, report_nose, MEM)) return 0;
        if (!ece_nose_menu(first, second)) {
            ece_nose_witness_disarm();
            return 0;
        }
        nose_owner = cpu;
        nose_attempt = false;
        return 1;
    }
    if (cpu != nose_owner) return 0;
    switch (site) {
    case SkyrimEceNoseMenuEnd:
        ece_nose_menu_end(true);
        selected_tri = (EceCachedTri){0};
        nose_owner = NULL;
        nose_attempt = false;
        break;
    case SkyrimEceNoseBegin:
        // Idle menu frames must neither report nor consume the observation budget.
        if (!second || !third) return 0;
        if (!nose_attempt) nose_attempt = claim_nose_attempt();
        return nose_attempt && ece_nose_begin(first, second, third);
    case SkyrimEceNoseEnd: ece_nose_end(true); break;
    case SkyrimEceNoseFace: if (ticket <= UINT32_MAX) ece_nose_face(first, second, third, fourth, (uint32_t)ticket); break;
    case SkyrimEceNosePartLayout: ece_nose_parts(first, second, third, fourth); break;
    case SkyrimEceNoseHead: return ece_nose_head(first, second, third, fourth);
    case SkyrimEceNoseHeadEnd:
        selected_tri = (EceCachedTri){0};
        ece_nose_head_end(true);
        break;
    case SkyrimEceNoseLookup: return ece_nose_lookup(first);
    case SkyrimEceNoseLookupEnd: {
        selected_tri = verified_cached_tri(first, 0, SKYRIM_ECE_PART_HEAD);
        if (selected_tri.serial) ece_nose_cached(first, selected_tri.tri);
        ece_nose_lookup_end(true, first);
        return selected_tri.serial != 0;
    }
    case SkyrimEceNoseMorph: return ece_nose_morph(first, second);
    case SkyrimEceNoseMorphRecord: {
        /* The stock selector still owns the entry. Reuse of both guest
         * addresses after retirement cannot reuse a constructor serial. */
        const EceCachedTri live = verified_cached_tri(selected_tri.entry, selected_tri.serial, SKYRIM_ECE_PART_HEAD);
        ece_nose_stock_record(first, second != 0, live.entry, live.tri);
        selected_tri = (EceCachedTri){0};
        break;
    }
    case SkyrimEceNoseMenu: case SkyrimEceNoseParse: case SkyrimEceNoseParsed:
    case SkyrimEceNoseConstructed: case SkyrimEceNoseParseDone: case SkyrimEceNoseRetiring:
    case SkyrimEceNoseReaderReady: case SkyrimEceNoseReaderDone:
        break;
    }
    return 0;
}
